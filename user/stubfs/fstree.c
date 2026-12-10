/* SPDX-License-Identifier: GPL-3.0-only */
/* fstree.c - stubfs's tree (fstree.h): the node table, the names, the
 * paths, the writable pool and the archive's parser. Moved here from the
 * first stubfs.c so that the host's tests (test/) run what stubfs serves
 * from; nothing of Joist, the Hurd or libports is used. */
#include "fstree.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct fs_node fs_nodes[STUBFS_NODES];
struct fs_name fs_names[STUBFS_NAMES];
size_t fs_pool_used;
void (*fs_node_leaves)(uint32_t node);
static uint32_t next_gen = 1;

#define nodes fs_nodes
#define names fs_names

/* ---- nodes and names ---- */

static void touch(struct fs_node *n, int data)
{
    fs_now(&n->ctime);
    if (data) {
        n->mtime = n->ctime;
    }
}

/* A new node of MODE, no name yet: its index, or -1 (the table is full). */
static int node_new(mode_t mode, uint32_t parent)
{
    for (uint32_t i = 0; i < STUBFS_NODES; i++) {
        if (!nodes[i].used) {
            struct fs_node *n = &nodes[i];
            memset(n, 0, sizeof *n);
            n->used = 1;
            n->mode = mode;
            n->gen = next_gen++;
            n->parent = parent;
            fs_now(&n->ctime);
            n->atime = n->mtime = n->ctime;
            return (int)i;
        }
    }
    return -1;
}

/* A node with no name and no hold leaves the table, its pages the pool. */
static void node_maybe_free(uint32_t i)
{
    struct fs_node *n = &nodes[i];
    if (i == FS_ROOT || !n->used || n->nlink != 0 || n->holds != 0) {
        return;
    }
    if (fs_node_leaves != NULL) {
        fs_node_leaves(i);
    }
    if (!n->ro) {
        free(n->data);
        fs_pool_used -= n->pages;
    }
    n->used = 0;
}

static struct fs_name *name_find(uint32_t dir, const char *s, size_t len)
{
    for (uint32_t i = 0; i < STUBFS_NAMES; i++) {
        if (names[i].used && names[i].dir == dir && strlen(names[i].name) == len &&
            memcmp(names[i].name, s, len) == 0) {
            return &names[i];
        }
    }
    return NULL;
}

/* NODE named S (LEN bytes) in DIR: 0, or ENAMETOOLONG, ENOSPC. */
static int name_add(uint32_t dir, const char *s, size_t len, uint32_t node)
{
    if (len > STUBFS_NAME_MAX) {
        return ENAMETOOLONG;
    }
    for (uint32_t i = 0; i < STUBFS_NAMES; i++) {
        if (!names[i].used) {
            names[i].used = 1;
            names[i].dir = dir;
            names[i].node = node;
            memcpy(names[i].name, s, len);
            names[i].name[len] = '\0';
            nodes[node].nlink++;
            if (S_ISDIR(nodes[node].mode)) {
                nodes[node].nlink++; /* its own "." */
                nodes[node].parent = dir;
                nodes[dir].nlink++; /* its ".." */
            }
            touch(&nodes[dir], 1);
            touch(&nodes[node], 0);
            return 0;
        }
    }
    return ENOSPC;
}

static void name_remove(struct fs_name *nm)
{
    uint32_t node = nm->node, dir = nm->dir;
    nm->used = 0;
    nodes[node].nlink--;
    if (S_ISDIR(nodes[node].mode)) {
        nodes[node].nlink--;
        nodes[dir].nlink--;
    }
    touch(&nodes[dir], 1);
    touch(&nodes[node], 0);
    node_maybe_free(node);
}

int fs_dir_empty(uint32_t dir)
{
    for (uint32_t i = 0; i < STUBFS_NAMES; i++) {
        if (names[i].used && names[i].dir == dir) {
            return 0;
        }
    }
    return 1;
}

int fs_dir_live(uint32_t dir)
{
    return nodes[dir].used && S_ISDIR(nodes[dir].mode) && nodes[dir].nlink != 0;
}

/* A writable file's contents made SIZE bytes long (new bytes zero): 0, or
 * ENOSPC (past the pool: the design's item 7), EFBIG. */
static int node_resize(struct fs_node *n, size_t size)
{
    if (size > SIZE_MAX / 2u) {
        return EFBIG; /* (past any file; one past the pool is ENOSPC, below) */
    }
    size_t pages = (size + STUBFS_PAGE - 1u) / STUBFS_PAGE;
    if (pages != n->pages) {
        if (pages > n->pages && fs_pool_used + (pages - n->pages) > STUBFS_POOL_PAGES) {
            return ENOSPC;
        }
        char *d = NULL;
        if (pages != 0) {
            d = realloc(n->data, pages * STUBFS_PAGE);
            if (d == NULL) {
                return ENOSPC;
            }
        } else {
            free(n->data);
        }
        fs_pool_used = fs_pool_used - n->pages + pages;
        n->data = d;
        n->pages = pages;
    }
    if (size > n->size) {
        memset(n->data + n->size, 0, size - n->size);
    }
    n->size = size;
    return 0;
}

void fs_init(void)
{
    for (uint32_t i = 0; i < STUBFS_NODES; i++) {
        if (nodes[i].used && !nodes[i].ro) {
            free(nodes[i].data);
        }
    }
    memset(nodes, 0, sizeof nodes);
    memset(names, 0, sizeof names);
    fs_pool_used = 0;
    (void)node_new(S_IFDIR | 0755, FS_NONE); /* node 0: no parent (walk holds ".." in) */
    nodes[FS_ROOT].nlink = 2;
}

void fs_hold(uint32_t node)
{
    nodes[node].holds++;
}

void fs_release(uint32_t node)
{
    nodes[node].holds--;
    node_maybe_free(node);
}

/* ---- paths ---- */

/* PATH walked from node AT: the node, or (when the last component names
 * nothing) its directory in *DIR and the component in *LAST, *LASTLEN, the
 * error ENOENT. "must_dir": a trailing slash. */
static int walk(uint32_t at, const char *path, uint32_t *found, uint32_t *dir, const char **last, size_t *lastlen,
                int *must_dir)
{
    const char *p = path;
    *must_dir = 0;
    *last = NULL;
    *lastlen = 0;
    while (*p == '/') {
        p++;
    }
    for (;;) {
        if (*p == '\0') {
            *found = at;
            return 0;
        }
        const char *e = p;
        while (*e != '\0' && *e != '/') {
            e++;
        }
        size_t len = (size_t)(e - p);
        const char *next = e;
        while (*next == '/') {
            next++;
        }
        int final = *next == '\0';
        if (!S_ISDIR(nodes[at].mode)) {
            return ENOTDIR;
        }
        if (len == 1 && p[0] == '.') {
            /* stays */
        } else if (len == 2 && p[0] == '.' && p[1] == '.') {
            /* Up, but never above the root, which has no parent; a
             * directory removed while open has none either (POSIX). */
            if (at != FS_ROOT && nodes[at].nlink == 0) {
                return ENOENT;
            }
            at = at == FS_ROOT ? FS_ROOT : nodes[at].parent;
        } else {
            struct fs_name *nm = name_find(at, p, len);
            if (nm == NULL) {
                if (!final) {
                    return ENOENT;
                }
                *dir = at;
                *last = p;
                *lastlen = len;
                *must_dir = *e == '/';
                return ENOENT;
            }
            at = nm->node;
        }
        if (final && *e == '/') {
            *must_dir = 1;
        }
        p = next;
    }
}

int fs_lookup(uint32_t start, const char *path, unsigned flags, mode_t mode, uint32_t *node, int *created)
{
    uint32_t at = 0, dir = 0;
    const char *last;
    size_t lastlen;
    int must_dir;
    *created = 0;
    int err = walk(start, path, &at, &dir, &last, &lastlen, &must_dir);
    if (err == ENOENT && last != NULL && (flags & FS_CREAT) && !must_dir) {
        if (lastlen > STUBFS_NAME_MAX) {
            return ENAMETOOLONG;
        }
        if (nodes[dir].nlink == 0) {
            return ENOENT; /* a directory removed since it was opened */
        }
        int n = node_new(S_IFREG | (mode & 07777), dir);
        if (n < 0) {
            return ENOSPC;
        }
        err = name_add(dir, last, lastlen, (uint32_t)n);
        if (err) {
            node_maybe_free((uint32_t)n);
            return err;
        }
        at = (uint32_t)n;
        *created = 1;
    } else if (err) {
        return err;
    } else if ((flags & FS_CREAT) && (flags & FS_EXCL)) {
        return EEXIST;
    }
    struct fs_node *n = &nodes[at];
    if ((must_dir || (flags & FS_DIRECTORY)) && !S_ISDIR(n->mode)) {
        return ENOTDIR;
    }
    if (S_ISDIR(n->mode) && (flags & (FS_WRITE | FS_TRUNC))) {
        return EISDIR;
    }
    if (n->ro && (flags & (FS_WRITE | FS_TRUNC))) {
        return EACCES; /* the read-only part (the design's item 4) */
    }
    if (!*created) {
        /* One user: the owner's bits decide. */
        if (((flags & FS_READ) && !(n->mode & S_IRUSR)) || ((flags & FS_WRITE) && !(n->mode & S_IWUSR)) ||
            ((flags & FS_EXEC) && !(n->mode & S_IXUSR))) {
            return EACCES;
        }
    }
    if ((flags & FS_TRUNC) && S_ISREG(n->mode) && n->size != 0) {
        (void)node_resize(n, 0);
        touch(n, 1);
    }
    *node = at;
    return 0;
}

void fs_uncreate(uint32_t node)
{
    for (uint32_t i = 0; i < STUBFS_NAMES; i++) {
        if (names[i].used && names[i].node == node) {
            name_remove(&names[i]);
            return;
        }
    }
}

/* NAME must be one component, not "." or "..". */
static int one_name(const char *s)
{
    if (s[0] == '\0' || strchr(s, '/') != NULL) {
        return EINVAL;
    }
    if (strcmp(s, ".") == 0 || strcmp(s, "..") == 0) {
        return EINVAL;
    }
    return strlen(s) > STUBFS_NAME_MAX ? ENAMETOOLONG : 0;
}

static int a_dir(uint32_t d)
{
    if (!S_ISDIR(nodes[d].mode)) {
        return ENOTDIR;
    }
    return nodes[d].nlink == 0 ? ENOENT : 0;
}

int fs_mkdir(uint32_t dir, const char *name, mode_t mode)
{
    int err = a_dir(dir);
    if (!err) {
        err = one_name(name);
    }
    if (err) {
        /* mkdir of "." or ".." is EEXIST to POSIX. */
        return err == EINVAL && name[0] == '.' ? EEXIST : err;
    }
    if (name_find(dir, name, strlen(name)) != NULL) {
        return EEXIST;
    }
    int n = node_new(S_IFDIR | (mode & 07777), dir);
    if (n < 0) {
        return ENOSPC;
    }
    err = name_add(dir, name, strlen(name), (uint32_t)n);
    if (err) {
        node_maybe_free((uint32_t)n);
    }
    return err;
}

int fs_rmdir(uint32_t dir, const char *name)
{
    int err = a_dir(dir);
    if (!err) {
        err = one_name(name);
    }
    if (err) {
        return err;
    }
    struct fs_name *nm = name_find(dir, name, strlen(name));
    if (nm == NULL) {
        return ENOENT;
    }
    if (!S_ISDIR(nodes[nm->node].mode)) {
        return ENOTDIR;
    }
    if (!fs_dir_empty(nm->node)) {
        return ENOTEMPTY;
    }
    if (nodes[nm->node].ro) {
        return EACCES;
    }
    name_remove(nm);
    return 0;
}

int fs_unlink(uint32_t dir, const char *name)
{
    int err = a_dir(dir);
    if (!err) {
        err = one_name(name);
    }
    if (err) {
        return err;
    }
    struct fs_name *nm = name_find(dir, name, strlen(name));
    if (nm == NULL) {
        return ENOENT;
    }
    if (S_ISDIR(nodes[nm->node].mode)) {
        return EPERM; /* POSIX's unlink of a directory */
    }
    if (nodes[nm->node].ro) {
        return EACCES;
    }
    name_remove(nm);
    return 0;
}

int fs_link(uint32_t dir, uint32_t node, const char *name, int excl)
{
    int err = a_dir(dir);
    if (!err) {
        err = one_name(name);
    }
    if (err) {
        return err;
    }
    if (S_ISDIR(nodes[node].mode)) {
        return EPERM;
    }
    struct fs_name *old = name_find(dir, name, strlen(name));
    if (old != NULL) {
        if (excl) {
            return EEXIST;
        }
        if (old->node == node) {
            return 0;
        }
        if (S_ISDIR(nodes[old->node].mode)) {
            return EISDIR;
        }
        if (nodes[old->node].ro) {
            return EACCES;
        }
        /* The name moves to the file (the Hurd's dir_link without EXCL). */
        nodes[old->node].nlink--;
        touch(&nodes[old->node], 0);
        uint32_t was = old->node;
        old->node = node;
        nodes[node].nlink++;
        touch(&nodes[node], 0);
        touch(&nodes[dir], 1);
        node_maybe_free(was);
        return 0;
    }
    return name_add(dir, name, strlen(name), node);
}

/* Is directory A node B or below it? */
static int below(uint32_t a, uint32_t b)
{
    for (;;) {
        if (a == b) {
            return 1;
        }
        if (a == FS_ROOT) {
            return 0;
        }
        a = nodes[a].parent;
    }
}

int fs_rename(uint32_t from, const char *oldname, uint32_t to, const char *newname, int excl)
{
    int err = a_dir(from);
    if (!err) {
        err = a_dir(to);
    }
    if (!err) {
        err = one_name(oldname);
    }
    if (!err) {
        err = one_name(newname);
    }
    if (err) {
        return err;
    }
    struct fs_name *src = name_find(from, oldname, strlen(oldname));
    if (src == NULL) {
        return ENOENT;
    }
    uint32_t node = src->node;
    if (nodes[node].ro) {
        return EACCES;
    }
    int isdir = S_ISDIR(nodes[node].mode);
    if (isdir && below(to, node)) {
        return EINVAL; /* a directory into itself */
    }
    struct fs_name *dst = name_find(to, newname, strlen(newname));
    if (dst != NULL) {
        if (excl) {
            return EEXIST;
        }
        if (dst->node == node) {
            return 0; /* the same file: nothing to do (POSIX) */
        }
        struct fs_node *t = &nodes[dst->node];
        if (t->ro) {
            return EACCES;
        }
        if (isdir && !S_ISDIR(t->mode)) {
            return ENOTDIR;
        }
        if (!isdir && S_ISDIR(t->mode)) {
            return EISDIR;
        }
        if (isdir && !fs_dir_empty(dst->node)) {
            return ENOTEMPTY;
        }
        name_remove(dst);
    }
    /* The new name first (it may find no room), then the old one off:
     * never a moment without either. */
    nodes[node].holds++; /* held across the two */
    char keep[STUBFS_NAME_MAX + 1u];
    strcpy(keep, src->name);
    if (dst == NULL && !isdir) {
        err = name_add(to, newname, strlen(newname), node);
        if (!err) {
            name_remove(name_find(from, keep, strlen(keep)));
        }
    } else {
        /* The old name's entry is free for the new one. */
        name_remove(src);
        err = name_add(to, newname, strlen(newname), node);
    }
    nodes[node].holds--;
    node_maybe_free(node);
    return err;
}

int fs_mkfile(uint32_t dir, mode_t mode, uint32_t *node)
{
    int err = a_dir(dir);
    if (err) {
        return err;
    }
    int n = node_new(S_IFREG | (mode & 07777), dir);
    if (n < 0) {
        return ENOSPC;
    }
    nodes[n].holds = 1;
    *node = (uint32_t)n;
    return 0;
}

int fs_dir_next(uint32_t dir, int *cursor, const char **name, uint32_t *node)
{
    if (*cursor == 0) {
        *name = ".";
        *node = dir;
        *cursor = 1;
        return 1;
    }
    if (*cursor == 1) {
        *name = "..";
        *node = dir == FS_ROOT || nodes[dir].nlink == 0 ? dir : nodes[dir].parent;
        *cursor = 2;
        return 1;
    }
    for (uint32_t i = (uint32_t)*cursor - 2u; i < STUBFS_NAMES; i++) {
        if (names[i].used && names[i].dir == dir) {
            *name = names[i].name;
            *node = names[i].node;
            *cursor = (int)i + 3;
            return 1;
        }
    }
    *cursor = (int)STUBFS_NAMES + 2;
    return 0;
}

/* ---- contents ---- */

int fs_resize(uint32_t node, size_t size)
{
    struct fs_node *n = &nodes[node];
    if (!S_ISREG(n->mode)) {
        return EINVAL;
    }
    if (n->ro) {
        return EACCES;
    }
    int err = node_resize(n, size);
    if (!err) {
        touch(n, 1);
    }
    return err;
}

int fs_write(uint32_t node, size_t at, const void *data, size_t cnt)
{
    struct fs_node *n = &nodes[node];
    if (S_ISDIR(n->mode)) {
        return EISDIR;
    }
    if (n->ro) {
        return EACCES; /* the read-only part (the design's item 4) */
    }
    if (cnt == 0) {
        return 0;
    }
    size_t end = at + cnt;
    if (end < at) {
        return EFBIG;
    }
    if (end > n->size) {
        int err = node_resize(n, end);
        if (err) {
            return err;
        }
    }
    memcpy(n->data + at, data, cnt);
    touch(n, 1);
    return 0;
}

size_t fs_readable(uint32_t node, size_t at, size_t amount, const char **where)
{
    struct fs_node *n = &nodes[node];
    size_t k = at >= n->size ? 0 : n->size - at;
    k = k < amount ? k : amount;
    *where = k != 0 ? n->data + at : NULL;
    return k;
}

int fs_chmod(uint32_t node, mode_t mode)
{
    struct fs_node *n = &nodes[node];
    if (n->ro) {
        return EACCES;
    }
    n->mode = (n->mode & S_IFMT) | (mode & 07777);
    touch(n, 0);
    return 0;
}

/* ---- the archive ---- */

/* An octal field of N bytes (ustar's: digits, after spaces or not, ended
 * by a space, a NUL or the field's end): 0 and *V, or -1. */
static int octal(const char *s, size_t n, uint64_t *v)
{
    size_t i = 0;
    uint64_t x = 0;
    while (i < n && s[i] == ' ') {
        i++;
    }
    size_t digits = 0;
    for (; i < n && s[i] >= '0' && s[i] <= '7'; i++, digits++) {
        if (x >> 61 != 0) {
            return -1;
        }
        x = x * 8u + (uint64_t)(s[i] - '0');
    }
    for (; i < n; i++) {
        if (s[i] != ' ' && s[i] != '\0') {
            return -1;
        }
    }
    if (digits == 0) {
        return -1;
    }
    *v = x;
    return 0;
}

/* PATH's node, each missing directory on the way made; the last component
 * a directory (DIR) or a file of the archive's bytes. 0 or an error. */
static int archive_add(const char *path, int dir, mode_t mode, const char *data, size_t size)
{
    uint32_t at = FS_ROOT;
    const char *p = path;
    for (;;) {
        while (*p == '/') {
            p++;
        }
        if (p[0] == '.' && (p[1] == '/' || p[1] == '\0')) {
            p++;
            continue;
        }
        if (*p == '\0') {
            return dir ? 0 : EISDIR; /* a directory named with a trailing slash: made already */
        }
        const char *e = p;
        while (*e != '\0' && *e != '/') {
            e++;
        }
        if (e - p == 2 && p[0] == '.' && p[1] == '.') {
            return EXDEV; /* said as "leaves the root" */
        }
        const char *next = e;
        while (*next == '/') {
            next++;
        }
        int final = *next == '\0';
        struct fs_name *nm = name_find(at, p, (size_t)(e - p));
        if (nm != NULL) {
            if (final && !dir) {
                return EEXIST;
            }
            at = nm->node;
            if (final && dir && S_ISDIR(nodes[at].mode)) {
                /* Made on the way to one of its files: its own mode now. */
                nodes[at].mode = S_IFDIR | (mode & 07777);
            }
        } else {
            int isdir = !final || dir;
            int n = node_new(isdir ? S_IFDIR | (final ? (mode & 07777) : 0755) : S_IFREG | (mode & 07777), at);
            if (n < 0) {
                return ENFILE; /* said as "more than the node table" */
            }
            int err = name_add(at, p, (size_t)(e - p), (uint32_t)n);
            if (err) {
                node_maybe_free((uint32_t)n);
                return err;
            }
            nodes[n].ro = 1;
            if (!isdir) {
                nodes[n].data = (char *)(uintptr_t)data; /* in place, never written (ro) */
                nodes[n].size = size;
            }
            at = (uint32_t)n;
        }
        if (!S_ISDIR(nodes[at].mode)) {
            return final ? 0 : ENOTDIR;
        }
        p = next;
    }
}

int fs_archive_load(const char *base, size_t len, char *why, size_t whylen)
{
    int taken = 0;
    size_t at = 0;
    for (;;) {
        if (at + 512u > len) {
            (void)snprintf(why, whylen, "no end: the archive stops at %zu without a block of zeros", at);
            return -1;
        }
        const char *h = base + at;
        unsigned sum = 0, zeros = 1;
        for (unsigned i = 0; i < 512u; i++) {
            zeros &= h[i] == '\0';
            sum += i >= 148u && i < 156u ? (unsigned)' ' : (unsigned char)h[i];
        }
        if (zeros) {
            break; /* the end: a block of zeros */
        }
        if (memcmp(h + 257, "ustar", 5) != 0) {
            (void)snprintf(why, whylen, "the header at %zu isn't ustar's (no magic)", at);
            return -1;
        }
        uint64_t want = 0, size = 0, mode = 0;
        if (octal(h + 148, 8, &want) != 0 || want != sum) {
            (void)snprintf(why, whylen, "the header at %zu has a wrong checksum", at);
            return -1;
        }
        char path[257];
        size_t pl = strnlen(h + 345, 155);
        size_t nl = strnlen(h, 100);
        size_t k = 0;
        if (pl != 0) {
            memcpy(path, h + 345, pl);
            path[pl] = '/';
            k = pl + 1u;
        }
        memcpy(path + k, h, nl);
        path[k + nl] = '\0';
        if (nl == 0) {
            (void)snprintf(why, whylen, "the header at %zu has no name", at);
            return -1;
        }
        if (octal(h + 124, 12, &size) != 0 || octal(h + 100, 8, &mode) != 0) {
            (void)snprintf(why, whylen, "%s: its size or mode isn't octal", path);
            return -1;
        }
        char type = h[156];
        if (type != '0' && type != '\0' && type != '5') {
            (void)snprintf(why, whylen, "%s: a link, a device or an extension (type '%c'): stubfs has files and directories only",
                           path, type >= ' ' && type < 127 ? type : '?');
            return -1;
        }
        int dir = type == '5';
        if (dir) {
            size = 0; /* (a directory's size field means nothing) */
        }
        at += 512u;
        if (size > len || at + size > len) {
            (void)snprintf(why, whylen, "the archive ends inside %s (%llu bytes from %zu, of %zu)", path,
                           (unsigned long long)size, at, len);
            return -1;
        }
        int err = archive_add(path, dir, (mode_t)mode, base + at, (size_t)size);
        if (err) {
            (void)snprintf(why, whylen, "%s: %s", path,
                           err == EXDEV          ? "a name with .., which leaves the root"
                           : err == ENFILE       ? "more files and directories than the node table"
                           : err == ENOSPC       ? "more names than the name table"
                           : err == ENAMETOOLONG ? "a name too long"
                           : err == EEXIST       ? "there twice"
                           : err == ENOTDIR      ? "under a file"
                           : err == EISDIR       ? "a file named as the root"
                                                 : "refused");
            return -1;
        }
        taken++;
        at += ((size_t)size + 511u) & ~(size_t)511u;
    }
    return taken;
}

/* ---- for the tests ---- */

unsigned fs_free_nodes(void)
{
    unsigned n = 0;
    for (uint32_t i = 0; i < STUBFS_NODES; i++) {
        n += !nodes[i].used;
    }
    return n;
}

int fs_check(void)
{
    static uint32_t links[STUBFS_NODES];
    static uint8_t named[STUBFS_NODES];
    memset(links, 0, sizeof links);
    memset(named, 0, sizeof named);
    size_t pages = 0;
    if (!nodes[FS_ROOT].used || !S_ISDIR(nodes[FS_ROOT].mode) || nodes[FS_ROOT].parent != FS_NONE) {
        return 0;
    }
    links[FS_ROOT] = 2;
    for (uint32_t i = 0; i < STUBFS_NAMES; i++) {
        if (!names[i].used) {
            continue;
        }
        uint32_t d = names[i].dir, n = names[i].node;
        if (d >= STUBFS_NODES || n >= STUBFS_NODES || !nodes[d].used || !nodes[n].used || !S_ISDIR(nodes[d].mode) ||
            names[i].name[0] == '\0' || strlen(names[i].name) > STUBFS_NAME_MAX || strchr(names[i].name, '/') != NULL) {
            return 0;
        }
        /* One name a directory, its parent that name's directory; no name
         * twice in a directory. */
        links[n]++;
        if (S_ISDIR(nodes[n].mode)) {
            if (nodes[n].parent != d || named[n]++ != 0) {
                return 0;
            }
            links[n]++;
            links[d]++;
        }
        for (uint32_t j = 0; j < i; j++) {
            if (names[j].used && names[j].dir == d && strcmp(names[j].name, names[i].name) == 0) {
                return 0;
            }
        }
    }
    for (uint32_t i = 0; i < STUBFS_NODES; i++) {
        struct fs_node *n = &nodes[i];
        if (!n->used) {
            continue;
        }
        if (n->nlink != links[i] || (i != FS_ROOT && n->nlink == 0 && n->holds == 0)) {
            return 0;
        }
        if (!S_ISDIR(n->mode) && !S_ISREG(n->mode)) {
            return 0;
        }
        if (!n->ro) {
            if (n->pages != (n->size + STUBFS_PAGE - 1u) / STUBFS_PAGE || (n->pages != 0) != (n->data != NULL)) {
                return 0;
            }
            pages += n->pages;
        } else if (n->pages != 0) {
            return 0;
        }
        /* A directory reaches the root by its parents. */
        if (S_ISDIR(n->mode) && n->nlink != 0) {
            uint32_t a = i;
            for (unsigned steps = 0; a != FS_ROOT; steps++) {
                if (steps > STUBFS_NODES || !nodes[a].used || !S_ISDIR(nodes[a].mode)) {
                    return 0;
                }
                a = nodes[a].parent;
            }
        }
    }
    return pages == fs_pool_used && fs_pool_used <= STUBFS_POOL_PAGES;
}
