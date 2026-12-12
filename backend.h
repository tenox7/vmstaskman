/*
 * backend.h - what the Task Manager window needs from the operating system.
 * vms.c is the VMS backend; fake.c makes test data on other systems.
 */

#ifndef BACKEND_H
#define BACKEND_H

#define TM_MAXCPU 32

typedef struct {
    unsigned long pid;
    char name[16];		/* process name */
    char user[13];
    char image[40];		/* image file name, without device, directory and type */
    unsigned long cpu;		/* CPU time, 10 ms ticks */
    unsigned long ws;		/* working set, KB */
    unsigned long vm;		/* page file use, KB */
    unsigned long faults;	/* page faults */
    unsigned long io;		/* direct + buffered I/O operations */
    int pri, prib;		/* current and base priority */
    int state;			/* backend state code, see tm_state_name */
    int idle;			/* 1: the idle (NULL) pseudo-process */
    int partial;		/* 1: only name, PID and state are known */
} TmProc;

typedef struct {
    int ncpu;
    int cpuid[TM_MAXCPU];
    unsigned long busy[TM_MAXCPU];	/* cumulative ticks, per CPU */
    unsigned long kern[TM_MAXCPU];	/* inner modes and interrupts */
    unsigned long total[TM_MAXCPU];	/* busy + idle */
    int cpuvalid;
    unsigned long memtotal, memfree, memmod;	/* KB */
    unsigned long pftotal, pffree;		/* page files, KB */
    unsigned long paged, nonpaged;		/* pool sizes, KB */
    unsigned long faults, dirio, bufio;		/* cumulative */
    int memvalid;
    int nproc;
    TmProc *proc;
} TmSample;

struct _XDisplay;

int tm_init(char *sysname, int len);	/* system description for About */
int tm_sample(TmSample *s);		/* 0 ok; s->proc is malloc'd here */
int tm_kill(const TmProc *p, char *err, int len);
int tm_setpri(const TmProc *p, int pri, char *err, int len);
int tm_run(const char *cmd, char *err, int len);
unsigned long tm_self(void);		/* own PID */
const char *tm_state_name(int state);
unsigned long tm_now(void);		/* milliseconds, wraps */
void tm_wait(struct _XDisplay *dpy, int ms);	/* until X input or ms */
void tm_clearinput(struct _XDisplay *dpy);	/* before XPending, then tm_wait */

#endif
