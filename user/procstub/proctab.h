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
};

struct pt_proc {
    int used;
    int32_t pid, ppid, pgrp, sid;
    int exited, stopped;
    int status;  /* the wait status: of its exit, or of its stop */
    int sigcode;
    int owned;
    uint32_t owner;
    uint64_t argv, envp;
};

struct pt_table {
    struct pt_proc p[PROCSTUB_PROCS];
    int32_t next_pid;
    struct pt_errors e;
};

void pt_init(struct pt_table *t, struct pt_errors e);
/* A new process, the child of the record PARENT (-1: the first, whose
 * parent is pid 1, nobody): its index, or -1 (the table is full, or there
 * is no such parent, or no pid is left). Pids go up from PT_FIRST_PID and
 * are never used again. */
int pt_new(struct pt_table *t, int parent);
/* The record I leaves the table (its port has no sender left). */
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

/* The table's invariants (the tests call it after every operation): 1. */
int pt_check(const struct pt_table *t);

#endif
