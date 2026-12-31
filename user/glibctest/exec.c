/* SPDX-License-Identifier: GPL-3.0-only */
/* exec.c - "glibctest exec" (Phase 7 step 7; docs/phase7-plan.md, "Step 7:
 * the design of exec and posix_spawn", item 11): glibc's execve and its
 * relatives and posix_spawn on Joist (sysdeps/joist/hurdexec.c, spawni.c,
 * joist-exec.c), with execstub, stubfs's file_exec_paths and procstub's
 * proc_reassign, in a program with a process port and stubfs, started
 * through execstub itself (the fork runs' arrangement, a tree of 12 tasks).
 *
 * The second program is this one again, from stubfs's archive
 * (/bin/program), run as "glibctest execchild CASE ...": it checks what it
 * was given and says so by its exit status (and a line of its own for
 * what failed). Every check of the first program reports "exec: <what> ok"
 * (or FAILED) through the kernel's debug write, the last "exec: all ok".
 *
 *  1. execve of a second program: arguments, environment, working
 *     directory, umask, the same pid and parent, a child still waitable.
 *  2. Descriptors: kept with their offsets; FD_CLOEXEC ones closed; a
 *     dup'ed one closed only with the last (an unlinked file's node, which
 *     stubfs frees when the open's last sender goes); 200 open at once.
 *  3. Signals: the mask and the ignored kept, handlers reset, a pending
 *     one delivered; a kill sent during an exec (held before the point of
 *     no return, held after it, and at 20 other moments): never lost.
 *  4. execve with other threads busy at malloc, stdio and RPCs: none is
 *     seen again. 200 execs in a chain, then 500 children that each exec:
 *     mm's and the kernel's counts as they were.
 *  5. Failures, each leaving the caller whole (a descriptor's offset, its
 *     capabilities' count, a handler and the mask, a second thread still
 *     running, mm's tasks, and procstub's view of it: a child's kill
 *     reaches its handler): no file, no execute bit, a directory, a
 *     damaged ELF of each kind, E2BIG, mm out of tasks, mm out of pages
 *     (the program at its tree's ceiling, its SIGBUS caught).
 *  6. The caller killed during an exec, before and after the point of no
 *     return: its parent's wait ends, nothing is left.
 *  7. A builder used after BUILT, after a cancel, and for what isn't its
 *     task's: refused.
 *  8. posix_spawn and posix_spawnp: the file actions, SETSID, SETPGROUP,
 *     the mask and the defaults, PATH, its errors in the parent; setpgid
 *     of a child that has called exec (EACCES).
 *  9. execvp, fexecve; fork then exec is every case above.
 * 10. execstub killed during a request (the root destroys it at this
 *     program's asking: the last test, there is no exec after it).
 *
 * "glibctest execbench": posix_spawn, and fork then exec, each with _exit
 * and waitpid (the design's item 12). */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <mach.h>
#include <pthread.h>
#include <link.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "joist_mig.h"
/* glibc's own (sysdeps/joist): a static program reaches them. */
#define attribute_hidden
#include "joist-exec.h"

int exec_mode(int argc, char **argv);
void gt_say(const char *s);
extern char **environ;

#define PROG "/bin/program"
#define PG 4096u
#define NAMES 8192u
#define K_SYS_CAP_READ 24u
#define K_SYS_TASK_DESTROY 31u
#define K_SYS_YIELD 54u
#define GT_BOOT_KILL 0x4a4f0011u   /* glibcroot's: with 2, execstub destroyed inside a request */
#define GT_BOOT_COUNTS 0x4a4f0012u /* glibcroot's: mm's and the kernel's counts */
/* mm's (servers/mm/mm_proto.h, mmlib.h). */
#define MM_REQ_MAP_ANON 0x10001u
#define MM_REQ_CLONE_DONE 0x10008u
enum { MM_OK = 0, MM_E_RANGE = 1, MM_E_NOMEM = 2, MM_E_STATE = 3 };

static int failed;
static const char *at = "start";

static void check(int ok, const char *what)
{
    char line[400];
    (void)snprintf(line, sizeof line, "exec: %s %s\n", what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

static void note(const char *what, long a, long b)
{
    char line[300];
    (void)snprintf(line, sizeof line, "exec: (%s: %ld, %ld)\n", what, a, b);
    gt_say(line);
}

/* In a child, or in the second program: a check that ends in its exit
 * status, with a line of its own if it fails. */
static int child_failed;
static const char *child_case = "child";
static void ccheck(int ok, const char *what)
{
    if (!ok) {
        char line[300];
        (void)snprintf(line, sizeof line, "exec: (%s, pid %d) %s FAILED (errno %d)\n", child_case, (int)getpid(), what,
                       errno);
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

/* The exit code of child P (0..255), minus its signal's number if one
 * ended it, or -1000. */
static int wait_code(pid_t p)
{
    int st = -1;
    pid_t w;
    while ((w = waitpid(p, &st, 0)) < 0 && errno == EINTR) {
    }
    if (p <= 0 || w != p) {
        return -1000;
    }
    return WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? -WTERMSIG(st) : -999;
}

/* A message of Joist's own to the bootstrap port: its answer's first
 * word (the others in R), or -1. */
static long boot_ask(uint32_t what, uint64_t arg, uint64_t r[3])
{
    mach_port_t boot = MACH_PORT_NULL;
    if (task_get_bootstrap_port(mach_task_self(), &boot) != 0 || !MACH_PORT_VALID(boot)) {
        return -1;
    }
    static uint64_t words[JOIST_MIG_BUF_WORDS];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.r[0] = what;
    m.r[1] = arg;
    m.buf = words;
    int e = __joist_mig_call(boot, &m);
    (void)mach_port_deallocate(mach_task_self(), boot);
    if (e == 0 && r != NULL) {
        r[0] = m.r[1], r[1] = m.r[2], r[2] = m.r[3];
    }
    return e != 0 ? -1 : (long)m.r[0];
}

/* mm's tasks, its free pages, its records' faults; the kernel's objects,
 * threads, spaces; its leaves, mappings, table pages. */
struct counts {
    uint64_t v[9];
};
static int counts_now(struct counts *c)
{
    return boot_ask(GT_BOOT_COUNTS, 0, &c->v[0]) == 0 && boot_ask(GT_BOOT_COUNTS, 1, &c->v[3]) == 0 &&
           boot_ask(GT_BOOT_COUNTS, 2, &c->v[6]) == 0;
}
/* The counts once they stand still (two readings 300 ms apart the same;
 * 20 s at most: stubfs's idle threads go, a dead task's work is done). */
static int counts_settled(struct counts *c)
{
    struct counts d;
    if (!counts_now(c)) {
        return 0;
    }
    for (unsigned i = 0; i < 66u; i++) {
        ms(300);
        if (!counts_now(&d)) {
            return 0;
        }
        if (memcmp(c, &d, sizeof d) == 0) {
            return 1;
        }
        *c = d;
    }
    return 1;
}

/* This task's capabilities: how many of its slots hold one. */
static unsigned caps_count(void)
{
    unsigned n = 0;
    for (uint64_t s = 1; s < NAMES; s++) {
        n += sys4(K_SYS_CAP_READ, s, 0, 0, 0) == 0;
    }
    return n;
}

/* ---- the shared page: a file of stubfs's, MAP_SHARED ---- */

struct shared {
    volatile int word;
    volatile int ready;
    volatile long cnt[4];
    volatile int go;
};
static struct shared *sh;
static struct shared *shared_map(int create)
{
    int fd = open("/tmp/exec-shared", create ? O_RDWR | O_CREAT | O_TRUNC : O_RDWR, 0644);
    if (fd < 0 || (create && ftruncate(fd, PG) != 0)) {
        return NULL;
    }
    void *p = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    (void)close(fd);
    return p == MAP_FAILED ? NULL : p;
}

static int until(volatile int *p, unsigned ms_max)
{
    uint64_t end = now_ns() + (uint64_t)ms_max * 1000000ull;
    while (*p == 0 && now_ns() < end) {
        ms(1);
    }
    return *p != 0;
}

/* ================= the second program ================= */

static volatile sig_atomic_t got_usr1;
static void on_usr1(int s)
{
    (void)s;
    got_usr1++;
}

static long ffree(void)
{
    struct statfs sf;
    return statfs("/tmp", &sf) == 0 ? (long)sf.f_ffree : -1;
}

static int child_basic(int argc, char **argv)
{
    ccheck(argc == 8 && strcmp(argv[0], "glibctest") == 0 && strcmp(argv[6], "arg with space") == 0 &&
               strcmp(argv[7], "") == 0 && argv[8] == NULL,
           "its arguments");
    ccheck(environ != NULL && environ[0] != NULL && strcmp(environ[0], "A=1") == 0 && environ[1] != NULL &&
               strcmp(environ[1], "B=two") == 0 && environ[2] == NULL,
           "its environment");
    if (argc < 6) {
        child_exit(0);
    }
    char cwd[64];
    ccheck(getcwd(cwd, sizeof cwd) != NULL && strcmp(cwd, "/data") == 0, "its working directory");
    ccheck(umask(0) == 027, "its umask");
    ccheck(getpid() == atoi(argv[3]), "the same pid");
    ccheck(getppid() == atoi(argv[4]), "the same parent");
    ccheck(wait_code(atoi(argv[5])) == 7, "the old program's child waited for");
    ccheck(printf("%s", "") == 0 && fflush(stdout) == 0, "stdio");
    void *p = malloc(100000);
    ccheck(p != NULL, "malloc");
    free(p);
    child_exit(21);
}

static int child_fds(int argc, char **argv)
{
    if (argc != 11) {
        ccheck(0, "the fds case's arguments");
        child_exit(0);
    }
    int a = atoi(argv[3]), b = atoi(argv[4]), c = atoi(argv[5]), u = atoi(argv[6]), u2 = atoi(argv[7]),
        e = atoi(argv[8]), f0 = atoi(argv[9]), n = atoi(argv[10]);
    char buf[16] = {0};
    ccheck(lseek(a, 0, SEEK_CUR) == 6 && read(a, buf, 4) == 4 && memcmp(buf, "from", 4) == 0,
           "a descriptor kept with its offset");
    ccheck(lseek(c, 0, SEEK_CUR) == 10, "its dup shares the offset");
    errno = 0;
    ccheck(fcntl(b, F_GETFD) == -1 && errno == EBADF, "an O_CLOEXEC descriptor closed");
    errno = 0;
    ccheck(fcntl(e, F_GETFD) == -1 && errno == EBADF, "an FD_CLOEXEC descriptor closed");
    ccheck(fcntl(a, F_GETFD) == 0, "a kept descriptor's FD_CLOEXEC clear");
    int ok = 1;
    for (int k = 0; k < n; k++) {
        ok = ok && lseek(f0 + k, 0, SEEK_CUR) == k % 10;
    }
    ccheck(ok, "200 descriptors open at once, each with its offset");
    for (int k = 0; k < n; k++) {
        ok = close(f0 + k) == 0 && ok;
    }
    ccheck(ok, "and each closed");
    /* The unlinked file: its node lives while an open of it has a sender.
     * This program holds its open's port once, named by two descriptors. */
    long f = ffree();
    ccheck(f >= 0 && close(u) == 0, "the first of two descriptors of one open closed");
    ms(300);
    memset(buf, 0, sizeof buf);
    ccheck(pread(u2, buf, 10, 0) == 10 && memcmp(buf, "0123456789", 10) == 0, "the other still reads the file");
    ccheck(ffree() == f, "and the file's node is still held");
    ccheck(close(u2) == 0, "the second closed");
    uint64_t end = now_ns() + 3000000000ull;
    while (ffree() != f + 1 && now_ns() < end) {
        ms(5);
    }
    ccheck(ffree() == f + 1, "the server saw the last sender go: the node is free");
    child_exit(22);
}

static int child_sig(void)
{
    sigset_t m, p;
    struct sigaction sa;
    ccheck(sigprocmask(SIG_BLOCK, NULL, &m) == 0 && sigismember(&m, SIGUSR1) == 1 && sigismember(&m, SIGUSR2) == 1 &&
               sigismember(&m, SIGTERM) == 0,
           "the mask kept");
    ccheck(sigaction(SIGHUP, NULL, &sa) == 0 && sa.sa_handler == SIG_IGN, "an ignored signal still ignored");
    ccheck(sigaction(SIGTERM, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL, "a handler reset to the default");
    ccheck(sigaction(SIGINT, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL, "another handler reset");
    ccheck(sigpending(&p) == 0 && sigismember(&p, SIGUSR1) == 1 && sigismember(&p, SIGUSR2) == 0,
           "a pending signal still pending");
    (void)signal(SIGUSR1, on_usr1);
    sigset_t one;
    (void)sigemptyset(&one);
    (void)sigaddset(&one, SIGUSR1);
    ccheck(sigprocmask(SIG_UNBLOCK, &one, NULL) == 0, "unblocked");
    uint64_t end = now_ns() + 2000000000ull;
    while (!got_usr1 && now_ns() < end) {
        ms(1);
    }
    ccheck(got_usr1 == 1, "and delivered once it is unblocked");
    child_exit(23);
}

/* The signal a kill sent while the old program was in its exec: blocked
 * there, so pending here whichever program took it. */
static int child_sigwait(void)
{
    (void)signal(SIGUSR1, on_usr1);
    sigset_t one;
    (void)sigemptyset(&one);
    (void)sigaddset(&one, SIGUSR1);
    (void)sigprocmask(SIG_UNBLOCK, &one, NULL);
    uint64_t end = now_ns() + 5000000000ull;
    while (!got_usr1 && now_ns() < end) {
        ms(1);
    }
    _exit(got_usr1 == 1 ? 33 : 34);
}

static int child_threads(void)
{
    struct shared *s = shared_map(0);
    if (s == NULL) {
        ccheck(0, "the shared page");
        child_exit(0);
    }
    long v[3] = {s->cnt[0], s->cnt[1], s->cnt[2]};
    ccheck(v[0] > 0 && v[1] > 0 && v[2] > 0, "the old program's threads had run");
    void *p = malloc(4096);
    FILE *f = fopen("/tmp/exec-new", "w");
    ccheck(p != NULL && f != NULL && fprintf(f, "x") == 1 && fclose(f) == 0, "malloc and stdio in the new program");
    free(p);
    ms(200);
    ccheck(s->cnt[0] == v[0] && s->cnt[1] == v[1] && s->cnt[2] == v[2], "none of the old program's threads seen again");
    child_exit(35);
}

static int child_chain(int argc, char **argv)
{
    if (argc != 5) {
        _exit(99);
    }
    int n = atoi(argv[3]);
    if (getpid() != atoi(argv[4])) {
        _exit(98);
    }
    if (n == 0) {
        _exit(44);
    }
    char num[16];
    (void)snprintf(num, sizeof num, "%d", n - 1);
    char *av[] = {"glibctest", "execchild", "chain", num, argv[4], NULL};
    (void)execv(PROG, av);
    _exit(97);
}

static int child_spawned(int argc, char **argv)
{
    if (argc != 5) {
        ccheck(0, "the spawned case's arguments");
        child_exit(0);
    }
    char buf[8] = {0}, cwd[64];
    sigset_t m;
    struct sigaction sa;
    ccheck(getppid() == atoi(argv[4]), "its parent the spawner");
    ccheck(sigprocmask(SIG_BLOCK, NULL, &m) == 0 && sigismember(&m, SIGUSR2) == 1 && sigismember(&m, SIGUSR1) == 0,
           "POSIX_SPAWN_SETSIGMASK's mask");
    ccheck(sigaction(SIGHUP, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL, "POSIX_SPAWN_SETSIGDEF: the default");
    ccheck(sigaction(SIGINT, NULL, &sa) == 0 && sa.sa_handler == SIG_IGN, "an ignored signal not named: ignored");
    ccheck(sigaction(SIGTERM, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL, "the spawner's handler: the default");
    if (strcmp(argv[3], "a") == 0) {
        /* addopen (5), adddup2 (5, 7), addclose (5), addchdir_np ("/etc"). */
        ccheck(read(7, buf, 5) == 5 && memcmp(buf, "Hello", 5) == 0, "addopen and adddup2");
        errno = 0;
        ccheck(fcntl(5, F_GETFD) == -1 && errno == EBADF, "addclose");
        ccheck(getcwd(cwd, sizeof cwd) != NULL && strcmp(cwd, "/etc") == 0, "addchdir_np");
        ccheck(getpgrp() == getpid(), "POSIX_SPAWN_SETPGROUP (0): a group of its own");
        ccheck(getsid(0) != getpid(), "and the spawner's session");
        child_exit(71);
    }
    /* addfchdir_np (/data's descriptor), addclosefrom_np (8). */
    ccheck(getcwd(cwd, sizeof cwd) != NULL && strcmp(cwd, "/data") == 0, "addfchdir_np");
    errno = 0;
    ccheck(fcntl(20, F_GETFD) == -1 && errno == EBADF, "addclosefrom_np");
    ccheck(fcntl(6, F_GETFD) == 0, "a descriptor below it kept");
    ccheck(getsid(0) == getsid(getppid()) && getpgrp() == getpgid(getppid()), "the spawner's session and group");
    child_exit(72);
}

static int child_main(int argc, char **argv)
{
    const char *c = argc >= 3 ? argv[2] : "";
    static char name[64];
    (void)snprintf(name, sizeof name, "new program, %s", c);
    child_case = name;
    if (strcmp(c, "basic") == 0) {
        return child_basic(argc, argv);
    }
    if (strcmp(c, "fds") == 0) {
        return child_fds(argc, argv);
    }
    if (strcmp(c, "sig") == 0) {
        return child_sig();
    }
    if (strcmp(c, "sigwait") == 0) {
        return child_sigwait();
    }
    if (strcmp(c, "threads") == 0) {
        return child_threads();
    }
    if (strcmp(c, "chain") == 0) {
        return child_chain(argc, argv);
    }
    if (strcmp(c, "spawned") == 0) {
        return child_spawned(argc, argv);
    }
    if (strcmp(c, "std") == 0) {
        /* Which of descriptors 0, 1 and 2 are open: a bit each; and a
         * fourth for a line written to descriptor 1. */
        static const char l[] = "exec: (a new program's write to its standard output)\n";
        int open3 = (fcntl(0, F_GETFD) == 0) | (fcntl(1, F_GETFD) == 0) << 1 | (fcntl(2, F_GETFD) == 0) << 2;
        _exit(open3 | (write(1, l, sizeof l - 1u) == (ssize_t)(sizeof l - 1u)) << 3);
    }
    if (strcmp(c, "forkwait") == 0) {
        /* Phase 7 step 9 (the exit program's find): a new program forks
         * and waits at once, no call between that writes its IPC buffer:
         * proc_wait's reply, more words than the registers hold, must
         * reach it (it was lost: the new program's buffers were
         * vm_allocate's pages, read-only after the fork; glibc's
         * sysdeps/joist/init-first.c). Three times: the first is the one
         * that failed. */
        for (int i = 0; i < 3; i++) {
            pid_t g = fork();
            if (g == 0) {
                _exit(40 + i);
            }
            int st = -1;
            errno = 0;
            pid_t w = waitpid(g, &st, 0);
            ccheck(g > 0 && w == g && WIFEXITED(st) && WEXITSTATUS(st) == 40 + i,
                   "fork, then waitpid with no call between: the child and its status");
        }
        child_exit(73);
    }
    if (strcmp(c, "exit") == 0 && argc == 4) {
        _exit(atoi(argv[3]));
    }
    if (strcmp(c, "sleep") == 0 && argc == 4) {
        ms((unsigned)atoi(argv[3]));
        _exit(0);
    }
    /* An execve that should have failed ran. */
    gt_say("exec: a second program that should never have run FAILED\n");
    _exit(98);
}

/* ================= the first program ================= */

/* An execve that should have run came back: its error said, the code 120. */
static void __attribute__((noreturn)) fell(void)
{
    int err = errno;
    char line[120];
    (void)snprintf(line, sizeof line, "exec: (pid %d: execve came back, errno %d (0x%x))\n", (int)getpid(), err,
                   (unsigned)err);
    gt_say(line);
    _exit(120);
}

/* fork, then execve of the second program with these arguments (after
 * "glibctest execchild"): its exit code. */
static pid_t fork_exec(char *const av[])
{
    pid_t p = fork();
    if (p == 0) {
        (void)execv(PROG, av);
        fell();
    }
    return p;
}

static int run_exit(int code)
{
    char num[16];
    (void)snprintf(num, sizeof num, "%d", code);
    char *av[] = {"glibctest", "execchild", "exit", num, NULL};
    return wait_code(fork_exec(av));
}

/* The standard descriptors as a new program gets them from this one. */
static int std_passed(void)
{
    char *av[] = {"glibctest", "execchild", "std", NULL};
    return wait_code(fork_exec(av));
}

/* ---- 1 ---- */

static void test_basic(void)
{
    at = "basic";
    pid_t c = fork();
    if (c == 0) {
        pid_t g = fork();
        if (g == 0) {
            ms(300);
            _exit(7);
        }
        char a[16], b[16], d[16];
        (void)snprintf(a, sizeof a, "%d", (int)getpid());
        (void)snprintf(b, sizeof b, "%d", (int)getppid());
        (void)snprintf(d, sizeof d, "%d", (int)g);
        if (chdir("/data") != 0) {
            _exit(121);
        }
        (void)umask(027);
        char *av[] = {"glibctest", "execchild", "basic", a, b, d, "arg with space", "", NULL};
        char *ev[] = {"A=1", "B=two", NULL};
        (void)execve(PROG, av, ev);
        fell();
    }
    int r = wait_code(c);
    if (r != 21) {
        note("basic: the second program's code", r, 0);
    }
    check(r == 21, "execve of a second program from stubfs: its arguments, environment, working directory and "
                   "umask; the same pid and parent; the old program's child still waitable");
}

/* ---- 2 ---- */

static void test_fds(void)
{
    at = "fds";
    pid_t c = fork();
    if (c == 0) {
        child_case = "fds, before the exec";
        char buf[16];
        int a = open("/hello.txt", O_RDONLY);
        ccheck(a >= 0 && read(a, buf, 6) == 6, "a file open, 6 bytes read");
        int b = open("/etc/hostname", O_RDONLY | O_CLOEXEC);
        int d = dup(a);
        int u = open("/tmp/exec-unlinked", O_RDWR | O_CREAT | O_TRUNC, 0600);
        ccheck(u >= 0 && write(u, "0123456789", 10) == 10 && unlink("/tmp/exec-unlinked") == 0, "a file made and unlinked");
        int u2 = dup(u);
        int e = open("/etc/hostname", O_RDONLY);
        ccheck(b >= 0 && d >= 0 && u2 >= 0 && e >= 0 && fcntl(e, F_SETFD, FD_CLOEXEC) == 0, "the descriptors");
        enum { N = 200 };
        int f0 = -1, ok = 1;
        for (int k = 0; k < N; k++) {
            int f = open("/data/sub/lines.txt", O_RDONLY);
            if (k == 0) {
                f0 = f;
            }
            ok = ok && f == f0 + k && lseek(f, k % 10, SEEK_SET) == k % 10;
        }
        ccheck(ok, "200 files open at once");
        if (child_failed) {
            _exit(99);
        }
        char s[8][16];
        int v[8] = {a, b, d, u, u2, e, f0, N};
        char *av[12] = {"glibctest", "execchild", "fds"};
        for (int i = 0; i < 8; i++) {
            (void)snprintf(s[i], sizeof s[i], "%d", v[i]);
            av[3 + i] = s[i];
        }
        av[11] = NULL;
        (void)execv(PROG, av);
        fell();
    }
    int r = wait_code(c);
    if (r != 22) {
        note("fds: the second program's code", r, 0);
    }
    check(r == 22, "descriptors: kept with their offsets, FD_CLOEXEC ones closed, a dup'ed one closed only with the "
                   "last (the server sees the last sender go), 200 open at once");
}

/* ---- 3 ---- */

static void on_other(int s)
{
    (void)s;
}

static int hook_stage, hook_ms;
static void hook_hold(int stage)
{
    if (stage != hook_stage) {
        return;
    }
    /* (The other threads may be stopped: no lock, no library call.) */
    sh->word = 1;
    uint64_t end = now_ns() + (uint64_t)hook_ms * 1000000ull;
    while (now_ns() < end) {
    }
}

/* A child that blocks SIGUSR1 and execs "sigwait"; its parent kills it
 * with SIGUSR1 once the child is at STAGE of its exec (0: DELAY_US after
 * it said it is about to call execve). The second program's code. */
static int kill_during(int stage, unsigned delay_us)
{
    sh->word = 0;
    sh->ready = 0;
    pid_t c = fork();
    if (c == 0) {
        sigset_t one;
        (void)sigemptyset(&one);
        (void)sigaddset(&one, SIGUSR1);
        (void)sigprocmask(SIG_BLOCK, &one, NULL);
        if (stage != 0) {
            hook_stage = stage;
            hook_ms = 40;
            __joist_exec_test_hook = hook_hold;
        }
        char *av[] = {"glibctest", "execchild", "sigwait", NULL};
        sh->ready = 1;
        (void)execv(PROG, av);
        fell();
    }
    int there = stage != 0 ? until(&sh->word, 5000) : until(&sh->ready, 5000);
    if (stage == 0) {
        uint64_t end = now_ns() + (uint64_t)delay_us * 1000ull;
        while (now_ns() < end) {
        }
    }
    int k = kill(c, SIGUSR1);
    int r = wait_code(c);
    if (!there || k != 0 || r != 33) {
        note("kill during an exec: the stage, the delay (us)", stage, (long)delay_us);
        note("kill's result, the second program's code", k, r);
    }
    return there && k == 0 && r == 33;
}

/* procstub forgets the old program's message port at the point of no
 * return: a proc_getmsgport asked then isn't answered until the new program
 * has given its own, and is answered with that one. The child holds at
 * stage 2 of its exec (the old threads stopped, the new task pending)
 * until its parent lets it go. */
static void hook_wait(int stage)
{
    if (stage != 2) {
        return;
    }
    sh->word = 1;
    uint64_t end = now_ns() + 5000000000ull;
    while (sh->go != 2 && now_ns() < end) {
    }
}

static pid_t asked_pid;
static mach_port_t asked_port;
static error_t asked_err;
static volatile int asked_done;
static void *asker(void *arg)
{
    (void)arg;
    process_t proc = getproc();
    asked_err = proc_getmsgport(proc, asked_pid, &asked_port);
    (void)mach_port_deallocate(mach_task_self(), proc);
    asked_done = 1;
    return NULL;
}

static int msgport_forgotten(void)
{
    sh->word = 0;
    sh->ready = 0;
    sh->go = 0;
    pid_t c = fork();
    if (c == 0) {
        sigset_t one;
        (void)sigemptyset(&one);
        (void)sigaddset(&one, SIGUSR1);
        (void)sigprocmask(SIG_BLOCK, &one, NULL);
        __joist_exec_test_hook = hook_wait;
        char *av[] = {"glibctest", "execchild", "sigwait", NULL};
        sh->ready = 1;
        /* (Its parent reads the old program's message port first.) */
        uint64_t end = now_ns() + 5000000000ull;
        while (sh->go != 1 && now_ns() < end) {
            ms(1);
        }
        (void)execv(PROG, av);
        fell();
    }
    int there = until(&sh->ready, 5000);
    process_t proc = getproc();
    mach_port_t old = MACH_PORT_NULL;
    error_t e0 = proc_getmsgport(proc, c, &old);
    (void)mach_port_deallocate(mach_task_self(), proc);
    sh->go = 1;
    there = until(&sh->word, 5000) && there;
    asked_pid = c;
    asked_port = MACH_PORT_NULL;
    asked_err = -1;
    asked_done = 0;
    pthread_t t;
    int made = pthread_create(&t, NULL, asker, NULL) == 0;
    ms(100);
    int held = made && !asked_done; /* (the child holds until go is 2) */
    sh->go = 2;
    uint64_t end = now_ns() + 5000000000ull;
    while (made && !asked_done && now_ns() < end) {
        ms(1);
    }
    int answered = made && asked_done;
    if (answered) {
        (void)pthread_join(t, NULL);
    }
    int fresh = answered && asked_err == 0 && MACH_PORT_VALID(asked_port) && asked_port != old;
    int k = kill(c, SIGUSR1);
    int r = wait_code(c);
    int ok = there && e0 == 0 && MACH_PORT_VALID(old) && held && fresh && k == 0 && r == 33;
    if (!ok) {
        note("the message port asked after the point of no return: the child there, the old port's error", there, e0);
        note("  held while the child was, answered after", held, answered);
        note("  its error, another port than the old one", asked_err, fresh);
        note("  kill's result, the second program's code", k, r);
    }
    if (MACH_PORT_VALID(old)) {
        (void)mach_port_deallocate(mach_task_self(), old);
    }
    if (answered && MACH_PORT_VALID(asked_port)) {
        (void)mach_port_deallocate(mach_task_self(), asked_port);
    }
    return ok;
}

static void test_signals(void)
{
    at = "signals";
    pid_t c = fork();
    if (c == 0) {
        sigset_t two;
        (void)sigemptyset(&two);
        (void)sigaddset(&two, SIGUSR1);
        (void)sigaddset(&two, SIGUSR2);
        (void)sigprocmask(SIG_BLOCK, &two, NULL);
        (void)signal(SIGHUP, SIG_IGN);
        (void)signal(SIGTERM, on_other);
        (void)signal(SIGINT, on_other);
        (void)raise(SIGUSR1);
        char *av[] = {"glibctest", "execchild", "sig", NULL};
        (void)execv(PROG, av);
        fell();
    }
    int r = wait_code(c);
    if (r != 23) {
        note("signals: the second program's code", r, 0);
    }
    check(r == 23, "signals: the mask and the ignored kept, handlers reset, a pending one delivered");

    at = "kill during an exec";
    check(kill_during(1, 0), "a kill sent during an exec, the caller held just before the point of no return: "
                             "delivered to the new program");
    check(kill_during(2, 0), "a kill sent just after the point of no return (the old threads stopped, the new task "
                             "pending): delivered to the new program");
    int ok = 1;
    for (unsigned i = 0; i < 20u; i++) {
        ok = kill_during(0, i * 150u) && ok;
    }
    check(ok, "a kill sent at 20 other moments of an exec: never lost");
    check(msgport_forgotten(), "the old program's message port forgotten at the point of no return: a proc_getmsgport "
                               "asked then waits for the new program's, and gets that one");
}

/* ---- 4 ---- */

static void *w_malloc(void *arg)
{
    (void)arg;
    for (;;) {
        void *p = malloc(64u + (size_t)(sh->cnt[0] % 5000));
        free(p);
        sh->cnt[0]++;
    }
    return NULL;
}
static void *w_stdio(void *arg)
{
    FILE *f = arg;
    for (;;) {
        (void)fprintf(f, "%ld\n", sh->cnt[1]);
        if (sh->cnt[1] % 64 == 0) {
            (void)fflush(f);
            rewind(f);
        }
        sh->cnt[1]++;
    }
    return NULL;
}
static void *w_rpc(void *arg)
{
    (void)arg;
    struct stat st;
    for (;;) {
        (void)stat("/hello.txt", &st);
        sh->cnt[2]++;
    }
    return NULL;
}

/* At the point of no return, the other threads stopped and the new task
 * not yet started (the hook's stage 2): their counters must stand still
 * for 20 ms. sh->word says which: 1 still, 2 one moved. */
static void hook_frozen(int stage)
{
    if (stage != 2) {
        return;
    }
    long a = sh->cnt[0], b = sh->cnt[1], c = sh->cnt[2];
    uint64_t end = now_ns() + 20000000ull;
    while (now_ns() < end) {
        /* (The CPU given away each time round: on one CPU a thread left
         * running would otherwise get it only when this one's time is
         * up, which 20 ms may not see.) */
        (void)sys4(K_SYS_YIELD, 0, 0, 0, 0);
    }
    sh->word = a == sh->cnt[0] && b == sh->cnt[1] && c == sh->cnt[2] ? 1 : 2;
}

static void test_threads(void)
{
    at = "threads";
    int ok = 1, still = 1;
    for (unsigned round = 0; round < 10u; round++) {
        sh->cnt[0] = sh->cnt[1] = sh->cnt[2] = 0;
        sh->word = 0;
        pid_t c = fork();
        if (c == 0) {
            FILE *f = fopen("/tmp/exec-out", "w");
            pthread_t t[3];
            if (f == NULL || pthread_create(&t[0], NULL, w_malloc, NULL) != 0 ||
                pthread_create(&t[1], NULL, w_stdio, f) != 0 || pthread_create(&t[2], NULL, w_rpc, NULL) != 0) {
                _exit(121);
            }
            while (sh->cnt[0] == 0 || sh->cnt[1] == 0 || sh->cnt[2] == 0) {
                ms(1);
            }
            uint64_t end = now_ns() + (uint64_t)round * 700000ull;
            while (now_ns() < end) {
            }
            char *av[] = {"glibctest", "execchild", "threads", NULL};
            __joist_exec_test_hook = hook_frozen;
            (void)execv(PROG, av);
            fell();
        }
        int r = wait_code(c);
        if (r != 35 || sh->word != 1) {
            note("threads: the round, the second program's code", (long)round, r);
            note("  the old threads at the point of no return (1: still, 2: one ran)", sh->word, 0);
        }
        ok = ok && r == 35;
        still = still && sh->word == 1;
    }
    check(still, "at the point of no return, before the new task is started, the old program's other threads stand "
                 "still (10 times, 20 ms each)");
    check(ok, "execve with other threads busy at malloc, stdio and RPCs, 10 times: none is seen again");
}

/* Every page of this program's file that a program can map (its segments'
 * pages in the file) read once, so that mm has them all cached. Until this
 * was done mm had one free page fewer after test_many's 700 execs in two
 * boots of three, and one more after the 2400: each a page of this file
 * (pages 209 and 2 of it, text and read-only data) that this program or a
 * child first touched then; mm keeps a file's cached pages while the file
 * is mapped (p7-exec3, shown with a diagnostic build of mm, kept in its patch). With all of them
 * read first no exec can make mm read another, and the free pages must
 * come back to the page. */
static int touch_one(struct dl_phdr_info *info, size_t size, void *sum)
{
    (void)size;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD || ph->p_filesz == 0) {
            continue;
        }
        uintptr_t a = (info->dlpi_addr + ph->p_vaddr) & ~(uintptr_t)(PG - 1u);
        uintptr_t end = info->dlpi_addr + ph->p_vaddr + ph->p_filesz;
        for (; a < end; a += PG) {
            *(unsigned *)sum += *(const volatile unsigned char *)a;
        }
    }
    return 0;
}
static unsigned touch_program(void)
{
    unsigned s = 0;
    (void)dl_iterate_phdr(touch_one, &s);
    return s;
}

static void test_many(void)
{
    at = "many";
    /* What the first rounds leave for good (mm's cache of the program's
     * file, all of it: touch_program; stubfs's and procstub's threads and
     * memory) is there before the counts are read. */
    (void)touch_program();
    int ok = 1;
    for (int i = 0; i < 10; i++) {
        ok = run_exit(3) == 3 && ok;
    }
    struct counts c0, c1;
    int have = counts_settled(&c0);

    at = "chain";
    pid_t c = fork();
    if (c == 0) {
        char me[16];
        (void)snprintf(me, sizeof me, "%d", (int)getpid());
        char *av[] = {"glibctest", "execchild", "chain", "200", me, NULL};
        (void)execv(PROG, av);
        fell();
    }
    int r = wait_code(c);
    if (r != 44) {
        note("chain: the last program's code", r, 0);
    }
    check(ok && r == 44, "200 execs in a chain, each the same process: the last one's status");

    at = "500 children";
    int good = 0;
    for (int i = 0; i < 500; i++) {
        good += run_exit(1 + i % 50) == 1 + i % 50;
    }
    if (good != 500) {
        note("of 500 children that each exec, good", good, 0);
    }
    check(good == 500, "500 children that each exec: each one's status");

    have = have && counts_settled(&c1);
    static const char *const name[9] = {"mm's tasks",        "mm's free pages",      "mm's records' faults",
                                        "the kernel's objects", "the kernel's threads", "the kernel's spaces",
                                        "the kernel's leaves",  "the kernel's mappings", "the pages lent for page tables"};
    for (int i = 0; i < 9; i++) {
        char line[120];
        (void)snprintf(line, sizeof line, "%s before, after", name[i]);
        note(line, (long)c0.v[i], (long)c1.v[i]);
    }
    /* (Free pages: the same to the page, the numbers above. "Within 8"
     * until p7-exec3: the page that was missing was a page of this
     * program's file, cached at its first reading: touch_program.) */
    check(have && c0.v[0] == c1.v[0] && c1.v[1] == c0.v[1] && c1.v[2] == 0,
          "after them mm's tasks and its free pages as they were (to the page), its records sound");
    check(have && c0.v[3] == c1.v[3] && c0.v[4] == c1.v[4] && c0.v[5] == c1.v[5] && c0.v[6] == c1.v[6] &&
              c0.v[8] == c1.v[8],
          "and the kernel's objects, threads, spaces, leaves and page-table pages as they were");

    /* Badge accounts. The kernel counts them for nobody to read, but its
     * table has 1024 entries in this image (JOIST_MAX_BADGE_ACCTS), and
     * with the table full the next new badge is refused: mm's for a
     * builder, stubfs's for the open it makes for execstub, procstub's
     * for a process. So more execs of each kind than the table has
     * entries: an account left behind by each exec of a chain, or by each
     * child, would fill it, and an exec or a fork would fail. 1300 execs
     * in chains and 1100 children since the counts were first read. */
    at = "long chain";
    c = fork();
    if (c == 0) {
        char me[16];
        (void)snprintf(me, sizeof me, "%d", (int)getpid());
        char *av[] = {"glibctest", "execchild", "chain", "1100", me, NULL};
        (void)execv(PROG, av);
        fell();
    }
    r = wait_code(c);
    at = "600 more children";
    good = 0;
    for (int i = 0; i < 600; i++) {
        good += run_exit(1 + i % 50) == 1 + i % 50;
    }
    if (r != 44 || good != 600) {
        note("the long chain's last code; of 600 more children, good", r, good);
    }
    struct counts c2;
    have = have && counts_settled(&c2);
    if (!have || c0.v[0] != c2.v[0] || c2.v[1] != c0.v[1] || c0.v[3] != c2.v[3] ||
        c0.v[6] != c2.v[6]) {
        note("mm's tasks first, now", (long)c0.v[0], (long)c2.v[0]);
        note("the kernel's objects first, now", (long)c0.v[3], (long)c2.v[3]);
        note("the kernel's leaves first, now", (long)c0.v[6], (long)c2.v[6]);
    }
    note("mm's free pages first, after 1300 chained execs and 1100 children", (long)c0.v[1], (long)c2.v[1]);
    check(r == 44 && good == 600 && have && c0.v[0] == c2.v[0] && c2.v[1] == c0.v[1] &&
              c2.v[2] == 0 && c0.v[3] == c2.v[3] && c0.v[4] == c2.v[4] && c0.v[5] == c2.v[5] && c0.v[6] == c2.v[6] &&
              c0.v[8] == c2.v[8],
          "1100 more execs in a chain and 600 more children (more of each than the kernel has badge accounts, "
          "1024): none refused, and the counts still as they were");
}

/* ---- 5 ---- */

static volatile long ticks;
static void *ticker(void *arg)
{
    (void)arg;
    for (;;) {
        ticks++;
        ms(1);
    }
    return NULL;
}
static volatile sig_atomic_t got_usr2;
static void on_usr2(int s)
{
    (void)s;
    got_usr2++;
}
static int whole_fd = -1;
static int whole_no_child; /* mm has no task for the helper child */
/* fails2: not execve of the path but _hurd_exec_paths of this open file. */
static file_t fails_file = MACH_PORT_NULL;

/* procstub still has this process as it was: another process's kill
 * reaches this one's handler (a proc_reassign made before the failure
 * would have dropped the message port: the kill held for ever, or lost),
 * and the other process is this one's child to wait for. */
static int proc_whole(void)
{
    if (whole_no_child) {
        return 1;
    }
    int u0 = got_usr2;
    pid_t me = getpid();
    pid_t c = fork();
    if (c == 0) {
        _exit(kill(me, SIGUSR2) == 0 ? 0 : 1);
    }
    if (c < 0) {
        return 0;
    }
    int st = 0;
    pid_t w = 0;
    for (int i = 0; i < 400 && (w = waitpid(c, &st, WNOHANG)) <= 0; i++) {
        ms(5);
    }
    if (w != c) {
        (void)kill(c, SIGKILL);
        (void)waitpid(c, &st, 0);
        return 0;
    }
    for (int i = 0; i < 100 && got_usr2 == u0; i++) {
        ms(5);
    }
    return WIFEXITED(st) && WEXITSTATUS(st) == 0 && got_usr2 == u0 + 1;
}

/* An execve that must fail with WANT (or WANT2; -1: with any error), the
 * caller whole after it: 1. */
static int fails2(const char *path, char *const av[], int want, int want2, const char *what)
{
    struct counts c0, c1;
    sigset_t m0, m1;
    char ch = 0;
    int have = counts_now(&c0);
    unsigned caps0 = caps_count();
    off_t off0 = lseek(whole_fd, 0, SEEK_CUR);
    (void)sigprocmask(SIG_BLOCK, NULL, &m0);
    long t0 = ticks;
    int u0 = got_usr2;
    errno = 0;
    int r, err;
    if (fails_file != MACH_PORT_NULL) {
        err = _hurd_exec_paths(mach_task_self(), fails_file, path, path, av, environ);
        r = err ? -1 : 0;
    } else {
        r = execve(path, av, environ);
        err = errno;
    }
    unsigned caps1 = caps_count();
    have = have && counts_now(&c1);
    (void)sigprocmask(SIG_BLOCK, NULL, &m1);
    int ok = r == -1 && (want == -1 ? err != 0 : err == want || err == want2);
    int fd_ok = lseek(whole_fd, 0, SEEK_CUR) == off0 && read(whole_fd, &ch, 1) == 1 && lseek(whole_fd, off0, SEEK_SET) == off0;
    int sig_ok = memcmp(&m0, &m1, sizeof m0) == 0 && raise(SIGUSR2) == 0 && got_usr2 == u0 + 1;
    ms(20);
    int thr_ok = ticks > t0;
    int mm_ok = have && c0.v[0] == c1.v[0];
    int proc_ok = proc_whole();
    if (!proc_ok) {
        note("  another process's kill did not reach this one (procstub's view of it changed)", 0, 0);
    }
    if (!(ok && fd_ok && sig_ok && thr_ok && mm_ok && proc_ok && caps0 == caps1)) {
        note(what, r, err);
        note("  the descriptor, the signals", fd_ok, sig_ok);
        note("  the other thread, mm's tasks the same", thr_ok, mm_ok);
        note("  its capabilities before, after", (long)caps0, (long)caps1);
    }
    return ok && fd_ok && sig_ok && thr_ok && mm_ok && proc_ok && caps0 == caps1;
}
static int fails(const char *path, int want, const char *what)
{
    char *av[] = {"glibctest", "execchild", "unexpected", NULL};
    return fails2(path, av, want, want, what);
}

/* mm out of pages: this program writes anonymous pages until mm refuses one
 * (its tree's ceiling less the pages kept for its files' cached pages:
 * 0028's amendment of 2026-12-23), takes that fault's SIGBUS in a handler,
 * gives back OOM_MARGIN pages for its own needs, and calls execve with 100
 * KiB of environment: the new program's start-up block alone is more pages
 * (a builder's PAGEs) than were given back, so mm refuses the build, and
 * the caller must be whole. (Until the amendment a program at its ceiling
 * hung instead of taking the signal: its own code, mm's cache of its file
 * since execstub builds it, had been evicted for its anonymous pages and
 * could not come back. Everything this needs is made before the pages are
 * written: after them there is no page for a malloc.) */
#define OOM_LEN (80u * 1024u * 1024u) /* more than the tree may have (64 MiB) */
#define OOM_MARGIN 16u
static sigjmp_buf oom_env;
static volatile size_t oom_pages;
static void on_bus(int s)
{
    (void)s;
    siglongjmp(oom_env, 1);
}

static void test_out_of_pages(void)
{
    at = "mm out of pages";
    static char *av[] = {"glibctest", "execchild", "unexpected", NULL};
    size_t n = 100u * 1024u;
    char *big = malloc(n);
    volatile char *p = mmap(NULL, OOM_LEN, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (big == NULL || p == MAP_FAILED) {
        check(0, "execve with mm out of pages: its set-up");
        return;
    }
    memset(big, 'e', n - 1u);
    big[n - 1u] = 0;
    (void)setenv("BIG", big, 1);
    struct sigaction sa, old;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_bus;
    (void)sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGBUS, &sa, &old);
    struct counts c0, c1;
    int have = counts_now(&c0);
    oom_pages = 0;
    if (sigsetjmp(oom_env, 1) == 0) {
        for (; oom_pages < OOM_LEN / PG; oom_pages++) {
            p[oom_pages * PG] = 1;
        }
    }
    size_t got = oom_pages;
    int refused = got > OOM_MARGIN && got < OOM_LEN / PG;
    if (refused) {
        (void)munmap((void *)(p + (got - OOM_MARGIN) * PG), OOM_MARGIN * PG);
    }
    whole_no_child = 1; /* (a fork's copies need pages too) */
    int ok = refused && fails2(PROG, av, ENOMEM, ENOMEM, "mm out of pages");
    whole_no_child = 0;
    have = have && counts_now(&c1);
    (void)munmap((void *)p, OOM_LEN);
    (void)sigaction(SIGBUS, &old, NULL);
    (void)unsetenv("BIG");
    free(big);
    note("pages written until mm refused one (SIGBUS, caught), of", (long)got, (long)(OOM_LEN / PG));
    if (have) {
        note("mm's free pages before, and at the refused execve", (long)c0.v[1], (long)c1.v[1]);
    }
    check(ok, "execve with mm out of pages (its tree at its ceiling, a build of more pages than are left): ENOMEM, the caller whole");
    /* procstub's view of it, which the pages kept from being asked then. */
    check(proc_whole() && run_exit(5) == 5, "and once the pages are given back another process's kill reaches it, and a child execs again");
}

/* /tmp/exec-bad: the program's first page (its headers) and its size. */
static uint8_t head[PG];
static off_t prog_size;
static int bad_write(int fd, off_t size)
{
    return ftruncate(fd, 0) == 0 && pwrite(fd, head, PG, 0) == (ssize_t)PG && ftruncate(fd, size) == 0;
}
static uint64_t get64(const uint8_t *p)
{
    uint64_t v;
    memcpy(&v, p, 8);
    return v;
}
/* The headers with N bytes at OFF changed: ENOEXEC, the caller whole. */
static int bad_elf(int fd, off_t off, const void *bytes, size_t n, const char *what)
{
    int ok = bad_write(fd, prog_size) && pwrite(fd, bytes, n, off) == (ssize_t)n;
    return fails("/tmp/exec-bad", ENOEXEC, what) && ok;
}

static void test_failures(void)
{
    at = "failures";
    pthread_t t;
    (void)pthread_create(&t, NULL, ticker, NULL);
    (void)signal(SIGUSR2, on_usr2);
    whole_fd = open("/hello.txt", O_RDONLY);
    char buf[8];
    int ok = whole_fd >= 0 && read(whole_fd, buf, 6) == 6;
    /* Once before anything is counted: what a first execve leaves for good
     * (a thread's reply port, malloc's memory). */
    (void)fails("/nonexistent", ENOENT, "the first");
    check(ok && fails("/nonexistent", ENOENT, "no file"), "execve of no file: ENOENT, the caller whole (a descriptor's "
                                                          "offset, its capabilities, a handler and the mask, a second "
                                                          "thread, mm's tasks)");
    check(fails("/hello.txt", EACCES, "no execute bit"), "of a file with no execute bit: EACCES, the caller whole");
    check(fails("/data", EACCES, "a directory"), "of a directory: EACCES, the caller whole");
    /* (Both of those are refused where the file is opened for execution.
     * file_exec_paths' own check is for an open that was allowed: the
     * execute bit taken away since.) */
    {
        int xf = open("/tmp/exec-nox", O_RDWR | O_CREAT | O_TRUNC, 0755);
        int made = xf >= 0 && write(xf, "\177ELF", 4) == 4;
        (void)close(xf);
        file_t f = made ? file_name_lookup("/tmp/exec-nox", O_EXEC, 0) : MACH_PORT_NULL;
        made = made && MACH_PORT_VALID(f) && chmod("/tmp/exec-nox", 0644) == 0;
        fails_file = f;
        check(made && fails("/tmp/exec-nox", EACCES, "the execute bit gone since the open"),
              "of a file opened for execution whose execute bit went since (file_exec_paths' own check): EACCES, the "
              "caller whole");
        fails_file = MACH_PORT_NULL;
        if (MACH_PORT_VALID(f)) {
            (void)mach_port_deallocate(mach_task_self(), f);
        }
        (void)unlink("/tmp/exec-nox");
    }

    at = "damaged ELF";
    int pf = open(PROG, O_RDONLY);
    struct stat st;
    ok = pf >= 0 && fstat(pf, &st) == 0 && pread(pf, head, PG, 0) == (ssize_t)PG;
    (void)close(pf);
    prog_size = st.st_size;
    int fd = open("/tmp/exec-bad", O_RDWR | O_CREAT | O_TRUNC, 0755);
    ok = ok && fd >= 0 && memcmp(head, "\177ELF", 4) == 0;
    uint64_t phoff = get64(head + 32);
    unsigned phnum = (unsigned)head[56] | (unsigned)head[57] << 8;
    /* Its first two PT_LOAD headers. */
    off_t load[2] = {0, 0};
    for (unsigned i = 0, k = 0; ok && i < phnum && k < 2u && phoff + (i + 1u) * 56u <= PG; i++) {
        if (head[phoff + i * 56u] == 1 && head[phoff + i * 56u + 1u] == 0) {
            load[k++] = (off_t)(phoff + i * 56u);
        }
    }
    ok = ok && load[0] != 0 && load[1] != 0;
    check(ok, "(the program's headers read, a file to damage made)");
    if (ok) {
        ok = ftruncate(fd, 0) == 0;
        check(ok && fails("/tmp/exec-bad", ENOEXEC, "an empty file"), "of an empty file: ENOEXEC, the caller whole");
        ok = pwrite(fd, "#!/bin/program\n", 15, 0) == 15;
        check(ok && fails("/tmp/exec-bad", ENOEXEC, "a script"), "of a #! script: ENOEXEC (Phase 8's), the caller whole");
        ok = bad_write(fd, PG);
        check(ok && fails("/tmp/exec-bad", ENOEXEC, "a truncated file"),
              "of an ELF cut short (its segments past the file's end): ENOEXEC, the caller whole");
        static const uint8_t zero = 0, dyn[2] = {3, 0}, i386[2] = {3, 0}, interp[4] = {3, 0, 0, 0}, wx[4] = {7, 0, 0, 0},
                             far[8] = {0, 0, 0x10, 0, 0, 0, 0, 0};
        check(bad_elf(fd, 0, &zero, 1, "a bad magic"), "of a file that isn't ELF: ENOEXEC, the caller whole");
        check(bad_elf(fd, 16, dyn, 2, "ET_DYN"), "of a shared object (ET_DYN): ENOEXEC, the caller whole");
        check(bad_elf(fd, 18, i386, 2, "another machine"), "of another machine's program: ENOEXEC, the caller whole");
        check(bad_elf(fd, (off_t)(phoff + (phnum - 1u) * 56u), interp, 4, "PT_INTERP"),
              "of a program with an interpreter (PT_INTERP: step 10's): ENOEXEC, the caller whole");
        check(bad_elf(fd, load[0] + 4, wx, 4, "W and X"), "of a segment writable and executable: ENOEXEC, the caller whole");
        check(bad_elf(fd, load[1] + 16, head + load[0] + 16, 8, "overlap"),
              "of two segments that overlap: ENOEXEC, the caller whole");
        check(bad_elf(fd, 32, far, 8, "phoff"), "of program headers past the bytes read: ENOEXEC, the caller whole");
    }
    (void)close(fd);
    (void)unlink("/tmp/exec-bad");

    at = "E2BIG";
    enum { BIG = 130 * 1024 };
    char *big = malloc(BIG);
    if (big != NULL) {
        memset(big, 'a', BIG - 1);
        big[BIG - 1] = 0;
    }
    char *av[] = {"glibctest", "execchild", "unexpected", big, NULL};
    check(big != NULL && fails2(PROG, av, E2BIG, E2BIG, "E2BIG"),
          "with 130 KiB of arguments: E2BIG, the caller whole");
    if (big != NULL) {
        /* ... and just under the 128 KiB it does run. */
        big[100 * 1024] = 0;
        pid_t c = fork();
        if (c == 0) {
            char *bv[] = {"glibctest", "execchild", "exit", "8", NULL};
            (void)setenv("BIG", big, 1);
            (void)execv(PROG, bv);
            fell();
        }
        check(wait_code(c) == 8, "with 100 KiB of environment: it runs");
    }
    free(big);

    at = "mm out of tasks";
    enum { MAX = 64 };
    static pid_t pids[MAX];
    int n = 0, err = 0;
    for (; n < MAX; n++) {
        pid_t p = fork();
        if (p == 0) {
            for (;;) {
                ms(1000);
            }
        }
        if (p < 0) {
            err = errno;
            break;
        }
        pids[n] = p;
    }
    note("children until fork failed, errno", n, err);
    ok = n == 11 && err == EAGAIN;
    whole_no_child = 1;
    ok = fails(PROG, EAGAIN, "mm out of tasks") && ok;
    whole_no_child = 0;
    check(ok, "execve with mm out of tasks (a tree of 12, full): EAGAIN, the caller whole");
    for (int i = 0; i < n; i++) {
        (void)kill(pids[i], SIGKILL);
    }
    ok = 1;
    for (int i = 0; i < n; i++) {
        ok = wait_code(pids[i]) == -SIGKILL && ok;
    }
    check(ok && run_exit(5) == 5, "and once they are gone a child execs again");
    test_out_of_pages();
}

/* ---- 6 ---- */

static void hook_die(int stage)
{
    if (stage == hook_stage) {
        sh->word = 1;
        (void)sys4(K_SYS_TASK_DESTROY, 1, 0, 0, 0);
    }
}

static void test_killed(void)
{
    at = "killed during an exec";
    struct counts c0, c1;
    int have = counts_settled(&c0);
    for (int stage = 1; stage <= 2; stage++) {
        sh->word = 0;
        pid_t c = fork();
        if (c == 0) {
            hook_stage = stage;
            __joist_exec_test_hook = hook_die;
            char *av[] = {"glibctest", "execchild", "unexpected", NULL};
            (void)execv(PROG, av);
            fell();
        }
        int r = wait_code(c);
        errno = 0;
        int st;
        pid_t w = wait(&st);
        if (r != -SIGKILL || !sh->word) {
            note("killed during an exec: the stage, the child's code", stage, r);
        }
        check(sh->word && r == -SIGKILL && w == -1 && errno == ECHILD,
              stage == 1 ? "the caller killed during an exec, before the point of no return: its parent's wait ends "
                           "(killed), no child left"
                         : "the caller killed after the point of no return, the new task still pending: its parent's "
                           "wait ends (killed), no child left");
    }
    have = have && counts_settled(&c1);
    if (!have || c0.v[0] != c1.v[0] || c0.v[5] != c1.v[5]) {
        note("mm's tasks before, after", (long)c0.v[0], (long)c1.v[0]);
        note("the kernel's spaces before, after", (long)c0.v[5], (long)c1.v[5]);
    }
    check(have && c0.v[0] == c1.v[0] && c0.v[5] == c1.v[5], "and the new tasks are gone with them (mm's tasks, the "
                                                            "kernel's spaces)");
    check(run_exit(6) == 6, "a child execs after them");
}

/* ---- 7 ---- */

/* A request of mm's on the builder B: mm's answer, or -1. */
static long builder_req(mach_port_t b, uint64_t req, uint64_t a1, uint64_t a2, uint64_t a3)
{
    static uint64_t words[JOIST_MIG_BUF_WORDS];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.r[0] = req, m.r[1] = a1, m.r[2] = a2, m.r[3] = a3;
    m.buf = words;
    return __joist_mig_call(b, &m) != 0 ? -1 : (long)m.r[0];
}

static void test_builder(void)
{
    at = "builder";
    static int ints[INIT_INT_MAX];
    struct joist_newtask nt, nt2;
    file_t file = file_name_lookup(PROG, O_EXEC, 0);
    /* After BUILT: execstub built the task, its builder is dead. */
    error_t e = __joist_newtask(&nt);
    if (!e) {
        e = __joist_exec_into(&nt, file, 0, PROG, PROG, "x", 2, "", 0, NULL, 0, NULL, 0, ints, INIT_INT_MAX);
    }
    long r1 = e ? -2 : builder_req(nt.builder, MM_REQ_MAP_ANON, 0x70000, 1, 1);
    check(!e && r1 == MM_E_STATE, "a builder used after BUILT (a mapping asked for): refused, MM_E_STATE");
    if (e || r1 != MM_E_STATE) {
        note("the build's error, mm's answer", e, r1);
    }
    /* After a cancel: a second reference to the builder outlives the
     * record's. */
    mach_port_t b = nt.builder;
    (void)mach_port_mod_refs(mach_task_self(), b, MACH_PORT_RIGHT_SEND, 1);
    __joist_newtask_end(&nt);
    long r2 = builder_req(b, MM_REQ_MAP_ANON, 0x70000, 1, 1);
    (void)mach_port_deallocate(mach_task_self(), b);
    e = __joist_newtask(&nt);
    b = nt.builder;
    if (!e) {
        (void)mach_port_mod_refs(mach_task_self(), b, MACH_PORT_RIGHT_SEND, 1);
    }
    long r3 = e ? -2 : builder_req(b, MM_REQ_MAP_ANON, 0x70000, 1, 1);
    __joist_newtask_end(&nt);
    long r4 = e ? -2 : builder_req(b, MM_REQ_MAP_ANON, 0x71000, 1, 1);
    if (!e) {
        (void)mach_port_deallocate(mach_task_self(), b);
    }
    check(r2 == MM_E_STATE && r3 == MM_OK && r4 == MM_E_STATE,
          "a builder used after its task was cancelled (built, and not): refused, MM_E_STATE");
    if (!(r2 == MM_E_STATE && r3 == MM_OK && r4 == MM_E_STATE)) {
        note("mm's answers: after BUILT and a cancel, before a cancel", r2, r3);
        note("and after it", r4, e);
    }
    /* For what isn't its task's: a builder makes four requests, each on
     * its own task; another child's id, or a task's own request, is out
     * of its range. */
    e = __joist_newtask(&nt);
    error_t e2 = __joist_newtask(&nt2);
    long r5 = e || e2 ? -2 : builder_req(nt.builder, MM_REQ_CLONE_DONE, nt2.id, 1, 0);
    long r6 = e || e2 ? -2 : builder_req(nt.builder, MM_REQ_CLONE_DONE, nt.id, 0, 0);
    long r7 = e || e2 ? -2 : builder_req(nt2.builder, MM_REQ_MAP_ANON, 0x70000, 1, 1);
    check(r5 == MM_E_RANGE && r6 == MM_E_RANGE && r7 == MM_OK,
          "a builder asked to cancel another task, or to keep its own: refused, MM_E_RANGE; the other task's builder "
          "still good");
    if (!(r5 == MM_E_RANGE && r6 == MM_E_RANGE && r7 == MM_OK)) {
        note("mm's answers: another's cancel, its own keep", r5, r6);
        note("the other's builder after it; the tasks' errors", r7, e | e2);
    }
    __joist_newtask_end(&nt);
    __joist_newtask_end(&nt2);
    (void)mach_port_deallocate(mach_task_self(), file);
    check(run_exit(4) == 4, "a child execs after them");
}

/* ---- 8 ---- */

static void test_spawn(void)
{
    at = "posix_spawn";
    char me[16];
    (void)snprintf(me, sizeof me, "%d", (int)getpid());
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at_;
    sigset_t mask, def;
    (void)sigemptyset(&mask);
    (void)sigaddset(&mask, SIGUSR2);
    (void)sigemptyset(&def);
    (void)sigaddset(&def, SIGHUP);
    (void)signal(SIGHUP, SIG_IGN);
    (void)signal(SIGINT, SIG_IGN);
    (void)signal(SIGTERM, on_other);
    pid_t p = -1;

    char *pv[] = {"glibctest", "execchild", "exit", "70", NULL};
    int s0 = posix_spawn(&p, PROG, NULL, NULL, pv, environ);
    int r0 = s0 == 0 ? wait_code(p) : -1000;
    if (s0 != 0 || r0 != 70) {
        note("posix_spawn (plain): its result, the child's code", s0, r0);
    }
    check(s0 == 0 && p > 0 && r0 == 70, "posix_spawn with no attributes and no file actions: the child's pid and status");
    p = -1;

    char *av[] = {"glibctest", "execchild", "spawned", "a", me, NULL};
    int e = posix_spawn_file_actions_init(&fa);
    e = e ? e : posix_spawn_file_actions_addopen(&fa, 5, "/hello.txt", O_RDONLY, 0);
    e = e ? e : posix_spawn_file_actions_adddup2(&fa, 5, 7);
    e = e ? e : posix_spawn_file_actions_addclose(&fa, 5);
    e = e ? e : posix_spawn_file_actions_addchdir_np(&fa, "/etc");
    e = e ? e : posix_spawnattr_init(&at_);
    e = e ? e : posix_spawnattr_setsigmask(&at_, &mask);
    e = e ? e : posix_spawnattr_setsigdefault(&at_, &def);
    e = e ? e : posix_spawnattr_setpgroup(&at_, 0);
    e = e ? e : posix_spawnattr_setflags(&at_, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_SETPGROUP);
    int s = e ? e : posix_spawn(&p, PROG, &fa, &at_, av, environ);
    int r = s == 0 ? wait_code(p) : -1000;
    if (s != 0 || r != 71) {
        note("posix_spawn (a): its result, the child's code", s, r);
    }
    check(s == 0 && p > 0 && r == 71, "posix_spawn: addopen, adddup2, addclose, addchdir_np; SETSIGMASK, SETSIGDEF, "
                                      "SETPGROUP; the child's pid and status");
    char cwd[64];
    check(getcwd(cwd, sizeof cwd) != NULL && strcmp(cwd, "/") == 0 && fcntl(7, F_GETFD) == -1,
          "and nothing of them in the parent (its working directory, its descriptors)");
    (void)posix_spawn_file_actions_destroy(&fa);
    (void)posix_spawnattr_destroy(&at_);

    av[3] = "b";
    int dir = open("/data", O_RDONLY | O_DIRECTORY);
    int file = open("/hello.txt", O_RDONLY);
    int lo = dup2(file, 6), hi = dup2(file, 20);
    e = posix_spawn_file_actions_init(&fa);
    e = e ? e : posix_spawn_file_actions_addfchdir_np(&fa, dir);
    e = e ? e : posix_spawn_file_actions_addclosefrom_np(&fa, 8);
    e = e ? e : posix_spawnattr_init(&at_);
    e = e ? e : posix_spawnattr_setsigmask(&at_, &mask);
    e = e ? e : posix_spawnattr_setsigdefault(&at_, &def);
    e = e ? e : posix_spawnattr_setflags(&at_, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    /* posix_spawnp, by PATH. */
    (void)setenv("PATH", "/nonexistent:/data:/bin", 1);
    p = -1;
    s = e || dir < 0 || lo != 6 || hi != 20 ? -1 : posix_spawnp(&p, "program", &fa, &at_, av, environ);
    r = s == 0 ? wait_code(p) : -1000;
    if (s != 0 || r != 72) {
        note("posix_spawnp (b): its result, the child's code", s, r);
    }
    check(s == 0 && p > 0 && r == 72, "posix_spawnp by PATH: addfchdir_np, addclosefrom_np; the spawner's group and "
                                      "session");
    /* POSIX_SPAWN_SETSID is proc_setsid on the child's process port,
     * which procstub doesn't serve (no setsid until Phase 8's proc): the
     * spawn is refused in the parent, and nothing is left of the child. */
    {
        posix_spawnattr_t sa;
        char *zv[] = {"glibctest", "execchild", "unexpected", NULL};
        pid_t q = -1;
        int st;
        (void)posix_spawnattr_init(&sa);
        (void)posix_spawnattr_setflags(&sa, POSIX_SPAWN_SETSID);
        int z = posix_spawn(&q, PROG, NULL, &sa, zv, environ);
        errno = 0;
        pid_t w = waitpid(-1, &st, WNOHANG);
        note("posix_spawn with POSIX_SPAWN_SETSID: its error (procstub serves no proc_setsid)", z, 0);
        check(z != 0 && q == -1 && w == -1 && errno == ECHILD,
              "posix_spawn with POSIX_SPAWN_SETSID: refused in the parent (procstub has no setsid), no child left");
        (void)posix_spawnattr_destroy(&sa);
    }
    (void)close(dir);
    (void)close(file);
    (void)close(6);
    (void)close(20);
    (void)posix_spawn_file_actions_destroy(&fa);
    (void)posix_spawnattr_destroy(&at_);
    (void)signal(SIGHUP, SIG_DFL);
    (void)signal(SIGINT, SIG_DFL);
    (void)signal(SIGTERM, SIG_DFL);

    at = "posix_spawn's errors";
    struct counts c0, c1;
    int have = counts_settled(&c0);
    char *xv[] = {"glibctest", "execchild", "unexpected", NULL};
    int st;
    p = -1;
    int e1 = posix_spawn(&p, "/nonexistent", NULL, NULL, xv, environ);
    int e2 = posix_spawn(&p, "/hello.txt", NULL, NULL, xv, environ);
    int fdb = open("/tmp/exec-script", O_RDWR | O_CREAT | O_TRUNC, 0755);
    (void)!write(fdb, "#!/bin/program\n", 15);
    (void)close(fdb);
    int e3 = posix_spawn(&p, "/tmp/exec-script", NULL, NULL, xv, environ);
    (void)unlink("/tmp/exec-script");
    (void)posix_spawn_file_actions_init(&fa);
    (void)posix_spawn_file_actions_addopen(&fa, 5, "/nonexistent", O_RDONLY, 0);
    int e4 = posix_spawn(&p, PROG, &fa, NULL, xv, environ);
    (void)posix_spawn_file_actions_destroy(&fa);
    (void)posix_spawn_file_actions_init(&fa);
    (void)posix_spawn_file_actions_adddup2(&fa, 99, 5);
    int e5 = posix_spawn(&p, PROG, &fa, NULL, xv, environ);
    (void)posix_spawn_file_actions_destroy(&fa);
    int e6 = posix_spawnp(&p, "no-such-program", NULL, NULL, xv, environ);
    errno = 0;
    pid_t w = wait(&st);
    int werr = errno;
    have = have && counts_settled(&c1);
    int good = e1 == ENOENT && e2 == EACCES && e3 == ENOEXEC && e4 == ENOENT && e5 == EBADF && e6 == ENOENT;
    if (!good || w != -1 || p != -1) {
        note("posix_spawn's errors: no file, no execute bit", e1, e2);
        note("  a script, an action's open of no file", e3, e4);
        note("  an action's dup2 of no descriptor, posix_spawnp of no program", e5, e6);
        note("  wait after them, the pid written", w, p);
    }
    check(good && p == -1, "posix_spawn's errors in the parent: ENOENT, EACCES, ENOEXEC, a file action's ENOENT and "
                           "EBADF, posix_spawnp's ENOENT; no pid written");
    check(w == -1 && werr == ECHILD && have && c0.v[0] == c1.v[0] && c0.v[5] == c1.v[5],
          "and no child left by them: wait is ECHILD, mm's tasks and the kernel's spaces as before");

    at = "setpgid";
    char *sv[] = {"glibctest", "execchild", "sleep", "400", NULL};
    p = -1;
    s = posix_spawn(&p, PROG, NULL, NULL, sv, environ);
    errno = 0;
    int g = s == 0 ? setpgid(p, p) : 0;
    int gerr = errno;
    r = s == 0 ? wait_code(p) : -1000;
    check(s == 0 && g == -1 && gerr == EACCES && r == 0, "setpgid of a spawned child (it has called exec): EACCES");
    sh->ready = 0;
    pid_t c = fork();
    if (c == 0) {
        (void)until(&sh->ready, 5000);
        (void)execv(PROG, sv);
        fell();
    }
    errno = 0;
    int g1 = setpgid(c, c);
    sh->ready = 1;
    int g2 = -2, g2err = 0;
    for (unsigned i = 0; i < 300u && g2 != -1; i++) {
        ms(1);
        errno = 0;
        g2 = setpgid(c, c);
        g2err = errno;
    }
    r = wait_code(c);
    if (!(g1 == 0 && g2 == -1 && g2err == EACCES && r == 0)) {
        note("setpgid of a fork's child before its exec, after", g1, g2);
        note("  errno, the child's code", g2err, r);
    }
    check(g1 == 0 && g2 == -1 && g2err == EACCES && r == 0,
          "setpgid of a fork's child: done before its exec, EACCES once it has called exec");
}

/* ---- 9 ---- */

static void test_relatives(void)
{
    at = "execvp, fexecve";
    (void)setenv("PATH", "/nonexistent:/data:/bin", 1);
    pid_t c = fork();
    if (c == 0) {
        char *av[] = {"glibctest", "execchild", "exit", "9", NULL};
        (void)execvp("program", av);
        fell();
    }
    check(wait_code(c) == 9, "execvp: the program found by PATH");
    c = fork();
    if (c == 0) {
        char *av[] = {"glibctest", "execchild", "unexpected", NULL};
        errno = 0;
        (void)execvp("no-such-program", av);
        _exit(errno == ENOENT ? 10 : 119);
    }
    check(wait_code(c) == 10, "execvp of no program: ENOENT");
    c = fork();
    if (c == 0) {
        char *av[] = {"glibctest", "execchild", "exit", "11", NULL};
        int fd = open(PROG, O_RDONLY | O_EXEC);
        (void)fexecve(fd, av, environ);
        fell();
    }
    check(wait_code(c) == 11, "fexecve: the program by its descriptor");
    c = fork();
    if (c == 0) {
        char *av[] = {"glibctest", "execchild", "exit", "12", NULL};
        char *ev[] = {"ONLY=this", NULL};
        (void)execle(PROG, av[0], av[1], av[2], av[3], (char *)NULL, ev);
        fell();
    }
    check(wait_code(c) == 12, "execle");
    /* Descriptors 0 to 2 are the root's console, which it gives this
     * program with GRANT (p7-exec3; with SEND alone until then, and a new
     * program had none of the three): its to pass on, through a fork and
     * an execve here. A bit each, and one for the new program's write. */
    int std = std_passed();
    if (std != 15) {
        note("descriptors 0 to 2 open in a new program, and its write: the bits", std, 15);
    }
    check(std == 15, "descriptors 0, 1 and 2 open in a new program, and its write to its standard output (the root's console, passed on by execve)");
    /* A new program that forks and waits at once (Phase 7 step 9), started
     * by execve and by posix_spawn. */
    char *fw[] = {"glibctest", "execchild", "forkwait", NULL};
    int fw1 = wait_code(fork_exec(fw));
    pid_t sp = -1;
    int fw2 = posix_spawn(&sp, PROG, NULL, NULL, fw, environ) == 0 ? wait_code(sp) : -1001;
    if (fw1 != 73 || fw2 != 73) {
        note("a new program's fork and waitpid at once: its exit codes", fw1, fw2);
    }
    check(fw1 == 73 && fw2 == 73,
          "a new program (by execve, by posix_spawn) forks and waits at once: waitpid has the child and its status, three times");
}

/* ---- 10 ---- */

static void test_execstub_killed(void)
{
    at = "execstub killed";
    /* A child calls execve; the root is asked to destroy execstub while
     * it serves a request (it answers 2 while execstub is idle). If the
     * exec got through first, the child's second program ends with 61,
     * and another child tries. */
    int landed = 0, code = 0, tries = 0;
    long k = 2;
    for (; tries < 200 && !landed; tries++) {
        sh->ready = 0;
        pid_t c = fork();
        if (c == 0) {
            child_case = "execstub killed";
            (void)signal(SIGUSR2, on_usr2);
            whole_fd = open("/hello.txt", O_RDONLY);
            char *av[] = {"glibctest", "execchild", "exit", "61", NULL};
            sh->ready = 1;
            errno = 0;
            (void)execv(PROG, av);
            int err = errno;
            char ch;
            sigset_t m;
            ccheck(err != 0, "its execve failed with an error");
            ccheck(read(whole_fd, &ch, 1) == 1, "the caller whole after its execve failed: its descriptor reads");
            int before = got_usr2;
            ccheck(raise(SIGUSR2) == 0 && got_usr2 == before + 1, "the caller whole: a handler runs");
            ccheck(sigprocmask(SIG_BLOCK, NULL, &m) == 0 && sigismember(&m, SIGUSR2) == 0, "the caller whole: its mask");
            char line[120];
            (void)snprintf(line, sizeof line, "exec: (execstub killed inside a request: execve's errno %d)\n", err);
            gt_say(line);
            child_exit(62);
        }
        (void)until(&sh->ready, 5000);
        /* Asked until it lands or the child has ended (10 s at most). */
        uint64_t end = now_ns() + 10000000000ull;
        for (unsigned i = 0; now_ns() < end; i++) {
            k = boot_ask(GT_BOOT_KILL, 2, NULL);
            if (k != 2) {
                break;
            }
            int st;
            if (i % 8u == 7u && waitpid(c, &st, WNOHANG) == c) {
                code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
                c = -1;
                break;
            }
        }
        if (c > 0) {
            code = wait_code(c);
        }
        landed = k == 0;
        if (!landed && code != 61) {
            break;
        }
    }
    note("execstub: children tried, the root's last answer (0: destroyed inside a request)", tries, k);
    if (landed) {
        check(code == 62, "execstub destroyed while it serves a request: the caller's execve fails, the caller whole, "
                          "its new task cancelled");
        if (code != 62) {
            note("the child's code", code, 0);
        }
    } else {
        /* (On one CPU a request of execstub's runs from its first call to
         * its answer before this program has the CPU again.) */
        k = boot_ask(GT_BOOT_KILL, 3, NULL);
        gt_say("exec: (execstub was never found inside a request: destroyed between requests)\n");
        check(code == 61 && k == 0, "(every child's exec ran; execstub destroyed between two requests)");
    }
    check(fails2(PROG, (char *[]){"glibctest", "execchild", "unexpected", NULL}, -1, -1, "execstub gone"),
          "execve with execstub gone: an error, the caller whole");
    struct counts c0, c1;
    int have = counts_settled(&c0);
    char *av[] = {"glibctest", "execchild", "unexpected", NULL};
    pid_t p = -1;
    int s = posix_spawn(&p, PROG, NULL, NULL, av, environ);
    errno = 0;
    int st;
    pid_t w = wait(&st);
    int werr = errno;
    have = have && counts_settled(&c1);
    note("posix_spawn with no execstub: its error", s, 0);
    check(s != 0 && p == -1 && w == -1 && werr == ECHILD && have && c0.v[0] == c1.v[0],
          "with execstub gone posix_spawn fails in the parent and leaves no child and no task");
}

/* ---- the watchdog ---- */

/* (Not joined at the mode's end, which waited up to a second for it: the
 * plan's step 8; the owner, 2026-12-25. Its second is slept whole: in
 * pieces of 10 ms every piece was a timer interrupt on every CPU, and the
 * boot's count of them, by which tools/phase7/bootlen.sh tells a boot's
 * length, nearly doubled on four.) */
static volatile int done;
static void *watchdog(void *arg)
{
    (void)arg;
    const char *last = NULL;
    unsigned same = 0;
    while (!done) {
        ms(1000);
        if (at == last) {
            if (++same == 60) {
                char line[120];
                (void)snprintf(line, sizeof line, "exec: (still at %s after 60 s)\n", at);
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

/* ---- the measurement (the design's item 12) ---- */

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static int execbench(void)
{
    enum { ROUNDS = 200 };
    static uint64_t t[2][ROUNDS];
    char *av[] = {"glibctest", "execchild", "exit", "0", NULL};
    int ok = 1;
    for (int w = 0; w < 20; w++) {
        ok = run_exit(0) == 0 && ok;
    }
    for (int i = 0; i < ROUNDS; i++) {
        pid_t p = -1;
        uint64_t t0 = now_ns();
        int s = posix_spawn(&p, PROG, NULL, NULL, av, environ);
        ok = s == 0 && wait_code(p) == 0 && ok;
        uint64_t t1 = now_ns();
        ok = wait_code(fork_exec(av)) == 0 && ok;
        uint64_t t2 = now_ns();
        t[0][i] = t1 - t0;
        t[1][i] = t2 - t1;
    }
    qsort(t[0], ROUNDS, sizeof t[0][0], cmp_u64);
    qsort(t[1], ROUNDS, sizeof t[1][0], cmp_u64);
    char line[200];
    (void)snprintf(line, sizeof line,
                   "execbench: posix_spawn + _exit + waitpid: median %llu us, min %llu, max %llu (%d rounds)\n",
                   (unsigned long long)(t[0][ROUNDS / 2] / 1000u), (unsigned long long)(t[0][0] / 1000u),
                   (unsigned long long)(t[0][ROUNDS - 1] / 1000u), ROUNDS);
    gt_say(line);
    (void)snprintf(line, sizeof line,
                   "execbench: fork + exec + _exit + waitpid: median %llu us, min %llu, max %llu (%d rounds)\n",
                   (unsigned long long)(t[1][ROUNDS / 2] / 1000u), (unsigned long long)(t[1][0] / 1000u),
                   (unsigned long long)(t[1][ROUNDS - 1] / 1000u), ROUNDS);
    gt_say(line);
    gt_say(ok ? "execbench: all ok\n" : "execbench: FAILED\n");
    return !ok;
}

/* ================= stubfs's limits for exec (the "execlimits" mode) =================
 *
 * stubfs passes a file_exec_paths on to the exec server from one thread,
 * one request at a time: at most 8 unanswered at once (EAGAIN past them),
 * each call to the exec server bounded by 10 s (ETIMEDOUT). The image has
 * execstub-slow (user/execstub built with EXECSTUB_TEST_DELAYS), which
 * serves a request late ("@sleep N", in ms) or never ("@never") when the
 * new program's first argument says so. */
static long since_ms(uint64_t t0)
{
    return (long)((now_ns() - t0) / 1000000u);
}
/* A child that calls execve with AV; if the call fails it ends with its
 * errno's code: 61 EAGAIN, 62 ETIMEDOUT, 63 another. */
static pid_t limit_child(char *const av[])
{
    pid_t c = fork();
    if (c == 0) {
        (void)execve(PROG, av, environ);
        _exit(errno == EAGAIN ? 61 : errno == ETIMEDOUT ? 62 : 63);
    }
    return c;
}

static int limits_mode(void)
{
    check(MACH_PORT_VALID(_hurd_msgport) && getpid() == 2, "a process port: a message port, the pid procstub's");
    pthread_t t;
    (void)pthread_create(&t, NULL, ticker, NULL);
    (void)signal(SIGUSR2, on_usr2);
    whole_fd = open("/hello.txt", O_RDONLY);
    char buf[8];
    int ok = whole_fd >= 0 && read(whole_fd, buf, 6) == 6;
    /* (What a first failed execve and a first child leave for good.) */
    (void)fails("/nonexistent", ENOENT, "the first");
    ok = run_exit(3) == 3 && ok;
    check(ok, "a child execs through execstub-slow; a failed execve leaves the caller whole");

    /* 1: late, within the limit. */
    at = "3 s late";
    {
        char *av[] = {"@sleep 3000", "execchild", "exit", "41", NULL};
        uint64_t t0 = now_ns();
        int code = wait_code(limit_child(av));
        long dt = since_ms(t0);
        note("an exec server 3 s late: the child's code, ms", code, dt);
        check(code == 41 && dt >= 3000 && dt < 9000, "an exec server 3 s late with its answer: the exec waits for it, and the new program runs");
    }

    /* 2: 8 waiting, the 9th refused. The first is held 8 s by the exec
     * server; 7 more wait behind it in stubfs. */
    at = "8 waiting";
    {
        char *slow[] = {"@sleep 8000", "execchild", "exit", "42", NULL};
        char *plain[] = {"glibctest", "execchild", "exit", "43", NULL};
        char *ninth[] = {"glibctest", "execchild", "exit", "44", NULL};
        pid_t c[8];
        uint64_t t0 = now_ns();
        c[0] = limit_child(slow);
        ms(300);
        for (int i = 1; i < 8; i++) {
            c[i] = limit_child(plain);
            ms(100);
        }
        ms(1500);
        uint64_t t9 = now_ns();
        int code9 = wait_code(limit_child(ninth));
        long dt9 = since_ms(t9), at9 = since_ms(t0);
        int good = 0;
        for (int i = 0; i < 8; i++) {
            good += wait_code(c[i]) == (i == 0 ? 42 : 43);
        }
        long all = since_ms(t0);
        note("the ninth exec's code (61: EAGAIN), ms it took", code9, dt9);
        note("ms from the first exec to the ninth's refusal, and to the last of the 8", at9, all);
        check(code9 == 61 && at9 < 8000, "with 8 execs unanswered (one held by the exec server, 7 waiting in stubfs) a ninth is refused at once: EAGAIN");
        check(good == 8 && all >= 8000, "the 8 are all served, each new program's status its own");
        check(run_exit(5) == 5, "and then a ninth runs");
    }

    /* 3: an answer later than the limit. */
    at = "13 s late";
    {
        static char *av[] = {"@sleep 13000", "execchild", "unexpected", NULL};
        struct counts c0, c1;
        int have = counts_settled(&c0);
        uint64_t t0 = now_ns();
        int whole = fails2(PROG, av, ETIMEDOUT, ETIMEDOUT, "an exec server 13 s late");
        long dt = since_ms(t0);
        note("an exec server 13 s late: ms until execve returned", dt, 0);
        check(whole && dt >= 9500 && dt < 12500, "an exec server later than 10 s with its answer: execve fails with ETIMEDOUT after 10 s, the caller whole");
        /* The exec server wakes 3 s after that, and builds into a builder
         * whose task the caller has cancelled. */
        while (since_ms(t0) < 15000) {
            ms(100);
        }
        have = have && counts_settled(&c1);
        if (!have || c0.v[0] != c1.v[0] || c0.v[4] != c1.v[4] || c0.v[5] != c1.v[5]) {
            note("mm's tasks before, after", (long)c0.v[0], (long)c1.v[0]);
            note("the kernel's threads before, after", (long)c0.v[4], (long)c1.v[4]);
            note("the kernel's spaces before, after", (long)c0.v[5], (long)c1.v[5]);
        }
        check(have && c0.v[0] == c1.v[0] && c1.v[2] == 0 && c0.v[4] == c1.v[4] && c0.v[5] == c1.v[5],
              "its late answer changes nothing: mm's tasks, the kernel's threads and spaces as before, mm's records sound");
        check(run_exit(6) == 6, "and the next exec runs");
    }

    /* 4: an exec server that never answers, 8 times: stubfs gives each
     * call 10 s, one after another, so the k-th caller has its ETIMEDOUT
     * after 10 k seconds, the last after 80; a ninth meanwhile is refused. */
    at = "never";
    {
        static char *never[] = {"@never", "execchild", "unexpected", NULL};
        char *ninth[] = {"glibctest", "execchild", "exit", "45", NULL};
        struct counts c0, c1;
        int have = counts_settled(&c0);
        pid_t c[8];
        uint64_t t0 = now_ns();
        for (int i = 0; i < 8; i++) {
            c[i] = limit_child(never);
            ms(300);
        }
        ms(1000);
        int code9 = wait_code(limit_child(ninth));
        long at9 = since_ms(t0);
        int good = 0, timely = 0;
        long last = 0;
        for (int i = 0; i < 8; i++) {
            int code = wait_code(c[i]);
            long dt = since_ms(t0);
            good += code == 62;
            timely += dt >= 10000L * (i + 1) - 500 && dt < 10000L * (i + 1) + 5000;
            if (code != 62 || !(dt >= 10000L * (i + 1) - 500 && dt < 10000L * (i + 1) + 5000)) {
                note("a caller of an exec server that never answers: its code (62: ETIMEDOUT), ms", code, dt);
            }
            last = dt;
        }
        note("the ninth's code (61: EAGAIN) and ms; ms until the eighth's ETIMEDOUT", code9 * 100000L + at9, last);
        check(code9 == 61 && at9 < 9000, "with 8 execs waiting for an exec server that never answers, a ninth is refused: EAGAIN");
        check(good == 8, "each of the 8 fails with ETIMEDOUT, its caller alive to say so");
        check(timely == 8, "the k-th after 10 k seconds (one call at a time, 10 s each): the last after 80 s");
        have = have && counts_settled(&c1);
        if (!have || c0.v[0] != c1.v[0]) {
            note("mm's tasks before, after", (long)c0.v[0], (long)c1.v[0]);
        }
        check(have && c0.v[0] == c1.v[0] && c1.v[2] == 0, "after them mm's tasks as before (each caller cancelled its new task), its records sound");
        int ran = 0;
        for (int i = 0; i < 8; i++) {
            ran += run_exit(10 + i) == 10 + i;
        }
        check(ran == 8, "and 8 more execs run, one after another: nothing of stubfs's 8 is left taken");
    }
    gt_say(failed ? "execlimits: FAILED\n" : "execlimits: all ok\n");
    return failed;
}

int exec_mode(int argc, char **argv)
{
    if (strcmp(argv[1], "execchild") == 0) {
        return child_main(argc, argv);
    }
    if (strcmp(argv[1], "execlimits") == 0) {
        return limits_mode();
    }
    if (strcmp(argv[1], "execbench") == 0) {
        return execbench();
    }
    check(MACH_PORT_VALID(_hurd_msgport) && getpid() == 2, "a process port: a message port, the pid procstub's");
    sh = shared_map(1);
    if (sh == NULL) {
        check(0, "a shared page (a file of stubfs's, MAP_SHARED)");
        gt_say("exec: FAILED\n");
        return 1;
    }
    pthread_t wd;
    (void)pthread_create(&wd, NULL, watchdog, NULL);
    test_basic();
    if (failed) {
        /* (No exec at all: nothing after it would say more.) */
        done = 1;
        gt_say("exec: FAILED\n");
        return 1;
    }
    test_fds();
    test_signals();
    test_threads();
    test_many();
    test_failures();
    test_killed();
    test_builder();
    test_spawn();
    test_relatives();
    test_execstub_killed();
    uint64_t t_done = now_ns();
    done = 1; /* (the watchdog is left asleep: exit ends it) */
    long waited = since_ms(t_done);
    char line[120];
    (void)snprintf(line, sizeof line, "exec: (the mode's end %ld ms after the last test: the watchdog not joined)\n", waited);
    gt_say(line);
    check(waited < 500, "the mode's end does not wait for its watchdog's sleep");
    gt_say(failed ? "exec: FAILED\n" : "exec: all ok\n");
    return failed;
}
