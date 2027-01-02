/* SPDX-License-Identifier: GPL-3.0-only */
/* mmclient - a task the memory manager serves (Phase 4 step 6, part D;
 * decision 0023), run by mmroot. Its role is in its work page (work.h:
 * MMC_*); it reaches mm through its capability in MM_SLOT, and mm answers
 * its page faults. A parent role makes children with mm's CLONE (work.h
 * says how) and drives them, each running this program as MMC_CHILD,
 * through their work pages. */
#include "../lib/joist.h"
#include "mm_proto.h"
#include "mmlib.h"
#include "../lib/work.h"
#include "../lib/build.h"

void _start(void);

#define PAGES 64u
#define WORDS (J_PAGE / 8u)

/* A request to mm; its r[1] in *out if out isn't 0. */
static uint64_t req2(uint64_t r0, uint64_t a, uint64_t b, uint64_t c, uint64_t *out)
{
    struct j_msg m = {.r = {r0, a, b, c}};
    uint64_t e = j_call(MM_SLOT, &m, J_FOREVER);
    if (out != 0) {
        *out = m.r[1];
    }
    return e != J_OK ? 0xffu : m.r[0];
}

static uint64_t req(uint64_t r0, uint64_t a, uint64_t b, uint64_t c)
{
    return req2(r0, a, b, c, 0);
}

static volatile uint64_t *page(uint64_t i)
{
    return (volatile uint64_t *)(uintptr_t)(MMC_VA + i * J_PAGE);
}

/* The value it writes at word `w` of page `i`. */
static uint64_t val(uint64_t i, uint64_t w)
{
    return (i + 1u) << 32 | (w * 7u + 1u);
}

/* mmc_load(va): a load from va, at mmc_load_at; mmc_store(va, x): RAX 0,
 * then a store of x to va, at mmc_store_at; each returns RAX. Each access
 * is 3 bytes (MMC_PASS_INSN), so a handler can resume the thread past it
 * (MMC_PASSED). */
__asm__(".pushsection .text\n"
        ".globl mmc_load\n"
        "mmc_load:\n"
        "mmc_load_at: movq (%rdi), %rax\n"
        "ret\n"
        ".globl mmc_store\n"
        "mmc_store:\n"
        "xorl %eax, %eax\n"
        "mmc_store_at: movq %rsi, (%rdi)\n"
        "ret\n"
        ".popsection\n");
uint64_t mmc_load(uint64_t va);
uint64_t mmc_store(uint64_t va, uint64_t x);
extern const char mmc_load_at[], mmc_store_at[];

static uint64_t basic(void)
{
    uint64_t va = MMC_VA / J_PAGE;
    if (req(MM_REQ_MAP_ANON, va, PAGES, MM_W) != MM_OK) {
        return 1;
    }
    if (req(MM_REQ_MAP_ANON, va + 10u, 4, MM_W) == MM_OK) {
        return 2; /* overlaps the first */
    }
    if (req(MM_REQ_MAP_ANON, va + PAGES, 4, MM_W | MM_X) == MM_OK) {
        return 3; /* W^X */
    }
    /* Demand-zero: a read of fresh memory finds zeroes (and maps the pages
     * around it), a write maps one page. */
    if (page(0)[0] != 0 || page(5)[WORDS - 1u] != 0) {
        return 4;
    }
    for (uint64_t i = 0; i < PAGES; i++) {
        page(i)[0] = val(i, 0);
        page(i)[WORDS - 1u] = val(i, WORDS - 1u);
    }
    for (uint64_t i = 0; i < PAGES; i++) {
        if (page(i)[0] != val(i, 0) || page(i)[WORDS - 1u] != val(i, WORDS - 1u) ||
            page(i)[1] != 0) {
            return 5;
        }
    }
    /* Read-only: still readable. */
    if (req(MM_REQ_PROTECT, va, PAGES / 2u, 0) != MM_OK) {
        return 6;
    }
    for (uint64_t i = 0; i < PAGES / 2u; i++) {
        if (page(i)[0] != val(i, 0)) {
            return 7;
        }
    }
    /* Unmapped, then asked for again: fresh zeroes. */
    if (req(MM_REQ_UNMAP, va + PAGES / 2u, PAGES / 2u, 0) != MM_OK) {
        return 8;
    }
    if (req(MM_REQ_MAP_ANON, va + PAGES / 2u, PAGES / 2u, MM_W) != MM_OK) {
        return 9;
    }
    for (uint64_t i = PAGES / 2u; i < PAGES; i++) {
        if (page(i)[0] != 0) {
            return 10;
        }
        page(i)[0] = val(i, 0);
    }
    /* Not this task's to ask, or not well formed. */
    if (req(MM_REQ_ADOPT, MM_S_ROOT, 0, 0) != MM_E_STATE) {
        return 11;
    }
    if (req(MM_REQ_PROTECT, va, 1, 7) != MM_E_RANGE) {
        return 12;
    }
    if (req(MM_REQ_UNMAP, va + PAGES, 1, 0) == 0xffu) {
        return 13;
    }
    if (req(MM_REQ_SHARE, va, 1, MM_ID(0, 0)) != MM_E_STATE) {
        return 14; /* nobody accepted it */
    }
    /* What was written is still there. */
    for (uint64_t i = 0; i < PAGES; i++) {
        if (page(i)[0] != val(i, 0)) {
            return 15;
        }
    }
    return 0;
}

/* ---- children (MMC_FORK, MMC_CLONE_FULL, MMC_SHARE) ---- */

/* The value a page of MMC_VA holds at word w when written with tag. */
static uint64_t tagged(uint64_t tag, uint64_t i, uint64_t w)
{
    return tag << 40 | i << 12 | w;
}

/* Words 0, 1 and the last of pages [first, first + n) of MMC_VA. */
static void fill(uint64_t first, uint64_t n, uint64_t tag)
{
    for (uint64_t i = first; i < first + n; i++) {
        page(i)[0] = tagged(tag, i, 0);
        page(i)[1] = tagged(tag, i, 1);
        page(i)[WORDS - 1u] = tagged(tag, i, WORDS - 1u);
    }
}

/* How many of those words don't hold tag's values. */
static uint64_t check(uint64_t first, uint64_t n, uint64_t tag)
{
    uint64_t bad = 0;
    for (uint64_t i = first; i < first + n; i++) {
        bad += page(i)[0] != tagged(tag, i, 0);
        bad += page(i)[1] != tagged(tag, i, 1);
        bad += page(i)[WORDS - 1u] != tagged(tag, i, WORDS - 1u);
    }
    return bad;
}

static uint64_t clone_only(void);
static struct kid_ref {
    uint64_t task, id;
} quota_kid;

#define QUOTA_SLOT 64u /* objects made to spend the quota, from here on (the slot before: for
                       * the thread the quota can't pay for) */
#define QUOTA_LEAF 128u /* the kernel's JOIST_CNODE_LEAF: slots a leaf */

/* MMC_C_QUOTA, in a child mm made: endpoints made until its quota is spent,
 * and a leaf for them at each leaf's end (as many objects in all as
 * MM_CHILD_QUOTA, nothing else being paid for); then a CLONE,
 * whose child's thread the quota can't pay for, cancelled, and mm must
 * have destroyed that child; then the endpoints and leaves deleted. */
static uint64_t quota_spent(void)
{
    uint64_t s = QUOTA_SLOT;
    uint64_t leaves = 1;
    for (;; s++) {
        if (s == leaves * QUOTA_LEAF) {
            if (j_cspace_grow(leaves) != J_OK) {
                break;
            }
            leaves++;
        }
        if (j_obj_create(J_ENDPOINT, s) != J_OK) {
            break;
        }
    }
    uint64_t res = s - QUOTA_SLOT + leaves - 1u;
    if (clone_only() != MM_OK) {
        res = 1001;
    } else if (j_thread_spawn(quota_kid.task, QUOTA_SLOT - 1u, (uint64_t)(uintptr_t)_start,
                              MMC_STACK) != J_E_NOMEM) {
        res = 1002; /* the quota paid for it after all */
    } else if (req(MM_REQ_CLONE_DONE, quota_kid.id, MM_CLONE_CANCEL, 0) != MM_OK) {
        res = 1003;
    } else if (j_task_destroy(quota_kid.task) != J_E_GONE) {
        res = 1004; /* mm didn't destroy it */
    }
    (void)j_cap_delete(quota_kid.task);
    while (s > QUOTA_SLOT) {
        (void)j_cap_delete(--s);
    }
    while (leaves > 1u) {
        (void)j_cspace_shrink(--leaves);
    }
    return res;
}

/* MMC_CHILD: do what the parent posts, until told to exit. */
static void child(struct work *w)
{
    uint64_t seen = 0;
    for (;;) {
        while (MMC_W(w, MMC_SEQ) == seen) {
            (void)j_yield();
        }
        seen = MMC_W(w, MMC_SEQ);
        uint64_t a0 = MMC_W(w, MMC_A0);
        uint64_t a1 = MMC_W(w, MMC_A1);
        uint64_t a2 = MMC_W(w, MMC_A2);
        uint64_t res = 0;
        switch (MMC_W(w, MMC_CMD)) {
        case MMC_C_EXIT:
            MMC_W(w, MMC_ACK) = seen;
            return;
        case MMC_C_FILL:
            fill(a0, a1, a2);
            break;
        case MMC_C_CHECK:
            res = check(a0, a1, a2);
            break;
        case MMC_C_ACCEPT:
            res = req(MM_REQ_SHARE_ACCEPT, a0, a1, a2);
            break;
        case MMC_C_READ:
            res = page(a0)[a1];
            break;
        case MMC_C_POKE:
            page(a0)[a1] = a2;
            break;
        case MMC_C_UNMAP:
            res = req(MM_REQ_UNMAP, a0, a1, 0);
            break;
        case MMC_C_DONE:
            res = req(MM_REQ_CLONE_DONE, a0, a1, 0);
            break;
        case MMC_C_QUOTA:
            res = quota_spent();
            break;
        case MMC_C_ID:
            if (req2(MM_REQ_ID, 0, 0, 0, &res) != MM_OK) {
                res = 0;
            }
            break;
        case MMC_C_PEEK:
            res = *(volatile uint64_t *)(uintptr_t)a0;
            break;
        case MMC_C_RMAP:
            res = j_region_map(MMC_REGION_SLOT, a0, a1, 1, a2, 0);
            break;
#ifdef MMC_FILES
        case MMC_C_STORE:
            *(volatile uint64_t *)(uintptr_t)a0 = a1;
            break;
        case MMC_C_SYNC:
            res = req(MM_REQ_SYNC, a0, a1, 0);
            break;
        case MMC_C_PROTECT:
            res = req(MM_REQ_PROTECT, a0, a1, a2);
            break;
#endif
        case MMC_C_BREQ:
            (void)j_ipc_buffer(bt_buf);
            res = bt_req(MMC_BUILDER_SLOT, a0, a1, a2, 0, a0 == MM_REQ_PAGE ? J_WORDS_SET(J_MSG_WORDS) : 0);
            break;
#ifdef MMC_FILES
        case MMC_C_BFILE:
            res = bt_req(MMC_BUILDER_SLOT, MM_REQ_MAP_FILE, a0, MM_MAP_FILE_ARG(1, MM_X), 0,
                         J_CAPS1(FF_BIG_SLOT, J_R_SEND));
            break;
#endif
        default:
            res = 0xbad;
            break;
        }
        MMC_W(w, MMC_RES) = res;
        MMC_W(w, MMC_ACK) = seen;
    }
}

struct kid {
    uint64_t task, thread, id, seq;
    struct work *w;
};
static struct kid kids[MMC_KIDS];
static unsigned nkids;

/* Post a command to child k and wait for its result. */
static uint64_t cmd(struct kid *k, uint64_t c, uint64_t a0, uint64_t a1, uint64_t a2)
{
    MMC_W(k->w, MMC_A0) = a0;
    MMC_W(k->w, MMC_A1) = a1;
    MMC_W(k->w, MMC_A2) = a2;
    MMC_W(k->w, MMC_CMD) = c;
    MMC_W(k->w, MMC_SEQ) = ++k->seq;
    while (MMC_W(k->w, MMC_ACK) != k->seq) {
        (void)j_yield();
    }
    return MMC_W(k->w, MMC_RES);
}

/* CLONE alone: a child with this task's memory, in kids[nkids] (its task
 * capability and id), but no thread. mm's result. */
static uint64_t clone_only(void)
{
    struct kid *k = &kids[nkids];
    k->task = MMC_KID_SLOT + nkids;
    k->thread = MMC_KID_THREAD + nkids;
    k->seq = 0;
    if (j_recv_slots(k->task, J_SLOT_NONE, 1) != J_OK) {
        return 0xfe;
    }
    struct j_msg m = {.r = {MM_REQ_CLONE, 0, 0, 0}};
    if (j_call(MM_SLOT, &m, J_FOREVER) != J_OK) {
        return 0xff;
    }
    if (m.r[0] != MM_OK) {
        return m.r[0];
    }
    if (J_CAPS_COUNT(m.caps) != 1 || J_CAPS_SLOT(m.caps, 0) != k->task) {
        return 0xfd; /* the child's capability didn't arrive */
    }
    k->id = m.r[1];
    quota_kid.task = k->task;
    quota_kid.id = k->id;
    nkids++;
    return MM_OK;
}

/* A child in `role`, running (work.h): 0, or what went wrong. */
static uint64_t fork_kid(uint64_t role)
{
    if (nkids == MMC_KIDS || clone_only() != MM_OK) {
        return 1;
    }
    struct kid *k = &kids[nkids - 1u];
    /* Its capabilities. The batch skips MM_SLOT: mm gives it without GRANT,
     * and the child has its own (0023's correction). A stop there, which
     * only a copy with GRANT would make, goes on after it: kept, though no
     * path reaches it now. */
    uint64_t first = 0;
    while (first < MMC_COPY_END) {
        uint64_t done;
        uint64_t skipped;
        uint64_t e = j_cap_copy_batch(k->task, first, MMC_COPY_END - first, J_R_ALL, 0, &done,
                                      &skipped);
        if (e == J_E_OCCUPIED && first + done == MM_SLOT) {
            first += done + 1u;
        } else if (e == J_OK) {
            first += done;
        } else {
            return 2;
        }
    }
    if (j_thread_spawn(k->task, k->thread, (uint64_t)(uintptr_t)_start, MMC_STACK) != J_OK) {
        return 3;
    }
    struct j_msg m = {.r = {MMC_RQ_START, role, nkids - 1u, 0},
                      .caps = 2u | (uint64_t)k->task << 2 | (uint64_t)J_R_ALL << 18 |
                              (uint64_t)k->thread << 22 | (uint64_t)J_R_ALL << 38};
    if (j_call(MMC_ROOT_SLOT, &m, J_FOREVER) != J_OK || m.r[0] != 0) {
        return 4;
    }
    /* It runs: the fork is done, and the child no longer goes with us. */
    if (req(MM_REQ_CLONE_DONE, k->id, MM_CLONE_KEEP, 0) != MM_OK) {
        return 5;
    }
    k->w = (struct work *)(uintptr_t)MMC_KID_VA(nkids - 1u);
    return 0;
}

/* Wait for the root to look (it sets aux to `mark` plus one). */
static void pause_for_root(struct work *w, uint64_t mark)
{
    w->aux = mark;
    while (w->aux == mark) {
        (void)j_yield();
    }
}

/* Destroy child k, finish its destruction, and have mm collect it. */
static uint64_t kill_kid(struct kid *k)
{
    if (j_task_destroy(k->task) != J_OK) {
        return 1;
    }
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        if (j_continue(0, &more) != J_OK) {
            return 2;
        }
    }
    (void)j_cap_delete(k->task);
    (void)j_cap_delete(k->thread);
    uint64_t id;
    return req2(MM_REQ_ID, 0, 0, 0, &id) == MM_OK ? 0 : 3;
}

/* Its exit, waited for, then its destruction. */
static uint64_t end_kid(struct kid *k)
{
    (void)cmd(k, MMC_C_EXIT, 0, 0, 0);
    while (k->w->count != 2) {
        (void)j_yield();
    }
    return kill_kid(k);
}

#define FORK_PAGES 16u

/* MMC_FORK: parent and child write the same pages, each its own pattern,
 * and see only their own; the pages neither wrote are the old pattern in
 * both. Then the child goes and mm forgets it. */
static uint64_t fork_test(struct work *w)
{
    uint64_t va = MMC_VA / J_PAGE;
    if (req(MM_REQ_MAP_ANON, va, FORK_PAGES, MM_W) != MM_OK) {
        return 1;
    }
    fill(0, FORK_PAGES, 1);
    if (fork_kid(MMC_CHILD) != 0) {
        return 2;
    }
    struct kid *k = &kids[0];
    if (cmd(k, MMC_C_CHECK, 0, FORK_PAGES, 1) != 0) {
        return 3; /* the child doesn't see what was there at the clone */
    }
    /* Pages 0-3 written by the parent first, 4-7 by the child first; each
     * looks straight after the other wrote. */
    fill(0, 4, 2);
    if (cmd(k, MMC_C_CHECK, 0, 4, 1) != 0) {
        return 8; /* the child sees the parent's writes */
    }
    (void)cmd(k, MMC_C_FILL, 0, 8, 3);
    if (check(4, 4, 1) != 0) {
        return 9; /* the parent sees the child's */
    }
    fill(4, 4, 2);
    if (check(0, 8, 2) != 0 || check(8, FORK_PAGES - 8u, 1) != 0) {
        return 4;
    }
    if (cmd(k, MMC_C_CHECK, 0, 8, 3) != 0 || cmd(k, MMC_C_CHECK, 8, FORK_PAGES - 8u, 1) != 0) {
        return 5;
    }
    pause_for_root(w, 1); /* two tasks, 16 + 8 pages */
    if (end_kid(k) != 0) {
        return 6;
    }
    if (check(0, 8, 2) != 0 || check(8, FORK_PAGES - 8u, 1) != 0) {
        return 7;
    }
    pause_for_root(w, 3); /* one task, 16 pages */
    return 0;
}


/* MMC_CLONE_FULL: clones until mm's table pages are spent, each refused
 * one undone (no task left over); and a clone refused part way, the
 * child's tables too few for this task's pages. */
static uint64_t full_test(struct work *w)
{
    uint64_t va = MMC_VA / J_PAGE;
    if (req(MM_REQ_MAP_ANON, va, 4, MM_W) != MM_OK) {
        return 1;
    }
    fill(0, 4, 1);
    uint64_t e;
    while ((e = clone_only()) == MM_OK) {
        if (nkids == MMC_KIDS) {
            return 2; /* never refused */
        }
    }
    if (e != MM_E_NOMEM) {
        return 3;
    }
    MMC_W(w, MMC_RES) = nkids;
    pause_for_root(w, 1); /* 1 + nkids tasks */
    if (clone_only() != MM_E_NOMEM) {
        return 4;
    }
    while (nkids > 0) {
        if (kill_kid(&kids[--nkids]) != 0) {
            return 5;
        }
    }
    if (clone_only() != MM_OK || kill_kid(&kids[--nkids]) != 0) {
        return 6; /* not given back */
    }
    /* One page in each of several tables' spans: the child's lent pages
     * can't hold their tables, and mm_clone fails part way. */
    for (uint64_t i = 1; i <= MMC_FULL_REGIONS; i++) {
        if (req(MM_REQ_MAP_ANON, va + i * MM_SPAN, 1, MM_W) != MM_OK) {
            return 7;
        }
        page(i * MM_SPAN)[0] = i;
    }
    if (clone_only() != MM_E_KERNEL) {
        return 8;
    }
    pause_for_root(w, 3); /* one task, 4 + MMC_FULL_REGIONS pages */
    for (uint64_t i = 1; i <= MMC_FULL_REGIONS; i++) {
        if (page(i * MM_SPAN)[0] != i) {
            return 9;
        }
        page(i * MM_SPAN)[0] = i + 1u; /* writable again (made read-only for the clone) */
        if (req(MM_REQ_UNMAP, va + i * MM_SPAN, 1, 0) != MM_OK) {
            return 10;
        }
    }
    if (clone_only() != MM_OK || kill_kid(&kids[--nkids]) != 0) {
        return 11;
    }
    return check(0, 4, 1) == 0 ? 0 : 12;
}

/* MMC_GUARD (0024): its pages made of no access and accessible again hold
 * what they held; a guard below them can't be mapped over; then it
 * touches the guard, and mm ends the thread. */
static uint64_t guard(struct work *w)
{
    uint64_t va = MMC_VA / J_PAGE;
    if (req(MM_REQ_MAP_ANON, va + 1u, 4, MM_W) != MM_OK) {
        return 1;
    }
    for (uint64_t i = 1; i <= 4; i++) {
        page(i)[0] = val(i, 0);
    }
    if (req(MM_REQ_PROTECT, va + 2u, 2, MM_NONE) != MM_OK ||
        req(MM_REQ_PROTECT, va + 2u, 2, MM_W) != MM_OK) {
        return 2;
    }
    for (uint64_t i = 1; i <= 4; i++) {
        if (page(i)[0] != val(i, 0)) {
            return 3; /* lost while of no access */
        }
    }
    page(3)[1] = 5; /* and writable again */
    if (req(MM_REQ_MAP_ANON, va, 1, MM_NONE) != MM_OK) {
        return 4;
    }
    if (req(MM_REQ_MAP_ANON, va, 1, MM_W) != MM_E_STATE) {
        return 5; /* mapped over the guard */
    }
    if (req(MM_REQ_MAP_ANON, va + 8u, 1, MM_NONE | MM_W) != MM_E_RANGE) {
        return 6;
    }
    w->aux = 1;
    w->arg = page(0)[0]; /* the guard: mm ends the thread */
    return 7;
}

/* MMC_PASSED (0027): accesses mm passes on, each to the task's exception
 * handler (the root's), which resumes the thread past the access with
 * RAX = MMC_PASS_RAX(n); between them, faults mm serves as ever. */
static uint64_t passed(struct work *w)
{
    uint64_t va = MMC_VA / J_PAGE;
    if (req(MM_REQ_MAP_ANON, va, 2, 0) != MM_OK || req(MM_REQ_MAP_ANON, va + 4u, 1, MM_NONE) != MM_OK ||
        req(MM_REQ_MAP_ANON, va + 8u, 1, MM_W) != MM_OK) {
        return 1;
    }
    MMC_W(w, MMC_P_LOAD_AT) = (uint64_t)(uintptr_t)mmc_load_at;
    MMC_W(w, MMC_P_STORE_AT) = (uint64_t)(uintptr_t)mmc_store_at;
    pause_for_root(w, 1); /* the root names its handler */
    if (mmc_load(MMC_VA + 16u * J_PAGE) != MMC_PASS_RAX(1)) {
        return 2; /* outside every region: SEGV_MAPERR */
    }
    if (mmc_load(MMC_VA) != 0) {
        return 3; /* a read where it may: mm's, demand-zero */
    }
    if (mmc_store(MMC_VA, 7) != MMC_PASS_RAX(2) || page(0)[0] != 0) {
        return 4; /* a write where it may only read: SEGV_ACCERR */
    }
    if (mmc_load(MMC_VA + 4u * J_PAGE) != MMC_PASS_RAX(3)) {
        return 5; /* a guard: SEGV_ACCERR */
    }
    if (mmc_store(MMC_VA + 8u * J_PAGE, 9) != 0 || page(8)[0] != 9) {
        return 6; /* a write where it may: mm's, demand-zero */
    }
    MMC_W(w, MMC_P_N) = 3;
    return 0;
}

/* MMC_QUOTA: a running child spends its quota and then forks (MMC_C_QUOTA);
 * mm must serve the two of them only. */
static uint64_t quota_test(struct work *w)
{
    if (req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, 4, MM_W) != MM_OK) {
        return 1;
    }
    fill(0, 4, 1);
    if (fork_kid(MMC_CHILD) != 0) {
        return 2;
    }
    struct kid *k = &kids[nkids - 1u];
    MMC_W(w, MMC_RES) = cmd(k, MMC_C_QUOTA, 0, 0, 0);
    pause_for_root(w, 1); /* two tasks: the cancelled child is gone */
    if (cmd(k, MMC_C_CHECK, 0, 4, 1) != 0) {
        return 3; /* the child is still served */
    }
    return end_kid(k) == 0 ? 0 : 4;
}

#define ORPHAN_PAGES 8u

/* MMC_ORPHAN: a fork cancelled, and confirmations refused (another task's
 * id, a stale one, twice, or by a child for its sibling); a pending child
 * destroyed by this task; then a child confirmed and one not, and this
 * task exits without a word: the root destroys it, and mm must destroy the
 * child still pending with it, and only that one. */
static uint64_t orphan_test(struct work *w)
{
    uint64_t me;
    if (req2(MM_REQ_ID, 0, 0, 0, &me) != MM_OK) {
        return 1;
    }
    if (req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, ORPHAN_PAGES, MM_W) != MM_OK) {
        return 2;
    }
    fill(0, ORPHAN_PAGES, 1);
    if (clone_only() != MM_OK) {
        return 3;
    }
    struct kid *a = &kids[nkids - 1u];
    if (req(MM_REQ_CLONE_DONE, me, MM_CLONE_KEEP, 0) != MM_E_STATE) {
        return 4; /* not a child of this task's */
    }
    if (req(MM_REQ_CLONE_DONE, MM_ID(MM_ID_TASK(a->id), MM_ID_GEN(a->id) + 1u), MM_CLONE_KEEP,
            0) != MM_E_STATE) {
        return 5; /* not a's generation */
    }
    if (req(MM_REQ_CLONE_DONE, a->id, 2, 0) != MM_E_RANGE) {
        return 6; /* neither keep nor cancel */
    }
    if (req(MM_REQ_CLONE_DONE, a->id, MM_CLONE_CANCEL, 0) != MM_OK) {
        return 7;
    }
    if (j_task_destroy(a->task) != J_E_GONE) {
        return 8; /* mm didn't destroy it */
    }
    if (req(MM_REQ_CLONE_DONE, a->id, MM_CLONE_CANCEL, 0) != MM_E_STATE) {
        return 9; /* gone already */
    }
    (void)j_cap_delete(a->task);
    nkids--;
    /* A pending child destroyed by this task itself: its index is free for
     * the next task mm takes, which must not be taken for this one's. */
    if (clone_only() != MM_OK || kill_kid(&kids[--nkids]) != 0) {
        return 10;
    }
    pause_for_root(w, 1); /* one task, 8 pages; the root adopts another */
    if (fork_kid(MMC_CHILD) != 0) {
        return 11;
    }
    struct kid *b = &kids[nkids - 1u];
    if (req(MM_REQ_CLONE_DONE, b->id, MM_CLONE_KEEP, 0) != MM_E_STATE) {
        return 12; /* confirmed already */
    }
    if (clone_only() != MM_OK) {
        return 13;
    }
    if (cmd(b, MMC_C_DONE, kids[nkids - 1u].id, MM_CLONE_KEEP, 0) != MM_E_STATE) {
        return 14; /* b confirmed its sibling: only the parent may */
    }
    pause_for_root(w, 3); /* three tasks, still 8 pages */
    return 0;
}

/* ---- an empty child and its builder (Phase 7 step 7) ---- */

/* MM_REQ_TASK_NEW: the child's task and builder in MMC_NEW_SLOT and
 * MMC_BUILDER_SLOT, its id in *id: mm's result, or 0x200 if a capability
 * didn't come as it should. */
static uint64_t task_new(uint64_t *id)
{
    if (j_recv_slots(MMC_NEW_SLOT, MMC_BUILDER_SLOT, 2) != J_OK) {
        return 0x201;
    }
    struct j_msg m = {.r = {MM_REQ_TASK_NEW, 0, 0, 0}};
    if (j_call(MM_SLOT, &m, J_FOREVER) != J_OK) {
        return 0x202;
    }
    *id = m.r[1];
    if (m.r[0] != MM_OK) {
        return J_CAPS_COUNT(m.caps) != 0 ? 0x203 : m.r[0];
    }
    return J_CAPS_COUNT(m.caps) != 2 || J_CAPS_SLOT(m.caps, 0) != MMC_NEW_SLOT ||
                   J_CAPS_SLOT(m.caps, 1) != MMC_BUILDER_SLOT
               ? 0x204
               : MM_OK;
}

/* MM_REQ_CLONE_DONE; what KEEP returned in *entry and *sp. */
static uint64_t clone_done(uint64_t id, uint64_t how, uint64_t *entry, uint64_t *sp)
{
    struct j_msg m = {.r = {MM_REQ_CLONE_DONE, id, how, 0}};
    uint64_t e = j_call(MM_SLOT, &m, J_FOREVER);
    *entry = m.r[1];
    *sp = m.r[2];
    return e != J_OK ? 0x100u + e : m.r[0];
}

/* The child in MMC_NEW_SLOT gone, and mm told. */
static uint64_t new_gone(void)
{
    (void)j_task_destroy(MMC_NEW_SLOT);
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        (void)j_continue(0, &more);
    }
    (void)j_cap_delete(MMC_NEW_SLOT);
    uint64_t id;
    return req2(MM_REQ_ID, 0, 0, 0, &id);
}

#define BT_TAG 0x6275696c64ull

/* MMC_HOLDER (work.h): a pending task holding another server's capability,
 * as an exec's new task holds its process's ports until it is started. */
static uint64_t holder(struct work *w)
{
    uint64_t id;
    while (w->aux != 1) { /* the root gives the capability first */
        (void)j_yield();
    }
    if (task_new(&id) != MM_OK) {
        return 1;
    }
    if (j_cap_give(MMC_NEW_SLOT, MMC_HOLD_SLOT, MMC_HOLD_SLOT, J_R_SEND) != J_OK) {
        return 2;
    }
    pause_for_root(w, 2); /* killed here */
    return 3;
}

/* MMC_KILLLOOP (work.h). Nothing is asked of mm for a death: the next
 * clone is the next message. */
static uint64_t killloop(struct work *w)
{
    for (;;) {
        uint64_t r = clone_only();
        if (r == MM_E_NOMEM) {
            (void)j_yield(); /* its tree's ceiling: a child's end not yet swept */
            continue;
        }
        if (r != MM_OK) {
            return 1;
        }
        struct kid *k = &kids[--nkids];
        if (j_task_destroy(k->task) != J_OK || j_cap_delete(k->task) != J_OK) {
            return 2;
        }
        MMC_W(w, MMC_RES) = MMC_W(w, MMC_RES) + 1u;
    }
}

/* MMC_PROGRESS and, with no use of mm, MMC_SPINNER (work.h). */
static uint64_t progress(struct work *w, int mm)
{
    for (;;) {
        if (mm && req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, 1, MM_W) != MM_OK) {
            return 1;
        }
        if (mm) {
            page(0)[0] = 1;
        }
        if (mm && req(MM_REQ_UNMAP, MMC_VA / J_PAGE, 1, 0) != MM_OK) {
            return 2;
        }
        for (volatile uint64_t i = 0; i < MMC_SPIN; i = i + 1u) {
        }
        MMC_W(w, MMC_RES) = MMC_W(w, MMC_RES) + 1u;
    }
}

/* MMC_BUILD (work.h): 0, or the step that failed. */
static uint64_t build_test(struct work *w)
{
    uint64_t id, entry, sp, r;
    /* Pages asked for and never touched: an IPC buffer the kernel can't read. */
    if (req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, 1, MM_W) != MM_OK) {
        return 1;
    }
    /* Built from pages, refusals between, kept, run. */
    if ((r = task_new(&id)) != MM_OK) {
        return 1000u + r;
    }
    if (clone_done(id, MM_CLONE_KEEP, &entry, &sp) != MM_E_STATE) {
        return 2; /* not built: not kept */
    }
    if ((r = bt_build(MMC_BUILDER_SLOT, BT_TAG, 0)) != 0) {
        return 10u + r;
    }
    if ((r = bt_refusals(MMC_BUILDER_SLOT, (void *)(uintptr_t)MMC_VA)) != 0) {
        return 2000u + r;
    }
    if (clone_done(id, MM_CLONE_KEEP, &entry, &sp) != MM_E_STATE) {
        return 3;
    }
    /* On the task's own capability to mm, what is only a builder's. */
    if (bt_page(MM_SLOT, MMC_VA / J_PAGE + 8u, MM_W) != MM_E_STATE || req(MM_REQ_BUILT, BT_ENTRY, BT_SP, 0) != MM_E_STATE) {
        return 4;
    }
    if (bt_req(MMC_BUILDER_SLOT, MM_REQ_BUILT, BT_ENTRY, BT_SP, 0, 0) != MM_OK || !bt_dead(MMC_BUILDER_SLOT)) {
        return 5;
    }
    if (clone_done(id, MM_CLONE_KEEP, &entry, &sp) != MM_OK || entry != BT_ENTRY || sp != BT_SP ||
        !bt_dead(MMC_BUILDER_SLOT) || clone_done(id, MM_CLONE_KEEP, &entry, &sp) != MM_E_STATE) {
        return 6;
    }
    if ((r = bt_run(MMC_NEW_SLOT, MMC_BT_SLOT, BT_ENTRY, BT_SP, BT_TAG)) != 0) {
        return 20u + r;
    }
    if (j_cap_derive(MMC_BUILDER_SLOT, MMC_OLD_SLOT, J_R_SEND) != J_OK || j_cap_delete(MMC_BUILDER_SLOT) != J_OK ||
        new_gone() != MM_OK) {
        return 7;
    }
    /* Cancelled part built; the next has its index, and the old builder
     * acts on neither. */
    uint64_t id2, id3;
    if (task_new(&id2) != MM_OK || MM_ID_TASK(id2) != MM_ID_TASK(id) || !bt_dead(MMC_OLD_SLOT) ||
        bt_build(MMC_BUILDER_SLOT, BT_TAG, 0) != 0) {
        return 30;
    }
    if (clone_done(id2, MM_CLONE_CANCEL, &entry, &sp) != MM_OK || entry != 0 || sp != 0 ||
        j_task_destroy(MMC_NEW_SLOT) != J_E_GONE || !bt_dead(MMC_BUILDER_SLOT) || j_cap_delete(MMC_NEW_SLOT) != J_OK ||
        j_cap_delete(MMC_OLD_SLOT) != J_OK || j_cap_derive(MMC_BUILDER_SLOT, MMC_OLD_SLOT, J_R_SEND) != J_OK ||
        j_cap_delete(MMC_BUILDER_SLOT) != J_OK) {
        return 31;
    }
    if (task_new(&id3) != MM_OK || MM_ID_TASK(id3) != MM_ID_TASK(id2) || !bt_dead(MMC_OLD_SLOT) ||
        bt_page(MMC_BUILDER_SLOT, BT_DATA, MM_W) != MM_OK) {
        return 32;
    }
    /* Killed by this task while pending: its builder goes with it. */
    if (new_gone() != MM_OK || !bt_dead(MMC_BUILDER_SLOT) || clone_done(id3, MM_CLONE_CANCEL, &entry, &sp) != MM_E_STATE ||
        j_cap_delete(MMC_BUILDER_SLOT) != J_OK) {
        return 33;
    }
    /* One receive slot: the builder is lost, the child cancelled by its id. */
    if (j_recv_slots(MMC_NEW_SLOT, J_SLOT_NONE, 1) != J_OK) {
        return 34;
    }
    struct j_msg m = {.r = {MM_REQ_TASK_NEW, 0, 0, 0}};
    if (j_call(MM_SLOT, &m, J_FOREVER) != J_OK || m.r[0] != MM_OK ||
        clone_done(m.r[1], MM_CLONE_CANCEL, &entry, &sp) != MM_OK) {
        return 35;
    }
    (void)j_cap_delete(MMC_NEW_SLOT);
    /* A child forked, holding the builder of one still pending when this
     * task goes (the root's to look at). */
    if (fork_kid(MMC_CHILD) != 0 || task_new(&id) != MM_OK || bt_page(MMC_BUILDER_SLOT, BT_DATA, MM_W) != MM_OK ||
        j_cap_give(kids[0].task, MMC_BUILDER_SLOT, MMC_BUILDER_SLOT, J_R_SEND) != J_OK) {
        return 36;
    }
    if (cmd(&kids[0], MMC_C_BREQ, MM_REQ_PAGE, BT_DATA + 1u, MM_W) != MM_OK) {
        return 38; /* whoever holds it may build */
    }
    pause_for_root(w, 1);
    return 0;
}

#define SH_VA   (MMC_VA / J_PAGE + 64u)  /* this task's pages to share */
#define SH_AT   (MMC_VA / J_PAGE + 128u) /* where the first child takes them */
#define SH2_VA  (MMC_VA / J_PAGE + 96u)  /* pages shared with the last child */
#define SH2_AT  (MMC_VA / J_PAGE + 160u)
#define SH_N    4u

/* MMC_SHARE: SHARE refused without the target's consent, with another
 * count, or to a stale id (the target destroyed, its index used again);
 * then shared both ways, and kept shared in a later child. */
static uint64_t share_test(struct work *w)
{
    uint64_t me;
    if (req2(MM_REQ_ID, 0, 0, 0, &me) != MM_OK || me == 0) {
        return 1;
    }
    if (req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, 8, MM_W) != MM_OK) {
        return 2;
    }
    fill(0, 8, 1);
    if (fork_kid(MMC_CHILD) != 0) {
        return 3;
    }
    struct kid *a = &kids[0];
    if (cmd(a, MMC_C_ID, 0, 0, 0) != a->id) {
        return 4; /* the child's id isn't what CLONE said */
    }
    /* Pages of this task's own, made after the clone (so a has none). */
    if (req(MM_REQ_MAP_ANON, SH_VA, SH_N, MM_W) != MM_OK) {
        return 5;
    }
    fill(64, SH_N, 4);
    if (req(MM_REQ_SHARE, SH_VA, SH_N, a->id) != MM_E_STATE) {
        return 6; /* a hasn't accepted */
    }
    if (cmd(a, MMC_C_ACCEPT, me, SH_AT, SH_N) != MM_OK) {
        return 7;
    }
    if (req(MM_REQ_SHARE, SH_VA, SH_N - 1u, a->id) != MM_E_STATE) {
        return 8; /* not the count a accepted */
    }
    if (req(MM_REQ_SHARE, SH_VA, SH_N, MM_ID(MM_ID_TASK(a->id), MM_ID_GEN(a->id) + 1u)) !=
        MM_E_STATE) {
        return 9; /* not a's generation */
    }
    if (req(MM_REQ_SHARE, SH_VA, SH_N, a->id) != MM_OK) {
        return 10;
    }
    if (req(MM_REQ_SHARE, SH_VA, SH_N, a->id) != MM_E_STATE) {
        return 11; /* the acceptance is used up */
    }
    /* Shared both ways (at other addresses in a): a sees what is there,
     * writes, and this task sees it; and the other way. */
    for (uint64_t i = 0; i < SH_N; i++) {
        if (cmd(a, MMC_C_READ, 128 + i, 0, 0) != tagged(4, 64 + i, 0)) {
            return 12;
        }
    }
    (void)cmd(a, MMC_C_POKE, 128, 0, 0x5a5a);
    if (page(64)[0] != 0x5a5a) {
        return 13;
    }
    page(65)[0] = 0x6b6b;
    if (cmd(a, MMC_C_READ, 129, 0, 0) != 0x6b6b) {
        return 14;
    }
    /* A later child: the shared pages are shared with it too (at the same
     * addresses), the private ones are its copy. */
    if (fork_kid(MMC_CHILD) != 0) {
        return 15;
    }
    struct kid *b = &kids[1];
    if (cmd(b, MMC_C_CHECK, 0, 8, 1) != 0 || cmd(b, MMC_C_READ, 64, 0, 0) != 0x5a5a ||
        cmd(b, MMC_C_READ, 65, 0, 0) != 0x6b6b || cmd(b, MMC_C_CHECK, 66, 2, 4) != 0) {
        return 16;
    }
    (void)cmd(b, MMC_C_POKE, 66, 0, 0x7c7c); /* shared: seen here and by a */
    (void)cmd(b, MMC_C_FILL, 0, 1, 7);       /* private: b's own */
    if (page(66)[0] != 0x7c7c || cmd(a, MMC_C_READ, 130, 0, 0) != 0x7c7c || check(0, 8, 1) != 0) {
        return 17;
    }
    if (cmd(a, MMC_C_CHECK, 0, 1, 1) != 0 || cmd(b, MMC_C_CHECK, 0, 1, 7) != 0) {
        return 18; /* a private page saw another's write */
    }
    page(67)[0] = 0x8d8d;
    if (cmd(b, MMC_C_READ, 67, 0, 0) != 0x8d8d || cmd(a, MMC_C_READ, 131, 0, 0) != 0x8d8d) {
        return 19;
    }
    pause_for_root(w, 1); /* three tasks */
    /* A stale id: c destroyed, d made with its index. */
    if (fork_kid(MMC_CHILD) != 0) {
        return 20;
    }
    struct kid *c = &kids[2];
    uint64_t cid = c->id;
    if (end_kid(c) != 0) {
        return 21;
    }
    if (fork_kid(MMC_CHILD) != 0) {
        return 22;
    }
    struct kid *d = &kids[3];
    if (MM_ID_TASK(d->id) != MM_ID_TASK(cid) || d->id == cid) {
        return 23; /* (the test needs the index used again) */
    }
    if (req(MM_REQ_MAP_ANON, SH2_VA, SH_N, MM_W) != MM_OK) {
        return 24;
    }
    fill(96, SH_N, 9);
    if (cmd(d, MMC_C_ACCEPT, me, SH2_AT, SH_N) != MM_OK) {
        return 25;
    }
    if (req(MM_REQ_SHARE, SH2_VA, SH_N, cid) != MM_E_STATE) {
        return 26; /* c's id, though d accepted */
    }
    if (req(MM_REQ_SHARE, SH2_VA, SH_N, d->id) != MM_OK) {
        return 27;
    }
    for (uint64_t i = 0; i < SH_N; i++) {
        if (cmd(d, MMC_C_READ, 160 + i, 0, 0) != tagged(9, 96 + i, 0)) {
            return 28;
        }
    }
    /* Used up: with the place free again, the same SHARE is refused. */
    if (cmd(d, MMC_C_UNMAP, SH2_AT, SH_N, 0) != MM_OK ||
        req(MM_REQ_SHARE, SH2_VA, SH_N, d->id) != MM_E_STATE) {
        return 31;
    }
    if (end_kid(a) != 0 || end_kid(b) != 0 || end_kid(d) != 0) {
        return 29;
    }
    /* Still shared pages, with nobody now: still this task's. */
    if (page(64)[0] != 0x5a5a || page(65)[0] != 0x6b6b || page(66)[0] != 0x7c7c ||
        page(67)[0] != 0x8d8d || check(96, SH_N, 9) != 0 || check(0, 8, 1) != 0) {
        return 30;
    }
    pause_for_root(w, 3); /* one task */
    return 0;
}

/* ---- the benchmark (MMC_BENCH) ---- */

#define BENCH_N 240u
#define BENCH_SHARE 64u /* SHARE's pages */
static uint64_t smp[BENCH_N];

/* The median and the fastest of n samples, into result k. */
static void bench_put(struct work *w, unsigned k, unsigned n)
{
    for (unsigned i = 1; i < n; i++) { /* insertion sort: n is small */
        uint64_t x = smp[i];
        unsigned j = i;
        for (; j > 0 && smp[j - 1u] > x; j--) {
            smp[j] = smp[j - 1u];
        }
        smp[j] = x;
    }
    MMC_W(w, MMC_B + 2u * k) = n != 0 ? smp[n / 2u] : 0;
    MMC_W(w, MMC_B + 2u * k + 1u) = n != 0 ? smp[0] : 0;
}

/* A write to page i of MMC_VA, timed. */
static uint64_t touch_w(uint64_t i)
{
    uint64_t t0 = work_tsc();
    page(i)[0] = i + 1u;
    return work_tsc() - t0;
}

static volatile uint64_t *rpage(uint64_t i);

/* A malloc-like churn (0008, 0030): map n pages, write each, unmap them,
 * timed as one, for each size; by this task's own region calls on pages
 * of an extent it already has, and by MM_REQ_MAP_ANON, a fault a page, and
 * MM_REQ_UNMAP. First with nothing else in the page table, so that each
 * unmap frees the emptied table (the kernel's prune) and each map builds
 * it again; then with a page kept mapped at the table's first entry (as an
 * arena's header would be) and the churn above it. */
static uint64_t churn(struct work *w)
{
    static const uint64_t sizes[] = {MMC_CHURN_SIZES};
    const unsigned nsizes = sizeof sizes / sizeof sizes[0];
    const uint64_t big = sizes[nsizes - 1u];
    const uint64_t s = MMC_REGION_SLOT;
    const uint64_t lo = MMC_REGION_VA / J_PAGE;
    const uint64_t va = MMC_VA / J_PAGE;
    uint64_t x;
    if (req(MM_REQ_REGION_NEW, lo, 1u | (uint64_t)MM_W << 8, s) != MM_OK ||
        req2(MM_REQ_REGION_GROW, s, big + 1u, 0, &x) != MM_OK) {
        return 21;
    }
    for (uint64_t kept = 0; kept < 2u; kept++) {
        /* The kept page: the extent's last, and an anonymous one, touched. */
        if (kept && (j_region_map(s, x, big, 1, lo, J_MAP_W) != J_OK ||
                     req(MM_REQ_MAP_ANON, va, 1, MM_W) != MM_OK)) {
            return 22;
        }
        if (kept) {
            rpage(0)[0] = 1;
            page(0)[0] = 1;
        }
        unsigned res = MMC_B_CHURN + (unsigned)kept * 2u * nsizes;
        for (unsigned k = 0; k < nsizes; k++) {
            uint64_t n = sizes[k];
            for (unsigned i = 0; i < BENCH_N / 4u; i++) {
                uint64_t t0 = work_tsc();
                uint64_t e = j_region_map(s, x, 0, n, lo + kept, J_MAP_W);
                for (uint64_t p = kept; p < n + kept; p++) {
                    rpage(p)[0] = p + i;
                }
                e |= j_region_unmap(s, lo + kept, n);
                smp[i] = work_tsc() - t0;
                if (e != J_OK) {
                    return 23;
                }
            }
            bench_put(w, res + k, BENCH_N / 4u);
        }
        for (unsigned k = 0; k < nsizes; k++) {
            uint64_t n = sizes[k];
            for (unsigned i = 0; i < BENCH_N / 4u; i++) {
                uint64_t t0 = work_tsc();
                uint64_t e = req(MM_REQ_MAP_ANON, va + kept, n, MM_W);
                for (uint64_t p = kept; p < n + kept; p++) {
                    page(p)[0] = p + i;
                }
                e |= req(MM_REQ_UNMAP, va + kept, n, 0);
                smp[i] = work_tsc() - t0;
                if (e != MM_OK) {
                    return 24;
                }
            }
            bench_put(w, res + nsizes + k, BENCH_N / 4u);
        }
    }
    if (req(MM_REQ_UNMAP, va, 1, 0) != MM_OK || req(MM_REQ_REGION_FREE, s, 0, 0) != MM_OK ||
        j_cap_delete(s) != J_OK) {
        return 25;
    }
    return 0;
}

static uint64_t bench(struct work *w)
{
    uint64_t va = MMC_VA / J_PAGE;
    /* Demand-zero writes, then copies: each page written again while a
     * child (with no thread) holds a reference to it. */
    if (req(MM_REQ_MAP_ANON, va, BENCH_N, MM_W) != MM_OK) {
        return 1;
    }
    for (uint64_t i = 0; i < BENCH_N; i++) {
        smp[i] = touch_w(i);
    }
    bench_put(w, MMC_B_ZERO_W, BENCH_N);
    if (clone_only() != MM_OK) {
        return 2;
    }
    for (uint64_t i = 0; i < BENCH_N; i++) {
        smp[i] = touch_w(i);
    }
    bench_put(w, MMC_B_COPY, BENCH_N);
    if (kill_kid(&kids[--nkids]) != 0 || req(MM_REQ_UNMAP, va, BENCH_N, 0) != MM_OK) {
        return 3;
    }
    /* Upgrades: read-only after a clone, the child gone, the last
     * reference this task's. */
    if (req(MM_REQ_MAP_ANON, va, BENCH_N, MM_W) != MM_OK) {
        return 4;
    }
    for (uint64_t i = 0; i < BENCH_N; i++) {
        page(i)[0] = 1;
    }
    if (clone_only() != MM_OK || kill_kid(&kids[--nkids]) != 0) {
        return 5;
    }
    for (uint64_t i = 0; i < BENCH_N; i++) {
        smp[i] = touch_w(i);
    }
    bench_put(w, MMC_B_UPGRADE, BENCH_N);
    if (req(MM_REQ_UNMAP, va, BENCH_N, 0) != MM_OK) {
        return 6;
    }
    /* Demand-zero reads: each maps MM_AROUND pages, so one every
     * MM_AROUND pages faults, over a table's span mapped afresh each time. */
    unsigned n = 0;
    while (n < BENCH_N) {
        if (req(MM_REQ_MAP_ANON, va, MM_SPAN, MM_W) != MM_OK) {
            return 7;
        }
        for (uint64_t i = 0; i < MM_SPAN && n < BENCH_N; i += MM_AROUND) {
            uint64_t t0 = work_tsc();
            uint64_t v = page(i)[0];
            smp[n++] = work_tsc() - t0;
            if (v != 0) {
                return 8;
            }
        }
        if (req(MM_REQ_UNMAP, va, MM_SPAN, 0) != MM_OK) {
            return 9;
        }
    }
    bench_put(w, MMC_B_ZERO_R, BENCH_N);
    /* A request's round trip (MM_REQ_ID: the least mm does). */
    for (unsigned i = 0; i < BENCH_N; i++) {
        uint64_t id;
        uint64_t t0 = work_tsc();
        uint64_t e = req2(MM_REQ_ID, 0, 0, 0, &id);
        smp[i] = work_tsc() - t0;
        if (e != MM_OK) {
            return 10;
        }
    }
    bench_put(w, MMC_B_REQ, BENCH_N);
    /* protect over a table's span, every page mapped: read-only, then
     * writable again, each a request to mm and one kernel call. */
    if (req(MM_REQ_MAP_ANON, va, MM_SPAN, MM_W) != MM_OK) {
        return 11;
    }
    for (uint64_t i = 0; i < MM_SPAN; i += MM_AROUND) {
        (void)page(i)[0];
    }
    uint64_t ro[BENCH_N / 4u];
    for (unsigned i = 0; i < BENCH_N / 4u; i++) {
        uint64_t t0 = work_tsc();
        uint64_t e = req(MM_REQ_PROTECT, va, MM_SPAN, 0);
        uint64_t t1 = work_tsc();
        e |= req(MM_REQ_PROTECT, va, MM_SPAN, MM_W);
        smp[i] = work_tsc() - t1;
        ro[i] = t1 - t0;
        if (e != MM_OK) {
            return 12;
        }
    }
    bench_put(w, MMC_B_PROT_W, BENCH_N / 4u);
    for (unsigned i = 0; i < BENCH_N / 4u; i++) {
        smp[i] = ro[i];
    }
    bench_put(w, MMC_B_PROT_RO, BENCH_N / 4u);
    if (req(MM_REQ_UNMAP, va, MM_SPAN, 0) != MM_OK) {
        return 13;
    }
    /* Clones of each size up to arg pages, every page mapped (by reads),
     * the child destroyed between. */
    static const uint64_t sizes[] = {MMC_BENCH_SIZES};
    for (unsigned k = 0; k < sizeof sizes / sizeof sizes[0] && sizes[k] <= w->arg; k++) {
        uint64_t cva = MMC_BENCH_VA / J_PAGE;
        if (req(MM_REQ_MAP_ANON, cva, sizes[k], MM_W) != MM_OK) {
            return 14;
        }
        for (uint64_t i = 0; i < sizes[k]; i += MM_AROUND) {
            (void)((volatile uint64_t *)(uintptr_t)((cva + i) * J_PAGE))[0];
        }
        unsigned times = sizes[k] >= 65536u ? 3u : sizes[k] >= 4096u ? 5u : 9u;
        for (unsigned i = 0; i < times; i++) {
            uint64_t t0 = work_tsc();
            uint64_t e = clone_only();
            smp[i] = work_tsc() - t0;
            if (e != MM_OK || kill_kid(&kids[--nkids]) != 0) {
                return 15;
            }
        }
        bench_put(w, MMC_B_CLONE + k, times);
        if (req(MM_REQ_UNMAP, cva, sizes[k], 0) != MM_OK) {
            return 16;
        }
    }
    /* SHARE of BENCH_SHARE pages, none there yet, into a running child
     * that accepted: mm makes each page, maps it here, then into the
     * child. Both sides unmapped between. */
    uint64_t me;
    if (req2(MM_REQ_ID, 0, 0, 0, &me) != MM_OK || fork_kid(MMC_CHILD) != 0) {
        return 17;
    }
    struct kid *a = &kids[nkids - 1u];
    for (unsigned i = 0; i < BENCH_N / 4u; i++) {
        if (req(MM_REQ_MAP_ANON, va, BENCH_SHARE, MM_W) != MM_OK ||
            cmd(a, MMC_C_ACCEPT, me, va + MM_SPAN, BENCH_SHARE) != MM_OK) {
            return 18;
        }
        uint64_t t0 = work_tsc();
        uint64_t e = req(MM_REQ_SHARE, va, BENCH_SHARE, a->id);
        smp[i] = work_tsc() - t0;
        if (e != MM_OK || req(MM_REQ_UNMAP, va, BENCH_SHARE, 0) != MM_OK ||
            cmd(a, MMC_C_UNMAP, va + MM_SPAN, BENCH_SHARE, 0) != MM_OK) {
            return 19;
        }
    }
    bench_put(w, MMC_B_SHARE, BENCH_N / 4u);
    if (end_kid(a) != 0) {
        return 20;
    }
    nkids--;
    return churn(w);
}

/* ---- MMC_REGION (0030) ---- */

static volatile uint64_t *rpage(uint64_t i)
{
    return (volatile uint64_t *)(uintptr_t)(MMC_REGION_VA + i * J_PAGE);
}

/* N pages more for the region in slot S: MM_REQ_REGION_GROW's result. */
static uint64_t rgrow(uint64_t s, uint64_t n)
{
    uint64_t x;
    return req2(MM_REQ_REGION_GROW, s, n, 0, &x);
}

/* A fork where mm's pool has no run as long as the region's extent (Phase 7
 * step 9's second follow-up): the child's copy is in shorter runs. The
 * pool (mmhost.h: 256 pages, all free here, and the root has put this
 * tree's ceiling past it) is cut up with two more regions, never mapped:
 * one's two extents of 60 pages are taken each before a single page of the
 * other's, then freed. What is left free: two runs of 60 pages and the
 * pool's last 54, for an extent of 80. The child's extent 0 is then the
 * copy's first 60 pages and its extent 1 the other 20: what the parent had
 * mapped is mapped all the same, and a page named as the parent names it
 * is the copy or out of range, never another page. */
#define RC_PAGES 80u
#define RC_FIRST 60u /* the child's extent 0 */
static uint64_t region_cut(void)
{
    const uint64_t s = MMC_REGION_SLOT;
    const uint64_t gap = MMC_REGION_SLOT + 1u;
    const uint64_t keep = MMC_ROOT_SLOT + 1u;
    const uint64_t lo = MMC_REGION_VA / J_PAGE;
    const uint64_t one_w = 1u | (uint64_t)MM_W << 8;
    if (req(MM_REQ_REGION_NEW, lo, 2u | (uint64_t)MM_W << 8, s) != MM_OK || rgrow(s, RC_PAGES) != MM_OK ||
        j_region_map(s, 0, 0, RC_PAGES, lo, J_MAP_W) != J_OK) {
        return 20;
    }
    for (uint64_t i = 0; i < RC_PAGES; i++) {
        rpage(i)[5] = val(i, 5);
    }
    if (req(MM_REQ_REGION_NEW, lo + 2u * MM_SPAN, one_w, gap) != MM_OK ||
        req(MM_REQ_REGION_NEW, lo + 3u * MM_SPAN, one_w, keep) != MM_OK) {
        return 21;
    }
    for (unsigned i = 0; i < 2; i++) {
        if (rgrow(gap, RC_FIRST) != MM_OK || rgrow(keep, 1) != MM_OK) {
            return 22;
        }
    }
    if (rgrow(gap, RC_FIRST) != MM_E_NOMEM) {
        return 23; /* the pool's last pages: no run of 60 */
    }
    if (req(MM_REQ_REGION_FREE, gap, 0, 0) != MM_OK || j_cap_delete(gap) != J_OK) {
        return 26;
    }
    if (fork_kid(MMC_CHILD) != 0) {
        return 27; /* no run of 80 pages: in shorter ones */
    }
    struct kid *k = &kids[nkids - 1u];
    for (uint64_t i = 0; i < RC_PAGES; i++) {
        if (cmd(k, MMC_C_PEEK, MMC_REGION_VA + i * J_PAGE + 5u * 8u, 0, 0) != val(i, 5)) {
            return 28; /* mapped as its parent's, each page the copy */
        }
    }
    const uint64_t at = MMC_REGION_VA + 100u * J_PAGE + 5u * 8u;
    if (cmd(k, MMC_C_RMAP, 0, RC_FIRST - 1u, lo + 100u) != J_OK || cmd(k, MMC_C_PEEK, at, 0, 0) != val(RC_FIRST - 1u, 5) ||
        cmd(k, MMC_C_RMAP, 0, RC_FIRST, lo + 101u) != J_E_RANGE ||
        cmd(k, MMC_C_RMAP, 0, RC_PAGES - 1u, lo + 101u) != J_E_RANGE) {
        return 29; /* its extent 0: the first pages, and no other page under the parent's names */
    }
    if (cmd(k, MMC_C_RMAP, 1, 0, lo + 102u) != J_OK || cmd(k, MMC_C_PEEK, at + 2u * J_PAGE, 0, 0) != val(RC_FIRST, 5) ||
        cmd(k, MMC_C_RMAP, 1, RC_PAGES - RC_FIRST - 1u, lo + 103u) != J_OK ||
        cmd(k, MMC_C_PEEK, at + 3u * J_PAGE, 0, 0) != val(RC_PAGES - 1u, 5) ||
        cmd(k, MMC_C_RMAP, 1, RC_PAGES - RC_FIRST, lo + 104u) != J_E_RANGE ||
        cmd(k, MMC_C_RMAP, 2, 0, lo + 104u) == J_OK) {
        return 30; /* its extent 1: the rest, and no more */
    }
    rpage(RC_FIRST)[5] = 7;
    if (cmd(k, MMC_C_PEEK, MMC_REGION_VA + RC_FIRST * J_PAGE + 5u * 8u, 0, 0) != val(RC_FIRST, 5) ||
        j_region_map(s, 0, RC_PAGES - 1u, 1, lo + 100u, 0) != J_OK || rpage(100)[5] != val(RC_PAGES - 1u, 5)) {
        return 31; /* never shared; the parent's own extent as it was */
    }
    if (end_kid(k) != 0) {
        return 32;
    }
    nkids -= 2u; /* this child and region_test's */
    if (req(MM_REQ_REGION_FREE, keep, 0, 0) != MM_OK || j_cap_delete(keep) != J_OK ||
        req(MM_REQ_REGION_FREE, s, 0, 0) != MM_OK || j_cap_delete(s) != J_OK) {
        return 33;
    }
    return 0;
}

/* A region asked of mm, grown and mapped here by its capability alone;
 * a fork's child has its own copy at the same slot; freed, and the slot
 * takes another. The root looks at mm's records at each pause. */
static uint64_t region_test(struct work *w)
{
    const uint64_t s = MMC_REGION_SLOT;
    const uint64_t lo = MMC_REGION_VA / J_PAGE;
    const uint64_t two_w = 2u | (uint64_t)MM_W << 8; /* two tables, writable */
    if (req(MM_REQ_REGION_NEW, lo + 1u, two_w, s) != MM_E_RANGE ||
        req(MM_REQ_REGION_NEW, lo, two_w, MM_SLOT) != MM_E_STATE) {
        return 1; /* off a table; a slot that's taken */
    }
    if (req(MM_REQ_REGION_NEW, lo, two_w, s) != MM_OK) {
        return 2;
    }
    if (req(MM_REQ_REGION_NEW, lo + 2u * MM_SPAN, two_w, s) != MM_E_STATE ||
        req(MM_REQ_MAP_ANON, lo + 4u, 2, MM_W) != MM_E_STATE) {
        return 3; /* the slot names one; anonymous memory inside it */
    }
    uint64_t x0 = 9;
    uint64_t x1 = 9;
    if (req2(MM_REQ_REGION_GROW, s, 6, 0, &x0) != MM_OK || x0 != 0 ||
        req2(MM_REQ_REGION_GROW, s, 2, 0, &x1) != MM_OK || x1 != 1) {
        return 4;
    }
    /* Mapped here, by no request: zeroed pages, then written. */
    if (j_region_map(s, 0, 0, 6, lo, J_MAP_W) != J_OK || j_region_map(s, 1, 0, 2, lo + MM_SPAN, 0) != J_OK) {
        return 5;
    }
    for (uint64_t i = 0; i < 6; i++) {
        if (rpage(i)[0] != 0 || rpage(i)[WORDS - 1u] != 0) {
            return 6;
        }
        rpage(i)[3] = val(i, 3);
    }
    if (rpage(MM_SPAN)[0] != 0 || rpage(MM_SPAN + 1u)[WORDS - 1u] != 0) {
        return 7;
    }
    /* MAP alone: no extent added, no kill, no write beyond the ceiling. */
    uint64_t x;
    if (j_region_add(s, MM_SLOT, 0, 1, &x) == J_OK || j_obj_kill(s) == J_OK ||
        j_region_map(s, 0, 0, 1, lo + 20u, J_MAP_X) == J_OK) {
        return 8;
    }
    pause_for_root(w, 1); /* one task, 8 region pages */
    if (fork_kid(MMC_CHILD) != 0) {
        return 9;
    }
    struct kid *k = &kids[nkids - 1u];
    for (uint64_t i = 0; i < 6; i++) {
        if (cmd(k, MMC_C_PEEK, MMC_REGION_VA + i * J_PAGE + 3u * 8u, 0, 0) != val(i, 3)) {
            return 10; /* the child's copy */
        }
    }
    rpage(0)[3] = 7;
    if (cmd(k, MMC_C_PEEK, MMC_REGION_VA + 3u * 8u, 0, 0) != val(0, 3)) {
        return 11; /* never shared (0030) */
    }
    if (cmd(k, MMC_C_RMAP, 1, 1, lo + 7u) != J_OK ||
        cmd(k, MMC_C_PEEK, MMC_REGION_VA + 7u * J_PAGE, 0, 0) != 0) {
        return 12; /* by its own capability */
    }
    pause_for_root(w, 3); /* two tasks, 8 region pages each */
    if (end_kid(k) != 0) {
        return 13; /* (its number not used again, region_cut's child has the next: its
                    * work page stays mapped here) */
    }
    if (req(MM_REQ_REGION_FREE, s, 0, 0) != MM_OK || j_region_map(s, 0, 0, 1, lo + 100u, 0) != J_E_GONE ||
        req(MM_REQ_REGION_FREE, s, 0, 0) != MM_E_STATE) {
        return 14;
    }
    if (j_cap_delete(s) != J_OK) {
        return 15;
    }
    pause_for_root(w, 5); /* one task, no region pages */
    uint64_t cut = region_cut();
    if (cut != 0) {
        return cut;
    }
    if (req(MM_REQ_REGION_NEW, lo, two_w, s) != MM_OK || req2(MM_REQ_REGION_GROW, s, 1, 0, &x) != MM_OK ||
        j_region_map(s, 0, 0, 1, lo, J_MAP_W) != J_OK || rpage(0)[3] != 0) {
        return 16; /* the slot again, zeroed pages: kept at the exit, for mm to take back */
    }
    return 0;
}

/* ---- trees (0028) ---- */

static uint64_t bomb(struct work *w)
{
    uint64_t n = 0;
    uint64_t r;
    while ((r = clone_only()) == MM_OK) {
        n++;
    }
    if (r != MM_E_NOMEM) {
        return 1;
    }
    MMC_W(w, MMC_RES) = n;
    pause_for_root(w, 1); /* its children pending till it goes */
    return 0;
}

#define HOG_PAGES 256u

static uint64_t hog(struct work *w)
{
    if (req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, HOG_PAGES, MM_W) != MM_OK) {
        return 1;
    }
    for (uint64_t i = 0; i < HOG_PAGES; i++) {
        w->aux = i;
        page(i)[0] = i + 1u; /* at its tree's limit mm passes SIGBUS here */
    }
    return 2;
}

#define STEADY_PAGES 16u

static uint64_t steady(struct work *w)
{
    uint64_t va = MMC_VA / J_PAGE;
    pause_for_root(w, 1); /* the bomb and the hogs at their limits */
    for (uint64_t round = 1; round <= 8u; round++) {
        if (req(MM_REQ_MAP_ANON, va, STEADY_PAGES, MM_W) != MM_OK) {
            return 1;
        }
        fill(0, STEADY_PAGES, round); /* a fault a page */
        if (fork_kid(MMC_CHILD) != 0) {
            return 2;
        }
        struct kid *k = &kids[nkids - 1u];
        if (cmd(k, MMC_C_CHECK, 0, STEADY_PAGES, round) != 0) {
            return 3;
        }
        (void)cmd(k, MMC_C_FILL, 0, STEADY_PAGES, round + 100u); /* its copies */
        if (cmd(k, MMC_C_CHECK, 0, STEADY_PAGES, round + 100u) != 0 || check(0, STEADY_PAGES, round) != 0) {
            return 4;
        }
        if (end_kid(k) != 0) {
            return 5; /* (its number not used again: its work page stays mapped here) */
        }
        if (req(MM_REQ_UNMAP, va, STEADY_PAGES, 0) != MM_OK) {
            return 6;
        }
    }
    return 0;
}

/* ---- files (0033; Phase 6 step 6: pageroot) ----
 *
 * Built only with MMC_FILES (pageroot's build, and mmroot's run with files): mmroot loads this program
 * as some 25 tasks, each costing the root its image's pages for good, and
 * these roles' 6 KB were enough to run the root out of memory (2026-11-26). */
#ifdef MMC_FILES

#define CHILD_LO 0x400000ull
static const unsigned fw_words[3] = {0, 257, 511};

/* Which of the task's threads this is: by its stack (work.h, FW_STACK_STEP). */
static unsigned fw_me(void)
{
    uint64_t here = 0;
    return (unsigned)((CHILD_LO - (uint64_t)(uintptr_t)&here) / FW_STACK_STEP);
}

static void fw_add(struct work *w, unsigned i, uint64_t n)
{
    __atomic_fetch_add(&MMC_W(w, i), n, __ATOMIC_RELAXED);
}

/* MM_REQ_MAP_FILE of the pager capability in FW_CAP_SLOT. */
static uint64_t fw_map(uint64_t va, uint64_t pages, uint64_t fpage, unsigned perms)
{
    struct j_msg m = {.r = {MM_REQ_MAP_FILE, va / J_PAGE, MM_MAP_FILE_ARG(pages, perms), fpage},
                      .caps = J_CAPS1(FW_CAP_SLOT, J_R_SEND)};
    uint64_t e = j_call(MM_SLOT, &m, J_FOREVER);
    return e != J_OK ? 0x100u + e : m.r[0];
}

/* What the pager holds at word wd of file page p (PGD_REQ_PEEK). */
static uint64_t fw_peek(uint64_t p, uint64_t wd)
{
    struct j_msg m = {.r = {PGD_REQ_PEEK, p, wd, 0}};
    return j_call(FW_CAP_SLOT, &m, J_FOREVER) == J_OK && m.r[0] == MM_PGR_OK ? m.r[1] : ~0ull;
}

static volatile uint64_t *fw_at(uint64_t va, uint64_t p, unsigned wd)
{
    return (volatile uint64_t *)(uintptr_t)(va + p * J_PAGE + wd * 8u);
}

/* A word read: its value checked against want (a passed access counted). */
static void fw_check(struct work *w, uint64_t v, uint64_t want, uint64_t *ok, uint64_t *bad,
                     uint64_t *passed)
{
    if (FW_IS_MARK(v)) {
        (*passed)++;
    } else if (v == want) {
        (*ok)++;
    } else {
        if ((*bad)++ == 0 && MMC_W(w, FW_FIRST_BAD) == 0) {
            MMC_W(w, FW_FIRST_BAD) = want;
            MMC_W(w, FW_FIRST_VAL) = v;
        }
    }
}

/* Thread 0 has mapped what the role needs (FW_GO 1; 2 if it failed); then
 * every thread works, and thread 0 waits for the others. */
static int fw_go(struct work *w, unsigned me)
{
    while (MMC_W(w, FW_GO) == 0 && me != 0) {
        (void)j_sys4(J_SYS_YIELD, 0, 0, 0, 0); /* (only while thread 0 maps) */
    }
    return MMC_W(w, FW_GO) == 1;
}

/* A millisecond's sleep, on an endpoint nobody calls (thread 0 makes it
 * before FW_GO): not a yield loop, which on several CPUs keeps the
 * kernel's lock busy for the threads that work. */
static void fw_nap(void)
{
    struct j_msg m = {0};
    (void)j_recv(FW_NOBODY_SLOT, &m, J_MS);
}

static void fw_wait_all(struct work *w)
{
    fw_add(w, FW_DONE, 1);
    while (MMC_W(w, FW_DONE) < MMC_W(w, FW_THREADS)) {
        fw_nap();
    }
}

/* FW_FORGE (0033's amendment of 2026-11-29): the pager's requests sent by
 * this task itself, not mm, each of which the pager must refuse: 0, or 80 +
 * the first that wasn't. An anonymous page of its own as the IPC buffer
 * (PG_WRITE's page goes in it), let go after. */
static uint64_t fw_call(uint64_t slot, struct j_msg *m)
{
    uint64_t e = j_call(slot, m, J_FOREVER);
    return e != J_OK ? 0x100u + e : m->r[0];
}

static uint64_t fw_forge(struct work *w)
{
    uint64_t va = MMC_W(w, FW_VA) + 0x3000000ull, p = MMC_W(w, FW_FPAGE) + FW_FORGE_PAGE;
    if (req(MM_REQ_MAP_ANON, va / J_PAGE, 1, MM_W) != MM_OK) {
        return 79;
    }
    volatile uint64_t *b = (volatile uint64_t *)(uintptr_t)va;
    for (unsigned i = 0; i < J_PAGE / 8u; i++) {
        b[i] = 0xf0f0f0f000000000ull | i; /* (faults it in) */
    }
    (void)j_ipc_buffer((void *)(uintptr_t)va);
    MMC_W(w, FW_FORGE_BEFORE) = fw_peek(p, 3);
    struct j_msg m = {.r = {MM_PG_REQ(MM_PG_READ), p, 0, 0}};
    MMC_W(w, FW_FORGE_READ) = fw_call(FW_CAP_SLOT, &m);
    m = (struct j_msg){.r = {MM_PG_REQ(MM_PG_WRITE), p, ~0ull, 0}, .caps = J_WORDS_SET(J_MSG_WORDS)};
    MMC_W(w, FW_FORGE_WRITE) = fw_call(FW_CAP_SLOT, &m);
    MMC_W(w, FW_FORGE_AFTER) = fw_peek(p, 3);
    m = (struct j_msg){.r = {MM_PG_REQ(MM_PG_HELLO), 0, 0, 0}, .caps = J_CAPS1(FW_MMTASK_SLOT, J_R_SEND)};
    MMC_W(w, FW_FORGE_HELLO_TASK) = fw_call(FW_CAP_SLOT, &m);
    m = (struct j_msg){.r = {MM_PG_REQ(MM_PG_HELLO), 0, 0, 0}, .caps = J_CAPS1(FW_CAP_SLOT, J_R_SEND)};
    MMC_W(w, FW_FORGE_HELLO_PAGER) = fw_call(FW_CAP_SLOT, &m);
    (void)j_ipc_buffer(0);
    (void)req(MM_REQ_UNMAP, va / J_PAGE, 1, 0);
    static const unsigned res[4] = {FW_FORGE_READ, FW_FORGE_WRITE, FW_FORGE_HELLO_TASK, FW_FORGE_HELLO_PAGER};
    for (unsigned i = 0; i < 4; i++) {
        if (MMC_W(w, res[i]) != MM_PGR_ERROR) {
            return 80u + i;
        }
    }
    return MMC_W(w, FW_FORGE_BEFORE) == MMC_W(w, FW_FORGE_AFTER) &&
                   MMC_W(w, FW_FORGE_BEFORE) == PGD_VAL(MMC_W(w, FW_SID), MMC_W(w, FW_FILE), p, 3u)
               ? 0
               : 84;
}

static uint64_t fw_read(struct work *w, unsigned me)
{
    uint64_t va = MMC_W(w, FW_VA), n = MMC_W(w, FW_PAGES), fp = MMC_W(w, FW_FPAGE);
    uint64_t sid = MMC_W(w, FW_SID), f = MMC_W(w, FW_FILE), t = MMC_W(w, FW_THREADS);
    if (me == 0) {
        (void)j_obj_create(J_ENDPOINT, FW_NOBODY_SLOT);
        MMC_W(w, FW_GO) = fw_map(va, n, fp, 0) == MM_OK ? 1u : 2u;
    }
    if (!fw_go(w, me)) {
        fw_wait_all(w);
        return 1;
    }
    uint64_t ok = 0, bad = 0, passed = 0;
    for (uint64_t r = 0; r < MMC_W(w, FW_ROUNDS); r++) {
        for (uint64_t k = 0; k < n; k++) {
            uint64_t p = (k + me * n / t) % n;
            for (unsigned i = 0; i < 3; i++) {
                uint64_t v = mmc_load((uint64_t)(uintptr_t)fw_at(va, p, fw_words[i]));
                fw_check(w, v, PGD_VAL(sid, f, fp + p, fw_words[i]), &ok, &bad, &passed);
            }
        }
    }
    fw_add(w, FW_OK, ok);
    fw_add(w, FW_BAD, bad);
    fw_add(w, FW_PASSED, passed);
    fw_wait_all(w);
    return MMC_W(w, FW_BAD) != 0 ? 2 : 0;
}

static uint64_t fw_shared(struct work *w, unsigned me)
{
    uint64_t va = MMC_W(w, FW_VA), n = MMC_W(w, FW_PAGES), fp = MMC_W(w, FW_FPAGE);
    uint64_t sid = MMC_W(w, FW_SID), f = MMC_W(w, FW_FILE), t = MMC_W(w, FW_THREADS);
    uint64_t rounds = MMC_W(w, FW_ROUNDS);
    if (me == 0) {
        (void)j_obj_create(J_ENDPOINT, FW_NOBODY_SLOT);
        MMC_W(w, FW_GO) = fw_map(va, n, fp, MM_W | MM_SHARED) == MM_OK ? 1u : 2u;
    }
    if (!fw_go(w, me)) {
        fw_wait_all(w);
        return 1;
    }
    uint64_t ok = 0, bad = 0, passed = 0;
    for (uint64_t r = 0; r < rounds; r++) {
        for (uint64_t k = 0; k < n; k++) {
            uint64_t p = (k + me * n / t) % n;
            passed += FW_IS_MARK(mmc_store((uint64_t)(uintptr_t)fw_at(va, p, 8u + me), FW_TAG(r, me, p)));
            if (p == 0) {
                passed += FW_IS_MARK(mmc_store((uint64_t)(uintptr_t)fw_at(va, 0, 0), FW_TAG(r, me, 0)));
            }
        }
    }
    for (uint64_t p = 0; p < n; p++) {
        fw_check(w, mmc_load((uint64_t)(uintptr_t)fw_at(va, p, 8u + me)), FW_TAG(rounds - 1u, me, p), &ok, &bad,
                 &passed);
    }
    fw_add(w, FW_OK, ok);
    fw_add(w, FW_BAD, bad);
    fw_add(w, FW_PASSED, passed);
    fw_wait_all(w);
    if (me != 0) {
        return 0;
    }
    /* Thread 0: written back, at the pager, and through other mappings. */
    if (req(MM_REQ_SYNC, va / J_PAGE, n, 0) != MM_OK) {
        return 10;
    }
    fw_add(w, FW_SYNCS, 1);
    uint64_t last0 = mmc_load((uint64_t)(uintptr_t)fw_at(va, 0, 0));
    int one_of = 0;
    for (uint64_t i = 0; i < t; i++) {
        one_of |= last0 == FW_TAG(rounds - 1u, i, 0);
    }
    if (!one_of) {
        return 11; /* page 0's word 0: some thread's last */
    }
    for (uint64_t p = 0; p < n; p++) {
        for (uint64_t i = 0; i < t; i++) {
            if (fw_peek(fp + p, 8u + i) != FW_TAG(rounds - 1u, i, p)) {
                MMC_W(w, FW_FIRST_BAD) = p;
                return 12; /* not at the pager */
            }
        }
        if (fw_peek(fp + p, 300) != PGD_VAL(sid, f, fp + p, 300)) {
            return 13;
        }
    }
    if (fw_peek(fp, 0) != last0) {
        return 14;
    }
    uint64_t va2 = MMC_W(w, FW_VA2), va3 = MMC_W(w, FW_VA3);
    if (fw_map(va2, n, fp, 0) != MM_OK || fw_map(va3, n, fp, MM_W) != MM_OK) {
        return 15;
    }
    for (uint64_t p = 0; p < n; p++) {
        for (uint64_t i = 0; i < t; i++) {
            if (mmc_load((uint64_t)(uintptr_t)fw_at(va2, p, 8u + (unsigned)i)) != FW_TAG(rounds - 1u, i, p)) {
                return 16; /* a second mapping sees what the first wrote */
            }
        }
    }
    /* A private write reaches neither the file nor the shared mapping. */
    uint64_t x = 0x7e57000000000000ull | 300u;
    if (FW_IS_MARK(mmc_store((uint64_t)(uintptr_t)fw_at(va3, 1, 300), x)) ||
        mmc_load((uint64_t)(uintptr_t)fw_at(va3, 1, 300)) != x) {
        return 17;
    }
    if (req(MM_REQ_SYNC, va / J_PAGE, n, 0) != MM_OK || req(MM_REQ_SYNC, va3 / J_PAGE, n, 0) != MM_OK) {
        return 18;
    }
    if (fw_peek(fp + 1u, 300) != PGD_VAL(sid, f, fp + 1u, 300) ||
        mmc_load((uint64_t)(uintptr_t)fw_at(va, 1, 300)) != PGD_VAL(sid, f, fp + 1u, 300) ||
        mmc_load((uint64_t)(uintptr_t)fw_at(va2, 1, 300)) != PGD_VAL(sid, f, fp + 1u, 300)) {
        return 19;
    }
    return MMC_W(w, FW_BAD) != 0 ? 2 : 0;
}

static uint64_t fw_probe(struct work *w)
{
    uint64_t va = MMC_W(w, FW_VA), va2 = MMC_W(w, FW_VA2), n = MMC_W(w, FW_PAGES), fp = MMC_W(w, FW_FPAGE);
    if (fw_map(va, n, fp, 0) != MM_OK || fw_map(va2, n, fp, 0) != MM_OK) {
        return 1;
    }
    for (uint64_t p = 0; p < MMC_W(w, FW_PRE) && p < n; p++) {
        MMC_W(w, FW_RES + p) = mmc_load((uint64_t)(uintptr_t)fw_at(va, p, 0));
    }
    (void)j_obj_create(J_ENDPOINT, FW_NOBODY_SLOT);
    w->aux = 1;
    while (MMC_W(w, FW_WAIT) != 0 && w->aux != 2) {
        fw_nap();
    }
    for (uint64_t p = 0; p < n; p++) {
        MMC_W(w, FW_RES + p) = mmc_load((uint64_t)(uintptr_t)fw_at(va2, p, 0));
    }
    return 0;
}

static uint64_t fb_s[FB_N];

/* Samples sorted, their median, fastest, 10th and 90th percentile and
 * slowest in FB_STATS words from FW_RES + FB_STATS * kind. */
static void fb_put(struct work *w, unsigned kind)
{
    for (unsigned i = 1; i < FB_N; i++) {
        uint64_t x = fb_s[i];
        unsigned j = i;
        for (; j > 0 && fb_s[j - 1u] > x; j--) {
            fb_s[j] = fb_s[j - 1u];
        }
        fb_s[j] = x;
    }
    unsigned at = FW_RES + FB_STATS * kind;
    MMC_W(w, at + FB_MEDIAN) = fb_s[FB_N / 2u];
    MMC_W(w, at + FB_MIN) = fb_s[0];
    MMC_W(w, at + FB_P10) = fb_s[FB_N / 10u];
    MMC_W(w, at + FB_P90) = fb_s[FB_N - 1u - FB_N / 10u];
    MMC_W(w, at + FB_MAX) = fb_s[FB_N - 1u];
}

static uint64_t fw_map_cap(uint64_t cap, uint64_t va, uint64_t pages, uint64_t fpage, unsigned perms)
{
    struct j_msg m = {.r = {MM_REQ_MAP_FILE, va / J_PAGE, MM_MAP_FILE_ARG(pages, perms), fpage},
                      .caps = J_CAPS1(cap, J_R_SEND)};
    uint64_t e = j_call(MM_SLOT, &m, J_FOREVER);
    return e != J_OK ? 0x100u + e : m.r[0];
}

static uint64_t fw_bench(struct work *w)
{
    uint64_t x1 = MMC_W(w, FW_VA), x2 = MMC_W(w, FW_VA2), y = MMC_W(w, FW_VA3);
    uint64_t z = MMC_VA + 0x3000000ull, buf = MMC_VA + 0x4000000ull;
    if (fw_map_cap(FW_CAP_SLOT, x1, FB_N, 0, 0) != MM_OK || fw_map_cap(FW_CAP_SLOT, x2, FB_N, 0, 0) != MM_OK ||
        fw_map_cap(FW_CAP_SLOT + 1u, y, FB_N, 0, 0) != MM_OK || req(MM_REQ_MAP_ANON, z / J_PAGE, FB_N, MM_W) != MM_OK ||
        req(MM_REQ_MAP_ANON, buf / J_PAGE, 1, MM_W) != MM_OK) {
        return 1;
    }
    *(volatile uint64_t *)(uintptr_t)buf = 0;
    if (j_ipc_buffer((void *)(uintptr_t)buf) != J_OK) {
        return 2;
    }
    for (uint64_t i = 0; i < FB_N; i++) {
        (void)mmc_load(x1 + i * J_PAGE); /* cached now */
    }
    uint64_t bad = 0;
    for (uint64_t i = 0; i < FB_N; i++) {
        uint64_t t0 = work_tsc();
        uint64_t v = mmc_load(x2 + i * J_PAGE);
        fb_s[i] = work_tsc() - t0;
        bad += v != PGD_VAL(MMC_W(w, FW_SID), MMC_W(w, FW_FILE), i, 0u);
    }
    fb_put(w, FB_CACHED);
    for (uint64_t i = 0; i < FB_N; i++) {
        uint64_t t0 = work_tsc();
        uint64_t v = mmc_load(y + i * J_PAGE);
        fb_s[i] = work_tsc() - t0;
        bad += v != PGD_VAL(MMC_W(w, FW_SID), MMC_W(w, FW_FILE) + 1u, i, 0u);
    }
    fb_put(w, FB_PAGER);
    for (uint64_t i = 0; i < FB_N; i++) {
        uint64_t t0 = work_tsc();
        (void)mmc_store(z + i * J_PAGE, i);
        fb_s[i] = work_tsc() - t0;
    }
    fb_put(w, FB_ZERO);
    for (uint64_t i = 0; i < FB_N; i++) {
        struct j_msg m = {.r = {MM_REQ_ID, 0, 0, 0}};
        uint64_t t0 = work_tsc();
        (void)j_call(MM_SLOT, &m, J_FOREVER);
        fb_s[i] = work_tsc() - t0;
    }
    fb_put(w, FB_MMRT);
    for (uint64_t i = 0; i < FB_N; i++) {
        /* Refused since only mm may page (0033's amendment of 2026-11-29):
         * the round trip up to pagerd's badge check, registers only.
         * (Until 2026-12-01 a PG_READ with a page answered.) */
        struct j_msg m = {.r = {MM_PG_REQ(MM_PG_READ), i, 0, 0}};
        uint64_t t0 = work_tsc();
        uint64_t e = j_call(FW_CAP_SLOT + 1u, &m, J_FOREVER);
        fb_s[i] = work_tsc() - t0;
        bad += e != J_OK || m.r[0] != MM_PGR_ERROR;
    }
    fb_put(w, FB_PGRT);
    for (uint64_t i = 0; i < FB_N; i++) {
        struct j_msg m = {.r = {PGD_REQ_PEEK, i, 0, 0}};
        uint64_t t0 = work_tsc();
        (void)j_call(FW_CAP_SLOT + 1u, &m, J_FOREVER);
        fb_s[i] = work_tsc() - t0;
    }
    fb_put(w, FB_PGRT0);
    (void)j_ipc_buffer(0);
    return bad != 0 ? 3 : 0;
}

/* MMC_FFORK (Phase 7 step 6): words of the shared mapping (file 1), the
 * private one and the read-only shared one (file 0), here and in child k. */
static uint64_t ff_kid(struct kid *k, uint64_t va, uint64_t p, unsigned wd)
{
    return cmd(k, MMC_C_PEEK, (uint64_t)(uintptr_t)fw_at(va, p, wd), 0, 0);
}

static void ff_kid_set(struct kid *k, uint64_t va, uint64_t p, unsigned wd, uint64_t x)
{
    (void)cmd(k, MMC_C_STORE, (uint64_t)(uintptr_t)fw_at(va, p, wd), x, 0);
}

static uint64_t ff_file(uint64_t f, uint64_t p, unsigned wd)
{
    return PGD_VAL(0, f, p, wd);
}

/* Who wrote: this task, its first child, its second (words 8, 9 and 10 of a
 * page: FF_TAG). */
enum { FF_US = 1, FF_KID = 2, FF_KID2 = 3 };

/* What the first fork's two see of each other: 0, or the step. */
static uint64_t ff_both(struct kid *k)
{
    uint64_t sp = FF_SVA / J_PAGE, rp = FF_RVA / J_PAGE;
    for (uint64_t p = 0; p < 4; p++) {
        if (ff_kid(k, FF_SVA, p, 8) != FF_TAG(FF_US, p)) {
            return 20; /* what was written before the fork */
        }
    }
    if (ff_kid(k, FF_PVA, 0, 8) != FF_TAG(FF_US, 0) || ff_kid(k, FF_PVA, 2, 8) != ff_file(0, 2, 8) ||
        ff_kid(k, FF_PVA, 5, 300) != ff_file(0, 5, 300) || ff_kid(k, FF_RVA, 6, 300) != ff_file(0, 6, 300) ||
        ff_kid(k, FF_SVA, 11, 300) != ff_file(1, 11, 300)) {
        return 21; /* the copies, and pages this task never read */
    }
    /* MAP_SHARED: each sees the other's writes, on a page dirty at the fork,
     * a clean one, and one nobody had read. */
    static const uint64_t pages[3] = {0, 5, 9};
    for (unsigned i = 0; i < 3; i++) {
        uint64_t p = pages[i];
        ff_kid_set(k, FF_SVA, p, 9, FF_TAG(FF_KID, p));
        *fw_at(FF_SVA, p, 8) = FF_TAG(FF_US, p);
        if (*fw_at(FF_SVA, p, 9) != FF_TAG(FF_KID, p) || ff_kid(k, FF_SVA, p, 8) != FF_TAG(FF_US, p)) {
            return 22;
        }
    }
    /* MAP_PRIVATE: neither sees the other's, on a copy made before the fork,
     * a page of the file's and the same page written by both; nor does the
     * file (read through the third mapping). */
    ff_kid_set(k, FF_PVA, 0, 9, FF_TAG(FF_KID, 0));
    ff_kid_set(k, FF_PVA, 2, 8, FF_TAG(FF_KID, 2));
    *fw_at(FF_PVA, 2, 8) = FF_TAG(FF_US, 2);
    *fw_at(FF_PVA, 3, 8) = FF_TAG(FF_US, 3);
    if (*fw_at(FF_PVA, 0, 9) != ff_file(0, 0, 9) || *fw_at(FF_PVA, 2, 8) != FF_TAG(FF_US, 2) ||
        ff_kid(k, FF_PVA, 2, 8) != FF_TAG(FF_KID, 2) || ff_kid(k, FF_PVA, 3, 8) != ff_file(0, 3, 8) ||
        *fw_at(FF_RVA, 2, 8) != ff_file(0, 2, 8) || ff_kid(k, FF_RVA, 3, 8) != ff_file(0, 3, 8)) {
        return 23;
    }
    /* The capability's rights: without MM_PAGER_W a MAP_SHARED mapping is
     * made writable by neither. */
    if (cmd(k, MMC_C_PROTECT, rp, FF_N, MM_W) != MM_E_RANGE || req(MM_REQ_PROTECT, rp, FF_N, MM_W) != MM_E_RANGE) {
        return 24;
    }
    /* The child's msync writes back what either wrote; each writes on. */
    if (cmd(k, MMC_C_SYNC, sp, FF_N, 0) != MM_OK) {
        return 25;
    }
    for (unsigned i = 0; i < 3; i++) {
        uint64_t p = pages[i];
        if (fw_peek(p, 8) != FF_TAG(FF_US, p) || fw_peek(p, 9) != FF_TAG(FF_KID, p)) {
            return 26;
        }
        *fw_at(FF_SVA, p, 16) = FF_TAG(FF_US, p);
        ff_kid_set(k, FF_SVA, p, 17, FF_TAG(FF_KID, p));
        if (ff_kid(k, FF_SVA, p, 16) != FF_TAG(FF_US, p) || *fw_at(FF_SVA, p, 17) != FF_TAG(FF_KID, p)) {
            return 27;
        }
    }
    return 0;
}

/* After a flush, or an eviction, of pages both map: 0 if each reads again
 * what both wrote, in the file and in its own copies. */
static uint64_t ff_again(struct kid *k)
{
    static const uint64_t pages[3] = {0, 5, 9};
    for (unsigned i = 0; i < 3; i++) {
        uint64_t p = pages[i];
        if (ff_kid(k, FF_SVA, p, 16) != FF_TAG(FF_US, p) || *fw_at(FF_SVA, p, 17) != FF_TAG(FF_KID, p) ||
            *fw_at(FF_SVA, p, 8) != FF_TAG(FF_US, p) || ff_kid(k, FF_SVA, p, 9) != FF_TAG(FF_KID, p)) {
            return 1;
        }
    }
    return *fw_at(FF_PVA, 2, 8) != FF_TAG(FF_US, 2) || ff_kid(k, FF_PVA, 2, 8) != FF_TAG(FF_KID, 2) ||
           *fw_at(FF_PVA, 4, 8) != ff_file(0, 4, 8) || ff_kid(k, FF_PVA, 4, 8) != ff_file(0, 4, 8);
}

static uint64_t ffork(struct work *w)
{
    if (fw_map_cap(FW_CAP_SLOT, FF_SVA, FF_N, 0, MM_W | MM_SHARED) != MM_OK ||
        fw_map_cap(FW_CAP_SLOT + 1u, FF_PVA, FF_N, 0, MM_W) != MM_OK ||
        fw_map_cap(FW_CAP_SLOT + 1u, FF_RVA, FF_N, 0, MM_SHARED) != MM_OK) {
        return 1;
    }
    /* Pages of every kind: dirty, clean, copied, read, untouched. */
    for (uint64_t p = 0; p < 4; p++) {
        *fw_at(FF_SVA, p, 8) = FF_TAG(FF_US, p);
        if (*fw_at(FF_SVA, 4u + p, 8) != ff_file(1, 4u + p, 8)) {
            return 2;
        }
    }
    *fw_at(FF_PVA, 0, 8) = FF_TAG(FF_US, 0);
    if (*fw_at(FF_PVA, 2, 8) != ff_file(0, 2, 8)) {
        return 3;
    }
    /* A fork cancelled: nothing of it stays, this task's mappings as before. */
    if (clone_only() != MM_OK || req(MM_REQ_CLONE_DONE, kids[0].id, MM_CLONE_CANCEL, 0) != MM_OK ||
        j_task_destroy(kids[0].task) != J_E_GONE || j_cap_delete(kids[0].task) != J_OK) {
        return 4;
    }
    nkids--;
    *fw_at(FF_PVA, 0, 10) = FF_TAG(FF_US, 10);
    if (*fw_at(FF_SVA, 1, 8) != FF_TAG(FF_US, 1) || *fw_at(FF_PVA, 0, 8) != FF_TAG(FF_US, 0)) {
        return 5;
    }
    if (fork_kid(MMC_CHILD) != 0) {
        return 6;
    }
    struct kid *k = &kids[nkids - 1u];
    uint64_t r = ff_both(k);
    if (r != 0) {
        return r;
    }
    pause_for_root(w, 1); /* the pager flushes the shared file, dirty in both */
    for (uint64_t p = 0; p < 10; p += 9) {
        if (fw_peek(p, 16) != FF_TAG(FF_US, p) || fw_peek(p, 17) != FF_TAG(FF_KID, p)) {
            return 7;
        }
    }
    if (ff_again(k) != 0) {
        return 8;
    }
    /* More than this tree may hold read, so its own cached pages go, the
     * ones both map among them. */
    if (fw_map_cap(FF_BIG_SLOT, FF_BVA, FF_BIG, 0, 0) != MM_OK) {
        return 9;
    }
    for (uint64_t p = 0; p < FF_BIG; p++) {
        if (*fw_at(FF_BVA, p, 1) != ff_file(2, p, 1)) {
            return 10;
        }
    }
    if (ff_again(k) != 0) {
        return 11;
    }
    /* Pages past the cut written by both, not written back: the pager cuts
     * the file there and makes it as long again, and both read the pager's. */
    *fw_at(FF_SVA, 12, 8) = FF_TAG(FF_US, 12);
    ff_kid_set(k, FF_SVA, 12, 9, FF_TAG(FF_KID, 12));
    pause_for_root(w, 3);
    if (*fw_at(FF_SVA, 12, 8) != ff_file(1, 12, 8) || ff_kid(k, FF_SVA, 12, 9) != ff_file(1, 12, 9) ||
        ff_again(k) != 0) {
        return 12;
    }
    /* The child's last write stays when it goes. */
    ff_kid_set(k, FF_SVA, 1, 9, FF_TAG(FF_KID, 1));
    if (end_kid(k) != 0) {
        return 13;
    }
    if (*fw_at(FF_SVA, 1, 9) != FF_TAG(FF_KID, 1) || req(MM_REQ_SYNC, FF_SVA / J_PAGE, FF_N, 0) != MM_OK ||
        fw_peek(1, 9) != FF_TAG(FF_KID, 1) || *fw_at(FF_PVA, 2, 8) != FF_TAG(FF_US, 2)) {
        return 14;
    }
    /* A second child, which outlives this task: the root's to drive. */
    if (fork_kid(MMC_CHILD) != 0) {
        return 15;
    }
    *fw_at(FF_SVA, 2, 8) = FF_TAG(FF_US, 0x22); /* dirty when this task goes */
    pause_for_root(w, 5);
    return 0;
}

/* MMC_FBUILD (work.h). File 1 is written by this task: its first page the
 * built task's text. File 0's page 3 is its data. */
static uint64_t fbuild(struct work *w)
{
    uint64_t id, entry, sp, r;
    if (fw_map_cap(FW_CAP_SLOT, FF_SVA, 1, 0, MM_W | MM_SHARED) != MM_OK) {
        return 1;
    }
    bt_text();
    for (unsigned i = 0; i < WORDS; i++) {
        *fw_at(FF_SVA, 0, i) = bt_buf[i];
    }
    if (req(MM_REQ_SYNC, FF_SVA / J_PAGE, 1, 0) != MM_OK) {
        return 2;
    }
    if ((r = task_new(&id)) != MM_OK) {
        return 1000u + r;
    }
    uint64_t tag = ff_file(0, 3, 0);
#define B_FILE(va, perms, fpage, slot) \
    bt_req(MMC_BUILDER_SLOT, MM_REQ_MAP_FILE, (va), MM_MAP_FILE_ARG(1, (perms)), (fpage), J_CAPS1((slot), J_R_SEND))
    if (B_FILE(BT_TEXT, MM_W | MM_X, 0, FW_CAP_SLOT) != MM_E_RANGE ||
        B_FILE(BT_TEXT, MM_W | MM_SHARED, 0, FW_CAP_SLOT + 1u) != MM_E_RANGE || /* (no MM_PAGER_W) */
        B_FILE(BT_TEXT, MM_X, 0, FW_CAP_SLOT) != MM_OK || B_FILE(BT_DATA, MM_W, 3, FW_CAP_SLOT + 1u) != MM_OK ||
        B_FILE(BT_DATA, 0, 3, FW_CAP_SLOT) != MM_E_STATE) {
        return 3;
    }
    if ((r = bt_build(MMC_BUILDER_SLOT, tag, 1)) != 0) {
        return 10u + r;
    }
    if (bt_page(MMC_BUILDER_SLOT, BT_DATA, MM_W) != MM_E_STATE) {
        return 4; /* a file's region */
    }
    if (bt_req(MMC_BUILDER_SLOT, MM_REQ_BUILT, BT_ENTRY, BT_SP, 0, 0) != MM_OK || !bt_dead(MMC_BUILDER_SLOT) ||
        B_FILE(BT_DATA + 1u, 0, 0, FW_CAP_SLOT) != MM_E_STATE ||
        clone_done(id, MM_CLONE_KEEP, &entry, &sp) != MM_OK) {
        return 5;
    }
    if ((r = bt_run(MMC_NEW_SLOT, MMC_BT_SLOT, entry, sp, tag)) != 0) {
        return 20u + r;
    }
    /* Its write to its data was its own. */
    struct j_msg m = {.r = {PGD_REQ_PEEK, 3, 0, 0}};
    if (j_call(FW_CAP_SLOT + 1u, &m, J_FOREVER) != J_OK || m.r[1] != tag) {
        return 6;
    }
    (void)j_cap_delete(MMC_BUILDER_SLOT);
    if (new_gone() != MM_OK) {
        return 7;
    }
    /* One more, its builder given to a child of this task's, which maps a
     * file mm hasn't met, its pager hung (the root's doing): no BUILT while
     * it waits (a bad entry would be MM_E_RANGE), then cancelled. */
    if (fork_kid(MMC_CHILD) != 0 || task_new(&id) != MM_OK ||
        j_cap_give(kids[0].task, MMC_BUILDER_SLOT, MMC_BUILDER_SLOT, J_R_SEND) != J_OK ||
        j_cap_give(kids[0].task, FF_BIG_SLOT, FF_BIG_SLOT, J_R_SEND | J_R_GRANT) != J_OK) {
        return 30;
    }
    pause_for_root(w, 1);
    struct kid *k = &kids[0];
    MMC_W(k->w, MMC_A0) = BT_TEXT;
    MMC_W(k->w, MMC_CMD) = MMC_C_BFILE;
    MMC_W(k->w, MMC_SEQ) = ++k->seq;
    uint64_t e = MM_E_RANGE;
    for (unsigned i = 0; i < 2000000u && e == MM_E_RANGE; i++) {
        (void)j_yield();
        e = bt_req(MMC_BUILDER_SLOT, MM_REQ_BUILT, 0, 0, 0, 0);
    }
    if (e != MM_E_STATE || MMC_W(k->w, MMC_ACK) == k->seq) {
        return 31;
    }
    if (clone_done(id, MM_CLONE_KEEP, &entry, &sp) != MM_E_STATE || clone_done(id, MM_CLONE_CANCEL, &entry, &sp) != MM_OK ||
        j_task_destroy(MMC_NEW_SLOT) != J_E_GONE) {
        return 32;
    }
    while (MMC_W(k->w, MMC_ACK) != k->seq) { /* (for ever: the root's time runs out) */
        (void)j_yield();
    }
    if (MMC_W(k->w, MMC_RES) != MM_E_STATE || !bt_dead(MMC_BUILDER_SLOT)) {
        return 33;
    }
    /* A new child at its index gets nothing of it. */
    uint64_t id2;
    (void)j_cap_delete(MMC_NEW_SLOT);
    (void)j_cap_delete(MMC_BUILDER_SLOT);
    if (task_new(&id2) != MM_OK || MM_ID_TASK(id2) != MM_ID_TASK(id) ||
        cmd(k, MMC_C_BREQ, MM_REQ_PAGE, BT_DATA, MM_W) != MM_E_STATE ||
        bt_page(MMC_BUILDER_SLOT, BT_TEXT, MM_X) != MM_OK) {
        return 34;
    }
    if (clone_done(id2, MM_CLONE_CANCEL, &entry, &sp) != MM_OK || end_kid(k) != 0) {
        return 35;
    }
    return 0;
}

#endif /* MMC_FILES */

void _start(void)
{
    struct work *w = (struct work *)(uintptr_t)WORK_VA;
#ifdef MMC_FILES
    if (fw_me() == 0) {
        w->count = 1;
    }
#else
    w->count = 1;
#endif
    switch (w->role) {
    case MMC_BASIC:
        w->arg = basic();
        break;
    case MMC_RO_WRITE:
        if (req(MM_REQ_MAP_ANON, MMC_VA / J_PAGE, 4, MM_W) != MM_OK) {
            w->arg = 1;
            break;
        }
        page(0)[0] = 1;
        if (req(MM_REQ_PROTECT, MMC_VA / J_PAGE, 4, 0) != MM_OK) {
            w->arg = 2;
            break;
        }
        w->aux = 1;
        page(0)[0] = 2; /* mm ends the thread here */
        w->arg = 3;
        break;
    case MMC_OUTSIDE:
        w->aux = 1;
        w->arg = page(PAGES * 4u)[0]; /* no region: mm ends the thread */
        w->arg = 3;
        break;
    case MMC_FORK:
        w->arg = fork_test(w);
        break;
    case MMC_CLONE_FULL:
        w->arg = full_test(w);
        break;
    case MMC_SHARE:
        w->arg = share_test(w);
        break;
    case MMC_ORPHAN:
        w->arg = orphan_test(w);
        break;
    case MMC_GUARD:
        w->arg = 0;
        w->arg = guard(w);
        break;
    case MMC_QUOTA:
        w->arg = quota_test(w);
        break;
    case MMC_REGION:
        w->arg = region_test(w);
        break;
    case MMC_BOMB:
        w->arg = bomb(w);
        break;
    case MMC_HOG:
        w->arg = hog(w);
        break;
    case MMC_STEADY:
        w->arg = steady(w);
        break;
    case MMC_PASSED:
        w->arg = passed(w);
        break;
    case MMC_BUILD:
        w->arg = build_test(w);
        break;
    case MMC_HOLDER:
        w->arg = holder(w);
        break;
    case MMC_KILLLOOP:
        w->arg = killloop(w);
        break;
    case MMC_PROGRESS:
    case MMC_SPINNER:
        w->arg = progress(w, w->role == MMC_PROGRESS);
        break;
    case MMC_CHILD:
        child(w);
        break;
    case MMC_BENCH:
        w->aux = bench(w);
        break;
#ifdef MMC_FILES
    case MMC_FREAD:
    case MMC_FSHARED: {
        unsigned me = fw_me();
        uint64_t forged = me == 0 && MMC_W(w, FW_FORGE) != 0 ? fw_forge(w) : 0; /* (the others wait for GO) */
        uint64_t r = w->role == MMC_FREAD ? fw_read(w, me) : fw_shared(w, me);
        if (me != 0) {
            j_exit(0); /* thread 0 says how it went */
        }
        w->arg = forged != 0 ? forged : r;
        break;
    }
    case MMC_FPROBE:
        w->arg = fw_probe(w);
        break;
    case MMC_FBENCH:
        w->arg = fw_bench(w);
        break;
    case MMC_FFORK:
        w->arg = ffork(w);
        break;
    case MMC_FBUILD:
        w->arg = fbuild(w);
        break;
#endif
    default:
        w->arg = 99;
        break;
    }
    w->count = 2;
    j_exit(0);
}
