/* SPDX-License-Identifier: GPL-3.0-only */
/* fstree.h - stubfs's tree (Phase 7 step 4; docs/phase7-plan.md, step 4's
 * design, items 2-4): the node table, the names, the paths, the writable
 * pool and the archive's parser, with nothing of Joist, the Hurd or
 * libports in them, so that the host's tests (test/) run the same code
 * stubfs.c serves from. One user of it at a time (stubfs.c's lock).
 *
 * The flags are its own (FS_*): the Hurd's O_* values aren't the host's.
 * Errors are errno's names (the host's values on the host, the Hurd's in
 * stubfs). */
#ifndef JOIST_USER_STUBFS_FSTREE_H
#define JOIST_USER_STUBFS_FSTREE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>

/* 0034's bounds, sized at build time. */
#ifndef STUBFS_NODES
#define STUBFS_NODES 128u
#endif
#ifndef STUBFS_NAMES
#define STUBFS_NAMES 256u
#endif
#ifndef STUBFS_POOL_PAGES
#define STUBFS_POOL_PAGES 1024u /* 4 MiB of writable contents */
#endif
#define STUBFS_NAME_MAX 59u
#define STUBFS_PAGE     4096u
#define FS_ROOT         0u
#define FS_NONE         STUBFS_NODES /* the root's parent: none */

/* A file or a directory. `used`: in the table; it leaves when it has no
 * name and no hold (an open, or the server's own). */
struct fs_node {
    uint8_t used;
    uint8_t ro;      /* from the archive: a file's contents, mode and name
                      * fixed (EACCES); a directory can't be removed or
                      * renamed, but takes new names */
    mode_t mode;     /* S_IFREG or S_IFDIR, and the permission bits */
    uint32_t nlink;  /* names (a directory: 2 and its subdirectories) */
    uint32_t holds;  /* opens on it, and whatever else keeps it */
    uint32_t gen;    /* st_gen: a counter bumped when a node is made */
    uint32_t parent; /* a directory's ".." */
    char *data;      /* a file's contents (ro: in the archive, in place) */
    size_t size;
    size_t pages;    /* of the pool, held by data */
    struct timespec atime, mtime, ctime;
    void *user[2];   /* the server's (stubfs.c: its pager, its identity port) */
};

/* A name in a directory: a directory is the names that have it as `dir`. */
struct fs_name {
    uint8_t used;
    uint32_t dir, node;
    char name[STUBFS_NAME_MAX + 1u];
};

extern struct fs_node fs_nodes[STUBFS_NODES];
extern struct fs_name fs_names[STUBFS_NAMES];
extern size_t fs_pool_used; /* pages */

/* The user's: the time now; and a node about to leave the table (its
 * user[] still there), if the user set one. */
void fs_now(struct timespec *t);
extern void (*fs_node_leaves)(uint32_t node);

/* Everything forgotten, then the root directory alone (node FS_ROOT, no
 * parent, mode 0755). */
void fs_init(void);

/* The ustar archive at BASE, LEN bytes, into the tree: its regular files
 * (their contents used in place: BASE must stay) and its directories. The
 * count of entries taken; or -1 and the reason in WHY (a malformed
 * archive, or one with what stubfs doesn't have: links, devices, names
 * that leave the root or are too long, more nodes or names than the
 * tables), the tree then to be thrown away (fs_init). */
int fs_archive_load(const char *base, size_t len, char *why, size_t whylen);

#define FS_READ      0x01u
#define FS_WRITE     0x02u
#define FS_EXEC      0x04u
#define FS_CREAT     0x08u
#define FS_EXCL      0x10u
#define FS_TRUNC     0x20u
#define FS_DIRECTORY 0x40u

/* PATH from directory START (dir_lookup): "." stays, ".." goes up but
 * never above FS_ROOT, a trailing slash wants a directory. With FS_CREAT a
 * missing last component is made (a regular file of MODE; *CREATED), with
 * FS_EXCL an existing one is EEXIST; FS_TRUNC empties a file opened. 0 and
 * *NODE, or ENOENT, ENOTDIR, EISDIR (a directory for writing), EEXIST,
 * ENAMETOOLONG, ENOSPC (the node or name table), EACCES (the mode bits
 * refuse FLAGS' access; or writing or truncating the read-only part). */
int fs_lookup(uint32_t start, const char *path, unsigned flags, mode_t mode, uint32_t *node, int *created);
/* A file fs_lookup just made, unmade (its open failed). */
void fs_uncreate(uint32_t node);

/* In directory DIR, NAME one component. */
int fs_mkdir(uint32_t dir, const char *name, mode_t mode);
int fs_rmdir(uint32_t dir, const char *name);
int fs_unlink(uint32_t dir, const char *name);
int fs_link(uint32_t dir, uint32_t node, const char *name, int excl);
int fs_rename(uint32_t from, const char *oldname, uint32_t to, const char *newname, int excl);
/* A file with no name, held once (it lives while it is held). */
int fs_mkfile(uint32_t dir, mode_t mode, uint32_t *node);

/* DIR's entries in order: 0 ".", 1 "..", then its names. *CURSOR starts
 * at 0; each call gives the next (1) or says there is none (0). */
int fs_dir_next(uint32_t dir, int *cursor, const char **name, uint32_t *node);
int fs_dir_empty(uint32_t dir);
/* Whether DIR is still in the tree (not removed while open). */
int fs_dir_live(uint32_t dir);

/* A file's contents. fs_resize: SIZE bytes long (new bytes zero): 0, or
 * EACCES (the read-only part), EINVAL (not a regular file), EFBIG, ENOSPC
 * (the pool). fs_write: CNT bytes at AT, the file grown as needed: 0, or
 * the same. fs_readable: how many of AMOUNT bytes at AT there are, and
 * where (in place). */
int fs_resize(uint32_t node, size_t size);
int fs_write(uint32_t node, size_t at, const void *data, size_t cnt);
size_t fs_readable(uint32_t node, size_t at, size_t amount, const char **where);
/* The mode bits (not the read-only part's: EACCES). */
int fs_chmod(uint32_t node, mode_t mode);

/* A hold on a node (an open): it stays in the table without a name. */
void fs_hold(uint32_t node);
void fs_release(uint32_t node);

/* The table's free nodes; the invariants, for the tests: 1 if every count
 * agrees with the tables (links, parents, the pool), else 0. */
unsigned fs_free_nodes(void);
int fs_check(void);

#endif
