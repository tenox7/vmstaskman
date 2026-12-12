/*
 * vms.c - the VMS backend of Task Manager: VAX/VMS 5.5 and later, and
 * OpenVMS on Alpha and Itanium.
 *
 * Processes come from one wildcard $GETJPI pass a sample.  It asks VMS not to
 * swap the processes in, not to interrupt them with an AST, and to answer for
 * suspended processes too.  The image name needs an AST in the process, so it
 * is read only for new processes and then for a few processes a sample.
 *
 * CPU and memory come from the exec's own counters, as MONITOR and SHOW
 * MEMORY read them: ticks in each mode, idle ticks, and the free and modified
 * page counts.  On the VAX the program reads them itself: the cells are
 * readable from user mode, and their addresses are read at start from
 * SYS$SYSTEM:SYS.STB, the exec's symbol table, so one image runs on every VAX
 * VMS version.  A read that fails is caught, and the numbers are then shown
 * as "--".  The other CPUs have $GETRMI, which MONITOR uses there.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <signal.h>
#include <descrip.h>
#include <ssdef.h>
#include <jpidef.h>
#include <syidef.h>
#include <starlet.h>
#ifdef __VAX
#include <rms.h>
#else
#include <rmidef.h>
#endif
#include <X11/Xlib.h>
#include "backend.h"

#define CLI_M_NOWAIT 1

int lib$spawn(), lib$get_ef(), lib$wait();

typedef struct {
    unsigned short len, code;
    void *buf;
    unsigned short *rlen;
} Item;

static void trim(char *s, int len)
{
    s[len] = 0;
    while (len > 0 && s[len - 1] == ' ') s[--len] = 0;
}

#ifdef __VAX
#define PAGEKB(n) ((n) / 2)		/* a VAX page is 512 bytes */

/* The exec cells, and their addresses from SYS.STB */
enum { X_FREECNT, X_MFYCNT, X_ACTIVE, X_MAXMEM, X_FAULTS, X_DIRIO, X_BUFIO,
       X_CPUDATA, NX };
static const char *xname[NX] = {
    "SCH$GL_FREECNT", "SCH$GL_MFYCNT", "SMP$GL_ACTIVE_CPUS", "MMG$GL_MAXMEM",
    "PMS$GL_FAULTS", "PMS$GL_DIRIO", "PMS$GL_BUFIO", "SMP$GL_CPU_DATA"
};
static unsigned long xaddr[NX];
#define XCELL(x) (*(volatile unsigned long *) xaddr[x])

/* $CPUDEF (LIB.MLB, VMS 5.5): ticks in kernel, exec, super, user, interrupt,
   compat and MP synch modes, then the idle (null) ticks.  The interrupt count
   includes the idle ticks. */
#define CPU_L_KERNEL 632
#define CPU_L_NULLCPU 660

static jmp_buf readjmp;
static int readfail;

static unsigned long le32(const unsigned char *p)
{
    return p[0] | (unsigned long) p[1] << 8 | (unsigned long) p[2] << 16 |
	(unsigned long) p[3] << 24;
}

/* Find the exec cells in SYS$SYSTEM:SYS.STB, an object module: its GSD
   records define each exec symbol with its absolute address.  Entries
   ($OBJDEF): 0 PSECT, 1 symbol, 4 symbol with word psect, 13 vectored and
   16 version-masked symbol, 2 5 14 17 entry points.  Other kinds end the
   record.  Returns the number of cells not found. */
static int stbload(void)
{
    static char fn[] = "SYS$SYSTEM:SYS.STB";
    static unsigned char rec[2048];
    struct FAB fab;
    struct RAB rab;
    int left = NX, len, o, t, nameoff, valoff, n, i;
    unsigned flags;

    fab = cc$rms_fab;
    fab.fab$l_fna = fn;
    fab.fab$b_fns = sizeof fn - 1;
    fab.fab$b_fac = FAB$M_GET;
    fab.fab$b_shr = FAB$M_SHRGET;
    if (!(sys$open(&fab) & 1)) return left;
    rab = cc$rms_rab;
    rab.rab$l_fab = &fab;
    rab.rab$l_ubf = (char *) rec;
    rab.rab$w_usz = sizeof rec;
    if (!(sys$connect(&rab) & 1)) {
	sys$close(&fab);
	return left;
    }
    while (left > 0 && (sys$get(&rab) & 1)) {
	len = rab.rab$w_rsz;
	if (len < 2 || rec[0] != 1) continue;		/* OBJ$C_GSD */
	for (o = 1; o + 4 < len; o += nameoff + 1 + rec[o + nameoff]) {
	    t = rec[o];
	    flags = rec[o + 2] | rec[o + 3] << 8;
	    valoff = 0;
	    switch (t) {
	    case 0: nameoff = 8; break;
	    case 1: case 4: case 13: case 16:
		if (!(flags & 2)) { nameoff = 4; break; }	/* a reference */
		nameoff = t == 1 ? 9 : t == 4 ? 10 : 13;
		valoff = t == 4 ? 6 : 5;
		break;
	    case 2: nameoff = 11; break;
	    case 5: nameoff = 12; break;
	    case 14: case 17: nameoff = 15; break;
	    default: nameoff = -1; break;
	    }
	    if (nameoff < 0 || o + nameoff >= len) break;
	    n = rec[o + nameoff];
	    if (o + nameoff + 1 + n > len) break;
	    if (!valoff || (flags & 8)) continue;		/* relative: not exec */
	    for (i = 0; i < NX; i++)
		if (!xaddr[i] && (int) strlen(xname[i]) == n &&
		    memcmp(rec + o + nameoff + 1, xname[i], n) == 0) {
		    xaddr[i] = le32(rec + o + valoff);
		    left--;
		}
	}
    }
    sys$close(&fab);
    return left;
}

static void onsignal(int sig)
{
    longjmp(readjmp, sig);
}

/* Read the exec cells.  Returns 0, or -1 when a read faulted. */
static int execread(TmSample *s)
{
    int i, n, active, m;
    char *db;
    unsigned long t[8];
    void (*oldbus)(int), (*oldsegv)(int);

    if (readfail) return -1;
    oldbus = signal(SIGBUS, onsignal);
    oldsegv = signal(SIGSEGV, onsignal);
    if (setjmp(readjmp) != 0) {
	signal(SIGBUS, oldbus);
	signal(SIGSEGV, oldsegv);
	readfail = 1;
	s->cpuvalid = 0;
	return -1;
    }
    active = (int) XCELL(X_ACTIVE);
    n = 0;
    for (i = 0; i < 32 && n < TM_MAXCPU; i++) {
	if (!(active & (1 << i))) continue;
	db = (char *) ((volatile unsigned long *) xaddr[X_CPUDATA])[i];
	if (db == 0) continue;
	for (m = 0; m < 8; m++) t[m] = *(unsigned long *) (db + CPU_L_KERNEL + 4 * m);
	/* t: kernel exec super user interrupt compat mpsynch, then t[7] idle */
	s->cpuid[n] = i;
	s->total[n] = t[0] + t[1] + t[2] + t[3] + t[4] + t[5] + t[6];
	s->busy[n] = s->total[n] - t[7];
	s->kern[n] = t[0] + t[1] + t[6] + (t[4] > t[7] ? t[4] - t[7] : 0);
	n++;
    }
    s->ncpu = n;
    s->cpuvalid = n > 0;
    /* MAXMEM leaves out the pages the console keeps (500 on a 4000-VLC);
       memory comes in whole MB, as SHOW MEMORY shows it */
    s->memtotal = (XCELL(X_MAXMEM) + 2047) / 2048 * 1024;
    s->memfree = XCELL(X_FREECNT) / 2;
    s->memmod = XCELL(X_MFYCNT) / 2;
    s->faults = XCELL(X_FAULTS);
    s->dirio = XCELL(X_DIRIO);
    s->bufio = XCELL(X_BUFIO);
    signal(SIGBUS, oldbus);
    signal(SIGSEGV, oldsegv);
    return 0;
}

static int execinit(void)
{
    if (stbload() != 0) readfail = 1;
    return 0;
}

#else	/* Alpha, Itanium */

static unsigned long pagebytes = 8192, memtotal;
static unsigned int rmiefn;
#define PAGEKB(n) ((unsigned long) ((n) * (double) pagebytes / 1024))

static int getrmi(Item *it)
{
    unsigned short iosb[4];
    int st = sys$getrmi(rmiefn, 0, 0, it, iosb, 0, 0);
    if (st & 1) {
	sys$synch(rmiefn, iosb);
	st = iosb[0];
    }
    return st;
}

/* $GETRMI: ticks in each mode, summed over all CPUs, and the counters.  An
   item with another size than VMS wants fails the whole call: the modes are
   8 bytes, the counters 4.  The free and modified list sizes are 4 bytes on
   Alpha and 8 on Itanium: they are read on their own, 8 first.  Interrupt
   time does not include the idle time, as it does on the VAX. */
static int execread(TmSample *s)
{
    static const unsigned short cpuitem[8] = {
	RMI$_CPUKERNEL, RMI$_CPUEXEC, RMI$_CPUSUPER, RMI$_CPUUSER,
	RMI$_CPUINTSTK, RMI$_CPUCOMPAT, RMI$_CPUMPSYNCH, RMI$_CPUIDLE
    };
    static const unsigned short cntitem[3] = { RMI$_FAULTS, RMI$_DIRIO, RMI$_BUFIO };
    static int listlen = 8;
    unsigned int t[8][2], c[3], fr[2], mf[2];
    Item it[12];
    int i;

    memset(t, 0, sizeof t);
    memset(c, 0, sizeof c);
    memset(it, 0, sizeof it);
    for (i = 0; i < 8; i++) {
	it[i].len = 8; it[i].code = cpuitem[i]; it[i].buf = t[i];
    }
    for (i = 0; i < 3; i++) {
	it[8 + i].len = 4; it[8 + i].code = cntitem[i]; it[8 + i].buf = &c[i];
    }
    if (!(getrmi(it) & 1)) return -1;
    for (;;) {
	memset(fr, 0, sizeof fr);
	memset(mf, 0, sizeof mf);
	memset(it, 0, sizeof it);
	it[0].len = listlen; it[0].code = RMI$_FRLIST; it[0].buf = fr;
	it[1].len = listlen; it[1].code = RMI$_MODLIST; it[1].buf = mf;
	if (getrmi(it) & 1) break;
	if (listlen == 4) return -1;
	listlen = 4;
    }
    /* t: kernel exec super user interrupt compat mpsynch idle (low longword) */
    s->ncpu = 1;
    s->cpuid[0] = 0;
    s->total[0] = t[0][0] + t[1][0] + t[2][0] + t[3][0] + t[4][0] + t[5][0] +
	t[6][0] + t[7][0];
    s->busy[0] = s->total[0] - t[7][0];
    s->kern[0] = t[0][0] + t[1][0] + t[4][0] + t[6][0];
    s->cpuvalid = 1;
    s->memtotal = memtotal;
    s->memfree = PAGEKB(fr[0]);	/* the low longword, as for the ticks */
    s->memmod = PAGEKB(mf[0]);
    s->faults = c[0];
    s->dirio = c[1];
    s->bufio = c[2];
    return 0;
}

static int execinit(void)
{
    unsigned long pg = 0, mem = 0;
    unsigned short l;
    Item it[3];

    memset(it, 0, sizeof it);
    it[0].len = 4; it[0].code = SYI$_PAGE_SIZE; it[0].buf = &pg; it[0].rlen = &l;
    it[1].len = 4; it[1].code = SYI$_MEMSIZE; it[1].buf = &mem; it[1].rlen = &l;
    sys$getsyiw(0, 0, 0, it, 0, 0, 0);
    if (pg) pagebytes = pg;
    memtotal = PAGEKB(mem);
    if (!(lib$get_ef(&rmiefn) & 1)) rmiefn = 0;
    return 0;
}

#endif

/* Image names, kept between samples */
typedef struct {
    unsigned long pid;
    char image[40];
} ImgCache;

static ImgCache *icache;
static int nicache;
static unsigned long selfpid;
static int rrnext;			/* round-robin refresh of image names */

static void imagebase(const char *spec, int len, char *out, int outlen)
{
    int i, b = 0, e;
    for (i = 0; i < len; i++)
	if (spec[i] == ']' || spec[i] == '>' || spec[i] == ':') b = i + 1;
    for (e = b; e < len && spec[e] != '.' && spec[e] != ';'; e++);
    if (e - b > outlen - 1) e = b + outlen - 1;
    memcpy(out, spec + b, e - b);
    out[e - b] = 0;
}

static int getimage(unsigned long pid, char *out, int outlen)
{
    char spec[256];
    unsigned short slen = 0;
    unsigned long flags = JPI$M_NO_TARGET_INSWAP;
    Item it[3];
    int st;

    memset(it, 0, sizeof it);
    it[0].len = 4; it[0].code = JPI$_GETJPI_CONTROL_FLAGS; it[0].buf = &flags;
    it[1].len = sizeof spec; it[1].code = JPI$_IMAGNAME; it[1].buf = spec; it[1].rlen = &slen;
    st = sys$getjpiw(0, &pid, 0, it, 0, 0, 0);
    if (!(st & 1)) return -1;
    imagebase(spec, slen, out, outlen);
    return 0;
}

static ImgCache *findimg(unsigned long pid)
{
    int i;
    for (i = 0; i < nicache; i++)
	if (icache[i].pid == pid) return &icache[i];
    return 0;
}

/* Previous values of outswapped processes, whose PHD VMS does not read */
static TmProc *lastproc;
static int nlast;

static TmProc *findlast(unsigned long pid)
{
    int i;
    for (i = 0; i < nlast; i++)
	if (lastproc[i].pid == pid) return &lastproc[i];
    return 0;
}

int tm_sample(TmSample *s)
{
    unsigned long wild = 0xFFFFFFFF, pid, cpu, ppg, gpg, pgq, pgf, flt, dio, bio, state, pri, prib;
    unsigned long flags = JPI$M_NO_TARGET_INSWAP | JPI$M_NO_TARGET_AST | JPI$M_IGNORE_TARGET_STATUS;
    char name[16], user[13];
    unsigned short nlen, ulen, cpul;
    Item it[16];
    int st, n = 0, cap = 64, i, refresh;
    unsigned long sv[8];
    unsigned short svl;
    Item si[8];
    TmProc *p, *l;
    ImgCache *c, *nc;
    int nnc;

    memset(s, 0, sizeof *s);
    execread(s);
    s->memvalid = s->cpuvalid;

    /* page files and pool sizes */
    memset(sv, 0, sizeof sv);
    memset(si, 0, sizeof si);
    si[0].len = 4; si[0].code = SYI$_PAGEFILE_PAGE; si[0].buf = &sv[0]; si[0].rlen = &svl;
    si[1].len = 4; si[1].code = SYI$_PAGEFILE_FREE; si[1].buf = &sv[1]; si[1].rlen = &svl;
    si[2].len = 4; si[2].code = SYI$_PAGEDYN; si[2].buf = &sv[2]; si[2].rlen = &svl;
    si[3].len = 4; si[3].code = SYI$_NPAGEDYN; si[3].buf = &sv[3]; si[3].rlen = &svl;
    if (sys$getsyiw(0, 0, 0, si, 0, 0, 0) & 1) {
	s->pftotal = PAGEKB(sv[0]);	/* pages of the CPU */
	s->pffree = PAGEKB(sv[1]);
	s->paged = sv[2] / 1024;
	s->nonpaged = sv[3] / 1024;
    }

    s->proc = (TmProc *) malloc(cap * sizeof(TmProc));
    if (!s->proc) return -1;

    /* the idle time, as a NULL process like SHOW SYSTEM shows on later VMS */
    if (s->cpuvalid) {
	p = &s->proc[n++];
	memset(p, 0, sizeof *p);
	strcpy(p->name, "NULL");
	strcpy(p->image, "");
	for (i = 0; i < s->ncpu; i++) p->cpu += s->total[i] - s->busy[i];
	p->idle = 1;
	p->state = -1;
    }

    memset(it, 0, sizeof it);
    it[0].len = 4; it[0].code = JPI$_GETJPI_CONTROL_FLAGS; it[0].buf = &flags;
    it[1].len = 4; it[1].code = JPI$_PID; it[1].buf = &pid;
    it[2].len = 15; it[2].code = JPI$_PRCNAM; it[2].buf = name; it[2].rlen = &nlen;
    it[3].len = 12; it[3].code = JPI$_USERNAME; it[3].buf = user; it[3].rlen = &ulen;
    it[4].len = 4; it[4].code = JPI$_STATE; it[4].buf = &state;
    it[5].len = 4; it[5].code = JPI$_PRI; it[5].buf = &pri;
    it[6].len = 4; it[6].code = JPI$_PRIB; it[6].buf = &prib;
    it[7].len = 4; it[7].code = JPI$_CPUTIM; it[7].buf = &cpu; it[7].rlen = &cpul;
    it[8].len = 4; it[8].code = JPI$_PPGCNT; it[8].buf = &ppg;
    it[9].len = 4; it[9].code = JPI$_GPGCNT; it[9].buf = &gpg;
    it[10].len = 4; it[10].code = JPI$_PGFLQUOTA; it[10].buf = &pgq;
    it[11].len = 4; it[11].code = JPI$_PAGFILCNT; it[11].buf = &pgf;
    it[12].len = 4; it[12].code = JPI$_PAGEFLTS; it[12].buf = &flt;
    it[13].len = 4; it[13].code = JPI$_DIRIO; it[13].buf = &dio;
    it[14].len = 4; it[14].code = JPI$_BUFIO; it[14].buf = &bio;

    for (;;) {
	pid = cpu = ppg = gpg = pgq = pgf = flt = dio = bio = state = pri = prib = 0;
	nlen = ulen = cpul = 0;
	st = sys$getjpiw(0, &wild, 0, it, 0, 0, 0);
	if (st == SS$_NOMOREPROC) break;
	if (st == SS$_NOPRIV || st == SS$_NONEXPR) continue;
	if (!(st & 1) && st != SS$_SUSPENDED) break;
	if (n == cap) {
	    TmProc *np = (TmProc *) realloc(s->proc, (cap *= 2) * sizeof(TmProc));
	    if (!np) break;
	    s->proc = np;
	}
	p = &s->proc[n++];
	memset(p, 0, sizeof *p);
	p->pid = pid;
	memcpy(p->name, name, nlen); trim(p->name, nlen);
	memcpy(p->user, user, ulen); trim(p->user, ulen);
	p->state = (int) state;
	p->pri = (int) pri;
	p->prib = (int) prib;
	if (cpul == 0) {
	    /* the PHD was not read: the process is outswapped */
	    l = findlast(pid);
	    if (l) {
		p->cpu = l->cpu; p->ws = l->ws; p->vm = l->vm;
		p->faults = l->faults; p->io = l->io;
	    } else
		p->partial = 1;
	} else {
	    p->cpu = cpu;
	    p->ws = (ppg + gpg) / 2;
	    p->vm = pgq > pgf ? (pgq - pgf) / 2 : 0;
	    p->faults = flt;
	    p->io = dio + bio;
	}
	if (!s->cpuvalid) {
	    s->faults += flt;
	    s->dirio += dio;
	    s->bufio += bio;
	}
    }
    s->nproc = n;

    /* image names: new processes now, the rest a few per sample */
    nc = (ImgCache *) malloc((n + 1) * sizeof(ImgCache));
    nnc = 0;
    refresh = 0;
    for (i = 0; i < n; i++) {
	p = &s->proc[i];
	if (p->idle) continue;
	c = findimg(p->pid);
	if (!c) {
	    /* the image name needs an AST in the process: not while it waits
	       for a resource or is suspended, it could take very long */
	    if (p->state == 2 || p->state == 9 || p->state == 10 ||
		getimage(p->pid, p->image, sizeof p->image) < 0) p->image[0] = 0;
	} else {
	    strcpy(p->image, c->image);
	    if (i >= rrnext && refresh < 3 && p->state != 2 && p->state != 9 && p->state != 10) {
		refresh++;
		rrnext = i + 1;
		getimage(p->pid, p->image, sizeof p->image);
	    }
	}
	if (nc) {
	    nc[nnc].pid = p->pid;
	    strcpy(nc[nnc].image, p->image);
	    nnc++;
	}
    }
    if (refresh == 0) rrnext = 0;
    free(icache);
    icache = nc;
    nicache = nnc;

    free(lastproc);
    lastproc = (TmProc *) malloc(n * sizeof(TmProc) + 1);
    if (lastproc) memcpy(lastproc, s->proc, n * sizeof(TmProc));
    nlast = lastproc ? n : 0;
    return 0;
}

static void vmsmsg(int status, char *err, int len)
{
    char buf[256];
    unsigned short ml = 0;
    struct dsc$descriptor_s d;
    d.dsc$w_length = sizeof buf - 1;
    d.dsc$b_dtype = DSC$K_DTYPE_T;
    d.dsc$b_class = DSC$K_CLASS_S;
    d.dsc$a_pointer = buf;
    if (!(sys$getmsg(status, &ml, &d, 15, 0) & 1)) sprintf(buf, "status %%X%08X", status), ml = strlen(buf);
    buf[ml] = 0;
    strncpy(err, buf, len - 1);
    err[len - 1] = 0;
}

int tm_kill(const TmProc *p, char *err, int len)
{
    unsigned long pid = p->pid;
    int st = sys$delprc(&pid, 0);
    if (st & 1) return 0;
    vmsmsg(st, err, len);
    return -1;
}

int tm_setpri(const TmProc *p, int pri, char *err, int len)
{
    unsigned long pid = p->pid, prev;
    int st = sys$setpri(&pid, 0, pri, &prev);
    if (st & 1) return 0;
    vmsmsg(st, err, len);
    return -1;
}

int tm_run(const char *cmd, char *err, int len)
{
    struct dsc$descriptor_s d;
    unsigned long flags = CLI_M_NOWAIT;
    int st;
    d.dsc$w_length = (unsigned short) strlen(cmd);
    d.dsc$b_dtype = DSC$K_DTYPE_T;
    d.dsc$b_class = DSC$K_CLASS_S;
    d.dsc$a_pointer = (char *) cmd;
    st = lib$spawn(&d, 0, 0, &flags, 0, 0, 0, 0, 0, 0, 0, 0);
    if (st & 1) return 0;
    vmsmsg(st, err, len);
    return -1;
}

unsigned long tm_self(void)
{
    return selfpid;
}

const char *tm_state_name(int state)
{
    static const char *names[] = {
	"", "COLPG", "MWAIT", "CEF", "PFW", "LEF", "LEFO", "HIB", "HIBO",
	"SUSP", "SUSPO", "FPG", "COM", "COMO", "CUR"
    };
    if (state < 0 || state > 14) return "";
    return names[state];
}

unsigned long tm_now(void)
{
    unsigned long q[2];
    double t;
    sys$gettim(q);
    /* 100 ns units since 1858; ms modulo 2^32 */
    t = (q[1] * 4294967296.0 + q[0]) / 10000.0;
    return (unsigned long) (t - 4294967296.0 * (double) (unsigned long) (t / 4294967296.0));
}

/* Wait for X input or the time.  VMS Xlib sets the connection's event flag
   when input comes; the timer has its own flag in the same cluster. */
void tm_wait(Display *dpy, int ms)
{
    static unsigned int tefn;
    unsigned int xefn = (unsigned int) ConnectionNumber(dpy);
    long delta[2];
    static float t;
    int both;

    if (ms <= 0) return;
    if (!tefn && !(lib$get_ef(&tefn) & 1)) tefn = 0xFFFF;
    if (tefn == 0xFFFF) {
	t = (ms > 50 ? 50 : ms) / 1000.0f;	/* F-float: not on Itanium */
	lib$wait(&t);
	return;
    }
    /* With no flag for X input, look for input every 50 ms */
    both = xefn > 0 && xefn < 128 && xefn / 32 == tefn / 32;
    if (!both && ms > 50) ms = 50;
    delta[0] = -ms * 10000;
    delta[1] = -1;
    sys$clref(tefn);
    sys$setimr(tefn, delta, 0, 1234, 0);
    if (both) sys$wflor(tefn, (1 << (tefn % 32)) | (1 << (xefn % 32)));
    else sys$waitfr(tefn);
    sys$cantim(1234, 0);
}

void tm_clearinput(Display *dpy)
{
    unsigned int xefn = (unsigned int) ConnectionNumber(dpy);
    if (xefn > 0 && xefn < 128) sys$clref(xefn);
}

int tm_init(char *sysname, int len)
{
    char node[16], hw[64], ver[9];
    unsigned short nl = 0, hl = 0, vl = 0;
    Item it[4];
    unsigned long pid = 0;
    Item ji[2];

    memset(it, 0, sizeof it);
    it[0].len = 15; it[0].code = SYI$_NODENAME; it[0].buf = node; it[0].rlen = &nl;
    it[1].len = 63; it[1].code = SYI$_HW_NAME; it[1].buf = hw; it[1].rlen = &hl;
    it[2].len = 8; it[2].code = SYI$_VERSION; it[2].buf = ver; it[2].rlen = &vl;
    sys$getsyiw(0, 0, 0, it, 0, 0, 0);
    trim(node, nl); trim(hw, hl); trim(ver, vl);
    sprintf(sysname, "%.15s, %.60s, VMS %.8s", node, hw, ver);
    sysname[len - 1] = 0;

    memset(ji, 0, sizeof ji);
    ji[0].len = 4; ji[0].code = JPI$_PID; ji[0].buf = &pid;
    sys$getjpiw(0, 0, 0, ji, 0, 0, 0);
    selfpid = pid;
    execinit();
    return 0;
}
