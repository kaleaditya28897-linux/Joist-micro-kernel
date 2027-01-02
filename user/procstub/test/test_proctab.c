/* SPDX-License-Identifier: GPL-3.0-only */
/* test_proctab.c - host tests of procstub's table (../proctab.c; Phase 7
 * step 5, the design's item 5): pids given once and never again, parents,
 * process groups and sessions, the stop and exit marks, and every check of
 * what a client sends: the caller's record (an index outside the table,
 * or of no process), pids (0, negative, the largest, never given, gone),
 * process groups, the count of an array of pids (never more written than
 * the caller has room for), signal numbers, wait statuses, flags. Then a
 * seeded random run of every routine with arguments good and bad, the
 * table's invariants (pt_check) and a model of it checked after each.
 * Built small (-DPROCSTUB_PROCS=6u) so that the table fills.
 *
 * usage: test-proctab [SEEDS] */
#include "../proctab.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failed, checks;
#define CHECK(c)                                                               \
    do {                                                                       \
        checks++;                                                              \
        if (!(c)) {                                                            \
            failed++;                                                          \
            printf("test-proctab: %s:%d: failed: %s\n", __func__, __LINE__, #c); \
        }                                                                      \
    } while (0)

/* The Hurd's numbers don't matter here: four that differ. */
enum { ESRCH_ = 3, EINVAL_ = 22, EPERM_ = 1, ENOMEM_ = 12, ECHILD_ = 10, EAGAIN_ = 35, EBUSY_ = 16, EACCES_ = 13 };
static const struct pt_errors errs = {.esrch = ESRCH_,
                                      .einval = EINVAL_,
                                      .eperm = EPERM_,
                                      .enomem = ENOMEM_,
                                      .echild = ECHILD_,
                                      .eagain = EAGAIN_,
                                      .ebusy = EBUSY_,
                                      .eacces = EACCES_};

/* The table between two guards: an index one before it or one past it
 * reads words that are not 0 (a record "in use" to a routine that doesn't
 * check its index), so an unchecked index answers as if it were good. */
static struct {
    struct pt_proc before;
    struct pt_table t;
    struct pt_proc after;
} g;
#define T (&g.t)

static void fresh(void)
{
    memset(&g.before, 0x5a, sizeof g.before);
    memset(&g.after, 0x5a, sizeof g.after);
    pt_init(T, errs);
}

/* Indexes that are no process's: outside the table, and (with the table
 * as test_new leaves it) a record not in use. */
static const int bad_index[] = {-1, -2, INT_MIN, (int)PROCSTUB_PROCS, (int)PROCSTUB_PROCS + 1, INT_MAX, 0x10000};
#define NBAD (sizeof bad_index / sizeof bad_index[0])

static void test_new(void)
{
    fresh();
    CHECK(pt_check(T));
    /* No parent but "none": the first process. */
    CHECK(pt_new(T, 0) == -1 && pt_new(T, -2) == -1 && pt_new(T, (int)PROCSTUB_PROCS) == -1 && pt_new(T, INT_MAX) == -1);
    int a = pt_new(T, -1);
    CHECK(a == 0 && T->p[a].pid == PT_FIRST_PID && T->p[a].ppid == 1 && T->p[a].pgrp == PT_FIRST_PID && T->p[a].sid == PT_FIRST_PID);
    int b = pt_new(T, a);
    CHECK(b == 1 && T->p[b].pid == 3 && T->p[b].ppid == 2 && T->p[b].pgrp == 2 && T->p[b].sid == 2);
    CHECK(pt_new(T, 5) == -1); /* not in use */
    CHECK(pt_check(T));
    /* Full: no more, and nothing changed. */
    int last = b;
    for (unsigned i = 2; i < PROCSTUB_PROCS; i++) {
        last = pt_new(T, b);
        CHECK(last == (int)i && T->p[last].pid == (int32_t)(PT_FIRST_PID + i) && T->p[last].ppid == 3);
    }
    struct pt_table copy = *T;
    CHECK(pt_new(T, a) == -1 && pt_new(T, -1) == -1 && memcmp(&copy, T, sizeof copy) == 0);
    CHECK(pt_check(T));
    /* A pid is never used again: the record is, the number isn't. */
    int32_t gone = T->p[last].pid;
    pt_remove(T, last);
    CHECK(pt_by_pid(T, gone) == -1 && pt_check(T));
    int again = pt_new(T, a);
    CHECK(again == last && T->p[again].pid == gone + 1 && pt_by_pid(T, gone) == -1);
    /* Removing what isn't there changes nothing. */
    copy = *T;
    for (unsigned k = 0; k < NBAD; k++) {
        pt_remove(T, bad_index[k]);
    }
    CHECK(memcmp(&copy, T, sizeof copy) == 0);
    pt_remove(T, again);
    copy = *T;
    pt_remove(T, again);
    CHECK(memcmp(&copy, T, sizeof copy) == 0 && pt_check(T));
    /* No pid left. */
    T->next_pid = INT32_MAX;
    CHECK(pt_new(T, a) == -1 && T->next_pid == INT32_MAX);
    T->next_pid = 1;
    CHECK(pt_new(T, a) == -1 && !pt_check(T));
}

static void test_by_pid(void)
{
    fresh();
    int a = pt_new(T, -1), b = pt_new(T, a);
    CHECK(pt_by_pid(T, 2) == a && pt_by_pid(T, 3) == b);
    CHECK(pt_by_pid(T, 0) == -1 && pt_by_pid(T, 1) == -1 && pt_by_pid(T, -1) == -1 && pt_by_pid(T, -2) == -1 &&
          pt_by_pid(T, INT32_MIN) == -1 && pt_by_pid(T, INT32_MAX) == -1 && pt_by_pid(T, 4) == -1);
    /* A record not in use has pid 0: never found, by 0 or otherwise. */
    pt_remove(T, b);
    CHECK(pt_by_pid(T, 3) == -1 && pt_by_pid(T, 0) == -1);
}

/* Every routine with a caller that is no process: EINVAL, nothing written. */
static void test_bad_caller(void)
{
    fresh();
    int a = pt_new(T, -1);
    (void)pt_new(T, a);
    struct pt_table copy = *T;
    int all[NBAD + 1];
    memcpy(all, bad_index, sizeof bad_index);
    all[NBAD] = 4; /* in the table, not in use */
    for (unsigned k = 0; k < NBAD + 1; k++) {
        int i = all[k];
        int32_t x = -7, y = -7, pids[2] = {-7, -7};
        int o = -7, q = -7;
        uint32_t n = 77;
        uint64_t u = 7, v = 7;
        CHECK(pt_getpids(T, i, &x, &y, &o) == EINVAL_ && x == -7 && y == -7 && o == -7);
        CHECK(pt_getpgrp(T, i, 0, &x) == EINVAL_ && pt_getpgrp(T, i, 2, &x) == EINVAL_ && x == -7);
        CHECK(pt_getsid(T, i, 0, &x) == EINVAL_ && pt_getsid(T, i, 2, &x) == EINVAL_ && x == -7);
        CHECK(pt_getpgrppids(T, i, 0, pids, 2, &n) == EINVAL_ && pt_getpgrppids(T, i, 2, pids, 2, &n) == EINVAL_ && n == 77 &&
              pids[0] == -7);
        CHECK(pt_msgport_of(T, i, 2, &q) == EINVAL_ && q == -7);
        CHECK(pt_set_arg_locations(T, i, 1, 2) == EINVAL_);
        CHECK(pt_get_arg_locations(T, i, &u, &v) == EINVAL_ && u == 7 && v == 7);
        CHECK(pt_setowner(T, i, 1, 0) == EINVAL_);
        CHECK(pt_dostop(T, i, 1) == EINVAL_);
        CHECK(pt_mark_stop(T, i, 17, 0) == EINVAL_);
        CHECK(pt_mark_cont(T, i) == EINVAL_);
        CHECK(pt_mark_exit(T, i, 0, 0) == EINVAL_);
        CHECK(pt_session(T, i, &x) == EINVAL_ && x == -7);
        CHECK(pt_reassign(T, i, 9) == EINVAL_ && pt_mark_exec(T, i) == EINVAL_);
        pt_notice_failed(T, i, 2, 3, PT_CLD_EXITED, 0);
        pt_newids_failed(T, i, 2);
        CHECK(memcmp(&copy, T, sizeof copy) == 0);
    }
}

static void test_ids(void)
{
    fresh();
    int a = pt_new(T, -1), b = pt_new(T, a), c = pt_new(T, b);
    int32_t pid = 0, ppid = 0, x = -7;
    int orphaned = -1;
    CHECK(pt_getpids(T, a, &pid, &ppid, &orphaned) == 0 && pid == 2 && ppid == 1 && orphaned == 1);
    CHECK(pt_getpids(T, c, &pid, &ppid, &orphaned) == 0 && pid == 4 && ppid == 3 && orphaned == 1);
    /* A group whose member's parent is in another group of the session
     * isn't orphaned. */
    T->p[c].pgrp = 4;
    CHECK(pt_check(T) && pt_getpids(T, c, &pid, &ppid, &orphaned) == 0 && orphaned == 0);
    CHECK(pt_getpids(T, a, &pid, &ppid, &orphaned) == 0 && orphaned == 1);
    /* Another session's parent doesn't count. */
    T->p[c].sid = 4;
    CHECK(pt_check(T) && pt_getpids(T, c, &pid, &ppid, &orphaned) == 0 && orphaned == 1);
    T->p[c].sid = 2;

    CHECK(pt_getpgrp(T, b, 0, &x) == 0 && x == 2);
    CHECK(pt_getpgrp(T, a, 4, &x) == 0 && x == 4);
    CHECK(pt_getsid(T, c, 0, &x) == 0 && x == 2 && pt_getsid(T, c, 3, &x) == 0 && x == 2);
    CHECK(pt_session(T, c, &x) == 0 && x == 2);
    static const int32_t nobody[] = {1, -1, -2, 5, 99, INT32_MAX, INT32_MIN};
    for (unsigned k = 0; k < sizeof nobody / sizeof nobody[0]; k++) {
        x = -7;
        CHECK(pt_getpgrp(T, a, nobody[k], &x) == ESRCH_ && x == -7);
        CHECK(pt_getsid(T, a, nobody[k], &x) == ESRCH_ && x == -7);
    }
}

static void test_pgrppids(void)
{
    fresh();
    int a = pt_new(T, -1);
    for (unsigned i = 1; i < PROCSTUB_PROCS; i++) {
        (void)pt_new(T, a);
    }
    T->p[PROCSTUB_PROCS - 1].pgrp = T->p[PROCSTUB_PROCS - 1].pid; /* one in a group of its own */
    CHECK(pt_check(T));
    int32_t pids[PROCSTUB_PROCS + 2];
    uint32_t n = 77;
    /* Room for all: the group's pids, each once. */
    memset(pids, 0x7f, sizeof pids);
    CHECK(pt_getpgrppids(T, a, 0, pids, PROCSTUB_PROCS, &n) == 0 && n == PROCSTUB_PROCS - 1);
    for (uint32_t k = 0; k < PROCSTUB_PROCS - 1; k++) {
        CHECK(pids[k] == (int32_t)(PT_FIRST_PID + k));
    }
    CHECK(pids[PROCSTUB_PROCS - 1] == 0x7f7f7f7f);
    n = 77;
    CHECK(pt_getpgrppids(T, a, 2, pids, PROCSTUB_PROCS, &n) == 0 && n == PROCSTUB_PROCS - 1);
    /* Less room than the group has: no more written than fits, and the
     * count says how many there are (procstub.c: ENOMEM then). */
    for (uint32_t max = 0; max < PROCSTUB_PROCS - 1; max++) {
        memset(pids, 0x7f, sizeof pids);
        n = 77;
        CHECK(pt_getpgrppids(T, a, 0, pids + 1, max, &n) == 0 && n == PROCSTUB_PROCS - 1);
        CHECK(pids[0] == 0x7f7f7f7f && pids[1 + max] == 0x7f7f7f7f);
        for (uint32_t k = 0; k < max; k++) {
            CHECK(pids[1 + k] == (int32_t)(PT_FIRST_PID + k));
        }
    }
    /* The other group, asked for by another's member. */
    memset(pids, 0x7f, sizeof pids);
    CHECK(pt_getpgrppids(T, a, T->p[PROCSTUB_PROCS - 1].pid, pids, 2, &n) == 0 && n == 1 && pids[0] == T->p[PROCSTUB_PROCS - 1].pid &&
          pids[1] == 0x7f7f7f7f);
    /* A group nobody is in; a negative one. */
    static const int32_t none[] = {1, 3, 99, INT32_MAX};
    static const int32_t neg[] = {-1, -2, INT32_MIN};
    for (unsigned k = 0; k < sizeof none / sizeof none[0]; k++) {
        memset(pids, 0x7f, sizeof pids);
        n = 77;
        CHECK(pt_getpgrppids(T, a, none[k], pids, 2, &n) == ESRCH_ && n == 77 && pids[0] == 0x7f7f7f7f);
    }
    for (unsigned k = 0; k < sizeof neg / sizeof neg[0]; k++) {
        memset(pids, 0x7f, sizeof pids);
        n = 77;
        CHECK(pt_getpgrppids(T, a, neg[k], pids, 2, &n) == EINVAL_ && n == 77 && pids[0] == 0x7f7f7f7f);
    }
    /* A record not in use (pid 0, group 0) is in nobody's group: the
     * caller's own group is asked for by 0, never matched by it. */
    pt_remove(T, 2);
    n = 77;
    CHECK(pt_getpgrppids(T, a, 0, pids, PROCSTUB_PROCS, &n) == 0 && n == PROCSTUB_PROCS - 2);
}

static void test_msgport(void)
{
    fresh();
    int a = pt_new(T, -1), b = pt_new(T, a);
    int q = -7;
    CHECK(pt_msgport_of(T, a, 3, &q) == 0 && q == b);
    CHECK(pt_msgport_of(T, b, 2, &q) == 0 && q == a);
    CHECK(pt_msgport_of(T, a, 2, &q) == 0 && q == a);
    /* 0 is no pid here (the Hurd's proc: ESRCH), nor is anything else
     * that isn't a process's. */
    static const int32_t nobody[] = {0, 1, -1, -3, 4, 99, INT32_MAX, INT32_MIN};
    for (unsigned k = 0; k < sizeof nobody / sizeof nobody[0]; k++) {
        q = -7;
        CHECK(pt_msgport_of(T, a, nobody[k], &q) == ESRCH_ && q == -7);
    }
    /* One that has exited has no message port to give. */
    CHECK(pt_mark_exit(T, b, 0, 0) == 0);
    q = -7;
    CHECK(pt_msgport_of(T, a, 3, &q) == ESRCH_ && q == -7);
    /* ... but is still a process (its parent may wait for it: step 6). */
    int32_t x = 0;
    CHECK(pt_getpgrp(T, a, 3, &x) == 0 && x == 2);
}

static void test_args_owner(void)
{
    fresh();
    int a = pt_new(T, -1), b = pt_new(T, a);
    uint64_t u = 7, v = 7;
    CHECK(pt_get_arg_locations(T, a, &u, &v) == 0 && u == 0 && v == 0);
    /* Addresses are the client's own business: kept, never followed. */
    CHECK(pt_set_arg_locations(T, a, UINT64_MAX, 1) == 0);
    CHECK(pt_get_arg_locations(T, a, &u, &v) == 0 && u == UINT64_MAX && v == 1);
    CHECK(pt_get_arg_locations(T, b, &u, &v) == 0 && u == 0 && v == 0);
    CHECK(pt_setowner(T, a, 1000, 0) == 0 && T->p[a].owned == 1 && T->p[a].owner == 1000);
    CHECK(pt_setowner(T, a, 55, 1) == 0 && T->p[a].owned == 0 && T->p[a].owner == 0);
    CHECK(pt_setowner(T, a, 1000, 0) == 0);
    static const int flags[] = {2, -1, 7, INT_MAX, INT_MIN};
    for (unsigned k = 0; k < sizeof flags / sizeof flags[0]; k++) {
        CHECK(pt_setowner(T, a, 9, flags[k]) == EINVAL_ && T->p[a].owned == 1 && T->p[a].owner == 1000);
    }
    CHECK(T->p[b].owned == 0);
}

static void test_marks(void)
{
    fresh();
    int a = pt_new(T, -1), b = pt_new(T, a);
    /* proc_dostop: with the thread to leave running, only. */
    CHECK(pt_dostop(T, a, 0) == EINVAL_ && pt_dostop(T, a, 1) == 0 && T->p[a].stopped == 0);
    /* Stopped by a signal: one that is a signal. */
    static const int nosig[] = {0, -1, PT_MAX_SIGNO + 1, 128, 0x7f00, INT_MAX, INT_MIN};
    for (unsigned k = 0; k < sizeof nosig / sizeof nosig[0]; k++) {
        CHECK(pt_mark_stop(T, a, nosig[k], 0) == EINVAL_ && T->p[a].stopped == 0 && T->p[a].status == 0);
    }
    CHECK(pt_mark_stop(T, a, 17, 5) == 0 && T->p[a].stopped == 1 && T->p[a].status == ((17 << 8) | 0x7f) && T->p[a].sigcode == 5);
    CHECK(pt_check(T) && T->p[b].stopped == 0);
    CHECK(pt_mark_stop(T, a, 1, 0) == 0 && T->p[a].status == ((1 << 8) | 0x7f));
    CHECK(pt_mark_stop(T, a, PT_MAX_SIGNO, 0) == 0 && T->p[a].status == ((PT_MAX_SIGNO << 8) | 0x7f) && pt_check(T));
    CHECK(pt_mark_cont(T, a) == 0 && T->p[a].stopped == 0 && pt_check(T));
    CHECK(pt_mark_cont(T, a) == 0 && T->p[a].stopped == 0);
    /* An exit's status: an exit's or a death's, 16 bits, not "stopped". */
    static const int nostatus[] = {0x7f, (17 << 8) | 0x7f, 0x10000, 0x10000 | 9, -1, INT_MIN, INT_MAX};
    CHECK(pt_mark_stop(T, a, 17, 0) == 0);
    for (unsigned k = 0; k < sizeof nostatus / sizeof nostatus[0]; k++) {
        CHECK(pt_mark_exit(T, a, nostatus[k], 0) == EINVAL_ && T->p[a].exited == 0 && T->p[a].stopped == 1 &&
              T->p[a].status == ((17 << 8) | 0x7f));
    }
    CHECK(pt_mark_exit(T, a, 11, 3) == 0 && T->p[a].exited == 1 && T->p[a].stopped == 0 && T->p[a].status == 11 && T->p[a].sigcode == 3);
    CHECK(pt_check(T));
    /* Gone: no stop, no continue, no dostop; its exit may be said again. */
    CHECK(pt_mark_stop(T, a, 17, 0) == ESRCH_ && pt_mark_cont(T, a) == ESRCH_ && pt_dostop(T, a, 1) == ESRCH_);
    CHECK(T->p[a].exited == 1 && T->p[a].stopped == 0 && T->p[a].status == 11 && pt_check(T));
    CHECK(pt_mark_exit(T, a, 3 << 8, 0) == 0 && T->p[a].status == (3 << 8) && pt_check(T));
    CHECK(pt_mark_exit(T, b, 0xff00, 0) == 0 && pt_mark_exit(T, b, 0x80 | 11, 0) == 0 && pt_check(T));
}

/* ---- Phase 7 step 6: fork, wait, SIGCHLD (the design's item 5) ---- */

/* A wait's outcome. */
static int wait_(int i, int32_t pid, int options, int32_t *got, int *st)
{
    int q = -7, sc = -7;
    *got = -7;
    *st = -7;
    return pt_wait(T, i, pid, options, &q, got, st, &sc);
}

/* A held wait of I's when I's interrupt_operation comes. */
static int intr_(int i, int32_t pid, int options, int32_t *got, int *st)
{
    int q = -7, sc = -7;
    *got = -7;
    *st = -7;
    return pt_wait_interrupted(T, i, pid, options, &q, got, st, &sc);
}

/* The notifier's turn for the parent A: its notice taken (the only one
 * there, or the first from A on) and the post tried. */
static void told(int a)
{
    int32_t pid = -7;
    int code = -7, st = -7;
    CHECK(pt_notice(T, (uint32_t)a, &pid, &code, &st) == a);
    pt_notice_tried(T, a, T->p[a].pid);
}

static void test_child(void)
{
    fresh();
    int a = pt_new(T, -1), q = -7;
    CHECK(a == 0 && T->p[a].given == 1 && T->p[a].task == 0);
    /* No identity, no caller: refused. */
    CHECK(pt_child(T, a, 0, &q) == EINVAL_ && q == -7);
    for (unsigned k = 0; k < NBAD; k++) {
        CHECK(pt_child(T, bad_index[k], 5, &q) == EINVAL_ && q == -7);
    }
    CHECK(pt_child(T, a, 5, &q) == 0 && q == 1);
    int c = q;
    CHECK(T->p[c].pid == 3 && T->p[c].ppid == 2 && T->p[c].pgrp == 2 && T->p[c].sid == 2);
    CHECK(T->p[c].task == 5 && !T->p[c].given && T->p[c].fresh && pt_check(T));
    /* One task, one process. */
    q = -7;
    CHECK(pt_child(T, a, 5, &q) == EBUSY_ && q == -7);
    CHECK(pt_child(T, c, 5, &q) == EBUSY_ && q == -7);
    /* task2proc: the live process of that task, its port handed out. */
    CHECK(pt_task2proc(T, a, 6, &q) == ESRCH_ && q == -7);
    CHECK(pt_task2proc(T, a, 0, &q) == ESRCH_ && q == -7);
    CHECK(pt_task2proc(T, -1, 5, &q) == EINVAL_ && q == -7);
    int b = pt_new(T, -1);
    CHECK(b == 2 && pt_task2proc(T, b, 5, &q) == EPERM_ && q == -7 && !T->p[c].given); /* not its parent */
    pt_remove(T, b);
    CHECK(pt_task2proc(T, a, 5, &q) == 0 && q == c && T->p[c].given);
    /* Handed out once: its parent no more, nor another; itself always. */
    q = -7;
    CHECK(pt_task2proc(T, a, 5, &q) == EPERM_ && q == -7);
    CHECK(pt_task2proc(T, c, 5, &q) == 0 && q == c);
    /* pid2task: a fork's child's record; the first process has no task
     * known; a zombie's is null (-1); none: ESRCH. */
    q = -7;
    CHECK(pt_pid2task(T, a, 3, &q) == 0 && q == c);
    q = -7;
    CHECK(pt_pid2task(T, a, 2, &q) == ESRCH_ && q == -7);
    CHECK(pt_pid2task(T, a, 4, &q) == ESRCH_ && pt_pid2task(T, a, 0, &q) == ESRCH_ && pt_pid2task(T, a, -1, &q) == ESRCH_);
    CHECK(pt_pid2task(T, 5, 3, &q) == EINVAL_ && q == -7);
    /* Its message port set: fresh no more. */
    CHECK(pt_set_msgport(T, c) == 0 && !T->p[c].fresh && pt_set_msgport(T, -1) == EINVAL_);
    /* The table full: EAGAIN, and nothing changed. */
    int n = 2;
    while (pt_child(T, a, (uint64_t)(100 + n), &q) == 0) {
        n++;
    }
    CHECK(n == (int)PROCSTUB_PROCS && pt_child(T, a, 99, &q) == EAGAIN_ && pt_check(T));
}

static void test_wait(void)
{
    fresh();
    int32_t got;
    int st, q;
    int a = pt_new(T, -1);
    CHECK(wait_(a, -1, 0, &got, &st) == ECHILD_ && got == -7);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == ECHILD_);
    CHECK(wait_(a, -1, 4, &got, &st) == EINVAL_ && wait_(a, -1, -1, &got, &st) == EINVAL_);
    CHECK(wait_(-1, -1, 0, &got, &st) == EINVAL_ && wait_((int)PROCSTUB_PROCS, -1, 0, &got, &st) == EINVAL_);
    CHECK(pt_child(T, a, 7, &q) == 0);
    int c = q;
    CHECK(pt_task2proc(T, a, 7, &q) == 0);
    /* A child running: wait later, or EAGAIN with WNOHANG; not its own,
     * not by another pid, not by another group. */
    CHECK(wait_(a, -1, 0, &got, &st) == PT_WAIT_LATER && got == -7);
    CHECK(wait_(a, 3, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(wait_(a, 0, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(wait_(a, -2, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_);
    CHECK(wait_(a, 4, 0, &got, &st) == ECHILD_ && wait_(a, 2, 0, &got, &st) == ECHILD_);
    CHECK(wait_(a, -3, 0, &got, &st) == ECHILD_ && wait_(a, INT32_MIN, 0, &got, &st) == ECHILD_);
    CHECK(wait_(c, -1, 0, &got, &st) == ECHILD_); /* the child has none */
    /* Its stop: told once to WUNTRACED, never to a plain wait; told again
     * after a new stop. */
    CHECK(pt_mark_stop(T, c, 19, 0) == 0);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_);
    told(a);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_);
    CHECK(wait_(a, -1, PT_WUNTRACED, &got, &st) == 0 && got == 3 && st == ((19 << 8) | 0x7f));
    CHECK(wait_(a, -1, PT_WUNTRACED | PT_WNOHANG, &got, &st) == EAGAIN_);
    CHECK(pt_mark_cont(T, c) == 0 && pt_mark_stop(T, c, 21, 0) == 0);
    told(a);
    CHECK(wait_(a, 3, PT_WUNTRACED, &got, &st) == 0 && got == 3 && st == ((21 << 8) | 0x7f));
    /* It exits (marked), then its task goes: a zombie, its status kept,
     * reaped by the wait, gone from the table. */
    CHECK(pt_mark_exit(T, c, 3 << 8, 0) == 0);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_); /* not dead yet */
    int gone[PROCSTUB_PROCS];
    uint32_t ng = 9;
    pt_died(T, c, gone, &ng);
    CHECK(ng == 0 && T->p[c].used && T->p[c].zombie && pt_check(T));
    CHECK(pt_msgport_of(T, a, 3, &q) == ESRCH_);
    q = -7;
    CHECK(pt_pid2task(T, a, 3, &q) == 0 && q == -1);
    pt_died(T, c, gone, &ng); /* twice: nothing */
    CHECK(ng == 0 && T->p[c].zombie);
    CHECK(wait_(a, 4, 0, &got, &st) == ECHILD_);
    told(a);
    CHECK(wait_(a, 3, PT_WNOHANG, &got, &st) == 0 && got == 3 && st == (3 << 8));
    CHECK(!T->p[c].used && pt_by_pid(T, 3) == -1 && pt_check(T));
    CHECK(wait_(a, -1, 0, &got, &st) == ECHILD_);
    /* A child whose task goes with no exit marked: killed by SIGKILL. */
    CHECK(pt_child(T, a, 8, &q) == 0 && pt_task2proc(T, a, 8, &q) == 0);
    pt_died(T, q, gone, &ng);
    told(a);
    CHECK(wait_(a, 0, 0, &got, &st) == 0 && got == 4 && st == 9);
    /* By process group: a child of a's group, one of none. */
    CHECK(pt_child(T, a, 9, &q) == 0 && pt_task2proc(T, a, 9, &q) == 0);
    pt_died(T, q, gone, &ng);
    told(a);
    CHECK(wait_(a, -3, 0, &got, &st) == ECHILD_ && wait_(a, -2, 0, &got, &st) == 0 && got == 5);
    /* A child in a group of its own (as proc_setpgrp would make it; not
     * served yet, so put by hand): not the caller's group's (0), its own
     * group's (-6) and any child's (-1). */
    CHECK(pt_child(T, a, 10, &q) == 0 && pt_task2proc(T, a, 10, &q) == 0);
    T->p[q].pgrp = T->p[q].pid;
    CHECK(pt_check(T) && T->p[q].pid == 6);
    CHECK(wait_(a, 0, PT_WNOHANG, &got, &st) == ECHILD_ && wait_(a, -6, PT_WNOHANG, &got, &st) == EAGAIN_);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_ && wait_(a, -2, PT_WNOHANG, &got, &st) == ECHILD_);
}

static void test_died(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng = 9;
    int32_t got;
    int st, q;
    int a = pt_new(T, -1); /* pid 2 */
    int b = -1, c = -1, d = -1, e = -1;
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0); /* 3 */
    CHECK(pt_child(T, b, 2, &c) == 0 && pt_task2proc(T, b, 2, &q) == 0); /* 4: a's grandchild */
    CHECK(pt_child(T, b, 3, &d) == 0 && pt_task2proc(T, b, 3, &q) == 0); /* 5 */
    CHECK(pt_child(T, b, 4, &e) == 0);                                   /* 6: its fork unfinished */
    pt_died(T, d, gone, &ng); /* 5 a zombie of b's */
    CHECK(ng == 0 && T->p[d].zombie && T->p[b].notice && T->p[b].n_pid == 5 && T->p[b].n_code == PT_CLD_KILLED &&
          T->p[b].n_status == 9);
    /* b dies: its zombie reaped, its unfinished child gone, its live child
     * to pid 1; b a zombie of a's, a told. */
    pt_died(T, b, gone, &ng);
    CHECK(ng == 2 && gone[0] == d && gone[1] == e && !T->p[d].used && !T->p[e].used);
    CHECK(T->p[c].used && T->p[c].ppid == 1 && T->p[b].zombie && !T->p[b].notice && pt_check(T));
    CHECK(T->p[a].notice && T->p[a].n_pid == 3);
    /* The orphan's death: reaped at once (pid 1's). */
    pt_died(T, c, gone, &ng);
    CHECK(ng == 1 && gone[0] == c && !T->p[c].used && pt_check(T));
    told(a);
    CHECK(wait_(a, -1, 0, &got, &st) == 0 && got == 3 && st == 9 && pt_check(T));
    /* The first process dies with a zombie child and a live one. */
    CHECK(pt_child(T, a, 5, &b) == 0 && pt_task2proc(T, a, 5, &q) == 0);
    CHECK(pt_child(T, a, 6, &c) == 0 && pt_task2proc(T, a, 6, &q) == 0);
    pt_died(T, b, gone, &ng);
    pt_died(T, a, gone, &ng);
    CHECK(ng == 2 && gone[0] == a && gone[1] == b && T->p[c].ppid == 1 && pt_check(T));
    pt_died(T, c, gone, &ng);
    CHECK(ng == 1 && gone[0] == c);
    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
        CHECK(!T->p[k].used);
    }
    /* A new process can't be a zombie's child. */
    a = pt_new(T, -1);
    CHECK(pt_child(T, a, 7, &b) == 0 && pt_task2proc(T, a, 7, &q) == 0);
    pt_died(T, b, gone, &ng);
    CHECK(pt_new(T, b) == -1 && pt_child(T, b, 8, &q) == EINVAL_);
}

static void test_notice(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng;
    int32_t pid = -7;
    int code = -7, st = -7, q;
    CHECK(pt_notice(T, 0, &pid, &code, &st) == -1 && pid == -7);
    int a = pt_new(T, -1), b, c;
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0);
    CHECK(pt_child(T, a, 2, &c) == 0 && pt_task2proc(T, a, 2, &q) == 0);
    /* A stop, then an exit: one notice, the latest. */
    CHECK(pt_mark_stop(T, b, 20, 0) == 0 && T->p[a].notice && T->p[a].n_code == PT_CLD_STOPPED && T->p[a].n_status == 20);
    CHECK(pt_mark_exit(T, c, 7 << 8, 0) == 0 && T->p[a].n_code == PT_CLD_STOPPED); /* a mark: no notice */
    pt_died(T, c, gone, &ng);
    CHECK(pt_notice(T, 3, &pid, &code, &st) == a && pid == 4 && code == PT_CLD_EXITED && st == 7);
    CHECK(!T->p[a].notice && pt_notice(T, 0, &pid, &code, &st) == -1);
    /* SA_NOCLDSTOP: no notice of a stop; of a death still. */
    CHECK(pt_mod_stopchild(T, a, 0) == 0 && pt_mark_cont(T, b) == 0 && pt_mark_stop(T, b, 19, 0) == 0 && !T->p[a].notice);
    CHECK(pt_mod_stopchild(T, -1, 0) == EINVAL_);
    CHECK(pt_mark_exit(T, b, 0x80 | 11, 0) == 0);
    pt_died(T, b, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == a && pid == 3 && code == PT_CLD_DUMPED && st == 11);
    CHECK(pt_mod_stopchild(T, a, 1) == 0 && !T->p[a].nostopchild);
    CHECK(pt_check(T));
}

/* Phase 7 step 9's follow-up (step 6's design as the owner changed it,
 * 2026-12-31): a wait reports nothing of a child before that child's
 * SIGCHLD post was tried. */
static void test_chld(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng;
    int32_t got, pid = -7;
    int st, q, code = -7, nst = -7;
    int a = pt_new(T, -1), b = 0, c = 0, d = 0;
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0); /* 3 */
    CHECK(pt_child(T, a, 2, &c) == 0 && pt_task2proc(T, a, 2, &q) == 0); /* 4 */
    CHECK(pt_child(T, a, 3, &d) == 0 && pt_task2proc(T, a, 3, &q) == 0); /* 5 */
    CHECK(T->p[b].chld == PT_CHLD_NONE);
    /* A child dies: a zombie whose SIGCHLD is owed. No wait reports it,
     * by its pid, by any, by its group; WNOHANG says "not yet". */
    CHECK(pt_mark_exit(T, b, 1 << 8, 0) == 0);
    pt_died(T, b, gone, &ng);
    CHECK(T->p[b].zombie && T->p[b].chld == PT_CHLD_OWED && T->p[a].notice && pt_check(T));
    CHECK(wait_(a, 3, 0, &got, &st) == PT_WAIT_LATER && got == -7 && T->p[b].used);
    CHECK(wait_(a, -1, 0, &got, &st) == PT_WAIT_LATER && wait_(a, 0, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_ && wait_(a, -1, PT_WUNTRACED, &got, &st) == PT_WAIT_LATER);
    /* The notice taken: being tried, still not reported. */
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 3 && T->p[b].chld == PT_CHLD_TRYING && pt_check(T));
    CHECK(wait_(a, 3, 0, &got, &st) == PT_WAIT_LATER && wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_ && T->p[b].used);
    /* Tried for another process, or one that is none: nothing. */
    pt_notice_tried(T, a, 3);
    pt_notice_tried(T, b, 2);
    for (unsigned k = 0; k < NBAD; k++) {
        pt_notice_tried(T, bad_index[k], 2);
        pt_notice_tried(T, bad_index[k], 0x5a5a5a5a);
    }
    CHECK(T->p[b].chld == PT_CHLD_TRYING && wait_(a, 3, 0, &got, &st) == PT_WAIT_LATER);
    /* A second child dies while the first's post is on its way: owed, a
     * notice of its own; the first's try ending frees the first alone. */
    pt_died(T, c, gone, &ng);
    CHECK(T->p[c].chld == PT_CHLD_OWED && T->p[a].notice && T->p[a].n_pid == 4);
    pt_notice_tried(T, a, 2);
    CHECK(T->p[b].chld == PT_CHLD_NONE && T->p[c].chld == PT_CHLD_OWED && pt_check(T));
    CHECK(wait_(a, 4, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(wait_(a, -1, 0, &got, &st) == 0 && got == 3 && st == (1 << 8) && !T->p[b].used);
    CHECK(wait_(a, -1, PT_WNOHANG, &got, &st) == EAGAIN_ && T->p[a].notice); /* (the second's notice is not this child's: kept) */
    /* Two children at once are one SIGCHLD (signals don't queue): one
     * try frees both. */
    pt_died(T, d, gone, &ng);
    CHECK(T->p[d].chld == PT_CHLD_OWED && T->p[a].n_pid == 5);
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 5);
    CHECK(T->p[c].chld == PT_CHLD_TRYING && T->p[d].chld == PT_CHLD_TRYING && pt_notice(T, 0, &pid, &code, &nst) == -1);
    pt_notice_tried(T, a, 2);
    CHECK(T->p[c].chld == PT_CHLD_NONE && T->p[d].chld == PT_CHLD_NONE);
    CHECK(wait_(a, 5, 0, &got, &st) == 0 && got == 5 && wait_(a, -1, 0, &got, &st) == 0 && got == 4);
    CHECK(wait_(a, -1, 0, &got, &st) == ECHILD_ && pt_check(T));

    /* A stop the same: told to WUNTRACED after its SIGCHLD, not before;
     * with SA_NOCLDSTOP there is none to wait for. A stopped child that
     * dies before its stop's post ended owes its death's. */
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0); /* 6 */
    CHECK(pt_mark_stop(T, b, 19, 0) == 0 && T->p[b].chld == PT_CHLD_OWED);
    CHECK(wait_(a, -1, PT_WUNTRACED, &got, &st) == PT_WAIT_LATER && !T->p[b].reported);
    CHECK(wait_(a, -1, PT_WUNTRACED | PT_WNOHANG, &got, &st) == EAGAIN_);
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && code == PT_CLD_STOPPED && T->p[b].chld == PT_CHLD_TRYING);
    CHECK(pt_mark_exit(T, b, 2 << 8, 0) == 0);
    pt_died(T, b, gone, &ng);
    CHECK(T->p[b].chld == PT_CHLD_OWED);
    pt_notice_tried(T, a, 2); /* the stop's: not the death's */
    CHECK(T->p[b].chld == PT_CHLD_OWED && wait_(a, -1, 0, &got, &st) == PT_WAIT_LATER);
    told(a);
    CHECK(wait_(a, -1, 0, &got, &st) == 0 && got == 6 && st == (2 << 8));
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0); /* 7 */
    CHECK(pt_mod_stopchild(T, a, 0) == 0 && pt_mark_stop(T, b, 19, 0) == 0 && T->p[b].chld == PT_CHLD_NONE && !T->p[a].notice);
    CHECK(wait_(a, -1, PT_WUNTRACED, &got, &st) == 0 && got == 7 && st == ((19 << 8) | 0x7f));
    CHECK(pt_mod_stopchild(T, a, 1) == 0 && pt_mark_cont(T, b) == 0 && pt_mark_stop(T, b, 20, 0) == 0);
    /* (its post fails: the notice kept names a child that a wait without
     * WUNTRACED doesn't report, so that wait leaves the notice; the wait
     * that reports the stop takes it) */
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 7 && code == PT_CLD_STOPPED);
    pt_notice_failed(T, a, 2, pid, code, nst);
    pt_notice_tried(T, a, 2);
    CHECK(T->p[a].notice && T->p[a].late && T->p[b].chld == PT_CHLD_NONE);
    CHECK(wait_(a, 7, PT_WNOHANG, &got, &st) == EAGAIN_ && T->p[a].notice && T->p[a].late);
    CHECK(wait_(a, 7, PT_WUNTRACED, &got, &st) == 0 && st == ((20 << 8) | 0x7f) && T->p[b].used);
    CHECK(!T->p[a].notice && !T->p[a].late && pt_check(T));

    /* The post failed (the parent didn't answer in time): that was the
     * try, the wait goes on; and the notice kept for the parent's next
     * message port goes with the child the wait reports, so its SIGCHLD
     * never comes after the wait. A kept notice of another child stays. */
    pt_died(T, b, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 7);
    pt_notice_failed(T, a, 2, pid, code, nst);
    pt_notice_tried(T, a, 2);
    CHECK(T->p[a].notice && T->p[a].late && T->p[b].chld == PT_CHLD_NONE && pt_check(T));
    CHECK(pt_child(T, a, 4, &c) == 0 && pt_task2proc(T, a, 4, &q) == 0); /* 8 */
    CHECK(wait_(a, 8, PT_WNOHANG, &got, &st) == EAGAIN_ && T->p[a].notice && T->p[a].late);
    CHECK(wait_(a, 7, 0, &got, &st) == 0 && got == 7 && st == 9 && !T->p[a].notice && !T->p[a].late && pt_check(T));
    CHECK(pt_set_msgport(T, a) == 0 && pt_notice(T, 0, &pid, &code, &nst) == -1);
    /* Kept and not waited for: when the parent sets a message port the
     * notice is tried anew, and the child's wait comes after it again. */
    pt_died(T, c, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 8);
    pt_notice_failed(T, a, 2, pid, code, nst);
    pt_notice_tried(T, a, 2);
    CHECK(T->p[c].chld == PT_CHLD_NONE && T->p[a].late);
    CHECK(pt_set_msgport(T, a) == 0 && T->p[c].chld == PT_CHLD_OWED && !T->p[a].late && pt_check(T));
    CHECK(wait_(a, 8, 0, &got, &st) == PT_WAIT_LATER);
    told(a);
    CHECK(wait_(a, 8, 0, &got, &st) == 0 && got == 8);
    /* (a kept notice that names no child of the process's: nothing owed) */
    pt_notice_failed(T, a, 2, 2, PT_CLD_EXITED, 0);
    CHECK(T->p[a].notice && pt_set_msgport(T, a) == 0 && T->p[a].chld == PT_CHLD_NONE && pt_check(T));

    /* A parent in an exec (fresh: no message port): its child's SIGCHLD
     * stays owed until the new program sets one and the post was tried. */
    fresh();
    a = pt_new(T, -1);
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0 && pt_set_msgport(T, b) == 0);
    CHECK(pt_child(T, b, 2, &c) == 0 && pt_task2proc(T, b, 2, &q) == 0 && pt_set_msgport(T, c) == 0);
    CHECK(pt_reassign(T, b, 7) == 0 && T->p[b].fresh);
    pt_died(T, c, gone, &ng);
    CHECK(T->p[c].chld == PT_CHLD_OWED && pt_notice(T, 0, &pid, &code, &nst) == -1 && pt_check(T));
    CHECK(wait_(b, -1, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(pt_set_msgport(T, b) == 0 && T->p[c].chld == PT_CHLD_OWED && wait_(b, -1, 0, &got, &st) == PT_WAIT_LATER);
    told(b);
    CHECK(wait_(b, -1, 0, &got, &st) == 0 && got == 4);
    /* The parent dies first: its live child is pid 1's and owes nobody;
     * its zombie is reaped. */
    CHECK(pt_child(T, b, 3, &c) == 0 && pt_task2proc(T, b, 3, &q) == 0);
    CHECK(pt_child(T, b, 4, &d) == 0 && pt_task2proc(T, b, 4, &q) == 0);
    CHECK(pt_mark_stop(T, c, 19, 0) == 0 && T->p[c].chld == PT_CHLD_OWED);
    pt_died(T, d, gone, &ng);
    CHECK(T->p[d].chld == PT_CHLD_OWED);
    pt_died(T, b, gone, &ng);
    CHECK(ng == 1 && gone[0] == d && T->p[c].ppid == 1 && T->p[c].chld == PT_CHLD_NONE && pt_check(T));
    /* A zombie parent is told nothing: nothing owed to it. (A zombie has
     * no children: this is a death its parent never hears of.) */
    CHECK(T->p[b].zombie && T->p[b].chld == PT_CHLD_OWED && T->p[a].n_pid == 3);
}

/* Phase 7 step 9's second follow-up (the owner, 2027-01-01): a held wait
 * whose caller's interrupt_operation comes while a child's SIGCHLD is
 * being tried is answered with that child, not EINTR. */
static void test_interrupted(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng;
    int32_t got, pid = -7;
    int st, q, code = -7, nst = -7;
    int a = pt_new(T, -1), b = 0, c = 0, d = 0, e = 0;
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0); /* 3 */
    CHECK(pt_child(T, a, 2, &c) == 0 && pt_task2proc(T, a, 2, &q) == 0); /* 4 */
    CHECK(pt_child(T, a, 3, &d) == 0 && pt_task2proc(T, a, 3, &q) == 0); /* 5 */
    /* No child has changed: an interrupt is EINTR's (nothing reported,
     * whatever the options; not ECHILD for a pid that is no child's). */
    CHECK(intr_(a, -1, 0, &got, &st) == PT_WAIT_LATER && got == -7 && st == -7);
    CHECK(intr_(a, 3, PT_WNOHANG, &got, &st) == PT_WAIT_LATER && intr_(a, 9, 0, &got, &st) == PT_WAIT_LATER);
    CHECK(intr_(b, -1, 0, &got, &st) == PT_WAIT_LATER && got == -7);
    /* Bad callers and options, as pt_wait. */
    for (unsigned k = 0; k < NBAD; k++) {
        CHECK(intr_(bad_index[k], -1, 0, &got, &st) == EINVAL_ && got == -7);
    }
    CHECK(intr_(a, -1, 4, &got, &st) == EINVAL_ && intr_(a, -1, ~0, &got, &st) == EINVAL_);
    /* A child dies: owed, its post not begun. An interrupt now is for
     * some other signal: EINTR, the child kept for after its SIGCHLD. */
    CHECK(pt_mark_exit(T, b, 1 << 8, 0) == 0);
    pt_died(T, b, gone, &ng);
    CHECK(T->p[b].chld == PT_CHLD_OWED);
    CHECK(intr_(a, -1, 0, &got, &st) == PT_WAIT_LATER && intr_(a, 3, 0, &got, &st) == PT_WAIT_LATER && got == -7);
    CHECK(T->p[b].used && T->p[b].zombie && T->p[a].notice && pt_check(T));
    /* The notice taken: being tried. A held wait that doesn't match the
     * child is EINTR's (another pid, another group); one that does is
     * answered with the child, which leaves the table; another process's
     * interrupt reports nothing of it. */
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 3 && T->p[b].chld == PT_CHLD_TRYING);
    CHECK(intr_(a, 4, 0, &got, &st) == PT_WAIT_LATER && intr_(a, -9, 0, &got, &st) == PT_WAIT_LATER && got == -7);
    CHECK(intr_(c, -1, 0, &got, &st) == PT_WAIT_LATER && intr_(b, -1, 0, &got, &st) == PT_WAIT_LATER && T->p[b].used);
    CHECK(wait_(a, 3, 0, &got, &st) == PT_WAIT_LATER); /* (a wait not interrupted: after the try, as before) */
    CHECK(intr_(a, 3, 0, &got, &st) == 0 && got == 3 && st == (1 << 8) && !T->p[b].used && pt_check(T));
    /* Reported once: the next interrupt is EINTR's, and the try's end
     * finds nothing left of it. */
    CHECK(intr_(a, -1, 0, &got, &st) == PT_WAIT_LATER && got == -7);
    pt_notice_tried(T, a, 2);
    CHECK(wait_(a, 3, 0, &got, &st) == ECHILD_ && wait_(a, -1, 0, &got, &st) == PT_WAIT_LATER && pt_check(T));
    /* Two children, one being tried and one that owes nothing (its try
     * ended, no wait took it): the interrupted wait gets the one whose
     * SIGCHLD is on its way, whichever comes first in the table. */
    pt_died(T, c, gone, &ng);
    told(a);
    CHECK(T->p[c].chld == PT_CHLD_NONE && T->p[c].zombie);
    pt_died(T, d, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 5 && T->p[d].chld == PT_CHLD_TRYING);
    CHECK(intr_(a, -1, 0, &got, &st) == 0 && got == 5 && st == 9 && T->p[c].used && !T->p[d].used);
    CHECK(intr_(a, -1, 0, &got, &st) == PT_WAIT_LATER && wait_(a, -1, 0, &got, &st) == 0 && got == 4);
    pt_notice_tried(T, a, 2);
    /* By its group: 0 the caller's, < -1 that group's. */
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0 && pt_set_msgport(T, b) == 0); /* 6 */
    CHECK(pt_child(T, a, 2, &c) == 0 && pt_task2proc(T, a, 2, &q) == 0 && pt_set_msgport(T, c) == 0); /* 7 */
    CHECK(pt_setpgrp(T, a, 7, 7) == 0);
    pt_died(T, b, gone, &ng);
    pt_died(T, c, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && T->p[b].chld == PT_CHLD_TRYING && T->p[c].chld == PT_CHLD_TRYING);
    CHECK(intr_(a, -6, 0, &got, &st) == PT_WAIT_LATER && intr_(a, -7, 0, &got, &st) == 0 && got == 7);
    CHECK(intr_(a, -7, 0, &got, &st) == PT_WAIT_LATER && intr_(a, 0, 0, &got, &st) == 0 && got == 6);
    pt_notice_tried(T, a, 2);
    CHECK(wait_(a, -1, 0, &got, &st) == ECHILD_ && pt_check(T));
    /* A stop being tried: for a wait with WUNTRACED, once; not without.
     * The stop stays "being tried" until the try ends, reported. */
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0); /* 8 */
    CHECK(pt_mark_stop(T, b, 19, 0) == 0);
    CHECK(intr_(a, -1, PT_WUNTRACED, &got, &st) == PT_WAIT_LATER && !T->p[b].reported); /* owed */
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && code == PT_CLD_STOPPED && T->p[b].chld == PT_CHLD_TRYING);
    CHECK(intr_(a, -1, 0, &got, &st) == PT_WAIT_LATER && got == -7 && !T->p[b].reported);
    CHECK(intr_(a, 8, PT_WUNTRACED, &got, &st) == 0 && got == 8 && st == ((19 << 8) | 0x7f) && T->p[b].used && T->p[b].reported);
    CHECK(T->p[b].chld == PT_CHLD_TRYING && intr_(a, 8, PT_WUNTRACED, &got, &st) == PT_WAIT_LATER && pt_check(T));
    pt_notice_tried(T, a, 2);
    CHECK(T->p[b].chld == PT_CHLD_NONE && wait_(a, 8, PT_WUNTRACED, &got, &st) == PT_WAIT_LATER);
    /* A post that failed while the child was being tried: the notice is
     * kept for the parent's next message port; the interrupted wait that
     * reports the child it names takes the notice with it, as pt_wait
     * does (its SIGCHLD would come after the wait). */
    pt_died(T, b, gone, &ng);
    CHECK(pt_child(T, a, 2, &e) == 0 && pt_task2proc(T, a, 2, &q) == 0); /* 9 */
    CHECK(pt_notice(T, 0, &pid, &code, &nst) == a && pid == 8);
    pt_notice_failed(T, a, 2, pid, code, nst);
    CHECK(T->p[a].notice && T->p[a].late && T->p[b].chld == PT_CHLD_TRYING);
    CHECK(intr_(a, 9, 0, &got, &st) == PT_WAIT_LATER && T->p[a].notice && T->p[a].late);
    CHECK(intr_(a, -1, 0, &got, &st) == 0 && got == 8 && !T->p[a].notice && !T->p[a].late && pt_check(T));
    pt_notice_tried(T, a, 2);
    CHECK(pt_check(T));
}

/* Phase 7 step 7: proc_reassign (an exec's new task) and proc_mark_exec. */
static void test_reassign(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng;
    int a = pt_new(T, -1), b = 0, c = 0, q = -7;
    CHECK(T->p[a].root && pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0 && !T->p[b].root);
    CHECK(pt_child(T, b, 2, &c) == 0 && pt_task2proc(T, b, 2, &q) == 0);
    CHECK(pt_set_msgport(T, a) == 0 && pt_set_msgport(T, b) == 0 && pt_set_msgport(T, c) == 0);
    /* b, stopped, with locations, an owner, SA_NOCLDSTOP, its group its
     * own, a notice and a newids waiting. */
    CHECK(pt_setpgrp(T, b, 0, 0) == 0 && T->p[b].pgrp == 3 && T->p[b].newids);
    CHECK(pt_set_arg_locations(T, b, 0x1000, 0x2000) == 0 && pt_setowner(T, b, 42, 0) == 0);
    CHECK(pt_mark_stop(T, c, 19, 0) == 0 && T->p[b].notice && pt_mod_stopchild(T, b, 0) == 0);
    CHECK(pt_mark_stop(T, b, 20, 0) == 0 && T->p[b].stopped);
    /* (its stop reported to its parent, so that "reported" is there to be
     * forgotten) */
    int32_t rpid;
    int rq, rst, rcode;
    told(a);
    CHECK(pt_wait(T, a, 3, PT_WUNTRACED, &rq, &rpid, &rst, &rcode) == 0 && rpid == 3 && T->p[b].reported);
    struct pt_table copy = *T;
    /* Refused, nothing changed: no identity; a task that is a live
     * process's, its own too. */
    CHECK(pt_reassign(T, b, 0) == EINVAL_ && pt_reassign(T, b, 2) == EBUSY_ && pt_reassign(T, b, 1) == EBUSY_);
    CHECK(memcmp(&copy, T, sizeof copy) == 0);
    CHECK(pt_reassign(T, b, 7) == 0 && pt_check(T));
    const struct pt_proc *p = &T->p[b];
    /* Kept: who it is, its children, its owner, what it is to be told. */
    CHECK(p->pid == 3 && p->ppid == 2 && p->pgrp == 3 && p->sid == 2 && p->given && p->owned && p->owner == 42);
    CHECK(T->p[c].ppid == 3 && p->notice && p->n_pid == 4 && p->newids);
    /* Changed: its task; fresh (no message port until the new program's);
     * its stop, locations and SA_NOCLDSTOP forgotten; it has called exec. */
    CHECK(p->task == 7 && p->fresh && !p->stopped && !p->reported && p->status == 0 && p->argv == 0 && p->envp == 0 &&
          !p->nostopchild && p->execd && !p->exited && !p->zombie);
    /* The old task is nobody's now; the new one is its. */
    CHECK(pt_task2proc(T, b, 1, &q) == ESRCH_ && pt_task2proc(T, b, 7, &q) == 0 && q == b);
    CHECK(pt_pid2task(T, a, 3, &q) == 0 && q == b);
    int x = -7;
    CHECK(pt_child(T, a, 1, &x) == 0); /* (the old identity is free for a new process) */
    pt_died(T, x, gone, &ng);
    /* A kill waits: its message port is the new program's to set; and
     * what is to be told it is kept until then, a later notice too. */
    int32_t pid = -7, ppid = -7, pg = -7;
    int code = -7, st = -7, o = -7;
    CHECK(pt_msgport_of(T, a, 3, &q) == 0 && q == b && T->p[b].fresh);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == a && pid == 5 && code == PT_CLD_KILLED); /* (x's death, above) */
    pid = -7;
    CHECK(pt_notice(T, 0, &pid, &code, &st) == -1 && pid == -7 && T->p[b].notice);
    for (int k; (k = pt_newids(T, 0, &ppid, &pg, &o)) != -1;) {
        CHECK(k != b); /* (the others whose group's state b's move changed) */
    }
    CHECK(T->p[b].newids);
    CHECK(pt_mark_exit(T, c, 3 << 8, 0) == 0);
    pt_died(T, c, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == -1 && T->p[b].notice && T->p[b].n_code == PT_CLD_EXITED);
    CHECK(pt_set_msgport(T, b) == 0 && !T->p[b].fresh);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == b && pid == 4 && code == PT_CLD_EXITED && st == 3);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == b && ppid == 2 && pg == 3);
    /* Its child is waitable still, once that post was tried. */
    CHECK(pt_wait(T, b, -1, 0, &q, &pid, &st, &code) == PT_WAIT_LATER);
    pt_notice_tried(T, b, 3);
    CHECK(pt_wait(T, b, -1, 0, &q, &pid, &st, &code) == 0 && pid == 4 && st == 3 << 8);
    /* Again (a chain of execs); then its exit marked: refused, as for a
     * zombie, nothing changed. */
    CHECK(pt_reassign(T, b, 8) == 0 && T->p[b].task == 8 && T->p[b].fresh && pt_set_msgport(T, b) == 0);
    CHECK(pt_mark_exit(T, b, 0, 0) == 0);
    copy = *T;
    CHECK(pt_reassign(T, b, 9) == ESRCH_ && pt_mark_exec(T, b) == ESRCH_ && memcmp(&copy, T, sizeof copy) == 0);
    pt_died(T, b, gone, &ng);
    copy = *T;
    CHECK(T->p[b].zombie && pt_reassign(T, b, 9) == ESRCH_ && pt_mark_exec(T, b) == ESRCH_ &&
          memcmp(&copy, T, sizeof copy) == 0 && pt_check(T));
    /* The first process (the root's) calls exec too: no task known before. */
    CHECK(T->p[a].task == 0 && pt_reassign(T, a, 11) == 0 && T->p[a].task == 11 && T->p[a].root && T->p[a].execd &&
          pt_check(T));

    /* proc_mark_exec, and setpgid's EACCES (POSIX): a parent may not move
     * a child that has called exec; the child itself may. */
    fresh();
    a = pt_new(T, -1);
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0 && pt_child(T, a, 2, &c) == 0 &&
          pt_task2proc(T, a, 2, &q) == 0);
    CHECK(pt_setpgrp(T, a, 3, 0) == 0 && T->p[b].pgrp == 3 && !T->p[b].execd);
    CHECK(pt_setpgrp(T, a, 3, 2) == 0 && T->p[b].pgrp == 2);
    CHECK(pt_mark_exec(T, b) == 0 && T->p[b].execd && !T->p[c].execd && !T->p[a].execd);
    copy = *T;
    CHECK(pt_setpgrp(T, a, 3, 0) == EACCES_ && pt_setpgrp(T, a, 3, 2) == EACCES_ && pt_setpgrp(T, a, 3, 99) == EACCES_ &&
          memcmp(&copy, T, sizeof copy) == 0);
    CHECK(pt_setpgrp(T, a, 4, 0) == 0 && T->p[c].pgrp == 4); /* the other child: moved still */
    CHECK(pt_setpgrp(T, b, 0, 0) == 0 && T->p[b].pgrp == 3);  /* itself */
    CHECK(pt_setpgrp(T, b, 3, 2) == 0 && T->p[b].pgrp == 2);
    /* The mark is kept by a later exec, and made by one. */
    CHECK(pt_reassign(T, c, 5) == 0 && pt_setpgrp(T, a, 4, 2) == EACCES_ && pt_check(T));
    /* A process that has called exec moves itself, whoever its parent. */
    CHECK(pt_mark_exec(T, a) == 0 && pt_mark_exec(T, a) == 0);
}

/* A notice or a msg_proc_newids that couldn't be sent is kept until the
 * process sets a message port (an exec on its way, or one that failed). */
static void test_failed(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng;
    int32_t pid = -7, ppid = -7, pg = -7;
    int code = -7, st = -7, o = -7, q = -7;
    int a = pt_new(T, -1), b = 0, c = 0;
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0);
    CHECK(pt_child(T, a, 2, &c) == 0 && pt_task2proc(T, a, 2, &q) == 0);
    CHECK(pt_set_msgport(T, b) == 0 && pt_set_msgport(T, c) == 0);
    CHECK(pt_mark_exit(T, b, 5 << 8, 0) == 0);
    pt_died(T, b, gone, &ng);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == a && pid == 3 && code == PT_CLD_EXITED && st == 5 && !T->p[a].notice);
    /* Not sent: back, and not offered again until a message port is set. */
    pt_notice_failed(T, a, 2, 3, PT_CLD_EXITED, 5);
    CHECK(T->p[a].notice && T->p[a].late && T->p[a].n_pid == 3 && pt_check(T));
    pid = -7;
    CHECK(pt_notice(T, 0, &pid, &code, &st) == -1 && pid == -7 && T->p[a].notice);
    CHECK(pt_set_msgport(T, a) == 0 && !T->p[a].late);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == a && pid == 3 && code == PT_CLD_EXITED && st == 5);
    /* A later notice wins over a failed one, and is tried at once. */
    pt_notice_failed(T, a, 2, 3, PT_CLD_EXITED, 5);
    CHECK(T->p[a].late && pt_mark_stop(T, c, 19, 0) == 0 && !T->p[a].late && T->p[a].n_pid == 4);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == a && pid == 4 && code == PT_CLD_STOPPED && st == 19);
    CHECK(pt_mark_cont(T, c) == 0 && pt_mark_stop(T, c, 20, 0) == 0);
    pt_notice_failed(T, a, 2, 3, PT_CLD_EXITED, 5); /* the older one, failed late: the newer stays */
    CHECK(!T->p[a].late && T->p[a].n_pid == 4 && T->p[a].n_status == 20);
    CHECK(pt_notice(T, 0, &pid, &code, &st) == a && st == 20);
    /* Not that process any more, a zombie, or no notice pt_notice gives:
     * nothing. */
    struct pt_table copy = *T;
    pt_notice_failed(T, a, 3, 4, PT_CLD_EXITED, 0);
    pt_notice_failed(T, b, 3, 4, PT_CLD_EXITED, 0);
    pt_notice_failed(T, a, 2, 4, 0, 0);
    pt_notice_failed(T, a, 2, 4, PT_CLD_TRAPPED, 0);
    pt_notice_failed(T, a, 2, 4, PT_CLD_CONTINUED, 0);
    pt_notice_failed(T, a, 2, 1, PT_CLD_EXITED, 0);
    pt_notice_failed(T, a, 2, T->next_pid, PT_CLD_EXITED, 0);
    pt_newids_failed(T, a, 3);
    pt_newids_failed(T, b, 3);
    CHECK(memcmp(&copy, T, sizeof copy) == 0);
    /* msg_proc_newids the same; a new change is tried at once. */
    CHECK(pt_setpgrp(T, a, 4, 0) == 0 && pt_newids(T, 0, &ppid, &pg, &o) == c && pg == 4);
    pt_newids_failed(T, c, 4);
    CHECK(T->p[c].newids && T->p[c].ids_late && pt_newids(T, 0, &ppid, &pg, &o) == -1 && pt_check(T));
    CHECK(pt_setpgrp(T, a, 4, 2) == 0 && !T->p[c].ids_late && pt_newids(T, 0, &ppid, &pg, &o) == c && pg == 2);
    /* (a setpgid that changes nothing is told too, and tried at once) */
    pt_newids_failed(T, c, 4);
    CHECK(T->p[c].ids_late && pt_setpgrp(T, a, 4, 2) == 0 && !T->p[c].ids_late && T->p[c].newids &&
          pt_newids(T, 0, &ppid, &pg, &o) == c && pg == 2);
    pt_newids_failed(T, c, 4);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == -1 && pt_set_msgport(T, c) == 0 && pt_newids(T, 0, &ppid, &pg, &o) == c);
    /* A fresh process's (in an exec) waits by being fresh: its failed
     * notice needs no mark, and the exec forgets one. */
    pt_notice_failed(T, a, 2, 4, PT_CLD_STOPPED, 20);
    CHECK(T->p[a].late && pt_reassign(T, a, 9) == 0 && !T->p[a].late && T->p[a].notice && pt_check(T));
    CHECK(pt_notice(T, 0, &pid, &code, &st) == -1);
    pt_newids_failed(T, a, 2);
    CHECK(T->p[a].newids && !T->p[a].ids_late && pt_newids(T, 0, &ppid, &pg, &o) == -1 && pt_check(T));
    CHECK(pt_set_msgport(T, a) == 0 && pt_notice(T, 0, &pid, &code, &st) == a && pt_newids(T, 0, &ppid, &pg, &o) == a);
    /* Dead: nothing kept. */
    pt_newids_failed(T, c, 4);
    pt_notice_failed(T, c, 4, 3, PT_CLD_EXITED, 0);
    CHECK(T->p[c].late && T->p[c].ids_late);
    pt_died(T, c, gone, &ng);
    CHECK(T->p[c].zombie && !T->p[c].late && !T->p[c].ids_late && !T->p[c].notice && pt_check(T));
}

static void test_setpgrp(void)
{
    fresh();
    int gone[PROCSTUB_PROCS];
    uint32_t ng;
    int a = pt_new(T, -1), b, c, d, q;
    /* a (2) leads its session; b (3) and c (4) its children, d (5) b's. */
    CHECK(pt_child(T, a, 1, &b) == 0 && pt_task2proc(T, a, 1, &q) == 0);
    CHECK(pt_child(T, a, 2, &c) == 0 && pt_task2proc(T, a, 2, &q) == 0);
    CHECK(pt_child(T, b, 3, &d) == 0 && pt_task2proc(T, b, 3, &q) == 0);
    /* (each has started and set its message port: until then what is to be
     * told it is kept, Phase 7 step 7; test_reassign, test_failed) */
    CHECK(pt_set_msgport(T, b) == 0 && pt_set_msgport(T, c) == 0 && pt_set_msgport(T, d) == 0);
    CHECK(T->p[b].pgrp == 2 && T->p[d].pgrp == 2 && !T->p[b].newids);
    /* Bad callers, bad groups. */
    for (unsigned k = 0; k < NBAD; k++) {
        CHECK(pt_setpgrp(T, bad_index[k], 0, 0) == EINVAL_);
    }
    CHECK(pt_setpgrp(T, b, 0, -1) == EINVAL_ && pt_setpgrp(T, b, 0, INT32_MIN) == EINVAL_);
    /* Who: itself or a child; not a grandchild, a parent, a sibling,
     * nobody. */
    static const int32_t nobody[] = {1, -1, -2, 6, 99, INT32_MAX, INT32_MIN};
    for (unsigned k = 0; k < sizeof nobody / sizeof nobody[0]; k++) {
        CHECK(pt_setpgrp(T, a, nobody[k], 0) == ESRCH_);
    }
    CHECK(pt_setpgrp(T, a, 5, 0) == ESRCH_ && pt_setpgrp(T, b, 2, 0) == ESRCH_ && pt_setpgrp(T, b, 4, 0) == ESRCH_);
    /* A session's leader can't; nor into a group that isn't there. */
    CHECK(pt_setpgrp(T, a, 0, 0) == EPERM_ && pt_setpgrp(T, a, 2, 2) == EPERM_);
    CHECK(pt_setpgrp(T, b, 0, 4) == EPERM_ && pt_setpgrp(T, b, 0, 99) == EPERM_);
    CHECK(T->p[b].pgrp == 2 && !T->p[a].newids && !T->p[b].newids && !T->p[d].newids && pt_check(T));
    /* b into its own group (pgid 0: its pid): told; and so is d, whose
     * group (a's) is no longer orphaned... it was: a leads it and its
     * parent is nobody; now b's group has b with its parent a in another
     * group of the session: not orphaned, b told; d's group (2) gains
     * the member d whose parent b is elsewhere: not orphaned, a, c, d
     * told. */
    int32_t ppid = -7, pg = -7;
    int o = -7;
    CHECK(pt_setpgrp(T, b, 0, 0) == 0 && T->p[b].pgrp == 3);
    CHECK(T->p[b].newids && T->p[a].newids && T->p[c].newids && T->p[d].newids && pt_check(T));
    CHECK(pt_newids(T, 2, &ppid, &pg, &o) == c && ppid == 2 && pg == 2 && o == 0 && !T->p[c].newids);
    CHECK(pt_newids(T, 2, &ppid, &pg, &o) == d && ppid == 3 && pg == 2 && o == 0);
    CHECK(pt_newids(T, 2, &ppid, &pg, &o) == a && ppid == 1 && pg == 2 && o == 0);
    CHECK(pt_newids(T, 2, &ppid, &pg, &o) == b && ppid == 2 && pg == 3 && o == 0);
    ppid = pg = o = -7;
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == -1 && ppid == -7 && pg == -7 && o == -7);
    /* The parent moves its child d into b's group (3): d told, and a and
     * c, whose group (2) loses the member that kept it from being
     * orphaned; the same group again: d told again (the Hurd's: a
     * setpgid waits for it), nobody else. */
    CHECK(pt_setpgrp(T, b, 5, 3) == 0 && T->p[d].pgrp == 3);
    CHECK(T->p[a].newids && !T->p[b].newids && T->p[c].newids && T->p[d].newids);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == a && ppid == 1 && pg == 2 && o == 1);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == c && ppid == 2 && pg == 2 && o == 1);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == d && ppid == 3 && pg == 3 && o == 0);
    CHECK(pt_setpgrp(T, d, 0, 3) == 0 && T->p[d].newids && !T->p[a].newids && !T->p[b].newids && !T->p[c].newids);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == d && pt_newids(T, 0, &ppid, &pg, &o) == -1);
    /* Its own pid as a group is always allowed; another session's group
     * isn't. */
    T->p[c].sid = T->p[c].pgrp = 4; /* c leads a session of its own */
    CHECK(pt_check(T));
    CHECK(pt_setpgrp(T, a, 4, 4) == EPERM_); /* a leader, and another session's */
    CHECK(pt_setpgrp(T, b, 0, 4) == EPERM_); /* group 4 is another session's */
    T->p[c].sid = 2;
    T->p[c].pgrp = 2;
    /* A child in another session (no routine makes one yet: setsid is
     * the Hurd's proc_setsid, not served), not leading it: EPERM. */
    int e = pt_new(T, -1);
    CHECK(e >= 0 && T->p[e].pid == 6);
    T->p[d].sid = T->p[d].pgrp = 6;
    CHECK(pt_check(T) && pt_setpgrp(T, b, 5, 0) == EPERM_ && pt_setpgrp(T, b, 5, 6) == EPERM_);
    T->p[d].sid = 2;
    T->p[d].pgrp = 3;
    /* A zombie child: ESRCH. b's death sends d to pid 1: d is told, its
     * group not orphaned yet (the zombie b is in it, its parent a in
     * another group: a zombie stays in its group until it is waited for,
     * as the Hurd's); a wait that reaps b leaves d's group orphaned: d
     * told again. */
    CHECK(pt_mark_exit(T, c, 0, 0) == 0);
    pt_died(T, c, gone, &ng);
    CHECK(pt_setpgrp(T, a, 4, 0) == ESRCH_ && !T->p[c].newids);
    while (pt_newids(T, 0, &ppid, &pg, &o) >= 0) {
    }
    pt_died(T, b, gone, &ng);
    CHECK(T->p[d].ppid == 1 && T->p[d].newids && !T->p[b].newids && T->p[b].zombie);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == d && ppid == 1 && pg == 3 && o == 0);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == -1);
    int32_t got;
    int st, sc;
    told(a);
    CHECK(pt_wait(T, a, 3, 0, &q, &got, &st, &sc) == 0 && got == 3);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == d && ppid == 1 && pg == 3 && o == 1);
    CHECK(pt_newids(T, 0, &ppid, &pg, &o) == -1 && pt_check(T));
}

/* ---- a seeded random run against a model ---- */

static uint64_t rng;
static uint32_t rnd(void)
{
    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
    return (uint32_t)(rng >> 33);
}

/* An argument: mostly near what is valid, sometimes anything. */
static int32_t any32(int32_t lo, int32_t hi)
{
    static const int32_t odd[] = {0, -1, 1, INT32_MAX, INT32_MIN, 64, 65, 0x7f, 0x10000, -65536};
    uint32_t r = rnd() % 10;
    if (r < 7) {
        return lo + (int32_t)(rnd() % (uint32_t)(hi - lo + 1));
    }
    if (r < 9) {
        return odd[rnd() % (sizeof odd / sizeof odd[0])];
    }
    return (int32_t)rnd() ^ (int32_t)(rnd() << 16);
}

struct model {
    int used, exited, stopped;
    int32_t pid, ppid, pgrp, sid;
    /* Phase 7 step 6 */
    int status, zombie, given, fresh, reported, nostop, notice, n_code, n_status;
    int32_t n_pid;
    uint64_t task;
    int newids;
    /* Phase 7 step 7 */
    int execd, late, ids_late;
    /* Phase 7 step 9's follow-up */
    int chld;
};

static struct model m[PROCSTUB_PROCS];

static int m_by_pid(int32_t pid)
{
    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
        if (m[k].used && m[k].pid == pid && pid >= PT_FIRST_PID) {
            return (int)k;
        }
    }
    return -1;
}

static void m_notify(int par, int c, int code, int status)
{
    if (!m[par].zombie) {
        m[par].late = 0;
        m[par].notice = 1;
        m[par].n_pid = m[c].pid;
        m[par].n_code = code;
        m[par].n_status = status;
        m[c].chld = PT_CHLD_OWED;
    }
}

/* The model's orphaned groups: a record's group is orphaned unless one of
 * its members has a parent in the table, of its session, in another
 * group. */
static int m_orphaned(int k)
{
    for (unsigned j = 0; j < PROCSTUB_PROCS; j++) {
        if (!m[j].used || m[j].pgrp != m[k].pgrp) {
            continue;
        }
        int par = m_by_pid(m[j].ppid);
        if (par >= 0 && m[par].sid == m[j].sid && m[par].pgrp != m[j].pgrp) {
            return 0;
        }
    }
    return 1;
}

static struct model m_was[PROCSTUB_PROCS];
static int m_was_orph[PROCSTUB_PROCS];

static void m_ids_before(void)
{
    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
        m_was[k] = m[k];
        m_was_orph[k] = m[k].used ? m_orphaned((int)k) : 0;
    }
}

static void m_ids_after(void)
{
    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
        if (m[k].used && !m[k].zombie && m_was[k].used && m_was[k].pid == m[k].pid &&
            (m[k].ppid != m_was[k].ppid || m[k].pgrp != m_was[k].pgrp || m_orphaned((int)k) != m_was_orph[k])) {
            m[k].newids = 1;
            m[k].ids_late = 0;
        }
    }
}

static void test_random(unsigned seed)
{
    int32_t next = PT_FIRST_PID;
    memset(m, 0, sizeof m);
    fresh();
    rng = 0x9e3779b97f4a7c15ull * (seed + 1);
    for (unsigned step = 0; step < 400; step++) {
        int i = (int)(rnd() % (PROCSTUB_PROCS + 2)) - 1; /* -1 .. PROCS */
        int good = i >= 0 && (uint32_t)i < PROCSTUB_PROCS && m[i].used;
        switch (rnd() % 27) {
        case 0: {
            int parent = rnd() % 4 == 0 ? -1 : i;
            int okp = parent == -1 || (good && !m[i].zombie);
            int room = -1;
            for (unsigned k = 0; k < PROCSTUB_PROCS && room < 0; k++) {
                room = m[k].used ? -1 : (int)k;
            }
            int r = pt_new(T, parent);
            if (!okp || room < 0) {
                CHECK(r == -1);
            } else {
                CHECK(r == room && T->p[r].pid == next);
                m[room] = (struct model){.used = 1, .pid = next, .ppid = parent == -1 ? 1 : m[parent].pid, .given = 1};
                m[room].pgrp = parent == -1 ? next : m[parent].pgrp;
                m[room].sid = parent == -1 ? next : m[parent].sid;
                next++;
            }
            break;
        }
        case 1: {
            /* Its port's last sender gone. */
            int gone[PROCSTUB_PROCS + 1], want[PROCSTUB_PROCS];
            uint32_t ng = 99, nw = 0;
            memset(gone, 0x7f, sizeof gone);
            pt_died(T, i, gone, &ng);
            if (good && !m[i].zombie) {
                m_ids_before();
                struct model *d = &m[i];
                if (!d->exited) {
                    d->status = 9;
                }
                d->exited = 1;
                d->stopped = d->fresh = d->notice = d->newids = d->late = d->ids_late = 0;
                int par = m_by_pid(d->ppid);
                if (par < 0) {
                    *d = (struct model){0};
                    want[nw++] = i;
                } else {
                    d->zombie = 1;
                    int st = d->status;
                    if ((st & 0x7f) == 0) {
                        m_notify(par, i, PT_CLD_EXITED, (st >> 8) & 0xff);
                    } else {
                        m_notify(par, i, (st & 0x80) ? PT_CLD_DUMPED : PT_CLD_KILLED, st & 0x7f);
                    }
                }
                /* Orphans to pid 1, generation by generation. */
                for (int changed = 1; changed;) {
                    changed = 0;
                    for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                        if (!m[k].used || m[k].ppid == 1) {
                            continue;
                        }
                        int cp = m_by_pid(m[k].ppid);
                        if (cp >= 0 && !m[cp].zombie) {
                            continue;
                        }
                        if (m[k].zombie || !m[k].given) {
                            m[k] = (struct model){0};
                            want[nw++] = (int)k;
                        } else {
                            m[k].ppid = 1;
                            m[k].chld = PT_CHLD_NONE;
                        }
                        changed = 1;
                    }
                }
                m_ids_after();
            }
            CHECK(ng == nw && gone[nw] == 0x7f7f7f7f);
            for (uint32_t k = 0; k < nw && k < ng; k++) {
                CHECK(gone[k] == want[k]);
            }
            break;
        }
        case 2: {
            int32_t pid = -7, ppid = -7;
            int o = -7;
            int r = pt_getpids(T, i, &pid, &ppid, &o);
            CHECK(good ? r == 0 && pid == m[i].pid && ppid == m[i].ppid && (o == 0 || o == 1) : r == EINVAL_ && pid == -7);
            break;
        }
        case 3:
        case 4: {
            int32_t pid = any32(0, next + 1), x = -7;
            int q = pid == 0 ? i : m_by_pid(pid);
            int r = pt_getpgrp(T, i, pid, &x);
            CHECK(!good ? r == EINVAL_ && x == -7 : q < 0 ? r == ESRCH_ && x == -7 : r == 0 && x == m[q].pgrp);
            x = -7;
            r = pt_getsid(T, i, pid, &x);
            CHECK(!good ? r == EINVAL_ && x == -7 : q < 0 ? r == ESRCH_ && x == -7 : r == 0 && x == m[q].sid);
            int w = -7;
            r = pt_msgport_of(T, i, pid, &w);
            int q2 = pid == 0 ? -1 : q;
            CHECK(!good ? r == EINVAL_ && w == -7 : q2 < 0 || m[q2].exited ? r == ESRCH_ && w == -7 : r == 0 && w == q2);
            break;
        }
        case 5: {
            int32_t pgrp = any32(0, next + 1), pids[PROCSTUB_PROCS + 2];
            uint32_t max = rnd() % (PROCSTUB_PROCS + 1), n = 77, want = 0;
            int32_t ask = pgrp == 0 && good ? m[i].pgrp : pgrp;
            memset(pids, 0x7f, sizeof pids);
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                want += m[k].used && m[k].pgrp == ask;
            }
            int r = pt_getpgrppids(T, i, pgrp, pids + 1, max, &n);
            if (!good || pgrp < 0) {
                CHECK(r == EINVAL_ && n == 77 && pids[1] == 0x7f7f7f7f);
            } else if (want == 0) {
                CHECK(r == ESRCH_ && n == 77 && pids[1] == 0x7f7f7f7f);
            } else {
                CHECK(r == 0 && n == want);
                for (uint32_t k = 0; k < want && k < max; k++) {
                    CHECK(pt_by_pid(T, pids[1 + k]) >= 0 && m[pt_by_pid(T, pids[1 + k])].pgrp == ask);
                }
            }
            CHECK(pids[0] == 0x7f7f7f7f && pids[1 + (want < max ? want : max)] == 0x7f7f7f7f);
            break;
        }
        case 6: {
            int signo = any32(1, PT_MAX_SIGNO);
            int oksig = signo >= 1 && signo <= PT_MAX_SIGNO;
            int r = pt_mark_stop(T, i, signo, (int)rnd());
            CHECK(!good || !oksig ? r == EINVAL_ : m[i].exited ? r == ESRCH_ : r == 0);
            if (r == 0) {
                m[i].stopped = 1;
                m[i].reported = 0;
                m[i].status = (signo << 8) | 0x7f;
                int par = m_by_pid(m[i].ppid);
                if (par >= 0 && !m[par].nostop) {
                    m_notify(par, i, PT_CLD_STOPPED, signo);
                }
            }
            break;
        }
        case 7: {
            int r = pt_mark_cont(T, i);
            CHECK(!good ? r == EINVAL_ : m[i].exited ? r == ESRCH_ : r == 0);
            if (r == 0) {
                m[i].stopped = 0;
            }
            break;
        }
        case 8: {
            int status = rnd() % 3 == 0 ? any32(0, 0xffff) : (int)(rnd() % 3 == 0 ? (rnd() % 64) : (rnd() % 256) << 8);
            int okst = (status & 0xff) != 0x7f && (status & ~0xffff) == 0;
            int r = pt_mark_exit(T, i, status, 0);
            CHECK(!good || !okst ? r == EINVAL_ : r == 0);
            if (r == 0) {
                m[i].exited = 1;
                m[i].stopped = 0;
                m[i].status = status;
            }
            break;
        }
        case 9: {
            int have = (int)(rnd() % 2);
            int r = pt_dostop(T, i, have);
            CHECK(!good || !have ? r == EINVAL_ : m[i].exited ? r == ESRCH_ : r == 0);
            break;
        }
        case 10: {
            int clear = any32(0, 1);
            int r = pt_setowner(T, i, rnd(), clear);
            CHECK(!good || (clear != 0 && clear != 1) ? r == EINVAL_ : r == 0);
            break;
        }
        case 11:
        case 12: {
            /* proc_child, with a task's identity (a few, so that two
             * forks may name one task; 0 none). */
            uint64_t task = rnd() % 5;
            int q = -7, busy = 0, room = -1;
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                busy |= m[k].used && !m[k].zombie && m[k].task == task;
                if (room < 0 && !m[k].used) {
                    room = (int)k;
                }
            }
            int r = pt_child(T, i, task, &q);
            if (!good || task == 0 || m[i].zombie) {
                CHECK(r == EINVAL_ && q == -7);
            } else if (busy) {
                CHECK(r == EBUSY_ && q == -7);
            } else if (room < 0) {
                CHECK(r == EAGAIN_ && q == -7);
            } else {
                CHECK(r == 0 && q == room && T->p[q].pid == next);
                m[room] = (struct model){.used = 1, .pid = next, .ppid = m[i].pid, .pgrp = m[i].pgrp, .sid = m[i].sid};
                m[room].task = task;
                m[room].fresh = 1;
                next++;
            }
            break;
        }
        case 13: {
            uint64_t task = rnd() % 5;
            int q = -7, want = -1;
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                if (task != 0 && m[k].used && !m[k].zombie && m[k].task == task) {
                    want = (int)k;
                }
            }
            int r = pt_task2proc(T, i, task, &q);
            int may = good && want >= 0 && (want == i || (!m[want].given && m[want].ppid == m[i].pid));
            CHECK(!good       ? r == EINVAL_ && q == -7
                  : want < 0 ? r == ESRCH_ && q == -7
                  : !may     ? r == EPERM_ && q == -7
                             : r == 0 && q == want);
            if (r == 0) {
                m[q].given = 1;
            }
            int32_t pid = any32(0, next + 1);
            int k = m_by_pid(pid);
            q = -7;
            r = pt_pid2task(T, i, pid, &q);
            CHECK(!good ? r == EINVAL_ && q == -7
                  : k < 0 ? r == ESRCH_ && q == -7
                  : m[k].zombie ? r == 0 && q == -1
                  : m[k].task == 0 ? r == ESRCH_ && q == -7
                  : r == 0 && q == k);
            break;
        }
        case 14:
        case 15: {
            /* proc_wait: a pid near the children's, or a group. */
            int32_t pid = rnd() % 3 == 0 ? -1 : rnd() % 4 == 0 ? 0 : rnd() % 4 == 0 ? (int32_t)(0u - (uint32_t)any32(0, next)) : any32(0, next + 1);
            int options = rnd() % 8 == 0 ? any32(0, 8) : (int)(rnd() % 4);
            int q = -7, st = -7, sc = -7;
            int32_t got = -7;
            /* (one wait in three is a held wait when its caller's
             * interrupt_operation comes) */
            int intr = rnd() % 3 == 0;
            int r = intr ? pt_wait_interrupted(T, i, pid, options, &q, &got, &st, &sc)
                         : pt_wait(T, i, pid, options, &q, &got, &st, &sc);
            if (!good || (options & ~3) != 0) {
                CHECK(r == EINVAL_ && q == -7 && got == -7);
                break;
            }
            int any = 0, hit = -1;
            for (unsigned k = 0; k < PROCSTUB_PROCS && hit < 0; k++) {
                struct model *c = &m[k];
                if (!c->used || (int)k == i || c->ppid != m[i].pid) {
                    continue;
                }
                int64_t want = pid;
                if (pid > 0 ? c->pid != pid : pid == 0 ? c->pgrp != m[i].pgrp : pid < -1 ? (int64_t)c->pgrp != -want : 0) {
                    continue;
                }
                any = 1;
                /* (nothing of a child before its SIGCHLD was tried; the
                 * interrupted wait: the child whose SIGCHLD is being
                 * tried, no other) */
                if (c->chld == (intr ? PT_CHLD_TRYING : PT_CHLD_NONE) &&
                    (c->zombie || (c->stopped && !c->reported && (options & PT_WUNTRACED)))) {
                    hit = (int)k;
                }
            }
            if (hit >= 0) {
                CHECK(r == 0 && q == hit && got == m[hit].pid && st == m[hit].status);
                if (m[i].notice && m[i].n_pid == m[hit].pid) {
                    m[i].notice = m[i].late = 0; /* the kept notice of the child reported */
                }
                if (m[hit].zombie) {
                    m_ids_before();
                    m[hit] = (struct model){0};
                    m_ids_after();
                } else {
                    m[hit].reported = 1;
                }
            } else {
                CHECK(q == -7 && got == -7);
                CHECK(intr ? r == PT_WAIT_LATER : !any ? r == ECHILD_ : (options & PT_WNOHANG) ? r == EAGAIN_ : r == PT_WAIT_LATER);
            }
            break;
        }
        case 16: {
            uint32_t from = rnd() % (PROCSTUB_PROCS + 3);
            int32_t pid = -7;
            int code = -7, st = -7, want = -1;
            for (unsigned n = 0; n < PROCSTUB_PROCS && want < 0; n++) {
                unsigned k = (from + n) % PROCSTUB_PROCS;
                if (m[k].used && m[k].notice && !m[k].fresh && !m[k].late) {
                    want = (int)k;
                }
            }
            int r = pt_notice(T, from, &pid, &code, &st);
            CHECK(r == want);
            if (want >= 0) {
                CHECK(pid == m[want].n_pid && code == m[want].n_code && st == m[want].n_status);
                m[want].notice = 0;
                for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                    if (m[k].used && m[k].ppid == m[want].pid && m[k].chld == PT_CHLD_OWED) {
                        m[k].chld = PT_CHLD_TRYING;
                    }
                }
            } else {
                CHECK(pid == -7 && code == -7 && st == -7);
            }
            break;
        }
        case 17: {
            int doit = (int)(rnd() % 2);
            int stopchild = (int)(rnd() % 2);
            int r = stopchild ? pt_mod_stopchild(T, i, doit) : pt_set_msgport(T, i);
            CHECK(good ? r == 0 : r == EINVAL_);
            if (r == 0 && stopchild) {
                m[i].nostop = !doit;
            } else if (r == 0) {
                m[i].fresh = m[i].late = m[i].ids_late = 0;
                int c = m[i].notice ? m_by_pid(m[i].n_pid) : -1;
                if (c >= 0 && c != i && m[c].ppid == m[i].pid) {
                    m[c].chld = PT_CHLD_OWED; /* the kept notice is tried anew */
                }
            }
            break;
        }
        case 18: {
            /* proc_setpgrp: a pid near the table's, a group near them. */
            int32_t pid = rnd() % 3 == 0 ? 0 : any32(0, next + 1);
            int32_t pgid = rnd() % 3 == 0 ? 0 : any32(0, next + 1);
            int r = pt_setpgrp(T, i, pid, pgid);
            if (!good || pgid < 0) {
                CHECK(r == EINVAL_);
                break;
            }
            int q = pid == 0 ? i : m_by_pid(pid);
            if (q < 0 || m[q].zombie || (q != i && m[q].ppid != m[i].pid)) {
                CHECK(r == ESRCH_);
                break;
            }
            if (q != i && m[q].execd) {
                CHECK(r == EACCES_);
                break;
            }
            int32_t gr = pgid == 0 ? m[q].pid : pgid;
            int there = gr == m[q].pid;
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                there |= m[k].used && m[k].pgrp == gr && m[k].sid == m[i].sid;
            }
            if (m[q].sid == m[q].pid || m[q].sid != m[i].sid || !there) {
                CHECK(r == EPERM_);
                break;
            }
            CHECK(r == 0);
            m_ids_before();
            m[q].pgrp = gr;
            m[q].newids = 1;
            m[q].ids_late = 0;
            m_ids_after();
            break;
        }
        case 19: {
            uint32_t from = rnd() % (PROCSTUB_PROCS + 3);
            int32_t ppid = -7, pg = -7;
            int o = -7, want = -1;
            for (unsigned n = 0; n < PROCSTUB_PROCS && want < 0; n++) {
                unsigned k = (from + n) % PROCSTUB_PROCS;
                if (m[k].used && m[k].newids && !m[k].fresh && !m[k].ids_late) {
                    want = (int)k;
                }
            }
            int r = pt_newids(T, from, &ppid, &pg, &o);
            CHECK(r == want);
            if (want >= 0) {
                CHECK(ppid == m[want].ppid && pg == m[want].pgrp && o == m_orphaned(want));
                m[want].newids = 0;
            } else {
                CHECK(ppid == -7 && pg == -7 && o == -7);
            }
            break;
        }
        case 20: {
            /* proc_reassign: an identity among the few proc_child uses. */
            uint64_t task = rnd() % 7;
            int busy = 0;
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                busy |= m[k].used && !m[k].zombie && m[k].task == task;
            }
            int r = pt_reassign(T, i, task);
            CHECK(!good || task == 0 ? r == EINVAL_ : m[i].exited ? r == ESRCH_ : busy ? r == EBUSY_ : r == 0);
            if (r == 0) {
                m[i].task = task;
                m[i].fresh = 1;
                m[i].stopped = m[i].reported = m[i].nostop = m[i].late = m[i].ids_late = 0;
                m[i].status = 0;
                m[i].execd = 1;
                uint64_t u = 7, v = 7;
                CHECK(pt_get_arg_locations(T, i, &u, &v) == 0 && u == 0 && v == 0);
            }
            break;
        }
        case 21: {
            int r = pt_mark_exec(T, i);
            CHECK(!good ? r == EINVAL_ : m[i].exited ? r == ESRCH_ : r == 0);
            if (r == 0) {
                m[i].execd = 1;
            }
            break;
        }
        case 22: {
            /* A notice that failed: for the process there, or another
             * pid; a notice pt_notice gives, or not. */
            int32_t whose = good && rnd() % 4 != 0 ? m[i].pid : any32(0, next + 1);
            int32_t pid = any32(PT_FIRST_PID, next);
            int code = rnd() % 4 == 0 ? any32(0, 7) : (int)(PT_CLD_EXITED + rnd() % 3);
            int st = (int)(rnd() % 64);
            pt_notice_failed(T, i, whose, pid, code, st);
            int okn = code >= PT_CLD_EXITED && code <= PT_CLD_STOPPED && code != PT_CLD_TRAPPED && pid >= PT_FIRST_PID &&
                      pid < next;
            if (good && whose == m[i].pid && !m[i].zombie && !m[i].notice && okn) {
                m[i].notice = 1;
                m[i].n_pid = pid;
                m[i].n_code = code;
                m[i].n_status = st;
                m[i].late = !m[i].fresh;
            }
            break;
        }
        case 23: {
            int32_t whose = good && rnd() % 4 != 0 ? m[i].pid : any32(0, next + 1);
            pt_newids_failed(T, i, whose);
            if (good && whose == m[i].pid && !m[i].zombie && !m[i].newids) {
                m[i].newids = 1;
                m[i].ids_late = !m[i].fresh;
            }
            break;
        }
        case 24:
        case 25: {
            /* A notice's post was tried: for the process there, or
             * another pid. */
            int32_t whose = good && rnd() % 4 != 0 ? m[i].pid : any32(0, next + 1);
            pt_notice_tried(T, i, whose);
            if (good && whose == m[i].pid) {
                for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                    if (m[k].used && m[k].ppid == whose && m[k].chld == PT_CHLD_TRYING) {
                        m[k].chld = PT_CHLD_NONE;
                    }
                }
            }
            break;
        }
        default: {
            uint64_t u = 7, v = 7, a = rnd(), e = rnd();
            int r = pt_set_arg_locations(T, i, a, e);
            CHECK(good ? r == 0 : r == EINVAL_);
            r = pt_get_arg_locations(T, i, &u, &v);
            CHECK(good ? r == 0 && u == a && v == e : r == EINVAL_ && u == 7 && v == 7);
            break;
        }
        }
        CHECK(pt_check(T));
        CHECK(T->next_pid == next);
        for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
            const struct pt_proc *p = &T->p[k];
            CHECK(!p->used == !m[k].used);
            CHECK(!m[k].used || (p->pid == m[k].pid && p->ppid == m[k].ppid && p->pgrp == m[k].pgrp && p->sid == m[k].sid &&
                                 !p->exited == !m[k].exited && !p->stopped == !m[k].stopped &&
                                 !p->zombie == !m[k].zombie && !p->given == !m[k].given && !p->notice == !m[k].notice && !p->newids == !m[k].newids &&
                                 p->task == m[k].task && (!p->exited && !p->stopped ? 1 : p->status == m[k].status) &&
                                 !p->fresh == !m[k].fresh && !p->nostopchild == !m[k].nostop && !p->execd == !m[k].execd &&
                                 !p->late == !m[k].late && !p->ids_late == !m[k].ids_late &&
                                 !p->reported == !m[k].reported && p->chld == m[k].chld &&
                                 (!p->notice || (p->n_pid == m[k].n_pid && p->n_code == m[k].n_code && p->n_status == m[k].n_status))));
        }
        if (failed > 20) {
            return;
        }
    }
}

int main(int argc, char **argv)
{
    unsigned seeds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 200;
    test_new();
    test_by_pid();
    test_bad_caller();
    test_ids();
    test_pgrppids();
    test_msgport();
    test_args_owner();
    test_marks();
    test_child();
    test_wait();
    test_died();
    test_notice();
    test_chld();
    test_interrupted();
    test_setpgrp();
    test_reassign();
    test_failed();
    for (unsigned s = 0; s < seeds && failed <= 20; s++) {
        test_random(s);
    }
    printf("test-proctab: %u checks, %u failed (%u seeds, a table of %u)\n", checks, failed, seeds, PROCSTUB_PROCS);
    return failed != 0;
}
