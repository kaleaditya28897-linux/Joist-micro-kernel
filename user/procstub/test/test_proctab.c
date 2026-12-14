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
enum { ESRCH_ = 3, EINVAL_ = 22, EPERM_ = 1, ENOMEM_ = 12 };
static const struct pt_errors errs = {.esrch = ESRCH_, .einval = EINVAL_, .eperm = EPERM_, .enomem = ENOMEM_};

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
};

static void test_random(unsigned seed)
{
    struct model m[PROCSTUB_PROCS];
    int32_t next = PT_FIRST_PID;
    memset(m, 0, sizeof m);
    fresh();
    rng = 0x9e3779b97f4a7c15ull * (seed + 1);
    for (unsigned step = 0; step < 400; step++) {
        int i = (int)(rnd() % (PROCSTUB_PROCS + 2)) - 1; /* -1 .. PROCS */
        int good = i >= 0 && (uint32_t)i < PROCSTUB_PROCS && m[i].used;
        switch (rnd() % 12) {
        case 0: {
            int parent = rnd() % 4 == 0 ? -1 : i;
            int okp = parent == -1 || good;
            int room = -1;
            for (unsigned k = 0; k < PROCSTUB_PROCS && room < 0; k++) {
                room = m[k].used ? -1 : (int)k;
            }
            int r = pt_new(T, parent);
            if (!okp || room < 0) {
                CHECK(r == -1);
            } else {
                CHECK(r == room && T->p[r].pid == next);
                m[room] = (struct model){.used = 1, .pid = next, .ppid = parent == -1 ? 1 : m[parent].pid};
                m[room].pgrp = parent == -1 ? next : m[parent].pgrp;
                m[room].sid = parent == -1 ? next : m[parent].sid;
                next++;
            }
            break;
        }
        case 1:
            pt_remove(T, i);
            if (good) {
                m[i] = (struct model){0};
            }
            break;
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
            int q = -1;
            for (unsigned k = 0; k < PROCSTUB_PROCS; k++) {
                if (m[k].used && m[k].pid == pid && pid != 0) {
                    q = (int)k;
                }
            }
            if (pid == 0) {
                q = i;
            }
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
                                 !p->exited == !m[k].exited && !p->stopped == !m[k].stopped));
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
    for (unsigned s = 0; s < seeds && failed <= 20; s++) {
        test_random(s);
    }
    printf("test-proctab: %u checks, %u failed (%u seeds, a table of %u)\n", checks, failed, seeds, PROCSTUB_PROCS);
    return failed != 0;
}
