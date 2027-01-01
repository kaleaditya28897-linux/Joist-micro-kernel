/* SPDX-License-Identifier: GPL-3.0-only */
/* exitprog.c - Phase 7's exit program (docs/phase7-plan.md, the exit
 * criterion and step 9's design): a C program using files, fork, exec,
 * signals and threads. Plain POSIX and pthreads: it includes nothing of
 * Joist's or the Hurd's and is built from this one source two ways,
 * statically for Joist with Joist's glibc (tools/phase7/exitprog.sh) and
 * natively on Linux (tools/phase7/exitprog-linux.sh).
 *
 * It prints one line a check, "TOPIC: WHAT: ok" or "TOPIC: WHAT: FAILED
 * (the value it got, the one it wanted)", and exits 0 only if every check
 * passed. "Correctly" means what Linux says: the transcript must be the
 * same on both systems, line for line (exitprog.linux.txt beside this file
 * is Linux's). So nothing printed may differ by system: no process ID, no
 * address, no time; a line that would have to differ is a fault here.
 * Every line is one write, and begins with one of the topics' names or
 * with "exitprog: ", by which a boot's serial log gives the transcript
 * back.
 *
 * usage: exitprog [-d DIR] [-t] [-c N]  the checks, in a new directory DIR
 *                                    (default exitprog.d) under the current
 *                                    one, removed again at the end;
 *                                    -t: the time it took, as a last line
 *                                    (which differs by system: never in a
 *                                    transcript that is compared);
 *                                    -c N: it is one of N copies, so its
 *                                    "children at once" are 16 divided by
 *                                    N, and the N copies have 16 among
 *                                    them at most
 *        exitprog -j N               N copies at once by posix_spawn (each
 *                                    with -c N), each in its own directory
 *                                    with its output in its own file;
 *                                    their transcripts one after the other
 *        exitprog --child WHAT ...   what it runs itself as (exec, spawn)
 *
 * No pipes, sockets or terminals (Phase 8): where two processes must meet,
 * they meet at a file or a signal. */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* ---- lines and checks ---- */

/* One line, one write (so that lines of several processes on one
 * descriptor never mix). */
static void say(const char *fmt, ...)
{
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    if (n < 0) {
        n = 0;
    }
    if ((size_t)n > sizeof b - 2) {
        n = (int)sizeof b - 2;
    }
    b[n++] = '\n';
    for (int off = 0; off < n;) {
        ssize_t w = write(STDOUT_FILENO, b + off, (size_t)(n - off));
        if (w < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        off += (int)w;
    }
}

static const char *topic = "exitprog";
static int checks, failed;
static int bad;        /* the check being made has failed */
static char why[400];  /* its first reason */

/* errno's name: strerror's text is the C library's, not POSIX's. */
static const char *ename(int e)
{
    static char num[2][24];
    static int turn;
    switch (e) {
    case 0: return "0";
    case EACCES: return "EACCES";
    case EAGAIN: return "EAGAIN";
    case EBADF: return "EBADF";
    case ECHILD: return "ECHILD";
    case EEXIST: return "EEXIST";
    case EFAULT: return "EFAULT";
    case EINTR: return "EINTR";
    case EINVAL: return "EINVAL";
    case EIO: return "EIO";
    case EISDIR: return "EISDIR";
    case EMFILE: return "EMFILE";
    case ENOENT: return "ENOENT";
    case ENOEXEC: return "ENOEXEC";
    case ENOMEM: return "ENOMEM";
    case ENOSYS: return "ENOSYS";
    case ENOTDIR: return "ENOTDIR";
    case ENOTEMPTY: return "ENOTEMPTY";
    case ENOTSUP: return "ENOTSUP";
    case EPERM: return "EPERM";
    case ESRCH: return "ESRCH";
    case ESPIPE: return "ESPIPE";
    default:
        turn = !turn;
        snprintf(num[turn], sizeof num[turn], "errno %d", e);
        return num[turn];
    }
}

static void fail_why(const char *fmt, ...)
{
    if (!bad) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(why, sizeof why, fmt, ap);
        va_end(ap);
    }
    bad = 1;
}

/* `got` must be `want`. */
static void eq(const char *what, long long got, long long want)
{
    if (got != want) {
        fail_why("%s: got %lld, wanted %lld", what, got, want);
    }
}

/* A condition. */
static void yes(const char *what, int cond)
{
    if (!cond) {
        fail_why("%s: not so", what);
    }
}

/* A call that must have succeeded: `r` not -1. */
static void okc(const char *what, long long r)
{
    if (r == -1) {
        fail_why("%s: failed, %s", what, ename(errno));
    }
}

/* A call that must have failed with `err`: `r` -1 and errno. */
static void errc(const char *what, long long r, int err)
{
    int e = errno;
    if (r != -1) {
        fail_why("%s: got %lld, wanted -1 with %s", what, r, ename(err));
    } else if (e != err) {
        fail_why("%s: failed with %s, wanted %s", what, ename(e), ename(err));
    }
}

/* `n` bytes that must be `want`'s. */
static void mem(const char *what, const void *got, const void *want, size_t n)
{
    if (memcmp(got, want, n) != 0) {
        size_t i = 0;
        while (((const unsigned char *)got)[i] == ((const unsigned char *)want)[i]) {
            i++;
        }
        fail_why("%s: byte %lu is %u, wanted %u", what, (unsigned long)i, ((const unsigned char *)got)[i],
                 ((const unsigned char *)want)[i]);
    }
}

/* The check's line. */
static void done(const char *what)
{
    checks++;
    if (bad) {
        failed++;
        say("%s: %s: FAILED (%s)", topic, what, why);
    } else {
        say("%s: %s: ok", topic, what);
    }
    bad = 0;
    why[0] = '\0';
}

/* ---- helpers ---- */

static long pagesz;
/* (No PATH_MAX: POSIX lets a system leave it undefined, and the Hurd
 * does. 4096 is this program's own bound for the two names it builds.) */
enum { NAME_MAX_HERE = 4096 };
static char self[NAME_MAX_HERE]; /* this program's file, from the root */
static int copies_of = 1;        /* -c N: this run is one of N copies */

static void msleep(long ms)
{
    struct timespec t = {ms / 1000, (ms % 1000) * 1000000L};
    while (nanosleep(&t, &t) == -1 && errno == EINTR) {
    }
}

static long long now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* A file made with these bytes; 0, or -1. */
static int put_file(const char *name, const void *p, size_t n, mode_t mode)
{
    int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd == -1) {
        return -1;
    }
    ssize_t w = write(fd, p, n);
    int e = errno;
    if (close(fd) == -1) {
        return -1;
    }
    if (w != (ssize_t)n) {
        errno = w == -1 ? e : EIO;
        return -1;
    }
    return 0;
}

/* A file's bytes, at most `max`; how many, or -1. */
static ssize_t get_file(const char *name, void *p, size_t max)
{
    int fd = open(name, O_RDONLY);
    if (fd == -1) {
        return -1;
    }
    size_t n = 0;
    while (n < max) {
        ssize_t r = read(fd, (char *)p + n, max - n);
        if (r == -1) {
            int e = errno;
            close(fd);
            errno = e;
            return -1;
        }
        if (r == 0) {
            break;
        }
        n += (size_t)r;
    }
    close(fd);
    return (ssize_t)n;
}

/* A file's whole text must be `want`. */
static void file_is(const char *what, const char *name, const char *want)
{
    char b[512];
    ssize_t n = get_file(name, b, sizeof b - 1);
    if (n == -1) {
        fail_why("%s: %s can't be read, %s", what, name, ename(errno));
        return;
    }
    b[n] = '\0';
    if ((size_t)n != strlen(want) || memcmp(b, want, (size_t)n) != 0) {
        for (char *c = b; *c; c++) {
            if (*c == '\n') {
                *c = '|';
            }
        }
        fail_why("%s: %s holds %ld bytes \"%.60s\", wanted %lu", what, name, (long)n, b, (unsigned long)strlen(want));
    }
}

/* Wait for the file `name` to be there (two processes meeting at a file);
 * 0, or -1 after 20 seconds. */
static int wait_file(const char *name)
{
    struct stat st;
    for (int i = 0; i < 20000; i++) {
        if (stat(name, &st) == 0) {
            return 0;
        }
        msleep(1);
    }
    return -1;
}

/* waitpid past EINTR. */
static pid_t wait_for(pid_t pid, int *status)
{
    pid_t r;
    do {
        r = waitpid(pid, status, 0);
    } while (r == -1 && errno == EINTR);
    return r;
}

/* A child that must have exited with `code`. */
static void exited_with(const char *what, pid_t pid, int code)
{
    int st = 0;
    if (pid == -1) {
        fail_why("%s: fork failed, %s", what, ename(errno));
        return;
    }
    pid_t r = wait_for(pid, &st);
    if (r != pid) {
        fail_why("%s: waitpid did not give the child, %s", what, r == -1 ? ename(errno) : "another");
    } else if (!WIFEXITED(st)) {
        fail_why("%s: the child did not exit (%s %d)", what, WIFSIGNALED(st) ? "signal" : "status",
                 WIFSIGNALED(st) ? WTERMSIG(st) : st);
    } else if (WEXITSTATUS(st) != code) {
        fail_why("%s: the child's exit status: got %d, wanted %d", what, WEXITSTATUS(st), code);
    }
}

/* Signals' handlers leave what they saw here. */
static volatile sig_atomic_t sig_count, sig_no, sig_code, sig_pid_ok, sig_status, sig_addr_ok;
static volatile pid_t sig_want_pid;
static void *volatile sig_want_addr;
static sigjmp_buf sig_jmp;
static volatile sig_atomic_t sig_jmp_armed;

static void on_info(int sig, siginfo_t *si, void *ctx)
{
    (void)ctx;
    sig_no = sig;
    sig_code = si->si_code;
    sig_pid_ok = si->si_pid == sig_want_pid;
    sig_status = si->si_status;
    sig_count = sig_count + 1;
}

static void on_fault(int sig, siginfo_t *si, void *ctx)
{
    (void)ctx;
    sig_no = sig;
    sig_code = si->si_code;
    sig_addr_ok = si->si_addr == sig_want_addr;
    sig_count = sig_count + 1;
    if (sig_jmp_armed) {
        sig_jmp_armed = 0;
        siglongjmp(sig_jmp, 1);
    }
    _exit(99); /* a fault nobody asked for */
}

static void on_plain(int sig)
{
    sig_no = sig;
    sig_count = sig_count + 1;
}

static int handle(int sig, void (*info)(int, siginfo_t *, void *), void (*plain)(int), struct sigaction *old)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sigemptyset(&sa.sa_mask);
    if (info != NULL) {
        sa.sa_sigaction = info;
        sa.sa_flags = SA_SIGINFO;
    } else {
        sa.sa_handler = plain;
    }
    return sigaction(sig, &sa, old);
}

/* ---- files ---- */

static int cmp_names(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void files_basic(void)
{
    char b[64];
    struct stat st, st2;
    umask(022);

    int fd = open("f1", O_RDWR | O_CREAT | O_EXCL, 0644);
    okc("open (O_CREAT | O_EXCL)", fd);
    eq("write", write(fd, "hello, world\n", 13), 13);
    eq("the offset after it", lseek(fd, 0, SEEK_CUR), 13);
    eq("lseek (SEEK_SET)", lseek(fd, 7, SEEK_SET), 7);
    memset(b, 0, sizeof b);
    eq("read", read(fd, b, 5), 5);
    mem("the bytes read", b, "world", 5);
    eq("lseek (SEEK_END)", lseek(fd, -6, SEEK_END), 7);
    eq("read to the end", read(fd, b, sizeof b), 6);
    mem("the bytes read to the end", b, "world\n", 6);
    eq("read at the end", read(fd, b, sizeof b), 0);
    errc("open (O_EXCL) of a file that is there", open("f1", O_RDWR | O_CREAT | O_EXCL, 0644), EEXIST);
    errc("open of a file that is not", open("nothing", O_RDONLY), ENOENT);
    errc("lseek before the start", lseek(fd, -1, SEEK_SET), EINVAL);
    done("create, write, lseek, read");

    eq("pwrite", pwrite(fd, "HELLO", 5, 0), 5);
    eq("the offset after pwrite", lseek(fd, 0, SEEK_CUR), 13);
    memset(b, 0, sizeof b);
    eq("pread", pread(fd, b, sizeof b, 0), 13);
    mem("the bytes pread", b, "HELLO, world\n", 13);
    eq("the offset after pread", lseek(fd, 0, SEEK_CUR), 13);
    eq("pread past the end", pread(fd, b, sizeof b, 100), 0);
    eq("pwrite past the end", pwrite(fd, "end", 3, 20), 3);
    memset(b, 'x', sizeof b);
    eq("pread of all", pread(fd, b, sizeof b, 0), 23);
    mem("the hole reads as zeros", b + 13, "\0\0\0\0\0\0\0end", 10);
    done("pread and pwrite leave the offset; a hole reads as zeros");

    okc("ftruncate (shorter)", ftruncate(fd, 5));
    okc("fstat", fstat(fd, &st));
    eq("the size after it", st.st_size, 5);
    eq("the offset after it", lseek(fd, 0, SEEK_CUR), 13);
    okc("ftruncate (longer)", ftruncate(fd, pagesz + 100));
    okc("fstat", fstat(fd, &st));
    eq("the size after it", st.st_size, pagesz + 100);
    memset(b, 'x', sizeof b);
    eq("pread over the old end", pread(fd, b, 10, 0), 10);
    mem("the new bytes are zeros", b, "HELLO\0\0\0\0\0", 10);
    eq("pread of the last bytes", pread(fd, b, sizeof b, pagesz + 90), 10);
    mem("zeros", b, "\0\0\0\0\0\0\0\0\0\0", 10);
    okc("ftruncate (to 13)", ftruncate(fd, 13));
    eq("pwrite", pwrite(fd, ", world\n", 8, 5), 8);
    done("ftruncate, shorter and longer");

    okc("fstat", fstat(fd, &st));
    okc("stat", stat("f1", &st2));
    eq("fstat's size", st.st_size, 13);
    eq("stat's size", st2.st_size, 13);
    yes("a regular file", S_ISREG(st.st_mode) && S_ISREG(st2.st_mode));
    eq("its permissions (0644 asked, umask 022)", st.st_mode & 07777, 0644);
    eq("its links", st.st_nlink, 1);
    yes("fstat and stat name one file (st_dev, st_ino)", st.st_dev == st2.st_dev && st.st_ino == st2.st_ino);
    okc("stat (\".\")", stat(".", &st2));
    yes("a directory", S_ISDIR(st2.st_mode));
    errc("stat of a file that is not", stat("nothing", &st2), ENOENT);
    errc("stat through a file as a directory", stat("f1/x", &st2), ENOTDIR);
    okc("chmod", chmod("f1", 0600));
    okc("stat", stat("f1", &st2));
    eq("the permissions chmod set", st2.st_mode & 07777, 0600);
    done("fstat and stat");

    int fa = open("f1", O_WRONLY | O_APPEND);
    okc("open (O_APPEND)", fa);
    eq("lseek to the start", lseek(fa, 0, SEEK_SET), 0);
    eq("write", write(fa, "more\n", 5), 5);
    eq("the offset after it: the end", lseek(fa, 0, SEEK_CUR), 18);
    eq("a write through the other descriptor, at 0", pwrite(fd, "h", 1, 0), 1);
    eq("write again", write(fa, "last\n", 5), 5);
    file_is("the file", "f1", "hELLO, world\nmore\nlast\n");
    okc("close", close(fa));
    done("O_APPEND writes at the end wherever the offset is");

    okc("rename", rename("f1", "f2"));
    errc("stat of the old name", stat("f1", &st2), ENOENT);
    okc("stat of the new name", stat("f2", &st2));
    yes("the same file", st2.st_ino == st.st_ino);
    okc("a second file", put_file("f3", "three\n", 6, 0644));
    okc("rename over it", rename("f2", "f3"));
    file_is("the name now", "f3", "hELLO, world\nmore\nlast\n");
    errc("stat of the name renamed", stat("f2", &st2), ENOENT);
    errc("rename of a file that is not", rename("nothing", "f9"), ENOENT);
    okc("unlink", unlink("f3"));
    errc("stat after unlink", stat("f3", &st2), ENOENT);
    errc("unlink again", unlink("f3"), ENOENT);
    memset(b, 0, sizeof b);
    eq("pread through the descriptor still open", pread(fd, b, 5, 0), 5);
    mem("its bytes", b, "hELLO", 5);
    okc("fstat of it", fstat(fd, &st));
    eq("its links now", st.st_nlink, 0);
    okc("close", close(fd));
    errc("close again", close(fd), EBADF);
    errc("read on a closed descriptor", read(fd, b, 1), EBADF);
    done("rename, unlink; an unlinked file read through its descriptor");

    okc("mkdir", mkdir("d", 0755));
    errc("mkdir again", mkdir("d", 0755), EEXIST);
    okc("stat", stat("d", &st));
    yes("a directory", S_ISDIR(st.st_mode));
    eq("its permissions", st.st_mode & 07777, 0755);
    okc("a file in it", put_file("d/a", "a\n", 2, 0644));
    errc("rmdir of a directory with a file", rmdir("d"), ENOTEMPTY);
    errc("rmdir of a file", rmdir("d/a"), ENOTDIR);
    errc("mkdir under a file", mkdir("d/a/x", 0755), ENOTDIR);
    errc("mkdir under nothing", mkdir("nothing/x", 0755), ENOENT);
    errc("open of a directory to write", open("d", O_WRONLY), EISDIR);
    okc("unlink of the file", unlink("d/a"));
    okc("rmdir", rmdir("d"));
    errc("stat after rmdir", stat("d", &st), ENOENT);
    errc("rmdir again", rmdir("d"), ENOENT);
    done("mkdir, rmdir");
}

static void files_dir(void)
{
    char names[16][32];
    const char *sorted[16];
    char line[256];
    okc("mkdir", mkdir("dd", 0755));
    okc("mkdir", mkdir("dd/sub", 0755));
    okc("a file", put_file("dd/c", "c", 1, 0644));
    okc("a file", put_file("dd/a", "a", 1, 0644));
    okc("a file", put_file("dd/b", "b", 1, 0644));
    DIR *d = opendir("dd");
    yes("opendir", d != NULL);
    int n = 0, n2 = 0;
    if (d != NULL) {
        struct dirent *e;
        errno = 0;
        while ((e = readdir(d)) != NULL) {
            if (n < 16) {
                snprintf(names[n], sizeof names[n], "%.31s", e->d_name);
                sorted[n] = names[n];
                n++;
            }
        }
        eq("readdir's errno at the end", errno, 0);
        rewinddir(d);
        while (readdir(d) != NULL) {
            n2++;
        }
        eq("the entries after rewinddir", n2, n);
        okc("closedir", closedir(d));
    }
    qsort(sorted, (size_t)n, sizeof sorted[0], cmp_names);
    line[0] = '\0';
    for (int i = 0; i < n; i++) {
        size_t l = strlen(line);
        snprintf(line + l, sizeof line - l, "%s%s", i ? " " : "", sorted[i]);
    }
    if (strcmp(line, ". .. a b c sub") != 0) {
        fail_why("the names, sorted: got \"%s\", wanted \". .. a b c sub\"", line);
    }
    yes("opendir of a file that is not", opendir("nothing") == NULL && errno == ENOENT);
    yes("opendir of a file", opendir("dd/a") == NULL && errno == ENOTDIR);
    okc("unlink", unlink("dd/a"));
    okc("unlink", unlink("dd/b"));
    okc("unlink", unlink("dd/c"));
    okc("rmdir", rmdir("dd/sub"));
    okc("rmdir", rmdir("dd"));
    done("opendir, readdir (the names sorted: . .. a b c sub), rewinddir");
}

static void files_fds(void)
{
    char b[64];
    okc("a file", put_file("g1", "0123456789abcdef", 16, 0644));
    int fd = open("g1", O_RDWR);
    okc("open", fd);
    int d1 = dup(fd);
    okc("dup", d1);
    yes("dup gives another descriptor", d1 != fd);
    eq("read through the first", read(fd, b, 4), 4);
    eq("the second's offset", lseek(d1, 0, SEEK_CUR), 4);
    eq("read through the second", read(d1, b, 4), 4);
    mem("its bytes", b, "4567", 4);
    eq("the first's offset", lseek(fd, 0, SEEK_CUR), 8);
    eq("dup2 to 20", dup2(fd, 20), 20);
    eq("lseek through it", lseek(20, 2, SEEK_SET), 2);
    eq("the first's offset", lseek(fd, 0, SEEK_CUR), 2);
    int other = open("g1", O_RDONLY);
    okc("the file opened again", other);
    eq("its own offset", lseek(other, 0, SEEK_CUR), 0);
    eq("dup2 over an open descriptor", dup2(other, 20), 20);
    eq("20's offset is the other's now", lseek(20, 0, SEEK_CUR), 0);
    eq("dup2 to itself", dup2(fd, fd), fd);
    errc("dup of a closed descriptor", dup(21), EBADF);
    errc("dup2 of a closed descriptor", dup2(21, 22), EBADF);
    okc("close", close(d1));
    eq("the first still reads after its dup is closed", read(fd, b, 2), 2);
    mem("its bytes", b, "23", 2);
    okc("close", close(20));
    okc("close", close(other));
    done("dup and dup2 share one offset; a second open has its own");

    int fl = fcntl(fd, F_GETFL);
    okc("F_GETFL", fl);
    eq("the access mode", fl & O_ACCMODE, O_RDWR);
    eq("O_APPEND not set", fl & O_APPEND, 0);
    okc("F_SETFL (O_APPEND)", fcntl(fd, F_SETFL, fl | O_APPEND));
    eq("F_GETFL after it", fcntl(fd, F_GETFL) & (O_APPEND | O_ACCMODE), O_APPEND | O_RDWR);
    eq("lseek to the start", lseek(fd, 0, SEEK_SET), 0);
    eq("a write appends now", write(fd, "gh", 2), 2);
    eq("the offset", lseek(fd, 0, SEEK_CUR), 18);
    okc("F_SETFL back", fcntl(fd, F_SETFL, fl));
    eq("F_GETFL after it", fcntl(fd, F_GETFL) & O_APPEND, 0);
    eq("F_GETFD", fcntl(fd, F_GETFD), 0);
    okc("F_SETFD (FD_CLOEXEC)", fcntl(fd, F_SETFD, FD_CLOEXEC));
    eq("F_GETFD after it", fcntl(fd, F_GETFD), FD_CLOEXEC);
    int d2 = fcntl(fd, F_DUPFD, 30);
    yes("F_DUPFD from 30", d2 >= 30);
    eq("the copy's FD_CLOEXEC is clear", fcntl(d2, F_GETFD), 0);
    int d3 = fcntl(fd, F_DUPFD_CLOEXEC, 30);
    yes("F_DUPFD_CLOEXEC gives the next", d3 > d2);
    eq("its FD_CLOEXEC is set", fcntl(d3, F_GETFD), FD_CLOEXEC);
    int oc = open("g1", O_RDONLY | O_CLOEXEC);
    okc("open (O_CLOEXEC)", oc);
    eq("its FD_CLOEXEC is set", fcntl(oc, F_GETFD), FD_CLOEXEC);
    eq("its access mode", fcntl(oc, F_GETFL) & O_ACCMODE, O_RDONLY);
    errc("write on a descriptor open to read", write(oc, "x", 1), EBADF);
    errc("F_GETFD on a closed descriptor", fcntl(21, F_GETFD), EBADF);
    okc("close", close(oc));
    okc("close", close(d3));
    okc("close", close(d2));
    okc("close", close(fd));
    okc("unlink", unlink("g1"));
    done("fcntl: F_GETFL, F_SETFL, F_GETFD, F_SETFD, F_DUPFD");
}

static void files_stdio(void)
{
    char b[128];
    FILE *f = fopen("s1", "w");
    yes("fopen (\"w\")", f != NULL);
    if (f != NULL) {
        eq("fprintf", fprintf(f, "line %d of %s\n", 1, "three"), 16);
        eq("fprintf", fprintf(f, "%5.2f|%-6s|%04x|%lld\n", 3.14159, "ab", 255, 1234567890123LL), 32);
        eq("fputs", fputs("the last line, with no newline", f) >= 0, 1);
        eq("fclose", fclose(f), 0);
    }
    f = fopen("s1", "r");
    yes("fopen (\"r\")", f != NULL);
    if (f != NULL) {
        yes("fgets", fgets(b, sizeof b, f) == b);
        eq("the first line", strcmp(b, "line 1 of three\n"), 0);
        yes("fgets", fgets(b, sizeof b, f) == b);
        eq("the second line", strcmp(b, " 3.14|ab    |00ff|1234567890123\n"), 0);
        eq("ftell", ftell(f), 48);
        yes("fgets", fgets(b, sizeof b, f) == b);
        eq("the last line", strcmp(b, "the last line, with no newline"), 0);
        yes("fgets at the end", fgets(b, sizeof b, f) == NULL && feof(f) && !ferror(f));
        eq("fseek", fseek(f, 5, SEEK_SET), 0);
        int one = 0;
        char word[16] = "";
        eq("fscanf", fscanf(f, "%d of %15s", &one, word), 2);
        yes("what it read", one == 1 && strcmp(word, "three") == 0);
        eq("fclose", fclose(f), 0);
    }
    f = fopen("s1", "a+");
    yes("fopen (\"a+\")", f != NULL);
    if (f != NULL) {
        eq("fprintf", fprintf(f, "\nappended\n"), 10);
        eq("fflush", fflush(f), 0);
        struct stat st;
        okc("stat", stat("s1", &st));
        eq("the file's size after fflush", st.st_size, 88);
        rewind(f);
        yes("fgets after rewind", fgets(b, sizeof b, f) == b);
        eq("the first line", strcmp(b, "line 1 of three\n"), 0);
        eq("fclose", fclose(f), 0);
    }
    yes("fopen of a file that is not", fopen("nothing", "r") == NULL && errno == ENOENT);
    okc("remove", remove("s1"));
    done("stdio: fopen, fprintf, fgets, fscanf, fseek, append");
}

static void files_map(void)
{
    char b[64];
    size_t two = (size_t)pagesz * 2;
    char *page = malloc(two);
    yes("malloc", page != NULL);
    if (page == NULL) {
        done("mmap");
        return;
    }
    for (size_t i = 0; i < two; i++) {
        page[i] = (char)('a' + i % 26);
    }
    okc("a file of two pages", put_file("m1", page, two, 0644));
    int fd = open("m1", O_RDWR);
    okc("open", fd);
    char *s = mmap(NULL, two, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    yes("mmap (MAP_SHARED)", s != MAP_FAILED);
    if (s != MAP_FAILED) {
        mem("the mapping has the file's bytes", s, page, two);
        memcpy(s + 10, "SHARED", 6);
        memcpy(s + pagesz + 10, "SECOND", 6);
        okc("msync (MS_SYNC)", msync(s, two, MS_SYNC));
        eq("pread", pread(fd, b, 6, 10), 6);
        mem("a write to the mapping is in the file", b, "SHARED", 6);
        eq("pread", pread(fd, b, 6, pagesz + 10), 6);
        mem("and on its second page", b, "SECOND", 6);
        eq("pwrite", pwrite(fd, "written", 7, 100), 7);
        mem("a write to the file is in the mapping", s + 100, "written", 7);
    }
    char *p = mmap(NULL, two, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
    yes("mmap (MAP_PRIVATE)", p != MAP_FAILED);
    if (p != MAP_FAILED && s != MAP_FAILED) {
        mem("the private mapping has the file's bytes", p + 10, "SHARED", 6);
        memcpy(p + 10, "private", 7);
        mem("the shared mapping does not see a private write", s + 10, "SHAREDq", 7);
        eq("pread", pread(fd, b, 7, 10), 7);
        mem("nor does the file", b, "SHAREDq", 7);
        okc("msync of the private mapping", msync(p, two, MS_SYNC));
        eq("pread", pread(fd, b, 7, 10), 7);
        mem("nor after msync", b, "SHAREDq", 7);
        mem("the private mapping keeps its bytes", p + 10, "private", 7);
    }
    char *r = mmap(NULL, (size_t)pagesz, PROT_READ, MAP_SHARED, fd, pagesz);
    yes("mmap of the second page, to read", r != MAP_FAILED);
    if (r != MAP_FAILED) {
        mem("it has the second page's bytes", r + 10, "SECOND", 6);
        okc("munmap", munmap(r, (size_t)pagesz));
    }
    okc("close", close(fd));
    if (s != MAP_FAILED) {
        memcpy(s + 200, "after close", 11);
        okc("msync after the descriptor is closed", msync(s, two, MS_SYNC));
        okc("munmap", munmap(s, two));
        fd = open("m1", O_RDONLY);
        eq("pread", pread(fd, b, 11, 200), 11);
        mem("a write to the mapping after close is in the file", b, "after close", 11);
        okc("close", close(fd));
    }
    if (p != MAP_FAILED) {
        okc("munmap", munmap(p, two));
    }
    errc("mmap of a closed descriptor", (long long)(mmap(NULL, two, PROT_READ, MAP_SHARED, 21, 0) == MAP_FAILED ? -1 : 0), EBADF);
    okc("unlink", unlink("m1"));
    free(page);
    done("mmap: MAP_SHARED and the file see each other, MAP_PRIVATE keeps its writes; msync");

    /* A file of 100 bytes mapped for two pages: its first page reads the
     * bytes and then zeros; the second is past the file's end. */
    struct sigaction old;
    okc("a file of 100 bytes", put_file("m2", "0123456789", 10, 0644));
    fd = open("m2", O_RDWR);
    okc("open", fd);
    okc("ftruncate", ftruncate(fd, 100));
    s = mmap(NULL, two, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    yes("mmap of two pages", s != MAP_FAILED);
    okc("sigaction", handle(SIGBUS, on_fault, NULL, &old));
    if (s != MAP_FAILED) {
        mem("the file's bytes", s, "0123456789", 10);
        eq("past the end, on its last page: zero", s[pagesz - 1], 0);
        sig_count = 0;
        sig_no = 0;
        sig_code = 0;
        sig_addr_ok = 0;
        sig_want_addr = s + pagesz + 5;
        volatile int reached = 0;
        if (sigsetjmp(sig_jmp, 1) == 0) {
            sig_jmp_armed = 1;
            reached = ((volatile char *)s)[pagesz + 5];
            reached = 1000;
        }
        sig_jmp_armed = 0;
        eq("the read past the end did not return", reached, 0);
        eq("one signal", sig_count, 1);
        eq("SIGBUS", sig_no, SIGBUS);
        eq("si_code BUS_ADRERR", sig_code, BUS_ADRERR);
        yes("si_addr is the address read", sig_addr_ok);
        okc("munmap", munmap(s, two));
    }
    okc("sigaction back", sigaction(SIGBUS, &old, NULL));
    okc("close", close(fd));
    okc("unlink", unlink("m2"));
    done("mmap past the file's end: zeros on its last page, SIGBUS (BUS_ADRERR, si_addr) beyond");
}

/* ---- fork ---- */

static atomic_ulong spin_count;
static atomic_int spin_stop;

static void *spinner(void *arg)
{
    (void)arg;
    while (!atomic_load(&spin_stop)) {
        atomic_fetch_add(&spin_count, 1);
        msleep(1);
    }
    return NULL;
}

static void fork_tests(void)
{
    okc("a file", put_file("k1", "parent\n", 7, 0644));
    static volatile int in_memory = 1;
    pid_t pid = fork();
    if (pid == 0) {
        int fd = open("k1", O_WRONLY | O_APPEND);
        if (fd == -1 || write(fd, "child\n", 6) != 6 || close(fd) == -1) {
            _exit(1);
        }
        in_memory = 2; /* the child's own copy */
        exit(7);
    }
    yes("fork gives the parent a process ID", pid > 0);
    exited_with("waitpid", pid, 7);
    file_is("the file after the child", "k1", "parent\nchild\n");
    eq("the parent's memory is its own", in_memory, 1);
    errc("waitpid again", waitpid(pid, NULL, 0), ECHILD);
    okc("unlink", unlink("k1"));
    done("a child changes a file and exits 7; waitpid has its status");

    int fd = open("k2", O_RDWR | O_CREAT | O_TRUNC, 0644);
    okc("open", fd);
    eq("write", write(fd, "AAAA", 4), 4);
    pid = fork();
    if (pid == 0) {
        if (lseek(fd, 0, SEEK_CUR) != 4) {
            _exit(2);
        }
        if (write(fd, "BBBB", 4) != 4) {
            _exit(3);
        }
        if (close(fd) == -1) {
            _exit(4);
        }
        _exit(0);
    }
    exited_with("the child", pid, 0);
    eq("the parent's offset after the child's write", lseek(fd, 0, SEEK_CUR), 8);
    eq("write", write(fd, "CCCC", 4), 4);
    file_is("the file", "k2", "AAAABBBBCCCC");
    okc("close", close(fd));
    okc("unlink", unlink("k2"));
    done("the child shares the parent's offset");

    /* 16 at once; as one of N copies (-c N), 16 divided by N, so that the
     * copies together ask for no more processes than one run alone (the
     * owner, 2026-12-31). The line says how many. */
    enum { KIDS_MOST = 16 };
    const int KIDS = KIDS_MOST / copies_of > 0 ? KIDS_MOST / copies_of : 1;
    pid_t kid[KIDS_MOST];
    int forked = 0;
    for (int i = 0; i < KIDS; i++) {
        kid[i] = fork();
        if (kid[i] == 0) {
            char name[16], text[16];
            if (wait_file("go") == -1) {
                _exit(100);
            }
            snprintf(name, sizeof name, "c%02d", i);
            snprintf(text, sizeof text, "child %d\n", i);
            if (put_file(name, text, strlen(text), 0644) == -1) {
                _exit(101);
            }
            _exit(20 + i);
        }
        if (kid[i] > 0) {
            forked++;
        } else {
            fail_why("fork %d: failed, %s", i, ename(errno));
        }
    }
    eq("children forked", forked, KIDS);
    eq("none has ended before it is told", waitpid(-1, NULL, WNOHANG), 0);
    okc("the file they wait for", put_file("go", "", 0, 0644));
    int seen[KIDS_MOST] = {0}, reaped = 0;
    for (int i = 0; i < forked; i++) {
        int st = 0;
        pid_t r = wait_for(-1, &st);
        if (r == -1) {
            fail_why("waitpid (-1): failed after %d children, %s", reaped, ename(errno));
            break;
        }
        int which = -1;
        for (int k = 0; k < KIDS; k++) {
            if (kid[k] == r) {
                which = k;
            }
        }
        if (which == -1) {
            fail_why("waitpid (-1) gave a process that is no child of these");
        } else if (seen[which]++) {
            fail_why("waitpid (-1) gave child %d twice", which);
        } else if (!WIFEXITED(st) || WEXITSTATUS(st) != 20 + which) {
            fail_why("child %d's status: got 0x%x, wanted exit %d", which, (unsigned)st, 20 + which);
        } else {
            reaped++;
        }
    }
    eq("children waited for, each with its own status", reaped, KIDS);
    errc("waitpid (-1) with none left", waitpid(-1, NULL, 0), ECHILD);
    for (int i = 0; i < KIDS; i++) {
        char name[16], text[16];
        snprintf(name, sizeof name, "c%02d", i);
        snprintf(text, sizeof text, "child %d\n", i);
        file_is("a child's file", name, text);
        okc("unlink", unlink(name));
    }
    okc("unlink", unlink("go"));
    char line[80];
    snprintf(line, sizeof line, "%d children at once, each waited for with its own status", KIDS);
    done(line);

    pthread_t t;
    atomic_store(&spin_stop, 0);
    atomic_store(&spin_count, 0);
    eq("pthread_create", pthread_create(&t, NULL, spinner, NULL), 0);
    unsigned long c0 = atomic_load(&spin_count);
    msleep(30);
    unsigned long c1 = atomic_load(&spin_count);
    yes("the other thread runs in the parent", c1 > c0);
    pid = fork();
    if (pid == 0) {
        unsigned long a = atomic_load(&spin_count);
        msleep(60);
        unsigned long z = atomic_load(&spin_count);
        /* Its memory is the parent's as it was; no thread counts here.
         * And the one thread it has can make another. */
        pthread_t t2;
        atomic_store(&spin_stop, 1);
        if (pthread_create(&t2, NULL, spinner, NULL) != 0 || pthread_join(t2, NULL) != 0) {
            _exit(3);
        }
        _exit(a == z ? (a >= c1 ? 0 : 2) : 1);
    }
    exited_with("the child (1: the count moved there, 2: it was not the parent's, 3: it could not make a thread)", pid, 0);
    unsigned long c2 = atomic_load(&spin_count);
    msleep(30);
    yes("the other thread still runs in the parent", atomic_load(&spin_count) > c2);
    atomic_store(&spin_stop, 1);
    void *ret = &t;
    eq("pthread_join", pthread_join(t, &ret), 0);
    yes("its value", ret == NULL);
    done("fork while another thread runs: the child has the one thread that forked");
}

/* ---- exec ---- */

/* What "exitprog --child args ..." must find. */
static const char *const child_args[] = {"one", "two words", "", "-x", "last"};
static char *const child_env[] = {(char *)"EXITPROG_A=alpha", (char *)"EXITPROG_B=two words", (char *)"EXITPROG_EMPTY=",
                                  NULL};

/* "exitprog --child args ARGS...": run by execve with child_args and
 * child_env, in the parent's directory. */
static int child_main_args(int argc, char **argv)
{
    topic = "exec";
    eq("argc", argc, 3 + (int)(sizeof child_args / sizeof child_args[0]));
    for (int i = 3; i < argc && i - 3 < (int)(sizeof child_args / sizeof child_args[0]); i++) {
        if (strcmp(argv[i], child_args[i - 3]) != 0) {
            fail_why("argument %d: got \"%s\", wanted \"%s\"", i, argv[i], child_args[i - 3]);
        }
    }
    yes("argv ends with a null pointer", argv[argc] == NULL);
    eq("argv[0] as it was given", strcmp(argv[0], "exitprog as argv[0]"), 0);
    done("the new program's arguments are the ones execve was given");

    int n = 0;
    while (environ[n] != NULL) {
        n++;
    }
    eq("variables in the environment", n, 3);
    const char *a = getenv("EXITPROG_A"), *b = getenv("EXITPROG_B"), *e = getenv("EXITPROG_EMPTY");
    yes("EXITPROG_A", a != NULL && strcmp(a, "alpha") == 0);
    yes("EXITPROG_B", b != NULL && strcmp(b, "two words") == 0);
    yes("EXITPROG_EMPTY", e != NULL && e[0] == '\0');
    yes("a variable of the old program is not there", getenv("EXITPROG_OLD") == NULL);
    done("its environment is the one execve was given");

    file_is("a file by a relative name", "x1", "in the directory\n");
    done("its current directory is the old program's");

    /* Signals: an ignored one stays ignored, a caught one is the default
     * again, the mask is kept. */
    struct sigaction sa;
    sigset_t m;
    okc("sigaction (SIGUSR1)", sigaction(SIGUSR1, NULL, &sa));
    yes("SIGUSR1, caught before: the default now", sa.sa_handler == SIG_DFL);
    okc("sigaction (SIGUSR2)", sigaction(SIGUSR2, NULL, &sa));
    yes("SIGUSR2, ignored before: still ignored", sa.sa_handler == SIG_IGN);
    okc("sigprocmask", sigprocmask(SIG_SETMASK, NULL, &m));
    yes("SIGHUP, blocked before: still blocked", sigismember(&m, SIGHUP) == 1);
    yes("SIGUSR1 is not blocked", sigismember(&m, SIGUSR1) == 0);
    done("across exec: a caught signal is the default again, an ignored one ignored, the mask kept");
    return failed ? 1 : 33;
}

/* "exitprog --child fds": descriptor 10 came through exec at offset 5,
 * descriptor 11 was close-on-exec. */
static int child_main_fds(void)
{
    char b[64];
    topic = "exec";
    memset(b, 0, sizeof b);
    eq("the offset it came with", lseek(10, 0, SEEK_CUR), 5);
    eq("read", read(10, b, sizeof b), 12);
    mem("its bytes", b, "across exec\n", 12);
    eq("its FD_CLOEXEC", fcntl(10, F_GETFD), 0);
    eq("write through it", write(10, "from the new program\n", 21), 21);
    done("a descriptor kept across exec: read by the new program from the old one's offset");
    errc("fcntl on the close-on-exec descriptor", fcntl(11, F_GETFD), EBADF);
    errc("read on it", read(11, b, 1), EBADF);
    errc("and the one FD_CLOEXEC was set on by fcntl", fcntl(12, F_GETFD), EBADF);
    done("a descriptor with O_CLOEXEC is closed in the new program");
    return failed ? 1 : 34;
}

/* "exitprog --child spawn": started by posix_spawn with descriptor 0 a
 * file to read, 1 a file to write (by adddup2 from 7), and 7 closed. */
static int child_main_spawn(void)
{
    char b[256];
    ssize_t n = 0, r;
    while ((r = read(0, b + n, sizeof b - (size_t)n)) > 0) {
        n += r;
    }
    if (r == -1) {
        return 2;
    }
    for (ssize_t i = 0; i < n; i++) {
        if (b[i] >= 'a' && b[i] <= 'z') {
            b[i] = (char)(b[i] - 'a' + 'A');
        }
    }
    if (write(1, b, (size_t)n) != n) {
        return 3;
    }
    /* 7 was closed by the file actions, 8 by its FD_CLOEXEC. */
    if (fcntl(7, F_GETFD) != -1 || errno != EBADF) {
        return 4;
    }
    if (fcntl(8, F_GETFD) != -1 || errno != EBADF) {
        return 5;
    }
    const char *v = getenv("EXITPROG_A");
    if (v == NULL || strcmp(v, "alpha") != 0) {
        return 6;
    }
    return 42;
}

static void *counter_thread(void *arg)
{
    atomic_int *stop = arg;
    long n = 0;
    while (!atomic_load(stop)) {
        n++;
        msleep(1);
    }
    return (void *)(intptr_t)(n > 0);
}

static void exec_tests(void)
{
    struct sigaction old1, old2;
    sigset_t m, oldm;

    /* The new program checks and prints its own lines, then exits 33. */
    okc("a file", put_file("x1", "in the directory\n", 17, 0644));
    okc("setenv", setenv("EXITPROG_OLD", "old", 1));
    okc("sigaction (SIGUSR1 caught)", handle(SIGUSR1, NULL, on_plain, &old1));
    struct sigaction ign;
    memset(&ign, 0, sizeof ign);
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    okc("sigaction (SIGUSR2 ignored)", sigaction(SIGUSR2, &ign, &old2));
    sigemptyset(&m);
    sigaddset(&m, SIGHUP);
    okc("sigprocmask (SIGHUP blocked)", sigprocmask(SIG_BLOCK, &m, &oldm));
    pid_t pid = fork();
    if (pid == 0) {
        char *av[16];
        int n = 0;
        av[n++] = (char *)"exitprog as argv[0]";
        av[n++] = (char *)"--child";
        av[n++] = (char *)"args";
        for (size_t i = 0; i < sizeof child_args / sizeof child_args[0]; i++) {
            av[n++] = (char *)child_args[i];
        }
        av[n] = NULL;
        execve(self, av, child_env);
        _exit(errno == ENOENT ? 126 : 127);
    }
    exited_with("the new program (33: its checks passed; 1: one failed; 126, 127: execve failed)", pid, 33);
    okc("sigaction back", sigaction(SIGUSR1, &old1, NULL));
    okc("sigaction back", sigaction(SIGUSR2, &old2, NULL));
    okc("sigprocmask back", sigprocmask(SIG_SETMASK, &oldm, NULL));
    okc("unlink", unlink("x1"));
    done("fork, then execve of the program itself with arguments and an environment; its exit status");

    okc("a file", put_file("x2", "kept across exec\n", 17, 0644));
    int fd = open("x2", O_RDWR);
    okc("open", fd);
    eq("dup2 to 10", dup2(fd, 10), 10);
    okc("close", close(fd));
    fd = open("x2", O_RDONLY | O_CLOEXEC);
    okc("open (O_CLOEXEC)", fd);
    eq("F_DUPFD_CLOEXEC to 11", fd == 11 ? 11 : fcntl(fd, F_DUPFD_CLOEXEC, 11), 11);
    eq("dup2 to 12", dup2(fd, 12), 12);
    okc("F_SETFD (FD_CLOEXEC) on 12", fcntl(12, F_SETFD, FD_CLOEXEC));
    if (fd != 11) {
        okc("close", close(fd));
    }
    eq("lseek to 5", lseek(10, 5, SEEK_SET), 5);
    pid = fork();
    if (pid == 0) {
        char *av[] = {self, (char *)"--child", (char *)"fds", NULL};
        execve(self, av, environ);
        _exit(127);
    }
    exited_with("the new program (34: its checks passed)", pid, 34);
    eq("the old program's offset after the new one's read and write", lseek(10, 0, SEEK_CUR), 38);
    file_is("the file", "x2", "kept across exec\nfrom the new program\n");
    eq("11 is still open here", fcntl(11, F_GETFD), FD_CLOEXEC);
    okc("close", close(10));
    okc("close", close(11));
    okc("close", close(12));
    okc("unlink", unlink("x2"));
    done("the descriptors after the new program: one offset with the kept one, the others still open here");

    /* execve that fails: the caller goes on, with its other thread, its
     * handlers and its descriptors. */
    atomic_int stop = 0;
    pthread_t t;
    eq("pthread_create", pthread_create(&t, NULL, counter_thread, &stop), 0);
    okc("sigaction", handle(SIGUSR1, NULL, on_plain, &old1));
    fd = open(".", O_RDONLY | O_CLOEXEC);
    okc("open (O_CLOEXEC)", fd);
    okc("a file without its execute bit", put_file("x3", "not a program\n", 14, 0644));
    okc("a directory", mkdir("x4", 0755));
    char *av[] = {(char *)"nothing", NULL};
    errc("execve of a file that is not", execve("./nothing", av, environ), ENOENT);
    errc("execve of a file without its execute bit", execve("./x3", av, environ), EACCES);
    errc("execve of a directory", execve("./x4", av, environ), EACCES);
    errc("execve through a file as a directory", execve("./x3/y", av, environ), ENOTDIR);
    eq("its close-on-exec descriptor is still open", fcntl(fd, F_GETFD), FD_CLOEXEC);
    sig_count = 0;
    okc("raise", raise(SIGUSR1));
    eq("its handler still runs", sig_count, 1);
    msleep(5);
    atomic_store(&stop, 1);
    void *ret = NULL;
    eq("pthread_join", pthread_join(t, &ret), 0);
    yes("its other thread went on", ret == (void *)(intptr_t)1);
    okc("sigaction back", sigaction(SIGUSR1, &old1, NULL));
    okc("close", close(fd));
    okc("unlink", unlink("x3"));
    okc("rmdir", rmdir("x4"));
    done("execve of a missing file (ENOENT) and of one without its execute bit (EACCES) leave the caller whole");

    /* posix_spawn: 0 from a file, 1 to a file by way of 7. */
    posix_spawn_file_actions_t fa;
    okc("a file", put_file("x5", "spawned with file actions\n", 26, 0644));
    int keep = open("x5", O_RDONLY | O_CLOEXEC);
    okc("open (O_CLOEXEC)", keep);
    eq("dup2 to 8", dup2(keep, 8), 8);
    okc("F_SETFD", fcntl(8, F_SETFD, FD_CLOEXEC));
    okc("close", close(keep));
    eq("file_actions_init", posix_spawn_file_actions_init(&fa), 0);
    eq("addopen (0)", posix_spawn_file_actions_addopen(&fa, 0, "x5", O_RDONLY, 0), 0);
    eq("addopen (7)", posix_spawn_file_actions_addopen(&fa, 7, "x6", O_WRONLY | O_CREAT | O_TRUNC, 0644), 0);
    eq("adddup2 (7, 1)", posix_spawn_file_actions_adddup2(&fa, 7, 1), 0);
    eq("addclose (7)", posix_spawn_file_actions_addclose(&fa, 7), 0);
    char *sv[] = {self, (char *)"--child", (char *)"spawn", NULL};
    pid = -1;
    int e = posix_spawn(&pid, self, &fa, NULL, sv, child_env);
    eq("posix_spawn", e, 0);
    yes("it gave a process ID", pid > 0);
    if (e == 0) {
        exited_with("the spawned program (42: all as it should be; 4, 5: a descriptor open that should not be)", pid, 42);
    }
    file_is("what it wrote to its descriptor 1", "x6", "SPAWNED WITH FILE ACTIONS\n");
    eq("descriptor 7 is not open in the parent", fcntl(7, F_GETFD) == -1 && errno == EBADF, 1);
    eq("file_actions_destroy", posix_spawn_file_actions_destroy(&fa), 0);
    okc("close", close(8));
    pid_t none = -1;
    char *nv[] = {(char *)"nothing", NULL};
    eq("posix_spawn of a file that is not: ENOENT", posix_spawn(&none, "./nothing", NULL, NULL, nv, environ), ENOENT);
    errc("and no child from it", waitpid(-1, NULL, WNOHANG), ECHILD);
    okc("unlink", unlink("x5"));
    okc("unlink", unlink("x6"));
    done("posix_spawn with file actions (addopen, adddup2, addclose); its exit status");
}

/* ---- signals ---- */

static void signal_tests(void)
{
    struct sigaction old, oldc;
    sigset_t m, oldm, pend;

    okc("sigaction", handle(SIGUSR1, on_info, NULL, &old));
    sig_count = 0;
    sig_no = 0;
    sig_code = -1;
    sig_pid_ok = 0;
    sig_want_pid = getpid();
    okc("kill (its own process ID)", kill(getpid(), SIGUSR1));
    eq("the handler ran before kill returned", sig_count, 1);
    eq("its signal", sig_no, SIGUSR1);
    eq("si_code SI_USER", sig_code, SI_USER);
    yes("si_pid is the sender, itself", sig_pid_ok);
    errc("kill with a signal that is none", kill(getpid(), 9999), EINVAL);
    okc("kill with signal 0", kill(getpid(), 0));
    done("an SA_SIGINFO handler for SIGUSR1 sent by kill to itself");

    /* To a child: it blocks SIGUSR1, says it is ready (a file), waits in
     * sigsuspend, and exits by what its handler saw. */
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    okc("sigprocmask", sigprocmask(SIG_BLOCK, &m, &oldm));
    pid_t pid = fork();
    if (pid == 0) {
        sig_count = 0;
        sig_want_pid = getppid();
        if (put_file("ready", "", 0, 0644) == -1) {
            _exit(10);
        }
        while (sig_count == 0) {
            sigsuspend(&oldm);
        }
        _exit(sig_no != SIGUSR1 ? 11 : sig_code != SI_USER ? 12 : !sig_pid_ok ? 13 : sig_count != 1 ? 14 : 0);
    }
    eq("the child is ready", wait_file("ready"), 0);
    okc("kill (the child)", kill(pid, SIGUSR1));
    exited_with("the child (11: another signal; 12: si_code; 13: si_pid not its parent; 14: more than once)", pid, 0);
    eq("the parent's handler did not run", sig_count, 1);
    errc("kill of the child after it was waited for", kill(pid, SIGUSR1), ESRCH);
    okc("sigprocmask back", sigprocmask(SIG_SETMASK, &oldm, NULL));
    okc("unlink", unlink("ready"));
    done("and sent by kill to a child, which sees its parent as the sender");

    /* SIGCHLD. */
    okc("sigaction (SIGCHLD)", handle(SIGCHLD, on_info, NULL, &oldc));
    sigemptyset(&m);
    sigaddset(&m, SIGCHLD);
    okc("sigprocmask", sigprocmask(SIG_BLOCK, &m, &oldm));
    sig_count = 0;
    sig_no = 0;
    sig_code = -1;
    sig_status = -1;
    pid = fork();
    if (pid == 0) {
        _exit(3);
    }
    sig_want_pid = pid;
    sig_pid_ok = 0;
    for (int i = 0; i < 1000 && sig_count == 0; i++) {
        errc("sigsuspend", sigsuspend(&oldm), EINTR);
    }
    eq("the handler ran once", sig_count, 1);
    eq("its signal", sig_no, SIGCHLD);
    eq("si_code CLD_EXITED", sig_code, CLD_EXITED);
    yes("si_pid is the child", sig_pid_ok);
    eq("si_status is its exit status", sig_status, 3);
    exited_with("waitpid after it", pid, 3);
    okc("sigprocmask back", sigprocmask(SIG_SETMASK, &oldm, NULL));
    okc("sigaction back", sigaction(SIGCHLD, &oldc, NULL));
    done("SIGCHLD when a child exits: CLD_EXITED, its process ID and status");

    /* Blocked, pending, sigsuspend. */
    okc("sigaction", handle(SIGUSR2, NULL, on_plain, &oldc));
    sigemptyset(&m);
    sigaddset(&m, SIGUSR2);
    okc("sigprocmask (SIG_BLOCK)", sigprocmask(SIG_BLOCK, &m, &oldm));
    yes("it was not blocked before", sigismember(&oldm, SIGUSR2) == 0);
    sig_count = 0;
    okc("sigpending", sigpending(&pend));
    yes("not pending yet", sigismember(&pend, SIGUSR2) == 0);
    okc("kill", kill(getpid(), SIGUSR2));
    okc("kill again", kill(getpid(), SIGUSR2));
    eq("the handler has not run", sig_count, 0);
    okc("sigpending", sigpending(&pend));
    yes("pending now", sigismember(&pend, SIGUSR2) == 1);
    yes("and SIGUSR1 is not", sigismember(&pend, SIGUSR1) == 0);
    errc("sigsuspend", sigsuspend(&oldm), EINTR);
    eq("the handler ran, once for the two", sig_count, 1);
    eq("its signal", sig_no, SIGUSR2);
    okc("sigprocmask (to read it)", sigprocmask(SIG_BLOCK, NULL, &pend));
    yes("blocked again after sigsuspend", sigismember(&pend, SIGUSR2) == 1);
    okc("sigpending", sigpending(&pend));
    yes("no longer pending", sigismember(&pend, SIGUSR2) == 0);
    okc("kill", kill(getpid(), SIGUSR2));
    eq("the handler has not run", sig_count, 1);
    okc("sigprocmask (SIG_UNBLOCK)", sigprocmask(SIG_UNBLOCK, &m, NULL));
    eq("it ran when the signal was unblocked", sig_count, 2);
    okc("sigaction back", sigaction(SIGUSR2, &oldc, NULL));
    okc("sigaction back", sigaction(SIGUSR1, &old, NULL));
    done("sigprocmask, a pending signal, sigsuspend");
}

static long long timer_wait_us; /* the time the timers' checks waited */

static void timer_tests(void)
{
    struct sigaction old;
    sigset_t m, oldm;
    okc("sigaction", handle(SIGALRM, NULL, on_plain, &old));
    sigemptyset(&m);
    sigaddset(&m, SIGALRM);
    okc("sigprocmask", sigprocmask(SIG_BLOCK, &m, &oldm));
    sig_count = 0;
    long long t0 = now_us();
    eq("alarm (1): none set before", alarm(1), 0);
    for (int i = 0; i < 100 && sig_count == 0; i++) {
        errc("sigsuspend", sigsuspend(&oldm), EINTR);
    }
    long long took = now_us() - t0;
    eq("SIGALRM, once", sig_count, 1);
    eq("its signal", sig_no, SIGALRM);
    yes("not before a second had passed", took >= 999000);
    yes("and not seconds late", took < 6000000);
    eq("alarm (100): none set", alarm(100), 0);
    unsigned left = alarm(0);
    yes("alarm (0) gives the seconds that were left", left == 100 || left == 99);
    msleep(20);
    eq("and no SIGALRM comes from the alarm taken back", sig_count, 1);
    done("alarm: SIGALRM after a second; alarm (0) takes one back");

    struct itimerval it = {{0, 20000}, {0, 30000}}, got, zero = {{0, 0}, {0, 0}};
    sig_count = 0;
    t0 = now_us();
    okc("setitimer (30 ms, then every 20 ms)", setitimer(ITIMER_REAL, &it, NULL));
    okc("getitimer", getitimer(ITIMER_REAL, &got));
    yes("its interval as set, its value not more than set",
        got.it_interval.tv_sec == 0 && got.it_interval.tv_usec == 20000 && got.it_value.tv_sec == 0 &&
            got.it_value.tv_usec <= 30000);
    for (int i = 0; i < 100 && sig_count < 4; i++) {
        errc("sigsuspend", sigsuspend(&oldm), EINTR);
    }
    took = now_us() - t0;
    okc("setitimer (stopped)", setitimer(ITIMER_REAL, &zero, &got));
    yes("the old value it gives back has the interval", got.it_interval.tv_usec == 20000);
    eq("SIGALRM four times", sig_count, 4);
    yes("not before 30 + 3 * 20 ms had passed", took >= 89000);
    yes("and not seconds late", took < 5000000);
    msleep(50);
    eq("none after it is stopped", sig_count, 4);
    okc("getitimer", getitimer(ITIMER_REAL, &got));
    yes("stopped", got.it_value.tv_sec == 0 && got.it_value.tv_usec == 0);
    okc("sigprocmask back", sigprocmask(SIG_SETMASK, &oldm, NULL));
    okc("sigaction back", sigaction(SIGALRM, &old, NULL));
    done("setitimer: SIGALRM after 30 ms and then every 20 ms, until it is stopped");
}

static void fault_tests(void)
{
    struct sigaction old;
    sigset_t m;
    okc("sigaction", handle(SIGSEGV, on_fault, NULL, &old));
    okc("a file to map", put_file("v1", "mapped", 6, 0644));
    int fd = open("v1", O_RDWR);
    okc("open", fd);
    okc("ftruncate", ftruncate(fd, pagesz));

    /* An address with nothing mapped: a page mapped and unmapped again. */
    char *p = mmap(NULL, (size_t)pagesz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    yes("mmap", p != MAP_FAILED);
    if (p != MAP_FAILED) {
        okc("munmap", munmap(p, (size_t)pagesz));
        sig_count = 0;
        sig_no = 0;
        sig_code = 0;
        sig_addr_ok = 0;
        sig_want_addr = p + 123;
        volatile int reached = 0;
        if (sigsetjmp(sig_jmp, 1) == 0) {
            sig_jmp_armed = 1;
            ((volatile char *)p)[123] = 1;
            reached = 1;
        }
        sig_jmp_armed = 0;
        eq("the write did not return", reached, 0);
        eq("one signal", sig_count, 1);
        eq("SIGSEGV", sig_no, SIGSEGV);
        eq("si_code SEGV_MAPERR", sig_code, SEGV_MAPERR);
        yes("si_addr is the address written", sig_addr_ok);
        okc("sigprocmask", sigprocmask(SIG_SETMASK, NULL, &m));
        yes("siglongjmp put the mask back: SIGSEGV is not blocked", sigismember(&m, SIGSEGV) == 0);
    }
    done("SIGSEGV at an address with nothing mapped: SEGV_MAPERR, si_addr; left by siglongjmp");

    /* A page mapped to read, written. */
    p = mmap(NULL, (size_t)pagesz, PROT_READ, MAP_SHARED, fd, 0);
    yes("mmap (PROT_READ)", p != MAP_FAILED);
    if (p != MAP_FAILED) {
        mem("it reads", p, "mapped", 6);
        sig_count = 0;
        sig_no = 0;
        sig_code = 0;
        sig_addr_ok = 0;
        sig_want_addr = p + 2;
        volatile int reached = 0;
        if (sigsetjmp(sig_jmp, 1) == 0) {
            sig_jmp_armed = 1;
            ((volatile char *)p)[2] = 'P';
            reached = 1;
        }
        sig_jmp_armed = 0;
        eq("the write did not return", reached, 0);
        eq("one signal", sig_count, 1);
        eq("SIGSEGV", sig_no, SIGSEGV);
        eq("si_code SEGV_ACCERR", sig_code, SEGV_ACCERR);
        yes("si_addr is the address written", sig_addr_ok);
        mem("the page is as it was", p, "mapped", 6);
        /* The same page made writable takes the write; made unreadable,
         * a read is SEGV_ACCERR too. */
        okc("mprotect (PROT_READ | PROT_WRITE)", mprotect(p, (size_t)pagesz, PROT_READ | PROT_WRITE));
        p[2] = 'P';
        mem("the write after mprotect", p, "maPped", 6);
        okc("mprotect (PROT_NONE)", mprotect(p, (size_t)pagesz, PROT_NONE));
        sig_count = 0;
        sig_code = 0;
        sig_want_addr = p + 4;
        reached = 0;
        if (sigsetjmp(sig_jmp, 1) == 0) {
            sig_jmp_armed = 1;
            reached = ((volatile char *)p)[4];
            reached = 1000;
        }
        sig_jmp_armed = 0;
        eq("the read of a PROT_NONE page did not return", reached, 0);
        eq("one signal", sig_count, 1);
        eq("si_code SEGV_ACCERR", sig_code, SEGV_ACCERR);
        okc("munmap", munmap(p, (size_t)pagesz));
    }
    okc("close", close(fd));
    okc("unlink", unlink("v1"));
    okc("sigaction back", sigaction(SIGSEGV, &old, NULL));
    done("SIGSEGV at a page that may not be written: SEGV_ACCERR, si_addr; mprotect");

    /* abort in a child; and a signal's default action. */
    pid_t pid = fork();
    if (pid == 0) {
        struct rlimit no = {0, 0};
        setrlimit(RLIMIT_CORE, &no); /* no core file in the directory */
        abort();
    }
    int st = 0;
    yes("fork", pid > 0);
    eq("waitpid", wait_for(pid, &st), pid);
    yes("WIFSIGNALED", WIFSIGNALED(st));
    yes("not WIFEXITED", !WIFEXITED(st));
    eq("WTERMSIG is SIGABRT", WIFSIGNALED(st) ? WTERMSIG(st) : -1, SIGABRT);
    pid = fork();
    if (pid == 0) {
        for (;;) {
            pause();
        }
    }
    yes("fork", pid > 0);
    okc("kill (SIGTERM)", kill(pid, SIGTERM));
    st = 0;
    eq("waitpid", wait_for(pid, &st), pid);
    eq("a child killed by SIGTERM: WTERMSIG", WIFSIGNALED(st) ? WTERMSIG(st) : -1, SIGTERM);
    done("abort in a child: WIFSIGNALED, SIGABRT; a child ended by SIGTERM");
}

/* ---- threads ---- */

enum { NTHREADS = 8, COUNT_EACH = 20000 };
static pthread_mutex_t count_lock = PTHREAD_MUTEX_INITIALIZER;
static long counted;

static void *count_thread(void *arg)
{
    (void)arg;
    for (int i = 0; i < COUNT_EACH; i++) {
        pthread_mutex_lock(&count_lock);
        counted++;
        pthread_mutex_unlock(&count_lock);
    }
    return NULL;
}

/* A producer and a consumer at a buffer of four. */
enum { QN = 4, ITEMS = 5000 };
static pthread_mutex_t q_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t q_not_empty = PTHREAD_COND_INITIALIZER, q_not_full = PTHREAD_COND_INITIALIZER;
static int q[QN], q_head, q_len, q_most;

static void *producer(void *arg)
{
    (void)arg;
    for (int i = 1; i <= ITEMS; i++) {
        pthread_mutex_lock(&q_lock);
        while (q_len == QN) {
            pthread_cond_wait(&q_not_full, &q_lock);
        }
        q[(q_head + q_len) % QN] = i;
        q_len++;
        if (q_len > q_most) {
            q_most = q_len;
        }
        pthread_cond_signal(&q_not_empty);
        pthread_mutex_unlock(&q_lock);
    }
    return NULL;
}

static void *consumer(void *arg)
{
    long *out = arg; /* [0] the sum, [1] 1 if they came in order */
    int last = 0;
    out[0] = 0;
    out[1] = 1;
    for (int i = 1; i <= ITEMS; i++) {
        pthread_mutex_lock(&q_lock);
        while (q_len == 0) {
            pthread_cond_wait(&q_not_empty, &q_lock);
        }
        int v = q[q_head];
        q_head = (q_head + 1) % QN;
        q_len--;
        pthread_cond_signal(&q_not_full);
        pthread_mutex_unlock(&q_lock);
        if (v != last + 1) {
            out[1] = 0;
        }
        last = v;
        out[0] += v;
    }
    return NULL;
}

static pthread_once_t once = PTHREAD_ONCE_INIT;
static atomic_int once_runs;
static pthread_barrier_t gate;

static void once_fn(void)
{
    atomic_fetch_add(&once_runs, 1);
    msleep(5); /* the others arrive while it runs */
}

static void *once_thread(void *arg)
{
    (void)arg;
    pthread_barrier_wait(&gate);
    pthread_once(&once, once_fn);
    return (void *)(intptr_t)atomic_load(&once_runs);
}

static __thread int tls_value = 5;
static __thread char tls_text[16];
static int *tls_where[NTHREADS];

static void *tls_thread(void *arg)
{
    int i = (int)(intptr_t)arg;
    int first = tls_value; /* 5 in every new thread */
    tls_where[i] = &tls_value;
    tls_value = 100 + i;
    snprintf(tls_text, sizeof tls_text, "thread %d", i);
    pthread_barrier_wait(&gate); /* all have written theirs */
    char want[16];
    snprintf(want, sizeof want, "thread %d", i);
    return (void *)(intptr_t)(first == 5 && tls_value == 100 + i && strcmp(tls_text, want) == 0);
}

/* The thread a handler ran on. */
static pthread_t handler_thread;
static volatile sig_atomic_t handler_runs;
static pthread_mutex_t ready_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t ready_cond = PTHREAD_COND_INITIALIZER;
static int ready_n, release_all;

static void on_thread_signal(int sig)
{
    (void)sig;
    handler_thread = pthread_self();
    handler_runs = handler_runs + 1;
}

/* Waits for its signal with it unblocked (arg 1), or keeps it blocked and
 * waits to be let go (arg 0); 1 if the handler ran on this thread. */
static void *signal_thread(void *arg)
{
    int takes = (int)(intptr_t)arg;
    sigset_t none;
    sigemptyset(&none);
    pthread_mutex_lock(&ready_lock);
    ready_n++;
    pthread_cond_broadcast(&ready_cond);
    if (!takes) {
        while (!release_all) {
            pthread_cond_wait(&ready_cond, &ready_lock);
        }
        pthread_mutex_unlock(&ready_lock);
        return (void *)(intptr_t)(handler_runs && pthread_equal(handler_thread, pthread_self()));
    }
    pthread_mutex_unlock(&ready_lock);
    while (handler_runs == 0) {
        sigsuspend(&none); /* its mask has the signal blocked but here */
    }
    return (void *)(intptr_t)(pthread_equal(handler_thread, pthread_self()) != 0);
}

static void *value_thread(void *arg)
{
    intptr_t i = (intptr_t)arg;
    if (i % 2) {
        pthread_exit((void *)(i * i + 1));
    }
    return (void *)(i * i + 1);
}

static void thread_tests(void)
{
    pthread_t t[NTHREADS];
    void *ret;
    int made = 0, joined = 0;

    counted = 0;
    for (int i = 0; i < NTHREADS; i++) {
        made += pthread_create(&t[i], NULL, count_thread, NULL) == 0;
    }
    for (int i = 0; i < NTHREADS; i++) {
        joined += pthread_join(t[i], NULL) == 0;
    }
    eq("threads made", made, NTHREADS);
    eq("threads joined", joined, NTHREADS);
    eq("the count", counted, (long)NTHREADS * COUNT_EACH);
    eq("trylock of a free mutex", pthread_mutex_trylock(&count_lock), 0);
    eq("trylock of a locked one", pthread_mutex_trylock(&count_lock), EBUSY);
    eq("unlock", pthread_mutex_unlock(&count_lock), 0);
    done("8 threads count to 160000 under a mutex");

    long out[2] = {0, 0};
    eq("pthread_create", pthread_create(&t[0], NULL, consumer, out), 0);
    eq("pthread_create", pthread_create(&t[1], NULL, producer, NULL), 0);
    eq("pthread_join", pthread_join(t[1], NULL), 0);
    eq("pthread_join", pthread_join(t[0], NULL), 0);
    eq("the sum of what the consumer took", out[0], (long)ITEMS * (ITEMS + 1) / 2);
    yes("in the order they were made", out[1] == 1);
    yes("the buffer never held more than its four", q_most <= QN && q_len == 0);
    struct timespec past;
    clock_gettime(CLOCK_REALTIME, &past);
    past.tv_nsec += 20000000;
    if (past.tv_nsec >= 1000000000) {
        past.tv_sec++;
        past.tv_nsec -= 1000000000;
    }
    pthread_mutex_lock(&q_lock);
    eq("timedwait with nothing to come: ETIMEDOUT", pthread_cond_timedwait(&q_not_empty, &q_lock, &past), ETIMEDOUT);
    pthread_mutex_unlock(&q_lock);
    done("a condition variable between a producer and a consumer, 5000 items through a buffer of 4");

    made = 0;
    eq("barrier_init", pthread_barrier_init(&gate, NULL, NTHREADS), 0);
    for (int i = 0; i < NTHREADS; i++) {
        made += pthread_create(&t[i], NULL, once_thread, NULL) == 0;
    }
    int saw_one = 0;
    for (int i = 0; i < NTHREADS; i++) {
        ret = NULL;
        pthread_join(t[i], &ret);
        saw_one += ret == (void *)(intptr_t)1;
    }
    eq("threads made", made, NTHREADS);
    eq("the function ran once", atomic_load(&once_runs), 1);
    eq("threads that found it done when pthread_once returned", saw_one, NTHREADS);
    done("pthread_once from 8 threads at once");

    made = 0;
    int right = 0, distinct = 1;
    for (int i = 0; i < NTHREADS; i++) {
        made += pthread_create(&t[i], NULL, tls_thread, (void *)(intptr_t)i) == 0;
    }
    for (int i = 0; i < NTHREADS; i++) {
        ret = NULL;
        pthread_join(t[i], &ret);
        right += ret == (void *)(intptr_t)1;
    }
    for (int i = 0; i < NTHREADS; i++) {
        for (int k = 0; k < i; k++) {
            distinct = distinct && tls_where[i] != tls_where[k];
        }
        distinct = distinct && tls_where[i] != &tls_value;
    }
    eq("threads made", made, NTHREADS);
    eq("threads that kept their own values", right, NTHREADS);
    yes("each had its own variable", distinct);
    eq("the first thread's is untouched", tls_value, 5);
    pthread_barrier_destroy(&gate);
    done("a __thread variable is each thread's own");

    /* pthread_kill: the handler runs on the thread named. */
    struct sigaction old1, old2;
    sigset_t m, oldm;
    okc("sigaction", handle(SIGUSR1, NULL, on_thread_signal, &old1));
    okc("sigaction", handle(SIGUSR2, NULL, on_thread_signal, &old2));
    sigemptyset(&m);
    sigaddset(&m, SIGUSR1);
    sigaddset(&m, SIGUSR2);
    eq("pthread_sigmask", pthread_sigmask(SIG_BLOCK, &m, &oldm), 0);
    handler_runs = 0;
    ready_n = 0;
    release_all = 0;
    eq("pthread_create", pthread_create(&t[0], NULL, signal_thread, (void *)(intptr_t)1), 0);
    eq("pthread_create", pthread_create(&t[1], NULL, signal_thread, (void *)(intptr_t)0), 0);
    pthread_mutex_lock(&ready_lock);
    while (ready_n < 2) {
        pthread_cond_wait(&ready_cond, &ready_lock);
    }
    pthread_mutex_unlock(&ready_lock);
    eq("pthread_kill", pthread_kill(t[0], SIGUSR1), 0);
    ret = NULL;
    eq("pthread_join", pthread_join(t[0], &ret), 0);
    yes("the handler ran on the thread it was sent to", ret == (void *)(intptr_t)1);
    eq("once", handler_runs, 1);
    pthread_mutex_lock(&ready_lock);
    release_all = 1;
    pthread_cond_broadcast(&ready_cond);
    pthread_mutex_unlock(&ready_lock);
    ret = &old1;
    eq("pthread_join", pthread_join(t[1], &ret), 0);
    yes("and not on the other", ret == NULL);
    eq("pthread_kill with signal 0", pthread_kill(pthread_self(), 0), 0);
    done("pthread_kill: the handler runs on the thread the signal was sent to");

    /* A signal to the process: four threads, three with it blocked. */
    handler_runs = 0;
    ready_n = 0;
    release_all = 0;
    made = 0;
    for (int i = 0; i < 4; i++) {
        made += pthread_create(&t[i], NULL, signal_thread, (void *)(intptr_t)(i == 2)) == 0;
    }
    eq("threads made", made, 4);
    pthread_mutex_lock(&ready_lock);
    while (ready_n < 4) {
        pthread_cond_wait(&ready_cond, &ready_lock);
    }
    pthread_mutex_unlock(&ready_lock);
    okc("kill (the process)", kill(getpid(), SIGUSR2));
    ret = NULL;
    eq("pthread_join", pthread_join(t[2], &ret), 0);
    yes("the handler ran on the thread that leaves it unblocked", ret == (void *)(intptr_t)1);
    eq("once", handler_runs, 1);
    pthread_mutex_lock(&ready_lock);
    release_all = 1;
    pthread_cond_broadcast(&ready_cond);
    pthread_mutex_unlock(&ready_lock);
    int others = 0;
    for (int i = 0; i < 4; i++) {
        if (i != 2) {
            ret = &old1;
            pthread_join(t[i], &ret);
            others += ret == NULL;
        }
    }
    eq("the three that block it did not take it", others, 3);
    eq("pthread_sigmask back", pthread_sigmask(SIG_SETMASK, &oldm, NULL), 0);
    okc("sigaction back", sigaction(SIGUSR1, &old1, NULL));
    okc("sigaction back", sigaction(SIGUSR2, &old2, NULL));
    done("a signal to the process is taken by the one thread that leaves it unblocked");

    made = 0;
    right = 0;
    for (int i = 0; i < NTHREADS; i++) {
        made += pthread_create(&t[i], NULL, value_thread, (void *)(intptr_t)i) == 0;
    }
    for (int i = NTHREADS - 1; i >= 0; i--) {
        ret = NULL;
        if (pthread_join(t[i], &ret) == 0 && ret == (void *)(intptr_t)(i * i + 1)) {
            right++;
        }
    }
    eq("threads made", made, NTHREADS);
    eq("values joined, by return and by pthread_exit", right, NTHREADS);
    pthread_attr_t at;
    eq("attr_init", pthread_attr_init(&at), 0);
    eq("setdetachstate", pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED), 0);
    eq("a detached thread made", pthread_create(&t[0], &at, value_thread, (void *)(intptr_t)2), 0);
    eq("attr_destroy", pthread_attr_destroy(&at), 0);
    yes("pthread_self is the first thread's, not a new one's", !pthread_equal(pthread_self(), t[0]));
    done("pthread_join gives each thread's value");
}

/* ---- the whole ---- */

static int run_all(const char *dir, int timed)
{
    long long t0 = now_us();
    topic = "exitprog";
    say("exitprog: files, fork, exec, signals and threads");
    okc("mkdir", mkdir(dir, 0755));
    okc("chdir", chdir(dir));
    char cwd[NAME_MAX_HERE];
    yes("getcwd", getcwd(cwd, sizeof cwd) != NULL);
    size_t cl = strlen(cwd), dl = strlen(dir);
    yes("getcwd ends with the directory's name", cl > dl && cwd[cl - dl - 1] == '/' && strcmp(cwd + cl - dl, dir) == 0);
    done("a directory of its own, made and entered");
    if (failed) {
        say("exitprog: %d checks, %d FAILED", checks, failed);
        return 1;
    }

    topic = "files";
    files_basic();
    files_dir();
    files_fds();
    files_stdio();
    files_map();
    topic = "fork";
    fork_tests();
    topic = "exec";
    exec_tests();
    topic = "signals";
    signal_tests();
    long long w0 = now_us();
    timer_tests();
    timer_wait_us = now_us() - w0;
    fault_tests();
    topic = "threads";
    thread_tests();

    /* Nothing left behind: the directory is empty and can go. */
    topic = "exitprog";
    okc("chdir (\"..\")", chdir(".."));
    okc("rmdir", rmdir(dir));
    struct stat st;
    errc("stat of it after", stat(dir, &st), ENOENT);
    done("its directory is empty at the end, and removed");
    if (failed) {
        say("exitprog: %d checks, %d FAILED", checks, failed);
    } else {
        say("exitprog: %d checks, all ok", checks);
    }
    if (timed) {
        long long total = now_us() - t0;
        say("exitprog: time: %lld us, %lld of them the timers' checks", total, timer_wait_us);
    }
    return failed ? 1 : 0;
}

/* -j N: N copies at once, each in its own directory, its lines in its own
 * file, each told it is one of N (-c N); then their transcripts, one
 * after the other. */
static int run_copies(int n)
{
    enum { MOST = 16 };
    pid_t pid[MOST];
    int started = 0;
    topic = "exitprog";
    if (n < 1 || n > MOST) {
        say("exitprog: -j takes 1 to %d", MOST);
        return 2;
    }
    say("exitprog: %d copies at once", n);
    for (int i = 0; i < n; i++) {
        char dir[32], out[32], of[16];
        posix_spawn_file_actions_t fa;
        snprintf(dir, sizeof dir, "exitprog.d%d", i + 1);
        snprintf(out, sizeof out, "exitprog.out%d", i + 1);
        snprintf(of, sizeof of, "%d", n);
        char *av[] = {self, (char *)"-d", dir, (char *)"-c", of, NULL};
        pid[i] = -1;
        int e = posix_spawn_file_actions_init(&fa);
        if (e == 0) {
            e = posix_spawn_file_actions_addopen(&fa, 1, out, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        }
        if (e == 0) {
            e = posix_spawn(&pid[i], self, &fa, NULL, av, environ);
            posix_spawn_file_actions_destroy(&fa);
        }
        if (e != 0) {
            fail_why("copy %d: posix_spawn failed, %s", i + 1, ename(e));
            pid[i] = -1;
        } else {
            started++;
        }
    }
    eq("copies started", started, n);
    done("posix_spawn of every copy, its output to a file of its own");
    for (int i = 0; i < n; i++) {
        char out[32], what[48];
        snprintf(out, sizeof out, "exitprog.out%d", i + 1);
        snprintf(what, sizeof what, "copy %d", i + 1);
        if (pid[i] != -1) {
            exited_with(what, pid[i], 0);
        } else {
            fail_why("%s was not started", what);
        }
        say("exitprog: copy %d's lines:", i + 1);
        int fd = open(out, O_RDONLY);
        if (fd != -1) {
            char b[4096];
            ssize_t r;
            while ((r = read(fd, b, sizeof b)) > 0) {
                /* Whole lines, each one write, as the copy wrote them. */
                ssize_t from = 0;
                for (ssize_t k = 0; k < r; k++) {
                    if (b[k] == '\n') {
                        if (write(STDOUT_FILENO, b + from, (size_t)(k + 1 - from)) == -1) {
                            break;
                        }
                        from = k + 1;
                    }
                }
                if (from == 0) {
                    from = r; /* a line longer than the buffer: none is */
                }
                if (from < r && lseek(fd, from - r, SEEK_CUR) == -1) {
                    break;
                }
            }
            close(fd);
        } else {
            fail_why("%s: its output can't be read, %s", what, ename(errno));
        }
        okc("unlink of its output", unlink(out));
        snprintf(what, sizeof what, "copy %d exited 0, its lines above", i + 1);
        done(what);
    }
    if (failed) {
        say("exitprog: %d copies, %d checks of this one FAILED", n, failed);
    } else {
        say("exitprog: %d copies, all ok", n);
    }
    return failed ? 1 : 0;
}

int main(int argc, char **argv)
{
    pagesz = sysconf(_SC_PAGESIZE);
    if (argc >= 3 && strcmp(argv[1], "--child") == 0) {
        if (strcmp(argv[2], "args") == 0) {
            return child_main_args(argc, argv);
        }
        if (strcmp(argv[2], "fds") == 0) {
            return child_main_fds();
        }
        if (strcmp(argv[2], "spawn") == 0) {
            return child_main_spawn();
        }
        return 2;
    }
    /* Its own file, from the root: what it execs. */
    if (argv[0][0] == '/') {
        snprintf(self, sizeof self, "%s", argv[0]);
    } else {
        char cwd[NAME_MAX_HERE - 256];
        if (getcwd(cwd, sizeof cwd) == NULL || strlen(argv[0]) > 200) {
            say("exitprog: getcwd failed, %s", ename(errno));
            return 2;
        }
        snprintf(self, sizeof self, "%s/%s", strcmp(cwd, "/") == 0 ? "" : cwd, argv[0]);
    }
    const char *dir = "exitprog.d";
    int timed = 0, copies = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            dir = argv[++i];
        } else if (strcmp(argv[i], "-j") == 0 && i + 1 < argc) {
            copies = atoi(argv[++i]);
        } else if (strcmp(argv[i], "-t") == 0) {
            timed = 1;
        } else if (strcmp(argv[i], "-c") == 0 && i + 1 < argc && atoi(argv[i + 1]) >= 1) {
            copies_of = atoi(argv[++i]);
        } else {
            say("usage: exitprog [-d DIR] [-t] [-c N] | exitprog -j N");
            return 2;
        }
    }
    if (copies) {
        return run_copies(copies);
    }
    return run_all(dir, timed);
}
