/* SPDX-License-Identifier: GPL-3.0-only */
/* work.h - what the scheduler test's root task (schedroot) and its workers
 * share (Phase 3 step 5): one page each, mapped writable in both, through
 * which the root tells a worker what to be and reads how far it has got. */
#ifndef JOIST_USER_WORK_H
#define JOIST_USER_WORK_H

#include <stdint.h>

#define WORK_VA 0x30000000ull /* a worker's page, in the worker */

enum {
    WORK_SPIN = 1, /* count for ever, never calling the kernel */
    WORK_SERVE,    /* on the endpoint in slot 0: arg counts per request, then the reply */
    WORK_CLIENT,   /* call the endpoint in slot 0 for ever; count is the calls answered */
    WORK_CALLS,    /* make the cheapest system call for ever: nearly all its time is the kernel's */
    WORK_TICK,     /* sleep arg ns again and again (a Recv on slot 0 that times out); count the
                    * wake-ups, and keep in aux the longest time from one to the next (TSC) */
    WORK_FPU       /* its x87 control word and MXCSR the initial ones (else aux 2); then arg in
                    * xmm0 and xmm15 and a rounding mode of arg's in MXCSR, checked after each
                    * spin for ever (aux 1 if one changed); count the spins */
};

/* The fault test's program (faulter; Phase 3 step 6). Each sets count to 1,
 * does its thing, and sets count to 2 if it gets past it. */
enum {
    FAULT_UD = 10, /* an invalid instruction (ud2, two bytes) */
    FAULT_PAGE,    /* writes arg to the unmapped address FAULT_VA, then reads it back into arg */
    FAULT_PAGE2,   /* writes to FAULT_VA; waits for aux to be set; writes there again */
    FAULT_GP,      /* a privileged instruction (hlt) */
    FAULT_DIV,     /* a division by zero */
    FAULT_TLS,     /* reads the word at its TLS base into arg */
    FAULT_BLOCK,   /* a Recv for ever on the endpoint in slot 0; arg is its result */
    FAULT_REGS,    /* puts the registers it started with (RDI, RSI) into arg */
    FAULT_BENCH    /* touches arg fresh pages from FAULT_BENCH_VA, one fault each, timing
                    * each round trip: aux the median, arg the fastest (TSC cycles) */
};
#define FAULT_VA 0x50000000ull
#define FAULT_BENCH_VA 0x60000000ull /* a last-level table's 512 pages (2 MiB aligned) */
#define FAULT_BENCH_MAX 240u
/* FAULT_BENCH also leaves, after the struct in its page, each fault's TSC
 * just before the touch (t0) and just after (t1), for its handler to break
 * the round trip down with its own stamps. */
#define FAULT_BENCH_T0(w) ((volatile uint64_t *)((volatile char *)(w) + 64))
#define FAULT_BENCH_T1(w) (FAULT_BENCH_T0(w) + FAULT_BENCH_MAX)

/* The memory manager's test program (mmclient; Phase 4 step 6, part D),
 * a client of mm through MM_SLOT. Each sets count to 1, does its thing, and
 * sets count to 2 if it gets past it; arg is 0, or the number of the first
 * step that went wrong. */
enum {
    MMC_BASIC = 20, /* map anonymous memory, read, write, protect, unmap, map again */
    MMC_RO_WRITE,   /* a write to a page mm made read-only: mm ends the thread */
    MMC_OUTSIDE,    /* a read outside every region: mm ends the thread */
    MMC_FORK,       /* clone; parent and child write the same pages, each seeing its own */
    MMC_CLONE_FULL, /* clones refused, and undone: mm's table pages spent, the child's too few */
    MMC_SHARE,      /* SHARE refused without consent, then shared, and kept across a clone */
    MMC_CHILD,      /* a child: does what its parent posts in its work page (MMC_C_*) */
    MMC_BENCH,      /* mm's costs, timed (TSC): faults, a request, protect, SHARE, clones of
                     * up to arg pages, and a churn (map, touch, unmap) by region calls and
                     * by requests; the medians and fastest in MMC_W from MMC_B (MMC_B_*) */
    MMC_ORPHAN,     /* a fork cancelled; then it exits with one child confirmed and one
                     * pending: mm destroys the pending one with it, serves the other */
    MMC_GUARD,      /* MM_NONE (0024): pages made of no access and back keep what they held;
                     * a guard can't be mapped over, and a touch ends the thread */
    MMC_QUOTA,      /* a child spends its quota (MM_CHILD_QUOTA), then forks: its child's
                     * thread refused, the clone cancelled, mm forgets the child */
    MMC_REGION,     /* a region capability (0030): asked for, grown, mapped by the task
                     * itself; a fork's child holds a copy of its own; freed, and again */
    MMC_BOMB,       /* clones (never confirmed) until mm refuses: RES how many */
    MMC_HOG,        /* touches page after page, each index in aux first, until mm ends it */
    MMC_STEADY,     /* after the root's go: faults pages and forks, round after round;
                     * every request must succeed (0028: its tree's reservation) */
    MMC_PASSED,     /* 0027: after the root's go (mark 1), bad accesses mm passes on to
                     * the task's exception handler (the root's): outside every region,
                     * a write where it may only read, a guard; each resumed past the
                     * access with RAX set by the handler (MMC_PASS_RAX) */
    /* Files (0033; Phase 6 step 6, pageroot). Each maps a file of a synthetic
     * pager (pagerd) through MM_REQ_MAP_FILE, with the pager capability the
     * root gave it in slot FW_CAP_SLOT, and runs FW_THREADS threads (the root
     * spawns the others, each on its own stack: FW_STACK_STEP). Every access
     * to a file page is mmc_load or mmc_store, so the root, its exception
     * handler, can resume a passed fault past it with RAX = FW_MARK | the
     * code: a word read so counts as passed, not wrong. */
    MMC_FREAD,      /* MAP_PRIVATE read-only; each thread reads every page (words 0, 257,
                     * 511), from its own place, FW_ROUNDS times, against PGD_VAL */
    MMC_FSHARED,    /* MAP_SHARED writable (its capability allows writing); each thread
                     * writes its word of every page, and all of them word 0 of page 0,
                     * FW_ROUNDS times; then MM_REQ_SYNC, each word checked at the pager
                     * (PGD_REQ_PEEK) and through a second, private, mapping; a third
                     * mapping, private and written, must reach neither */
    MMC_FPROBE,     /* MAP_PRIVATE read-only, twice (FW_VA, FW_VA2): word 0 of FW_PRE pages
                     * of the first read; mark 1, waiting for the root's go (aux 2) if
                     * FW_WAIT; then word 0 of every page of the second, each value or
                     * FW_MARK | code in FW_RES + page */
    MMC_FBENCH,     /* the costs, timed (TSC), FB_N samples each: a read fault on a file page
                     * mm has cached (file FW_FILE, read through another mapping first), one
                     * mm reads from the pager (file FW_FILE + 1, its capability in
                     * FW_CAP_SLOT + 1), a demand-zero write fault, a request's round trip
                     * (MM_REQ_ID), and the pager's own round trip called directly, with a
                     * page (PG_READ) and without (PGD_REQ_PEEK); each FB_STATS words from
                     * FW_RES + FB_STATS * kind (FB_*) */
    /* Run by mmroot, with pagerd (Phase 7 step 6): */
    MMC_FFORK,      /* a fork of file mappings, MAP_SHARED and MAP_PRIVATE (FF_*): a clone
                     * cancelled; a child that writes, msyncs and ends; the pager's flush
                     * and truncation and an eviction (the root's marks) while both map the
                     * file; then a second child, left running when this task goes */
    MMC_BUILD,      /* (mmroot, no pager) a child made empty (MM_REQ_TASK_NEW) and built from
                     * pages through its builder, every refusal checked, then kept and run;
                     * others cancelled and killed; and one left pending, its builder held by
                     * a child this task forked, which outlives it (Phase 7 step 7) */
    MMC_FBUILD,     /* (mmroot, pagerd) a child built with its text and data from files; and
                     * one cancelled while its builder's holder waits for a hung pager */
    /* 0023's amendment of 2026-12-25 (mmroot's "gone" tests): */
    MMC_HOLDER,     /* a child made empty and left pending, given this task's capability in
                     * MMC_HOLD_SLOT (an endpoint of the root's, given before aux 1); mark 2,
                     * and it waits to be killed */
    MMC_KILLLOOP,   /* clones a child and destroys it, as fast as it can, for ever: how many
                     * in MMC_RES */
    MMC_PROGRESS,   /* a page mapped, written and unmapped through mm, and MMC_SPIN turns
                     * of an empty loop, round after round, for ever: the rounds in MMC_RES */
    MMC_SPINNER     /* the same without mm: the empty loop alone */
};
#define MMC_HOLD_SLOT 15u /* MMC_HOLDER's capability from the root, and its pending child's copy */
#define MMC_SPIN 20000u
/* MMC_FFORK's mappings: FF_N pages each, from the file's start. */
#define FF_N 16u
#define FF_SVA (MMC_VA + 0x1000000ull) /* file 1, MAP_SHARED, writable (FW_CAP_SLOT: MM_PAGER_W) */
#define FF_PVA (MMC_VA + 0x2000000ull) /* file 0, MAP_PRIVATE, writable (FW_CAP_SLOT + 1) */
#define FF_RVA (MMC_VA + 0x3000000ull) /* file 0, MAP_SHARED, read-only: no MM_PAGER_W */
#define FF_BVA (MMC_VA + 0x4000000ull) /* file 2, all of its FF_BIG pages (FF_BIG_SLOT) */
#define FF_BIG 200u                    /* more than its tree may hold: eviction */
#define FF_BIG_SLOT 24u
#define FF_CUT 8u                      /* the pages the pager cuts file 1 to, then back */
#define FF_TAG(who, p) (0xfaull << 56 | (uint64_t)(who) << 32 | (uint64_t)(p))
#define FB_N 64u
enum { FB_CACHED, FB_PAGER, FB_ZERO, FB_MMRT, FB_PGRT, FB_PGRT0, FB_KINDS };
enum { FB_MEDIAN, FB_MIN, FB_P10, FB_P90, FB_MAX, FB_STATS };
/* The file roles' words (MMC_W). The root sets the first ones. */
#define FW_CAP_SLOT 20u /* the pager capability, from the root (and a second: + 1) */
#define FW_NOBODY_SLOT 22u /* (the client's own) an endpoint to sleep on */
#define FW_MMTASK_SLOT 23u /* FW_FORGE: a capability to mm with this task's badge, SEND | GRANT */
enum {
    FW_VA = 16, FW_VA2, FW_VA3, FW_PAGES, FW_FPAGE, FW_THREADS, FW_ROUNDS, FW_SID, FW_FILE, FW_PRE,
    FW_WAIT,
    FW_FORGE,      /* MMC_FREAD, MMC_FSHARED: first, thread 0 sends the pager's requests itself
                    * (0033's amendment of 2026-11-29: only mm may page): a PG_READ and a
                    * PG_WRITE of page FW_FORGE_PAGE through its pager capability, a PG_HELLO
                    * with FW_MMTASK_SLOT's capability and one with its pager capability; each
                    * must be refused (MM_PGR_ERROR), the page unchanged at the pager; then the
                    * role, which needs mm's own capability to the pager intact */
    /* Results. */
    FW_OK = 32, FW_BAD, FW_PASSED, FW_DONE, FW_GO, FW_STEP, FW_FIRST_BAD, FW_FIRST_VAL, FW_SYNCS,
    FW_FORGE_READ, FW_FORGE_WRITE, FW_FORGE_HELLO_TASK, FW_FORGE_HELLO_PAGER, /* the replies' r[0] (or
                    * 0x100 + the kernel's error) */
    FW_FORGE_BEFORE, FW_FORGE_AFTER, /* the page's word 3 at the pager, before and after */
    FW_RES = 64 /* ... FW_RES + FW_PAGES */
};
#define FW_FORGE_PAGE 2u
#define FW_MARK 0xee00000000000000ull /* RAX of an access the root resumed past: | the code */
#define FW_IS_MARK(v) (((v) >> 56) == 0xeeu)
#define FW_STACK_STEP 0x6000ull /* thread i's stack top: CHILD_LO - i * this (4 pages each) */
#define FW_MAX_THREADS 8u
/* What MMC_FSHARED's thread i writes in page p at round r (word 8 + i; word 0
 * of page 0 by all of them). */
#define FW_TAG(r, i, p) (0xa0ull << 56 | (uint64_t)(r) << 40 | (uint64_t)(i) << 32 | (uint64_t)(p))

/* The synthetic pager (pagerd; Phase 6 step 6): 0033's requests on its
 * endpoint, for PGD_FILES files; file f's capabilities are badged f + 1 (|
 * MM_PAGER_W to allow writing). Word w of page p of file f of the pager with
 * id s is PGD_VAL(s, f, p, w) until written; written pages are kept. What it
 * is and does is set in its work page (PGD_*, MMC_W words) by the root. */
#define PGD_FILES 8u
#define PGD_THREADS 4u        /* threads serving its endpoint, beside thread 0 */
#define PGD_EP_SLOT 9u        /* its endpoint (RECV), from the root */
#define PGD_SELF_SLOT 10u     /* its own task (CONTROL), from the root: to die */
#define PGD_REC_SLOT 11u      /* recursive mode: a capability to its own file PGD_REC_SRC */
#define PGD_NOBODY 13u        /* (its own) an endpoint to sleep on */
#define PGD_RX 16u            /* + thread: where a thread's received capability lands */
#define PGD_ROBJ 24u          /* + thread: a reply object (a delay, a hang) */
#define PGD_MMCAP 32u         /* + file: the capability to mm its PG_HELLO brought */
#define PGD_PTMP 40u          /* + thread: a private capability on its way to mm (PG_HELLO's reply) */
/* A file's private badge (0033's amendment of 2026-11-29): minted at each
 * checked PG_HELLO (gen counts them), given to mm alone, the earlier one
 * forgotten; PG_READ, PG_WRITE, PG_UNLOCK and PG_EVICTED are served on it
 * only. Apart from the public badges (f + 1, | MM_PAGER_W). */
#define PGD_PRIV(f, gen) (1ull << 40 | (uint64_t)(gen) << 8 | (uint64_t)((f) + 1u))
#define PGD_IS_PRIV(b) ((b) >> 40 == 1u)
#define PGD_REC_VA 0x50000000ull /* recursive mode: its own mapping of PGD_REC_SRC */
#define PGD_VAL(s, f, p, w) \
    ((uint64_t)((s) + 1u) << 56 | (uint64_t)((f) + 1u) << 48 | (uint64_t)(p) << 16 | (uint64_t)(w))
#define PGD_REQ_PEEK 0x30000u /* on a file's capability: r[1] page, r[2] word -> r[1] the word */
enum {
    PGD_ID = 0, PGD_SIZE = 1, /* ... + PGD_FILES: each file's size in bytes */
    PGD_DELAY = 9,            /* ns each PG_READ takes */
    PGD_ERR_FILE, PGD_ERR_PAGE, /* a PG_READ of file PGD_ERR_FILE - 1's page PGD_ERR_PAGE fails */
    PGD_DIE_AFTER,            /* the task destroys itself at this many requests (0: never) */
    PGD_HANG,                 /* every request it takes from now on held for ever */
    PGD_REC_FILE, PGD_REC_SRC, /* recursive: a PG_READ of file PGD_REC_FILE - 1 first reads the
                                * page of file PGD_REC_SRC through its own mapping */
    PGD_WRITABLE,             /* a mask, bit f for file f: its PG_READs say MM_PGR_WRITABLE
                               * (libpager's write_lock false; Phase 6 step 7). 0: none */
    /* Counted by it. */
    PGD_N_REQ = 20, PGD_N_READ, PGD_N_WRITE, PGD_N_HELLO, PGD_N_UNLOCK, PGD_N_EVICT, PGD_N_REC,
    PGD_N_ERR, PGD_READY, PGD_N_PEEK, PGD_N_FULL, PGD_N_WRONG,
    /* A request of the root's for it to make to mm (MM_REQ_PG_*), on file PGD_CMD_F's
     * capability, arguments A-C: the result in RES, ACK set to SEQ. */
    PGD_CMD_SEQ = 40, PGD_CMD_ACK, PGD_CMD_OP, PGD_CMD_F, PGD_CMD_A, PGD_CMD_B, PGD_CMD_C, PGD_CMD_RES,
    PGD_REC_MAPPED,           /* recursive mode: 1 once its mapping is made, 2 + error if not */
    PGD_N_WREAD,              /* PG_READs answered MM_PGR_WRITABLE */
    PGD_N_UNLOCK_F,           /* ... + PGD_FILES: each file's PG_UNLOCKs */
    PGD_N_REFUSED = PGD_N_UNLOCK_F + PGD_FILES, /* page requests refused: not on a file's
                                                 * private badge (0033's amendment) */
    PGD_N_HREFUSED            /* PG_HELLOs refused: no capability to mm for a file */
};
/* MMC_PASSED's accesses (in MMC_W: where the load and the store that fault
 * are, for the handler to check the pc), and the RAX each is resumed with. */
enum { MMC_P_LOAD_AT = 8, MMC_P_STORE_AT, MMC_P_N };
#define MMC_PASS_RAX(i) (0x5e9f0000ull + (i))
#define MMC_PASS_INSN 3u /* the faulting load's and store's length */
#define MMC_B 100u
enum {
    MMC_B_ZERO_W, MMC_B_ZERO_R, MMC_B_COPY, MMC_B_UPGRADE, MMC_B_REQ, MMC_B_PROT_RO, MMC_B_PROT_W,
    MMC_B_SHARE,
    MMC_B_CLONE /* then one for each size in MMC_BENCH_SIZES */
};
#define MMC_BENCH_SIZES 256u, 4096u, 65536u /* 1, 16 and 256 MiB */
/* The churn (Phase 5 step 3; 0008, 0030): after the clones' results, one
 * for each size here by region calls, then one for each by requests; then
 * both again with a page kept mapped in the table. */
#define MMC_B_CHURN (MMC_B_CLONE + 3u)
#define MMC_CHURN_SIZES 1u, 4u, 16u, 64u
#define MMC_BENCH_VA 0x40000000ull          /* where the clones' pages are (the second GiB) */
#define MMC_VA 0x08000000ull /* where it asks for memory: a last-level table's 512 pages */
#define MMC_REGION_VA 0x20000000ull /* MMC_REGION's region: two tables from here */
#define MMC_REGION_SLOT 10u         /* ... and its capability (below MMC_COPY_END) */

/* How mmclient makes a child (MMC_FORK, MMC_SHARE): CLONE, its capabilities
 * copied, its thread spawned, then a call to the root (in MMC_ROOT_SLOT)
 * with the child's task and thread capabilities: the root loads the
 * program's image into it, gives it a work page, mapped in the parent too
 * at MMC_KID_VA(n) (n is the parent's number for it), and a context. Then
 * the fork is confirmed to mm (MM_REQ_CLONE_DONE). */
#define MMC_ROOT_SLOT 12u /* a client's capability to the root (each its own badge) */
#define MMC_COPY_END  12u /* a child gets copies of its parent's slots below this */
#define MMC_KID_SLOT  16u /* the parent's capabilities to its children, from here ... */
#define MMC_KID_THREAD 48u /* ... and to their threads, from here */
#define MMC_KIDS      24u
#define MMC_STACK     0x400000ull /* a child's stack top: loader.h's CHILD_LO, as ld_image
                                   * gives it */
#define MMC_KID_VA(n) (WORK_VA + ((uint64_t)(n) + 1u) * 0x1000ull)
#define MMC_FULL_REGIONS 40u /* MMC_CLONE_FULL's pages, a table's span apart: more tables
                              * than a child can be lent. Each span takes 2 table pages. The
                              * parent has the root's 32 and mm's first 16, and takes most of
                              * mm's 64 lent on demand (mmhost.h's HOST_TABLE_SHARED); the
                              * child has its first 16 and what is left: too few for 40 */
enum { MMC_RQ_START = 1 }; /* to the root: r[1] the child's role, r[2] n; caps its task, thread */

/* A child's commands: its parent writes the arguments and the command,
 * then bumps SEQ; the child does it, puts its result in RES and sets ACK
 * to SEQ. Words of the work page after struct work. */
#define MMC_W(w, i) (((volatile uint64_t *)(w))[8u + (i)])
enum { MMC_SEQ, MMC_ACK, MMC_CMD, MMC_A0, MMC_A1, MMC_A2, MMC_RES };
enum {
    MMC_C_EXIT = 1, /* count = 2, and exit */
    MMC_C_FILL,     /* pages a0 to a0 + a1 of MMC_VA written with tag a2 */
    MMC_C_CHECK,    /* -> how many words of those pages aren't tag a2's */
    MMC_C_ACCEPT,   /* -> MM_REQ_SHARE_ACCEPT's result: from id a0, at page a1, a2 pages */
    MMC_C_ID,       /* -> its id (MM_REQ_ID) */
    MMC_C_READ,     /* -> word a1 of page a0 of MMC_VA */
    MMC_C_POKE,     /* word a1 of page a0 of MMC_VA set to a2 */
    MMC_C_UNMAP,    /* -> MM_REQ_UNMAP's result: pages a0 (a va page) to a0 + a1 */
    MMC_C_DONE,     /* -> MM_REQ_CLONE_DONE's result: child id a0, how a1 */
    MMC_C_QUOTA,    /* -> objects its quota paid for before it ran out, after a fork
                     * that then failed for want of quota was cancelled; or 1000 + a step */
    MMC_C_PEEK,     /* -> the word at address a0 */
    MMC_C_RMAP,     /* -> region_map's result: page a1 of extent a0 of its region (in
                     * MMC_REGION_SLOT) at va page a2, read-only */
    /* With MMC_FILES only. */
    MMC_C_STORE,    /* the word at address a0 set to a1 */
    MMC_C_SYNC,     /* -> MM_REQ_SYNC's result: a1 pages from va page a0 */
    MMC_C_PROTECT,  /* -> MM_REQ_PROTECT's result: a1 pages from va page a0, perms a2 */
    /* Always (Phase 7 step 7). */
    MMC_C_BREQ,     /* -> the result of request a0 (a1, a2) on the builder in MMC_BUILDER_SLOT */
    MMC_C_BFILE     /* -> MM_REQ_MAP_FILE's on it: one page, read and executed, at page a0 from
                     * page 0 of the file in FF_BIG_SLOT (a pager hung: it waits) */
};
/* The build tests' slots (MMC_BUILD, MMC_FBUILD), in the first leaf past the
 * others': the new task and its builder, where the reply's capabilities
 * land, an earlier builder kept, and six for build.h's bt_run. */
#define MMC_NEW_SLOT 80u
#define MMC_BUILDER_SLOT 81u
#define MMC_OLD_SLOT 82u
#define MMC_BT_SLOT 84u

struct work {
    volatile uint64_t role;
    volatile uint64_t arg;
    volatile uint64_t count;
    volatile uint64_t aux;
};

/* The time stamp counter: a clock user mode can read for itself. */
static inline uint64_t work_tsc(void)
{
    uint32_t lo;
    uint32_t hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}

/* The one loop every count comes from, never inlined: within a program
 * every count is made by the same instructions, so counts compare as time.
 * (Inlined, the spinner's and the server's copies were compiled apart and
 * ran at rates a factor of two apart on a real CPU, though alike under
 * emulation.) */
static __attribute__((noinline, unused)) void work_spin(struct work *w, uint64_t n)
{
    for (uint64_t i = 0; i < n; i++) {
        w->count = w->count + 1u;
    }
}

#endif /* JOIST_USER_WORK_H */
