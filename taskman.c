/*
 * taskman.c - VMS Task Manager: Applications, Processes and Performance, in
 * the layout of the Windows NT 4 Task Manager, in the look of DECwindows XUI,
 * for VAX/VMS 5.5.
 *
 * A clone of Neozeed's NT 3.1 Task Manager (NTPERF3X,
 * https://github.com/neozeed/nt31taskman), which is a clone of the
 * Windows NT Task Manager by Dave Plummer.
 *
 * Xlib only: the window, menus, tabs, lists, graphs and dialogs are drawn
 * here, into a pixmap that is then copied to the window.  The system data
 * comes from backend.h: vms.c on VMS, fake.c elsewhere for tests.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/Xatom.h>
#include <X11/keysym.h>
#include "backend.h"

#define TM_VERSION "1.0"
#define HISTORY 180
#define MINW 480
#define MINH 400
#define MAXAPPS 128
#define SBW 18			/* scroll bar */
#define SHADOW 3		/* under and right of a push button */
#ifndef DXK_Remove
#define DXK_Remove 0x1000FF00L		/* the LK201 Remove key */
#endif

/* ---- colors ---- */

/* XUI's colors come from the Session Manager (Customize, Window), as
   resources on the root window; these are its defaults.  The graphs keep
   the green on black of the NT Task Manager. */
enum { C_BG, C_FG, C_BORDER, C_HL, C_BLACK, C_GREEN, C_DKGREEN, NCOLOR };
static const char *cdef[NCOLOR] = {
    "#FFEECC", "#110011", "#666666", "#BB4444", "#000000", "#00FF00", "#005000"
};
static const char *cres[NCOLOR] = {"Background", "Foreground", "BorderColor", "Highlight", 0, 0, 0};

static Display *dpy;
static Window win, root;
static Window vroot;		/* the XUI window manager's virtual root */
static int appsdirty = 1, appsage;
static Pixmap pix;
static GC gc;
static XFontStruct *font;
static int fasc, fh;
static unsigned long color[NCOLOR];
static int depth;
static Pixmap grey50;
static Drawable dst;		/* where the drawing goes */
static int W = 720, H = 520;
static int quit, dirty, debug;
static Atom a_protocols, a_delete;
static char sysname[128];

/* ---- data ---- */

typedef struct {
    TmProc p;
    int pct;			/* CPU %, -1 = not known yet */
} Row;

static TmSample cur;
static int havecur;
static unsigned long lastms;
static Row *rows;
static int nrows;

static int cpupct = -1, kernpct = -1, ncpu = 1;
static int cpuh[HISTORY], kernh[HISTORY], memh[HISTORY];
static int cpuhc[TM_MAXCPU][HISTORY], kernhc[TM_MAXCPU][HISTORY];
static int histn, histpos;
static unsigned long serial;
static unsigned long faultrate, iorate, pfpeak;
static int rates;
static int statusbad;

/* settings */
static int page = 1;		/* 0 Applications, 1 Processes, 2 Performance */
static int interval = 1000, paused, showkern, percpu = 1;

/* ---- process columns ---- */

enum { COL_NAME, COL_PID, COL_USER, COL_CPU, COL_TIME, COL_MEM, COL_VM, COL_PRI,
       COL_STATE, COL_FAULTS, COL_IO, COL_IMAGE, NCOLS };
static struct {
    const char *title;
    int width, right, on, numeric;
} col[NCOLS] = {
    {"Process Name", 124, 0, 1, 0},
    {"PID", 74, 0, 1, 1},
    {"User", 96, 0, 1, 0},
    {"CPU", 40, 1, 1, 1},
    {"CPU Time", 70, 1, 1, 1},
    {"Mem Usage", 82, 1, 1, 1},
    {"VM Size", 70, 1, 0, 1},
    {"Pri", 30, 1, 0, 1},
    {"State", 50, 0, 1, 0},
    {"Page Faults", 80, 1, 0, 1},
    {"I/O", 64, 1, 0, 1},
    {"Image", 120, 0, 1, 0}
};
/* the widest value of each column, for its width in the font */
static const char *colsample[NCOLS] = {
    "QUEUE_MANAGER", "00000000", "AUDIT$SERVER", "100", "00:00:00", "99,999 K", "99,999 K",
    "31", "SUSPO", "9,999,999", "9,999,999", "DECW$TERMINAL"
};
static int sortcol = -1, sortdesc;
static unsigned long selpid;
static int havesel;

/* ---- applications ---- */

typedef struct {
    Window frame, client;
    char title[128];
} App;
static App apps[MAXAPPS];
static int napps;
static Window selapp;

/* ---- lists ---- */

#define MAXHASH 128

typedef struct {
    int x, y, w, h;		/* inside the border */
    int hh, rh;			/* header and row height */
    int vis, top, n, sb;	/* visible rows, first row, rows, scroll bar shown */
    int drag, dragoff;
    int cx[NCOLS + 1], cw[NCOLS + 1], cmap[NCOLS + 1], nc;
    unsigned long hash[MAXHASH];	/* each row as last painted */
    int nhash, lastn, lasttop;
} List;
static List plist, alist;

/* ---- menus ---- */

#define M_SEP 1
#define M_CHECK 2
#define M_RADIO 4
#define M_LABEL 8

enum {
    ID_NONE, ID_RUN, ID_EXIT, ID_REFRESH, ID_HIGH, ID_NORMAL, ID_LOW, ID_PAUSED,
    ID_KERNEL, ID_PERCPU, ID_ABOUT, ID_END, ID_ENDTASK, ID_SWITCH,
    ID_COL = 100, ID_PRI = 200
};

typedef struct {
    const char *label;
    int id, flags;
} MItem;

static MItem filem[] = {
    {"New Task (Run...)", ID_RUN, 0}, {"", 0, M_SEP}, {"Exit Task Manager", ID_EXIT, 0}, {0, 0, 0}
};
static MItem viewm[] = {
    {"Refresh Now", ID_REFRESH, 0}, {"", 0, M_SEP},
    {"Update Speed: High", ID_HIGH, M_RADIO}, {"Update Speed: Normal", ID_NORMAL, M_RADIO},
    {"Update Speed: Low", ID_LOW, M_RADIO}, {"Paused", ID_PAUSED, M_RADIO}, {"", 0, M_SEP},
    {"Show Kernel Times", ID_KERNEL, M_CHECK}, {"One Graph per CPU", ID_PERCPU, M_CHECK},
    {0, 0, 0}
};
static MItem colm[NCOLS + 1];
static MItem helpm[] = {
    {"About Task Manager", ID_ABOUT, 0}, {0, 0, 0}
};
static MItem ctxm[] = {
    {"End Process", ID_END, 0}, {"", 0, M_SEP}, {"Set Priority:", 0, M_LABEL},
    {"Realtime (16)", ID_PRI + 16, M_RADIO}, {"High (8)", ID_PRI + 8, M_RADIO},
    {"Above Normal (6)", ID_PRI + 6, M_RADIO}, {"Normal (4)", ID_PRI + 4, M_RADIO},
    {"Below Normal (3)", ID_PRI + 3, M_RADIO}, {"Low (2)", ID_PRI + 2, M_RADIO},
    {0, 0, 0}
};

static struct {
    const char *title;
    MItem *items;
    int x, w;
} menus[] = {
    {"File", filem, 0, 0}, {"View", viewm, 0, 0}, {"Columns", colm, 0, 0}, {"Help", helpm, 0, 0}
};
#define NMENU 4
#define M_CTX 99
#define M_NONE -1

static int menuopen = M_NONE, mhover = -1, mjust, mmoved, presx, presy, mleft;
static MItem *mitems;
static int mx, my, mw, mh;

/* ---- buttons on the page ---- */

typedef struct {
    int x, y, w, h, id, on;
} Btn;
static Btn btn[4];
static int nbtn, bpress = -1, bin;

/* ---- dialogs ---- */

enum { D_NONE, D_KILL, D_MSG, D_RUN, D_ABOUT, D_KILLAPP };
static int dlg;
static char dtitle[64];
static char dline[8][160];
static int dlines;
static char runbuf[200];
static int runlen;
static TmProc dproc;
static Window dapp;
static int dbx[3], dby, dbw, dbh, dnb, dpress = -1, ddef;
static Window dwin;
static Pixmap dpix;
static int DW, DH, dtexty, dfieldy;

/* ---- layout ---- */

static int MBH, TABY, TABH, PX, PY, PW, PH, SBY;
static int tabx[3], tabw[3];
static const char *tabname[3] = {"Applications", "Processes", "Performance"};

static void layout(void)
{
    MBH = fh + 6;
    TABY = MBH + 6;
    TABH = fh + 7;
    PX = 4;
    PY = TABY + TABH;
    PW = W - 8;
    SBY = H - (fh + 6);
    PH = SBY - 3 - PY;
}

/* ======================================================================
 * drawing
 */

static void fill(int x, int y, int w, int h, int c)
{
    if (w <= 0 || h <= 0) return;
    XSetForeground(dpy, gc, color[c]);
    XFillRectangle(dpy, dst, gc, x, y, (unsigned) w, (unsigned) h);
}

static void hline(int x, int y, int w, int c) { fill(x, y, w, 1, c); }
static void vline(int x, int y, int h, int c) { fill(x, y, 1, h, c); }

static void box(int x, int y, int w, int h, int c)
{
    hline(x, y, w, c);
    hline(x, y + h - 1, w, c);
    vline(x, y, h, c);
    vline(x + w - 1, y, h, c);
}

/* The parts of the window to copy to the screen after a sample.  The whole
   window each second is slow where the screen is slow to write, as on an
   emulated S3 card: copy the status bar, the rows that changed and the
   graphs. */
#define MAXDMG 160
static XRectangle dmg[MAXDMG];
static int ndmg;

static void damage(int x, int y, int w, int h)
{
    if (w <= 0 || h <= 0) return;
    if (ndmg < 0 || ndmg >= MAXDMG) {
	ndmg = -1;			/* too many: copy all */
	return;
    }
    dmg[ndmg].x = (short) x;
    dmg[ndmg].y = (short) y;
    dmg[ndmg].width = (unsigned short) w;
    dmg[ndmg].height = (unsigned short) h;
    ndmg++;
}

static int tw(const char *s)
{
    return XTextWidth(font, s, (int) strlen(s));
}

static void text(int x, int y, const char *s, int c)
{
    XSetForeground(dpy, gc, color[c]);
    XDrawString(dpy, dst, gc, x, y + fasc, s, (int) strlen(s));
}

/* text in w pixels, cut with "..." when longer; right-aligned if right */
static void textfit(int x, int y, int w, const char *s, int c, int right)
{
    char b[264];
    int n = (int) strlen(s), ew = tw("...");
    if (n > 255) n = 255;
    memcpy(b, s, n);
    b[n] = 0;
    if (XTextWidth(font, b, n) > w) {
	while (n > 0 && XTextWidth(font, b, n) + ew > w) n--;
	if (XTextWidth(font, b, n) + ew > w) return;
	strcpy(b + n, "...");
	n += 3;
    }
    if (right) x += w - XTextWidth(font, b, n);
    XSetForeground(dpy, gc, color[c]);
    XDrawString(dpy, dst, gc, x, y + fasc, b, n);
}

/* XUI draws what cannot be used in 50% dots */
static void dotted(int on)
{
    if (on) {
	XSetStipple(dpy, gc, grey50);
	XSetFillStyle(dpy, gc, FillStippled);
    } else
	XSetFillStyle(dpy, gc, FillSolid);
}

static void dimtext(int x, int y, const char *s)
{
    dotted(1);
    text(x, y, s, C_FG);
    dotted(0);
}

/* XUI sets the parts of a window apart with grey lines */
static void pane(int x, int y, int w, int h)
{
    box(x, y, w, h, C_BORDER);
    box(x + 1, y + 1, w - 2, h - 2, C_BORDER);
}

static void group(int x, int y, int w, int h, const char *title)
{
    int ty = y + fh / 2;
    box(x, ty, w, h - (ty - y), C_BORDER);
    fill(x + 7, y, tw(title) + 6, fh, C_BG);
    text(x + 10, y, title, C_FG);
}

/* An XUI push button: an outline with round corners and a shadow under it
   and to the right, in reverse while it is pressed.  The default button has
   a frame inside in the highlight color.  Dotted when it cannot be used. */
static void pushbutton(int x, int y, int w, int h, const char *label, int armed, int on, int def)
{
    int tx = x + (w - tw(label)) / 2, ty = y + (h - fh) / 2;
    fill(x, y, w, h, C_BG);
    if (on && armed) fill(x + 1, y + 1, w - 2, h - 2, C_FG);
    dotted(!on);
    hline(x + 1, y, w - 2, C_FG);
    hline(x + 1, y + h - 1, w - 2, C_FG);
    vline(x, y + 1, h - 2, C_FG);
    vline(x + w - 1, y + 1, h - 2, C_FG);
    fill(x + SHADOW, y + h, w, SHADOW, C_FG);
    fill(x + w, y + SHADOW, SHADOW, h, C_FG);
    dotted(0);
    if (def && on && !armed) box(x + 2, y + 2, w - 4, h - 4, C_HL);
    if (!on)
	dimtext(tx, ty, label);
    else
	text(tx, ty, label, armed ? C_BG : C_FG);
}

static void addbtn(int x, int y, int w, int h, const char *label, int id, int on)
{
    Btn *b = &btn[nbtn++];
    b->x = x; b->y = y; b->w = w; b->h = h; b->id = id; b->on = on;
    pushbutton(x, y, w, h, label, bpress == nbtn - 1 && bin && on, on, 0);
}

static void fmtnum(unsigned long v, char *out)
{
    char t[32];
    int n, i, j = 0;
    sprintf(t, "%lu", v);
    n = (int) strlen(t);
    for (i = 0; i < n; i++) {
	out[j++] = t[i];
	if (n - 1 - i > 0 && (n - 1 - i) % 3 == 0) out[j++] = ',';
    }
    out[j] = 0;
}

/* XUI's hollow scroll arrow, up or down, centered on cx, cy */
static void xarrow(int cx, int cy, int down)
{
    static const short ax[8] = {0, 6, 3, 3, -3, -3, -6, 0};
    static const short ay[8] = {-6, 0, 0, 5, 5, 0, 0, -6};
    XPoint p[8];
    int i;
    for (i = 0; i < 8; i++) {
	p[i].x = (short) (cx + ax[i]);
	p[i].y = (short) (cy + (down ? -ay[i] : ay[i]));
    }
    XSetForeground(dpy, gc, color[C_FG]);
    XDrawLines(dpy, dst, gc, p, 8, CoordModeOrigin);
}

/* ======================================================================
 * sampling
 */

static int pidcmp(const TmProc *a, const TmProc *b)
{
    if (a->idle != b->idle) return a->idle ? -1 : 1;
    return a->pid < b->pid ? -1 : (a->pid > b->pid);
}

static int rowcmp(const void *va, const void *vb)
{
    const Row *a = (const Row *) va, *b = (const Row *) vb;
    int r = 0;
    unsigned long x = 0, y = 0;
    const char *s = 0, *t = 0;
    if (sortcol < 0) return pidcmp(&a->p, &b->p);
    switch (sortcol) {
    case COL_NAME: s = a->p.name; t = b->p.name; break;
    case COL_USER: s = a->p.user; t = b->p.user; break;
    case COL_STATE: s = tm_state_name(a->p.state); t = tm_state_name(b->p.state); break;
    case COL_IMAGE: s = a->p.image; t = b->p.image; break;
    case COL_PID: x = a->p.pid; y = b->p.pid; break;
    case COL_CPU: x = (unsigned long) (a->pct + 1); y = (unsigned long) (b->pct + 1); break;
    case COL_TIME: x = a->p.cpu; y = b->p.cpu; break;
    case COL_MEM: x = a->p.ws; y = b->p.ws; break;
    case COL_VM: x = a->p.vm; y = b->p.vm; break;
    case COL_PRI: x = (unsigned long) a->p.pri; y = (unsigned long) b->p.pri; break;
    case COL_FAULTS: x = a->p.faults; y = b->p.faults; break;
    case COL_IO: x = a->p.io; y = b->p.io; break;
    }
    if (s) r = strcmp(s, t);
    else r = x < y ? -1 : (x > y);
    if (r == 0) r = pidcmp(&a->p, &b->p);
    return sortdesc ? -r : r;
}

static void sortrows(void)
{
    if (nrows > 1) qsort(rows, (size_t) nrows, sizeof(Row), rowcmp);
}

static void push(int *h, int v)
{
    h[histpos] = v;
}

static void scanapps(void);

static void update(void)
{
    TmSample s;
    unsigned long now = tm_now(), dms, dtot = 0, dbusy = 0, dkern = 0, t, b, k;
    int i, j, hint = 0, n;
    Row *nr;
    TmProc *p, *q;
    unsigned long inuse;

    if (tm_sample(&s) != 0) {
	statusbad = 1;
	return;
    }
    statusbad = 0;
    dms = now - lastms;
    if (dms == 0) dms = 1;

    n = s.nproc;
    nr = (Row *) malloc((size_t) (n + 1) * sizeof(Row));
    if (!nr) {
	free(s.proc);
	return;
    }

    if (havecur && s.cpuvalid && cur.cpuvalid && s.ncpu == cur.ncpu) {
	for (i = 0; i < s.ncpu; i++) {
	    t = s.total[i] - cur.total[i];
	    b = s.busy[i] - cur.busy[i];
	    k = s.kern[i] - cur.kern[i];
	    dtot += t; dbusy += b; dkern += k;
	    cpuhc[i][histpos] = t ? (int) ((b * 100 + t / 2) / t) : 0;
	    kernhc[i][histpos] = t ? (int) ((k * 100 + t / 2) / t) : 0;
	}
    }

    for (i = 0; i < n; i++) {
	p = &s.proc[i];
	nr[i].p = *p;
	nr[i].pct = -1;
	if (!havecur || p->partial) continue;
	q = 0;
	if (hint < cur.nproc && cur.proc[hint].pid == p->pid && cur.proc[hint].idle == p->idle)
	    q = &cur.proc[hint];
	else
	    for (j = 0; j < cur.nproc; j++)
		if (cur.proc[j].pid == p->pid && cur.proc[j].idle == p->idle) {
		    q = &cur.proc[j];
		    hint = j;
		    break;
		}
	hint++;
	if (!q || q->partial) continue;
	t = dtot ? dtot : dms / 10 * (unsigned long) (s.ncpu ? s.ncpu : 1);
	if (t == 0) t = 1;
	b = p->cpu >= q->cpu ? p->cpu - q->cpu : 0;
	nr[i].pct = (int) ((b * 100 + t / 2) / t);
	if (nr[i].pct > 99) nr[i].pct = 99;
    }

    if (havecur) {
	if (dtot) {
	    cpupct = (int) ((dbusy * 100 + dtot / 2) / dtot);
	    kernpct = (int) ((dkern * 100 + dtot / 2) / dtot);
	} else {
	    /* no CPU counters: the processes' CPU time over the wall time */
	    b = 0;
	    for (i = 0; i < n; i++)
		if (nr[i].pct > 0 && !nr[i].p.idle) b += (unsigned long) nr[i].pct;
	    cpupct = b > 100 ? 100 : (int) b;
	    kernpct = -1;
	}
	cpuh[histpos] = cpupct;
	kernh[histpos] = kernpct < 0 ? 0 : kernpct;
	/* the counters can drop when they are process sums and a process ends */
	faultrate = s.faults >= cur.faults ? (s.faults - cur.faults) * 1000 / dms : 0;
	t = s.dirio + s.bufio;
	b = cur.dirio + cur.bufio;
	iorate = t >= b ? (t - b) * 1000 / dms : 0;
	rates = 1;
    }
    inuse = s.memtotal > s.memfree + s.memmod ? s.memtotal - s.memfree - s.memmod : 0;
    push(memh, s.memvalid && s.memtotal ? (int) (inuse * 100 / s.memtotal) : -1);
    if (havecur) {
	histpos = (histpos + 1) % HISTORY;
	if (histn < HISTORY) histn++;
	serial++;
    }
    if (s.pftotal - s.pffree > pfpeak) pfpeak = s.pftotal - s.pffree;
    ncpu = s.ncpu > 0 ? s.ncpu : 1;

    if (havecur) free(cur.proc);
    cur = s;
    havecur = 1;
    lastms = now;
    free(rows);
    rows = nr;
    nrows = n;
    sortrows();
    /* the window list costs the server a round trip a window: read it again
       when windows come, go or change, and every 5 samples for new titles */
    if (page == 0 && (appsdirty || ++appsage >= 5)) scanapps();
    if (!dirty) dirty = 2;
}

/* ======================================================================
 * applications: the top-level windows on the display
 */

static int xerror(Display *d, XErrorEvent *e)
{
    (void) d; (void) e;
    return 0;			/* windows go away while we look at them */
}

/* The named windows under w, down to levels.  A window manager puts each
   program's window in a frame, some levels down: frame is the top one. */
static int dumptree;

static void findapps(Window w, Window frame, int levels, int indent)
{
    char *name = 0;
    Window r, p, *ch = 0;
    unsigned int n = 0, i;
    XWindowAttributes a;
    int big;

    if (!XGetWindowAttributes(dpy, w, &a)) return;
    if (debug)
	printf("%*s%lx %dx%d+%d+%d map %d or %d", indent * 2, "", (unsigned long) w,
	       a.width, a.height, a.x, a.y, a.map_state, a.override_redirect);
    if (a.map_state != IsViewable || a.override_redirect) {
	if (debug) printf("\n");
	return;
    }
    if (XFetchName(dpy, w, &name) && name) {
	XClassHint ch;
	int wm = 0;
	ch.res_name = ch.res_class = 0;
	if (XGetClassHint(dpy, w, &ch)) {
	    /* the window manager's own windows, such as the CDE front panel */
	    wm = ch.res_class && (strcmp(ch.res_class, "Dtwm") == 0 || strcmp(ch.res_class, "Mwm") == 0);
	    if (debug) printf(" class %s/%s", ch.res_name ? ch.res_name : "", ch.res_class ? ch.res_class : "");
	    if (ch.res_name) XFree(ch.res_name);
	    if (ch.res_class) XFree(ch.res_class);
	}
	if (debug) printf(" \"%s\"\n", name);
	if (name[0] && napps < MAXAPPS && w != win && !wm) {
	    apps[napps].frame = frame;
	    apps[napps].client = w;
	    strncpy(apps[napps].title, name, sizeof apps[napps].title - 1);
	    apps[napps].title[sizeof apps[napps].title - 1] = 0;
	    napps++;
	}
	XFree(name);
	return;
    }
    if (debug) printf("\n");
    if (levels <= 0) return;
    if (!XQueryTree(dpy, w, &r, &p, &ch, &n)) return;
    /* under a window that covers the screen, each child is a frame */
    big = a.width >= DisplayWidth(dpy, DefaultScreen(dpy)) &&
	a.height >= DisplayHeight(dpy, DefaultScreen(dpy));
    for (i = 0; i < n; i++) findapps(ch[i], big ? ch[i] : frame, levels - 1, indent + 1);
    if (ch) XFree((char *) ch);
}

static void scanapps(void)
{
    Window r, p, *ch = 0, *vch = 0;
    unsigned int n = 0, i, vn = 0, j;
    XWindowAttributes a;
    static int dumped;

    napps = 0;
    appsdirty = 0;
    appsage = 0;
    if (!XQueryTree(dpy, root, &r, &p, &ch, &n)) return;
    dumptree = debug && !dumped;
    for (i = 0; i < n; i++) {
	/* The DECwindows (XUI) window manager puts the frames in a window
	   that covers the screen, a virtual root: look in there. */
	if (XGetWindowAttributes(dpy, ch[i], &a) && a.override_redirect &&
	    a.map_state == IsViewable && a.width >= DisplayWidth(dpy, DefaultScreen(dpy)) &&
	    a.height >= DisplayHeight(dpy, DefaultScreen(dpy)) &&
	    XQueryTree(dpy, ch[i], &r, &p, &vch, &vn)) {
	    if (dumptree) printf("%lx: virtual root\n", (unsigned long) ch[i]);
	    if (ch[i] != vroot) {
		vroot = ch[i];
		XSelectInput(dpy, vroot, SubstructureNotifyMask);
	    }
	    for (j = 0; j < vn; j++) findapps(vch[j], vch[j], 5, 1);
	    if (vch) XFree((char *) vch);
	    vch = 0;
	} else
	    findapps(ch[i], ch[i], 5, 0);
    }
    if (dumptree) fflush(stdout);
    dumped = 1;
    if (ch) XFree((char *) ch);
}

static int appsel(void)
{
    int i;
    for (i = 0; i < napps; i++)
	if (apps[i].client == selapp) return i;
    return -1;
}

static int candelete(Window w)
{
    Atom type;
    int fmt, ok = 0;
    unsigned long n = 0, after, i;
    unsigned char *data = 0;
    if (XGetWindowProperty(dpy, w, a_protocols, 0L, 32L, False, XA_ATOM, &type, &fmt, &n,
			   &after, &data) == Success && data) {
	if (type == XA_ATOM && fmt == 32)
	    for (i = 0; i < n; i++)
		if (((Atom *) data)[i] == a_delete) ok = 1;
	XFree((char *) data);
    }
    return ok;
}

/* ======================================================================
 * lists
 */

static void listgeom(List *l, int x, int y, int w, int h, int n)
{
    l->x = x + 2;
    l->y = y + 2;
    l->w = w - 4;
    l->h = h - 4;
    l->hh = fh + 4;
    l->rh = fh + 1;
    l->n = n;
    l->vis = (l->h - l->hh) / l->rh;
    if (l->vis < 1) l->vis = 1;
    l->sb = n > l->vis;
    if (l->top > n - l->vis) l->top = n - l->vis;
    if (l->top < 0) l->top = 0;
}

static void listcols(List *l)
{
    int i, x = l->x, right = l->x + l->w - (l->sb ? SBW : 0);
    for (i = 0; i < l->nc; i++) {
	l->cx[i] = x;
	if (i == l->nc - 1 && x + l->cw[i] < right) l->cw[i] = right - x;
	x += l->cw[i];
    }
}

typedef void (*CellFn)(int row, int c, char *buf);

static void drawlist(List *l, const char **titles, const int *right, int sel, CellFn cell)
{
    int i, c, y, x, w, right2 = l->x + l->w - (l->sb ? SBW : 0);
    char buf[200];
    int th, ty, trk, cx, fg;

    pane(l->x - 2, l->y - 2, l->w + 4, l->h + 4);
    fill(l->x, l->y, l->w, l->h, C_BG);
    for (c = 0; c < l->nc; c++) {
	x = l->cx[c];
	w = l->cw[c];
	if (x >= right2) break;
	if (x + w > right2) w = right2 - x;
	textfit(x + 5, l->y + 1, w - 10, titles[c], C_FG, 0);
	if (x + w < right2) vline(x + w - 1, l->y + 2, l->hh - 5, C_BORDER);
    }
    hline(l->x, l->y + l->hh - 2, right2 - l->x, C_FG);
    for (i = 0; i < l->vis && l->top + i < l->n; i++) {
	unsigned long h = l->top + i == sel ? 1 : 0;
	char *q;
	y = l->y + l->hh + i * l->rh;
	fg = C_FG;
	if (l->top + i == sel) {
	    /* XUI shows the selection in reverse */
	    fill(l->x, y, right2 - l->x, l->rh, C_FG);
	    fg = C_BG;
	}
	for (c = 0; c < l->nc; c++) {
	    x = l->cx[c];
	    w = l->cw[c];
	    if (x >= right2) break;
	    if (x + w > right2) w = right2 - x;
	    cell(l->top + i, c, buf);
	    textfit(x + 5, y, w - 10, buf, fg, right[c]);
	    for (q = buf; *q; q++) h = h * 31 + (unsigned char) *q;
	    h = h * 31 + 1;
	}
	if (i >= MAXHASH || i >= l->nhash || l->hash[i] != h) damage(l->x, y, right2 - l->x, l->rh);
	if (i < MAXHASH) l->hash[i] = h;
    }
    /* rows that are gone */
    if (i < l->nhash) {
	y = l->y + l->hh + i * l->rh;
	damage(l->x, y, right2 - l->x, l->y + l->h - y);
    }
    l->nhash = i;
    if (l->sb && (l->n != l->lastn || l->top != l->lasttop))
	damage(l->x + l->w - SBW, l->y, SBW, l->h);
    l->lastn = l->n;
    l->lasttop = l->top;
    if (l->sb) {
	/* XUI scroll bar: hollow arrows, a channel and a box in it */
	x = l->x + l->w - SBW;
	fill(x, l->y, SBW, l->h, C_BG);
	vline(x, l->y, l->h, C_BORDER);
	vline(x + 1, l->y, l->h, C_BORDER);
	cx = x + 10;
	xarrow(cx, l->y + 8, 0);
	xarrow(cx, l->y + l->h - 9, 1);
	trk = l->h - 32;
	th = trk * l->vis / l->n;
	if (th < 10) th = 10;
	ty = l->y + 16 + (l->n > l->vis ? (trk - th) * l->top / (l->n - l->vis) : 0);
	vline(cx - 5, l->y + 16, trk, C_FG);
	vline(cx + 5, l->y + 16, trk, C_FG);
	fill(cx - 5, ty, 11, th, C_BG);
	box(cx - 5, ty, 11, th, C_FG);
	hline(cx - 5, ty + 1, 11, C_FG);
    }
}

static void scrollto(List *l, int top)
{
    if (top > l->n - l->vis) top = l->n - l->vis;
    if (top < 0) top = 0;
    if (top != l->top) {
	l->top = top;
	dirty = 1;
    }
}

/* row under the point, -1 none, -2 header (column in *cp), -3 scroll bar */
static int listhit(List *l, int px, int py, int *cp)
{
    int c, right = l->x + l->w - (l->sb ? SBW : 0);
    if (px < l->x || px >= l->x + l->w || py < l->y || py >= l->y + l->h) return -1;
    if (l->sb && px >= right) return -3;
    if (py < l->y + l->hh) {
	for (c = 0; c < l->nc; c++)
	    if (px >= l->cx[c] && px < l->cx[c] + l->cw[c]) {
		if (cp) *cp = c;
		return -2;
	    }
	return -1;
    }
    c = l->top + (py - l->y - l->hh) / l->rh;
    return c < l->n ? c : -1;
}

static void sbpress(List *l, int py)
{
    int trk = l->h - 32, th, ty;
    th = trk * l->vis / l->n;
    if (th < 10) th = 10;
    ty = l->y + 16 + (l->n > l->vis ? (trk - th) * l->top / (l->n - l->vis) : 0);
    if (py < l->y + 16) scrollto(l, l->top - 1);
    else if (py >= l->y + l->h - 16) scrollto(l, l->top + 1);
    else if (py < ty) scrollto(l, l->top - l->vis);
    else if (py >= ty + th) scrollto(l, l->top + l->vis);
    else {
	l->drag = 1;
	l->dragoff = py - ty;
    }
}

static void sbdrag(List *l, int py)
{
    int trk = l->h - 32, th;
    th = trk * l->vis / l->n;
    if (th < 10) th = 10;
    if (trk - th > 0) scrollto(l, (py - l->dragoff - l->y - 16) * (l->n - l->vis) / (trk - th));
}

static void ensurevis(List *l, int row)
{
    if (row < 0) return;
    if (row < l->top) scrollto(l, row);
    else if (row >= l->top + l->vis) scrollto(l, row - l->vis + 1);
}

/* ======================================================================
 * pages
 */

static int selrow(void)
{
    int i;
    if (!havesel) return -1;
    for (i = 0; i < nrows; i++)
	if (rows[i].p.pid == selpid) return i;
    return -1;
}

static int killable(int r)
{
    if (r < 0) return 0;
    if (rows[r].p.idle || rows[r].p.pid == tm_self()) return 0;
    if (strcmp(rows[r].p.name, "SWAPPER") == 0) return 0;
    return 1;
}

static void proccell(int r, int c, char *b)
{
    Row *w = &rows[r];
    TmProc *p = &w->p;
    unsigned long s;
    b[0] = 0;
    switch (plist.cmap[c]) {
    case COL_NAME: strcpy(b, p->name); break;
    case COL_PID: if (!p->idle) sprintf(b, "%08lX", p->pid); break;
    case COL_USER: strcpy(b, p->user); break;
    case COL_CPU: if (w->pct >= 0) sprintf(b, "%02d", w->pct); break;
    case COL_TIME:
	if (p->partial) break;
	s = p->cpu / 100;
	sprintf(b, "%lu:%02lu:%02lu", s / 3600, s / 60 % 60, s % 60);
	break;
    case COL_MEM: if (!p->partial && !p->idle) { fmtnum(p->ws, b); strcat(b, " K"); } break;
    case COL_VM: if (!p->partial && !p->idle) { fmtnum(p->vm, b); strcat(b, " K"); } break;
    case COL_PRI: if (!p->idle) sprintf(b, "%d", p->pri); break;
    case COL_STATE: strcpy(b, tm_state_name(p->state)); break;
    case COL_FAULTS: if (!p->partial && !p->idle) fmtnum(p->faults, b); break;
    case COL_IO: if (!p->partial && !p->idle) fmtnum(p->io, b); break;
    case COL_IMAGE: strcpy(b, p->image); break;
    }
}

static void procpage(void)
{
    int i, bw, bh = fh + 10, by;
    const char *titles[NCOLS];
    int right[NCOLS];
    plist.nc = 0;
    for (i = 0; i < NCOLS; i++) {
	if (!col[i].on) continue;
	plist.cmap[plist.nc] = i;
	plist.cw[plist.nc] = col[i].width;
	titles[plist.nc] = col[i].title;
	right[plist.nc] = col[i].right;
	plist.nc++;
    }
    by = PY + PH - 10 - SHADOW - bh;
    listgeom(&plist, PX + 10, PY + 10, PW - 20, by - 10 - (PY + 10), nrows);
    listcols(&plist);
    drawlist(&plist, titles, right, selrow(), proccell);
    bw = tw("End Process") + 24;
    addbtn(PX + PW - 10 - SHADOW - bw, by, bw, bh, "End Process", ID_END, killable(selrow()));
}

static void appcell(int r, int c, char *b)
{
    strcpy(b, c == 0 ? apps[r].title : "Running");
}

static void apppage(void)
{
    static const char *titles[2] = {"Task", "Status"};
    static const int right[2] = {0, 0};
    int bh = fh + 10, by = PY + PH - 10 - SHADOW - bh, x, w, s;
    alist.nc = 2;
    alist.cw[0] = PW - 20 - 4 - 90;
    alist.cw[1] = 90;
    listgeom(&alist, PX + 10, PY + 10, PW - 20, by - 10 - (PY + 10), napps);
    alist.cw[0] = alist.w - (alist.sb ? SBW : 0) - 90;
    listcols(&alist);
    s = appsel();
    drawlist(&alist, titles, right, s, appcell);
    x = PX + PW - 10 - SHADOW;
    w = tw("New Task...") + 24;
    x -= w;
    addbtn(x, by, w, bh, "New Task...", ID_RUN, 1);
    w = tw("Switch To") + 24;
    x -= w + 10 + SHADOW;
    addbtn(x, by, w, bh, "Switch To", ID_SWITCH, s >= 0);
    w = tw("End Task") + 24;
    x -= w + 10 + SHADOW;
    addbtn(x, by, w, bh, "End Task", ID_ENDTASK, s >= 0);
}

static void graph(int x, int y, int w, int h, int *hist, int *khist)
{
    int i, idx, step = 12, off, n;
    XPoint pt[HISTORY];
    if (w < 4 || h < 4) return;
    fill(x, y, w, h, C_BLACK);
    off = (int) ((serial * (unsigned long) (w - 1) / (HISTORY - 1)) % (unsigned long) step);
    for (i = x + w - 1 - off; i >= x; i -= step) vline(i, y, h, C_DKGREEN);
    for (i = y + h - 1; i >= y; i -= step) hline(x, i, w, C_DKGREEN);
    for (n = 0; n < 2; n++) {
	int *hh = n ? khist : hist, k = 0;
	if (!hh) continue;
	for (i = 0; i < histn; i++) {
	    idx = (histpos - histn + i + HISTORY) % HISTORY;
	    if (hh[idx] < 0) continue;
	    pt[k].x = (short) (x + (HISTORY - histn + i) * (w - 1) / (HISTORY - 1));
	    pt[k].y = (short) (y + h - 1 - hh[idx] * (h - 1) / 100);
	    k++;
	}
	XSetForeground(dpy, gc, color[n ? C_HL : C_GREEN]);
	if (k > 1) XDrawLines(dpy, dst, gc, pt, k, CoordModeOrigin);
	else if (k == 1) XDrawPoint(dpy, dst, gc, pt[0].x, pt[0].y);
    }
}

static void cpugraphs(int x, int y, int w, int h)
{
    int cols, rws, i, l, t, r, b;
    char lab[8];
    if (!percpu || ncpu < 2) {
	graph(x, y, w, h, cpuh, showkern ? kernh : 0);
	return;
    }
    cols = ncpu > 8 ? 8 : ncpu;
    while (cols > 1 && w / cols < 28) cols--;
    rws = (ncpu + cols - 1) / cols;
    for (i = 0; i < ncpu; i++) {
	l = x + (i % cols) * w / cols;
	r = x + (i % cols + 1) * w / cols - 4;
	t = y + (i / cols) * h / rws;
	b = y + (i / cols + 1) * h / rws - 4;
	graph(l, t, r - l, b - t, cpuhc[i], showkern ? kernhc[i] : 0);
	sprintf(lab, "%d", cur.cpuid[i]);
	if (b - t > fh && r - l > 16) text(l + 3, t + 1, lab, C_GREEN);
    }
}

static void meter(int x, int y, int w, int h, int mem)
{
    int level, rws, r, cy, bw;
    char lab[40], num[32];
    unsigned long inuse;
    fill(x, y, w, h, C_BLACK);
    inuse = cur.memtotal > cur.memfree + cur.memmod ? cur.memtotal - cur.memfree - cur.memmod : 0;
    if (mem) level = havecur && cur.memvalid && cur.memtotal ? (int) (inuse * 100 / cur.memtotal) : -1;
    else level = cpupct;
    rws = (h - fh - 10) / 3;
    if (rws < 1) rws = 1;
    bw = w / 4;
    for (r = 0; r < rws; r++) {
	cy = y + h - fh - 8 - r * 3;
	fill(x + w / 2 - bw - 1, cy, bw, 2, level >= 0 && r * 100 / rws < level ? C_GREEN : C_DKGREEN);
	fill(x + w / 2 + 1, cy, bw, 2, level >= 0 && r * 100 / rws < level ? C_GREEN : C_DKGREEN);
    }
    if (level < 0) strcpy(lab, "--");
    else if (mem) { fmtnum(inuse, num); sprintf(lab, "%sK", num); }
    else sprintf(lab, "%d %%", level);
    text(x + (w - tw(lab)) / 2, y + h - fh - 3, lab, C_GREEN);
}

static void numrow(int x, int y, int w, const char *label, unsigned long v, int valid)
{
    char b[32];
    text(x, y, label, C_FG);
    if (valid) fmtnum(v, b);
    else strcpy(b, "--");
    text(x + w - tw(b), y, b, C_FG);
}

static void perfpage(void)
{
    int gap = 10, mw = 100, x0 = PX + 8, y0 = PY + 8, w0 = PW - 16, h0 = PH - 14;
    int boxh, rowh, gx, gw, ly, cw, rs = fh + 3, ins = fh + 4, mv;
    unsigned long inuse;
    mv = havecur && cur.memvalid;
    boxh = 3 * rs + fh + 10;
    rowh = (h0 - 2 * (boxh + 6) - 6) / 2;
    if (rowh < 60) rowh = 60;
    gx = x0 + mw + gap;
    gw = x0 + w0 - gx;
    group(x0, y0, mw, rowh, "CPU Usage");
    group(gx, y0, gw, rowh, "CPU Usage History");
    box(x0 + 9, y0 + ins - 1, mw - 18, rowh - ins - 7, C_FG);
    meter(x0 + 10, y0 + ins, mw - 20, rowh - ins - 9, 0);
    box(gx + 9, y0 + ins - 1, gw - 18, rowh - ins - 7, C_FG);
    cpugraphs(gx + 10, y0 + ins, gw - 20, rowh - ins - 9);
    y0 += rowh + 6;
    group(x0, y0, mw, rowh, "MEM Usage");
    group(gx, y0, gw, rowh, "Memory Usage History");
    box(x0 + 9, y0 + ins - 1, mw - 18, rowh - ins - 7, C_FG);
    meter(x0 + 10, y0 + ins, mw - 20, rowh - ins - 9, 1);
    box(gx + 9, y0 + ins - 1, gw - 18, rowh - ins - 7, C_FG);
    graph(gx + 10, y0 + ins, gw - 20, rowh - ins - 9, memh, 0);
    ly = y0 + rowh + 6;
    cw = (w0 - gap) / 2;
    inuse = cur.memtotal > cur.memfree + cur.memmod ? cur.memtotal - cur.memfree - cur.memmod : 0;
    group(x0, ly, cw, boxh, "Totals");
    numrow(x0 + 10, ly + ins, cw - 20, "Processes", (unsigned long) nrows, havecur);
    numrow(x0 + 10, ly + ins + rs, cw - 20, "Page Faults/s", faultrate, rates);
    numrow(x0 + 10, ly + ins + 2 * rs, cw - 20, "I/O/s", iorate, rates);
    group(x0 + cw + gap, ly, cw, boxh, "Physical Memory (K)");
    numrow(x0 + cw + gap + 10, ly + ins, cw - 20, "Total", cur.memtotal, mv);
    numrow(x0 + cw + gap + 10, ly + ins + rs, cw - 20, "Available", cur.memfree, mv);
    numrow(x0 + cw + gap + 10, ly + ins + 2 * rs, cw - 20, "Modified", cur.memmod, mv);
    ly += boxh + 6;
    group(x0, ly, cw, boxh, "Page File (K)");
    numrow(x0 + 10, ly + ins, cw - 20, "Total", cur.pftotal, havecur);
    numrow(x0 + 10, ly + ins + rs, cw - 20, "In Use", cur.pftotal - cur.pffree, havecur);
    numrow(x0 + 10, ly + ins + 2 * rs, cw - 20, "Peak", pfpeak, havecur);
    group(x0 + cw + gap, ly, cw, boxh, "Pool Size (K)");
    numrow(x0 + cw + gap + 10, ly + ins, cw - 20, "Total", cur.paged + cur.nonpaged, havecur);
    numrow(x0 + cw + gap + 10, ly + ins + rs, cw - 20, "Paged", cur.paged, havecur);
    numrow(x0 + cw + gap + 10, ly + ins + 2 * rs, cw - 20, "Nonpaged", cur.nonpaged, havecur);
    (void) inuse;
}

static void statusbar(void)
{
    char a[64], b[64], c[96], n1[32], n2[32];
    int w1, w2;
    unsigned long inuse;
    hline(0, SBY - 2, W, C_BORDER);
    hline(0, SBY - 1, W, C_BORDER);
    if (statusbad) {
	textfit(6, SBY + 2, W - 12, "Statistics unavailable", C_FG, 0);
	return;
    }
    sprintf(a, "Processes: %d", nrows);
    if (cpupct >= 0) sprintf(b, "CPU Usage: %d%%", cpupct);
    else strcpy(b, "CPU Usage: --");
    inuse = cur.memtotal > cur.memfree + cur.memmod ? cur.memtotal - cur.memfree - cur.memmod : 0;
    fmtnum(inuse, n1);
    fmtnum(cur.memtotal, n2);
    if (havecur && cur.memvalid) sprintf(c, "Mem Usage: %sK / %sK", n1, n2);
    else strcpy(c, "Mem Usage: --");
    if (paused) strcpy(a, "Paused");
    w1 = W / 4;
    w2 = W / 4;
    textfit(6, SBY + 2, w1 - 12, a, C_FG, 0);
    vline(w1, SBY, fh + 6, C_BORDER);
    textfit(w1 + 6, SBY + 2, w2 - 12, b, C_FG, 0);
    vline(w1 + w2, SBY, fh + 6, C_BORDER);
    textfit(w1 + w2 + 6, SBY + 2, W - w1 - w2 - 12, c, C_FG, 0);
}

/* XUI has no tabs: flat ones, outlined like its other controls */
static void tabs(void)
{
    int i, x = PX + 4, w, y;
    box(PX, PY, PW, PH, C_FG);
    for (i = 0; i < 3; i++) {
	w = tw(tabname[i]) + 18;
	y = i == page ? TABY - 2 : TABY;
	fill(x, y, w, PY - y, C_BG);
	hline(x + 1, y, w - 2, C_FG);
	vline(x, y + 1, PY - y, C_FG);
	vline(x + w - 1, y + 1, PY - y, C_FG);
	if (i == page) fill(x + 1, PY, w - 2, 1, C_BG);
	text(x + 9, y + (PY - y - fh) / 2 + 1, tabname[i], C_FG);
	tabx[i] = x;
	tabw[i] = w;
	x += w + 2;
    }
}

static int checked(int id)
{
    if (id == ID_HIGH) return !paused && interval == 500;
    if (id == ID_NORMAL) return !paused && interval == 1000;
    if (id == ID_LOW) return !paused && interval == 2000;
    if (id == ID_PAUSED) return paused;
    if (id == ID_KERNEL) return showkern;
    if (id == ID_PERCPU) return percpu;
    if (id >= ID_COL && id < ID_COL + NCOLS) return col[id - ID_COL].on;
    if (id >= ID_PRI && id < ID_PRI + 32) {
	int r = selrow();
	return r >= 0 && rows[r].p.prib == id - ID_PRI;
    }
    return 0;
}

static int itemon(MItem *it)
{
    if (it->flags & (M_SEP | M_LABEL)) return 0;
    if (it->id == ID_END || (it->id >= ID_PRI && it->id < ID_PRI + 32)) return killable(selrow());
    return 1;
}

static int itemh(MItem *it)
{
    return (it->flags & M_SEP) ? 7 : fh + 5;
}

static void menubar(void)
{
    int i, x = 4, ty = (MBH - 1 - fh) / 2;
    fill(0, 0, W, MBH, C_BG);
    for (i = 0; i < NMENU; i++) {
	menus[i].x = x;
	menus[i].w = tw(menus[i].title) + 14;
	if (menuopen == i) {
	    /* XUI shows the open menu's title in reverse */
	    fill(x, 1, menus[i].w, MBH - 3, C_FG);
	    text(x + 7, ty, menus[i].title, C_BG);
	} else
	    text(x + 7, ty, menus[i].title, C_FG);
	x += menus[i].w;
    }
    hline(0, MBH - 1, W, C_FG);
}

static void openmenu(int m, int x, int y)
{
    int i, w = 0, toggles = 0;
    menuopen = m;
    mitems = m == M_CTX ? ctxm : menus[m].items;
    mh = 4;
    for (i = 0; mitems[i].label; i++) {
	if (tw(mitems[i].label) > w) w = tw(mitems[i].label);
	if (mitems[i].flags & (M_CHECK | M_RADIO)) toggles = 1;
	mh += itemh(&mitems[i]);
    }
    mleft = toggles ? 26 : 12;
    mw = w + mleft + 14;
    if (m == M_CTX) {
	/* below and right of the pointer; above or left when it does not fit */
	mx = x + mw > W ? x - mw : x;
	my = y + mh > H ? y - mh : y;
    } else {
	mx = menus[m].x;
	my = MBH - 1;
    }
    if (mx + mw > W) mx = W - mw;
    if (my + mh > H) my = H - mh;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    mhover = -1;
    mmoved = 0;
    dirty = 1;
}

static void closemenu(void)
{
    menuopen = M_NONE;
    mjust = 0;
    mhover = -1;
    dirty = 1;
}

static int menuitemat(int x, int y)
{
    int i, yy = my + 2;
    if (x < mx || x >= mx + mw || y < my || y >= my + mh) return -1;
    for (i = 0; mitems[i].label; i++) {
	if (y >= yy && y < yy + itemh(&mitems[i])) return i;
	yy += itemh(&mitems[i]);
    }
    return -1;
}

/* An XUI pulldown: an outlined box; a frame around the item under the
   pointer; toggles as squares, filled when on. */
static void drawmenu(void)
{
    int i, y = my + 2, h, on, iy;
    fill(mx, my, mw, mh, C_BG);
    box(mx, my, mw, mh, C_FG);
    for (i = 0; mitems[i].label; i++) {
	h = itemh(&mitems[i]);
	if (mitems[i].flags & M_SEP) {
	    hline(mx + 4, y + 3, mw - 8, C_FG);
	    y += h;
	    continue;
	}
	on = itemon(&mitems[i]);
	if (i == mhover && on) box(mx + 3, y, mw - 6, h, C_FG);
	if (on || (mitems[i].flags & M_LABEL))
	    text(mx + mleft, y + 2, mitems[i].label, C_FG);
	else
	    dimtext(mx + mleft, y + 2, mitems[i].label);
	if (mitems[i].flags & (M_CHECK | M_RADIO)) {
	    iy = y + (h - 9) / 2;
	    dotted(!on);
	    box(mx + 10, iy, 9, 9, C_FG);
	    if (checked(mitems[i].id)) fill(mx + 12, iy + 2, 5, 5, C_FG);
	    dotted(0);
	}
	y += h;
    }
}

/* ---- dialogs: XUI message boxes, windows of their own ---- */

static void wrap(const char *s, int maxw)
{
    char word[160], line[160];
    int i = 0, j;
    line[0] = 0;
    while (s[i] && dlines < 8) {
	while (s[i] == ' ') i++;
	if (s[i] == '\n') { strcpy(dline[dlines++], line); line[0] = 0; i++; continue; }
	for (j = 0; s[i] && s[i] != ' ' && s[i] != '\n' && j < 150; ) word[j++] = s[i++];
	word[j] = 0;
	if (!j) break;
	if (line[0] && tw(line) + tw(" ") + tw(word) > maxw) {
	    strcpy(dline[dlines++], line);
	    line[0] = 0;
	}
	if (dlines >= 8) break;
	if (line[0] && strlen(line) + strlen(word) < 150) strcat(line, " ");
	if (strlen(line) + strlen(word) < 159) strcat(line, word);
    }
    if (line[0] && dlines < 8) strcpy(dline[dlines++], line);
}

static const char *dbtnlabel(int i)
{
    switch (dlg) {
    case D_KILL: return i == 0 ? "Yes" : "No";
    case D_KILLAPP: return i == 0 ? "End Task" : "Cancel";
    case D_RUN: return i == 0 ? "OK" : "Cancel";
    }
    return "OK";
}

static void dlglayout(void)
{
    int i, bw = 0, tot;
    DW = 300;
    for (i = 0; i < dlines; i++)
	if (tw(dline[i]) + 40 > DW) DW = tw(dline[i]) + 40;
    if (tw(dtitle) + 80 > DW) DW = tw(dtitle) + 80;
    dnb = (dlg == D_MSG || dlg == D_ABOUT) ? 1 : 2;
    dtexty = 16;
    DH = dtexty + dlines * (fh + 2);
    if (dlg == D_RUN) {
	dfieldy = DH + 10;
	DH = dfieldy + fh + 4;
    }
    DH += 20;
    for (i = 0; i < dnb; i++)
	if (tw(dbtnlabel(i)) + 24 > bw) bw = tw(dbtnlabel(i)) + 24;
    if (bw < 75) bw = 75;
    tot = dnb * (bw + SHADOW) + (dnb - 1) * 20;
    dby = DH;
    dbw = bw;
    dbh = fh + 10;
    for (i = 0; i < dnb; i++) dbx[i] = (DW - tot) / 2 + i * (bw + SHADOW + 20);
    DH += dbh + SHADOW + 14;
}

static void dropdlg(void)
{
    if (!dwin) return;
    XDestroyWindow(dpy, dwin);
    XFreePixmap(dpy, dpix);
    dwin = 0;
}

static void closedlg(void)
{
    dropdlg();
    if (dlg) XSetInputFocus(dpy, win, RevertToPointerRoot, CurrentTime);
    dlg = D_NONE;
    dirty = 1;
}

static void opendlg(int type, const char *title, const char *msg)
{
    XSizeHints sh;
    XWMHints wh;
    Window child;
    int rx = 0, ry = 0, x, y;

    dropdlg();
    dlg = type;
    strncpy(dtitle, title, sizeof dtitle - 1);
    dtitle[sizeof dtitle - 1] = 0;
    dlines = 0;
    wrap(msg, 360);
    dpress = -1;
    ddef = 0;
    if (menuopen != M_NONE) closemenu();
    dlglayout();
    /* over the middle of the Task Manager window */
    XTranslateCoordinates(dpy, win, root, 0, 0, &rx, &ry, &child);
    x = rx + (W - DW) / 2;
    y = ry + (H - DH) / 3;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    dwin = XCreateSimpleWindow(dpy, root, x, y, (unsigned) DW, (unsigned) DH, 1,
			       color[C_FG], color[C_BG]);
    memset(&sh, 0, sizeof sh);
    sh.flags = USPosition | USSize | PMinSize | PMaxSize;
    sh.x = x;
    sh.y = y;
    sh.width = sh.min_width = sh.max_width = DW;
    sh.height = sh.min_height = sh.max_height = DH;
    XSetStandardProperties(dpy, dwin, dtitle, dtitle, None, (char **) 0, 0, &sh);
    memset(&wh, 0, sizeof wh);
    wh.flags = InputHint;
    wh.input = True;
    XSetWMHints(dpy, dwin, &wh);
    XSetTransientForHint(dpy, dwin, win);
    XChangeProperty(dpy, dwin, a_protocols, XA_ATOM, 32, PropModeReplace, (unsigned char *) &a_delete, 1);
    XSelectInput(dpy, dwin, ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask |
		 StructureNotifyMask);
    dpix = XCreatePixmap(dpy, dwin, (unsigned) DW, (unsigned) DH, (unsigned) depth);
    XMapRaised(dpy, dwin);
    dirty = 1;
}

static void drawdialog(void)
{
    int i, fx, fw;
    dst = dpix;
    fill(0, 0, DW, DH, C_BG);
    for (i = 0; i < dlines; i++) text(20, dtexty + i * (fh + 2), dline[i], C_FG);
    if (dlg == D_RUN) {
	/* an XUI text field: a line under the text.  The end of a long
	   command shows, where the typing is. */
	text(20, dfieldy, "Command:", C_FG);
	fx = 30 + tw("Command:");
	fw = DW - 20 - fx;
	for (i = 0; runbuf[i] && tw(runbuf + i) > fw - 6; i++);
	text(fx + 2, dfieldy, runbuf + i, C_FG);
	vline(fx + 3 + tw(runbuf + i), dfieldy - 1, fh + 2, C_FG);
	hline(fx, dfieldy + fh + 2, fw, C_FG);
    }
    for (i = 0; i < dnb; i++)
	pushbutton(dbx[i], dby, dbw, dbh, dbtnlabel(i), dpress == i, 1, i == ddef);
    XCopyArea(dpy, dpix, dwin, gc, 0, 0, (unsigned) DW, (unsigned) DH, 0, 0);
    dst = pix;
}

static int dbtnat(int x, int y)
{
    int i;
    for (i = 0; i < dnb; i++)
	if (x >= dbx[i] && x < dbx[i] + dbw && y >= dby && y < dby + dbh) return i;
    return -1;
}

/* ======================================================================
 * actions
 */

static void command(int id);

static void askkill(void)
{
    int r = selrow();
    char msg[400];
    if (!killable(r)) return;
    dproc = rows[r].p;
    sprintf(msg, "WARNING: Terminating a process can cause undesired results including loss of data "
	    "and system instability. The process will not be given the chance to save its state or "
	    "data before it is terminated.\n \nAre you sure you want to terminate %s (PID %08lX)?",
	    dproc.name, dproc.pid);
    opendlg(D_KILL, "Task Manager Warning", msg);
    ddef = 1;
}

static void dokill(void)
{
    char err[200], msg[300];
    if (tm_kill(&dproc, err, sizeof err) != 0) {
	sprintf(msg, "The operation could not be completed.\n%s", err);
	opendlg(D_MSG, "Unable to Terminate Process", msg);
	return;
    }
    closedlg();
    update();
}

static void setpri(int pri)
{
    int r = selrow();
    char err[200], msg[300];
    if (!killable(r)) return;
    if (tm_setpri(&rows[r].p, pri, err, sizeof err) != 0) {
	sprintf(msg, "The priority could not be changed.\n%s", err);
	opendlg(D_MSG, "Unable to Change Priority", msg);
	return;
    }
    update();
}

static void endtask(void)
{
    int a = appsel();
    char msg[300];
    if (a < 0) return;
    if (candelete(apps[a].client)) {
	XEvent e;
	memset(&e, 0, sizeof e);
	e.xclient.type = ClientMessage;
	e.xclient.window = apps[a].client;
	e.xclient.message_type = a_protocols;
	e.xclient.format = 32;
	e.xclient.data.l[0] = (long) a_delete;
	e.xclient.data.l[1] = CurrentTime;
	XSendEvent(dpy, apps[a].client, False, NoEventMask, &e);
	XFlush(dpy);
	return;
    }
    dapp = apps[a].client;
    sprintf(msg, "\"%.100s\" cannot be asked to close. End Task cuts its connection to the display, "
	    "and the program usually ends. Unsaved work will be lost.", apps[a].title);
    opendlg(D_KILLAPP, "End Task", msg);
    ddef = 1;
}

static void switchto(void)
{
    int a = appsel();
    if (a < 0) return;
    XMapRaised(dpy, apps[a].frame);
    XSetInputFocus(dpy, apps[a].client, RevertToPointerRoot, CurrentTime);
    XFlush(dpy);
}

static void runok(void)
{
    char err[200], msg[300];
    if (runlen == 0) return;
    if (tm_run(runbuf, err, sizeof err) != 0) {
	sprintf(msg, "Type a DCL command. Task Manager runs it in a subprocess.\n \n%s", err);
	opendlg(D_RUN, "Create New Task", msg);
	return;
    }
    closedlg();
}

static void dlgbutton(int i)
{
    int t = dlg;
    if (t == D_RUN && i == 0) {
	runok();
	return;
    }
    if (t == D_KILL && i == 0) {
	dokill();
	return;
    }
    closedlg();
    if (t == D_KILLAPP && i == 0) {
	XKillClient(dpy, dapp);
	XFlush(dpy);
    }
}

static void command(int id)
{
    char msg[400];
    switch (id) {
    case ID_RUN:
	runbuf[0] = 0;
	runlen = 0;
	opendlg(D_RUN, "Create New Task", "Type a DCL command. Task Manager runs it in a subprocess.");
	break;
    case ID_EXIT: quit = 1; break;
    case ID_REFRESH: update(); break;
    case ID_HIGH: interval = 500; paused = 0; break;
    case ID_NORMAL: interval = 1000; paused = 0; break;
    case ID_LOW: interval = 2000; paused = 0; break;
    case ID_PAUSED: paused = 1; break;
    case ID_KERNEL: showkern = !showkern; break;
    case ID_PERCPU: percpu = !percpu; break;
    case ID_ABOUT:
	sprintf(msg, "VMS Task Manager %s\n \n%s\n \nProcesses, CPU and memory, in the style of the "
		"Windows NT 4 Task Manager.", TM_VERSION, sysname);
	opendlg(D_ABOUT, "About Task Manager", msg);
	break;
    case ID_END: askkill(); break;
    case ID_ENDTASK: endtask(); break;
    case ID_SWITCH: switchto(); break;
    default:
	if (id >= ID_COL && id < ID_COL + NCOLS) {
	    col[id - ID_COL].on = !col[id - ID_COL].on;
	    if (!col[id - ID_COL].on && sortcol == id - ID_COL) { sortcol = -1; sortrows(); }
	} else if (id >= ID_PRI && id < ID_PRI + 32)
	    setpri(id - ID_PRI);
    }
    dirty = 1;
}

/* ======================================================================
 * painting and events
 */

static void paint(void)
{
    int full = dirty != 2, i;
    dst = pix;
    ndmg = 0;
    layout();
    fill(0, 0, W, H, C_BG);
    nbtn = 0;
    tabs();
    if (page == 0) apppage();
    else if (page == 1) procpage();
    else perfpage();
    statusbar();
    menubar();
    if (menuopen != M_NONE) drawmenu();
    if (!full && ndmg >= 0) {
	damage(0, SBY, W, H - SBY);			/* status bar */
	/* buttons: 10 above the bottom of the page, fh + 10 high, a shadow */
	damage(PX, PY + PH - 30 - SHADOW - fh, PW, fh + 22 + SHADOW);
	if (page == 2) damage(PX, PY, PW, PH);		/* graphs */
    }
    if (full || ndmg < 0)
	XCopyArea(dpy, pix, win, gc, 0, 0, (unsigned) W, (unsigned) H, 0, 0);
    else
	for (i = 0; i < ndmg; i++)
	    XCopyArea(dpy, pix, win, gc, dmg[i].x, dmg[i].y, dmg[i].width, dmg[i].height,
		      dmg[i].x, dmg[i].y);
    if (dlg && dwin) drawdialog();
}

static void setpage(int p)
{
    page = (p + 3) % 3;
    if (page == 0) scanapps();
    dirty = 1;
}

static void press(XButtonEvent *e)
{
    int x = e->x, y = e->y, i, c, r;
    List *l;
    presx = x;
    presy = y;
    if (dlg) {
	/* the message box is modal */
	if (e->window == dwin) {
	    dpress = dbtnat(x, y);
	    dirty = 1;
	} else if (dwin)
	    XRaiseWindow(dpy, dwin);
	return;
    }
    if (menuopen != M_NONE) {
	if (menuitemat(x, y) >= 0) return;
	for (i = 0; i < NMENU; i++)
	    if (y < MBH && x >= menus[i].x && x < menus[i].x + menus[i].w) {
		if (i == menuopen) closemenu();
		else { openmenu(i, 0, 0); mjust = 1; }
		return;
	    }
	closemenu();
	return;
    }
    if (y < MBH && e->button == Button1) {
	for (i = 0; i < NMENU; i++)
	    if (x >= menus[i].x && x < menus[i].x + menus[i].w) {
		openmenu(i, 0, 0);
		mjust = 1;
		return;
	    }
	return;
    }
    for (i = 0; i < 3; i++)
	if (y >= TABY - 2 && y < PY && x >= tabx[i] && x < tabx[i] + tabw[i]) {
	    if (i != page) setpage(i);
	    return;
	}
    for (i = 0; i < nbtn; i++)
	if (e->button == Button1 && x >= btn[i].x && x < btn[i].x + btn[i].w &&
	    y >= btn[i].y && y < btn[i].y + btn[i].h && btn[i].on) {
	    bpress = i;
	    bin = 1;
	    dirty = 1;
	    return;
	}
    if (page == 2) return;
    l = page == 0 ? &alist : &plist;
    if (e->button == Button4) { scrollto(l, l->top - 3); return; }
    if (e->button == Button5) { scrollto(l, l->top + 3); return; }
    c = -1;
    r = listhit(l, x, y, &c);
    if (r == -3 && e->button == Button1) {
	sbpress(l, y);
	return;
    }
    if (r == -2 && page == 1 && e->button == Button1) {
	c = plist.cmap[c];
	if (sortcol == c) sortdesc = !sortdesc;
	else {
	    sortcol = c;
	    sortdesc = col[c].numeric && c != COL_PID;
	}
	sortrows();
	dirty = 1;
	return;
    }
    if (r < 0) return;
    if (page == 0) selapp = apps[r].client;
    else {
	selpid = rows[r].p.pid;
	havesel = 1;
	if (e->button == Button3) {
	    openmenu(M_CTX, x, y);
	    mjust = 1;
	}
    }
    dirty = 1;
}

static void release(XButtonEvent *e)
{
    int x = e->x, y = e->y, i;
    if (dlg) {
	if (e->window != dwin) return;
	i = dbtnat(x, y);
	if (dpress >= 0 && i == dpress) {
	    dpress = -1;
	    dlgbutton(i);
	}
	dpress = -1;
	dirty = 1;
	return;
    }
    plist.drag = alist.drag = 0;
    if (menuopen != M_NONE) {
	/* the release of the click that opened the menu picks nothing,
	   unless the pointer was dragged to an item */
	if (mjust && !mmoved) {
	    mjust = 0;
	    return;
	}
	i = menuitemat(x, y);
	if (i >= 0 && itemon(&mitems[i])) {
	    int id = mitems[i].id;
	    closemenu();
	    command(id);
	    return;
	}
	if (mjust) {
	    mjust = 0;
	    return;
	}
	if (i < 0) closemenu();
	return;
    }
    if (bpress >= 0) {
	i = bpress;
	bpress = -1;
	dirty = 1;
	if (bin && i < nbtn && x >= btn[i].x && x < btn[i].x + btn[i].w && y >= btn[i].y &&
	    y < btn[i].y + btn[i].h)
	    command(btn[i].id);
    }
}

static void motion(XMotionEvent *e)
{
    int x = e->x, y = e->y, i, in;
    if (menuopen != M_NONE) {
	if (x - presx > 2 || presx - x > 2 || y - presy > 2 || presy - y > 2) mmoved = 1;
	i = menuitemat(x, y);
	if (i != mhover) {
	    mhover = i;
	    dirty = 1;
	}
	if (i < 0 && y < MBH)
	    for (i = 0; i < NMENU; i++)
		if (x >= menus[i].x && x < menus[i].x + menus[i].w && i != menuopen && menuopen != M_CTX) {
		    openmenu(i, 0, 0);
		    break;
		}
	return;
    }
    if (plist.drag) sbdrag(&plist, y);
    if (alist.drag) sbdrag(&alist, y);
    if (bpress >= 0 && bpress < nbtn) {
	in = x >= btn[bpress].x && x < btn[bpress].x + btn[bpress].w && y >= btn[bpress].y &&
	    y < btn[bpress].y + btn[bpress].h;
	if (in != bin) {
	    bin = in;
	    dirty = 1;
	}
    }
}

static void moverow(int d)
{
    int r, n;
    if (page == 0) {
	r = appsel();
	n = napps;
    } else {
	r = selrow();
	n = nrows;
    }
    if (n == 0) return;
    if (d == -9999) r = 0;
    else if (d == 9999) r = n - 1;
    else r = r < 0 ? (page == 0 ? alist.top : plist.top) : r + d;
    if (r < 0) r = 0;
    if (r >= n) r = n - 1;
    if (page == 0) {
	selapp = apps[r].client;
	ensurevis(&alist, r);
    } else {
	selpid = rows[r].p.pid;
	havesel = 1;
	ensurevis(&plist, r);
    }
    dirty = 1;
}

static void key(XKeyEvent *e)
{
    char b[16];
    KeySym ks = 0;
    int n = XLookupString(e, b, sizeof b, &ks, 0), ctrl = e->state & ControlMask;
    int sh = e->state & ShiftMask, i;
    List *l = page == 0 ? &alist : &plist;

    if (dlg) {
	if (ks == XK_Escape) { dlgbutton(dnb > 1 ? 1 : 0); return; }
	if (ks == XK_Return || ks == XK_KP_Enter) { dlgbutton(ddef); return; }
	if (dlg == D_KILL && (b[0] == 'y' || b[0] == 'Y') && n == 1) { dlgbutton(0); return; }
	if (dlg == D_KILL && (b[0] == 'n' || b[0] == 'N') && n == 1) { dlgbutton(1); return; }
	if (dlg == D_RUN) {
	    if (ks == XK_BackSpace || ks == XK_Delete || ks == DXK_Remove) {
		if (runlen > 0) runbuf[--runlen] = 0;
	    } else
		for (i = 0; i < n; i++)
		    if ((unsigned char) b[i] >= 32 && b[i] != 127 && runlen < (int) sizeof runbuf - 1) {
			runbuf[runlen++] = b[i];
			runbuf[runlen] = 0;
		    }
	    dirty = 1;
	}
	return;
    }
    if (menuopen != M_NONE) {
	if (ks == XK_Escape) closemenu();
	else if (ks == XK_Down || ks == XK_Up) {
	    int cnt = 0, k = mhover;
	    for (cnt = 0; mitems[cnt].label; cnt++);
	    for (i = 0; i < cnt; i++) {
		k = ks == XK_Down ? (k + 1 + cnt) % cnt : (k - 1 + cnt) % cnt;
		if (k >= 0 && itemon(&mitems[k])) break;
	    }
	    mhover = k;
	    dirty = 1;
	} else if ((ks == XK_Return || ks == XK_KP_Enter) && mhover >= 0 && itemon(&mitems[mhover])) {
	    int id = mitems[mhover].id;
	    closemenu();
	    command(id);
	}
	return;
    }
    if (ks == XK_F5) { update(); return; }
    if (ks == XK_Tab && ctrl) { setpage(page + (sh ? -1 : 1)); return; }
    if (page == 2) return;
    switch (ks) {
    case XK_Up: moverow(-1); break;
    case XK_Down: moverow(1); break;
    case XK_Prior: moverow(-l->vis); break;
    case XK_Next: moverow(l->vis); break;
    case XK_Home: moverow(-9999); break;
    case XK_End: moverow(9999); break;
    case XK_Delete: case DXK_Remove:
	if (page == 1) askkill();
	else endtask();
	break;
    case XK_Return: case XK_KP_Enter:
	if (page == 0) switchto();
	break;
    }
}

static void loadfont(void)
{
    static const char *names[] = {
	"-*-menu-medium-r-normal--12-*-*-*-p-*-iso8859-1",	/* XUI's own */
	"-*-helvetica-bold-r-normal--12-*-*-*-p-*-iso8859-1",
	"-*-helvetica-medium-r-normal--12-*-*-*-p-*-iso8859-1",
	"fixed", 0
    };
    int i, n = 0;
    char **list;
    for (i = 0; names[i] && !font; i++) font = XLoadQueryFont(dpy, names[i]);
    if (!font) {
	list = XListFonts(dpy, "*", 1, &n);
	if (list && n > 0) font = XLoadQueryFont(dpy, list[0]);
	if (list) XFreeFontNames(list);
    }
    if (!font) {
	fprintf(stderr, "taskman: no font\n");
	exit(1);
    }
    fasc = font->ascent;
    fh = font->ascent + font->descent;
}

static void colors(int mono)
{
    int scr = DefaultScreen(dpy), i, j, nall = 0, best;
    Colormap cm = DefaultColormap(dpy, scr);
    XColor c, want, *all = 0;
    long d, bd, dr, dg, db;
    char *spec;

    if (depth == 1 || mono) {
	unsigned long b = BlackPixel(dpy, scr), w = WhitePixel(dpy, scr);
	color[C_BG] = w; color[C_FG] = b; color[C_BORDER] = b; color[C_HL] = b;
	color[C_BLACK] = b; color[C_GREEN] = w; color[C_DKGREEN] = b;
	return;
    }
    for (i = 0; i < NCOLOR; i++) {
	spec = cres[i] ? (char *) XGetDefault(dpy, "taskman", cres[i]) : 0;
	if (!spec || !XParseColor(dpy, cm, spec, &want)) XParseColor(dpy, cm, cdef[i], &want);
	c = want;
	c.flags = DoRed | DoGreen | DoBlue;
	if (XAllocColor(dpy, cm, &c)) {
	    color[i] = c.pixel;
	    continue;
	}
	/* the colormap is full (a 4-plane display has 16): the nearest it has */
	if (!all) {
	    nall = DefaultVisual(dpy, scr)->map_entries;
	    if (nall > 256) nall = 256;
	    all = (XColor *) malloc((size_t) nall * sizeof(XColor));
	    if (!all) {
		color[i] = i == C_BG || i == C_GREEN ? WhitePixel(dpy, scr) : BlackPixel(dpy, scr);
		continue;
	    }
	    for (j = 0; j < nall; j++) all[j].pixel = (unsigned long) j;
	    XQueryColors(dpy, cm, all, nall);
	}
	best = 0;
	bd = -1;
	for (j = 0; j < nall; j++) {
	    dr = ((long) all[j].red >> 8) - (want.red >> 8);
	    dg = ((long) all[j].green >> 8) - (want.green >> 8);
	    db = ((long) all[j].blue >> 8) - (want.blue >> 8);
	    d = dr * dr + dg * dg + db * db;
	    if (bd < 0 || d < bd) { bd = d; best = j; }
	}
	color[i] = all[best].pixel;
	/* nothing near for a graph color: a window color */
	if (bd > 3L * 80 * 80 && i == C_GREEN) color[i] = color[C_BG];
	if (bd > 3L * 80 * 80 && i == C_DKGREEN) color[i] = color[C_BORDER];
    }
    free(all);
}

int main(int argc, char **argv)
{
    char *dname = 0;
    int i, scr, gx = 0, gy = 0, gf = 0, mono = 0;
    unsigned int gw, gh;
    XSizeHints hints;
    XWMHints wmh;
    XGCValues gv;
    XEvent ev;
    unsigned long next, now;
    long wait;

    for (i = 1; i < argc; i++) {
	if (strcmp(argv[i], "-display") == 0 && i + 1 < argc) dname = argv[++i];
	else if (strcmp(argv[i], "-mono") == 0) mono = 1;
	else if (strcmp(argv[i], "-debug") == 0) debug = 1;
	else if (strcmp(argv[i], "-geometry") == 0 && i + 1 < argc) {
	    gf = XParseGeometry(argv[++i], &gx, &gy, &gw, &gh);
	    if (gf & WidthValue) W = (int) gw;
	    if (gf & HeightValue) H = (int) gh;
	}
    }
    dpy = XOpenDisplay(dname);
    if (!dpy) {
	fprintf(stderr, "taskman: cannot open display %s\n", XDisplayName(dname));
	return 1;
    }
    XSetErrorHandler(xerror);
    scr = DefaultScreen(dpy);
    root = RootWindow(dpy, scr);
    depth = DefaultDepth(dpy, scr);
    loadfont();
    colors(mono);
    tm_init(sysname, sizeof sysname);
    for (i = 0; i < NCOLS - 1; i++) {
	colm[i].label = col[i + 1].title;
	colm[i].id = ID_COL + i + 1;
	colm[i].flags = M_CHECK;
    }
    colm[NCOLS - 1].label = 0;
    /* column widths from the font; the window as wide as the shown columns */
    gw = 0;
    for (i = 0; i < NCOLS; i++) {
	col[i].width = (tw(col[i].title) > tw(colsample[i]) ? tw(col[i].title) : tw(colsample[i])) + 14;
	if (col[i].on) gw += (unsigned int) col[i].width;
    }
    if (!(gf & WidthValue) && (int) gw + 2 * (4 + 12) + SBW > W) W = (int) gw + 2 * (4 + 12) + SBW;

    if (W < MINW) W = MINW;
    if (H < MINH) H = MINH;
    if (W > DisplayWidth(dpy, scr)) W = DisplayWidth(dpy, scr);
    if (H > DisplayHeight(dpy, scr) - 40) H = DisplayHeight(dpy, scr) - 40;
    if (!(gf & XValue)) gx = (DisplayWidth(dpy, scr) - W) / 2;
    else if (gf & XNegative) gx += DisplayWidth(dpy, scr) - W;
    if (!(gf & YValue)) gy = (DisplayHeight(dpy, scr) - H) / 3;
    else if (gf & YNegative) gy += DisplayHeight(dpy, scr) - H;

    win = XCreateSimpleWindow(dpy, root, gx, gy, (unsigned) W, (unsigned) H, 1,
			      BlackPixel(dpy, scr), color[C_BG]);
    memset(&hints, 0, sizeof hints);
    hints.flags = PSize | PMinSize | ((gf & (XValue | YValue)) ? USPosition : PPosition);
    hints.x = gx; hints.y = gy;
    hints.width = W; hints.height = H;
    hints.min_width = MINW; hints.min_height = MINH;
    XSetStandardProperties(dpy, win, "VMS Task Manager", "Task Manager", None, argv, argc, &hints);
    memset(&wmh, 0, sizeof wmh);
    wmh.flags = InputHint | StateHint;
    wmh.input = True;
    wmh.initial_state = NormalState;
    XSetWMHints(dpy, win, &wmh);
    a_protocols = XInternAtom(dpy, "WM_PROTOCOLS", False);
    a_delete = XInternAtom(dpy, "WM_DELETE_WINDOW", False);
    XChangeProperty(dpy, win, a_protocols, XA_ATOM, 32, PropModeReplace, (unsigned char *) &a_delete, 1);
    XSelectInput(dpy, win, ExposureMask | StructureNotifyMask | KeyPressMask | ButtonPressMask |
		 ButtonReleaseMask | PointerMotionMask);
    XSelectInput(dpy, root, SubstructureNotifyMask);	/* windows come and go */
    gv.graphics_exposures = False;
    gv.font = font->fid;
    gc = XCreateGC(dpy, win, GCGraphicsExposures | GCFont, &gv);
    pix = XCreatePixmap(dpy, win, (unsigned) W, (unsigned) H, (unsigned) depth);
    {
	static char dots[2] = {0x01, 0x02};
	grey50 = XCreateBitmapFromData(dpy, win, dots, 2, 2);
    }
    XMapWindow(dpy, win);

    lastms = tm_now();
    update();
    next = tm_now() + (unsigned long) interval;
    dirty = 1;
    while (!quit) {
	tm_clearinput(dpy);
	while (XPending(dpy)) {
	    XNextEvent(dpy, &ev);
	    if (debug) {
		printf("event %d", ev.type);
		if (ev.type == KeyPress) printf(" keycode %u state %x keysym %lx", ev.xkey.keycode, ev.xkey.state, (unsigned long) XLookupKeysym(&ev.xkey, 0));
		printf("\n");
		fflush(stdout);
	    }
	    if (ev.xany.window == root || (vroot && ev.xany.window == vroot)) {
		appsdirty = 1;		/* a top-level window changed */
		continue;
	    }
	    switch (ev.type) {
	    case Expose:
		if (ev.xexpose.count == 0) dirty = 1;
		break;
	    case MapNotify:
		if (dwin && ev.xmap.window == dwin)
		    XSetInputFocus(dpy, dwin, RevertToParent, CurrentTime);
		break;
	    case ConfigureNotify:
		if (ev.xconfigure.window == win &&
		    (ev.xconfigure.width != W || ev.xconfigure.height != H)) {
		    W = ev.xconfigure.width;
		    H = ev.xconfigure.height;
		    XFreePixmap(dpy, pix);
		    pix = XCreatePixmap(dpy, win, (unsigned) W, (unsigned) H, (unsigned) depth);
		    dirty = 1;
		}
		break;
	    case ButtonPress: press(&ev.xbutton); break;
	    case ButtonRelease: release(&ev.xbutton); break;
	    case MotionNotify:
		while (XCheckTypedWindowEvent(dpy, win, MotionNotify, &ev));
		motion(&ev.xmotion);
		break;
	    case KeyPress: key(&ev.xkey); break;
	    case ClientMessage:
		if (ev.xclient.message_type == a_protocols && (Atom) ev.xclient.data.l[0] == a_delete) {
		    if (dwin && ev.xclient.window == dwin) dlgbutton(dnb > 1 ? 1 : 0);
		    else quit = 1;
		}
		break;
	    }
	    if (quit) break;
	}
	now = tm_now();
	if (!paused && (long) (now - next) >= 0) {
	    update();
	    next = now + (unsigned long) interval;
	}
	if (dirty) {
	    paint();
	    dirty = 0;
	}
	XFlush(dpy);
	if (XPending(dpy)) continue;
	wait = paused ? 1000 : (long) (next - tm_now());
	if (wait > 0) tm_wait(dpy, (int) wait);
    }
    XCloseDisplay(dpy);
    return 0;
}
