/* SPDX-License-Identifier: GPL-3.0-only */
/* files.c - "glibctest files" (Phase 7 step 4; docs/phase7-plan.md, choice
 * 8 and step 4's design, items 4-7; decision 0034): glibc's file calls, as
 * sysdeps/mach/hurd has them, against the stub filesystem (user/stubfs),
 * which glibcroot built with GT_FS starts under the program: its root and
 * working directories are stubfs's root directory. Every check reports
 * "files: <what> ok" (or FAILED) through the kernel's debug write, the last
 * "files: all ok".
 *
 *  1. the archive (stubfs's read-only part; user/Makefile's fsarchive):
 *     open, read, fstat, stat by an absolute and a relative name, chdir,
 *     getcwd; writing, truncating, unlinking, renaming or chmod'ing one of
 *     its files EACCES.
 *  2. a long read: all of /data/pattern.bin (300 000 bytes) in one read
 *     (through the write window, 0032), lseek, pread.
 *  3. writable files: O_CREAT, O_EXCL, a write longer than a message
 *     carries in line (through the read window: fd-write.c), pwrite,
 *     O_APPEND (at open, and set by fcntl: io_set_all_openmodes), O_TRUNC,
 *     ftruncate, a hole, dup's shared file pointer, F_GETFL
 *     (io_get_openmodes), io_duplicate.
 *  4. stdio on a file: fopen, fprintf, fseek, fgets, fclose.
 *  5. directories: mkdir, opendir and readdir (every name, once), rmdir
 *     (ENOTEMPTY, then gone), rename (onto a file, of a directory, into
 *     itself: EINVAL), a file unlinked while open, st_gen.
 *  6. errors: ENOENT, ENOTDIR, EISDIR, EEXIST, ENOTEMPTY, ENAMETOOLONG,
 *     EBADF (a write on a descriptor open for reading).
 *  7. io_identity: one port a file whatever the open, another for another
 *     file, the filesystem's the same.
 *  8. mmap (io_map through libpager): the archive's file private; a
 *     writable file shared, written and msync'ed, and private; read and
 *     write agreeing with the mapping; a shared writable mapping of a
 *     descriptor open for reading EACCES; a size changed under a mapping.
 *  9. the second client ("files" alone, where glibcroot has GT_FS_VICTIM):
 *     seen at work on stubfs while this one is served, destroyed by the
 *     root at this program's asking wherever it is, and stubfs serves on.
 * 10. the six routines the owner added to the design's item 4 (2026-12-09),
 *     at work in every mode: statfs, fsync and fdatasync, futimens,
 *     file_check_access, FIONREAD (io_readable), tmpfile (dir_mkfile).
 *     Then the routines stubfs doesn't serve: MIG_BAD_ID each ("files");
 *     or, against a stubfs built with STUBFS_EXTRA ("filesextra"), the
 *     first stubfs's other eight at work: dir_link, fchown, syncfs,
 *     FIONBIO (io_set_some_openmodes and io_clear_some_openmodes),
 *     io_restrict_auth, io_server_version, fpathconf.
 * 11. the pool: writes until ENOSPC, every page of it; the space back
 *     after unlink (and so the second client's opens given back).
 * 12. descriptors closed give their opens back: more opens and closes
 *     than stubfs has opens at once (no-senders, through libports).
 * 13. /big.bin (more than 8 MiB, the window's size): all of it in one read
 *     (fd-read.c's loop), and by pread.
 * 14. no process server (the design's item 1): no proc port, the pid the
 *     bootstrap port's. "filesproc" (step 5's, with GT_PROC's procstub)
 *     checks the process server's answers instead.
 * 15. one name per port (Phase 7 step 4, part 2; glibc's joist-names.c):
 *     a send right sent to oneself twice is its own name, two references
 *     more; a receive right's own port arriving gets the receive right's
 *     name; a thread's server port sent to it, too; mach_port_insert_right
 *     to another name KERN_RIGHT_EXISTS; getcwd at the root, in a
 *     directory, after chdir, and at the root with a size too small for
 *     "/" (ERANGE: sysdeps/joist/getcwd.c); many failing getcwd (NULL, n)
 *     off the root (n too small: ERANGE) leave the port names, their
 *     references and the heap as they were (the same file's two leaks
 *     mended); dir_rename into another directory and into
 *     the root (the server finds its own port by its name, as libports
 *     does on Mach).
 *
 * "glibctest filesvictim" is the second client: it reads and writes
 * stubfs's files in a loop until it is destroyed. "glibctest filesbench"
 * measures (step 4's figures): open and close, a 4 KiB read and write,
 * stat, a 1 MiB read, mmap and the first touch of a page of a stubfs
 * file; and (step 4, part 2's) a Call bringing back one right: to a
 * thread of the program's own, a right to a port the program names
 * already, and to stubfs, io_duplicate's new right; a Call with none, for
 * the difference. */
#define _GNU_SOURCE 1 /* O_READ, O_WRITE */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/hurd_types.h>
#include <hurd/msg.h>
#include <hurd/process.h>
#include <mach.h>
#include <malloc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <wchar.h>
#include <hurd/fs.h>
#include <hurd/io.h>
#include <mach/mig_errors.h>
#include "joist_mig.h"

int files_mode(const char *mode);
extern int __joist_mig_call(uint32_t port, struct joist_mig_msg *m);
extern int __joist_mig_receive(mach_port_t name, struct joist_mig_msg *in, uint64_t timeout);
extern int __joist_mig_reply_receive(struct joist_mig_msg *out, mach_port_t name, struct joist_mig_msg *in,
                                     uint64_t timeout);
#define GT_BOOT_KILL 0x4a4f0011u /* glibcroot's: the second client destroyed */
#define POOL_BYTES (4u * 1024u * 1024u) /* stubfs's STUBFS_POOL_PAGES */
extern char **environ;
void gt_say(const char *s);

static int failed;

static void check(int ok, const char *what)
{
    char line[200];
    (void)snprintf(line, sizeof line, "files: %s %s\n", what, ok ? "ok" : "FAILED");
    gt_say(line);
    failed |= !ok;
}

/* Why a check failed: the numbers, when they help. */
static void note(const char *what, long a, long b)
{
    char line[200];
    (void)snprintf(line, sizeof line, "files: (%s: %ld, %ld, errno %d)\n", what, a, b, errno);
    gt_say(line);
}

/* The archive's pattern (user/Makefile's fsarchive, as glibcstdin's). */
static unsigned char pattern_byte(size_t i)
{
    return (unsigned char)(((uint32_t)i * 2654435761u) >> 24);
}

static int pattern_ok(const unsigned char *p, size_t from, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (p[i] != pattern_byte(from + i)) {
            return 0;
        }
    }
    return 1;
}

#define PATTERN_BYTES 300000u
#define HELLO         "Hello from the archive.\n"

static void note(const char *what, long a, long b);
static int holds(const char *path, const char *text);
static int fails_(int r, int e, const char *call)
{
    if (r == -1 && errno == e) {
        return 1;
    }
    note(call, r, e);
    return 0;
}
#define fails(call, e) fails_((call), (e), #call)
/* A call that must give 0: said if it doesn't. */
static int ok_(long r, const char *call)
{
    if (r != 0) {
        note(call, r, 0);
    }
    return r == 0;
}
#define OK(call) ok_((long)(call), #call)

static void archive(void)
{
    char buf[64];
    int fd = open("/hello.txt", O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
    check(fd >= 0 && n == (ssize_t)strlen(HELLO) && memcmp(buf, HELLO, (size_t)n) == 0 && read(fd, buf, 1) == 0,
          "archive: /hello.txt opened and read to its end");
    struct stat st;
    check(fd >= 0 && fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 07777) == 0644 &&
              st.st_size == (off_t)strlen(HELLO) && st.st_nlink == 1,
          "archive: fstat (a regular file, its mode and size)");
    ino_t ino = st.st_ino;
    check(stat("/hello.txt", &st) == 0 && st.st_ino == ino && stat("hello.txt", &st) == 0 && st.st_ino == ino &&
              stat("/./data/../hello.txt", &st) == 0 && st.st_ino == ino && stat("/..", &st) == 0 &&
              S_ISDIR(st.st_mode),
          "archive: stat by absolute and relative names, . and ..");
    check(fd >= 0 && close(fd) == 0, "archive: close");
    check(stat("/etc/hostname", &st) == 0 && st.st_size == 6 && stat("/data", &st) == 0 && S_ISDIR(st.st_mode) &&
              (st.st_mode & 07777) == 0755 && st.st_nlink == 3,
          "archive: a file in a directory, the directory's mode and links");
    int in_sub = chdir("/data/sub") == 0;
    fd = in_sub ? open("lines.txt", O_RDONLY) : -1;
    n = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
    int up = open("../pattern.bin", O_RDONLY);
    char cwd[64];
    check(in_sub && n == 14 && memcmp(buf, "one\ntwo\nthree\n", 14) == 0 && up >= 0, "archive: chdir, names from there");
    /* getcwd: glibc's (sysdeps/mach/hurd/getcwd.c) walks up by io_identity
     * and tells the root by comparing port names: one name per port
     * (step 4, part 2) is what makes it work. */
    char *got = getcwd(cwd, sizeof cwd);
    char gline[160];
    (void)snprintf(gline, sizeof gline, "files: (getcwd in /data/sub: %s, errno %d)\n", got != NULL ? got : "NULL",
                   got != NULL ? 0 : errno);
    gt_say(gline);
    check(got != NULL && strcmp(got, "/data/sub") == 0, "archive: getcwd in one of its directories");
    (void)close(fd);
    (void)close(up);
    check(chdir("/") == 0 && stat("lines.txt", &st) == -1 && errno == ENOENT, "archive: chdir back");
    check(fails(open("/hello.txt", O_WRONLY), EACCES) && fails(open("/hello.txt", O_RDWR), EACCES) &&
              fails(open("/hello.txt", O_RDONLY | O_TRUNC), EACCES) && fails(open("/hello.txt", O_WRONLY | O_APPEND), EACCES),
          "archive: EACCES for an open to write, truncate or append to one of its files");
    /* (Were the open let through, the write must still be refused: said
     * only then.) */
    int through = open("/hello.txt", O_WRONLY);
    if (through >= 0) {
        ssize_t wn = write(through, "X", 1);
        int we = errno;
        (void)close(through);
        note("the open let through; its write", (long)wn, (long)we);
        check(wn == -1 && we == EACCES && holds("/hello.txt", HELLO), "archive: the open let through, the write refused (EACCES)");
    }
    check(fails(unlink("/hello.txt"), EACCES) && fails(rename("/hello.txt", "/tmp/h"), EACCES) &&
              fails(truncate("/hello.txt", 0), EACCES) && fails(chmod("/hello.txt", 0600), EACCES) &&
              fails(rmdir("/data/sub"), ENOTEMPTY) && fails(rename("/etc", "/etc2"), EACCES),
          "archive: EACCES to unlink, rename, truncate or chmod one; its directories stay");
    /* (The mode says rw-r--r--: it is the part that is read-only.) */
    int n2 = open("/data/new", O_CREAT | O_EXCL | O_WRONLY, 0644);
    check(stat("/hello.txt", &st) == 0 && st.st_size == (off_t)strlen(HELLO) && (st.st_mode & 07777) == 0644 && n2 >= 0 &&
              write(n2, "x", 1) == 1 && close(n2) == 0 && unlink("/data/new") == 0,
          "archive: the file as it was; a new file in one of its directories is writable");
}

static void long_read(void)
{
    unsigned char *p = malloc(PATTERN_BYTES + 16u);
    int fd = open("/data/pattern.bin", O_RDONLY);
    ssize_t n = fd >= 0 && p != NULL ? read(fd, p, PATTERN_BYTES + 16u) : -1;
    if (n != (ssize_t)PATTERN_BYTES) {
        note("long read", (long)n, (long)fd);
    }
    check(n == (ssize_t)PATTERN_BYTES && pattern_ok(p, 0, PATTERN_BYTES), "long read: 300 000 bytes in one read");
    check(fd >= 0 && lseek(fd, 0, SEEK_CUR) == (off_t)PATTERN_BYTES && lseek(fd, -1000, SEEK_END) == (off_t)PATTERN_BYTES - 1000 &&
              read(fd, p, 4096) == 1000 && pattern_ok(p, PATTERN_BYTES - 1000u, 1000) &&
              lseek(fd, 12345, SEEK_SET) == 12345 && read(fd, p, 100) == 100 && pattern_ok(p, 12345, 100) &&
              lseek(fd, 55, SEEK_CUR) == 12500 && fails((int)lseek(fd, -1, SEEK_SET), EINVAL),
          "long read: lseek from the start, the pointer and the end");
    check(fd >= 0 && pread(fd, p, 70000, 200000) == 70000 && pattern_ok(p, 200000, 70000) &&
              lseek(fd, 0, SEEK_CUR) == 12500 && pread(fd, p, 10, PATTERN_BYTES) == 0,
          "long read: pread leaves the pointer");
    (void)close(fd);
    free(p);
}

#define W_BYTES 50000u

static void writable(void)
{
    unsigned char *p = malloc(W_BYTES), *q = malloc(W_BYTES);
    for (size_t i = 0; p != NULL && i < W_BYTES; i++) {
        p[i] = pattern_byte(i + 7u);
    }
    struct stat st;
    int fd = open("/tmp/a", O_CREAT | O_EXCL | O_RDWR, 0640);
    check(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == 0 && (st.st_mode & 07777) == 0640 &&
              fails(open("/tmp/a", O_CREAT | O_EXCL | O_RDWR, 0640), EEXIST),
          "writable: O_CREAT makes it, O_EXCL refuses the second");
    ssize_t n = fd >= 0 && p != NULL ? write(fd, p, W_BYTES) : -1;
    if (n != (ssize_t)W_BYTES) {
        note("long write", (long)n, 0);
    }
    check(n == (ssize_t)W_BYTES && fstat(fd, &st) == 0 && st.st_size == (off_t)W_BYTES &&
              lseek(fd, 0, SEEK_CUR) == (off_t)W_BYTES,
          "writable: 50 000 bytes in one write, the whole count");
    check(fd >= 0 && q != NULL && pread(fd, q, W_BYTES, 0) == (ssize_t)W_BYTES && memcmp(p, q, W_BYTES) == 0,
          "writable: read back as written");
    check(fd >= 0 && pwrite(fd, "XYZ", 3, 10000) == 3 && pread(fd, q, 5, 9999) == 5 && q[0] == p[9999] &&
              memcmp(q + 1, "XYZ", 3) == 0 && q[4] == p[10003] && lseek(fd, 0, SEEK_CUR) == (off_t)W_BYTES &&
              pwrite(fd, p, 20000, 45000) == 20000 && fstat(fd, &st) == 0 && st.st_size == 65000,
          "writable: pwrite in the middle and past the end (a long one)");
    check(fd >= 0 && ftruncate(fd, 100) == 0 && fstat(fd, &st) == 0 && st.st_size == 100 &&
              ftruncate(fd, 5000) == 0 && pread(fd, q, 5000, 0) == 5000 && memcmp(q, p, 100) == 0 && q[100] == 0 &&
              q[4999] == 0,
          "writable: ftruncate down, and up with zeros");
    check(fd >= 0 && lseek(fd, 9000, SEEK_SET) == 9000 && write(fd, "end", 3) == 3 && pread(fd, q, 4003, 5000) == 4003 &&
              q[0] == 0 && q[3999] == 0 && memcmp(q + 4000, "end", 3) == 0,
          "writable: a write past the end leaves a hole of zeros");
    int d = fd >= 0 ? dup(fd) : -1;
    check(d >= 0 && lseek(fd, 10, SEEK_SET) == 10 && read(d, q, 5) == 5 && memcmp(q, p + 10, 5) == 0 &&
              lseek(fd, 0, SEEK_CUR) == 15,
          "writable: dup shares the file pointer");
    int fl = fd >= 0 ? fcntl(fd, F_GETFL) : -1;
    check(fl != -1 && (fl & O_ACCMODE) == O_RDWR && !(fl & O_APPEND), "writable: F_GETFL");
    (void)close(d);
    (void)close(fd);
    fd = open("/tmp/a", O_WRONLY | O_APPEND);
    check(fd >= 0 && write(fd, "more", 4) == 4 && stat("/tmp/a", &st) == 0 && st.st_size == 9007 &&
              lseek(fd, 0, SEEK_SET) == 0 && write(fd, "!", 1) == 1 && stat("/tmp/a", &st) == 0 && st.st_size == 9008,
          "writable: O_APPEND writes at the end, wherever the pointer is");
    check(fd >= 0 && fails((int)read(fd, q, 1), EBADF), "writable: a read on a descriptor open for writing (EBADF)");
    (void)close(fd);
    /* O_APPEND set and cleared on an open (io_set_all_openmodes), seen by
     * F_GETFL (io_get_openmodes) and through a dup (io_duplicate's port
     * shares the open: fcntl F_DUPFD is dup; the Hurd's own io_duplicate
     * below). */
    fd = open("/tmp/a", O_RDWR);
    fl = fd >= 0 ? fcntl(fd, F_GETFL) : -1;
    int set = fd >= 0 && fl != -1 && !(fl & O_APPEND) && fcntl(fd, F_SETFL, fl | O_APPEND) == 0;
    int fl2 = set ? fcntl(fd, F_GETFL) : -1;
    check(set && fl2 != -1 && (fl2 & O_APPEND) && (fl2 & O_ACCMODE) == O_RDWR && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "@", 1) == 1 && stat("/tmp/a", &st) == 0 && st.st_size == 9009,
          "writable: fcntl sets O_APPEND (io_set_all_openmodes), F_GETFL has it, the write appends");
    check(set && fcntl(fd, F_SETFL, fl) == 0 && !(fcntl(fd, F_GETFL) & O_APPEND) && lseek(fd, 0, SEEK_SET) == 0 &&
              write(fd, "#", 1) == 1 && stat("/tmp/a", &st) == 0 && st.st_size == 9009 && pread(fd, q, 1, 0) == 1 && q[0] == '#',
          "writable: and clears it: the write is at the pointer");
    file_t port = fd >= 0 ? getdport(fd) : MACH_PORT_NULL, twin = MACH_PORT_NULL;
    error_t derr = MACH_PORT_VALID(port) ? io_duplicate(port, &twin) : EINVAL;
    loff_t where = -1;
    int modes = 0;
    check(!derr && MACH_PORT_VALID(twin) && lseek(fd, 1234, SEEK_SET) == 1234 && io_seek(twin, 0, SEEK_CUR, &where) == 0 &&
              where == 1234 && io_get_openmodes(twin, &modes) == 0 && (modes & (O_READ | O_WRITE)) == (O_READ | O_WRITE),
          "writable: io_duplicate's port is the same open (its pointer, its modes)");
    if (MACH_PORT_VALID(twin)) {
        (void)mach_port_deallocate(mach_task_self(), twin);
    }
    if (MACH_PORT_VALID(port)) {
        (void)mach_port_deallocate(mach_task_self(), port);
    }
    (void)close(fd);
    fd = open("/tmp/a", O_RDONLY);
    check(fd >= 0 && fails((int)write(fd, "x", 1), EBADF) && fails(ftruncate(fd, 0), EBADF),
          "writable: a write on a descriptor open for reading (EBADF)");
    (void)close(fd);
    fd = open("/tmp/a", O_WRONLY | O_TRUNC);
    check(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == 0, "writable: O_TRUNC");
    (void)close(fd);
    check(chmod("/tmp/a", 0400) == 0 && stat("/tmp/a", &st) == 0 && (st.st_mode & 07777) == 0400 &&
              fails(open("/tmp/a", O_WRONLY), EACCES) && chmod("/tmp/a", 0600) == 0,
          "writable: chmod, and a mode that refuses the open (EACCES)");
    check(unlink("/tmp/a") == 0 && fails(stat("/tmp/a", &st), ENOENT), "writable: unlink");
    free(p);
    free(q);
}

static void stdio_file(void)
{
    char line[80];
    FILE *f = fopen("/tmp/s.txt", "w+");
    int ok = f != NULL;
    for (int i = 0; ok && i < 1000; i++) {
        ok = fprintf(f, "line %d of the file\n", i) > 0;
    }
    ok = ok && fflush(f) == 0 && fseek(f, 0, SEEK_SET) == 0;
    int lines = 0;
    while (ok && fgets(line, sizeof line, f) != NULL) {
        char want[80];
        (void)snprintf(want, sizeof want, "line %d of the file\n", lines);
        ok = strcmp(line, want) == 0;
        lines++;
    }
    check(ok && lines == 1000 && feof(f) && fclose(f) == 0, "stdio: 1000 lines written, flushed, read back");
    f = fopen("/tmp/s.txt", "a");
    ok = f != NULL && fputs("the last\n", f) >= 0 && fclose(f) == 0;
    f = ok ? fopen("/tmp/s.txt", "r") : NULL;
    ok = f != NULL && fseek(f, -9, SEEK_END) == 0 && fgets(line, sizeof line, f) != NULL && strcmp(line, "the last\n") == 0;
    check(ok && fclose(f) == 0 && remove("/tmp/s.txt") == 0, "stdio: append, seek from the end, remove");
}

/* The names in DIR, sorted, joined with spaces. */
static int names_of(const char *dir, char *out, size_t room)
{
    char name[32][64];
    int n = 0;
    DIR *d = opendir(dir);
    if (d == NULL) {
        return -1;
    }
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < 32) {
        (void)snprintf(name[n++], sizeof name[0], "%s%s", e->d_name, e->d_type == DT_DIR ? "/" : "");
    }
    if (closedir(d) != 0) {
        return -1;
    }
    for (int i = 0; i < n; i++) {
        for (int j = i + 1; j < n; j++) {
            if (strcmp(name[i], name[j]) > 0) {
                char t[64];
                strcpy(t, name[i]);
                strcpy(name[i], name[j]);
                strcpy(name[j], t);
            }
        }
    }
    out[0] = '\0';
    for (int i = 0; i < n; i++) {
        (void)snprintf(out + strlen(out), room - strlen(out), "%s%s", i != 0 ? " " : "", name[i]);
    }
    return n;
}

static int touch_file(const char *path, const char *text)
{
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC, 0644);
    int ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);
    return (fd < 0 || close(fd) == 0) && ok;
}

static int holds(const char *path, const char *text)
{
    char buf[64];
    int fd = open(path, O_RDONLY);
    ssize_t n = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
    if (fd >= 0) {
        (void)close(fd);
    }
    return n == (ssize_t)strlen(text) && memcmp(buf, text, (size_t)n) == 0;
}

static void directories(void)
{
    char got[512];
    struct stat st;
    int n = names_of("/", got, sizeof got);
    if (n != 7) {
        gt_say(got);
        gt_say("\n");
    }
    check(n == 8 && strcmp(got, "../ ./ big.bin bin/ data/ etc/ hello.txt tmp/") == 0, "directories: readdir of the root");
    /* A directory's atime: readdir moves it, but not through an open with
     * O_NOATIME (glibc's dirent/tst-fdopendir). */
    struct stat a0, a1, a2;
    int nfd = -1;
    DIR *nd = NULL;
    int at_ok = stat("/etc", &a0) == 0 && usleep(30000) == 0 && (nfd = open("/etc", O_RDONLY | O_DIRECTORY | O_NOATIME)) >= 0 &&
                (nd = fdopendir(nfd)) != NULL && readdir(nd) != NULL && stat("/etc", &a1) == 0 && closedir(nd) == 0 &&
                names_of("/etc", got, sizeof got) >= 3 && stat("/etc", &a2) == 0;
    check(at_ok && a1.st_atim.tv_sec == a0.st_atim.tv_sec && a1.st_atim.tv_nsec == a0.st_atim.tv_nsec &&
              (a2.st_atim.tv_sec > a0.st_atim.tv_sec ||
               (a2.st_atim.tv_sec == a0.st_atim.tv_sec && a2.st_atim.tv_nsec > a0.st_atim.tv_nsec)),
          "directories: readdir moves the atime, but not with O_NOATIME");
    check(mkdir("/tmp/d", 0755) == 0 && fails(mkdir("/tmp/d", 0755), EEXIST) && stat("/tmp/d", &st) == 0 &&
              S_ISDIR(st.st_mode) && st.st_nlink == 2,
          "directories: mkdir, and again (EEXIST)");
    check(touch_file("/tmp/d/one", "1") && touch_file("/tmp/d/two", "22") && mkdir("/tmp/d/sub", 0700) == 0 &&
              names_of("/tmp/d", got, sizeof got) == 5 && strcmp(got, "../ ./ one sub/ two") == 0 &&
              stat("/tmp/d", &st) == 0 && st.st_nlink == 3,
          "directories: files and a directory made in it, all read back");
    check(fails(rmdir("/tmp/d"), ENOTEMPTY) && fails(unlink("/tmp/d/sub"), EPERM) && fails(rmdir("/tmp/d/one"), ENOTDIR),
          "directories: rmdir of a full one, unlink of a directory, rmdir of a file");
    check(rename("/tmp/d/one", "/tmp/d/uno") == 0 && fails(stat("/tmp/d/one", &st), ENOENT) && holds("/tmp/d/uno", "1") &&
              rename("/tmp/d/uno", "/tmp/d/two") == 0 && holds("/tmp/d/two", "1") &&
              names_of("/tmp/d", got, sizeof got) == 4 && strcmp(got, "../ ./ sub/ two") == 0,
          "directories: rename, and onto another file");
    check(rename("/tmp/d/sub", "/tmp/moved") == 0 && stat("/tmp/moved", &st) == 0 && S_ISDIR(st.st_mode) &&
              stat("/tmp/moved/..", &st) == 0 && stat("/tmp", &st) == 0 && stat("/tmp/d", &st) == 0 && st.st_nlink == 2 &&
              fails(rename("/tmp/moved", "/tmp/moved/in"), EINVAL) && rename("/tmp/moved", "/tmp/d/sub") == 0,
          "directories: a directory renamed to another parent and back, not into itself");
    int fd = open("/tmp/d/two", O_RDWR);
    char c = 0;
    check(fd >= 0 && unlink("/tmp/d/two") == 0 && fails(stat("/tmp/d/two", &st), ENOENT) && fstat(fd, &st) == 0 &&
              st.st_nlink == 0 && read(fd, &c, 1) == 1 && c == '1' && write(fd, "more", 4) == 4 && close(fd) == 0,
          "directories: a file unlinked while open is still read and written");
    check(rmdir("/tmp/d/sub") == 0 && rmdir("/tmp/d") == 0 && fails(stat("/tmp/d", &st), ENOENT) &&
              names_of("/tmp", got, sizeof got) == 2,
          "directories: rmdir, /tmp empty again");
    /* st_gen: a name's second file isn't its first (the recovery record's
     * check, docs/client-recovery.md). */
    unsigned g1 = 0, g2 = 0;
    int ok = touch_file("/tmp/g", "a") && stat("/tmp/g", &st) == 0;
    g1 = st.st_gen;
    ino_t i1 = st.st_ino;
    ok = ok && unlink("/tmp/g") == 0 && touch_file("/tmp/g", "b") && stat("/tmp/g", &st) == 0;
    g2 = st.st_gen;
    check(ok && (st.st_ino != i1 || g2 != g1) && unlink("/tmp/g") == 0, "directories: st_gen tells a name's second file from its first");
}

static void errors(void)
{
    struct stat st;
    char longname[80];
    memset(longname, 'n', sizeof longname);
    memcpy(longname, "/tmp/", 5);
    longname[sizeof longname - 1] = '\0';
    check(fails(open("/nothing", O_RDONLY), ENOENT) && fails(open("/nothing/here", O_CREAT | O_WRONLY, 0600), ENOENT) &&
              fails(stat("/data/sub/none", &st), ENOENT),
          "errors: ENOENT");
    check(fails(open("/hello.txt/x", O_RDONLY), ENOTDIR) && fails(stat("/hello.txt/", &st), ENOTDIR) &&
              fails(open("/hello.txt", O_RDONLY | O_DIRECTORY), ENOTDIR) && fails(mkdir("/hello.txt/d", 0700), ENOTDIR),
          "errors: ENOTDIR");
    char c;
    int fd = open("/tmp", O_RDONLY);
    check(fails(open("/tmp", O_WRONLY), EISDIR) && fd >= 0 && fails((int)read(fd, &c, 1), EISDIR), "errors: EISDIR");
    (void)close(fd);
    check(fails(open(longname, O_CREAT | O_WRONLY, 0600), ENAMETOOLONG) && fails(mkdir(longname, 0700), ENAMETOOLONG),
          "errors: ENAMETOOLONG");
    check(fails(mkdir("/tmp", 0700), EEXIST) && fails(mkdir("/", 0700), EEXIST) && fails(rmdir("/nothing"), ENOENT) &&
              fails(unlink("/tmp/none"), ENOENT),
          "errors: EEXIST, and what isn't there to remove");
    check(mkdir("/tmp/ne", 0755) == 0 && mkdir("/tmp/ne/in", 0755) == 0 && fails(rmdir("/tmp/ne"), ENOTEMPTY) &&
              fails(rename("/tmp/ne/in", "/tmp/ne"), ENOTEMPTY) && rmdir("/tmp/ne/in") == 0 && rmdir("/tmp/ne") == 0,
          "errors: ENOTEMPTY");
    check(fails(open("/..", O_WRONLY), EISDIR) && stat("/../../tmp/../hello.txt", &st) == 0 && st.st_size == (off_t)strlen(HELLO) &&
              chdir("/tmp") == 0 && stat("../../../hello.txt", &st) == 0 && stat("../..", &st) == 0 && S_ISDIR(st.st_mode) &&
              chdir("/") == 0,
          "errors: .. never leaves the root");
}

static void pool(void)
{
    static char chunk[65536];
    memset(chunk, 'p', sizeof chunk);
    int fd = open("/tmp/fill", O_CREAT | O_RDWR, 0600);
    size_t wrote = 0;
    ssize_t n = 0;
    while (fd >= 0 && wrote < 64u * 1024u * 1024u && (n = write(fd, chunk, sizeof chunk)) > 0) {
        wrote += (size_t)n;
    }
    int e = errno;
    if (!(wrote == POOL_BYTES && n == -1 && e == ENOSPC)) {
        note("pool", (long)wrote, (long)n);
    }
    /* All of the pool (nothing else has a page of it now: every file made
     * above is gone, and the second client's, whose opens its death gave
     * back), then the write that found no room: -1, ENOSPC. */
    check(wrote == POOL_BYTES && n == -1 && e == ENOSPC, "pool: writes until ENOSPC, every page of the 4 MiB pool used");
    char c = 0;
    int other = open("/tmp/other", O_CREAT | O_RDWR, 0600);
    check(fd >= 0 && pread(fd, &c, 1, (off_t)wrote - 1) == 1 && c == 'p' && mkdir("/tmp/x", 0700) == 0 && other >= 0 &&
              fails((int)write(other, "x", 1), ENOSPC) && fails(ftruncate(other, 1), ENOSPC),
          "pool: the file is whole; a directory and an empty file (no page) are still made, a byte isn't (ENOSPC)");
    (void)rmdir("/tmp/x");
    check(fd >= 0 && ftruncate(fd, (off_t)POOL_BYTES - 4096) == 0 && write(other, "x", 1) == 1 &&
              fails((int)pwrite(other, "y", 1, 4096), ENOSPC),
          "pool: a page given back by ftruncate is a page to have");
    (void)close(fd);
    (void)close(other);
    check(unlink("/tmp/fill") == 0 && unlink("/tmp/other") == 0, "pool: unlink");
    /* The pages are back: all of it again, in a file that is then read. */
    fd = open("/tmp/again", O_CREAT | O_RDWR, 0600);
    wrote = 0;
    while (fd >= 0 && wrote < 64u * 1024u * 1024u && (n = write(fd, chunk, sizeof chunk)) > 0) {
        wrote += (size_t)n;
    }
    e = errno;
    check(wrote == POOL_BYTES && n == -1 && e == ENOSPC && close(fd) == 0 && unlink("/tmp/again") == 0,
          "pool: unlink gives the pages back (the whole pool again)");
}

/* More opens, one after another, than stubfs has at once: each close must
 * give its open back (the port's last sender gone: libports' no-senders
 * thread, which runs after the close returns, so an ENFILE is waited
 * out, and counted). */
static void opens(void)
{
    unsigned waited = 0, done = 0;
    for (unsigned i = 0; i < 2000u; i++) {
        int fd = open("/hello.txt", O_RDONLY);
        for (unsigned t = 0; fd == -1 && errno == ENFILE && t < 1000u; t++) {
            waited++;
            usleep(1000);
            fd = open("/hello.txt", O_RDONLY);
        }
        if (fd < 0 || close(fd) != 0) {
            break;
        }
        done++;
    }
    char line[120];
    (void)snprintf(line, sizeof line, "files: (2000 opens and closes: %u done, ENFILE waited out %u times)\n", done, waited);
    gt_say(line);
    check(done == 2000u, "opens: 2000 opens and closes, each close gives its open back");
    /* And at once: until there are no more (stubfs's own table, 256; or
     * before it the kernel's accounts of badged ports with senders, one a
     * port, JOIST_MAX_BADGE_ACCTS for the whole system: stubfs answers
     * ENFILE for either), an error and not a hang or a wrong answer; all
     * closed, as many again. */
    static int fds[400];
    unsigned count[2] = {0, 0};
    int e[2] = {0, 0};
    for (unsigned round = 0; round < 2u; round++) {
        unsigned got = 0;
        for (; got < 400u; got++) {
            fds[got] = open("/hello.txt", O_RDONLY);
            if (fds[got] < 0) {
                e[round] = errno;
                break;
            }
        }
        char c = 0;
        int served = got > 0 && pread(fds[got - 1u], &c, 1, 0) == 1 && c == 'H';
        for (unsigned i = 0; i < got; i++) {
            (void)close(fds[i]);
        }
        count[round] = served ? got : 0;
        /* The closes' no-senders must have been served before the next
         * round counts: an open that succeeds again says so. */
        for (unsigned t = 0; t < 2000u; t++) {
            int fd = open("/hello.txt", O_RDONLY);
            if (fd >= 0) {
                (void)close(fd);
                break;
            }
            usleep(1000);
        }
        usleep(20000);
    }
    (void)snprintf(line, sizeof line, "files: (opens at once: %u, then errno %d; again: %u, then errno %d; ENFILE is %d)\n", count[0],
                   e[0], count[1], e[1], ENFILE);
    gt_say(line);
    check(count[0] >= 16u && count[0] < 400u && e[0] == ENFILE, "opens: at once until ENFILE, the last one still served");
    check(count[1] + 2u >= count[0] && count[1] <= count[0] + 2u && e[1] == ENFILE, "opens: all closed, as many again");
}

/* Joist's cap_read (call 24, docs/abi.md): what the kernel says of the
 * capability a port name is: for an endpoint's, the endpoint's identity
 * (0033) and the badge. Two capabilities are one port exactly when both
 * agree: the kernel's word, beside the names' own. */
static int cap_ident(mach_port_t name, uint64_t *ident, uint64_t *badge)
{
    register uint64_t r10 __asm__("r10") = 0;
    register uint64_t r8 __asm__("r8") = 0;
    register uint64_t r9 __asm__("r9") = 0;
    uint64_t rax = 24, rdi = name, rsi = 0, rdx = 0;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+D"(rdi), "+S"(rsi), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9)
                     :
                     : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
    *ident = r10;
    *badge = r8;
    return rax == 0 && (rdx & 0xffu) == 1u && r10 != 0;
}

static int same_port(mach_port_t a, mach_port_t b)
{
    uint64_t ia, ba, ib, bb;
    return cap_ident(a, &ia, &ba) && cap_ident(b, &ib, &bb) && ia == ib && ba == bb;
}

/* io_identity: which file an open is of. Two rights to one port have one
 * name, on Mach and on Joist since step 4, part 2 (joist-names.c); the
 * kernel (cap_read) says the same. */
static void identity(void)
{
    struct stat st;
    int a = open("/hello.txt", O_RDONLY), b = open("/hello.txt", O_RDONLY), c = open("/etc/hostname", O_RDONLY);
    int d = open("/", O_RDONLY);
    file_t pa = a >= 0 ? getdport(a) : MACH_PORT_NULL, pb = b >= 0 ? getdport(b) : MACH_PORT_NULL;
    file_t pc = c >= 0 ? getdport(c) : MACH_PORT_NULL, pd = d >= 0 ? getdport(d) : MACH_PORT_NULL;
    mach_port_t ia = MACH_PORT_NULL, ib = MACH_PORT_NULL, ic = MACH_PORT_NULL, id = MACH_PORT_NULL;
    mach_port_t fa = MACH_PORT_NULL, fb = MACH_PORT_NULL, fc = MACH_PORT_NULL, fd = MACH_PORT_NULL;
    ino_t na = 0, nb = 0, nc = 0, nd = 0;
    error_t e1 = io_identity(pa, &ia, &fa, &na), e2 = io_identity(pb, &ib, &fb, &nb);
    error_t e3 = io_identity(pc, &ic, &fc, &nc), e4 = io_identity(pd, &id, &fd, &nd);
    if (e1 || e2 || e3 || e4) {
        note("io_identity", (long)e1, (long)e3);
    }
    mach_port_urefs_t irefs = 0, frefs = 0;
    (void)mach_port_get_refs(mach_task_self(), ia, MACH_PORT_RIGHT_SEND, &irefs);
    (void)mach_port_get_refs(mach_task_self(), fa, MACH_PORT_RIGHT_SEND, &frefs);
    check(!e1 && !e2 && MACH_PORT_VALID(ia) && ia == ib && same_port(ia, ib) && irefs == 2u && na == nb &&
              fstat(a, &st) == 0 && st.st_ino == na,
          "identity: two opens of a file have one identity port, one name with two references, and number (st_ino)");
    check(!e3 && !e4 && MACH_PORT_VALID(ic) && ic != ia && !same_port(ic, ia) && nc != na && id != ia && id != ic &&
              !same_port(id, ia) && !same_port(id, ic) && MACH_PORT_VALID(fa) && fa == fb && fa == fc && fa == fd &&
              frefs == 4u && same_port(fa, fd) && fa != ia && !same_port(fa, ia) && ia != pa && pa != pb &&
              !same_port(pa, pb),
          "identity: another file's is another; the filesystem's is one name; neither is an open's port");
    char iline[160];
    (void)snprintf(iline, sizeof iline, "files: (the one identity port: names %u and %u, %u references; the filesystem's: %u, %u)\n",
                   (unsigned)ia, (unsigned)ib, (unsigned)irefs, (unsigned)fa, (unsigned)frefs);
    gt_say(iline);
    mach_port_t all[] = {ia, ib, ic, id, fa, fb, fc, fd, pa, pb, pc, pd};
    for (unsigned i = 0; i < sizeof all / sizeof all[0]; i++) {
        if (MACH_PORT_VALID(all[i])) {
            (void)mach_port_deallocate(mach_task_self(), all[i]);
        }
    }
    (void)close(a);
    (void)close(b);
    (void)close(c);
    (void)close(d);
}

/* 15. One name per port (step 4, part 2). A server thread of the
 * program's own, on a port of its own: it records what a request brought
 * (its name, type and send references there and then, the right kept), or
 * answers with a copy of a send right the program has, or with nothing. */
#define NM_RECORD 1u
#define NM_GIVE   2u
#define NM_NONE   3u
static mach_port_t nm_port;
static volatile struct {
    uint32_t ncaps;
    mach_port_t cap;
    mach_port_type_t type;
    mach_port_urefs_t refs;
} nm_rec;

static void *nm_server(void *arg)
{
    (void)arg;
    static uint64_t inbuf[JOIST_MIG_BUF_WORDS], outbuf[4];
    struct joist_mig_msg in, out;
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.buf = inbuf;
    out.buf = outbuf;
    int answer = 0;
    for (;;) {
        int e = answer ? __joist_mig_reply_receive(&out, nm_port, &in, UINT64_MAX) : __joist_mig_receive(nm_port, &in, UINT64_MAX);
        answer = e == 0;
        if (e != 0) {
            continue;
        }
        memset(&out, 0, sizeof out);
        out.buf = outbuf;
        if ((uint32_t)in.r[0] == NM_RECORD) {
            mach_port_type_t type = 0;
            mach_port_urefs_t refs = 0;
            if (in.ncaps > 0) {
                (void)mach_port_type(mach_task_self(), in.cap[0], &type);
                (void)mach_port_get_refs(mach_task_self(), in.cap[0], MACH_PORT_RIGHT_SEND, &refs);
            }
            nm_rec.ncaps = in.ncaps;
            nm_rec.cap = in.ncaps > 0 ? in.cap[0] : MACH_PORT_NULL;
            nm_rec.type = type;
            nm_rec.refs = refs;
        } else if ((uint32_t)in.r[0] == NM_GIVE) {
            out.ncaps = 1;
            out.cap[0] = (uint32_t)in.r[1];
            out.disp[0] = MACH_MSG_TYPE_COPY_SEND;
        }
    }
    return NULL;
}

/* The server started (once): 0, or -1. */
static int nm_start(void)
{
    if (nm_port != MACH_PORT_NULL) {
        return 0;
    }
    mach_port_t p = MACH_PORT_NULL;
    if (mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p) != 0 ||
        mach_port_insert_right(mach_task_self(), p, p, MACH_MSG_TYPE_MAKE_SEND) != 0) {
        return -1;
    }
    nm_port = p;
    pthread_t th;
    return pthread_create(&th, NULL, nm_server, NULL) == 0 ? 0 : -1;
}

/* A Call to the server: WHAT, ARG, and RIGHT (if not null) with DISP; the
 * right its answer brought in *BACK (if not NULL). 0, or the Mach error. */
static int nm_call(uint32_t what, uint64_t arg, mach_port_t right, int disp, mach_port_t *back)
{
    static uint64_t words[JOIST_MIG_BUF_WORDS];
    struct joist_mig_msg m;
    memset(&m, 0, sizeof m);
    m.r[0] = what;
    m.r[1] = arg;
    m.buf = words;
    if (right != MACH_PORT_NULL) {
        m.ncaps = 1;
        m.cap[0] = right;
        m.disp[0] = (uint8_t)disp;
    }
    int e = __joist_mig_call(nm_port, &m);
    if (back != NULL) {
        *back = e == 0 && m.ncaps > 0 ? m.cap[0] : MACH_PORT_NULL;
    }
    return e;
}

/* The task's port names: how many there are, and their user references
 * (send and dead-name) in all. Every name the table can hold is asked for
 * (joist-names.h's JN_NAMES; mach_port_type and mach_port_get_refs are
 * the table's own, no call to the kernel). */
static void port_census(unsigned *count, unsigned long *refs)
{
    mach_port_t task = mach_task_self();
    *count = 0;
    *refs = 0;
    for (mach_port_t n = 1; n < 64u * 128u; n++) {
        mach_port_type_t type = 0;
        if (mach_port_type(task, n, &type) != KERN_SUCCESS) {
            continue;
        }
        mach_port_urefs_t r = 0;
        ++*count;
        if (mach_port_get_refs(task, n, MACH_PORT_RIGHT_SEND, &r) == KERN_SUCCESS) {
            *refs += r;
        }
        r = 0;
        if (mach_port_get_refs(task, n, MACH_PORT_RIGHT_DEAD_NAME, &r) == KERN_SUCCESS) {
            *refs += r;
        }
    }
}

static void names(void)
{
    mach_port_t task = mach_task_self();
    char line[200];
    int started = nm_start() == 0;
    check(started, "names: a server thread of the program's own, on a port of its own");
    if (!started) {
        return;
    }
    /* A send right (to an open of stubfs's) sent to oneself, twice. */
    int fd = open("/hello.txt", O_RDONLY);
    file_t s = fd >= 0 ? getdport(fd) : MACH_PORT_NULL;
    mach_port_urefs_t r0 = 0, r1 = 0;
    (void)mach_port_get_refs(task, s, MACH_PORT_RIGHT_SEND, &r0);
    int e1 = nm_call(NM_RECORD, 0, s, MACH_MSG_TYPE_COPY_SEND, NULL);
    mach_port_t c1 = nm_rec.cap;
    int e2 = nm_call(NM_RECORD, 0, s, MACH_MSG_TYPE_COPY_SEND, NULL);
    mach_port_t c2 = nm_rec.cap;
    (void)mach_port_get_refs(task, s, MACH_PORT_RIGHT_SEND, &r1);
    (void)snprintf(line, sizeof line, "files: (names: a send right %u sent to itself twice: arrived as %u and %u; references %u, then %u)\n",
                   (unsigned)s, (unsigned)c1, (unsigned)c2, (unsigned)r0, (unsigned)r1);
    gt_say(line);
    check(MACH_PORT_VALID(s) && e1 == 0 && e2 == 0 && c1 == s && c2 == s && r1 == r0 + 2u,
          "names: a send right sent to oneself twice is one name with two references more");
    if (r1 == r0 + 2u) {
        (void)mach_port_mod_refs(task, s, MACH_PORT_RIGHT_SEND, -2);
    }
    (void)mach_port_deallocate(task, s);
    (void)close(fd);
    /* A receive right's own port (MAKE_SEND: it has no send right), twice. */
    mach_port_t r = MACH_PORT_NULL;
    mach_port_type_t type = 0, t1 = 0;
    mach_port_urefs_t refs = 0, f1 = 0;
    (void)mach_port_allocate(task, MACH_PORT_RIGHT_RECEIVE, &r);
    e1 = nm_call(NM_RECORD, 0, r, MACH_MSG_TYPE_MAKE_SEND, NULL);
    c1 = nm_rec.cap;
    t1 = nm_rec.type;
    f1 = nm_rec.refs;
    e2 = nm_call(NM_RECORD, 0, r, MACH_MSG_TYPE_MAKE_SEND, NULL);
    c2 = nm_rec.cap;
    (void)mach_port_type(task, r, &type);
    (void)mach_port_get_refs(task, r, MACH_PORT_RIGHT_SEND, &refs);
    (void)snprintf(line, sizeof line, "files: (names: a receive right %u's port sent to itself twice: arrived as %u and %u; %u, then %u references)\n",
                   (unsigned)r, (unsigned)c1, (unsigned)c2, (unsigned)f1, (unsigned)refs);
    gt_say(line);
    check(MACH_PORT_VALID(r) && e1 == 0 && e2 == 0 && c1 == r && c2 == r && f1 == 1u && refs == 2u &&
              t1 == (MACH_PORT_TYPE_SEND | MACH_PORT_TYPE_RECEIVE) && type == (MACH_PORT_TYPE_SEND | MACH_PORT_TYPE_RECEIVE),
          "names: a receive right's own port arriving gets the receive right's name, a send reference each time");
    (void)mach_port_destroy(task, r);
    /* The server's own port, sent to it. */
    (void)mach_port_get_refs(task, nm_port, MACH_PORT_RIGHT_SEND, &r0);
    e1 = nm_call(NM_RECORD, 0, nm_port, MACH_MSG_TYPE_MAKE_SEND, NULL);
    c1 = nm_rec.cap;
    (void)mach_port_get_refs(task, nm_port, MACH_PORT_RIGHT_SEND, &r1);
    check(e1 == 0 && c1 == nm_port && r1 == r0 + 1u, "names: a server's own port in its request: its receive right's name");
    if (r1 == r0 + 1u) {
        (void)mach_port_deallocate(task, nm_port);
    }
    /* mach_port_insert_right to a name other than the port's. */
    mach_port_t dn = MACH_PORT_NULL;
    int freed = mach_port_allocate(task, MACH_PORT_RIGHT_DEAD_NAME, &dn) == 0 && mach_port_deallocate(task, dn) == 0;
    kern_return_t k1 = freed ? mach_port_insert_right(task, dn, nm_port, MACH_MSG_TYPE_COPY_SEND) : KERN_FAILURE;
    kern_return_t k2 = mach_port_insert_right(task, nm_port, nm_port, MACH_MSG_TYPE_COPY_SEND);
    (void)mach_port_get_refs(task, nm_port, MACH_PORT_RIGHT_SEND, &r1);
    check(k1 == KERN_RIGHT_EXISTS && k2 == KERN_SUCCESS && r1 == r0 + 1u,
          "names: insert_right of a port under another name KERN_RIGHT_EXISTS; under its own, one more reference");
    if (k2 == KERN_SUCCESS) {
        (void)mach_port_deallocate(task, nm_port);
    }
    /* getcwd: at the root, in a directory, after chdir. */
    char cwd[64];
    char *g1 = chdir("/") == 0 ? getcwd(cwd, sizeof cwd) : NULL;
    check(g1 != NULL && strcmp(g1, "/") == 0, "names: getcwd at the root");
    /* At the root with a buffer too small for "/" and its NUL: ERANGE,
     * and no byte written before the buffer (glibc's Hurd getcwd.c wrote
     * the "/" there and succeeded; sysdeps/joist/getcwd.c checks the
     * size). A size of 2 is enough. The size and the null pointer through
     * volatiles: the compiler knows getcwd's contract. */
    char small[8];
    memset(small, 0x55, sizeof small);
    char *volatile nobuf = NULL;
    volatile size_t one = 1, two = 2;
    errno = 0;
    char *s1 = getcwd(nobuf, one);
    int ge1 = errno;
    errno = 0;
    char *s2 = getcwd(small + 4, one);
    int ge2 = errno;
    int kept = small[0] == 0x55 && small[1] == 0x55 && small[2] == 0x55 && small[3] == 0x55 && small[5] == 0x55 &&
               small[6] == 0x55 && small[7] == 0x55;
    char *s3 = getcwd(small + 4, two);
    int ok6 = s1 == NULL && ge1 == ERANGE && s2 == NULL && ge2 == ERANGE && kept;
    int ok7 = s3 == small + 4 && small[4] == '/' && small[5] == '\0' && small[3] == 0x55 && small[6] == 0x55;
    check(ok6 && ok7, "names: getcwd at the root with a size of 1 ERANGE (no buffer, and a buffer: nothing written before it); with 2 it fits");
    if (!ok6 || !ok7) {
        note("getcwd at the root, sizes 1 and 2", (long)ge1 << 16 | (long)ge2 << 8 | (long)(s1 != NULL) << 2 | (long)(s2 != NULL) << 1 | kept, ok7);
    }
    char *g2 = chdir("/data/sub") == 0 ? getcwd(cwd, sizeof cwd) : NULL;
    int ok2 = g2 != NULL && strcmp(g2, "/data/sub") == 0;
    /* Failing calls off the root leak nothing (sysdeps/joist/getcwd.c's
     * second and third changes; glibc's own returned ERANGE from inside
     * its loop with every port it held, and freed an array it had
     * allocated only when the size given was 0). In /data/sub,
     * getcwd (NULL, n) allocates n bytes; with 4 "sub" doesn't fit (the
     * first turn of the loop), with 6 "data" doesn't (the second). One of
     * each first, so that what a first call leaves for good (malloc's
     * cache of freed blocks) is there before the count; then 300 more:
     * the port names, their references and the heap in use as they were.
     * With 10 it fits, to the byte. */
    volatile size_t four = 4, six = 6, ten = 10;
    char *w1 = getcwd(nobuf, four), *w2 = getcwd(nobuf, six);
    unsigned pn0 = 0, pn1 = 0;
    unsigned long pr0 = 0, pr1 = 0;
    port_census(&pn0, &pr0);
    size_t heap0 = mallinfo2().uordblks;
    int allfail = g2 != NULL && w1 == NULL && w2 == NULL;
    for (int i = 0; i < 300; i++) {
        errno = 0;
        char *lf = getcwd(nobuf, i % 2 != 0 ? four : six);
        if (lf != NULL || errno != ERANGE) {
            allfail = 0;
            free(lf);
        }
    }
    size_t heap1 = mallinfo2().uordblks;
    port_census(&pn1, &pr1);
    char *fits = getcwd(nobuf, ten);
    int okfit = fits != NULL && strcmp(fits, "/data/sub") == 0;
    free(fits);
    (void)snprintf(line, sizeof line,
                   "files: (names: 300 failing getcwd: port names %u, then %u; their references %lu, then %lu; the heap in use %lu, then %lu bytes)\n",
                   pn0, pn1, pr0, pr1, (unsigned long)heap0, (unsigned long)heap1);
    gt_say(line);
    check(allfail && okfit && pn0 != 0 && pn1 == pn0 && pr1 == pr0,
          "names: 300 failing getcwd (NULL, n) off the root, each ERANGE, leave the port names and their references as they were");
    check(allfail && heap1 == heap0, "names: and the heap in use as it was (the array given back each time)");
    /* The directory's own io_identity failing, after the root's worked
     * (sysdeps/joist/getcwd.c's fourth change, Phase 7 step 5: glibc's own
     * returned with the array it had allocated): the walk asked of a null
     * port, with no buffer, size 0 and size 64. One of each first, as
     * above; then 300: errno the failure's each time (the send to a null
     * port: EIO, __hurd_fail's on Joist since Phase 7 step 9; EIEIO
     * before), the port names, their references and the heap in use
     * as they were. */
    {
        extern char *_hurd_canonicalize_directory_name_internal(file_t thisdir, char *buf, size_t size);
        volatile size_t zero = 0, some = 64;
        volatile mach_port_t nodir = MACH_PORT_NULL;
        errno = 0;
        char *n1 = _hurd_canonicalize_directory_name_internal(nodir, nobuf, zero);
        int ne = errno;
        char *n2 = _hurd_canonicalize_directory_name_internal(nodir, nobuf, some);
        int nfail = n1 == NULL && n2 == NULL;
        unsigned qn0 = 0, qn1 = 0;
        unsigned long qr0 = 0, qr1 = 0;
        port_census(&qn0, &qr0);
        size_t qh0 = mallinfo2().uordblks;
        for (int i = 0; i < 300; i++) {
            errno = 0;
            char *lf = _hurd_canonicalize_directory_name_internal(nodir, nobuf, i % 2 != 0 ? zero : some);
            if (lf != NULL || errno != EIO) {
                nfail = 0;
                free(lf);
            }
        }
        size_t qh1 = mallinfo2().uordblks;
        port_census(&qn1, &qr1);
        (void)snprintf(line, sizeof line,
                       "files: (names: 300 getcwd walks from a null port: errno %d; port names %u, then %u; their references %lu, then %lu; the heap in use %lu, then %lu bytes)\n",
                       ne, qn0, qn1, qr0, qr1, (unsigned long)qh0, (unsigned long)qh1);
        gt_say(line);
        check(nfail && ne == EIO && qn0 != 0 && qn1 == qn0 && qr1 == qr0 && qh1 == qh0,
              "names: 300 getcwd walks whose directory's io_identity fails (a null port), each EIO, leave the port names, their references and the heap in use as they were");
    }
    char *g3 = chdir("..") == 0 ? getcwd(cwd, sizeof cwd) : NULL;
    int ok3 = g3 != NULL && strcmp(g3, "/data") == 0;
    char *g4 = mkdir("/tmp/cwd", 0755) == 0 && chdir("/tmp/cwd") == 0 ? getcwd(cwd, sizeof cwd) : NULL;
    int ok4 = g4 != NULL && strcmp(g4, "/tmp/cwd") == 0;
    char *g5 = chdir("/") == 0 && rmdir("/tmp/cwd") == 0 ? getcwd(cwd, sizeof cwd) : NULL;
    int ok5 = g5 != NULL && strcmp(g5, "/") == 0;
    check(ok2, "names: getcwd in a directory (/data/sub)");
    check(ok3 && ok4 && ok5, "names: getcwd after chdir (to .., to a directory made, back to the root)");
    if (!ok2 || !ok3 || !ok4 || !ok5) {
        note("getcwd", (long)ok2 << 2 | (long)ok3 << 1 | ok4, ok5);
    }
    /* dir_rename: its new directory is the server's own port, which it
     * finds by name (libports), and gives up after (as libdiskfs does). */
    int made = mkdir("/tmp/ra", 0755) == 0 && mkdir("/tmp/rb", 0755) == 0;
    int f = made ? open("/tmp/ra/f", O_CREAT | O_EXCL | O_WRONLY, 0644) : -1;
    int w = f >= 0 && write(f, "rn", 2) == 2 && close(f) == 0;
    int mv1 = w && rename("/tmp/ra/f", "/tmp/rb/g") == 0;
    int mv2 = mv1 && rename("/tmp/rb/g", "/rn-at-root") == 0;
    check(mv1 && mv2 && holds("/rn-at-root", "rn") && unlink("/rn-at-root") == 0 && rmdir("/tmp/ra") == 0 && rmdir("/tmp/rb") == 0,
          "names: dir_rename into another directory and into the root (stubfs finds its own port by its name)");
}

/* mmap of stubfs's files: io_map's capabilities, the pages through
 * libpager and mm (0033). */
#define PG 4096u
#define M_BYTES (3u * PG + 100u)
static void mapped(void)
{
    /* The archive's file, private: its bytes; a write stays this
     * mapping's. */
    int fd = open("/data/pattern.bin", O_RDONLY);
    unsigned char *p = fd >= 0 ? mmap(NULL, PATTERN_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (p == MAP_FAILED) {
        note("mmap (private, the archive's)", (long)fd, 0);
    }
    size_t tail = (PATTERN_BYTES + PG - 1u) / PG * PG - PATTERN_BYTES;
    int zeros = p != MAP_FAILED;
    for (size_t i = 0; zeros && i < tail; i++) {
        zeros = p[PATTERN_BYTES + i] == 0;
    }
    check(p != MAP_FAILED && pattern_ok(p, 0, PATTERN_BYTES) && zeros,
          "mmap: the archive's file private: every byte, zeros after its end in the last page");
    unsigned char one = 0;
    if (p != MAP_FAILED) {
        p[5] ^= 0xffu;
        p[200000] ^= 0xffu;
    }
    check(p != MAP_FAILED && pread(fd, &one, 1, 5) == 1 && one == pattern_byte(5) && p[5] == (unsigned char)(pattern_byte(5) ^ 0xffu) &&
              msync(p, PATTERN_BYTES, MS_SYNC) == 0 && pread(fd, &one, 1, 200000) == 1 && one == pattern_byte(200000),
          "mmap: a write to the private mapping stays private (the file as it was, after msync too)");
    unsigned char *p2 = fd >= 0 ? mmap(NULL, 2u * PG, PROT_READ, MAP_SHARED, fd, 10 * PG) : MAP_FAILED;
    check(p2 != MAP_FAILED && pattern_ok(p2, 10u * PG, 2u * PG), "mmap: a second mapping, shared, read-only, at an offset");
    void *bad = fd >= 0 ? mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : NULL;
    int e = errno;
    check(bad == MAP_FAILED && e == EACCES, "mmap: a shared writable mapping of a file open for reading: EACCES");
    if (p != MAP_FAILED) {
        (void)munmap(p, PATTERN_BYTES);
    }
    if (p2 != MAP_FAILED) {
        (void)munmap(p2, 2u * PG);
    }
    (void)close(fd);

    /* A writable file, shared. */
    static unsigned char buf[M_BYTES], back[M_BYTES];
    for (size_t i = 0; i < M_BYTES; i++) {
        buf[i] = pattern_byte(i + 99u);
    }
    fd = open("/tmp/m", O_CREAT | O_EXCL | O_RDWR, 0644);
    int made = fd >= 0 && write(fd, buf, M_BYTES) == (ssize_t)M_BYTES;
    unsigned char *s = made ? mmap(NULL, M_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0) : MAP_FAILED;
    if (s == MAP_FAILED) {
        note("mmap (shared, a writable file)", (long)fd, made);
    }
    check(s != MAP_FAILED && memcmp(s, buf, M_BYTES) == 0, "mmap: a writable file shared: what was written (pager_read_page)");
    if (s != MAP_FAILED) {
        s[10] = 'S';
        s[PG + 7u] = 'T';
        s[3u * PG + 99u] = 'L'; /* its last byte */
    }
    int synced = s != MAP_FAILED && msync(s, M_BYTES, MS_SYNC) == 0;
    int fd2 = open("/tmp/m", O_RDONLY);
    struct stat st;
    check(synced && fd2 >= 0 && pread(fd2, back, M_BYTES, 0) == (ssize_t)M_BYTES && back[10] == 'S' && back[PG + 7u] == 'T' &&
              back[3u * PG + 99u] == 'L' && back[11] == buf[11] && back[2u * PG] == buf[2u * PG] && fstat(fd2, &st) == 0 &&
              st.st_size == (off_t)M_BYTES,
          "mmap: written through the shared mapping and msync'ed: read sees it (pager_write_page), the size unchanged");
    /* Before any msync: read asks mm for the mapping's dirty pages. */
    if (s != MAP_FAILED) {
        s[2u * PG + 20u] = 'U';
    }
    check(s != MAP_FAILED && pread(fd2, &one, 1, 2u * PG + 20u) == 1 && one == 'U',
          "mmap: a shared write is read at once (no msync: stubfs has mm write it back)");
    /* write is seen by the mapping, on a page it has and one it hasn't. */
    check(s != MAP_FAILED && pwrite(fd, "W", 1, 30) == 1 && s[30] == 'W' && s[10] == 'S' && pwrite(fd, "X", 1, 2u * PG + 21u) == 1 &&
              s[2u * PG + 21u] == 'X' && s[2u * PG + 20u] == 'U',
          "mmap: a write is seen through the mapping (the pages mm had dropped), earlier shared writes kept");
    /* A private mapping of it: the file's bytes; its writes its own. */
    unsigned char *q = fd >= 0 ? mmap(NULL, M_BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    if (q != MAP_FAILED) {
        q[40] = 'P';
    }
    check(q != MAP_FAILED && q[10] == 'S' && q[30] == 'W' && q[PG + 7u] == 'T' && s != MAP_FAILED && s[40] == buf[40] &&
              msync(q, M_BYTES, MS_SYNC) == 0 && pread(fd2, &one, 1, 40) == 1 && one == buf[40],
          "mmap: a private mapping of it has the shared writes; its own write stays private");
    /* The mapping outlives its descriptor. */
    int closed = fd >= 0 && close(fd) == 0;
    if (s != MAP_FAILED) {
        s[50] = 'C';
    }
    check(closed && s != MAP_FAILED && msync(s, M_BYTES, MS_SYNC) == 0 && pread(fd2, &one, 1, 50) == 1 && one == 'C',
          "mmap: the mapping outlives its descriptor (written and msync'ed after close)");
    if (q != MAP_FAILED) {
        (void)munmap(q, M_BYTES);
    }
    /* The size changed under the mapping: cut to a page and a bit, then
     * grown again: what was cut off reads as zeros, in the file and
     * through the mapping (not the bytes mm had). */
    fd = open("/tmp/m", O_RDWR);
    int cut = fd >= 0 && ftruncate(fd, PG + 5u) == 0 && fstat(fd, &st) == 0 && st.st_size == (off_t)(PG + 5u);
    int grown = cut && ftruncate(fd, M_BYTES) == 0;
    check(grown && s != MAP_FAILED && s[10] == 'S' && s[PG + 4u] == buf[PG + 4u] && s[PG + 7u] == 0 && s[2u * PG + 20u] == 0 &&
              s[3u * PG + 99u] == 0 && pread(fd, &one, 1, PG + 7u) == 1 && one == 0,
          "mmap: cut by ftruncate and grown again: zeros where it was cut, through the mapping too");
    if (s != MAP_FAILED) {
        s[3u * PG + 1u] = 'Z';
    }
    check(grown && s != MAP_FAILED && munmap(s, M_BYTES) == 0 && pread(fd, &one, 1, 3u * PG + 1u) == 1 && one == 'Z',
          "mmap: a shared write is in the file after munmap");
    /* A shared mapping made to read, of a file open to read and write:
     * mprotect may make it writable (POSIX: the protection the file's open
     * mode allows), and the write is the file's; of a file open to read
     * alone it may not (Phase 7 step 9: the exit program's find). */
    unsigned char *ro = fd >= 0 ? mmap(NULL, PG, PROT_READ, MAP_SHARED, fd, 0) : MAP_FAILED;
    int opened = ro != MAP_FAILED && ro[10] == 'S' && mprotect(ro, PG, PROT_READ | PROT_WRITE) == 0;
    if (opened) {
        ro[60] = 'M';
    } else {
        note("mprotect (a shared mapping made to read, the file open to write)", ro != MAP_FAILED, errno);
    }
    check(opened && msync(ro, PG, MS_SYNC) == 0 && pread(fd2, &one, 1, 60) == 1 && one == 'M' &&
              mprotect(ro, PG, PROT_READ) == 0 && ro[60] == 'M' && munmap(ro, PG) == 0,
          "mmap: a shared mapping made to read, its file open to write: mprotect opens it, the write is the file's");
    ro = fd2 >= 0 ? mmap(NULL, PG, PROT_READ, MAP_SHARED, fd2, 0) : MAP_FAILED;
    errno = 0;
    int refused = ro != MAP_FAILED && mprotect(ro, PG, PROT_READ | PROT_WRITE) == -1;
    e = errno;
    if (!refused || e != EACCES) {
        note("mprotect (a shared mapping of a file open to read)", refused, e);
    }
    check(refused && e == EACCES && ro[60] == 'M' && munmap(ro, PG) == 0,
          "mmap: a shared mapping of a file open to read: mprotect to write is refused (EACCES)");
    /* What can't be mapped. */
    int dir = open("/tmp", O_RDONLY);
    bad = dir >= 0 ? mmap(NULL, PG, PROT_READ, MAP_PRIVATE, dir, 0) : NULL;
    check(bad == MAP_FAILED, "mmap: a directory isn't mapped");
    (void)close(dir);
    (void)close(fd);
    (void)close(fd2);
    check(unlink("/tmp/m") == 0, "mmap: unlink");
}

/* A message of Joist's own to the bootstrap port: its answer's first
 * word, or -1. */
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

/* The second client's count of its rounds (it writes it each round). */
static long victim_count(void)
{
    uint64_t v = 0;
    int fd = open("/tmp/victim.count", O_RDONLY);
    ssize_t n = fd >= 0 ? pread(fd, &v, sizeof v, 0) : -1;
    if (fd >= 0) {
        (void)close(fd);
    }
    return n == (ssize_t)sizeof v ? (long)v : -1;
}

/* The second client (glibcroot's GT_FS_VICTIM): at work on stubfs while
 * this program is served, destroyed wherever it is, and stubfs serves
 * on. */
static void victim(void)
{
    struct stat st;
    long c0 = -1;
    for (unsigned t = 0; t < 20000u && (c0 = victim_count()) < 3; t++) {
        usleep(1000);
    }
    check(c0 >= 3, "victim: the second client is at work on stubfs");
    /* Both served: this program's calls answered while its count goes
     * up. */
    long c1 = c0;
    unsigned mine = 0;
    for (unsigned t = 0; t < 20000u && c1 < c0 + 5; t++) {
        mine += stat("/hello.txt", &st) == 0 && holds("/etc/hostname", "joist\n");
        c1 = victim_count();
    }
    check(c1 >= c0 + 5 && mine > 0, "victim: both clients served, turn and turn about");
    /* Destroyed inside a request (the design's item 7: "killed
     * mid-request"): the root destroys it only when it finds it in a Call
     * that its server has received and not yet answered (it does little
     * else: a 300 000-byte read, a 64 KiB write and read, a count, round
     * after round), and answers 2 when it isn't; asked again, a little
     * later each time. (After 5000 askings, wherever it is: the check
     * below then fails.) */
    long r = 2;
    unsigned asked = 0;
    while (r == 2 && asked < 5000u) {
        r = boot_ask(GT_BOOT_KILL, 1);
        asked++;
        if (r == 2) {
            usleep(100u + 37u * (asked % 64u));
        }
    }
    int mid = r == 0;
    if (r == 2) {
        r = boot_ask(GT_BOOT_KILL, 0);
    }
    long c2 = victim_count();
    usleep(100000);
    long c3 = victim_count();
    char line[160];
    (void)snprintf(line, sizeof line,
                   "files: (the second client's rounds: %ld, %ld, at its end %ld, 100 ms later %ld; the root asked %u times)\n", c0,
                   c1, c2, c3, asked);
    gt_say(line);
    check(r == 0, "victim: the root destroyed the second client");
    check(mid, "victim: destroyed inside a request (its Call received, not yet answered)");
    check(c2 >= c1 && c3 == c2, "victim: it has stopped");
    int fd = open("/data/pattern.bin", O_RDONLY);
    static unsigned char buf[70000];
    check(fd >= 0 && pread(fd, buf, sizeof buf, 1000) == (ssize_t)sizeof buf && pattern_ok(buf, 1000, sizeof buf) && close(fd) == 0 &&
              touch_file("/tmp/after", "served") && holds("/tmp/after", "served") && unlink("/tmp/after") == 0,
          "victim: stubfs serves on (a read, a file made, written, read, removed)");
    check(stat("/tmp/victim.data", &st) == 0 && st.st_size == 65536 && unlink("/tmp/victim.data") == 0 &&
              unlink("/tmp/victim.count") == 0,
          "victim: its files are whole, and removed");
}

/* "glibctest filesvictim": the second client. Never returns but to say
 * what went wrong. */
static int victim_run(void)
{
    static unsigned char chunk[65536], back[65536];
    unsigned char *big = malloc(PATTERN_BYTES);
    int cnt = open("/tmp/victim.count", O_CREAT | O_RDWR, 0644);
    int data = open("/tmp/victim.data", O_CREAT | O_RDWR, 0644);
    int pat = open("/data/pattern.bin", O_RDONLY);
    if (cnt < 0 || data < 0 || pat < 0 || big == NULL) {
        gt_say("filesvictim: FAILED to open its files\n");
        return 1;
    }
    for (uint64_t i = 1;; i++) {
        memset(chunk, (int)(i & 0xffu), sizeof chunk);
        if (pwrite(cnt, &i, sizeof i, 0) != (ssize_t)sizeof i || pread(pat, big, PATTERN_BYTES, 0) != (ssize_t)PATTERN_BYTES ||
            !pattern_ok(big, 0, PATTERN_BYTES) || pwrite(data, chunk, sizeof chunk, 0) != (ssize_t)sizeof chunk ||
            pread(data, back, sizeof back, 0) != (ssize_t)sizeof back || memcmp(chunk, back, sizeof back) != 0) {
            gt_say("filesvictim: FAILED in a round\n");
            return 1;
        }
    }
}

/* Routines stubfs doesn't serve (the design's item 4: "any other
 * MIG_BAD_ID"): asked directly, each refused; nothing done. */
static void unserved(void)
{
    int fd = open("/tmp/u", O_CREAT | O_RDWR, 0644);
    int dfd = open("/tmp", O_RDONLY);
    file_t f = fd >= 0 ? getdport(fd) : MACH_PORT_NULL, d = dfd >= 0 ? getdport(dfd) : MACH_PORT_NULL;
    int ok = MACH_PORT_VALID(f) && MACH_PORT_VALID(d);
    int v = 0, maj = 0, min = 0, edit = 0;
    char name[1024];
    mach_port_t port = MACH_PORT_NULL;
    /* The first stubfs's other eight (STUBFS_EXTRA's). */
    unsigned refused = 0, asked = 0;
#define REFUSED(call)                                                      \
    do {                                                                   \
        error_t e_ = ok ? (call) : 0;                                      \
        asked++;                                                           \
        if (e_ == MIG_BAD_ID || e_ == EOPNOTSUPP) {                        \
            refused++;                                                     \
        } else {                                                           \
            note("served, or another error: " #call, (long)e_, (long)asked); \
        }                                                                  \
    } while (0)
    REFUSED(dir_link(d, f, "u2", 1));
    REFUSED(file_chown(f, 0, 0));
    REFUSED(file_syncfs(f, 1, 0));
    REFUSED(io_set_some_openmodes(f, O_APPEND));
    REFUSED(io_clear_some_openmodes(f, O_APPEND));
    REFUSED(io_restrict_auth(f, &port, NULL, 0, NULL, 0));
    REFUSED(io_server_version(f, name, &maj, &min, &edit));
    REFUSED(io_pathconf(f, _PC_NAME_MAX, &v));
    check(refused == 8 && asked == 8, "unserved: the first stubfs's eight other routines, each MIG_BAD_ID");
    /* And some that no stubfs has: locks, owners, translators, select, the
     * rest of io.defs' and fs.defs' kinds. */
    refused = asked = 0;
    pid_t owner = 0;
    int status = 0;
    mach_port_t ctl = MACH_PORT_NULL;
    REFUSED(file_lock(f, LOCK_EX));
    REFUSED(file_lock_stat(f, &status, &status));
    REFUSED(file_getcontrol(f, &ctl));
    REFUSED(file_chflags(f, 0));
    REFUSED(file_chauthor(f, 0));
    REFUSED(file_set_translator(f, 0, 0, 0, "", 0, MACH_PORT_NULL, MACH_MSG_TYPE_COPY_SEND));
    REFUSED(dir_notice_changes(d, MACH_PORT_NULL, MACH_MSG_TYPE_COPY_SEND));
    REFUSED(io_get_owner(f, &owner));
    REFUSED(io_mod_owner(f, 1));
    REFUSED(io_get_icky_async_id(f, &port));
    REFUSED(io_revoke(f));
    REFUSED(io_reauthenticate(f, MACH_PORT_NULL, MACH_MSG_TYPE_COPY_SEND));
    check(refused == asked, "unserved: twelve routines no stubfs has, each MIG_BAD_ID");
#undef REFUSED
    struct stat st;
    check(fails(stat("/tmp/u2", &st), ENOENT) && fstat(fd, &st) == 0 && st.st_nlink == 1 && st.st_size == 0 &&
              !(fcntl(fd, F_GETFL) & O_APPEND),
          "unserved: nothing was done by any");
    /* What glibc makes of it. */
    check(fails(link("/tmp/u", "/tmp/u2"), MIG_BAD_ID) && fails(syncfs(fd), MIG_BAD_ID),
          "unserved: glibc's link and syncfs fail (errno MIG_BAD_ID, the Hurd's EMIG_BAD_ID): an error, not a wrong answer");
    if (MACH_PORT_VALID(f)) {
        (void)mach_port_deallocate(mach_task_self(), f);
    }
    if (MACH_PORT_VALID(d)) {
        (void)mach_port_deallocate(mach_task_self(), d);
    }
    (void)close(fd);
    (void)close(dfd);
    check(unlink("/tmp/u") == 0, "unserved: unlink");
}

/* The pool's free pages (statfs, file_statfs) once they are WANT, or
 * what they are after 2 s: a page of a file unlinked while open comes back
 * when its last open goes, which libports' no-senders thread sees after
 * the close has returned (as opens() waits out an ENFILE). -1: statfs
 * failed. */
static long pool_free(long want, struct statfs *sf)
{
    long have = -1;
    for (unsigned t = 0; t < 2000u; t++) {
        if (statfs("/tmp", sf) != 0) {
            return -1;
        }
        have = (long)sf->f_bfree;
        if (have == want) {
            break;
        }
        usleep(1000);
    }
    return have;
}

/* The six routines the owner added to the design's item 4 (2026-12-09,
 * the answer to the findings' Q2), at work in every mode, through glibc
 * where glibc reaches them. access() doesn't: it asks the auth server
 * (auth_makeauth), which a program here doesn't have (0034's authstub), so
 * file_check_access is asked directly, and what glibc's access gives is
 * said. */
static void added(void)
{
    struct stat st;
    struct statfs sf;
    memset(&sf, 0, sizeof sf);
    int ok = touch_file("/tmp/six", "1");
    int fd = open("/tmp/six", O_RDWR);
    file_t f = fd >= 0 ? getdport(fd) : MACH_PORT_NULL;
    long free0 = ok ? pool_free((long)(POOL_BYTES / 4096u) - 1, &sf) : -1;
    if (free0 != (long)(POOL_BYTES / 4096u) - 1) {
        note("statfs", free0, (long)sf.f_blocks);
    }
    check(free0 == (long)(POOL_BYTES / 4096u) - 1 && sf.f_bsize == 4096 && sf.f_blocks == POOL_BYTES / 4096u &&
              sf.f_bavail == sf.f_bfree && sf.f_namelen == 59,
          "added: statfs (file_statfs): the pool but the one page in use");
    struct timespec ts[2] = {{1000, 0}, {2000, 500}}, omit[2] = {{0, UTIME_OMIT}, {3000, 0}};
    check(fd >= 0 && OK(fsync(fd)) && OK(fdatasync(fd)) && OK(futimens(fd, ts)) && OK(fstat(fd, &st)) &&
              st.st_atim.tv_sec == 1000 && st.st_mtim.tv_sec == 2000 && st.st_mtim.tv_nsec == 500,
          "added: fsync and fdatasync (file_sync), futimens (file_utimens)");
    int hfd = open("/hello.txt", O_RDONLY);
    file_t h = hfd >= 0 ? getdport(hfd) : MACH_PORT_NULL;
    check(fd >= 0 && OK(futimens(fd, omit)) && OK(fstat(fd, &st)) && st.st_atim.tv_sec == 1000 && st.st_mtim.tv_sec == 3000 &&
              hfd >= 0 && fails(futimens(hfd, ts), EACCES),
          "added: futimens: UTIME_OMIT keeps a time; the archive's file EACCES");
    int allowed = 0, ro_allowed = 0;
    check(file_check_access(f, &allowed) == 0 && (allowed & (O_READ | O_WRITE | O_EXEC)) == (O_READ | O_WRITE) &&
              file_check_access(h, &ro_allowed) == 0 && (ro_allowed & (O_READ | O_WRITE | O_EXEC)) == O_READ,
          "added: file_check_access: the mode bits, and the read-only part not writable");
    int ar = access("/tmp/six", R_OK);
    char line[120];
    (void)snprintf(line, sizeof line, "files: (glibc's access: %d, errno %d; EIEIO is %d)\n", ar, ar != 0 ? errno : 0, EIEIO);
    gt_say(line);
    int left = -1, at_end = -1, wo_left = -1;
    int wfd = open("/tmp/six", O_WRONLY);
    check(fd >= 0 && OK(ioctl(fd, FIONREAD, &left)) && left == 1 && lseek(fd, 1, SEEK_SET) == 1 &&
              OK(ioctl(fd, FIONREAD, &at_end)) && at_end == 0 && wfd >= 0 && fails(ioctl(wfd, FIONREAD, &wo_left), EBADF),
          "added: FIONREAD (io_readable): what is left from the file pointer; EBADF on an open not for reading");
    mach_port_t all[] = {f, h};
    for (unsigned i = 0; i < 2u; i++) {
        if (MACH_PORT_VALID(all[i])) {
            (void)mach_port_deallocate(mach_task_self(), all[i]);
        }
    }
    (void)close(fd);
    (void)close(wfd);
    (void)close(hfd);
    FILE *t = tmpfile();
    check(t != NULL && fputs("temporary", t) >= 0 && fflush(t) == 0 && fstat(fileno(t), &st) == 0 && st.st_nlink == 0 &&
              st.st_size == 9 && fclose(t) == 0,
          "added: tmpfile (dir_mkfile): a file with no name");
    check(OK(unlink("/tmp/six")) && pool_free((long)(POOL_BYTES / 4096u), &sf) == (long)(POOL_BYTES / 4096u),
          "added: unlink, and the tmpfile's page back: the pool whole");
}

/* Against a stubfs built with STUBFS_EXTRA ("filesextra"): the first
 * stubfs's other eight routines at work. Three are asked directly:
 * dir_link, because glibc's link() asks file_getlinknode first, which
 * neither stubfs serves; io_restrict_auth, which glibc asks only in
 * sendmsg (descriptors passed on a socket); and io_server_version, which
 * glibc never asks. */
static void extras(void)
{
    struct stat st;
    struct statfs sf;
    int ok = touch_file("/tmp/two", "1");
    int fd = open("/tmp/two", O_RDWR), dfd = open("/tmp", O_RDONLY);
    file_t f = fd >= 0 ? getdport(fd) : MACH_PORT_NULL, d = dfd >= 0 ? getdport(dfd) : MACH_PORT_NULL;
    check(ok && fails(link("/tmp/two", "/tmp/deux"), MIG_BAD_ID), "extra: glibc's link stops at file_getlinknode (MIG_BAD_ID)");
    error_t err = dir_link(d, f, "deux", 1);
    if (err) {
        note("dir_link", (long)err, 0);
    }
    check(!err && OK(stat("/tmp/two", &st)) && st.st_nlink == 2 && holds("/tmp/deux", "1") && OK(unlink("/tmp/two")) &&
              OK(stat("/tmp/deux", &st)) && st.st_nlink == 1 && holds("/tmp/deux", "1") && dir_link(d, f, "deux", 1) == EEXIST,
          "extra: dir_link (the file's port an argument), and the file lives on under its other name");
    check(fd >= 0 && fpathconf(fd, _PC_NAME_MAX) == 59 && OK(fchown(fd, 0, 0)) && fails(fchown(fd, 7, 7), EPERM),
          "extra: fpathconf (io_pathconf), fchown (file_chown: one user)");
    int on = 1, off = 0;
    check(fd >= 0 && OK(syncfs(fd)) && OK(ioctl(fd, FIONBIO, &on)) && (fcntl(fd, F_GETFL) & O_NONBLOCK) &&
              OK(ioctl(fd, FIONBIO, &off)) && !(fcntl(fd, F_GETFL) & O_NONBLOCK),
          "extra: syncfs (file_syncfs), FIONBIO (io_set_some_openmodes, io_clear_some_openmodes)");
    mach_port_t r = MACH_PORT_NULL;
    io_statbuf_t rst;
    char name[1024] = "";
    int maj = -1, min = -1, edit = -1;
    err = io_restrict_auth(f, &r, NULL, 0, NULL, 0);
    check(!err && MACH_PORT_VALID(r) && io_stat(r, &rst) == 0 && fstat(fd, &st) == 0 && rst.st_ino == st.st_ino &&
              io_server_version(f, name, &maj, &min, &edit) == 0 && strcmp(name, "stubfs") == 0 && maj == 0 && min == 7 &&
              edit == 4,
          "extra: io_restrict_auth (the same file), io_server_version");
    mach_port_t all[] = {f, d, r};
    for (unsigned i = 0; i < 3u; i++) {
        if (MACH_PORT_VALID(all[i])) {
            (void)mach_port_deallocate(mach_task_self(), all[i]);
        }
    }
    (void)close(fd);
    (void)close(dfd);
    check(OK(unlink("/tmp/deux")) && pool_free((long)(POOL_BYTES / 4096u), &sf) == (long)(POOL_BYTES / 4096u),
          "extra: unlink, the pool whole");
}

/* No process server (the design's item 1). */
static void no_process(void)
{
    process_t proc = getproc();
    pid_t pid = getpid();
    char line[120];
    (void)snprintf(line, sizeof line, "files: (pid %d, proc port %u)\n", (int)pid, (unsigned)proc);
    gt_say(line);
    check(proc == MACH_PORT_NULL && pid >= 2, "process: no process port; the pid is the bootstrap port's");
}

/* "filesproc" (step 5's, under glibcroot's GT_PROC): the process server's
 * answers. */
static void process(void)
{
    pid_t pid = getpid();
    char line[120];
    (void)snprintf(line, sizeof line, "files: (pid %d, parent %d, group %d, session %d)\n", (int)pid, (int)getppid(),
                   (int)getpgrp(), (int)getsid(0));
    gt_say(line);
    check(pid == 2 && getppid() == 1 && getpgrp() == 2 && getsid(0) == 2 && getpgid(pid) == 2,
          "process: the pid, its parent, group and session are procstub's");
    process_t proc = getproc();
    mach_port_t msgport = MACH_PORT_NULL;
    error_t err = MACH_PORT_VALID(proc) ? proc_getmsgport(proc, pid, &msgport) : EINVAL;
    check(!err && MACH_PORT_VALID(msgport), "process: proc_getmsgport gives the port glibc gave at start");
    int v = -1;
    err = MACH_PORT_VALID(msgport) ? msg_get_init_int(msgport, mach_task_self(), INIT_UMASK, &v) : EINVAL;
    if (err || v != 022) {
        note("msg_get_init_int", (long)err, v);
    }
    check(!err && v == 022, "process: the signal thread serves the message port (msg_get_init_int: the umask)");
    mode_t old = umask(027);
    v = -1;
    err = MACH_PORT_VALID(msgport) ? msg_get_init_int(msgport, mach_task_self(), INIT_UMASK, &v) : EINVAL;
    check(!err && v == 027 && umask(old) == 027, "process: and again after umask");
    pid_t none = 0;
    check(MACH_PORT_VALID(proc) && proc_getsid(proc, 99, &none) == ESRCH, "process: a pid nobody has (ESRCH)");
    vm_address_t av = 0, ev = 0;
    check(MACH_PORT_VALID(proc) && proc_get_arg_locations(proc, &av, &ev) == 0 && av != 0 && ev == (vm_address_t)environ,
          "process: proc has where the arguments and the environment are");
    /* A routine procstub doesn't serve: an error, never a wrong answer. */
    mach_port_t task = MACH_PORT_NULL;
    err = MACH_PORT_VALID(proc) ? proc_pid2task(proc, 99, &task) : 0;
    check(err == EOPNOTSUPP || err == MIG_BAD_ID, "process: a routine procstub doesn't serve is refused (MIG_BAD_ID)");
    if (MACH_PORT_VALID(msgport)) {
        (void)mach_port_deallocate(mach_task_self(), msgport);
    }
    if (MACH_PORT_VALID(proc)) {
        (void)mach_port_deallocate(mach_task_self(), proc);
    }
}

/* /big.bin: more than the window carries (JOIST_MIG_WINDOW_MAX, 8 MiB). */
#define BIG_BYTES (8u * 1024u * 1024u + 12345u)

static void big(void)
{
    unsigned char *p = malloc(BIG_BYTES + 4096u);
    int fd = open("/big.bin", O_RDONLY);
    struct stat st;
    ssize_t n = fd >= 0 && p != NULL ? read(fd, p, BIG_BYTES + 4096u) : -1;
    if (n != (ssize_t)BIG_BYTES) {
        note("big read", (long)n, (long)fd);
    }
    check(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == (off_t)BIG_BYTES && BIG_BYTES > JOIST_MIG_WINDOW_MAX,
          "big: /big.bin is more than 8 MiB, the window's size");
    check(n == (ssize_t)BIG_BYTES && pattern_ok(p, 0, BIG_BYTES) && read(fd, p, 1) == 0 && lseek(fd, 0, SEEK_CUR) == (off_t)BIG_BYTES,
          "big: more than 8 MiB in one read, the whole file (fd-read.c's loop)");
    check(fd >= 0 && pread(fd, p, BIG_BYTES, 100) == (ssize_t)(BIG_BYTES - 100u) && pattern_ok(p, 100, BIG_BYTES - 100u) &&
              lseek(fd, 0, SEEK_CUR) == (off_t)BIG_BYTES,
          "big: and by pread from an offset, the pointer left");
    /* Exactly the window, and a byte more. */
    check(fd >= 0 && pread(fd, p, JOIST_MIG_WINDOW_MAX, 0) == (ssize_t)JOIST_MIG_WINDOW_MAX &&
              pread(fd, p, JOIST_MIG_WINDOW_MAX + 1u, 7) == (ssize_t)JOIST_MIG_WINDOW_MAX + 1 &&
              pattern_ok(p, 7, JOIST_MIG_WINDOW_MAX + 1u),
          "big: a read of the window's size, and of one byte more");
    (void)close(fd);
    free(p);
}

/* ---- "glibctest filesbench": step 4's figures ---- */

static uint64_t tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

static int by_value(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static uint64_t tsc_per_ms;

static void report(const char *what, uint64_t *t, unsigned n)
{
    qsort(t, n, sizeof t[0], by_value);
    char line[240];
    uint64_t med = t[n / 2u];
    (void)snprintf(line, sizeof line, "filesbench: %s: median %llu TSC (%llu ns), least %llu, 90th %llu, most %llu (n %u)\n", what,
                   (unsigned long long)med, (unsigned long long)(tsc_per_ms != 0 ? med * 1000000u / tsc_per_ms : 0),
                   (unsigned long long)t[0], (unsigned long long)t[n * 9u / 10u], (unsigned long long)t[n - 1u], n);
    gt_say(line);
}

#define FB_N    2000u
#define FB_WARM 200u
#define FB_BIG_N 200u

static int filesbench(void)
{
    static uint64_t t[FB_N];
    static unsigned char page[4096] __attribute__((aligned(4096)));
    struct stat st;
    int bad = 0;
    /* The TSC's rate against the clock. */
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    uint64_t t0 = tsc();
    do {
        clock_gettime(CLOCK_MONOTONIC, &b);
    } while ((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec) < 200000000ll);
    uint64_t t1 = tsc();
    tsc_per_ms = (t1 - t0) / (uint64_t)(((b.tv_sec - a.tv_sec) * 1000000000ll + (b.tv_nsec - a.tv_nsec)) / 1000000ll);
    char line[160];
    (void)snprintf(line, sizeof line, "filesbench: %llu TSC counts a millisecond\n", (unsigned long long)tsc_per_ms);
    gt_say(line);

    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        int fd = open("/hello.txt", O_RDONLY);
        bad |= fd < 0 || close(fd) != 0;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("open + close (/hello.txt)", t, FB_N);
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        bad |= stat("/hello.txt", &st) != 0;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("stat (/hello.txt: dir_lookup, io_stat)", t, FB_N);
    int fd = open("/data/pattern.bin", O_RDONLY);
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        bad |= fstat(fd, &st) != 0;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("fstat (io_stat alone)", t, FB_N);
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        bad |= pread(fd, page, sizeof page, (off_t)(i % 64u) * 4096) != (ssize_t)sizeof page;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("read, 4 KiB (pread)", t, FB_N);
    (void)close(fd);
    fd = open("/tmp/bench", O_CREAT | O_RDWR, 0644);
    bad |= fd < 0 || ftruncate(fd, 64 * 4096) != 0;
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        bad |= pwrite(fd, page, sizeof page, (off_t)(i % 64u) * 4096) != (ssize_t)sizeof page;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("write, 4 KiB (pwrite, within the file)", t, FB_N);
    /* Phase 7 step 8 (the offset in io_read's, io_write's and io_seek's
     * replies kept in the descriptor's recovery record): lseek, and a read
     * and a write at the file pointer, which is set before each, untimed. */
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        bad |= lseek(fd, (off_t)(i % 64u) * 4096, SEEK_SET) != (off_t)(i % 64u) * 4096;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("lseek (SEEK_SET: io_seek)", t, FB_N);
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        bad |= lseek(fd, (off_t)(i % 64u) * 4096, SEEK_SET) < 0;
        uint64_t s0 = tsc();
        bad |= read(fd, page, sizeof page) != (ssize_t)sizeof page;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("read, 4 KiB (read, at the file pointer)", t, FB_N);
    for (unsigned i = 0; i < FB_WARM + FB_N; i++) {
        bad |= lseek(fd, (off_t)(i % 64u) * 4096, SEEK_SET) < 0;
        uint64_t s0 = tsc();
        bad |= write(fd, page, sizeof page) != (ssize_t)sizeof page;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("write, 4 KiB (write, at the file pointer, within the file)", t, FB_N);
    (void)close(fd);
    (void)unlink("/tmp/bench");
    unsigned char *mb = malloc(1024u * 1024u);
    fd = open("/big.bin", O_RDONLY);
    bad |= fd < 0 || mb == NULL;
    for (unsigned i = 0; !bad && i < 20u + FB_BIG_N; i++) {
        uint64_t s0 = tsc();
        bad |= pread(fd, mb, 1024u * 1024u, (off_t)(i % 7u) * 1024 * 1024) != 1024 * 1024;
        if (i >= 20u) {
            t[i - 20u] = tsc() - s0;
        }
    }
    report("read, 1 MiB (pread)", t, FB_BIG_N);
    free(mb);
    /* mmap and the first touch of a page of a stubfs file: a page mm
     * hasn't (each round its own page of /big.bin: PG_READ to stubfs's
     * pager), then a page mm has (the same pages again). */
    static uint64_t tm[FB_N], tt[FB_N], tu[FB_N];
    for (unsigned pass = 0; pass < 2u; pass++) {
        for (unsigned i = 0; !bad && i < FB_N; i++) {
            uint64_t s0 = tsc();
            volatile unsigned char *m = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fd, (off_t)(i + 8u) * 4096);
            uint64_t s1 = tsc();
            bad |= m == MAP_FAILED;
            if (bad) {
                break;
            }
            unsigned char v = m[0];
            uint64_t s2 = tsc();
            bad |= v != pattern_byte((size_t)(i + 8u) * 4096u);
            bad |= munmap((void *)m, 4096) != 0;
            uint64_t s3 = tsc();
            tm[i] = s1 - s0;
            tt[i] = s2 - s1;
            tu[i] = s3 - s2;
        }
        if (pass == 0) {
            report("mmap of a page of a stubfs file (io_map, MAP_FILE)", tm, FB_N);
            report("first touch of the page, not in mm's cache (the fault, PG_READ to stubfs)", tt, FB_N);
            report("munmap", tu, FB_N);
        } else {
            report("mmap again", tm, FB_N);
            report("first touch of a page mm has (the fault alone)", tt, FB_N);
        }
    }
    (void)close(fd);
    /* A Call bringing back one right (step 4, part 2's figure: what a
     * right received costs, one name per port's cap_read and look-up
     * among it): to a thread of the program's own, its answer a copy of a
     * send right to an open the program has (a name it has, then: the
     * right given back after, untimed); to stubfs, io_duplicate (a new
     * port each time: a name of its own, given back after, untimed). A
     * Call with no right, for the difference. */
    bad |= nm_start() != 0;
    fd = open("/hello.txt", O_RDONLY);
    file_t s = fd >= 0 ? getdport(fd) : MACH_PORT_NULL;
    bad |= !MACH_PORT_VALID(s);
    for (unsigned i = 0; !bad && i < FB_WARM + FB_N; i++) {
        uint64_t s0 = tsc();
        bad |= nm_call(NM_NONE, 0, MACH_PORT_NULL, 0, NULL) != 0;
        if (i >= FB_WARM) {
            t[i - FB_WARM] = tsc() - s0;
        }
    }
    report("a Call to a thread of its own, no right (the control)", t, FB_N);
    for (unsigned i = 0; !bad && i < FB_WARM + FB_N; i++) {
        mach_port_t back = MACH_PORT_NULL;
        uint64_t s0 = tsc();
        bad |= nm_call(NM_GIVE, s, MACH_PORT_NULL, 0, &back) != 0 || !MACH_PORT_VALID(back);
        uint64_t s1 = tsc();
        (void)mach_port_deallocate(mach_task_self(), back);
        if (i >= FB_WARM) {
            t[i - FB_WARM] = s1 - s0;
        }
    }
    report("a Call to a thread of its own bringing back one right, to a port it names", t, FB_N);
    for (unsigned i = 0; !bad && i < FB_WARM + FB_N; i++) {
        mach_port_t dup = MACH_PORT_NULL;
        uint64_t s0 = tsc();
        bad |= io_duplicate(s, &dup) != 0 || !MACH_PORT_VALID(dup);
        uint64_t s1 = tsc();
        (void)mach_port_deallocate(mach_task_self(), dup);
        if (i >= FB_WARM) {
            t[i - FB_WARM] = s1 - s0;
        }
    }
    report("io_duplicate: a Call to stubfs bringing back one right, a new port", t, FB_N);
    (void)mach_port_deallocate(mach_task_self(), s);
    (void)close(fd);
    gt_say(bad ? "filesbench: FAILED\n" : "filesbench: done\n");
    return bad;
}

/* "glibctest fileswide" (a probe, findings.md: glibc's stdio-common tests
 * that end at a jump to address 0): a wide-oriented stream on a file. */
static int wide_probe(void)
{
    FILE *f = fopen("/tmp/wide.txt", "w+");
    gt_say(f != NULL ? "fileswide: opened\n" : "fileswide: fopen FAILED\n");
    if (f == NULL) {
        return 1;
    }
    int o = fwide(f, 1);
    gt_say(o > 0 ? "fileswide: wide-oriented\n" : "fileswide: fwide FAILED\n");
    int r = fputws(L"wide text\n", f);
    gt_say(r >= 0 ? "fileswide: fputws done\n" : "fileswide: fputws FAILED\n");
    r = fflush(f);
    gt_say(r == 0 ? "fileswide: flushed\n" : "fileswide: fflush FAILED\n");
    rewind(f);
    wchar_t line[32];
    wchar_t *got = fgetws(line, 32, f);
    gt_say(got != NULL && wcscmp(line, L"wide text\n") == 0 ? "fileswide: read back ok\n" : "fileswide: fgetws FAILED\n");
    (void)fclose(f);
    (void)unlink("/tmp/wide.txt");
    gt_say("fileswide: done\n");
    return 0;
}

int files_mode(const char *mode)
{
    if (strcmp(mode, "fileswide") == 0) {
        return wide_probe();
    }
    if (strcmp(mode, "filesvictim") == 0) {
        return victim_run();
    }
    if (strcmp(mode, "filesbench") == 0) {
        return filesbench();
    }
    int extra = strcmp(mode, "filesextra") == 0, proc = strcmp(mode, "filesproc") == 0;
    if (!extra && !proc && strcmp(mode, "files") != 0) {
        gt_say("files: no such mode FAILED\n");
        return 1;
    }
    if (proc) {
        process();
    } else {
        no_process();
    }
    if (!extra && !proc) {
        victim(); /* first: it is at work from the start */
    }
    archive();
    long_read();
    writable();
    stdio_file();
    directories();
    errors();
    identity();
    names();
    mapped();
    added();
    if (extra) {
        extras();
    } else {
        unserved();
    }
    pool();
    opens();
    big();
    gt_say(failed ? "files: FAILED\n" : "files: all ok\n");
    return failed;
}
