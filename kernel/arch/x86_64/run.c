/* SPDX-License-Identifier: GPL-3.0-only */
/* run.c - the kernel at work (Phase 3 step 4; docs/phase3-plan.md).
 *
 * The core (kernel/core) decides; this file carries it out on x86_64:
 *
 * - One struct joist_kernel, in BSS: every object, space and thread the
 *   system will have, sized at build time (0003: no growth at run time).
 * - Address spaces: one page-table set per space, built and freed through
 *   the core's hooks, from a pool of frames reserved at boot whose size
 *   follows from the core's limits (each space a PML4; each mapping, which
 *   lies within one page table, at most three tables), so a hook never
 *   fails. Every PML4 shares the kernel half, prefilled at boot.
 * - Threads: one kernel stack per CPU. Every entry from user mode (system
 *   call, interrupt, exception) saves the thread's user registers into its
 *   record; every exit builds a frame from the record of the thread that
 *   runs next and enters it with iretq (resume_user). The kernel runs with
 *   interrupts off and keeps nothing on its stack between entries (0016).
 * - Scheduling (step 5): the core's rules (joist_sched_pick: fixed
 *   priorities, contexts with budgets, donation). Time is the TSC in
 *   nanoseconds; on every entry the thread that ran is charged for it
 *   (and for the kernel's time before it was resumed; idle time is no
 *   one's), and before every exit the one-shot timer is armed for the next
 *   thing that can change the choice without a system call
 *   (joist_sched_next_event).
 * - The root task (0013): its image is loaded through the core, a frame per
 *   page mapped into its own space, so the core's record of its address
 *   space is complete; it is given frames for a memory pool and for every
 *   other boot module, and starts with registers saying where they are. */
#include "run.h"

#include "abi.h"
#include "apic.h"
#include "elf.h"
#include "internal.h"
#include "joist/kprint.h"
#include "paging.h"
#include "serial.h"
#include "vm.h"

#define USER_LO          0x400000ull
#define USER_TOP         0x0000800000000000ull
_Static_assert(USER_TOP == JOIST_USER_TOP, "one rule for a user address: the TLS base's (0010)");
#define USER_STACK_PAGES 8u
#ifndef ROOT_BUDGET
#define ROOT_BUDGET      4096u /* the root task's quota of objects */
#endif
/* The root task's own scheduling context (in its slot RUN_ROOT_SC): the
 * middle priority, and the whole of a 10 ms period. */
#define ROOT_PRIO        128u
#define ROOT_PERIOD_NS   10000000ull

/* Preemption points (0016; step 7): the slots of dying tasks one piece of
 * kernel work sweeps before it looks whether something more urgent is due.
 * This bounds how long the kernel keeps interrupts off for a destruction,
 * however large. 0 would mean never: a whole cascade in one go (a self-test
 * builds that kernel to show the difference). */
#ifndef RUN_PREEMPT_SLOTS
#define RUN_PREEMPT_SLOTS 32u
#endif

/* The direct switch after a Call or ReplyRecv (step 8). 0 builds a kernel
 * that always asks the scheduler: the slow path, which is the
 * specification, for the benchmark to compare against. */
#ifndef RUN_FAST_PATH
#define RUN_FAST_PATH 1
#endif
/* The sysretq way out for threads that came in by `syscall` (isr.S); 0:
 * always iretq. */
#ifndef RUN_SYSRET
#define RUN_SYSRET RUN_FAST_PATH
#endif

#define MSR_EFER           0xc0000080u
#define MSR_STAR           0xc0000081u
#define MSR_LSTAR          0xc0000082u
#define MSR_SFMASK         0xc0000084u
#define MSR_FS_BASE        0xc0000100u
#define MSR_GS_BASE        0xc0000101u
#define MSR_KERNEL_GS_BASE 0xc0000102u

/* RFLAGS a thread may set: CF, PF, AF, ZF, SF, DF, OF. IF and the reserved
 * bit 1 are always set; TF, IOPL, NT, AC and the rest never. */
#define USER_FLAGS 0xcd5u

extern uint8_t kernel_stack[16384];
void syscall_entry(void);
__attribute__((noreturn)) void resume_user(struct trap_frame *tf);
__attribute__((noreturn)) void resume_user_sysret(struct trap_frame *tf);

static struct joist_kernel K;
static struct abi_env env;

/* ---- CPUs (step 9; decision 0016) ----
 *
 * Everything the kernel shares (K, env, the page-table pool) is used under
 * one lock, taken on every entry and released on every exit and while a CPU
 * sleeps. What follows is each CPU's own. Three fields are read or written
 * by other CPUs, without the lock or while its holder waits for this CPU:
 * in_kernel, leave_space and frame (see cpu_sync and hk_off_cpu). */
#ifndef RUN_MAX_CPUS
#define RUN_MAX_CPUS 4u
#endif
_Static_assert(RUN_MAX_CPUS <= JOIST_MAX_CPUS && RUN_MAX_CPUS <= GDT_MAX_CPUS, "CPUs");
_Static_assert(JOIST_PT_BITS == 9u && JOIST_PT_TOP == 256u, "the core's page tables mirror x86_64's (vm.c)");
/* (The invariant-checking test build runs the core's checker in the
 * kernel, and the checker keeps tables the size of the core's on its
 * stack: tens of kilobytes with the larger table sizes. Found by that
 * build overrunning the 16 KiB stack into the records below it; there is
 * no guard page under a kernel stack yet.) */
#ifdef RUN_CHECK_INVARIANTS
#define CPU_STACK 262144u
#else
#define CPU_STACK 16384u
#endif

struct cpu {
    uint64_t kernel_rsp; /* syscall.S reads these two through GS: offsets 0 and 8 */
    uint64_t user_rsp;
    uint32_t id;
    uint32_t lapic_id;
    uint32_t cur;        /* the thread running here, or JOIST_MAX_THREADS */
    uint32_t cur_space;  /* whose page tables CR3 holds, or JOIST_MAX_CSPACES: the kernel's */
    uint64_t cur_tls;    /* what FS base holds; UINT64_MAX: not known */
    uint64_t resumed_at; /* what cur is charged from: the kernel entry before it was resumed (ns) */
    /* The moment the one-shot timer is set for (JOIST_FOREVER: off); 0 once
     * it has fired or idle has used it, so the next exit sets it again. */
    uint64_t armed_for;
    /* The moment the one-shot timer was last set for, by an exit or by
     * idle (JOIST_FOREVER: off, or it has fired): when it fires, at least
     * that much time has passed (timer_fired). */
    uint64_t timer_due;
    /* Set by the interrupt that ends idle's sleep when it is the timer's;
     * idle reads it under the lock. */
    uint32_t timer_hit;
    /* The user registers of the entry in progress, where another CPU can
     * take them (hk_off_cpu). */
    struct trap_frame *frame;
    /* 0 only while this CPU is in user mode: set first thing on entry,
     * cleared under the lock just before leaving. */
    volatile uint32_t in_kernel;
    /* Another CPU asks this one off its address space, on to the kernel's
     * tables (pages unmapped from it, or the space going): answered by
     * clearing it, wherever this CPU is (cpu_sync). */
    volatile uint32_t leave_space;
    /* A "choose again" interrupt was sent here and this CPU hasn't taken
     * the lock since (cleared at every entry, which may come first: a
     * system call already waiting for the lock). The interrupt itself is
     * still pending then, so a CPU that leaves without choosing (the fast
     * path, or a call that changes nothing) takes it on the way out and
     * chooses; meanwhile others may ask it again, and the two merge. */
    uint32_t poked;
    /* Spaces whose translations this CPU may hold stale: the next switch
     * to one is a flushing one (PCID or not). */
    uint8_t stale[JOIST_MAX_CSPACES];
    /* The thread whose FPU and SSE state this CPU's registers hold, or
     * JOIST_MAX_THREADS (fpu_*, below). */
    uint32_t fpu_loaded;
};
static struct cpu cpus[RUN_MAX_CPUS];
static uint32_t ncpus = 1;
static volatile uint32_t cpus_online;
static volatile uint32_t smp_running; /* past boot: interrupts in the kernel belong to a CPU's idle */
static __attribute__((aligned(CPU_STACK))) uint8_t cpu_stack[RUN_MAX_CPUS][CPU_STACK];

/* A CPU's kernel stack holds a pointer to its record in its top word, and
 * every stack is aligned to its size: so "which CPU am I" is one mask of
 * the stack pointer, with no GS and no MSR. (Not valid on the exception
 * stacks of NMI, machine check and double fault, which only report.) */
static inline struct cpu *this_cpu(void)
{
    uint64_t sp = (uint64_t)(uintptr_t)__builtin_frame_address(0);
    return *(struct cpu **)(uintptr_t)((sp & ~(uint64_t)(CPU_STACK - 1u)) + CPU_STACK - 8u);
}

static uint64_t stack_top(const struct cpu *c)
{
    return (uint64_t)(uintptr_t)&cpu_stack[c->id][CPU_STACK - 16u];
}

/* The kernel lock (0016): a ticket lock, so CPUs get it in the order they
 * asked. A CPU waiting for it has interrupts off and answers cpu_sync
 * between looks, or the holder, waiting for that answer, would wait for
 * ever. With one CPU there is nobody to keep out and it isn't taken. */
static void cpu_sync(struct cpu *c);

/* ---- The lock study (hand-off of 2026-10-15, for revisiting 0016) ----
 *
 * RUN_LOCK_STATS: every acquisition is timed with the TSC (asked, got,
 * released), and so are the scheduler's scans under the lock; counted per
 * CPU for acquisitions that fall in a window a root task sets with system
 * call RUN_LS_SYSCALL (an unknown number to the ABI, which refuses it as
 * usual after this has looked at it): RDI 0 sets the window [RSI, RDX) in
 * TSC counts and clears the counts, 1 closes it now and prints them.
 *
 * RUN_LOCK_MCS: a queue lock (Mellor-Crummey and Scott) in place of the
 * ticket lock: still first come, first served, but each waiter spins on a
 * line of its own, and a release writes only the next waiter's. */
#ifndef RUN_LOCK_MCS
#define RUN_LOCK_MCS 0
#endif
/* The one-shot timer, which is this CPU's own and whose write leaves a
 * virtual machine (about 6 300 cycles on the P53; about 34 000 under KVM
 * in KVM, Phase 6), is written after the lock is let go on the way out;
 * the moment is still chosen under it (decision 0017; 0 builds the old
 * order, for comparison). Why that is
 * safe: only this CPU reads or writes its timer and `armed_for`; it runs
 * with interrupts off until the return to user mode, so an interrupt or a
 * request from another CPU that comes meanwhile waits, and is then an
 * ordinary kernel entry that recomputes everything under the lock; and an
 * earlier event made due by another CPU after the unlock is that CPU's to
 * arm, as it always was (each CPU arms for the next event anywhere). */
#ifndef RUN_LOCK_TIMER_OUT
#define RUN_LOCK_TIMER_OUT 1
#endif
/* The timer moved only to a sooner moment (0017's amendment of
 * 2026-12-01; enter()). 0 builds the old rule: written whenever the moment
 * changes. */
#ifndef RUN_LAZY_TIMER
#define RUN_LAZY_TIMER 1
#endif
#define RUN_LS_SYSCALL 99u

#ifdef RUN_TRACE
/* The kernel's trace (Phase 6: it found the stall between mm's helper and
 * a glibc server, 0017's amendment of 2026-12-01): every kernel entry and
 * exit, idle's sleeps and the interrupts that end them, and every timer
 * write, stamped with the TSC, into a ring of RUN_TRACE_N records printed
 * over the serial line when the root task exits; tools/phase6/trace.py
 * reads it. Off unless built with -DRUN_TRACE; nothing else changes. */
#ifndef RUN_TRACE_N
#define RUN_TRACE_N (1u << 18)
#endif
enum { TR_ENTRY = 1, TR_EXIT, TR_IDLE, TR_WAKE, TR_IRQ, TR_TIMER,
       TR_POKE /* poke_others: a the CPUs interrupted, b those already on their way */ };
struct tr_rec {
    uint64_t tsc;
    uint32_t kind_cpu; /* kind << 8 | cpu */
    uint32_t t;        /* thread, or JOIST_MAX_THREADS */
    uint64_t a, b;
};
static struct tr_rec tr_ring[RUN_TRACE_N];
static uint64_t tr_n;
static inline uint64_t tr_tsc(void)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
/* Under the lock, or with interrupts off on a sleeping CPU: an atomic
 * index, so records from two CPUs never share a place. */
static void tr(uint32_t kind, uint32_t cpu, uint32_t t, uint64_t a, uint64_t b)
{
    uint64_t i = __atomic_fetch_add(&tr_n, 1u, __ATOMIC_RELAXED) % RUN_TRACE_N;
    tr_ring[i] = (struct tr_rec){tr_tsc(), kind << 8 | cpu, t, a, b};
}
#define TR(kind, cpu, t, a, b) tr((kind), (cpu), (t), (a), (b))
/* The core's events (core/internal.h's JOIST_TR; hand-off p7-trace): the
 * CPU and, in the thread's place where the event names none, the thread
 * this CPU runs. Before the CPUs have their stacks: CPU 255. */
void joist__trace(uint32_t kind, uint32_t t, uint64_t a, uint64_t b)
{
    tr(kind, __atomic_load_n(&smp_running, __ATOMIC_ACQUIRE) ? this_cpu()->id : 255u, t, a, b);
}
/* A stall (hand-off p7-trace): no line written by any program
 * (debug_write) for RUN_TRACE_STALL_NS, seen by a CPU about to sleep. (Not
 * "no kernel entry": in a stall of glibctest's exec mode the root still
 * polls every 10 ms and a thread of the program every 1 ms.)
 * RUN_TRACE_STALL 0: not looked for. 1: the state is printed (tr_snapshot),
 * then the ring, and the run ends. 2: the state is printed and the run goes
 * on; the ring is printed, and the run ends, after the next line a program
 * writes (debug_write): what ended the stall is then in the ring too.
 * 3: no detector; when a program writes "(still at" (glibctest's watchdog,
 * after 60 s at one test) the state and the ring are printed after that
 * line, and the run ends.
 * RUN_TRACE_DUMP: at most that many of the ring's last records printed. */
#ifndef RUN_TRACE_STALL
#define RUN_TRACE_STALL 0
#endif
#ifndef RUN_TRACE_STALL_NS
#define RUN_TRACE_STALL_NS 3000000000ull
#endif
#ifndef RUN_TRACE_DUMP
#define RUN_TRACE_DUMP RUN_TRACE_N
#endif
static uint64_t tr_last_busy; /* the clock at the last debug_write */
static uint32_t tr_snapped;
#else
#define TR(kind, cpu, t, a, b) ((void)0)
#endif

#ifdef RUN_LOCK_STATS
#define LS_WIDTH   8u    /* TSC counts a bucket */
#define LS_BUCKETS 4096u /* and one more for everything longer */
enum { LS_FAST, LS_SLOW, LS_IDLE, LS_KINDS };                  /* how the lock was let go */
enum { LS_PICK, LS_NEXT, LS_POKE, LS_TICK, LS_SYS, LS_TIMER, LS_CR3, LS_SCANS }; /* timed under it */
static const char *const ls_kind_name[LS_KINDS] = {"fast", "slow", "idle"};
static const char *const ls_scan_name[LS_SCANS] = {"pick_on", "next_event", "poke_others",
                                                   "tick", "abi_syscall", "timer_write",
                                                   "space_switch"};
struct lstat {
    uint64_t asked, got; /* this acquisition */
    uint32_t kind;       /* how it will be let go */
    uint64_t n, wait, hold;
    uint64_t kn[LS_KINDS], khold[LS_KINDS];
    uint64_t sn[LS_SCANS], st[LS_SCANS];
    uint32_t hold_hist[LS_BUCKETS + 1u];
    uint32_t wait_hist[LS_BUCKETS + 1u];
} __attribute__((aligned(64)));
static struct lstat lstats[RUN_MAX_CPUS];
static uint64_t ls_from = UINT64_MAX;
static uint64_t ls_to = UINT64_MAX;

static inline uint64_t ls_tsc(void)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile("lfence; rdtsc; lfence" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

static inline int ls_in(uint64_t t)
{
    return t >= ls_from && t < ls_to;
}

static void ls_released(uint32_t cpu)
{
    uint64_t now = ls_tsc();
    struct lstat *s = &lstats[cpu];
    if (!ls_in(s->got)) {
        return;
    }
    uint64_t w = s->got - s->asked;
    uint64_t h = now - s->got;
    s->n++;
    s->wait += w;
    s->hold += h;
    s->kn[s->kind]++;
    s->khold[s->kind] += h;
    s->hold_hist[h / LS_WIDTH < LS_BUCKETS ? h / LS_WIDTH : LS_BUCKETS]++;
    s->wait_hist[w / LS_WIDTH < LS_BUCKETS ? w / LS_WIDTH : LS_BUCKETS]++;
}

static void ls_scan(uint32_t cpu, unsigned which, uint64_t t0)
{
    if (ls_in(t0)) {
        lstats[cpu].sn[which]++;
        lstats[cpu].st[which] += ls_tsc() - t0;
    }
}
#define LS_KIND(c, k) (lstats[(c)->id].kind = (k))
#define LS_TIME(c, which, expr)                                                                \
    __extension__({                                                                            \
        uint64_t ls_t0_ = ls_tsc();                                                            \
        __typeof__(expr) ls_r_ = (expr);                                                       \
        ls_scan((c)->id, (which), ls_t0_);                                                     \
        ls_r_;                                                                                 \
    })
#define LS_TIME_V(c, which, stmt)                                                              \
    do {                                                                                       \
        uint64_t ls_t0_ = ls_tsc();                                                            \
        stmt;                                                                                  \
        ls_scan((c)->id, (which), ls_t0_);                                                     \
    } while (0)
#else
#define LS_KIND(c, k) ((void)0)
#define LS_TIME(c, which, expr) (expr)
#define LS_TIME_V(c, which, stmt) stmt
#endif

#if RUN_LOCK_MCS
struct qnode {
    struct qnode *volatile next;
    volatile uint32_t locked;
} __attribute__((aligned(64)));
static struct qnode qnodes[RUN_MAX_CPUS];
static struct {
    struct qnode *volatile tail;
} __attribute__((aligned(64))) klock;

static void lock(struct cpu *c)
{
    if (ncpus == 1) {
        return;
    }
#ifdef RUN_LOCK_STATS
    lstats[c->id].asked = ls_tsc();
#endif
    struct qnode *n = &qnodes[c->id];
    n->next = NULL;
    n->locked = 1;
    struct qnode *pred = __atomic_exchange_n(&klock.tail, n, __ATOMIC_ACQ_REL);
    if (pred != NULL) {
        __atomic_store_n(&pred->next, n, __ATOMIC_RELEASE);
        while (__atomic_load_n(&n->locked, __ATOMIC_ACQUIRE)) {
            cpu_sync(c);
            __asm__ volatile("pause");
        }
    }
#ifdef RUN_LOCK_STATS
    lstats[c->id].got = ls_tsc();
#endif
}

static void unlock(void)
{
    if (ncpus == 1) {
        return;
    }
    uint32_t id = this_cpu()->id;
    struct qnode *n = &qnodes[id];
#ifdef RUN_LOCK_STATS
    ls_released(id);
#endif
    struct qnode *next = __atomic_load_n(&n->next, __ATOMIC_ACQUIRE);
    if (next == NULL) {
        struct qnode *me = n;
        if (__atomic_compare_exchange_n(&klock.tail, &me, NULL, 0, __ATOMIC_RELEASE,
                                        __ATOMIC_RELAXED)) {
            return; /* nobody waiting */
        }
        /* One is between its exchange and its link to this node: a few
         * instructions, with its interrupts off. (Nothing to answer
         * meanwhile: only the holder asks for cpu_sync.) */
        while ((next = __atomic_load_n(&n->next, __ATOMIC_ACQUIRE)) == NULL) {
            __asm__ volatile("pause");
        }
    }
    __atomic_store_n(&next->locked, 0, __ATOMIC_RELEASE);
}
#else
static struct {
    volatile uint32_t next;
    volatile uint32_t owner;
} klock;

static void lock(struct cpu *c)
{
    if (ncpus == 1) {
        return;
    }
#ifdef RUN_LOCK_STATS
    lstats[c->id].asked = ls_tsc();
#endif
    uint32_t me = __atomic_fetch_add(&klock.next, 1, __ATOMIC_SEQ_CST);
    while (__atomic_load_n(&klock.owner, __ATOMIC_ACQUIRE) != me) {
        cpu_sync(c);
        __asm__ volatile("pause");
    }
#ifdef RUN_LOCK_STATS
    lstats[c->id].got = ls_tsc();
#endif
}

static void unlock(void)
{
    if (ncpus == 1) {
        return;
    }
#ifdef RUN_LOCK_STATS
    ls_released(this_cpu()->id);
#endif
    __atomic_store_n(&klock.owner, klock.owner + 1u, __ATOMIC_RELEASE);
}
#endif

/* ---- the page-table pool ---- */

/* Each space's top-level table only: every table below is in pages lent to
 * the space (0021), placed by the core. */
#define POOL_FRAMES (JOIST_MAX_CSPACES + 8u)
static uint64_t pool[POOL_FRAMES];
static uint32_t npool;
static uint64_t hhdm_off;
static struct vm_space vspace[JOIST_MAX_CSPACES];

static void *to_ptr(void *ctx, uint64_t phys)
{
    (void)ctx;
    return (void *)(uintptr_t)(hhdm_off + phys);
}

static kerr pool_get(void *ctx, uint64_t *phys)
{
    (void)ctx;
    if (npool == 0) {
        return KERR_NOMEM;
    }
    *phys = pool[--npool];
    uint64_t *p = to_ptr(NULL, *phys);
    for (unsigned i = 0; i < 512u; i++) {
        p[i] = 0;
    }
    return KERR_OK;
}

static void pool_put(void *ctx, uint64_t phys)
{
    (void)ctx;
    pool[npool++] = phys; /* never more than were taken: the pool is the only source */
}

static __attribute__((noreturn)) void die(const char *why)
{
    kputs("joist: PANIC: ");
    kputs(why);
    kputs("\n");
    kernel_finish(1);
}

/* ---- PCID: address spaces keep their TLB entries across switches ----
 *
 * With CR4.PCIDE each task's space has an identifier (its number plus one;
 * 0 is the kernel's own tables) and a switch to it needn't flush anything.
 * What then has to be flushed by hand is exactly what the old full flush
 * did silently: entries of a space that isn't the current one when a page
 * is unmapped from it, and whatever a destroyed space left under an
 * identifier a new space takes. Both mark the space stale, and the next
 * switch to a stale space is a flushing one. (The current space's unmaps
 * are flushed at once with invlpg, as before.) Without PCID (an old CPU,
 * QEMU's default model) every switch flushes, as before. */
static int pcid_on;
_Static_assert(JOIST_MAX_CSPACES < 4095u, "a space's PCID is its number plus one, in 12 bits");

/* ---- FPU and SSE state (the owner's choice, 2026-11-07: eager FXSAVE,
 * SSE only) ----
 *
 * Each thread has an FXSAVE area here, beside its record. On every entry
 * from user mode the CPU saves the running thread's state into it, before
 * the lock and before it says it is in the kernel, so a CPU that takes the
 * thread off it (hk_off_cpu) finds the area current. On the way out the
 * area is loaded, unless this CPU's registers hold that thread's state
 * already: it was the last loaded here and has been loaded nowhere else
 * since. The kernel never touches these registers itself (it is built
 * -mgeneral-regs-only). A thread just spawned (abi_env.fresh) starts from
 * the state FNINIT and the default MXCSR give. No AVX: CR4.OSXSAVE stays
 * clear, so CPUID tells a program there is none. */
struct fpu_area {
    uint8_t b[512];
} __attribute__((aligned(16)));
static struct fpu_area fpu_state[JOIST_MAX_THREADS];
static struct fpu_area fpu_initial;
static uint8_t fpu_cpu[JOIST_MAX_THREADS]; /* the CPU (plus one) it was last loaded on; 0 none */
_Static_assert(RUN_MAX_CPUS < 255u, "fpu_cpu holds a CPU plus one");

static void fpu_save(uint32_t t)
{
    __asm__ volatile("fxsave64 %0" : "=m"(fpu_state[t]));
}

static void fpu_load(uint32_t t)
{
    __asm__ volatile("fxrstor64 %0" : : "m"(fpu_state[t]));
}

/* Every CPU: x87 and SSE usable in user mode (CR0: MP and NE set, EM and
 * TS clear; CR4: OSFXSR, OSXMMEXCPT), their exceptions as #MF and #XM.
 * The first also records the initial state, and gives it to every
 * thread. */
static void fpu_init(int first)
{
    uint64_t cr0;
    uint64_t cr4;
    __asm__ volatile("mov %%cr0, %0" : "=r"(cr0));
    cr0 = (cr0 & ~((1ull << 2) | (1ull << 3))) | (1ull << 1) | (1ull << 5);
    __asm__ volatile("mov %0, %%cr0" : : "r"(cr0) : "memory");
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    __asm__ volatile("mov %0, %%cr4" : : "r"(cr4 | (1ull << 9) | (1ull << 10)) : "memory");
    if (first) {
        uint32_t mxcsr = 0x1f80u; /* every exception masked, round to nearest */
        __asm__ volatile("fninit\n\tldmxcsr %1\n\tfxsave64 %0" : "=m"(fpu_initial) : "m"(mxcsr));
        for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
            fpu_state[t] = fpu_initial;
        }
    }
}

static void pcid_init(int report)
{
    uint32_t a = 1;
    uint32_t b;
    uint32_t c = 0;
    uint32_t d;
    __asm__ volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    (void)b;
    (void)d;
#ifndef RUN_NO_PCID
    if (c & (1u << 17)) {
        uint64_t cr4;
        __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
        __asm__ volatile("mov %0, %%cr4" : : "r"(cr4 | (1ull << 17)) : "memory"); /* PCIDE */
        pcid_on = 1;
    }
#endif
    if (report) {
        kputs(pcid_on ? "joist: address spaces: PCID in use\n"
                      : "joist: address spaces: no PCID, every switch flushes\n");
    }
}

/* Make space s this CPU's current one. */
static void space_switch(struct cpu *c, uint32_t s)
{
    uint64_t cr3 = vspace[s].root;
    if (pcid_on) {
        cr3 |= s + 1u;
        if (!c->stale[s]) {
            cr3 |= 1ull << 63; /* keep its entries */
        }
    }
    c->stale[s] = 0;
    __asm__ volatile("mov %0, %%cr3" : : "r"(cr3) : "memory");
    c->cur_space = s;
}

/* Answer another CPU's request to leave the address space this one is in:
 * on to the kernel's own tables, which flushes what it held of the space
 * (it is marked stale here, so the way back flushes too). Called wherever
 * this CPU may be when asked: on every entry before the lock, while waiting
 * for the lock, and from the interrupt that wakes it from sleep. Touches
 * nothing shared. */
static void cpu_sync(struct cpu *c)
{
    if (__atomic_load_n(&c->leave_space, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("mov %0, %%cr3" : : "r"(paging_kernel_space()->root) : "memory");
        c->cur_space = JOIST_MAX_CSPACES;
        __atomic_store_n(&c->leave_space, 0, __ATOMIC_RELEASE);
    }
}

/* Every other CPU that is in space s leaves it, before this returns: for
 * pages just unmapped from it (their translations must be gone before the
 * frames are used again) and for a space whose tables are about to be
 * freed. The caller holds the lock; the others answer wherever they are. */
static void others_leave(const struct cpu *me, uint32_t s)
{
    for (uint32_t i = 0; i < ncpus; i++) {
        struct cpu *o = &cpus[i];
        if (o == me) {
            continue;
        }
        o->stale[s] = 1;
        if (o->cur_space != s) {
            continue;
        }
        __atomic_store_n(&o->leave_space, 1, __ATOMIC_RELEASE);
        apic_send_ipi(o->lapic_id, APIC_IPI_SYNC); /* in user mode, or asleep: come and look */
        while (__atomic_load_n(&o->leave_space, __ATOMIC_ACQUIRE)) {
            __asm__ volatile("pause");
        }
    }
}

/* ---- the core's hooks ---- */

static kerr no_frame(void *ctx, uint64_t *phys)
{
    (void)ctx;
    (void)phys;
    return KERR_NOMEM; /* a user space's tables are the core's to place (0021) */
}

static void hk_space_new(void *ctx, uint32_t s)
{
    (void)ctx;
    if (vm_create(&vspace[s], pool_get, to_ptr, NULL) != KERR_OK) {
        die("page-table pool empty (it is sized from the core's limits)");
    }
    vspace[s].get_frame = no_frame;
    vspace[s].put_frame = NULL; /* vm_unmap frees no table: the core gives them back */
    vm_share_upper(&vspace[s], paging_kernel_space());
    for (uint32_t i = 0; i < ncpus; i++) {
        cpus[i].stale[s] = 1; /* whatever had this number before left entries under its PCID */
    }
}

static void hk_space_gone(void *ctx, uint32_t s)
{
    (void)ctx;
    struct cpu *c = this_cpu();
    if (c->cur_space == s) {
        /* Never free the tables CR3 points at: back to the kernel's. */
        __asm__ volatile("mov %0, %%cr3" : : "r"(paging_kernel_space()->root) : "memory");
        c->cur_space = JOIST_MAX_CSPACES;
    }
    others_leave(c, s); /* nor the tables any other CPU's CR3 points at */
    vm_release(&vspace[s]); /* the rest are in pages lent to it, the core's */
    pool_put(NULL, vspace[s].root);
}

/* Entries of space s for [va, va + npages) changed or went: no CPU may keep
 * them past this point (nor, for a table that went, the paging-structure
 * caches' entries above them: invlpg drops those too). */
static void flush(uint32_t s, uint64_t va, uint64_t npages)
{
    struct cpu *c = this_cpu();
    if (c->cur_space == s) {
        for (uint64_t i = 0; i < npages; i++) {
            __asm__ volatile("invlpg (%0)" : : "r"((va + i) * VM_PAGE) : "memory");
        }
    } else {
        c->stale[s] = 1; /* its entries for these pages go at the next switch to it */
    }
    others_leave(c, s); /* and no other CPU keeps them past this point */
}

static void *hk_page(void *ctx, uint64_t pfn)
{
    (void)ctx;
    return to_ptr(NULL, pfn * VM_PAGE);
}

static void hk_table_new(void *ctx, uint32_t s, uint64_t va, unsigned level, uint64_t pfn)
{
    (void)ctx;
    if (vm_table_set(&vspace[s], va * VM_PAGE, level, pfn * VM_PAGE) != KERR_OK) {
        die("a table the core placed was refused by the page tables");
    }
}

static void hk_table_gone(void *ctx, uint32_t s, uint64_t va, unsigned level)
{
    (void)ctx;
    if (vm_table_clear(&vspace[s], va * VM_PAGE, level) != KERR_OK) {
        die("a table the core removed was not in the page tables");
    }
    flush(s, va, 1);
}

static unsigned vm_perms(unsigned perms)
{
    return VM_USER | ((perms & JOIST_MAP_W) ? VM_W : 0u) | ((perms & JOIST_MAP_X) ? VM_X : 0u);
}

static void hk_map(void *ctx, uint32_t s, uint64_t va, uint64_t pa, uint64_t npages, unsigned perms,
                   int replace)
{
    (void)ctx;
    kerr e = replace ? vm_remap(&vspace[s], va * VM_PAGE, pa * VM_PAGE, npages * VM_PAGE, vm_perms(perms))
                     : vm_map(&vspace[s], va * VM_PAGE, pa * VM_PAGE, npages * VM_PAGE, VM_PAGE,
                              vm_perms(perms));
    if (e != KERR_OK) {
        die("a mapping the core allowed was refused by the page tables");
    }
    if (replace) {
        flush(s, va, npages); /* the old pages may be another task's by the time it returns */
    }
}

static void hk_unmap(void *ctx, uint32_t s, uint64_t va, uint64_t npages)
{
    (void)ctx;
    if (vm_unmap(&vspace[s], va * VM_PAGE, npages * VM_PAGE) != KERR_OK) {
        die("an unmapping the core asked for was refused by the page tables");
    }
    flush(s, va, npages);
}

static void hk_protect(void *ctx, uint32_t s, uint64_t va, uint64_t npages, unsigned perms)
{
    (void)ctx;
    if (vm_protect(&vspace[s], va * VM_PAGE, npages * VM_PAGE, vm_perms(perms)) != KERR_OK) {
        die("a protection the core asked for was refused by the page tables");
    }
    flush(s, va, npages); /* (an upgrade needs none; measured later, 0020) */
}

/* The IPC buffer's words, from one space to another (the core's copy_msg
 * hook). Each buffer is one page-aligned page, and a message at most a
 * page: the sender's must be mapped readable by user mode, the receiver's
 * writable, or nothing is copied. Through the direct map, with no switch
 * of address space. */
static int hk_copy_msg(void *ctx, uint32_t from_space, uint64_t from_va, uint32_t to_space,
                       uint64_t to_va, uint32_t words)
{
    (void)ctx;
    uint64_t from_pa;
    uint64_t to_pa;
    unsigned from_perms;
    unsigned to_perms;
    if (words == 0 || words > JOIST_MSG_WORDS ||
        vm_translate(&vspace[from_space], from_va, &from_pa, &from_perms) != KERR_OK ||
        vm_translate(&vspace[to_space], to_va, &to_pa, &to_perms) != KERR_OK ||
        (from_perms & VM_USER) == 0 || (to_perms & (VM_USER | VM_W)) != (VM_USER | VM_W)) {
        return 0;
    }
    const uint64_t *from = to_ptr(NULL, from_pa);
    uint64_t *to = to_ptr(NULL, to_pa);
    for (uint32_t i = 0; i < words; i++) {
        to[i] = from[i];
    }
    return 1;
}

static void save(uint32_t t, const struct trap_frame *tf);

/* The core is about to stop or destroy thread t, or read or write its
 * registers, and t is on CPU `cpu`. If that is another CPU, it must stop
 * running t now and t's registers must be in its record: bring that CPU
 * into the kernel (it stops before the lock, which this CPU holds, with
 * its user registers in the frame it has published), take them, and leave
 * it with nothing, to choose again when it gets the lock.
 *
 * What that CPU had come in for is undone, not lost: a system call it had
 * not begun is backed up to the `syscall` instruction, and a fault happens
 * again when the thread next runs. */
static void hk_off_cpu(void *ctx, uint32_t t, uint32_t cpu)
{
    (void)ctx;
    struct cpu *me = this_cpu();
    if (cpu >= ncpus || cpu == me->id) {
        return; /* this CPU's own thread: saved on the way in */
    }
    struct cpu *o = &cpus[cpu];
    if (o->cur != t) {
        return;
    }
    if (!__atomic_load_n(&o->in_kernel, __ATOMIC_ACQUIRE)) {
        apic_send_ipi(o->lapic_id, APIC_IPI_SYNC);
        while (!__atomic_load_n(&o->in_kernel, __ATOMIC_ACQUIRE)) {
            __asm__ volatile("pause");
        }
    }
    const struct trap_frame *tf = o->frame;
    save(t, tf);
    if (tf->vector == SYSCALL_VECTOR) {
        K.th[t].regs.pc -= 2; /* back to the `syscall` instruction (0f 05) */
    }
    env.exact[t] = 1; /* (the instruction will clobber RCX and R11 again; until then they count) */
    joist_sched_charge(&K, t, K.now > o->resumed_at ? K.now - o->resumed_at : 0);
    o->cur = JOIST_MAX_THREADS;
}

/* ---- the ABI's environment ---- */

static struct frame_alloc *boot_frames; /* for the counters: run_start's */

static void machine_counters(void *ctx, struct abi_counters *c)
{
    (void)ctx;
    c->table_pool = npool;
    c->frames_free = boot_frames != NULL ? boot_frames->nfree : 0;
}

static const struct vm_space *space_of(void *ctx, uint32_t s)
{
    (void)ctx;
    return &vspace[s];
}

#ifdef RUN_TRACE
/* RUN_TRACE_STALL 3 (hand-off p7-trace): a program's watchdog has written
 * "(still at": seen here in what the programs write, a byte at a time. */
static uint32_t tr_still_at, tr_still;
/* The stall detector (RUN_TRACE_STALL 1 and 2) looks only once a program
 * has written RUN_TRACE_ARM (a test's line: the stall looked for is in the
 * test after it; some tests write nothing for longer than a stall is). */
/* RUN_TRACE_TEST 2: the test after the two kills at the point of no return
 * instead ("a kill sent at 20 other moments"), to its own line. */
#if defined(RUN_TRACE_TEST) && RUN_TRACE_TEST == 2
#define RUN_TRACE_ARM "the new task pending): delivered"
#define RUN_TRACE_DISARM "never lost"
#endif
#ifndef RUN_TRACE_ARM
#define RUN_TRACE_ARM "exec, before the point of no return"
#endif
/* RUN_TRACE_STALL 4: as 3, at the line that has RUN_TRACE_AT (a boot that
 * did not stall, for comparison). */
#ifndef RUN_TRACE_AT
#define RUN_TRACE_AT "the new task still pending"
#endif
/* RUN_TRACE_DISARM, if defined: the line that ends the test looked at. */
static uint32_t tr_arm_at, tr_armed;
#ifdef RUN_TRACE_DISARM
static uint32_t tr_disarm_at;
#endif
static int tr_match(const char *want, uint32_t *at, uint8_t ch)
{
    *at = ch == (uint8_t)want[*at] ? *at + 1u : ch == (uint8_t)want[0] ? 1u : 0u;
    if (want[*at] == '\0') {
        *at = 0;
        return 1;
    }
    return 0;
}
static void tr_watch(uint8_t ch)
{
    tr_still |= (uint32_t)tr_match(RUN_TRACE_STALL == 4 ? RUN_TRACE_AT : "(still at", &tr_still_at, ch);
    tr_armed |= (uint32_t)tr_match(RUN_TRACE_ARM, &tr_arm_at, ch);
#ifdef RUN_TRACE_DISARM
    if (tr_match(RUN_TRACE_DISARM, &tr_disarm_at, ch)) {
        tr_armed = 0;
    }
#endif
}
#endif

static void serial_sink(void *ctx, const uint8_t *buf, size_t n)
{
    (void)ctx;
    for (size_t i = 0; i < n; i++) {
#ifdef RUN_TRACE
        tr_watch(buf[i]);
#endif
        if (buf[i] == '\n') {
            serial_putc('\r');
        }
        serial_putc((char)buf[i]);
    }
}

static void wrmsr(uint32_t msr, uint64_t v)
{
    __asm__ volatile("wrmsr" : : "c"(msr), "a"((uint32_t)v), "d"((uint32_t)(v >> 32)));
}

static uint64_t rdmsr(uint32_t msr)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (uint64_t)hi << 32 | lo;
}

/* ---- booting the root task (0013) ---- */

static uint32_t next_image_slot = RUN_IMAGE_FIRST;

/* One fresh, zeroed page as a frame in the root's space, mapped into it at
 * page va with perms; the page itself, through the direct map, in *page. */
static const char *root_page(struct frame_alloc *fa, uint64_t va, unsigned perms, uint8_t **page)
{
    uint64_t pa;
    if (frame_get(fa, &pa) != KERR_OK) {
        return "out of frames loading the root task";
    }
    *page = to_ptr(NULL, pa);
    for (unsigned i = 0; i < VM_PAGE; i++) {
        (*page)[i] = 0;
    }
    joist_slot slot = next_image_slot++;
    if (joist_boot_frame(&K, 0, slot, pa / VM_PAGE, 1) != JOIST_OK ||
        joist_map(&K, 0, slot, 0, 1, RUN_ROOT_SELF, va / VM_PAGE, perms) != JOIST_OK) {
        return "the core refused a page of the root task";
    }
    return NULL;
}

static const char *load_root(struct frame_alloc *fa, const uint8_t *image, uint64_t size,
                             uint64_t *entry)
{
    struct elf_image im;
    if (elf_validate(image, size, USER_LO, USER_TOP, &im) != KERR_OK) {
        return "the root task image was refused by the ELF validator";
    }
    if (joist_cspace_grow(&K, 0, RUN_IMAGE_FIRST / JOIST_CNODE_LEAF) != JOIST_OK) {
        return "no leaf for the root task's image frames";
    }
    for (uint32_t i = 0; i < im.nsegments; i++) {
        const struct elf_segment *s = &im.seg[i];
        unsigned perms =
            ((s->flags & ELF_SEG_W) ? JOIST_MAP_W : 0u) | ((s->flags & ELF_SEG_X) ? JOIST_MAP_X : 0u);
        uint64_t first = s->vaddr & ~(VM_PAGE - 1u);
        for (uint64_t page = first; page < s->vaddr + s->memsz; page += VM_PAGE) {
            uint8_t *p;
            const char *e = root_page(fa, page, perms, &p);
            if (e != NULL) {
                return e;
            }
            /* The bytes of [vaddr, vaddr + filesz) that fall in this page. */
            uint64_t lo = page > s->vaddr ? page : s->vaddr;
            uint64_t hi =
                page + VM_PAGE < s->vaddr + s->filesz ? page + VM_PAGE : s->vaddr + s->filesz;
            for (uint64_t va = lo; va < hi; va++) {
                p[va - page] = image[s->offset + (va - s->vaddr)];
            }
        }
    }
    for (unsigned i = 0; i < USER_STACK_PAGES; i++) {
        uint8_t *p;
        const char *e = root_page(fa, USER_LO - (uint64_t)(i + 1u) * VM_PAGE, JOIST_MAP_W, &p);
        if (e != NULL) {
            return e;
        }
    }
    *entry = im.entry;
    return NULL;
}

/* The root task's memory pool: RUN_POOL_FRAMES frames of RUN_POOL_PAGES
 * pages, carved contiguously from the top of the largest usable range. */
static const char *give_pool(struct frame_alloc *fa, const struct limine_memmap_response *mm)
{
    uint64_t best_base = 0;
    uint64_t best_len = 0;
    for (uint64_t i = 0; i < mm->entry_count; i++) {
        const struct limine_memmap_entry *e = mm->entries[i];
        if (e->type == LIMINE_MEMMAP_USABLE && e->length > best_len) {
            best_base = e->base;
            best_len = e->length;
        }
    }
    uint64_t want = (uint64_t)RUN_POOL_FRAMES * RUN_POOL_PAGES * VM_PAGE;
    uint64_t tables = (uint64_t)RUN_ROOT_TABLE_PAGES * VM_PAGE;
    uint64_t end = (best_base + best_len) & ~(VM_LARGE - 1u);
    if (best_len < want + tables + VM_LARGE || end - want - tables < best_base) {
        return "no usable range large enough for the root task's memory pool";
    }
    uint64_t base = end - want;
    if (frame_take_range(fa, base - tables, want + tables) != KERR_OK) {
        return "the root task's memory pool overlaps frames in use";
    }
    /* Just below the pool: the frame lent to the root's own space for its
     * page tables (0021), through its own task capability, before anything
     * of it is mapped. */
    if (joist_boot_self(&K, 0, RUN_ROOT_SELF) != JOIST_OK ||
        joist_boot_frame(&K, 0, RUN_ROOT_TABLES, (base - tables) / VM_PAGE, RUN_ROOT_TABLE_PAGES) != JOIST_OK ||
        joist_space_donate(&K, 0, RUN_ROOT_SELF, RUN_ROOT_TABLES) != JOIST_OK) {
        return "the core refused the root task's own page tables";
    }
    for (uint32_t i = 0; i < RUN_POOL_FRAMES; i++) {
        uint64_t pa = base + (uint64_t)i * RUN_POOL_PAGES * VM_PAGE;
        if (joist_boot_frame(&K, 0, RUN_POOL_FIRST + i, pa / VM_PAGE, RUN_POOL_PAGES) != JOIST_OK) {
            return "the core refused a memory-pool frame";
        }
    }
    return NULL;
}

static __attribute__((noreturn)) void schedule(struct cpu *c);

/* What every CPU sets for itself: the system-call MSRs, GS (the user's 0;
 * the kernel's, for syscall.S, this CPU's record), PCID. */
static void cpu_setup(struct cpu *c, int first)
{
    /* syscall: EFER.SCE; STAR: kernel CS 0x08 (SS 0x10) on entry, and the
     * sysret half (cpu.h); LSTAR the entry; SFMASK clears IF, TF, DF and AC
     * on entry. */
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | 1u);
    wrmsr(MSR_STAR, ((uint64_t)GDT_KDATA << 48) | ((uint64_t)GDT_KCODE << 32));
    wrmsr(MSR_LSTAR, (uint64_t)(uintptr_t)syscall_entry);
    wrmsr(MSR_SFMASK, (1u << 9) | (1u << 8) | (1u << 10) | (1u << 18));
    c->kernel_rsp = stack_top(c);
    wrmsr(MSR_GS_BASE, 0);
    wrmsr(MSR_KERNEL_GS_BASE, (uint64_t)(uintptr_t)c);
    pcid_init(first);
    fpu_init(first);
}

/* Move to a CPU's own kernel stack and go on there; never comes back.
 * Below the trap frame's place, not at the very top: the top is where
 * enter() builds the frame it leaves through (as the CPU does on an entry
 * from user mode), and a function running there would have its own frame
 * overwritten. That happened on the first exit of a CPU started here
 * (ap_run, bsp_run -> schedule -> enter), once a change made the compiler
 * keep enter's thread number on the stack (decision 0017's timer order;
 * the checking kernel's growth test, every time). */
static __attribute__((noreturn)) void on_own_stack(struct cpu *c, void (*fn)(struct cpu *))
{
    uint64_t sp = (stack_top(c) - sizeof(struct trap_frame)) & ~(uint64_t)15;
    __asm__ volatile("movq %0, %%rsp\n\tcallq *%1" : : "r"(sp), "r"(fn), "D"(c) : "memory");
    __builtin_unreachable();
}

/* A CPU after the first, on its own stack: the same set-up the first had,
 * then into the scheduler with nothing to run yet. */
static __attribute__((noreturn)) void ap_run(struct cpu *c)
{
    paging_init_ap();
    gdt_init_cpu(c->id, stack_top(c));
    idt_load();
    cpu_setup(c, 0);
    apic_init_ap();
    c->lapic_id = apic_id();
    (void)__atomic_fetch_add(&cpus_online, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&smp_running, __ATOMIC_ACQUIRE)) {
        __asm__ volatile("pause");
    }
    lock(c);
    schedule(c);
}

/* Where Limine starts a CPU (on Limine's stack and page tables). */
static void ap_start(struct limine_mp_info *info)
{
    on_own_stack((struct cpu *)(uintptr_t)info->extra_argument, ap_run);
}

#if defined(JOIST_SELFTEST) && JOIST_SELFTEST == 8
/* Self-test 8: a CPU's kernel stack overflows into its guard page. */
static __attribute__((noinline)) uint64_t deeper(volatile uint64_t n)
{
    volatile uint8_t pad[256];
    pad[0] = (uint8_t)n;
    return n == 0 ? pad[0] : deeper(n + 1u) + pad[0]; /* (n never comes back to 0) */
}

static __attribute__((noreturn)) void overflow(struct cpu *c)
{
    (void)c;
    (void)deeper(1);
    kernel_finish(0); /* not reached: that would be the failure */
}

void run_selftest_stack_guard(void)
{
    struct cpu *c = &cpus[0];
    *c = (struct cpu){.id = 0, .cur = JOIST_MAX_THREADS, .cur_space = JOIST_MAX_CSPACES};
    *(struct cpu **)(uintptr_t)&cpu_stack[0][CPU_STACK - 8u] = c;
    if (paging_guard((uint64_t)(uintptr_t)&cpu_stack[0][0]) != KERR_OK) {
        kputs("joist: selftest: could not make the guard page\n");
        kernel_finish(3);
    }
    kputs("joist: selftest: kernel stack overflow\n");
    on_own_stack(c, overflow);
}
#endif

static __attribute__((noreturn)) void bsp_run(struct cpu *c)
{
    __atomic_store_n(&smp_running, 1, __ATOMIC_RELEASE);
    lock(c);
    schedule(c);
}

const char *run_start(struct frame_alloc *fa, uint64_t hhdm,
                      const struct limine_memmap_response *mm,
                      const struct limine_module_response *mods,
                      const struct limine_mp_response *mp)
{
    hhdm_off = hhdm;
    /* The CPUs: this one first, then as many of the others as there is
     * room for. Each gets its record, a stack that leads back to it, and
     * its place in Limine's table to start from. */
    uint32_t found = mp != NULL ? (uint32_t)mp->cpu_count : 1u;
    ncpus = 0;
    for (uint32_t i = 0; i < found + 1u && ncpus < RUN_MAX_CPUS; i++) {
        /* i == 0: the boot CPU, wherever it is in the table; then the rest. */
        const struct limine_mp_info *info = NULL;
        if (mp != NULL) {
            if (i == 0) {
                for (uint32_t j = 0; j < found; j++) {
                    if (mp->cpus[j]->lapic_id == mp->bsp_lapic_id) {
                        info = mp->cpus[j];
                    }
                }
            } else if (mp->cpus[i - 1u]->lapic_id != mp->bsp_lapic_id) {
                info = mp->cpus[i - 1u];
            }
            if (info == NULL) {
                continue;
            }
        } else if (i != 0) {
            break;
        }
        struct cpu *c = &cpus[ncpus];
        *c = (struct cpu){.id = ncpus,
                          .lapic_id = info != NULL ? info->lapic_id : 0,
                          .cur = JOIST_MAX_THREADS,
                          .cur_space = JOIST_MAX_CSPACES,
                          .cur_tls = UINT64_MAX,
                          .fpu_loaded = JOIST_MAX_THREADS,
                          .in_kernel = 1};
        *(struct cpu **)(uintptr_t)&cpu_stack[ncpus][CPU_STACK - 8u] = c;
        ncpus++;
    }
#ifdef RUN_ONE_CPU
    ncpus = 1;
#endif
    /* A guard page under every kernel stack: an overflow faults, and, the
     * fault having no stack to be taken on, becomes a double fault, which
     * arrives on a stack of its own and is reported. (Found needed at step
     * 9, when the checking build overran a stack into the CPU records.)
     * The usable stack is the rest, above it. */
    for (uint32_t i = 0; i < RUN_MAX_CPUS; i++) {
        if (paging_guard((uint64_t)(uintptr_t)&cpu_stack[i][0]) != KERR_OK) {
            return "could not unmap a guard page under a kernel stack";
        }
    }
    for (uint32_t i = 0; i < POOL_FRAMES; i++) {
        if (frame_get(fa, &pool[i]) != KERR_OK) {
            return "out of frames for the page-table pool";
        }
    }
    npool = POOL_FRAMES;

    joist_init(&K);
    K.preempt = RUN_PREEMPT_SLOTS;
    K.hooks = (struct joist_hooks){
        .space_new = hk_space_new, .space_gone = hk_space_gone, .table_new = hk_table_new,
        .table_gone = hk_table_gone, .map = hk_map, .unmap = hk_unmap, .protect = hk_protect,
        .page = hk_page,
        .off_cpu = hk_off_cpu, .copy_msg = hk_copy_msg};
    joist_cspace root;
    if (joist_boot(&K, ROOT_BUDGET, &root) != JOIST_OK) {
        return "the core refused to boot";
    }
    env = (struct abi_env){.k = &K, .space_of = space_of, .out = serial_sink, .ctx = NULL,
                           .machine_counters = machine_counters};
    env.ncpus = ncpus; /* clock's CPU count */
    boot_frames = fa;
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        env.exact[i] = 1; /* until a thread enters by a system call */
    }

    const char *e = give_pool(fa, mm);
    if (e != NULL) {
        return e;
    }
    uint32_t nmods = 0;
    for (uint64_t i = 1; i < mods->module_count && nmods < RUN_FIRST_FREE - RUN_MODULE_FIRST; i++) {
        const struct limine_file *f = mods->modules[i];
        uint64_t pa = (uint64_t)(uintptr_t)f->address - hhdm;
        uint64_t pages = (f->size + VM_PAGE - 1u) / VM_PAGE;
        if (pa % VM_PAGE != 0 ||
            joist_boot_frame(&K, root, RUN_MODULE_FIRST + nmods, pa / VM_PAGE, pages) != JOIST_OK) {
            return "the core refused a boot module's frame";
        }
        nmods++;
    }
    uint64_t entry;
    const struct limine_file *rf = mods->modules[0];
    e = load_root(fa, (const uint8_t *)rf->address, rf->size, &entry);
    if (e != NULL) {
        return e;
    }
    joist_thread t;
    if (joist_thread_create(&K, root, &t) != JOIST_OK) {
        return "no thread for the root task";
    }
    /* Its scheduling context: nothing runs without one (step 5). */
    if (joist_sc_create(&K, root, RUN_ROOT_SC, ROOT_PRIO, ROOT_PERIOD_NS, ROOT_PERIOD_NS) != JOIST_OK ||
        joist__sc_bind_thread(&K, K.cs[root].slot[RUN_ROOT_SC].obj - 1u, t) != JOIST_OK) {
        return "no scheduling context for the root task";
    }
    struct joist_regs *r = &K.th[t].regs;
    r->pc = entry;
    r->sp = USER_LO;
    r->flags = 0x202u;
    r->r[ABI_RDI] = RUN_POOL_FIRST;
    r->r[ABI_RSI] = RUN_POOL_FRAMES;
    r->r[ABI_RDX] = RUN_MODULE_FIRST;
    r->r[ABI_RCX] = nmods;
    r->r[ABI_R8] = RUN_FIRST_FREE;
    r->r[ABI_R9] = ncpus;

    gdt_set_stack(0, stack_top(&cpus[0]));
    cpu_setup(&cpus[0], 1);
    apic_timer_oneshot(); /* from the boot tick to one-shot: armed on every exit */
    cpus[0].lapic_id = apic_id();
    cpus_online = 1;
    /* Start the others (each waits at the gate, smp_running, once set up). */
    if (mp != NULL) {
        for (uint32_t i = 1; i < ncpus; i++) {
            for (uint32_t j = 0; j < found; j++) {
                struct limine_mp_info *info = mp->cpus[j];
                if (info->lapic_id == cpus[i].lapic_id) {
                    info->extra_argument = (uint64_t)(uintptr_t)&cpus[i];
                    __atomic_store_n(&info->goto_address, ap_start, __ATOMIC_SEQ_CST);
                }
            }
        }
        for (uint64_t spin = 0; __atomic_load_n(&cpus_online, __ATOMIC_ACQUIRE) < ncpus; spin++) {
            if (spin > 2000000000ull) {
                return "a CPU didn't start";
            }
            __asm__ volatile("pause");
        }
    }
    kputs("joist: cpus in use: ");
    kputu(ncpus);
    kputs(ncpus > 1 ? " (one kernel lock, decision 0016)\n" : "\n");
    kputs("joist: root task: ");
    kputu((uint64_t)RUN_POOL_FRAMES * RUN_POOL_PAGES * VM_PAGE / (1024ull * 1024ull));
    kputs(" MiB of memory, ");
    kputu(nmods);
    kputs(" module(s); entering it at ");
    kputx(entry);
    kputs("\n");
    (void)t; /* the scheduler finds it */
    K.now = apic_clock_ns();
    on_own_stack(&cpus[0], bsp_run); /* into the scheduler: the root task starts */
}

/* ---- in and out of user mode ---- */

static void save(uint32_t t, const struct trap_frame *tf)
{
    struct joist_regs *r = &K.th[t].regs;
    r->pc = tf->rip;
    r->sp = tf->rsp;
    r->flags = tf->rflags;
    r->r[ABI_RAX] = tf->rax;
    r->r[ABI_RBX] = tf->rbx;
    r->r[ABI_RCX] = tf->rcx;
    r->r[ABI_RDX] = tf->rdx;
    r->r[ABI_RSI] = tf->rsi;
    r->r[ABI_RDI] = tf->rdi;
    r->r[ABI_RBP] = tf->rbp;
    r->r[ABI_R8] = tf->r8;
    r->r[ABI_R9] = tf->r9;
    r->r[ABI_R10] = tf->r10;
    r->r[ABI_R11] = tf->r11;
    r->r[ABI_R12] = tf->r12;
    r->r[ABI_R13] = tf->r13;
    r->r[ABI_R14] = tf->r14;
    r->r[ABI_R15] = tf->r15;
}

static uint64_t fault_kind(uint64_t v)
{
    switch (v) {
    case 14:
        return JOIST_FAULT_PAGE;
    case 13:
        return JOIST_FAULT_GP;
    case 6:
        return JOIST_FAULT_UD;
    case 0:
    case 16:
    case 19:
        return JOIST_FAULT_MATH;
    default:
        return JOIST_FAULT_OTHER;
    }
}

/* Is a fault of thread t going to find a handler (0009), or, for a page
 * fault, a pager (0027)? */
static int has_handler(uint32_t t, uint64_t vector)
{
    return K.th[t].fault_slot != 0 || K.cs[K.th[t].cs].fault_slot != 0 ||
           (vector == 14u && K.cs[K.th[t].cs].pager_slot != 0);
}

/* A page fault's access (JOIST_ACCESS_*) from the x86 error code: bit 0 the
 * page was present, bit 1 a write, bit 4 an instruction fetch (NX). */
static uint64_t pf_access(uint64_t code)
{
    uint64_t a = (code & 0x10u) != 0 ? JOIST_ACCESS_EXEC
                 : (code & 0x2u) != 0 ? JOIST_ACCESS_WRITE
                                      : JOIST_ACCESS_READ;
    return a | ((code & 0x1u) != 0 ? JOIST_ACCESS_PRESENT : 0u);
}

static void fault(uint32_t t, uint64_t vector, uint64_t addr, uint64_t code, uint64_t pc)
{
    int root = K.root == K.th[t].cs + 1u;
    if (root && !has_handler(t, vector)) {
        /* The root task faulted with nobody to tell: the run is over (as in
         * Phase 2, whose self-tests check exactly this report). */
        kputs("joist: root task fault: ");
        kputs(trap_name(vector));
        kputs(" at ");
        kputx(pc);
        if (vector == 14u) {
            kputs(", address ");
            kputx(addr);
        }
        kputs("\n");
        kernel_finish(4);
    }
    /* Whether there is a handler to tell is the core's finding (a slot can
     * be named and hold nothing usable): with none it has destroyed the
     * task, or the root's thread, and that is reported, not silent. */
    uint32_t cs = K.th[t].cs;
    if (joist_fault(&K, t, fault_kind(vector), addr, code, vector == 14u ? pf_access(code) : 0) ==
        JOIST_E_PEER) {
        kputs(root ? "joist: a root task thread" : "joist: task ");
        if (!root) {
            kputu(cs);
        }
        kputs(" faulted (");
        kputs(trap_name(vector));
        kputs(" at ");
        kputx(pc);
        kputs(") with no handler: destroyed\n");
    }
}

/* The clock only goes forward, whichever CPU reads it. */
static void clock_now(void)
{
    uint64_t now = apic_clock_ns();
    if (now > K.now) {
        K.now = now;
    }
}

/* This CPU's timer fired: it was set for timer_due, so at least that much
 * time has passed, whatever the TSC says. Under KVM in KVM the TSC was
 * seen to stand still while the timer's interrupts went on (Phase 5 step
 * 8), and every timed wait then waited for ever; this keeps the clock
 * reaching each deadline the timer was set for. (A timer that fires a
 * little early moves the clock as little ahead.) */
static void timer_fired(struct cpu *c)
{
    /* Only if this arming has run out. An earlier arming's interrupt can
     * still be pending when the timer is set again (it expired while the
     * kernel ran with interrupts off; writing the count doesn't take it
     * back): taken after the new arming, it would move the clock to a
     * deadline that hasn't come, and every wait up to it would end early
     * (faultinj seed 7, the checking kernel on 4 CPUs: the P53 hand-off,
     * 2026-11-15). The new arming is still counting then. */
    if (apic_timer_left() != 0) {
        return;
    }
    uint64_t due = c->timer_due;
    c->timer_due = JOIST_FOREVER;
    if (due != JOIST_FOREVER && due > K.now) {
        K.now = due;
    }
}

/* The timer set for `next` (not JOIST_FOREVER), from the later of the
 * TSC's clock and the kernel's: with the TSC behind (timer_fired moved
 * the clock on), from the TSC it would be set too far ahead. */
static void timer_set(struct cpu *c, uint64_t next)
{
    uint64_t now = apic_clock_ns();
    if (now < K.now) {
        now = K.now;
    }
    /* A wait past the counter's reach fires at its limit: the clock may
     * move only that far then. */
    c->timer_due = now + apic_timer_arm(next > now ? next - now : 1);
    if (c->timer_due > next) {
        c->timer_due = next;
    }
}

/* After anything that may have changed who should run where (the core
 * says so: K.resched), or a choice made while other CPUs' interrupts were
 * still on their way (this CPU may have taken a thread one of them was
 * sent for): the core says which CPUs to interrupt, one for each thread
 * that should now run, idle CPUs first, lowest first (decision 0018), and
 * each is interrupted once. */
static void poke_others(const struct cpu *me)
{
    uint32_t inflight = 0;
    for (uint32_t i = 0; i < ncpus; i++) {
        inflight |= (uint32_t)(cpus[i].poked != 0) << i;
    }
    if (!K.resched && inflight == 0) {
        return;
    }
    K.resched = 0;
    uint32_t mask = joist_sched_pokes(&K, me->id, inflight, ncpus);
    TR(TR_POKE, me->id, me->cur, mask, inflight);
    for (uint32_t i = 0; i < ncpus; i++) {
        struct cpu *o = &cpus[i];
        if ((mask >> i & 1u) != 0) {
            o->poked = 1;
            apic_send_ipi(o->lapic_id, APIC_IPI_RESCHED);
        }
    }
}

#ifdef RUN_TRACE
static void tr_dump(void);
static void tr_snapshot(const struct cpu *c);
#endif

/* Nothing for this CPU to run: sleep until the next event the core names
 * (a deadline, a new period) or another CPU's interrupt, with the lock
 * released. If nothing will ever happen (no event, no destruction pending,
 * every other CPU idle too), no thread can ever run again, which is
 * reported, not hidden. Returns with a thread chosen. */
static uint32_t idle(struct cpu *c)
{
    c->cur = JOIST_MAX_THREADS;
    for (;;) {
        joist_thread t;
        clock_now();
        if (__atomic_exchange_n(&c->timer_hit, 0, __ATOMIC_ACQ_REL)) {
            timer_fired(c);
        }
        LS_TIME_V(c, LS_TICK, joist_tick(&K, 0)); /* deadlines that have passed */
        K.resched = 1;     /* and periods that have begun */
        if (LS_TIME(c, LS_PICK, joist_sched_pick_on(&K, c->id, &t)) == JOIST_OK) {
            return t;
        }
        if (joist_destruction_pending(&K)) {
            (void)joist_continue(&K, RUN_PREEMPT_SLOTS); /* a piece; then look again */
            continue;
        }
        LS_TIME_V(c, LS_POKE, poke_others(c));
        uint64_t next = LS_TIME(c, LS_NEXT, joist_sched_next_event(&K, JOIST_MAX_THREADS));
        if (next == JOIST_FOREVER) {
            int alone = 1;
            for (uint32_t i = 0; i < ncpus; i++) {
                alone &= cpus[i].cur == JOIST_MAX_THREADS;
            }
            if (alone) {
                kputs("joist: no thread can ever run again (every thread waits forever): stopping\n");
                kernel_finish(6);
            }
            apic_timer_disarm(); /* another CPU's interrupt will wake this one */
            c->timer_due = JOIST_FOREVER;
        } else {
            timer_set(c, next);
        }
        c->armed_for = 0;
#ifdef RUN_TRACE
        if ((RUN_TRACE_STALL == 1 || RUN_TRACE_STALL == 2) && tr_armed && !tr_snapped && K.now > tr_last_busy &&
            K.now - tr_last_busy > RUN_TRACE_STALL_NS) {
            tr_snapped = 1;
            tr_snapshot(c);
            if (RUN_TRACE_STALL == 1) {
                tr_dump();
                kernel_finish(5);
            }
        }
#endif
        LS_KIND(c, LS_IDLE);
        unlock();
        /* (a: what is left to destroy, as JOIST_TR_DRAIN's b; read without
         * the lock, for the trace only) */
        TR(TR_IDLE, c->id, JOIST_MAX_THREADS,
           K.npending | (uint64_t)K.regions_dying << 16 | (uint64_t)K.frames_dying << 32,
           next == JOIST_FOREVER ? UINT64_MAX : next - K.now);
        __asm__ volatile("sti; hlt; cli" : : : "memory");
        TR(TR_WAKE, c->id, JOIST_MAX_THREADS, 0, 0);
        lock(c);
        c->poked = 0;
    }
}

/* Destruction left pending (a task's capability table is swept a piece at
 * a time): every kernel entry does one piece and no more, so it always
 * ends, and nothing (an interrupt's wake-up least of all) is held up by
 * more than a piece. Whoever wants it done sooner calls `continue`, a piece
 * a call, on its own time; idle does the rest.
 *
 * (Not: go on for as long as the thread that entered still runs. An
 * interrupt that lands on a high-priority thread would then have the whole
 * cascade swept in that thread's name. The destruction test found it.) */
static void sweep_pending(void)
{
    if (joist_destruction_pending(&K)) {
        (void)joist_continue(&K, RUN_PREEMPT_SLOTS);
    }
}

/* Set this CPU's one-shot timer for `next` (JOIST_FOREVER: off). */
static void arm_timer(struct cpu *c, uint64_t next)
{
    TR(TR_TIMER, c->id, c->cur, 0, next == JOIST_FOREVER ? UINT64_MAX : next);
#ifdef RUN_LOCK_STATS
    uint64_t ls_t0 = ls_tsc();
#endif
    if (next == JOIST_FOREVER) {
        apic_timer_disarm();
        c->timer_due = JOIST_FOREVER;
    } else {
        timer_set(c, next);
    }
    c->armed_for = next;
#ifdef RUN_LOCK_STATS
    ls_scan(c->id, LS_TIMER, ls_t0);
#endif
}

/* Run thread t: its pending call's outputs, its space, its TLS base, and a
 * frame from its record, entered with iretq. */
#ifdef RUN_TRACE
static void tr_hex(uint64_t v)
{
    static const char d[] = "0123456789abcdef";
    char b[17];
    int n = 0;
    do {
        b[n++] = d[v & 15u];
        v >>= 4;
    } while (v != 0);
    char o[18];
    int k = 0;
    while (n > 0) {
        o[k++] = b[--n];
    }
    o[k] = '\0';
    kputs(o);
}
/* The ring, oldest first: "TR tsc kind cpu thread a b" in hex, then each
 * live thread's space, state and the priority it runs at. */
static void tr_dump(void)
{
    uint64_t n = tr_n;
    uint64_t from = n > RUN_TRACE_N ? n - RUN_TRACE_N : 0;
    if (n - from > RUN_TRACE_DUMP) {
        from = n - RUN_TRACE_DUMP;
    }
    kputs("joist: trace begins (");
    kputu(n - from);
    kputs(" records of ");
    kputu(n);
    kputs(")\n");
    for (uint64_t i = from; i < n; i++) {
        const struct tr_rec *r = &tr_ring[i % RUN_TRACE_N];
        kputs("TR ");
        tr_hex(r->tsc);
        kputs(" ");
        tr_hex(r->kind_cpu >> 8);
        kputs(" ");
        tr_hex(r->kind_cpu & 0xffu);
        kputs(" ");
        tr_hex(r->t);
        kputs(" ");
        tr_hex(r->a);
        kputs(" ");
        tr_hex(r->b);
        kputs("\n");
    }
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        const struct joist_thread_rec *r = &K.th[t];
        if (r->state == JOIST_T_FREE) {
            continue;
        }
        kputs("TT ");
        kputu(t);
        kputs(" space ");
        kputu(r->cs);
        kputs(" state ");
        kputu(r->state);
        kputs(" prio ");
        kputu(r->run_sc != 0 ? K.obj[r->run_sc - 1u].prio : 0);
        kputs(" pc ");
        tr_hex(r->regs.pc);
        kputs("\n");
    }
    kputs("joist: trace ends\n");
}

static void tr_field(const char *name, uint64_t v)
{
    kputs(name);
    kputu(v);
}

/* The state at a stall (hand-off p7-trace), under the lock: "TS" lines.
 * The clock and what is left to destroy; each CPU; each thread with what it
 * waits on, what it runs on and where the scheduler has it; each dying
 * space and region; and each no-senders account of an endpoint bound to a
 * notification, with every capability it counts (the task's space and the
 * slot): who holds a port's last senders. */
/* A word of a space's memory, by its tables (the state printer only: a
 * waiting thread's stack, for the return addresses on it). 0 if unmapped. */
static int tr_user_word(uint32_t space, uint64_t va, uint64_t *out)
{
    uint64_t e = vspace[space].root;
    for (int level = 3; level >= 0; level--) {
        const uint64_t *tab = to_ptr(NULL, e & 0x000ffffffffff000ull);
        e = tab[(va >> (12 + 9 * level)) & 511u];
        if ((e & 1u) == 0) {
            return 0;
        }
        if (level > 0 && (e & 0x80u) != 0) { /* a large page */
            uint64_t mask = (1ull << (12 + 9 * level)) - 1u;
            *out = *(const uint64_t *)to_ptr(NULL, (e & 0x000ffffffffff000ull & ~mask) + (va & mask & ~7ull));
            return 1;
        }
    }
    *out = *(const uint64_t *)to_ptr(NULL, (e & 0x000ffffffffff000ull) + (va & 0xff8u));
    return 1;
}
#ifndef RUN_TRACE_STACK_WORDS
#define RUN_TRACE_STACK_WORDS 96u
#endif

static void tr_snapshot(const struct cpu *me)
{
    kputs("joist: stall: state begins (seen by CPU ");
    kputu(me->id);
    tr_field("; now ", K.now);
    tr_field(", last line written at ", tr_last_busy);
    tr_field(", tsc ", tr_tsc());
    tr_field("; resched ", K.resched);
    tr_field(", spaces dying ", K.npending);
    tr_field(", regions dying ", K.regions_dying);
    tr_field(", frames dying ", K.frames_dying);
    tr_field(", queues held ", K.rq_hold);
    tr_field(", noted ", K.rq_npend);
    kputs(")\n");
    for (uint32_t i = 0; i < ncpus; i++) {
        tr_field("TS cpu ", i);
        tr_field(" cur ", cpus[i].cur);
        tr_field(" core's ", K.on_cpu[i]);
        tr_field(" poked ", cpus[i].poked);
        tr_field(" in_kernel ", cpus[i].in_kernel);
        tr_field(" armed_for ", cpus[i].armed_for);
        tr_field(" timer_due ", cpus[i].timer_due);
        tr_field(" space ", cpus[i].cur_space);
        kputs("\n");
    }
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        const struct joist_thread_rec *r = &K.th[t];
        if (r->state == JOIST_T_FREE) {
            continue;
        }
        tr_field("TS thread ", t);
        tr_field(" space ", r->cs);
        tr_field(" state ", r->state);
        tr_field(" stopped ", r->stopped);
        tr_field(" ep ", r->ep);
        tr_field(" deadline ", r->deadline == JOIST_FOREVER ? 0 : r->deadline);
        tr_field(" reply_to ", r->reply_to);
        tr_field(" faulting ", r->faulting);
        tr_field(" sc ", r->sc);
        tr_field(" run_sc ", r->run_sc);
        tr_field(" from ", r->sc_from);
        tr_field(" to ", r->sc_to);
        tr_field(" fb ", r->fb_sc);
        if (r->run_sc != 0) {
            const struct joist_object *sc = &K.obj[r->run_sc - 1u];
            tr_field(" prio ", sc->prio);
            tr_field(" left ", sc->remaining);
            tr_field(" refill ", sc->refill_at);
        }
        tr_field(" cpu ", r->cpu);
        tr_field(" home ", r->home);
        tr_field(" rq ", r->rq_on);
        tr_field(" dirty ", r->rq_dirty);
        tr_field(" seq ", r->ready_seq);
        kputs(" pc ");
        tr_hex(r->regs.pc);
        kputs(" sp ");
        tr_hex(r->regs.sp);
        kputs(" bp ");
        tr_hex(r->regs.r[ABI_RBP]);
        kputs("\n");
        /* A waiting thread of a program (not the root's, not mm's): the
         * words on its stack that may be return addresses are read from
         * the log with the program's symbols. */
        if (r->cs > 1u && r->state != JOIST_T_RUNNING && vspace[r->cs].root != 0) {
            tr_field("TS stack ", t);
            kputs(":");
            for (uint32_t w = 0; w < RUN_TRACE_STACK_WORDS; w++) {
                uint64_t v;
                if (!tr_user_word(r->cs, (r->regs.sp & ~7ull) + 8u * w, &v)) {
                    break;
                }
                kputs(" ");
                tr_hex(v);
            }
            kputs("\n");
        }
    }
    for (uint32_t s = 0; s < JOIST_MAX_CSPACES; s++) {
        const struct joist_cspace_state *st = &K.cs[s];
        if (!st->live) {
            continue;
        }
        tr_field("TS space ", s);
        tr_field(" parent ", st->parent);
        tr_field(" dying ", st->dying);
        tr_field(" sweep ", st->sweep);
        tr_field(" task_obj ", st->task_obj);
        kputs("\n");
    }
    for (uint32_t i = 0; i < JOIST_MAX_REGIONS; i++) {
        const struct joist_region *r = &K.reg[i];
        if (r->live && r->dying) {
            tr_field("TS region ", i);
            tr_field(" space ", r->space);
            tr_field(" obj ", r->obj);
            tr_field(" tables ", r->tables);
            tr_field(" swept ", r->tsweep);
            kputs("\n");
        }
    }
    for (uint32_t j = 0; j < JOIST_MAX_BADGE_ACCTS; j++) {
        const struct joist_badge_acct *a = &K.acct[j];
        if (a->obj == 0 || K.obj[a->obj - 1u].ns_notif == 0) {
            continue;
        }
        tr_field("TS account ", j);
        tr_field(" endpoint ", a->obj - 1u);
        tr_field(" badge ", a->badge);
        tr_field(" senders ", a->send_caps);
        tr_field(" fired ", a->fired);
        tr_field(" notification ", K.obj[a->obj - 1u].ns_notif - 1u);
        kputs(" held by");
        for (uint32_t s = 0; s < JOIST_MAX_CSPACES && !a->fired; s++) {
            if (!K.cs[s].live) {
                continue;
            }
            for (uint32_t i = 0; i < JOIST_CSPACE_SLOTS; i++) {
                const struct joist_cap *leaf = joist__leaf_slots_c(&K, s, i / JOIST_CNODE_LEAF);
                if (leaf == NULL) {
                    i += JOIST_CNODE_LEAF - 1u;
                    continue;
                }
                const struct joist_cap *cap = &leaf[i % JOIST_CNODE_LEAF];
                if (cap->obj == a->obj && cap->type == JOIST_OBJ_ENDPOINT && cap->badge == a->badge &&
                    (cap->rights & JOIST_R_SEND) != 0) {
                    tr_field(" ", s);
                    tr_field(":", i);
                }
            }
        }
        kputs("\n");
    }
    kputs("joist: stall: state ends\n");
}
#endif

static __attribute__((noreturn)) void enter(struct cpu *c, uint32_t t, int handed)
{
    abi_complete(&env, t);
    /* The one-shot timer: the next thing that changes who should run.
     * The thread is charged from the last kernel entry (K.now), not from
     * here: the kernel's time between an entry and the exit that follows
     * is paid for by the thread that exit resumes, so no time is free and
     * a thread that only makes system calls still spends its budget. */
    /* (After a direct switch the timer stays as it is: the core has
     * vouched that the next event is no earlier than the one it is set
     * for. At worst it fires early, and the next exit sets it right.) */
    uint64_t next = handed ? c->armed_for : LS_TIME(c, LS_NEXT, joist_sched_next_event(&K, t));
    /* Only when the moment comes sooner (0017's amendment of 2026-12-01),
     * or once the timer has fired or idle has used it (armed_for 0): a
     * timer write is the dearest thing on this path (about 34 000 cycles
     * under KVM in KVM, Phase 6), and a moment that moves later keeps the
     * earlier arming. That arming then fires early, which costs one entry
     * that finds nothing due and sets it right; the direct switch's
     * promise (the next event no earlier than the timer) still holds,
     * since the timer is never later than the next event. Without it,
     * every switch between threads on two contexts (mm's helper and a
     * glibc server's thread, each on its own) moved the moment to the
     * running context's budget end and back, a write each way. (0 builds
     * the old rule, a write at every change, for comparison.) Written
     * here, under the lock, only in the old order; normally after the
     * unlock, below (RUN_LOCK_TIMER_OUT). */
    int rearm = RUN_LAZY_TIMER ? c->armed_for == 0 || next < c->armed_for : next != c->armed_for;
    if (!RUN_LOCK_TIMER_OUT && rearm) {
        arm_timer(c, next);
    }
    c->resumed_at = K.now;
    struct joist_regs *r = &K.th[t].regs;
    uint32_t s = K.th[t].cs;
    if (s != c->cur_space || c->stale[s]) {
        LS_TIME_V(c, LS_CR3, space_switch(c, s));
    }
    /* The TLS base: written only when it changes (the write is slow, and
     * a thread can't change it behind the kernel's back: FSGSBASE is off). */
    uint64_t tls = JOIST_USER_ADDR(r->tls) ? r->tls : 0; /* thread_set_tls's rule (core.h) */
    if (tls != c->cur_tls) {
        wrmsr(MSR_FS_BASE, tls);
        c->cur_tls = tls;
    }
    struct trap_frame *tf = (struct trap_frame *)(uintptr_t)(stack_top(c) - sizeof *tf);
    tf->rip = r->pc;
    tf->cs = GDT_UCODE | 3u;
    tf->rflags = (r->flags & USER_FLAGS) | 0x202u;
    tf->rsp = r->sp;
    tf->ss = GDT_UDATA | 3u;
    tf->vector = 0;
    tf->error = 0;
    tf->rax = r->r[ABI_RAX];
    tf->rbx = r->r[ABI_RBX];
    tf->rcx = r->r[ABI_RCX];
    tf->rdx = r->r[ABI_RDX];
    tf->rsi = r->r[ABI_RSI];
    tf->rdi = r->r[ABI_RDI];
    tf->rbp = r->r[ABI_RBP];
    tf->r8 = r->r[ABI_R8];
    tf->r9 = r->r[ABI_R9];
    tf->r10 = r->r[ABI_R10];
    tf->r11 = r->r[ABI_R11];
    tf->r12 = r->r[ABI_R12];
    tf->r13 = r->r[ABI_R13];
    tf->r14 = r->r[ABI_R14];
    tf->r15 = r->r[ABI_R15];
    if (env.fresh[t]) {
        env.fresh[t] = 0;
        fpu_state[t] = fpu_initial;
        fpu_cpu[t] = 0;
    }
    if (c->fpu_loaded != t || fpu_cpu[t] != c->id + 1u) {
        fpu_load(t);
        c->fpu_loaded = t;
        fpu_cpu[t] = (uint8_t)(c->id + 1u);
    }
    c->cur = t;
#ifdef RUN_CHECK_INVARIANTS
    /* A test build: the core's whole state checked before every exit to
     * user mode, under the lock. Whatever two CPUs could do to it between
     * them shows here, at the first exit after. */
    {
        static char why[160];
        if (joist_check_invariants(&K, why, sizeof why) != 0) {
            kputs("joist: INVARIANT VIOLATED on CPU ");
            kputu(c->id);
            kputs(": ");
            kputs(why);
            kputs("\n");
            kernel_finish(2);
        }
        for (uint32_t i = 0; i < ncpus; i++) {
            /* And the kernel's own record of who is where agrees with the
             * core's (a CPU with nothing may still be marked: it has yet
             * to choose). */
            if (cpus[i].cur < JOIST_MAX_THREADS && K.on_cpu[i] != cpus[i].cur + 1u) {
                kputs("joist: INVARIANT VIOLATED: CPU ");
                kputu(i);
                kputs(" runs thread ");
                kputu(cpus[i].cur);
                kputs(", and the core has ");
                kputu(K.on_cpu[i]);
                kputs(" (a thread plus one) there; seen from CPU ");
                kputu(c->id);
                kputs(", in the kernel: ");
                kputu(cpus[i].in_kernel);
                kputs("\n");
                for (uint32_t j = 0; j < ncpus; j++) {
                    kputs("  CPU ");
                    kputu(j);
                    kputs(": runs ");
                    kputu(cpus[j].cur);
                    kputs(", core has ");
                    kputu(K.on_cpu[j]);
                    kputs(", in kernel ");
                    kputu(cpus[j].in_kernel);
                    kputs("\n");
                }
                kputs("  entering thread ");
                kputu(t);
                kputs(handed ? " by the direct switch\n" : " by the scheduler\n");
                kernel_finish(2);
            }
        }
    }
#endif
    int quick = RUN_SYSRET && !env.exact[t];
    /* Out of the kernel: said while the lock is still held (hk_off_cpu
     * relies on that), then the lock goes, and nothing shared is touched
     * after it. */
    TR(TR_EXIT, c->id, t, (uint64_t)handed | (uint64_t)rearm << 1 | (uint64_t)K.th[t].cs << 8,
       next == JOIST_FOREVER ? UINT64_MAX : next - K.now);
    __atomic_store_n(&c->in_kernel, 0, __ATOMIC_RELEASE);
    LS_KIND(c, handed ? LS_FAST : LS_SLOW);
    unlock();
    if (RUN_LOCK_TIMER_OUT && rearm) {
        arm_timer(c, next);
    }
    if (quick) {
        resume_user_sysret(tf); /* it came in by `syscall`: out by sysretq */
    }
    resume_user(tf);
}

#ifdef RUN_LOCK_STATS
/* The lock study's system call (above, RUN_LOCK_STATS); under the lock. */
static void ls_put(const char *what, uint64_t v)
{
    kputs(what);
    kputu(v);
}

static uint64_t ls_quantile(const uint32_t *h, uint64_t n, uint64_t part, uint64_t of)
{
    uint64_t want = n * part / of;
    want = want == 0 ? 1 : want;
    uint64_t seen = 0;
    for (unsigned i = 0; i <= LS_BUCKETS; i++) {
        seen += h[i];
        if (seen >= want) {
            return (i + 1u) * LS_WIDTH;
        }
    }
    return 0;
}

static uint32_t ls_hold_all[LS_BUCKETS + 1u];
static uint32_t ls_wait_all[LS_BUCKETS + 1u];

static void ls_op(uint64_t op, uint64_t from, uint64_t to)
{
    if (op == 0) {
        for (uint32_t i = 0; i < ncpus; i++) {
            struct lstat *s = &lstats[i];
            uint64_t asked = s->asked;
            uint64_t got = s->got;
            uint32_t kind = s->kind;
            __builtin_memset(s, 0, sizeof *s);
            s->asked = asked;
            s->got = got;
            s->kind = kind;
        }
        ls_from = from;
        ls_to = to;
        return;
    }
    uint64_t now = ls_tsc();
    uint64_t end = now < ls_to ? now : ls_to;
    uint64_t span = end > ls_from ? end - ls_from : 0;
    ls_to = now < ls_to ? now : ls_to; /* closed */
    uint64_t n = 0;
    for (unsigned b = 0; b <= LS_BUCKETS; b++) {
        ls_hold_all[b] = 0;
        ls_wait_all[b] = 0;
    }
    ls_put("lockstats: window ", span);
    ls_put(" tsc counts, cpus ", ncpus);
    ls_put(", lock ", RUN_LOCK_MCS ? 1u : 0u);
    kputs(RUN_LOCK_MCS ? " (mcs)\n" : " (ticket)\n");
    for (uint32_t i = 0; i < ncpus; i++) {
        struct lstat *s = &lstats[i];
        ls_put("lockstats: cpu ", i);
        ls_put(" acq ", s->n);
        ls_put(" wait ", s->wait);
        ls_put(" hold ", s->hold);
        ls_put(" hold_p50 ", ls_quantile(s->hold_hist, s->n, 1, 2));
        ls_put(" hold_p99 ", ls_quantile(s->hold_hist, s->n, 99, 100));
        ls_put(" wait_p50 ", ls_quantile(s->wait_hist, s->n, 1, 2));
        ls_put(" wait_p99 ", ls_quantile(s->wait_hist, s->n, 99, 100));
        for (unsigned k = 0; k < LS_KINDS; k++) {
            kputs(" ");
            kputs(ls_kind_name[k]);
            ls_put(" ", s->kn[k]);
            ls_put("/", s->khold[k]);
        }
        for (unsigned k = 0; k < LS_SCANS; k++) {
            kputs(" ");
            kputs(ls_scan_name[k]);
            ls_put(" ", s->sn[k]);
            ls_put("/", s->st[k]);
        }
        kputs("\n");
        n += s->n;
        for (unsigned b = 0; b <= LS_BUCKETS; b++) {
            ls_hold_all[b] += s->hold_hist[b];
            ls_wait_all[b] += s->wait_hist[b];
        }
    }
    ls_put("lockstats: all acq ", n);
    ls_put(" hold_p50 ", ls_quantile(ls_hold_all, n, 1, 2));
    ls_put(" hold_p99 ", ls_quantile(ls_hold_all, n, 99, 100));
    ls_put(" wait_p50 ", ls_quantile(ls_wait_all, n, 1, 2));
    ls_put(" wait_p99 ", ls_quantile(ls_wait_all, n, 99, 100));
    ls_put(" (bucket ", LS_WIDTH);
    kputs(" tsc counts)\n");
}
#endif

void run_user_trap(struct trap_frame *tf)
{
    struct cpu *c = this_cpu();
    /* In the kernel, with the user's registers where another CPU can find
     * them: before anything else, and before the lock. (c->cur is this
     * CPU's to change until in_kernel says so: hk_off_cpu waits for it.) */
    if (c->cur < JOIST_MAX_THREADS) {
        fpu_save(c->cur);
    }
    c->frame = tf;
    __atomic_store_n(&c->in_kernel, 1, __ATOMIC_RELEASE);
    cpu_sync(c);
    lock(c);
    c->poked = 0;
    uint32_t t = c->cur; /* JOIST_MAX_THREADS: taken off this CPU meanwhile (hk_off_cpu) */
    TR(TR_ENTRY, c->id, t, tf->vector,
       tf->vector == SYSCALL_VECTOR ? tf->rax | tf->rdi << 16 : tf->vector < 32u ? tf->rip : 0);
    /* Time first: the core's clock, and what the thread that ran used. */
    clock_now();
    if (tf->vector == APIC_TIMER_VECTOR) {
        timer_fired(c);
    }
    if (t < JOIST_MAX_THREADS) {
        joist_sched_charge(&K, t, K.now - c->resumed_at);
        c->resumed_at = K.now;
    }
    uint64_t v = tf->vector;
    if (v == APIC_TIMER_VECTOR) {
        apic_timer_interrupt(); /* count it, and EOI */
        c->armed_for = 0;
        LS_TIME_V(c, LS_TICK, joist_tick(&K, 0)); /* deadlines that have passed wake their threads */
        K.resched = 1;     /* and a period that has begun may be anyone's */
    } else if (v == APIC_IPI_RESCHED || v == APIC_IPI_SYNC) {
        apic_eoi(); /* being here is the whole of it */
    }
#ifdef RUN_TRACE
    /* (the stall detector: the last line written) */
    if (v == SYSCALL_VECTOR && tf->rax == ABI_DEBUG_WRITE) {
        tr_last_busy = K.now;
    }
#endif
    if (t < JOIST_MAX_THREADS && K.th[t].state != JOIST_T_FREE) {
        save(t, tf);
        env.exact[t] = v != SYSCALL_VECTOR; /* an interrupt or a fault: every register counts */
        if (v == SYSCALL_VECTOR) {
            /* What the core's direct switch takes for granted about the
             * caller, checked here before the call changes anything: it
             * was the scheduler's choice (every thread the kernel resumes
             * is), nothing has come due since (the clock hasn't reached
             * what the timer is set for), and no destruction is pending
             * (every entry owes that a piece, below). */
#ifdef RUN_LOCK_STATS
            if (K.th[t].regs.r[ABI_RAX] == RUN_LS_SYSCALL) {
                ls_op(K.th[t].regs.r[ABI_RDI], K.th[t].regs.r[ABI_RSI], K.th[t].regs.r[ABI_RDX]);
            }
#endif
            int may_hand = RUN_FAST_PATH && !joist_destruction_pending(&K) && c->armed_for != 0 &&
                           K.now < c->armed_for;
            /* The run queues are held for the call and settled after the
             * choice (joist_sched_hold): a thread handed this CPU below
             * never goes on a queue and off it again. */
            joist_sched_hold(&K);
#ifdef RUN_TRACE
            int tr_wrote = K.th[t].regs.r[ABI_RAX] == ABI_DEBUG_WRITE;
#endif
            int outcome = LS_TIME(c, LS_SYS, abi_syscall(&env, t));
#ifdef RUN_TRACE
            if ((RUN_TRACE_STALL == 3 || RUN_TRACE_STALL == 4) && tr_still) {
                kputs("\n");
                tr_snapshot(c);
                tr_dump();
                kernel_finish(5);
            }
            if (RUN_TRACE_STALL == 2 && tr_snapped && tr_wrote) {
                kputs("\njoist: stall: a line written after it; the ring follows\n");
                tr_dump();
                kernel_finish(5);
            }
#endif
            if (env.finished) {
#ifdef RUN_TRACE
                /* (looking for a stall: the ring only if one was seen; its
                 * printing takes minutes under KVM in KVM) */
                if (RUN_TRACE_STALL == 0 || tr_snapped) { /* (3 ends above) */
                    tr_dump();
                }
#endif
                kputs("joist: root task exited with code ");
                kputu(env.exit_code);
                kputs(" (timer ticks so far: ");
                kputu(apic_ticks());
                kputs(")\n");
                kernel_finish(env.exit_code == 0 ? 0 : 3);
            }
            (void)outcome;
            if (may_hand && env.handover < JOIST_MAX_THREADS && !joist_destruction_pending(&K) &&
                K.th[env.handover].regs.pc < USER_TOP) {
                /* The fast path: no scheduler, no timer. The other thread
                 * takes this CPU in the caller's place, so no other CPU's
                 * choice has changed either. */
                joist_sched_on(&K, c->id, env.handover);
                joist_sched_settle(&K);
                K.resched = 0;
                enter(c, env.handover, 1);
            }
            joist_sched_settle(&K);
            if (may_hand && !joist_destruction_pending(&K) && c->cur == t && K.th[t].regs.pc < USER_TOP &&
                joist_sched_stays(&K, c->id, t)) {
                /* The same thread goes on: the core says the scheduler
                 * would choose it again and change nothing, no CPU need
                 * choose again, and so the call made nothing that could
                 * bring the next event sooner. (What other CPUs made since this one set its
                 * timer is theirs: each sets its own for the next event
                 * anywhere when it leaves, as after a direct switch.) So
                 * no scheduler, no timer: a call that changes
                 * nothing (a refused one, a signal nobody waits for) holds
                 * the lock for its own work only (decision 0017's
                 * measurements: the scheduler was 43 % of such a hold). */
                enter(c, t, 1);
            }
        } else if (v < 32u) {
            fault(t, v, v == 14u ? read_cr2() : 0, tf->error, tf->rip);
        }
        /* (Other vectors: an interrupt; dealt with above.) */
    }
    sweep_pending();
    schedule(c);
}

/* Choose and run: the end of every kernel entry but the fast path's. */
static __attribute__((noreturn)) void schedule(struct cpu *c)
{
    for (;;) {
        /* Who runs is the core's decision, every time (step 5). */
        joist_thread t;
        if (LS_TIME(c, LS_PICK, joist_sched_pick_on(&K, c->id, &t)) != JOIST_OK) {
            t = idle(c);
        }
        /* The way out goes to a user-half address only: an address past it
         * would fault in the kernel (Phase 2's sysret hazard, kept). */
        if (K.th[t].regs.pc >= USER_TOP) {
            if (K.root == K.th[t].cs + 1u && !has_handler(t, 13u)) {
                kputs("joist: root task refused: syscall returning to non-canonical ");
                kputx(K.th[t].regs.pc);
                kputs("\n");
                kernel_finish(3);
            }
            fault(t, 13u, 0, 0, K.th[t].regs.pc);
            continue;
        }
        LS_TIME_V(c, LS_POKE, poke_others(c)); /* this CPU has chosen; who else should? */
        enter(c, t, 0);
    }
}

void run_kernel_irq(uint64_t vector)
{
    if (!__atomic_load_n(&smp_running, __ATOMIC_ACQUIRE)) {
        apic_timer_interrupt(); /* the boot's own ticks */
        return;
    }
    /* A sleeping CPU's interrupt: nothing shared is touched here (the lock
     * isn't held); the sleeper looks at everything when it has it. */
    struct cpu *c = this_cpu();
    if (vector == APIC_TIMER_VECTOR) {
        apic_timer_interrupt();
        c->armed_for = 0;
        TR(TR_IRQ, c->id, JOIST_MAX_THREADS, vector, 0);
        __atomic_store_n(&c->timer_hit, 1, __ATOMIC_RELEASE);
    } else {
        apic_eoi();
        cpu_sync(c);
    }
}
