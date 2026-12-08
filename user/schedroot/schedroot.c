/* SPDX-License-Identifier: GPL-3.0-only */
/* schedroot.c - a root task that tests the scheduler from user mode (Phase
 * 3 step 5; docs/abi.md, *Scheduling*). Module 0 is worker, loaded here as
 * several tasks. Each shares a page with the root (lib/work.h): the root
 * writes its role there, and reads its count, which only moves while the
 * worker runs. So who ran, and for what share of the time, can be read off
 * without a clock.
 *
 * The root has priority 128 (the kernel gives it that). Workers below it
 * run only while it sleeps (a Recv with a timeout on an endpoint nobody
 * sends to), and waking, it preempts them: they never call the kernel.
 *
 * Shares are checked against wide bounds: under an emulator on a busy host
 * time is uneven, and what is being told apart is a fifth from all or
 * nothing. */
#define TEST_NAME "sched"
#include "../lib/testroot.h"

#define SLEEP_NS     (300 * J_MS)
#define BUSY_COUNTS  30000000u
#ifndef SERVE_COUNTS
#define SERVE_COUNTS 200000u /* a request's work: enough that the call itself is small beside it */
#endif

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free, uint64_t ncpus);

/* Be busy without calling the kernel, for longer than the root's budget. */
static void busy(void)
{
    static struct work mine;
    work_spin(&mine, BUSY_COUNTS);
}

static uint64_t percent(uint64_t a, uint64_t b)
{
    return a + b == 0 ? 0 : a * 100u / (a + b);
}

/* A result, with the two counts behind it (the raw data, for the record). */
static void report(const char *what, uint64_t pct, uint64_t a, uint64_t b)
{
    j_puts("sched: ");
    j_puts(what);
    j_puts(" ");
    j_putu(pct);
    j_puts("% (counts ");
    j_putu(a);
    j_puts(", ");
    j_putu(b);
    j_puts(")\n");
}

/* 1. Fixed priorities, and preemption on waking. */
static void test_priority(void)
{
    struct worker low = worker_new(WORK_SPIN, 0);
    worker_run(&low, 50, 10 * J_MS, 10 * J_MS);
    busy();
    check(low.w->count == 0, "a lower priority ran while the root could");
    sleep_ns(SLEEP_NS); /* now it runs; the timeout takes the CPU back from it */
    uint64_t c = low.w->count;
    check(c != 0, "a lower priority didn't run while the root slept");
    busy();
    check(low.w->count == c, "a lower priority ran after the root woke");

    /* The other way: a higher priority runs the moment it can, and the
     * root gets the CPU back only when its budget is spent. */
    struct worker high = worker_new(WORK_SPIN, 0);
    worker_run(&high, 200, 2 * J_MS, 10 * J_MS);
    check(high.w->count != 0, "a higher priority didn't run at once");
    worker_stop(&high);
    worker_stop(&low);
    c = low.w->count;
    uint64_t h = high.w->count;
    sleep_ns(SLEEP_NS / 10);
    check(low.w->count == c && high.w->count == h, "a thread ran without a context");
    j_puts("sched: priorities ok\n");
}

/* 2. A budget is enforced: 2 ms in every 10, over a lower priority that
 * takes the rest. Without enforcement the higher one would take it all. */
static void test_budget(void)
{
    struct worker a = worker_new(WORK_SPIN, 0);
    struct worker b = worker_new(WORK_SPIN, 0);
    worker_run(&b, 50, 10 * J_MS, 10 * J_MS);
    worker_run(&a, 60, 2 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    uint64_t pct = percent(a.w->count, b.w->count);
    worker_stop(&a);
    worker_stop(&b);
    check(b.w->count != 0, "a spent budget kept the CPU from a lower priority");
    check(pct >= 8 && pct <= 40, "2 ms in 10 wasn't about a fifth of the time");
    report("budget ok: 2 ms in every 10 got", pct, a.w->count, b.w->count);
}

/* 3. Time in the kernel is charged too: a thread that does nothing but
 * make system calls, with 2 ms in every 10, leaves a lower priority about
 * four fifths of what it gets alone. */
static void test_kernel_time(void)
{
    struct worker b = worker_new(WORK_SPIN, 0);
    struct worker a = worker_new(WORK_CALLS, 0);
    worker_run(&b, 50, 10 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    uint64_t alone = b.w->count;
    worker_run(&a, 60, 2 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    uint64_t beside = b.w->count - alone;
    worker_stop(&a);
    worker_stop(&b);
    check(alone != 0 && a.w->count != 0, "a worker didn't run");
    uint64_t pct = beside * 100u / alone;
    check(pct >= 60 && pct <= 92, "a budget spent in system calls wasn't about a fifth of the time");
    report("kernel time ok: beside 2 ms in every 10 of system calls, a spinner kept", pct, beside, alone);
}

/* 4. Equals take turns. */
static void test_equals(void)
{
    struct worker a = worker_new(WORK_SPIN, 0);
    struct worker b = worker_new(WORK_SPIN, 0);
    worker_run(&a, 50, 10 * J_MS, 10 * J_MS);
    worker_run(&b, 50, 10 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    uint64_t pct = percent(a.w->count, b.w->count);
    worker_stop(&a);
    worker_stop(&b);
    check(pct >= 30 && pct <= 70, "two equals didn't share the time about evenly");
    report("equals ok: one of two got", pct, a.w->count, b.w->count);
}

/* 5. Donation: a passive server works on its client's time. The client
 * has 2 ms in every 10 at priority 60; the server, with no context, does
 * all the work, above a spinner at 50 and out of the client's budget: the
 * spinner keeps about four fifths of what it gets alone. */
static void test_donation(void)
{
    struct worker server = worker_new(WORK_SERVE, SERVE_COUNTS);
    struct worker client = worker_new(WORK_CLIENT, 0);
    struct worker other = worker_new(WORK_SPIN, 0);
    uint64_t ep = slot_new();
    must(j_obj_create(J_ENDPOINT, ep), "obj_create");
    must(j_cap_give(server.task, ep, 0, J_R_RECV), "cap_give (server)");
    must(j_cap_give(client.task, ep, 0, J_R_SEND), "cap_give (client)");
    /* The server's start: a context above the root's until its first Recv. */
    worker_run(&server, 200, 10 * J_MS, 10 * J_MS);
    worker_stop(&server);
    check(server.w->count == 0, "the server worked before anyone called");
    worker_run(&other, 50, 10 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    check(server.w->count == 0, "a passive server ran with no caller");
    uint64_t alone = other.w->count;
    check(alone != 0, "the spinner didn't run");
    worker_run(&client, 60, 2 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    uint64_t s = server.w->count;
    uint64_t calls = client.w->count;
    uint64_t beside = other.w->count - alone;
    check(s != 0 && calls != 0, "the server never ran on its client's time");
    uint64_t kept = beside * 100u / alone;
    uint64_t pct = percent(s, beside);
    check(kept >= 60 && kept <= 92, "a server's work wasn't limited by its client's budget");
    check(pct >= 8 && pct <= 40, "work on donated time wasn't about the client's fifth");
    j_puts("sched: ");
    j_putu(calls);
    j_puts(" calls served;\n");
    report("donation ok: a passive server on its client's 2 ms in every 10 got", pct, s, beside);
    report("donation ok: and the spinner beside them kept", kept, beside, alone);
}

/* 6. The clock (Phase 5 step 7: what glibc's clock_gettime stands on):
 * it says how many CPUs there are, it never goes back, and a sleep of 5 ms
 * reads as at least 5 ms (and not wildly more). */
static void test_clock(uint64_t ncpus)
{
    uint64_t t0, cpus;
    check(j_clock(&t0, &cpus) == J_OK, "clock refused");
    check(cpus == ncpus, "clock's CPU count isn't the kernel's");
    uint64_t last = t0;
    for (unsigned i = 0; i < 1000u; i++) {
        uint64_t now, c;
        j_clock(&now, &c);
        check(now >= last, "the clock went back");
        last = now;
    }
    sleep_ns(5 * J_MS);
    uint64_t t1;
    j_clock(&t1, &cpus);
    check(t1 - t0 >= 5 * J_MS, "a 5 ms sleep read as less");
    check(t1 - t0 < 1000 * J_MS, "a 5 ms sleep read as over a second");
    j_puts("sched: clock ok: a 5 ms sleep read as ");
    j_putu((t1 - t0) / 1000u);
    j_puts(" us, CPUs ");
    j_putu(cpus);
    j_puts("\n");
}

/* 6b. The timer is moved sooner while a thread runs (0017's amendment of
 * 2026-12-01: the timer only ever moves to a sooner moment, so it must move
 * to one). A spinner below the root holds the CPU on 10 ms in every 10;
 * the root sleeps 1 ms at a time. Nothing idles, so only an exit that
 * moves the timer sooner, to the root's timeout, wakes it on time: a
 * kernel that kept the later setting would wake it at the spinner's
 * budget end, up to 10 ms on. The median over SOONER_N sleeps, against a
 * bound wide enough for an emulator (SOONER_MAX_NS). */
#define SOONER_N      32u
#ifndef SOONER_MAX_NS
#define SOONER_MAX_NS (4u * J_MS)
#endif
static void test_sooner(void)
{
    struct worker low = worker_new(WORK_SPIN, 0);
    worker_run(&low, 50, 10 * J_MS, 10 * J_MS);
    sleep_ns(50 * J_MS); /* the spinner under way (its count moves in steps) */
    check(low.w->count != 0, "the spinner didn't run while the root slept");
    uint64_t took[SOONER_N];
    for (unsigned i = 0; i < SOONER_N; i++) {
        uint64_t t0, t1, c;
        j_clock(&t0, &c);
        sleep_ns(J_MS);
        j_clock(&t1, &c);
        took[i] = t1 - t0;
    }
    worker_stop(&low);
    for (unsigned i = 1; i < SOONER_N; i++) { /* (insertion sort: 32 values) */
        for (unsigned j = i; j > 0 && took[j - 1] > took[j]; j--) {
            uint64_t x = took[j];
            took[j] = took[j - 1];
            took[j - 1] = x;
        }
    }
    uint64_t med = took[SOONER_N / 2];
    check(took[0] >= J_MS, "a 1 ms sleep read as less");
    j_puts("sched: sooner: a 1 ms sleep beside a spinner took (median) ");
    j_putu(med / 1000u);
    j_puts(" us, at most ");
    j_putu(took[SOONER_N - 1] / 1000u);
    j_puts(" us\n");
    check(med <= SOONER_MAX_NS, "a 1 ms sleep beside a spinner ended late: the timer wasn't moved sooner");
    j_puts("sched: sooner ok\n");
}

/* 7. A thread sets its own TLS base (0010; glibc's TLS_INIT_TP on Joist):
 * it reads its own register record, points the TLS base at a block of its
 * memory and writes the record back, which resumes it after the read with
 * the new base: %fs:0 then reads the block's first word. */
static volatile uint64_t tls_block[2] = {0x6a6f697374u, 0};
static volatile uint64_t tls_seen;
static uint64_t tls_slot;
static uint8_t tls_stack[4096] __attribute__((aligned(16)));

static void tls_thread(void)
{
    struct j_thread_regs r;
    /* The record holds the pc the read returns to: written back, the
     * thread resumes there, every register as then. A flag in memory
     * (which the write doesn't restore) tells the second arrival from the
     * first. */
    volatile int written = 0;
    uint64_t v = 0, e1 = j_thread_read_regs(tls_slot, &r), e2 = 0;
    if (e1 == J_OK && !written) {
        written = 1;
        r.tls = (uint64_t)(uintptr_t)tls_block;
        e2 = j_thread_write_regs(tls_slot, &r); /* goes on after the read */
    }
    if (e1 == J_OK && e2 == J_OK) {
        __asm__ volatile("mov %%fs:0, %0" : "=r"(v));
    }
    tls_seen = v != 0 ? v : 1000u + e1 * 100u + e2;
    for (;;) {
        sleep_ns(1000 * J_MS);
    }
}

static void test_own_tls(void)
{
    tls_slot = slot_new();
    uint64_t sc = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, tls_slot, (uint64_t)(uintptr_t)tls_thread,
                        (uint64_t)(uintptr_t)(tls_stack + sizeof tls_stack - 8u)),
         "thread_spawn (tls)");
    must(j_sc_create(sc, 100, 10 * J_MS, 10 * J_MS), "sc_create (tls)");
    must(j_sc_bind(sc, tls_slot), "sc_bind (tls)");
    for (unsigned i = 0; i < 100u && tls_seen == 0; i++) {
        sleep_ns(J_MS);
    }
    if (tls_seen != tls_block[0]) {
        j_puts("sched: own tls: the thread saw ");
        j_putu(tls_seen);
        j_puts("\n");
    }
    check(tls_seen == tls_block[0], "a thread's own TLS base didn't take");
    must(j_thread_kill(tls_slot), "thread_kill (tls)");
    j_puts("sched: own tls ok\n");
}

/* 7b. The TLS base by thread_set_tls (0010's amendment of 2026-12-02;
 * Phase 7 step 2), beside the old way above, which still works. First a
 * thread sets its own base with the one call, which returns like any other
 * (no flag, no second arrival), and reads %fs:0 through it; a base that
 * isn't a user address is refused and leaves the base as it was. Then the
 * root sets another thread's base: before it first runs, and again while
 * it is suspended, the thread seeing the new base after resume (and the
 * record showing it meanwhile). */
static volatile uint64_t set_block[3][2] = {{0x7365742d746c73u, 0}, {0x6261736531u, 0}, {0x6261736532u, 0}};
static volatile uint64_t set_seen;  /* the own thread's result, then the other's %fs:0 */
static volatile uint64_t set_reads; /* the other's reads so far */
static uint64_t set_slot;
static uint8_t set_stack[2][4096] __attribute__((aligned(16)));

static uint64_t fs0(void)
{
    uint64_t v;
    __asm__ volatile("mov %%fs:0, %0" : "=r"(v));
    return v;
}

static void set_own_thread(void)
{
    uint64_t e1 = j_thread_set_tls(set_slot, (uint64_t)(uintptr_t)set_block[0]);
    uint64_t v1 = e1 == J_OK ? fs0() : 0;
    /* Refused, and the base kept: the kernel half, the first address past
     * the user half. */
    uint64_t e2 = j_thread_set_tls(set_slot, 0xffff800000000000ull);
    uint64_t e3 = j_thread_set_tls(set_slot, 0x0000800000000000ull);
    uint64_t v2 = e1 == J_OK ? fs0() : 0;
    set_seen = e1 == J_OK && e2 == J_E_RANGE && e3 == J_E_RANGE && v1 == v2 ? v1
                                                                         : 1000u + e1 * 100u + e2 * 10u + e3;
    for (;;) {
        sleep_ns(1000 * J_MS);
    }
}

/* The other thread's sleep: the root suspends it while it sleeps. Phase
 * 7 step 3 (part 1) had to take J_E_ABORTED here: a suspend aborted the
 * Recv it sleeps in (seen in smp4-sched under load). Since 0010's
 * amendment of 2026-12-03 a suspend aborts nothing: the Recv times out
 * while the thread is stopped, and it returns J_E_TIMEOUT once resumed,
 * which is all this accepts again. */
static void set_sleep(uint64_t ns)
{
    struct j_msg m = {0};
    uint64_t e = j_recv(nobody, &m, ns);
    if (e != J_E_TIMEOUT) {
        die("set tls: a Recv on an endpoint nobody sends to didn't time out (a suspend aborted it?)");
    }
}

static void set_other_thread(void)
{
    for (;;) {
        set_seen = fs0(); /* (its base is set before it first runs) */
        set_reads = set_reads + 1u;
        set_sleep(J_MS);
    }
}

static int set_wait(uint64_t want)
{
    for (unsigned i = 0; i < 200u && set_seen != want; i++) {
        sleep_ns(J_MS);
    }
    return set_seen == want;
}

static void test_set_tls(void)
{
    uint64_t sc = slot_new();
    must(j_sc_create(sc, 100, 10 * J_MS, 10 * J_MS), "sc_create (set tls)");
    /* Its own. */
    set_slot = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, set_slot, (uint64_t)(uintptr_t)set_own_thread,
                        (uint64_t)(uintptr_t)(set_stack[0] + sizeof set_stack[0] - 8u)),
         "thread_spawn (set tls)");
    must(j_sc_bind(sc, set_slot), "sc_bind (set tls)");
    if (!set_wait(set_block[0][0])) {
        j_puts("sched: set tls: its own: the thread saw ");
        j_putu(set_seen);
        j_puts("\n");
    }
    check(set_seen == set_block[0][0], "thread_set_tls of a thread's own base didn't take");
    must(j_thread_kill(set_slot), "thread_kill (set tls)");
    /* Another's: set before it runs, then while suspended. */
    set_seen = 0;
    uint64_t sc2 = slot_new();
    must(j_sc_create(sc2, 100, 10 * J_MS, 10 * J_MS), "sc_create (set tls, other)");
    uint64_t other = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, other, (uint64_t)(uintptr_t)set_other_thread,
                        (uint64_t)(uintptr_t)(set_stack[1] + sizeof set_stack[1] - 8u)),
         "thread_spawn (set tls, other)");
    check(j_thread_set_tls(other, 0x0000800000000000ull) == J_E_RANGE, "a base past the user half was taken");
    must(j_thread_set_tls(other, (uint64_t)(uintptr_t)set_block[1]), "thread_set_tls (before it runs)");
    must(j_sc_bind(sc2, other), "sc_bind (set tls, other)");
    int first = set_wait(set_block[1][0]);
    must(j_thread_suspend(other), "thread_suspend (set tls)");
    uint64_t reads = set_reads;
    must(j_thread_set_tls(other, (uint64_t)(uintptr_t)set_block[2]), "thread_set_tls (suspended)");
    struct j_thread_regs r;
    must(j_thread_read_regs(other, &r), "thread_read_regs (set tls)");
    sleep_ns(5 * J_MS);
    int stayed = set_reads == reads && set_seen == set_block[1][0]; /* still suspended */
    must(j_thread_resume(other), "thread_resume (set tls)");
    int second = set_wait(set_block[2][0]);
    if (!first || !stayed || !second || r.tls != (uint64_t)(uintptr_t)set_block[2]) {
        j_puts("sched: set tls: another's: first ");
        j_putu((uint64_t)first);
        j_puts(", stayed ");
        j_putu((uint64_t)stayed);
        j_puts(", second ");
        j_putu((uint64_t)second);
        j_puts(", seen ");
        j_putu(set_seen);
        j_puts("\n");
    }
    check(first, "a base set before a thread first ran wasn't its base");
    check(stayed, "a suspended thread ran when its base was set");
    check(r.tls == (uint64_t)(uintptr_t)set_block[2], "the record didn't show the base set");
    check(second, "a base set while suspended wasn't seen after resume");
    must(j_thread_kill(other), "thread_kill (set tls, other)");
    j_puts("sched: set tls ok\n");
}

/* 7c. A suspend that doesn't abort (0010's amendment of 2026-12-03; Phase
 * 7 step 3, part 2). A thread waits on a notification, again and again.
 * Suspended in its Wait, it stays in it, marked stopped (the record's
 * state word says so); signalled, its wait ends but it doesn't run: it is
 * suspended, and the record, read now, holds the Wait's result (RAX J_OK,
 * RDX the bits), not the call's number; resumed, it runs with them.
 * Resumed while still waiting, the mark goes and it waits on, running
 * when the signal comes. Aborted while stopped: suspended, E_ABORTED in
 * the record. A register write to a stopped thread whose wait ended
 * replaces the outputs (RDX): it runs with what was written. */
static volatile uint64_t stop_rounds, stop_err, stop_bits;
static uint64_t stop_note;
static uint8_t stop_stack[4096] __attribute__((aligned(16)));

static void stop_thread(void)
{
    for (;;) {
        uint64_t b = 0;
        uint64_t e = j_wait(stop_note, J_FOREVER, &b);
        stop_err = e;
        stop_bits = b;
        stop_rounds = stop_rounds + 1u;
    }
}

/* The thread's state word, read through its capability (and the record). */
static uint64_t stop_state(uint64_t th, struct j_thread_regs *r)
{
    must(j_thread_read_regs(th, r), "thread_read_regs (stop)");
    return r->r[J_RSTATE];
}

/* Up to 200 ms for its state word to be `want`. */
static int stop_until(uint64_t th, uint64_t want)
{
    struct j_thread_regs r;
    for (unsigned i = 0; i < 200u; i++) {
        if (stop_state(th, &r) == want) {
            return 1;
        }
        sleep_ns(J_MS);
    }
    return 0;
}

/* Up to 200 ms for round n to have run. */
static int stop_ran(uint64_t n)
{
    for (unsigned i = 0; i < 200u && stop_rounds < n; i++) {
        sleep_ns(J_MS);
    }
    return stop_rounds >= n;
}

static void test_stop(void)
{
    stop_note = slot_new();
    must(j_obj_create(J_NOTIFICATION, stop_note), "obj_create (stop)");
    uint64_t send = slot_new();
    must(j_cap_mint(stop_note, send, J_R_SEND, 0x5), "cap_mint (stop)");
    uint64_t send2 = slot_new();
    must(j_cap_mint(stop_note, send2, J_R_SEND, 0x2), "cap_mint (stop, 2)");
    uint64_t sc = slot_new();
    must(j_sc_create(sc, 100, 10 * J_MS, 10 * J_MS), "sc_create (stop)");
    uint64_t th = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, th, (uint64_t)(uintptr_t)stop_thread,
                        (uint64_t)(uintptr_t)(stop_stack + sizeof stop_stack - 8u)),
         "thread_spawn (stop)");
    must(j_sc_bind(sc, th), "sc_bind (stop)");
    struct j_thread_regs r;
    /* 1. Stopped in its Wait, then signalled: suspended with the result. */
    int waiting = stop_until(th, J_RS_BLOCKED_WAIT);
    must(j_thread_suspend(th), "thread_suspend (stop)");
    int marked = stop_state(th, &r) == (J_RS_BLOCKED_WAIT | J_RS_STOPPED);
    must(j_signal(send), "signal (stop)");
    sleep_ns(5 * J_MS);
    uint64_t w = stop_state(th, &r);
    int held = stop_rounds == 0 && w == J_RS_SUSPENDED && r.r[J_RAX] == J_OK && r.r[J_RDX] == 0x5;
    must(j_thread_resume(th), "thread_resume (stop)");
    int ran = stop_ran(1) && stop_err == J_OK && stop_bits == 0x5;
    /* 2. Resumed while still waiting: unmarked, it runs when signalled. */
    int again = stop_until(th, J_RS_BLOCKED_WAIT);
    must(j_thread_suspend(th), "thread_suspend (stop, 2)");
    must(j_thread_resume(th), "thread_resume (stop, 2)");
    int unmarked = stop_state(th, &r) == J_RS_BLOCKED_WAIT;
    must(j_signal(send2), "signal (stop, 2)");
    int ran2 = stop_ran(2) && stop_err == J_OK && stop_bits == 0x2;
    /* 3. Aborted while stopped: suspended, E_ABORTED. */
    int again3 = stop_until(th, J_RS_BLOCKED_WAIT);
    must(j_thread_suspend(th), "thread_suspend (stop, 3)");
    must(j_thread_abort(th), "thread_abort (stop)");
    w = stop_state(th, &r);
    int aborted = stop_rounds == 2 && w == J_RS_SUSPENDED && r.r[J_RAX] == J_E_ABORTED;
    must(j_thread_resume(th), "thread_resume (stop, 3)");
    int ran3 = stop_ran(3) && stop_err == J_E_ABORTED;
    /* 4. Its wait ended while stopped, the record rewritten: what was
     * written is what it runs with (the bits it sees, RDX). */
    int again4 = stop_until(th, J_RS_BLOCKED_WAIT);
    must(j_thread_suspend(th), "thread_suspend (stop, 4)");
    must(j_signal(send), "signal (stop, 4)");
    sleep_ns(2 * J_MS);
    w = stop_state(th, &r);
    r.r[J_RDX] = 0x40;
    r.r[J_RSTATE] = 0xdead; /* ignored */
    must(j_thread_write_regs(th, &r), "thread_write_regs (stop)");
    must(j_thread_resume(th), "thread_resume (stop, 4)");
    int rewritten = w == J_RS_SUSPENDED && stop_ran(4) && stop_err == J_OK && stop_bits == 0x40;
    if (!(waiting && marked && held && ran && again && unmarked && ran2 && again3 && aborted && ran3 &&
          again4 && rewritten)) {
        j_puts("sched: stop: ");
        const int got[] = {waiting, marked, held, ran, again, unmarked, ran2, again3, aborted, ran3, again4,
                           rewritten};
        for (unsigned i = 0; i < sizeof got / sizeof got[0]; i++) {
            j_putu((uint64_t)got[i]);
        }
        j_puts(" rounds ");
        j_putu(stop_rounds);
        j_puts(" err ");
        j_putu(stop_err);
        j_puts(" bits ");
        j_putu(stop_bits);
        j_puts("\n");
    }
    check(waiting && again && again3 && again4, "the waiter never waited (its state word)");
    check(marked, "a thread suspended in a Wait isn't shown blocked and stopped");
    check(held, "a stopped thread ran when its wait ended, or its record lacks the result");
    check(ran, "a stopped thread resumed didn't run with its Wait's result");
    check(unmarked && ran2, "a thread resumed in its wait didn't run when signalled");
    check(aborted && ran3, "an abort of a stopped thread didn't leave it suspended, E_ABORTED");
    check(rewritten, "a register write to a stopped thread was overwritten by its call's outputs");
    must(j_thread_kill(th), "thread_kill (stop)");
    j_puts("sched: stop ok\n");
}

/* 8. Each thread's FPU and SSE state is its own (the owner's choice,
 * 2026-11-07: eager FXSAVE, SSE only): two equals on one CPU, taking turns
 * hundreds of times, each find their own xmm0, xmm15 and MXCSR after every
 * spin, and each started from the initial state. */
static void test_fpu(void)
{
    struct worker a = worker_new(WORK_FPU, 0x0123456789abcdefull);
    struct worker b = worker_new(WORK_FPU, 0xfedcba9876543212ull);
    /* Above what test_donation leaves running (60 and 50). */
    worker_run(&a, 70, 10 * J_MS, 10 * J_MS);
    worker_run(&b, 70, 10 * J_MS, 10 * J_MS);
    sleep_ns(SLEEP_NS);
    worker_stop(&a);
    worker_stop(&b);
    if (a.w->aux != 0 || b.w->aux != 0 || a.w->count == 0 || b.w->count == 0) {
        j_puts("sched: fpu: counts ");
        j_putu(a.w->count);
        j_puts(" and ");
        j_putu(b.w->count);
        j_puts(", aux ");
        j_putu(a.w->aux);
        j_puts(" and ");
        j_putu(b.w->aux);
        j_puts("\n");
    }
    check(a.w->aux != 2 && b.w->aux != 2, "a new thread's FPU state wasn't the initial one");
    check(a.w->aux == 0 && b.w->aux == 0, "a thread's FPU or SSE registers changed under it");
    check(a.w->count > 0 && b.w->count > 0, "the FPU workers didn't both run");
    j_puts("sched: fpu ok\n");
}

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free, uint64_t ncpus)
{
    ld_init(pool_first, pool_n, mod_first, first_free);
    if (nmods < 1) {
        die("needs one module: worker");
    }
    test_init();
    occupy_other_cpus(ncpus); /* written for one CPU: lib/testroot.h */
    test_priority();
    test_budget();
    test_kernel_time();
    test_equals();
    test_sooner(); /* (before donation, which leaves its workers running) */
    test_donation();
    test_clock(ncpus);
    test_own_tls();
    test_set_tls();
    test_stop();
    test_fpu();
    j_puts("sched: all ok\n");
    j_exit(0);
}
