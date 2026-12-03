/* SPDX-License-Identifier: GPL-3.0-only */
/* test_crit.c - host tests of the critical-section count of
 * glibc/sysdeps/joist/joist-thread.h (Phase 7 step 3, the design's item 1):
 * __joist_crit_enter, __joist_crit_leave and the pending mark.
 *
 * Directed: nesting (the count back to 0, no hook without a mark); a mark
 * set at depth 2 fires once, at 0, and is cleared; a mark set outside
 * any section fires at the next section's end; the hook sees the count 0.
 *
 * Then the signal thread's race, on the host: the signal thread reads the
 * count only while the target is suspended, which can be at any of the
 * target's instructions. A POSIX signal handler on the target's own thread
 * runs at any of them too, so the handler plays the signal thread: it
 * reads the count and, at 0, checks that the lock the target holds inside
 * its sections (HELD) isn't held; above 0 it sets the mark, as the signal
 * thread will. The target loops through nested sections; another thread
 * sends it signals. At the end every mark the handler set (from clear)
 * must have fired exactly once: one lost is a signal never delivered, the
 * race the leave's order (count stored, then the mark read) is for. And
 * on time: no mark is still set as the target enters its next section (a
 * mark is set only inside one, and the leave to 0 reads it after storing
 * the count, so it fires there; read before, a mark set in between waits
 * for the next section's end, which may be never).
 *
 * usage: test-crit [SIGNALS] */
#include "joist-thread.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

static unsigned failed;

#define CHECK(c)                                                                  \
    do {                                                                          \
        if (!(c)) {                                                               \
            fprintf(stderr, "test-crit: %s:%d: failed: %s\n", __FILE__, __LINE__, #c); \
            failed++;                                                             \
        }                                                                         \
    } while (0)

/* The hook, as sysdeps/joist's (joist-sync.c): the mark cleared, counted.
 * Here also: the count is 0 when it runs. */
static volatile sig_atomic_t hook_bad;

void __joist_crit_pending(struct joist_thread *t)
{
    if (__atomic_load_n(&t->crit, __ATOMIC_RELAXED) != 0) {
        hook_bad = 1;
    }
    __joist_crit_clear(t);
}

static void directed(void)
{
    struct joist_thread t = {0};

    /* Nesting, no mark: the count back to 0, no hook. */
    __joist_crit_enter(&t);
    __joist_crit_enter(&t);
    __joist_crit_enter(&t);
    CHECK(t.crit == 3);
    __joist_crit_leave(&t);
    __joist_crit_leave(&t);
    CHECK(t.crit == 1);
    __joist_crit_leave(&t);
    CHECK(t.crit == 0 && t.crit_fired == 0 && t.crit_pending == 0);

    /* A mark at depth 2: nothing at 1; once at 0, cleared. */
    __joist_crit_enter(&t);
    __joist_crit_enter(&t);
    t.crit_pending = 1;
    __joist_crit_leave(&t);
    CHECK(t.crit == 1 && t.crit_fired == 0 && t.crit_pending == 1);
    __joist_crit_leave(&t);
    CHECK(t.crit == 0 && t.crit_fired == 1 && t.crit_pending == 0);
    /* Not again: the next section is a plain one. */
    __joist_crit_enter(&t);
    __joist_crit_leave(&t);
    CHECK(t.crit_fired == 1);

    /* A mark set at depth 0 (the signal thread never sets one there; the
     * hook still runs at the next section's end, and only then). */
    t.crit_pending = 1;
    __joist_crit_enter(&t);
    CHECK(t.crit_fired == 1);
    __joist_crit_leave(&t);
    CHECK(t.crit == 0 && t.crit_fired == 2 && t.crit_pending == 0);

    /* Marked again while already marked: one firing. */
    __joist_crit_enter(&t);
    t.crit_pending = 1;
    __joist_crit_enter(&t);
    t.crit_pending = 1;
    __joist_crit_leave(&t);
    __joist_crit_leave(&t);
    CHECK(t.crit_fired == 3 && t.crit_pending == 0);
    CHECK(!hook_bad);
}

/* The race. */
static struct joist_thread target;
static volatile int held; /* the target's lock, inside its sections */
static volatile unsigned long marks, at_zero, seen_held, late;
static volatile int stop;
static pthread_t target_th;

static void on_signal(int sig)
{
    (void)sig;
    if (__atomic_load_n(&target.crit, __ATOMIC_RELAXED) != 0) {
        if (!__atomic_load_n(&target.crit_pending, __ATOMIC_RELAXED)) {
            marks++;
        }
        __atomic_store_n(&target.crit_pending, 1, __ATOMIC_RELAXED);
    } else {
        at_zero++;
        if (held) {
            seen_held++; /* a handler would have run inside the lock */
        }
    }
}

static uint64_t rnd(uint64_t *s)
{
    *s ^= *s << 13;
    *s ^= *s >> 7;
    *s ^= *s << 17;
    return *s;
}

static void section(uint64_t *s, int depth)
{
    __joist_crit_enter(&target);
    if (depth == 0) {
        held = 1;
    }
    for (volatile unsigned i = 0; i < (unsigned)(rnd(s) % 64u); i++) {
    }
    if (depth < 2 && rnd(s) % 4u == 0) {
        section(s, depth + 1);
    }
    if (depth == 0) {
        held = 0;
    }
    __joist_crit_leave(&target);
}

static void *target_main(void *p)
{
    (void)p;
    uint64_t s = 0x9e3779b97f4a7c15ull;
    while (!stop) {
        if (__atomic_load_n(&target.crit_pending, __ATOMIC_RELAXED)) {
            late++; /* a mark its section's end didn't fire */
        }
        section(&s, 0);
        for (volatile unsigned i = 0; i < (unsigned)(rnd(&s) % 32u); i++) {
        }
    }
    return NULL;
}

#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define UNDER_TSAN 1 /* TSan holds a signal until the thread calls into it */
#endif
#endif

static void race(unsigned long nsig)
{
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR1, &sa, NULL);
    pthread_create(&target_th, NULL, target_main, NULL);
    for (unsigned long i = 0; i < nsig; i++) {
        pthread_kill(target_th, SIGUSR1);
        if (i % 64u == 0) {
            struct timespec ts = {0, 20000};
            nanosleep(&ts, NULL);
        }
    }
    struct timespec ts = {0, 5000000};
    nanosleep(&ts, NULL);
    stop = 1;
    pthread_join(target_th, NULL);
    /* The target's last section ended: every mark set has fired. */
    CHECK(target.crit == 0);
    CHECK(target.crit_pending == 0);
    CHECK(marks == target.crit_fired);
    CHECK(seen_held == 0);
    CHECK(late == 0);
    CHECK(!hook_bad);
#ifndef UNDER_TSAN
    CHECK(marks > 0 && at_zero > 0); /* both cases seen */
#endif
    printf("test-crit: %lu signals: %lu found in a section (marked from clear), %lu outside; %u fired\n", nsig,
           (unsigned long)marks, (unsigned long)at_zero, target.crit_fired);
    if (late != 0) {
        fprintf(stderr, "test-crit: %lu marks fired late (lost: a mark left at depth 0)\n", (unsigned long)late);
    }
    if (marks != target.crit_fired) {
        fprintf(stderr, "test-crit: %lu marks set, %u fired: %s\n", (unsigned long)marks, target.crit_fired,
                marks > target.crit_fired ? "a mark lost" : "a firing without a mark");
    }
}

static void *watchdog(void *p)
{
    (void)p;
    sleep(300);
    fprintf(stderr, "test-crit: hung\n");
    abort();
}

int main(int argc, char **argv)
{
    unsigned long nsig = argc > 1 ? strtoul(argv[1], NULL, 0) : 200000u;
    pthread_t wd;
    pthread_create(&wd, NULL, watchdog, NULL);
    directed();
    race(nsig);
    printf("test-crit: %u failed\n", failed);
    return failed != 0;
}
