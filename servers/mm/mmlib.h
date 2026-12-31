/* SPDX-License-Identifier: GPL-3.0-only */
/* mmlib.h - the memory manager's logic (decision 0023; Phase 4 step 6).
 *
 * mm keeps, for every task it serves, the regions of its address space it
 * has been asked for, and, for every page it manages, who maps it and how
 * often. It answers faults and requests by calling the kernel through
 * struct mm_kops, so the same code runs in the server (servers/mm/mm.c,
 * through system calls) and on the host against the kernel model (its
 * tests: model/test/test_mm.c).
 *
 * Every table is a fixed size, set at build time (as the kernel's): a
 * request that would overflow one is refused with MM_E_NOMEM. Nothing here
 * allocates.
 *
 * Addresses are page numbers (the kernel's virtual pages), as in the
 * kernel's calls. */
#ifndef JOIST_MM_LIB_H
#define JOIST_MM_LIB_H

#include <stdint.h>

#ifndef MM_MAX_TASKS
#define MM_MAX_TASKS 64u
#endif
#ifndef MM_REGIONS
#define MM_REGIONS 256u /* per task: a glibc program's heap, TLS, each thread's stack and
                          * guard (16 until 2026-11-08: about 5 threads; the owner's choice) */
#endif
#ifndef MM_TASK_PAGES
#define MM_TASK_PAGES 1024u /* pages a task may have mapped at once */
#endif
/* Page tables on demand (0021; Phase 5 step 7, the owner's design of
 * 2026-11-10): past the run it gets when it is made, a task is lent runs
 * of MM_TABLE_GROW pages for its page tables as a map needs them, at most
 * MM_TABLE_GROWS, each charged to its tree against the tree's ceiling. */
#ifndef MM_TABLE_GROW
#define MM_TABLE_GROW 16u
#endif
#ifndef MM_TABLE_GROWS
#define MM_TABLE_GROWS 64u
#endif
#ifndef MM_PAGES
#define MM_PAGES 4096u /* pages mm manages, in all */
#endif
#ifndef MM_FRAMES
#define MM_FRAMES 16u /* frames mm is given */
#endif
#ifndef MM_KREGIONS
#define MM_KREGIONS 128u /* region capabilities (0030) mm holds, in all: the kernel's
                          * JOIST_MAX_REGIONS */
#endif
#define MM_REGION_EXTENTS 8u /* the kernel's JOIST_REGION_EXTENTS */
#define MM_REGION_TABLES 32u /* the kernel's JOIST_REGION_TABLES */
#ifndef MM_TREE_RESERVE
#define MM_TREE_RESERVE 32u /* a new tree's reservation, in pages (0028) */
#endif
#ifndef MM_FILE_RESERVE
#define MM_FILE_RESERVE 64u /* the last pages of a tree's ceiling, for cached file pages
                             * only: a quarter of the ceiling at most (0028's amendment
                             * of 2026-12-23) */
#endif
#define MM_SPAN 512u   /* the kernel's JOIST_MAP_SPAN: one call's pages */
#define MM_AROUND 16u  /* pages a read fault maps at most (0023) */

/* File pages (0033; Phase 6 step 5): the files mm maps, the faults and
 * requests waiting on a pager (one an entry: a faulting or calling thread's,
 * at most MM_FAULTERS, and a file's PG_SYNC or PG_FLUSH), the helpers that
 * make the calls, and the PG_EVICTED notices waiting for one. */
#ifndef MM_FILES
#define MM_FILES 64u
#endif
#ifndef MM_FAULTERS
#define MM_FAULTERS 128u /* the kernel's threads: one waits on at most one entry */
#endif
#define MM_WORK (MM_FAULTERS + MM_FILES)
#ifndef MM_HELPERS
#define MM_HELPERS 4u
#endif
/* The helper rule (0033, amended 2026-11-24): one helper busy a file, at
 * most this many a server, so one server never holds every helper. */
#ifndef MM_SERVER_HELPERS
#define MM_SERVER_HELPERS (MM_HELPERS - 1u)
#endif
_Static_assert(MM_SERVER_HELPERS >= 1u && MM_SERVER_HELPERS < MM_HELPERS, "a server never holds every helper");
#ifndef MM_NOTES
#define MM_NOTES 64u
#endif
#ifndef MM_LOW
#define MM_LOW 16u /* eviction keeps at least this many pages free (mm.low) */
#endif
#ifndef MM_FRESH
#define MM_FRESH 8u /* (mm.fresh) */
#endif

/* Results (as joist_err: 0 is success). MM_E_PAGER: the pager refused, failed
 * or is gone. MM_PENDING: the reply waits for a helper (answered later through
 * mm_pops.answer with the token given); never sent to a client. */
enum { MM_OK = 0, MM_E_RANGE = 1, MM_E_NOMEM = 2, MM_E_STATE = 3, MM_E_KERNEL = 4, MM_E_PAGER = 5,
       MM_PENDING = 0x100 };

/* Permissions, as the kernel's (JOIST_MAP_W, JOIST_MAP_X); a region with
 * neither may be read. MM_NONE, alone: no access at all (PROT_NONE, and a
 * guard page: 0024). The kernel maps nothing there and a fault ends the
 * thread, but mm keeps the pages a region had: made accessible again, each
 * is mapped back at its first fault, holding what it held (POSIX's
 * mprotect). */
#define MM_W 1u
#define MM_X 2u
#define MM_NONE 4u
/* MAP_FILE only: MAP_SHARED (writes reach the file); without it, MAP_PRIVATE. */
#define MM_SHARED 8u

/* What mm passes on (0027; the owner's answer of 2026-11-21): glibc's
 * si_code in bits 0-15, the signal in bits 16-23, as JOIST_PASS_CODE. */
#define MM_SIGBUS 7u
#define MM_SIGSEGV 11u
#define MM_PASS_CODE(sig, c) ((uint64_t)(sig) << 16 | (uint64_t)(c))
#define MM_SEGV_MAPERR MM_PASS_CODE(MM_SIGSEGV, 1u)
#define MM_SEGV_ACCERR MM_PASS_CODE(MM_SIGSEGV, 2u)
#define MM_BUS_ADRERR MM_PASS_CODE(MM_SIGBUS, 2u)
#define MM_BUS_OBJERR MM_PASS_CODE(MM_SIGBUS, 3u)

/* The kernel's errors mm tells apart (JOIST_E_*, J_E_*): a page mapped
 * already (map), or not the old page (map_replace). */
#define MM_KE_RANGE 1
#define MM_KE_OCCUPIED 3
#define MM_KE_NOMEM 5
#define MM_KE_STATE 13

/* A region capability's right to map in it (JOIST_R_MAP): all a task gets. */
#define MM_R_MAP 2u
/* map_query's answer per page (JOIST_QUERY_*): present, the permissions
 * (MM_W, MM_X), and for the frame named, its page offset in bits 32-63. */
#define MM_QUERY_MAX 64u
#define MM_QUERY_PRESENT 0x8u
#define MM_QUERY_FRAME 0x10u

/* A fault's access, as the kernel's message gives it (JOIST_ACCESS_*). */
#define MM_ACCESS_READ 0x1u
#define MM_ACCESS_WRITE 0x2u
#define MM_ACCESS_EXEC 0x4u
#define MM_ACCESS_PRESENT 0x8u

/* What mm needs of the kernel, all in its own space (slots are mm's). Each
 * returns 0 on success, or the kernel's error (map and map_replace: mm
 * tells MM_KE_OCCUPIED and MM_KE_STATE apart). page() gives mm's own view of one of its pages (in
 * the server, its mapping of the frame; on the host, simulated memory). */
struct mm_kops {
    void *ctx;
    int (*map)(void *ctx, uint32_t frame_slot, uint64_t off, uint64_t n, uint32_t task_slot,
               uint64_t va, unsigned perms);
    int (*map_replace)(void *ctx, uint32_t frame_slot, uint64_t off, uint32_t task_slot,
                       uint64_t va, unsigned perms, uint32_t old_frame_slot, uint64_t old_off);
    int (*unmap)(void *ctx, uint32_t task_slot, uint64_t va, uint64_t n);
    int (*protect)(void *ctx, uint32_t task_slot, uint64_t va, uint64_t n, unsigned perms);
    uint8_t *(*page)(void *ctx, uint32_t frame_slot, uint64_t off);
    /* Regions (0030), each as the kernel's call of that name. */
    int (*region_create)(void *ctx, uint32_t task_slot, uint64_t lo, uint32_t tables, unsigned ceil,
                         uint32_t dst);
    int (*region_add)(void *ctx, uint32_t region_slot, uint32_t frame_slot, uint64_t off, uint64_t n,
                      uint32_t *ext);
    int (*region_map)(void *ctx, uint32_t region_slot, uint32_t ext, uint64_t page, uint64_t n,
                      uint64_t va, unsigned perms);
    int (*query)(void *ctx, uint32_t task_slot, uint64_t va, uint64_t n, uint32_t frame_slot,
                 uint64_t *out);
    int (*give)(void *ctx, uint32_t task_slot, uint32_t src, uint32_t dst, unsigned mask);
    int (*kill)(void *ctx, uint32_t slot);
    int (*del)(void *ctx, uint32_t slot);
    /* The kernel's pending destruction run to its end: 1 if it got there. */
    int (*finish)(void *ctx);
    /* Page tables on demand: lend the task in task_slot one more run of
     * MM_TABLE_GROW pages, 0 with the run's slot (mm's) in *run, or
     * MM_KE_NOMEM if there is none to lend; and a run given back, its
     * task's space gone (0021: the kernel lets it go with the space), to
     * lend again. NULL: a task has its first run only. */
    int (*donate)(void *ctx, uint32_t task_slot, uint32_t *run);
    void (*undonate)(void *ctx, uint32_t run);
};

struct mm_region {
    uint64_t va, n;    /* first page, pages; n == 0: unused */
    uint64_t foff;     /* a file region: the file's page at va */
    unsigned perms;    /* MM_W, MM_X, or MM_NONE alone */
    uint16_t file;     /* a file region (0033): the file's index plus one; 0: anonymous */
    uint8_t shared;    /* shared with another task (mm_share), or a file's MAP_SHARED: never COW */
    uint8_t fwrite;    /* a file region: its capability allowed writing (MAP_SHARED with W) */
};

struct mm_map {
    uint64_t va;   /* the task's page */
    uint32_t page; /* mm's page (an index into mm.pg) */
};

/* A tree (0028): an adopted task and the tasks forked from it. Every page
 * is charged to the tree of the task that made it, for as long as it is
 * mm's; a tree past its reservation takes pages only from what no tree has
 * reserved, and never past its ceiling. The ceiling's last pages
 * (MM_FILE_RESERVE, a quarter of it at most) are for cached pages of files
 * only: an anonymous page or a run of page tables that would leave fewer
 * below the ceiling is refused (0028's amendment of 2026-12-23), so a tree
 * at its ceiling can still bring back its program's code. A tree lasts
 * until it has neither tasks nor pages; with no tasks its reservation is
 * given back. */
struct mm_tree {
    uint8_t live;
    uint32_t tasks;
    uint64_t pages;     /* charged to it */
    uint64_t tables;    /* pages of its tasks' table runs past their first (on demand) */
    uint64_t reserve;   /* pages kept for it */
    uint64_t ceil;      /* pages it may have */
    uint32_t ceil_tasks;
};

struct mm_task {
    uint32_t slot; /* mm's task capability (CONTROL); 0 with live == 0 */
    uint8_t live;
    uint32_t tree; /* its tree's index */
    struct mm_region reg[MM_REGIONS];
    struct mm_map map[MM_TASK_PAGES]; /* sorted by va */
    uint32_t nmap;
    uint32_t rpages; /* pages of its region capabilities' extents: with nmap, at
                      * most MM_TASK_PAGES */
    uint32_t ngrow;  /* table runs lent on demand, their slots (mm's) in grow */
    uint32_t grow[MM_TABLE_GROWS];
};

/* One of mm's pages: which frame holds it, and who maps it. */
struct mm_page {
    uint32_t frame;  /* index into mm.frame */
    uint32_t off;    /* the page's offset in it */
    uint32_t refs;   /* mappings of it; 0, kreg 0 and file 0: free */
    uint32_t next;   /* the free list (an index plus one) */
    uint32_t kreg;   /* the region capability whose extent holds it, plus one */
    uint32_t tree;   /* the tree it is charged to, plus one (MM_TREE_MM: mm's own); 0 while free */
    /* The page cache (0033): a page of file `file` (index plus one; 0: not a
     * file's), its page fpage, kept with or without mappers. */
    uint32_t file;
    uint64_t fpage;
    uint64_t age;    /* when it was read in (eviction takes the oldest first) */
    uint8_t dirty;   /* written since the file last had it (MAP_SHARED) */
    uint8_t state;   /* MM_PG_*: in a helper's hands, or being flushed */
    uint8_t wbwant;  /* eviction wants it written back */
    uint8_t wberr;   /* its last write-back failed: eviction leaves it */
    uint8_t wok;     /* its PG_READ's reply said MM_PGR_WRITABLE (libpager's write_lock
                      * false; Phase 6 step 7): a MAP_SHARED write through a capability
                      * with MM_PAGER_W makes it dirty and writable at once, no PG_UNLOCK.
                      * Lost with the page (flush, eviction, PG_SIZE) and at a write-back:
                      * its next PG_READ decides again */
};
#define MM_TREE_MM 0xffffffffu /* a page's tree: mm's own count (0028, 0033) */
enum { MM_PS_CACHED = 0, MM_PS_LOADING = 1, MM_PS_WRITING = 2, MM_PS_FLUSHING = 3,
       MM_PS_FLUSH_WRITING = 4 };

/* A file (0033): mm's capability to its pager (slot), which endpoint that
 * names (cap_read's identity: the server) and its badge (the file there);
 * its size; the capability to mm's endpoint it gave the server at PG_HELLO
 * (badged with the index plus one); the pager's private capability that
 * PG_HELLO's reply brought (0033's amendment of 2026-11-29, "only mm may
 * page": a badge the server never hands out), on which every later call is
 * made; dead once the server is. */
struct mm_file {
    uint8_t live;
    uint8_t ready;  /* PG_HELLO answered, with a private capability */
    uint8_t dead;
    uint32_t slot;  /* the capability MAP_FILE brought: PG_HELLO, and the server's death */
    uint64_t ident;
    uint64_t badge;
    uint64_t size;  /* bytes */
    uint32_t mmcap; /* mm's slot of the capability it gave (0: none yet) */
    uint32_t pslot; /* mm's slot of the private capability (0 exactly while not ready) */
};

/* An entry of the work queue: a thread's (a fault, MAP_FILE's PG_HELLO, a
 * client's SYNC) or a file's (PG_SYNC, PG_FLUSH either way), answered
 * through mm_pops.answer with its token. */
enum { MM_WK_NONE = 0, MM_WK_FAULT, MM_WK_MAP, MM_WK_SYNC, MM_WK_PGSYNC, MM_WK_PGFLUSH };
struct mm_work {
    uint8_t kind;
    uint8_t busy;   /* a helper has its call in hand: that helper plus one */
    uint8_t gone;   /* its task went while it was in hand: answered into nothing */
    uint8_t failed; /* a write-back of it failed */
    uint8_t ret;    /* PG_FLUSH: dirty pages dropped, not written (libpager's pager_flush) */
    uint8_t fwrite; /* MAP */
    uint32_t file;  /* index (all but FAULT) */
    uint32_t task;  /* FAULT, MAP, SYNC */
    uint64_t va;    /* FAULT: the page; MAP: the first */
    unsigned access;/* FAULT: the access; MAP: permissions | MM_SHARED */
    uint64_t page, n; /* file pages [page, page + n): MAP, SYNC, PG_SYNC, PG_FLUSH */
    uint64_t at;    /* SYNC, PG_SYNC, PG_FLUSH: pages before page + at are done (each tried once) */
    uint64_t seq;   /* its age: the oldest takeable first */
    uint32_t token;
};

/* A pager call, as a helper makes it (0033's requests from mm). */
enum { MM_PG_HELLO = 1, MM_PG_READ, MM_PG_WRITE, MM_PG_UNLOCK, MM_PG_EVICTED };
struct mm_job {
    unsigned op;
    uint32_t file;  /* the file's index */
    uint32_t slot;  /* mm's capability to its pager: HELLO, the one MAP_FILE brought; every
                     * other call, the private one HELLO's reply brought */
    uint64_t badge; /* HELLO: the badge of the capability to mm to give it */
    uint64_t page;  /* READ, WRITE, UNLOCK, EVICTED */
    uint8_t *buf;   /* READ: where the page goes (a pool page); WRITE: the page */
};
/* Its outcome: OK, the page past the file's end (READ), the pager's error,
 * or the pager gone (E_PEER, E_GONE). HELLO: the size, mm's slot of the
 * capability it gave, and mm's slot of the private capability the reply
 * brought (pcap; 0: none came, and an OK without one fails the mapping:
 * 0033's amendment of 2026-11-29). READ: writable, the reply's
 * MM_PGR_WRITABLE (mm_proto.h; libpager's write_lock false): the page may be
 * written through a MAP_SHARED mapping allowed to write without a PG_UNLOCK. */
enum { MM_PR_OK = 0, MM_PR_PAST_END, MM_PR_ERROR, MM_PR_DEAD };
struct mm_jobres {
    int status;
    uint64_t size;
    uint32_t mmcap;
    uint32_t pcap;
    uint8_t writable;
};
struct mm_helper {
    uint8_t busy;
    uint32_t work;  /* its entry plus one; 0: mm's own (a write-back for eviction, a notice) */
    struct mm_job job;
    uint32_t pg;    /* READ, WRITE: the page, plus one */
};
struct mm_note {
    uint32_t file;  /* index plus one; 0: empty */
    uint64_t page;
};

/* What mm answers a saved reply with: a fault's verdict (resume, or a pass
 * with its code), a request's result, or nothing (its task is gone). */
enum { MM_ANS_RESUME = 1, MM_ANS_PASS, MM_ANS_RESULT, MM_ANS_GONE };
struct mm_pops {
    void *ctx;
    void (*answer)(void *ctx, uint32_t token, unsigned kind, uint64_t value);
};

/* A region capability (0030) mm made for a task: the kernel's object, in
 * mm's slot kreg_slot plus its index (every right), and in the task's slot
 * tslot (MAP alone). Its extents are runs of mm's pages, each in one frame.
 * A region killed whose unmapping wasn't seen to finish is lost: its pages
 * stay out of the pool and its record is never used again. */
struct mm_kextent {
    uint32_t page; /* mm's first page (an index into mm.pg) */
    uint32_t n;
};
struct mm_kregion {
    uint8_t live;
    uint8_t lost;
    uint32_t task;  /* its task's index */
    uint32_t tslot; /* the task's slot holding it: how the task names it */
    uint64_t lo;    /* first page, on a table: MM_SPAN */
    uint32_t tables;
    unsigned perms; /* its ceiling: MM_W, MM_X */
    uint32_t next;  /* extents */
    struct mm_kextent ext[MM_REGION_EXTENTS];
};

/* A task mm made that its parent hasn't confirmed (MM_REQ_CLONE_DONE), and
 * one built from empty by a builder's holder (MM_REQ_TASK_NEW,
 * MM_REQ_BUILDER). A build that ended never opens again for that task. */
enum { MM_BUILD_NONE = 0, MM_BUILD_OPEN, MM_BUILD_BUILT, MM_BUILD_DONE };
struct mm_child {
    uint64_t parent; /* pending: its parent's id; 0: confirmed, or no child (an id is
                      * never 0: a generation starts at 1) */
    uint8_t build;   /* MM_BUILD_* */
    uint64_t entry;  /* from BUILT on */
    uint64_t sp;
};

struct mm_frame {
    uint32_t slot;   /* mm's frame capability */
    uint64_t npages;
};

struct mm {
    struct mm_kops k;
    struct mm_frame frame[MM_FRAMES];
    uint32_t nframes;
    struct mm_page pg[MM_PAGES];
    uint32_t npages;
    uint32_t free;   /* the first free page, plus one; 0: none */
    uint32_t nfree;
    struct mm_task task[MM_MAX_TASKS];
    struct mm_tree tree[MM_MAX_TASKS];
    uint64_t gen[MM_MAX_TASKS]; /* each index's generation: its id's (mm_id) */
    struct mm_child child[MM_MAX_TASKS];
    uint64_t lost; /* pages of lost regions: out of the pool for good */
    struct mm_kregion kreg[MM_KREGIONS];
    uint32_t kreg_slot; /* mm's slot for kreg[0]'s capability: the server sets it */
    /* File pages (0033). */
    struct mm_pops pops;
    struct mm_file file[MM_FILES];
    struct mm_work work[MM_WORK];
    struct mm_helper helper[MM_HELPERS];
    struct mm_note note[MM_NOTES];
    uint64_t seq;       /* the queue's clock */
    uint32_t nwork;     /* entries of the queue in use */
    uint8_t own_work;   /* a write-back eviction wants, or a PG_EVICTED notice, may be
                         * waiting: 0 only when neither is (mm_helper_take's fast way
                         * out with nothing to do: mm offers its idle helpers work
                         * after every message) */
    uint64_t clock;     /* the cache's clock (mm_page.age) */
    uint32_t fresh;     /* the pages read in last that eviction leaves (MM_FRESH): a thread
                         * whose fault waited for one gets to use it (no livelock) */
    uint64_t own;       /* pages charged to mm itself (MM_TREE_MM) */
    uint32_t low;       /* eviction's low mark: MM_LOW, a test may set it */
    uint64_t tables_short; /* the pages by which a table run (grow_tables) last overran its
                            * tree's ceiling, 0 if none did: a fault evicts them and tries
                            * again (fault_tables) */
    /* Counted (reported; never reset). */
    uint64_t lost_dirty;   /* dirty pages dropped: their server dead */
    uint64_t wb_errors;    /* write-backs the pager refused */
    uint64_t evicted;      /* cached pages evicted */
    uint64_t notes_lost;   /* PG_EVICTED notices dropped, the ring full */
    uint64_t scan_maps;    /* mappings looked at by the scans (eviction, flush, write-back) */
};

void mm_init(struct mm *m, const struct mm_kops *k);
/* Give mm a frame to manage: its pages join the free pool. */
int mm_add_frame(struct mm *m, uint32_t frame_slot, uint64_t npages);
/* Serve a task mm holds a task capability for, in slot: its index, the
 * badge mm gives it being the index plus one. An adopted task starts a tree
 * of its own, with the default limits (MM_TREE_RESERVE; half the pool and
 * half the task records): MM_E_NOMEM if there is no record, or its
 * reservation doesn't fit beside the others'. */
int mm_task_add(struct mm *m, uint32_t slot, uint32_t *t);
/* A clone's child (before mm_clone), in its parent's tree from now on:
 * MM_E_NOMEM past the tree's task ceiling, or no record. */
int mm_task_add_child(struct mm *m, uint32_t slot, uint32_t parent, uint32_t *t);
/* The limits of task t's tree (MM_SET_LIMIT): MM_E_NOMEM if the reservation
 * doesn't fit beside the others'. A ceiling below what it holds refuses
 * only its next pages. */
int mm_set_limit(struct mm *m, uint32_t t, uint64_t reserve, uint64_t ceil, uint32_t ceil_tasks);
/* The task is gone (its badge's no-senders): its pages' references go. */
void mm_task_gone(struct mm *m, uint32_t t);

/* ---- children not yet confirmed, and builders ---- */

/* Task t's id (mm_proto.h's MM_ID): its index and that index's generation,
 * bumped each time a record there is taken. */
uint64_t mm_id(const struct mm *m, uint32_t t);
/* Child c, made by mm_task_add_child and its badge given, pending for
 * parent from now on; `empty`: its builder open (TASK_NEW), else a clone.
 * An empty child, a new program's task, is lent one run of tables more
 * than its first (kops.donate), for the maps the program makes itself;
 * without a run to lend, or room for it under its tree's ceiling, it has
 * its first alone. */
void mm_child_begin(struct mm *m, uint32_t parent, uint32_t c, int empty);
/* MM_REQ_CLONE_DONE from task t: its pending child named by id cid, its
 * index in *c, no longer pending, and no builder acts on it again. how 0:
 * kept, the entry and stack pointer of one built in *entry and *sp (0 for a
 * clone); MM_E_STATE, changing nothing, while its builder is open. how 1:
 * cancelled, the caller destroys it. MM_E_STATE if it is not t's pending
 * child; MM_E_RANGE for another how. */
int mm_child_done(struct mm *m, uint32_t t, uint64_t cid, uint64_t how, uint32_t *c, uint64_t *entry,
                  uint64_t *sp);
/* A child still pending for the task with that id, which is gone: no longer
 * pending, its builder dead, the caller destroys it. MM_MAX_TASKS: none. */
uint32_t mm_orphan(struct mm *m, uint64_t parent);
/* The root's: a builder for task t, adopted, with nothing in its memory and
 * never built before (else MM_E_STATE); and that build's end, as
 * mm_child_done's, but t stays (how 1: what its builder still waits for is
 * refused). */
int mm_builder_open(struct mm *m, uint32_t t);
int mm_builder_done(struct mm *m, uint32_t t, uint64_t how, uint64_t *entry, uint64_t *sp);
/* The badge of task t's builder; and the task a builder's badge may act on
 * now, or MM_E_STATE. */
uint64_t mm_builder_badge(const struct mm *m, uint32_t t);
int mm_builder_of(const struct mm *m, uint64_t badge, uint32_t *t);
/* MM_REQ_PAGE: page va of task t made with the 4 KiB at src (mm_proto.h says
 * where). MM_REQ_BUILT: t's build finished. Both for a task mm_builder_of
 * gave. */
int mm_build_page(struct mm *m, uint32_t t, uint64_t va, unsigned perms, const void *src);
int mm_built(struct mm *m, uint32_t t, uint64_t entry, uint64_t sp);

/* Requests (0023). */
int mm_map_anon(struct mm *m, uint32_t t, uint64_t va, uint64_t n, unsigned perms);
int mm_unmap(struct mm *m, uint32_t t, uint64_t va, uint64_t n);
int mm_protect(struct mm *m, uint32_t t, uint64_t va, uint64_t n, unsigned perms);
/* MM_CLONE's records (0023): child is a task mm has just been given, empty
 * (the server made it and gave it its badge). The parent's writable private
 * pages are made read-only first, then every page is mapped into the child
 * (read-only if private: copy on write; as it is if shared). Its region
 * capabilities are made again for the child, at the same slots, with new
 * pages holding copies and mapped where the parent's are (0030: never
 * COW-shared). */
int mm_clone(struct mm *m, uint32_t parent, uint32_t child);
/* MM_SHARE: the pages of [va, va + n) of task t, which must lie in one of
 * its regions, mapped into task o at [ova, ova + n) too, where o has no
 * region; both become shared regions. A page t shares by COW is copied
 * first, and one not there yet is made, so both map the same page. */
int mm_share(struct mm *m, uint32_t t, uint64_t va, uint64_t n, uint32_t o, uint64_t ova);

/* Region capabilities (0030), each named by the slot of task t's space that
 * holds it. NEW: an empty region of `tables` tables from page lo (on a
 * table), allowing perms (MM_W, MM_X), given to t in tslot with MAP alone.
 * GROW: n zeroed pages as its next extent, its index in *ext. FREE: killed,
 * and its pages back once the kernel has unmapped them. */
int mm_region_new(struct mm *m, uint32_t t, uint64_t lo, uint32_t tables, unsigned perms,
                  uint32_t tslot);
int mm_region_grow(struct mm *m, uint32_t t, uint32_t tslot, uint64_t n, uint32_t *ext);
int mm_region_free(struct mm *m, uint32_t t, uint32_t tslot);

/* A fault in task t at page va with the kernel's access bits: 1 to resume
 * the thread (the page is there now), 0 if not. */
int mm_fault(struct mm *m, uint32_t t, uint64_t va, unsigned access);

/* Why mm_fault would refuse that fault for what the task asked of mm
 * (0027): MM_REFUSE_MAPERR, outside every region; MM_REFUSE_ACCERR, a
 * guard (MM_NONE) or an access the region doesn't allow; 0 if the fault is
 * one mm serves (it may still fail, for want of pages or of the kernel).
 * mm passes every refused page fault on to the task's exception handler
 * (0027): these two as SIGSEGV's (SEGV_MAPERR, SEGV_ACCERR), and a fault
 * it serves but can't as SIGBUS's BUS_ADRERR. Changes nothing. */
enum { MM_REFUSE_MAPERR = 1, MM_REFUSE_ACCERR = 2 };
unsigned mm_fault_refusal(const struct mm *m, uint32_t t, uint64_t va, unsigned access);

/* ---- file pages (0033; Phase 6 step 5) ----
 *
 * The pager's side: mm_pops.answer is called for every reply that waited
 * (MM_PENDING, MM_FAULT_WAIT), with its token. */
void mm_set_pops(struct mm *m, const struct mm_pops *p);

/* A fault, whatever its region: MM_FAULT_RESUME; MM_FAULT_PASS with *code
 * (MM_SEGV_*, MM_BUS_*); or MM_FAULT_WAIT, queued for a helper, answered
 * later with token (a file page not cached, a MAP_SHARED page's first
 * write). mm_fault is this, 1 for RESUME. */
enum { MM_FAULT_RESUME = 1, MM_FAULT_PASS = 2, MM_FAULT_WAIT = 3 };
int mm_fault_at(struct mm *m, uint32_t t, uint64_t va, unsigned access, uint32_t token,
                uint64_t *code);

/* MM_REQ_MAP_FILE: pages [va, va + n) of task t from file page fpage of the
 * file whose pager capability mm now holds in slot (cap_read: the endpoint's
 * identity ident, the badge), perms (MM_W, MM_X) | MM_SHARED; fwrite if the
 * capability allows writing. One file a (ident, badge): a second capability
 * to a file mm has is deleted. MM_OK, an error (slot deleted), or
 * MM_PENDING: the file is new, its PG_HELLO waits for a helper, and the
 * answer comes with token. */
int mm_map_file(struct mm *m, uint32_t t, uint64_t va, uint64_t n, uint64_t fpage, unsigned perms,
                int fwrite, uint32_t slot, uint64_t ident, uint64_t badge, uint32_t token);
/* MM_REQ_SYNC (msync): the dirty pages of [va, va + n), within one region,
 * written back: MM_OK (nothing to write), MM_PENDING, or an error. */
int mm_sync(struct mm *m, uint32_t t, uint64_t va, uint64_t n, uint32_t token);
/* The server's requests on file f (its badge less one): MM_REQ_PG_SYNC,
 * MM_REQ_PG_FLUSH (ret: dirty pages dropped unwritten, pager_flush; else
 * written back first, pager_return), each
 * MM_OK, MM_PENDING or an error (MM_E_STATE: one already waiting for f);
 * MM_REQ_PG_SIZE (bytes): pages past it dropped, faults past it SIGBUS. */
int mm_pg_sync(struct mm *m, uint32_t f, uint64_t page, uint64_t n, uint32_t token);
int mm_pg_flush(struct mm *m, uint32_t f, uint64_t page, uint64_t n, int ret, uint32_t token);
int mm_pg_size(struct mm *m, uint32_t f, uint64_t bytes);
/* The server with that endpoint identity is gone (a dead-name notice on a
 * file's capability; or a helper's call ended E_PEER): its files dead. */
void mm_server_gone(struct mm *m, uint64_t ident);

/* Helper h: take a call to make (1, *job filled) or none (0); and its
 * outcome. The call taken is the oldest work whose file has no helper busy
 * and whose server has fewer than MM_SERVER_HELPERS, then mm's own
 * (eviction's write-backs, PG_EVICTED notices) under the same rule. Between the two, mm's records may change (other requests and
 * faults go on); the pool page a READ or WRITE names is the helper's. */
int mm_helper_take(struct mm *m, unsigned h, struct mm_job *job);
void mm_helper_done(struct mm *m, unsigned h, const struct mm_jobres *r);

/* Eviction (0033): while fewer than mm.low pages are free, the oldest clean
 * file pages not mapped writable are unmapped from every task (a scan of the
 * tasks' maps) and dropped; dirty ones are marked for write-back first.
 * Every request and helper outcome runs it; a test may too. */
void mm_evict(struct mm *m);

/* mm's records, checked (for its tests and mm's own self-check): 0 if
 * sound, else the number of faults found, the first in msg. */
unsigned mm_check(const struct mm *m, char *msg, unsigned msglen);

#endif
