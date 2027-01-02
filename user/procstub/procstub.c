/* SPDX-License-Identifier: GPL-3.0-only */
/* procstub.c - the stub process server (Phase 7 steps 4 and 5;
 * docs/phase7-plan.md, choice 2; decision 0034, item 1): the part of the
 * Hurd's process.defs that glibc calls, served with joistmig's server from
 * the Hurd's own file (tools/phase7/stubs.sh) and the Hurd's libports, so
 * that glibc's sysdeps/mach/hurd code runs as it is until Phase 8 brings
 * the Hurd's proc behind the same interface.
 *
 * The processes are proctab.c's table (PROCSTUB_PROCS records; 0034's
 * bound): pid, parent, process group, session, the stop and exit marks,
 * where the arguments are. Pids go from 2 upward and are never used again
 * within a run. This file has the ports: a process's own (a libports port
 * on its record's index), its message port, and a port a session
 * (proc_getsidport: the reference port by which a process of the session
 * may send another SIGCONT).
 *
 * Step 4 served what a program with a process port does without fork,
 * exec or signals: proc_getpids, proc_getpgrp, proc_getsid,
 * proc_setmsgport and proc_getmsgport, proc_set_arg_locations and
 * proc_get_arg_locations, proc_mark_exit. Step 5 (signals; the design's
 * item 5) adds proc_setowner, proc_getpgrppids and proc_getsidport
 * (kill (0, ...), kill (-pgrp, ...), SIGCONT), proc_dostop,
 * proc_mark_stop and proc_mark_cont. Step 6 (fork, wait, SIGCHLD; the
 * design's item 5) adds proc_child, proc_task2proc, proc_task2pid,
 * proc_pid2task, proc_wait and proc_mod_stopchild, zombies, and SIGCHLD;
 * and proc_setpgrp (a fork's child's setpgid), with the msg_proc_newids
 * that the Hurd's setpgid waits for, sent by the notifier as SIGCHLD is,
 * to every process whose parent, group or group's orphaned state changed.
 * Every other routine is answered MIG_BAD_ID, glibc's EOPNOTSUPP.
 *
 * procstub holds no control of a task and no thread (0034, amended
 * 2026-12-15): a task capability it keeps (a fork's child's, from
 * proc_child; the first processes', from the root) has GRANT alone, proof
 * that names the task and no power over it, and that is all
 * proc_pid2task gives. proc_dostop suspends nothing: glibc stops its own
 * threads on Joist (sysdeps/joist/hurdsig.c) and tells procstub, which
 * checks the request and gives the thread port back.
 *
 * A process's death is its port's last sender gone (its task's death
 * drops its send right): its record becomes a zombie for its parent's
 * wait, its children go to pid 1 (nobody: reaped when they die). A wait
 * that finds nothing yet is answered later: its reply is held (glibc's
 * __joist_mig_reply_hold, a reply object) and answered when a child
 * changes, with EINTR when the waiter's interrupt_operation comes, and
 * dropped when the waiter dies; so is a proc_getmsgport of a fork's child
 * that has set no message port yet. SIGCHLD is sent by a thread of its
 * own (the notifier) with a timeout of 100 ms, the parent's task
 * capability its proof: the serving thread never sends it. A wait for a
 * child is answered only after that child's SIGCHLD post was tried (the
 * owner's change to step 6's design, 2026-12-31; proctab.h's PT_CHLD_*):
 * the notifier answers the parent's held waits when its post has been
 * answered, refused or timed out, so a parent that doesn't answer costs
 * its own wait 100 ms more, and nobody else anything. One wait is answered
 * while the post is on its way: the parent's own, when its
 * interrupt_operation comes then (its signal thread taking the SIGCHLD):
 * with the child, not EINTR (the owner, 2027-01-01).
 *
 * It trusts no argument. The process a request is for is the one whose
 * port it came to (libports finds the record by the port's badge; a port
 * of another class, a session's, is no process: EOPNOTSUPP). Pids, signal
 * numbers, wait statuses and counts are checked in proctab.c, which the
 * host tests (test/); a port argument is used only as what it is (kept as
 * a message port, or given back).
 *
 * The first program's record (pid 2, its parent pid 1, which is nobody) is
 * made at start and its port handed to the root (stubreg.defs), which
 * gives it to the program it starts as INIT_PORT_PROC. Started as
 * "procstub 2" it makes a second process too, the first one's child (pid
 * 3, in its group and session), for the root's second program.
 *
 * It never waits on a client: one thread serves, each routine runs to its
 * end, and it calls nobody but the console and, at start, the root; the
 * notifier calls a parent's message port, bounded by its timeout. */
#include <errno.h>
#include <hurd.h>
#include <hurd/hurd_types.h>
#include <hurd/ports.h>
#include <joist_mig.h>
#include <mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include "procstub.h"
#include "proctab.h"
#include "process_S.h"
#include "stubreg_U.h"

/* glibc's Joist runtime (sysdeps/joist): a request answered later
 * (joist-mig.c), and cap_read of a name (joist-ports.c: its type, rights,
 * badge and object's identity, 0035). */
extern int __joist_mig_reply_hold(mach_port_t *held);
extern int __joist_mig_reply_held(mach_port_t held, struct joist_mig_msg *out);
extern void __joist_mig_reply_drop(mach_port_t held);
extern int __joist_names_read(uint32_t slot, uint32_t *type, uint32_t *rights, uint64_t *badge, uint64_t *ident);
#define CAP_TASK 3u  /* cap_read's type: a task */
#define CAP_GRANT 8u /* the GRANT right (a task's CONTROL is bit 1) */
#define CAP_RIGHTS 0xfu

/* Where the root puts the first processes' task capabilities (GRANT
 * alone), once it has made their tasks (user/glibcroot): pid 2's, and
 * with "procstub 2" pid 3's. */
#define PROCSTUB_SLOT_TASK1 12u
#define PROCSTUB_SLOT_TASK2 13u

/* The Hurd's interrupt.defs: interrupt_operation's message id. */
#define INTERRUPT_OPERATION_ID 33000

struct procstub_proc {
    struct port_info pi;
    int index; /* its record in the table */
};

static struct pt_table table;
/* By a record's index: its port's object (null once its port is gone),
 * whether procstub still holds that object's first reference (a fork's
 * child whose port nobody has been given yet), its message port (a send
 * right, or null), its task capability (GRANT alone, or null). */
static struct procstub_proc *procs[PROCSTUB_PROCS];
static int ref_held[PROCSTUB_PROCS];
static mach_port_t msgports[PROCSTUB_PROCS];
static mach_port_t tasks[PROCSTUB_PROCS];
/* The sessions' ports: at most one a process. */
static struct {
    pid_t sid;
    struct port_info *pi;
} sessions[PROCSTUB_PROCS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t notice_cv = PTHREAD_COND_INITIALIZER;
static struct port_class *proc_class, *sess_class;
static struct port_bucket *bucket;

/* Requests answered later: a wait (its pid and options), or a
 * proc_getmsgport of a fork's child with no message port yet (the
 * child's record and pid). PROC is the asker's record. At most
 * PROCSTUB_HELD at once: a request past it is refused (ENOMEM), never
 * waited for. */
#ifndef PROCSTUB_HELD
#define PROCSTUB_HELD 64u
#endif
enum { HELD_FREE, HELD_WAIT, HELD_MSGPORT };
static struct {
    int kind;
    int proc;
    mach_port_t reply;
    int32_t pid;
    int options;
    int target;
} held[PROCSTUB_HELD];
/* An answer built (under the lock). */
static uint64_t out_buf[JOIST_MIG_BUF_WORDS];
static struct joist_mig_msg out_msg = {.buf = out_buf};

/* JOIST_FORK_TIMING (a measurement build, Phase 7 step 7; the plan's step
 * 7, item 10): where a fork's time goes here, stamped (TSC), a line a child
 * printed at proc_mod_stopchild (forkbench's last call). glibc and mm keep
 * theirs under the same flag (glibc/sysdeps/joist/joist-forktime.h). */
#ifdef JOIST_FORK_TIMING
static inline uint64_t fork_tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
enum {
    PF_CHILD_IN, PF_CHILD_SAID, PF_CHILD_OUT, PF_PROC_IN, PF_PROC_OUT, PF_PID_IN, PF_PID_OUT, PF_PORT_IN, PF_PORT_OUT,
    PF_IDS_IN, PF_IDS_OUT, PF_MARK_IN, PF_MARK_SAY, PF_MARK_OUT, PF_GONE_IN, PF_GONE_SAY, PF_GONE_SAID, PF_ANSWERED,
    PF_WAIT_IN, PF_CHILD_SAY, PF_STAMPS
};
#define PF_N 256u
static uint64_t pf[PF_N][PF_STAMPS];
static unsigned npf; /* children so far; a stamp is the last one's */
#define PF(i)                                                              \
    do {                                                                   \
        if (npf != 0 && npf <= PF_N) {                                     \
            pf[npf - 1u][i] = fork_tsc();                                  \
        }                                                                  \
    } while (0)
#define PF_NEW() ((void)npf++)
static void pf_report(void)
{
    for (unsigned k = 0; k < npf && k < PF_N; k++) {
        printf("forktime procstub");
        for (unsigned i = 0; i < PF_STAMPS; i++) {
            printf(" %llu", (unsigned long long)pf[k][i]);
        }
        printf("\n");
    }
}
#else
#define PF(i) ((void)0)
#define PF_NEW() ((void)0)
#endif

/* A capability's type, rights and identity; 0, or -1 (none there). */
static int cap_of(mach_port_t name, uint32_t *type, uint32_t *rights, uint64_t *ident)
{
    uint64_t badge;
    if (!MACH_PORT_VALID(name) || __joist_names_read(name, type, rights, &badge, ident) != 0) {
        return -1;
    }
    *rights &= CAP_RIGHTS;
    return 0;
}

/* The task identities of the first processes, once the root has given
 * their capabilities (it makes their tasks after procstub starts). */
static void tasks_known(void)
{
    for (unsigned i = 0; i < PROCSTUB_PROCS; i++) {
        uint32_t type, rights;
        uint64_t ident;
        if (table.p[i].used && !table.p[i].zombie && table.p[i].task == 0 && MACH_PORT_VALID(tasks[i]) &&
            cap_of(tasks[i], &type, &rights, &ident) == 0 && type == CAP_TASK && ident != 0) {
            int busy = 0;
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                busy |= table.p[k].used && !table.p[k].zombie && table.p[k].task == ident;
            }
            if (!busy) {
                table.p[i].task = ident;
            }
        }
    }
}

/* A new process, PARENT's child (null: the first, pid 1's): its port's
 * object, with a libports reference for the caller, or null (the table is
 * full). */
static struct procstub_proc *proc_new(struct procstub_proc *parent)
{
    int i = pt_new(&table, parent != NULL ? parent->index : -1);
    if (i < 0) {
        return NULL;
    }
    struct procstub_proc *p;
    if (ports_create_port(proc_class, bucket, sizeof *p, &p) != 0) {
        pt_remove(&table, i);
        return NULL;
    }
    p->index = i;
    procs[i] = p;
    msgports[i] = MACH_PORT_NULL;
    tasks[i] = MACH_PORT_NULL;
    ref_held[i] = 0;
    return p;
}

/* ---- answers held ---- */

static int held_new(void)
{
    for (unsigned h = 0; h < PROCSTUB_HELD; h++) {
        if (held[h].kind == HELD_FREE) {
            return (int)h;
        }
    }
    return -1;
}

static void out_error(int err)
{
    out_msg.r[0] = (uint32_t)err;
    out_msg.r[1] = out_msg.r[2] = out_msg.r[3] = 0;
    out_msg.ncaps = 0;
    out_msg.len = 0;
}

/* proc_wait's answer, as its server stub writes it (processServer.c). */
static void out_wait(int32_t pid, int status, int sigcode)
{
    struct joist_mig_body b;
    rusage_t ru;
    memset(&ru, 0, sizeof ru);
    b.at = b.end = 0;
    out_error(0);
    if (joist_mig_put(&b, &status, sizeof status) != 0 || joist_mig_put(&b, &sigcode, sizeof sigcode) != 0 ||
        joist_mig_put(&b, &ru, sizeof ru) != 0 || joist_mig_put(&b, &pid, sizeof pid) != 0) {
        out_error(JOIST_MIG_ARRAY_TOO_LARGE);
        return;
    }
    joist_mig_send(&out_msg, &b);
}

/* proc_getmsgport's: the port, copied. */
static void out_msgport(mach_port_t port)
{
    struct joist_mig_body b;
    b.at = b.end = 0;
    out_error(0);
    if (joist_mig_right(&out_msg, (uint32_t)port, MACH_MSG_TYPE_COPY_SEND) != 0) {
        out_error(JOIST_MIG_ARRAY_TOO_LARGE);
        return;
    }
    joist_mig_send(&out_msg, &b);
}

/* Held request H answered with what out_msg holds, and freed. */
static void held_answer(int h)
{
    (void)__joist_mig_reply_held(held[h].reply, &out_msg);
    held[h].kind = HELD_FREE;
}

/* Every held wait tried again: answered if it now finds a child to
 * report, or none at all (ECHILD). In order, so that a zombie one wait
 * reaps another doesn't see. */
static void session_gc(void);
static void waits_check(void)
{
    int reaped = 0;
    for (unsigned h = 0; h < PROCSTUB_HELD; h++) {
        if (held[h].kind != HELD_WAIT) {
            continue;
        }
        int q = -1, st = 0, sc = 0;
        int32_t pid = 0;
        int r = pt_wait(&table, held[h].proc, held[h].pid, held[h].options, &q, &pid, &st, &sc);
        if (r == PT_WAIT_LATER) {
            continue;
        }
        if (r == 0) {
            reaped |= !table.p[q].used;
            out_wait(pid, st, sc);
        } else {
            out_error(r);
        }
        held_answer((int)h);
    }
    if (reaped) {
        session_gc();
        pthread_cond_signal(&notice_cv); /* (a reaped zombie may leave its group orphaned) */
    }
}

/* Record I's held requests (it asked them): answered with ERR (EINTR: its
 * interrupt_operation), or dropped (0: it is gone). An interrupted wait
 * that matches a child whose SIGCHLD is being tried is answered with that
 * child, not EINTR (the owner, 2027-01-01; pt_wait_interrupted): the
 * interrupt is the parent's signal thread taking that SIGCHLD, and its
 * handler runs before the wait returns to the program. */
static void held_of(int i, int err)
{
    int reaped = 0;
    for (unsigned h = 0; h < PROCSTUB_HELD; h++) {
        if (held[h].kind != HELD_FREE && held[h].proc == i) {
            if (err != 0) {
                int q = -1, st = 0, sc = 0;
                int32_t pid = 0;
                if (held[h].kind == HELD_WAIT &&
                    pt_wait_interrupted(&table, i, held[h].pid, held[h].options, &q, &pid, &st, &sc) == 0) {
                    reaped |= !table.p[q].used;
                    out_wait(pid, st, sc);
                } else {
                    out_error(err);
                }
                held_answer((int)h);
            } else {
                __joist_mig_reply_drop(held[h].reply);
                held[h].kind = HELD_FREE;
            }
        }
    }
    if (reaped) {
        session_gc();
        pthread_cond_signal(&notice_cv); /* (as waits_check) */
    }
}

/* The proc_getmsgport requests held for record Q: answered with its
 * message port now set, or ESRCH (it is gone). */
static void msgport_answers(int q, int gone)
{
    for (unsigned h = 0; h < PROCSTUB_HELD; h++) {
        if (held[h].kind == HELD_MSGPORT && held[h].target == q) {
            if (gone || !table.p[q].used || table.p[q].pid != held[h].pid) {
                out_error(ESRCH);
            } else {
                out_msgport(msgports[q]);
            }
            held_answer((int)h);
        }
    }
}

/* Sessions with no process left: their ports go. */
static void session_gc(void)
{
    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
        if (sessions[k].pi == NULL) {
            continue;
        }
        int left = 0;
        for (unsigned j = 0; j < PROCSTUB_PROCS; j++) {
            left |= table.p[j].used && table.p[j].sid == sessions[k].sid;
        }
        if (!left) {
            ports_destroy_right(sessions[k].pi);
            ports_port_deref(sessions[k].pi);
            sessions[k].pi = NULL;
        }
    }
}

/* Record K's ports let go (it left the table, or is a zombie: its task is
 * gone). Its port's object, if procstub still holds it (a fork never
 * finished), in *DROP, to be destroyed with the lock let go (its clean
 * routine takes the lock). */
static void proc_release(int k, struct procstub_proc **drop)
{
    if (MACH_PORT_VALID(msgports[k])) {
        mach_port_deallocate(mach_task_self(), msgports[k]);
    }
    msgports[k] = MACH_PORT_NULL;
    if (MACH_PORT_VALID(tasks[k])) {
        mach_port_deallocate(mach_task_self(), tasks[k]);
    }
    tasks[k] = MACH_PORT_NULL;
    *drop = ref_held[k] ? procs[k] : NULL;
    ref_held[k] = 0;
    procs[k] = NULL;
    held_of(k, 0);
    msgport_answers(k, 1);
}

/* A process's port lost its last sender: the process is gone (its task's
 * death drops its send right). A zombie for its parent, or gone (pid 1's
 * child); its children to pid 1 (proctab.c's pt_died). */
static void proc_clean(void *v)
{
    struct procstub_proc *p = v;
    struct procstub_proc *drop[PROCSTUB_PROCS + 1];
    unsigned ndrop = 0;
    PF(PF_GONE_IN);
    pthread_mutex_lock(&lock);
    int i = p->index;
    if (i >= 0 && (unsigned)i < PROCSTUB_PROCS && procs[i] == p) {
        int gone[PROCSTUB_PROCS];
        uint32_t ng = 0;
        int32_t pid = table.p[i].pid;
        pt_died(&table, i, gone, &ng);
        proc_release(i, &drop[ndrop]);
        ndrop += drop[ndrop] != NULL;
        for (uint32_t k = 0; k < ng; k++) {
            if (gone[k] != i) {
                proc_release(gone[k], &drop[ndrop]);
                ndrop += drop[ndrop] != NULL;
            }
        }
        /* (No line on the console for it, nor for a fork: 5.4 ms of a
         * fork's 7.9 were these, a byte at a time; the owner, 2026-12-21.) */
        (void)pid;
        PF(PF_GONE_SAY);
        PF(PF_GONE_SAID);
        session_gc();
        waits_check();
        PF(PF_ANSWERED);
        pthread_cond_signal(&notice_cv);
    }
    pthread_mutex_unlock(&lock);
    for (unsigned k = 0; k < ndrop; k++) {
        ports_destroy_right(drop[k]);
        ports_port_deref(drop[k]);
    }
}

procstub_proc_t procstub_begin(mach_port_t name)
{
    return ports_lookup_port(bucket, name, proc_class);
}

procstub_proc_t procstub_begin_payload(unsigned long payload)
{
    return ports_lookup_payload(bucket, payload, proc_class);
}

void procstub_end(procstub_proc_t p)
{
    if (p != NULL) {
        ports_port_deref(p);
    }
}

#define ENTER(p)                   \
    do {                           \
        if ((p) == NULL) {         \
            return EOPNOTSUPP;     \
        }                          \
        pthread_mutex_lock(&lock); \
    } while (0)
#define LEAVE(err)                   \
    do {                             \
        pthread_mutex_unlock(&lock); \
        return (err);                \
    } while (0)

kern_return_t S_proc_getpids(procstub_proc_t p, pid_t *pid, pid_t *ppid, int *orphaned)
{
    PF(PF_IDS_IN);
    ENTER(p);
    int err = pt_getpids(&table, p->index, pid, ppid, orphaned);
    PF(PF_IDS_OUT);
    LEAVE(err);
}

kern_return_t S_proc_setmsgport(procstub_proc_t p, mach_port_t reply, mach_msg_type_name_t reply_poly,
                                mach_port_t newmsgport, mach_port_t *oldmsgport, mach_msg_type_name_t *old_poly)
{
    PF(PF_PORT_IN);
    ENTER(p);
    /* The new one may be null (none) or a send right: kept as it came;
     * the old one goes back to its owner. */
    if (newmsgport == MACH_PORT_DEAD) {
        LEAVE(EINVAL);
    }
    *oldmsgport = msgports[p->index];
    *old_poly = MACH_MSG_TYPE_MOVE_SEND;
    msgports[p->index] = newmsgport;
    if (MACH_PORT_VALID(newmsgport)) {
        (void)pt_set_msgport(&table, p->index);
        msgport_answers(p->index, 0);
        /* What was kept for it (a fork's child, an exec's new program, or
         * a notice that couldn't be sent) goes now. */
        pthread_cond_signal(&notice_cv);
    }
    PF(PF_PORT_OUT);
    LEAVE(0);
}

kern_return_t S_proc_getmsgport(procstub_proc_t p, mach_port_t reply, mach_msg_type_name_t reply_poly, pid_t pid,
                                mach_port_t *msgport, mach_msg_type_name_t *poly)
{
    ENTER(p);
    int q = -1;
    int err = pt_msgport_of(&table, p->index, pid, &q);
    if (err) {
        LEAVE(err);
    }
    if (!MACH_PORT_VALID(msgports[q]) && table.p[q].fresh) {
        /* A fork's child that hasn't set its message port yet (its start
         * does, the design's item 4): answered when it does, or ESRCH if
         * it dies first; never waited for here. */
        int h = held_new();
        if (h < 0 || __joist_mig_reply_hold(&held[h].reply) != 0) {
            LEAVE(ENOMEM);
        }
        held[h].kind = HELD_MSGPORT;
        held[h].proc = p->index;
        held[h].target = q;
        held[h].pid = table.p[q].pid;
        LEAVE(MIG_NO_REPLY);
    }
    *msgport = msgports[q];
    *poly = MACH_MSG_TYPE_COPY_SEND;
    LEAVE(0);
}

kern_return_t S_proc_set_arg_locations(procstub_proc_t p, vm_address_t argv, vm_address_t envp)
{
    ENTER(p);
    LEAVE(pt_set_arg_locations(&table, p->index, argv, envp));
}

kern_return_t S_proc_get_arg_locations(procstub_proc_t p, vm_address_t *argv, vm_address_t *envp)
{
    ENTER(p);
    uint64_t a = 0, e = 0;
    int err = pt_get_arg_locations(&table, p->index, &a, &e);
    *argv = a;
    *envp = e;
    LEAVE(err);
}

kern_return_t S_proc_setowner(procstub_proc_t p, uid_t owner, int clear)
{
    ENTER(p);
    LEAVE(pt_setowner(&table, p->index, owner, clear));
}

kern_return_t S_proc_dostop(procstub_proc_t p, mach_port_t contthread)
{
    ENTER(p);
    int err = pt_dostop(&table, p->index, MACH_PORT_VALID(contthread));
    if (!err) {
        /* The thread is the caller's: nothing is done with it. */
        mach_port_deallocate(mach_task_self(), contthread);
    }
    LEAVE(err);
}

kern_return_t S_proc_mark_stop(procstub_proc_t p, int signo, int sigcode)
{
    ENTER(p);
    int err = pt_mark_stop(&table, p->index, signo, sigcode);
    if (!err) {
        printf("procstub: pid %d marked stopped by signal %d\n", (int)table.p[p->index].pid, signo);
        waits_check();
        pthread_cond_signal(&notice_cv);
    }
    LEAVE(err);
}

kern_return_t S_proc_mark_cont(procstub_proc_t p)
{
    ENTER(p);
    int err = pt_mark_cont(&table, p->index);
    if (!err) {
        printf("procstub: pid %d marked continued\n", (int)table.p[p->index].pid);
    }
    LEAVE(err);
}

kern_return_t S_proc_mark_exit(procstub_proc_t p, int status, int sigcode)
{
    PF(PF_MARK_IN);
    ENTER(p);
    int err = pt_mark_exit(&table, p->index, status, sigcode);
    PF(PF_MARK_SAY);
    if (!err && table.p[p->index].root) {
        /* Only the programs the root starts say so (the tests' scripts
         * wait for the line); a fork's child's exit is its parent's wait. */
        printf("procstub: pid %d marked its exit, status %d\n", (int)table.p[p->index].pid, status);
    }
    PF(PF_MARK_OUT);
    LEAVE(err);
}

kern_return_t S_proc_getpgrp(procstub_proc_t p, pid_t pid, pid_t *pgrp)
{
    ENTER(p);
    LEAVE(pt_getpgrp(&table, p->index, pid, pgrp));
}

kern_return_t S_proc_setpgrp(procstub_proc_t p, pid_t pid, pid_t pgrp)
{
    ENTER(p);
    int err = pt_setpgrp(&table, p->index, pid, pgrp);
    if (!err) {
        pthread_cond_signal(&notice_cv); /* the notifier's msg_proc_newids */
    }
    LEAVE(err);
}

kern_return_t S_proc_getsid(procstub_proc_t p, pid_t pid, pid_t *sid)
{
    ENTER(p);
    LEAVE(pt_getsid(&table, p->index, pid, sid));
}

kern_return_t S_proc_getpgrppids(procstub_proc_t p, pid_t pgrp, pidarray_t *pidset, mach_msg_type_number_t *pidsetCnt)
{
    ENTER(p);
    /* Into the array the server's stub offers (*PIDSETCNT entries of it,
     * more than the table has processes); never more than it holds. */
    uint32_t n = 0;
    int err = pt_getpgrppids(&table, p->index, pgrp, *pidset, *pidsetCnt, &n);
    if (!err && n > *pidsetCnt) {
        err = ENOMEM;
    }
    if (!err) {
        *pidsetCnt = n;
    }
    LEAVE(err);
}

kern_return_t S_proc_getsidport(procstub_proc_t p, mach_port_t *sessport, mach_msg_type_name_t *sessportPoly)
{
    ENTER(p);
    pid_t sid = 0;
    int err = pt_session(&table, p->index, &sid);
    if (err) {
        LEAVE(err);
    }
    int free_slot = -1;
    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
        if (sessions[k].pi != NULL && sessions[k].sid == sid) {
            *sessport = ports_get_right(sessions[k].pi);
            *sessportPoly = MACH_MSG_TYPE_MAKE_SEND;
            LEAVE(0);
        }
        if (sessions[k].pi == NULL && free_slot < 0) {
            free_slot = (int)k;
        }
    }
    /* The session's first asking: its port made. (A slot is free: a
     * session has a process, and there are no more of those than
     * slots.) */
    struct port_info *pi;
    if (free_slot < 0 || ports_create_port(sess_class, bucket, sizeof *pi, &pi) != 0) {
        LEAVE(ENOMEM);
    }
    sessions[free_slot].sid = sid;
    sessions[free_slot].pi = pi;
    *sessport = ports_get_right(pi);
    *sessportPoly = MACH_MSG_TYPE_MAKE_SEND;
    LEAVE(0);
}

/* ---- Phase 7 step 6: fork, wait (the design's item 5) ---- */

/* A task capability a client sends: its identity, if it is one with
 * GRANT alone (proof of a task: procstub never holds more, 0034's
 * amendment); else 0. */
static uint64_t proof_of(mach_port_t task)
{
    uint32_t type, rights;
    uint64_t ident;
    if (cap_of(task, &type, &rights, &ident) != 0 || type != CAP_TASK || rights != CAP_GRANT) {
        return 0;
    }
    return ident;
}

kern_return_t S_proc_child(procstub_proc_t p, mach_port_t child)
{
    PF_NEW();
    PF(PF_CHILD_IN);
    ENTER(p);
    uint64_t ident = proof_of(child);
    if (ident == 0) {
        LEAVE(EINVAL);
    }
    tasks_known();
    int c = -1;
    int err = pt_child(&table, p->index, ident, &c);
    if (err) {
        LEAVE(err);
    }
    struct procstub_proc *cp;
    if (ports_create_port(proc_class, bucket, sizeof *cp, &cp) != 0) {
        pt_remove(&table, c);
        LEAVE(ENOMEM);
    }
    cp->index = c;
    procs[c] = cp;
    ref_held[c] = 1; /* until proc_task2proc hands its port out */
    msgports[c] = MACH_PORT_NULL;
    tasks[c] = child; /* kept */
    PF(PF_CHILD_SAY);
    PF(PF_CHILD_SAID);
    PF(PF_CHILD_OUT);
    LEAVE(0);
}

kern_return_t S_proc_task2proc(procstub_proc_t p, mach_port_t task, mach_port_t *proc, mach_msg_type_name_t *procPoly)
{
    PF(PF_PROC_IN);
    ENTER(p);
    uint64_t ident = proof_of(task);
    tasks_known();
    int q = -1;
    int err = ident == 0 ? EINVAL : pt_task2proc(&table, p->index, ident, &q);
    if (err) {
        LEAVE(err);
    }
    if (procs[q] == NULL) {
        LEAVE(ESRCH); /* (its port gone: it is dying) */
    }
    *proc = ports_get_right(procs[q]);
    *procPoly = MACH_MSG_TYPE_MAKE_SEND;
    if (ref_held[q]) {
        /* Its port given: its senders keep it now, and their going is its
         * death. */
        ports_port_deref(procs[q]);
        ref_held[q] = 0;
    }
    mach_port_deallocate(mach_task_self(), task);
    PF(PF_PROC_OUT);
    LEAVE(0);
}

kern_return_t S_proc_task2pid(procstub_proc_t p, mach_port_t task, pid_t *pid)
{
    PF(PF_PID_IN);
    ENTER(p);
    uint64_t ident = proof_of(task);
    tasks_known();
    for (unsigned k = 0; ident != 0 && k < PROCSTUB_PROCS; k++) {
        if (table.p[k].used && !table.p[k].zombie && table.p[k].task == ident) {
            *pid = table.p[k].pid;
            mach_port_deallocate(mach_task_self(), task);
            PF(PF_PID_OUT);
            LEAVE(0);
        }
    }
    LEAVE(ident == 0 ? EINVAL : ESRCH);
}

kern_return_t S_proc_pid2task(procstub_proc_t p, pid_t pid, mach_port_t *task)
{
    ENTER(p);
    tasks_known();
    int q = -1;
    int err = pt_pid2task(&table, p->index, pid, &q);
    if (err) {
        LEAVE(err);
    }
    /* Proof, not control (GRANT alone); a zombie's: null. */
    *task = q >= 0 ? tasks[q] : MACH_PORT_NULL;
    LEAVE(0);
}

/* ---- Phase 7 step 7: exec and posix_spawn (the design's items 6, 7) ---- */

/* proc_reassign: the process's exec has a new task, named by its proof
 * (GRANT alone, as proc_child's). From here the process is that task: its
 * old proof and its message port are let go, so a kill waits for the new
 * program's (proc_getmsgport is held, as for a fork's child) and
 * proc_pid2task names the new task; whatever the old program's threads
 * still wait for here is dropped, they are about to end. The process's
 * port is the same one: the new task was given it by the old, and the
 * process dies when its last sender does. */
kern_return_t S_proc_reassign(procstub_proc_t p, mach_port_t newtask)
{
    ENTER(p);
    uint64_t ident = proof_of(newtask);
    if (ident == 0) {
        LEAVE(EINVAL);
    }
    tasks_known();
    int i = p->index;
    int err = pt_reassign(&table, i, ident);
    if (err) {
        LEAVE(err);
    }
    if (MACH_PORT_VALID(tasks[i])) {
        mach_port_deallocate(mach_task_self(), tasks[i]);
    }
    tasks[i] = newtask; /* kept */
    if (MACH_PORT_VALID(msgports[i])) {
        mach_port_deallocate(mach_task_self(), msgports[i]);
    }
    msgports[i] = MACH_PORT_NULL;
    held_of(i, 0);
    LEAVE(0);
}

/* proc_mark_exec: the process has called exec (posix_spawn's parent says
 * so of its child; an execve's proc_reassign says it itself). */
kern_return_t S_proc_mark_exec(procstub_proc_t p)
{
    ENTER(p);
    LEAVE(pt_mark_exec(&table, p->index));
}

kern_return_t S_proc_mod_stopchild(procstub_proc_t p, int doit)
{
#ifdef JOIST_FORK_TIMING
    pf_report();
#endif
    ENTER(p);
    LEAVE(pt_mod_stopchild(&table, p->index, doit));
}

kern_return_t S_proc_wait(procstub_proc_t p, mach_port_t reply, mach_msg_type_name_t reply_poly, pid_t pid,
                          int options, int *status, int *sigcode, rusage_t *rusage, pid_t *pid_status)
{
    PF(PF_WAIT_IN);
    ENTER(p);
    int q = -1, st = 0, sc = 0;
    int32_t got = 0;
    int err = pt_wait(&table, p->index, pid, options, &q, &got, &st, &sc);
    if (err == 0) {
        *status = st;
        *sigcode = sc;
        memset(rusage, 0, sizeof *rusage);
        *pid_status = got;
        if (!table.p[q].used) {
            session_gc();
            pthread_cond_signal(&notice_cv); /* (as waits_check) */
        }
        LEAVE(0);
    }
    if (err != PT_WAIT_LATER) {
        LEAVE(err); /* EAGAIN (WNOHANG: glibc's 0), ECHILD, EINVAL */
    }
    int h = held_new();
    if (h < 0 || __joist_mig_reply_hold(&held[h].reply) != 0) {
        LEAVE(ENOMEM);
    }
    held[h].kind = HELD_WAIT;
    held[h].proc = p->index;
    held[h].pid = pid;
    held[h].options = options;
    LEAVE(MIG_NO_REPLY);
}

/* ---- SIGCHLD: the notifier ---- */

/* msg_sig_post, as glibc's user stub writes it (RPC_msg_sig_post.c), with
 * a timeout: a parent that doesn't answer costs this thread its 100 ms,
 * never the serving thread. */
static int sig_post_timed(mach_port_t port, int signo, natural_t sigcode, mach_port_t refport, uint64_t ms)
{
    struct joist_mig_body b;
    uint64_t buf[JOIST_MIG_BUF_WORDS];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.buf = buf;
    b.at = b.end = 0;
    if (joist_mig_put(&b, &signo, sizeof signo) != 0 || joist_mig_put(&b, &sigcode, sizeof sigcode) != 0 ||
        joist_mig_right(&m, (uint32_t)refport, MACH_MSG_TYPE_COPY_SEND) != 0) {
        return JOIST_MIG_BAD_ARGUMENTS;
    }
    m.r[0] = 23000; /* msg_sig_post */
    joist_mig_send(&m, &b);
    int e = joist_mig_call_timed((uint32_t)port, &m, ms);
    return e != 0 ? e : (int)joist_mig_code(&m);
}

/* msg_proc_newids, as glibc's user stub writes it (RPC_msg_proc_newids.c),
 * with a timeout as above: what a process's setpgid waits for (the Hurd's
 * __setpgid waits for _hurd_pids_changed_stamp), and what tells it that
 * its parent, group or group's orphaned state changed. */
static int newids_timed(mach_port_t port, mach_port_t task, int32_t ppid, int32_t pgrp, int orphaned, uint64_t ms)
{
    struct joist_mig_body b;
    uint64_t buf[JOIST_MIG_BUF_WORDS];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.buf = buf;
    b.at = b.end = 0;
    if (joist_mig_right(&m, (uint32_t)task, MACH_MSG_TYPE_COPY_SEND) != 0 || joist_mig_put(&b, &ppid, sizeof ppid) != 0 ||
        joist_mig_put(&b, &pgrp, sizeof pgrp) != 0 || joist_mig_put(&b, &orphaned, sizeof orphaned) != 0) {
        return JOIST_MIG_BAD_ARGUMENTS;
    }
    m.r[0] = 23001; /* msg_proc_newids */
    joist_mig_send(&m, &b);
    int e = joist_mig_call_timed((uint32_t)port, &m, ms);
    return e != 0 ? e : (int)joist_mig_code(&m);
}

/* SIGCHLD's code on Joist (the design's item 5; Hurd's proc sends none,
 * glibc's trampoline.c decodes it): si_code in bits 0-3, si_status in
 * 4-11, the child's pid in 12-30 (0 if it is past them). */
static natural_t chld_code(int code, int status, int32_t pid)
{
    uint32_t p = pid > 0 && pid < (1 << 19) ? (uint32_t)pid : 0;
    return (natural_t)((uint32_t)(code & 0xf) | (uint32_t)(status & 0xff) << 4 | p << 12);
}

static void *notifier(void *arg)
{
    (void)arg;
    uint32_t from = 0, nfrom = 0;
    pthread_mutex_lock(&lock);
    for (;;) {
        int32_t pid = 0, ppid = 0, pgrp = 0;
        int code = 0, status = 0, orphaned = 0;
        tasks_known();
        /* A msg_proc_newids first (a setpgid waits for it), then a
         * SIGCHLD; each taken from the table, told outside the lock. */
        int k = pt_newids(&table, nfrom, &ppid, &pgrp, &orphaned);
        int ids = k >= 0;
        if (ids) {
            nfrom = (uint32_t)k + 1u;
        } else {
            k = pt_notice(&table, from, &pid, &code, &status);
            if (k < 0) {
                pthread_cond_wait(&notice_cv, &lock);
                continue;
            }
            from = (uint32_t)k + 1u;
        }
        mach_port_t mp = msgports[k], ref = tasks[k];
        int32_t whose = table.p[k].pid;
        if (!MACH_PORT_VALID(mp) || !MACH_PORT_VALID(ref)) {
            /* No message port, or no proof: nobody to tell. That was
             * the try: the parent's waits for those children go on. */
            if (!ids) {
                pt_notice_tried(&table, k, whose);
                waits_check();
            }
            continue;
        }
        mach_port_mod_refs(mach_task_self(), mp, MACH_PORT_RIGHT_SEND, 1);
        mach_port_mod_refs(mach_task_self(), ref, MACH_PORT_RIGHT_SEND, 1);
        pthread_mutex_unlock(&lock);
        /* One that couldn't be sent (no answer in 100 ms, or the port dead:
         * its process in an exec, whose signal thread serves nothing until
         * the exec has failed or the new program has a message port) is
         * kept in the table until the process sets a message port, never
         * lost (pt_notice_failed, pt_newids_failed). */
        int err = ids ? newids_timed(mp, ref, ppid, pgrp, orphaned, 100)
                      : sig_post_timed(mp, SIGCHLD, chld_code(code, status, pid), ref, 100);
        mach_port_deallocate(mach_task_self(), mp);
        mach_port_deallocate(mach_task_self(), ref);
        pthread_mutex_lock(&lock);
        if (err && ids) {
            pt_newids_failed(&table, k, whose);
        } else if (err) {
            pt_notice_failed(&table, k, whose, pid, code, status);
        }
        if (!ids) {
            /* The post was tried (answered, refused or timed out): the
             * parent's waits for the children it stood for are answered
             * now, never before it (the owner, 2026-12-31: no handler
             * sees, after a wait returned, the SIGCHLD of a child
             * already waited for). */
            pt_notice_tried(&table, k, whose);
            waits_check();
        }
    }
    return NULL;
}

int process_server(struct joist_mig_msg *in, struct joist_mig_msg *out);

static int demux(struct joist_mig_msg *in, struct joist_mig_msg *out)
{
    if (joist_mig_code(in) == INTERRUPT_OPERATION_ID) {
        /* A process's interrupt_operation (glibc's: a signal for the
         * thread waiting in a call to us): its held requests answered
         * EINTR, as the Hurd's proc's waits return when interrupted. */
        procstub_proc_t p = procstub_begin_payload(in->badge);
        if (p != NULL) {
            pthread_mutex_lock(&lock);
            held_of(p->index, EINTR);
            pthread_mutex_unlock(&lock);
            procstub_end(p);
        }
    }
    return process_server(in, out) || ports_interrupt_server(in, out);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    pt_init(&table, (struct pt_errors){.esrch = ESRCH,
                                       .einval = EINVAL,
                                       .eperm = EPERM,
                                       .enomem = ENOMEM,
                                       .echild = ECHILD,
                                       .eagain = EAGAIN,
                                       .ebusy = EBUSY,
                                       .eacces = EACCES});
    proc_class = ports_create_class(proc_clean, NULL);
    sess_class = ports_create_class(NULL, NULL);
    bucket = ports_create_bucket();
    if (proc_class == NULL || sess_class == NULL || bucket == NULL) {
        printf("procstub: no port class or bucket\n");
        return 1;
    }
    int two = argc == 2 && strcmp(argv[1], "2") == 0;
    pthread_mutex_lock(&lock);
    struct procstub_proc *first = proc_new(NULL);
    struct procstub_proc *second = two && first != NULL ? proc_new(first) : NULL;
    if (first != NULL) {
        tasks[first->index] = PROCSTUB_SLOT_TASK1; /* (filled by the root) */
    }
    if (second != NULL) {
        tasks[second->index] = PROCSTUB_SLOT_TASK2;
    }
    pthread_mutex_unlock(&lock);
    mach_port_t boot = MACH_PORT_NULL;
    error_t err = task_get_bootstrap_port(mach_task_self(), &boot);
    if (first == NULL || (two && second == NULL) || err || !MACH_PORT_VALID(boot)) {
        printf("procstub: no first process or no bootstrap port\n");
        return 1;
    }
    pthread_t nt;
    if (pthread_create(&nt, NULL, notifier, NULL) != 0) {
        printf("procstub: no notifier thread\n");
        return 1;
    }
    pthread_detach(nt);
    printf("procstub: serving, the first process is pid %d\n", (int)table.p[first->index].pid);
    err = stub_register(boot, STUBREG_PROC, ports_get_right(first));
    ports_port_deref(first);
    if (!err && second != NULL) {
        printf("procstub: a second process, pid %d\n", (int)table.p[second->index].pid);
        err = stub_register(boot, STUBREG_PROC2, ports_get_right(second));
        ports_port_deref(second);
    }
    if (err) {
        printf("procstub: stub_register: %s\n", strerror(err));
        return 1;
    }
    ports_manage_port_operations_one_thread(bucket, demux, 0);
    return 0;
}
