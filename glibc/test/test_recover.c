// SPDX-License-Identifier: GPL-3.0-only
/* Host tests of the client-recovery skeleton (../sysdeps/joist/
 * joist-recover.c, its first part: Phase 7 step 8): the table's life, the
 * paths as open and openat build them, the bounds, the offset a reply
 * reports, and the entry point's verdict by class and for a lost reply.
 * The part that is libc's (the lock, io_stat, the places glibc calls) is
 * glibctest's `recover' mode, on Joist. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "joist-recover.h"

static int checks, failed;
#define CHECK(c) do { \
    checks++; \
    if (!(c)) { failed++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } \
} while (0)

/* The message ids the tests name (rpc-class.def has them; the build checks
 * the table against the stubs). */
enum {
    ID_IO_WRITE = 21000, ID_IO_READ = 21001, ID_IO_SEEK = 21002,
    ID_IO_STAT = 21013, ID_DIR_LOOKUP = 20018, ID_DIR_UNLINK = 20022,
    ID_PROC_DOSTOP = 24021, ID_NONE = 7, ID_IO_READ_REPLY = 21101,
};

static struct jr_ident ident(uint64_t ino, uint64_t gen, uint32_t mode, uint64_t nlink)
{
    struct jr_ident id = { 1, ino, gen, mode, nlink, 0 };
    return id;
}

static char *dup_str(const char *s)
{
    char *p = malloc(strlen(s) + 1);
    if (p == NULL)
        abort();
    strcpy(p, s);
    return p;
}

/* A table with every record and its count checked against a plain array. */
#define MODEL 4096
static uint32_t model_refs[MODEL];

static void model_check(struct jr_table *t)
{
    uint32_t used = 0;
    for (uint32_t p = 1; p < MODEL; p++) {
        struct jr_record *r = jr_find(t, p);
        if (model_refs[p] == 0) {
            CHECK(r == NULL);
        } else {
            used++;
            CHECK(r != NULL && r->port == p && r->refs == model_refs[p]);
        }
    }
    CHECK(t->used == used);
    uint32_t in_slots = 0;
    for (uint32_t i = 0; i < t->cap; i++)
        if (t->slot[i].port != 0)
            in_slots++;
    CHECK(in_slots == used);
}

static uint64_t rng_state = 0x9e3779b97f4a7c15ull;
static uint32_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state >> 32);
}

/* ---- the table's life ---- */

static void test_table(void)
{
    struct jr_record slots[8];
    struct jr_table t;
    jr_table_init(&t, slots, 8);
    CHECK(t.cap == 8 && t.used == 0 && t.rootgen == 0);
    CHECK(jr_find(&t, 5) == NULL);
    CHECK(jr_find(&t, 0) == NULL);
    CHECK(jr_ref(&t, 0, 0, JR_WHY_NO_PATH) == NULL);

    /* A description made: one descriptor holds it, nothing is known of it. */
    struct jr_record *r = jr_ref(&t, 5, O_RDWR | O_APPEND, JR_WHY_NO_PATH);
    CHECK(r != NULL && r == jr_find(&t, 5));
    CHECK(r->port == 5 && r->refs == 1 && t.used == 1);
    CHECK(r->class == JR_UNRECOVERABLE && r->why == JR_WHY_NO_PATH);
    CHECK(r->state == JR_LIVE && !r->described && !r->has_ident);
    CHECK(r->offset == JR_NO_OFFSET && r->path == NULL);
    CHECK(r->flags == (O_RDWR | O_APPEND) && r->modes == O_APPEND);
    CHECK(r->auth.known == 0 && r->auth.handle == 0);  /* empty until Phase 8 */
    CHECK(r->attempts == 0);

    /* dup: the same description, counted. */
    CHECK(jr_ref(&t, 5, 0, JR_WHY_NO_PATH) == r && r->refs == 2 && t.used == 1);
    CHECK(r->flags == (O_RDWR | O_APPEND));     /* a dup changes nothing of it */
    r->path = dup_str("/a");
    CHECK(jr_unref(&t, 5) == NULL);             /* one descriptor left */
    CHECK(jr_find(&t, 5) == r && r->refs == 1);
    char *p = jr_unref(&t, 5);                  /* the last: the record goes */
    CHECK(p != NULL && strcmp(p, "/a") == 0);
    free(p);
    CHECK(jr_find(&t, 5) == NULL && t.used == 0);
    CHECK(jr_unref(&t, 5) == NULL && t.used == 0);  /* no record: nothing */

    /* An inherited one says so from the start. */
    r = jr_ref(&t, 9, 0, JR_WHY_INHERITED);
    CHECK(r != NULL && r->class == JR_UNRECOVERABLE && r->why == JR_WHY_INHERITED);
    CHECK(jr_unref(&t, 9) == NULL && t.used == 0);

    /* Full: no record, and nothing else is disturbed. */
    for (uint32_t i = 1; i <= 8; i++)
        CHECK(jr_ref(&t, i * 8, 0, JR_WHY_NO_PATH) != NULL);    /* one home */
    CHECK(t.used == 8);
    CHECK(jr_ref(&t, 100, 0, JR_WHY_NO_PATH) == NULL);
    CHECK(t.used == 8 && jr_find(&t, 100) == NULL);
    CHECK(jr_ref(&t, 16, 0, JR_WHY_NO_PATH) != NULL);   /* one it has: counted */
    CHECK(jr_find(&t, 16)->refs == 2);
    CHECK(jr_unref(&t, 16) == NULL);
    /* Taken out of the middle of a run: the rest is still found. */
    CHECK(jr_unref(&t, 24) == NULL && t.used == 7);
    for (uint32_t i = 1; i <= 8; i++)
        CHECK((jr_find(&t, i * 8) != NULL) == (i != 3));
    CHECK(jr_unref(&t, 8) == NULL && jr_unref(&t, 64) == NULL);
    for (uint32_t i = 1; i <= 8; i++)
        CHECK((jr_find(&t, i * 8) != NULL) == (i != 3 && i != 1 && i != 8));

    /* Grown: every record in the larger table, as it was. */
    struct jr_record more[32];
    jr_find(&t, 40)->offset = 77;
    t.rootgen = 3;
    CHECK(jr_table_grow(&t, more, 8) == NULL && t.slot == slots);   /* not larger */
    CHECK(jr_table_grow(&t, more, 4) == NULL && t.cap == 8);
    CHECK(jr_table_grow(&t, more, 32) == slots);
    CHECK(t.slot == more && t.cap == 32 && t.used == 5 && t.rootgen == 3);
    for (uint32_t i = 1; i <= 8; i++)
        CHECK((jr_find(&t, i * 8) != NULL) == (i != 3 && i != 1 && i != 8));
    CHECK(jr_find(&t, 40)->offset == 77 && jr_find(&t, 40)->refs == 1);
}

static void test_table_random(void)
{
    enum { CAP0 = 16, CAPMAX = 1024 };
    struct jr_record *slots = malloc(CAP0 * sizeof *slots);
    struct jr_table t;
    if (slots == NULL)
        abort();
    jr_table_init(&t, slots, CAP0);
    memset(model_refs, 0, sizeof model_refs);
    uint32_t refused = 0;
    for (int step = 0; step < 60000; step++) {
        /* Ports that share homes, so that runs form and wrap. */
        uint32_t port = 1 + (rng() % 200) * (rng() % 4 == 0 ? 16 : 1);
        if (port >= MODEL)
            continue;
        if (rng() % 100 < 55) {
            /* glibc's rule: larger when half is used, up to a bound. */
            if (t.used >= t.cap / 2 && t.cap < CAPMAX && rng() % 4 != 0) {
                struct jr_record *n = malloc((size_t)t.cap * 2 * sizeof *n);
                if (n == NULL)
                    abort();
                struct jr_record *old = jr_table_grow(&t, n, t.cap * 2);
                CHECK(old == slots);
                free(old);
                slots = n;
            }
            struct jr_record *r = jr_ref(&t, port, 0, JR_WHY_NO_PATH);
            if (r != NULL)
                model_refs[port]++;
            else {
                refused++;
                CHECK(t.used == t.cap && model_refs[port] == 0);
            }
        } else {
            char *p = jr_unref(&t, port);
            CHECK(p == NULL);
            if (model_refs[port] > 0)
                model_refs[port]--;
        }
        if (step % 500 == 0)
            model_check(&t);
    }
    model_check(&t);
    /* A small table that fills: every refusal is a description with no
     * record, and the ones it has stay right. */
    struct jr_record small[4];
    jr_table_init(&t, small, 4);
    memset(model_refs, 0, sizeof model_refs);
    refused = 0;
    for (int step = 0; step < 20000; step++) {
        uint32_t port = 1 + rng() % 12;
        if (rng() % 2) {
            if (jr_ref(&t, port, 0, JR_WHY_NO_PATH) != NULL)
                model_refs[port]++;
            else {
                refused++;
                CHECK(t.used == 4 && model_refs[port] == 0);
            }
        } else {
            (void)jr_unref(&t, port);
            if (model_refs[port] > 0)
                model_refs[port]--;
        }
        model_check(&t);
    }
    CHECK(refused > 0);
    free(slots);
}

/* ---- paths ---- */

static void test_join(void)
{
    char out[32];
    CHECK(jr_path_join(out, sizeof out, "/", "a") == 2 && strcmp(out, "/a") == 0);
    CHECK(jr_path_join(out, sizeof out, "/d", "a") == 4 && strcmp(out, "/d/a") == 0);
    CHECK(jr_path_join(out, sizeof out, "/d/", "a") == 4 && strcmp(out, "/d/a") == 0);
    CHECK(jr_path_join(out, sizeof out, "/d", "a/b") == 6 && strcmp(out, "/d/a/b") == 0);
    /* From the root: the directory doesn't count. */
    CHECK(jr_path_join(out, sizeof out, "/d", "/x/y") == 4 && strcmp(out, "/x/y") == 0);
    CHECK(jr_path_join(out, sizeof out, "/d", "///x") == 2 && strcmp(out, "/x") == 0);
    CHECK(jr_path_join(out, sizeof out, "/d", "/") == 1 && strcmp(out, "/") == 0);
    /* The directory itself (fchdir's look-up of ""). */
    CHECK(jr_path_join(out, sizeof out, "/d", "") == 2 && strcmp(out, "/d") == 0);
    /* Nothing is resolved: the same text walks the same way again. */
    CHECK(jr_path_join(out, sizeof out, "/d", "../e/./f") == 11
          && strcmp(out, "/d/../e/./f") == 0);
    /* The bound, to the byte: 31 characters and the end fit in 32. */
    char name[40];
    memset(name, 'n', sizeof name);
    name[29] = '\0';                            /* "/d" + "/" + 28 = 31 */
    name[28] = '\0';
    CHECK(jr_path_join(out, sizeof out, "/d", name) == 31 && strlen(out) == 31);
    name[28] = 'n';                             /* one more: 32 */
    CHECK(jr_path_join(out, sizeof out, "/d", name) == -1);
    memset(name, 'n', sizeof name);
    name[0] = '/';
    name[31] = '\0';                            /* absolute, 31 */
    CHECK(jr_path_join(out, sizeof out, "/d", name) == 31);
    name[31] = 'n';
    name[32] = '\0';                            /* absolute, 32 */
    CHECK(jr_path_join(out, sizeof out, "/d", name) == -1);
    /* A directory that alone is too long, or leaves no room for the slash. */
    memset(name, 'd', sizeof name);
    name[0] = '/';
    name[32] = '\0';
    CHECK(jr_path_join(out, sizeof out, name, "") == -1);
    name[31] = '\0';
    CHECK(jr_path_join(out, sizeof out, name, "") == 31);
    CHECK(jr_path_join(out, sizeof out, name, "a") == -1);
    name[30] = '\0';
    CHECK(jr_path_join(out, sizeof out, name, "a") == -1);     /* 30 + / + a = 32 */
    name[29] = '\0';
    CHECK(jr_path_join(out, sizeof out, name, "a") == 31);
}

/* open and openat as glibc's part does them: the path from the directory's
 * own record, then the record described. */
static struct jr_table T;
static struct jr_record Root, Cwd;

static struct jr_record *open_at(int at_cwd, uint32_t dirport, const char *name,
                                 uint32_t port, int flags, const struct jr_ident *id)
{
    char buf[JR_PATH_MAX];
    int why;
    int n = jr_path_from(&T, &Root, &Cwd, at_cwd, dirport, name, buf, sizeof buf, &why);
    struct jr_record *r = jr_ref(&T, port, flags, JR_WHY_NO_PATH);
    if (r == NULL)
        return NULL;
    if (!r->described)
        jr_describe(r, n >= 0 ? dup_str(buf) : NULL, why, flags, id, T.rootgen, 0);
    return r;
}

static void close_port(uint32_t port)
{
    free(jr_unref(&T, port));
}

static void world(struct jr_record *slots, uint32_t cap)
{
    struct jr_ident rid = ident(2, 1, S_IFDIR | 0755, 3);
    jr_table_init(&T, slots, cap);
    memset(&Root, 0, sizeof Root);
    memset(&Cwd, 0, sizeof Cwd);
    /* At the start: both inherited across exec; the root is "/" by
     * definition, the current directory's path known only if it is the root. */
    CHECK(jr_set_dir(&Root, 3, dup_str("/"), JR_WHY_NO_MEMORY, &rid, 0, 1) == NULL);
    CHECK(jr_set_dir(&Cwd, 3, dup_str("/"), JR_WHY_INHERITED, &rid, 0, 1) == NULL);
}

static void unworld(void)
{
    free(Root.path);
    free(Cwd.path);
}

static void test_paths(void)
{
    struct jr_record slots[64];
    world(slots, 64);
    CHECK(Root.class == JR_UNRECOVERABLE && Root.why == JR_WHY_INHERITED);
    CHECK(strcmp(Root.path, "/") == 0 && Root.has_ident && Root.gen == 1);
    CHECK(Cwd.class == JR_UNRECOVERABLE && Cwd.why == JR_WHY_INHERITED);

    struct jr_ident f = ident(10, 7, S_IFREG | 0644, 1);
    struct jr_ident d = ident(11, 8, S_IFDIR | 0755, 2);

    /* open ("/etc/motd"), open ("notes") with the cwd at the root. */
    struct jr_record *r = open_at(1, 0, "/etc/motd", 20, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/etc/motd") == 0);
    CHECK(r->class == JR_RECOVERABLE && r->why == JR_WHY_FILE && r->described);
    CHECK(r->has_ident && r->ino == 10 && r->gen == 7 && r->offset == 0);
    CHECK(r->rootgen == 0 && r->state == JR_LIVE);
    r = open_at(1, 0, "notes", 21, O_RDWR, &f);
    CHECK(r != NULL && strcmp(r->path, "/notes") == 0 && r->class == JR_RECOVERABLE);

    /* A directory opened, then openat under it, and under that. */
    struct jr_record *dir = open_at(1, 0, "/srv/data", 22, O_RDONLY | O_DIRECTORY, &d);
    CHECK(dir != NULL && dir->class == JR_RECOVERABLE && strcmp(dir->path, "/srv/data") == 0);
    r = open_at(0, 22, "logs/today", 23, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/srv/data/logs/today") == 0);
    CHECK(r->class == JR_RECOVERABLE);
    r = open_at(0, 22, "sub", 24, O_RDONLY | O_DIRECTORY, &d);
    CHECK(r != NULL && strcmp(r->path, "/srv/data/sub") == 0);
    r = open_at(0, 24, "../x", 25, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/srv/data/sub/../x") == 0);
    /* An absolute name under a directory descriptor is from the root. */
    r = open_at(0, 22, "/abs", 26, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/abs") == 0);
    /* openat under a descriptor that is no description of this table. */
    r = open_at(0, 999, "f", 27, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL && r->class == JR_UNRECOVERABLE
          && r->why == JR_WHY_DIR_UNKNOWN && r->described && r->has_ident);
    /* ... or under one that has no path itself (inherited, a pipe). */
    CHECK(jr_ref(&T, 30, 0, JR_WHY_INHERITED) != NULL);
    r = open_at(0, 30, "f", 31, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL && r->why == JR_WHY_DIR_UNKNOWN);
    r = open_at(0, 27, "g", 32, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL && r->why == JR_WHY_DIR_UNKNOWN);

    /* chdir ("/srv/data"): relative opens are from there. */
    char buf[64];
    int why;
    int n = jr_path_from(&T, &Root, &Cwd, 1, 0, "/srv/data", buf, sizeof buf, &why);
    CHECK(n == 9);
    char *old = jr_set_dir(&Cwd, 40, dup_str(buf), why, &d, T.rootgen, 0);
    CHECK(old != NULL && strcmp(old, "/") == 0);
    free(old);
    CHECK(Cwd.class == JR_RECOVERABLE && Cwd.port == 40 && strcmp(Cwd.path, "/srv/data") == 0);
    r = open_at(1, 0, "rel", 41, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/srv/data/rel") == 0);
    /* fchdir (fd of "/srv/data/sub"): the look-up of "" under it. */
    n = jr_path_from(&T, &Root, &Cwd, 0, 24, "", buf, sizeof buf, &why);
    CHECK(n == 13 && strcmp(buf, "/srv/data/sub") == 0);
    free(jr_set_dir(&Cwd, 42, dup_str(buf), why, &d, T.rootgen, 0));
    r = open_at(1, 0, "rel2", 43, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/srv/data/sub/rel2") == 0);
    /* chdir to a directory whose path is not known: relative opens have
     * none, absolute ones still do. */
    free(jr_set_dir(&Cwd, 44, NULL, JR_WHY_DIR_UNKNOWN, &d, T.rootgen, 0));
    CHECK(Cwd.class == JR_UNRECOVERABLE && Cwd.why == JR_WHY_DIR_UNKNOWN);
    r = open_at(1, 0, "rel3", 45, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL && r->why == JR_WHY_DIR_UNKNOWN);
    r = open_at(1, 0, "/abs3", 46, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/abs3") == 0 && r->class == JR_RECOVERABLE);

    /* A look-up that gave a description already open (/dev/fd/N): it keeps
     * what it has. */
    r = open_at(1, 0, "/other/name", 20, O_WRONLY, &d);
    CHECK(r != NULL && r->refs == 2 && strcmp(r->path, "/etc/motd") == 0
          && r->ino == 10 && r->flags == O_RDONLY);
    close_port(20);

    /* chroot: the paths made before are from the root before. */
    struct jr_ident nr = ident(50, 9, S_IFDIR | 0755, 2);
    old = jr_set_root(&T, &Root, 60, dup_str("/"), &nr);
    CHECK(old != NULL && strcmp(old, "/") == 0);
    free(old);
    CHECK(T.rootgen == 1 && Root.port == 60 && Root.rootgen == 1);
    CHECK(Root.class == JR_UNRECOVERABLE && Root.why == JR_WHY_ROOT);
    CHECK(Root.ino == 50 && Root.gen == 9 && strcmp(Root.path, "/") == 0);
    /* openat under a directory of the old root: no path. */
    r = open_at(0, 22, "f", 61, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL && r->why == JR_WHY_DIR_UNKNOWN);
    /* An absolute open is from the new root, and recoverable under it. */
    r = open_at(1, 0, "/in/new", 62, O_RDONLY, &f);
    CHECK(r != NULL && strcmp(r->path, "/in/new") == 0 && r->class == JR_RECOVERABLE
          && r->rootgen == 1);
    /* An old record found gone: its path is no key now. */
    r = jr_find(&T, 21);
    CHECK(r != NULL && r->class == JR_RECOVERABLE);
    struct jr_verdict v = jr_verdict(r, 5, 0, 0, T.rootgen);
    CHECK(v.err == EIO && v.replay == 0);
    CHECK(r->class == JR_UNRECOVERABLE && r->why == JR_WHY_OTHER_ROOT);
    /* The new root set without memory for its path: still set. */
    free(jr_set_root(&T, &Root, 63, NULL, &nr));
    CHECK(T.rootgen == 2 && Root.path == NULL && Root.class == JR_UNRECOVERABLE
          && Root.why == JR_WHY_NO_MEMORY && Root.port == 63);
    r = open_at(1, 0, "/x", 64, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL && r->why == JR_WHY_DIR_UNKNOWN);

    for (uint32_t p = 1; p < 100; p++)
        while (jr_find(&T, p) != NULL)
            close_port(p);
    CHECK(T.used == 0);
    unworld();
}

/* ---- the bounds ---- */

static void test_bounds(void)
{
    struct jr_record slots[4];
    world(slots, 4);
    struct jr_ident f = ident(10, 7, S_IFREG | 0644, 1);

    /* A path past JR_PATH_MAX: the open has its record, unrecoverable. */
    static char name[JR_PATH_MAX + 16];
    memset(name, 'x', sizeof name);
    name[0] = '/';
    name[JR_PATH_MAX - 1] = '\0';               /* the longest that fits */
    struct jr_record *r = open_at(1, 0, name, 10, O_RDONLY, &f);
    CHECK(r != NULL && r->path != NULL && strlen(r->path) == JR_PATH_MAX - 1);
    CHECK(r->class == JR_RECOVERABLE);
    name[JR_PATH_MAX - 1] = 'x';
    name[JR_PATH_MAX] = '\0';                   /* one more */
    r = open_at(1, 0, name, 11, O_RDONLY, &f);
    CHECK(r != NULL && r->path == NULL);
    CHECK(r->class == JR_UNRECOVERABLE && r->why == JR_WHY_PATH_LONG);
    CHECK(r->described && r->has_ident && r->gen == 7);
    /* The same by the directory's length: under a directory near the bound. */
    name[JR_PATH_MAX - 6] = '\0';
    struct jr_ident d = ident(11, 8, S_IFDIR | 0755, 2);
    r = open_at(1, 0, name, 12, O_RDONLY, &d);
    CHECK(r != NULL && r->class == JR_RECOVERABLE);
    close_port(10);
    r = open_at(0, 12, "abcd", 13, O_RDONLY, &f);       /* max-6 + 1 + 4 = max-1 */
    CHECK(r != NULL && r->class == JR_RECOVERABLE && strlen(r->path) == JR_PATH_MAX - 1);
    close_port(13);
    r = open_at(0, 12, "abcde", 13, O_RDONLY, &f);
    CHECK(r != NULL && r->class == JR_UNRECOVERABLE && r->why == JR_WHY_PATH_LONG);
    /* A verdict on it: its class's error, no replay. */
    struct jr_verdict v = jr_verdict(r, 1, 0, 0, T.rootgen);
    CHECK(v.err == EIO && v.replay == 0);

    /* No room: three records and one more make four; the fifth description
     * has none, and its error is the unrecoverable one. */
    CHECK(open_at(1, 0, "/a", 14, O_RDONLY, &f) != NULL);
    CHECK(T.used == 4);
    CHECK(open_at(1, 0, "/b", 15, O_RDONLY, &f) == NULL);
    CHECK(T.used == 4 && jr_find(&T, 15) == NULL);
    v = jr_verdict(jr_find(&T, 15), 1, 0, ID_IO_STAT, T.rootgen);
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(NULL, 1, 1, ID_IO_STAT, T.rootgen);
    CHECK(v.err == EIO && v.replay == 0);
    /* Its close finds no record, and takes nobody else's. */
    CHECK(jr_unref(&T, 15) == NULL && T.used == 4);
    /* Room again once one goes. */
    close_port(14);
    r = open_at(1, 0, "/b", 15, O_RDONLY, &f);
    CHECK(r != NULL && r->class == JR_RECOVERABLE);

    /* No memory for the path: the open's record without it. */
    CHECK(jr_unref(&T, 11) == NULL);
    r = jr_ref(&T, 16, O_RDONLY, JR_WHY_NO_PATH);
    CHECK(r != NULL);
    jr_describe(r, NULL, JR_WHY_NO_MEMORY, O_RDONLY, &f, T.rootgen, 0);
    CHECK(r->class == JR_UNRECOVERABLE && r->why == JR_WHY_NO_MEMORY && r->has_ident);

    /* The attempts are bounded: at the bound nothing is replayed. */
    r = jr_find(&T, 15);
    v = jr_verdict(r, 1, 0, 0, T.rootgen);
    CHECK(v.replay == 1 && v.err == EIO);
    r->attempts = JR_ATTEMPTS_MAX - 1;
    v = jr_verdict(r, 1, 0, 0, T.rootgen);
    CHECK(v.replay == 1);
    r->attempts = JR_ATTEMPTS_MAX;
    v = jr_verdict(r, 1, 0, 0, T.rootgen);
    CHECK(v.replay == 0 && v.err == EIO);

    for (uint32_t p = 1; p < 100; p++)
        while (jr_find(&T, p) != NULL)
            close_port(p);
    unworld();
}

/* ---- the classes ---- */

static struct jr_record *described(struct jr_record *slot, const char *path, int why_not,
                                   int flags, const struct jr_ident *id, int inherited)
{
    memset(slot, 0, sizeof *slot);
    slot->port = 1;
    slot->refs = 1;
    slot->offset = 99;
    jr_describe(slot, path != NULL ? dup_str(path) : NULL, why_not, flags, id, 0, inherited);
    return slot;
}

static void test_classes(void)
{
    struct jr_record s;
    struct jr_ident reg = ident(1, 2, S_IFREG | 0600, 1);
    struct jr_ident dir = ident(1, 2, S_IFDIR | 0700, 2);
    struct jr_ident fifo = ident(1, 2, S_IFIFO | 0600, 1);
    struct jr_ident sock = ident(1, 2, S_IFSOCK | 0600, 1);
    struct jr_ident chr = ident(1, 2, S_IFCHR | 0600, 1);
    struct jr_ident blk = ident(1, 2, S_IFBLK | 0600, 1);
    struct jr_ident lnk = ident(1, 2, S_IFLNK | 0777, 1);
    struct jr_ident gone = ident(1, 2, S_IFREG | 0600, 0);
    struct jr_ident none = { 0, 5, 6, S_IFREG | 0600, 1, 0 };

#define CLASS(r, c, w) ((r)->class == (c) && (r)->why == (w))
    struct jr_record *r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    CHECK(CLASS(r, JR_RECOVERABLE, JR_WHY_FILE) && r->offset == 0 && r->has_ident);
    CHECK(jr_class_error(r->class, r->why) == EIO);     /* until something restarts */
    free(r->path);
    r = described(&s, "/d", 0, O_RDONLY, &dir, 0);
    CHECK(CLASS(r, JR_RECOVERABLE, JR_WHY_FILE));
    free(r->path);
    r = described(&s, "/p", 0, O_RDONLY, &fifo, 0);
    CHECK(CLASS(r, JR_BEST_EFFORT, JR_WHY_PIPE));
    free(r->path);
    r = described(&s, "/s", 0, O_RDONLY, &sock, 0);
    CHECK(CLASS(r, JR_BEST_EFFORT, JR_WHY_PIPE));
    CHECK(jr_class_error(r->class, r->why) == EIO);
    free(r->path);
    r = described(&s, "/dev/c", 0, O_RDONLY, &chr, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_KIND));
    free(r->path);
    r = described(&s, "/dev/b", 0, O_RDONLY, &blk, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_KIND));
    free(r->path);
    r = described(&s, "/l", 0, O_RDONLY | O_NOFOLLOW, &lnk, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_KIND));
    free(r->path);
    /* No name left, or never one: unrecoverable. */
    r = described(&s, "/f", 0, O_RDWR, &gone, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_UNLINKED));
    free(r->path);
    r = described(&s, "/tmp", 0, O_RDWR | O_TMPFILE, &reg, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_UNLINKED));
    free(r->path);
    /* O_DIRECTORY alone is not O_TMPFILE. */
    r = described(&s, "/d", 0, O_RDONLY | O_DIRECTORY, &dir, 0);
    CHECK(CLASS(r, JR_RECOVERABLE, JR_WHY_FILE));
    free(r->path);
    /* io_stat failed: found again by its path alone it could be another. */
    r = described(&s, "/f", 0, O_RDWR, &none, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_NO_IDENT) && !r->has_ident);
    CHECK(r->ino == 0 && r->gen == 0);
    free(r->path);
    r = described(&s, "/f", 0, O_RDWR, NULL, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_NO_IDENT) && !r->has_ident);
    free(r->path);
    /* No path: the reason given, whatever the object. */
    r = described(&s, NULL, JR_WHY_PATH_LONG, O_RDWR, &reg, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_PATH_LONG) && r->has_ident && r->gen == 2);
    r = described(&s, NULL, JR_WHY_NO_PATH, O_RDWR, &reg, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_NO_PATH));
    r = described(&s, NULL, JR_WHY_PIPE, O_RDWR, &fifo, 0);
    CHECK(CLASS(r, JR_BEST_EFFORT, JR_WHY_PIPE));
    r = described(&s, NULL, JR_WHY_NET, O_RDWR, &sock, 0);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_NET));
    CHECK(jr_class_error(r->class, r->why) == ECONNRESET);
    /* Inherited across exec: unrecoverable whatever else is known, its
     * identity kept, its file pointer not known. */
    r = described(&s, "/f", 0, O_RDWR, &reg, 1);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_INHERITED) && r->has_ident && r->ino == 1
          && r->gen == 2 && r->offset == JR_NO_OFFSET);
    free(r->path);
    r = described(&s, NULL, JR_WHY_INHERITED, 0, &none, 1);
    CHECK(CLASS(r, JR_UNRECOVERABLE, JR_WHY_INHERITED) && !r->has_ident);
    CHECK(jr_class_error(r->class, r->why) == EIO);

    /* The modes a description carries, and what a second open uses. */
    r = described(&s, "/f", 0, O_RDWR | O_CREAT | O_EXCL | O_TRUNC | O_APPEND, &reg, 0);
    CHECK(r->flags == (O_RDWR | O_CREAT | O_EXCL | O_TRUNC | O_APPEND));
    CHECK(r->modes == O_APPEND);
    CHECK(jr_reopen_flags(r) == (O_RDWR | O_APPEND));
    jr_set_modes(r, O_NONBLOCK | O_RDWR | O_CREAT);     /* F_SETFL: the modes only */
    CHECK(r->modes == O_NONBLOCK);
    CHECK(jr_reopen_flags(r) == (O_RDWR | O_NONBLOCK));
    jr_set_modes(r, 0);
    CHECK(jr_reopen_flags(r) == O_RDWR);
    free(r->path);

    /* Identity validation (3.1). */
    r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    CHECK(jr_validate(r, 1, 2) == 0 && CLASS(r, JR_RECOVERABLE, JR_WHY_FILE));
    CHECK(jr_validate(r, 1, 3) == ESTALE && CLASS(r, JR_UNRECOVERABLE, JR_WHY_STALE));
    CHECK(jr_class_error(r->class, r->why) == ESTALE);
    CHECK(jr_validate(r, 1, 2) == ESTALE);      /* stale stays stale */
    free(r->path);
    r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    CHECK(jr_validate(r, 9, 2) == ESTALE && CLASS(r, JR_UNRECOVERABLE, JR_WHY_STALE));
    struct jr_verdict v = jr_verdict(r, 1, 0, 0, 0);
    CHECK(v.err == ESTALE && v.replay == 0);
    free(r->path);
    r = described(&s, "/f", 0, O_RDWR, &none, 0);
    CHECK(jr_validate(r, 0, 0) == ESTALE);      /* it never knew its own */
    free(r->path);
#undef CLASS
}

static void test_same(void)
{
    struct jr_ident a = ident(2, 1, S_IFDIR | 0755, 3), b = a, none = a;
    a.fsid = b.fsid = none.fsid = 77;
    none.have = 0;
    CHECK(jr_same_object(&a, &b) && jr_same_object(&b, &a));
    b.ino = 3;
    CHECK(!jr_same_object(&a, &b));
    b = a;
    b.gen = 2;
    CHECK(!jr_same_object(&a, &b));
    b = a;
    b.fsid = 78;                                /* another filesystem's 2 */
    CHECK(!jr_same_object(&a, &b));
    b = a;
    b.mode = S_IFREG;                           /* (not part of an identity) */
    b.nlink = 9;
    CHECK(jr_same_object(&a, &b));
    /* One that io_stat did not give is nobody's. */
    CHECK(!jr_same_object(&a, &none) && !jr_same_object(&none, &a) && !jr_same_object(&none, &none));
}

/* ---- the offset a reply reports ---- */

static void test_offset(void)
{
    struct jr_record s;
    struct jr_ident reg = ident(1, 2, S_IFREG | 0600, 1);
    struct jr_record *r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    CHECK(r->offset == 0);
    jr_set_offset(r, 4096);                     /* io_read's NEW_OFFSET */
    CHECK(r->offset == 4096);
    jr_set_offset(r, 4096 + 512);               /* io_write's */
    CHECK(r->offset == 4608);
    jr_set_offset(r, 0);                        /* io_seek's NEWP */
    CHECK(r->offset == 0);
    jr_set_offset(r, (int64_t)1 << 40);
    CHECK(r->offset == (int64_t)1 << 40);
    jr_set_offset(r, -1);                       /* an object with no pointer */
    CHECK(r->offset == JR_NO_OFFSET);
    jr_set_offset(r, -77);
    CHECK(r->offset == JR_NO_OFFSET);
    jr_set_offset(r, 12);
    CHECK(r->offset == 12);
    /* Nothing else of the record moves. */
    CHECK(r->class == JR_RECOVERABLE && r->ino == 1 && r->gen == 2 && r->refs == 1
          && strcmp(r->path, "/f") == 0 && r->state == JR_LIVE);
    free(r->path);
}

/* ---- the classification of the RPCs ---- */

static void test_rpc(void)
{
    int cond = 99;
    CHECK(jr_rpc_class(ID_IO_STAT, &cond) == JR_RPC_IDEMPOTENT && cond == JR_COND_NONE);
    CHECK(jr_rpc_class(ID_IO_READ, &cond) == JR_RPC_CONDITIONAL
          && cond == JR_COND_OFFSET_RESTORED);
    CHECK(jr_rpc_class(ID_IO_WRITE, &cond) == JR_RPC_CONDITIONAL
          && cond == JR_COND_NOT_APPEND);
    CHECK(jr_rpc_class(ID_IO_SEEK, &cond) == JR_RPC_CONDITIONAL && cond == JR_COND_ARGS);
    CHECK(jr_rpc_class(ID_DIR_LOOKUP, &cond) == JR_RPC_CONDITIONAL && cond == JR_COND_ARGS);
    CHECK(jr_rpc_class(ID_DIR_UNLINK, &cond) == JR_RPC_NON_IDEMPOTENT
          && cond == JR_COND_NONE);
    CHECK(jr_rpc_class(ID_PROC_DOSTOP, NULL) == JR_RPC_NA);
    CHECK(jr_rpc_class(ID_IO_READ_REPLY, NULL) == JR_RPC_NA);
    /* Not in the table: never replayed. */
    cond = 99;
    CHECK(jr_rpc_class(ID_NONE, &cond) == JR_RPC_NON_IDEMPOTENT && cond == JR_COND_NONE);
    CHECK(jr_rpc_class(0, NULL) == JR_RPC_NON_IDEMPOTENT);
    CHECK(jr_rpc_class(0xffffffffu, NULL) == JR_RPC_NON_IDEMPOTENT);
    CHECK(jr_rpc_name(ID_NONE) == NULL && jr_rpc_name(0) == NULL);
    const char *n = jr_rpc_name(ID_IO_STAT);
    CHECK(n != NULL && strcmp(n, "io_stat") == 0);
    n = jr_rpc_name(ID_IO_READ);                 /* not io_read_request */
    CHECK(n != NULL && strcmp(n, "io_read") == 0);
    n = jr_rpc_name(ID_DIR_LOOKUP);
    CHECK(n != NULL && strcmp(n, "dir_lookup") == 0);
    /* Every line is found by its id, the first and the last too, with the
     * class of its line (the lines of one id have one class). */
    static const struct { const char *name; uint32_t id; int class, cond; } line[] = {
#define JOIST_RPC(name, id, class, cond) { #name, id, JR_RPC_##class, JR_COND_##cond },
#include "rpc-class.def"
#undef JOIST_RPC
    };
    size_t nlines = sizeof line / sizeof line[0];
    CHECK(nlines > 500);
    int classes[5] = { 0 };
    for (size_t i = 0; i < nlines; i++) {
        cond = 99;
        int c = jr_rpc_class(line[i].id, &cond);
        CHECK(c == line[i].class && cond == line[i].cond);
        CHECK(jr_rpc_name(line[i].id) != NULL);
        CHECK(i == 0 || line[i - 1].id <= line[i].id);
        CHECK((c == JR_RPC_CONDITIONAL) == (cond != JR_COND_NONE));
        classes[c]++;
        /* The ids between two lines are in no line. */
        if (i > 0 && line[i].id - line[i - 1].id > 1)
            CHECK(jr_rpc_name(line[i].id - 1) == NULL
                  && jr_rpc_class(line[i].id - 1, NULL) == JR_RPC_NON_IDEMPOTENT);
    }
    CHECK(classes[JR_RPC_IDEMPOTENT] > 0 && classes[JR_RPC_CONDITIONAL] > 0
          && classes[JR_RPC_NON_IDEMPOTENT] > 0 && classes[JR_RPC_NA] > 0);
    CHECK(jr_rpc_name(line[0].id - 1) == NULL);
    CHECK(jr_rpc_name(line[nlines - 1].id + 1) == NULL);
}

/* ---- the entry point's verdict ---- */

static void test_verdict(void)
{
    struct jr_record s;
    struct jr_ident reg = ident(1, 2, S_IFREG | 0600, 1);
    struct jr_ident fifo = ident(1, 2, S_IFIFO | 0600, 1);
    struct jr_verdict v;
    enum { SENT_NOT = 0, LOST = 1 };

    /* Recoverable, the request never sent: the class's error until Phase 9,
     * and the call may be sent (for the first time) after a reconnect,
     * whatever it is. */
    struct jr_record *r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    v = jr_verdict(r, 0x10000003, SENT_NOT, 0, 0);
    CHECK(v.err == EIO && v.replay == 1);
    CHECK(r->state == JR_GONE && r->gone_err == 0x10000003);
    v = jr_verdict(r, 5, SENT_NOT, ID_DIR_UNLINK, 0);
    CHECK(v.err == EIO && v.replay == 1);
    CHECK(r->gone_err == 0x10000003);           /* the first error is kept */
    CHECK(r->class == JR_RECOVERABLE);
    free(r->path);

    /* The reply lost: by the RPC's class. */
    r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    v = jr_verdict(r, 1, LOST, ID_IO_STAT, 0);          /* idempotent */
    CHECK(v.err == EIO && v.replay == 1 && r->state == JR_GONE);
    v = jr_verdict(r, 1, LOST, ID_DIR_UNLINK, 0);       /* non-idempotent */
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(r, 1, LOST, ID_PROC_DOSTOP, 0);      /* n/a */
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(r, 1, LOST, ID_NONE, 0);             /* not in the table */
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(r, 1, LOST, 0, 0);                   /* not known */
    CHECK(v.err == EIO && v.replay == 0);
    /* io_read: once the file pointer can be put back. */
    v = jr_verdict(r, 1, LOST, ID_IO_READ, 0);
    CHECK(v.err == EIO && v.replay == 1);               /* offset 0 at the open */
    jr_set_offset(r, 100);
    v = jr_verdict(r, 1, LOST, ID_IO_READ, 0);
    CHECK(v.replay == 1);
    jr_set_offset(r, -1);
    v = jr_verdict(r, 1, LOST, ID_IO_READ, 0);
    CHECK(v.err == EIO && v.replay == 0);
    /* io_write: the same, and never with O_APPEND. */
    v = jr_verdict(r, 1, LOST, ID_IO_WRITE, 0);
    CHECK(v.replay == 0);
    jr_set_offset(r, 100);
    v = jr_verdict(r, 1, LOST, ID_IO_WRITE, 0);
    CHECK(v.err == EIO && v.replay == 1);
    jr_set_modes(r, O_APPEND);
    v = jr_verdict(r, 1, LOST, ID_IO_WRITE, 0);
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(r, 1, LOST, ID_IO_READ, 0);          /* a read doesn't mind */
    CHECK(v.replay == 1);
    jr_set_modes(r, O_NONBLOCK);
    v = jr_verdict(r, 1, LOST, ID_IO_WRITE, 0);
    CHECK(v.replay == 1);
    /* By arguments the entry point is not told: not until Phase 9. */
    v = jr_verdict(r, 1, LOST, ID_IO_SEEK, 0);
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(r, 1, LOST, ID_DIR_LOOKUP, 0);
    CHECK(v.err == EIO && v.replay == 0);
    /* Opened with O_APPEND: the open's modes count from the start. */
    free(r->path);
    r = described(&s, "/f", 0, O_WRONLY | O_APPEND, &reg, 0);
    v = jr_verdict(r, 1, LOST, ID_IO_WRITE, 0);
    CHECK(v.err == EIO && v.replay == 0);
    v = jr_verdict(r, 1, SENT_NOT, ID_IO_WRITE, 0);     /* never sent: once */
    CHECK(v.replay == 1);
    free(r->path);

    /* The other classes: their error, and nothing replayed, sent or not. */
    r = described(&s, "/p", 0, O_RDONLY, &fifo, 0);
    v = jr_verdict(r, 1, SENT_NOT, ID_IO_STAT, 0);
    CHECK(v.err == EIO && v.replay == 0 && r->state == JR_GONE);
    v = jr_verdict(r, 1, LOST, ID_IO_STAT, 0);
    CHECK(v.err == EIO && v.replay == 0);
    free(r->path);
    r = described(&s, NULL, JR_WHY_NET, O_RDWR, &fifo, 0);
    v = jr_verdict(r, 1, SENT_NOT, 0, 0);
    CHECK(v.err == ECONNRESET && v.replay == 0);
    v = jr_verdict(r, 1, LOST, ID_IO_STAT, 0);
    CHECK(v.err == ECONNRESET && v.replay == 0);
    r = described(&s, "/f", 0, O_RDWR, &reg, 1);        /* inherited across exec */
    v = jr_verdict(r, 1, SENT_NOT, ID_IO_STAT, 0);
    CHECK(v.err == EIO && v.replay == 0 && r->state == JR_GONE);
    free(r->path);
    r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    CHECK(jr_validate(r, 4, 4) == ESTALE);
    v = jr_verdict(r, 1, LOST, ID_IO_STAT, 0);
    CHECK(v.err == ESTALE && v.replay == 0);
    free(r->path);
    /* A recoverable one whose root the process has left. */
    r = described(&s, "/f", 0, O_RDWR, &reg, 0);
    v = jr_verdict(r, 1, SENT_NOT, ID_IO_STAT, 1);
    CHECK(v.err == EIO && v.replay == 0);
    CHECK(r->class == JR_UNRECOVERABLE && r->why == JR_WHY_OTHER_ROOT);
    free(r->path);
    /* No error is ever a success. */
    for (int why = JR_WHY_FILE; why <= JR_WHY_NO_RECORD; why++)
        for (int class = JR_RECOVERABLE; class <= JR_UNRECOVERABLE; class++)
            CHECK(jr_class_error(class, why) != 0);
}

int main(void)
{
    test_table();
    test_table_random();
    test_join();
    test_paths();
    test_bounds();
    test_classes();
    test_same();
    test_offset();
    test_rpc();
    test_verdict();
    printf("test-recover: %d checks, %d failed\n", checks, failed);
    return failed != 0;
}
