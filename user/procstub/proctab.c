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
    if (parent != -1 && (!valid(t, parent) || t->p[parent].zombie)) {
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
            p->given = 1; /* (its port is handed to the root at start) */
            p->root = 1;
            return (int)i;
        }
    }
    return -1;
}

void pt_remove(struct pt_table *t, int i)
{
    /* (procstub.c undoes a record it just made: one with no child.) */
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

/* ---- msg_proc_newids: who is told that their ids changed ---- */

/* Whether each record's group is orphaned (pt_getpids' rule: no member
 * whose parent is in another group of the same session), in O[k]. */
static void orphaned_all(const struct pt_table *t, uint8_t *o)
{
    uint8_t link[PROCSTUB_PROCS];
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        const struct pt_proc *m = &t->p[k];
        int par = m->used ? pt_by_pid(t, m->ppid) : -1;
        link[k] = par >= 0 && t->p[par].sid == m->sid && t->p[par].pgrp != m->pgrp;
    }
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        o[k] = 1;
        for (uint32_t j = 0; t->p[k].used && j < PROCSTUB_PROCS; j++) {
            if (link[j] && t->p[j].used && t->p[j].pgrp == t->p[k].pgrp) {
                o[k] = 0;
            }
        }
    }
}

/* The ids of every record before a change (ids_before), and after it
 * the mark on each live one whose ids differ (ids_after). */
struct ids {
    int32_t pid[PROCSTUB_PROCS], ppid[PROCSTUB_PROCS], pgrp[PROCSTUB_PROCS];
    uint8_t orphaned[PROCSTUB_PROCS];
};

static void ids_before(const struct pt_table *t, struct ids *b)
{
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        b->pid[k] = t->p[k].used ? t->p[k].pid : 0;
        b->ppid[k] = t->p[k].ppid;
        b->pgrp[k] = t->p[k].pgrp;
    }
    orphaned_all(t, b->orphaned);
}

static void ids_after(struct pt_table *t, const struct ids *b)
{
    uint8_t o[PROCSTUB_PROCS];
    orphaned_all(t, o);
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        struct pt_proc *p = &t->p[k];
        if (p->used && !p->zombie && p->pid == b->pid[k] &&
            (p->ppid != b->ppid[k] || p->pgrp != b->pgrp[k] || o[k] != b->orphaned[k])) {
            p->newids = 1;
            p->ids_late = 0; /* a new change: tried again */
        }
    }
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

/* A SIGCHLD for the parent PAR about its child C: one pending at most
 * (signals don't queue), the latest child's. A zombie is told nothing.
 * The child's own SIGCHLD is owed from now (a wait reports nothing of it
 * until the post was tried). */
static void notify(struct pt_table *t, int par, int c, int code, int status)
{
    struct pt_proc *p = &t->p[par];
    if (p->zombie) {
        return;
    }
    p->notice = 1;
    p->late = 0; /* a new one: tried again */
    p->n_pid = t->p[c].pid;
    p->n_code = code;
    p->n_status = status;
    t->p[c].chld = PT_CHLD_OWED;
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
    t->p[i].reported = 0; /* a new stop, for a wait to see */
    /* Its parent told, as the Hurd's proc does, unless it said not to
     * (proc_mod_stopchild: SA_NOCLDSTOP). */
    int par = pt_by_pid(t, t->p[i].ppid);
    if (par >= 0 && !t->p[par].nostopchild) {
        notify(t, par, i, PT_CLD_STOPPED, signo);
    }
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

/* ---- Phase 7 step 6 ---- */

int pt_child(struct pt_table *t, int i, uint64_t task, int *q)
{
    if (!valid(t, i) || task == 0) {
        return t->e.einval;
    }
    if (t->p[i].zombie) {
        return t->e.einval; /* (a zombie has no task to fork with) */
    }
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        if (t->p[k].used && !t->p[k].zombie && t->p[k].task == task) {
            return t->e.ebusy; /* the Hurd's: a process already */
        }
    }
    int c = pt_new(t, i);
    if (c < 0) {
        return t->e.eagain; /* (fork's EAGAIN: POSIX's for a limit on processes) */
    }
    t->p[c].task = task;
    t->p[c].given = 0; /* until proc_task2proc */
    t->p[c].root = 0;
    t->p[c].fresh = 1; /* until its proc_setmsgport */
    *q = c;
    return 0;
}

int pt_task2proc(struct pt_table *t, int i, uint64_t task, int *q)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    for (uint32_t k = 0; task != 0 && k < PROCSTUB_PROCS; k++) {
        if (t->p[k].used && !t->p[k].zombie && t->p[k].task == task) {
            /* A process's port is power over it (its exit, its message
             * port, and its death unseen while somebody holds it), and the
             * proof is anyone's (proc_pid2task): only its own process's,
             * or its parent's for the fork that made it, once. */
            if ((int)k != i && (t->p[k].given || t->p[k].ppid != t->p[i].pid)) {
                return t->e.eperm;
            }
            t->p[k].given = 1;
            *q = (int)k;
            return 0;
        }
    }
    return t->e.esrch;
}

int pt_pid2task(const struct pt_table *t, int i, int32_t pid, int *q)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    int k = pt_by_pid(t, pid);
    if (k < 0) {
        return t->e.esrch;
    }
    if (t->p[k].zombie) {
        *q = -1;
        return 0;
    }
    if (t->p[k].task == 0) {
        return t->e.esrch;
    }
    *q = k;
    return 0;
}

int pt_set_msgport(struct pt_table *t, int i)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    t->p[i].fresh = 0;
    t->p[i].late = 0;
    t->p[i].ids_late = 0;
    if (t->p[i].notice) {
        /* A notice kept for this port is tried now: its child's SIGCHLD
         * is owed again, so a wait for that child comes after it. */
        int c = pt_by_pid(t, t->p[i].n_pid);
        if (c >= 0 && c != i && t->p[c].ppid == t->p[i].pid) {
            t->p[c].chld = PT_CHLD_OWED;
        }
    }
    return 0;
}

int pt_mod_stopchild(struct pt_table *t, int i, int doit)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    t->p[i].nostopchild = !doit;
    return 0;
}

/* Record K leaves the table, written in GONE. */
static void leave(struct pt_table *t, int k, int *gone, uint32_t *ngone)
{
    t->p[k] = (struct pt_proc){0};
    gone[(*ngone)++] = k;
}

void pt_died(struct pt_table *t, int i, int *gone, uint32_t *ngone)
{
    *ngone = 0;
    if (!valid(t, i) || t->p[i].zombie) {
        return;
    }
    struct ids b;
    ids_before(t, &b);
    struct pt_proc *p = &t->p[i];
    if (!p->exited) {
        p->status = 9; /* killed by SIGKILL (W_TERMSIG): it marked no exit */
        p->sigcode = 0;
    }
    p->exited = 1;
    p->stopped = 0;
    p->fresh = 0;
    p->notice = 0;
    p->newids = 0;
    p->late = 0;
    p->ids_late = 0;
    int par = pt_by_pid(t, p->ppid);
    if (par < 0) {
        leave(t, i, gone, ngone); /* pid 1's: reaped at once, as init would */
    } else {
        p->zombie = 1;
        int st = p->status;
        if ((st & 0x7f) == 0) {
            notify(t, par, i, PT_CLD_EXITED, (st >> 8) & 0xff);
        } else {
            notify(t, par, i, (st & 0x80) ? PT_CLD_DUMPED : PT_CLD_KILLED, st & 0x7f);
        }
    }
    /* Its children (and theirs, if one of them leaves) go to pid 1: a
     * zombie is reaped at once, and so is a child whose port was never
     * handed out (its fork never finished: it never ran). Until nothing
     * changes: a pass per generation, at most. */
    for (int changed = 1; changed;) {
        changed = 0;
        for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
            struct pt_proc *c = &t->p[k];
            if (!c->used || c->ppid == 1) {
                continue;
            }
            int cp = pt_by_pid(t, c->ppid);
            if (cp >= 0 && !t->p[cp].zombie) {
                continue;
            }
            if (c->zombie || !c->given) {
                leave(t, (int)k, gone, ngone);
            } else {
                c->ppid = 1;
                c->chld = PT_CHLD_NONE; /* nobody is told of it now */
            }
            changed = 1;
        }
    }
    ids_after(t, &b);
}

/* pt_wait, and pt_wait_interrupted (INTERRUPTED): the one reports a child
 * that owes no SIGCHLD, the other a child whose SIGCHLD is being tried. */
static int wait_for(struct pt_table *t, int i, int32_t pid, int options, int interrupted, int *q, int32_t *pid_out,
                    int *status, int *sigcode)
{
    if (!valid(t, i) || (options & ~(PT_WNOHANG | PT_WUNTRACED)) != 0) {
        return t->e.einval;
    }
    struct pt_proc *me = &t->p[i];
    int any = 0;
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        struct pt_proc *c = &t->p[k];
        if (!c->used || (int)k == i || c->ppid != me->pid) {
            continue;
        }
        int64_t want = pid;
        if (pid > 0 ? c->pid != pid : pid == 0 ? c->pgrp != me->pgrp : pid < -1 ? (int64_t)c->pgrp != -want : 0) {
            continue;
        }
        any = 1;
        if (c->chld != (interrupted ? PT_CHLD_TRYING : PT_CHLD_NONE)) {
            /* Its SIGCHLD first: nothing of it to report yet. (The
             * caller interrupted: the child whose SIGCHLD is on its way
             * to the caller now, and no other.) */
            continue;
        }
        if ((c->zombie || (c->stopped && !c->reported && (options & PT_WUNTRACED))) && me->notice &&
            me->n_pid == c->pid) {
            /* A notice kept for the caller's next message port names this
             * child (its post failed): reported by this wait, its SIGCHLD
             * is not sent after it. */
            me->notice = 0;
            me->late = 0;
        }
        if (c->zombie) {
            *q = (int)k;
            *pid_out = c->pid;
            *status = c->status;
            *sigcode = c->sigcode;
            struct ids b;
            ids_before(t, &b);
            t->p[k] = (struct pt_proc){0}; /* waited for: gone */
            ids_after(t, &b);
            return 0;
        }
        if (c->stopped && !c->reported && (options & PT_WUNTRACED)) {
            c->reported = 1;
            *q = (int)k;
            *pid_out = c->pid;
            *status = c->status;
            *sigcode = c->sigcode;
            return 0;
        }
    }
    if (interrupted) {
        return PT_WAIT_LATER; /* none whose SIGCHLD is on its way: EINTR is the caller's to say */
    }
    if (!any) {
        return t->e.echild;
    }
    return (options & PT_WNOHANG) ? t->e.eagain : PT_WAIT_LATER;
}

int pt_wait(struct pt_table *t, int i, int32_t pid, int options, int *q, int32_t *pid_out, int *status, int *sigcode)
{
    return wait_for(t, i, pid, options, 0, q, pid_out, status, sigcode);
}

int pt_wait_interrupted(struct pt_table *t, int i, int32_t pid, int options, int *q, int32_t *pid_out, int *status,
                        int *sigcode)
{
    return wait_for(t, i, pid, options, 1, q, pid_out, status, sigcode);
}

int pt_notice(struct pt_table *t, uint32_t from, int32_t *pid, int *code, int *status)
{
    for (uint32_t n = 0; n < PROCSTUB_PROCS; n++) {
        uint32_t k = (from + n) % PROCSTUB_PROCS;
        struct pt_proc *p = &t->p[k];
        if (p->used && p->notice && !p->fresh && !p->late) {
            p->notice = 0;
            *pid = p->n_pid;
            *code = p->n_code;
            *status = p->n_status;
            for (uint32_t c = 0; c < PROCSTUB_PROCS; c++) {
                if (t->p[c].used && t->p[c].ppid == p->pid && t->p[c].chld == PT_CHLD_OWED) {
                    t->p[c].chld = PT_CHLD_TRYING;
                }
            }
            return (int)k;
        }
    }
    return -1;
}

void pt_notice_tried(struct pt_table *t, int k, int32_t whose)
{
    if (!valid(t, k) || t->p[k].pid != whose) {
        return;
    }
    for (uint32_t c = 0; c < PROCSTUB_PROCS; c++) {
        if (t->p[c].used && t->p[c].ppid == whose && t->p[c].chld == PT_CHLD_TRYING) {
            t->p[c].chld = PT_CHLD_NONE;
        }
    }
}

int pt_setpgrp(struct pt_table *t, int i, int32_t pid, int32_t pgid)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    if (pgid < 0) {
        return t->e.einval;
    }
    int q = named(t, i, pid);
    if (q < 0 || t->p[q].zombie || (q != i && t->p[q].ppid != t->p[i].pid)) {
        return t->e.esrch;
    }
    struct pt_proc *p = &t->p[q];
    if (q != i && p->execd) {
        return t->e.eacces; /* a child that has called exec (POSIX) */
    }
    if (pgid == 0) {
        pgid = p->pid;
    }
    if (p->sid == p->pid || p->sid != t->p[i].sid) {
        return t->e.eperm;
    }
    if (pgid != p->pid) {
        int found = 0;
        for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
            if (t->p[k].used && t->p[k].pgrp == pgid && t->p[k].sid == t->p[i].sid) {
                found = 1;
            }
        }
        if (!found) {
            return t->e.eperm;
        }
    }
    struct ids b;
    ids_before(t, &b);
    p->pgrp = pgid;
    p->newids = 1; /* (told even if its group is the same, as the Hurd's) */
    p->ids_late = 0;
    ids_after(t, &b);
    return 0;
}

int pt_newids(struct pt_table *t, uint32_t from, int32_t *ppid, int32_t *pgrp, int *orphaned)
{
    for (uint32_t n = 0; n < PROCSTUB_PROCS; n++) {
        uint32_t k = (from + n) % PROCSTUB_PROCS;
        struct pt_proc *p = &t->p[k];
        if (p->used && p->newids && !p->fresh && !p->ids_late) {
            uint8_t o[PROCSTUB_PROCS];
            orphaned_all(t, o);
            p->newids = 0;
            *ppid = p->ppid;
            *pgrp = p->pgrp;
            *orphaned = o[k];
            return (int)k;
        }
    }
    return -1;
}

/* ---- Phase 7 step 7 ---- */

int pt_reassign(struct pt_table *t, int i, uint64_t task)
{
    if (!valid(t, i) || task == 0) {
        return t->e.einval;
    }
    struct pt_proc *p = &t->p[i];
    if (p->exited) {
        return t->e.esrch; /* it has marked its exit (a zombie has too) */
    }
    for (uint32_t k = 0; k < PROCSTUB_PROCS; k++) {
        if (t->p[k].used && !t->p[k].zombie && t->p[k].task == task) {
            return t->e.ebusy; /* a process already: itself too (no new task) */
        }
    }
    p->task = task;
    p->fresh = 1; /* until the new program's proc_setmsgport */
    p->stopped = 0;
    p->reported = 0;
    p->status = 0;
    p->sigcode = 0;
    p->argv = p->envp = 0;
    p->nostopchild = 0; /* SIGCHLD's action is the default again */
    p->late = 0;
    p->ids_late = 0;
    p->execd = 1;
    return 0;
}

int pt_mark_exec(struct pt_table *t, int i)
{
    if (!valid(t, i)) {
        return t->e.einval;
    }
    if (t->p[i].exited) {
        return t->e.esrch;
    }
    t->p[i].execd = 1;
    return 0;
}

void pt_notice_failed(struct pt_table *t, int k, int32_t whose, int32_t pid, int code, int status)
{
    if (!valid(t, k) || t->p[k].pid != whose || t->p[k].zombie) {
        return;
    }
    struct pt_proc *p = &t->p[k];
    if (p->notice) {
        return; /* a later one is there: that one is sent */
    }
    if (code < PT_CLD_EXITED || code > PT_CLD_STOPPED || code == PT_CLD_TRAPPED || pid < PT_FIRST_PID ||
        pid >= t->next_pid) {
        return; /* (not a notice pt_notice gave) */
    }
    p->notice = 1;
    p->n_pid = pid;
    p->n_code = code;
    p->n_status = status;
    p->late = !p->fresh; /* (a fresh one's waits for its message port already) */
}

void pt_newids_failed(struct pt_table *t, int k, int32_t whose)
{
    if (!valid(t, k) || t->p[k].pid != whose || t->p[k].zombie) {
        return;
    }
    if (!t->p[k].newids) {
        t->p[k].newids = 1;
        t->p[k].ids_late = !t->p[k].fresh;
    }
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
        /* Its parent: pid 1 (nobody), or a process in the table that is
         * no zombie (a zombie's children went to pid 1). A zombie's
         * parent is a process (pid 1 reaps at once); a zombie has exited,
         * is no fork in progress, and is told of nothing. */
        if (p->ppid != 1) {
            int par = pt_by_pid(t, p->ppid);
            if (par < 0 || t->p[par].zombie) {
                return 0;
            }
        }
        if (p->zombie && (!p->exited || p->ppid == 1 || p->fresh || p->notice || p->newids)) {
            return 0;
        }
        /* What is kept for a message port is something to send; a fresh
         * process's waits by being fresh. */
        if ((p->late && (!p->notice || p->fresh)) || (p->ids_late && (!p->newids || p->fresh))) {
            return 0;
        }
        /* A notice is a child's exit, death or stop. */
        if (p->notice && (p->n_code < PT_CLD_EXITED || p->n_code > PT_CLD_STOPPED || p->n_code == PT_CLD_TRAPPED ||
                          p->n_pid < PT_FIRST_PID || p->n_pid >= t->next_pid)) {
            return 0;
        }
        /* A child's own SIGCHLD is owed or being tried only to a parent
         * in the table; owed, the parent's notice is there to be taken
         * (not one that failed), unless the parent has no message port
         * yet. */
        if (p->chld != PT_CHLD_NONE && p->chld != PT_CHLD_OWED && p->chld != PT_CHLD_TRYING) {
            return 0;
        }
        if (p->chld != PT_CHLD_NONE && p->ppid == 1) {
            return 0;
        }
        if (p->chld == PT_CHLD_OWED) {
            int par = pt_by_pid(t, p->ppid);
            if (par < 0 || !t->p[par].notice || t->p[par].late) {
                return 0;
            }
        }
        /* A live process's task is no other live one's. */
        for (uint32_t k = i + 1; p->task != 0 && !p->zombie && k < PROCSTUB_PROCS; k++) {
            if (t->p[k].used && !t->p[k].zombie && t->p[k].task == p->task) {
                return 0;
            }
        }
    }
    return 1;
}
