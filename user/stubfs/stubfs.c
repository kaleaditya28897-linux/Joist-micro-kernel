/* SPDX-License-Identifier: GPL-3.0-only */
/* stubfs.c - the stub filesystem (Phase 7 step 4; docs/phase7-plan.md,
 * choice 8 and step 4's design, items 2-4; decision 0034, item 3): a
 * directory tree in memory, served on the Hurd's own fs.defs and io.defs
 * (joistmig's servers from the Hurd's files, tools/phase7/stubs.sh) with the
 * Hurd's libports, and io_map through libpager as user/pagertr has it, so
 * that glibc's file calls (sysdeps/mach/hurd, unchanged) have a filesystem
 * under them before Phase 8 brings ext2fs. A test fixture, not a
 * filesystem: nothing persists, there is one user, and the only
 * permissions are the mode bits.
 *
 * The tree (fstree.c, which the host's tests run too: test/):
 *  - a read-only part from a boot module, a ustar archive the root maps
 *    into this task before it starts (its address and its length are
 *    argv[1] and argv[2]; without them the tree starts empty): each file's
 *    contents stay in the archive's pages, and writing, truncating,
 *    unlinking, renaming or chmod'ing one is EACCES; the archive is
 *    checked as it is read, and a malformed one stops stubfs with the
 *    reason;
 *  - writable files and directories in memory, their contents in pages
 *    counted against a fixed pool (STUBFS_POOL_PAGES; ENOSPC past it);
 *  - /tmp, made at start if the archive has none.
 * Fixed tables (0034's bounds): STUBFS_NODES nodes, STUBFS_NAMES names,
 * STUBFS_OPENS opens; a request past one is ENOSPC or ENFILE to its caller.
 *
 * A port is an open (libports' port, found by its badge): a reference to
 * a peropen (the node, the open modes, the file pointer), which
 * io_duplicate's ports share, as on the Hurd. dir_lookup walks from the
 * open's node; there are no symbolic links and no translators, so every
 * lookup ends here (FS_RETRY_NORMAL, an empty retry name). A node unlinked
 * while open lives until its last open goes (no-senders).
 *
 * What it serves (23 routines, each with a test in
 * user/glibctest/files.c): the design's item 4, dir_lookup, dir_mkdir,
 * dir_rmdir, dir_unlink, dir_rename, dir_readdir, file_set_size,
 * file_chmod; io_read, io_write, io_seek, io_stat, io_map,
 * io_get_openmodes, io_set_all_openmodes, io_duplicate, io_identity; and
 * the six the owner added to that list (2026-12-09): dir_mkfile,
 * file_utimens, file_check_access, file_sync, file_statfs, io_readable.
 * Every other routine of fs.defs and io.defs is answered MIG_BAD_ID,
 * glibc's EOPNOTSUPP (stubs.sh lists what a build serves in
 * stubfs.served.txt). Built with STUBFS_EXTRA it serves 8 more, the first
 * stubfs.c's others, which item 4 doesn't list: dir_link, file_chown,
 * file_syncfs, io_set_some_openmodes, io_clear_some_openmodes,
 * io_restrict_auth, io_server_version, io_pathconf.
 *
 * io_map (0033, libpager on Joist): a file mapped has a pager (made at its
 * first io_map, in a bucket of its own that libpager's workers serve),
 * whose pages are the file's contents: pager_read_page copies one out,
 * pager_write_page (msync, a shared mapping's eviction) one in. mm keeps
 * the pages it read, so the file's own calls keep the two views one:
 * io_read has mm write the range's dirty pages back first (pager_sync);
 * io_write and a change of size have them written back and dropped before
 * (pager_return), and whatever was read again meanwhile dropped after
 * (pager_flush), and mm told the size (pager_joist_set_size). A file never
 * mapped pays none of it. A node that leaves the table (no name, no open)
 * takes its pager with it (pager_shutdown): mm never says when a file's
 * last mapping went, so a mapping doesn't keep an unlinked, closed file
 * (its pages mm still has stay; the rest fault, BUS_OBJERR).
 *
 * It never waits on a client: one thread serves fs.defs and io.defs
 * (libports' one thread; libpager's workers serve mm alone), every routine
 * runs to its end, the tree under one lock (which the no-senders thread's
 * clean-up and the pager's callbacks take too) that is never held across a
 * call out, and nothing here calls out but to the console, to mm for a
 * mapped file (above: mm answers when its helpers have this server's own
 * workers' answers, never a client's), and, once, to the root
 * (stubreg.defs: its root directory's port, which the root gives the
 * programs it starts as their root and working directories). */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/hurd_types.h>
#include <hurd/ports.h>
#include <mach.h>
#include <mach/mig_errors.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <time.h>
#include <unistd.h>
#include <hurd/pager.h>
#include "stubfs.h"
#include "fstree.h"
#include "fs_S.h"
#include "io_S.h"
#include "stubreg_U.h"

#ifndef STUBFS_OPENS
#define STUBFS_OPENS 256u
#endif
#define STUBFS_FSID 0x4a6f6973 /* "Jois" */
#define ROOT        FS_ROOT
#define nodes       fs_nodes
#define pool_used   fs_pool_used

struct peropen {
    uint32_t refs; /* ports */
    uint32_t node;
    int flags; /* O_READ, O_WRITE, O_EXEC, O_APPEND, ... */
    loff_t off;
};

struct stubfs_open {
    struct port_info pi;
    struct peropen *po;
};

/* A mapped file's pager names its node, and which use of the table's entry
 * (st_gen): a request for a node that has left finds nothing. */
struct user_pager_info {
    uint32_t node, gen;
};
#define PAGER_OF(n) ((struct pager *)(n)->user[0])
#define IDPORT_OF(n) ((struct port_info *)(n)->user[1])

static unsigned nopens; /* ports */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct port_class *open_class, *id_class;
static struct port_bucket *bucket, *pager_bucket;
static struct port_info *fsid_port;

#define OPEN_MODES (O_READ | O_WRITE | O_EXEC)
#define USER_MODES (O_APPEND | O_NONBLOCK | O_ASYNC | O_FSYNC | O_NOATIME)

void fs_now(struct timespec *t)
{
    if (clock_gettime(CLOCK_REALTIME, t) != 0) {
        t->tv_sec = 0;
        t->tv_nsec = 0;
    }
}
#define now fs_now

/* ---- what a node that leaves takes with it ---- */

/* Pagers and identity ports of nodes that left, to be ended once the lock
 * is let go (ending a pager calls mm, which may call this server's
 * workers: never under the lock). At most one of each a node. */
static struct pager *doomed_pager[STUBFS_NODES];
static struct port_info *doomed_id[STUBFS_NODES];
static unsigned ndoomed_pager, ndoomed_id;

/* fstree's hook: node I leaves the table (under the lock). */
static void node_leaves(uint32_t i)
{
    struct fs_node *n = &nodes[i];
    if (PAGER_OF(n) != NULL) {
        doomed_pager[ndoomed_pager++] = PAGER_OF(n);
    }
    if (IDPORT_OF(n) != NULL) {
        doomed_id[ndoomed_id++] = IDPORT_OF(n);
    }
    n->user[0] = n->user[1] = NULL;
}

/* After the lock: the doomed ended. */
static void settle(void)
{
    for (;;) {
        struct pager *p = NULL;
        struct port_info *id = NULL;
        pthread_mutex_lock(&lock);
        if (ndoomed_pager != 0) {
            p = doomed_pager[--ndoomed_pager];
        } else if (ndoomed_id != 0) {
            id = doomed_id[--ndoomed_id];
        }
        pthread_mutex_unlock(&lock);
        if (p != NULL) {
            pager_shutdown(p); /* mm's pages of it dropped; no request answered again */
            ports_port_deref(p);
        } else if (id != NULL) {
            ports_destroy_right(id);
            ports_port_deref(id);
        } else {
            return;
        }
    }
}

/* ---- opens ---- */

/* A new port on PO (a reference taken), or on a new peropen of NODE with
 * FLAGS (PO null): 0 and *OUT (a libports reference, the caller's), or
 * ENFILE, ENOMEM. */
static error_t open_new(struct peropen *po, uint32_t node, int flags, struct stubfs_open **out)
{
    if (nopens >= STUBFS_OPENS) {
        return ENFILE;
    }
    struct peropen *fresh = NULL;
    if (po == NULL) {
        fresh = po = malloc(sizeof *po);
        if (po == NULL) {
            return ENOMEM;
        }
        po->refs = 0;
        po->node = node;
        po->flags = flags;
        po->off = 0;
    }
    struct stubfs_open *o;
    error_t err = ports_create_port(open_class, bucket, sizeof *o, &o);
    if (err) {
        free(fresh);
        return err;
    }
    o->po = po;
    if (po->refs++ == 0) {
        fs_hold(po->node);
    }
    nopens++;
    *out = o;
    return 0;
}

/* A send right to PORT's port for a reply to carry away (MOVE_SEND), made
 * here and not by the reply (MAKE_SEND) so that the kernel's refusal is
 * seen: it keeps an account a badged port with senders, of a table of its
 * own (JOIST_MAX_BADGE_ACCTS, the whole system's), and a reply that can't
 * make its right fails as a whole (MACH_SEND_INVALID_RIGHT to the client,
 * and a port left that nobody ever holds). ENFILE: the system's table of
 * open files is full. */
static error_t send_right(void *port, mach_port_t *right, mach_msg_type_name_t *type)
{
    mach_port_t r = ports_get_right(port);
    if (mach_port_insert_right(mach_task_self(), r, r, MACH_MSG_TYPE_MAKE_SEND) != 0) {
        return ENFILE;
    }
    *right = r;
    *type = MACH_MSG_TYPE_MOVE_SEND;
    return 0;
}

/* An open just made whose send right couldn't be: gone again (the lock
 * not held: open_clean takes it). */
static void open_unmake(struct stubfs_open *o)
{
    ports_destroy_right(o);
    ports_port_deref(o);
}

/* libports' clean-up of a port whose last reference went (its last sender
 * gone: the no-senders thread; or the root directory's at the end). */
static void open_clean(void *p)
{
    struct stubfs_open *o = p;
    pthread_mutex_lock(&lock);
    struct peropen *po = o->po;
    nopens--;
    if (--po->refs == 0) {
        fs_release(po->node);
        free(po);
    }
    pthread_mutex_unlock(&lock);
    settle();
}

/* Joist's cap_read (call 24, docs/abi.md; as libpager's joist.c has it): 0
 * with the capability's type and rights (type | rights << 8), its badge
 * and, for an endpoint, the endpoint's identity (0033). */
static uint64_t cap_read(uint64_t slot, uint64_t *type_rights, uint64_t *badge, uint64_t *ident)
{
    register uint64_t r10 __asm__("r10") = 0;
    register uint64_t r8 __asm__("r8") = 0;
    register uint64_t r9 __asm__("r9") = 0;
    uint64_t rax = 24, rdi = slot, rsi = 0, rdx = 0;
    __asm__ volatile("syscall"
                     : "+a"(rax), "+D"(rdi), "+S"(rsi), "+d"(rdx), "+r"(r10), "+r"(r8), "+r"(r9)
                     :
                     : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
    *type_rights = rdx;
    *badge = r8;
    *ident = r10;
    return rax;
}
#define CAP_ENDPOINT 1u /* (cap_read's type: an endpoint) */

/* A port a request carries as an argument (dir_rename's new directory,
 * dir_link's file): one of this server's opens, or NULL. On Mach a send
 * right to a port arrives at the port's receiver under the receive right's
 * own name, which ports_lookup_port finds. On Joist it arrives as a
 * capability in a name of its own (joist-names.h), so it is known by what
 * the kernel says of it: the endpoint this bucket receives on, and the
 * port's badge (libports' on Joist: ports_lookup_payload). The name is
 * kept in arg_name for the routine, which gives it up if it succeeds (as
 * the Hurd's servers deallocate such a right; libports drops a failed
 * request's rights itself). One request at a time: one arg_name. */
static mach_port_t arg_name = MACH_PORT_NULL;

stubfs_open_t stubfs_begin(mach_port_t name)
{
    arg_name = MACH_PORT_NULL;
    if (!MACH_PORT_VALID(name)) {
        return NULL;
    }
    stubfs_open_t o = ports_lookup_port(bucket, name, open_class);
    if (o != NULL) {
        return o;
    }
    uint64_t tr, badge, ident, str, sbadge, sident;
    if (cap_read(name, &tr, &badge, &ident) != 0 || cap_read(bucket->portset, &str, &sbadge, &sident) != 0 ||
        (tr & 0xffu) != CAP_ENDPOINT || (str & 0xffu) != CAP_ENDPOINT || sident == 0 || ident != sident || badge == 0) {
        return NULL; /* another server's port, or no port */
    }
    o = ports_lookup_payload(bucket, badge, open_class);
    if (o != NULL) {
        arg_name = name;
    }
    return o;
}

/* The argument's right given up, the routine having succeeded. */
static void arg_consumed(void)
{
    if (MACH_PORT_VALID(arg_name)) {
        (void)mach_port_deallocate(mach_task_self(), arg_name);
    }
    arg_name = MACH_PORT_NULL;
}

stubfs_open_t stubfs_begin_payload(unsigned long payload)
{
    return ports_lookup_payload(bucket, payload, open_class);
}

void stubfs_end(stubfs_open_t o)
{
    if (o != NULL) {
        ports_port_deref(o);
    }
}

/* What every routine starts with: the request's target must be an open. */
#define ENTER(o)                 \
    do {                         \
        if ((o) == NULL) {       \
            return EOPNOTSUPP;   \
        }                        \
        pthread_mutex_lock(&lock); \
    } while (0)
#define LEAVE(err)                   \
    do {                             \
        error_t leave_ = (err);      \
        pthread_mutex_unlock(&lock); \
        settle();                    \
        return leave_;               \
    } while (0)

/* ---- a mapped file's pager (io_map; libpager on Joist, 0033) ---- */

/* The node a pager's request is for, or null if it has left the table
 * since (under the lock). */
static struct fs_node *pager_node(struct user_pager_info *u)
{
    struct fs_node *n = &nodes[u->node];
    return u->node < STUBFS_NODES && n->used && n->gen == u->gen ? n : NULL;
}

/* A reference to node N's pager for use after the lock, or null: it has
 * none (never mapped). Under the lock. */
static struct pager *pager_ref(struct fs_node *n)
{
    struct pager *p = PAGER_OF(n);
    if (p != NULL) {
        ports_port_ref(p);
    }
    return p;
}

error_t pager_read_page(struct user_pager_info *u, vm_offset_t page, vm_address_t *buf, int *write_lock)
{
    /* The buffer the user allocates and libpager frees (upstream's
     * contract): before the lock, as it asks mm. */
    char *b = mmap(0, STUBFS_PAGE, PROT_READ | PROT_WRITE, MAP_ANON, 0, 0);
    if (b == MAP_FAILED) {
        return EIO;
    }
    pthread_mutex_lock(&lock);
    struct fs_node *n = pager_node(u);
    if (n == NULL || page >= n->size) {
        pthread_mutex_unlock(&lock);
        munmap(b, STUBFS_PAGE);
        return EIO;
    }
    /* The bytes past the end of the file read as zero (the buffer's). */
    size_t k = n->size - page < STUBFS_PAGE ? n->size - page : STUBFS_PAGE;
    memcpy(b, n->data + page, k);
    /* The read-only part's pages are never to be written back; a writable
     * file's need no unlock first (0033's MM_PGR_WRITABLE). */
    *write_lock = n->ro;
    pthread_mutex_unlock(&lock);
    *buf = (vm_address_t)b;
    return 0;
}

error_t pager_write_page(struct user_pager_info *u, vm_offset_t page, vm_address_t buf)
{
    pthread_mutex_lock(&lock);
    struct fs_node *n = pager_node(u);
    error_t err = 0;
    if (n != NULL && n->ro) {
        err = EIO; /* (mm never sends one: no writable capability to it) */
    } else if (n != NULL && page < n->size) {
        /* Within the file as it is now; what the page has past its end
         * is nothing of the file's. */
        size_t k = n->size - page < STUBFS_PAGE ? n->size - page : STUBFS_PAGE;
        memcpy(n->data + page, (const void *)buf, k);
        now(&n->mtime);
        n->ctime = n->mtime;
    }
    /* (A node that left, a page past the end: a write-back with nowhere to
     * go, dropped.) */
    pthread_mutex_unlock(&lock);
    return err;
}

error_t pager_unlock_page(struct user_pager_info *u, vm_offset_t address)
{
    pthread_mutex_lock(&lock);
    struct fs_node *n = pager_node(u);
    error_t err = n != NULL && !n->ro ? 0 : EIO;
    pthread_mutex_unlock(&lock);
    return err;
}

void pager_notify_evict(struct user_pager_info *u, vm_offset_t page)
{
}

error_t pager_report_extent(struct user_pager_info *u, vm_address_t *offset, vm_size_t *size)
{
    pthread_mutex_lock(&lock);
    struct fs_node *n = pager_node(u);
    *offset = 0;
    *size = n != NULL ? n->size : 0;
    pthread_mutex_unlock(&lock);
    return 0;
}

void pager_clear_user_data(struct user_pager_info *u)
{
}

void pager_dropweak(struct user_pager_info *u)
{
}

/* A size changed (after the lock): mm told, and every page it has of the
 * file dropped (written back before, by the caller's pager_return), so
 * that the next fault reads the file as it is now. */
static void pager_resized(struct pager *p, size_t size)
{
    (void)pager_joist_set_size(p, size);
    pager_flush(p, 1);
}

kern_return_t S_io_map(stubfs_open_t o, mach_port_t *rdobj, mach_msg_type_name_t *rdtype, mach_port_t *wrobj,
                       mach_msg_type_name_t *wrtype)
{
    ENTER(o);
    struct peropen *po = o->po;
    struct fs_node *n = &nodes[po->node];
    if (!S_ISREG(n->mode)) {
        LEAVE(ENODEV); /* POSIX's mmap of what can't be mapped */
    }
    if (!(po->flags & (O_READ | O_WRITE))) {
        LEAVE(EBADF);
    }
    struct pager *p = PAGER_OF(n);
    if (p == NULL) {
        p = pager_create_alloc(sizeof(struct user_pager_info), pager_bucket, 1, MEMORY_OBJECT_COPY_DELAY, 0);
        if (p == NULL) {
            LEAVE(errno);
        }
        struct user_pager_info *u = pager_get_upi(p);
        u->node = po->node;
        u->gen = n->gen;
        n->user[0] = p; /* the node's reference, until it leaves */
    }
    /* As libdiskfs: the read-only object to an open for reading, the
     * writable one to an open for writing (never of the read-only part:
     * dir_lookup refuses that open). */
    *rdobj = MACH_PORT_NULL;
    *rdtype = MACH_MSG_TYPE_COPY_SEND;
    *wrobj = MACH_PORT_NULL;
    *wrtype = MACH_MSG_TYPE_COPY_SEND;
    if (po->flags & O_READ) {
        *rdobj = pager_create_ro_port(p);
        if (!MACH_PORT_VALID(*rdobj)) {
            LEAVE(errno);
        }
        *rdtype = MACH_MSG_TYPE_MOVE_SEND;
    }
    if ((po->flags & O_WRITE) && !n->ro) {
        *wrobj = pager_get_port(p);
        *wrtype = MACH_MSG_TYPE_MAKE_SEND;
    }
    LEAVE(0);
}

/* ---- fs.defs: directories ---- */

kern_return_t S_dir_lookup(stubfs_open_t start, const_string_t path, int flags, mode_t mode, retry_type *do_retry,
                           string_t retry_name, mach_port_t *result, mach_msg_type_name_t *result_poly)
{
    ENTER(start);
    if (nopens >= STUBFS_OPENS) {
        LEAVE(ENFILE); /* before anything is made or truncated */
    }
    struct pager *p = NULL;
    if (flags & O_TRUNC) {
        /* A mapped file about to be emptied: its dirty pages written back
         * and dropped first (looked up twice: the first finds it). */
        uint32_t was;
        int c;
        if (fs_lookup(start->po->node, path, 0, 0, &was, &c) == 0 && (p = pager_ref(&nodes[was])) != NULL) {
            pthread_mutex_unlock(&lock);
            pager_return(p, 1);
            pthread_mutex_lock(&lock);
        }
    }
    unsigned f = ((flags & O_READ) ? FS_READ : 0) | ((flags & O_WRITE) ? FS_WRITE : 0) |
                 ((flags & O_EXEC) ? FS_EXEC : 0) | ((flags & O_CREAT) ? FS_CREAT : 0) |
                 ((flags & O_EXCL) ? FS_EXCL : 0) | ((flags & O_TRUNC) ? FS_TRUNC : 0) |
                 ((flags & O_DIRECTORY) ? FS_DIRECTORY : 0);
    uint32_t at = 0;
    int created = 0;
    error_t err = fs_lookup(start->po->node, path, f, mode, &at, &created);
    struct stubfs_open *o = NULL;
    if (!err) {
        err = open_new(NULL, at, flags & (OPEN_MODES | USER_MODES), &o);
        if (err && created) {
            fs_uncreate(at);
        }
    }
    if (!err) {
        err = send_right(o, result, result_poly);
        if (err) {
            /* (A file O_TRUNC emptied stays emptied: the open was allowed.) */
            if (created) {
                fs_uncreate(at);
            }
            pthread_mutex_unlock(&lock);
            open_unmake(o);
            settle();
            return err;
        }
    }
    size_t size = err ? 0 : nodes[at].size;
    if (!err) {
        *do_retry = FS_RETRY_NORMAL;
        retry_name[0] = '\0';
    }
    pthread_mutex_unlock(&lock);
    if (o != NULL) {
        ports_port_deref(o);
    }
    if (p != NULL) {
        if (!err) {
            pager_resized(p, size);
        }
        ports_port_deref(p);
    }
    settle();
    return err;
}

static error_t a_dir(stubfs_open_t d)
{
    return S_ISDIR(nodes[d->po->node].mode) ? 0 : ENOTDIR;
}

kern_return_t S_dir_mkdir(stubfs_open_t d, const_string_t name, mode_t mode)
{
    ENTER(d);
    LEAVE(fs_mkdir(d->po->node, name, mode));
}

kern_return_t S_dir_rmdir(stubfs_open_t d, const_string_t name)
{
    ENTER(d);
    LEAVE(fs_rmdir(d->po->node, name));
}

kern_return_t S_dir_unlink(stubfs_open_t d, const_string_t name)
{
    ENTER(d);
    LEAVE(fs_unlink(d->po->node, name));
}

kern_return_t S_dir_rename(stubfs_open_t od, const_string_t oldname, stubfs_open_t nd, const_string_t newname,
                           int excl)
{
    ENTER(od);
    if (nd == NULL) {
        LEAVE(EXDEV); /* not one of this filesystem's */
    }
    error_t err = fs_rename(od->po->node, oldname, nd->po->node, newname, excl);
    if (!err) {
        arg_consumed();
    }
    LEAVE(err);
}

/* Entries from ENTRY on ("." is 0, ".." 1, then the names in the table's
 * order), at most NENTRIES (-1: all) and BUFSIZ bytes (0: all), as struct
 * dirent each (64-bit, the Hurd's wire format). */
kern_return_t S_dir_readdir(stubfs_open_t d, data_t *data, mach_msg_type_number_t *cnt, boolean_t *dealloc, int entry,
                            int nentries, vm_size_t bufsiz, int *amount)
{
    ENTER(d);
    if (!(d->po->flags & O_READ)) {
        LEAVE(EBADF);
    }
    uint32_t dir = d->po->node;
    if (a_dir(d)) {
        LEAVE(ENOTDIR);
    }
    if (entry < 0) {
        LEAVE(EINVAL);
    }
    /* Two passes: the size, then the entries. */
    char *buf = NULL;
    size_t need = 0;
    int count = 0;
    for (int pass = 0; pass < 2; pass++) {
        size_t at = 0;
        int idx = 0, cursor = 0;
        const char *nm;
        uint32_t node;
        count = 0;
        while (fs_dir_next(dir, &cursor, &nm, &node)) {
            if (idx++ < entry) {
                continue;
            }
            if (nentries >= 0 && count >= nentries) {
                break;
            }
            size_t len = strlen(nm);
            size_t rec = (offsetof(struct dirent, d_name) + len + 1u + 7u) & ~(size_t)7u;
            if (bufsiz != 0 && at + rec > bufsiz) {
                break;
            }
            if (pass == 1) {
                struct dirent *e = (struct dirent *)(void *)(buf + at);
                memset(e, 0, rec);
                e->d_ino = node + 2u;
                e->d_reclen = (unsigned short)rec;
                e->d_type = S_ISDIR(nodes[node].mode) ? DT_DIR : DT_REG;
                e->d_namlen = (unsigned char)len;
                memcpy(e->d_name, nm, len);
            }
            at += rec;
            count++;
        }
        if (pass == 0) {
            need = at;
            *dealloc = 0;
            if (need <= *cnt) {
                buf = *data;
            } else {
                buf = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
                if (buf == MAP_FAILED) {
                    LEAVE(ENOMEM);
                }
                *dealloc = 1;
            }
        }
    }
    *data = buf;
    *cnt = (mach_msg_type_number_t)need;
    *amount = count;
    if (!(d->po->flags & O_NOATIME)) {
        now(&nodes[dir].atime);
    }
    LEAVE(0);
}

/* ---- fs.defs: files ---- */

kern_return_t S_file_set_size(stubfs_open_t f, loff_t size)
{
    ENTER(f);
    uint32_t i = f->po->node;
    struct fs_node *n = &nodes[i];
    if (!(f->po->flags & O_WRITE)) {
        LEAVE(EBADF);
    }
    if (!S_ISREG(n->mode) || size < 0) {
        LEAVE(EINVAL);
    }
    struct pager *p = n->ro ? NULL : pager_ref(n);
    if (p != NULL) {
        pthread_mutex_unlock(&lock);
        pager_return(p, 1); /* a mapping's writes first, then every page dropped */
        pthread_mutex_lock(&lock);
    }
    error_t err = fs_resize(i, (size_t)size);
    pthread_mutex_unlock(&lock);
    if (p != NULL) {
        if (!err) {
            pager_resized(p, (size_t)size);
        }
        ports_port_deref(p);
    }
    settle();
    return err;
}

kern_return_t S_file_chmod(stubfs_open_t f, mode_t mode)
{
    ENTER(f);
    LEAVE(fs_chmod(f->po->node, mode));
}

/* ---- io.defs ---- */

kern_return_t S_io_read(stubfs_open_t o, data_t *data, mach_msg_type_number_t *cnt, loff_t offset, vm_size_t amount)
{
    ENTER(o);
    struct peropen *po = o->po;
    struct fs_node *n = &nodes[po->node];
    if (!(po->flags & O_READ)) {
        LEAVE(EBADF);
    }
    if (S_ISDIR(n->mode)) {
        LEAVE(EISDIR);
    }
    loff_t at = offset == -1 ? po->off : offset;
    if (at < 0) {
        LEAVE(EINVAL);
    }
    struct pager *p = n->ro ? NULL : pager_ref(n);
    if (p != NULL) {
        /* Mapped: what a shared mapping wrote and mm still holds, written
         * back first (pager_write_page, by libpager's workers). */
        pthread_mutex_unlock(&lock);
        pager_sync_some(p, (vm_address_t)at, amount, 1);
        ports_port_deref(p);
        pthread_mutex_lock(&lock);
    }
    const char *from;
    size_t k = fs_readable(po->node, (size_t)at, amount, &from);
    if (k > *cnt) {
        /* Past the room the stub gives: memory of its own, which the stub
         * hands over (through the caller's window, 0032) and then frees. */
        char *buf = mmap(NULL, k, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
        if (buf == MAP_FAILED) {
            LEAVE(ENOMEM);
        }
        *data = buf;
    }
    if (k != 0) {
        memcpy(*data, from, k);
    }
    *cnt = (mach_msg_type_number_t)k;
    if (offset == -1) {
        po->off += (loff_t)k;
    }
    if (!(po->flags & O_NOATIME)) {
        now(&n->atime);
    }
    LEAVE(0);
}

kern_return_t S_io_write(stubfs_open_t o, const_data_t data, mach_msg_type_number_t cnt, loff_t offset,
                         vm_size_t *amount)
{
    ENTER(o);
    struct peropen *po = o->po;
    struct fs_node *n = &nodes[po->node];
    if (!(po->flags & O_WRITE)) {
        LEAVE(EBADF);
    }
    loff_t at = offset == -1 ? ((po->flags & O_APPEND) ? (loff_t)n->size : po->off) : offset;
    if (at < 0) {
        LEAVE(EINVAL);
    }
    struct pager *p = n->ro || cnt == 0 ? NULL : pager_ref(n);
    if (p != NULL) {
        /* Mapped: the range's dirty pages written back and its pages
         * dropped, so the bytes written here aren't under a stale page (the
         * file pointer and the size stay: one thread serves). */
        pthread_mutex_unlock(&lock);
        pager_return_some(p, (vm_address_t)at, cnt, 1);
        pthread_mutex_lock(&lock);
    }
    size_t before = n->size;
    error_t err = fs_write(po->node, (size_t)at, data, cnt);
    size_t after = n->size;
    if (!err) {
        *amount = cnt;
        if (offset == -1) {
            po->off = at + (loff_t)cnt;
        }
    }
    pthread_mutex_unlock(&lock);
    if (p != NULL) {
        if (!err) {
            if (after != before) {
                (void)pager_joist_set_size(p, after);
            }
            /* And whatever a mapper read again meanwhile. */
            pager_flush_some(p, (vm_address_t)at, cnt, 1);
        }
        ports_port_deref(p);
    }
    settle();
    return err;
}

kern_return_t S_io_seek(stubfs_open_t o, loff_t offset, int whence, loff_t *newp)
{
    ENTER(o);
    struct peropen *po = o->po;
    loff_t base;
    switch (whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = po->off;
        break;
    case SEEK_END:
        base = (loff_t)nodes[po->node].size;
        break;
    default:
        LEAVE(EINVAL);
    }
    if (__builtin_add_overflow(base, offset, &base) || base < 0) {
        LEAVE(EINVAL);
    }
    po->off = base;
    *newp = base;
    LEAVE(0);
}

kern_return_t S_io_get_openmodes(stubfs_open_t o, int *bits)
{
    ENTER(o);
    *bits = o->po->flags;
    LEAVE(0);
}

kern_return_t S_io_set_all_openmodes(stubfs_open_t o, int bits)
{
    ENTER(o);
    o->po->flags = (o->po->flags & ~USER_MODES) | (bits & USER_MODES);
    LEAVE(0);
}

kern_return_t S_io_stat(stubfs_open_t o, io_statbuf_t *st)
{
    ENTER(o);
    uint32_t i = o->po->node;
    struct fs_node *n = &nodes[i];
    memset(st, 0, sizeof *st);
    st->st_fstype = FSTYPE_MISC;
    st->st_dev = STUBFS_FSID;
    st->st_ino = i + 2u;
    st->st_gen = n->gen;
    st->st_mode = n->mode;
    st->st_nlink = n->nlink;
    st->st_size = (off_t)n->size;
    st->st_blksize = STUBFS_PAGE;
    st->st_blocks = (blkcnt_t)(n->ro ? (n->size + 511u) / 512u : n->pages * (STUBFS_PAGE / 512u));
    st->st_atim = n->atime;
    st->st_mtim = n->mtime;
    st->st_ctim = n->ctime;
    LEAVE(0);
}

/* Another port on the same open: the file pointer and the modes shared. */
kern_return_t S_io_duplicate(stubfs_open_t o, mach_port_t *newport, mach_msg_type_name_t *poly)
{
    ENTER(o);
    struct stubfs_open *d;
    error_t err = open_new(o->po, 0, 0, &d);
    if (err) {
        LEAVE(err);
    }
    err = send_right(d, newport, poly);
    pthread_mutex_unlock(&lock);
    if (err) {
        open_unmake(d);
        settle();
        return err;
    }
    ports_port_deref(d);
    return 0;
}

/* Which file this is: a port of the node's own (the same for every open
 * of it, made at the first asking and kept until the node leaves), the
 * filesystem's, and the file's number (io_stat's st_ino). glibc's getcwd
 * walks up by these. */
kern_return_t S_io_identity(stubfs_open_t o, mach_port_t *idport, mach_msg_type_name_t *idtype, mach_port_t *fsidport,
                            mach_msg_type_name_t *fsidtype, ino64_t *fileno)
{
    ENTER(o);
    uint32_t i = o->po->node;
    struct fs_node *n = &nodes[i];
    struct port_info *id = IDPORT_OF(n);
    if (id == NULL) {
        error_t err = ports_create_port(id_class, bucket, sizeof *id, &id);
        if (err) {
            LEAVE(err);
        }
        n->user[1] = id; /* the node's reference, until it leaves */
    }
    error_t err = send_right(id, idport, idtype);
    if (!err) {
        err = send_right(fsid_port, fsidport, fsidtype);
        if (err) {
            (void)mach_port_deallocate(mach_task_self(), *idport);
        }
    }
    *fileno = i + 2u;
    LEAVE(err);
}

/* ---- the six routines added to item 4's list (the owner's answer to
 * the findings' Q2, 2026-12-09): served by every build ---- */

/* A file with no name (O_TMPFILE, tmpfile): it lives while it is open. */
kern_return_t S_dir_mkfile(stubfs_open_t d, int flags, mode_t mode, mach_port_t *newnode,
                           mach_msg_type_name_t *newnode_poly)
{
    ENTER(d);
    uint32_t n;
    error_t err = fs_mkfile(d->po->node, mode, &n);
    if (err) {
        LEAVE(err);
    }
    struct stubfs_open *o;
    err = open_new(NULL, n, flags & (OPEN_MODES | USER_MODES), &o);
    fs_release(n); /* fs_mkfile's hold: the open has its own, or it goes */
    if (err) {
        LEAVE(err);
    }
    err = send_right(o, newnode, newnode_poly);
    pthread_mutex_unlock(&lock);
    if (err) {
        open_unmake(o);
        settle();
        return err;
    }
    ports_port_deref(o);
    return 0;
}

kern_return_t S_file_utimens(stubfs_open_t f, timespec_t atime, timespec_t mtime)
{
    ENTER(f);
    struct fs_node *n = &nodes[f->po->node];
    if (n->ro) {
        LEAVE(EACCES);
    }
    struct timespec t;
    now(&t);
    if (atime.tv_nsec == UTIME_NOW) {
        n->atime = t;
    } else if (atime.tv_nsec != UTIME_OMIT) {
        n->atime = atime;
    }
    if (mtime.tv_nsec == UTIME_NOW) {
        n->mtime = t;
    } else if (mtime.tv_nsec != UTIME_OMIT) {
        n->mtime = mtime;
    }
    n->ctime = t;
    LEAVE(0);
}

kern_return_t S_file_check_access(stubfs_open_t f, int *allowed)
{
    ENTER(f);
    struct fs_node *n = &nodes[f->po->node];
    *allowed = ((n->mode & S_IRUSR) ? O_READ : 0) | ((n->mode & S_IWUSR) && !n->ro ? O_WRITE : 0) |
               ((n->mode & S_IXUSR) ? O_EXEC : 0);
    LEAVE(0);
}

/* Nothing to write anywhere: in memory is all there is. */
kern_return_t S_file_sync(stubfs_open_t f, int wait, int omit_metadata)
{
    ENTER(f);
    LEAVE(0);
}

kern_return_t S_file_statfs(stubfs_open_t f, fsys_statfsbuf_t *st)
{
    ENTER(f);
    memset(st, 0, sizeof *st);
    st->f_type = FSTYPE_MISC;
    st->f_bsize = STUBFS_PAGE;
    st->f_blocks = STUBFS_POOL_PAGES;
    st->f_bfree = st->f_bavail = STUBFS_POOL_PAGES - pool_used;
    st->f_files = STUBFS_NODES;
    st->f_ffree = fs_free_nodes();
    st->f_fsid = STUBFS_FSID;
    st->f_namelen = STUBFS_NAME_MAX;
    LEAVE(0);
}

kern_return_t S_io_readable(stubfs_open_t o, vm_size_t *amount)
{
    ENTER(o);
    struct peropen *po = o->po;
    if (!(po->flags & O_READ)) {
        LEAVE(EBADF);
    }
    size_t size = nodes[po->node].size;
    *amount = (size_t)po->off >= size ? 0 : size - (size_t)po->off;
    LEAVE(0);
}

#ifdef STUBFS_EXTRA
/* ---- the first stubfs.c's other eight routines, which item 4 doesn't
 * list: served only by a build with STUBFS_EXTRA ---- */

kern_return_t S_dir_link(stubfs_open_t d, stubfs_open_t file, const_string_t name, int excl)
{
    ENTER(d);
    if (file == NULL) {
        LEAVE(EXDEV); /* not one of this filesystem's */
    }
    error_t err = fs_link(d->po->node, file->po->node, name, excl);
    if (!err) {
        arg_consumed();
    }
    LEAVE(err);
}

/* One user (0): a change to any other owner is refused. */
kern_return_t S_file_chown(stubfs_open_t f, uid_t owner, gid_t group)
{
    ENTER(f);
    LEAVE((owner == 0 || owner == (uid_t)-1) && (group == 0 || group == (gid_t)-1) ? 0 : EPERM);
}

kern_return_t S_file_syncfs(stubfs_open_t f, int wait, int do_children)
{
    ENTER(f);
    LEAVE(0);
}

kern_return_t S_io_set_some_openmodes(stubfs_open_t o, int bits)
{
    ENTER(o);
    o->po->flags |= bits & USER_MODES;
    LEAVE(0);
}

kern_return_t S_io_clear_some_openmodes(stubfs_open_t o, int bits)
{
    ENTER(o);
    o->po->flags &= ~(bits & USER_MODES);
    LEAVE(0);
}

/* One user: a port restricted to any identity is the same open again. */
kern_return_t S_io_restrict_auth(stubfs_open_t o, mach_port_t *newport, mach_msg_type_name_t *poly,
                                 const_idarray_t uids, mach_msg_type_number_t nuids, const_idarray_t gids,
                                 mach_msg_type_number_t ngids)
{
    return S_io_duplicate(o, newport, poly);
}

kern_return_t S_io_server_version(stubfs_open_t o, string_t name, int *major, int *minor, int *edit)
{
    ENTER(o);
    strcpy(name, "stubfs");
    *major = 0;
    *minor = 7;
    *edit = 4;
    LEAVE(0);
}

kern_return_t S_io_pathconf(stubfs_open_t o, int name, int *value)
{
    ENTER(o);
    switch (name) {
    case _PC_LINK_MAX:
        *value = (int)STUBFS_NAMES;
        break;
    case _PC_NAME_MAX:
        *value = (int)STUBFS_NAME_MAX;
        break;
    case _PC_PATH_MAX:
        *value = 1024; /* string_t */
        break;
    case _PC_NO_TRUNC:
        *value = 1;
        break;
    case _PC_FILESIZEBITS:
        *value = 32;
        break;
    default:
        LEAVE(EINVAL);
    }
    LEAVE(0);
}
#endif /* STUBFS_EXTRA */

/* ---- the server ---- */

int fs_server(struct joist_mig_msg *in, struct joist_mig_msg *out);
int io_server(struct joist_mig_msg *in, struct joist_mig_msg *out);

static int demux(struct joist_mig_msg *in, struct joist_mig_msg *out)
{
    return fs_server(in, out) || io_server(in, out) || ports_interrupt_server(in, out);
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    fs_node_leaves = node_leaves;
    fs_init();
    int taken = 0;
    if (argc == 3) {
        const char *base = (const char *)(uintptr_t)strtoull(argv[1], NULL, 0);
        size_t len = (size_t)strtoull(argv[2], NULL, 0);
        char why[400];
        taken = fs_archive_load(base, len, why, sizeof why);
        if (taken < 0) {
            /* A malformed archive stops it, with the reason (the design's
             * item 3). */
            printf("stubfs: the archive: %s\n", why);
            return 1;
        }
    }
    uint32_t tmp;
    int made;
    if (fs_lookup(ROOT, "tmp", 0, 0, &tmp, &made) == ENOENT && fs_mkdir(ROOT, "tmp", 01777) != 0) {
        printf("stubfs: no room for /tmp\n");
        return 1;
    }

    open_class = ports_create_class(open_clean, NULL);
    id_class = ports_create_class(NULL, NULL);
    bucket = ports_create_bucket();
    /* The pagers, in a bucket of their own, and libpager's threads (mm's
     * helpers' requests are theirs; this server's one thread serves the
     * files). All started here, before the root counts this task's
     * threads. */
    pager_bucket = ports_create_bucket();
    if (open_class == NULL || id_class == NULL || bucket == NULL || pager_bucket == NULL) {
        printf("stubfs: no port class or bucket\n");
        return 1;
    }
    struct pager_requests *requests;
    error_t err = pager_start_workers(pager_bucket, &requests);
    if (!err) {
        err = ports_create_port(id_class, bucket, sizeof *fsid_port, &fsid_port);
    }
    if (err) {
        printf("stubfs: the pagers' workers, or the filesystem's identity: %s\n", strerror(err));
        return 1;
    }
    pthread_mutex_lock(&lock);
    struct stubfs_open *root;
    err = open_new(NULL, ROOT, O_READ | O_EXEC, &root);
    pthread_mutex_unlock(&lock);
    if (err) {
        printf("stubfs: the root directory's port: %s\n", strerror(err));
        return 1;
    }
    mach_port_t boot = MACH_PORT_NULL;
    err = task_get_bootstrap_port(mach_task_self(), &boot);
    if (err || !MACH_PORT_VALID(boot)) {
        printf("stubfs: no bootstrap port\n");
        return 1;
    }
    printf("stubfs: %d entries from the archive, serving\n", taken);
    err = stub_register(boot, STUBREG_FS, ports_get_right(root));
    ports_port_deref(root);
    if (err) {
        printf("stubfs: stub_register: %s\n", strerror(err));
        return 1;
    }
    ports_manage_port_operations_one_thread(bucket, demux, 0);
    return 0;
}
