/* SPDX-License-Identifier: GPL-3.0-only */
/* pagertr - libpager's test translator (Phase 6 step 8; docs/phase6-plan.md,
 * the plan's choice 8 and step 7's design, item 6): a libtrivfs translator
 * serving one file of a few MiB through libpager on Joist (the Hurd has no
 * such test). Built with the cross-built glibc and the Hurd's libraries
 * (tools/phase6/pagertr.sh); started and attached by user/glibcroot
 * (GT_PAGER), whose client, pagertest, maps the file.
 *
 * The file (pagertr.h): PTR_SIZE bytes, its pages computed from their
 * offset (PTR_VAL), writable; pages written back to it kept in its memory
 * and served from there. Its pager (libpager's pager_create in a bucket of
 * its own, served by pager_start_workers' pool) gives io_map's two
 * capabilities: the read-only one always (pager_create_ro_port), the
 * writable one (pager_get_port, mm's MM_PAGER_W) to an open for writing.
 * io_read and io_write of the file go through pager_memcpy, the
 * translator's own mapping of it from mm (libdiskfs's shape: a request
 * that faults back into this server), so they see what mm holds. Its size
 * changes with file_set_size (glibc's ftruncate; the Hurd has no
 * io_truncate), which calls pager_joist_set_size. The test's windows:
 * io_read of PTR_RAW + off, its own copy (not through mm); of PTR_STATS,
 * its counters; io_write of PTR_CTL, a command (an injected
 * pager_read_page error, pager_sync, pager_flush, pager_return, a size,
 * pager_offer_page's refusal).
 *
 * Pages from PTR_LOCKED_FROM on are read with write_lock set, the rest
 * without (MM_PGR_WRITABLE): the client checks data only, so it passes
 * whether or not mm skips PG_UNLOCK for them. */
#define _GNU_SOURCE 1
#include <hurd/trivfs.h>
#include <hurd/pager.h>
#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "libtrivfs/trivfs_io_S.h"
#include "libtrivfs/trivfs_fs_S.h"
#include "pagertr.h"

/* Pages of the file's own copy it can keep (written back to it). */
#define STORE_PAGES 256u

int trivfs_fstype = FSTYPE_MISC;
int trivfs_fsid = 0;
int trivfs_allow_open = O_READ | O_WRITE;
int trivfs_support_read = 1;
int trivfs_support_write = 1;
int trivfs_support_exec = 0;

struct user_pager_info {
    int unused;
};

static struct user_pager_info upi;
static struct pager *pager;
static mach_port_t own_obj; /* a send right to its own writable capability */
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static vm_size_t size = PTR_SIZE;
static uint64_t err_page = ~0ull;
static uint64_t *store[PTR_PAGES]; /* a page's own copy, or null: PTR_VAL's */
static unsigned char zeroed[PTR_PAGES]; /* cut off by a shrink: zero if it grows back */
static uint64_t *pool[STORE_PAGES];
static unsigned pool_free;
static struct ptr_stats stats;
static struct ptr_ring ring;

/* Page p's word w as the translator has it (locked). */
static uint64_t word_of(uint64_t p, unsigned w)
{
    if (store[p] != NULL) {
        return store[p][w];
    }
    return zeroed[p] ? 0 : PTR_VAL(p, w);
}

/* Byte `at` of the file, its own copy (locked). */
static unsigned char byte_of(uint64_t at)
{
    if (at >= size) {
        return 0;
    }
    uint64_t v = word_of(at / PTR_PAGE, (unsigned)(at % PTR_PAGE / 8u));
    return (unsigned char)(v >> (8u * (at % 8u)));
}

/* Page p's own copy, made if there is none (locked): null if the store is
 * full. */
static uint64_t *own_page(uint64_t p)
{
    if (store[p] == NULL && pool_free > 0) {
        uint64_t *s = pool[--pool_free];
        for (unsigned w = 0; w < PTR_WORDS; w++) {
            s[w] = word_of(p, w);
        }
        store[p] = s;
    }
    return store[p];
}

static uint64_t rdtsc_now(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

/* ---- libpager's callbacks ---- */

error_t pager_read_page(struct user_pager_info *u, vm_offset_t page, vm_address_t *buf, int *write_lock)
{
    uint64_t p = page / PTR_PAGE;
    uint64_t t0 = rdtsc_now();
    pthread_mutex_lock(&lock);
    stats.reads++;
    if (p == err_page || p >= PTR_PAGES) {
        stats.errors++;
        pthread_mutex_unlock(&lock);
        return EIO;
    }
    pthread_mutex_unlock(&lock);
    /* The buffer the user allocates and libpager frees (upstream's
     * contract): before the lock, as it asks mm. */
    void *b = mmap(0, PTR_PAGE, PROT_READ | PROT_WRITE, MAP_ANON, 0, 0);
    if (b == MAP_FAILED) {
        return EIO;
    }
    uint64_t t1 = rdtsc_now();
    uint64_t *w = b;
    pthread_mutex_lock(&lock);
    uint64_t t2 = rdtsc_now();
    for (unsigned i = 0; i < PTR_WORDS; i++) {
        w[i] = word_of(p, i);
    }
    uint64_t t3 = rdtsc_now();
    /* The bytes past the end of the file read as zero. */
    if (size < (p + 1u) * PTR_PAGE) {
        uint64_t keep = size > p * PTR_PAGE ? size - p * PTR_PAGE : 0;
        memset((char *)b + keep, 0, PTR_PAGE - keep);
    }
    stats.rd_mmap_cycles += t1 - t0;
    stats.rd_fill_cycles += t3 - t2;
    stats.rd_cycles += rdtsc_now() - t0;
    stats.rd_timed++;
    ring.enter[ring.n % PTR_RING_N] = t0;
    ring.leave[ring.n % PTR_RING_N] = rdtsc_now();
    ring.page[ring.n % PTR_RING_N] = p;
    ring.n++;
    pthread_mutex_unlock(&lock);
    *buf = (vm_address_t)b;
    *write_lock = p >= PTR_LOCKED_FROM;
    return 0;
}

error_t pager_write_page(struct user_pager_info *u, vm_offset_t page, vm_address_t buf)
{
    uint64_t p = page / PTR_PAGE;
    error_t err = 0;
    pthread_mutex_lock(&lock);
    stats.writes++;
    if (p >= PTR_PAGES || page >= size) {
        err = EIO; /* (libpager drops a stale one before it comes here) */
    } else {
        uint64_t *s = own_page(p);
        if (s == NULL) {
            err = ENOSPC;
        } else {
            memcpy(s, (const void *)buf, PTR_PAGE);
            if (size < (p + 1u) * PTR_PAGE) {
                memset((char *)s + (size - p * PTR_PAGE), 0, PTR_PAGE - (size - p * PTR_PAGE));
            }
            zeroed[p] = 0;
        }
    }
    pthread_mutex_unlock(&lock);
    return err;
}

error_t pager_unlock_page(struct user_pager_info *u, vm_offset_t address)
{
    pthread_mutex_lock(&lock);
    stats.unlocks++;
    pthread_mutex_unlock(&lock);
    return 0;
}

void pager_notify_evict(struct user_pager_info *u, vm_offset_t page)
{
    pthread_mutex_lock(&lock);
    stats.evicts++;
    pthread_mutex_unlock(&lock);
}

error_t pager_report_extent(struct user_pager_info *u, vm_address_t *offset, vm_size_t *sz)
{
    pthread_mutex_lock(&lock);
    *offset = 0;
    *sz = size;
    pthread_mutex_unlock(&lock);
    return 0;
}

void pager_clear_user_data(struct user_pager_info *u)
{
}

void pager_dropweak(struct user_pager_info *u)
{
}

/* ---- the file ---- */

/* The size set: pages cut off forgotten (zero if it grows back over them),
 * the new last page's tail zeroed; then mm told (pager_joist_set_size). */
static error_t set_size(uint64_t n)
{
    if (n > (uint64_t)PTR_PAGES * PTR_PAGE) {
        return EFBIG;
    }
    pthread_mutex_lock(&lock);
    for (uint64_t p = (n + PTR_PAGE - 1u) / PTR_PAGE; p < PTR_PAGES && p * PTR_PAGE < size; p++) {
        if (store[p] != NULL) {
            pool[pool_free++] = store[p];
            store[p] = NULL;
        }
        zeroed[p] = 1;
    }
    if (n < size && n % PTR_PAGE != 0) {
        uint64_t p = n / PTR_PAGE;
        uint64_t *s = own_page(p);
        if (s != NULL) {
            memset((char *)s + n % PTR_PAGE, 0, PTR_PAGE - n % PTR_PAGE);
        }
    }
    size = n;
    stats.size = n;
    pthread_mutex_unlock(&lock);
    return pager_joist_set_size(pager, n);
}

void trivfs_modify_stat(struct trivfs_protid *cred, struct stat *st)
{
    st->st_mode &= ~(S_IFMT | ALLPERMS);
    st->st_mode |= S_IFREG | S_IRUSR | S_IWUSR | S_IRGRP | S_IROTH;
    pthread_mutex_lock(&lock);
    st->st_size = size;
    pthread_mutex_unlock(&lock);
}

error_t trivfs_goaway(struct trivfs_control *cntl, int flags)
{
    exit(0);
}

kern_return_t trivfs_S_io_map(struct trivfs_protid *cred, mach_port_t reply, mach_msg_type_name_t replytype,
                              mach_port_t *rdobj, mach_msg_type_name_t *rdtype, mach_port_t *wrobj,
                              mach_msg_type_name_t *wrtype)
{
    if (!cred) {
        return EOPNOTSUPP;
    }
    *rdobj = pager_create_ro_port(pager);
    if (!MACH_PORT_VALID(*rdobj)) {
        return errno;
    }
    *rdtype = MACH_MSG_TYPE_MOVE_SEND;
    *wrobj = MACH_PORT_NULL;
    *wrtype = MACH_MSG_TYPE_COPY_SEND;
    if (cred->po->openmodes & O_WRITE) {
        *wrobj = pager_get_port(pager);
        *wrtype = MACH_MSG_TYPE_MAKE_SEND;
    }
    return 0;
}

/* An open's file pointer (Phase 7 step 8: io.defs' replies report it, and a
 * client's recovery record keeps what they say). In the peropen's hook, as
 * a number: 0 at the open (libtrivfs's open.c), shared by the open's
 * duplicates as a file pointer is. */
static pthread_mutex_t fp_lock = PTHREAD_MUTEX_INITIALIZER;
static off_t fp_get(struct trivfs_protid *cred)
{
    pthread_mutex_lock(&fp_lock);
    off_t at = (off_t)(uintptr_t)cred->po->hook;
    pthread_mutex_unlock(&fp_lock);
    return at;
}
static void fp_set(struct trivfs_protid *cred, off_t at)
{
    pthread_mutex_lock(&fp_lock);
    cred->po->hook = (void *)(uintptr_t)at;
    pthread_mutex_unlock(&fp_lock);
}

kern_return_t trivfs_S_io_read(struct trivfs_protid *cred, mach_port_t reply, mach_msg_type_name_t reply_type,
                               data_t *data, mach_msg_type_number_t *data_len, off_t offs, vm_size_t amount,
                               off_t *new_offs)
{
    if (!cred) {
        return EOPNOTSUPP;
    }
    /* (io.defs' new_offset: the file pointer as the call leaves it; a read
     * at an offset of its own leaves it where it was) */
    *new_offs = fp_get(cred);
    if (!(cred->po->openmodes & O_READ)) {
        return EBADF;
    }
    int at_pointer = offs < 0;
    if (at_pointer) {
        offs = *new_offs;
    }
    uint64_t at = (uint64_t)offs;
    char *out = *data;
    if (amount > *data_len) {
        out = mmap(0, amount, PROT_READ | PROT_WRITE, MAP_ANON, 0, 0);
        if (out == MAP_FAILED) {
            return ENOMEM;
        }
    }
    size_t n = 0;
    error_t err = 0;
    if (at == PTR_RING) {
        pthread_mutex_lock(&lock);
        n = amount < sizeof ring ? amount : sizeof ring;
        memcpy(out, &ring, n);
        pthread_mutex_unlock(&lock);
    } else if (at >= PTR_STATS && at < PTR_CTL) {
        pthread_mutex_lock(&lock);
        unsigned k = 0;
        for (unsigned p = 0; p < PTR_PAGES; p++) {
            k += store[p] != NULL;
        }
        stats.stored = k;
        n = amount < sizeof stats ? amount : sizeof stats;
        memcpy(out, &stats, n);
        pthread_mutex_unlock(&lock);
    } else if (at >= PTR_RAW && at < PTR_STATS) {
        uint64_t f = at - PTR_RAW;
        pthread_mutex_lock(&lock);
        n = f >= size ? 0 : size - f < amount ? size - f : amount;
        for (size_t i = 0; i < n; i++) {
            out[i] = (char)byte_of(f + i);
        }
        pthread_mutex_unlock(&lock);
    } else {
        pthread_mutex_lock(&lock);
        uint64_t sz = size;
        pthread_mutex_unlock(&lock);
        n = at >= sz ? 0 : sz - at < amount ? sz - at : amount;
        if (n > 0) {
            err = pager_memcpy(pager, own_obj, at, out, &n, VM_PROT_READ);
        }
    }
    if (err) {
        if (out != *data) {
            munmap(out, amount);
        }
        return err;
    }
    *data = out;
    *data_len = n;
    if (at_pointer) {
        fp_set(cred, (off_t)(at + n));
        *new_offs = (off_t)(at + n);
    }
    return 0;
}

static error_t control(const struct ptr_ctl *c)
{
    error_t err = 0;
    pthread_mutex_lock(&lock);
    stats.ctl++;
    pthread_mutex_unlock(&lock);
    switch (c->op) {
    case PTR_CTL_ERROR:
        pthread_mutex_lock(&lock);
        err_page = c->a;
        pthread_mutex_unlock(&lock);
        break;
    case PTR_CTL_SYNC:
        pager_sync(pager, 1);
        break;
    case PTR_CTL_FLUSH:
        pager_flush(pager, 1);
        break;
    case PTR_CTL_RETURN:
        pager_return(pager, 1);
        break;
    case PTR_CTL_SIZE:
        err = set_size(c->a);
        break;
    case PTR_CTL_OFFER: {
        static uint64_t page[PTR_WORDS] __attribute__((aligned(PTR_PAGE)));
        errno = 0;
        pager_offer_page(pager, 0, 0, 0, (vm_address_t)page);
        pthread_mutex_lock(&lock);
        stats.offer_errno = (uint64_t)errno;
        pthread_mutex_unlock(&lock);
        break;
    }
    default:
        err = EINVAL;
    }
    pthread_mutex_lock(&lock);
    stats.ctl_result = (uint64_t)err;
    pthread_mutex_unlock(&lock);
    return err;
}

kern_return_t trivfs_S_io_write(struct trivfs_protid *cred, mach_port_t reply, mach_msg_type_name_t replytype,
                                const_data_t data, mach_msg_type_number_t datalen, off_t offs,
                                vm_size_t *amount, off_t *new_offs)
{
    if (!cred) {
        return EOPNOTSUPP;
    }
    *new_offs = fp_get(cred);
    if (!(cred->po->openmodes & O_WRITE)) {
        return EBADF;
    }
    int at_pointer = offs < 0;
    if (at_pointer) {
        offs = *new_offs;
    }
    uint64_t at = (uint64_t)offs;
    if (at == PTR_CTL) {
        struct ptr_ctl c;
        if (datalen < sizeof c) {
            return EINVAL;
        }
        memcpy(&c, data, sizeof c);
        error_t err = control(&c);
        *amount = datalen;
        return err;
    }
    pthread_mutex_lock(&lock);
    uint64_t sz = size;
    pthread_mutex_unlock(&lock);
    if (at >= sz) {
        return EFBIG; /* (a write doesn't grow it: file_set_size does) */
    }
    size_t n = sz - at < datalen ? sz - at : datalen;
    error_t err = pager_memcpy(pager, own_obj, at, (void *)data, &n, VM_PROT_READ | VM_PROT_WRITE);
    if (err) {
        return err;
    }
    *amount = n;
    if (at_pointer) {
        fp_set(cred, (off_t)(at + n));
        *new_offs = (off_t)(at + n);
    }
    return 0;
}

kern_return_t trivfs_S_file_set_size(struct trivfs_protid *cred, mach_port_t reply, mach_msg_type_name_t replyPoly,
                                     loff_t new_size)
{
    if (!cred) {
        return EOPNOTSUPP;
    }
    if (!(cred->po->openmodes & O_WRITE)) {
        return EBADF;
    }
    if (new_size < 0) {
        return EINVAL;
    }
    return set_size((uint64_t)new_size);
}

kern_return_t trivfs_S_io_seek(struct trivfs_protid *cred, mach_port_t reply, mach_msg_type_name_t reply_type,
                               off_t offs, int whence, off_t *new_offs)
{
    if (!cred) {
        return EOPNOTSUPP;
    }
    off_t at = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? fp_get(cred) : -1;
    if (whence == SEEK_END) {
        pthread_mutex_lock(&lock);
        at = (off_t)size;
        pthread_mutex_unlock(&lock);
    }
    if (at < 0 || offs < -at) {
        return EINVAL;
    }
    fp_set(cred, at + offs);
    *new_offs = at + offs;
    return 0;
}

int main(int argc, char **argv)
{
    mach_port_t bootstrap;
    struct trivfs_control *fsys;
    for (unsigned i = 0; i < STORE_PAGES; i++) {
        pool[i] = malloc(PTR_PAGE);
        if (pool[i] == NULL) {
            error(1, ENOMEM, "the store");
        }
    }
    pool_free = STORE_PAGES;
    stats.size = size;

    /* The pager, in a bucket of its own, and its threads (libpager's pool:
     * mm's helpers for this server, and one more). */
    struct port_bucket *pager_bucket = ports_create_bucket();
    if (pager_bucket == NULL) {
        error(2, errno, "ports_create_bucket");
    }
    pager = pager_create(&upi, pager_bucket, 1, MEMORY_OBJECT_COPY_DELAY, 1);
    if (pager == NULL) {
        error(2, errno, "pager_create");
    }
    struct pager_requests *requests;
    error_t err = pager_start_workers(pager_bucket, &requests);
    if (err) {
        error(2, err, "pager_start_workers");
    }
    /* Its own send right to the writable capability, for pager_memcpy. */
    own_obj = pager_get_port(pager);
    err = mach_port_insert_right(mach_task_self(), own_obj, own_obj, MACH_MSG_TYPE_MAKE_SEND);
    if (err) {
        error(2, err, "own send right");
    }
    mach_port_t ro = pager_create_ro_port(pager);
    stats.alias_ok = MACH_PORT_VALID(ro) && ro != own_obj;
    if (MACH_PORT_VALID(ro)) {
        mach_port_deallocate(mach_task_self(), ro);
    }

    task_get_bootstrap_port(mach_task_self(), &bootstrap);
    if (bootstrap == MACH_PORT_NULL) {
        error(1, 0, "Must be started as a translator");
    }
    err = trivfs_startup(bootstrap, 0, 0, 0, 0, 0, &fsys);
    mach_port_deallocate(mach_task_self(), bootstrap);
    if (err) {
        error(3, err, "trivfs_startup");
    }
    /* Several threads: a request may wait on its own file's page-in, which
     * the pager's threads serve. */
    ports_manage_port_operations_multithread(fsys->pi.bucket, trivfs_demuxer, 0, 0, 0);
    return 0;
}
