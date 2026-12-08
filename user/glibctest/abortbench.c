/* SPDX-License-Identifier: GPL-3.0-only */
/* abortbench.c - "glibctest abortbench" (Phase 7 step 3's measurement):
 * what the critical-section count costs a lock taken and released
 * uncontended. Each AB_N times after AB_WARM, timed with the TSC around
 * each; medians, least and greatest, in TSC counts:
 *   pthread_mutex_lock and unlock (htl's mutex: no Joist lock, so no
 *        count; the control);
 *   the names table's lock and unlock (glibc's __joist_ports_lock: the
 *        count raised and lowered around it since step 3);
 *   an RPC's round trip to a server thread of the program's own (Joist's
 *        loop, __joist_mig_receive), a word each way: the names lock
 *        twice in the client and twice or more in the server.
 * Only what the glibc of Phase 7 step 2 has too, so the same program
 * links with either (the "before" and "after").
 *
 * Phase 7 step 3, part 2 (not with -DGT_NO_ABORT): the signal thread's
 * function on a thread blocked in an RPC, suspend to resume
 * (__joist_thread_interrupt: suspend, read, interrupt_operation to the
 * server, the Call's answer awaited, resume): a client looping on an RPC
 * its server serves by sleeping, a second server thread serving
 * interrupt_operation by aborting that sleep (libports' cancel); timed
 * from the call to its return, each time the client was found waiting
 * for its reply, AB_INTR_N times after AB_INTR_WARM. */
#include <mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <errno.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include "joist_mig.h"

int abortbench(void);
void gt_say(const char *s);

extern int __joist_mig_call(uint32_t port, struct joist_mig_msg *m);
extern int __joist_mig_receive(mach_port_t name, struct joist_mig_msg *in, uint64_t timeout);
extern int __joist_mig_reply_receive(struct joist_mig_msg *out, mach_port_t name, struct joist_mig_msg *in,
                                     uint64_t timeout);
extern void *__joist_ports_lock(void);
extern void __joist_ports_unlock(void);

#ifndef AB_N
#define AB_N 20000
#endif
#define AB_WARM 2000

static uint64_t tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory"); /* as glibctest.c's */
    return (uint64_t)hi << 32 | lo;
}

static int by_value(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void report(const char *what, uint64_t *t, int n, int bad)
{
    qsort(t, (size_t)n, sizeof t[0], by_value);
    char line[200];
    (void)snprintf(line, sizeof line, "abortbench: %s: median %llu, least %llu, most %llu (n %d)%s\n", what,
                   (unsigned long long)t[n / 2], (unsigned long long)t[0], (unsigned long long)t[n - 1], n,
                   bad ? " (FAILED)" : "");
    gt_say(line);
}

static void *echo(void *arg)
{
    mach_port_t port = (mach_port_t)(uintptr_t)arg;
    static uint64_t inbuf[JOIST_MIG_BUF_WORDS], outbuf[4];
    struct joist_mig_msg in, out;
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.buf = inbuf;
    out.buf = outbuf;
    int answer = 0;
    for (;;) {
        int e = answer ? __joist_mig_reply_receive(&out, port, &in, UINT64_MAX)
                       : __joist_mig_receive(port, &in, UINT64_MAX);
        answer = e == 0;
        memset(&out, 0, sizeof out);
        out.buf = outbuf;
        out.r[1] = in.r[1] + 1;
    }
    return NULL;
}

#ifndef GT_NO_ABORT
#include <time.h>
#include "joist-intr.h"
#include "joist-state.h"

#ifndef AB_INTR_N
#define AB_INTR_N 400
#endif
#define AB_INTR_WARM 40
#define ID_SLEEP 10
#define ID_INTERRUPT 33000 /* interrupt_operation (the Hurd's interrupt.defs) */

static thread_t sleeper_kt;
static volatile int intr_stop;
static volatile unsigned long intr_rounds, intr_bad;

static void *intr_server(void *arg)
{
    mach_port_t port = (mach_port_t)(uintptr_t)arg;
    static __thread uint64_t inbuf[JOIST_MIG_BUF_WORDS], outbuf[4];
    struct joist_mig_msg in, out;
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.buf = inbuf;
    out.buf = outbuf;
    int answer = 0;
    for (;;) {
        int e = answer ? __joist_mig_reply_receive(&out, port, &in, UINT64_MAX)
                       : __joist_mig_receive(port, &in, UINT64_MAX);
        answer = e == 0;
        if (e != 0) {
            continue;
        }
        memset(&out, 0, sizeof out);
        out.buf = outbuf;
        if ((uint32_t)in.r[0] == ID_SLEEP) {
            thread_t kt = MACH_PORT_NULL;
            (void)__joist_pthread_record(pthread_self(), &kt);
            __atomic_store_n(&sleeper_kt, kt, __ATOMIC_SEQ_CST);
            struct timespec t = {10, 0};
            out.r[1] = clock_nanosleep(CLOCK_MONOTONIC, 0, &t, &t) == EINTR; /* 1: interrupted */
        } else if ((uint32_t)in.r[0] == ID_INTERRUPT) {
            (void)__joist_thread_cancel(__atomic_load_n(&sleeper_kt, __ATOMIC_SEQ_CST));
        } else {
            out.r[0] = (uint32_t)-303;
        }
    }
    return NULL;
}

static void *intr_client(void *arg)
{
    mach_port_t port = (mach_port_t)(uintptr_t)arg;
    uint64_t buf[4];
    while (!__atomic_load_n(&intr_stop, __ATOMIC_SEQ_CST)) {
        struct joist_mig_msg msg;
        memset(&msg, 0, sizeof msg);
        msg.buf = buf;
        msg.r[0] = ID_SLEEP;
        if (__joist_mig_call(port, &msg) != 0 || (uint32_t)msg.r[0] != 0 || msg.r[1] != 1) {
            __atomic_add_fetch(&intr_bad, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&intr_rounds, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

/* 1 if the client is waiting for its reply (a server thread asleep in it). */
static int client_waiting(thread_t kt)
{
    struct joist_regs j;
    return joist_regs_read(kt, &j) == KERN_SUCCESS && JOIST_RS_STATE(j.r[JR_STATE]) == JOIST_RS_BLOCKED_REPLY;
}

static int bench_interrupt(uint64_t *t)
{
    mach_port_t p = MACH_PORT_NULL;
    pthread_t s1, s2, c;
    int bad = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS ||
              mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS;
    bad |= !bad && (pthread_create(&s1, NULL, intr_server, (void *)(uintptr_t)p) != 0 ||
                    pthread_create(&s2, NULL, intr_server, (void *)(uintptr_t)p) != 0 ||
                    pthread_create(&c, NULL, intr_client, (void *)(uintptr_t)p) != 0);
    thread_t kt = MACH_PORT_NULL;
    struct joist_thread *rec = bad ? NULL : __joist_pthread_record(c, &kt);
    int n = 0, other = 0;
    for (int i = 0; rec != NULL && i < AB_INTR_WARM + AB_INTR_N && other < 1000; i++) {
        for (int w = 0; w < 100000 && !client_waiting(kt); w++) {
            sched_yield();
        }
        uint64_t t0 = tsc();
        int r = __joist_thread_interrupt(kt, rec, NULL);
        uint64_t t1 = tsc();
        if (r != JOIST_INTR_ANSWERED) {
            other++; /* not in its Call after all (between two), or deferred */
            if (r == JOIST_INTR_STOPPED || r == JOIST_INTR_IN_RPC) {
                (void)thread_resume(kt);
            }
            i--;
            continue;
        }
        if (i >= AB_INTR_WARM) {
            t[n++] = t1 - t0;
        }
    }
    __atomic_store_n(&intr_stop, 1, __ATOMIC_SEQ_CST);
    char line[200];
    (void)snprintf(line, sizeof line,
                   "abortbench: interrupt: %lu RPCs, %lu wrong; %d times not found in its Call\n",
                   (unsigned long)intr_rounds, (unsigned long)intr_bad, other);
    gt_say(line);
    bad |= n != AB_INTR_N || intr_bad != 0;
    report("the signal thread's function on a thread in an RPC, suspend to resume", t, n > 0 ? n : 1, bad);
    return bad;
}
#endif

int abortbench(void)
{
    static uint64_t t[AB_N];
    static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
    int failed_any = 0;

    for (int i = 0; i < AB_WARM; i++) {
        pthread_mutex_lock(&m);
        pthread_mutex_unlock(&m);
    }
    for (int i = 0; i < AB_N; i++) {
        uint64_t t0 = tsc();
        pthread_mutex_lock(&m);
        pthread_mutex_unlock(&m);
        t[i] = tsc() - t0;
    }
    report("pthread_mutex_lock and unlock", t, AB_N, 0);

    for (int i = 0; i < AB_WARM; i++) {
        (void)__joist_ports_lock();
        __joist_ports_unlock();
    }
    for (int i = 0; i < AB_N; i++) {
        uint64_t t0 = tsc();
        (void)__joist_ports_lock();
        __joist_ports_unlock();
        t[i] = tsc() - t0;
    }
    report("the names lock, lock and unlock", t, AB_N, 0);

    mach_port_t p = MACH_PORT_NULL;
    int bad = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS ||
              mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS;
    pthread_t s;
    bad |= !bad && pthread_create(&s, NULL, echo, (void *)(uintptr_t)p) != 0;
    uint64_t buf[4];
    for (int i = 0; i < AB_WARM + AB_N && !bad; i++) {
        struct joist_mig_msg msg;
        memset(&msg, 0, sizeof msg);
        msg.buf = buf;
        msg.r[0] = 1;
        msg.r[1] = (uint64_t)i;
        uint64_t t0 = tsc();
        int e = __joist_mig_call(p, &msg);
        uint64_t t1 = tsc();
        bad |= e != 0 || msg.r[1] != (uint64_t)i + 1;
        if (i >= AB_WARM) {
            t[i - AB_WARM] = t1 - t0;
        }
    }
    report("an RPC's round trip (own server thread)", t, bad ? 1 : AB_N, bad);
    failed_any |= bad;
#ifndef GT_NO_ABORT
    failed_any |= bench_interrupt(t);
#endif
    gt_say(failed_any ? "abortbench: FAILED\n" : "abortbench: done\n");
    return failed_any;
}
