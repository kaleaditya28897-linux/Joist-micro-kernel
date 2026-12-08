/* SPDX-License-Identifier: GPL-3.0-only */
/* abort.c - "glibctest abort" (Phase 7 step 3, the design's item 5):
 * Joist's glibc locks as critical sections, and blocked waits ended by
 * thread_abort, before signals exist. A thread of the test plays the
 * signal thread (step 5's); every check reports "abort: <what> ok" (or
 * FAILED) through the kernel's debug write, the last "abort: all ok".
 *
 *  1. names lock: a thread suspended while it holds the names table's
 *     lock is found in a critical section (glibc's __joist_thread_interrupt:
 *     DEFERRED, marked, resumed); the mark fires (its hook, once) as it
 *     lets the lock go; suspended outside, it is STOPPED.
 *  2. handler RPC: a thread looping through RPCs (to a server thread of the
 *     test's) and mach_port calls (the names lock) is stopped again and
 *     again; each time it is found outside a critical section its
 *     registers are rewritten to run a "handler" (as the signal thread will
 *     run one) that makes an RPC and mach_port calls itself; the handler
 *     must finish (never a deadlock on a lock the thread held), then the
 *     thread's registers are put back and it goes on.
 *  3. a slow server (Joist's own loop, __joist_mig_receive: two server
 *     threads of the test's on one port, the second serving
 *     interrupt_operation by aborting the first's blocking call with
 *     glibc's __joist_thread_cancel, as libports' does): a client blocked
 *     in its RPC is suspended without losing its Call (Phase 7 step 3,
 *     part 2: a suspend aborts nothing; the record says where it is, and
 *     the answer comes while it is suspended); then glibc's own
 *     __joist_thread_interrupt (the design's item 2): the client gets the
 *     server's answer, a partial result (the time slept), through
 *     interrupt_operation, the abort not needed; and when the server
 *     doesn't answer (it waits on a mutex: a lock's wait goes on after an
 *     abort), EINTR by thread_abort after the timeout (the Hurd's
 *     _hurdsig_interrupt_timeout, 1000 ms; not shortened), its write
 *     window's slice freed, and the server's late reply_write lands
 *     nowhere (refused; the slice's memory as the client left it).
 *     interrupt_operation's own waittime: on a port nobody serves, it
 *     returns MACH_RCV_TIMED_OUT when its time is up (joistmig's timed
 *     call).
 *  4. waits after an abort: gsync_wait (a lock's) waits again and returns
 *     only when woken; sem_wait (gsync_wait_intr) returns EINTR;
 *     clock_nanosleep returns EINTR with the time left.
 *  5. Calls to mm inside critical sections (the break's growth and mm's
 *     view: sbrk, vm_allocate): a thread making them is suspended again
 *     and again, found in mm's Call with its count raised, held stopped,
 *     resumed; and through __joist_thread_interrupt (deferred). Every one
 *     of its Calls to mm completes: none fails, the break never sticks.
 *
 * GT_NO_ABORT: built against a glibc without step 3's functions (the
 * measurement's "before"): this mode then only says so. */
#include <errno.h>
#include <mach.h>
#include <pthread.h>
#include <semaphore.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int abort_mode(void);
void gt_say(const char *s);

#ifdef GT_NO_ABORT
int abort_mode(void)
{
    gt_say("abort: not in this glibc\n");
    return 1;
}
#else

#include <mach/machine/thread_status.h>
#include <hurd/interrupt.h>
#include "joist_mig.h"
#include "joist-intr.h"
#include "joist-state.h"

/* glibc's Joist runtime (sysdeps/joist, GLIBC_PRIVATE). */
extern int __joist_mig_call(uint32_t port, struct joist_mig_msg *m);
extern int __joist_mig_receive(mach_port_t name, struct joist_mig_msg *in, uint64_t timeout);
extern int __joist_mig_reply_receive(struct joist_mig_msg *out, mach_port_t name, struct joist_mig_msg *in,
                                     uint64_t timeout);
extern int __joist_mig_window(unsigned int kind, const void *va, size_t bytes);
extern void *__joist_mig_window_allocate(size_t bytes);
extern void __joist_mig_window_free(void *p, size_t bytes);
extern int __joist_mig_reply_write(uint64_t off, const void *src, size_t bytes, size_t *done);
extern void *__joist_ports_lock(void);
extern void __joist_ports_unlock(void);
extern kern_return_t gsync_wait(mach_port_t task, vm_offset_t addr, unsigned val1, unsigned val2, natural_t msec,
                                int flags);
extern kern_return_t gsync_wake(mach_port_t task, vm_offset_t addr, unsigned val, int flags);

#define FOREVER UINT64_MAX
/* The Hurd's interrupt timeout (glibc's hurd/hurdsig.c,
 * _hurdsig_interrupt_timeout): how long the signal thread waits for the
 * server's answer to interrupt_operation before it aborts. */
#define INTERRUPT_TIMEOUT_MS 1000

static int failed;

static void check(int ok, const char *what)
{
    char line[200];
    (void)snprintf(line, sizeof line, "abort: %s %s\n", what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

static void note(const char *s)
{
    gt_say(s);
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void sleep_ms(int ms)
{
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0) {
    }
}

/* Wait (sleeping) until *P is nonzero, at most MS ms: whether it was. */
static int wait_for(volatile int *p, int ms)
{
    for (int i = 0; i < ms; i++) {
        if (__atomic_load_n(p, __ATOMIC_SEQ_CST)) {
            return 1;
        }
        sleep_ms(1);
    }
    return __atomic_load_n(p, __ATOMIC_SEQ_CST) != 0;
}

/* A port of the test's, receive right and a send right on one name. */
static mach_port_t new_port(void)
{
    mach_port_t p = MACH_PORT_NULL;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS ||
        mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS) {
        return MACH_PORT_NULL;
    }
    return p;
}

/* An RPC of the test's own: id ID, one word; its answer's code, and the
 * word in *OUT. */
static int rpc(mach_port_t port, uint32_t id, uint64_t arg, uint64_t *out, int *code)
{
    uint64_t buf[4];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.buf = buf;
    m.r[0] = id; /* no body: the word in r[1] beside it */
    m.r[1] = arg;
    int e = __joist_mig_call(port, &m);
    if (e == 0) {
        *code = (int)(uint32_t)m.r[0];
        if (out != NULL) {
            *out = m.r[1];
        }
    }
    return e;
}

/* ---- 1. the names lock ---- */

static volatile int n_holding, n_release, n_done, n_idle, n_stop;

static void *names_holder(void *arg)
{
    (void)arg;
    (void)__joist_ports_lock();
    __atomic_store_n(&n_holding, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&n_release, __ATOMIC_SEQ_CST)) {
        sched_yield();
    }
    __joist_ports_unlock();
    __atomic_store_n(&n_done, 1, __ATOMIC_SEQ_CST);
    /* Outside any critical section now, until told to stop. */
    while (!__atomic_load_n(&n_stop, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&n_idle, 1, __ATOMIC_SEQ_CST);
        sched_yield();
    }
    return NULL;
}

static void test_names_lock(void)
{
    pthread_t th;
    thread_t kt = MACH_PORT_NULL;
    if (pthread_create(&th, NULL, names_holder, NULL) != 0) {
        check(0, "names lock: a thread");
        return;
    }
    struct joist_thread *rec = __joist_pthread_record(th, &kt);
    int ok = rec != NULL && wait_for(&n_holding, 5000);
    /* Nothing here takes the names lock while the thread holds it. */
    int r = ok ? __joist_thread_interrupt(kt, rec, NULL) : -1;
    uint32_t pending = rec != NULL ? __atomic_load_n(&rec->crit_pending, __ATOMIC_SEQ_CST) : 0;
    uint32_t fired0 = rec != NULL ? __atomic_load_n(&rec->crit_fired, __ATOMIC_SEQ_CST) : 0;
    __atomic_store_n(&n_release, 1, __ATOMIC_SEQ_CST);
    int done = wait_for(&n_done, 5000); /* resumed: it runs on */
    uint32_t fired1 = rec != NULL ? __atomic_load_n(&rec->crit_fired, __ATOMIC_SEQ_CST) : 0;
    uint32_t pending1 = rec != NULL ? __atomic_load_n(&rec->crit_pending, __ATOMIC_SEQ_CST) : 1;
    check(ok && r == JOIST_INTR_DEFERRED && pending == 1, "names lock: found in a critical section, marked");
    check(done && fired1 == fired0 + 1 && pending1 == 0, "names lock: the mark fired as it let go");
    /* Outside: stopped (and its record's count 0), then let go. */
    int idle = wait_for(&n_idle, 5000);
    int r2 = idle ? __joist_thread_interrupt(kt, rec, NULL) : -1;
    uint32_t crit = rec != NULL ? __atomic_load_n(&rec->crit, __ATOMIC_SEQ_CST) : 1;
    if (r2 == JOIST_INTR_STOPPED) {
        (void)thread_resume(kt);
    }
    check(r2 == JOIST_INTR_STOPPED && crit == 0, "names lock: outside it, stopped");
    __atomic_store_n(&n_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(th, NULL);
}

/* ---- the test's server: Joist's own loop ---- */

#define ID_ECHO 1
#define ID_SLOW 10   /* sleep the word's ms; answer what was slept */
#define ID_DEAF 11   /* wait for deaf_lock; then a late reply_write */
#define ID_INTERRUPT 33000 /* interrupt_operation (the Hurd's interrupt.defs) */

static pthread_mutex_t deaf_lock = PTHREAD_MUTEX_INITIALIZER;
static thread_t slow_kt;
static volatile int slow_in, deaf_served, interrupts;
static int rw_result = -2;
static size_t rw_done = 99;

static void *server(void *arg)
{
    mach_port_t port = (mach_port_t)(uintptr_t)arg;
    uint64_t inbuf[JOIST_MIG_BUF_WORDS], outbuf[4];
    struct joist_mig_msg in, out;
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.buf = inbuf;
    out.buf = outbuf;
    int answer = 0;
    for (;;) {
        int e = answer ? __joist_mig_reply_receive(&out, port, &in, FOREVER)
                       : __joist_mig_receive(port, &in, FOREVER);
        answer = 0;
        if (e != 0) {
            continue; /* an aborted receive goes round again */
        }
        uint32_t id = joist_mig_code(&in);
        memset(&out, 0, sizeof out);
        out.buf = outbuf;
        out.r[0] = 0;
        switch (id) {
        case ID_ECHO:
            out.r[1] = in.r[1] + 1;
            break;
        case ID_SLOW: {
            thread_t kt = MACH_PORT_NULL;
            (void)__joist_pthread_record(pthread_self(), &kt);
            __atomic_store_n(&slow_kt, kt, __ATOMIC_SEQ_CST);
            __atomic_store_n(&slow_in, 1, __ATOMIC_SEQ_CST);
            int ms = (int)in.r[1];
            struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}, rem = {0, 0};
            int r = clock_nanosleep(CLOCK_MONOTONIC, 0, &t, &rem);
            int left = r == 0 ? 0 : (int)(rem.tv_sec * 1000 + rem.tv_nsec / 1000000);
            out.r[1] = (uint64_t)(ms - left); /* the partial result */
            break;
        }
        case ID_DEAF: {
            thread_t kt = MACH_PORT_NULL;
            (void)__joist_pthread_record(pthread_self(), &kt);
            __atomic_store_n(&slow_kt, kt, __ATOMIC_SEQ_CST);
            __atomic_store_n(&slow_in, 1, __ATOMIC_SEQ_CST);
            pthread_mutex_lock(&deaf_lock); /* an abort doesn't end this */
            pthread_mutex_unlock(&deaf_lock);
            static const char late[64] = "a late answer, which must land nowhere";
            rw_result = __joist_mig_reply_write(0, late, sizeof late, &rw_done);
            __atomic_store_n(&deaf_served, 1, __ATOMIC_SEQ_CST);
            out.r[1] = 1;
            break;
        }
        case ID_INTERRUPT:
            /* libports' ports_S_interrupt_operation does this through
             * hurd_thread_cancel: the thread serving the port's RPC has its
             * blocking call aborted. */
            (void)__joist_thread_cancel(__atomic_load_n(&slow_kt, __ATOMIC_SEQ_CST));
            __atomic_add_fetch(&interrupts, 1, __ATOMIC_SEQ_CST);
            break;
        default:
            out.r[0] = (uint32_t)-303; /* MIG_BAD_ID */
            break;
        }
        answer = 1;
    }
}

/* ---- 2. a handler that makes an RPC ---- */

static mach_port_t echo_port;
static volatile int a_stop, h_done;
static volatile unsigned long a_iters, a_eintr, a_bad, h_bad;

/* An RPC and mach_port calls (the names lock, several times over). */
static int some_rpcs(uint64_t i)
{
    uint64_t v = 0;
    int code = -1;
    int e = rpc(echo_port, ID_ECHO, i, &v, &code);
    if (e == EINTR) {
        return 1; /* its Call ended by a suspend: the RPC's result unknown */
    }
    mach_port_t p = MACH_PORT_NULL;
    int bad = e != 0 || code != 0 || v != i + 1;
    bad |= mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS;
    bad |= mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1) != KERN_SUCCESS;
    return bad ? 2 : 0;
}

static void *rpc_looper(void *arg)
{
    (void)arg;
    for (uint64_t i = 0; !__atomic_load_n(&a_stop, __ATOMIC_SEQ_CST); i++) {
        int r = some_rpcs(i);
        if (r == 1) {
            __atomic_add_fetch(&a_eintr, 1, __ATOMIC_SEQ_CST);
        } else if (r == 2) {
            __atomic_add_fetch(&a_bad, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&a_iters, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

/* The "handler", run on the looping thread by rewriting its registers. It
 * never returns: the test puts the thread's registers back.
 *
 * Part 1 had to save RAX, RDX, R9 and R12-R15 at the handler's entry: a
 * call the thread had been in got its outputs written over the handler's
 * registers when it next ran, and the record read after the suspend didn't
 * show them (the hand-off's Q2). Since 0010's amendment of 2026-12-03 the
 * kernel settles a call that has ended into the record on a register read
 * or write, so the state read is the thread's whole, and putting it back
 * is enough: no entry stub. (A thread still in a wait is aborted first, as
 * the Hurd's abort_thread does, so its call has ended.) */
void __attribute__((noreturn, used)) handler(uint64_t round);
void __attribute__((noreturn, used)) handler(uint64_t round)
{
    for (int k = 0; k < 3; k++) {
        if (some_rpcs(round * 3u + (uint64_t)k) != 0) {
            __atomic_add_fetch(&h_bad, 1, __ATOMIC_SEQ_CST);
        }
    }
    __atomic_store_n(&h_done, (int)round, __ATOMIC_SEQ_CST);
    for (;;) {
        sched_yield();
    }
}

#define H_ROUNDS 60

static void test_handler_rpc(void)
{
    pthread_t a, s;
    echo_port = new_port();
    if (echo_port == MACH_PORT_NULL || pthread_create(&s, NULL, server, (void *)(uintptr_t)echo_port) != 0 ||
        pthread_create(&a, NULL, rpc_looper, NULL) != 0) {
        check(0, "handler rpc: threads");
        return;
    }
    thread_t kt = MACH_PORT_NULL;
    struct joist_thread *rec = __joist_pthread_record(a, &kt);
    int stopped = 0, in_rpc = 0, deferred = 0, hung = 0, refused = 0, answered = 0, n_aborted = 0, waited = 0;
    sleep_ms(20);
    for (int round = 1; round <= H_ROUNDS && !hung && rec != NULL; round++) {
        uint32_t fired = __atomic_load_n(&rec->crit_fired, __ATOMIC_SEQ_CST);
        int r = __joist_thread_interrupt(kt, rec, NULL);
        if (r == JOIST_INTR_ANSWERED || r == JOIST_INTR_ABORTED) {
            /* It was in its echo RPC's Call: interrupted (the server
             * answers it), resumed; the RPC returns. Again. */
            answered += r == JOIST_INTR_ANSWERED;
            n_aborted += r == JOIST_INTR_ABORTED;
            round--;
            sleep_ms(1);
            continue;
        }
        if (r == JOIST_INTR_DEFERRED) {
            deferred++;
            /* The mark fires as it leaves; then try again. */
            uint64_t t0 = now_ns();
            while (__atomic_load_n(&rec->crit_fired, __ATOMIC_SEQ_CST) == fired &&
                   now_ns() - t0 < 3000000000ull) {
                sched_yield();
            }
            hung |= __atomic_load_n(&rec->crit_fired, __ATOMIC_SEQ_CST) == fired;
            round--;
            continue;
        }
        if (r != JOIST_INTR_STOPPED && r != JOIST_INTR_IN_RPC) {
            refused++;
            break;
        }
        stopped += r == JOIST_INTR_STOPPED;
        in_rpc += r == JOIST_INTR_IN_RPC;
        /* Stopped in a wait (not an RPC's: that was interrupted above)?
         * Ended first (the Hurd's abort_thread), so the state read is
         * settled: a lock's wait goes round again when it is resumed. */
        struct joist_regs jr;
        if (joist_regs_read(kt, &jr) == KERN_SUCCESS && JOIST_RS_STATE(jr.r[JR_STATE]) != JOIST_RS_SUSPENDED) {
            waited++;
            (void)thread_abort(kt);
        }
        struct i386_thread_state saved, h;
        mach_msg_type_number_t n = i386_THREAD_STATE_COUNT;
        if (thread_get_state(kt, i386_THREAD_STATE, (thread_state_t)&saved, &n) != KERN_SUCCESS) {
            refused++;
            (void)thread_resume(kt);
            break;
        }
        h = saved;
        /* Below its stack (past the red zone), aligned as at a call. */
        h.ursp = h.rsp = ((saved.ursp - 1024u) & ~(uint64_t)15) - 8u;
        h.rip = (uint64_t)(uintptr_t)handler;
        h.rdi = (uint64_t)round;
        __atomic_store_n(&h_done, 0, __ATOMIC_SEQ_CST);
        if (thread_set_state(kt, i386_THREAD_STATE, (thread_state_t)&h, i386_THREAD_STATE_COUNT) !=
            KERN_SUCCESS) {
            refused++;
            (void)thread_resume(kt);
            break;
        }
        (void)thread_resume(kt);
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_done, __ATOMIC_SEQ_CST) != round && now_ns() - t0 < 5000000000ull) {
            sleep_ms(1);
        }
        if (__atomic_load_n(&h_done, __ATOMIC_SEQ_CST) != round) {
            char line[160];
            (void)snprintf(line, sizeof line,
                           "abort: handler %d never finished: a deadlock (its critical count %u)\n", round,
                           __atomic_load_n(&rec->crit, __ATOMIC_SEQ_CST));
            note(line);
            hung = 1;
            break;
        }
        /* Back where it was: the state read (settled: 0010, amended). */
        (void)thread_suspend(kt);
        (void)thread_set_state(kt, i386_THREAD_STATE, (thread_state_t)&saved, i386_THREAD_STATE_COUNT);
        (void)thread_resume(kt);
        sleep_ms(1 + round % 3);
    }
    unsigned long it0 = __atomic_load_n(&a_iters, __ATOMIC_SEQ_CST);
    sleep_ms(50);
    unsigned long it1 = __atomic_load_n(&a_iters, __ATOMIC_SEQ_CST);
    __atomic_store_n(&a_stop, 1, __ATOMIC_SEQ_CST);
    if (!hung) {
        pthread_join(a, NULL);
    }
    char line[300];
    (void)snprintf(line, sizeof line,
                   "abort: handler rpc: %d handlers run (%d stopped outside an RPC, %d about to make one or "
                   "back, %d in a wait, ended), %d deferred, %d in an RPC's Call interrupted (%d answered, %d "
                   "aborted); the thread's loop %lu rounds (%lu RPCs EINTR, %lu wrong)\n",
                   stopped + in_rpc, stopped, in_rpc, waited, deferred, answered + n_aborted, answered, n_aborted,
                   (unsigned long)a_iters, (unsigned long)a_eintr, (unsigned long)a_bad);
    note(line);
    check(!hung && refused == 0 && stopped + in_rpc == H_ROUNDS && h_bad == 0 && a_bad == 0 && it1 > it0,
          "handler rpc: never a deadlock, the thread goes on");
    /* No RPC of the loop's is ended by a stop any more (part 1: 25-38 a
     * run): only one an interrupt found unanswered may be. */
    check((unsigned long)a_eintr <= (unsigned long)n_aborted, "handler rpc: no RPC ended by a suspend");
}

/* ---- 3. a slow server: interrupt first, abort as the fallback ---- */

static mach_port_t slow_port;
struct client {
    uint32_t id;
    int ms;
    int window; /* offer a write window over a slice */
    volatile int done;
    int e, code;
    uint64_t v;
    unsigned char *slice;
    uint32_t port_after; /* its intr_port once the RPC returned */
};

#define SLICE 4096

static void *client(void *arg)
{
    struct client *c = arg;
    if (c->window) {
        c->slice = __joist_mig_window_allocate(SLICE);
        if (c->slice != NULL) {
            memset(c->slice, 0x5a, SLICE);
            (void)__joist_mig_window(1 /* JOIST_MIG_WIN_WRITE */, c->slice, SLICE);
        }
    }
    c->e = rpc(slow_port, c->id, (uint64_t)c->ms, &c->v, &c->code);
    struct joist_thread *me = __joist_pthread_record(pthread_self(), NULL);
    c->port_after = me != NULL ? __atomic_load_n(&me->intr_port, __ATOMIC_SEQ_CST) : 1;
    if (c->window && c->slice != NULL) {
        /* As a stub's cleanup does (joist_mig.h, joist_mig_win_done): the
         * window cleared, the slice given back. */
        (void)__joist_mig_window(1, NULL, 0);
        __joist_mig_window_free(c->slice, SLICE);
    }
    __atomic_store_n(&c->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

/* The thread's state word (thread_read_regs, 0010 amended 2026-12-03). */
static uint64_t state_word(thread_t kt)
{
    struct joist_regs j;
    return joist_regs_read(kt, &j) == KERN_SUCCESS ? j.r[JR_STATE] : 0;
}

/* glibc's own (the design's item 2), as the signal thread will call it:
 * 1 if it had to abort, 0 if the server answered; -1 anything else. */
static int interrupt_then_abort(thread_t kt, struct joist_thread *rec, uint32_t *port)
{
    int r = __joist_thread_interrupt(kt, rec, port);
    return r == JOIST_INTR_ABORTED ? 1 : r == JOIST_INTR_ANSWERED ? 0 : -1;
}

static void test_slow_server(void)
{
    pthread_t s1, s2;
    slow_port = new_port();
    if (slow_port == MACH_PORT_NULL || pthread_create(&s1, NULL, server, (void *)(uintptr_t)slow_port) != 0 ||
        pthread_create(&s2, NULL, server, (void *)(uintptr_t)slow_port) != 0) {
        check(0, "slow server: threads");
        return;
    }
    /* (0) Suspended in its RPC, it stays in its Call (the record's state
     * word: waiting for the reply, stopped); the server's answer comes
     * while it is suspended (the state word: suspended), whole, not
     * EINTR; resumed, the RPC returns it. */
    struct client a0 = {.id = ID_SLOW, .ms = 300};
    pthread_t ca0;
    __atomic_store_n(&slow_in, 0, __ATOMIC_SEQ_CST);
    pthread_create(&ca0, NULL, client, &a0);
    thread_t kta0 = MACH_PORT_NULL;
    (void)__joist_pthread_record(ca0, &kta0);
    int in0 = wait_for(&slow_in, 3000);
    sleep_ms(20);
    (void)thread_suspend(kta0);
    uint64_t w0 = state_word(kta0);
    sleep_ms(500); /* the server answers meanwhile */
    uint64_t w1 = state_word(kta0);
    int held = !__atomic_load_n(&a0.done, __ATOMIC_SEQ_CST);
    (void)thread_resume(kta0);
    pthread_join(ca0, NULL);
    char line0[200];
    (void)snprintf(line0, sizeof line0,
                   "abort: suspended in its RPC: state 0x%llx, then 0x%llx; answered %d (code %d), %llu of %d ms\n",
                   (unsigned long long)w0, (unsigned long long)w1, a0.e, a0.code, (unsigned long long)a0.v, a0.ms);
    note(line0);
    check(in0 && w0 == (JOIST_RS_BLOCKED_REPLY | JOIST_RS_STOPPED) && w1 == JOIST_RS_SUSPENDED && held &&
              a0.e == 0 && a0.code == 0 && a0.v == 300,
          "slow server: suspended without losing the Call, the answer delivered meanwhile");

    /* (a) the server answers the interrupt: a partial result. */
    struct client a = {.id = ID_SLOW, .ms = 3000};
    pthread_t ca;
    __atomic_store_n(&slow_in, 0, __ATOMIC_SEQ_CST);
    uint64_t t0 = now_ns();
    pthread_create(&ca, NULL, client, &a);
    thread_t kta = MACH_PORT_NULL;
    struct joist_thread *reca = __joist_pthread_record(ca, &kta);
    int in = wait_for(&slow_in, 3000);
    sleep_ms(50);
    uint32_t port = 0;
    int ir = 0;
    int aborted = in && reca != NULL ? interrupt_then_abort(kta, reca, &port) : -1;
    pthread_join(ca, NULL);
    uint64_t took = (now_ns() - t0) / 1000000u;
    char line[240];
    (void)snprintf(line, sizeof line,
                   "abort: slow server: the client's RPC port %s; interrupt_operation %d; answered %d (code %d), "
                   "slept %llu of %d ms, after %llu ms%s\n",
                   port == slow_port ? "recorded" : "NOT recorded", ir, a.e, a.code, (unsigned long long)a.v, a.ms,
                   (unsigned long long)took, aborted ? ", ABORTED" : "");
    note(line);
    check(in && port == slow_port && aborted == 0 && a.e == 0 && a.code == 0 && a.v >= 40 && a.v < 2000 &&
              a.port_after == 0,
          "slow server: the answer through interrupt_operation");

    /* (b) the server doesn't answer: EINTR by the abort, after the
     * timeout; its late reply_write lands nowhere. */
    pthread_mutex_lock(&deaf_lock);
    struct client b = {.id = ID_DEAF, .ms = 0, .window = 1};
    pthread_t cb;
    __atomic_store_n(&slow_in, 0, __ATOMIC_SEQ_CST);
    int i0 = __atomic_load_n(&interrupts, __ATOMIC_SEQ_CST);
    t0 = now_ns();
    pthread_create(&cb, NULL, client, &b);
    thread_t ktb = MACH_PORT_NULL;
    struct joist_thread *recb = __joist_pthread_record(cb, &ktb);
    in = wait_for(&slow_in, 3000);
    sleep_ms(50);
    aborted = in && recb != NULL ? interrupt_then_abort(ktb, recb, &port) : -1;
    pthread_join(cb, NULL);
    took = (now_ns() - t0) / 1000000u;
    int interrupted = __atomic_load_n(&interrupts, __ATOMIC_SEQ_CST) > i0;
    /* Its slice given back: the next is the same first fit. */
    unsigned char *again = __joist_mig_window_allocate(SLICE);
    int same = again == b.slice && b.slice != NULL;
    if (again != NULL) {
        __joist_mig_window_free(again, SLICE);
    }
    pthread_mutex_unlock(&deaf_lock); /* the server goes on, late */
    int late = wait_for(&deaf_served, 5000);
    int untouched = b.slice != NULL;
    for (int i = 0; untouched && i < 64; i++) {
        untouched = b.slice[i] == 0x5a;
    }
    (void)snprintf(line, sizeof line,
                   "abort: no answer: interrupt_operation %d (served %d); client %s after %llu ms, %d; "
                   "late reply_write %d (%zu bytes), the slice %s\n",
                   ir, interrupted, aborted ? "aborted" : "NOT aborted", (unsigned long long)took, b.e, rw_result,
                   rw_done, untouched ? "untouched" : "WRITTEN");
    note(line);
    check(in && interrupted && aborted == 1 && b.e == EINTR && took >= INTERRUPT_TIMEOUT_MS,
          "no answer: EINTR by the abort after the timeout");
    check(same, "no answer: the call's window slice freed");
    check(late && rw_result != 0 && rw_done == 0 && untouched, "no answer: the late reply_write lands nowhere");
    /* The server goes on serving: an echo answered. */
    uint64_t v = 0;
    int code = -1;
    check(rpc(slow_port, ID_ECHO, 41, &v, &code) == 0 && code == 0 && v == 42, "no answer: the server goes on");

    /* (c) interrupt_operation's waittime (joistmig's timed call; the
     * owner, 2026-12-03): to a port nobody serves, it returns
     * MACH_RCV_TIMED_OUT when its time is up, not never. */
    mach_port_t lonely = new_port();
    t0 = now_ns();
    kern_return_t tr = lonely != MACH_PORT_NULL ? interrupt_operation(lonely, 200) : KERN_FAILURE;
    took = (now_ns() - t0) / 1000000u;
    (void)snprintf(line, sizeof line, "abort: interrupt_operation to nobody, waittime 200 ms: %d after %llu ms\n",
                   tr, (unsigned long long)took);
    note(line);
    check(tr == MACH_RCV_TIMED_OUT && took >= 195 && took < 1500, "waittime: a timed RPC ends when its time is up");
    (void)ir;
}

/* ---- 4. waits after an abort ---- */

static unsigned int gword;
static volatile int g_back;
static kern_return_t g_r = -1;

static void *gsync_waiter(void *arg)
{
    (void)arg;
    g_r = gsync_wait(mach_task_self(), (vm_offset_t)&gword, 0, 0, 0, 0);
    __atomic_store_n(&g_back, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static sem_t sem;
static int sem_r, sem_errno;
static void *sem_waiter(void *arg)
{
    (void)arg;
    sem_r = sem_wait(&sem);
    sem_errno = errno;
    return NULL;
}

static int ns_r;
static struct timespec ns_rem;
static void *sleeper(void *arg)
{
    (void)arg;
    struct timespec t = {2, 0};
    ns_r = clock_nanosleep(CLOCK_MONOTONIC, 0, &t, &ns_rem);
    return NULL;
}

static void test_waits(void)
{
    pthread_t g, s, z;
    thread_t kg = MACH_PORT_NULL, ks = MACH_PORT_NULL, kz = MACH_PORT_NULL;

    /* A lock's futex wait: aborted three times, it waits on; woken, it
     * returns. */
    gword = 0;
    pthread_create(&g, NULL, gsync_waiter, NULL);
    (void)__joist_pthread_record(g, &kg);
    sleep_ms(50);
    for (int i = 0; i < 3; i++) {
        (void)thread_abort(kg);
        sleep_ms(30);
    }
    int back_early = __atomic_load_n(&g_back, __ATOMIC_SEQ_CST);
    __atomic_store_n(&gword, 1, __ATOMIC_SEQ_CST);
    (void)gsync_wake(mach_task_self(), (vm_offset_t)&gword, 0, 0);
    int back = wait_for(&g_back, 3000);
    pthread_join(g, NULL);
    check(!back_early && back && g_r == KERN_SUCCESS, "futex: a lock's wait goes on after an abort");

    /* sem_wait (gsync_wait_intr): EINTR. */
    sem_init(&sem, 0, 0);
    pthread_create(&s, NULL, sem_waiter, NULL);
    (void)__joist_pthread_record(s, &ks);
    sleep_ms(50);
    (void)thread_abort(ks);
    sleep_ms(50);
    sem_post(&sem); /* if it is still waiting, so it ends */
    pthread_join(s, NULL);
    check(sem_r == -1 && sem_errno == EINTR, "sem_wait: EINTR after an abort");

    /* clock_nanosleep: EINTR, the time left. */
    pthread_create(&z, NULL, sleeper, NULL);
    (void)__joist_pthread_record(z, &kz);
    sleep_ms(200);
    uint64_t t0 = now_ns();
    (void)thread_abort(kz);
    pthread_join(z, NULL);
    uint64_t took = (now_ns() - t0) / 1000000u;
    uint64_t left = (uint64_t)ns_rem.tv_sec * 1000u + (uint64_t)ns_rem.tv_nsec / 1000000u;
    char line[160];
    (void)snprintf(line, sizeof line, "abort: clock_nanosleep: %d, %llu ms left of 2000, back %llu ms after\n", ns_r,
                   (unsigned long long)left, (unsigned long long)took);
    note(line);
    check(ns_r == EINTR && left >= 1000 && left <= 1950 && took < 500, "clock_nanosleep: EINTR with the time left");
}

/* ---- 5. Calls to mm inside critical sections ---- */

static volatile int m_stop;
static volatile unsigned long m_rounds, m_fail, m_brk_fail, m_brk;

static void *mm_looper(void *arg)
{
    (void)arg;
    for (unsigned long i = 0; !__atomic_load_n(&m_stop, __ATOMIC_SEQ_CST); i++) {
        /* The break grown (its region's growth: a Call to mm under the
         * break's lock), now and then, 1 MiB in all (the selftests' pool
         * is 8 MiB); mm's view (vm_allocate and vm_deallocate: Calls to
         * mm under its lock), every time. */
        if (i % 64u == 0 && i < 64u * 64u) {
            if (sbrk(16384) == (void *)-1) {
                __atomic_add_fetch(&m_brk_fail, 1, __ATOMIC_SEQ_CST);
            } else {
                __atomic_add_fetch(&m_brk, 1, __ATOMIC_SEQ_CST);
            }
        }
        vm_address_t va = 0;
        vm_size_t sz = (vm_size_t)(4096u << (i % 6u));
        if (vm_allocate(mach_task_self(), &va, sz, 1) != KERN_SUCCESS) {
            __atomic_add_fetch(&m_fail, 1, __ATOMIC_SEQ_CST);
        } else {
            ((volatile char *)va)[0] = 1;
            if (vm_deallocate(mach_task_self(), va, sz) != KERN_SUCCESS) {
                __atomic_add_fetch(&m_fail, 1, __ATOMIC_SEQ_CST);
            }
        }
        __atomic_add_fetch(&m_rounds, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

static void test_mm_crit(void)
{
    pthread_t l;
    if (pthread_create(&l, NULL, mm_looper, NULL) != 0) {
        check(0, "mm: a thread");
        return;
    }
    thread_t kt = MACH_PORT_NULL;
    struct joist_thread *rec = __joist_pthread_record(l, &kt);
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    int stops = 0, in_crit = 0, in_mm = 0, deferred = 0, bad = 0;
    uint64_t t0 = now_ns();
    sleep_ms(5);
    /* Stop it again and again, for 3 s, or once found in mm's Call 20
     * times: held stopped a while (its Call goes on, and mm answers), then
     * resumed. Every fourth time through glibc's function instead
     * (deferred while it is in a critical section). */
    while (rec != NULL && now_ns() - t0 < 3000000000ull && in_mm < 20) {
        if (stops % 4 == 3) {
            int r = __joist_thread_interrupt(kt, rec, NULL);
            deferred += r == JOIST_INTR_DEFERRED;
            if (r == JOIST_INTR_STOPPED || r == JOIST_INTR_IN_RPC) {
                (void)thread_resume(kt);
            }
            bad += r < 0;
        } else if (thread_suspend(kt) == KERN_SUCCESS) {
            uint64_t w = state_word(kt);
            uint32_t crit = __atomic_load_n(&rec->crit, __ATOMIC_SEQ_CST);
            int call = JOIST_RS_STATE(w) == JOIST_RS_BLOCKED_SEND || JOIST_RS_STATE(w) == JOIST_RS_BLOCKED_REPLY;
            in_crit += crit != 0;
            in_mm += crit != 0 && call && (w & JOIST_RS_STOPPED) != 0;
            if (crit != 0 && call) {
                sleep_ms(2); /* mm answers while it is stopped */
            }
            (void)thread_resume(kt);
        } else {
            bad++;
        }
        stops++;
        sched_yield();
    }
    unsigned long r0 = __atomic_load_n(&m_rounds, __ATOMIC_SEQ_CST);
    sleep_ms(30);
    unsigned long r1 = __atomic_load_n(&m_rounds, __ATOMIC_SEQ_CST);
    __atomic_store_n(&m_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(l, NULL);
    char line[260];
    (void)snprintf(line, sizeof line,
                   "abort: mm: %d stops (%d in a critical section, %d of them in mm's Call; %d deferred), "
                   "%lu rounds of Calls to mm, %lu failed; the break grown %lu times, %lu failed; %ld CPUs\n",
                   stops, in_crit, in_mm, deferred, r1, (unsigned long)m_fail, (unsigned long)m_brk,
                   (unsigned long)m_brk_fail, ncpu);
    note(line);
    check(bad == 0 && m_fail == 0 && m_brk_fail == 0 && m_brk > 0 && r1 > r0,
          "mm: every Call to mm inside a critical section completes");
    /* On one CPU the stopper runs only when the looper is preempted, which
     * is rarely inside mm's Call; with more it is found there often. */
    check(ncpu < 2 || in_mm > 0, "mm: a thread found stopped in mm's Call, in a critical section");
}

int abort_mode(void)
{
    note("abort: start\n");
    test_names_lock();
    test_handler_rpc();
    test_slow_server();
    test_waits();
    test_mm_crit();
    gt_say(failed ? "abort: FAILED\n" : "abort: all ok\n");
    return failed;
}

#endif
