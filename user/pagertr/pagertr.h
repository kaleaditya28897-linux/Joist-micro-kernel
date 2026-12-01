/* SPDX-License-Identifier: GPL-3.0-only */
/* pagertr.h - what libpager's test translator (pagertr.c), its client
 * (pagertest.c) and the root that starts both (glibcroot, GT_PAGER) agree
 * on (Phase 6 step 8; docs/phase6-plan.md, step 7's design, item 6).
 *
 * The translator serves one file, PTR_SIZE bytes at first, through
 * libpager: word w of page p is PTR_VAL(p, w) until written, the bytes
 * past the file's end in its last page zero. Pages written back to it
 * (pager_write_page) are kept in its memory and served from there. Besides
 * the file, two windows of its io_read and io_write, far past any file
 * offset, are the test's:
 *   - io_read at PTR_RAW + off: the translator's own copy of the file
 *     (what reached it: written-back pages, else computed), not through
 *     mm; at PTR_STATS: its counters (struct ptr_stats).
 *   - io_write at PTR_CTL: a command (struct ptr_ctl) it carries out
 *     before it answers.
 * io_read and io_write of the file itself go through pager_memcpy, the
 * translator's own mapping of its file from mm (libdiskfs's shape). */
#ifndef JOIST_PAGERTR_H
#define JOIST_PAGERTR_H

#include <stdint.h>

#define PTR_PAGE 4096u
#define PTR_WORDS (PTR_PAGE / 8u)
/* A few MiB, its last page partial. */
#define PTR_SIZE (3u * 1024u * 1024u - 1000u)
#define PTR_PAGES ((PTR_SIZE + PTR_PAGE - 1u) / PTR_PAGE)
#define PTR_VAL(p, w) ((uint64_t)((p) + 1u) << 32 | (uint32_t)((w) * 2654435761u + 17u))

#define PTR_RAW   (1ull << 40)
#define PTR_STATS (1ull << 41)
#define PTR_RING  (PTR_STATS + PTR_PAGE) /* the last PTR_RING_N reads' times: struct ptr_ring */
#define PTR_CTL   (1ull << 42)
#define PTR_RING_N 64u
/* For the bench: the TSC as each of the last reads entered and left
 * pager_read_page, the page, and how many reads in all. */
struct ptr_ring {
    uint64_t n;
    uint64_t enter[PTR_RING_N], leave[PTR_RING_N], page[PTR_RING_N];
};

/* Pages from here on are supplied with write_lock set (mm asks PG_UNLOCK
 * before a MAP_SHARED write); below, without it (MM_PGR_WRITABLE: the
 * design's item 5). */
#define PTR_LOCKED_FROM (PTR_PAGES / 2u)

enum {
    PTR_CTL_ERROR = 1, /* a: a page pager_read_page refuses (EIO) from now on, or ~0 for none */
    PTR_CTL_SYNC,      /* pager_sync */
    PTR_CTL_FLUSH,     /* pager_flush: mm drops every page, dirty ones unwritten */
    PTR_CTL_RETURN,    /* pager_return: dirty pages written back, then every page dropped */
    PTR_CTL_SIZE,      /* a: the file's size: set, then pager_joist_set_size */
    PTR_CTL_OFFER,     /* pager_offer_page: refused (errno EOPNOTSUPP) */
};

struct ptr_ctl {
    uint64_t op, a, b;
};

struct ptr_stats {
    uint64_t reads, writes, unlocks, evicts, errors, hellos_unused;
    uint64_t size, stored, ctl, ctl_result, offer_errno, alias_ok;
    /* TSC counts inside pager_read_page, summed over rd_timed reads: all
     * of it; the buffer's mmap; filling it (its first touch: a fault). */
    uint64_t rd_cycles, rd_mmap_cycles, rd_fill_cycles, rd_timed;
};

/* The client asks the root to kill the translator (its bootstrap port, as
 * glibc's exit status goes): the root answers once the task is gone. */
#define PTR_BOOT_KILL 0x4a4f0010u
/* The client's slots the root fills (below glibc's fixed names, 16): the
 * file opened read-write and read-only (descriptors 3 and 4), its
 * exception handler's endpoint (every right: its handler thread receives
 * there) and the send capability the kernel's fault routing names. */
#define PTR_SLOT_RW   10u
#define PTR_SLOT_RO   11u
#define PTR_SLOT_EXC  9u
#define PTR_SLOT_EXCS 12u
#define PTR_SLOT_EXCT 13u /* where a faulting thread's capability lands */
/* A capability to mm with the client's own task badge, SEND | GRANT (mm
 * gives a task its own with SEND alone): for a forged PG_HELLO, which the
 * translator must refuse (0033's amendment of 2026-11-29). */
#define PTR_SLOT_MMTASK 14u

#endif
