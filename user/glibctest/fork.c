/* SPDX-License-Identifier: GPL-3.0-only */
/* fork.c - "glibctest fork" (Phase 7 step 6; docs/phase7-plan.md, the design
 * of fork, wait and SIGCHLD, item 7): glibc's fork on Joist (sysdeps/joist/
 * _Fork.c), wait and its relatives and SIGCHLD through procstub, kill
 * between processes, in a program with a process port and stubfs (the
 * `stacks` runs' arrangement). Every check reports "fork: <what> ok" (or
 * FAILED) through the kernel's debug write, the last "fork: all ok"; then
 * main returns. A child reports through its exit status (and a line of its
 * own for what failed in it).
 *
 *  1. fork, _exit, waitpid: the status, the pids; WNOHANG; WUNTRACED (a
 *     child stopped by SIGSTOP, then SIGCONT); wait with no child (ECHILD);
 *     500 children one after another and 30 at once; a child killed by
 *     SIGSEGV (WIFSIGNALED); a grandchild left by its parent's end, then
 *     reaped by procstub; a waiter killed in waitpid (procstub holding its
 *     reply) with a zombie and a live child, 70 times.
 *  2. Memory: a write in either is not seen by the other (static data and
 *     the heap); MAP_SHARED of a file seen by both, MAP_PRIVATE of it
 *     copied; a file's page flushed (a truncation) while both map it.
 *     MAP_SHARED of anonymous memory: "glibctest forkanon" (mm keeps
 *     anonymous memory private across its clone: findings).
 *  3. A multithreaded parent (threads at malloc, stdio and the names table
 *     while it forks, and one making and joining threads): the child has
 *     one thread, takes every lock, makes
 *     a thread and forks again; a thread stopped holding a descriptor's
 *     cell (the child uses the descriptor); pthread_atfork's handlers in
 *     order.
 *  4. Ports: the child's capability space read slot by slot after its
 *     start: nothing of the parent's threads (notifications, reply
 *     objects, contexts, threads), of its task, its regions or its receive
 *     rights; a descriptor shared (one offset); the child's own message
 *     port answers (its own kill and its parent's).
 *  5. SIGCHLD with SA_SIGINFO (si_pid, si_status, si_code: exited and
 *     killed), and through sigtimedwait (pending, and waited for); none
 *     of a child already waited for, and a waitpid its own child's
 *     SIGCHLD interrupts returns the child, not EINTR; a
 *     parent that ignores it; a parent whose signal thread is
 *     stopped doesn't stop procstub serving others (0034's deaf client).
 *  6. kill of a child, of the parent, of a group; proc_pid2task's
 *     capability names the task and can't control it.
 *  7. Failures: mm out of pages for the children's page tables (EAGAIN;
 *     the same number again once they are reaped: nothing left behind); a
 *     parent killed between mm's clone and its confirmation (the child
 *     gone with it, nothing left). "glibctest forkfill": the same with mm
 *     out of tasks (a tree of 12).
 *
 * "glibctest forkbench1" and "forkbench64": fork + _exit + waitpid with a
 * parent of 1 MiB and of 64 MiB touched (the design's item 8). */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
/* (glibc's installed hurd/fd.h has `#if defined _LIBC && IS_IN (libc)`,
 * which a compiler outside glibc rejects: IS_IN isn't defined there and an
 * #if's operands are all parsed. Given as glibc's own outside libc.) */
#define IS_IN(lib) 0
#include <hurd/fd.h>
#undef IS_IN
#include <hurd/signal.h>
#include <mach.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int fork_mode(const char *mode);
void gt_say(const char *s);

#define PG 4096u
#define MB (1024u * 1024u)

/* sysdeps/joist/_Fork.c's test hook, and where a fork that failed did. */
extern void (*__joist_fork_test_hook)(void);
extern unsigned int __joist_fork_failed_at, __joist_fork_failed_why;

static int failed;
static const char *at = "start"; /* the test running: the watchdog's */

static void check(int ok, const char *what)
{
    char line[300];
    (void)snprintf(line, sizeof line, "fork: %s %s\n", what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

/* A line for the record: no check. */
static void note(const char *what, long a, long b)
{
    char line[300];
    (void)snprintf(line, sizeof line, "fork: (%s: %ld, %ld)\n", what, a, b);
    gt_say(line);
}

/* In a child: a check that ends in its exit status (child_exit), with a
 * line of its own if it fails. */
static int child_failed;
static void ccheck(int ok, const char *what)
{
    if (!ok) {
        char line[300];
        (void)snprintf(line, sizeof line, "fork: (child %d) %s FAILED\n", (int)getpid(), what);
        gt_say(line);
        child_failed = 1;
    }
}

static void __attribute__((noreturn)) child_exit(int code)
{
    _exit(child_failed ? 99 : code);
}

static void ms(unsigned n)
{
    struct timespec t = {.tv_sec = n / 1000u, .tv_nsec = (long)(n % 1000u) * 1000000L};
    while (nanosleep(&t, &t) != 0 && errno == EINTR) {
    }
}

static uint64_t now_ns(void)
{
    struct timespec t;
    (void)clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

/* Until *P is nonzero, or MS milliseconds: whether it is. */
static int wait_for(volatile int *p, unsigned ms_max)
{
    uint64_t end = now_ns() + (uint64_t)ms_max * 1000000ull;
    while (*p == 0 && now_ns() < end) {
        ms(2);
    }
    return *p != 0;
}

/* waitpid, through EINTR (a handler's signal). */
static pid_t reap(pid_t pid, int *st, int opt)
{
    pid_t w;
    while ((w = waitpid(pid, st, opt)) < 0 && errno == EINTR) {
    }
    return w;
}

/* Joist's cap_read (24): the type, the rights, the identity (0035);
 * nonzero if the slot holds none. */
static uint64_t cap_read(uint64_t slot, uint32_t *type, uint32_t *rights, uint64_t *ident)
{
    register uint64_t r10 __asm__("r10") = 0;
    register uint64_t r8 __asm__("r8") = 0;
    register uint64_t r9 __asm__("r9") = 0;
    uint64_t rax = 24, rdi = slot, rsi = 0, rdx = 0;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+D"(rdi), "+S"(rsi), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9)
                     :
                     : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
    *type = (uint32_t)(rdx & 0xff);
    *rights = (uint32_t)((rdx >> 8) & 0xff);
    *ident = r10;
    return rax;
}

/* A raw call of 4 arguments: the kernel's result. */
static uint64_t sys4(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    register uint64_t r10 __asm__("r10") = a3;
    register uint64_t r8 __asm__("r8") = 0;
    register uint64_t r9 __asm__("r9") = 0;
    uint64_t rax = nr, rdi = a0, rsi = a1, rdx = a2;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+D"(rdi), "+S"(rsi), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9)
                     :
                     : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
    return rax;
}

enum { K_ENDPOINT = 1, K_NOTIFICATION, K_TASK, K_THREAD, K_REPLY, K_SCHED, K_FRAME, K_REGION };
#define K_R_RECV 0x2u
#define K_R_GRANT 0x8u
#define K_E_RIGHTS 4u
#define K_SYS_THREAD_SPAWN 32u
#define K_SYS_THREAD_SUSPEND 34u
#define K_SYS_THREAD_RESUME 35u
#define K_SYS_TASK_DESTROY 31u
#define NAMES 8192u /* glibc's names: JN_LEAF 128 x JN_LEAVES 64 */

/* ---- the shared page: a file of stubfs's, MAP_SHARED in every process ---- */

struct shared {
    volatile int word;     /* test 2 */
    volatile int word2;
    volatile int ready;    /* a child's: it is where the test wants it */
    volatile int go;       /* the parent's: go on */
    volatile int gpid[4];  /* grandchildren's pids */
    volatile int count;    /* grandchildren ready (atomic) */
};
static struct shared *sh;
static int sh_fd = -1;

static void shared_reset(void)
{
    memset((void *)sh, 0, sizeof *sh);
}

/* ---- 1. processes ---- */

static void test_basic(void)
{
    at = "basic";
    pid_t parent = getpid();
    int st = -1;
    pid_t p = fork();
    if (p == 0) {
        ccheck(getpid() != parent && getpid() > 0, "its own pid");
        ccheck(getppid() == parent, "getppid: its parent's pid");
        child_exit(42);
    }
    if (p < 0) {
        note("fork failed: errno, _Fork.c's line", errno, (long)__joist_fork_failed_at);
        note("and what it was told there", (long)__joist_fork_failed_why, 0);
    }
    pid_t w = reap(p, &st, 0);
    check(p > 0 && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 42, "fork, _exit (42), waitpid: the child's pid and status");

    /* The child's standard descriptors: the root gives this program its
     * console with GRANT (p7-exec3; SEND alone until then), so fork can
     * give the child the three, and a child's first write to its standard
     * output is no longer its end (SIGLOST: no descriptor behind it). */
    p = fork();
    if (p == 0) {
        static const char l1[] = "fork: (a child's write to its standard output)\n";
        static const char l2[] = "fork: (a child's write to its standard error)\n";
        ccheck(fcntl(0, F_GETFD) == 0 && fcntl(1, F_GETFD) == 0 && fcntl(2, F_GETFD) == 0, "descriptors 0, 1 and 2 open");
        ccheck(write(1, l1, sizeof l1 - 1u) == (ssize_t)(sizeof l1 - 1u), "write to descriptor 1");
        ccheck(write(2, l2, sizeof l2 - 1u) == (ssize_t)(sizeof l2 - 1u), "write to descriptor 2");
        ccheck(printf("fork: (a child's printf)\n") > 0 && fflush(stdout) == 0, "printf and fflush (stdout)");
        child_exit(43);
    }
    w = reap(p, &st, 0);
    check(p > 0 && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 43,
          "a child writes to its standard output and error (the root's console, passed on by fork): it lives, its status");

    p = fork();
    if (p == 0) {
        ms(300);
        child_exit(7);
    }
    w = reap(p, &st, WNOHANG);
    check(p > 0 && w == 0, "WNOHANG while the child runs: 0");
    w = reap(p, &st, 0);
    check(w == p && WIFEXITED(st) && WEXITSTATUS(st) == 7, "then waitpid: its status (7)");

    p = fork();
    if (p == 0) {
        (void)raise(SIGSTOP);
        child_exit(9);
    }
    w = reap(p, &st, WUNTRACED);
    check(p > 0 && w == p && WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP, "WUNTRACED: the child stopped by SIGSTOP");
    check(kill(p, SIGCONT) == 0, "kill (SIGCONT) of the stopped child");
    w = reap(p, &st, 0);
    check(w == p && WIFEXITED(st) && WEXITSTATUS(st) == 9, "it goes on and ends (9)");

    errno = 0;
    w = wait(&st);
    check(w == -1 && errno == ECHILD, "wait with no child: ECHILD");
}

static void test_many(void)
{
    at = "500";
    int good = 0;
    for (int i = 0; i < 500; i++) {
        pid_t p = fork();
        if (p == 0) {
            _exit(i & 0x7f);
        }
        int st = -1;
        int e = errno;
        pid_t w = p > 0 ? reap(p, &st, 0) : -1;
        int ok1 = w == p && WIFEXITED(st) && WEXITSTATUS(st) == (i & 0x7f);
        if (!ok1 && good == i) {
            /* The first that went wrong, for the record. */
            note("the first bad: its number, fork's result", i, (long)p);
            note("its errno, waitpid's result", p < 0 ? e : errno, (long)w);
            note("its status, _Fork.c's line", st, (long)__joist_fork_failed_at);
            note("what _Fork.c was told there", (long)__joist_fork_failed_why, 0);
        }
        good += ok1;
    }
    check(good == 500, "500 children one after another: each one's status");
    note("forks refused in the 500, mm's last code", (long)(500 - good), (long)__joist_fork_failed_why);
    if (good != 500) {
        note("of 500 good", good, 0);
    }

    at = "30";
    enum { N = 30 };
    pid_t pids[N];
    int seen[N];
    int made = 0;
    for (int i = 0; i < N; i++) {
        seen[i] = 0;
        pids[i] = fork();
        if (pids[i] == 0) {
            ms(10u * (unsigned)(N - i));
            _exit(i + 1);
        }
        made += pids[i] > 0;
    }
    int ok = made == N;
    for (int k = 0; k < made; k++) {
        int st = -1;
        pid_t w;
        while ((w = wait(&st)) < 0 && errno == EINTR) {
        }
        int i = 0;
        while (i < N && pids[i] != w) {
            i++;
        }
        int ok1 = i < N && !seen[i] && WIFEXITED(st) && WEXITSTATUS(st) == i + 1;
        if (ok && !ok1) {
            /* The first that went wrong, for the record. */
            note("30: the first bad wait: its turn, wait's result", k, (long)w);
            note("30: its errno, its status", errno, st);
        }
        ok = ok && ok1;
        if (i < N) {
            seen[i] = 1;
        }
    }
    errno = 0;
    int st;
    pid_t last = wait(&st);
    if (ok && !(last == -1 && errno == ECHILD)) {
        note("30: the wait after: its result, errno", (long)last, errno);
    }
    ok = ok && last == -1 && errno == ECHILD;
    check(ok, "30 children at once: wait gives each one's status once, then ECHILD");
}

static void test_segv(void)
{
    at = "segv";
    pid_t p = fork();
    if (p == 0) {
        *(volatile int *)(uintptr_t)16 = 1;
        child_exit(0);
    }
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(p > 0 && w == p && WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV, "a child killed by SIGSEGV: WIFSIGNALED, WTERMSIG");
}

/* Whether procstub knows PID no more (proc_pid2task: ESRCH; a zombie's
 * answer is no task), within MS milliseconds. */
static int gone(pid_t pid, unsigned ms_max)
{
    uint64_t end = now_ns() + (uint64_t)ms_max * 1000000ull;
    for (;;) {
        task_t t = MACH_PORT_NULL;
        error_t e = proc_pid2task(getproc(), pid, &t);
        if (e == 0 && MACH_PORT_VALID(t)) {
            (void)mach_port_deallocate(mach_task_self(), t);
        }
        if (e == ESRCH) {
            return 1;
        }
        if (now_ns() >= end) {
            return 0;
        }
        ms(5);
    }
}

static void test_orphan(void)
{
    at = "orphan";
    shared_reset();
    pid_t p = fork();
    if (p == 0) {
        pid_t g = fork();
        if (g == 0) {
            (void)wait_for(&sh->go, 5000);
            ms(100);
            _exit(0);
        }
        sh->gpid[0] = g;
        child_exit(g > 0 ? 0 : 1);
    }
    int st = -1;
    pid_t w = reap(p, &st, 0);
    pid_t g = sh->gpid[0];
    task_t t = MACH_PORT_NULL;
    error_t e = g > 0 ? proc_pid2task(getproc(), g, &t) : ESRCH;
    check(w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && g > 0 && e == 0 && MACH_PORT_VALID(t),
          "a grandchild whose parent has ended: still there");
    if (MACH_PORT_VALID(t)) {
        (void)mach_port_deallocate(mach_task_self(), t);
    }
    sh->go = 1;
    check(g > 0 && gone(g, 5000), "when it ends, procstub reaps it (nobody waits for it)");
}

/* A waiter that dies with its reply saved (procstub holds a blocking
 * wait's reply: __joist_mig_reply_hold), and a zombie whose parent dies
 * first: a child A with a zombie Z (ended, not waited for) and a live
 * child G waits for G and is killed there. procstub must drop the held
 * reply, reap Z and give G to pid 1. More rounds than procstub's held
 * replies (PROCSTUB_HELD, 64): a slot left behind each time would refuse
 * the last wait. */
static void test_waiter(void)
{
    at = "waiter";
    enum { ROUNDS = 70 };
    int ok = 1, held = 0;
    for (int r = 0; r < ROUNDS && ok; r++) {
        shared_reset();
        pid_t a = fork();
        if (a == 0) {
            pid_t z = fork();
            if (z == 0) {
                _exit(5);
            }
            pid_t g = fork();
            if (g == 0) {
                for (;;) {
                    pause();
                }
            }
            sh->gpid[0] = z;
            sh->gpid[1] = g;
            ms(10); /* (Z ends meanwhile: a zombie) */
            sh->ready = 1;
            int st = -1;
            (void)waitpid(g, &st, 0); /* held by procstub; killed in it */
            child_exit(1);
        }
        int st = -1;
        int in = a > 0 && wait_for(&sh->ready, 5000);
        ms(40); /* (A into its waitpid) */
        held += in;
        ok = in && kill(a, SIGKILL) == 0 && reap(a, &st, 0) == a && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL;
        pid_t z = sh->gpid[0], g = sh->gpid[1];
        int zgone = z > 0 && gone(z, 5000);
        int ggone = g > 0 && kill(g, SIGKILL) == 0 && gone(g, 5000); /* (whatever came before) */
        ok = ok && zgone && ggone;
    }
    pid_t c = fork();
    if (c == 0) {
        ms(50);
        _exit(6);
    }
    int st = -1;
    ok = ok && c > 0 && reap(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == 6;
    note("waiter rounds with the waiter in place", held, ROUNDS);
    check(ok && held == ROUNDS,
          "a waiter killed in waitpid (its reply held by procstub), 70 times: its zombie reaped, its live child "
          "given to pid 1, a wait after them answered");
}

/* ---- 2. memory ---- */

static volatile int gvar = 1;

static void test_memory(void)
{
    at = "memory";
    gvar = 1;
    unsigned char *heap = malloc(MB);
    if (heap == NULL) {
        check(0, "malloc (1 MiB)");
        return;
    }
    memset(heap, 0x5a, MB);
    shared_reset();
    pid_t p = fork();
    if (p == 0) {
        ccheck(gvar == 1 && heap[0] == 0x5a, "the parent's data as it was at the fork");
        gvar = 2;
        heap[0] = 1;
        sh->ready = 1;
        (void)wait_for(&sh->go, 5000);
        ccheck(gvar == 2 && heap[0] == 1 && heap[MB - 1] == 0x5a, "its own writes, not the parent's after the fork");
        child_exit(0);
    }
    (void)wait_for(&sh->ready, 5000);
    gvar = 3;
    heap[MB - 1] = 0;
    sh->go = 1;
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && gvar == 3 && heap[0] == 0x5a && heap[MB - 1] == 0,
          "a write in either is not seen by the other (static data, 1 MiB of heap)");
    free(heap);

    /* A file MAP_SHARED (the shared page itself) and MAP_PRIVATE. */
    unsigned char *priv = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE, sh_fd, 0);
    shared_reset();
    p = fork();
    if (p == 0) {
        sh->word = 0xabcd;
        ccheck(priv != MAP_FAILED, "mmap");
        if (priv != MAP_FAILED) {
            priv[PG - 1] = 0x11; /* its private copy */
        }
        sh->ready = 1;
        ccheck(wait_for(&sh->word2, 5000), "the parent's write to the shared file seen");
        child_exit(0);
    }
    int seen = wait_for(&sh->ready, 5000) && sh->word == 0xabcd;
    sh->word2 = 1;
    w = reap(p, &st, 0);
    check(priv != MAP_FAILED && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && seen,
          "MAP_SHARED of a file: each one's writes seen by the other");
    check(priv != MAP_FAILED && priv[PG - 1] == 0 && ((volatile unsigned char *)sh)[PG - 1] == 0,
          "MAP_PRIVATE of it: the child's write its own (not in the parent's copy nor the file)");
    if (priv != MAP_FAILED) {
        (void)munmap(priv, PG);
    }

    /* A page flushed while both map it: the file cut to one page and grown
     * again, its second page written before (zeros after, in both). */
    int fd = open("/fork-flush", O_RDWR | O_CREAT | O_TRUNC, 0644);
    int ok = fd >= 0 && ftruncate(fd, 2 * PG) == 0;
    unsigned char *m = ok ? mmap(NULL, 2 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    ok = ok && m != MAP_FAILED;
    if (ok) {
        m[PG] = 0x77;
        (void)msync(m, 2 * PG, MS_SYNC);
    }
    shared_reset();
    p = ok ? fork() : -1;
    if (p == 0) {
        ccheck(m[PG] == 0x77, "the file's second page as the parent wrote it");
        sh->ready = 1;
        (void)wait_for(&sh->go, 5000);
        ccheck(m[PG] == 0, "after the truncation: zeros");
        child_exit(0);
    }
    if (ok) {
        (void)wait_for(&sh->ready, 5000);
        ok = ftruncate(fd, PG) == 0 && ftruncate(fd, 2 * PG) == 0;
        sh->go = 1;
        w = reap(p, &st, 0);
        ok = ok && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && m[PG] == 0;
    }
    check(ok, "a file's page flushed (truncated, grown again) while two tasks map it: zeros in both");
    if (m != MAP_FAILED) {
        (void)munmap(m, 2 * PG);
    }
    if (fd >= 0) {
        (void)close(fd);
        (void)unlink("/fork-flush");
    }
}

/* "glibctest forkanon": MAP_SHARED | MAP_ANONYMOUS seen by both (the
 * design's item 7). */
static int forkanon(void)
{
    volatile int *a = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
    if (a == MAP_FAILED) {
        check(0, "mmap (MAP_SHARED | MAP_ANONYMOUS)");
        return 1;
    }
    a[0] = 0;
    pid_t p = fork();
    if (p == 0) {
        a[0] = 0x1234;
        _exit(0);
    }
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(w == p && a[0] == 0x1234, "MAP_SHARED of anonymous memory: the child's write seen by the parent");
    gt_say(failed ? "forkanon: FAILED\n" : "forkanon: all ok\n");
    return failed;
}

/* ---- the child's first state ---- */

static __thread int tls_word = 1234;

static unsigned mxcsr_get(void)
{
    unsigned v;
    __asm__ volatile("stmxcsr %0" : "=m"(v));
    return v;
}
static void mxcsr_set(unsigned v)
{
    __asm__ volatile("ldmxcsr %0" : : "m"(v));
}
static unsigned short fpucw_get(void)
{
    unsigned short v;
    __asm__ volatile("fnstcw %0" : "=m"(v));
    return v;
}
static void fpucw_set(unsigned short v)
{
    __asm__ volatile("fldcw %0" : : "m"(v));
}

/* The child goes on where the parent called fork (the resume stub, _Fork.c):
 * its TLS base the caller's (a __thread variable at the same address, with
 * the value the parent wrote), its thread the caller's (pthread_self), and
 * its FPU's control state the parent's: SSE's rounding mode and
 * flush-to-zero (MXCSR), the x87's precision and rounding (its control
 * word), each set to something not the default before the fork. */
static void test_state(void)
{
    at = "state";
    unsigned mx0 = mxcsr_get();
    unsigned short cw0 = fpucw_get();
    unsigned mx = (mx0 & ~0x6000u) | 0x6000u | 0x8000u; /* round toward zero, FTZ */
    unsigned short cw = (unsigned short)((cw0 & ~0x0f00u) | 0x0200u | 0x0800u); /* double precision, round up */
    mxcsr_set(mx);
    fpucw_set(cw);
    tls_word = 4321;
    int *tls_at = &tls_word;
    pthread_t me = pthread_self();
    pid_t p = fork();
    if (p == 0) {
        unsigned cmx = mxcsr_get() & ~0x3fu; /* (the exception flags aside) */
        unsigned short ccw = fpucw_get();
        ccheck(cmx == (mx & ~0x3fu), "MXCSR: the parent's rounding and flush-to-zero");
        ccheck(ccw == cw, "the x87 control word: the parent's");
        ccheck(&tls_word == tls_at && tls_word == 4321, "a __thread variable: the same address, the parent's value");
        ccheck(pthread_equal(pthread_self(), me), "pthread_self: the caller's");
        volatile float tiny = 1e-38f;
        volatile float t2 = tiny * 1e-5f; /* denormal: flushed to zero */
        ccheck(t2 == 0.0f, "a denormal result flushed to zero (FTZ in force)");
        child_exit(0);
    }
    unsigned pmx = mxcsr_get() & ~0x3fu;
    unsigned short pcw = fpucw_get();
    int st = -1;
    pid_t w = reap(p, &st, 0);
    mxcsr_set(mx0);
    fpucw_set(cw0);
    check(p > 0 && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && pmx == (mx & ~0x3fu) && pcw == cw && tls_word == 4321,
          "the child's first state: its TLS (a __thread variable's address and value), its thread, the FPU's control words (MXCSR, x87) the parent's");
    note("MXCSR and x87 control word set", (long)mx, (long)cw);
}

/* ---- 3. threads ---- */

static volatile int workers_stop;
static FILE *wlog;
static pthread_t workers[3];

static volatile thread_t worker0; /* the first worker's kernel thread */

static void *worker(void *arg)
{
    unsigned k = (unsigned)(uintptr_t)arg;
    if (k == 0) {
        worker0 = mach_thread_self();
    }
    while (!workers_stop) {
        void *p = malloc(64u + (k * 977u) % 50000u);
        free(p);
        (void)fprintf(wlog, "worker %u\n", k);
        if ((k & 63u) == 0) {
            rewind(wlog); /* (the file stays small: stubfs's memory is bounded, ENOSPC) */
        }
        mach_port_t n;
        if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &n) == KERN_SUCCESS) {
            (void)mach_port_destroy(mach_task_self(), n);
        }
        k++;
    }
    return NULL;
}

static void *small(void *arg)
{
    void *p = malloc(100000);
    free(p);
    return arg;
}

/* A thread reading the first worker's registers while the parent forks:
 * the kernel writes them into the reader's stack, a page each fork makes
 * read-only (0011) until the reader writes it; a fork between glibc's
 * touch of the page and the call made the kernel refuse it (E_RANGE, and
 * pthread_create's __pthread_setup assertion: the thread churn, 2 CPUs
 * under KVM, about one boot in five). */
static volatile int regs_stop;
static volatile unsigned long regs_read, regs_refused;

static void *regs_reader(void *arg)
{
    while (!regs_stop) {
        thread_t w = worker0;
        if (w == MACH_PORT_NULL) {
            (void)sched_yield();
            continue;
        }
        struct i386_thread_state s;
        mach_msg_type_number_t c = i386_THREAD_STATE_COUNT;
        if (thread_get_state(w, i386_THREAD_STATE, (thread_state_t)&s, &c) == KERN_SUCCESS) {
            regs_read++;
        } else {
            regs_refused++;
        }
        (void)sched_yield(); /* (one CPU: the others run too) */
    }
    return arg;
}

/* Threads made and ending while the parent forks (the hand-off: "threads
 * ending or being made during a fork"): each one made and joined at once. */
static volatile unsigned long churned;
static pthread_t churner;
static void *churn(void *arg)
{
    while (!workers_stop) {
        pthread_t t;
        void *r = NULL;
        if (pthread_create(&t, NULL, small, (void *)3) == 0 && pthread_join(t, &r) == 0 && r == (void *)3) {
            churned++;
        }
    }
    return arg;
}

static char seq[64];
static int nseq;
static void rec(char c)
{
    if (nseq < (int)sizeof seq - 1) {
        seq[nseq++] = c;
        seq[nseq] = 0;
    }
}
static void pa(void) { rec('A'); }
static void pb(void) { rec('B'); }
static void paa(void) { rec('a'); }
static void pab(void) { rec('b'); }
static void ca(void) { rec('x'); }
static void cb(void) { rec('y'); }

/* A thread of the parent's stopped by the fork while it holds a
 * descriptor's cell (HURD_FD_PORT_USE: the cell's spin lock, inside a Hurd
 * critical section, for a few instructions; test_threads' workers met it
 * once in about twenty boots on 2 CPUs emulated, a child spinning on its
 * log's descriptor for good). Here the thread holds it for as long as the
 * fork takes: the child must still use the descriptor. */
static volatile int dc_held, dc_release;
static int dc_fd = -1;

static void *dcell_holder(void *arg)
{
    (void)arg;
    struct hurd_fd *d = _hurd_fd_get(dc_fd);
    if (d == NULL) {
        dc_held = -1;
        return NULL;
    }
    void *c = _hurd_critical_section_lock();
    __spin_lock(&d->port.lock);
    dc_held = 1;
    while (!dc_release) {
        __builtin_ia32_pause();
    }
    __spin_unlock(&d->port.lock);
    _hurd_critical_section_unlock(c);
    return NULL;
}

static void test_dcell(void)
{
    at = "dcell";
    dc_fd = open("/fork-dcell", O_RDWR | O_CREAT | O_TRUNC, 0644);
    dc_held = 0;
    dc_release = 0;
    pthread_t th;
    int made = dc_fd >= 0 && pthread_create(&th, NULL, dcell_holder, NULL) == 0;
    int held = made && wait_for(&dc_held, 5000) && dc_held == 1;
    pid_t p = held ? fork() : -1;
    if (p == 0) {
        ccheck(write(dc_fd, "child\n", 6) == 6, "a write on a descriptor whose cell a stopped thread held");
        child_exit(0);
    }
    /* The child gets 10 s (its write is at once when it works). */
    int st = -1;
    pid_t w = 0;
    for (int i = 0; p > 0 && i < 1000 && (w = reap(p, &st, WNOHANG)) == 0; i++) {
        ms(10);
    }
    if (p > 0 && w == 0) {
        note("the child still running after 10 s: killed", p, 0);
        (void)kill(p, SIGKILL);
        w = reap(p, &st, 0);
        st = -1;
    }
    dc_release = 1;
    if (made) {
        (void)pthread_join(th, NULL);
    }
    char buf[16] = {0};
    int parent_ok = dc_fd >= 0 && pwrite(dc_fd, "parent\n", 7, 0) == 7 && pread(dc_fd, buf, 7, 0) == 7 &&
                    memcmp(buf, "parent\n", 7) == 0;
    if (dc_fd >= 0) {
        (void)close(dc_fd);
    }
    check(held && p > 0 && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && parent_ok,
          "a fork while another thread holds a descriptor's cell (in a Hurd critical section): "
          "the child writes on it, the parent's thread goes on");
}

static void test_threads(void)
{
    at = "threads";
    wlog = fopen("/fork-log", "w");
    workers_stop = 0;
    int made = 0;
    for (int i = 0; i < 3; i++) {
        made += wlog != NULL && pthread_create(&workers[i], NULL, worker, (void *)(uintptr_t)i) == 0;
    }
    churned = 0;
    int churning = pthread_create(&churner, NULL, churn, NULL) == 0;
    regs_stop = 0;
    regs_read = regs_refused = 0;
    pthread_t reader;
    int reading = pthread_create(&reader, NULL, regs_reader, NULL) == 0;
    int good = 0;
    for (int i = 0; i < 40; i++) {
        pid_t p = fork();
        if (p == 0) {
            ccheck(pthread_kill(workers[0], 0) == ESRCH && pthread_kill(workers[2], 0) == ESRCH &&
                       pthread_kill(churner, 0) == ESRCH,
                   "the parent's other threads aren't in the child");
            void *m = malloc(200000);
            ccheck(m != NULL, "malloc");
            free(m);
            errno = 0;
            int pr = fprintf(wlog, "child %d\n", i);
            int pe = errno;
            int fl = fflush(wlog);
            int fe = errno;
            ccheck(pr > 0 && fl == 0, "stdio on the parent's FILE");
            if (pr <= 0 || fl != 0) {
                note("its fprintf's result and errno", pr, pe);
                note("its fflush's result and errno", fl, fe);
            }
            mach_port_t n;
            ccheck(mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &n) == KERN_SUCCESS &&
                       mach_port_destroy(mach_task_self(), n) == KERN_SUCCESS,
                   "the names table");
            pthread_t t;
            void *r = NULL;
            ccheck(pthread_create(&t, NULL, small, (void *)7) == 0 && pthread_join(t, &r) == 0 && r == (void *)7,
                   "a thread made and joined");
            pid_t g = fork();
            if (g == 0) {
                _exit(3);
            }
            int gs = -1;
            ccheck(g > 0 && reap(g, &gs, 0) == g && WIFEXITED(gs) && WEXITSTATUS(gs) == 3, "a fork of its own");
            child_exit(0);
        }
        int st = -1;
        good += p > 0 && reap(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0;
    }
    unsigned long during = churned;
    /* (The reader first: a worker that has ended is no error to read.)  */
    regs_stop = 1;
    if (reading) {
        (void)pthread_join(reader, NULL);
    }
    workers_stop = 1;
    for (int i = 0; i < made; i++) {
        (void)pthread_join(workers[i], NULL);
    }
    if (churning) {
        (void)pthread_join(churner, NULL);
    }
    if (wlog != NULL) {
        (void)fclose(wlog);
    }
    note("threads made and joined during the 40 forks", (long)during, 0);
    check(made == 3 && good == 40,
          "a parent with 3 threads at malloc, stdio and the names table: 40 children, each with one thread, "
          "taking those locks, making a thread and forking again");
    check(churning && during > 0, "and a fourth thread making and joining threads all the while");
    note("a worker's registers read during the 40 forks (and refused)", (long)regs_read, (long)regs_refused);
    check(reading && regs_read > 0 && regs_refused == 0,
          "and a fifth reading a worker's registers all the while: never refused");

    test_dcell();

    at = "atfork";
    (void)pthread_atfork(pa, paa, ca);
    (void)pthread_atfork(pb, pab, cb);
    nseq = 0;
    seq[0] = 0;
    shared_reset();
    pid_t p = fork();
    if (p == 0) {
        ccheck(strcmp(seq, "BAxy") == 0, "the child's handlers' order");
        child_exit(0);
    }
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 && strcmp(seq, "BAab") == 0,
          "pthread_atfork: prepare in reverse order, parent and child in order");
}

/* ---- 4. ports ---- */

static struct pcap {
    uint32_t type, rights;
    uint64_t ident;
} pcaps[NAMES];

static void test_caps(void)
{
    at = "caps";
    for (uint32_t s = 0; s < NAMES; s++) {
        pcaps[s].type = 0;
        if (cap_read(s, &pcaps[s].type, &pcaps[s].rights, &pcaps[s].ident) != 0) {
            pcaps[s].type = 0;
        }
    }
    pid_t p = fork();
    if (p == 0) {
        unsigned n = 0, bad = 0;
        uint32_t type, rights;
        uint64_t ident;
        for (uint32_t s = 0; s < NAMES; s++) {
            if (cap_read(s, &type, &rights, &ident) != 0) {
                continue;
            }
            n++;
            if (type == K_FRAME || ident == 0) {
                continue;
            }
            for (uint32_t q = 0; q < NAMES; q++) {
                const struct pcap *c = &pcaps[q];
                if (c->type != type || c->ident != ident) {
                    continue;
                }
                int theirs = type == K_NOTIFICATION || type == K_THREAD || type == K_REPLY || type == K_SCHED ||
                             type == K_TASK || type == K_REGION || (type == K_ENDPOINT && (c->rights & K_R_RECV));
                if (theirs) {
                    char line[200];
                    (void)snprintf(line, sizeof line, "fork: (child: slot %u type %u is the parent's slot %u)\n", s,
                                   type, q);
                    gt_say(line);
                    bad++;
                    break;
                }
            }
        }
        ccheck(cap_read(1, &type, &rights, &ident) == 0 && type == K_TASK && ident != pcaps[1].ident,
               "its own task at name 1");
        note("the child's capabilities", (long)n, (long)bad);
        ccheck(bad == 0, "no capability of the parent's threads, task, regions or receive rights");
        child_exit(0);
    }
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "the child's capability space, every slot read: nothing of the parent's threads, task, regions or "
          "receive rights");

    at = "fd";
    int fd = open("/data/pattern.bin", O_RDONLY);
    unsigned char a[10], b[10];
    int ok = fd >= 0 && pread(fd, b, sizeof b, 10) == (ssize_t)sizeof b;
    p = ok ? fork() : -1;
    if (p == 0) {
        child_exit(read(fd, a, sizeof a) == (ssize_t)sizeof a ? 0 : 1);
    }
    ok = ok && reap(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0 &&
         read(fd, a, sizeof a) == (ssize_t)sizeof a && memcmp(a, b, sizeof a) == 0;
    check(ok, "a descriptor shared: the child's read moves the parent's offset (one open)");
    if (fd >= 0) {
        (void)close(fd);
    }
}

/* (SA_SIGINFO since Phase 7 step 9's follow-up: a kill's sender, si_pid,
 * and its si_code, of the latest signal taken.) */
static volatile int usr1_n, usr2_n, usr1_code, usr2_code;
static volatile pid_t usr1_pid, usr2_pid;
static void on_usr1(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    usr1_pid = si->si_pid;
    usr1_code = si->si_code;
    usr1_n++;
}
static void on_usr2(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    usr2_pid = si->si_pid;
    usr2_code = si->si_code;
    usr2_n++;
}

static void test_msgport(void)
{
    at = "msgport";
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_flags = SA_SIGINFO;
    (void)sigemptyset(&sa.sa_mask);
    sa.sa_sigaction = on_usr1;
    (void)sigaction(SIGUSR1, &sa, NULL);
    sa.sa_sigaction = on_usr2;
    (void)sigaction(SIGUSR2, &sa, NULL);
    usr1_n = usr2_n = 0;
    usr1_pid = usr2_pid = 0;
    usr1_code = usr2_code = -99;
    shared_reset();
    pid_t me = getpid();
    pid_t p = fork();
    if (p == 0) {
        ccheck(usr1_n == 0, "no signal yet");
        ccheck(kill(getpid(), SIGUSR1) == 0 && usr1_n == 1, "its own kill: its message port answers");
        /* Who sent each, as the child's handler saw it: for the parent's
         * checks (the shared page), so that the lines above keep their
         * own meaning. */
        sh->word = (int)usr1_pid;
        sh->gpid[0] = usr1_code;
        sh->ready = 1;
        uint64_t end = now_ns() + 5000000000ull;
        while (usr1_n < 2 && now_ns() < end) {
            ms(2);
        }
        ccheck(usr1_n == 2, "the parent's kill (SIGUSR1) taken");
        sh->word2 = (int)usr1_pid;
        sh->gpid[1] = usr1_code;
        ccheck(kill(getppid(), SIGUSR2) == 0, "kill of its parent");
        child_exit(0);
    }
    int ok = wait_for(&sh->ready, 5000) && kill(p, SIGUSR1) == 0;
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(ok && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "kill of a child: its message port answers (its own kill and the parent's)");
    uint64_t end = now_ns() + 5000000000ull;
    while (usr2_n == 0 && now_ns() < end) {
        ms(2);
    }
    check(usr2_n == 1, "kill of the parent by its child (SIGUSR2)");
    /* The sender's pid (Phase 7 step 9's follow-up: kill's code carries
     * it, sysdeps/joist/joist-sigcode.h). */
    int sent = p > 0 && sh->word == (int)p && sh->gpid[0] == SI_USER && sh->word2 == (int)me && sh->gpid[1] == SI_USER &&
               usr2_pid == p && usr2_code == SI_USER;
    check(sent, "a kill's sender: si_pid is the child's own for its own kill, its parent's for the parent's, the child's "
                "in the parent's handler; si_code SI_USER each");
    if (!sent) {
        note("si_pid in the child: of its own kill, of its parent's", (long)sh->word, (long)sh->word2);
        note("si_pid in the parent of the child's kill; the child", (long)usr2_pid, (long)p);
        note("the parent; si_code in the parent", (long)me, (long)usr2_code);
    }
}

/* ---- 5. SIGCHLD ---- */

/* Every SIGCHLD taken (the first 16): procstub's notices come from its
 * notifier, after the child's end, so one for an earlier child (another
 * test's) may come in after the handler is set. The checks look for the
 * one whose si_pid is the child's. */
static volatile int chld_n, chld_code, chld_status;
static volatile pid_t chld_pid;
static volatile pid_t chld_pids[16];
static volatile int chld_codes[16], chld_statuses[16];
static void on_chld(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    int n = chld_n;
    if (n < 16) {
        chld_pids[n] = si->si_pid;
        chld_codes[n] = si->si_code;
        chld_statuses[n] = si->si_status;
    }
    chld_n = n + 1;
}

/* Up to ms_max for a SIGCHLD whose si_pid is pid: 1 and its code and
 * status in chld_*, or 0. The others noted. */
static int chld_for(pid_t pid, unsigned ms_max)
{
    uint64_t end = now_ns() + (uint64_t)ms_max * 1000000u;
    int looked = 0;
    for (;;) {
        int n = chld_n;
        for (; looked < n && looked < 16; looked++) {
            if (chld_pids[looked] == pid) {
                chld_pid = pid;
                chld_code = chld_codes[looked];
                chld_status = chld_statuses[looked];
                return 1;
            }
            note("SIGCHLD for another child first: its pid, code", (long)chld_pids[looked],
                 (long)chld_codes[looked]);
        }
        if (now_ns() >= end || looked >= 16) {
            return 0;
        }
        ms(1);
    }
}

static void test_sigchld(void)
{
    at = "sigchld";
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_chld;
    sa.sa_flags = SA_SIGINFO;
    (void)sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGCHLD, &sa, NULL);
    chld_n = 0;
    pid_t p = fork();
    if (p == 0) {
        _exit(5);
    }
    int got = chld_for(p, 5000);
    check(p > 0 && got && chld_pid == p && chld_status == 5 && chld_code == CLD_EXITED,
          "SIGCHLD with SA_SIGINFO: si_pid, si_status 5, si_code CLD_EXITED");
    if (!got) {
        note("SIGCHLD: none for the child (its pid, those taken)", (long)p, (long)chld_n);
    }
    int st = -1;
    (void)reap(p, &st, 0);

    chld_n = 0;
    shared_reset();
    p = fork();
    if (p == 0) {
        for (;;) {
            pause();
        }
    }
    ms(50);
    (void)kill(p, SIGTERM);
    got = chld_for(p, 5000);
    check(p > 0 && got && chld_pid == p && chld_status == SIGTERM && chld_code == CLD_KILLED,
          "a child killed by SIGTERM: si_status SIGTERM, si_code CLD_KILLED");
    (void)reap(p, &st, 0);

    /* sigtimedwait (sigwaitinfo's) with SIGCHLD blocked: its siginfo as a
     * handler's, taken pending (the child ended before the call: the
     * process's pending signal) and waited for (the call first). The
     * watchdog blocks SIGCHLD too, so the signal stays the process's. */
    ms(200); /* (any late notice of the children above taken first) */
    sigset_t cs, old;
    (void)sigemptyset(&cs);
    (void)sigaddset(&cs, SIGCHLD);
    (void)pthread_sigmask(SIG_BLOCK, &cs, &old);
    struct timespec five = {5, 0};
    siginfo_t si;
    p = fork();
    if (p == 0) {
        _exit(7);
    }
    sigset_t pend;
    uint64_t end = now_ns() + 5000000000ull;
    do {
        ms(1);
        (void)sigemptyset(&pend);
        (void)sigpending(&pend);
    } while (!sigismember(&pend, SIGCHLD) && now_ns() < end);
    memset(&si, 0, sizeof si);
    int s1 = sigtimedwait(&cs, &si, &five);
    int pend_ok = sigismember(&pend, SIGCHLD) && s1 == SIGCHLD && si.si_pid == p && si.si_status == 7 &&
                  si.si_code == CLD_EXITED;
    if (!pend_ok) {
        note("sigtimedwait, pending: its result, si_pid", s1, (long)si.si_pid);
        note("sigtimedwait, pending: si_code, si_status", si.si_code, si.si_status);
    }
    (void)reap(p, &st, 0);
    p = fork();
    if (p == 0) {
        ms(100);
        _exit(8);
    }
    memset(&si, 0, sizeof si);
    int s2 = sigtimedwait(&cs, &si, &five);
    int wait_ok = s2 == SIGCHLD && si.si_pid == p && si.si_status == 8 && si.si_code == CLD_EXITED;
    if (!wait_ok) {
        note("sigtimedwait, waited for: its result, si_pid", s2, (long)si.si_pid);
        note("sigtimedwait, waited for: si_code, si_status", si.si_code, si.si_status);
    }
    (void)reap(p, &st, 0);
    (void)pthread_sigmask(SIG_SETMASK, &old, NULL);
    check(p > 0 && pend_ok && wait_ok,
          "sigtimedwait for SIGCHLD (blocked), pending and waited for: si_pid, si_status, si_code CLD_EXITED");

    (void)signal(SIGCHLD, SIG_IGN);
    p = fork();
    if (p == 0) {
        _exit(6);
    }
    errno = 0;
    pid_t w = reap(p, &st, 0);
    check(p > 0 && ((w == p && WIFEXITED(st) && WEXITSTATUS(st) == 6) || (w == -1 && errno == ECHILD)),
          "a parent that ignores SIGCHLD: unharmed; waitpid gives the status or ECHILD");
    note("SIG_IGN: waitpid gave (pid, errno)", (long)(w == p ? 1 : w), (long)(w == p ? 0 : errno));
    (void)signal(SIGCHLD, SIG_DFL);
}


/* ---- 5b. no SIGCHLD of a child already waited for (Phase 7 step 9's
 * follow-up; step 6's design as the owner changed it, 2026-12-31) ----
 *
 * procstub answers a wait for a child only after that child's SIGCHLD
 * post was tried, so the handler runs before waitpid returns the child,
 * never after. Before that change the notifier posted after the wait was
 * answered, and on 2 and 4 CPUs the handler often saw the child that
 * waitpid had just returned (step 9's exit program, "SIGCHLD when a child
 * exits"). LATE_ROUNDS children one after another, each waited for; the
 * handler counts a SIGCHLD whose child was waited for already. */
enum { LATE_ROUNDS = 300 };
static volatile pid_t late_first, late_reaped; /* this test's children: the first; the last waited for */
static volatile int late_seen, late_n;
static volatile pid_t late_pid;
static void on_late(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    late_seen++;
    /* (Pids go up and are never used again, and the children come one
     * after another: every child of this test up to the last one waited
     * for has been waited for.) */
    if (si->si_pid >= late_first && si->si_pid <= late_reaped) {
        late_pid = si->si_pid;
        late_n++;
    }
}

static void test_sigchld_wait(void)
{
    at = "sigchld after wait";
    struct sigaction sa, old;
    ms(200); /* (the other tests' children's notices first) */
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_late;
    sa.sa_flags = SA_SIGINFO;
    (void)sigemptyset(&sa.sa_mask);
    late_first = late_reaped = 0;
    late_seen = late_n = 0;
    late_pid = 0;
    (void)sigaction(SIGCHLD, &sa, &old);
    int ok = 1, rounds = 0;
    for (int i = 0; i < LATE_ROUNDS && ok; i++) {
        pid_t p = fork();
        if (p == 0) {
            _exit(i & 0x3f);
        }
        if (i == 0) {
            late_first = p; /* (0 until now: no signal counted before it) */
        }
        int st = -1;
        pid_t w = p > 0 ? reap(p, &st, 0) : -1;
        late_reaped = p; /* waitpid has returned it: its SIGCHLD may not come from here on */
        ok = p > 0 && w == p && WIFEXITED(st) && WEXITSTATUS(st) == (i & 0x3f);
        rounds += ok;
    }
    ms(200); /* (a late one of the last children) */
    (void)sigaction(SIGCHLD, &old, NULL);
    check(ok && rounds == LATE_ROUNDS && late_n == 0,
          "300 children one after another, each waited for: no SIGCHLD of a child already waited for (procstub answers a wait "
          "after the child's SIGCHLD)");
    note("SIGCHLD of a child already waited for: how many, the last one's pid", (long)late_n, (long)late_pid);
    note("SIGCHLD taken in all, of children", (long)late_seen, (long)rounds);
}

/* ---- 5c. a wait interrupted for its own child's SIGCHLD is answered
 * with the child (Phase 7 step 9's second follow-up; the owner,
 * 2027-01-01) ----
 *
 * With 5b's rule alone the SIGCHLD reaches the parent while its thread is
 * still in proc_wait; the signal thread sends interrupt_operation,
 * procstub answered the held wait EINTR, and a blocking waitpid under a
 * SIGCHLD handler without SA_RESTART returned -1/EINTR every time (Linux
 * returns the child). Now procstub answers that wait with the child whose
 * SIGCHLD is being tried, and the handler still runs before waitpid
 * returns. INTR_ROUNDS children one after another, waitpid called once
 * for each: never EINTR, and the handler has seen the child's SIGCHLD
 * when waitpid returns it. */
enum { INTR_ROUNDS = 300 };
static volatile pid_t intr_seen_pid; /* the child the handler saw last */
static volatile int intr_seen;
static void on_intr(int sig, siginfo_t *si, void *ctx)
{
    (void)sig;
    (void)ctx;
    intr_seen++;
    intr_seen_pid = si->si_pid;
}

static void test_sigchld_intr(void)
{
    at = "wait interrupted for its child's sigchld";
    struct sigaction sa, old;
    ms(200); /* (the other tests' children's notices first) */
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_intr;
    sa.sa_flags = SA_SIGINFO; /* no SA_RESTART: an interrupted waitpid is the program's to see */
    (void)sigemptyset(&sa.sa_mask);
    intr_seen = 0;
    intr_seen_pid = 0;
    (void)sigaction(SIGCHLD, &sa, &old);
    int ok = 1, rounds = 0, eintr = 0, unseen = 0;
    for (int i = 0; i < INTR_ROUNDS && ok; i++) {
        pid_t p = fork();
        if (p == 0) {
            _exit(i & 0x3f);
        }
        int st = -1;
        errno = 0;
        pid_t w = p > 0 ? waitpid(p, &st, 0) : -1; /* once */
        if (p > 0 && w < 0 && errno == EINTR) {
            eintr++;
            w = reap(p, &st, 0); /* (so that the rounds go on) */
        } else if (w == p && intr_seen_pid != p) {
            unseen++; /* waitpid returned the child before its SIGCHLD's handler ran */
        }
        ok = p > 0 && w == p && WIFEXITED(st) && WEXITSTATUS(st) == (i & 0x3f);
        rounds += ok;
    }
    ms(200);
    (void)sigaction(SIGCHLD, &old, NULL);
    check(ok && rounds == INTR_ROUNDS && eintr == 0 && unseen == 0,
          "300 children one after another, waitpid called once for each under a SIGCHLD handler without SA_RESTART: never "
          "EINTR, the handler seen before waitpid returns each time (procstub answers a wait interrupted for its own "
          "child's SIGCHLD with the child)");
    note("waitpid ended by EINTR: how many of the rounds", (long)eintr, (long)rounds);
    note("waitpid returned the child before its SIGCHLD's handler ran: how many; SIGCHLD taken in all", (long)unseen,
         (long)intr_seen);
}

static void test_deaf(void)
{
    at = "deaf";
    shared_reset();
    pid_t p = fork();
    if (p == 0) {
        /* Its signal thread stopped: procstub's SIGCHLD to it is never
         * taken (the notifier's 100 ms each time). */
        ccheck(sys4(K_SYS_THREAD_SUSPEND, _hurd_msgport_thread, 0, 0, 0) == 0, "its signal thread suspended");
        pid_t g = fork();
        if (g == 0) {
            _exit(0);
        }
        sh->ready = 1;
        (void)wait_for(&sh->go, 10000);
        ccheck(sys4(K_SYS_THREAD_RESUME, _hurd_msgport_thread, 0, 0, 0) == 0, "and resumed");
        int gs = -1;
        ccheck(g > 0 && reap(g, &gs, 0) == g && WIFEXITED(gs), "its own child waited for");
        child_exit(0);
    }
    int ok = wait_for(&sh->ready, 5000);
    ms(50);
    uint64_t worst = 0;
    for (int i = 0; i < 20 && ok; i++) {
        uint64_t t0 = now_ns();
        pid_t q = fork();
        if (q == 0) {
            _exit(1);
        }
        int st = -1;
        ok = q > 0 && reap(q, &st, 0) == q && WIFEXITED(st) && WEXITSTATUS(st) == 1;
        uint64_t d = now_ns() - t0;
        worst = d > worst ? d : worst;
    }
    sh->go = 1;
    int st = -1;
    pid_t w = reap(p, &st, 0);
    note("deaf: the slowest fork, _exit, waitpid (us)", (long)(worst / 1000u), 0);
    check(ok && worst < 1000000000ull && w == p && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "a process whose signal thread is stopped (procstub's SIGCHLD unanswered): 20 forks and waits of "
          "another each under a second");
}

/* ---- 6. kill ---- */

static void test_kill(void)
{
    at = "kill group";
    shared_reset();
    pid_t p = fork();
    if (p == 0) {
        ccheck(setpgid(0, 0) == 0, "setpgid (a group of its own)");
        for (int j = 0; j < 2; j++) {
            pid_t g = fork();
            if (g == 0) {
                sh->gpid[j] = getpid();
                __atomic_fetch_add(&sh->count, 1, __ATOMIC_SEQ_CST);
                for (;;) {
                    pause();
                }
            }
        }
        __atomic_fetch_add(&sh->count, 1, __ATOMIC_SEQ_CST);
        for (;;) {
            pause();
        }
    }
    uint64_t end = now_ns() + 5000000000ull;
    while (sh->count < 3 && now_ns() < end) {
        ms(2);
    }
    int ok = sh->count == 3 && getpgid(p) == p && getpgid(sh->gpid[0]) == p && getpgid(sh->gpid[1]) == p;
    ok = ok && kill(-p, SIGTERM) == 0;
    int st = -1;
    pid_t w = reap(p, &st, 0);
    ok = ok && w == p && WIFSIGNALED(st) && WTERMSIG(st) == SIGTERM;
    ok = ok && gone(sh->gpid[0], 5000) && gone(sh->gpid[1], 5000);
    check(ok, "kill of a group (kill (-pgrp)): the child and its two children ended by SIGTERM (theirs reaped by "
              "procstub)");

    at = "pid2task";
    p = fork();
    if (p == 0) {
        for (;;) {
            pause();
        }
    }
    task_t t = MACH_PORT_NULL;
    error_t e = p > 0 ? proc_pid2task(getproc(), p, &t) : ESRCH;
    uint32_t type = 0, rights = 0;
    uint64_t ident = 0;
    ok = e == 0 && MACH_PORT_VALID(t) && cap_read(t, &type, &rights, &ident) == 0 && type == K_TASK &&
         rights == K_R_GRANT && ident != 0;
    check(ok, "proc_pid2task of a child: a capability to its task, GRANT alone (proof)");
    check(ok && sys4(K_SYS_THREAD_SPAWN, t, 0, 0, 0) == K_E_RIGHTS, "which can't control it (thread_spawn: E_RIGHTS)");
    /* The proof is anyone's, a process's port isn't: it is power over the
     * process (its exit, its message port). Its parent had it once, at the
     * fork. */
    mach_port_t pp = MACH_PORT_NULL;
    check(ok && proc_task2proc(getproc(), t, &pp) == EPERM && !MACH_PORT_VALID(pp),
          "nor does it give the child's process port a second time (proc_task2proc: EPERM)");
    if (MACH_PORT_VALID(t)) {
        (void)mach_port_deallocate(mach_task_self(), t);
    }
    ok = p > 0 && kill(p, SIGKILL) == 0;
    w = reap(p, &st, 0);
    check(ok && w == p && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL, "kill (SIGKILL) of a child");

    at = "task2proc";
    p = fork();
    if (p == 0) {
        task_t pt = MACH_PORT_NULL;
        mach_port_t port = MACH_PORT_NULL;
        int bad = proc_pid2task(getproc(), getppid(), &pt) != 0 || !MACH_PORT_VALID(pt);
        bad |= (proc_task2proc(getproc(), pt, &port) != EPERM || MACH_PORT_VALID(port)) << 1;
        _exit(bad);
    }
    st = -1;
    w = p > 0 ? reap(p, &st, 0) : -1;
    check(w == p && p > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
          "proc_task2proc of another process (the parent): EPERM");
}

/* ---- 7. failures ---- */

/* Children that wait, made until fork fails: how many (their pids in
 * PIDS, at most MAX), and the error. */
static int fill(pid_t *pids, int max, int *err)
{
    int n = 0;
    *err = 0;
    while (n < max) {
        pid_t p = fork();
        if (p == 0) {
            for (;;) {
                pause();
            }
        }
        if (p < 0) {
            *err = errno;
            break;
        }
        pids[n++] = p;
    }
    return n;
}

static int empty(pid_t *pids, int n)
{
    int ok = 1;
    for (int i = 0; i < n; i++) {
        ok = ok && kill(pids[i], SIGKILL) == 0;
    }
    for (int i = 0; i < n; i++) {
        int st = -1;
        ok = ok && reap(pids[i], &st, 0) == pids[i] && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL;
    }
    return ok;
}

/* Phase 7 step 9: a process ended by a signal while its threads are in a
 * port cell's lock.  The signal thread stops every thread and then uses
 * the proc port itself (_hurd_exit): a thread stopped with that cell's
 * lock held made it wait for ever, and the process never ended (seen in
 * the exit program, a child killed while still in fork's last steps).
 * Here six threads of the child do nothing but take and leave the proc
 * port's cell (_hurd_ports_use with a function that does nothing): more
 * threads than CPUs, so that some are off their CPU wherever the timer
 * found them, the cell's lock held as likely as not (a thread stopped
 * while it runs on another CPU stops where it enters the kernel, and
 * holds no lock there). */
static error_t pc_nothing(mach_port_t port)
{
    (void)port;
    return 0;
}
static void *pc_spin(void *arg)
{
    (void)arg;
    for (;;) {
        (void)_hurd_ports_use(INIT_PORT_PROC, pc_nothing);
    }
    return NULL;
}
static void test_portcell(void)
{
    enum { PC_ROUNDS = 20, PC_THREADS = 6 };
    int ended = 0;
    at = "port cells";
    for (int i = 0; i < PC_ROUNDS; i++) {
        shared_reset();
        pid_t p = fork();
        if (p == 0) {
            pthread_t t;
            for (int k = 0; k < PC_THREADS - 1; k++) {
                (void)pthread_create(&t, NULL, pc_spin, NULL);
            }
            __atomic_fetch_add(&sh->count, 1, __ATOMIC_SEQ_CST);
            (void)pc_spin(NULL);
        }
        uint64_t end = now_ns() + 5000000000ull;
        while (sh->count < 1 && now_ns() < end) {
            ms(1);
        }
        ms(1);
        if (p <= 0 || kill(p, SIGTERM) != 0) {
            break;
        }
        int st = -1;
        pid_t w = 0;
        end = now_ns() + 10000000000ull;
        while ((w = waitpid(p, &st, WNOHANG)) == 0 && now_ns() < end) {
            ms(1);
        }
        if (w != p || !WIFSIGNALED(st) || WTERMSIG(st) != SIGTERM) {
            note("the round and the child that did not end by SIGTERM in 10 s", i + 1, (long)p);
            break; /* (the child is left as it is: nothing ends it) */
        }
        ended++;
    }
    check(ended == PC_ROUNDS, "a child whose six threads take and leave the proc port's cell all the while is ended by "
                              "SIGTERM, 20 times (no thread is stopped with a cell's lock held)");
}

static void suicide(void)
{
    (void)sys4(K_SYS_TASK_DESTROY, 1, 0, 0, 0);
}

/* What mm said when the fill's last fork failed (_Fork.c: the clone
 * refused, mm's code): MM_E_NOMEM (2) when the tree had no task left
 * (mm_task_add_child); MM_E_KERNEL (4) when the clone itself failed: in
 * the "fork" image, mm's pages for page tables spent (each glibc child
 * takes a run of 16 for its kernel regions' maps, and mm has 64 such
 * runs: HOST_TABLE_SHARED; findings, 2026-12-17), before the tree's 36
 * tasks or its pages' ceiling. "forkfill" is the same image with a tree
 * of 12 tasks: the tasks run out first. */
enum { MM_CODE_NOMEM = 2, MM_CODE_KERNEL = 4 };

static void test_failures(int tasks)
{
    at = "failures";
    enum { MAX = 200 };
    static pid_t pids[MAX];
    int err = 0;
    int n = fill(pids, MAX, &err);
    unsigned why = __joist_fork_failed_why;
    note("children until fork failed, errno", n, err);
    note("where: _Fork.c's line, what it was told", (long)__joist_fork_failed_at, (long)why);
    int ok = n > 0 && n < MAX && err == EAGAIN;
    ok = empty(pids, n) && ok;
    if (tasks) {
        check(ok && why == MM_CODE_NOMEM && n == 11,
              "fork with mm out of tasks (a tree of 12: the program and 11 children): EAGAIN");
    } else {
        check(ok && why == MM_CODE_KERNEL,
              "fork with mm out of pages for the children's page tables (its clone refused): EAGAIN");
    }
    int err2 = 0;
    int n2 = fill(pids, MAX, &err2);
    ok = n2 == n && err2 == EAGAIN;
    ok = empty(pids, n2) && ok;
    if (n2 != n) {
        note("the second time", n2, err2);
    }
    check(ok, "once they are reaped, as many again (nothing left behind)");

    at = "killed mid-fork";
    pid_t p = fork();
    if (p == 0) {
        /* Ended (its task destroyed) between mm's clone and its
         * confirmation: mm's pending child goes with it. */
        __joist_fork_test_hook = suicide;
        (void)fork();
        child_exit(1); /* not reached */
    }
    int st = -1;
    pid_t w = reap(p, &st, 0);
    check(p > 0 && w == p && WIFSIGNALED(st) && WTERMSIG(st) == SIGKILL,
          "a parent ended between mm's clone and its confirmation: killed (SIGKILL, procstub's)");
    errno = 0;
    w = wait(&st);
    check(w == -1 && errno == ECHILD, "and no child of its left to anyone");
    int err3 = 0;
    int n3 = fill(pids, MAX, &err3);
    ok = n3 == n && err3 == EAGAIN;
    ok = empty(pids, n3) && ok;
    if (n3 != n) {
        note("after it", n3, err3);
    }
    check(ok, "and mm has every task back: as many children as before");
}

/* ---- the watchdog ---- */

static volatile int done;
static void *watchdog(void *arg)
{
    (void)arg;
    /* (SIGCHLD is the first thread's: test_sigchld's sigtimedwait.) */
    sigset_t cs;
    (void)sigemptyset(&cs);
    (void)sigaddset(&cs, SIGCHLD);
    (void)pthread_sigmask(SIG_BLOCK, &cs, NULL);
    const char *last = NULL;
    unsigned same = 0;
    while (!done) {
        ms(1000);
        if (at == last) {
            if (++same == 60) {
                char line[120];
                (void)snprintf(line, sizeof line, "fork: (still at %s after 60 s)\n", at);
                gt_say(line);
                same = 0;
            }
        } else {
            last = at;
            same = 0;
        }
    }
    return NULL;
}

/* ---- the measurement (the design's item 8) ---- */

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

/* JOIST_FORK_TIMING (a measurement build; step 7's item 10): the stamps of
 * glibc/sysdeps/joist/joist-forktime.h, in a page the children share, kept
 * after each round and printed at the end, a line a round; then mm's and
 * procstub's, each printed by itself. */
#ifdef JOIST_FORK_TIMING
#include "joist-forktime.h"
enum { ROUNDS = 200 };
static uint64_t ftimes[ROUNDS][FT_N];
static volatile uint64_t *ft_page(void)
{
    int fd = open("/forktime", O_RDWR | O_CREAT | O_TRUNC, 0644);
    void *p = fd >= 0 && ftruncate(fd, PG) == 0 ? mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    return p == MAP_FAILED ? NULL : p;
}
static void ft_print(void)
{
    static char line[FT_N * 22 + 32];
    for (int i = 0; i < ROUNDS; i++) {
        int n = snprintf(line, sizeof line, "forktime glibc");
        for (int k = 0; k < FT_N; k++) {
            n += snprintf(line + n, sizeof line - (size_t)n, " %llu", (unsigned long long)ftimes[i][k]);
        }
        (void)snprintf(line + n, sizeof line - (size_t)n, "\n");
        gt_say(line);
    }
    process_t proc = getproc();
    (void)proc_mod_stopchild(proc, 1);
}
#else
#define FORK_TIME(i) ((void)0)
#endif

static int forkbench(unsigned mib)
{
#ifndef JOIST_FORK_TIMING
    enum { ROUNDS = 200 };
#endif
    static uint64_t t[ROUNDS];
    size_t bytes = (size_t)mib * MB;
    unsigned char *m = malloc(bytes);
    if (m == NULL) {
        gt_say("forkbench: FAILED (malloc)\n");
        return 1;
    }
    memset(m, 0x3c, bytes);
    /* (Nothing here reads m, so without this the compiler dropped both the
     * memset and the malloc: until 2026-12-19 "1 MiB" and "64 MiB touched"
     * were the same empty parent.) */
    __asm__ volatile("" : : "r"(m) : "memory");
    int ok = 1;
#ifdef JOIST_FORK_TIMING
    __joist_fork_times = ft_page();
    if (__joist_fork_times == NULL) {
        gt_say("forkbench: FAILED (the stamps' page)\n");
        return 1;
    }
#endif
    for (int i = 0; i < ROUNDS && ok; i++) {
#ifdef JOIST_FORK_TIMING
        for (int k = 0; k < FT_N; k++) {
            __joist_fork_times[k] = 0;
        }
#endif
        uint64_t t0 = now_ns();
        FORK_TIME(FT_START);
        pid_t p = fork();
        if (p == 0) {
            _exit(0);
        }
        FORK_TIME(FT_FORKED);
        int st = -1;
        ok = p > 0 && reap(p, &st, 0) == p && WIFEXITED(st) && WEXITSTATUS(st) == 0;
        FORK_TIME(FT_WAITED);
        t[i] = now_ns() - t0;
#ifdef JOIST_FORK_TIMING
        for (int k = 0; k < FT_N; k++) {
            ftimes[i][k] = __joist_fork_times[k];
        }
#endif
    }
    if (!ok) {
        gt_say("forkbench: FAILED (a fork or its wait)\n");
        return 1;
    }
    qsort(t, ROUNDS, sizeof t[0], cmp_u64);
    uint64_t sum = 0;
    for (int i = 0; i < ROUNDS; i++) {
        sum += t[i];
    }
    char line[200];
    (void)snprintf(line, sizeof line,
                   "forkbench: fork + _exit + waitpid, %u MiB touched, %d rounds: min %llu us, median %llu us, "
                   "mean %llu us, max %llu us\n",
                   mib, ROUNDS, (unsigned long long)(t[0] / 1000u), (unsigned long long)(t[ROUNDS / 2] / 1000u),
                   (unsigned long long)(sum / ROUNDS / 1000u), (unsigned long long)(t[ROUNDS - 1] / 1000u));
    gt_say(line);
#ifdef JOIST_FORK_TIMING
    ft_print();
#endif
    gt_say("forkbench: all ok\n");
    free(m);
    return 0;
}

int fork_mode(const char *mode)
{
    if (strcmp(mode, "forkbench1") == 0) {
        return forkbench(1);
    }
    if (strcmp(mode, "forkbench64") == 0) {
        return forkbench(64);
    }
    if (strcmp(mode, "forkanon") == 0) {
        return forkanon();
    }
    if (strcmp(mode, "forkfill") == 0) {
        check(MACH_PORT_VALID(_hurd_msgport) && getpid() == 2, "a process port: a message port, the pid procstub's");
        test_failures(1);
        gt_say(failed ? "forkfill: FAILED\n" : "forkfill: all ok\n");
        return failed;
    }
    check(MACH_PORT_VALID(_hurd_msgport) && getpid() == 2, "a process port: a message port, the pid procstub's");
    sh_fd = open("/fork-shared", O_RDWR | O_CREAT | O_TRUNC, 0644);
    sh = sh_fd >= 0 && ftruncate(sh_fd, PG) == 0
             ? mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, sh_fd, 0)
             : MAP_FAILED;
    if (sh == MAP_FAILED) {
        check(0, "a shared page (a file of stubfs's, MAP_SHARED)");
        gt_say("fork: FAILED\n");
        return 1;
    }
    pthread_t wd;
    (void)pthread_create(&wd, NULL, watchdog, NULL);
    test_basic();
    test_state();
    test_many();
    test_segv();
    test_orphan();
    test_waiter();
    test_memory();
    test_threads();
    test_caps();
    test_msgport();
    test_sigchld();
    test_sigchld_wait();
    test_sigchld_intr();
    test_deaf();
    test_kill();
    test_portcell();
    test_failures(0);
    done = 1;
    (void)pthread_join(wd, NULL);
    gt_say(failed ? "fork: FAILED\n" : "fork: all ok\n");
    return failed;
}
