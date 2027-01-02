/* SPDX-License-Identifier: GPL-3.0-only */
/* proctab.h - procstub's table of processes (Phase 7 step 5; decision
 * 0034): pids, parents, process groups, sessions, the stop and exit marks.
 * Nothing of Mach or Joist is in it, so the host tests it (test/): every
 * argument a client sends is checked here. Ports (a process's own, its
 * message port, a session's) are procstub.c's, kept beside a record by its
 * index. */
#ifndef JOIST_USER_PROCTAB_H
#define JOIST_USER_PROCTAB_H

#include <stdint.h>

#ifndef PROCSTUB_PROCS
#define PROCSTUB_PROCS 64u
#endif
#define PT_FIRST_PID 2
/* The largest signal number a mark takes (glibc's NSIG - 1 on the Hurd). */
#define PT_MAX_SIGNO 64

/* The Hurd's error numbers procstub answers with (glibc's errno values,
 * given by procstub.c so that this file needs no header of glibc's). */
struct pt_errors {
    int esrch, einval, eperm, enomem;
    int echild, eagain, ebusy; /* Phase 7 step 6: wait, proc_child */
    int eacces;                /* Phase 7 step 7: setpgid of a child that called exec */
};

/* proc_wait's options (the Hurd's <bits/waitflags.h>): those it takes. */
#define PT_WNOHANG 1
#define PT_WUNTRACED 2

/* A child's own SIGCHLD to its parent (step 6's design as the owner
 * changed it, 2026-12-31): owed from the child's death or stop, when the
 * parent's notice is set for it, until the notifier takes that notice
 * (pt_notice); being tried from then until the post has been answered,
 * refused or timed out (pt_notice_tried). A wait reports nothing of a
 * child whose SIGCHLD is owed or being tried: it is answered after the
 * post was tried, so no handler sees, after the wait returned, the
 * SIGCHLD of a child already waited for. One wait is answered during the
 * try: the parent's held wait when its interrupt_operation comes
 * (pt_wait_interrupted; the owner, 2027-01-01). */
#define PT_CHLD_NONE 0
#define PT_CHLD_OWED 1
#define PT_CHLD_TRYING 2

/* SIGCHLD's si_code (glibc's <bits/siginfo-consts.h>). */
enum { PT_CLD_EXITED = 1, PT_CLD_KILLED, PT_CLD_DUMPED, PT_CLD_TRAPPED, PT_CLD_STOPPED, PT_CLD_CONTINUED };

struct pt_proc {
    int used;
    int32_t pid, ppid, pgrp, sid;
    int exited, stopped;
    int status;  /* the wait status: of its exit, or of its stop */
    int sigcode;
    int owned;
    uint32_t owner;
    uint64_t argv, envp;
    /* Phase 7 step 6 (fork, wait, SIGCHLD): */
    uint64_t task;    /* its task's identity (0035), for a fork's child: 0 none known */
    int zombie;       /* its task gone (its port's last sender), its parent yet to wait */
    int given;        /* its port handed out (proc_task2proc), or made at start */
    int fresh;        /* a fork's child that has set no message port yet */
    int reported;     /* its stop told to a wait already */
    int nostopchild;  /* proc_mod_stopchild (0): no SIGCHLD for a child's stop */
    int notice;       /* a SIGCHLD to send it (one pending at most: signals don't queue) */
    int32_t n_pid;    /* the notice's child, its si_code and si_status */
    int n_code, n_status;
    int newids;       /* a msg_proc_newids to send it: its parent, group or group's orphaned state changed */
    /* Phase 7 step 7 (exec, posix_spawn): */
    int root;         /* made at start (pt_new): one of the programs the root starts */
    int execd;        /* it has called exec (proc_reassign, proc_mark_exec) */
    int late;         /* its notice couldn't be sent: kept until it sets a message port */
    int ids_late;     /* the same, of its msg_proc_newids */
    /* Phase 7 step 9's follow-up (a wait after the SIGCHLD): */
    int chld;         /* its own SIGCHLD to its parent: PT_CHLD_NONE, _OWED or _TRYING */
};

struct pt_table {
    struct pt_proc p[PROCSTUB_PROCS];
    int32_t next_pid;
    struct pt_errors e;
};

void pt_init(struct pt_table *t, struct pt_errors e);
/* A new process, the child of the record PARENT (-1: the first, whose
 * parent is pid 1, nobody): its index, or -1 (the table is full, or there
 * is no such parent, or it is a zombie, or no pid is left). Pids go up
 * from PT_FIRST_PID and are never used again. */
int pt_new(struct pt_table *t, int parent);
/* The record I, just made, leaves the table again (procstub.c's undo of a
 * process it could make no port for: it has no child). A process whose
 * port lost its last sender is pt_died's. */
void pt_remove(struct pt_table *t, int i);
/* The index of the process PID, or -1. */
int pt_by_pid(const struct pt_table *t, int32_t pid);

/* The routines: I is the caller's record (procstub.c found it by the port
 * the request came to); 0 or an error of the table's. */
int pt_getpids(const struct pt_table *t, int i, int32_t *pid, int32_t *ppid, int *orphaned);
int pt_getpgrp(const struct pt_table *t, int i, int32_t pid, int32_t *pgrp);
int pt_getsid(const struct pt_table *t, int i, int32_t pid, int32_t *sid);
/* The pids of the process group PGRP (0: the caller's), at most MAX of
 * them written; *N how many there are. ESRCH if it has none. */
int pt_getpgrppids(const struct pt_table *t, int i, int32_t pgrp, int32_t *pids, uint32_t max, uint32_t *n);
/* The record whose message port PID's is: *Q. ESRCH: no such process, or
 * it has exited. */
int pt_msgport_of(const struct pt_table *t, int i, int32_t pid, int *q);
int pt_set_arg_locations(struct pt_table *t, int i, uint64_t argv, uint64_t envp);
int pt_get_arg_locations(const struct pt_table *t, int i, uint64_t *argv, uint64_t *envp);
int pt_setowner(struct pt_table *t, int i, uint32_t owner, int clear);
/* proc_dostop: HAVE_THREAD says a thread port came with it. */
int pt_dostop(struct pt_table *t, int i, int have_thread);
int pt_mark_stop(struct pt_table *t, int i, int signo, int sigcode);
int pt_mark_cont(struct pt_table *t, int i);
int pt_mark_exit(struct pt_table *t, int i, int status, int sigcode);
/* The session of I, for its port: its number. */
int pt_session(const struct pt_table *t, int i, int32_t *sid);

/* ---- Phase 7 step 6: fork, wait, SIGCHLD (the design's item 5) ---- */

/* proc_child: a record for a fork's child, the caller I's, its task's
 * identity TASK; the child's pid new, its group and session I's. Its
 * index in *Q. EINVAL (no caller, or no identity), EBUSY (a live process
 * has that task), EAGAIN (the table is full, or no pid is left: fork's
 * error, POSIX's for a limit on processes). */
int pt_child(struct pt_table *t, int i, uint64_t task, int *q);
/* proc_task2proc: the live process whose task is TASK (*Q), its port then
 * handed out (given). ESRCH: no process's (or a zombie's). EPERM: another
 * process's, but for I's own child whose port wasn't handed out yet. */
int pt_task2proc(struct pt_table *t, int i, uint64_t task, int *q);
/* proc_pid2task: the record of PID (*Q), or -1 for a zombie (its task is
 * gone: a null port, as the Hurd's proc gives). ESRCH: none, or no task
 * known (the first processes', made at start). */
int pt_pid2task(const struct pt_table *t, int i, int32_t pid, int *q);
/* proc_setmsgport: I has a message port now (fresh no more; what was kept
 * for it, or failed, is to be sent). The child a kept notice names has
 * its SIGCHLD owed again: that notice is tried anew, and a wait for the
 * child comes after it. */
int pt_set_msgport(struct pt_table *t, int i);
/* proc_mod_stopchild: DOIT 0, no SIGCHLD to I when a child stops. */
int pt_mod_stopchild(struct pt_table *t, int i, int doit);

/* I's port lost its last sender: its task is gone. Its exit is "killed by
 * SIGKILL" if it marked none. Its children go to pid 1 (nobody): its
 * zombies with them, reaped at once; and a child whose port was never
 * handed out (its fork never finished) is gone too. It becomes a zombie
 * for its parent to wait for, its parent's notice set; or, its parent
 * pid 1, leaves the table. Each record that left (I among them, or not)
 * is written in GONE (room for PROCSTUB_PROCS), their count in *NGONE: its
 * ports are procstub.c's to let go. */
void pt_died(struct pt_table *t, int i, int *gone, uint32_t *ngone);

/* What a proc_wait of I for PID with OPTIONS finds:
 *   0: a child Q (*Q) to report, its pid, status and sigcode in *PID_OUT,
 *      *STATUS, *SIGCODE: a zombie (it leaves the table: *Q is no record
 *      after) or a stop not reported before (WUNTRACED; reported now);
 *      a notice kept for I that names the child goes with the report
 *      (one that failed and waits for a message port: its SIGCHLD would
 *      come after the wait);
 *   PT_WAIT_LATER: children match, none to report: the caller waits (a
 *      child whose SIGCHLD is owed or being tried is none to report yet:
 *      the caller's wait is tried again after pt_notice_tried);
 *   eagain: the same with WNOHANG (glibc's wait4 makes it 0);
 *   echild: no child matches; einval: bad options, or no caller.
 * PID: > 0 that child, -1 any, 0 any of I's group, < -1 any of group -PID.*/
#define PT_WAIT_LATER (-1)
int pt_wait(struct pt_table *t, int i, int32_t pid, int options, int *q, int32_t *pid_out, int *status, int *sigcode);

/* I's held wait (for PID, with OPTIONS, as pt_wait's) when I's
 * interrupt_operation comes (the owner, 2027-01-01): while a child's
 * SIGCHLD is being tried, the interrupt is, as far as anyone here can
 * know, the parent's signal thread taking that very SIGCHLD, whose handler
 * runs before the wait returns to the program. So a child the wait
 * matches whose SIGCHLD is being tried, a zombie or (WUNTRACED) a stop
 * not reported before, is reported as pt_wait reports one: 0. Otherwise
 * PT_WAIT_LATER, whatever the options: nothing is changed, and the wait
 * is the caller's to answer EINTR. A child whose SIGCHLD is owed and not
 * yet being tried, or owes none, is not this call's: the first has its
 * post still to come, the second was reported to every wait it matched
 * when its try ended. einval as pt_wait. */
int pt_wait_interrupted(struct pt_table *t, int i, int32_t pid, int options, int *q, int32_t *pid_out, int *status,
                        int *sigcode);

/* The next parent with a SIGCHLD to send (from FROM on, round): its index,
 * the notice taken (cleared), the child's pid, si_code and si_status in
 * *PID, *CODE, *STATUS; or -1. Not one with no message port to send it to
 * yet (fresh: a fork's child, or a process in an exec) nor one whose
 * notice failed (late): theirs wait for pt_set_msgport. Every child of
 * the parent's whose SIGCHLD was owed is being tried from now (signals
 * don't queue: the one post stands for each of them). */
int pt_notice(struct pt_table *t, uint32_t from, int32_t *pid, int *code, int *status);
/* The post of a notice pt_notice gave for record K (then process WHOSE)
 * was tried: answered, refused, timed out, or there was no port to send
 * it to. The children of K's whose SIGCHLD was being tried owe none now
 * (the caller then tries K's held waits again). Nothing if K is no longer
 * that process. */
void pt_notice_tried(struct pt_table *t, int k, int32_t whose);

/* proc_setpgrp of I: process PID (0: I; else a child of I's) into group
 * PGID (0: its pid), the Hurd's rules (proc/pgrp.c): esrch if PID is
 * neither I nor a child of I's that lives; eperm if it leads its session,
 * is in another session than I, or PGID is neither its pid nor a group
 * of I's session; eacces if PID is a child that has called exec (POSIX);
 * einval if PGID < 0. Its newids is set, and every
 * other's whose parent, group or group's orphaned state changed. */
int pt_setpgrp(struct pt_table *t, int i, int32_t pid, int32_t pgid);

/* The next process with a msg_proc_newids to have (from FROM on, round):
 * its index, the mark taken (cleared), its parent's pid, its group and
 * whether that is orphaned (1) in *PPID, *PGRP, *ORPHANED; or -1. As
 * pt_notice: not a fresh one's, nor one that failed. */
int pt_newids(struct pt_table *t, uint32_t from, int32_t *ppid, int32_t *pgrp, int *orphaned);

/* ---- Phase 7 step 7: exec and posix_spawn (the design's items 6 and 7) ---- */

/* proc_reassign: the process I has a new task, TASK's identity (its exec's
 * new one). It keeps its pid, parent, group, session, children, owner and
 * what is to be told it; it forgets its stop, its argument locations and
 * SA_NOCLDSTOP (the new program's to say), and is fresh again: it has no
 * message port until the new program sets one (a kill waits for that, as
 * for a fork's child; a notice and a msg_proc_newids are kept for it). It
 * has called exec (pt_mark_exec). EINVAL (no caller, or no identity),
 * ESRCH (it has marked its exit, or is a zombie), EBUSY (a live process,
 * itself or another, has that task). */
int pt_reassign(struct pt_table *t, int i, uint64_t task);
/* proc_mark_exec: I has called exec, so its parent's setpgid of it is
 * EACCES from now on (POSIX). ESRCH if it has marked its exit. */
int pt_mark_exec(struct pt_table *t, int i);
/* A notice pt_notice gave for record K (then process WHOSE) could not be
 * sent (its message port didn't answer in time, or is dead: an exec on its
 * way): put back, unless a later one is there, and kept until the process
 * sets a message port (pt_set_msgport). Nothing if K is no longer that
 * process, or a zombie. */
void pt_notice_failed(struct pt_table *t, int k, int32_t whose, int32_t pid, int code, int status);
/* The same for a msg_proc_newids pt_newids gave. */
void pt_newids_failed(struct pt_table *t, int k, int32_t whose);

/* The table's invariants (the tests call it after every operation): 1. */
int pt_check(const struct pt_table *t);

#endif
