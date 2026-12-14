/* SPDX-License-Identifier: GPL-3.0-only */
/* proctab.c - procstub's table of processes (proctab.h). Every argument is
 * a client's: an index is checked before it is used, a pid is looked up,
 * a count bounds every array written, a signal number and a wait status
 * are ones the marks can hold. */
#include "proctab.h"

#define WSTOPPED_BYTE 0x7f /* a wait status whose low byte is this: stopped */

static int valid(const struct pt_table *t, int i)
{
    return i >= 0 && (uint32_t)i < PROCSTUB_PROCS && t->p[i].used;
}

void pt_init(struct pt_table *t, struct pt_errors e)
{
    for (uint32_t i = 0; i < PROCSTUB_PROCS; i++) {
        t->p[i] = (struct pt_proc){0};
    }
    t->next_pid = PT_FIRST_PID;
    t->e = e;
}

int pt_new(struct pt_table *t, int parent)
{
    if (parent != -1 && !valid(t, parent)) {
        return -1;
    }
    if (t->next_pid < PT_FIRST_PID || t->next_pid == INT32_MAX) {
        return -1; /* no pid left: never used again */
    }
    for (uint32_t i = 0; i < PROCSTUB_PROCS; i++) {
        if (!t->p[i].used) {
            struct pt_proc *p = &t->p[i];
            *p = (struct pt_proc){0};
            p->used = 1;
            p->pid = t->next_pid++;
            p->ppid = parent != -1 ? t->p[parent].pid : 1;
            p->pgrp = parent != -1 ? t->p[parent].pgrp : p->pid;
            p->sid = parent != -1 ? t->p[parent].sid : p->pid;
            return (int)i;
        }
    }
    return -1;
}

void pt_remove(struct pt_table *t, int i)
{
    if (valid(t, i)) {
        t->p[i] = (struct pt_proc){0};
    }
}

int pt_by_pid(const struct pt_table *t, int32_t pid)
{
    if (pid < PT_FIRST_PID) {
        return -1;
    }
    for (uint32_t i = 0; i < PROCSTUB_PROCS; i++) {
        if (t->p[i].used && t->p[i].pid == pid) {
            return (int)i;
        }
    }
    return -1;
}

int pt_getpids(const struct pt_table *t, int i, int32_t *pid, int32_t *ppid, int *orphaned)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    const struct pt_proc *p = &t->p[i];
    *pid = p->pid;
    *ppid = p->ppid;
    /* Orphaned: its group has no member whose parent is in another group
     * of the same session. The first program's parent is nobody. */
    *orphaned = 1;
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        const struct pt_proc *m = &t->p[k];
        if (!m->used || m->pgrp != p->pgrp) {
            continue;
        }
        int par = pt_by_pid(t, m->ppid);
        if (par >= 0 && t->p[par].sid == m->sid && t->p[par].pgrp != m->pgrp) {
            *orphaned = 0;
        }
    }
    return 0;
}

/* The record a routine names by PID (0: the caller's own), or -1. */
static int named(const struct pt_table *t, int i, int32_t pid)
{
    return pid == 0 ? i : pt_by_pid(t, pid);
}

int pt_getpgrp(const struct pt_table *t, int i, int32_t pid, int32_t *pgrp)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    int q = named(t, i, pid);
    if (q < 0) {
        return t->e.esrch;
    }
    *pgrp = t->p[q].pgrp;
    return 0;
}

int pt_getsid(const struct pt_table *t, int i, int32_t pid, int32_t *sid)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    int q = named(t, i, pid);
    if (q < 0) {
        return t->e.esrch;
    }
    *sid = t->p[q].sid;
    return 0;
}

int pt_getpgrppids(const struct pt_table *t, int i, int32_t pgrp, int32_t *pids, uint32_t max, uint32_t *n)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    if (pgrp < 0) {
        return t->e.einval;
    }
    if (pgrp == 0) {
        pgrp = t->p[i].pgrp;
    }
    uint32_t count = 0;
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        if (t->p[k].used && t->p[k].pgrp == pgrp) {
            if (count < max) {
                pids[count] = t->p[k].pid;
            }
            count++;
        }
    }
    if (count == 0) {
        return t->e.esrch;
    }
    *n = count;
    return 0;
}

int pt_msgport_of(const struct pt_table *t, int i, int32_t pid, int *q)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    int k = pt_by_pid(t, pid);
    if (k < 0 || t->p[k].exited) {
        return t->e.esrch;
    }
    *q = k;
    return 0;
}

int pt_set_arg_locations(struct pt_table *t, int i, uint64_t argv, uint64_t envp)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    t->p[i].argv = argv;
    t->p[i].envp = envp;
    return 0;
}

int pt_get_arg_locations(const struct pt_table *t, int i, uint64_t *argv, uint64_t *envp)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    *argv = t->p[i].argv;
    *envp = t->p[i].envp;
    return 0;
}

int pt_setowner(struct pt_table *t, int i, uint32_t owner, int clear)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    if (clear != 0 && clear != 1) {
        return t->e.einval;
    }
    /* The process's own port asks: it says who it is (no auth server
     * yet to say otherwise; the Hurd's proc takes it from one). */
    t->p[i].owned = !clear;
    t->p[i].owner = clear ? 0 : owner;
    return 0;
}

int pt_dostop(struct pt_table *t, int i, int have_thread)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    /* The thread to leave running: the Hurd's proc suspends every other
     * thread of the task; procstub has no right to them (0034) and glibc
     * stops them itself on Joist. A request without the thread is not
     * one glibc makes. */
    if (!have_thread) {
        return t->e.einval;
    }
    if (t->p[i].exited) {
        return t->e.esrch;
    }
    return 0;
}

int pt_mark_stop(struct pt_table *t, int i, int signo, int sigcode)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    if (signo < 1 || signo > PT_MAX_SIGNO) {
        return t->e.einval;
    }
    if (t->p[i].exited) {
        return t->e.esrch;
    }
    t->p[i].stopped = 1;
    t->p[i].status = (signo << 8) | WSTOPPED_BYTE; /* W_STOPCODE */
    t->p[i].sigcode = sigcode;
    return 0;
}

int pt_mark_cont(struct pt_table *t, int i)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    if (t->p[i].exited) {
        return t->e.esrch;
    }
    t->p[i].stopped = 0;
    return 0;
}

int pt_mark_exit(struct pt_table *t, int i, int status, int sigcode)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    /* A wait status of an exit or of a death by a signal, as glibc makes
     * them (16 bits); "stopped" is proc_mark_stop's. */
    if ((status & 0xff) == WSTOPPED_BYTE || (status & ~0xffff) != 0) {
        return t->e.einval;
    }
    t->p[i].exited = 1;
    t->p[i].stopped = 0;
    t->p[i].status = status;
    t->p[i].sigcode = sigcode;
    return 0;
}

int pt_session(const struct pt_table *t, int i, int32_t *sid)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    *sid = t->p[i].sid;
    return 0;
}

int pt_check(const struct pt_table *t)
{
    if (t->next_pid < PT_FIRST_PID) {
        return 0;
    }
    for (uint32_t i = 0; i < PROCSTUB_PROCS; i++) {
        const struct pt_proc *p = &t->p[i];
        if (!p->used) {
            continue;
        }
        /* Its pid is one given out, and nobody else's. */
        if (p->pid < PT_FIRST_PID || p->pid >= t->next_pid || p->ppid < 1 || p->ppid >= p->pid) {
            return 0;
        }
        for (uint32_t k = i + 1; k < PROCSTUB_PROCS; k++) {
            if (t->p[k].used && t->p[k].pid == p->pid) {
                return 0;
            }
        }
        /* A group and a session are named by a pid given out. */
        if (p->pgrp < PT_FIRST_PID || p->pgrp >= t->next_pid || p->sid < PT_FIRST_PID || p->sid >= t->next_pid) {
            return 0;
        }
        /* Not both stopped and gone; a stopped one's status says so. */
        if (p->exited && p->stopped) {
            return 0;
        }
        if (p->stopped && (p->status & 0xff) != WSTOPPED_BYTE) {
            return 0;
        }
        if (p->exited && (p->status & 0xff) == WSTOPPED_BYTE) {
            return 0;
        }
    }
    return 1;
}
