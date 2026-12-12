/*
 * fake.c - test data for Task Manager on Unix: VMS-like processes with
 * changing CPU and memory, so the window can be built and looked at without
 * a VAX.  cc -std=c89 taskman.c fake.c -lX11
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#include <X11/Xlib.h>
#include "backend.h"

static const char *names[] = {
    "SWAPPER", "CONFIGURE", "IPCACP", "ERRFMT", "OPCOM", "AUDIT_SERVER",
    "JOB_CONTROL", "QUEUE_MANAGER", "NETACP", "EVL", "REMACP", "DECW$SERVER_0",
    "UCX$INET_ACP", "SYMBIONT_1", "_WSA6:", "SYSTEM", "SYSTEM_SM1", "DECW$TE_6",
    "DECW$WM_6", "DNFS1ACP", "SYSTEM_1", "BATCH_12"
};
static const char *images[] = {
    "", "CONFIGURE", "IPCACP", "ERRFMT", "OPCOM", "AUDIT_SERVER",
    "JBC$JOB_CONTROL", "QMAN$QUEUE_MANAGER", "NETACP", "EVL", "REMACP", "DECW$SERVER_MAIN",
    "UCX$INETACP", "PRTSMB", "LOGINOUT", "TASKMAN", "VUE$MASTER", "DECW$TERMINAL",
    "DECW$WINMGR", "UCX$DNFSACP_V5", "ACMS", "CC"
};
#define NP (int) (sizeof names / sizeof names[0])

static unsigned long ticks, busy, kern, cpu[NP], flt;
static int pri[NP];
static int alive[NP];

int tm_init(char *sysname, int len)
{
    int i;
    strncpy(sysname, "TEST, fake backend, VMS V5.5-2", len - 1);
    sysname[len - 1] = 0;
    for (i = 0; i < NP; i++) { pri[i] = 4 + i % 5; alive[i] = 1; }
    srand(1);
    return 0;
}

int tm_sample(TmSample *s)
{
    int i, n = 0, load;
    TmProc *p;

    memset(s, 0, sizeof *s);
    load = 10 + rand() % 50;
    ticks += 100;
    busy += load;
    kern += load / 3;
    s->ncpu = 1;
    s->cpuid[0] = 0;
    s->total[0] = ticks;
    s->busy[0] = busy;
    s->kern[0] = kern;
    s->cpuvalid = 1;
    s->memtotal = 16384;
    s->memfree = 4000 + rand() % 2000;
    s->memmod = 30 + rand() % 40;
    s->pftotal = 75000;
    s->pffree = 69000 + rand() % 100;
    s->paged = 1024;
    s->nonpaged = 640;
    flt += rand() % 200;
    s->faults = flt;
    s->dirio = flt / 3;
    s->bufio = flt / 2;
    s->memvalid = 1;
    s->proc = (TmProc *) malloc((NP + 1) * sizeof(TmProc));
    p = &s->proc[n++];
    memset(p, 0, sizeof *p);
    strcpy(p->name, "NULL");
    p->cpu = ticks - busy;
    p->idle = 1;
    p->state = -1;
    for (i = 0; i < NP; i++) {
	if (!alive[i]) continue;
	cpu[i] += i == 15 ? load / 2 : (i == 11 ? load / 4 : (rand() % 3 == 0 ? 1 : 0));
	p = &s->proc[n++];
	memset(p, 0, sizeof *p);
	p->pid = 0x41 + i * 3;
	strcpy(p->name, names[i]);
	strcpy(p->user, i == 4 ? "AUDIT$SERVER" : "SYSTEM");
	strcpy(p->image, images[i]);
	p->cpu = cpu[i] + i * 37;
	p->ws = 50 + i * 61 % 900;
	p->vm = 300 + i * 113 % 2500;
	p->faults = i * 100 + flt / (i + 1);
	p->io = i * 7;
	p->pri = pri[i];
	p->prib = pri[i];
	p->state = i == 15 ? 14 : (i % 3 == 0 ? 5 : 7);
    }
    s->nproc = n;
    return 0;
}

int tm_kill(const TmProc *p, char *err, int len)
{
    int i;
    for (i = 0; i < NP; i++)
	if (0x41 + i * 3 == (int) p->pid) {
	    if (i == 0) {
		strncpy(err, "%SYSTEM-F-NOPRIV, insufficient privilege or object protection violation", len - 1);
		err[len - 1] = 0;
		return -1;
	    }
	    alive[i] = 0;
	    return 0;
	}
    strncpy(err, "%SYSTEM-W-NONEXPR, nonexistent process", len - 1);
    err[len - 1] = 0;
    return -1;
}

int tm_setpri(const TmProc *p, int pr, char *err, int len)
{
    int i;
    (void) err; (void) len;
    for (i = 0; i < NP; i++)
	if (0x41 + i * 3 == (int) p->pid) pri[i] = pr;
    return 0;
}

int tm_run(const char *cmd, char *err, int len)
{
    if (strncmp(cmd, "bad", 3) == 0) {
	strncpy(err, "%DCL-W-IVVERB, unrecognized command verb - check validity and spelling", len - 1);
	err[len - 1] = 0;
	return -1;
    }
    return 0;
}

unsigned long tm_self(void)
{
    return 0x41 + 15 * 3;
}

const char *tm_state_name(int state)
{
    static const char *n[] = {
	"", "COLPG", "MWAIT", "CEF", "PFW", "LEF", "LEFO", "HIB", "HIBO",
	"SUSP", "SUSPO", "FPG", "COM", "COMO", "CUR"
    };
    return state < 0 || state > 14 ? "" : n[state];
}

unsigned long tm_now(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (unsigned long) tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

void tm_wait(Display *dpy, int ms)
{
    fd_set r;
    struct timeval tv;
    int fd = ConnectionNumber(dpy);
    if (ms <= 0) return;
    FD_ZERO(&r);
    FD_SET(fd, &r);
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    select(fd + 1, &r, 0, 0, &tv);
}

void tm_clearinput(Display *dpy)
{
    (void) dpy;
}
