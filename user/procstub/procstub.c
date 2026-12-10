/* SPDX-License-Identifier: GPL-3.0-only */
/* procstub.c - the stub process server (Phase 7 step 4; docs/phase7-plan.md,
 * choice 2; decision 0034, item 1): the part of the Hurd's process.defs
 * that glibc calls, served with joistmig's server from the Hurd's own file
 * (tools/phase7/stubs.sh) and the Hurd's libports, so that glibc's
 * sysdeps/mach/hurd code runs as it is until Phase 8 brings the Hurd's
 * proc behind the same interface.
 *
 * A fixed table of processes (PROCSTUB_PROCS; 0034's bound): pid, parent,
 * process group, session, the message port, where its arguments are, its
 * exit status. Pids go from 2 upward and are never used again within a
 * run. A process's port is a libports port on its record.
 *
 * Step 4 serves what a program with a process port does without fork,
 * exec or signals between processes: proc_getpids, proc_getpgrp,
 * proc_getsid (getpid, getppid, getpgrp, getsid), proc_setmsgport and
 * proc_getmsgport (glibc gives its signal thread's port at start),
 * proc_set_arg_locations and proc_get_arg_locations, proc_mark_exit
 * (_exit). "Each is added when a step needs it, with a test" (0034):
 * proc_child, proc_wait, proc_task2proc, the dead-name notice on a task
 * and SIGCHLD come with fork (step 6), proc_dostop and the stop marks
 * with signals (step 5). Every other routine is answered MIG_BAD_ID,
 * glibc's EOPNOTSUPP.
 *
 * The first program's record (pid 2, its parent pid 1, which is nobody) is
 * made at start and its port handed to the root (stubreg.defs), which
 * gives it to the program it starts as INIT_PORT_PROC.
 *
 * It never waits on a client: one thread serves, each routine runs to its
 * end, and it calls nobody but the console and, once, the root. */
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
#include "process_S.h"
#include "stubreg_U.h"

#ifndef PROCSTUB_PROCS
#define PROCSTUB_PROCS 64u
#endif
#define FIRST_PID 2

struct procstub_proc {
    struct port_info pi;
    pid_t pid, ppid, pgrp, sid;
    mach_port_t msgport; /* a send right, or null */
    vm_address_t argv, envp;
    int exited, status, sigcode;
};

/* The live records, and those whose port is gone but whose status a
 * parent may still ask for (step 6): by pid. */
static struct procstub_proc *procs[PROCSTUB_PROCS];
static pid_t next_pid = FIRST_PID;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct port_class *proc_class;
static struct port_bucket *bucket;

static struct procstub_proc *by_pid(pid_t pid)
{
    for (unsigned i = 0; i < PROCSTUB_PROCS; i++) {
        if (procs[i] != NULL && procs[i]->pid == pid) {
            return procs[i];
        }
    }
    return NULL;
}

/* A new process, PARENT's child (null: the first, pid 1's): its record,
 * with a libports reference for the caller, or null (the table is full). */
static struct procstub_proc *proc_new(struct procstub_proc *parent)
{
    for (unsigned i = 0; i < PROCSTUB_PROCS; i++) {
        if (procs[i] == NULL) {
            struct procstub_proc *p;
            if (ports_create_port(proc_class, bucket, sizeof *p, &p) != 0) {
                return NULL;
            }
            memset((char *)p + sizeof p->pi, 0, sizeof *p - sizeof p->pi);
            p->pid = next_pid++;
            p->ppid = parent != NULL ? parent->pid : 1;
            p->pgrp = parent != NULL ? parent->pgrp : p->pid;
            p->sid = parent != NULL ? parent->sid : p->pid;
            p->msgport = MACH_PORT_NULL;
            procs[i] = p;
            return p;
        }
    }
    return NULL;
}

/* A process's port lost its last sender: the process is gone (its task's
 * death drops its send right). Its record leaves the table. */
static void proc_clean(void *v)
{
    struct procstub_proc *p = v;
    pthread_mutex_lock(&lock);
    for (unsigned i = 0; i < PROCSTUB_PROCS; i++) {
        if (procs[i] == p) {
            procs[i] = NULL;
        }
    }
    if (MACH_PORT_VALID(p->msgport)) {
        mach_port_deallocate(mach_task_self(), p->msgport);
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
    *pid = p->pid;
    *ppid = p->ppid;
    /* Orphaned: its group has no member whose parent is in another group
     * of the same session. The first program's parent is nobody. */
    struct procstub_proc *parent = by_pid(p->ppid);
    *orphaned = parent == NULL || parent->sid != p->sid || parent->pgrp == p->pgrp;
    LEAVE(0);
}

kern_return_t S_proc_setmsgport(procstub_proc_t p, mach_port_t reply, mach_msg_type_name_t reply_poly,
                                mach_port_t newmsgport, mach_port_t *oldmsgport, mach_msg_type_name_t *old_poly)
{
    ENTER(p);
    *oldmsgport = p->msgport;
    *old_poly = MACH_MSG_TYPE_MOVE_SEND;
    p->msgport = newmsgport;
    LEAVE(0);
}

kern_return_t S_proc_getmsgport(procstub_proc_t p, mach_port_t reply, mach_msg_type_name_t reply_poly, pid_t pid,
                                mach_port_t *msgport, mach_msg_type_name_t *poly)
{
    ENTER(p);
    struct procstub_proc *q = by_pid(pid);
    if (q == NULL || q->exited) {
        LEAVE(ESRCH);
    }
    *msgport = q->msgport;
    *poly = MACH_MSG_TYPE_COPY_SEND;
    LEAVE(0);
}

kern_return_t S_proc_set_arg_locations(procstub_proc_t p, vm_address_t argv, vm_address_t envp)
{
    ENTER(p);
    p->argv = argv;
    p->envp = envp;
    LEAVE(0);
}

kern_return_t S_proc_get_arg_locations(procstub_proc_t p, vm_address_t *argv, vm_address_t *envp)
{
    ENTER(p);
    *argv = p->argv;
    *envp = p->envp;
    LEAVE(0);
}

kern_return_t S_proc_mark_exit(procstub_proc_t p, int status, int sigcode)
{
    ENTER(p);
    if (WIFSTOPPED(status)) {
        LEAVE(EINVAL);
    }
    p->exited = 1;
    p->status = status;
    p->sigcode = sigcode;
    printf("procstub: pid %d marked its exit, status %d\n", (int)p->pid, status);
    LEAVE(0);
}

kern_return_t S_proc_getpgrp(procstub_proc_t p, pid_t pid, pid_t *pgrp)
{
    ENTER(p);
    struct procstub_proc *q = pid == 0 ? p : by_pid(pid);
    if (q == NULL) {
        LEAVE(ESRCH);
    }
    *pgrp = q->pgrp;
    LEAVE(0);
}

kern_return_t S_proc_getsid(procstub_proc_t p, pid_t pid, pid_t *sid)
{
    ENTER(p);
    struct procstub_proc *q = pid == 0 ? p : by_pid(pid);
    if (q == NULL) {
        LEAVE(ESRCH);
    }
    *sid = q->sid;
    LEAVE(0);
}

int process_server(struct joist_mig_msg *in, struct joist_mig_msg *out);

static int demux(struct joist_mig_msg *in, struct joist_mig_msg *out)
{
    return process_server(in, out) || ports_interrupt_server(in, out);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    proc_class = ports_create_class(proc_clean, NULL);
    bucket = ports_create_bucket();
    if (proc_class == NULL || bucket == NULL) {
        printf("procstub: no port class or bucket\n");
        return 1;
    }
    pthread_mutex_lock(&lock);
    struct procstub_proc *first = proc_new(NULL);
    pthread_mutex_unlock(&lock);
    mach_port_t boot = MACH_PORT_NULL;
    error_t err = task_get_bootstrap_port(mach_task_self(), &boot);
    if (first == NULL || err || !MACH_PORT_VALID(boot)) {
        printf("procstub: no first process or no bootstrap port\n");
        return 1;
    }
    printf("procstub: serving, the first process is pid %d\n", (int)first->pid);
    err = stub_register(boot, STUBREG_PROC, ports_get_right(first));
    ports_port_deref(first);
    if (err) {
        printf("procstub: stub_register: %s\n", strerror(err));
        return 1;
    }
    ports_manage_port_operations_one_thread(bucket, demux, 0);
    return 0;
}
