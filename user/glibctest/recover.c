/* SPDX-License-Identifier: GPL-3.0-only */
/* recover.c - "glibctest recover" (Phase 7 step 8; docs/phase7-plan.md,
 * choice 9 and step 8's design; docs/client-recovery.md): the
 * client-recovery skeleton in glibc (glibc/sysdeps/joist/joist-recover.c)
 * against the stub filesystem, under glibcroot built with GT_FS and
 * GT_PROC (the exec runs' arrangement: the program forks, and runs itself
 * once more as "glibctest recoverchild").
 *
 *  1. At the start: the root directory's record is "/" and the current
 *     directory's the same; they and the three standard descriptors came
 *     with the program (inherited across exec: unrecoverable).
 *  2. A file made, written, read, sought: its record's path, st_ino and
 *     st_gen (as fstat's), class (recoverable), flags, and after every
 *     io_read, io_write and io_seek the offset the reply reported, which
 *     is what lseek says. pread and pwrite leave it. F_SETFL's modes.
 *  3. Paths: relative to the current directory after chdir and fchdir,
 *     under a directory descriptor (openat), an absolute name under one;
 *     nothing resolved. dup, dup2, F_DUPFD and close count one record; the
 *     last close ends it.
 *  4. The bound: a current directory whose path would pass JR_PATH_MAX
 *     (4096) has none, and neither has a file opened under it: chdir and
 *     open succeed all the same.
 *  5. fork: the child has a copy of the records, and its own from then on.
 *     exec: the new program's descriptors are marked inherited, with the
 *     st_ino and st_gen the old one saw.
 *  6. The root destroys stubfs (GT_BOOT_KILL with 4). read, write, lseek,
 *     fstat on the descriptor: -1 with EIO, not a Mach error, and no
 *     SIGLOST; its record says gone, with the offset last reported. The
 *     same through the current and the root directory (open, stat, chdir).
 *     close still closes.
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
#include <link.h>
#include <mach.h>
#include <mach/mig_errors.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "joist_mig.h"
/* glibc's own (sysdeps/joist): a static program reaches it. */
#include "joist-recover.h"

int recover_mode(int argc, char **argv);
extern int __joist_mig_call(uint32_t port, struct joist_mig_msg *m);
void gt_say(const char *s);
extern char **environ;

#define PROG "/bin/program"
#define GT_BOOT_KILL 0x4a4f0011u /* glibcroot's: with 4, stubfs destroyed */

static int failed;
static const char *who = "recover";

static void check(int ok, const char *what)
{
    char line[300];
    (void)snprintf(line, sizeof line, "%s: %s %s\n", who, what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

/* Why a check failed: the numbers, when they help. */
static void note(const char *what, long long a, long long b)
{
    char line[300];
    (void)snprintf(line, sizeof line, "%s: (%s: %lld, %lld, errno %d)\n", who, what, a, b, errno);
    gt_say(line);
}

static long boot_ask(uint32_t what, uint64_t arg)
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
    return e != 0 ? -1 : (long)m.r[0];
}

static struct joist_recover_info ri, rj;

/* FD's record into ri: 1 if it has one. */
static int rec(int fd)
{
    memset(&ri, 0, sizeof ri);
    return __joist_recover_get(fd, &ri) == 0;
}

/* FD's record is a live one of CLASS and WHY with PATH. */
static int rec_is(int fd, int class, int why, const char *path)
{
    int ok = rec(fd) && ri.class == class && ri.why == why && strcmp(ri.path, path) == 0 && ri.state == JR_LIVE;
    if (!ok) {
        char line[300];
        (void)snprintf(line, sizeof line, "%s: (fd %d: class %d why %d state %d path \"%.150s\")\n", who, fd, ri.class,
                       ri.why, ri.state, ri.path);
        gt_say(line);
    }
    return ok;
}

/* The offset in FD's record is AT, and lseek says the same. (The record
 * is read first: lseek's own reply is given to it too, and a record read
 * after it would show io_seek's offset whatever the reply before it had
 * left there: as first written, with which the mutants that drop
 * io_read's and io_write's offsets survived.) */
static int at(int fd, off_t want)
{
    int have = rec(fd);
    int64_t recorded = ri.offset;
    off_t now = lseek(fd, 0, SEEK_CUR);
    int ok = have && recorded == (int64_t)want && now == want && rec(fd) && ri.offset == (int64_t)want;
    ri.offset = recorded;
    if (!ok) {
        note("the record's offset, lseek's", (long long)ri.offset, (long long)now);
    }
    return ok;
}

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

static volatile sig_atomic_t siglost_seen;
static void on_siglost(int sig)
{
    (void)sig;
    siglost_seen++;
}

static unsigned char buf[8192];

static void start(void)
{
    check(rec_is(JR_FD_ROOT, JR_UNRECOVERABLE, JR_WHY_INHERITED, "/") && ri.has_ident && ri.refs == 1,
          "at the start: the root directory's record is \"/\" (inherited across exec, its identity asked)");
    check(rec_is(JR_FD_CWD, JR_UNRECOVERABLE, JR_WHY_INHERITED, "/") && ri.has_ident,
          "the current directory's the same");
    int ok = 1;
    for (int fd = 0; fd <= 2; fd++) {
        ok &= rec_is(fd, JR_UNRECOVERABLE, JR_WHY_INHERITED, "") && ri.offset == JR_NO_OFFSET && ri.auth_known == 0;
    }
    check(ok, "the standard descriptors: inherited across exec, unrecoverable");
    check(!rec(50) && !rec(-1), "a number that is no descriptor has no record");
}

static int file_fd = -1;
static struct stat file_st;

static void file(void)
{
    int fd = open("/rec.txt", O_RDWR | O_CREAT | O_TRUNC, 0644);
    check(fd >= 0, "a file made by open");
    if (fd < 0) {
        return;
    }
    struct stat st;
    check(fstat(fd, &st) == 0, "its fstat");
    check(rec_is(fd, JR_RECOVERABLE, JR_WHY_FILE, "/rec.txt"), "its record: recoverable, its path from the root");
    check(ri.has_ident && ri.ino == (uint64_t)st.st_ino && ri.gen == (uint64_t)st.st_gen && st.st_gen != 0,
          "the record's st_ino and st_gen are io_stat's");
    if (!(ri.has_ident && ri.ino == (uint64_t)st.st_ino && ri.gen == (uint64_t)st.st_gen)) {
        note("the record's st_gen, fstat's", (long long)ri.gen, (long long)st.st_gen);
    }
    check(ri.flags == (O_RDWR | O_CREAT | O_TRUNC) && ri.modes == 0 && ri.refs == 1 && ri.described &&
              ri.auth_known == 0 && ri.gone_err == 0,
          "its flags, one descriptor, the auth slot empty");
    check(at(fd, 0), "its offset at the open: 0");

    for (size_t i = 0; i < sizeof buf; i++) {
        buf[i] = (unsigned char)(i * 7u + 3u);
    }
    check(write(fd, buf, 4096) == 4096 && at(fd, 4096), "after a write of 4 KiB: the offset io_write's reply reported, as lseek");
    check(write(fd, buf + 4096, 100) == 100 && at(fd, 4196), "after a second write");
    check(lseek(fd, 10, SEEK_SET) == 10 && rec(fd) && ri.offset == 10, "after lseek (SEEK_SET): io_seek's");
    unsigned char in[256];
    check(read(fd, in, 100) == 100 && memcmp(in, buf + 10, 100) == 0 && at(fd, 110),
          "after a read of 100 bytes: the offset io_read's reply reported, as lseek");
    check(pread(fd, in, 50, 2000) == 50 && memcmp(in, buf + 2000, 50) == 0 && at(fd, 110),
          "a pread leaves it (an offset of its own)");
    check(pwrite(fd, buf, 16, 3000) == 16 && at(fd, 110), "a pwrite leaves it");
    check(lseek(fd, -10, SEEK_CUR) == 100 && rec(fd) && ri.offset == 100, "after lseek (SEEK_CUR)");
    check(lseek(fd, 0, SEEK_END) == 4196 && rec(fd) && ri.offset == 4196, "after lseek (SEEK_END)");
    check(read(fd, in, 10) == 0 && at(fd, 4196), "a read at the end: nothing, the offset the same");
    check(lseek(fd, 110, SEEK_SET) == 110 && at(fd, 110), "and back");

    /* The open modes: F_SETFL's are in the record, and an appending write
     * reports the end. */
    int ok = fcntl(fd, F_SETFL, O_APPEND) == 0 && rec(fd) && ri.modes == O_APPEND && ri.flags == (O_RDWR | O_CREAT | O_TRUNC);
    ok &= write(fd, buf, 4) == 4 && at(fd, 4200);
    ok &= fcntl(fd, F_SETFL, 0) == 0 && rec(fd) && ri.modes == 0;
    check(ok, "F_SETFL's open modes in the record; an appending write reports the end");
    check(lseek(fd, 110, SEEK_SET) == 110 && rec_is(fd, JR_RECOVERABLE, JR_WHY_FILE, "/rec.txt"),
          "the record otherwise as it was");
    file_fd = fd;
    file_st = st;

    /* Opened once more: a description of its own, with its own offset. */
    int fd2 = open("/rec.txt", O_RDONLY);
    check(fd2 >= 0 && rec_is(fd2, JR_RECOVERABLE, JR_WHY_FILE, "/rec.txt") && ri.ino == (uint64_t)st.st_ino &&
              ri.gen == (uint64_t)st.st_gen && ri.flags == O_RDONLY && at(fd2, 0) && at(fd, 110),
          "the file opened again: another record, the same identity, its own offset");
    check(read(fd2, in, 7) == 7 && at(fd2, 7) && at(fd, 110), "a read on one moves that one alone");
    check(close(fd2) == 0 && !rec(fd2), "closed: its record gone");
}

static void paths_and_counts(void)
{
    int ok = mkdir("/rd", 0755) == 0 && mkdir("/rd/sub", 0755) == 0;
    check(ok, "two directories made");
    check(chdir("/rd") == 0 && rec_is(JR_FD_CWD, JR_RECOVERABLE, JR_WHY_FILE, "/rd") && ri.has_ident,
          "chdir (\"/rd\"): the current directory's record is its path, recoverable");
    int a = open("rel.txt", O_RDWR | O_CREAT, 0644);
    check(a >= 0 && rec_is(a, JR_RECOVERABLE, JR_WHY_FILE, "/rd/rel.txt"), "open of a relative name: its path from the root");
    int d = open("sub", O_RDONLY | O_DIRECTORY);
    check(d >= 0 && rec_is(d, JR_RECOVERABLE, JR_WHY_FILE, "/rd/sub"), "a directory opened: recoverable");
    int b = openat(d, "under.txt", O_RDWR | O_CREAT, 0644);
    check(b >= 0 && rec_is(b, JR_RECOVERABLE, JR_WHY_FILE, "/rd/sub/under.txt"),
          "openat under it: the path built from the directory's own record");
    int c = openat(d, "../rel.txt", O_RDONLY);
    check(c >= 0 && rec_is(c, JR_RECOVERABLE, JR_WHY_FILE, "/rd/sub/../rel.txt"), "nothing resolved (\"..\" stays)");
    int e = openat(d, "/rec.txt", O_RDONLY);
    check(e >= 0 && rec_is(e, JR_RECOVERABLE, JR_WHY_FILE, "/rec.txt"), "an absolute name under a directory descriptor: from the root");
    int f = openat(AT_FDCWD, "rel.txt", O_RDONLY);
    check(f >= 0 && rec_is(f, JR_RECOVERABLE, JR_WHY_FILE, "/rd/rel.txt"), "openat (AT_FDCWD): from the current directory");
    check(fchdir(d) == 0 && rec_is(JR_FD_CWD, JR_RECOVERABLE, JR_WHY_FILE, "/rd/sub"),
          "fchdir: the current directory's record is the descriptor's path");
    int g = open("under.txt", O_RDONLY);
    check(g >= 0 && rec_is(g, JR_RECOVERABLE, JR_WHY_FILE, "/rd/sub/under.txt"), "and a relative open is from there");
    check(rec_is(JR_FD_ROOT, JR_UNRECOVERABLE, JR_WHY_INHERITED, "/"), "the root directory's record as it was");

    /* One record a description, however many descriptors. */
    int a2 = dup(a);
    ok = a2 >= 0 && rec(a2) && ri.refs == 2 && rec(a) && ri.refs == 2 && strcmp(ri.path, "/rd/rel.txt") == 0;
    check(ok && write(a2, "abc", 3) == 3 && at(a, 3) && at(a2, 3), "dup: one record, two descriptors, one offset");
    int a3 = fcntl(a, F_DUPFD, 40);
    check(a3 >= 40 && rec(a3) && ri.refs == 3, "F_DUPFD: three");
    check(dup2(a, c) == c && rec(c) && ri.refs == 4 && strcmp(ri.path, "/rd/rel.txt") == 0,
          "dup2 over an open descriptor: that one's record let go, this one's counted");
    check(dup2(a, a) == a && rec(a) && ri.refs == 4, "dup2 of a descriptor onto itself: nothing");
    check(close(a) == 0 && !rec(a) && rec(a2) && ri.refs == 3, "close: one fewer, the record lives");
    check(close(a2) == 0 && close(a3) == 0 && rec(c) && ri.refs == 1 && ri.offset == 3,
          "two more closed: the last descriptor still has it, its offset too");
    check(close(c) == 0 && !rec(c), "the last closed: the record is gone");
    ok = close(b) == 0 && close(e) == 0 && close(f) == 0 && close(g) == 0;
    check(ok && !rec(b) && !rec(e) && !rec(f) && !rec(g) && rec(d), "the others closed");

    /* The bound: the current directory's path grows by what chdir was
     * given (nothing is resolved) until it would pass JR_PATH_MAX. */
    static char dots[1000];
    for (size_t i = 0; i + 1 < sizeof dots - 1; i += 2) {
        dots[i] = '.';
        dots[i + 1] = '/';
    }
    dots[sizeof dots - 2] = '.';
    dots[sizeof dots - 1] = '\0';
    unsigned n = 0, kept = 0;
    ok = 1;
    for (; n < 8u; n++) {
        ok &= chdir(dots) == 0 && rec(JR_FD_CWD);
        if (ri.path[0] == '\0') {
            break;
        }
        kept = (unsigned)strlen(ri.path);
        ok &= ri.class == JR_RECOVERABLE;
    }
    check(ok && n == 4u && kept == 7u + 4u * 1000u && ri.class == JR_UNRECOVERABLE && ri.why == JR_WHY_PATH_LONG &&
              ri.has_ident,
          "a current directory whose path would pass 4096 bytes: chdir succeeds, its record has no path (unrecoverable)");
    if (!(ok && n == 4u)) {
        note("chdirs, the longest path kept", (long long)n, (long long)kept);
    }
    int h = open("under.txt", O_RDONLY);
    check(h >= 0 && rec_is(h, JR_UNRECOVERABLE, JR_WHY_DIR_UNKNOWN, "") && ri.has_ident && ri.gen != 0,
          "a file opened under it: the open succeeds, unrecoverable, its identity kept");
    unsigned char in[8];
    check(h >= 0 && read(h, in, 1) == 0 && close(h) == 0, "and it reads and closes as any");
    int k = open("/rd/sub/under.txt", O_RDONLY);
    check(k >= 0 && rec_is(k, JR_RECOVERABLE, JR_WHY_FILE, "/rd/sub/under.txt") && close(k) == 0,
          "an absolute name is recoverable all the same");
    /* A file whose own name passes the bound under a directory near it. */
    check(chdir("/rd/sub") == 0 && chdir(dots) == 0 && chdir(dots) == 0 && chdir(dots) == 0 && chdir(dots + 2) == 0 &&
              rec_is(JR_FD_CWD, JR_RECOVERABLE, JR_WHY_FILE, ri.path) && strlen(ri.path) == 7u + 3u * 1000u + 998u,
          "a current directory 4005 bytes long: recoverable");
    static char name[200];
    memset(name, 0, sizeof name);
    for (size_t i = 0; i + 2 < 80; i += 2) {
        name[i] = '.';
        name[i + 1] = '/';
    }
    strcat(name, "under.txt"); /* 78 + 9 = 87: 4005 + 1 + 87 = 4093 */
    k = open(name, O_RDONLY);
    check(k >= 0 && rec(k) && ri.class == JR_RECOVERABLE && strlen(ri.path) == 4093u && close(k) == 0,
          "a path of 4093 bytes: kept");
    k = open("././././under.txt", O_RDONLY); /* 4005 + 1 + 17 = 4023 */
    memset(name, 0, sizeof name);
    for (size_t i = 0; i < 84; i += 2) {
        name[i] = '.';
        name[i + 1] = '/';
    }
    strcat(name, "under.txt"); /* 84 + 9 = 93: 4005 + 1 + 93 = 4099 */
    int k2 = open(name, O_RDONLY);
    check(k >= 0 && rec(k) && ri.class == JR_RECOVERABLE, "a shorter one: kept");
    check(k2 >= 0 && rec_is(k2, JR_UNRECOVERABLE, JR_WHY_PATH_LONG, "") && ri.has_ident,
          "a path that would be 4099 bytes: the open succeeds, its record unrecoverable (the path too long)");
    check(close(k) == 0 && close(k2) == 0 && close(d) == 0, "closed");
    check(chdir("/rd") == 0 && rec_is(JR_FD_CWD, JR_RECOVERABLE, JR_WHY_FILE, "/rd"), "chdir (\"/rd\") again");
}

/* "glibctest recoverchild FD INO GEN": the program run by exec with a
 * descriptor of the old one. */
static int child_main(int argc, char **argv)
{
    who = "recoverchild";
    if (argc != 5) {
        check(0, "its arguments");
        return 1;
    }
    int fd = atoi(argv[2]);
    uint64_t ino = strtoull(argv[3], NULL, 10), gen = strtoull(argv[4], NULL, 10);
    check(rec_is(fd, JR_UNRECOVERABLE, JR_WHY_INHERITED, "") && ri.described,
          "a descriptor that came through exec: its record marked inherited across exec, unrecoverable, no path");
    check(ri.has_ident && ri.ino == ino && ri.gen == gen && gen != 0, "its st_ino and st_gen: the ones the old program saw");
    check(ri.offset == JR_NO_OFFSET && ri.refs == 2, "no offset reported yet; its dup counted in the same record");
    unsigned char in[4];
    check(lseek(fd, 0, SEEK_CUR) == 110 && rec(fd) && ri.offset == 110, "its file pointer is the old program's, and now in the record");
    check(read(fd, in, 4) == 4 && at(fd, 114) && ri.class == JR_UNRECOVERABLE && ri.why == JR_WHY_INHERITED,
          "after a read: the offset reported; the class stays");
    check(rec_is(JR_FD_CWD, JR_UNRECOVERABLE, JR_WHY_INHERITED, "") && ri.has_ident,
          "its current directory: inherited, and not the root's port: no path");
    check(rec_is(JR_FD_ROOT, JR_UNRECOVERABLE, JR_WHY_INHERITED, "/"), "its root directory: \"/\"");
    int n = open("/rec.txt", O_RDONLY);
    check(n >= 0 && rec_is(n, JR_RECOVERABLE, JR_WHY_FILE, "/rec.txt") && ri.ino == ino && ri.gen == gen,
          "a file it opens itself is recoverable");
    int m = open("rel.txt", O_RDONLY);
    check(m >= 0 && rec_is(m, JR_UNRECOVERABLE, JR_WHY_DIR_UNKNOWN, ""),
          "one opened relative to the inherited current directory is not (the directory's path is not known)");
    return failed ? 1 : 0;
}

static void fork_and_exec(void)
{
    int fd = file_fd;
    if (fd < 0) {
        check(0, "(no file)");
        return;
    }
    check(lseek(fd, 110, SEEK_SET) == 110 && rec(fd), "the file's offset at 110");
    rj = ri;
    pid_t p = fork();
    if (p == 0) {
        /* The child: a copy of the parent's records. */
        int bad = 0;
        bad |= !(rec(fd) && ri.class == rj.class && ri.why == rj.why && ri.ino == rj.ino && ri.gen == rj.gen &&
                 ri.offset == 110 && ri.refs == rj.refs && ri.flags == rj.flags && strcmp(ri.path, "/rec.txt") == 0)
               ? 1 : 0;
        bad |= !(rec(JR_FD_CWD) && strcmp(ri.path, "/rd") == 0 && ri.class == JR_RECOVERABLE) ? 2 : 0;
        bad |= !(rec(JR_FD_ROOT) && strcmp(ri.path, "/") == 0) ? 4 : 0;
        /* Its own from then on. */
        int n = open("rel.txt", O_RDONLY);
        bad |= !(n >= 0 && rec(n) && strcmp(ri.path, "/rd/rel.txt") == 0 && ri.class == JR_RECOVERABLE) ? 8 : 0;
        bad |= !(lseek(fd, 500, SEEK_SET) == 500 && rec(fd) && ri.offset == 500) ? 16 : 0;
        bad |= !(chdir("/rd/sub") == 0 && rec(JR_FD_CWD) && strcmp(ri.path, "/rd/sub") == 0) ? 32 : 0;
        bad |= !(close(fd) == 0 && !rec(fd)) ? 64 : 0;
        _exit(bad);
    }
    int code = wait_code(p);
    check(p > 0 && code == 0, "fork: the child has a copy of the records, and changes its own");
    if (code != 0) {
        note("the child's code", code, 0);
    }
    /* The parent's are what they were: the offset is the one last reported
     * to this process (the server's has moved: the description is shared). */
    check(rec_is(fd, JR_RECOVERABLE, JR_WHY_FILE, "/rec.txt") && ri.offset == 110 && ri.refs == rj.refs,
          "the parent's record as it was (the offset last reported to it)");
    check(lseek(fd, 0, SEEK_CUR) == 500 && rec(fd) && ri.offset == 500, "and its next io_seek reports where the child left it");
    check(rec_is(JR_FD_CWD, JR_RECOVERABLE, JR_WHY_FILE, "/rd"), "the parent's current directory too");

    /* exec: the same image as "recoverchild", with the descriptor and a
     * dup of it. */
    check(lseek(fd, 110, SEEK_SET) == 110, "the offset at 110 again");
    p = fork();
    if (p == 0) {
        int d2 = dup(fd);
        char a[16], i[32], g[32];
        (void)snprintf(a, sizeof a, "%d", fd);
        (void)snprintf(i, sizeof i, "%llu", (unsigned long long)file_st.st_ino);
        (void)snprintf(g, sizeof g, "%llu", (unsigned long long)file_st.st_gen);
        if (d2 >= 0) {
            (void)execve(PROG, (char *[]){"glibctest", "recoverchild", a, i, g, NULL}, environ);
        }
        _exit(99);
    }
    code = wait_code(p);
    check(p > 0 && code == 0, "exec: the new program's records are marked inherited across exec");
    if (code != 0) {
        note("the new program's code", code, 0);
    }
    check(lseek(fd, 110, SEEK_SET) == 110, "the offset at 110 once more");
}

/* Every page of the program's own image read once. The image is mapped
 * from its file through stubfs's pager (execstub: MM_REQ_MAP_FILE), and a
 * page mm has not had yet cannot come once stubfs is gone: the program
 * would end by SIGBUS at its next new page. (A mapping's recovery is not
 * the skeleton's: client-recovery 3.) What mm has, it serves on. */
static int touch_one(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    unsigned long *sum = data;
    for (unsigned i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) {
            continue;
        }
        uintptr_t lo = (info->dlpi_addr + ph->p_vaddr) & ~(uintptr_t)4095u;
        uintptr_t hi = info->dlpi_addr + ph->p_vaddr + ph->p_memsz;
        for (uintptr_t p = lo; p < hi; p += 4096u) {
            *sum += *(volatile const unsigned char *)p;
            sum[1]++;
        }
    }
    return 0;
}

static void killed(void)
{
    int fd = file_fd;
    unsigned long touched[2] = {0, 0};
    (void)dl_iterate_phdr(touch_one, touched);
    check(touched[1] > 100, "every page of the program's image read once (its file is stubfs's)");
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_siglost;
    check(sigaction(SIGLOST, &sa, NULL) == 0, "a handler for SIGLOST");
    int dir = open("/rd/sub", O_RDONLY | O_DIRECTORY);
    int other = open("/rd/rel.txt", O_RDWR);
    check(dir >= 0 && other >= 0 && lseek(other, 2, SEEK_SET) == 2, "a directory and a second file open");
    unsigned char in[64];
    check(read(fd, in, 20) == 20 && at(fd, 130), "the file read: its offset 130");

    long k = boot_ask(GT_BOOT_KILL, 4);
    check(k == 0, "the root destroyed stubfs");

    errno = 0;
    ssize_t r = read(fd, in, 20);
    int e = errno;
    check(r == -1 && e == EIO, "read on its descriptor: -1 with EIO");
    if (!(r == -1 && e == EIO)) {
        note("read's result, its errno", (long long)r, e);
    }
    check(e != (int)MACH_SEND_INVALID_DEST && e != (int)MIG_SERVER_DIED && e != EIEIO && e == (e & 0xffff) + 0x40000000,
          "not a Mach error: a POSIX one");
    check(siglost_seen == 0, "and no SIGLOST");
    check(rec(fd) && ri.state == JR_GONE && ri.class == JR_RECOVERABLE && ri.why == JR_WHY_FILE &&
              strcmp(ri.path, "/rec.txt") == 0 && ri.offset == 130 && ri.ino == (uint64_t)file_st.st_ino &&
              ri.gen == (uint64_t)file_st.st_gen && ri.gone_err == (int)MACH_SEND_INVALID_DEST,
          "its record: gone (the request was never sent), and all a reconnect needs still there: path, identity, offset 130");
    errno = 0;
    int ok = read(fd, in, 1) == -1 && errno == EIO;
    errno = 0;
    ok &= write(fd, in, 1) == -1 && errno == EIO;
    errno = 0;
    ok &= lseek(fd, 0, SEEK_CUR) == -1 && errno == EIO;
    struct stat st;
    errno = 0;
    ok &= fstat(fd, &st) == -1 && errno == EIO;
    errno = 0;
    ok &= pread(fd, in, 1, 0) == -1 && errno == EIO;
    errno = 0;
    ok &= ftruncate(fd, 0) == -1 && errno == EIO;
    check(ok && rec(fd) && ri.offset == 130, "read again, write, lseek, fstat, pread, ftruncate: EIO each, the record's offset unchanged");
    errno = 0;
    ok = read(other, in, 1) == -1 && errno == EIO && rec(other) && ri.state == JR_GONE && ri.offset == 2 &&
         strcmp(ri.path, "/rd/rel.txt") == 0;
    check(ok, "the second file the same, its own record gone");
    errno = 0;
    ok = openat(dir, "under.txt", O_RDONLY) == -1 && errno == EIO && rec(dir) && ri.state == JR_GONE;
    check(ok, "openat under the directory descriptor: EIO");

    /* The current directory (a port of the task, not a descriptor). */
    errno = 0;
    int n = open("rel.txt", O_RDONLY);
    e = errno;
    check(n == -1 && e == EIO, "open of a relative name (the current directory's server gone): -1 with EIO");
    if (!(n == -1 && e == EIO)) {
        note("open's result, its errno", n, e);
    }
    check(rec(JR_FD_CWD) && ri.state == JR_GONE && ri.class == JR_RECOVERABLE && strcmp(ri.path, "/rd") == 0 &&
              ri.gone_err == (int)MACH_SEND_INVALID_DEST,
          "the current directory's record: gone, its path kept");
    errno = 0;
    ok = stat("rel.txt", &st) == -1 && errno == EIO;
    errno = 0;
    ok &= chdir("sub") == -1 && errno == EIO;
    check(ok && rec(JR_FD_CWD) && strcmp(ri.path, "/rd") == 0, "stat and chdir of relative names: EIO each");
    /* The root directory. */
    errno = 0;
    n = open("/rec.txt", O_RDONLY);
    e = errno;
    check(n == -1 && e == EIO, "open of an absolute name (the root directory's server gone): -1 with EIO");
    if (!(n == -1 && e == EIO)) {
        note("open's result, its errno", n, e);
    }
    check(rec(JR_FD_ROOT) && ri.state == JR_GONE && ri.class == JR_UNRECOVERABLE && strcmp(ri.path, "/") == 0,
          "the root directory's record: gone");
    errno = 0;
    ok = stat("/rd", &st) == -1 && errno == EIO;
    check(ok, "stat of an absolute name: EIO");
    /* Not the skeleton's: an RPC on a directory port a look-up gave, which
     * is neither a descriptor nor the current or the root directory's use
     * (mkdir, unlink, rmdir, rename, link, symlink: the directory split
     * off the name). __hurd_fail's (Phase 7 step 9, the owner's answer 5
     * to step 8): EIO for a server gone, not the Hurd's EIEIO, and no Mach
     * error. */
    int en[6], rn[6];
    errno = 0;
    rn[0] = mkdir("new", 0755);
    en[0] = errno;
    errno = 0;
    rn[1] = unlink("/rec.txt");
    en[1] = errno;
    errno = 0;
    rn[2] = rmdir("/rd/sub");
    en[2] = errno;
    errno = 0;
    rn[3] = rename("/rec.txt", "/rec2.txt");
    en[3] = errno;
    errno = 0;
    rn[4] = link("/rec.txt", "/rec3.txt");
    en[4] = errno;
    errno = 0;
    rn[5] = symlink("rec.txt", "/rec4.txt");
    en[5] = errno;
    ok = 1;
    for (int i = 0; i < 6; i++) {
        ok = ok && rn[i] == -1 && en[i] == EIO;
    }
    if (!ok) {
        char line[240];
        (void)snprintf(line, sizeof line,
                       "recover: (mkdir, unlink, rmdir, rename, link, symlink in a dead server's directory: %d 0x%x, %d 0x%x, %d 0x%x, %d 0x%x, %d 0x%x, %d 0x%x; EIO is 0x%x)\n",
                       rn[0], (unsigned)en[0], rn[1], (unsigned)en[1], rn[2], (unsigned)en[2], rn[3], (unsigned)en[3], rn[4],
                       (unsigned)en[4], rn[5], (unsigned)en[5], (unsigned)EIO);
        gt_say(line);
    }
    check(ok, "mkdir, unlink, rmdir, rename, link, symlink in the dead server's directories (a port the call looked up): -1 with EIO each");
    check(siglost_seen == 0, "still no SIGLOST");

    /* A descriptor of a dead server still closes, and its number is free. */
    check(close(other) == 0 && !rec(other) && close(dir) == 0 && !rec(dir), "close still closes, and ends the record");
    int d2 = dup(fd);
    check(d2 >= 0 && rec(d2) && ri.refs == 2 && ri.state == JR_GONE && close(d2) == 0 && rec(fd) && ri.refs == 1,
          "dup and close of the dead descriptor count as ever");
    /* The console is another server's: the program goes on. */
    check(write(1, "", 0) == 0 && rec_is(1, JR_UNRECOVERABLE, JR_WHY_INHERITED, ""), "the console's descriptor is untouched");
    check(close(fd) == 0 && !rec(fd), "the file closed");
}

int recover_mode(int argc, char **argv)
{
    if (strcmp(argv[1], "recoverchild") == 0) {
        return child_main(argc, argv);
    }
    if (argc != 2 || strcmp(argv[1], "recover") != 0) {
        gt_say("recover: no such mode FAILED\n");
        return 1;
    }
    start();
    file();
    paths_and_counts();
    fork_and_exec();
    killed();
    gt_say(failed ? "recover: FAILED\n" : "recover: all ok\n");
    return failed;
}
