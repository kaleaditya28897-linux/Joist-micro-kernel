/* SPDX-License-Identifier: GPL-3.0-only */
/* test_fstree.c - host tests of stubfs's tree (../fstree.c; Phase 7 step 4,
 * the design's items 2-4 and 7): the archive's parser (archives made here
 * header by header, and one made by tar: argv[1]), the node table, paths
 * with "." and ".." held inside the root, the names, the writable pool,
 * the read-only part, and a seeded random run of every operation with the
 * tree's invariants (fs_check) checked after each. Built small
 * (-DSTUBFS_NODES=24u -DSTUBFS_NAMES=40u -DSTUBFS_POOL_PAGES=16u) so that
 * the bounds are reached.
 *
 * usage: test-fstree [TAR-ARCHIVE [SEEDS]] */
#include "../fstree.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned failed, checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        checks++;                                                             \
        if (!(c)) {                                                           \
            failed++;                                                         \
            printf("test-fstree: %s:%d: failed: %s\n", __func__, __LINE__, #c); \
        }                                                                     \
    } while (0)

static long clock_now = 1000;
void fs_now(struct timespec *t)
{
    t->tv_sec = clock_now++;
    t->tv_nsec = 0;
}

static unsigned left_count;
static uint32_t left_last;
static void leaves(uint32_t node)
{
    left_count++;
    left_last = node;
}

/* ---- archives made here ---- */

static char ar[64 * 1024];
static size_t ar_len;

static void ar_reset(void)
{
    memset(ar, 0, sizeof ar);
    ar_len = 0;
}

/* A header (and DATA after it, padded). The checksum right unless BAD. */
static char *ar_add(const char *name, const char *prefix, char type, unsigned mode, const char *data, size_t size)
{
    char *h = ar + ar_len;
    memset(h, 0, 512);
    strncpy(h, name, 100);
    snprintf(h + 100, 8, "%07o", mode);
    snprintf(h + 108, 8, "%07o", 0);
    snprintf(h + 116, 8, "%07o", 0);
    snprintf(h + 124, 12, "%011zo", size);
    snprintf(h + 136, 12, "%011o", 0);
    h[156] = type;
    memcpy(h + 257, "ustar", 6);
    memcpy(h + 263, "00", 2);
    if (prefix != NULL) {
        strncpy(h + 345, prefix, 155);
    }
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (unsigned i = 0; i < 512; i++) {
        sum += (unsigned char)h[i];
    }
    snprintf(h + 148, 8, "%06o", sum);
    h[155] = ' ';
    ar_len += 512;
    if (data != NULL) {
        memcpy(ar + ar_len, data, size);
        ar_len += (size + 511u) & ~(size_t)511u;
    }
    return h;
}

/* The header H's checksum again, after a field was changed. */
static void ar_sum(char *h)
{
    memset(h + 148, ' ', 8);
    unsigned sum = 0;
    for (unsigned i = 0; i < 512; i++) {
        sum += (unsigned char)h[i];
    }
    snprintf(h + 148, 8, "%06o", sum);
    h[155] = ' ';
}

static void ar_end(void)
{
    ar_len += 1024; /* two blocks of zeros */
}

static char why[400];
static int load(void)
{
    fs_init();
    why[0] = '\0';
    return fs_archive_load(ar, ar_len, why, sizeof why);
}

static int lookup(uint32_t start, const char *path, unsigned flags, uint32_t *node)
{
    int created;
    return fs_lookup(start, path, flags, 0644, node, &created);
}

static uint32_t at(const char *path)
{
    uint32_t n = 999;
    return lookup(FS_ROOT, path, 0, &n) == 0 ? n : 999;
}

static int holds(uint32_t node, const char *text)
{
    const char *p;
    size_t k = fs_readable(node, 0, 1u << 20, &p);
    return k == strlen(text) && (k == 0 || memcmp(p, text, k) == 0);
}

static void test_archive_good(void)
{
    ar_reset();
    ar_add("etc/", NULL, '5', 0750, NULL, 0);
    char *hello_at = ar + ar_len + 512;
    ar_add("hello.txt", NULL, '0', 0644, "Hello.\n", 7);
    ar_add("etc/hostname", NULL, '\0', 0600, "joist\n", 6);
    ar_add("c.txt", "a/b", '0', 0444, "deep", 4); /* the prefix field; a/ and a/b/ made on the way */
    ar_add("./empty", NULL, '0', 0644, "", 0);
    ar_add("a/", NULL, '5', 0700, NULL, 0); /* after its file: its own mode now */
    ar_end();
    CHECK(load() == 6);
    CHECK(fs_check());
    uint32_t h = at("/hello.txt"), e = at("/etc"), host = at("/etc/hostname"), c = at("/a/b/c.txt");
    CHECK(h != 999 && e != 999 && host != 999 && c != 999 && at("/empty") != 999);
    CHECK(S_ISREG(fs_nodes[h].mode) && (fs_nodes[h].mode & 07777) == 0644 && fs_nodes[h].size == 7 && fs_nodes[h].ro);
    /* In place: the file's bytes are the archive's, not a copy. */
    CHECK(fs_nodes[h].data == hello_at && fs_pool_used == 0);
    CHECK(holds(h, "Hello.\n") && holds(host, "joist\n") && holds(c, "deep") && holds(at("/empty"), ""));
    CHECK(S_ISDIR(fs_nodes[e].mode) && (fs_nodes[e].mode & 07777) == 0750 && fs_nodes[e].nlink == 2);
    CHECK((fs_nodes[at("/a")].mode & 07777) == 0700 && (fs_nodes[at("/a/b")].mode & 07777) == 0755);
    CHECK(fs_nodes[at("/a")].nlink == 3 && fs_nodes[FS_ROOT].nlink == 4);
    CHECK((fs_nodes[host].mode & 07777) == 0600);
    /* An empty archive: its end alone. */
    ar_reset();
    ar_end();
    CHECK(load() == 0 && fs_check() && fs_dir_empty(FS_ROOT));
}

static int refused(const char *reason)
{
    int r = load();
    int ok = r == -1 && strstr(why, reason) != NULL;
    if (!ok) {
        printf("test-fstree: (wanted \"%s\", got %d \"%s\")\n", reason, r, why);
    }
    return ok;
}

static void test_archive_bad(void)
{
    char *h;
    /* No magic. */
    ar_reset();
    h = ar_add("f", NULL, '0', 0644, "x", 1);
    memcpy(h + 257, "nope!", 5);
    ar_sum(h);
    ar_end();
    CHECK(refused("isn't ustar"));
    /* A wrong checksum: one bit of the name changed after. */
    ar_reset();
    h = ar_add("f", NULL, '0', 0644, "x", 1);
    h[0] ^= 1;
    ar_end();
    CHECK(refused("wrong checksum"));
    /* ... and a checksum field that isn't a number. */
    ar_reset();
    h = ar_add("f", NULL, '0', 0644, "x", 1);
    memcpy(h + 148, "zzzzzz", 6);
    ar_end();
    CHECK(refused("wrong checksum"));
    /* The archive ends inside a file. */
    ar_reset();
    ar_add("f", NULL, '0', 0644, "0123456789", 10);
    h = ar_add("g", NULL, '0', 0644, NULL, 0);
    snprintf(h + 124, 12, "%011o", 5000);
    ar_sum(h);
    ar_len += 512; /* 512 of its 5000 bytes, then nothing */
    CHECK(refused("ends inside g"));
    /* A size past anything. */
    ar_reset();
    h = ar_add("g", NULL, '0', 0644, NULL, 0);
    memcpy(h + 124, "77777777777", 11);
    ar_sum(h);
    ar_end();
    CHECK(refused("ends inside g"));
    /* No end: the last file's data, and no block of zeros. */
    ar_reset();
    ar_add("f", NULL, '0', 0644, "x", 1);
    CHECK(refused("no end"));
    /* A size that isn't octal (GNU's base-256, a letter, nothing). */
    ar_reset();
    h = ar_add("f", NULL, '0', 0644, "x", 1);
    h[124] = (char)0x80;
    ar_sum(h);
    ar_end();
    CHECK(refused("isn't octal"));
    ar_reset();
    h = ar_add("f", NULL, '0', 0644, "x", 1);
    memcpy(h + 124, "00000000009", 11);
    ar_sum(h);
    ar_end();
    CHECK(refused("isn't octal"));
    ar_reset();
    h = ar_add("f", NULL, '0', 0644, "x", 1);
    memset(h + 100, ' ', 8);
    ar_sum(h);
    ar_end();
    CHECK(refused("isn't octal"));
    /* No name. */
    ar_reset();
    h = ar_add("", NULL, '0', 0644, "x", 1);
    ar_end();
    CHECK(refused("no name"));
    /* A symbolic link, a hard link, a pax header. */
    for (const char *t = "12xgL"; *t != '\0'; t++) {
        ar_reset();
        ar_add("l", NULL, *t, 0777, NULL, 0);
        ar_end();
        CHECK(refused("files and directories only"));
    }
    /* A name that leaves the root. */
    ar_reset();
    ar_add("a/../../x", NULL, '0', 0644, "x", 1);
    ar_end();
    CHECK(refused("leaves the root"));
    ar_reset();
    ar_add("x", "..", '0', 0644, "x", 1);
    ar_end();
    CHECK(refused("leaves the root"));
    /* A component longer than a name. */
    char longname[100];
    memset(longname, 'n', sizeof longname);
    longname[STUBFS_NAME_MAX + 1u] = '\0';
    ar_reset();
    ar_add(longname, NULL, '0', 0644, "x", 1);
    ar_end();
    CHECK(refused("too long"));
    longname[STUBFS_NAME_MAX] = '\0'; /* the longest is taken */
    ar_reset();
    ar_add(longname, NULL, '0', 0644, "x", 1);
    ar_end();
    CHECK(load() == 1 && at(longname) != 999);
    /* A file twice; a file under a file. */
    ar_reset();
    ar_add("f", NULL, '0', 0644, "x", 1);
    ar_add("f", NULL, '0', 0644, "y", 1);
    ar_end();
    CHECK(refused("there twice"));
    ar_reset();
    ar_add("f", NULL, '0', 0644, "x", 1);
    ar_add("f/g", NULL, '0', 0644, "y", 1);
    ar_end();
    CHECK(refused("under a file"));
    /* More files than the node table (the root has one). */
    ar_reset();
    for (unsigned i = 0; i < STUBFS_NODES; i++) {
        char name[16];
        snprintf(name, sizeof name, "f%u", i);
        ar_add(name, NULL, '0', 0644, NULL, 0);
    }
    ar_end();
    CHECK(refused("node table"));
    ar_reset();
    for (unsigned i = 0; i < STUBFS_NODES - 1u; i++) {
        char name[16];
        snprintf(name, sizeof name, "f%u", i);
        ar_add(name, NULL, '0', 0644, NULL, 0);
    }
    ar_end();
    CHECK(load() == (int)STUBFS_NODES - 1 && fs_free_nodes() == 0 && fs_check());
    /* A length that isn't whole blocks: what is there is read, the rest
     * can't be a header. */
    ar_reset();
    ar_add("f", NULL, '0', 0644, "x", 1);
    ar_len += 100;
    CHECK(refused("no end"));
}

/* tar's own archive (the Makefile's: user/Makefile's fsarchive's shape). */
static void test_archive_tar(const char *path)
{
    FILE *f = fopen(path, "rb");
    CHECK(f != NULL);
    if (f == NULL) {
        return;
    }
    static char buf[256 * 1024];
    size_t len = fread(buf, 1, sizeof buf, f);
    fclose(f);
    fs_init();
    int n = fs_archive_load(buf, len, why, sizeof why);
    if (n < 0) {
        printf("test-fstree: (tar's archive: %s)\n", why);
    }
    CHECK(n == 7 && fs_check());
    CHECK(holds(at("/hello.txt"), "Hello from the archive.\n") && holds(at("/etc/hostname"), "joist\n") &&
          holds(at("/data/sub/lines.txt"), "one\ntwo\nthree\n"));
    uint32_t p = at("/data/pattern.bin");
    CHECK(p != 999 && fs_nodes[p].size == 30000 && fs_nodes[p].data >= buf && fs_nodes[p].data < buf + len);
    CHECK((fs_nodes[at("/data")].mode & 07777) == 0755 && fs_nodes[at("/data")].nlink == 3);
    /* Cut anywhere inside, it is refused, never half taken as good. */
    for (size_t cut = 0; cut < len; cut += 512) {
        if (cut != 0) {
            /* (Only where the cut leaves a header or data short: every
             * cut before the first block of zeros.) */
        }
        fs_init();
        int r = fs_archive_load(buf, cut, why, sizeof why);
        size_t z = 0;
        while (z < 512 && cut + 512 <= len && buf[cut + z] == '\0') {
            z++;
        }
        (void)z;
        if (r >= 0) {
            /* Taken: only if a block of zeros was inside the cut. */
            int end_inside = 0;
            for (size_t b = 0; b + 512 <= cut && !end_inside; b += 512) {
                int zero = 1;
                for (size_t i = 0; i < 512 && zero; i++) {
                    zero = buf[b + i] == '\0';
                }
                /* (a file's data may hold a block of zeros: only a header's place counts, and
                 * this archive has none in its data) */
                end_inside = zero;
            }
            CHECK(end_inside && r == 7);
        }
    }
}

static void test_nodes(void)
{
    fs_init();
    fs_node_leaves = leaves;
    left_count = 0;
    uint32_t n = 0, m = 0;
    int created = 0;
    /* st_gen: a counter bumped when a node is made; a table entry's second
     * node isn't its first. */
    CHECK(fs_lookup(FS_ROOT, "a", FS_CREAT | FS_WRITE, 0640, &n, &created) == 0 && created);
    uint32_t g1 = fs_nodes[n].gen;
    CHECK((fs_nodes[n].mode & 07777) == 0640 && S_ISREG(fs_nodes[n].mode) && fs_nodes[n].nlink == 1);
    CHECK(fs_unlink(FS_ROOT, "a") == 0 && left_count == 1 && left_last == n && !fs_nodes[n].used);
    CHECK(fs_lookup(FS_ROOT, "a", FS_CREAT | FS_WRITE, 0640, &m, &created) == 0 && created && m == n);
    CHECK(fs_nodes[m].gen != g1 && fs_nodes[m].gen > g1);
    uint32_t gens[STUBFS_NODES];
    unsigned ng = 0;
    for (uint32_t i = 0; i < STUBFS_NODES; i++) {
        if (fs_nodes[i].used) {
            for (unsigned j = 0; j < ng; j++) {
                CHECK(gens[j] != fs_nodes[i].gen);
            }
            gens[ng++] = fs_nodes[i].gen;
        }
    }
    /* A held node (an open) outlives its name; it leaves at the release. */
    fs_hold(m);
    left_count = 0;
    CHECK(fs_unlink(FS_ROOT, "a") == 0 && fs_nodes[m].used && fs_nodes[m].nlink == 0 && left_count == 0 && fs_check());
    CHECK(fs_write(m, 0, "kept", 4) == 0 && holds(m, "kept") && at("/a") == 999);
    fs_release(m);
    CHECK(!fs_nodes[m].used && left_count == 1 && fs_pool_used == 0 && fs_check());
    /* The table full: ENOSPC, and nothing half made. */
    unsigned made = 0;
    char name[16];
    for (;; made++) {
        snprintf(name, sizeof name, "d%u", made);
        int e = fs_mkdir(FS_ROOT, name, 0755);
        if (e != 0) {
            CHECK(e == ENOSPC);
            break;
        }
    }
    CHECK(made == STUBFS_NODES - 1u && fs_free_nodes() == 0 && fs_check());
    CHECK(fs_lookup(FS_ROOT, "more", FS_CREAT | FS_WRITE, 0600, &n, &created) == ENOSPC && at("/more") == 999);
    CHECK(fs_mkfile(FS_ROOT, 0600, &n) == ENOSPC);
    CHECK(fs_rmdir(FS_ROOT, "d0") == 0 && fs_free_nodes() == 1);
    CHECK(fs_mkfile(FS_ROOT, 0600, &n) == 0 && fs_nodes[n].nlink == 0 && fs_nodes[n].holds == 1 && fs_check());
    fs_release(n);
    CHECK(fs_free_nodes() == 1 && fs_check());
    /* The name table full (more names than nodes: links). */
    fs_init();
    CHECK(fs_lookup(FS_ROOT, "f", FS_CREAT | FS_WRITE, 0600, &n, &created) == 0);
    unsigned links = 1;
    for (;; links++) {
        snprintf(name, sizeof name, "l%u", links);
        int e = fs_link(FS_ROOT, n, name, 1);
        if (e != 0) {
            CHECK(e == ENOSPC);
            break;
        }
    }
    CHECK(links == STUBFS_NAMES && fs_nodes[n].nlink == STUBFS_NAMES && fs_check());
    CHECK(fs_mkdir(FS_ROOT, "nomore", 0755) == ENOSPC && fs_free_nodes() == STUBFS_NODES - 2u && fs_check());
    fs_node_leaves = NULL;
}

static void test_paths(void)
{
    fs_init();
    uint32_t n = 0, a = 0, b = 0, f = 0;
    CHECK(fs_mkdir(FS_ROOT, "a", 0755) == 0 && (a = at("/a")) != 999);
    CHECK(fs_mkdir(a, "b", 0755) == 0 && (b = at("/a/b")) != 999);
    int created;
    CHECK(fs_lookup(b, "f", FS_CREAT | FS_WRITE, 0644, &f, &created) == 0 && created);
    /* "." stays, ".." goes up; from any start, by any spelling. */
    CHECK(at("") == FS_ROOT && at("/") == FS_ROOT && at(".") == FS_ROOT && at("///") == FS_ROOT && at("/./.") == FS_ROOT);
    CHECK(at("a/b/f") == f && at("/a/b/f") == f && at("a//b///f") == f && at("./a/./b/./f") == f);
    CHECK(at("a/b/..") == a && at("a/b/../..") == FS_ROOT && at("a/b/../b/f") == f && at("a/../a/b/../b/f") == f);
    CHECK(lookup(b, "..", 0, &n) == 0 && n == a && lookup(b, "../..", 0, &n) == 0 && n == FS_ROOT);
    CHECK(lookup(b, ".", 0, &n) == 0 && n == b && lookup(b, "", 0, &n) == 0 && n == b && lookup(a, "b/f", 0, &n) == 0 && n == f);
    /* ".." is held inside the root: at the root it is the root, however
     * many, and from below it never gets past it. */
    CHECK(at("..") == FS_ROOT && at("/..") == FS_ROOT && at("../..") == FS_ROOT && at("/../../..") == FS_ROOT);
    CHECK(at("../a") == a && at("/../../a/b/f") == f && at("a/../../a") == a && at("a/b/../../../../a/b") == b);
    CHECK(lookup(b, "../../..", 0, &n) == 0 && n == FS_ROOT && lookup(b, "../../../../a/b/f", 0, &n) == 0 && n == f);
    CHECK(lookup(a, "../../../..", 0, &n) == 0 && n == FS_ROOT);
    CHECK(lookup(FS_ROOT, "../nothing", 0, &n) == ENOENT);
    /* A trailing slash wants a directory; a file isn't one on the way. */
    CHECK(at("a/") == a && at("a/b//") == b && lookup(FS_ROOT, "a/b/f/", 0, &n) == ENOTDIR);
    CHECK(lookup(FS_ROOT, "a/b/f/x", 0, &n) == ENOTDIR && lookup(FS_ROOT, "a/b/f/..", 0, &n) == ENOTDIR &&
          lookup(FS_ROOT, "a/b/f/.", 0, &n) == ENOTDIR);
    CHECK(lookup(FS_ROOT, "a/b/f", FS_DIRECTORY, &n) == ENOTDIR && lookup(FS_ROOT, "a/b", FS_DIRECTORY, &n) == 0 && n == b);
    CHECK(lookup(FS_ROOT, "a/x", 0, &n) == ENOENT && lookup(FS_ROOT, "x/b", 0, &n) == ENOENT &&
          lookup(FS_ROOT, "x/b", FS_CREAT | FS_WRITE, &n) == ENOENT);
    /* O_CREAT: the last component only, not with a slash after it, not
     * "." or ".."'s. */
    CHECK(lookup(FS_ROOT, "a/new/", FS_CREAT | FS_WRITE, &n) == ENOENT && at("a/new") == 999);
    CHECK(lookup(FS_ROOT, "a/new", FS_CREAT | FS_WRITE, &n) == 0 && at("a/new") == n && fs_check());
    CHECK(lookup(FS_ROOT, "a/new", FS_CREAT | FS_EXCL | FS_WRITE, &n) == EEXIST && lookup(FS_ROOT, "a", FS_CREAT | FS_EXCL, &n) == EEXIST);
    CHECK(lookup(FS_ROOT, "a/..", FS_CREAT | FS_READ, &n) == 0 && n == FS_ROOT);
    char longname[80];
    memset(longname, 'n', sizeof longname);
    longname[STUBFS_NAME_MAX + 1u] = '\0';
    CHECK(lookup(FS_ROOT, longname, FS_CREAT | FS_WRITE, &n) == ENAMETOOLONG && fs_mkdir(FS_ROOT, longname, 0755) == ENAMETOOLONG);
    longname[STUBFS_NAME_MAX] = '\0';
    CHECK(lookup(FS_ROOT, longname, FS_CREAT | FS_WRITE, &n) == 0 && at(longname) == n);
    /* A directory for writing; the mode bits (one user: the owner's). */
    CHECK(lookup(FS_ROOT, "a", FS_WRITE, &n) == EISDIR && lookup(FS_ROOT, "a", FS_TRUNC, &n) == EISDIR);
    CHECK(fs_chmod(f, 0400) == 0 && lookup(FS_ROOT, "a/b/f", FS_READ, &n) == 0 && lookup(FS_ROOT, "a/b/f", FS_WRITE, &n) == EACCES &&
          lookup(FS_ROOT, "a/b/f", FS_EXEC, &n) == EACCES);
    CHECK(fs_chmod(f, 0300) == 0 && lookup(FS_ROOT, "a/b/f", FS_READ, &n) == EACCES && lookup(FS_ROOT, "a/b/f", FS_WRITE | FS_EXEC, &n) == 0);
    CHECK(S_ISREG(fs_nodes[f].mode) && (fs_nodes[f].mode & 07777) == 0300);
    /* A directory removed while it is open (held): nothing is found in
     * it, nothing made in it, and its ".." leads nowhere. */
    uint32_t gone = 0;
    CHECK(fs_mkdir(a, "gone", 0755) == 0 && (gone = at("a/gone")) != 999);
    fs_hold(gone);
    CHECK(fs_rmdir(a, "gone") == 0 && fs_nodes[gone].used && !fs_dir_live(gone) && fs_dir_live(a));
    /* (its entry in the table may be another's parent's by now) */
    CHECK(lookup(gone, "..", 0, &n) == ENOENT && lookup(gone, "../b", 0, &n) == ENOENT && lookup(gone, ".", 0, &n) == 0 && n == gone);
    CHECK(lookup(gone, "x", FS_CREAT | FS_WRITE, &n) == ENOENT && fs_mkdir(gone, "x", 0755) == ENOENT && fs_check());
    fs_release(gone);
    CHECK(!fs_nodes[gone].used && fs_check());
}

static void test_names(void)
{
    fs_init();
    uint32_t n = 0, d = 0, sub = 0, one = 0, two = 0;
    int c;
    CHECK(fs_mkdir(FS_ROOT, "d", 0755) == 0 && fs_mkdir(FS_ROOT, "d", 0755) == EEXIST && (d = at("d")) != 999);
    CHECK(fs_mkdir(FS_ROOT, ".", 0755) == EEXIST && fs_mkdir(FS_ROOT, "..", 0755) == EEXIST && fs_mkdir(FS_ROOT, "", 0755) == EINVAL &&
          fs_mkdir(FS_ROOT, "a/b", 0755) == EINVAL);
    CHECK(fs_nodes[d].nlink == 2 && fs_nodes[FS_ROOT].nlink == 3);
    CHECK(fs_lookup(d, "one", FS_CREAT | FS_WRITE, 0644, &one, &c) == 0 && fs_write(one, 0, "1", 1) == 0);
    CHECK(fs_lookup(d, "two", FS_CREAT | FS_WRITE, 0644, &two, &c) == 0 && fs_write(two, 0, "22", 2) == 0);
    CHECK(fs_mkdir(d, "sub", 0700) == 0 && (sub = at("d/sub")) != 999 && fs_nodes[d].nlink == 3);
    /* readdir's order: ".", "..", then the names; each once. */
    const char *nm;
    int cur = 0, k = 0;
    char got[200] = "";
    while (fs_dir_next(d, &cur, &nm, &n)) {
        CHECK((k == 0 && n == d) || (k == 1 && n == FS_ROOT) || (k > 1 && at("d") == d));
        snprintf(got + strlen(got), sizeof got - strlen(got), "%s ", nm);
        k++;
    }
    CHECK(k == 5 && strcmp(got, ". .. one two sub ") == 0 && !fs_dir_next(d, &cur, &nm, &n));
    cur = 0;
    CHECK(fs_dir_next(FS_ROOT, &cur, &nm, &n) && n == FS_ROOT && fs_dir_next(FS_ROOT, &cur, &nm, &n) && strcmp(nm, "..") == 0 &&
          n == FS_ROOT); /* the root's ".." is the root */
    /* rmdir, unlink. */
    CHECK(fs_rmdir(FS_ROOT, "d") == ENOTEMPTY && fs_unlink(d, "sub") == EPERM && fs_rmdir(d, "one") == ENOTDIR);
    CHECK(fs_rmdir(d, "none") == ENOENT && fs_unlink(d, "none") == ENOENT && fs_unlink(d, ".") == EINVAL &&
          fs_rmdir(d, "..") == EINVAL && fs_unlink(one, "x") == ENOTDIR);
    /* rename: a new name, onto a file, a directory elsewhere and back,
     * not into itself, onto itself. */
    CHECK(fs_rename(d, "one", d, "uno", 0) == 0 && at("d/one") == 999 && at("d/uno") == one && fs_check());
    CHECK(fs_rename(d, "uno", d, "two", 1) == EEXIST && fs_rename(d, "uno", d, "two", 0) == 0 && at("d/two") == one &&
          !fs_nodes[two].used && holds(one, "1") && fs_check());
    CHECK(fs_rename(d, "sub", FS_ROOT, "moved", 0) == 0 && at("moved") == sub && fs_nodes[sub].parent == FS_ROOT &&
          fs_nodes[d].nlink == 2 && fs_nodes[FS_ROOT].nlink == 4 && at("moved/..") == FS_ROOT && fs_check());
    CHECK(fs_rename(FS_ROOT, "moved", sub, "in", 0) == EINVAL && fs_rename(FS_ROOT, "d", sub, "in", 0) == 0 &&
          at("moved/in") == d && fs_rename(sub, "in", d, "x", 0) == EINVAL && fs_check());
    CHECK(fs_rename(sub, "in", FS_ROOT, "d", 0) == 0 && fs_rename(FS_ROOT, "moved", d, "sub", 0) == 0 && at("d/sub") == sub &&
          at("d/sub/..") == d && fs_check());
    CHECK(fs_rename(d, "two", d, "two", 0) == 0 && at("d/two") == one);
    CHECK(fs_rename(d, "two", d, "sub", 0) == EISDIR && fs_rename(d, "sub", d, "two", 0) == ENOTDIR &&
          fs_rename(d, "none", d, "x", 0) == ENOENT);
    uint32_t full = 0;
    CHECK(fs_mkdir(FS_ROOT, "full", 0755) == 0 && (full = at("full")) != 999 && fs_mkdir(full, "x", 0755) == 0);
    CHECK(fs_rename(d, "sub", FS_ROOT, "full", 0) == ENOTEMPTY && fs_rmdir(full, "x") == 0 &&
          fs_rename(d, "sub", FS_ROOT, "full", 0) == 0 && at("full") == sub && !fs_nodes[full].used && fs_check());
    /* link: st_nlink, the file lives on under its other name; over a name. */
    CHECK(fs_link(d, one, "deux", 1) == 0 && fs_nodes[one].nlink == 2 && fs_link(d, one, "deux", 1) == EEXIST &&
          fs_link(d, sub, "dir", 0) == EPERM);
    CHECK(fs_unlink(d, "two") == 0 && fs_nodes[one].used && fs_nodes[one].nlink == 1 && holds(at("d/deux"), "1"));
    CHECK(fs_lookup(d, "other", FS_CREAT | FS_WRITE, 0644, &two, &c) == 0 && fs_link(d, one, "other", 0) == 0 &&
          at("d/other") == one && !fs_nodes[two].used && fs_nodes[one].nlink == 2 && fs_check());
    /* fs_uncreate: a file just made, unmade. */
    CHECK(fs_lookup(d, "half", FS_CREAT | FS_WRITE, 0644, &n, &c) == 0 && c);
    fs_uncreate(n);
    CHECK(at("d/half") == 999 && !fs_nodes[n].used && fs_check());
}

static void test_pool(void)
{
    fs_init();
    uint32_t a = 0, b = 0;
    int c;
    static char page[STUBFS_PAGE];
    memset(page, 'p', sizeof page);
    CHECK(fs_lookup(FS_ROOT, "a", FS_CREAT | FS_WRITE, 0644, &a, &c) == 0 && fs_lookup(FS_ROOT, "b", FS_CREAT | FS_WRITE, 0644, &b, &c) == 0);
    /* Pages as bytes need them; a hole reads as zeros. */
    CHECK(fs_write(a, 0, "x", 1) == 0 && fs_pool_used == 1 && fs_nodes[a].size == 1);
    CHECK(fs_write(a, STUBFS_PAGE - 1u, "yz", 2) == 0 && fs_pool_used == 2 && fs_nodes[a].size == STUBFS_PAGE + 1u);
    const char *p;
    CHECK(fs_readable(a, 0, 10, &p) == 10 && p[0] == 'x' && p[1] == 0 && p[9] == 0);
    CHECK(fs_readable(a, STUBFS_PAGE - 1u, 10, &p) == 2 && memcmp(p, "yz", 2) == 0 && fs_readable(a, STUBFS_PAGE + 1u, 10, &p) == 0 &&
          fs_readable(a, 1u << 30, 10, &p) == 0);
    /* Down, and up again with zeros. */
    CHECK(fs_resize(a, 1) == 0 && fs_pool_used == 1 && fs_resize(a, 3u * STUBFS_PAGE) == 0 && fs_pool_used == 3);
    CHECK(fs_readable(a, 0, 3u * STUBFS_PAGE, &p) == 3u * STUBFS_PAGE && p[0] == 'x' && p[1] == 0 && p[STUBFS_PAGE - 1u] == 0 &&
          p[STUBFS_PAGE] == 0);
    CHECK(fs_resize(a, 0) == 0 && fs_pool_used == 0 && fs_nodes[a].data == NULL && fs_check());
    /* Writes until ENOSPC: every page of the pool, no more; the file is
     * whole and what failed left nothing. (At most twice the pool: a
     * tree with no limit must fail the check below, not write until the
     * host has no memory left, as this loop did until 2026-12-31.) */
    unsigned wrote = 0;
    int e = 0;
    while (wrote < 2u * STUBFS_POOL_PAGES && (e = fs_write(a, (size_t)wrote * STUBFS_PAGE, page, sizeof page)) == 0) {
        wrote++;
    }
    CHECK(e == ENOSPC && wrote == STUBFS_POOL_PAGES && fs_pool_used == STUBFS_POOL_PAGES);
    CHECK(fs_nodes[a].size == (size_t)STUBFS_POOL_PAGES * STUBFS_PAGE && fs_write(b, 0, "x", 1) == ENOSPC && fs_nodes[b].size == 0);
    CHECK(fs_resize(b, 1) == ENOSPC && fs_write(a, 5, "in place", 8) == 0 && fs_check());
    CHECK(fs_readable(a, (size_t)STUBFS_POOL_PAGES * STUBFS_PAGE - 1u, 5, &p) == 1 && *p == 'p');
    /* A directory needs no page; a write of nothing none. */
    CHECK(fs_mkdir(FS_ROOT, "d", 0755) == 0 && fs_write(b, 100, "", 0) == 0 && fs_nodes[b].size == 0);
    /* One page back is one page to have. */
    CHECK(fs_resize(a, (size_t)(STUBFS_POOL_PAGES - 1u) * STUBFS_PAGE) == 0 && fs_write(b, 0, "x", 1) == 0 && fs_write(b, STUBFS_PAGE, "x", 1) == ENOSPC);
    /* unlink gives the pages back (at the last hold's release). */
    fs_hold(a);
    CHECK(fs_unlink(FS_ROOT, "a") == 0 && fs_pool_used == STUBFS_POOL_PAGES);
    fs_release(a);
    CHECK(fs_pool_used == 1 && fs_unlink(FS_ROOT, "b") == 0 && fs_pool_used == 0 && fs_check());
    /* Past the pool's size at all: ENOSPC too; past any size: EFBIG; a
     * directory: not a file. */
    CHECK(fs_lookup(FS_ROOT, "a", FS_CREAT | FS_WRITE, 0644, &a, &c) == 0);
    CHECK(fs_resize(a, (size_t)STUBFS_POOL_PAGES * STUBFS_PAGE + 1u) == ENOSPC && fs_write(a, (size_t)-4, "12345678", 8) == EFBIG &&
          fs_resize(a, (size_t)-1) == EFBIG && fs_write(a, (size_t)1 << 62, "x", 1) == ENOSPC);
    CHECK(fs_resize(at("d"), 0) == EINVAL && fs_write(at("d"), 0, "x", 1) == EISDIR && fs_pool_used == 0);
    /* O_TRUNC empties. */
    CHECK(fs_write(a, 0, page, sizeof page) == 0 && fs_lookup(FS_ROOT, "a", FS_WRITE | FS_TRUNC, 0, &b, &c) == 0 && b == a &&
          fs_nodes[a].size == 0 && fs_pool_used == 0 && fs_check());
}

/* The read-only part: nothing of an archive's file changes (EACCES), its
 * directories take new names but stay. */
static void test_readonly(void)
{
    ar_reset();
    ar_add("ro.txt", NULL, '0', 0666, "fixed", 5);
    ar_add("dir/", NULL, '5', 0755, NULL, 0);
    ar_add("dir/in", NULL, '0', 0644, "inside", 6);
    ar_add("empty/", NULL, '5', 0755, NULL, 0);
    ar_end();
    CHECK(load() == 4);
    static char before[sizeof ar];
    memcpy(before, ar, sizeof ar);
    uint32_t ro = at("ro.txt"), dir = at("dir"), n = 0, w = 0;
    int c;
    CHECK(ro != 999 && fs_nodes[ro].ro);
    /* The mode says rw-rw-rw-; the part is read-only all the same. */
    CHECK(fs_write(ro, 0, "WRITE", 5) == EACCES && fs_write(ro, 5, "more", 4) == EACCES && fs_write(ro, 0, "", 0) == EACCES);
    CHECK(fs_resize(ro, 0) == EACCES && fs_resize(ro, 100) == EACCES && fs_chmod(ro, 0600) == EACCES);
    CHECK(lookup(FS_ROOT, "ro.txt", FS_WRITE, &n) == EACCES && lookup(FS_ROOT, "ro.txt", FS_READ | FS_WRITE, &n) == EACCES &&
          lookup(FS_ROOT, "ro.txt", FS_READ | FS_TRUNC, &n) == EACCES && lookup(FS_ROOT, "ro.txt", FS_CREAT | FS_WRITE, &n) == EACCES);
    CHECK(lookup(FS_ROOT, "ro.txt", FS_READ, &n) == 0 && n == ro);
    CHECK(fs_unlink(FS_ROOT, "ro.txt") == EACCES && fs_rename(FS_ROOT, "ro.txt", FS_ROOT, "x", 0) == EACCES &&
          fs_rename(FS_ROOT, "ro.txt", dir, "x", 0) == EACCES);
    CHECK(fs_lookup(FS_ROOT, "w", FS_CREAT | FS_WRITE, 0644, &w, &c) == 0 && fs_rename(FS_ROOT, "w", FS_ROOT, "ro.txt", 0) == EACCES &&
          fs_link(FS_ROOT, w, "ro.txt", 0) == EACCES && at("ro.txt") == ro);
    CHECK(fs_rmdir(FS_ROOT, "empty") == EACCES && fs_rename(FS_ROOT, "dir", FS_ROOT, "dir2", 0) == EACCES &&
          fs_rename(FS_ROOT, "empty", FS_ROOT, "e2", 0) == EACCES && fs_chmod(dir, 0700) == EACCES);
    CHECK(holds(ro, "fixed") && fs_nodes[ro].size == 5 && (fs_nodes[ro].mode & 07777) == 0666 && fs_nodes[ro].nlink == 1);
    CHECK(memcmp(before, ar, sizeof ar) == 0 && fs_pool_used == 0 && fs_check());
    /* A new, writable file in one of its directories; a link to one of its
     * files is a name more, the file as fixed. */
    CHECK(fs_lookup(dir, "new", FS_CREAT | FS_WRITE, 0644, &n, &c) == 0 && c && !fs_nodes[n].ro && fs_write(n, 0, "ok", 2) == 0 &&
          fs_unlink(dir, "new") == 0);
    CHECK(fs_link(dir, ro, "alias", 1) == 0 && fs_nodes[ro].nlink == 2 && fs_write(at("dir/alias"), 0, "W", 1) == EACCES &&
          fs_unlink(dir, "alias") == EACCES);
    CHECK(memcmp(before, ar, sizeof ar) == 0 && fs_check());
}

/* A seeded run of every operation on a few names, the invariants checked
 * after each; at the end everything removed gives the pool and the table
 * back. */
static uint64_t rng;
static unsigned rnd(unsigned n)
{
    rng = rng * 6364136223846793005ull + 1442695040888963407ull;
    return (unsigned)(rng >> 33) % n;
}

static void test_random(unsigned seed)
{
    static const char *nm[] = {"a", "b", "c", "d", "e"};
    static const char *paths[] = {"a", "b/c", "../a/b", "a/../b", "c/./d", "a/b/c/d", "/e", "b/..", "../../c/d/e", "a/"};
    rng = seed * 2654435761u + 1u;
    ar_reset();
    ar_add("ro", NULL, '0', 0644, "read-only", 9);
    ar_add("rd/", NULL, '5', 0755, NULL, 0);
    ar_end();
    CHECK(load() == 2);
    uint32_t held[8];
    unsigned nheld = 0;
    static char data[3 * STUBFS_PAGE];
    memset(data, 'r', sizeof data);
    for (unsigned step = 0; step < 3000; step++) {
        /* A directory to work in: the root, or one found by a path. */
        uint32_t dir = FS_ROOT, n = 0, m = 0;
        int c;
        if (rnd(3) != 0 && lookup(FS_ROOT, paths[rnd(10)], 0, &n) == 0 && S_ISDIR(fs_nodes[n].mode)) {
            dir = n;
        }
        const char *x = nm[rnd(5)], *y = nm[rnd(5)];
        switch (rnd(12)) {
        case 0:
            (void)fs_mkdir(dir, x, 0755);
            break;
        case 1:
            (void)fs_rmdir(dir, x);
            break;
        case 2:
            (void)fs_unlink(dir, x);
            break;
        case 3:
            if (fs_lookup(dir, paths[rnd(10)], FS_CREAT | FS_WRITE | (rnd(4) == 0 ? FS_TRUNC : 0) | (rnd(4) == 0 ? FS_EXCL : 0), 0644, &n,
                          &c) == 0 && nheld < 8 && rnd(2) == 0) {
                fs_hold(n);
                held[nheld++] = n;
            }
            break;
        case 4:
            if (lookup(dir, x, 0, &n) == 0 && S_ISREG(fs_nodes[n].mode)) {
                int e = fs_write(n, rnd(4u * STUBFS_PAGE), data, rnd(sizeof data));
                CHECK(e == 0 || e == ENOSPC || (e == EACCES && fs_nodes[n].ro));
            }
            break;
        case 5:
            if (lookup(dir, x, 0, &n) == 0) {
                (void)fs_resize(n, rnd(5u * STUBFS_PAGE));
            }
            break;
        case 6:
            if (lookup(FS_ROOT, paths[rnd(10)], 0, &m) == 0 && S_ISDIR(fs_nodes[m].mode)) {
                (void)fs_rename(dir, x, m, y, (int)rnd(2));
            }
            break;
        case 7:
            if (lookup(dir, x, 0, &n) == 0 && lookup(FS_ROOT, paths[rnd(10)], 0, &m) == 0) {
                (void)fs_link(m, n, y, (int)rnd(2));
            }
            break;
        case 8:
            if (nheld != 0) {
                fs_release(held[--nheld]);
            }
            break;
        case 9:
            if (nheld != 0 && S_ISREG(fs_nodes[held[nheld - 1u]].mode)) {
                (void)fs_write(held[nheld - 1u], 0, data, rnd(STUBFS_PAGE)); /* maybe unlinked: still a file */
            }
            break;
        case 10:
            (void)fs_rename(FS_ROOT, "ro", dir, x, 0); /* never moves */
            (void)fs_rmdir(FS_ROOT, "rd");
            break;
        default:
            if (fs_mkfile(dir, 0600, &n) == 0) {
                if (nheld < 8) {
                    held[nheld++] = n;
                } else {
                    fs_release(n);
                }
            }
        }
        if (!fs_check()) {
            CHECK(fs_check());
            printf("test-fstree: (seed %u, step %u)\n", seed, step);
            return;
        }
        /* Wherever a path leads, it is a node of the tree. */
        if (lookup(dir, paths[rnd(10)], 0, &n) == 0) {
            CHECK(n < STUBFS_NODES && fs_nodes[n].used);
        }
        CHECK(lookup(dir, "../../../../../..", 0, &n) == 0 && n == FS_ROOT);
    }
    CHECK(holds(at("ro"), "read-only") && S_ISDIR(fs_nodes[at("rd")].mode));
    /* Everything let go and removed: the pool and the table come back. */
    while (nheld != 0) {
        fs_release(held[--nheld]);
    }
    for (unsigned pass = 0; pass < STUBFS_NODES; pass++) {
        for (uint32_t i = 0; i < STUBFS_NAMES; i++) {
            if (fs_names[i].used) {
                uint32_t d = fs_names[i].dir;
                char name[STUBFS_NAME_MAX + 1u];
                strcpy(name, fs_names[i].name);
                if (fs_unlink(d, name) != 0) {
                    (void)fs_rmdir(d, name);
                }
            }
        }
    }
    /* What is left: the archive's two, and links to its file. */
    unsigned used = 0;
    for (uint32_t i = 0; i < STUBFS_NODES; i++) {
        used += fs_nodes[i].used;
        CHECK(!fs_nodes[i].used || i == FS_ROOT || fs_nodes[i].ro);
    }
    CHECK(used == 3 && fs_pool_used == 0 && fs_check());
}

int main(int argc, char **argv)
{
    test_archive_good();
    test_archive_bad();
    if (argc > 1) {
        test_archive_tar(argv[1]);
    }
    test_nodes();
    test_paths();
    test_names();
    test_pool();
    test_readonly();
    unsigned seeds = argc > 2 ? (unsigned)atoi(argv[2]) : 20;
    for (unsigned s = 1; s <= seeds; s++) {
        test_random(s);
    }
    printf("test-fstree: %u checks, %u failed\n", checks, failed);
    return failed != 0;
}
