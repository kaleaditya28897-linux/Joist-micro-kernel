/* SPDX-License-Identifier: GPL-3.0-only */
/* stacks.c - "glibctest stacks" (Phase 7 step 5, part 2; docs/phase7-plan.md,
 * the design of freeing threads' stacks, item 9): an ended thread's stack is
 * used again or unmapped (glibc's sysdeps/joist/joist-stack.c), in a program
 * that has a process port (the `signals` runs' arrangement without the
 * second process) and mm's default number of regions for a task (256). Every
 * check reports "stacks: <what> ok" (or FAILED) through the kernel's debug
 * write, the last "stacks: all ok"; then main returns.
 *
 *  1. A first round of every shape below, small, after which the program's
 *     regions are counted (vm_region's walk: libc's table); then 2 000
 *     threads made and joined, 2 000 detached (half by their attributes,
 *     half by pthread_detach), and four threads each making and joining
 *     250 of three stack sizes at once: none refused, and the regions at
 *     the end no more than after the first round and the limit (16 idle
 *     stacks, two regions each).
 *  2. 60 threads alive at once, then ended: at the next creation at most 16
 *     of their stacks are still mapped. 8 threads on stacks of 8 MiB: at
 *     most 4 (40 MiB).
 *  3. A stack used again with a larger guard, a smaller one and none: a
 *     touch of the guard is SIGSEGV, the page above it is usable.
 *  4. A thread's start: its stack pointer aligned as the ABI has it, on a
 *     stack of htl's, a small one (16 KiB, and one page) and one the
 *     program supplied, whose neighbours and last bytes stay as they were.
 *  5. A stack the program supplied, written over as soon as the join has
 *     returned, many times: pthread_join, pthread_tryjoin_np,
 *     pthread_timedjoin_np, pthread_clockjoin_np. Detached threads on
 *     supplied stacks, by their attributes and by pthread_detach.
 *  6. Signals sent by pthread_kill to threads as they end: none is taken
 *     by another thread, no signal state is left behind (a second state
 *     made for a thread that had deleted its own let the signal thread
 *     begin a handler on a thread off its stack).
 *  7. pthread_create failing: a stack no address has room for; mm out of
 *     regions at the stack's map (with idle stacks: they are unmapped and
 *     it succeeds; with none: EAGAIN) and at the guard's (EAGAIN, the
 *     stack unmapped again); the task out of kernel objects, one object
 *     more at each try, so that the thread's creation, its notification
 *     and its scheduling context fail in turn. No region left behind.
 *
 * "glibctest stacksown" and "stackskill": test 5 or test 6 alone.
 * "glibctest stackloop": threads made and joined one after another until
 * one is refused, 2 000 at most: the number, for a build that never frees a
 * stack. "glibctest stacksmain": 68 threads alive at once (htl's table of
 * threads grown), then the first thread ends by pthread_exit and
 * another joins it. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <mach.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

int stacks_mode(const char *mode);
void gt_say(const char *s);

#define PG 4096u
#define KB 1024u
#define MB (1024u * 1024u)
/* sysdeps/joist/joist-stack.c's limits. */
#define KEPT 16
#define KEPT_BYTES (40u * MB)

static int failed;

static void check(int ok, const char *what)
{
    char line[300];
    (void)snprintf(line, sizeof line, "stacks: %s %s\n", what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

/* A line for the record: no check. */
static void note(const char *what, long a, long b)
{
    char line[300];
    (void)snprintf(line, sizeof line, "stacks: (%s: %ld, %ld)\n", what, a, b);
    gt_say(line);
}

static void ms(unsigned n)
{
    struct timespec t = {.tv_sec = n / 1000u, .tv_nsec = (long)(n % 1000u) * 1000000L};
    (void)nanosleep(&t, NULL);
}

/* ---- the program's regions (libc's table, by vm_region) ---- */

struct walk {
    int regions;    /* every reservation */
    int of_size;    /* those of exactly `size` bytes, readable and writable */
    vm_size_t size; /* (asked) */
};

static void walk(struct walk *w)
{
    vm_address_t a = 0;
    vm_size_t size = 0;
    w->regions = 0;
    w->of_size = 0;
    for (int i = 0; i < 4096; i++, a += size) {
        vm_prot_t prot, maxp;
        vm_inherit_t inh;
        boolean_t shared;
        mach_port_t obj = MACH_PORT_NULL;
        vm_offset_t off;
        if (vm_region(mach_task_self(), &a, &size, &prot, &maxp, &inh, &shared, &obj, &off) != KERN_SUCCESS) {
            return;
        }
        w->regions++;
        w->of_size += size == w->size && prot == (VM_PROT_READ | VM_PROT_WRITE);
    }
}

/* Every reservation said (when a check of the regions fails). */
static void dump_regions(void)
{
    vm_address_t a = 0;
    vm_size_t size = 0;
    for (int i = 0; i < 4096; i++, a += size) {
        vm_prot_t prot, maxp;
        vm_inherit_t inh;
        boolean_t shared;
        mach_port_t obj = MACH_PORT_NULL;
        vm_offset_t off;
        if (vm_region(mach_task_self(), &a, &size, &prot, &maxp, &inh, &shared, &obj, &off) != KERN_SUCCESS) {
            return;
        }
        char line[120];
        (void)snprintf(line, sizeof line, "stacks:   region %d: 0x%lx, %lu KiB, protection %d\n", i, (unsigned long)a,
                       (unsigned long)(size / 1024u), (int)prot);
        gt_say(line);
    }
}

static int regions(void)
{
    struct walk w = {.size = 0};
    walk(&w);
    return w.regions;
}

/* Reservations of exactly `size` bytes, readable and writable: the stacks
 * of threads made with a stack of that size and a guard (the guard is a
 * reservation of its own, below). */
static int stacks_of(vm_size_t size)
{
    struct walk w = {.size = size};
    walk(&w);
    return w.of_size;
}

/* ---- threads ---- */

static void *nothing(void *arg)
{
    return arg;
}

static sem_t gone; /* a detached thread's last word */

static void *posts(void *arg)
{
    (void)sem_post(&gone);
    return arg;
}

/* n threads made and joined, one after another, with attributes `a` (NULL:
 * the default): how many pthread_create refused; *first the first refused
 * (from 1), 0 if none. */
static int joined_round(int n, const pthread_attr_t *a, int *first)
{
    int refused = 0;
    *first = 0;
    for (int i = 0; i < n; i++) {
        pthread_t th;
        void *ret = NULL;
        int e = pthread_create(&th, a, nothing, (void *)(intptr_t)(i + 1));
        if (e != 0) {
            if (refused++ == 0) {
                *first = i + 1;
            }
            continue;
        }
        if (pthread_join(th, &ret) != 0 || ret != (void *)(intptr_t)(i + 1)) {
            failed = 1;
            gt_say("stacks: a join FAILED\n");
        }
    }
    return refused;
}

/* n detached threads, at most 8 not yet at their last word at once: the
 * even ones detached by their attributes, the odd by pthread_detach. How
 * many were refused. */
static int detached_round(int n)
{
    pthread_attr_t det;
    (void)pthread_attr_init(&det);
    (void)pthread_attr_setdetachstate(&det, PTHREAD_CREATE_DETACHED);
    int refused = 0, out = 0;
    for (int i = 0; i < n; i++) {
        pthread_t th;
        int e = pthread_create(&th, i % 2 == 0 ? &det : NULL, posts, NULL);
        if (e != 0) {
            refused++;
            continue;
        }
        if (i % 2 != 0 && pthread_detach(th) != 0) {
            failed = 1;
            gt_say("stacks: a pthread_detach FAILED\n");
        }
        if (++out >= 8) {
            (void)sem_wait(&gone);
            out--;
        }
    }
    while (out-- > 0) {
        (void)sem_wait(&gone);
    }
    (void)pthread_attr_destroy(&det);
    return refused;
}

/* A thread that makes and joins `n` threads, of three stack sizes in turn
 * (several of these run at once). */
struct maker {
    int n;
    int refused;
    int bad;
};

static void *maker(void *arg)
{
    struct maker *m = arg;
    static const size_t sizes[3] = {0, 64u * KB, 256u * KB};
    for (int i = 0; i < m->n; i++) {
        pthread_attr_t a;
        (void)pthread_attr_init(&a);
        if (sizes[i % 3] != 0) {
            (void)pthread_attr_setstacksize(&a, sizes[i % 3]);
        }
        pthread_t th;
        void *ret = NULL;
        int e = pthread_create(&th, &a, nothing, m);
        (void)pthread_attr_destroy(&a);
        if (e != 0) {
            m->refused++;
            continue;
        }
        m->bad |= pthread_join(th, &ret) != 0 || ret != m;
    }
    return NULL;
}

#define MAKERS 4
static int makers_round(int each)
{
    struct maker m[MAKERS];
    pthread_t th[MAKERS];
    int refused = 0;
    for (int i = 0; i < MAKERS; i++) {
        m[i] = (struct maker){.n = each};
        if (pthread_create(&th[i], NULL, maker, &m[i]) != 0) {
            refused++;
            th[i] = 0;
        }
    }
    for (int i = 0; i < MAKERS; i++) {
        if (th[i] != 0) {
            (void)pthread_join(th[i], NULL);
            refused += m[i].refused;
            failed |= m[i].bad;
        }
    }
    return refused;
}

/* Threads that wait until they are told to end. */
static pthread_mutex_t park_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t park_cond = PTHREAD_COND_INITIALIZER;
static int park_go, park_in;

static void *parked(void *arg)
{
    pthread_mutex_lock(&park_lock);
    park_in++;
    while (!park_go) {
        pthread_cond_wait(&park_cond, &park_lock);
    }
    pthread_mutex_unlock(&park_lock);
    return arg;
}

static void park_reset(void)
{
    pthread_mutex_lock(&park_lock);
    park_go = 0;
    park_in = 0;
    pthread_mutex_unlock(&park_lock);
}

static void park_release(void)
{
    pthread_mutex_lock(&park_lock);
    park_go = 1;
    pthread_cond_broadcast(&park_cond);
    pthread_mutex_unlock(&park_lock);
}

/* `n` parked threads on stacks of `stack` bytes (a guard page below; a
 * size nothing else here uses), ended and joined; then, after a moment,
 * one thread more of the default size, made and joined (a creation looks
 * at the list of idle stacks): how many stacks of that size were mapped
 * while they lived (*alive) and are after (*after). 0, or how many
 * creations were refused. */
static int alive_at_once(int n, size_t stack, int *alive, int *after)
{
    pthread_t th[64];
    pthread_attr_t a;
    int refused = 0, made = 0;
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstacksize(&a, stack);
    park_reset();
    for (int i = 0; i < n && i < 64; i++) {
        if (pthread_create(&th[made], &a, parked, NULL) != 0) {
            refused++;
        } else {
            made++;
        }
    }
    (void)pthread_attr_destroy(&a);
    *alive = stacks_of(stack);
    park_release();
    for (int i = 0; i < made; i++) {
        (void)pthread_join(th[i], NULL);
    }
    /* (The last of them are off their stacks a moment after the join.) */
    ms(20);
    int first;
    refused += joined_round(1, NULL, &first);
    *after = stacks_of(stack);
    return refused;
}

static void test_many(void)
{
    int first;
    /* The first round: every shape below once, so that what a program
     * maps once for its threads (malloc's arenas for the threads that
     * make threads, htl's tables) is mapped. */
    int r0 = regions();
    int refused = joined_round(20, NULL, &first) + detached_round(20) + makers_round(6);
    ms(20);
    int r1 = regions();
    check(refused == 0, "a first round (20 joined, 20 detached, 4 threads making 6 each): none refused");
    note("regions at the start, after the first round", r0, r1);

    refused = joined_round(2000, NULL, &first);
    check(refused == 0, "2000 threads made and joined: none refused");
    note("refused, the first", refused, first);
    int r2 = regions();

    refused = detached_round(2000);
    check(refused == 0, "2000 detached threads (1000 by their attributes, 1000 by pthread_detach): none refused");
    note("refused", refused, 0);
    ms(20);
    int r3 = regions();

    refused = makers_round(250);
    check(refused == 0, "4 threads making and joining 250 threads each at once, of three stack sizes: none refused");
    note("refused", refused, 0);
    ms(20);
    refused = joined_round(1, NULL, &first);
    int r4 = regions();
    note("regions after the joined, after the detached", r2, r3);
    note("regions at the end, the most allowed", r4, r1 + 2 * KEPT);
    check(refused == 0 && r2 <= r1 + 2 * KEPT && r3 <= r1 + 2 * KEPT && r4 <= r1 + 2 * KEPT,
          "the program's regions after 5000 threads: no more than after the first round and 16 idle stacks");
    if (r2 > r1 + 2 * KEPT || r3 > r1 + 2 * KEPT || r4 > r1 + 2 * KEPT) {
        dump_regions();
    }
}

static void test_limit(void)
{
    int alive = 0, after = 0;
    /* 84 KiB: a size nothing else here uses. */
    int refused = alive_at_once(60, 84u * KB, &alive, &after);
    note("60 threads' stacks mapped while they lived, after", alive, after);
    check(refused == 0 && alive == 60 && after <= KEPT,
          "60 threads alive at once, then ended: at the next creation at most 16 of their stacks are mapped");
    /* 8 MiB and 64 KiB, likewise: 40 MiB has room for four. */
    const size_t big = 8u * MB + 64u * KB;
    refused = alive_at_once(8, big, &alive, &after);
    note("8 threads' stacks of 8 MiB mapped while they lived, after", alive, after);
    check(refused == 0 && alive == 8 && after <= (int)(KEPT_BYTES / (big + PG)),
          "8 threads on stacks of 8 MiB alive at once, then ended: at the next creation at most 4 of their stacks are mapped (40 MiB)");
}

/* ---- guards ---- */

static __thread sigjmp_buf fault_env;
static __thread volatile int fault_armed;
static volatile int stray_faults;

static void h_segv(int s, siginfo_t *si, void *uc)
{
    (void)s;
    (void)si;
    (void)uc;
    if (!fault_armed) {
        stray_faults++;
        gt_say("stacks: a fault nobody expected FAILED\n");
        _exit(3);
    }
    fault_armed = 0;
    siglongjmp(fault_env, 1);
}

/* 1 if a write of the byte at `a` faults, 0 if it is done. */
static int faults_at(uintptr_t a)
{
    volatile char *p = (volatile char *)a;
    fault_armed = 1;
    if (sigsetjmp(fault_env, 1) == 0) {
        *p = 1;
        fault_armed = 0;
        return 0;
    }
    return 1;
}

struct guard_try {
    uintptr_t base;  /* 0: find it (the first thread); else the mapping's, expected */
    size_t guard;    /* this thread's guard */
    size_t total;    /* the mapping's bytes */
    uintptr_t local; /* out: an address in its frame */
    int in_mapping;  /* out: its frame is in [base, base + total) */
    int guard_top;   /* out: the guard's last byte faults (1 if no guard) */
    int guard_low;   /* out: the guard's first byte faults (1 if no guard) */
    int above;       /* out: the first byte above the guard is usable */
};

static void *guard_thread(void *arg)
{
    struct guard_try *g = arg;
    volatile char here = 0;
    g->local = (uintptr_t)&here;
    if (g->base == 0) {
        /* The reservation its frame is in starts above the guard. */
        vm_address_t a = (vm_address_t)&here;
        vm_size_t size = 0;
        vm_prot_t prot, maxp;
        vm_inherit_t inh;
        boolean_t shared;
        mach_port_t obj = MACH_PORT_NULL;
        vm_offset_t off;
        if (vm_region(mach_task_self(), &a, &size, &prot, &maxp, &inh, &shared, &obj, &off) != KERN_SUCCESS) {
            return NULL;
        }
        g->base = a - g->guard;
    }
    g->in_mapping = g->local >= g->base && g->local < g->base + g->total;
    if (!g->in_mapping) {
        return NULL;
    }
    g->guard_top = g->guard == 0 || faults_at(g->base + g->guard - 1);
    g->guard_low = g->guard == 0 || faults_at(g->base);
    g->above = !faults_at(g->base + g->guard);
    return NULL;
}

/* One thread on a stack of `total` bytes in all, `guard` of them its
 * guard, made and joined; the stack (expected at *base, or found) given a
 * moment to be idle after. 0 if pthread_create failed. */
static int guard_run(struct guard_try *g, uintptr_t base, size_t total, size_t guard)
{
    pthread_attr_t a;
    pthread_t th;
    *g = (struct guard_try){.base = base, .guard = guard, .total = total};
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstacksize(&a, total - guard);
    (void)pthread_attr_setguardsize(&a, guard);
    int e = pthread_create(&th, &a, guard_thread, g);
    (void)pthread_attr_destroy(&a);
    if (e != 0) {
        return 0;
    }
    (void)pthread_join(th, NULL);
    ms(10);
    return 1;
}

static void test_guard(void)
{
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = h_segv;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGSEGV, &sa, &old);

    /* 100 KiB in all: a size nothing else here uses, so each thread below
     * finds the stack the one before left. */
    const size_t total = 100u * KB;
    struct guard_try g;
    int made = guard_run(&g, 0, total, PG);
    uintptr_t base = g.base;
    check(made && g.in_mapping && g.guard_top && g.guard_low && g.above,
          "a new stack with a guard of one page: a touch of the guard is SIGSEGV, the page above it usable");

    made = guard_run(&g, base, total, 3 * PG);
    check(made && g.in_mapping, "the next thread of that size is on the same stack");
    check(made && g.in_mapping && g.guard_top && g.guard_low && g.above,
          "used again with a larger guard (3 pages): the guard's first and last bytes are SIGSEGV, the page above usable");

    made = guard_run(&g, base, total, PG);
    check(made && g.in_mapping && g.guard_top && g.guard_low && g.above,
          "used again with a smaller guard (1 page): the guard is SIGSEGV, the page above it (the old guard's) usable");

    made = guard_run(&g, base, total, 0);
    check(made && g.in_mapping && g.above, "used again with no guard: its first page (the old guard) usable");

    made = guard_run(&g, base, total, 2 * PG);
    check(made && g.in_mapping && g.guard_top && g.guard_low && g.above,
          "used again with a guard of 2 pages after none: the guard is SIGSEGV, the page above usable");
    made = guard_run(&g, base, total, 2 * PG);
    check(made && g.in_mapping && g.guard_top && g.guard_low && g.above,
          "used again with the same guard: the guard is SIGSEGV, the page above usable");
    check(stray_faults == 0, "no fault but the guards'");
    (void)sigaction(SIGSEGV, &old, NULL);
}

/* ---- a thread's start; small stacks; a supplied stack ---- */

struct start_look {
    uintptr_t frame; /* its start routine's frame address */
    uintptr_t deep;  /* the lowest address it used */
    unsigned sum;
};

/* Uses `n` bytes of stack. */
static __attribute__((noinline)) unsigned use_stack(struct start_look *s, size_t n)
{
    volatile unsigned char buf[n];
    unsigned sum = 0;
    for (size_t i = 0; i < n; i++) {
        buf[i] = (unsigned char)i;
    }
    for (size_t i = 0; i < n; i++) {
        sum += buf[i];
    }
    s->deep = (uintptr_t)&buf[0];
    return sum;
}

static size_t start_use; /* bytes of stack the next start_thread uses */

static void *start_thread(void *arg)
{
    struct start_look *s = arg;
    /* At a function's entry the stack pointer is 8 below a multiple of 16
     * (the ABI); the frame address is the pointer after the push of the
     * caller's. */
    s->frame = (uintptr_t)__builtin_frame_address(0);
    s->sum = use_stack(s, start_use);
    return s;
}

static unsigned sum_of(size_t n)
{
    unsigned sum = 0;
    for (size_t i = 0; i < n; i++) {
        sum += (unsigned char)i;
    }
    return sum;
}

/* One thread on a stack of `size` bytes of htl's (0: the default), using
 * `use` bytes of it: made, joined, its frame aligned, its sum right. */
static int start_run(size_t size, size_t use)
{
    pthread_attr_t a;
    pthread_t th;
    struct start_look s = {0};
    void *ret = NULL;
    (void)pthread_attr_init(&a);
    if (size != 0) {
        (void)pthread_attr_setstacksize(&a, size);
    }
    start_use = use;
    int e = pthread_create(&th, &a, start_thread, &s);
    (void)pthread_attr_destroy(&a);
    return e == 0 && pthread_join(th, &ret) == 0 && ret == &s && s.frame % 16 == 0 && s.sum == sum_of(use);
}

#define OWN_STACK (64u * KB)
#define OWN_EDGE 64u
/* The program's own stack, with bytes each side that nothing may touch. */
static unsigned char own_area[OWN_EDGE + OWN_STACK + OWN_EDGE] __attribute__((aligned(4096)));
#define own_stack (own_area + OWN_EDGE)

static int edges_whole(void)
{
    for (unsigned i = 0; i < OWN_EDGE; i++) {
        if (own_area[i] != 0x5a || own_area[OWN_EDGE + OWN_STACK + i] != 0xa5) {
            return 0;
        }
    }
    return 1;
}

static void test_start(void)
{
    check(start_run(0, 64u * KB), "a thread's start routine on a stack of htl's: its frame aligned as the ABI has it");
    long min = sysconf(_SC_THREAD_STACK_MIN);
    note("sysconf's _SC_THREAD_STACK_MIN", min, 0);
    check(start_run(16u * KB, 8u * KB) && start_run(16u * KB, 8u * KB),
          "a stack of 16 KiB, twice (the second on the first's): the thread runs, 8 KiB of it used");
    check(start_run(PG, 1u * KB) && start_run(PG, 1u * KB), "a stack of one page, twice: the thread runs, 1 KiB of it used");

    memset(own_area, 0x5a, OWN_EDGE);
    memset(own_stack, 0x77, OWN_STACK);
    memset(own_stack + OWN_STACK, 0xa5, OWN_EDGE);
    pthread_attr_t a;
    pthread_t th;
    struct start_look s = {0};
    void *ret = NULL;
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstack(&a, own_stack, OWN_STACK);
    start_use = 16u * KB;
    int e = pthread_create(&th, &a, start_thread, &s);
    (void)pthread_attr_destroy(&a);
    int ok = e == 0 && pthread_join(th, &ret) == 0 && ret == &s;
    check(ok && s.frame % 16 == 0 && s.sum == sum_of(16u * KB), "a thread on a stack the program supplied: its frame aligned");
    check(ok && s.frame >= (uintptr_t)own_stack && s.frame < (uintptr_t)own_stack + OWN_STACK && s.deep >= (uintptr_t)own_stack,
          "and inside the stack supplied");
    int top8 = 1;
    for (unsigned i = 1; i <= 8; i++) {
        top8 &= own_stack[OWN_STACK - i] == 0x77;
    }
    check(ok && edges_whole() && top8, "the bytes each side of it, and its last 8 bytes, are as the program left them");
}

/* ---- a supplied stack written over after the join ---- */

static volatile int own_ran;
static int own_token;

static void *own_thread(void *arg)
{
    own_ran++;
    return arg;
}

/* `n` threads one after another on the program's stack, each joined by
 * `how` (0 pthread_join, 1 pthread_tryjoin_np until it is not EBUSY, 2
 * pthread_timedjoin_np, 3 pthread_clockjoin_np), and the whole stack
 * written over the moment the join returns. A thread still on it then
 * returns to wherever the bytes say. */
static int own_round(int n, int how)
{
    int bad = 0;
    pthread_attr_t a;
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstack(&a, own_stack, OWN_STACK);
    for (int i = 0; i < n; i++) {
        pthread_t th;
        void *ret = NULL;
        int e = pthread_create(&th, &a, own_thread, &own_token);
        if (e != 0) {
            bad++;
            continue;
        }
        struct timespec until;
        switch (how) {
        case 0:
            e = pthread_join(th, &ret);
            break;
        case 1:
            while ((e = pthread_tryjoin_np(th, &ret)) == EBUSY) {
                (void)sched_yield();
            }
            break;
        case 2:
            (void)clock_gettime(CLOCK_REALTIME, &until);
            until.tv_sec += 60;
            e = pthread_timedjoin_np(th, &ret, &until);
            break;
        default:
            (void)clock_gettime(CLOCK_MONOTONIC, &until);
            until.tv_sec += 60;
            e = pthread_clockjoin_np(th, &ret, CLOCK_MONOTONIC, &until);
            break;
        }
        /* The stack is the program's again. */
        memset(own_stack, 0x11 + (i & 0x3f), OWN_STACK);
        bad += e != 0 || ret != &own_token;
    }
    (void)pthread_attr_destroy(&a);
    return bad;
}

/* The same without harm to a thread still there: the top of the stack
 * copied the moment pthread_join returns and compared for a while after.
 * A byte that changes was written by the joined thread. How many rounds
 * of `n` saw one. */
#define WATCH_TOP (8u * KB)

static int own_watch(int n, int *made)
{
    static unsigned char copy[WATCH_TOP];
    const unsigned char *top = own_stack + OWN_STACK - WATCH_TOP;
    int changed = 0;
    pthread_attr_t a;
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstack(&a, own_stack, OWN_STACK);
    *made = 0;
    for (int i = 0; i < n; i++) {
        pthread_t th;
        if (pthread_create(&th, &a, own_thread, &own_token) != 0) {
            continue;
        }
        if (pthread_join(th, NULL) != 0) {
            continue;
        }
        memcpy(copy, top, WATCH_TOP);
        ++*made;
        int diff = 0;
        for (int k = 0; k < 40 && !diff; k++) {
            diff = memcmp(copy, top, WATCH_TOP) != 0;
            (void)sched_yield();
        }
        changed += diff;
        /* (Time for a thread still there to go, before the next is put
         * on the stack.) */
        ms(1);
    }
    (void)pthread_attr_destroy(&a);
    return changed;
}

/* Detached threads, each on a part of its own of one area (the program
 * can't know when such a stack is free again): by attributes, and by
 * pthread_detach. */
#define DET_N 200
#define DET_STACK (32u * KB)

static int own_detached(void)
{
    unsigned char *area = mmap(NULL, (size_t)DET_N * DET_STACK, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (area == MAP_FAILED) {
        return -1;
    }
    int bad = 0, out = 0;
    for (int i = 0; i < DET_N; i++) {
        pthread_attr_t a;
        pthread_t th;
        (void)pthread_attr_init(&a);
        (void)pthread_attr_setstack(&a, area + (size_t)i * DET_STACK, DET_STACK);
        if (i % 2 == 0) {
            (void)pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        }
        int e = pthread_create(&th, &a, posts, NULL);
        (void)pthread_attr_destroy(&a);
        if (e != 0) {
            bad++;
            continue;
        }
        if (i % 2 != 0) {
            bad += pthread_detach(th) != 0;
        }
        if (++out >= 8) {
            (void)sem_wait(&gone);
            out--;
        }
    }
    while (out-- > 0) {
        (void)sem_wait(&gone);
    }
    /* Every one of them off its stack before the area goes. */
    ms(200);
    (void)munmap(area, (size_t)DET_N * DET_STACK);
    return bad;
}

#define OWN_ROUNDS 3000

static void test_own(void)
{
    /* (The edges again: this test also runs alone.) */
    memset(own_area, 0x5a, OWN_EDGE);
    memset(own_stack + OWN_STACK, 0xa5, OWN_EDGE);
    int made = 0;
    int changed = own_watch(300, &made);
    note("threads on a supplied stack joined; of them, the stack written after pthread_join had returned", made, changed);
    check(made == 300 && changed == 0, "300 threads on a stack the program supplied: none writes to it after pthread_join has returned");
    own_ran = 0;
    int bad = own_round(OWN_ROUNDS, 0);
    check(bad == 0 && own_ran == OWN_ROUNDS,
          "3000 threads on a stack the program supplied, the stack written over as soon as pthread_join returns: every one ran and was joined");
    bad = own_round(500, 1);
    check(bad == 0, "500 more, joined by pthread_tryjoin_np");
    bad = own_round(500, 2);
    check(bad == 0, "500 more, joined by pthread_timedjoin_np");
    bad = own_round(500, 3);
    check(bad == 0, "500 more, joined by pthread_clockjoin_np");
    check(own_ran == OWN_ROUNDS + 1500 && edges_whole(), "4500 ran in all; the bytes each side of the stack are whole");
    bad = own_detached();
    check(bad == 0, "200 detached threads on supplied stacks (100 by their attributes, 100 by pthread_detach): every one made, every one ran");
    /* htl's structures of all those threads are used again. */
    int first;
    check(joined_round(50, NULL, &first) == 0, "50 threads made and joined after them");
}

/* ---- a signal for a thread that is ending ---- */

/* glibc's list of signal states (hurd/signal.h), and how often
 * _hurd_thread_sigstate was asked for the state of a thread that had
 * deleted its own (sysdeps/joist/hurdsig.c). */
extern int __joist_sig_ended_asked __attribute__((weak));

static int ended_asked(void)
{
    return &__joist_sig_ended_asked != NULL ? __joist_sig_ended_asked : -1;
}

static int sigstates(void)
{
    int n = 0;
    for (struct hurd_sigstate *ss = _hurd_sigstates; ss != NULL && n < 100000; ss = ss->next) {
        n++;
    }
    return n;
}

static __thread int kill_expect; /* the signal this thread may get */
static volatile int kill_handled, kill_stray;
static volatile int kill_go, kill_ready;

static void h_kill(int s)
{
    if (s == kill_expect) {
        kill_handled++;
    } else {
        kill_stray++;
    }
}

static void *kill_victim(void *arg)
{
    kill_expect = (int)(intptr_t)arg;
    kill_ready = 1;
    while (!kill_go) {
        (void)sched_yield();
    }
    return NULL;
}

/* Its own kernel name, for test_kill_ending's last check. */
static void *kill_name(void *arg)
{
    *(thread_t *)arg = mach_thread_self();
    return NULL;
}

/* A thread told to end, and signals sent to it by pthread_kill while it
 * does: some arrive after it has deleted its signal state and before it
 * is gone. Odd rounds use SIGUSR1, even ones SIGUSR2, and each thread
 * knows which is its own: a signal left for a thread that has ended and
 * taken by the next thread to have its name is the wrong one there. */
static void test_kill_ending(void)
{
    struct sigaction sa, old1, old2;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = h_kill;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGUSR1, &sa, &old1);
    (void)sigaction(SIGUSR2, &sa, &old2);
    ms(30);
    int states0 = sigstates(), asked0 = ended_asked();
    int bad = 0;
    for (int i = 0; i < 1500; i++) {
        pthread_t th;
        int sig = i % 2 != 0 ? SIGUSR1 : SIGUSR2;
        kill_go = 0;
        kill_ready = 0;
        if (pthread_create(&th, NULL, kill_victim, (void *)(intptr_t)sig) != 0) {
            bad++;
            continue;
        }
        while (!kill_ready) {
            (void)sched_yield();
        }
        kill_go = 1;
        for (int k = 0; k < 24; k++) {
            int e = pthread_kill(th, sig);
            bad += e != 0;
        }
        bad += pthread_join(th, NULL) != 0;
    }
    ms(50);
    int states1 = sigstates();
    note("signals handled by the threads they were sent to, by another", kill_handled, kill_stray);
    note("pthread_kill of a thread that had deleted its signal state (times); signal states before", ended_asked() - asked0,
         states0);
    check(bad == 0 && kill_stray == 0,
          "1500 threads, each sent 24 signals by pthread_kill as it ends: no signal is taken by a thread it was not sent to");
    check(states1 <= states0, "and no signal state is left for a thread that has ended");
    note("signal states after", states1, 0);
    /* The same by one call, not by chance: the state of a name whose
     * thread has ended altogether (pthread_kill reads the name with no
     * lock, and can come to ask for it then). A state made for it would
     * wait, with what was sent, for the next thread given the name. */
    thread_t name = MACH_PORT_NULL;
    pthread_t th;
    int made = pthread_create(&th, NULL, kill_name, &name) == 0 && pthread_join(th, NULL) == 0;
    ms(30);
    int states2 = sigstates();
    struct hurd_sigstate *ss = made && name != MACH_PORT_NULL ? _hurd_thread_sigstate(name) : NULL;
    check(ss != NULL && sigstates() == states2 && states2 <= states0,
          "a signal state asked for by the name of a thread that has ended: none is made");
    (void)sigaction(SIGUSR1, &old1, NULL);
    (void)sigaction(SIGUSR2, &old2, NULL);
}

/* ---- pthread_create failing ---- */

#define FILL_MAX 400
static vm_address_t fill[FILL_MAX];
static int fill_n;

/* One page a region, until mm (or libc's table) has room for no more:
 * how many were added. */
static int fill_regions(void)
{
    int added = 0;
    while (fill_n < FILL_MAX) {
        vm_address_t a = 0;
        if (vm_allocate(mach_task_self(), &a, PG, TRUE) != KERN_SUCCESS) {
            break;
        }
        /* (mm's region is made at the map; nothing to touch.) */
        fill[fill_n++] = a;
        added++;
    }
    return added;
}

static void fill_free(int n)
{
    while (n-- > 0 && fill_n > 0) {
        (void)vm_deallocate(mach_task_self(), fill[--fill_n], PG);
    }
}

/* pthread_create of a thread on a stack of `stack` bytes (and a guard
 * page), parked if `park`: its result; the thread in *th. */
static int create_sized(pthread_t *th, size_t stack, int park)
{
    pthread_attr_t a;
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstacksize(&a, stack);
    int e = pthread_create(th, &a, park ? parked : nothing, NULL);
    (void)pthread_attr_destroy(&a);
    return e;
}

static void test_fail_regions(void)
{
    pthread_t th, th2;
    pthread_attr_t a;
    int first;

    /* A stack no address has room for. */
    int before = regions();
    (void)pthread_attr_init(&a);
    (void)pthread_attr_setstacksize(&a, (size_t)1 << 46);
    int e = pthread_create(&th, &a, nothing, NULL);
    (void)pthread_attr_destroy(&a);
    /* (No more: the idle stacks were unmapped to make room, in vain.) */
    note("pthread_create with a stack of 64 TiB; regions before", e, before);
    check(e == EAGAIN && regions() <= before, "pthread_create with a stack of 64 TiB: EAGAIN, no region more");

    /* Idle stacks to have: a few threads made and ended. */
    (void)joined_round(8, NULL, &first);
    ms(20);
    /* mm full. With idle stacks there, a thread of a size none of them has
     * (108 KiB) is made all the same: they are unmapped, and the map tried
     * again. It stays, parked: its stack is not idle below. */
    park_reset();
    int filled = fill_regions();
    note("regions of one page until mm had room for no more", filled, fill_n);
    vm_address_t probe = 0;
    int full = vm_allocate(mach_task_self(), &probe, PG, TRUE) != KERN_SUCCESS;
    e = create_sized(&th, 108u * KB, 1);
    check(full && fill_n < FILL_MAX && e == 0,
          "mm out of regions, idle stacks there: a thread of another size is made (the idle ones unmapped, the map tried again)");

    /* Full again, and no idle stack now: EAGAIN at the stack's map. */
    filled = fill_regions();
    note("regions of one page more until mm was full again", filled, fill_n);
    before = regions();
    int e1 = create_sized(&th2, 112u * KB, 0);
    int e1b = create_sized(&th2, 112u * KB, 0);
    check(e1 == EAGAIN && e1b == EAGAIN && regions() == before && stacks_of(112u * KB) == 0,
          "mm out of regions, no idle stack: EAGAIN (twice), the regions as before");

    /* One region free: the stack is mapped, its guard can't be made (a
     * region more). EAGAIN, and the stack unmapped again: the one region
     * is free as before, and only one. */
    fill_free(1);
    before = regions();
    int e2 = create_sized(&th2, 112u * KB, 0);
    int left = stacks_of(112u * KB);
    int again = fill_regions();
    note("with one region free: pthread_create, regions of one page that fit after", e2, again);
    check(e2 == EAGAIN && left == 0 && again == 1,
          "one region free: EAGAIN at the guard, and the stack is unmapped again (the one region free after, as before)");

    /* Two regions free: made. */
    fill_free(2);
    int e3 = create_sized(&th2, 112u * KB, 0);
    check(e3 == 0 && pthread_join(th2, NULL) == 0, "two regions free: the thread is made");

    /* That thread's stack is idle now (two regions), and mm full but for
     * one region: a thread of another size has its stack mapped in it,
     * and its guard only once the idle stack is unmapped. */
    ms(20);
    (void)fill_regions();
    fill_free(1);
    int idle_there = stacks_of(112u * KB);
    int e4 = create_sized(&th2, 116u * KB, 0);
    note("one region free and idle stacks: idle stacks of 112 KiB before, pthread_create", idle_there, e4);
    check(idle_there == 1 && e4 == 0 && pthread_join(th2, NULL) == 0 && stacks_of(112u * KB) == 0,
          "one region free, an idle stack there: the thread is made (the idle one unmapped for the guard's region)");
    park_release();
    if (e == 0) {
        (void)pthread_join(th, NULL);
    }
    fill_free(FILL_MAX);
    ms(20);
}

/* A kernel object of the task's own (a notification nobody uses), in a
 * name of libc's table, and given back: the kernel's calls 20 and 23
 * (glibc's sysdeps/joist/joist-sys.h), the names from glibc's table
 * (GLIBC_PRIVATE). Ports are no use for this: a port is a badge, not an
 * object. */
extern void *__joist_ports_lock(void);
extern void __joist_ports_unlock(void);
extern int __jn_pinned(void *table, uint32_t *name);
extern void __jn_unpin(void *table, uint32_t name);

static uint64_t kcall(uint64_t nr, uint64_t a0, uint64_t a1)
{
    register uint64_t r10 __asm__("r10") = 0;
    register uint64_t r8 __asm__("r8") = 0;
    register uint64_t r9 __asm__("r9") = 0;
    uint64_t rax = nr, rdx = 0;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+D"(a0), "+S"(a1), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9)
                     :
                     : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
    return rax;
}

static uint32_t object_make(void)
{
    uint32_t name = 0;
    void *t = __joist_ports_lock();
    int r = __jn_pinned(t, &name);
    __joist_ports_unlock();
    if (r != 0) {
        return 0;
    }
    if (kcall(20, 2 /* a notification */, name) != 0) {
        t = __joist_ports_lock();
        __jn_unpin(t, name);
        __joist_ports_unlock();
        return 0;
    }
    return name;
}

static void object_free(uint32_t name)
{
    (void)kcall(23, name, 0);
    void *t = __joist_ports_lock();
    __jn_unpin(t, name);
    __joist_ports_unlock();
}

#define BALLAST_MAX 2000
static uint32_t ballast[BALLAST_MAX];

#define PARKED 70

static void test_fail_objects(void)
{
    /* 70 threads parked: more than the program has had at once, so every
     * scheduling context an ended thread left is in use, and the next
     * thread needs three kernel objects of the task's: its thread, its
     * notification, its context. Then the task's objects used up. */
    pthread_t th[PARKED];
    int made = 0;
    park_reset();
    while (made < PARKED && create_sized(&th[made], 116u * KB, 1) == 0) {
        made++;
    }
    int nb = 0;
    while (nb < BALLAST_MAX && (ballast[nb] = object_make()) != 0) {
        nb++;
    }
    int at_quota = nb < BALLAST_MAX;
    note("threads parked, objects made until the task had none left", made, nb);
    /* One object more at each try: a creation that gets one step further
     * each time and fails there (no thread; no notification; no context),
     * until the fourth succeeds. A stack of a size of its own (120 KiB):
     * none may stay mapped after a failure. */
    int tries = 0, failures = 0, left_behind = 0, ok_at = -1;
    int before = regions();
    for (; tries < 8; tries++) {
        pthread_t t;
        int e = create_sized(&t, 120u * KB, 0);
        if (e == 0) {
            ok_at = tries;
            (void)pthread_join(t, NULL);
            break;
        }
        failures += e == EAGAIN;
        left_behind += stacks_of(120u * KB);
        if (nb > 0) {
            object_free(ballast[--nb]);
        }
    }
    note("creations refused for want of objects, objects given back when one succeeded", failures, ok_at);
    note("regions before the refused creations, after them and the one made", before, regions());
    check(at_quota && made == PARKED && failures == 3 && ok_at == 3,
          "the task out of kernel objects: pthread_create is EAGAIN with none, one and two objects free (no thread, no notification, no scheduling context) and succeeds with three");
    check(left_behind == 0, "no refused creation left its stack mapped");
    park_release();
    for (int i = 0; i < made; i++) {
        (void)pthread_join(th[i], NULL);
    }
    while (nb > 0) {
        object_free(ballast[--nb]);
    }
    ms(20);
    int first;
    check(joined_round(30, NULL, &first) == 0, "30 threads made and joined after all that");
}

/* ---- the modes ---- */

static int loop_run(void)
{
    int first = 0;
    int r0 = regions();
    int refused = joined_round(2000, NULL, &first);
    char line[200];
    (void)snprintf(line, sizeof line, "stackloop: 2000 threads made and joined one after another: %d refused, the first thread %d; regions %d before, %d after\n",
                   refused, first, r0, regions());
    gt_say(line);
    gt_say("stackloop: done\n");
    return 0;
}

/* The first thread ends by pthread_exit; this one joins it and ends the
 * program. */
static pthread_t main_thread;

static void *joins_main(void *arg)
{
    (void)arg;
    void *ret = NULL;
    int e = pthread_join(main_thread, &ret);
    gt_say(e == 0 && ret == (void *)0x1234 ? "stacksmain: the first thread ended by pthread_exit and was joined, its status as given ok\n"
                                           : "stacksmain: the join of the first thread FAILED\n");
    /* Threads after it, as ever. */
    int first;
    int refused = joined_round(20, NULL, &first);
    gt_say(refused == 0 ? "stacksmain: 20 threads made and joined after it ok\n" : "stacksmain: threads after it FAILED\n");
    if (e == 0 && ret == (void *)0x1234 && refused == 0 && !failed) {
        gt_say("stacksmain: all ok\n");
        exit(0);
    }
    exit(1);
}

/* htl's table of threads has 64 entries at first and is doubled, by
 * malloc, when a 65th thread lives; only the entries given out are ever
 * set. Whoever walks it past the entries in use (sysdeps/joist/joist-intr.c:
 * a thread's record by its kernel name, which every pthread_create asks
 * for) reads what malloc's memory held. Here, the program's first threads:
 * 68 alive at once, and before each from the 58th on the memory malloc
 * will give for a table of 128 entries is written over and freed, so
 * that the grown table's unused entries are no null pointers. 0, or 1. */
#define TABLE_THREADS 68
/* (Called through a volatile pointer: a memset of memory about to be freed
 * is otherwise left out by the compiler.) */
static void *(*volatile table_fill)(void *, int, size_t) = memset;

static int table_run(void)
{
    static pthread_t th[TABLE_THREADS];
    int made = 0, found = 0, joined = 0;
    park_reset();
    for (int i = 0; i < TABLE_THREADS; i++) {
        if (i >= 57) {
            void *dirt[16];
            for (int k = 0; k < 16; k++) {
                dirt[k] = malloc(128 * sizeof(void *));
                if (dirt[k] != NULL) {
                    /* (No address at all, as a pointer.) */
                    (void)table_fill(dirt[k], 0x5a, 128 * sizeof(void *));
                }
            }
            for (int k = 0; k < 16; k++) {
                free(dirt[k]);
            }
        }
        if (create_sized(&th[made], 104u * KB, 1) == 0) {
            made++;
        }
    }
    for (int i = 0; i < made; i++) {
        found += pthread_kill(th[i], 0) == 0;
    }
    park_release();
    for (int i = 0; i < made; i++) {
        joined += pthread_join(th[i], NULL) == 0;
    }
    int ok = made == TABLE_THREADS && found == made && joined == made;
    gt_say(ok ? "stacksmain: 68 threads alive at once, htl's table of threads grown into memory written before: every one made, found by pthread_kill and joined ok\n"
              : "stacksmain: 68 threads alive at once FAILED\n");
    return !ok;
}

static int main_run(void)
{
    pthread_t th;
    main_thread = pthread_self();
    failed |= table_run();
    if (pthread_create(&th, NULL, joins_main, NULL) != 0) {
        gt_say("stacksmain: pthread_create FAILED\n");
        return 1;
    }
    pthread_exit((void *)0x1234);
}

int stacks_mode(const char *mode)
{
    if (strcmp(mode, "stackloop") == 0) {
        return loop_run();
    }
    if (strcmp(mode, "stacksmain") == 0) {
        return main_run();
    }
    (void)sem_init(&gone, 0, 0);
    /* One test alone (to show what it finds on a glibc without the change). */
    if (strcmp(mode, "stacksown") == 0 || strcmp(mode, "stackskill") == 0) {
        if (mode[6] == 'o') {
            test_own();
        } else {
            test_kill_ending();
        }
        gt_say(failed ? "stacks: FAILED\n" : "stacks: all ok\n");
        return failed;
    }
    test_many();
    test_limit();
    test_guard();
    test_start();
    test_own();
    test_kill_ending();
    test_fail_regions();
    test_fail_objects();
    if (failed) {
        gt_say("stacks: FAILED\n");
        return 1;
    }
    gt_say("stacks: all ok\n");
    return 0;
}
