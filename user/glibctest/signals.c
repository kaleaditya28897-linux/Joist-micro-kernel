/* SPDX-License-Identifier: GPL-3.0-only */
/* signals.c - "glibctest signals" (Phase 7 step 5; docs/phase7-plan.md,
 * step 5's design, item 6): POSIX signals as glibc's Hurd code delivers
 * them on Joist (sysdeps/joist/hurdsig.c and its neighbours), in a program
 * that has a process port (glibcroot built with GT_FS, GT_PROC and
 * GT_SIGV: stubfs, procstub started as "procstub 2", and this image once
 * more as "glibctest sigvictim", procstub's second process). Every check
 * reports "signals: <what> ok" (or FAILED) through the kernel's debug
 * write, the last "signals: all ok"; then the program ends itself by
 * SIGTERM's default action, and the root says its exit status (15).
 *
 *  1. raise; kill of itself, of its process group, of nobody (ESRCH); signal
 *     and sigaction (SA_SIGINFO: si_signo, si_code; the old action; the
 *     mask inside a handler, sa_mask, SA_NODEFER, SA_RESETHAND; SIG_IGN);
 *     a handler interrupted by another signal's.
 *  2. sigprocmask and sigpending: a blocked signal waits, and is
 *     delivered before the unblocking call returns; pthread_sigmask.
 *  3. sigsuspend, pause, sigwaitinfo, sigtimedwait (a signal; its
 *     timeout, after which the mask and the pending set are as before).
 *  4. pthread_kill to a thread waiting on a semaphore, on a mutex, in a
 *     sleep, and in an RPC to a slow server: one that can't be
 *     interrupted (the handler runs when it returns, its answer whole);
 *     an interruptible one without SA_RESTART (EINTR, the server told by
 *     interrupt_operation) and with it (sent again: the server sees it
 *     twice, the caller sees success); a server deaf to
 *     interrupt_operation (the Call aborted after the Hurd's timeout).
 *  5. a handler that writes to a file while the thread it interrupted
 *     held glibc's names lock: a thread kept on purpose inside a Joist
 *     critical section, which is what the lock's holder is in (the handler
 *     waits for its end and runs then, before anything else); and the
 *     lock itself by chance, many times (a thread making port and file
 *     calls in a loop, signalled all the while).
 *     And threads that start and end: two threads make and join threads
 *     without pause, each new thread signalled at once (pthread_kill: its
 *     handler runs on it before it ends), while the process is signalled
 *     300 times (kill: the one thread with the signal unblocked handles
 *     each).
 *  6. real faults: SIGSEGV from an unmapped address (SEGV_MAPERR), from a
 *     write to a read-only page (SEGV_ACCERR), from a jump to an unmapped
 *     address, each with si_addr; a handler that mends the page and
 *     returns (the instruction runs again); SIGBUS from a file's mapping
 *     past its end; SIGFPE from a division (FPE_INTDIV); SIGILL; SIGTRAP
 *     (the handler returns past the breakpoint).
 *  7. faults the program recovers from by itself (the work's item 3): a
 *     signal preemptor (hurd_catch_signal, hurd_safe_copyin,
 *     hurd_safe_copyout, hurd_safe_memset) over an unmapped address, a
 *     read-only page and a file's mapping past its end (pager_memcpy's
 *     case), with a SIGSEGV handler installed that must not run.
 *  8. setitimer (ITIMER_REAL, an interval; getitimer; stopped) and alarm.
 *  9. the FPU: a thread's sixteen XMM registers, MXCSR, the x87 control
 *     word and an x87 register are as they were after a handler that
 *     overwrote them all ran in its place, many times.
 * 10. the message port's routines refuse a caller without the task's or
 *     the auth port (EPERM), a signal number out of range (EINVAL), and
 *     a message that isn't one of theirs (a forged fault: MIG_BAD_ID).
 *     procstub trusts no argument either: bad pids, process groups,
 *     signal numbers, wait statuses and flags, a routine it doesn't
 *     serve, a port of its that is no process, and messages that aren't
 *     the stubs' are each refused, the process's record as it was.
 * 11. kill between processes (step 6, its design's item 6; step 5 had it
 *     EPERM but for SIGCONT): SIGUSR2 and SIGTERM to the other by its
 *     pid and by the group reach its handlers, its SIGUSR1 this one's.
 *     SIGSTOP and SIGCONT: this program stops itself (every thread: a
 *     spinning one sees the gap) and the other process continues it (its
 *     SIGCONT handler runs); the other stops itself (procstub's mark; its
 *     file stops changing) and this one continues it.
 * 12. default actions: the other process ends by a fault with SIGSEGV at
 *     its default (the root: "the second client ended, exit status 11";
 *     procstub's mark; kill of it then ESRCH); this one by SIGTERM at the
 *     end.
 *
 * "glibctest sigvictim" is the other process: it writes a count to a file
 * every few milliseconds and does what this one asks through another
 * file. "glibctest sigbomb" (alone, no second process): a handler on an
 * alternate stack that isn't there; the signal thread's own fault writing
 * the frame is caught (sysdeps/joist/hurdfault.c's fault thread) and the
 * program ends by SIGILL, as the Hurd's does (exit status 4).
 * "glibctest sigdeaf": the case of the server deaf to interrupt_operation
 * alone, 10 times (the one that failed once, unexplained; 10: the root
 * waits a minute for the program).
 * "glibctest sigbench" measures: raise, kill of itself, a fault to its
 * handler and back. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/msg.h>
#include <hurd/process.h>
#include <hurd/signal.h>
#include <hurd/sigpreempt.h>
#include <mach.h>
#include <mach/mig_errors.h>
#include <pthread.h>
#include <semaphore.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "joist_mig.h"
#include "joist-intr.h"
#include "joist-state.h"

int signals_mode(const char *mode);
void gt_say(const char *s);

/* glibc's Joist runtime (sysdeps/joist, GLIBC_PRIVATE). */
extern int __joist_mig_call(uint32_t port, struct joist_mig_msg *m);
extern int __joist_mig_intr_call(uint32_t port, struct joist_mig_msg *m);
extern int __joist_mig_receive(mach_port_t name, struct joist_mig_msg *in, uint64_t timeout);
extern int __joist_mig_reply_receive(struct joist_mig_msg *out, mach_port_t name, struct joist_mig_msg *in,
                                     uint64_t timeout);
extern void *__joist_ports_lock(void);
extern void __joist_ports_unlock(void);

#define FOREVER UINT64_MAX
#define PG 4096u

static int failed;
/* (A check's line: 320 bytes, so that the longest says its "ok" or
 * "FAILED" whole; at 240 the step 6 text of procstub's refusals was cut
 * there, and the selftest's pattern never matched.) */
static volatile unsigned long progress; /* checks and notes so far (the watchdog's) */

static void check(int ok, const char *what)
{
    __atomic_add_fetch(&progress, 1, __ATOMIC_RELAXED);
    char line[320];
    (void)snprintf(line, sizeof line, "signals: %s %s\n", what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

static void note(const char *what, long a, long b)
{
    __atomic_add_fetch(&progress, 1, __ATOMIC_RELAXED);
    char line[320];
    (void)snprintf(line, sizeof line, "signals: (%s: %ld, %ld)\n", what, a, b);
    gt_say(line);
}

/* ---- a watchdog: where every thread is when nothing moves ---- */


static void say_hex(const char *what, unsigned long a, unsigned long b)
{
    char line[320];
    (void)snprintf(line, sizeof line, "signals: (stuck: %s: %#lx, %#lx)\n", what, a, b);
    gt_say(line);
}

static void note_hex(const char *what, unsigned long a, unsigned long b)
{
    char line[320];
    (void)snprintf(line, sizeof line, "signals: (%s: %#lx, %#lx)\n", what, a, b);
    gt_say(line);
}

static void dump_one(thread_t kt, const struct hurd_sigstate *ss, const char *what)
{
    struct joist_regs j;
    memset(&j, 0, sizeof j);
    (void)thread_suspend(kt);
    int r = joist_regs_read(kt, &j);
    say_hex(what, kt, (unsigned long)r);
    say_hex("  pc, sp", j.pc, j.sp);
    say_hex("  state word, rax", j.r[JR_STATE], j.r[JR_RAX]);
    if (ss != NULL) {
        say_hex("  blocked, pending", (unsigned long)ss->blocked, (unsigned long)ss->pending);
    }
    if (r == 0 && j.tls != 0) {
        /* Its record, by its TCB, where this thread's own is in its. */
        uintptr_t mytcb;
        __asm__("movq %%fs:0, %0" : "=r"(mytcb));
        uintptr_t off = (uintptr_t)__joist_pthread_record(pthread_self(), NULL) - mytcb;
        const struct joist_thread *rec = (const struct joist_thread *)(j.tls + off);
        say_hex("  crit, crit_pending", rec->crit, rec->crit_pending);
        say_hex("  in_ipc, in_wait", rec->in_ipc, rec->in_wait);
        say_hex("  intr_port, call_port", rec->intr_port, rec->call_port);
    }
    /* What looks like return addresses on its stack, as far as the end of
     * the page its stack pointer is in (no further: nothing here may
     * fault, the signal thread may be what is stuck). */
    if (r == 0 && j.sp >= 0x10000u && (j.sp & 7u) == 0) {
        const uint64_t *w = (const uint64_t *)j.sp;
        const uint64_t *end = (const uint64_t *)((j.sp | 0xfffu) + 1u);
        int shown = 0;
        for (int k = 0; w + k < end && shown < 24; k++) {
            if (w[k] >= 0x400000u && w[k] < 0x580000u) {
                say_hex("  stack word index, text address", (unsigned long)k, w[k]);
                shown++;
            }
        }
    }
    (void)thread_resume(kt);
}

static void dump_threads(void)
{
    /* Without the siglock (whoever holds it may be what is stuck): the
     * list is read as it is. Each thread stopped, read, resumed. */
    extern struct hurd_sigstate *_hurd_sigstates;
    extern thread_t _hurd_msgport_thread;
    thread_t me = mach_thread_self();
    int n = 0;
    say_hex("the process's pending, 0", (unsigned long)_hurd_global_sigstate->pending, 0);
    dump_one(_hurd_msgport_thread, NULL, "THE SIGNAL THREAD, its name and read's result");
    for (struct hurd_sigstate *ss = _hurd_sigstates; ss != NULL && n < 24; ss = ss->next, n++) {
        thread_t kt = ss->thread;
        if (kt == me || kt == _hurd_msgport_thread || !MACH_PORT_VALID(kt)) {
            continue;
        }
        dump_one(kt, ss, "a thread, its name and read's result");
    }
}

/* A diagnostic build of glibc (the hand-off's scripts/diagbuild.sh; no
 * build of the tree's) keeps the last events of the signal states: said
 * with a dump, oldest first. */
struct joist_sig_diag_ev {
    unsigned int k, name;
    unsigned long a, b;
};
extern struct joist_sig_diag_ev __joist_sig_diag[1024] __attribute__((weak));
extern unsigned int __joist_sig_diag_n __attribute__((weak));

static void dump_diag(void)
{
    if (&__joist_sig_diag_n == NULL) {
        return;
    }
    extern unsigned int __joist_diag_names_owner __attribute__((weak));
    extern unsigned long __joist_diag_names_pc __attribute__((weak));
    if (&__joist_diag_names_owner != NULL) {
        say_hex("the names lock's holder, where it took it", __joist_diag_names_owner, __joist_diag_names_pc);
    }
    unsigned int n = __joist_sig_diag_n;
    unsigned int from = n > 150 ? n - 150 : 0;
    for (unsigned int i = from; i < n; i++) {
        const struct joist_sig_diag_ev *e = &__joist_sig_diag[i & 1023u];
        char line[160];
        (void)snprintf(line, sizeof line, "signals: (ev %u: k %u name %#x a %#lx b %#lx)\n", i, e->k, e->name, e->a, e->b);
        gt_say(line);
    }
}

static void *watchdog(void *arg)
{
    (void)arg;
    sigset_t all;
    sigfillset(&all);
    (void)pthread_sigmask(SIG_BLOCK, &all, NULL);
    unsigned long seen = progress;
    int still = 0, dumped = 0;
    for (;;) {
        struct timespec t = {1, 0};
        (void)nanosleep(&t, NULL);
        if (progress != seen) {
            seen = progress;
            still = 0;
            continue;
        }
        if (++still >= 25 && dumped < 2) {
            gt_say("signals: (stuck: no check for 25 s; every thread's place follows)\n");
            dump_threads();
            dump_diag();
            dumped++;
            still = 0;
        }
    }
    return NULL;
}

static uint64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* All of it slept, whatever signals come. */
static void sleep_ms(int ms)
{
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) != 0) {
    }
}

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

/* ---- the handlers' record ---- */

static volatile int h_count, h_sig, h_code, h_blocked_self, h_blocked_other, h_has_uc;
static volatile uintptr_t h_addr;
static pthread_t h_thread;

static void h_plain(int s)
{
    h_sig = s;
    h_thread = pthread_self();
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

static void h_info(int s, siginfo_t *si, void *uc)
{
    sigset_t now;
    h_sig = s;
    h_code = si != NULL ? si->si_code : -999;
    h_addr = si != NULL ? (uintptr_t)si->si_addr : 0;
    h_has_uc = uc != NULL && si != NULL && si->si_signo == s;
    h_thread = pthread_self();
    sigemptyset(&now);
    (void)sigprocmask(SIG_BLOCK, NULL, &now);
    h_blocked_self = sigismember(&now, s);
    h_blocked_other = sigismember(&now, SIGWINCH);
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

static int act(int sig, void (*fn)(int, siginfo_t *, void *), int flags)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fn;
    sa.sa_flags = SA_SIGINFO | flags;
    sigemptyset(&sa.sa_mask);
    return sigaction(sig, &sa, NULL);
}

static void reset(void)
{
    h_count = 0;
    h_sig = 0;
    h_code = -1;
    h_addr = 1;
    h_blocked_self = -1;
    h_blocked_other = -1;
    h_has_uc = 0;
    memset(&h_thread, 0, sizeof h_thread);
}

static pid_t other_pid; /* the second process's, or 0 */

/* ---- 1. raise, kill, sigaction ---- */

static volatile int nest_inner_in_outer, nest_outer;
static void h_inner(int s)
{
    (void)s;
    nest_inner_in_outer = nest_outer == 1;
}
static void h_outer(int s)
{
    (void)s;
    nest_outer = 1;
    raise(SIGUSR2); /* not blocked in here: its handler runs before this goes on */
    nest_outer = nest_inner_in_outer ? 2 : 3;
}

/* The itimer thread's start (p7-exec4; sysdeps/joist/setitimer.c). The
 * thread is one of glibc's own, not a receiver of the process's signals.
 * Until 2026-12-25 it was made a receiver, as every thread is, and took
 * the mark off its signal state itself when it started; the signal thread,
 * looking at that state for a signal that came just then, took the global
 * state's lock by the mark and did not release it, the mark being gone:
 * the next thing to need that lock waited for ever. Here signals are sent
 * to the process while the first setitimer of the program starts the
 * thread. They are blocked in every thread meanwhile, so each stays the
 * process's and the signal thread looks at every thread's state for it
 * (an unblocked one is given to a thread at once, and no other state is
 * looked at). By chance the two rarely meet; a build of glibc with
 * JOIST_SIG_TEST_PAUSE makes them meet every time. Run first: the program
 * has had no timer yet. */
static volatile int ts_stop;
static volatile int ts_sent;
static void *ts_sender(void *arg)
{
    (void)arg;
    while (!__atomic_load_n(&ts_stop, __ATOMIC_SEQ_CST)) {
        if (kill(getpid(), SIGUSR1) == 0) {
            __atomic_add_fetch(&ts_sent, 1, __ATOMIC_SEQ_CST);
        }
        struct timespec t = {0, 500000};
        (void)nanosleep(&t, NULL);
    }
    return NULL;
}

static void test_timer_start(void)
{
    reset();
    sighandler_t old = signal(SIGUSR1, h_plain);
    sigset_t one, was;
    (void)sigemptyset(&one);
    (void)sigaddset(&one, SIGUSR1);
    int rm = pthread_sigmask(SIG_BLOCK, &one, &was); /* the sender and the itimer thread inherit it */
    pthread_t th;
    int rc = pthread_create(&th, NULL, ts_sender, NULL);
    while (rc == 0 && __atomic_load_n(&ts_sent, __ATOMIC_SEQ_CST) < 2) {
        (void)sched_yield();
    }
    struct itimerval far = {{0, 0}, {30, 0}}, off = {{0, 0}, {0, 0}};
    int r1 = setitimer(ITIMER_REAL, &far, NULL); /* the thread starts */
    int at_start = ts_sent;
    while (rc == 0 && __atomic_load_n(&ts_sent, __ATOMIC_SEQ_CST) < at_start + 2) {
        (void)sched_yield();
    }
    int r2 = setitimer(ITIMER_REAL, &off, NULL);
    __atomic_store_n(&ts_stop, 1, __ATOMIC_SEQ_CST);
    int rj = rc == 0 ? pthread_join(th, NULL) : -1;
    /* The global state's lock is free: each of these takes it. The
     * signals sent are one pending signal, taken when it is unblocked. */
    int held = h_count;
    int ru = pthread_sigmask(SIG_SETMASK, &was, NULL);
    int before = h_count;
    int r3 = raise(SIGUSR1);
    int taken = h_count == before + 1;
    sighandler_t mine = signal(SIGUSR1, SIG_DFL);
    check(old == SIG_DFL && rm == 0 && rc == 0 && r1 == 0 && r2 == 0 && rj == 0 && ru == 0 && r3 == 0 && taken &&
              mine == h_plain && held == 0 && before == 1 && ts_sent >= 4,
          "signals to the process while the itimer thread starts: setitimer returns, the signals are taken, and one more after");
}

static void test_basic(void)
{
    pthread_t me = pthread_self();
    reset();
    sighandler_t old = signal(SIGUSR1, h_plain);
    int r = raise(SIGUSR1);
    check(old == SIG_DFL && r == 0 && h_count == 1 && h_sig == SIGUSR1 && pthread_equal(h_thread, me),
          "raise: the handler ran before raise returned, on the raising thread");
    r = raise(SIGUSR1);
    check(r == 0 && h_count == 2, "raise again: signal's handler stays installed");

    reset();
    check(act(SIGUSR2, h_info, 0) == 0 && kill(getpid(), SIGUSR2) == 0 && h_count == 1 && h_sig == SIGUSR2 &&
              h_code == SI_USER && h_has_uc && pthread_equal(h_thread, me),
          "kill of itself (the message port from procstub): SA_SIGINFO's handler ran before kill returned, si_signo, si_code SI_USER");
    check(h_blocked_self == 1 && h_blocked_other == 0, "the signal itself is blocked inside its handler, another isn't");
    sigset_t now;
    sigemptyset(&now);
    (void)sigprocmask(SIG_BLOCK, NULL, &now);
    check(!sigismember(&now, SIGUSR2), "and not after it");

    /* (SIGWINCH: its default is to ignore it, so the other process, in
     * this group and reached too since step 6, goes on whether or not it
     * has its handlers yet: test_other's SIGUSR2 checks that it is
     * reached.) */
    reset();
    (void)act(SIGWINCH, h_info, 0);
    r = kill(0, SIGWINCH);
    check(r == 0 && h_count == 1 && h_sig == SIGWINCH, "kill of its process group (proc_getpgrppids) reaches it");
    (void)signal(SIGWINCH, SIG_DFL);
    errno = 0;
    check(kill(getpid(), 0) == 0 && kill(999, SIGUSR2) == -1 && errno == ESRCH && h_count == 1,
          "kill with signal 0: 0; of a pid nobody has: ESRCH");
    errno = 0;
    r = kill(getpid(), 1000);
    check(r == -1 && errno == EINVAL, "kill with a signal number out of range: EINVAL");
    /* (Another process: test_other, step 6's item 6.) */

    /* sa_mask, SA_NODEFER, the old action. */
    struct sigaction sa, osa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = h_info;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGWINCH);
    reset();
    check(sigaction(SIGUSR2, &sa, &osa) == 0 && osa.sa_sigaction == h_info && (osa.sa_flags & SA_SIGINFO) && raise(SIGUSR2) == 0 &&
              h_count == 1 && h_blocked_self == 0 && h_blocked_other == 1,
          "sigaction: the old action; SA_NODEFER leaves the signal unblocked in its handler, sa_mask's is blocked");
    (void)sigprocmask(SIG_BLOCK, NULL, &now);
    check(!sigismember(&now, SIGWINCH), "sa_mask's signal is unblocked after the handler");

    /* SA_RESETHAND, SIG_IGN. */
    reset();
    check(act(SIGUSR2, h_info, SA_RESETHAND) == 0 && raise(SIGUSR2) == 0 && h_count == 1 && sigaction(SIGUSR2, NULL, &osa) == 0 &&
              osa.sa_handler == SIG_DFL,
          "SA_RESETHAND: the action is the default after one delivery");
    reset();
    check(signal(SIGUSR2, SIG_IGN) == SIG_DFL && raise(SIGUSR2) == 0 && kill(getpid(), SIGUSR2) == 0 && h_count == 0,
          "SIG_IGN: raise and kill do nothing");
    /* SIGCHLD and SIGWINCH do nothing by default. */
    check(signal(SIGCHLD, SIG_DFL) != SIG_ERR && raise(SIGCHLD) == 0 && raise(SIGWINCH) == 0 && raise(SIGURG) == 0,
          "default actions that ignore (SIGCHLD, SIGWINCH, SIGURG): the program goes on");
    /* SIGKILL and SIGSTOP can't be caught or blocked. */
    errno = 0;
    int e1 = signal(SIGKILL, h_plain) == SIG_ERR && errno == EINVAL;
    errno = 0;
    int e2 = signal(SIGSTOP, h_plain) == SIG_ERR && errno == EINVAL;
    sigset_t all;
    sigfillset(&all);
    (void)sigprocmask(SIG_SETMASK, &all, NULL);
    (void)sigprocmask(SIG_SETMASK, NULL, &now);
    int e3 = !sigismember(&now, SIGKILL) && !sigismember(&now, SIGSTOP) && sigismember(&now, SIGUSR1);
    sigemptyset(&all);
    (void)sigprocmask(SIG_SETMASK, &all, NULL);
    check(e1 && e2 && e3, "SIGKILL and SIGSTOP are neither caught nor blocked");

    /* A handler interrupted by another signal's. */
    nest_outer = 0;
    nest_inner_in_outer = 0;
    (void)signal(SIGUSR1, h_outer);
    (void)signal(SIGUSR2, h_inner);
    check(raise(SIGUSR1) == 0 && nest_outer == 2, "a handler raises another signal: its handler runs inside the first");
    (void)signal(SIGUSR1, h_plain);
    (void)signal(SIGUSR2, SIG_DFL);
}

/* ---- 2. sigprocmask ---- */

static void *ender(void *arg)
{
    return arg;
}

static void *pauser(void *arg)
{
    __atomic_store_n((volatile int *)arg, 1, __ATOMIC_SEQ_CST);
    for (;;) {
        (void)pause();
    }
    return NULL;
}

static void test_mask(void)
{
    sigset_t set, old, pend;
    reset();
    (void)signal(SIGUSR1, h_plain);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    int r = sigprocmask(SIG_BLOCK, &set, &old);
    int r2 = raise(SIGUSR1);
    int r3 = raise(SIGUSR1); /* a second one of the same is the same one pending */
    sigemptyset(&pend);
    int r4 = sigpending(&pend);
    check(r == 0 && r2 == 0 && r3 == 0 && r4 == 0 && !sigismember(&old, SIGUSR1) && h_count == 0 && sigismember(&pend, SIGUSR1) &&
              !sigismember(&pend, SIGUSR2),
          "sigprocmask: a blocked signal is pending, not delivered");
    r = sigprocmask(SIG_UNBLOCK, &set, NULL);
    check(r == 0 && h_count == 1, "unblocked: delivered (once) before sigprocmask returned");
    sigemptyset(&pend);
    (void)sigpending(&pend);
    check(!sigismember(&pend, SIGUSR1), "and no longer pending");
    /* The process's: two of the same are one too. */
    reset();
    r = sigprocmask(SIG_BLOCK, &set, NULL);
    r2 = kill(getpid(), SIGUSR1);
    r3 = kill(getpid(), SIGUSR1);
    sigemptyset(&pend);
    r4 = sigpending(&pend);
    int held = h_count == 0 && sigismember(&pend, SIGUSR1);
    int r5 = sigprocmask(SIG_UNBLOCK, &set, NULL);
    check(r == 0 && r2 == 0 && r3 == 0 && r4 == 0 && held && r5 == 0 && h_count == 1,
          "two of a blocked signal sent to the process: pending, then delivered once at the unblocking");
    /* One the thread's and one the process's are two: the Hurd keeps the
     * two pending sets apart (as Linux does), and each is delivered. */
    reset();
    r = sigprocmask(SIG_BLOCK, &set, NULL);
    r2 = raise(SIGUSR1);
    r3 = kill(getpid(), SIGUSR1);
    held = h_count == 0;
    r5 = sigprocmask(SIG_UNBLOCK, &set, NULL);
    int at_return = h_count;
    sigemptyset(&pend);
    (void)sigpending(&pend);
    check(r == 0 && r2 == 0 && r3 == 0 && held && r5 == 0 && at_return == 2 && !sigismember(&pend, SIGUSR1),
          "one sent to the thread and one to the process, blocked: both delivered before the unblocking returned");
    note("handler runs at the unblocking's return, 0", at_return, 0);
    /* raise with the signal blocked here and another thread waiting in
     * pause with it unblocked (glibc's tst-pthread-raise-blocked-self):
     * raise's signal is the raising thread's, so nobody's handler runs
     * until it unblocks, and then its own does. */
    reset();
    static volatile int pz_ready;
    pthread_t pz;
    pz_ready = 0;
    int pzmade = pthread_create(&pz, NULL, pauser, (void *)&pz_ready) == 0;
    (void)wait_for(&pz_ready, 2000);
    sleep_ms(20);
    sigset_t every;
    sigfillset(&every);
    (void)pthread_sigmask(SIG_BLOCK, &every, &old);
    r2 = raise(SIGUSR1);
    sleep_ms(50);
    int early = h_count;
    int early_here = early && pthread_equal(h_thread, pthread_self());
    (void)pthread_sigmask(SIG_SETMASK, &old, NULL);
    int late = h_count, late_here = pthread_equal(h_thread, pthread_self());
    check(pzmade && r2 == 0 && early == 0 && late == 1 && late_here,
          "raise of a signal blocked by the raising thread, another thread in pause: pending for it alone, its own handler at the unblocking");
    note("handler runs while blocked (on the raising thread), after", early * 10 + early_here, late * 10 + late_here);
    if (pzmade) {
        (void)pthread_cancel(pz);
        (void)pthread_join(pz, NULL);
    }
    /* The same as glibc's test has it: a thread ended and not yet
     * joined, the pausing thread just made (no time given it), the mask
     * taken off by SIG_UNBLOCK. */
    reset();
    pthread_t dummy, pz2;
    pz_ready = 0;
    int made2 = pthread_create(&dummy, NULL, ender, NULL) == 0 && pthread_create(&pz2, NULL, pauser, (void *)&pz_ready) == 0;
    (void)wait_for(&pz_ready, 2000);
    (void)pthread_sigmask(SIG_BLOCK, &every, NULL);
    r2 = raise(SIGUSR1);
    early = h_count;
    early_here = early && pthread_equal(h_thread, pthread_self());
    usleep(50 * 1000);
    int mid = h_count;
    (void)pthread_sigmask(SIG_UNBLOCK, &every, NULL);
    late = h_count;
    late_here = pthread_equal(h_thread, pthread_self());
    check(made2 && r2 == 0 && early == 0 && mid == 0 && late == 1 && late_here,
          "the same with a thread ended and not joined, and the pausing thread only just made");
    note("handler runs at raise's return (on the raising thread), 50 ms later", early * 10 + early_here, mid);
    note("handler runs after the unblocking, on the raising thread", late, late_here);
    if (made2) {
        (void)pthread_cancel(pz2);
        (void)pthread_join(pz2, NULL);
        (void)pthread_join(dummy, NULL);
    }
    /* SIG_SETMASK back to the old one delivers too; pthread_sigmask is
     * the thread's. */
    reset();
    r = pthread_sigmask(SIG_BLOCK, &set, &old);
    r2 = raise(SIGUSR1);
    int before = h_count;
    r3 = pthread_sigmask(SIG_SETMASK, &old, NULL);
    check(r == 0 && r2 == 0 && before == 0 && r3 == 0 && h_count == 1, "pthread_sigmask: blocked, then SIG_SETMASK delivers");
}

/* ---- 3. sigsuspend, pause, sigwaitinfo, sigtimedwait ---- */

struct later {
    int ms, sig;
    pthread_t to; /* pthread_kill to it, or (to_process) kill of the process */
    int to_process;
    int r;
};

static void *later_run(void *arg)
{
    struct later *l = arg;
    sigset_t all;
    sigfillset(&all);
    (void)pthread_sigmask(SIG_BLOCK, &all, NULL);
    sleep_ms(l->ms);
    l->r = l->to_process ? kill(getpid(), l->sig) : pthread_kill(l->to, l->sig);
    return NULL;
}

static void test_wait(void)
{
    sigset_t set, none, now;
    pthread_t th;
    reset();
    (void)signal(SIGUSR1, h_plain);
    (void)signal(SIGUSR2, h_plain);
    sigemptyset(&none);
    sigemptyset(&set);
    sigaddset(&set, SIGUSR1);
    sigaddset(&set, SIGUSR2);
    (void)sigprocmask(SIG_BLOCK, &set, NULL);

    struct later l = {.ms = 60, .sig = SIGUSR1, .to_process = 1, .r = -1};
    pthread_create(&th, NULL, later_run, &l);
    uint64_t t0 = now_ns();
    errno = 0;
    int r = sigsuspend(&none);
    int e = errno;
    uint64_t dt = (now_ns() - t0) / 1000000u;
    pthread_join(th, NULL);
    (void)sigprocmask(SIG_BLOCK, NULL, &now);
    check(r == -1 && e == EINTR && h_count == 1 && h_sig == SIGUSR1 && l.r == 0 && dt >= 50 && dt < 5000 && sigismember(&now, SIGUSR1),
          "sigsuspend: waits for another thread's kill, the handler runs, EINTR, the mask is the old one after");

    /* One already pending: sigsuspend takes it at once. */
    reset();
    (void)raise(SIGUSR2);
    int pended = h_count == 0;
    errno = 0;
    r = sigsuspend(&none);
    check(pended && r == -1 && errno == EINTR && h_count == 1 && h_sig == SIGUSR2, "sigsuspend with a signal pending: delivered at once");

    /* sigwaitinfo: the signal is taken, no handler runs. */
    reset();
    struct later l2 = {.ms = 40, .sig = SIGUSR2, .to_process = 1, .r = -1};
    pthread_create(&th, NULL, later_run, &l2);
    siginfo_t si;
    memset(&si, 0, sizeof si);
    sigset_t two;
    sigemptyset(&two);
    sigaddset(&two, SIGUSR2);
    r = sigwaitinfo(&two, &si);
    pthread_join(th, NULL);
    check(r == SIGUSR2 && si.si_signo == SIGUSR2 && h_count == 0 && l2.r == 0, "sigwaitinfo: the signal taken, its handler not run");
    int sg = 0;
    (void)raise(SIGUSR2);
    r = sigwait(&two, &sg);
    check(r == 0 && sg == SIGUSR2 && h_count == 0, "sigwait of a pending signal");

    /* sigtimedwait's timeout; nothing is left changed after it. */
    struct timespec ts = {0, 80 * 1000000L};
    t0 = now_ns();
    errno = 0;
    r = sigtimedwait(&two, &si, &ts);
    e = errno;
    dt = (now_ns() - t0) / 1000000u;
    check(r == -1 && e == EAGAIN && dt >= 79 && dt < 3000, "sigtimedwait: no signal, EAGAIN after its time");
    note("its result, ms", r, (long)dt);
    note("its errno", e, 0);
    reset();
    (void)raise(SIGUSR2);
    sigset_t pend;
    sigemptyset(&pend);
    (void)sigpending(&pend);
    (void)sigprocmask(SIG_BLOCK, NULL, &now);
    check(h_count == 0 && sigismember(&pend, SIGUSR2) && sigismember(&now, SIGUSR2) && sigismember(&now, SIGUSR1),
          "after the timeout a blocked signal is still blocked and stays pending");
    ts.tv_nsec = 0;
    r = sigtimedwait(&two, &si, &ts); /* a zero timeout takes the pending one */
    check(r == SIGUSR2 && h_count == 0, "sigtimedwait with no time takes the pending one");

    /* A timeout too long to add to the clock is no limit: the signal sent
     * 60 ms later is what ends the wait. (The two values: nanoseconds
     * that pass 2^64 by themselves, and with the clock's.) */
    static const time_t huge[2] = {(time_t)INT64_MAX, (time_t)18446744073ll};
    int long_ok = 1;
    long long_r = 0, long_ms = 0;
    for (int i = 0; i < 2; i++) {
        reset();
        struct later l4 = {.ms = 60, .sig = SIGUSR2, .to_process = 1, .r = -1};
        pthread_create(&th, NULL, later_run, &l4);
        ts.tv_sec = huge[i];
        ts.tv_nsec = 999999999;
        t0 = now_ns();
        errno = 0;
        r = sigtimedwait(&two, &si, &ts);
        e = errno;
        dt = (now_ns() - t0) / 1000000u;
        pthread_join(th, NULL);
        if (r != SIGUSR2) {
            /* (The signal is pending now, or soon: taken, for what follows.) */
            struct timespec z = {2, 0};
            (void)sigtimedwait(&two, NULL, &z);
        }
        if (!(r == SIGUSR2 && dt >= 50 && dt < 5000 && h_count == 0 && l4.r == 0)) {
            if (long_ok) {
                long_r = r == -1 ? -e : r;
                long_ms = (long)dt;
            }
            long_ok = 0;
        }
    }
    check(long_ok, "sigtimedwait with a timeout of 2^63-1 s and of 18446744073 s: waits for the signal sent 60 ms later, no EAGAIN at once");
    if (!long_ok) {
        note("the first that went wrong: its result (minus its errno), ms", long_r, long_ms);
    }
    /* A timeout that is no time: EINVAL, at once. */
    static const struct timespec nots[3] = {{0, 1000000000L}, {0, -1}, {-1, 0}};
    int inval = 0;
    t0 = now_ns();
    for (int i = 0; i < 3; i++) {
        errno = 0;
        r = sigtimedwait(&two, &si, &nots[i]);
        inval += r == -1 && errno == EINVAL;
    }
    dt = (now_ns() - t0) / 1000000u;
    check(inval == 3 && dt < 500, "sigtimedwait with tv_nsec of 1000000000, of -1, and tv_sec of -1: EINVAL, at once");
    note("of the three EINVAL, ms", inval, (long)dt);
    ts.tv_sec = 0;

    /* pause, with the signals unblocked. */
    (void)sigprocmask(SIG_UNBLOCK, &set, NULL);
    reset();
    struct later l3 = {.ms = 40, .sig = SIGUSR1, .to = pthread_self(), .r = -1};
    pthread_create(&th, NULL, later_run, &l3);
    errno = 0;
    r = pause();
    e = errno;
    pthread_join(th, NULL);
    check(r == -1 && e == EINTR && h_count == 1 && l3.r == 0, "pause: ended by pthread_kill's signal, EINTR");
}

/* ---- 1b. a kill's sender (Phase 7 step 9's follow-up) ---- */

/* kill's code carries the sender's pid (sysdeps/joist/kill.c,
 * joist-sigcode.h): si_pid in a handler's siginfo_t and in
 * sigwaitinfo's, delivered at once, kept while pending, and for any
 * signal's number (SIGCHLD's too, whose codes from procstub mean a
 * child). A signal that no kill sent names nobody: raise and
 * pthread_kill (-1, as on the Hurd). */
static volatile int s_n, s_code;
static volatile pid_t s_pid;
static void h_sender(int s, siginfo_t *si, void *uc)
{
    (void)s;
    (void)uc;
    s_pid = si->si_pid;
    s_code = si->si_code;
    __atomic_add_fetch(&s_n, 1, __ATOMIC_SEQ_CST);
}

static void s_reset(void)
{
    s_n = 0;
    s_code = -99;
    s_pid = 0;
}

/* A preemptor for SI_USER's code alone (the signal thread calls it): the
 * signal is counted and ignored. */
static volatile int s_preempted;
static volatile long s_preempt_code;
static sighandler_t s_preempt(struct hurd_signal_preemptor *pe, struct hurd_sigstate *ss, int *signo,
                              struct hurd_signal_detail *detail)
{
    (void)pe;
    (void)ss;
    (void)signo;
    s_preempt_code = detail->exc_subcode;
    __atomic_add_fetch(&s_preempted, 1, __ATOMIC_SEQ_CST);
    return SIG_IGN;
}

static void test_sender(void)
{
    pid_t me = getpid();
    sigset_t two, was;
    sigemptyset(&two);
    sigaddset(&two, SIGUSR2);
    s_reset();
    int r = act(SIGUSR2, h_sender, 0) == 0 && kill(me, SIGUSR2) == 0;
    int now = r && s_n == 1 && s_code == SI_USER && s_pid == me;
    check(now, "kill of itself: si_pid is the sender's process ID (its own), si_code SI_USER");
    if (!now) {
        note("kill of itself: si_pid, its pid", (long)s_pid, (long)me);
        note("kill of itself: si_code, handlers run", s_code, s_n);
    }

    /* Blocked and pending, then let in: the same. */
    s_reset();
    (void)sigprocmask(SIG_BLOCK, &two, &was);
    r = kill(me, SIGUSR2) == 0 && s_n == 0;
    (void)sigprocmask(SIG_SETMASK, &was, NULL);
    int kept = r && s_n == 1 && s_code == SI_USER && s_pid == me;
    /* Pending and taken by sigwaitinfo; and waited for by sigtimedwait,
     * sent 40 ms later by another thread. */
    siginfo_t si;
    memset(&si, 0, sizeof si);
    s_reset();
    (void)sigprocmask(SIG_BLOCK, &two, &was);
    r = kill(me, SIGUSR2) == 0 && sigwaitinfo(&two, &si) == SIGUSR2;
    int pend = r && s_n == 0 && si.si_signo == SIGUSR2 && si.si_code == SI_USER && si.si_pid == me;
    pthread_t th;
    struct later l = {.ms = 40, .sig = SIGUSR2, .to_process = 1, .r = -1};
    struct timespec ts = {.tv_sec = 5, .tv_nsec = 0};
    siginfo_t si2;
    memset(&si2, 0, sizeof si2);
    (void)pthread_create(&th, NULL, later_run, &l);
    r = sigtimedwait(&two, &si2, &ts);
    (void)pthread_join(th, NULL);
    int waited = r == SIGUSR2 && l.r == 0 && s_n == 0 && si2.si_code == SI_USER && si2.si_pid == me;
    (void)sigprocmask(SIG_SETMASK, &was, NULL);
    check(kept && pend && waited,
          "the sender kept while the signal is pending, and given by sigwaitinfo (pending) and sigtimedwait (waited for)");
    if (!(kept && pend && waited)) {
        note("kept, pending", kept, pend);
        note("waited for; its si_pid", waited, (long)si2.si_pid);
    }

    /* SIGCHLD sent by kill is a kill's: its sender, SI_USER (not read as
     * procstub's code of a child). */
    s_reset();
    r = act(SIGCHLD, h_sender, 0) == 0 && kill(me, SIGCHLD) == 0;
    int chld = r && s_n == 1 && s_code == SI_USER && s_pid == me;
    (void)signal(SIGCHLD, SIG_DFL);
    check(chld, "SIGCHLD sent by kill: si_pid the sender, si_code SI_USER");
    if (!chld) {
        note("SIGCHLD by kill: si_pid, si_code", (long)s_pid, s_code);
    }

    /* What matches a signal's code against a range sees SI_USER, as
     * before the sender was in the code: a preemptor for code 0 alone
     * takes a kill's signal, and the handler doesn't run. */
    static struct hurd_signal_preemptor pe;
    memset(&pe, 0, sizeof pe);
    sigemptyset(&pe.signals);
    sigaddset(&pe.signals, SIGUSR2);
    pe.first = pe.last = 0;
    pe.preemptor = s_preempt;
    pe.handler = SIG_IGN;
    s_reset();
    s_preempted = 0;
    s_preempt_code = -99;
    hurd_preempt_signals(&pe);
    r = kill(me, SIGUSR2) == 0;
    hurd_unpreempt_signals(&pe);
    int pre = r && s_preempted == 1 && s_preempt_code == 0 && s_n == 0;
    r = kill(me, SIGUSR2) == 0 && s_n == 1 && s_pid == me;
    check(pre && r, "a preemptor for code 0 (SI_USER) alone takes a kill's signal: the sender is the siginfo's alone");
    if (!(pre && r)) {
        note("preempted, the code it saw", s_preempted, s_preempt_code);
        note("handlers run, after it", s_n, r);
    }

    /* No kill's: nobody. */
    s_reset();
    r = raise(SIGUSR2) == 0 && s_n == 1 && s_pid == -1;
    s_reset();
    int r2 = pthread_kill(pthread_self(), SIGUSR2) == 0 && s_n == 1 && s_pid == -1;
    check(r && r2, "raise and pthread_kill name no sender: si_pid -1");
    (void)signal(SIGUSR2, SIG_DFL);
}

/* ---- 4. pthread_kill to a thread that waits ---- */

#define ID_SLOW      47001u /* sleep r[1] ms; EINTR if interrupted */
#define ID_DEAF      47002u /* sleep r[1] ms whatever comes */
#define ID_INTERRUPT 33000u /* interrupt_operation (the Hurd's interrupt.defs) */

static mach_port_t slow_port;
static thread_t slow_kt;
static volatile int slow_in, n_slow, n_deaf, n_interrupt, deaf_now;

static void *slow_server(void *arg)
{
    mach_port_t port = (mach_port_t)(uintptr_t)arg;
    uint64_t inbuf[JOIST_MIG_BUF_WORDS], outbuf[4];
    struct joist_mig_msg in, out;
    sigset_t all;
    sigfillset(&all);
    (void)pthread_sigmask(SIG_BLOCK, &all, NULL);
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.buf = inbuf;
    out.buf = outbuf;
    int answer = 0;
    for (;;) {
        int e = answer ? __joist_mig_reply_receive(&out, port, &in, FOREVER) : __joist_mig_receive(port, &in, FOREVER);
        answer = 0;
        if (e != 0) {
            continue;
        }
        uint32_t id = joist_mig_code(&in);
        memset(&out, 0, sizeof out);
        out.buf = outbuf;
        switch (id) {
        case ID_SLOW: {
            thread_t kt = MACH_PORT_NULL;
            (void)__joist_pthread_record(pthread_self(), &kt);
            __atomic_store_n(&slow_kt, kt, __ATOMIC_SEQ_CST);
            __atomic_add_fetch(&n_slow, 1, __ATOMIC_SEQ_CST);
            __atomic_store_n(&slow_in, 1, __ATOMIC_SEQ_CST);
            int ms = (int)in.r[1];
            struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
            if (clock_nanosleep(CLOCK_MONOTONIC, 0, &t, NULL) != 0) {
                out.r[0] = (uint32_t)EINTR; /* as libports answers an interrupted RPC */
            } else {
                out.r[1] = in.r[1] + 1;
            }
            __atomic_store_n(&slow_kt, MACH_PORT_NULL, __ATOMIC_SEQ_CST);
            break;
        }
        case ID_DEAF:
            __atomic_add_fetch(&n_deaf, 1, __ATOMIC_SEQ_CST);
            __atomic_store_n(&deaf_now, 1, __ATOMIC_SEQ_CST);
            __atomic_store_n(&slow_in, 1, __ATOMIC_SEQ_CST);
            sleep_ms((int)in.r[1]);
            __atomic_store_n(&deaf_now, 0, __ATOMIC_SEQ_CST);
            out.r[1] = in.r[1] + 1;
            break;
        case ID_INTERRUPT: {
            /* libports' ports_S_interrupt_operation: the thread serving
             * the port's RPC has its blocking call ended. */
            thread_t kt = __atomic_load_n(&slow_kt, __ATOMIC_SEQ_CST);
            if (kt != MACH_PORT_NULL && !__atomic_load_n(&deaf_now, __ATOMIC_SEQ_CST)) {
                (void)__joist_thread_cancel(kt);
            }
            __atomic_add_fetch(&n_interrupt, 1, __ATOMIC_SEQ_CST);
            break;
        }
        default:
            out.r[0] = (uint32_t)MIG_BAD_ID;
            break;
        }
        answer = 1;
    }
    return NULL;
}

struct waiter {
    int kind; /* W_* */
    int ms;
    volatile int ready, done;
    int r, e, code;
    uint64_t v, took_ms;
    int count_at_return; /* the handler's count when the call came back */
    sem_t *sem;
    pthread_mutex_t *mutex;
    int owned_early;
};
enum { W_SEM, W_MUTEX, W_SLEEP, W_RPC, W_RPC_INTR, W_RPC_DEAF };

static volatile int mutex_free;

static void *waiter_run(void *arg)
{
    struct waiter *w = arg;
    uint64_t t0 = now_ns();
    __atomic_store_n(&w->ready, 1, __ATOMIC_SEQ_CST);
    errno = 0;
    switch (w->kind) {
    case W_SEM:
        w->r = sem_wait(w->sem);
        w->e = errno;
        break;
    case W_MUTEX:
        w->r = pthread_mutex_lock(w->mutex);
        w->owned_early = !__atomic_load_n(&mutex_free, __ATOMIC_SEQ_CST);
        pthread_mutex_unlock(w->mutex);
        break;
    case W_SLEEP: {
        struct timespec t = {w->ms / 1000, (w->ms % 1000) * 1000000L}, rem = {0, 0};
        w->r = nanosleep(&t, &rem);
        w->e = errno;
        w->v = (uint64_t)rem.tv_sec * 1000u + (uint64_t)rem.tv_nsec / 1000000u;
        break;
    }
    default: {
        uint64_t buf[4];
        struct joist_mig_msg m;
        memset(&m, 0, sizeof m);
        m.buf = buf;
        m.r[0] = w->kind == W_RPC_DEAF ? ID_DEAF : ID_SLOW;
        m.r[1] = (uint64_t)w->ms;
        w->r = w->kind == W_RPC ? __joist_mig_call(slow_port, &m) : __joist_mig_intr_call(slow_port, &m);
        w->code = w->r == 0 ? (int)(uint32_t)m.r[0] : -1;
        w->v = m.r[1];
        break;
    }
    }
    w->count_at_return = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST);
    w->took_ms = (now_ns() - t0) / 1000000u;
    __atomic_store_n(&w->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

/* A server deaf to interrupt_operation: the Call is aborted when the
 * Hurd's timeout (a second) has passed, long before its answer. One time
 * of it (the `signals` mode's check, and "glibctest sigdeaf", which does
 * nothing else, many times): 1 if all was as it should be; every value it
 * judges by is said either way. The slow server must be there. */
static int deaf_case(void)
{
    pthread_t th;
    struct waiter wd = {.kind = W_RPC_DEAF, .ms = 4000};
    reset();
    slow_in = 0;
    n_deaf = n_interrupt = 0;
    (void)act(SIGUSR1, h_info, 0);
    int made = pthread_create(&th, NULL, waiter_run, &wd);
    int in = wait_for(&slow_in, 2000);
    sleep_ms(30);
    int r = pthread_kill(th, SIGUSR1);
    pthread_join(th, NULL);
    int on_it = pthread_equal(h_thread, th);
    int ok = r == 0 && wd.r == EINTR && h_count == 1 && on_it && n_deaf == 1 && n_interrupt == 1 && wd.took_ms >= 900 && wd.took_ms < 3000;
    note("its time (ms), result", (long)wd.took_ms, wd.r);
    note("the handler's count, the server's requests << 8 | interrupts", h_count, (long)n_deaf << 8 | n_interrupt);
    if (!ok) {
        note("FAILED here: pthread_create's and pthread_kill's results", made, r);
        note("  the server had the request when the signal was sent, the handler ran on the calling thread", in, on_it);
        note("  the call's code, the handler's count when it came back", wd.code, wd.count_at_return);
    }
    while (__atomic_load_n(&deaf_now, __ATOMIC_SEQ_CST)) {
        sleep_ms(20); /* its late answer goes nowhere */
    }
    return ok;
}

static void test_pthread_kill(void)
{
    pthread_t th, s1, s2;
    (void)signal(SIGUSR1, h_plain);

    /* A semaphore (a futex wait). */
    sem_t sem;
    sem_init(&sem, 0, 0);
    struct waiter ws = {.kind = W_SEM, .sem = &sem};
    reset();
    pthread_create(&th, NULL, waiter_run, &ws);
    (void)wait_for(&ws.ready, 2000);
    sleep_ms(30);
    int r = pthread_kill(th, SIGUSR1);
    int ran = wait_for(&h_count, 2000);
    int on_it = pthread_equal(h_thread, th);
    sleep_ms(20);
    int done_early = ws.done;
    if (!done_early) {
        sem_post(&sem);
    }
    pthread_join(th, NULL);
    check(r == 0 && ran && on_it && h_count == 1 && ((done_early && ws.r == -1 && ws.e == EINTR) || (!done_early && ws.r == 0)),
          "pthread_kill to a thread in sem_wait: the handler runs on it while it waits (sem_wait: EINTR, or it waits on)");
    note("sem_wait after the signal: returned early, errno", done_early, ws.e);

    /* A mutex: the handler runs, the lock isn't the waiter's before it is free. */
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&mu);
    mutex_free = 0;
    struct waiter wm = {.kind = W_MUTEX, .mutex = &mu};
    reset();
    pthread_create(&th, NULL, waiter_run, &wm);
    (void)wait_for(&wm.ready, 2000);
    sleep_ms(30);
    r = pthread_kill(th, SIGUSR1);
    ran = wait_for(&h_count, 2000);
    on_it = pthread_equal(h_thread, th);
    sleep_ms(20);
    done_early = wm.done;
    __atomic_store_n(&mutex_free, 1, __ATOMIC_SEQ_CST);
    pthread_mutex_unlock(&mu);
    pthread_join(th, NULL);
    check(r == 0 && ran && on_it && !done_early && wm.r == 0 && !wm.owned_early,
          "pthread_kill to a thread in pthread_mutex_lock: the handler runs, the lock is taken only when free");

    /* A sleep. */
    struct waiter wsl = {.kind = W_SLEEP, .ms = 3000};
    reset();
    pthread_create(&th, NULL, waiter_run, &wsl);
    (void)wait_for(&wsl.ready, 2000);
    sleep_ms(50);
    r = pthread_kill(th, SIGUSR1);
    pthread_join(th, NULL);
    check(r == 0 && h_count == 1 && pthread_equal(h_thread, th) && wsl.r == -1 && wsl.e == EINTR && wsl.took_ms < 2500 && wsl.v > 500 &&
              wsl.v < 3000 && wsl.count_at_return == 1,
          "pthread_kill to a thread in nanosleep: the handler runs, EINTR, the time left given");

    /* RPCs to a slow server (two threads serve the port: one sleeps in
     * the request, the other takes interrupt_operation). */
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &slow_port) != KERN_SUCCESS ||
        mach_port_insert_right(mach_task_self(), slow_port, slow_port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS ||
        pthread_create(&s1, NULL, slow_server, (void *)(uintptr_t)slow_port) != 0 ||
        pthread_create(&s2, NULL, slow_server, (void *)(uintptr_t)slow_port) != 0) {
        check(0, "the slow server");
        return;
    }
    /* One that can't be interrupted (as every RPC outside the Hurd's
     * interruptible interfaces): the handler waits for its answer. */
    struct waiter wr = {.kind = W_RPC, .ms = 300};
    reset();
    slow_in = 0;
    n_slow = n_interrupt = 0;
    pthread_create(&th, NULL, waiter_run, &wr);
    (void)wait_for(&slow_in, 2000);
    sleep_ms(30);
    r = pthread_kill(th, SIGUSR1);
    sleep_ms(60);
    int early = h_count;
    pthread_join(th, NULL);
    check(r == 0 && wr.r == 0 && wr.code == 0 && wr.v == 301 && h_count == 1 && pthread_equal(h_thread, th) && wr.count_at_return == 1 &&
              n_slow == 1 && n_interrupt == 0 && wr.took_ms >= 290,
          "pthread_kill to a thread in an RPC that can't be interrupted: its answer whole, the handler run by the time it returns");
    note("the handler ran before the answer came (the Hurd's would have): count 60 ms after the signal, RPC ms", early, (long)wr.took_ms);

    /* Interruptible, no SA_RESTART: EINTR, promptly. */
    struct waiter wi = {.kind = W_RPC_INTR, .ms = 1500};
    reset();
    slow_in = 0;
    n_slow = n_interrupt = 0;
    (void)act(SIGUSR1, h_info, 0);
    pthread_create(&th, NULL, waiter_run, &wi);
    (void)wait_for(&slow_in, 2000);
    sleep_ms(30);
    r = pthread_kill(th, SIGUSR1);
    pthread_join(th, NULL);
    check(r == 0 && (wi.r == EINTR || (wi.r == 0 && wi.code == EINTR)) && h_count == 1 && pthread_equal(h_thread, th) && n_slow == 1 &&
              n_interrupt == 1 && wi.took_ms < 1000 && wi.count_at_return == 1,
          "an interruptible RPC, no SA_RESTART: interrupt_operation to the server, EINTR, the handler run");
    note("its result and time (ms)", wi.r, (long)wi.took_ms);

    /* Interruptible, SA_RESTART: sent again. */
    struct waiter wre = {.kind = W_RPC_INTR, .ms = 400};
    reset();
    slow_in = 0;
    n_slow = n_interrupt = 0;
    (void)act(SIGUSR1, h_info, SA_RESTART);
    pthread_create(&th, NULL, waiter_run, &wre);
    (void)wait_for(&slow_in, 2000);
    sleep_ms(100);
    r = pthread_kill(th, SIGUSR1);
    pthread_join(th, NULL);
    check(r == 0 && wre.r == 0 && wre.code == 0 && wre.v == 401 && h_count == 1 && pthread_equal(h_thread, th) && n_slow == 2 &&
              n_interrupt == 1 && wre.took_ms >= 480 && wre.count_at_return == 1,
          "an interruptible RPC, SA_RESTART: interrupted, the handler run, sent again (the server saw it twice), its answer whole");
    note("its time (ms), requests seen", (long)wre.took_ms, n_slow);

    check(deaf_case(), "an interruptible RPC to a server deaf to interrupt_operation: aborted after the timeout, EINTR, the handler run");
    (void)signal(SIGUSR1, h_plain);
}

/* ---- 5. a handler that writes, the names lock held ---- */

static int w_fd = -1;
static volatile int w_held, w_ran_held, w_writes, w_bad, w_stop;
static volatile unsigned long w_iters;

static void h_write(int s)
{
    (void)s;
    if (__atomic_load_n(&w_held, __ATOMIC_SEQ_CST)) {
        __atomic_store_n(&w_ran_held, 1, __ATOMIC_SEQ_CST);
    }
    uint64_t v = (uint64_t)h_count;
    if (pwrite(w_fd, &v, sizeof v, 0) != (ssize_t)sizeof v) {
        __atomic_add_fetch(&w_bad, 1, __ATOMIC_SEQ_CST);
    }
    __atomic_add_fetch(&w_writes, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

struct holder {
    volatile int holding, release, after;
    int count_at_unlock;
};

static void *holder_run(void *arg)
{
    struct holder *h = arg;
    /* A Joist critical section, as the names lock's holder is in from
     * before it takes the lock until after it gives it back
     * (sysdeps/joist/joist-thread.h). Not the names lock itself: the
     * signal thread needs it to take pthread_kill's message in, so a
     * thread that held it on purpose until told would only make the
     * signal thread wait. */
    struct joist_thread *self = __joist_pthread_record(pthread_self(), NULL);
    __joist_crit_enter(self);
    __atomic_store_n(&w_held, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&h->holding, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&h->release, __ATOMIC_SEQ_CST)) {
        __builtin_ia32_pause();
    }
    __atomic_store_n(&w_held, 0, __ATOMIC_SEQ_CST);
    __joist_crit_leave(self);
    /* The signal that came meanwhile has been delivered by here. */
    h->count_at_unlock = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST);
    __atomic_store_n(&h->after, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

static void *port_looper(void *arg)
{
    (void)arg;
    int fd = open("/tmp/sig.loop", O_CREAT | O_RDWR, 0644);
    uint64_t v = 0, back = 0;
    while (!__atomic_load_n(&w_stop, __ATOMIC_SEQ_CST)) {
        mach_port_t p = MACH_PORT_NULL;
        v++;
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS ||
            mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS ||
            mach_port_deallocate(mach_task_self(), p) != KERN_SUCCESS ||
            mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1) != KERN_SUCCESS ||
            pwrite(fd, &v, sizeof v, 0) != (ssize_t)sizeof v || pread(fd, &back, sizeof back, 0) != (ssize_t)sizeof back || back != v) {
            __atomic_add_fetch(&w_bad, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&w_iters, 1, __ATOMIC_SEQ_CST);
    }
    (void)close(fd);
    return NULL;
}

/* A thread that does nothing but cancellation points' bookkeeping: htl
 * takes the thread's own cancel_lock (a plain mutex) in each, so the
 * thread holds it much of the time. A handler that calls a cancellation
 * point (h_write's pwrite) takes it too; run on the thread while it holds
 * the lock, the handler would wait for ever (the hang found in `kernel
 * check`'s smp4-signals, by chance, in the storm below). */
static volatile int cl_stop;
static volatile unsigned long cl_iters;

static void *cancel_looper(void *arg)
{
    (void)arg;
    int old;
    while (!__atomic_load_n(&cl_stop, __ATOMIC_SEQ_CST)) {
        pthread_testcancel();
        (void)pthread_setcancelstate(PTHREAD_CANCEL_ENABLE, &old);
        (void)pthread_setcanceltype(PTHREAD_CANCEL_DEFERRED, &old);
        __atomic_add_fetch(&cl_iters, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

/* A thread in and out of a Hurd critical section (as _hurd_fd_get and
 * every port cell's use are, a lock held inside). No handler may run
 * inside one: the signal thread must look at the section's lock with the
 * thread stopped. (The fault this is the test of: it looked before it
 * stopped the thread, and a thread that entered a section between the two
 * had the handler run in it; in the storm above, two boots of five on 2
 * CPUs emulated, the handler's pwrite then waited for ever for
 * _hurd_dtable_lock, held by its own thread below it.)
 * The thread stays outside for a while, a different time each round, and
 * then inside for a while: a thread that left a section every microsecond
 * would find its signal pending at the next leaving and ask for it itself
 * (the Hurd's _hurd_critical_section_unlock), before the signal thread
 * had looked at all. */
static volatile int hc_in, hc_ran_in, hc_stop;
static volatile unsigned long hc_iters;

static void h_hurd_crit(int s)
{
    (void)s;
    if (__atomic_load_n(&hc_in, __ATOMIC_SEQ_CST)) {
        __atomic_add_fetch(&hc_ran_in, 1, __ATOMIC_SEQ_CST);
    }
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

static void *hurd_crit_looper(void *arg)
{
    (void)arg;
    unsigned long n = 0;
    while (!__atomic_load_n(&hc_stop, __ATOMIC_SEQ_CST)) {
        for (unsigned k = 0; k < 64u + (unsigned)(n * 37u % 449u); k++) {
            __builtin_ia32_pause();
        }
        void *c = _hurd_critical_section_lock();
        __atomic_store_n(&hc_in, 1, __ATOMIC_SEQ_CST);
        for (unsigned k = 0; k < 96u; k++) {
            __builtin_ia32_pause();
        }
        __atomic_store_n(&hc_in, 0, __ATOMIC_SEQ_CST);
        _hurd_critical_section_unlock(c);
        n++;
        __atomic_store_n(&hc_iters, n, __ATOMIC_SEQ_CST);
        /* (On 1 CPU the sender runs now, not a time slice later.) */
        sched_yield();
    }
    return NULL;
}

#define STORM 400
#define CL_STORM 200
#define HC_STORM 400

static void test_names_lock(void)
{
    pthread_t th;
    w_fd = open("/tmp/sig.handler", O_CREAT | O_RDWR, 0644);
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = h_write;
    sa.sa_flags = SA_RESTART;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGUSR1, &sa, NULL);

    /* Held on purpose. */
    struct holder h = {0};
    reset();
    w_ran_held = w_writes = w_bad = 0;
    pthread_create(&th, NULL, holder_run, &h);
    (void)wait_for(&h.holding, 2000);
    int r = pthread_kill(th, SIGUSR1);
    sleep_ms(150);
    int while_held = h_count;
    __atomic_store_n(&h.release, 1, __ATOMIC_SEQ_CST);
    pthread_join(th, NULL);
    check(w_fd >= 0 && r == 0 && while_held == 0 && !w_ran_held && h.count_at_unlock == 1 && h_count == 1 && w_writes == 1 && w_bad == 0 &&
              1,
          "a signal to a thread in a Joist critical section (the names lock's): its handler (which writes to a file) waits for its end, and has run when the leaving returns");

    /* By chance, many times. */
    reset();
    w_ran_held = w_writes = w_bad = 0;
    w_stop = 0;
    w_iters = 0;
    pthread_create(&th, NULL, port_looper, NULL);
    int sent = 0, lost = 0;
    for (int i = 0; i < STORM; i++) {
        if (pthread_kill(th, SIGUSR1) != 0) {
            lost++;
            continue;
        }
        sent++;
        /* Each one delivered before the next (two of one signal pending
         * are one). */
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent && now_ns() - t0 < 5000000000ull) {
            sched_yield();
        }
        if (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent) {
            /* Where the thread is, for whoever reads the failure. */
            thread_t kt = MACH_PORT_NULL;
            struct joist_thread *rec = __joist_pthread_record(th, &kt);
            struct joist_regs j;
            memset(&j, 0, sizeof j);
            (void)thread_suspend(kt);
            (void)joist_regs_read(kt, &j);
            note("a signal never handled: the thread's pc, sp", (long)j.pc, (long)j.sp);
            note("its state word, rax", (long)j.r[JR_STATE], (long)j.r[JR_RAX]);
            if (rec != NULL) {
                note("its record's crit, in_ipc", (long)rec->crit, (long)rec->in_ipc);
                note("its record's crit_pending, call_port", (long)rec->crit_pending, (long)rec->call_port);
            }
            /* What looks like return addresses on its stack. */
            const uint64_t *sp = (const uint64_t *)j.sp;
            int shown = 0;
            for (int k = 0; k < 400 && shown < 14; k++) {
                if (sp[k] >= 0x400000u && sp[k] < 0x580000u) {
                    note("its stack: word index, text address", k, (long)sp[k]);
                    shown++;
                }
            }
            (void)thread_resume(kt);
            break;
        }
    }
    unsigned long iters = w_iters;
    __atomic_store_n(&w_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(th, NULL);
    check(sent == STORM && lost == 0 && h_count == STORM && w_writes == STORM && w_bad == 0,
          "400 signals to a thread making port and file calls: every handler ran and wrote, no call of either failed");
    note("the looping thread's rounds meanwhile, handlers", (long)iters, h_count);

    /* The same handler on a thread that holds htl's cancel_lock much of
     * the time. */
    reset();
    w_ran_held = w_writes = w_bad = 0;
    cl_stop = 0;
    cl_iters = 0;
    pthread_create(&th, NULL, cancel_looper, NULL);
    sent = lost = 0;
    int cl_stuck = 0;
    for (int i = 0; i < CL_STORM && !cl_stuck; i++) {
        if (pthread_kill(th, SIGUSR1) != 0) {
            lost++;
            continue;
        }
        sent++;
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent && now_ns() - t0 < 5000000000ull) {
            sched_yield();
        }
        if (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent) {
            cl_stuck = 1;
        }
    }
    unsigned long cl_rounds = cl_iters;
    __atomic_store_n(&cl_stop, 1, __ATOMIC_SEQ_CST);
    if (cl_stuck) {
        /* Its handler waits for the lock the thread holds: it never
         * ends. Left behind, so that the rest of the test runs. */
        (void)pthread_detach(th);
    } else {
        pthread_join(th, NULL);
    }
    check(sent == CL_STORM && lost == 0 && !cl_stuck && h_count == CL_STORM && w_writes == CL_STORM && w_bad == 0 && cl_rounds > 0,
          "200 signals to a thread in and out of htl's cancel_lock (cancellation points), the handler a cancellation point itself (pwrite): every handler ran, none waits for the lock its thread holds");
    note("the looping thread's rounds meanwhile, handlers", (long)cl_rounds, h_count);
    (void)close(w_fd);

    /* A thread in and out of a Hurd critical section. */
    (void)signal(SIGUSR1, h_hurd_crit);
    reset();
    hc_in = hc_ran_in = hc_stop = 0;
    hc_iters = 0;
    pthread_create(&th, NULL, hurd_crit_looper, NULL);
    sent = lost = 0;
    for (int i = 0; i < HC_STORM; i++) {
        /* The thread back in its loop, and a different time on, before
         * the next. */
        unsigned long r0 = __atomic_load_n(&hc_iters, __ATOMIC_SEQ_CST);
        uint64_t tr = now_ns();
        while (__atomic_load_n(&hc_iters, __ATOMIC_SEQ_CST) == r0 && now_ns() - tr < 1000000000ull) {
            sched_yield();
        }
        for (unsigned k = 0; k < (unsigned)(i * 53 % 397); k++) {
            __builtin_ia32_pause();
        }
        if (pthread_kill(th, SIGUSR1) != 0) {
            lost++;
            continue;
        }
        sent++;
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent && now_ns() - t0 < 5000000000ull) {
            sched_yield();
        }
        if (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent) {
            break;
        }
    }
    unsigned long hc_rounds = hc_iters;
    __atomic_store_n(&hc_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(th, NULL);
    check(sent == HC_STORM && lost == 0 && h_count == HC_STORM && hc_ran_in == 0 && hc_rounds > 0,
          "400 signals to a thread in and out of a Hurd critical section: every handler ran, none inside a section");
    note("the looping thread's rounds meanwhile, handlers run inside a section", (long)hc_rounds, hc_ran_in);
    (void)signal(SIGUSR1, h_plain);
}

/* ---- 5a. a marked thread that waits for a Joist lock ---- */

/* A thread the signal thread has marked (joist-thread.h's crit_pending: a
 * signal came while it was in a critical section) and which then waits for
 * a Joist lock another thread holds must wait: blocked, on no CPU. (The
 * fault this is the test of: the wait looked at the mark although its end
 * could not act on it inside the critical section, returned "aborted" at
 * once, and was made again, round and round until the lock was free; with
 * the holder at a lower priority on the same CPU, for ever.) The lock is
 * mm's view's (__joist_vm_lock), which neither pthread_kill nor the signal
 * thread takes; its holder counts its rounds of a loop while it holds, and
 * this thread, the sampler, stops the waiter every millisecond or so to see
 * whether it is blocked in its wait (thread_read_regs' state) or not: its
 * time on a CPU, by samples.
 *  a. marked before it asks for the lock (in a critical section of its
 *     own, as a thread about to take a second Joist lock is);
 *  b. marked while it waits for the lock, then woken with the lock still
 *     held (a futex wake of the lock's word, as a third thread's unlock
 *     and lock again would do): its second wait is the one that span;
 *  c. as a, the holder at a lower priority (a scheduling context of its
 *     own): on one CPU a waiter that spins keeps the holder from ever
 *     running. */
extern void *__joist_vm_lock(void);
extern void __joist_vm_unlock(void);
extern kern_return_t __joist_gsync_wake_call(mach_port_t task, vm_offset_t addr, unsigned int val, int flags);
extern int __jn_pinned(void *t, uint32_t *name);
extern void __jn_unpin(void *t, uint32_t name);

struct lw {
    int enter_crit;
    volatile int h_take, h_holding, h_release, h_done, h_may_end;
    volatile uint64_t h_rounds;
    volatile int t_ready, t_go, t_asking, t_done;
    volatile uint64_t t_took_ms;
    volatile int count_in_lock, count_after;
    thread_t t_kt, h_kt;
    struct joist_thread *volatile t_rec, *volatile h_rec;
};

static void *lw_holder(void *arg)
{
    struct lw *w = arg;
    thread_t kt = MACH_PORT_NULL;
    w->h_rec = __joist_pthread_record(pthread_self(), &kt);
    w->h_kt = kt;
    while (!__atomic_load_n(&w->h_take, __ATOMIC_SEQ_CST)) {
        sched_yield();
    }
    (void)__joist_vm_lock();
    __atomic_store_n(&w->h_holding, 1, __ATOMIC_SEQ_CST);
    uint64_t n = 0;
    while (!__atomic_load_n(&w->h_release, __ATOMIC_SEQ_CST)) {
        n++;
        __builtin_ia32_pause();
    }
    w->h_rounds = n;
    __joist_vm_unlock();
    __atomic_store_n(&w->h_done, 1, __ATOMIC_SEQ_CST);
    /* Not into its end before the test has given it its own scheduling
     * context back (case c): a thread's end takes Joist locks and gives
     * that context away, and one caught there with the low context taken
     * from it and its own no longer bindable stops for ever with a lock
     * held (seen: the emulated boots, where the end takes long enough for
     * the test to come in between). */
    while (!__atomic_load_n(&w->h_may_end, __ATOMIC_SEQ_CST)) {
        sched_yield();
    }
    return NULL;
}

static void *lw_waiter(void *arg)
{
    struct lw *w = arg;
    thread_t kt = MACH_PORT_NULL;
    struct joist_thread *self = __joist_pthread_record(pthread_self(), &kt);
    w->t_kt = kt;
    w->t_rec = self;
    if (w->enter_crit) {
        __joist_crit_enter(self);
    }
    __atomic_store_n(&w->t_ready, 1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&w->t_go, __ATOMIC_SEQ_CST)) {
        __builtin_ia32_pause();
    }
    uint64_t t0 = now_ns();
    __atomic_store_n(&w->t_asking, 1, __ATOMIC_SEQ_CST);
    (void)__joist_vm_lock();
    w->count_in_lock = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST);
    __joist_vm_unlock();
    if (w->enter_crit) {
        __joist_crit_leave(self);
    }
    /* Out of every critical section: the handler has run by here. */
    w->count_after = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST);
    w->t_took_ms = (now_ns() - t0) / 1000000u;
    __atomic_store_n(&w->t_done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

/* The waiter stopped, looked at, let go: 1 if it is blocked in a Wait. */
static int lw_blocked(const struct lw *w)
{
    struct joist_regs j;
    memset(&j, 0, sizeof j);
    if (thread_suspend(w->t_kt) != KERN_SUCCESS) {
        return 0;
    }
    int r = joist_regs_read(w->t_kt, &j);
    (void)thread_resume(w->t_kt);
    return r == 0 && JOIST_RS_STATE(j.r[JR_STATE]) == JOIST_RS_BLOCKED_WAIT;
}

/* For MS milliseconds: the waiter sampled; the samples and how many found
 * it not blocked. Nothing here takes the lock the holder holds. */
static void lw_sample(const struct lw *w, int ms, int *samples, int *running)
{
    uint64_t end = now_ns() + (uint64_t)ms * 1000000u;
    while (now_ns() < end) {
        sleep_ms(1);
        if (__atomic_load_n(&w->t_done, __ATOMIC_SEQ_CST)) {
            break;
        }
        (*samples)++;
        *running += !lw_blocked(w);
    }
}

#define LW_HOLD_MS 150
#define LW_SC_CREATE 50u
#define LW_SC_BIND 51u
#define LW_SC_UNBIND 52u

static void lw_one(int which, const char *what)
{
    struct lw w;
    pthread_t th, hh;
    memset(&w, 0, sizeof w);
    w.enter_crit = which != 1;
    reset();
    (void)signal(SIGUSR1, h_plain);
    /* Both threads made before the lock is held (making one takes it). */
    if (pthread_create(&hh, NULL, lw_holder, &w) != 0 || pthread_create(&th, NULL, lw_waiter, &w) != 0) {
        check(0, what);
        return;
    }
    (void)wait_for(&w.t_ready, 2000);
    int r = 0, marked = 0, samples = 0, running = 0, in_wait_at_mark = 0, low = 0, rescued = 0;
    uint32_t low_sc = 0;
    if (which != 1) {
        /* a, c: marked first (it is in its critical section, running). */
        r = pthread_kill(th, SIGUSR1);
        for (int i = 0; i < 2000 && !marked; i++) {
            marked = __atomic_load_n(&w.t_rec->crit_pending, __ATOMIC_SEQ_CST) != 0;
            if (!marked) {
                sleep_ms(1);
            }
        }
    }
    __atomic_store_n(&w.h_take, 1, __ATOMIC_SEQ_CST);
    (void)wait_for(&w.h_holding, 2000);
    if (which == 2) {
        /* c: the holder on a context of a lower priority from here on.
         * (Unbound, it runs nothing between the two calls.) */
        void *t = __joist_ports_lock();
        int pin = __jn_pinned(t, &low_sc);
        __joist_ports_unlock();
        if (pin == 0 && __joist_sys(LW_SC_CREATE, low_sc, 50, 10000000u, 10000000u, NULL) == JOIST_OK) {
            if (__joist_sys(LW_SC_UNBIND, w.h_rec->sc, 0, 0, 0, NULL) == JOIST_OK) {
                low = __joist_sys(LW_SC_BIND, low_sc, w.h_kt, 0, 0, NULL) == JOIST_OK;
                if (!low) {
                    (void)__joist_sys(LW_SC_BIND, w.h_rec->sc, w.h_kt, 0, 0, NULL);
                }
            }
        }
    }
    uint64_t t0 = now_ns();
    __atomic_store_n(&w.t_go, 1, __ATOMIC_SEQ_CST);
    (void)wait_for(&w.t_asking, 2000);
    if (which == 1) {
        /* b: blocked in its wait for the lock; then marked; then woken
         * with the lock still held. */
        int blocked = 0;
        for (int i = 0; i < 2000 && !blocked; i++) {
            sleep_ms(1);
            blocked = __atomic_load_n(&w.t_rec->in_wait, __ATOMIC_SEQ_CST) != 0 && lw_blocked(&w);
        }
        r = pthread_kill(th, SIGUSR1);
        for (int i = 0; i < 2000 && !marked; i++) {
            marked = __atomic_load_n(&w.t_rec->crit_pending, __ATOMIC_SEQ_CST) != 0;
            if (!marked) {
                sleep_ms(1);
            }
        }
        in_wait_at_mark = blocked && lw_blocked(&w);
        uintptr_t key = __atomic_load_n(&w.t_rec->waiter.key, __ATOMIC_SEQ_CST);
        (void)__joist_gsync_wake_call(mach_task_self(), key, 0, 0);
    }
    /* Time for it to be in its wait (again), then the samples. */
    sleep_ms(10);
    lw_sample(&w, LW_HOLD_MS - 10, &samples, &running);
    int done_while_held = __atomic_load_n(&w.t_done, __ATOMIC_SEQ_CST);
    int count_while_held = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST);
    __atomic_store_n(&w.h_release, 1, __ATOMIC_SEQ_CST);
    /* (By the clock: with the waiter spinning on the one CPU a sleep of a
     * millisecond takes a time slice.) */
    uint64_t rel = now_ns();
    int done = 0;
    while (!(done = __atomic_load_n(&w.t_done, __ATOMIC_SEQ_CST)) && now_ns() - rel < 1500000000ull) {
        sleep_ms(1);
    }
    if (!done && low) {
        /* The holder never ran (the waiter span above it): its own
         * context back, so that the test goes on. */
        rescued = 1;
        (void)__joist_sys(LW_SC_UNBIND, low_sc, 0, 0, 0, NULL);
        (void)__joist_sys(LW_SC_BIND, w.h_rec->sc, w.h_kt, 0, 0, NULL);
        low = 0;
        done = wait_for(&w.t_done, 5000);
    }
    uint64_t all_ms = (now_ns() - t0) / 1000000u;
    int back = 1;
    if (low) {
        (void)wait_for(&w.h_done, 2000);
        back = __joist_sys(LW_SC_UNBIND, low_sc, 0, 0, 0, NULL) == JOIST_OK;
        back = __joist_sys(LW_SC_BIND, w.h_rec->sc, w.h_kt, 0, 0, NULL) == JOIST_OK && back;
    }
    __atomic_store_n(&w.h_may_end, 1, __ATOMIC_SEQ_CST);
    pthread_join(th, NULL);
    pthread_join(hh, NULL);
    if (low_sc != 0) {
        (void)__joist_sys(JOIST_SYS_CAP_DELETE, low_sc, 0, 0, 0, NULL);
        void *t = __joist_ports_lock();
        __jn_unpin(t, low_sc);
        __joist_ports_unlock();
    }
    uint64_t cpus = 1, ns;
    __joist_clock(&ns, &cpus);
    check(r == 0 && marked && (which != 1 || in_wait_at_mark) && (which != 2 || low_sc != 0) && samples >= 3 && running <= 1 && !done_while_held &&
              count_while_held == 0 && done && !rescued && back && w.count_in_lock == 0 && w.count_after == 1 && h_count == 1 &&
              pthread_equal(h_thread, th) && w.t_took_ms + 30 >= LW_HOLD_MS && w.t_took_ms < 1400,
          what);
    note("the waiter: samples while the lock was held, of them not blocked", samples, running);
    note("the waiter's wait (ms), the holder's rounds / 1000", (long)w.t_took_ms, (long)(w.h_rounds / 1000u));
    if (which == 2) {
        note("CPUs, the holder had to be given its priority back", (long)cpus, rescued);
        note("the whole of it (ms), the low context made", (long)all_ms, low_sc != 0);
    }
}

static void test_lock_wait(void)
{
    lw_one(0, "a thread marked in a critical section, then waiting 150 ms for a Joist lock another thread holds: blocked in its wait (sampled), "
              "the handler run when it is out");
    lw_one(1, "a thread marked while it waits for a Joist lock, then woken with the lock still held: blocked in its wait again (sampled), the "
              "handler run when it is out");
    lw_one(2, "the same as the first with the lock's holder at a lower priority: the holder runs, the waiter has the lock when it is let go");
    (void)signal(SIGUSR1, h_plain);
}

/* The program's capabilities to notifications (the kernel's own account:
 * cap_read of every name it could have). A thread has one notification and
 * the capabilities to signal it (sysdeps/joist/joist-sync.c), given back
 * as it ends: threads made and ended leave the count as it was. (The fault
 * this is the test of: an ending thread gave its notification back and
 * then waited for a lock, the names lock for one, and a wait makes a
 * notification for a record that has none; several a thread were left,
 * until the program's quota of objects was used up and pthread_create
 * refused: seen in 5b and 5c, whose threads end while others take the
 * names lock.) Asked again for a second: a thread joined may not have
 * given its own back yet. */
static long notification_caps(void)
{
    long n = 0;
    for (uint32_t slot = 1; slot < 8192u; slot++) {
        uint64_t out = 0;
        if (__joist_sys(JOIST_SYS_CAP_READ, slot, 0, 0, 0, &out) == JOIST_OK && (out & 0xffu) == 2u /* a notification */) {
            n++;
        }
    }
    return n;
}

static long notification_caps_settled(long want)
{
    long n = notification_caps();
    for (int i = 0; i < 100 && n != want; i++) {
        sleep_ms(10);
        n = notification_caps();
    }
    return n;
}

/* ---- 5b. signals while threads start and end ---- */

static volatile int se_stop, se_made, se_bad, se_direct, se_late, se_errno, se_nocreate;
static __thread volatile int se_hit;
static pthread_t se_main;
static volatile int se_on_main, se_elsewhere;

static void h_se_proc(int s)
{
    (void)s;
    if (pthread_equal(pthread_self(), se_main)) {
        __atomic_add_fetch(&se_on_main, 1, __ATOMIC_SEQ_CST);
    } else {
        __atomic_add_fetch(&se_elsewhere, 1, __ATOMIC_SEQ_CST);
    }
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

static void h_se_thread(int s)
{
    (void)s;
    se_hit = se_hit + 1; /* the thread's own (its TLS is set before it can be signalled) */
    __atomic_add_fetch(&se_direct, 1, __ATOMIC_SEQ_CST);
}

/* The stacks the short threads ran on, counted (htl keeps an ended
 * thread's structure and stack for the next; Joist never frees one). */
static uintptr_t se_stacks[256];
static volatile int se_nstacks, se_stack_lock;

static void se_stack_seen(void)
{
    volatile char here;
    uintptr_t at = (uintptr_t)&here >> 16;
    while (__atomic_exchange_n(&se_stack_lock, 1, __ATOMIC_SEQ_CST) != 0) {
    }
    int i;
    for (i = 0; i < se_nstacks && se_stacks[i] != at; i++) {
    }
    if (i == se_nstacks && i < 256) {
        se_stacks[i] = at;
        se_nstacks = i + 1;
    }
    __atomic_store_n(&se_stack_lock, 0, __ATOMIC_SEQ_CST);
}

static void *se_short(void *arg)
{
    se_stack_seen();
    /* What a thread does as it starts and ends, and between: the heap's
     * lock, the names lock (a port made and dropped). The signal its
     * maker sent comes at any point of that, the first instruction of
     * the thread included; it ends only when its handler has run on it. */
    void *p = malloc(48 + ((uintptr_t)arg & 63u));
    mach_port_t port = MACH_PORT_NULL;
    if (p == NULL || mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port) != KERN_SUCCESS ||
        mach_port_mod_refs(mach_task_self(), port, MACH_PORT_RIGHT_RECEIVE, -1) != KERN_SUCCESS) {
        __atomic_add_fetch(&se_bad, 1, __ATOMIC_SEQ_CST);
    }
    free(p);
    uint64_t t0 = now_ns();
    while (se_hit == 0 && now_ns() - t0 < 5000000000ull) {
        sched_yield();
    }
    if (se_hit != 1) {
        if (__atomic_add_fetch(&se_late, 1, __ATOMIC_SEQ_CST) == 1) {
            /* Where its signal is, for whoever reads the failure. */
            struct hurd_sigstate *ss = _hurd_self_sigstate();
            struct joist_thread *rec = __joist_pthread_record(pthread_self(), NULL);
            say_hex("a thread whose handler didn't run: its blocked, pending", (unsigned long)ss->blocked, (unsigned long)ss->pending);
            say_hex("  the process's pending; its handler's count", (unsigned long)_hurd_global_sigstate->pending, (unsigned long)se_hit);
            if (rec != NULL) {
                say_hex("  crit, crit_pending", rec->crit, rec->crit_pending);
                say_hex("  in_ipc, in_wait", rec->in_ipc, rec->in_wait);
            }
        }
    }
    return arg;
}

#define SE_THREADS 25

static void *se_spawner(void *arg)
{
    (void)arg;
    /* The signal sent to the process is the first thread's alone: blocked
     * here, and so in every thread made here. */
    sigset_t m;
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    (void)pthread_sigmask(SIG_BLOCK, &m, NULL);
    /* SE_THREADS each, no more: Joist's htl never frees a thread's stack
     * (docs/phase5-plan.md, step 7), and a new thread made as the last
     * one ends takes a new one, so the threads a program may make in its
     * life are bounded by its address space's tables. */
    for (uintptr_t i = 0; i < SE_THREADS && !__atomic_load_n(&se_stop, __ATOMIC_SEQ_CST); i++) {
        pthread_t t;
        void *ret = NULL;
        int ce = pthread_create(&t, NULL, se_short, (void *)i);
        if (ce != 0) {
            if (__atomic_add_fetch(&se_nocreate, 1, __ATOMIC_SEQ_CST) == 1) {
                se_errno = ce;
            }
            sleep_ms(1);
            continue;
        }
        if (pthread_kill(t, SIGUSR2) != 0 || pthread_join(t, &ret) != 0 || ret != (void *)i) {
            __atomic_add_fetch(&se_bad, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&se_made, 1, __ATOMIC_SEQ_CST);
    }
    return NULL;
}

#define SE_SIGNALS 300

static void test_start_end(void)
{
    pthread_t sp[2];
    reset();
    se_stop = se_made = se_bad = se_direct = se_late = se_on_main = se_elsewhere = se_errno = se_nocreate = 0;
    long caps_before = notification_caps();
    se_main = pthread_self();
    (void)signal(SIGUSR1, h_se_proc);
    (void)signal(SIGUSR2, h_se_thread);
    se_nstacks = 0;
    /* The spawners start with the signal blocked (a thread's mask is its
     * maker's): were it blocked by themselves, as they start, the first
     * signals could be theirs. */
    sigset_t usr1, was;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    (void)pthread_sigmask(SIG_BLOCK, &usr1, &was);
    int made = pthread_create(&sp[0], NULL, se_spawner, NULL) == 0 && pthread_create(&sp[1], NULL, se_spawner, NULL) == 0;
    (void)pthread_sigmask(SIG_SETMASK, &was, NULL);
    int sent = 0, lost = 0;
    pid_t me = getpid();
    for (int i = 0; made && i < SE_SIGNALS; i++) {
        if (kill(me, SIGUSR1) != 0) {
            lost++;
            continue;
        }
        sent++;
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent && now_ns() - t0 < 5000000000ull) {
            sched_yield();
        }
        if (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent) {
            break;
        }
    }
    /* Some threads at least, however fast the signals went. */
    uint64_t t0 = now_ns();
    while (made && __atomic_load_n(&se_made, __ATOMIC_SEQ_CST) < 2 * SE_THREADS && now_ns() - t0 < 20000000000ull) {
        sleep_ms(1);
    }
    __atomic_store_n(&se_stop, 1, __ATOMIC_SEQ_CST);
    if (made) {
        pthread_join(sp[0], NULL);
        pthread_join(sp[1], NULL);
    }
    check(made && sent == SE_SIGNALS && lost == 0 && h_count == SE_SIGNALS && se_on_main == SE_SIGNALS && se_elsewhere == 0,
          "300 signals to the process while two threads make and join threads: each handled, on the one thread that has it unblocked");
    check(made && se_made == 2 * SE_THREADS && se_bad == 0 && se_nocreate == 0 && se_late == 0 && se_direct == se_made,
          "pthread_kill to each of the 50 threads made meanwhile, as it starts: its handler ran on it, once, before it ended");
    long caps_after = notification_caps_settled(caps_before);
    check(made && caps_after == caps_before, "and the 50 threads, ended, left no notification behind (the program's capabilities to notifications as before)");
    note("capabilities to notifications before, after", caps_before, caps_after);
    note("threads made, their handlers", se_made, se_direct);
    note("failed calls, threads whose handler didn't run once", se_bad, se_late);
    note("pthread_create refused: times, the first error", se_nocreate, se_errno);
    note("stacks the short threads ran on, 0", se_nstacks, 0);
    note("the process's signals handled on the first thread, on another", se_on_main, se_elsewhere);
    (void)signal(SIGUSR1, h_plain);
    (void)signal(SIGUSR2, SIG_DFL);
}

/* ---- 5c. threads that end while a signal is on its way to them ---- */

/* The signal thread finds a thread's signal state, lets the list's lock
 * go and uses the state; the thread may end meanwhile. Its state must
 * still be there (sysdeps/joist/hurdsig.c's _hurd_sigstate_delete: the
 * Hurd's frees it under the signal thread), and a signal sent to the
 * process must not go with the thread: another thread takes it. Two
 * threads make and join short threads without pause; the signal is
 * unblocked in them and in every thread they make, from its first
 * instruction to its last, and blocked everywhere else; the first thread
 * sends it to the process, one at a time, each awaited (two pending are
 * one), for as long as threads are being made. Which thread the signal
 * thread chooses is chance: the newest that has it unblocked, often one
 * that is about to end. A test of chance, and one that seldom meets the
 * signal thread's gap (not once in 290 boots, nor in 8 of the tests' build,
 * hurdsig.c's JOIST_SIG_CHECK_STATES): 5e arranges it. What this one found
 * is what happens round it: a handler begun with the siglock held, threads
 * that poll in turn, ending threads' notifications. */
static volatile int en_stop, en_made, en_bad, en_nocreate, en_errno, en_short, en_long;
static __thread int en_is_short;

static void h_en(int s)
{
    (void)s;
    __atomic_add_fetch(en_is_short ? &en_short : &en_long, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

static void *en_short_run(void *arg)
{
    uintptr_t k = (uintptr_t)arg;
    en_is_short = 1;
    /* Little or nothing, then its end: a few turns given up, the heap's
     * lock. */
    for (uintptr_t i = 0; i < (k & 3u); i++) {
        sched_yield();
    }
    if (k & 4u) {
        void *p = malloc(40 + (k & 63u));
        free(p);
    }
    return arg;
}

#define EN_THREADS 30

static void *en_spawner(void *arg)
{
    (void)arg;
    for (uintptr_t i = 0; i < EN_THREADS && !__atomic_load_n(&en_stop, __ATOMIC_SEQ_CST); i++) {
        pthread_t t;
        void *ret = NULL;
        int ce = pthread_create(&t, NULL, en_short_run, (void *)i);
        if (ce != 0) {
            if (__atomic_add_fetch(&en_nocreate, 1, __ATOMIC_SEQ_CST) == 1) {
                en_errno = ce;
                dump_diag();
            }
            sleep_ms(1);
            continue;
        }
        if (pthread_join(t, &ret) != 0 || ret != (void *)i) {
            __atomic_add_fetch(&en_bad, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_add_fetch(&en_made, 1, __ATOMIC_SEQ_CST);
    }
    /* A maker stays, the signal unblocked in it, until the sender is done:
     * one sent as the last short thread ends has a thread to take it (with
     * no thread left that has it unblocked it would wait for the test's
     * end, which is right and is not what is tested). */
    while (!__atomic_load_n(&en_stop, __ATOMIC_SEQ_CST)) {
        sleep_ms(1);
    }
    return NULL;
}

/* The signal states on the list (read without its lock: nothing is being
 * made or ended when this is asked). */
static int en_states(void)
{
    extern struct hurd_sigstate *_hurd_sigstates;
    int n = 0;
    for (struct hurd_sigstate *ss = _hurd_sigstates; ss != NULL && n < 100000; ss = ss->next) {
        n++;
    }
    return n;
}

static void test_ending(void)
{
    pthread_t sp[2];
    extern int __joist_sig_ended_met __attribute__((weak));
    int met_before = &__joist_sig_ended_met != NULL ? __joist_sig_ended_met : -1;
    reset();
    en_stop = en_made = en_bad = en_nocreate = en_errno = en_short = en_long = 0;
    (void)signal(SIGUSR1, h_en);
    int states_before = en_states();
    long caps_before = notification_caps();
    /* Unblocked in the two makers (and so in all they make), blocked here. */
    sigset_t usr1, was;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    (void)pthread_sigmask(SIG_UNBLOCK, &usr1, &was);
    int made = pthread_create(&sp[0], NULL, en_spawner, NULL) == 0 && pthread_create(&sp[1], NULL, en_spawner, NULL) == 0;
    (void)pthread_sigmask(SIG_BLOCK, &usr1, NULL);
    int sent = 0, lost = 0, stuck = 0;
    pid_t me = getpid();
    while (made && !stuck && __atomic_load_n(&en_made, __ATOMIC_SEQ_CST) + __atomic_load_n(&en_nocreate, __ATOMIC_SEQ_CST) < 2 * EN_THREADS) {
        if (kill(me, SIGUSR1) != 0) {
            lost++;
            continue;
        }
        sent++;
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent && now_ns() - t0 < 5000000000ull) {
            sched_yield();
        }
        stuck = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent;
        if (stuck) {
            /* Where everything is, for whoever reads the failure. */
            note("a signal to the process not handled in 5 s: sent, handled", sent, h_count);
            dump_threads();
            dump_diag();
            /* And again a little later: what has moved since. */
            sleep_ms(300);
            note("300 ms later: sent, handled", sent, h_count);
            dump_threads();
        }
    }
    __atomic_store_n(&en_stop, 1, __ATOMIC_SEQ_CST);
    if (made && !stuck) {
        pthread_join(sp[0], NULL);
        pthread_join(sp[1], NULL);
    }
    sleep_ms(20);
    int states_after = en_states();
    (void)pthread_sigmask(SIG_SETMASK, &was, NULL);
    check(made && !stuck && lost == 0 && sent > 0 && h_count == sent && en_short + en_long == sent && en_made == 2 * EN_THREADS && en_bad == 0 &&
              en_nocreate == 0,
          "signals to the process while 60 threads that have it unblocked are made and end: each handled once, by a thread about to end or "
          "by another, none lost with a thread");
    check(made && !stuck && states_after == states_before, "and no signal state of an ended thread is left on the list");
    long caps_after = notification_caps_settled(caps_before);
    check(made && !stuck && caps_after == caps_before, "and the 60 threads, ended, left no notification behind");
    note("capabilities to notifications before, after", caps_before, caps_after);
    note("signals sent, handled", sent, h_count);
    note("handled on a short thread, on a maker", en_short, en_long);
    note("threads made, pthread_create refused", en_made, en_nocreate);
    if (en_nocreate != 0) {
        note("pthread_create's first error, 0", en_errno, 0);
    }
    note("signal states before, after", states_before, states_after);
    /* (How often the path under test was taken; -1: a glibc without the
     * count.) */
    note("the signal thread met a state that had ended: times here, before",
         met_before < 0 ? -1 : __joist_sig_ended_met - met_before, met_before);
    (void)signal(SIGUSR1, h_plain);
}

/* ---- 5d. threads that poll in turn ---- */

/* A thread marked for a signal polls (joist-intr.c's __joist_sig_poll); a
 * thread found in its poll before the signal thread has received it was
 * marked again, and its poll, served, left it alone for that; with two or
 * more threads polling in turn, each marked by the service of another's
 * poll, a signal sent to the process was handled by none for as long as
 * the order held (seen with the threads of 5c, 4 CPUs emulated: more than
 * 5 s). Three threads that have the signal unblocked and are nearly always
 * in a Joist critical section (the table of port names: a port made and
 * let go), so that a signal marks them and
 * they poll; the first thread sends it to the process, each awaited. A
 * test of chance (which threads are in their polls when one is served). */
static volatile int pt_stop, pt_bad;
static volatile unsigned long pt_turns;

static void *pt_run(void *arg)
{
    (void)arg;
    unsigned long n = 0;
    while (!__atomic_load_n(&pt_stop, __ATOMIC_SEQ_CST)) {
        mach_port_t p = MACH_PORT_NULL;
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != KERN_SUCCESS ||
            mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1) != KERN_SUCCESS) {
            __atomic_add_fetch(&pt_bad, 1, __ATOMIC_SEQ_CST);
            break;
        }
        /* (The lock let go for others: on one CPU a thread that takes it
         * again at once keeps it from them for good.) */
        sched_yield();
        n++;
    }
    __atomic_add_fetch(&pt_turns, n, __ATOMIC_SEQ_CST);
    return NULL;
}

#define PT_THREADS 3
#define PT_SIGNALS 400

static void test_poll_turns(void)
{
    pthread_t th[PT_THREADS];
    reset();
    pt_stop = pt_bad = 0;
    pt_turns = 0;
    (void)signal(SIGUSR1, h_en);
    sigset_t usr1, was;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    (void)pthread_sigmask(SIG_UNBLOCK, &usr1, &was);
    int made = 0;
    while (made < PT_THREADS && pthread_create(&th[made], NULL, pt_run, NULL) == 0) {
        made++;
    }
    (void)pthread_sigmask(SIG_BLOCK, &usr1, NULL);
    int sent = 0, lost = 0, stuck = 0;
    uint64_t longest = 0;
    pid_t me = getpid();
    while (made == PT_THREADS && !stuck && sent < PT_SIGNALS) {
        if (kill(me, SIGUSR1) != 0) {
            lost++;
            break;
        }
        sent++;
        uint64_t t0 = now_ns(), t1 = t0;
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent && (t1 = now_ns()) - t0 < 5000000000ull) {
            sched_yield();
        }
        if (t1 - t0 > longest) {
            longest = t1 - t0;
        }
        stuck = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < sent;
        if (stuck) {
            note("a signal to the process not handled in 5 s: sent, handled", sent, h_count);
            dump_threads();
            dump_diag();
        }
    }
    __atomic_store_n(&pt_stop, 1, __ATOMIC_SEQ_CST);
    for (int i = 0; i < made; i++) {
        pthread_join(th[i], NULL);
    }
    (void)pthread_sigmask(SIG_SETMASK, &was, NULL);
    check(made == PT_THREADS && !stuck && lost == 0 && sent == PT_SIGNALS && h_count == sent && pt_bad == 0,
          "400 signals to the process while three threads that have it unblocked are in critical sections and poll in turn: each handled, "
          "none left to wait while they poll");
    note("signals sent, handled", sent, h_count);
    note("the longest wait for a handler ms, the threads' turns", (long)(longest / 1000000u), (long)pt_turns);
    (void)signal(SIGUSR1, h_plain);
}

/* ---- 5e. the thread chosen for a signal ends while the signal thread has it ---- */

/* 5c meets it by chance, and seldom: the signal thread finds a thread's
 * state, lets its lock go (post_pending, before post_signal takes it
 * again) and the thread ends in between. Here it is arranged. A thread
 * that holds htl's cancel_lock gets no signal: the signal thread leaves
 * one pending and looks again a millisecond later (joist-intr.h), by
 * itself, at every thread, the newest first. So: a keeper and a short
 * thread, the signal unblocked in both and blocked everywhere else, each
 * with its cancel_lock's word set (as if it held the lock; neither calls a
 * cancellation point meanwhile); the signal sent to the process stays
 * pending; the short thread then lets its word go and ends at once, a
 * little later each round, so that some of the signal thread's looks find
 * it free and choose it as it ends. Then the keeper lets go. Each signal
 * must be handled once, by the short thread if it was in time and else by
 * the keeper: none goes with the thread, and the signal thread is not left
 * holding a state that is no longer one. In the installed glibc the gap
 * is a few instructions and seldom met; hurdsig.c's JOIST_SIG_CHECK_STATES
 * (the mutants' build) keeps the signal thread 300 us in it. The check
 * says how often an ended state was met. */
struct em {
    volatile int ready, go, stop, k_ready, k_go, k_stop;
    volatile unsigned delay_us;
};

static unsigned int *em_hold(void)
{
    const unsigned int *hold = NULL;
    thread_t kt = MACH_PORT_NULL;
    if (__joist_pthread_record(pthread_self(), &kt) == NULL) {
        return NULL;
    }
    (void)__joist_thread_record_hold(kt, &hold);
    return (unsigned int *)(uintptr_t)hold;
}

static void *em_short(void *arg)
{
    struct em *e = arg;
    unsigned int *hold = em_hold();
    en_is_short = 1;
    if (hold != NULL) {
        __atomic_store_n(hold, 1, __ATOMIC_SEQ_CST);
    }
    __atomic_store_n(&e->ready, hold != NULL ? 1 : -1, __ATOMIC_SEQ_CST);
    while (!__atomic_load_n(&e->go, __ATOMIC_SEQ_CST)) {
        sched_yield();
    }
    uint64_t t0 = now_ns();
    while (now_ns() - t0 < (uint64_t)e->delay_us * 1000u) {
    }
    if (hold != NULL) {
        __atomic_store_n(hold, 0, __ATOMIC_SEQ_CST);
    }
    /* Free for 150 us, then its end: a look of the signal thread's in the
     * last part of that chooses it, and it has ended before the tests'
     * build is back from its 300 us in the gap; an earlier look delivers
     * to it. */
    t0 = now_ns();
    while (now_ns() - t0 < 150000u) {
    }
    return NULL;
}

static void *em_keeper(void *arg)
{
    struct em *e = arg;
    unsigned int *hold = em_hold();
    while (!__atomic_load_n(&e->k_stop, __ATOMIC_SEQ_CST)) {
        if (hold != NULL) {
            __atomic_store_n(hold, 1, __ATOMIC_SEQ_CST);
        }
        __atomic_store_n(&e->k_go, 0, __ATOMIC_SEQ_CST);
        __atomic_store_n(&e->k_ready, hold != NULL ? 1 : -1, __ATOMIC_SEQ_CST);
        while (!__atomic_load_n(&e->k_go, __ATOMIC_SEQ_CST) && !__atomic_load_n(&e->k_stop, __ATOMIC_SEQ_CST)) {
            sched_yield();
        }
        if (hold != NULL) {
            __atomic_store_n(hold, 0, __ATOMIC_SEQ_CST);
        }
        /* Free for the signal until the first thread has seen it handled. */
        while (__atomic_load_n(&e->k_ready, __ATOMIC_SEQ_CST) != 0 && !__atomic_load_n(&e->k_stop, __ATOMIC_SEQ_CST)) {
            sched_yield();
        }
    }
    return NULL;
}

#define EM_ROUNDS 60

static void test_ended_met(void)
{
    static struct em e;
    pthread_t k, x;
    extern int __joist_sig_ended_met __attribute__((weak));
    int met_before = &__joist_sig_ended_met != NULL ? __joist_sig_ended_met : -1;
    reset();
    memset(&e, 0, sizeof e);
    en_short = en_long = 0;
    (void)signal(SIGUSR1, h_en);
    sigset_t usr1, was;
    sigemptyset(&usr1);
    sigaddset(&usr1, SIGUSR1);
    /* Unblocked in the keeper and the short threads from their first
     * instruction (a thread's mask is its maker's); nothing is sent while
     * it is unblocked here. */
    (void)pthread_sigmask(SIG_UNBLOCK, &usr1, &was);
    int made = pthread_create(&k, NULL, em_keeper, &e) == 0;
    (void)pthread_sigmask(SIG_BLOCK, &usr1, NULL);
    int rounds = 0, bad = 0, stuck = 0, nocreate = 0;
    pid_t me = getpid();
    for (int i = 0; made && !stuck && i < EM_ROUNDS; i++) {
        while (__atomic_load_n(&e.k_ready, __ATOMIC_SEQ_CST) == 0) {
            sched_yield();
        }
        e.ready = e.go = 0;
        e.delay_us = (unsigned)(i % 20) * 60u;
        (void)pthread_sigmask(SIG_UNBLOCK, &usr1, NULL);
        int ce = pthread_create(&x, NULL, em_short, &e);
        (void)pthread_sigmask(SIG_BLOCK, &usr1, NULL);
        if (ce != 0) {
            nocreate++;
            break;
        }
        while (__atomic_load_n(&e.ready, __ATOMIC_SEQ_CST) == 0) {
            sched_yield();
        }
        bad += e.ready < 0 || e.k_ready < 0;
        /* Pending: both hold. */
        bad += kill(me, SIGUSR1) != 0;
        bad += __atomic_load_n(&h_count, __ATOMIC_SEQ_CST) != rounds;
        __atomic_store_n(&e.go, 1, __ATOMIC_SEQ_CST);
        bad += pthread_join(x, NULL) != 0;
        /* The keeper free from here: the signal is its, if the short
         * thread didn't take it. */
        __atomic_store_n(&e.k_go, 1, __ATOMIC_SEQ_CST);
        rounds++;
        uint64_t t0 = now_ns();
        while (__atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < rounds && now_ns() - t0 < 5000000000ull) {
            sched_yield();
        }
        stuck = __atomic_load_n(&h_count, __ATOMIC_SEQ_CST) < rounds;
        if (stuck) {
            note("a signal to the process not handled in 5 s: sent, handled", rounds, h_count);
            dump_threads();
            dump_diag();
        }
        bad += __atomic_load_n(&h_count, __ATOMIC_SEQ_CST) != rounds;
        /* The keeper holds again for the next round; the ended thread's
         * stack free for the next one made. */
        __atomic_store_n(&e.k_ready, 0, __ATOMIC_SEQ_CST);
        sleep_ms(1);
    }
    __atomic_store_n(&e.k_stop, 1, __ATOMIC_SEQ_CST);
    if (made && !stuck) {
        pthread_join(k, NULL);
    }
    (void)pthread_sigmask(SIG_SETMASK, &was, NULL);
    check(made && !stuck && nocreate == 0 && bad == 0 && rounds == EM_ROUNDS && h_count == rounds && en_short + en_long == rounds,
          "60 signals to the process, each chosen for a thread that ends as the signal thread comes back to it: each handled once, by that "
          "thread or by the one that stays");
    note("rounds, handled", rounds, h_count);
    note("handled on the thread that ends, on the one that stays", en_short, en_long);
    note("the signal thread met a state that had ended: times here, before", met_before < 0 ? -1 : __joist_sig_ended_met - met_before, met_before);
    (void)signal(SIGUSR1, h_plain);
}

/* ---- 6. real faults ---- */

static sigjmp_buf fault_env;
static volatile int f_sig, f_code, f_count, f_mend;
static volatile uintptr_t f_addr, f_mend_page;

static void h_fault(int s, siginfo_t *si, void *uc)
{
    (void)uc;
    f_sig = s;
    f_code = si->si_code;
    f_addr = (uintptr_t)si->si_addr;
    f_count++;
    if (f_mend) {
        /* Mend the page and return: the instruction runs again. */
        (void)mprotect((void *)f_mend_page, PG, PROT_READ | PROT_WRITE);
        return;
    }
    siglongjmp(fault_env, 1);
}

static void h_trap(int s, siginfo_t *si, void *uc)
{
    (void)uc;
    f_sig = s;
    f_code = si->si_code;
    f_count++;
}

static void fault_reset(void)
{
    f_sig = 0;
    f_code = -1;
    f_addr = 1;
    f_count = 0;
    f_mend = 0;
}

static int __attribute__((noinline)) div_by(volatile int a, volatile int b)
{
    return a / b;
}

static void test_faults(void)
{
    for (int s = 1; s < 32; s++) {
        if (s == SIGSEGV || s == SIGBUS || s == SIGFPE || s == SIGILL) {
            (void)act(s, h_fault, 0);
        }
    }
    /* An unmapped address. */
    char *gone = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    int mapped = gone != MAP_FAILED;
    if (mapped) {
        gone[0] = 1;
        (void)munmap(gone, 2 * PG);
    }
    volatile char *bad = gone + PG + 0x123;
    volatile char sink = 0;
    fault_reset();
    if (mapped && sigsetjmp(fault_env, 1) == 0) {
        sink = *bad;
    }
    check(mapped && f_count == 1 && f_sig == SIGSEGV && f_code == SEGV_MAPERR && f_addr == (uintptr_t)bad,
          "a read of an unmapped address: SIGSEGV, SEGV_MAPERR, si_addr the address");
    note("signal, si_code", f_sig, f_code);
    fault_reset();
    if (sigsetjmp(fault_env, 1) == 0) {
        *(volatile char *)(uintptr_t)0x18 = 1;
    }
    check(f_count == 1 && f_sig == SIGSEGV && f_code == SEGV_MAPERR && f_addr == 0x18, "a write through a null pointer: SIGSEGV, SEGV_MAPERR, si_addr");
    sigset_t now;
    sigemptyset(&now);
    (void)sigprocmask(SIG_BLOCK, NULL, &now);
    check(!sigismember(&now, SIGSEGV), "siglongjmp out of the handler: SIGSEGV isn't left blocked");

    /* A read-only page. */
    char *ro = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    mapped = ro != MAP_FAILED;
    if (mapped) {
        ro[5] = 42;
        (void)mprotect(ro, PG, PROT_READ);
    }
    fault_reset();
    if (mapped && sigsetjmp(fault_env, 1) == 0) {
        *(volatile char *)(ro + 7) = 1;
    }
    check(mapped && f_count == 1 && f_sig == SIGSEGV && f_code == SEGV_ACCERR && f_addr == (uintptr_t)ro + 7 && ro[5] == 42 && ro[7] == 0,
          "a write to a read-only page: SIGSEGV, SEGV_ACCERR, si_addr the address");
    note("signal, si_code", f_sig, f_code);
    /* The handler mends it and returns. */
    fault_reset();
    f_mend = 1;
    f_mend_page = (uintptr_t)ro;
    if (mapped) {
        *(volatile char *)(ro + 9) = 77;
    }
    f_mend = 0;
    check(mapped && f_count == 1 && f_sig == SIGSEGV && ro[9] == 77 && ro[5] == 42,
          "the handler makes the page writable and returns: the write runs again and is done, once");

    /* A jump to an unmapped address. */
    fault_reset();
    if (sigsetjmp(fault_env, 1) == 0) {
        ((void (*)(void))(uintptr_t)bad)();
    }
    check(f_count == 1 && f_sig == SIGSEGV && f_code == SEGV_MAPERR && f_addr == (uintptr_t)bad,
          "a jump to an unmapped address: SIGSEGV, si_addr the address");

    /* A file's mapping past its end: the pager's error. */
    int fd = open("/tmp/sig.map", O_CREAT | O_RDWR | O_TRUNC, 0644);
    char page[PG];
    memset(page, 'm', sizeof page);
    int wrote = fd >= 0 && write(fd, page, sizeof page) == (ssize_t)sizeof page;
    char *fm = wrote ? mmap(NULL, 3 * PG, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
    fault_reset();
    if (fm != MAP_FAILED && sigsetjmp(fault_env, 1) == 0) {
        sink = *(volatile char *)(fm + 2 * PG + 17);
    }
    check(fm != MAP_FAILED && fm[100] == 'm' && f_count == 1 && f_sig == SIGBUS && f_code == BUS_ADRERR && f_addr == (uintptr_t)fm + 2 * PG + 17,
          "a read of a file's mapping past its end: SIGBUS, BUS_ADRERR, si_addr the address (its first page reads)");
    note("signal, si_code", f_sig, f_code);

    /* A division by zero. */
    fault_reset();
    if (sigsetjmp(fault_env, 1) == 0) {
        sink = (char)div_by(7, 0);
    }
    check(f_count == 1 && f_sig == SIGFPE && f_code == FPE_INTDIV, "an integer division by zero: SIGFPE, FPE_INTDIV");
    note("signal, si_code", f_sig, f_code);

    /* An invalid instruction. */
    fault_reset();
    if (sigsetjmp(fault_env, 1) == 0) {
        __asm__ volatile("ud2");
    }
    check(f_count == 1 && f_sig == SIGILL && f_code == ILL_ILLOPC, "ud2: SIGILL, ILL_ILLOPC");

    /* A breakpoint: the handler returns, the program goes on after it. */
    (void)act(SIGTRAP, h_trap, 0);
    fault_reset();
    __asm__ volatile("int3");
    check(f_count == 1 && f_sig == SIGTRAP && f_code == TRAP_BRKPT, "int3: SIGTRAP, TRAP_BRKPT, and on after the handler returns");
    (void)signal(SIGTRAP, SIG_DFL);
    (void)sink;

    /* ---- 7. faults the program recovers from by itself ---- */
    char buf[64];
    int before = f_count;
    /* (The address unmapped above has the file's mapping now: another.) */
    gone = mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (gone != MAP_FAILED) {
        (void)munmap(gone, 2 * PG);
    }
    bad = gone + PG + 0x321;
    error_t e1 = hurd_safe_copyin(buf, (const void *)bad, 32);
    error_t e2 = mapped ? hurd_safe_copyout(ro + PG - 40, "0123456789abcdef0123456789abcdef", 32) : 0;
    /* ro was made writable above: read-only again. */
    (void)mprotect(ro, PG, PROT_READ);
    error_t e3 = mapped ? hurd_safe_copyout(ro + 100, "0123456789abcdef0123456789abcdef", 32) : 0;
    error_t e4 = mapped ? hurd_safe_memset(ro + 200, 9, 32) : 0;
    error_t e5 = hurd_safe_copyin(buf, ro + 5, 1);
    check(e1 != 0 && e2 == 0 && e3 != 0 && e4 != 0 && e5 == 0 && buf[0] == 42 && ro[100] == 0 && ro[200] == 0 && f_count == before,
          "a signal preemptor (hurd_safe_copyin, _copyout, _memset): a fault in its range is its error, the SIGSEGV handler not run; no fault, no error");
    note("hurd_safe_copyin's error from an unmapped address, _copyout's to a read-only page", e1, e3);
    error_t e6 = fm != MAP_FAILED ? hurd_safe_copyin(buf, fm + PG + 50, 32) : 0;
    error_t e7 = fm != MAP_FAILED ? hurd_safe_copyin(buf, fm + 50, 32) : 1;
    check(e6 != 0 && e7 == 0 && buf[3] == 'm' && f_count == before,
          "a preemptor over a file's mapping (pager_memcpy's case): a page past the end is its error (SIGBUS's), a page of the file is copied");
    note("its error (KERN_MEMORY_ERROR is 10)", e6, 0);
    /* Outside a preemptor's range the handler is the program's again. */
    fault_reset();
    if (sigsetjmp(fault_env, 1) == 0) {
        sink = *bad;
    }
    check(f_count == 1 && f_sig == SIGSEGV, "after them a fault is the handler's again");
    if (fm != MAP_FAILED) {
        (void)munmap(fm, 3 * PG);
    }
    (void)close(fd);
    (void)unlink("/tmp/sig.map");
    if (mapped) {
        (void)munmap(ro, PG);
    }
    (void)signal(SIGSEGV, SIG_DFL);
    (void)signal(SIGBUS, SIG_DFL);
    (void)signal(SIGFPE, SIG_DFL);
    (void)signal(SIGILL, SIG_DFL);
}

/* ---- 8. timers ---- */

static volatile int alarms;
static void h_alarm(int s)
{
    (void)s;
    __atomic_add_fetch(&alarms, 1, __ATOMIC_SEQ_CST);
}

static void test_timers(void)
{
    (void)signal(SIGALRM, h_alarm);
    alarms = 0;
    struct itimerval it = {{0, 20000}, {0, 20000}}, old, cur;
    uint64_t t0 = now_ns();
    int r = setitimer(ITIMER_REAL, &it, &old);
    int r2 = getitimer(ITIMER_REAL, &cur);
    while (__atomic_load_n(&alarms, __ATOMIC_SEQ_CST) < 5 && now_ns() - t0 < 5000000000ull) {
        sleep_ms(1000); /* each alarm ends it (sleep_ms sleeps on) */
        if (now_ns() - t0 > 4000000000ull) {
            break;
        }
    }
    uint64_t dt = (now_ns() - t0) / 1000000u;
    int got = alarms;
    struct itimerval off = {{0, 0}, {0, 0}};
    int r3 = setitimer(ITIMER_REAL, &off, &old);
    int at_stop = alarms;
    struct timespec t = {0, 100 * 1000000L};
    while (nanosleep(&t, &t) != 0) {
    }
    check(r == 0 && r2 == 0 && r3 == 0 && got >= 5 && (uint64_t)got <= dt / 20u + 2u && dt < 1500 && cur.it_interval.tv_usec == 20000 && cur.it_value.tv_sec == 0 &&
              cur.it_value.tv_usec <= 20000 && old.it_interval.tv_usec == 20000 && alarms == at_stop,
          "setitimer(ITIMER_REAL), an interval of 20 ms: SIGALRM again and again, no oftener than that; getitimer; stopped, no more come");
    note("alarms, ms", got, (long)dt);
    /* (Which part, when it fails.) */
    note("alarms counted at the stop, 100 ms after it", at_stop, alarms);
    note("getitimer: the value us, the interval us", (long)(cur.it_value.tv_sec * 1000000 + cur.it_value.tv_usec), (long)cur.it_interval.tv_usec);
    note("the stop's old interval us; the three calls' results or'ed", (long)old.it_interval.tv_usec, r | r2 | r3);
    /* A timer stopped at about the moment an alarm is due: the alarm
     * comes before setitimer returns or not at all (the timer thread has
     * it posted by an RPC to the signal thread, and setitimer waits for one
     * on its way: sysdeps/joist/setitimer.c's itimer_posting; without that
     * an alarm came after the stop in 4 to 22 of 300 such rounds). 10 ms
     * the interval (the clock's tick), stopped 9.8 to 10.6 ms after it was
     * set, a little later each round. */
    int late = 0, bad = 0, seen = 0;
    for (int i = 0; i < 200; i++) {
        alarms = 0;
        struct itimerval ten = {{0, 10000}, {0, 10000}};
        bad += setitimer(ITIMER_REAL, &ten, NULL) != 0;
        t0 = now_ns();
        while (now_ns() - t0 < 9800000ull + (uint64_t)(i % 32) * 25000ull) {
        }
        bad += setitimer(ITIMER_REAL, &off, NULL) != 0;
        at_stop = alarms;
        t0 = now_ns();
        while (now_ns() - t0 < 2500000ull) {
        }
        late += alarms != at_stop;
        seen += at_stop != 0;
    }
    check(bad == 0 && late == 0, "200 timers stopped at about the time an alarm is due: no alarm after setitimer has returned");
    note("stops with an alarm after them, stops that an alarm came before", late, seen);
    /* The same with the thread in page faults when the alarm comes: a
     * signal for a thread in its fault's Call waits for it (hurdsig.c's
     * JOIST_SIG_WAIT), the signal thread looking again a millisecond
     * later, and the timer thread had its answer meanwhile: the stop then
     * returned and the alarm came after it (seen when the code setitimer
     * waits in was itself a page of the program's file not yet read: 1 of
     * the 200 stops above, every boot on 4 CPUs).  setitimer waits for
     * such an alarm as for one on its way.  Fresh pages are written from
     * 9.5 ms on, each a fault mm serves, and the timer stopped after the
     * first that returns past the round's time. */
    enum { FRESH = 1024 };
    long touched = 0;
    late = bad = seen = 0;
    for (int i = 0; i < 200; i++) {
        volatile char *fresh = mmap(NULL, FRESH * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (fresh == MAP_FAILED) {
            bad++;
            break;
        }
        alarms = 0;
        struct itimerval ten = {{0, 10000}, {0, 10000}};
        bad += setitimer(ITIMER_REAL, &ten, NULL) != 0;
        t0 = now_ns();
        while (now_ns() - t0 < 9500000ull) {
        }
        int k = 0;
        do {
            if (k < FRESH) {
                fresh[(size_t)k++ * PG] = 1;
                touched++;
            }
        } while (now_ns() - t0 < 9800000ull + (uint64_t)(i % 32) * 25000ull);
        bad += setitimer(ITIMER_REAL, &off, NULL) != 0;
        at_stop = alarms;
        t0 = now_ns();
        while (now_ns() - t0 < 2500000ull) {
        }
        late += alarms != at_stop;
        seen += at_stop != 0;
        bad += munmap((void *)fresh, FRESH * PG) != 0;
    }
    check(bad == 0 && late == 0, "200 timers stopped so with the thread in page faults as the alarm comes: no alarm after setitimer has returned");
    note("stops with an alarm after them, stops that an alarm came before", late, seen);
    note("fresh pages written", touched, 0);
    /* An interval timer ends a sleep (EINTR) at its time. */
    alarms = 0;
    struct itimerval once = {{0, 0}, {0, 50000}};
    t0 = now_ns();
    r = setitimer(ITIMER_REAL, &once, NULL);
    struct timespec lng = {2, 0};
    errno = 0;
    r2 = nanosleep(&lng, NULL);
    int e = errno;
    dt = (now_ns() - t0) / 1000000u;
    check(r == 0 && r2 == -1 && e == EINTR && alarms == 1 && dt >= 49 && dt < 1500, "a one-shot timer of 50 ms ends a sleep at its time, once");
    note("ms", (long)dt, 0);
    /* alarm: seconds; the time left of the one it replaces. */
    alarms = 0;
    unsigned left0 = alarm(10);
    unsigned left1 = alarm(1);
    t0 = now_ns();
    errno = 0;
    r = pause();
    dt = (now_ns() - t0) / 1000000u;
    check(left0 == 0 && (left1 == 10 || left1 == 9) && r == -1 && errno == EINTR && alarms == 1 && dt >= 900 && dt < 3000 && alarm(0) == 0,
          "alarm: the time left of the one before; SIGALRM after a second ends pause");
    (void)signal(SIGALRM, SIG_DFL);
}

/* ---- 9. the FPU ---- */

struct fpu_img {
    uint8_t xmm[16][16];
    uint32_t mxcsr;
    uint16_t cw;
    uint16_t pad;
    double st0;
};

/* IN loaded into the sixteen XMM registers, MXCSR, the x87 control word
 * and st(0); then a spin until *FLAG is set (or SPINS are done); then
 * all of it stored in OUT. Nothing in between is the compiler's. */
void fpu_hold(const struct fpu_img *in, struct fpu_img *out, volatile int *flag, uint64_t spins);
__asm__(".text\n"
        ".globl fpu_hold\n"
        ".type fpu_hold,@function\n"
        "fpu_hold:\n"
        "  subq $24, %rsp\n"
        "  stmxcsr (%rsp)\n"
        "  fnstcw 8(%rsp)\n"
        "  movdqu 0(%rdi), %xmm0\n  movdqu 16(%rdi), %xmm1\n  movdqu 32(%rdi), %xmm2\n  movdqu 48(%rdi), %xmm3\n"
        "  movdqu 64(%rdi), %xmm4\n  movdqu 80(%rdi), %xmm5\n  movdqu 96(%rdi), %xmm6\n  movdqu 112(%rdi), %xmm7\n"
        "  movdqu 128(%rdi), %xmm8\n  movdqu 144(%rdi), %xmm9\n  movdqu 160(%rdi), %xmm10\n  movdqu 176(%rdi), %xmm11\n"
        "  movdqu 192(%rdi), %xmm12\n  movdqu 208(%rdi), %xmm13\n  movdqu 224(%rdi), %xmm14\n  movdqu 240(%rdi), %xmm15\n"
        "  ldmxcsr 256(%rdi)\n"
        "  fldcw 260(%rdi)\n"
        "  fldl 264(%rdi)\n"
        "1: pause\n"
        "  decq %rcx\n"
        "  jz 2f\n"
        "  cmpl $0, (%rdx)\n"
        "  je 1b\n"
        "2:\n"
        "  movdqu %xmm0, 0(%rsi)\n  movdqu %xmm1, 16(%rsi)\n  movdqu %xmm2, 32(%rsi)\n  movdqu %xmm3, 48(%rsi)\n"
        "  movdqu %xmm4, 64(%rsi)\n  movdqu %xmm5, 80(%rsi)\n  movdqu %xmm6, 96(%rsi)\n  movdqu %xmm7, 112(%rsi)\n"
        "  movdqu %xmm8, 128(%rsi)\n  movdqu %xmm9, 144(%rsi)\n  movdqu %xmm10, 160(%rsi)\n  movdqu %xmm11, 176(%rsi)\n"
        "  movdqu %xmm12, 192(%rsi)\n  movdqu %xmm13, 208(%rsi)\n  movdqu %xmm14, 224(%rsi)\n  movdqu %xmm15, 240(%rsi)\n"
        "  stmxcsr 256(%rsi)\n"
        "  fnstcw 260(%rsi)\n"
        "  fstpl 264(%rsi)\n"
        "  fldcw 8(%rsp)\n"
        "  ldmxcsr (%rsp)\n"
        "  addq $24, %rsp\n"
        "  ret\n"
        ".size fpu_hold, .-fpu_hold\n");

static volatile int fpu_flag, fpu_handled;
static volatile double fpu_sum;

static void h_fpu(int s)
{
    (void)s;
    /* Every register overwritten, with SSE and x87 arithmetic too. */
    static const uint32_t rc = 0x1f80u | 0x2000u;
    static const uint16_t cw = 0x037f;
    __asm__ volatile("pcmpeqd %%xmm0, %%xmm0\n pcmpeqd %%xmm1, %%xmm1\n pcmpeqd %%xmm2, %%xmm2\n pcmpeqd %%xmm3, %%xmm3\n"
                     "pcmpeqd %%xmm4, %%xmm4\n pcmpeqd %%xmm5, %%xmm5\n pcmpeqd %%xmm6, %%xmm6\n pcmpeqd %%xmm7, %%xmm7\n"
                     "pcmpeqd %%xmm8, %%xmm8\n pcmpeqd %%xmm9, %%xmm9\n pcmpeqd %%xmm10, %%xmm10\n pcmpeqd %%xmm11, %%xmm11\n"
                     "pcmpeqd %%xmm12, %%xmm12\n pcmpeqd %%xmm13, %%xmm13\n pcmpeqd %%xmm14, %%xmm14\n pcmpeqd %%xmm15, %%xmm15\n"
                     "ldmxcsr %0\n fninit\n fldcw %1\n fld1\n fld1\n faddp\n fstp %%st(0)\n"
                     :
                     : "m"(rc), "m"(cw)
                     : "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12",
                       "xmm13", "xmm14", "xmm15", "st", "st(1)", "st(2)", "st(3)", "st(4)", "st(5)", "st(6)", "st(7)");
    volatile double a = 1.5, b = 2.25;
    fpu_sum = fpu_sum + a * b;
    __asm__ volatile("ldmxcsr %0" : : "m"(rc)); /* (left as the handler's: it must not reach the thread) */
    __atomic_add_fetch(&fpu_handled, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&fpu_flag, 1, __ATOMIC_SEQ_CST);
}

struct fpu_run {
    struct fpu_img in, out;
    volatile int ready, done;
};

static void *fpu_thread(void *arg)
{
    struct fpu_run *f = arg;
    __atomic_store_n(&f->ready, 1, __ATOMIC_SEQ_CST);
    fpu_hold(&f->in, &f->out, &fpu_flag, 20000000000ull);
    __atomic_store_n(&f->done, 1, __ATOMIC_SEQ_CST);
    return NULL;
}

#define FPU_ROUNDS 100

/* The x87 operand pointer (FXSAVE's bytes 16-23, the 64-bit form) through
 * a handler. sigreturn must put back what the handler's entry saved in the
 * same form: with the 32-bit FXRSTOR the half of a pointer above 4 GB is
 * lost (bytes 20-21 are read as a selector, the rest dropped). The operand
 * is in a page mapped above 4 GB. (The instruction pointer has the same
 * fault and can't show it: mm maps nothing executable above 4 GB, EACCES,
 * and the program's text is below.) Not every machine keeps the pointer
 * after an instruction that raised nothing (QEMU's emulation of some
 * versions keeps none; newer CPUs keep the operand's only at an unmasked
 * exception), so it is done twice: plainly, and with an instruction that
 * raises the invalid-operation exception, unmasked (a signalling NaN
 * loaded; nothing waits on the x87 before fninit clears it, so no trap
 * comes). What this machine keeps is said, and only that is compared. */
static volatile int fip_handled;

static void h_fip(int s)
{
    (void)s;
    /* An x87 instruction of the handler's own, its operand below 4 GB. */
    static double low = 2.5;
    __asm__ volatile("fldl %0\n fstp %%st(0)" : : "m"(low) : "st");
    fip_handled++;
}

struct fx_img {
    uint8_t b[512];
} __attribute__((aligned(64)));

static uint64_t fx_word(const struct fx_img *f, int at)
{
    uint64_t v;
    memcpy(&v, f->b + at, 8);
    return v;
}

static void test_fpu_pointers(void)
{
    static struct fx_img before[2], after[2];
    static const uint16_t cw_invalid_unmasked = 0x037e;
    uint64_t *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    int mapped = page != MAP_FAILED, map_errno = mapped ? 0 : errno;
    int high = mapped && ((uintptr_t)page >> 32) != 0;
    int keeps[2] = {0, 0}, same[2] = {0, 0};
    fip_handled = 0;
    (void)signal(SIGUSR1, h_fip);
    if (mapped) {
        page[0] = 0x3ff8000000000000ull; /* 1.5 */
        page[1] = 0x7ff4000000000000ull; /* a signalling NaN */
        /* Plainly. */
        __asm__ volatile("fninit\n fldl (%1)\n fstp %%st(0)\n fxsave64 %0" : "=m"(before[0]) : "r"(&page[0]) : "memory", "st");
        (void)raise(SIGUSR1);
        __asm__ volatile("fxsave64 %0\n fninit" : "=m"(after[0]) : : "memory", "st");
        /* With the exception pending. */
        __asm__ volatile("fninit\n fldcw %2\n fldl (%1)\n fxsave64 %0"
                         : "=m"(before[1])
                         : "r"(&page[1]), "m"(cw_invalid_unmasked)
                         : "memory", "st");
        (void)raise(SIGUSR1);
        __asm__ volatile("fxsave64 %0\n fninit" : "=m"(after[1]) : : "memory", "st");
        for (int i = 0; i < 2; i++) {
            keeps[i] = fx_word(&before[i], 16) == (uint64_t)(uintptr_t)&page[i];
            same[i] = fx_word(&after[i], 16) == fx_word(&before[i], 16) && fx_word(&after[i], 8) == fx_word(&before[i], 8);
        }
    }
    check(mapped && high && fip_handled == 2 && (!keeps[0] || same[0]) && (!keeps[1] || same[1]),
          "the FPU: the x87 operand pointer, above 4 GB, as it was after a handler that ran an x87 instruction of its own "
          "(compared where this machine keeps it: said below)");
    note("the page mapped (its errno if not), handlers run", mapped ? 1 : -map_errno, fip_handled);
    note("this machine keeps the operand pointer: after a plain instruction, after one that raised an unmasked exception", keeps[0], keeps[1]);
    note_hex("plain: the operand pointer before, after", fx_word(&before[0], 16), fx_word(&after[0], 16));
    note_hex("plain: the instruction pointer before, after", fx_word(&before[0], 8), fx_word(&after[0], 8));
    note_hex("exception: the operand pointer before, after", fx_word(&before[1], 16), fx_word(&after[1], 16));
    note_hex("exception: the instruction pointer before, after", fx_word(&before[1], 8), fx_word(&after[1], 8));
    if (mapped) {
        (void)munmap(page, 4096);
    }
    (void)signal(SIGUSR1, h_plain);
}

static void test_fpu(void)
{
    static struct fpu_run f;
    struct fpu_img ref;
    (void)signal(SIGUSR1, h_fpu);
    int bad = 0, handled0 = fpu_handled = 0, unsignalled = 0;
    for (int round = 0; round < FPU_ROUNDS; round++) {
        for (unsigned i = 0; i < 16; i++) {
            for (unsigned j = 0; j < 16; j++) {
                f.in.xmm[i][j] = (uint8_t)(0x10u * i + j + (unsigned)round);
            }
        }
        f.in.mxcsr = 0x1f80u | 0x6000u; /* round toward zero */
        f.in.cw = 0x0f7f;               /* x87: toward zero */
        f.in.st0 = 3.14159265358979 + round;
        /* What comes out with no signal (the flag set already). */
        fpu_flag = 1;
        memset(&ref, 0, sizeof ref);
        fpu_hold(&f.in, &ref, &fpu_flag, 10);
        fpu_flag = 0;
        f.ready = f.done = 0;
        memset(&f.out, 0, sizeof f.out);
        pthread_t th;
        int ce = pthread_create(&th, NULL, fpu_thread, &f);
        if (ce != 0) {
            /* No thread: said, with what else can't be had, and no
             * further round (the check fails). */
            void *m = mmap(NULL, 8u << 20, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
            thread_t kt = MACH_PORT_NULL;
            kern_return_t kr = thread_create(mach_task_self(), &kt);
            mach_port_t port = MACH_PORT_NULL;
            kern_return_t pr = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &port);
            note("FPU: pthread_create refused in a round, its error", round, ce);
            note("FPU:   then: 8 MiB can be mapped, thread_create's result", m != MAP_FAILED, kr);
            note("FPU:   then: mach_port_allocate's result, 0", pr, 0);
            bad++;
            break;
        }
        (void)wait_for(&f.ready, 2000);
        if (round % 2) {
            sched_yield();
        }
        handled0 = fpu_handled;
        if (pthread_kill(th, SIGUSR1) != 0) {
            unsignalled++;
            fpu_flag = 1;
        }
        pthread_join(th, NULL);
        if (fpu_handled != handled0 + 1 || memcmp(&f.out, &ref, sizeof ref) != 0 || memcmp(f.out.xmm, f.in.xmm, sizeof f.in.xmm) != 0 ||
            f.out.mxcsr != f.in.mxcsr || f.out.cw != f.in.cw) {
            if (bad == 0) {
                note("FPU: first bad round, xmm0's first byte", round, f.out.xmm[0][0]);
                note("FPU: mxcsr, cw", (long)f.out.mxcsr, f.out.cw);
                note("FPU: handlers run in the round, out differs from the unsignalled run's", fpu_handled - handled0, memcmp(&f.out, &ref, sizeof ref) != 0);
                note("FPU: xmm differ from what was loaded, st(0) differs", memcmp(f.out.xmm, f.in.xmm, sizeof f.in.xmm) != 0, f.out.st0 != ref.st0);
                for (unsigned i = 0; i < 16; i++) {
                    if (memcmp(f.out.xmm[i], f.in.xmm[i], 16) != 0) {
                        note("FPU: a register that differs, its first byte", (long)i, f.out.xmm[i][0]);
                        note("FPU: its bytes 8 and 15", f.out.xmm[i][8], f.out.xmm[i][15]);
                    }
                }
            }
            bad++;
        }
    }
    check(bad == 0 && unsignalled == 0 && fpu_handled == FPU_ROUNDS,
          "the FPU: XMM0-15, MXCSR, the x87 control word and st(0) as they were after a handler that overwrote them all, 100 times");
    (void)signal(SIGUSR1, h_plain);
}

/* ---- 10. the message port's checks ---- */

extern mach_port_t _hurd_msgport;

static void test_msgport(void)
{
    mach_port_t msg = _hurd_msgport, stranger = MACH_PORT_NULL;
    int ok = MACH_PORT_VALID(msg) && mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &stranger) == KERN_SUCCESS &&
             mach_port_insert_right(mach_task_self(), stranger, stranger, MACH_MSG_TYPE_MAKE_SEND) == KERN_SUCCESS;
    reset();
    (void)signal(SIGUSR1, h_plain);
    /* msg_sig_post: the reference port must be the task's (or one of the
     * Hurd's other proofs: none of them a stranger's port, or none). */
    error_t e1 = ok ? msg_sig_post(msg, SIGUSR1, 0, stranger) : 0;
    error_t e2 = ok ? msg_sig_post(msg, SIGUSR1, 0, MACH_PORT_NULL) : 0;
    error_t e3 = ok ? msg_sig_post_untraced(msg, SIGUSR1, 0, stranger) : 0;
    error_t e4 = ok ? msg_sig_post(msg, SIGCONT, 0, stranger) : 0;
    int none = h_count == 0;
    error_t e5 = ok ? msg_sig_post(msg, SIGUSR1, 0, mach_task_self()) : 1;
    check(ok && e1 == EPERM && e2 == EPERM && e3 == EPERM && e4 == EPERM && none && e5 == 0 && h_count == 1,
          "msg_sig_post with a stranger's port, or none, as its proof: EPERM, nothing delivered; with the task's: delivered");
    error_t e6 = msg_sig_post(msg, -1, 0, mach_task_self());
    error_t e7 = msg_sig_post(msg, 65, 0, mach_task_self());
    error_t e8 = msg_sig_post(msg, 0x7fffffff, 0, mach_task_self());
    error_t e9 = msg_sig_post(msg, 0, 0, mach_task_self());
    check(e6 == EINVAL && e7 == EINVAL && e8 == EINVAL && e9 == 0 && h_count == 1,
          "msg_sig_post with a signal number out of range: EINVAL (0: nothing, no error)");
    note("their errors", e6, e7);

    /* The routines AUTHCHECK guards, and msg_proc_newids and
     * msg_describe_ports (the task's port). */
    int v = -1;
    mach_port_t p = MACH_PORT_NULL;
    mach_msg_type_number_t n = 0;
    int *ints = NULL;
    mach_port_t *ports = NULL;
    char *text = NULL;
    unsigned refused = 0, asked = 0, unserved = 0;
#define REFUSED(call)                                \
    do {                                             \
        error_t e_ = (call);                         \
        asked++;                                     \
        if (e_ == EPERM) {                           \
            refused++;                               \
        } else {                                     \
            note("not EPERM: " #call, (long)e_, k);  \
        }                                            \
    } while (0)
/* The routines that carry arrays of ports aren't served on Joist at all
 * (joistmig's messages carry none: their stubs are MIG_BAD_ARGUMENTS). */
#define UNSERVED(call)                               \
    do {                                             \
        error_t e_ = (call);                         \
        if (e_ == MIG_BAD_ARGUMENTS) {               \
            unserved++;                              \
        } else {                                     \
            note("served? " #call, (long)e_, k);     \
        }                                            \
    } while (0)
    for (int k = 0; k < 2; k++) {
        mach_port_t who = k == 0 ? stranger : MACH_PORT_NULL;
        REFUSED(msg_get_init_int(msg, who, INIT_UMASK, &v));
        REFUSED(msg_set_init_int(msg, who, INIT_UMASK, 077));
        REFUSED(msg_get_init_ints(msg, who, &ints, &n));
        REFUSED(msg_set_init_ints(msg, who, &v, 1));
        REFUSED(msg_get_init_port(msg, who, INIT_PORT_CWDIR, &p));
        REFUSED(msg_set_init_port(msg, who, INIT_PORT_CWDIR, MACH_PORT_NULL, MACH_MSG_TYPE_COPY_SEND));
        UNSERVED(msg_get_init_ports(msg, who, &ports, &n));
        UNSERVED(msg_set_init_ports(msg, who, &p, MACH_MSG_TYPE_COPY_SEND, 0));
        REFUSED(msg_get_fd(msg, who, 1, &p));
        REFUSED(msg_set_fd(msg, who, 1, MACH_PORT_NULL, MACH_MSG_TYPE_COPY_SEND));
        REFUSED(msg_set_env_variable(msg, who, "SIGNALS_TEST", "1", 1));
        REFUSED(msg_set_environment(msg, who, "A=1", 4));
        UNSERVED(msg_get_dtable(msg, who, &ports, &n));
        REFUSED(msg_proc_newids(msg, who, 1, 1, 0));
        UNSERVED(msg_describe_ports(msg, who, &p, 0, &text, &n));
        int id = 0;
        REFUSED(msg_del_auth(msg, who, &id, 1, &id, 1));
    }
    {
        int k = 2; /* the task's port: unserved all the same */
        UNSERVED(msg_get_init_ports(msg, mach_task_self(), &ports, &n));
        UNSERVED(msg_get_dtable(msg, mach_task_self(), &ports, &n));
    }
#undef REFUSED
#undef UNSERVED
    mode_t um = umask(022);
    (void)umask(um);
    check(refused == asked && asked == 24 && unserved == 10 && v == -1 && p == MACH_PORT_NULL && getenv("SIGNALS_TEST") == NULL &&
              getenv("A") == NULL && um == 022,
          "12 routines of the message port, each with a stranger's port and with none where the task's or the auth port belongs: EPERM, nothing done; the 4 with arrays of ports MIG_BAD_ARGUMENTS whoever asks");
    /* What the Hurd serves to whoever has the message port. */
    char *val = NULL;
    mach_msg_type_number_t vlen = 0;
    error_t ge = msg_get_env_variable(msg, "JOIST", &val, &vlen);
    check(ge == 0 && val != NULL && vlen >= 6 && memcmp(val, "phase5", 6) == 0,
          "msg_get_env_variable answers whoever has the message port, as on the Hurd (no proof is asked for)");
    note("its error, length", ge, (long)vlen);
    /* With the task's port they serve. */
    v = -1;
    error_t g1 = msg_get_init_int(msg, mach_task_self(), INIT_UMASK, &v);
    error_t g2 = msg_get_init_int(msg, mach_task_self(), 1000, &v);
    error_t g3 = msg_get_init_int(msg, mach_task_self(), -1, &v);
    error_t g4 = msg_get_init_port(msg, mach_task_self(), 1000, &p);
    error_t g5 = msg_get_fd(msg, mach_task_self(), 100000, &p);
    check(g1 == 0 && v == 022 && g2 == EINVAL && g3 == EINVAL && g4 == EINVAL && g5 == EBADF,
          "with the task's port: msg_get_init_int answers; an index out of range EINVAL, a descriptor out of range EBADF");
    note("their errors", g2, g5);

    /* A message that isn't the message port's: shaped as a fault's (kind
     * 1, a code, an address, a pc), sent to the message port. Faults come
     * on a port of their own that only the kernel and mm have. */
    uint64_t buf[4];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.buf = buf;
    m.r[0] = 1u | (0x0bull << 48) | 0x10000u;
    m.r[1] = 0x1234;
    m.r[2] = 6;
    m.r[3] = 0x400000;
    int before = h_count;
    int r = ok ? __joist_mig_call(msg, &m) : -1;
    check(r == 0 && (int32_t)(uint32_t)m.r[0] == MIG_BAD_ID && h_count == before,
          "a forged fault message to the message port: MIG_BAD_ID, no signal");
    (void)mach_port_mod_refs(mach_task_self(), stranger, MACH_PORT_RIGHT_SEND, -1);
    (void)mach_port_mod_refs(mach_task_self(), stranger, MACH_PORT_RIGHT_RECEIVE, -1);
}

/* ---- 10b. procstub trusts no argument ---- */

static void test_procstub(void)
{
    /* Each asked on the program's own process port, with arguments
     * procstub must refuse (user/procstub/proctab.c checks them; its host
     * test has the table's side). Nothing of the process's record may
     * change: its pid, group and message port are as before at the end,
     * and it is neither stopped nor gone for procstub (kill of itself
     * still finds it). */
    process_t proc = getproc();
    mach_port_t port = MACH_PORT_NULL, sess = MACH_PORT_NULL, task = MACH_PORT_NULL;
    pid_t me = getpid(), got = -1, pp = -1, pg = -1;
    int orphaned = -1;
    pid_t small[2], *pids = small;
    mach_msg_type_number_t npids = 2;
    unsigned bad = 0, asked = 0;
#define WANT(call, err)                                  \
    do {                                                 \
        error_t e_ = (call);                             \
        asked++;                                         \
        if (e_ != (err)) {                               \
            bad++;                                       \
            note("procstub: " #call, (long)e_, (long)(err)); \
        }                                                \
    } while (0)
    /* Pids: none, negative, the largest, one never given, pid 1. */
    WANT(proc_getmsgport(proc, 0, &port), ESRCH);
    WANT(proc_getmsgport(proc, -1, &port), ESRCH);
    WANT(proc_getmsgport(proc, 0x7fffffff, &port), ESRCH);
    WANT(proc_getmsgport(proc, (pid_t)0x80000000u, &port), ESRCH);
    WANT(proc_getmsgport(proc, 1, &port), ESRCH);
    WANT(proc_getmsgport(proc, 99, &port), ESRCH);
    WANT(proc_getpgrp(proc, -7, &pg), ESRCH);
    WANT(proc_getpgrp(proc, 99, &pg), ESRCH);
    WANT(proc_getsid(proc, -7, &pg), ESRCH);
    WANT(proc_getsid(proc, 0x7fffffff, &pg), ESRCH);
    /* Process groups: negative, none such. */
    WANT(proc_getpgrppids(proc, -1, &pids, &npids), EINVAL);
    npids = 2;
    pids = small;
    WANT(proc_getpgrppids(proc, (pid_t)0x80000000u, &pids, &npids), EINVAL);
    npids = 2;
    pids = small;
    WANT(proc_getpgrppids(proc, 99, &pids, &npids), ESRCH);
    /* Signal numbers and wait statuses. */
    WANT(proc_mark_stop(proc, 0, 0), EINVAL);
    WANT(proc_mark_stop(proc, -1, 0), EINVAL);
    WANT(proc_mark_stop(proc, 65, 0), EINVAL);
    WANT(proc_mark_stop(proc, 0x7fffffff, 0), EINVAL);
    WANT(proc_mark_exit(proc, W_STOPCODE(SIGSTOP), 0), EINVAL);
    WANT(proc_mark_exit(proc, 0x10000, 0), EINVAL);
    WANT(proc_mark_exit(proc, -1, 0), EINVAL);
    /* proc_dostop without the thread to leave running; proc_setowner's flag. */
    WANT(proc_dostop(proc, MACH_PORT_NULL), EINVAL);
    WANT(proc_setowner(proc, 0, 7), EINVAL);
    WANT(proc_setowner(proc, 0, -1), EINVAL);
    /* Step 6's routines: proc_pid2task of nobody; proc_setpgrp of nobody,
     * of a pid that isn't a child, into a negative group, and of this
     * process, which leads its session (EPERM). */
    WANT(proc_pid2task(proc, 99, &task), ESRCH);
    WANT(proc_pid2task(proc, -7, &task), ESRCH);
    WANT(proc_setpgrp(proc, 99, 0), ESRCH);
    WANT(proc_setpgrp(proc, 1, 0), ESRCH);
    WANT(proc_setpgrp(proc, 0, -1), EINVAL);
    WANT(proc_setpgrp(proc, 0, 0), EPERM);
    /* A routine procstub doesn't serve (0034: MIG_BAD_ID, as the stub gives it:
     * kill makes it EOPNOTSUPP), and a port of its that is no process (the session's). */
    WANT(proc_getloginid(proc, me, &pg), MIG_BAD_ID);
    WANT(proc_getsidport(proc, &sess), 0);
    if (MACH_PORT_VALID(sess)) {
        WANT(proc_getpids(sess, &got, &pp, &orphaned), EOPNOTSUPP);
        WANT(proc_mark_exit(sess, 0, 0), EOPNOTSUPP);
        WANT(proc_getmsgport(sess, me, &port), EOPNOTSUPP);
    }
#undef WANT
    /* Messages that aren't the stubs': proc_mark_stop's number with no
     * arguments, with too many, and a number that is nobody's. */
    uint64_t buf[8];
    struct joist_mig_msg m;
    int raw[4];
    int32_t code[4];
    for (int k = 0; k < 4; k++) {
        memset(&m, 0, sizeof m);
        memset(buf, 0, sizeof buf);
        m.buf = buf;
        m.r[0] = k == 2 ? 24999u : 24023u; /* 24023: proc_mark_stop */
        if (k == 1) {
            /* Three ints where it takes two (each in a word of its own:
             * 20 bytes of body). */
            m.r[0] |= (uint64_t)20 << 32;
            m.r[1] = SIGSTOP;
            m.r[2] = 0;
            m.r[3] = SIGSTOP;
        }
        if (k == 3) {
            /* A length that isn't what came: 4 MiB of body, no words. */
            m.r[0] |= (uint64_t)0x400000 << 32;
            m.r[1] = SIGSTOP;
        }
        raw[k] = __joist_mig_call(proc, &m);
        code[k] = raw[k] == 0 ? (int32_t)(uint32_t)m.r[0] : 0;
    }
    note("raw messages: no arguments, too many", code[0], code[1]);
    note("raw messages: nobody's number, a false length", code[2], code[3]);
    /* As before, for procstub and for the program. */
    got = pp = -1;
    error_t e1 = proc_getpids(proc, &got, &pp, &orphaned);
    mach_port_t mine = MACH_PORT_NULL;
    error_t e2 = proc_getmsgport(proc, me, &mine);
    reset();
    (void)signal(SIGUSR1, h_plain);
    int kr = kill(me, SIGUSR1);
    check(bad == 0 && asked >= 25 && port == MACH_PORT_NULL && task == MACH_PORT_NULL,
          "procstub refuses bad pids (ESRCH), process groups, signal numbers, wait statuses and flags (EINVAL), a session's leader's setpgid (EPERM), a routine it doesn't serve (MIG_BAD_ID, decision 0034) and a port that is no process (EOPNOTSUPP)");
    check(raw[0] == 0 && raw[1] == 0 && raw[2] == 0 && raw[3] == 0 && code[0] == MIG_BAD_ARGUMENTS && code[1] == MIG_BAD_ARGUMENTS &&
              code[2] == MIG_BAD_ID && code[3] == MIG_BAD_ARGUMENTS,
          "procstub: a routine's number with no arguments, too many, or a false length MIG_BAD_ARGUMENTS, a number that is nobody's MIG_BAD_ID");
    check(e1 == 0 && got == me && pp == 1 && e2 == 0 && mine == _hurd_msgport && kr == 0 && h_count == 1,
          "procstub: the process is as it was after them (its pids, its message port; kill of itself finds it)");
    if (MACH_PORT_VALID(mine)) {
        (void)mach_port_deallocate(mach_task_self(), mine);
    }
    if (MACH_PORT_VALID(sess)) {
        (void)mach_port_deallocate(mach_task_self(), sess);
    }
}

/* ---- 11 and 12. the other process ---- */

#define V_TICK "/tmp/sigv.tick"
#define V_CMD  "/tmp/sigv.cmd"

struct v_tick {
    uint64_t n, conts, pid, ppid, usr2, terms;
};

static volatile int v_conts, v_usr2, v_terms;
static void h_cont(int s)
{
    (void)s;
    __atomic_add_fetch(&v_conts, 1, __ATOMIC_SEQ_CST);
}
static void h_v_usr2(int s)
{
    (void)s;
    __atomic_add_fetch(&v_usr2, 1, __ATOMIC_SEQ_CST);
}
static void h_v_term(int s)
{
    (void)s;
    __atomic_add_fetch(&v_terms, 1, __ATOMIC_SEQ_CST);
}

/* "glibctest sigvictim". */
static int victim_run(void)
{
    (void)signal(SIGCONT, h_cont);
    (void)signal(SIGUSR2, h_v_usr2); /* (before its first count: test_other's signals find them) */
    (void)signal(SIGTERM, h_v_term);
    int fd = open(V_TICK, O_CREAT | O_RDWR, 0644);
    if (fd < 0) {
        gt_say("sigvictim: FAILED to open its file\n");
        return 1;
    }
    struct v_tick t = {0, 0, (uint64_t)getpid(), (uint64_t)getppid(), 0, 0};
    for (;;) {
        t.n++;
        t.conts = (uint64_t)v_conts;
        t.usr2 = (uint64_t)v_usr2;
        t.terms = (uint64_t)v_terms;
        if (pwrite(fd, &t, sizeof t, 0) != (ssize_t)sizeof t) {
            gt_say("sigvictim: FAILED to write\n");
            return 1;
        }
        sleep_ms(3);
        int c = open(V_CMD, O_RDONLY);
        if (c < 0) {
            continue;
        }
        char cmd = 0;
        (void)read(c, &cmd, 1);
        (void)close(c);
        if (cmd == 0) {
            continue; /* not written yet */
        }
        (void)unlink(V_CMD);
        switch (cmd) {
        case 's':
            gt_say("sigvictim: stopping itself (SIGSTOP)\n");
            (void)raise(SIGSTOP);
            gt_say("sigvictim: continued\n");
            break;
        case 'c':
            /* The asker stops itself; continued from here a while later. */
            sleep_ms(300);
            if (kill((pid_t)t.ppid, SIGCONT) != 0) {
                gt_say("sigvictim: FAILED to continue its parent\n");
            }
            break;
        case 'u': {
            /* A signal to another process (step 6: any process may). */
            errno = 0;
            int r = kill((pid_t)t.ppid, SIGUSR1);
            gt_say(r == 0 ? "sigvictim: SIGUSR1 to its parent sent ok\n" : "sigvictim: SIGUSR1 to its parent FAILED\n");
            break;
        }
        case 'f':
            gt_say("sigvictim: a fault, SIGSEGV at its default\n");
            *(volatile char *)(uintptr_t)0x40 = 1;
            gt_say("sigvictim: FAILED: still here after the fault\n");
            break;
        default:
            break;
        }
    }
}

static int v_fd = -1;

static int v_read(struct v_tick *t)
{
    return pread(v_fd, t, sizeof *t, 0) == (ssize_t)sizeof *t;
}

static int v_ask(char cmd)
{
    /* Made under another name: the other never sees it empty. */
    int fd = open(V_CMD ".new", O_CREAT | O_WRONLY | O_TRUNC, 0644);
    int ok = fd >= 0 && write(fd, &cmd, 1) == 1;
    (void)close(fd);
    return ok && rename(V_CMD ".new", V_CMD) == 0;
}

/* Whether the other's count moves within MS ms. */
static int v_moves(int ms)
{
    struct v_tick a, b;
    if (!v_read(&a)) {
        return -1;
    }
    for (int i = 0; i < ms; i += 5) {
        sleep_ms(5);
        if (v_read(&b) && b.n != a.n) {
            return 1;
        }
    }
    return 0;
}

static volatile int spin_stop;
static volatile uint64_t spin_gap;

static void *spinner(void *arg)
{
    (void)arg;
    uint64_t last = now_ns(), gap = 0;
    while (!__atomic_load_n(&spin_stop, __ATOMIC_SEQ_CST)) {
        uint64_t n = now_ns();
        if (n - last > gap) {
            gap = n - last;
        }
        last = n;
        sched_yield();
    }
    spin_gap = gap;
    return NULL;
}

static void test_other(void)
{
    struct v_tick t = {0, 0, 0, 0, 0, 0};
    for (int i = 0; i < 3000 && v_fd < 0; i++) {
        v_fd = open(V_TICK, O_RDONLY);
        if (v_fd < 0) {
            sleep_ms(2);
        }
    }
    int alive = v_fd >= 0 && v_moves(3000) == 1 && v_read(&t);
    check(alive && (pid_t)t.pid == other_pid && (pid_t)t.ppid == getpid() && getpgid(other_pid) == getpgrp() && getsid(other_pid) == getsid(0),
          "the other process: procstub's second (its pid, its parent this one, the same process group and session), at work");
    if (!alive) {
        return;
    }
    /* Step 6 (the design's item 6): any process may signal any other.
     * SIGUSR2 to it by its pid and by the group, SIGTERM (its handlers
     * count them), its SIGUSR1 to this one; both go on. SIGKILL ends a
     * process: fork mode's ("kill of a child"), not here, where the
     * other is needed to the end. */
    struct v_tick t0v, t1v;
    (void)v_read(&t0v);
    reset();
    (void)signal(SIGUSR2, h_plain);
    errno = 0;
    int r = kill(other_pid, SIGUSR2);
    int e = errno;
    /* The second SIGUSR2 only once the first has been handled there: a
     * signal like it isn't queued, so one sent while the first is still
     * pending is the same one (POSIX; seen once in 12 boots on 4 emulated
     * CPUs: the other's handler ran once). */
    int got_first = 0;
    for (int i = 0; i < 400 && !got_first; i++) {
        got_first = v_read(&t1v) && t1v.usr2 == t0v.usr2 + 1;
        if (!got_first) {
            sleep_ms(5);
        }
    }
    int r1 = kill(0, SIGUSR2);
    int self_usr2 = h_count;
    errno = 0;
    int r2 = kill(other_pid, SIGTERM);
    int e2 = errno;
    (void)signal(SIGUSR2, SIG_DFL);
    int got_them = 0;
    for (int i = 0; i < 400 && !got_them; i++) {
        sleep_ms(5);
        got_them = v_read(&t1v) && t1v.usr2 == t0v.usr2 + 2 && t1v.terms == t0v.terms + 1;
    }
    check(r == 0 && got_first && r1 == 0 && self_usr2 == 1 && r2 == 0 && got_them,
          "SIGUSR2 to the other process by its pid and by the group, and SIGTERM, reach its handlers (and the group's this one)");
    note("kill's errno by pid, SIGTERM's", e, e2);
    note("the other's SIGUSR2 and SIGTERM handlers ran", (long)(t1v.usr2 - t0v.usr2), (long)(t1v.terms - t0v.terms));
    reset();
    (void)signal(SIGUSR1, h_plain);
    int asked = v_ask('u');
    for (int i = 0; i < 400 && h_count == 0; i++) {
        sleep_ms(5);
    }
    check(asked && h_count == 1 && h_sig == SIGUSR1 && v_moves(2000) == 1,
          "the other process's SIGUSR1 to this one reaches its handler (it says so): both go on");

    /* This program stops itself; the other continues it. */
    pthread_t sp;
    spin_stop = 0;
    spin_gap = 0;
    v_conts = 0;
    (void)signal(SIGCONT, h_cont);
    pthread_create(&sp, NULL, spinner, NULL);
    sleep_ms(20);
    asked = v_ask('c');
    uint64_t t0 = now_ns();
    r = raise(SIGSTOP);
    uint64_t dt = (now_ns() - t0) / 1000000u;
    int conts_at_return = v_conts;
    sleep_ms(20);
    int conts = v_conts;
    __atomic_store_n(&spin_stop, 1, __ATOMIC_SEQ_CST);
    pthread_join(sp, NULL);
    check(asked && r == 0 && dt >= 250 && dt < 10000 && conts == 1 && spin_gap / 1000000u >= 200,
          "SIGSTOP to itself: stopped, every thread (a spinning one saw the gap), until the other process's SIGCONT; its handler ran");
    note("stopped ms, the spinning thread's longest gap ms", (long)dt, (long)(spin_gap / 1000000u));
    note("SIGCONT handlers run when raise returned, and 20 ms later", conts_at_return, conts);
    (void)signal(SIGCONT, SIG_DFL);

    /* The other stops itself; this one continues it. */
    struct v_tick before, after;
    asked = v_ask('s');
    int stopped = 0;
    for (int i = 0; i < 100 && !stopped; i++) {
        stopped = v_moves(150) == 0;
    }
    (void)v_read(&before);
    sleep_ms(200);
    (void)v_read(&after);
    int still = before.n == after.n;
    r = kill(other_pid, SIGCONT);
    int moves = v_moves(3000) == 1;
    sleep_ms(30);
    (void)v_read(&after);
    check(asked && stopped && still && r == 0 && moves && after.conts == before.conts + 1,
          "the other process stops itself (its count stands still) and goes on at this one's SIGCONT (by the session port); its handler ran");

    /* A fault with SIGSEGV at its default ends it. */
    asked = v_ask('f');
    int ended = 0;
    for (int i = 0; i < 100 && !ended; i++) {
        ended = v_moves(150) == 0;
    }
    sleep_ms(100);
    errno = 0;
    r = kill(other_pid, SIGCONT);
    e = errno;
    check(asked && ended && r == -1 && e == ESRCH,
          "the other process ends by a fault with SIGSEGV at its default (the root and procstub say its status); kill of it then: ESRCH");
    note("kill's result, errno", r, e);
    (void)close(v_fd);
}

/* ---- "sigoom" ---- */

/* More memory written than the program may have (glibc's
 * signal/tst-minsigstksz-5 does it with 64 MiB): mm has no page for a
 * fault and passes it on, SIGBUS at its default action: the program must
 * end by it, not hang. */
static int oom_run(void)
{
    size_t n = (size_t)96 << 20;
    volatile char *p = mmap(NULL, n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (p == MAP_FAILED) {
        gt_say("sigoom: FAILED to map\n");
        return 1;
    }
    gt_say("sigoom: writing more pages than there are\n");
    for (size_t i = 0; i < n; i += PG) {
        p[i] = 1;
    }
    gt_say("sigoom: FAILED: still here\n");
    return 1;
}

/* ---- "sigbomb" ---- */

static void h_never(int s)
{
    (void)s;
    gt_say("sigbomb: FAILED: the handler ran\n");
}

static int bomb_run(void)
{
    /* An alternate stack that isn't there: the signal thread faults
     * writing the handler's frame; its own fault is caught, and the
     * program ends by SIGILL (the Hurd's "sigbomb"). */
    char *st = mmap(NULL, 16 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (st == MAP_FAILED) {
        gt_say("sigbomb: FAILED to map\n");
        return 1;
    }
    stack_t ss = {.ss_sp = st, .ss_size = 16 * PG, .ss_flags = 0};
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = h_never;
    sa.sa_flags = SA_ONSTACK;
    if (sigaltstack(&ss, NULL) != 0 || sigaction(SIGUSR1, &sa, NULL) != 0) {
        gt_say("sigbomb: FAILED to set up\n");
        return 1;
    }
    (void)munmap(st, 16 * PG);
    gt_say("sigbomb: a signal whose handler's stack isn't mapped\n");
    (void)raise(SIGUSR1);
    gt_say("sigbomb: FAILED: still here\n");
    return 1;
}

/* An alternate stack that is there: the handler runs on it. */
static volatile uintptr_t alt_sp;
static void h_alt(int s)
{
    (void)s;
    volatile char here = 0;
    alt_sp = (uintptr_t)&here;
    __atomic_add_fetch(&h_count, 1, __ATOMIC_SEQ_CST);
}

static void test_altstack(void)
{
    char *st = mmap(NULL, 16 * PG, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    stack_t ss = {.ss_sp = st, .ss_size = 16 * PG, .ss_flags = 0}, old;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = h_alt;
    sa.sa_flags = SA_ONSTACK;
    reset();
    alt_sp = 0;
    int r = st != MAP_FAILED && sigaltstack(&ss, NULL) == 0 && sigaction(SIGUSR2, &sa, NULL) == 0 && raise(SIGUSR2) == 0;
    int on = alt_sp >= (uintptr_t)st && alt_sp < (uintptr_t)st + 16 * PG;
    ss.ss_flags = SS_DISABLE;
    int r2 = sigaltstack(&ss, &old);
    check(r && h_count == 1 && on && r2 == 0 && old.ss_sp == st && !(old.ss_flags & SS_ONSTACK), "sigaltstack and SA_ONSTACK: the handler ran on the alternate stack");
    (void)signal(SIGUSR2, SIG_DFL);
    if (st != MAP_FAILED) {
        (void)munmap(st, 16 * PG);
    }
}

/* ---- "sigdeaf" ---- */

/* The one case of the `signals` mode that failed once and was not
 * explained (Phase 7 step 5, faults found in review, 3), by itself:
 * SIGDEAF_ROUNDS times in a boot, each round's values said. */
#define SIGDEAF_ROUNDS 10

static int deaf_run(void)
{
    pthread_t wd, s1, s2;
    char line[120];
    int bad = 0;
    (void)pthread_create(&wd, NULL, watchdog, NULL);
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &slow_port) != KERN_SUCCESS ||
        mach_port_insert_right(mach_task_self(), slow_port, slow_port, MACH_MSG_TYPE_MAKE_SEND) != KERN_SUCCESS ||
        pthread_create(&s1, NULL, slow_server, (void *)(uintptr_t)slow_port) != 0 ||
        pthread_create(&s2, NULL, slow_server, (void *)(uintptr_t)slow_port) != 0) {
        gt_say("sigdeaf: FAILED: the slow server\n");
        return 1;
    }
    for (int i = 1; i <= SIGDEAF_ROUNDS; i++) {
        int ok = deaf_case();
        bad += !ok;
        (void)snprintf(line, sizeof line, "sigdeaf: round %d %s\n", i, ok ? "ok" : "FAILED");
        gt_say(line);
    }
    (void)snprintf(line, sizeof line, "sigdeaf: %d rounds, %d FAILED\n", SIGDEAF_ROUNDS, bad);
    gt_say(line);
    gt_say(bad == 0 ? "sigdeaf: all ok\n" : "sigdeaf: FAILED\n");
    return bad != 0;
}

/* ---- "sigbench" ---- */

static volatile int b_count;
static void h_bench(int s)
{
    (void)s;
    b_count++;
}
static volatile uintptr_t b_page;
static void h_bench_fault(int s, siginfo_t *si, void *uc)
{
    (void)s;
    (void)si;
    (void)uc;
    b_count++;
    siglongjmp(fault_env, 1);
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

#define B_ROUNDS 21
#define B_N 2000

static void bench_say(const char *what, uint64_t *per)
{
    char line[200];
    qsort(per, B_ROUNDS, sizeof per[0], cmp_u64);
    (void)snprintf(line, sizeof line, "sigbench: %s: median %lu ns (min %lu, max %lu; %d rounds of %d)\n", what,
                   (unsigned long)per[B_ROUNDS / 2], (unsigned long)per[0], (unsigned long)per[B_ROUNDS - 1], B_ROUNDS, B_N);
    gt_say(line);
}

static int bench_run(void)
{
    static uint64_t per[B_ROUNDS];
    pid_t me = getpid();
    (void)signal(SIGUSR1, h_bench);
    for (int k = 0; k < B_ROUNDS; k++) {
        uint64_t t0 = now_ns();
        for (int i = 0; i < B_N; i++) {
            (void)raise(SIGUSR1);
        }
        per[k] = (now_ns() - t0) / B_N;
    }
    bench_say("raise, its handler run and back", per);
    for (int k = 0; k < B_ROUNDS; k++) {
        uint64_t t0 = now_ns();
        for (int i = 0; i < B_N; i++) {
            (void)kill(me, SIGUSR1);
        }
        per[k] = (now_ns() - t0) / B_N;
    }
    bench_say("kill of itself (procstub asked for the message port), its handler run and back", per);
    int ok = b_count == 2 * B_ROUNDS * B_N;
    /* A fault to its handler: a write to a read-only page; the handler
     * leaves by siglongjmp (sigsetjmp saves the mask: its cost is in). */
    char *ro = mmap(NULL, PG, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
    (void)act(SIGSEGV, h_bench_fault, 0);
    b_count = 0;
    for (int k = 0; k < B_ROUNDS; k++) {
        uint64_t t0 = now_ns();
        for (int i = 0; i < B_N; i++) {
            if (sigsetjmp(fault_env, 1) == 0) {
                *(volatile char *)ro = 1;
            }
        }
        per[k] = (now_ns() - t0) / B_N;
    }
    bench_say("a fault (a write to a read-only page) to its handler, out by siglongjmp", per);
    ok = ok && b_count == B_ROUNDS * B_N;
    /* The same without the fault, for the difference. */
    for (int k = 0; k < B_ROUNDS; k++) {
        uint64_t t0 = now_ns();
        for (int i = 0; i < B_N; i++) {
            if (sigsetjmp(fault_env, 1) == 0) {
                b_page++;
            }
        }
        per[k] = (now_ns() - t0) / B_N;
    }
    bench_say("sigsetjmp alone (saving the mask)", per);
    /* A handler that returns: the page made writable by the handler would
     * cost mm's calls; a breakpoint's handler returns past it. */
    (void)signal(SIGTRAP, h_bench);
    b_count = 0;
    for (int k = 0; k < B_ROUNDS; k++) {
        uint64_t t0 = now_ns();
        for (int i = 0; i < B_N; i++) {
            __asm__ volatile("int3");
        }
        per[k] = (now_ns() - t0) / B_N;
    }
    bench_say("a fault (int3) to its handler and back by sigreturn", per);
    ok = ok && b_count == B_ROUNDS * B_N;
    gt_say(ok ? "sigbench: all ok\n" : "sigbench: FAILED (a handler's count)\n");
    return ok ? 0 : 1;
}

int signals_mode(const char *mode)
{
    if (strcmp(mode, "sigvictim") == 0) {
        return victim_run();
    }
    if (strcmp(mode, "sigbomb") == 0) {
        return bomb_run();
    }
    if (strcmp(mode, "sigbench") == 0) {
        return bench_run();
    }
    if (strcmp(mode, "sigoom") == 0) {
        return oom_run();
    }
    if (strcmp(mode, "sigdeaf") == 0) {
        return deaf_run();
    }
    /* The other process, if the root started one: procstub's second, this
     * one's child. */
    pid_t me = getpid();
    other_pid = getpgid(me + 1) == getpgrp() ? me + 1 : 0;
    int with_other = strcmp(mode, "signals") == 0;
    /* Where every thread is, said once if no check comes for 25 s (a
     * failure's record; it says nothing in a run that goes). */
    pthread_t wd;
    {
        /* (Made with every signal blocked, as it blocks them itself when it
         * runs: no signal to the process is given to it in between.) */
        sigset_t all, was;
        (void)sigfillset(&all);
        (void)pthread_sigmask(SIG_BLOCK, &all, &was);
        (void)pthread_create(&wd, NULL, watchdog, NULL);
        (void)pthread_sigmask(SIG_SETMASK, &was, NULL);
    }
    check(MACH_PORT_VALID(_hurd_msgport) && me == 2 && (!with_other || other_pid == 3), "a process port: a message port, the pid procstub's");
    test_timer_start();
    test_basic();
    test_mask();
    test_wait();
    test_sender();
    test_altstack();
    test_pthread_kill();
    test_names_lock();
    test_lock_wait();
    test_start_end();
    test_ending();
    test_poll_turns();
    test_ended_met();
    test_faults();
    test_timers();
    test_fpu();
    test_fpu_pointers();
    test_msgport();
    test_procstub();
    if (with_other) {
        test_other();
    }
    if (failed) {
        gt_say("signals: FAILED\n");
        return 1;
    }
    gt_say("signals: all ok\n");
    /* SIGTERM's default action ends the program: the root says the status. */
    (void)raise(SIGTERM);
    gt_say("signals: FAILED: still here after SIGTERM\n");
    return 1;
}
