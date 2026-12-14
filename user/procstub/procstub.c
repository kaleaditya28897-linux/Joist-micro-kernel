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
 * proc_mark_stop and proc_mark_cont. "Each is added when a step needs it,
 * with a test" (0034): proc_child, proc_wait, proc_task2proc, the
 * dead-name notice on a task and SIGCHLD come with fork (step 6). Every
 * other routine is answered MIG_BAD_ID, glibc's EOPNOTSUPP.
 *
 * procstub holds no task and no thread (0034): proc_pid2task isn't served
 * (glibc takes its own task port for its own pid, sysdeps/joist/kill.c),
 * and proc_dostop suspends nothing: glibc stops its own threads on Joist
 * (sysdeps/joist/hurdsig.c) and tells procstub, which checks the request
 * and gives the thread port back.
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
 * end, and it calls nobody but the console and, at start, the root. */
#include <errno.h>
#include <hurd.h>
#include <hurd/hurd_types.h>
#include <hurd/ports.h>
#include <mach.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include "procstub.h"
#include "proctab.h"
#include "process_S.h"
#include "stubreg_U.h"

struct procstub_proc {
    struct port_info pi;
    int index; /* its record in the table */
};

static struct pt_table table;
/* By a record's index: its port's object, its message port (a send right,
 * or null). */
static struct procstub_proc *procs[PROCSTUB_PROCS];
static mach_port_t msgports[PROCSTUB_PROCS];
/* The sessions' ports: at most one a process. */
static struct {
    pid_t sid;
    struct port_info *pi;
} sessions[PROCSTUB_PROCS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct port_class *proc_class, *sess_class;
static struct port_bucket *bucket;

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
    return p;
}

/* A process's port lost its last sender: the process is gone (its task's
 * death drops its send right). Its record leaves the table, and its
 * session's port goes with the session's last process. */
static void proc_clean(void *v)
{
    struct procstub_proc *p = v;
    pthread_mutex_lock(&lock);
    int i = p->index;
    if (i >= 0 && (unsigned)i < PROCSTUB_PROCS && procs[i] == p) {
        pid_t sid = 0;
        (void)pt_session(&table, i, &sid);
        procs[i] = NULL;
        if (MACH_PORT_VALID(msgports[i])) {
            mach_port_deallocate(mach_task_self(), msgports[i]);
        }
        msgports[i] = MACH_PORT_NULL;
        pt_remove(&table, i);
        int left = 0;
        for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
            pid_t s = 0;
            left |= pt_session(&table, (int)k, &s) == 0 && s == sid;
        }
        for (unsigned k = 0; !left && k < PROCSTUB_PROCS; k++) {
            if (sessions[k].pi != NULL && sessions[k].sid == sid) {
                ports_destroy_right(sessions[k].pi);
                ports_port_deref(sessions[k].pi);
                sessions[k].pi = NULL;
            }
        }
    }
    pthread_mutex_unlock(&lock);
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
    ENTER(p);
    LEAVE(pt_getpids(&table, p->index, pid, ppid, orphaned));
}

kern_return_t S_proc_setmsgport(procstub_proc_t p, mach_port_t reply, mach_msg_type_name_t reply_poly,
                                mach_port_t newmsgport, mach_port_t *oldmsgport, mach_msg_type_name_t *old_poly)
{
    ENTER(p);
    /* The new one may be null (none) or a send right: kept as it came;
     * the old one goes back to its owner. */
    if (newmsgport == MACH_PORT_DEAD) {
        LEAVE(EINVAL);
    }
    *oldmsgport = msgports[p->index];
    *old_poly = MACH_MSG_TYPE_MOVE_SEND;
    msgports[p->index] = newmsgport;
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
    ENTER(p);
    int err = pt_mark_exit(&table, p->index, status, sigcode);
    if (!err) {
        printf("procstub: pid %d marked its exit, status %d\n", (int)table.p[p->index].pid, status);
    }
    LEAVE(err);
}

kern_return_t S_proc_getpgrp(procstub_proc_t p, pid_t pid, pid_t *pgrp)
{
    ENTER(p);
    LEAVE(pt_getpgrp(&table, p->index, pid, pgrp));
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
     * session has a live process, and there are no more of those than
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

int process_server(struct joist_mig_msg *in, struct joist_mig_msg *out);

static int demux(struct joist_mig_msg *in, struct joist_mig_msg *out)
{
    return process_server(in, out) || ports_interrupt_server(in, out);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    pt_init(&table, (struct pt_errors){.esrch = ESRCH, .einval = EINVAL, .eperm = EPERM, .enomem = ENOMEM});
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
    pthread_mutex_unlock(&lock);
    mach_port_t boot = MACH_PORT_NULL;
    error_t err = task_get_bootstrap_port(mach_task_self(), &boot);
    if (first == NULL || (two && second == NULL) || err || !MACH_PORT_VALID(boot)) {
        printf("procstub: no first process or no bootstrap port\n");
        return 1;
    }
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
