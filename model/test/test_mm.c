/* SPDX-License-Identifier: GPL-3.0-only */
/* test_mm.c - unit tests for the memory manager's library (decision 0023;
 * Phase 4 step 6, part A) against the kernel model.
 *
 * The root space plays mm: it holds the pool frames and a task capability
 * with CONTROL for the task T it serves, whose page tables are paid for
 * with a frame lent to it (0021). mm's kernel calls are the model's. What a
 * task reads is found through the kernel model's page tables (the frame and
 * page each entry names) in simulated memory, never through mm's records,
 * so the tests check mm against the kernel. */
#include "harness.h"
#include "internal.h"
#include "joist/core.h"
#include "mm_proto.h"
#include "mmlib.h"

#include <string.h>

static struct joist_kernel k;
static joist_cspace root, T, C, D;
static struct mm m;
static uint32_t t, c, d; /* mm's indices for T, C and D */

/* Root's slots: T, the task mm serves; C and D, two more (a clone's child,
 * a task to share with); a frame lent to each for its tables; the pool, and
 * its second part when a test splits it. */
enum { TK = 0, MEM = 1, SELF = 2, POOL = 3, TC = 4, TD = 5, MEMC = 6, MEMD = 7, POOL2 = 8,
       TE = 9, MEME = 10, GROWF = 11, GROW0 = 20 /* to 39: table runs lent on demand */ };

/* Memory for the tasks' page tables (lent pages), as test_map.c: 32 pages
 * each, from MEM_BASE. */
#define MEM_BASE 0x4000u
/* And, for the tests of page tables on demand, E's 6 (MEME, at MEM_BASE +
 * 96) and GROWF_PAGES for the runs lent on demand (at MEM_BASE + 102). */
#define GROWF_PAGES (6u * MM_TABLE_GROW + 1u)
#define MEM_PAGES (102u + GROWF_PAGES)
static uint64_t mem[MEM_PAGES][JOIST_PAGE_SIZE / 8u];

/* The pool's frame: POOL_PAGES pages at POOL_BASE, its bytes simulated. */
#define POOL_BASE 0x9000u
#define POOL_PAGES 48u
static uint8_t pool[POOL_PAGES][JOIST_PAGE_SIZE];
/* A ceiling under which a tree may fill the whole pool with anonymous
 * pages: the pages kept for its files' cached pages (0028's amendment of
 * 2026-12-23; file_reserve) lie past the pool. And that rule as the tests
 * work it out: what a tree with that ceiling may hold in anonymous pages
 * and page tables. */
#define WHOLE_POOL (POOL_PAGES + MM_FILE_RESERVE)
static uint64_t anon_top(uint64_t ceil)
{
    return ceil - (MM_FILE_RESERVE < ceil / 4u ? MM_FILE_RESERVE : ceil / 4u);
}

/* The ceiling under which a tree may hold exactly `top` anonymous pages and
 * page tables: what the older tests of the ceiling set, each to meet it
 * where it did before the last pages were kept for files. */
static uint64_t ceil_with(uint64_t top)
{
    uint64_t ceil = top;
    while (anon_top(ceil) < top) {
        ceil++;
    }
    return ceil;
}

static void *page(void *ctx, uint64_t pfn)
{
    (void)ctx;
    return pfn >= MEM_BASE && pfn < MEM_BASE + MEM_PAGES ? mem[pfn - MEM_BASE] : NULL;
}

/* ---- mm's kernel calls, on the model ---- */

/* mm's map calls, counted; the one numbered map_fail (from 1) fails, as
 * the kernel would, changing nothing. */
static unsigned maps, map_fail;
_Static_assert(MM_KE_OCCUPIED == JOIST_E_OCCUPIED && MM_KE_STATE == JOIST_E_STATE,
               "mmlib's copies of the kernel's errors");

static int k_map(void *ctx, uint32_t fs, uint64_t off, uint64_t n, uint32_t ts, uint64_t va,
                 unsigned perms)
{
    (void)ctx;
    if (++maps == map_fail) {
        return JOIST_E_NOMEM;
    }
    return (int)joist_map(&k, root, fs, off, n, ts, va, perms);
}

static int k_map_replace(void *ctx, uint32_t fs, uint64_t off, uint32_t ts, uint64_t va,
                         unsigned perms, uint32_t ofs, uint64_t ooff)
{
    (void)ctx;
    return (int)joist_map_replace(&k, root, fs, off, 1, ts, va, perms, ofs, ooff);
}

static int k_unmap(void *ctx, uint32_t ts, uint64_t va, uint64_t n)
{
    (void)ctx;
    return joist_unmap_range(&k, root, ts, va, n) != JOIST_OK;
}

static int k_protect(void *ctx, uint32_t ts, uint64_t va, uint64_t n, unsigned perms)
{
    (void)ctx;
    return joist_protect(&k, root, ts, va, n, perms) != JOIST_OK;
}

/* The pool's frame, or its two halves when a test splits it (POOL keeps
 * the first pool_split pages, POOL2 has the rest). */
static uint64_t pool_split = POOL_PAGES;
/* A pool large enough for a region's extent of 1024 pages and its copy
 * (Phase 7 step 9's second follow-up; setup_big): BIG_PAGES pages at
 * BIG_BASE in place of the 48, while big_on. */
#define BIG_BASE 0x40000u
#define BIG_PAGES 2560u
static uint8_t big[BIG_PAGES][JOIST_PAGE_SIZE];
static int big_on;

static uint8_t *k_page(void *ctx, uint32_t fs, uint64_t off)
{
    (void)ctx;
    if (fs == POOL2) {
        off += pool_split;
    } else if (fs != POOL || off >= pool_split) {
        return NULL;
    }
    if (big_on) {
        return off < BIG_PAGES ? big[off] : NULL;
    }
    return off < POOL_PAGES ? pool[off] : NULL;
}

/* Regions (0030): mm's are in root's slots from KREG. */
_Static_assert(MM_KE_NOMEM == JOIST_E_NOMEM && MM_KE_RANGE == JOIST_E_RANGE && MM_R_MAP == JOIST_R_MAP &&
                   MM_QUERY_MAX == JOIST_QUERY_MAX && MM_QUERY_PRESENT == JOIST_QUERY_PRESENT &&
                   MM_QUERY_FRAME == JOIST_QUERY_FRAME && MM_REGION_EXTENTS == JOIST_REGION_EXTENTS &&
                   MM_REGION_TABLES == JOIST_REGION_TABLES,
               "mmlib's copies of the kernel's region constants");
#define KREG 40u

static int k_region_create(void *ctx, uint32_t ts, uint64_t lo, uint32_t tables, unsigned ceil,
                           uint32_t dst)
{
    (void)ctx;
    return (int)joist_region_create(&k, root, ts, lo, tables, ceil, dst);
}

static int k_region_add(void *ctx, uint32_t rs, uint32_t fs, uint64_t off, uint64_t n, uint32_t *ext)
{
    (void)ctx;
    return (int)joist_region_add(&k, root, rs, fs, off, n, ext);
}

static int k_region_map(void *ctx, uint32_t rs, uint32_t ext, uint64_t pg, uint64_t n, uint64_t va,
                        unsigned perms)
{
    (void)ctx;
    return (int)joist_region_map(&k, root, rs, ext, pg, n, va, perms);
}

static int k_query(void *ctx, uint32_t ts, uint64_t va, uint64_t n, uint32_t fs, uint64_t *out)
{
    (void)ctx;
    return (int)joist_map_query(&k, root, ts, va, n, fs, out);
}

static int k_give(void *ctx, uint32_t ts, uint32_t src, uint32_t dst, unsigned mask)
{
    (void)ctx;
    return (int)joist_cap_give(&k, root, ts, src, dst, (joist_rights)mask);
}

static int k_kill(void *ctx, uint32_t slot)
{
    (void)ctx;
    return (int)joist_obj_kill(&k, root, slot);
}

static int k_del(void *ctx, uint32_t slot)
{
    (void)ctx;
    return (int)joist_cap_delete(&k, root, slot);
}

/* The kernel's pending work run, at most finish_steps steps of one unit. */
static unsigned finish_steps = 1000u;

static int k_finish(void *ctx)
{
    (void)ctx;
    for (unsigned i = 0; i < finish_steps; i++) {
        if (joist_continue(&k, 1) != JOIST_BLOCKED) {
            return 1;
        }
    }
    return 0;
}

/* Page tables on demand (0021): runs of MM_TABLE_GROW pages split off the
 * end of GROWF, one more slot from GROW0 each, while grow_left lasts; runs
 * given back (undonate) are lent again first, once the kernel has let them
 * go. Off unless a test turns it on (grow_on), so mm's other tests see a
 * task's first lent frame alone, as before. */
static int grow_on;
static unsigned donates, undonates;
static uint64_t grow_left;
static uint32_t grow_next;
static uint32_t grow_back[8];
static unsigned nback;

static int k_donate(void *ctx, uint32_t ts, uint32_t *run)
{
    (void)ctx;
    donates++;
    if (!grow_on) {
        return JOIST_E_NOMEM;
    }
    for (unsigned i = 0; i < nback; i++) {
        if (joist_space_donate(&k, root, ts, grow_back[i]) == JOIST_OK) {
            *run = grow_back[i];
            grow_back[i] = grow_back[--nback];
            return 0;
        }
    }
    if (grow_left <= MM_TABLE_GROW) {
        return JOIST_E_NOMEM;
    }
    uint32_t r = grow_next;
    if (joist_frame_split(&k, root, GROWF, grow_left - MM_TABLE_GROW, r) != JOIST_OK) {
        return JOIST_E_NOMEM;
    }
    grow_next++;
    grow_left -= MM_TABLE_GROW;
    int e = (int)joist_space_donate(&k, root, ts, r);
    if (e != JOIST_OK) {
        grow_back[nback++] = r;
        return e;
    }
    *run = r;
    return 0;
}

static void k_undonate(void *ctx, uint32_t run)
{
    (void)ctx;
    undonates++;
    if (nback < sizeof grow_back / sizeof grow_back[0]) {
        grow_back[nback++] = run;
    }
}

static const struct mm_kops kops = {
    .ctx = NULL, .map = k_map, .map_replace = k_map_replace, .unmap = k_unmap,
    .protect = k_protect, .page = k_page, .region_create = k_region_create,
    .region_add = k_region_add, .region_map = k_region_map, .query = k_query, .give = k_give,
    .kill = k_kill, .del = k_del, .finish = k_finish, .donate = k_donate, .undonate = k_undonate};

/* ---- the world ---- */

static int clean(void)
{
    char msg[200];
    unsigned n = joist_check_invariants(&k, msg, sizeof msg);
    if (n != 0) {
        fprintf(stderr, "  invariants: %u violation(s), first: %s\n", n, msg);
    }
    unsigned b = mm_check(&m, msg, sizeof msg);
    if (b != 0) {
        fprintf(stderr, "  mm: %u fault(s), first: %s\n", b, msg);
    }
    return n == 0 && b == 0;
}

static void setup(void)
{
    joist_init(&k);
    big_on = 0;
    maps = 0;
    map_fail = 0;
    pool_split = POOL_PAGES;
    grow_on = 0;
    donates = undonates = 0;
    grow_left = 0;
    grow_next = GROW0;
    nback = 0;
    finish_steps = 1000u;
    memset(mem, 0, sizeof mem);
    memset(pool, 0xa5, sizeof pool); /* a page mm hands out must be zeroed */
    k.hooks.page = page;
    if (joist_boot(&k, 128, &root) != JOIST_OK ||
        joist_boot_frame(&k, root, MEM, MEM_BASE, 32) != JOIST_OK ||
        joist_boot_frame(&k, root, POOL, POOL_BASE, POOL_PAGES) != JOIST_OK ||
        joist_boot_frame(&k, root, MEMC, MEM_BASE + 32u, 32) != JOIST_OK ||
        joist_boot_frame(&k, root, MEMD, MEM_BASE + 64u, 32) != JOIST_OK ||
        joist_boot_self(&k, root, SELF) != JOIST_OK || joist_task_create(&k, root, 20, TK) != JOIST_OK ||
        joist_space_donate(&k, root, TK, MEM) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
        return;
    }
    T = k.obj[k.cs[root].slot[TK].obj - 1u].target - 1u;
    mm_init(&m, &kops);
    m.kreg_slot = KREG;
    /* T's tree may have the whole pool (the trees' limits have tests of
     * their own: 0028). */
    if (mm_add_frame(&m, POOL, POOL_PAGES) != MM_OK || mm_task_add(&m, TK, &t) != MM_OK ||
        mm_set_limit(&m, t, 0, WHOLE_POOL, MM_MAX_TASKS) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "mm could not be set up as written", 0);
    }
}

/* C and D, served by mm too, each with its tables' pages: C in T's tree
 * (a clone's child), D a tree of its own. */
static void more_tasks(void)
{
    if (joist_task_create(&k, root, 20, TC) != JOIST_OK || joist_space_donate(&k, root, TC, MEMC) != JOIST_OK ||
        joist_task_create(&k, root, 20, TD) != JOIST_OK || joist_space_donate(&k, root, TD, MEMD) != JOIST_OK ||
        mm_task_add_child(&m, TC, t, &c) != MM_OK || mm_task_add(&m, TD, &d) != MM_OK ||
        mm_set_limit(&m, d, 0, WHOLE_POOL, MM_MAX_TASKS) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
        return;
    }
    C = k.obj[k.cs[root].slot[TC].obj - 1u].target - 1u;
    D = k.obj[k.cs[root].slot[TD].obj - 1u].target - 1u;
}

/* The kernel's entry for page va of space s, 0 if none. */
static uint64_t pte_in(joist_cspace s, uint64_t va)
{
    uint64_t e = k.cs[s].pt_top[va >> JOIST_PT_SHIFT(3)];
    for (unsigned l = 2; e != 0 && l > 0; l--) {
        e = ((const uint64_t *)page(NULL, JOIST_PT_SHADOW(e)))[(va >> JOIST_PT_SHIFT(l)) &
                                                                (JOIST_PT_ENTRIES - 1u)];
    }
    return e == 0 ? 0 : ((const uint64_t *)page(NULL, JOIST_PT_SHADOW(e)))[va & (JOIST_PT_ENTRIES - 1u)];
}

static uint64_t pte(uint64_t va)
{
    return pte_in(T, va);
}

/* The bytes space s sees at page va, through the kernel's entry: NULL if
 * unmapped. */
static uint8_t *seen_in(joist_cspace s, uint64_t va)
{
    uint64_t e = pte_in(s, va);
    if (e == 0) {
        return NULL;
    }
    const struct joist_object *f = &k.obj[JOIST_PTE_FRAME(e)];
    uint64_t pfn = f->base + JOIST_PTE_OFF(e);
    if (big_on) {
        return pfn >= BIG_BASE && pfn < BIG_BASE + BIG_PAGES ? big[pfn - BIG_BASE] : NULL;
    }
    return pfn >= POOL_BASE && pfn < POOL_BASE + POOL_PAGES ? pool[pfn - POOL_BASE] : NULL;
}

static uint8_t *seen(uint64_t va)
{
    return seen_in(T, va);
}

/* ---- tests ---- */

JT_TEST(mm_read_fault_maps_zeroed_pages_around)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 40, MM_W) == MM_OK);
    JT_CHECK(pte(0x400) == 0); /* nothing until touched */
    JT_CHECK(mm_fault(&m, t, 0x402, MM_ACCESS_READ) == 1);
    /* The faulting page and the next ones, up to MM_AROUND, zeroed. */
    for (uint64_t va = 0x402; va < 0x402 + MM_AROUND; va++) {
        uint8_t *b = seen(va);
        JT_CHECK(b != NULL && b[0] == 0 && b[JOIST_PAGE_SIZE - 1u] == 0);
        JT_CHECK((pte(va) & JOIST_PTE_W) != 0); /* the region's permissions */
    }
    JT_CHECK(pte(0x401) == 0 && pte(0x402 + MM_AROUND) == 0);
    JT_CHECK(m.nfree == POOL_PAGES - MM_AROUND);
    /* A read fault next to mapped pages stops at them. */
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1);
    JT_CHECK(pte(0x400) != 0 && pte(0x401) != 0 && m.nfree == POOL_PAGES - MM_AROUND - 2u);
    JT_CHECK(clean());
}

JT_TEST(mm_write_fault_maps_one_page_and_keeps_what_is_written)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_OK);
    JT_CHECK(mm_fault(&m, t, 0x405, MM_ACCESS_WRITE) == 1);
    JT_CHECK(seen(0x405) != NULL && pte(0x404) == 0 && pte(0x406) == 0);
    seen(0x405)[7] = 0x42;
    /* Another thread's fault on the same page finds it there. */
    JT_CHECK(mm_fault(&m, t, 0x405, MM_ACCESS_WRITE) == 1);
    JT_CHECK(seen(0x405)[7] == 0x42 && m.nfree == POOL_PAGES - 1u);
    JT_CHECK(clean());
}

JT_TEST(mm_fault_refused_outside_regions_and_their_permissions)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 4, 0) == MM_OK);    /* read-only */
    JT_REQUIRE(mm_map_anon(&m, t, 0x500, 4, MM_X) == MM_OK); /* read and execute */
    JT_CHECK(mm_fault(&m, t, 0x3ff, MM_ACCESS_READ) == 0);
    JT_CHECK(mm_fault(&m, t, 0x404, MM_ACCESS_READ) == 0);
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 0);
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_EXEC) == 0);
    JT_CHECK(mm_fault(&m, t, 0x500, MM_ACCESS_EXEC) == 1);
    JT_CHECK((pte(0x500) & JOIST_PTE_X) != 0 && (pte(0x500) & JOIST_PTE_W) == 0);
    /* A present page written where the region forbids it. */
    JT_CHECK(mm_fault(&m, t, 0x500, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 0);
    JT_CHECK(m.nfree == POOL_PAGES - 4u && clean());
}

JT_TEST(mm_fault_refusals_name_their_code)
{
    /* 0027: what mm passes on, and with which code. Outside every region:
     * SEGV_MAPERR; a region that forbids the access, or a guard:
     * SEGV_ACCERR; a fault mm serves: none, even when it can't (pool
     * empty: mm.c then passes SIGBUS's BUS_ADRERR, the owner's choice of
     * 2026-11-21). The question changes nothing. */
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 4, 0) == MM_OK);       /* read-only */
    JT_REQUIRE(mm_map_anon(&m, t, 0x500, 4, MM_X) == MM_OK);    /* read and execute */
    JT_REQUIRE(mm_map_anon(&m, t, 0x600, 1, MM_NONE) == MM_OK); /* a guard */
    JT_REQUIRE(mm_map_anon(&m, t, 0x700, 2u * POOL_PAGES, MM_W) == MM_OK);
    maps = 0;
    JT_CHECK(mm_fault_refusal(&m, t, 0x3ff, MM_ACCESS_READ) == MM_REFUSE_MAPERR);
    JT_CHECK(mm_fault_refusal(&m, t, 0x404, MM_ACCESS_WRITE) == MM_REFUSE_MAPERR);
    JT_CHECK(mm_fault_refusal(&m, t, 0x400, MM_ACCESS_WRITE) == MM_REFUSE_ACCERR);
    JT_CHECK(mm_fault_refusal(&m, t, 0x400, MM_ACCESS_EXEC) == MM_REFUSE_ACCERR);
    JT_CHECK(mm_fault_refusal(&m, t, 0x500, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == MM_REFUSE_ACCERR);
    JT_CHECK(mm_fault_refusal(&m, t, 0x600, MM_ACCESS_READ) == MM_REFUSE_ACCERR);
    JT_CHECK(mm_fault_refusal(&m, t, 0x400, MM_ACCESS_READ) == 0);
    JT_CHECK(mm_fault_refusal(&m, t, 0x500, MM_ACCESS_EXEC) == 0);
    JT_CHECK(mm_fault_refusal(&m, t, 0x700, MM_ACCESS_WRITE) == 0);
    JT_CHECK(mm_fault_refusal(&m, MM_MAX_TASKS, 0x400, MM_ACCESS_READ) == 0); /* not a task */
    JT_CHECK(maps == 0 && m.nfree == POOL_PAGES);
    /* Every fault it names is one mm_fault refuses. */
    JT_CHECK(mm_fault(&m, t, 0x3ff, MM_ACCESS_READ) == 0 && mm_fault(&m, t, 0x600, MM_ACCESS_READ) == 0 &&
             mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 0);
    /* The pool empty: refused, but not for what the task asked. */
    for (uint64_t va = 0x700; va < 0x700 + POOL_PAGES; va++) {
        JT_REQUIRE(mm_fault(&m, t, va, MM_ACCESS_WRITE) == 1);
    }
    JT_CHECK(mm_fault(&m, t, 0x700 + POOL_PAGES, MM_ACCESS_WRITE) == 0 &&
             mm_fault_refusal(&m, t, 0x700 + POOL_PAGES, MM_ACCESS_WRITE) == 0);
    JT_CHECK(clean());
}

JT_TEST(mm_map_anon_refusals)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_OK);
    JT_CHECK(mm_map_anon(&m, t, 0x407, 2, MM_W) == MM_E_STATE); /* overlaps */
    JT_CHECK(mm_map_anon(&m, t, 0x408, 0, MM_W) == MM_E_RANGE);
    JT_CHECK(mm_map_anon(&m, t, UINT64_MAX, 2, MM_W) == MM_E_RANGE);
    JT_CHECK(mm_map_anon(&m, t, 0x408, 1, MM_W | MM_X) == MM_E_RANGE); /* W^X */
    JT_CHECK(mm_map_anon(&m, t, 0x408, 1, 0x8u) == MM_E_RANGE); /* unknown */
    JT_CHECK(mm_map_anon(&m, t + 1u, 0x408, 1, MM_W) == MM_E_STATE); /* not served */
    for (unsigned i = 1; i < MM_REGIONS; i++) {
        JT_REQUIRE(mm_map_anon(&m, t, 0x1000u + 16u * i, 4, 0) == MM_OK);
    }
    JT_CHECK(mm_map_anon(&m, t, 0x2000, 4, 0) == MM_E_NOMEM); /* the table is full */
    JT_CHECK(clean());
}

JT_TEST(mm_unmap_splits_regions_and_frees_pages)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 16, MM_W) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1); /* all 16 */
    JT_REQUIRE(m.nfree == POOL_PAGES - 16u);
    JT_CHECK(mm_unmap(&m, t, 0x404, 4) == MM_OK); /* a hole in the middle */
    for (uint64_t va = 0x400; va < 0x410; va++) {
        JT_CHECK((pte(va) != 0) == (va < 0x404 || va >= 0x408));
    }
    JT_CHECK(m.nfree == POOL_PAGES - 12u);
    JT_CHECK(mm_fault(&m, t, 0x405, MM_ACCESS_READ) == 0); /* the hole is no region now */
    /* Unmapping where nothing is: fine, nothing changes. */
    JT_CHECK(mm_unmap(&m, t, 0x2000, 8) == MM_OK);
    /* Across a table's span (two kernel calls), and the regions' edges. */
    JT_REQUIRE(mm_map_anon(&m, t, MM_SPAN - 4u, 8, MM_W) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, MM_SPAN - 4u, MM_ACCESS_READ) == 1);
    JT_CHECK(pte(MM_SPAN - 1u) != 0 && pte(MM_SPAN) == 0); /* stops at the span */
    JT_REQUIRE(mm_fault(&m, t, MM_SPAN, MM_ACCESS_READ) == 1);
    JT_CHECK(pte(MM_SPAN - 1u) != 0 && pte(MM_SPAN + 3u) != 0);
    JT_CHECK(mm_unmap(&m, t, MM_SPAN - 4u, 8) == MM_OK);
    JT_CHECK(pte(MM_SPAN - 1u) == 0 && pte(MM_SPAN + 3u) == 0);
    JT_CHECK(m.nfree == POOL_PAGES - 12u && clean());
}

JT_TEST(mm_unmap_refused_when_a_split_has_no_room)
{
    setup();
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        JT_REQUIRE(mm_map_anon(&m, t, 0x1000u + 16u * i, 8, 0) == MM_OK);
    }
    JT_CHECK(mm_unmap(&m, t, 0x1002, 2) == MM_E_NOMEM); /* would split, no free entry */
    JT_CHECK(mm_unmap(&m, t, 0x1000, 8) == MM_OK);      /* a whole region: fine */
    JT_CHECK(mm_unmap(&m, t, 0x1012, 2) == MM_OK);      /* now there is room */
    JT_CHECK(clean());
}

JT_TEST(mm_protect_changes_regions_and_mapped_pages)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 16, MM_W) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1);
    JT_CHECK(mm_protect(&m, t, 0x404, 4, 0) == MM_OK);
    for (uint64_t va = 0x400; va < 0x410; va++) {
        JT_CHECK(((pte(va) & JOIST_PTE_W) != 0) == (va < 0x404 || va >= 0x408));
    }
    JT_CHECK(mm_fault(&m, t, 0x405, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 0);
    JT_CHECK(mm_protect(&m, t, 0x404, 4, MM_W) == MM_OK); /* back */
    JT_CHECK((pte(0x405) & JOIST_PTE_W) != 0);
    /* The whole range must be in regions; W^X refused. */
    JT_CHECK(mm_protect(&m, t, 0x40c, 8, 0) == MM_E_STATE);
    JT_CHECK(mm_protect(&m, t, 0x400, 2, MM_W | MM_X) == MM_E_RANGE);
    JT_CHECK(clean());
}

JT_TEST(mm_pool_runs_out_and_the_fault_ends_the_thread)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 2u * POOL_PAGES, MM_W) == MM_OK);
    for (uint64_t va = 0x400; va < 0x400 + POOL_PAGES; va++) {
        JT_REQUIRE(mm_fault(&m, t, va, MM_ACCESS_WRITE) == 1);
    }
    JT_CHECK(m.nfree == 0);
    JT_CHECK(mm_fault(&m, t, 0x400 + POOL_PAGES, MM_ACCESS_WRITE) == 0);
    JT_CHECK(pte(0x400 + POOL_PAGES) == 0 && clean());
}

JT_TEST(mm_task_gone_frees_its_pages)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1);
    JT_REQUIRE(m.nfree == POOL_PAGES - 8u);
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK);
    mm_task_gone(&m, t);
    JT_CHECK(m.nfree == POOL_PAGES && !m.task[t].live);
    JT_CHECK(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_E_STATE);
    JT_CHECK(clean());
}

/* ---- part B: clone, copy on write, sharing ---- */

/* T with 4 written pages at 0x400 (bytes 0x11, 0x12, ...). */
static void t_with_pages(void)
{
    more_tasks();
    if (mm_map_anon(&m, t, 0x400, 8, MM_W) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "map_anon", 0);
        return;
    }
    for (uint64_t i = 0; i < 4; i++) {
        if (mm_fault(&m, t, 0x400 + i, MM_ACCESS_WRITE) != 1) {
            jt_fail(__FILE__, __LINE__, "fault", 0);
            return;
        }
        seen(0x400 + i)[0] = (uint8_t)(0x11u + i);
    }
}

JT_TEST(mm_clone_maps_the_pages_read_only_into_the_child)
{
    setup();
    t_with_pages();
    uint32_t used = POOL_PAGES - m.nfree;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    for (uint64_t i = 0; i < 4; i++) {
        uint64_t pe = pte(0x400 + i);
        uint64_t ce = pte_in(C, 0x400 + i);
        /* The same page, read-only in both. */
        JT_CHECK(pe != 0 && ce != 0 && JOIST_PTE_FRAME(pe) == JOIST_PTE_FRAME(ce) &&
                 JOIST_PTE_OFF(pe) == JOIST_PTE_OFF(ce));
        JT_CHECK((pe & JOIST_PTE_W) == 0 && (ce & JOIST_PTE_W) == 0);
        JT_CHECK(seen_in(C, 0x400 + i)[0] == 0x11u + i);
    }
    JT_CHECK(POOL_PAGES - m.nfree == used); /* nothing copied yet */
    JT_CHECK(pte_in(C, 0x404) == 0 && m.task[c].reg[0].n != 0); /* the regions too */
    JT_CHECK(clean());
}

JT_TEST(mm_cow_write_copies_then_upgrades_the_last)
{
    setup();
    t_with_pages();
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    uint32_t used = POOL_PAGES - m.nfree;
    /* The child writes: it gets a copy, the parent keeps the original. */
    JT_CHECK(mm_fault(&m, c, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1);
    JT_CHECK((pte_in(C, 0x401) & JOIST_PTE_W) != 0 && POOL_PAGES - m.nfree == used + 1u);
    JT_CHECK(seen_in(C, 0x401)[0] == 0x12 && seen(0x401)[0] == 0x12);
    seen_in(C, 0x401)[0] = 0x99;
    JT_CHECK(seen(0x401)[0] == 0x12); /* not the parent's */
    /* The parent writes the same page: now its last reference, so no copy. */
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1);
    JT_CHECK((pte(0x401) & JOIST_PTE_W) != 0 && POOL_PAGES - m.nfree == used + 1u);
    /* A page still shared stays read-only for the other. */
    JT_CHECK(mm_fault(&m, t, 0x402, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1);
    JT_CHECK((pte_in(C, 0x402) & JOIST_PTE_W) == 0 && seen_in(C, 0x402)[0] == 0x13);
    JT_CHECK(clean());
}

JT_TEST(mm_clone_refusals)
{
    setup();
    t_with_pages();
    JT_CHECK(mm_clone(&m, t, t) == MM_E_STATE);
    JT_REQUIRE(mm_map_anon(&m, c, 0x800, 1, 0) == MM_OK);
    JT_CHECK(mm_clone(&m, t, c) == MM_E_STATE); /* not a new task */
    JT_CHECK(mm_clone(&m, t, d + 1u) == MM_E_STATE);
    JT_CHECK(clean());
}

JT_TEST(mm_share_maps_the_same_pages_and_keeps_them_shared_in_a_clone)
{
    setup();
    t_with_pages();
    JT_REQUIRE(mm_share(&m, t, 0x401, 3, d, 0x900) == MM_OK); /* 0x401-0x403, all mapped */
    for (uint64_t i = 0; i < 3; i++) {
        uint64_t te = pte(0x401 + i);
        uint64_t de = pte_in(D, 0x900 + i);
        JT_CHECK(te != 0 && de != 0 && JOIST_PTE_FRAME(te) == JOIST_PTE_FRAME(de) &&
                 JOIST_PTE_OFF(te) == JOIST_PTE_OFF(de) && (de & JOIST_PTE_W) != 0);
    }
    seen_in(D, 0x900)[1] = 0x77;
    JT_CHECK(seen(0x401)[1] == 0x77); /* one page */
    /* A clone of T maps the shared pages writable, still the same page;
     * the private one read-only. */
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK((pte_in(C, 0x401) & JOIST_PTE_W) != 0 && seen_in(C, 0x401)[1] == 0x77);
    JT_CHECK((pte_in(C, 0x400) & JOIST_PTE_W) == 0 && (pte(0x400) & JOIST_PTE_W) == 0);
    seen_in(C, 0x402)[2] = 0x55;
    JT_CHECK(seen(0x402)[2] == 0x55 && seen_in(D, 0x901)[2] == 0x55);
    /* A write fault on a shared page that isn't writable: made so, no copy. */
    JT_REQUIRE(joist_protect(&k, root, TK, 0x401, 1, 0) == JOIST_OK);
    uint32_t used = POOL_PAGES - m.nfree;
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1);
    JT_CHECK((pte(0x401) & JOIST_PTE_W) != 0 && POOL_PAGES - m.nfree == used);
    JT_CHECK(clean());
}

JT_TEST(mm_share_copies_a_cow_page_first_and_makes_missing_ones)
{
    setup();
    t_with_pages();
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK); /* T's pages now COW-shared with C */
    uint32_t used = POOL_PAGES - m.nfree;
    JT_REQUIRE(mm_share(&m, t, 0x403, 3, d, 0x900) == MM_OK); /* 0x403 COW; 0x404-5 absent */
    JT_CHECK(POOL_PAGES - m.nfree == used + 3u); /* a copy and two new pages */
    JT_CHECK(seen(0x403)[0] == 0x14 && seen_in(C, 0x403)[0] == 0x14);
    seen(0x403)[0] = 0x66;
    JT_CHECK(seen_in(D, 0x900)[0] == 0x66 && seen_in(C, 0x403)[0] == 0x14); /* C keeps its own */
    JT_CHECK(pte(0x404) != 0 && pte_in(D, 0x901) != 0 && seen_in(D, 0x902)[0] == 0);
    JT_CHECK(clean());
}

JT_TEST(mm_share_refusals_and_unmapping_one_side)
{
    setup();
    t_with_pages();
    JT_CHECK(mm_share(&m, t, 0x406, 4, d, 0x900) == MM_E_STATE); /* past T's region */
    JT_CHECK(mm_share(&m, t, 0x3ff, 2, d, 0x900) == MM_E_STATE); /* starts outside */
    JT_CHECK(mm_share(&m, t, 0x400, 2, t, 0x900) == MM_E_STATE); /* itself */
    JT_REQUIRE(mm_map_anon(&m, d, 0x901, 1, 0) == MM_OK);
    JT_CHECK(mm_share(&m, t, 0x400, 2, d, 0x900) == MM_E_STATE); /* D has a region there */
    JT_CHECK(mm_share(&m, t, 0x400, 0, d, 0x700) == MM_E_RANGE);
    JT_REQUIRE(mm_share(&m, t, 0x400, 2, d, 0x700) == MM_OK);
    /* T unmaps its side: D keeps the pages and what is in them. */
    uint32_t used = POOL_PAGES - m.nfree;
    JT_REQUIRE(mm_unmap(&m, t, 0x400, 2) == MM_OK);
    JT_CHECK(pte(0x400) == 0 && seen_in(D, 0x700)[0] == 0x11 && POOL_PAGES - m.nfree == used);
    JT_REQUIRE(mm_unmap(&m, d, 0x700, 2) == MM_OK);
    JT_CHECK(POOL_PAGES - m.nfree == used - 2u);
    JT_CHECK(clean());
}

/* ---- runs: contiguous pages mapped with one call ---- */

/* mm's records of task ti and space s's mappings agree over [lo, hi): a
 * page is mapped exactly where mm has a record of it, and is the page the
 * record names. */
static int agrees(uint32_t ti, joist_cspace s, uint64_t lo, uint64_t hi)
{
    const struct mm_task *tk = &m.task[ti];
    for (uint64_t va = lo; va < hi; va++) {
        const uint8_t *want = NULL;
        for (uint32_t i = 0; i < tk->nmap; i++) {
            if (tk->map[i].va == va) {
                const struct mm_page *g = &m.pg[tk->map[i].page];
                want = k_page(NULL, m.frame[g->frame].slot, g->off);
            }
        }
        if (seen_in(s, va) != want) {
            fprintf(stderr, "  page %llx: mm's records and the kernel's differ\n",
                    (unsigned long long)va);
            return 0;
        }
    }
    return 1;
}

/* mm's pool in two frames, the first of `first` pages. Its free list is
 * put in page order across both (as pages given back in order leave it),
 * so a read fault's pages go on from one frame into the other. */
static void two_frames(uint64_t first)
{
    pool_split = first;
    mm_init(&m, &kops);
    if (joist_frame_split(&k, root, POOL, first, POOL2) != JOIST_OK ||
        mm_add_frame(&m, POOL, first) != MM_OK ||
        mm_add_frame(&m, POOL2, POOL_PAGES - first) != MM_OK || mm_task_add(&m, TK, &t) != MM_OK ||
        mm_set_limit(&m, t, 0, WHOLE_POOL, MM_MAX_TASKS) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "mm could not be set up as written", 0);
        return;
    }
    for (uint32_t p = 0; p < POOL_PAGES; p++) {
        m.pg[p].next = p + 1u < POOL_PAGES ? p + 2u : 0;
    }
    m.free = 1;
}

JT_TEST(mm_read_fault_maps_its_pages_in_one_call)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 40, MM_W) == MM_OK);
    JT_CHECK(mm_fault(&m, t, 0x402, MM_ACCESS_READ) == 1);
    JT_CHECK(maps == 1); /* 16 pages, one run */
    /* Unmapped, asked for and read again: the pages come back in order,
     * still one run. */
    JT_REQUIRE(mm_unmap(&m, t, 0x400, 40) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 40, MM_W) == MM_OK);
    maps = 0;
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1 && maps == 1);
    for (uint64_t i = 0; i < MM_AROUND; i++) {
        JT_CHECK(JOIST_PTE_OFF(pte(0x400 + i)) == i);
    }
    JT_CHECK(agrees(t, T, 0x3f0, 0x430) && clean());
}

JT_TEST(mm_runs_stop_at_a_frame)
{
    setup();
    two_frames(3);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 40, MM_W) == MM_OK);
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1);
    JT_CHECK(maps == 2); /* 3 pages in one frame, 13 in the other */
    JT_CHECK(JOIST_PTE_FRAME(pte(0x402)) != JOIST_PTE_FRAME(pte(0x403)));
    JT_CHECK(JOIST_PTE_OFF(pte(0x403)) == 0 && pte(0x40f) != 0 && pte(0x410) == 0);
    JT_CHECK(agrees(t, T, 0x3f0, 0x430) && clean());
}

JT_TEST(mm_clone_runs_stop_at_gaps_permissions_and_spans)
{
    setup();
    more_tasks();
    /* Pages 0 and 1 at 0x400, 2 at 0x403: consecutive in the pool, not in
     * the task. */
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_fault(&m, t, 0x403, MM_ACCESS_WRITE) == 1);
    /* Pages 3 to 6 at 0x408: consecutive, but the child maps the first two
     * read-only and the others executable. */
    JT_REQUIRE(mm_map_anon(&m, t, 0x408, 2, MM_W) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x40a, 2, MM_X) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, 0x408, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_fault(&m, t, 0x409, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_fault(&m, t, 0x40a, MM_ACCESS_READ) == 1); /* both */
    /* Pages 7 to 10 across a table's span. */
    JT_REQUIRE(mm_map_anon(&m, t, MM_SPAN - 2u, 4, MM_W) == MM_OK);
    for (uint64_t va = MM_SPAN - 2u; va < MM_SPAN + 2u; va++) {
        JT_REQUIRE(mm_fault(&m, t, va, MM_ACCESS_WRITE) == 1);
    }
    maps = 0;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(maps == 6); /* 0-1, 2; 3-4, 5-6; 7-8, 9-10 */
    JT_CHECK((pte_in(C, 0x409) & (JOIST_PTE_W | JOIST_PTE_X)) == 0);
    JT_CHECK((pte_in(C, 0x40a) & JOIST_PTE_X) != 0 && (pte_in(C, 0x40a) & JOIST_PTE_W) == 0);
    JT_CHECK(agrees(c, C, 0x3f0, 0x410) && agrees(c, C, MM_SPAN - 4u, MM_SPAN + 4u));
    JT_CHECK(agrees(t, T, 0x3f0, 0x410) && agrees(t, T, MM_SPAN - 4u, MM_SPAN + 4u) && clean());
}

JT_TEST(mm_share_maps_runs_into_both)
{
    setup();
    t_with_pages(); /* pages 0-3 at 0x400 */
    maps = 0;
    JT_REQUIRE(mm_share(&m, t, 0x400, 8, d, 0x900) == MM_OK);
    JT_CHECK(maps == 2); /* T's 4 new pages, then D's 8 */
    JT_CHECK(agrees(t, T, 0x3f0, 0x410) && agrees(d, D, 0x8f0, 0x910) && clean());
}

JT_TEST(mm_read_fault_run_fails_part_way)
{
    setup();
    two_frames(3);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 40, MM_W) == MM_OK);
    /* The second run fails: the first is there, with the faulting page. */
    map_fail = 2;
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1);
    JT_CHECK(pte(0x402) != 0 && pte(0x403) == 0 && m.task[t].nmap == 3);
    JT_CHECK(m.nfree == POOL_PAGES - 3u && agrees(t, T, 0x3f0, 0x430) && clean());
    /* The first fails: nothing is there, and the thread ends. */
    maps = 0;
    map_fail = 1;
    JT_CHECK(mm_fault(&m, t, 0x410, MM_ACCESS_READ) == 0);
    JT_CHECK(pte(0x410) == 0 && m.task[t].nmap == 3 && m.nfree == POOL_PAGES - 3u);
    JT_CHECK(agrees(t, T, 0x3f0, 0x430) && clean());
    /* And the next fault maps them. */
    JT_CHECK(mm_fault(&m, t, 0x410, MM_ACCESS_READ) == 1 && pte(0x41f) != 0);
    JT_CHECK(agrees(t, T, 0x3f0, 0x430) && clean());
}

JT_TEST(mm_clone_run_fails_part_way)
{
    setup();
    more_tasks();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_OK);
    JT_REQUIRE(mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_fault(&m, t, 0x403, MM_ACCESS_WRITE) == 1);
    maps = 0;
    map_fail = 2; /* the child's second run */
    JT_CHECK(mm_clone(&m, t, c) == MM_E_KERNEL);
    JT_CHECK(m.task[c].nmap == 2 && pte_in(C, 0x401) != 0 && pte_in(C, 0x403) == 0);
    JT_CHECK(agrees(c, C, 0x3f0, 0x410) && clean());
}

JT_TEST(mm_share_run_fails_part_way)
{
    /* D's run fails: T's side is done, D has nothing. */
    setup();
    t_with_pages();
    maps = 0;
    map_fail = 2;
    JT_CHECK(mm_share(&m, t, 0x402, 4, d, 0x900) == MM_E_KERNEL);
    JT_CHECK(pte(0x405) != 0 && pte_in(D, 0x900) == 0 && m.task[d].nmap == 0);
    JT_CHECK(agrees(t, T, 0x3f0, 0x410) && agrees(d, D, 0x8f0, 0x910) && clean());
    /* T's run fails: its new pages are not there, nor in mm's records. */
    setup();
    t_with_pages();
    uint32_t free_before = m.nfree;
    maps = 0;
    map_fail = 1;
    JT_CHECK(mm_share(&m, t, 0x402, 4, d, 0x900) == MM_E_KERNEL);
    JT_CHECK(pte(0x404) == 0 && m.task[t].nmap == 4 && m.nfree == free_before);
    JT_CHECK(agrees(t, T, 0x3f0, 0x410) && agrees(d, D, 0x8f0, 0x910) && clean());
}

/* ---- MM_NONE: no access, and guard pages (0024) ---- */

JT_TEST(mm_none_refuses_every_access_and_cannot_be_mapped_over)
{
    setup();
    more_tasks();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 4, MM_NONE) == MM_OK);
    maps = 0;
    for (uint64_t va = 0x400; va < 0x404; va++) {
        JT_CHECK(mm_fault(&m, t, va, MM_ACCESS_READ) == 0);
        JT_CHECK(mm_fault(&m, t, va, MM_ACCESS_WRITE) == 0);
        JT_CHECK(mm_fault(&m, t, va, MM_ACCESS_EXEC) == 0);
        JT_CHECK(pte(va) == 0);
    }
    JT_CHECK(m.nfree == POOL_PAGES && maps == 0); /* nothing taken, nothing asked of the kernel */
    /* A guard stays: nothing is mapped over it. */
    JT_CHECK(mm_map_anon(&m, t, 0x402, 1, MM_W) == MM_E_STATE);
    /* Alone only. */
    JT_CHECK(mm_map_anon(&m, t, 0x500, 1, MM_NONE | MM_W) == MM_E_RANGE);
    JT_CHECK(mm_map_anon(&m, t, 0x500, 1, MM_NONE | MM_X) == MM_E_RANGE);
    JT_CHECK(mm_protect(&m, t, 0x400, 1, MM_NONE | MM_W) == MM_E_RANGE);
    JT_CHECK(mm_share(&m, t, 0x400, 2, d, 0x900) == MM_E_STATE); /* no pages to share */
    JT_CHECK(clean());
}

JT_TEST(mm_protect_none_and_back_keeps_the_contents)
{
    setup();
    t_with_pages();
    uint32_t free_before = m.nfree;
    JT_REQUIRE(mm_protect(&m, t, 0x401, 2, MM_NONE) == MM_OK);
    JT_CHECK(pte(0x400) != 0 && pte(0x401) == 0 && pte(0x402) == 0 && pte(0x403) != 0);
    JT_CHECK(m.nfree == free_before && m.task[t].nmap == 4); /* mm keeps them */
    maps = 0;
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_READ) == 0);
    JT_CHECK(mm_fault(&m, t, 0x402, MM_ACCESS_WRITE) == 0);
    JT_CHECK(maps == 0 && clean()); /* refused by mm, not by the kernel */
    /* Back: mapped again at the first fault, holding what they held. */
    JT_REQUIRE(mm_protect(&m, t, 0x401, 2, MM_W) == MM_OK);
    JT_CHECK(pte(0x401) == 0);
    /* The kernel refusing (not "already there"): the thread is ended, not
     * resumed to fault again for ever; the page is kept. */
    maps = 0;
    map_fail = 1;
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_READ) == 0);
    JT_CHECK(pte(0x401) == 0 && m.task[t].nmap == 4);
    map_fail = 0;
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_READ) == 1);
    JT_CHECK(seen(0x401) != NULL && seen(0x401)[0] == 0x12u && (pte(0x401) & JOIST_PTE_W) != 0);
    JT_CHECK(mm_fault(&m, t, 0x402, MM_ACCESS_WRITE) == 1);
    JT_CHECK(seen(0x402) != NULL && seen(0x402)[0] == 0x13u);
    /* Another thread's fault on a page mapped since: resumed. */
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_READ) == 1);
    JT_CHECK(m.nfree == free_before && clean());
}

JT_TEST(mm_none_pages_kept_across_a_clone_then_copied_on_write)
{
    setup();
    t_with_pages();
    JT_REQUIRE(mm_protect(&m, t, 0x400, 4, MM_NONE) == MM_OK);
    uint32_t free_before = m.nfree;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(pte_in(C, 0x400) == 0 && m.task[c].nmap == 4 && m.nfree == free_before);
    JT_CHECK(mm_fault(&m, c, 0x400, MM_ACCESS_READ) == 0);
    JT_CHECK(clean());
    /* The child makes them accessible: shared until written. */
    JT_REQUIRE(mm_protect(&m, c, 0x400, 4, MM_W) == MM_OK);
    JT_CHECK(mm_fault(&m, c, 0x401, MM_ACCESS_WRITE) == 1); /* back, read-only: shared */
    JT_CHECK(seen_in(C, 0x401)[0] == 0x12u && (pte_in(C, 0x401) & JOIST_PTE_W) == 0);
    JT_CHECK(mm_fault(&m, c, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1); /* copied */
    JT_CHECK(m.nfree == free_before - 1u && (pte_in(C, 0x401) & JOIST_PTE_W) != 0);
    seen_in(C, 0x401)[0] = 0x77u;
    /* The parent's is as it was; and SHARE copies a COW page the kernel
     * doesn't map (the parent's range made accessible, never faulted). */
    JT_REQUIRE(mm_protect(&m, t, 0x400, 4, MM_W) == MM_OK);
    JT_CHECK(pte(0x400) == 0);
    JT_CHECK(mm_share(&m, t, 0x400, 2, d, 0x900) == MM_OK);
    JT_CHECK(seen(0x400) != NULL && seen(0x400)[0] == 0x11u);
    JT_CHECK(seen_in(D, 0x900)[0] == 0x11u && seen_in(D, 0x901)[0] == 0x12u);
    JT_CHECK(seen_in(C, 0x401)[0] == 0x77u);
    JT_CHECK(pte(0x401) == 0); /* its last reference: nothing to copy, mapped at its fault */
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_READ) == 1 && seen(0x401)[0] == 0x12u);
    JT_CHECK(clean());
}

/* ---- Phase 5 step 3: region capabilities (0030) ---- */

/* A region of one table at LO in T, its capability in T's slot RS. */
#define LO (4u * JOIST_PT_ENTRIES)
#define RS 9u

JT_TEST(mm_region_new_gives_the_task_map_alone)
{
    setup();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 8, MM_W) == MM_OK);
    /* Refusals: a range off a table, no tables or too many, an unknown
     * permission, over anonymous memory; nothing made. */
    JT_CHECK(mm_region_new(&m, t, LO + 1u, 1, MM_W, RS) == MM_E_RANGE);
    JT_CHECK(mm_region_new(&m, t, LO, 0, MM_W, RS) == MM_E_RANGE);
    JT_CHECK(mm_region_new(&m, t, LO, MM_REGION_TABLES + 1u, MM_W, RS) == MM_E_RANGE);
    JT_CHECK(mm_region_new(&m, t, LO, 1, MM_NONE, RS) == MM_E_RANGE);
    JT_CHECK(mm_region_new(&m, t, 0, 4, MM_W, RS) == MM_E_STATE); /* meets 0x400 */
    JT_CHECK(mm_region_new(&m, 7, LO, 1, MM_W, RS) == MM_E_STATE); /* no such task */
    JT_CHECK(k.cs[T].slot[RS].obj == 0 && k.cs[root].slot[KREG].obj == 0);
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    const struct joist_cap *rc = joist__slot_c(&k, T, RS);
    JT_CHECK(rc != NULL && rc->type == JOIST_OBJ_REGION && rc->rights == JOIST_R_MAP);
    /* The same slot again, a range meeting it, the slot taken in T. */
    JT_CHECK(mm_region_new(&m, t, LO + JOIST_PT_ENTRIES, 1, MM_W, RS) == MM_E_STATE);
    JT_CHECK(mm_region_new(&m, t, LO, 1, MM_W, RS + 1u) == MM_E_STATE);
    JT_REQUIRE(joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, RS + 2u) == JOIST_OK);
    JT_CHECK(mm_region_new(&m, t, LO + JOIST_PT_ENTRIES, 1, MM_W, RS + 2u) == MM_E_STATE);
    JT_CHECK(k.cs[root].slot[KREG + 1u].obj == 0); /* the region it made, gone */
    /* Anonymous memory can't be asked for in it. */
    JT_CHECK(mm_map_anon(&m, t, LO + 4u, 2, MM_W) == MM_E_STATE);
    /* T emptied the slot itself: mm still has the region by that slot. */
    JT_REQUIRE(joist_cap_delete(&k, T, RS) == JOIST_OK);
    JT_CHECK(mm_region_new(&m, t, LO + 2u * JOIST_PT_ENTRIES, 1, MM_W, RS) == MM_E_STATE);
    JT_CHECK(clean());
}

JT_TEST(mm_region_grow_gives_zeroed_runs_the_task_maps_itself)
{
    setup();
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x0 = 9;
    uint32_t x1 = 9;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 4, &x0) == MM_OK && x0 == 0);
    JT_REQUIRE(mm_region_grow(&m, t, RS, 3, &x1) == MM_OK && x1 == 1);
    JT_CHECK(m.nfree == POOL_PAGES - 7u && m.task[t].rpages == 7u);
    /* T maps them, by its own capability, without asking mm. */
    JT_CHECK(joist_region_map(&k, T, RS, 0, 0, 4, LO, JOIST_MAP_W) == JOIST_OK);
    JT_CHECK(joist_region_map(&k, T, RS, 1, 1, 2, LO + 100u, 0) == JOIST_OK);
    for (unsigned i = 0; i < 4; i++) {
        uint8_t *b = seen(LO + i);
        JT_CHECK(b != NULL && b[0] == 0 && b[JOIST_PAGE_SIZE - 1u] == 0); /* zeroed, not 0xa5 */
    }
    JT_CHECK(seen(LO + 100u) != NULL && seen(LO + 100u)[7] == 0);
    /* MAP alone: T can't grow it itself, nor map outside it. */
    JT_CHECK(joist_region_add(&k, T, RS, RS, 0, 1, &x1) != JOIST_OK);
    JT_CHECK(joist_region_map(&k, T, RS, 0, 0, 1, LO + JOIST_PT_ENTRIES, 0) == JOIST_E_RANGE);
    /* Refusals: no pages, more than the pool has, past 8 extents, an
     * unknown slot. */
    JT_CHECK(mm_region_grow(&m, t, RS, 0, &x1) == MM_E_RANGE);
    JT_CHECK(mm_region_grow(&m, t, RS, POOL_PAGES, &x1) == MM_E_NOMEM);
    JT_CHECK(mm_region_grow(&m, t, RS + 1u, 1, &x1) == MM_E_STATE);
    for (unsigned i = 2; i < MM_REGION_EXTENTS; i++) {
        JT_REQUIRE(mm_region_grow(&m, t, RS, 1, &x1) == MM_OK && x1 == i);
    }
    JT_CHECK(mm_region_grow(&m, t, RS, 1, &x1) == MM_E_NOMEM);
    JT_CHECK(clean());
}

JT_TEST(mm_region_grow_needs_a_run_in_one_frame)
{
    setup();
    /* The pool in pieces: all of it taken by anonymous memory, then two
     * pages apart given back. */
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, POOL_PAGES, MM_W) == MM_OK);
    for (uint64_t i = 0; i < POOL_PAGES; i++) {
        JT_REQUIRE(mm_fault(&m, t, 0x400 + i, MM_ACCESS_WRITE) == 1);
    }
    JT_REQUIRE(mm_unmap(&m, t, 0x400 + 3u, 1) == MM_OK);
    JT_REQUIRE(mm_unmap(&m, t, 0x400 + 7u, 1) == MM_OK);
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_CHECK(m.nfree == 2u && mm_region_grow(&m, t, RS, 2, &x) == MM_E_NOMEM);
    JT_REQUIRE(mm_region_grow(&m, t, RS, 1, &x) == MM_OK);
    JT_CHECK(clean());
}

JT_TEST(mm_region_grow_runs_stay_in_one_frame)
{
    /* The pool as two frames of 24 pages: no run of 30 in either. */
    setup();
    two_frames(24u);
    m.kreg_slot = KREG;
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_CHECK(mm_region_grow(&m, t, RS, 30, &x) == MM_E_NOMEM && m.nfree == POOL_PAGES);
    JT_CHECK(mm_region_grow(&m, t, RS, 24, &x) == MM_OK && mm_region_grow(&m, t, RS, 24, &x) == MM_OK);
    JT_CHECK(clean());
}

/* The free list after a run is taken (Phase 7 step 7: run_take stops at the
 * last page it takes): the pages of the run, wherever they were on the
 * list (its head, its middle, its end), are off it, every other page is on
 * it still, in the order it had. */
static unsigned free_list(uint32_t *out, unsigned max)
{
    unsigned n = 0;
    for (uint32_t p = m.free; p != 0 && n < max; p = m.pg[p - 1u].next) {
        out[n++] = p - 1u;
    }
    return n;
}

JT_TEST(mm_region_grow_takes_its_run_off_the_free_list_and_no_other_page)
{
    static uint32_t before[POOL_PAGES + 1u];
    static uint32_t after[POOL_PAGES + 1u];
    /* Where the run's pages lie on the list: at its head (the pool as
     * made), then scattered with the last page of the run the list's last
     * (the pool taken whole and given back in an order that puts them so),
     * and in its middle. */
    for (unsigned shape = 0; shape < 3u; shape++) {
        setup();
        if (shape != 0) {
            JT_REQUIRE(mm_map_anon(&m, t, 0x400, POOL_PAGES, MM_W) == MM_OK);
            for (uint64_t i = 0; i < POOL_PAGES; i++) {
                JT_REQUIRE(mm_fault(&m, t, 0x400 + i, MM_ACCESS_WRITE) == 1);
            }
            /* Given back one at a time, each goes to the list's head: the
             * first given back is the list's last. */
            for (uint64_t i = 0; i < POOL_PAGES; i++) {
                uint64_t at = shape == 1u ? i : (i + POOL_PAGES / 2u) % POOL_PAGES;
                JT_REQUIRE(mm_unmap(&m, t, 0x400 + at, 1) == MM_OK);
            }
        }
        JT_REQUIRE(m.nfree == POOL_PAGES && free_list(before, POOL_PAGES + 1u) == POOL_PAGES);
        JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
        uint32_t x;
        JT_REQUIRE(mm_region_grow(&m, t, RS, 5, &x) == MM_OK);
        uint32_t first = m.kreg[0].ext[0].page;
        JT_CHECK(m.kreg[0].ext[0].n == 5u && m.nfree == POOL_PAGES - 5u);
        unsigned n = free_list(after, POOL_PAGES + 1u);
        JT_CHECK(n == POOL_PAGES - 5u);
        unsigned a = 0;
        unsigned taken = 0;
        for (unsigned b = 0; b < POOL_PAGES; b++) {
            if (before[b] >= first && before[b] < first + 5u) {
                taken++; /* the run's: not on the list, and marked */
                JT_CHECK(m.pg[before[b]].kreg == 1u && m.pg[before[b]].next == 0);
                continue;
            }
            JT_CHECK(a < n && after[a] == before[b] && m.pg[before[b]].kreg == 0);
            a++;
        }
        JT_CHECK(taken == 5u && a == n);
        if (shape == 1u) {
            /* The run's last page was the list's last: the walk went to
             * the end, and took it off there. */
            JT_CHECK(before[POOL_PAGES - 1u] >= first && before[POOL_PAGES - 1u] < first + 5u);
        }
        /* A second run, and the pages left are handed out still. */
        JT_REQUIRE(mm_region_grow(&m, t, RS, 3, &x) == MM_OK);
        JT_CHECK(free_list(after, POOL_PAGES + 1u) == POOL_PAGES - 8u && m.nfree == POOL_PAGES - 8u);
        JT_CHECK(clean());
    }
}

JT_TEST(mm_region_free_unmaps_then_gives_the_pages_back)
{
    setup();
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 4, &x) == MM_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 4, LO, JOIST_MAP_W) == JOIST_OK);
    k.preempt = 1; /* the unmapping on the work list, a step at a time */
    JT_CHECK(mm_region_free(&m, t, RS) == MM_OK);
    JT_CHECK(pte(LO) == 0 && m.nfree == POOL_PAGES && m.task[t].rpages == 0);
    JT_CHECK(joist_region_map(&k, T, RS, 0, 0, 1, LO, 0) == JOIST_E_GONE);
    JT_CHECK(mm_region_free(&m, t, RS) == MM_E_STATE);
    /* T deletes its dead capability; the slot takes a new region. */
    JT_REQUIRE(joist_cap_delete(&k, T, RS) == JOIST_OK);
    JT_CHECK(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    JT_CHECK(clean());
}

JT_TEST(mm_region_free_keeps_pages_whose_unmapping_did_not_finish)
{
    setup();
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 4, &x) == MM_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 2, LO, JOIST_MAP_W) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 2, 2, LO + JOIST_PT_ENTRIES, JOIST_MAP_W) == JOIST_OK);
    k.preempt = 1;
    finish_steps = 0; /* mm gives up at once */
    JT_CHECK(mm_region_free(&m, t, RS) == MM_OK);
    /* Its pages stay out of the pool, though the record is no longer T's. */
    JT_CHECK(m.nfree == POOL_PAGES - 4u && m.task[t].rpages == 0 && mm_region_free(&m, t, RS) == MM_E_STATE);
    JT_CHECK(clean());
    finish_steps = 1000u;
    JT_CHECK(k_finish(NULL) == 1 && pte(LO) == 0 && pte(LO + JOIST_PT_ENTRIES) == 0);
    JT_CHECK(m.nfree == POOL_PAGES - 4u); /* lost: never handed out again */
    JT_CHECK(clean());
}

JT_TEST(mm_region_pages_come_back_with_the_task)
{
    setup();
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 5, &x) == MM_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 5, LO, JOIST_MAP_W) == JOIST_OK);
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK);
    JT_REQUIRE(k_finish(NULL) == 1);
    mm_task_gone(&m, t);
    JT_CHECK(m.nfree == POOL_PAGES && !m.kreg[0].live && k.cs[root].slot[KREG].obj == 0);
    JT_CHECK(clean());
}

JT_TEST(mm_clone_copies_region_pages_and_maps_them_alike)
{
    setup();
    more_tasks();
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W | MM_X, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 3, &x) == MM_OK);
    JT_REQUIRE(mm_region_grow(&m, t, RS, 2, &x) == MM_OK);
    /* Extent 0's pages 0-2 at LO (writable), extent 1's page 1 at LO + 9
     * (executable) and its page 0 in the second table (read-only). */
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 3, LO, JOIST_MAP_W) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 1, 1, 1, LO + 9u, JOIST_MAP_X) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 1, 0, 1, LO + JOIST_PT_ENTRIES + 3u, 0) == JOIST_OK);
    /* Extent 0's page 0 and then extent 1's page 1, side by side: not one
     * run, though the pages' numbers follow on. */
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 1, LO + 20u, 0) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 1, 1, 1, LO + 21u, 0) == JOIST_OK);
    seen(LO)[0] = 0x41;
    seen(LO + 2u)[5] = 0x42;
    seen(LO + 9u)[0] = 0x43;
    seen(LO + JOIST_PT_ENTRIES + 3u)[1] = 0x44;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    /* C holds its own region at the same slot, MAP alone. */
    const struct joist_cap *cc = joist__slot_c(&k, C, RS);
    JT_CHECK(cc != NULL && cc->type == JOIST_OBJ_REGION && cc->rights == JOIST_R_MAP &&
             cc->obj != joist__slot_c(&k, T, RS)->obj);
    JT_CHECK(m.task[c].rpages == 5u && m.nfree == POOL_PAGES - 10u);
    /* The same pages mapped, with the same permissions, holding copies on
     * pages of their own (never shared: 0030). */
    uint64_t at[] = {LO, LO + 1u, LO + 2u, LO + 9u, LO + 20u, LO + 21u, LO + JOIST_PT_ENTRIES + 3u};
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        uint64_t pt = pte_in(T, at[i]);
        uint64_t pc = pte_in(C, at[i]);
        JT_CHECK(pc != 0 && seen_in(C, at[i]) != seen(at[i]));
        JT_CHECK(JOIST_PTE_PERMS(pt) == JOIST_PTE_PERMS(pc));
        JT_CHECK(memcmp(seen_in(C, at[i]), seen(at[i]), JOIST_PAGE_SIZE) == 0);
    }
    JT_CHECK(pte_in(C, LO + 3u) == 0 && pte_in(C, LO + 8u) == 0);
    JT_CHECK(seen_in(C, LO)[0] == 0x41 && seen_in(C, LO + JOIST_PT_ENTRIES + 3u)[1] == 0x44);
    seen_in(C, LO)[0] = 0x51;
    JT_CHECK(seen(LO)[0] == 0x41);
    /* C maps its own copy by its own capability. */
    JT_CHECK(joist_region_map(&k, C, RS, 0, 1, 1, LO + 30u, 0) == JOIST_OK);
    JT_CHECK(joist_region_map(&k, C, RS, 0, 0, 1, LO, 0) == JOIST_E_OCCUPIED);
    /* No anonymous memory or share lands in either's region. */
    JT_CHECK(mm_map_anon(&m, c, LO, 1, MM_W) == MM_E_STATE);
    JT_REQUIRE(mm_map_anon(&m, d, 0x400, 4, MM_W) == MM_OK);
    JT_CHECK(mm_share(&m, d, 0x400, 2, t, LO + 40u) == MM_E_STATE);
    JT_CHECK(clean());
}


/* ---- Phase 7 step 9's second follow-up (the owner, 2027-01-01): a clone
 * takes a region's extent in shorter runs where the pool has no run that
 * long ---- */

/* The world with the large pool: T, C (T's tree) and D (its own), the pool
 * one frame or two (POOL keeps the first `first` pages), each tree allowed
 * all of it; the free list in the pool's order, but that the pages `firstp`
 * says come first (so that D's anonymous pages, taken from the list's
 * head, lie where a test wants the pool cut). */
static void setup_big(uint64_t first, int (*firstp)(uint32_t p, uint32_t arg), uint32_t arg)
{
    setup();
    big_on = 1;
    pool_split = first;
    joist_init(&k);
    memset(mem, 0, sizeof mem);
    memset(big, 0xa5, sizeof big);
    k.hooks.page = page;
    if (joist_boot(&k, 128, &root) != JOIST_OK || joist_boot_frame(&k, root, MEM, MEM_BASE, 32) != JOIST_OK ||
        joist_boot_frame(&k, root, POOL, BIG_BASE, BIG_PAGES) != JOIST_OK ||
        joist_boot_frame(&k, root, MEMC, MEM_BASE + 32u, 32) != JOIST_OK ||
        joist_boot_frame(&k, root, MEMD, MEM_BASE + 64u, 32) != JOIST_OK ||
        joist_boot_self(&k, root, SELF) != JOIST_OK || joist_task_create(&k, root, 20, TK) != JOIST_OK ||
        joist_space_donate(&k, root, TK, MEM) != JOIST_OK ||
        (first < BIG_PAGES && joist_frame_split(&k, root, POOL, first, POOL2) != JOIST_OK)) {
        jt_fail(__FILE__, __LINE__, "the test's large world could not be set up as written", 0);
        return;
    }
    T = k.obj[k.cs[root].slot[TK].obj - 1u].target - 1u;
    mm_init(&m, &kops);
    m.kreg_slot = KREG;
    if (mm_add_frame(&m, POOL, first) != MM_OK ||
        (first < BIG_PAGES && mm_add_frame(&m, POOL2, BIG_PAGES - first) != MM_OK) || mm_task_add(&m, TK, &t) != MM_OK ||
        mm_set_limit(&m, t, 0, BIG_PAGES + MM_FILE_RESERVE, MM_MAX_TASKS) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "mm could not be set up with the large pool", 0);
        return;
    }
    more_tasks();
    if (mm_set_limit(&m, d, 0, BIG_PAGES + MM_FILE_RESERVE, MM_MAX_TASKS) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "mm could not be set up with the large pool", 0);
    }
    uint32_t *at = &m.free;
    for (int pass = 1; pass >= 0; pass--) {
        for (uint32_t p = 0; p < BIG_PAGES; p++) {
            if ((firstp != NULL && firstp(p, arg)) == pass) {
                *at = p + 1u;
                at = &m.pg[p].next;
            }
        }
    }
    *at = 0;
}

static int every(uint32_t p, uint32_t s)
{
    return p % s == 0;
}

static int from_1300(uint32_t p, uint32_t arg)
{
    (void)arg;
    return p >= 1300u;
}

/* D takes n pages from the free list's head (anonymous memory, written). */
static int hog(uint32_t n)
{
    if (n == 0) {
        return 1;
    }
    if (mm_map_anon(&m, d, 0x400, n, MM_W) != MM_OK) {
        return 0;
    }
    for (uint64_t i = 0; i < n; i++) {
        if (mm_fault(&m, d, 0x400 + i, MM_ACCESS_WRITE) != 1) {
            return 0;
        }
    }
    return 1;
}

/* What a clone must make of a parent's region, worked out apart from mm:
 * the child's extents (their pages, where each lies in the pool, and which
 * of the parent's pages each begins at), from the pool as it is before
 * the clone. The rule (mmlib.c, kreg_clone): each of the parent's extents
 * in turn gets, under its own number, the longest free run in one frame
 * that is no longer than it (the first such in the pool's order); then
 * the rest of each, in turn, in further extents the same way; refused
 * when no page is free or an extent more than a region has is needed. */
struct layout {
    int nomem;
    uint32_t next;
    uint32_t n[MM_REGION_EXTENTS], page[MM_REGION_EXTENTS], ext[MM_REGION_EXTENTS], at[MM_REGION_EXTENTS];
};

static uint8_t lay_free[BIG_PAGES];

static uint32_t lay_take(uint32_t want, uint32_t *where)
{
    uint32_t best = 0;
    for (uint32_t p = 0; p < BIG_PAGES;) {
        if (!lay_free[p]) {
            p++;
            continue;
        }
        uint32_t q = p + 1u;
        while (q < BIG_PAGES && lay_free[q] && m.pg[q].frame == m.pg[p].frame) {
            q++;
        }
        uint32_t len = q - p < want ? q - p : want;
        if (len > best) {
            best = len;
            *where = p;
        }
        p = q;
    }
    for (uint32_t i = 0; i < best; i++) {
        lay_free[*where + i] = 0;
    }
    return best;
}

static void layout_of(const struct mm_kregion *pr, struct layout *l)
{
    memset(l, 0, sizeof *l);
    for (uint32_t p = 0; p < BIG_PAGES; p++) {
        lay_free[p] = m.pg[p].refs == 0 && m.pg[p].kreg == 0 && m.pg[p].file == 0;
    }
    for (uint32_t x = 0; x < pr->next; x++) {
        l->n[x] = lay_take(pr->ext[x].n, &l->page[x]);
        l->ext[x] = x;
        l->next++;
        if (l->n[x] == 0) {
            l->nomem = 1;
            return;
        }
    }
    for (uint32_t x = 0; x < pr->next; x++) {
        for (uint32_t at = l->n[x]; at < pr->ext[x].n;) {
            if (l->next == MM_REGION_EXTENTS) {
                l->nomem = 1;
                return;
            }
            uint32_t y = l->next++;
            l->n[y] = lay_take(pr->ext[x].n - at, &l->page[y]);
            l->ext[y] = x;
            l->at[y] = at;
            if (l->n[y] == 0) {
                l->nomem = 1;
                return;
            }
            at += l->n[y];
        }
    }
}

static const struct mm_kregion *kreg_in(uint32_t task)
{
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        if (m.kreg[i].live && !m.kreg[i].lost && m.kreg[i].task == task && m.kreg[i].tslot == RS) {
            return &m.kreg[i];
        }
    }
    return NULL;
}

/* T's region page (x, q) marked, so that a copy is known by its bytes. */
static void mark(const struct mm_kregion *pr, uint32_t x, uint32_t q, uint32_t tag)
{
    uint32_t w[3] = {x + 1u, q, tag};
    memcpy(big[pr->ext[x].page + q], w, sizeof w);
}

/* C's region after a clone of T that said MM_OK, against the layout worked
 * out before it: the extents, each page a copy on a page of its own, what T
 * maps mapped alike from the copies, and the pages named as T names them
 * (extent, page): the copy of T's, or past the extent's end. `spare` is a
 * page of the range that T maps nothing at. How many checks failed. */
static unsigned cloned_as(const struct layout *l, uint64_t tables, uint64_t spare)
{
    unsigned bad = 0;
    const struct mm_kregion *pr = kreg_in(t), *cr = kreg_in(c);
    if (pr == NULL || cr == NULL || cr->next != l->next) {
        return 1;
    }
    uint32_t total = 0;
    for (uint32_t y = 0; y < cr->next; y++) {
        bad += cr->ext[y].n != l->n[y] || cr->ext[y].page != l->page[y];
        for (uint32_t q = 0; q < l->n[y] && bad == 0; q++) {
            bad += memcmp(big[cr->ext[y].page + q], big[pr->ext[l->ext[y]].page + l->at[y] + q], JOIST_PAGE_SIZE) != 0;
        }
        total += cr->ext[y].n;
    }
    bad += m.task[c].rpages != total || m.task[t].rpages != total;
    /* The numbers kept: C's extent x is the first pages of T's extent x. */
    for (uint32_t x = 0; x < pr->next; x++) {
        bad += l->ext[x] != x || l->at[x] != 0 || cr->ext[x].n > pr->ext[x].n;
    }
    /* The mappings. */
    for (uint64_t va = LO; va < LO + tables * JOIST_PT_ENTRIES && bad == 0; va++) {
        uint64_t pt = pte_in(T, va), pc = pte_in(C, va);
        if ((pt != 0) != (pc != 0)) {
            bad++;
        }
        if (pt == 0 || pc == 0) {
            continue;
        }
        bad += JOIST_PTE_PERMS(pt) != JOIST_PTE_PERMS(pc);
        /* T's page there: which extent's, which page of it; C's must be
         * the copy of that one. */
        uint32_t tp = (uint32_t)((uint8_t(*)[JOIST_PAGE_SIZE])seen_in(T, va) - big);
        uint32_t cp = (uint32_t)((uint8_t(*)[JOIST_PAGE_SIZE])seen_in(C, va) - big);
        uint32_t want = BIG_PAGES;
        for (uint32_t y = 0; y < cr->next; y++) {
            uint32_t lo = pr->ext[l->ext[y]].page + l->at[y];
            if (tp >= lo && tp - lo < l->n[y]) {
                want = cr->ext[y].page + (tp - lo);
            }
        }
        bad += cp != want || cp == tp;
    }
    /* Named as T names them. */
    for (uint32_t x = 0; x < pr->next && bad == 0; x++) {
        uint32_t last = cr->ext[x].n - 1u;
        bad += joist_region_map(&k, C, RS, x, last, 1, spare, 0) != JOIST_OK;
        bad += seen_in(C, spare) == NULL ||
               memcmp(seen_in(C, spare), big[pr->ext[x].page + last], JOIST_PAGE_SIZE) != 0;
        bad += joist_region_unmap(&k, C, RS, spare, 1) != JOIST_OK;
        if (cr->ext[x].n < pr->ext[x].n) {
            bad += joist_region_map(&k, C, RS, x, cr->ext[x].n, 1, spare, 0) != JOIST_E_RANGE;
        }
    }
    return bad;
}

JT_TEST(mm_clone_takes_a_region_in_shorter_runs_where_the_pool_has_no_run_that_long)
{
    /* The pool cut up until no run of 1024 pages is left (what
     * malloc/tst-mallocfork3 reached after a thousand forks): T's extent
     * of 1024 pages at the pool's start, then D holding every 256th page,
     * so the free pages are six runs of 255. */
    setup_big(BIG_PAGES, every, 256);
    JT_REQUIRE(mm_region_new(&m, t, LO, 3, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 1024, &x) == MM_OK && x == 0);
    const struct mm_kregion *pr = kreg_in(t);
    JT_REQUIRE(pr != NULL && pr->ext[0].page == 0);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 512, LO, JOIST_MAP_W) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 512, 512, LO + JOIST_PT_ENTRIES, JOIST_MAP_W) == JOIST_OK);
    for (uint32_t q = 0; q < 1024u; q++) {
        mark(pr, 0, q, 7);
    }
    JT_REQUIRE(hog(6));
    uint32_t longest = 0, len = 0;
    for (uint32_t p = 0; p < BIG_PAGES; p++) {
        len = m.pg[p].refs == 0 && m.pg[p].kreg == 0 ? len + 1u : 0;
        longest = len > longest ? len : longest;
    }
    JT_REQUIRE(longest == 255u && m.nfree == BIG_PAGES - 1024u - 6u);
    struct layout l;
    layout_of(pr, &l);
    JT_REQUIRE(!l.nomem && l.next == 5u);
    /* The clone: refused before this follow-up (no run of 1024). */
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    const struct mm_kregion *cr = kreg_in(c);
    JT_REQUIRE(cr != NULL);
    /* Five runs: 255 under the parent's number 0, then 255, 255, 255 and
     * the last 4, each from the first run that holds it. */
    JT_CHECK(cr->next == 5u && cr->ext[0].n == 255u && cr->ext[1].n == 255u && cr->ext[2].n == 255u &&
             cr->ext[3].n == 255u && cr->ext[4].n == 4u);
    JT_CHECK(cr->ext[0].page == 1025u && cr->ext[1].page == 1281u && cr->ext[2].page == 1537u &&
             cr->ext[3].page == 1793u && cr->ext[4].page == 2049u);
    JT_CHECK(m.nfree == BIG_PAGES - 2048u - 6u && m.task[c].rpages == 1024u);
    JT_CHECK(cloned_as(&l, 3, LO + 2u * JOIST_PT_ENTRIES + 5u) == 0);
    /* Every page the parent maps is the child's copy of it, at the same
     * place: its mark, and a write in either not seen by the other. */
    for (uint64_t q = 0; q < 1024u; q += 37u) {
        uint32_t w[3];
        memcpy(w, seen_in(C, LO + q), sizeof w);
        JT_CHECK(w[0] == 1u && w[1] == q && w[2] == 7u && seen_in(C, LO + q) != seen(LO + q));
    }
    seen_in(C, LO + 300u)[100] = 0x51;
    seen(LO + 301u)[100] = 0x52;
    JT_CHECK(seen(LO + 300u)[100] == 0 && seen_in(C, LO + 301u)[100] == 0);
    /* The child's own names: page 254 of its extent 0 is the parent's
     * (0, 254); the parent's (0, 255) is past the child's extent 0 (never
     * another page) and is page 0 of its extent 1. */
    uint64_t sp = LO + 2u * JOIST_PT_ENTRIES + 9u;
    JT_CHECK(joist_region_map(&k, C, RS, 0, 255, 1, sp, 0) == JOIST_E_RANGE);
    JT_CHECK(joist_region_map(&k, C, RS, 1, 0, 1, sp, 0) == JOIST_OK);
    uint32_t w[3] = {0, 0, 0};
    memcpy(w, seen_in(C, sp), sizeof w);
    JT_CHECK(w[0] == 1u && w[1] == 255u && w[2] == 7u);
    JT_CHECK(joist_region_map(&k, C, RS, 4, 3, 1, sp + 1u, 0) == JOIST_OK);
    memcpy(w, seen_in(C, sp + 1u), sizeof w);
    JT_CHECK(w[1] == 1023u && joist_region_map(&k, C, RS, 4, 4, 1, sp + 2u, 0) == JOIST_E_RANGE);
    JT_CHECK(clean());
    /* The child gone: every page of its five runs back. */
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, c);
    JT_CHECK(m.nfree == BIG_PAGES - 1024u - 6u && clean());
}

JT_TEST(mm_clone_keeps_an_extent_whole_where_a_run_holds_it_and_its_runs_in_one_frame)
{
    /* Two frames, 900 and 1660 pages. T's extents of 600 and 40 pages at
     * the pool's start; D holds pages 1300 to 2323. Free: 640-899 in the
     * first frame; 900-1299 and 2324-2559 in the second. The 660 free
     * pages from 640 on cross the frames' border: no run. The 600: the
     * longest run, 400 at 900, then 200 of the 260 at 640; the 40, taken
     * between them under its own number, whole: the first run that holds
     * it, at 640. */
    setup_big(900, from_1300, 0);
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 600, &x) == MM_OK && mm_region_grow(&m, t, RS, 40, &x) == MM_OK);
    const struct mm_kregion *pr = kreg_in(t);
    JT_REQUIRE(pr != NULL && pr->ext[0].page == 0 && pr->ext[1].page == 600u);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 90, 422, LO + 90u, JOIST_MAP_W) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 390, 20, LO + JOIST_PT_ENTRIES, 0) == JOIST_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 1, 0, 40, LO + JOIST_PT_ENTRIES + 100u, JOIST_MAP_W) == JOIST_OK);
    for (uint32_t q = 0; q < 600u; q++) {
        mark(pr, 0, q, 9);
    }
    for (uint32_t q = 0; q < 40u; q++) {
        mark(pr, 1, q, 9);
    }
    JT_REQUIRE(hog(1024));
    JT_REQUIRE(m.pg[1299].refs == 0 && m.pg[1300].refs == 1u && m.pg[2323].refs == 1u && m.pg[2324].refs == 0);
    struct layout l;
    layout_of(pr, &l);
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    const struct mm_kregion *cr = kreg_in(c);
    JT_REQUIRE(cr != NULL);
    JT_CHECK(cr->next == 3u && cr->ext[0].n == 400u && cr->ext[0].page == 900u && cr->ext[1].n == 40u &&
             cr->ext[1].page == 640u && cr->ext[2].n == 200u && cr->ext[2].page == 680u);
    JT_CHECK(cloned_as(&l, 2, LO + 5u) == 0);
    /* (a run of 422 mapped pages of the parent's is two of the child's:
     * its extent 0's pages 90-399 and its extent 2's pages 0-111) */
    uint32_t w[3];
    memcpy(w, seen_in(C, LO + 400u), sizeof w);
    JT_CHECK(w[0] == 1u && w[1] == 400u && seen_in(C, LO + 400u) == big[680]);
    /* The child's next extent is number 3, whatever its parent's would be. */
    JT_CHECK(mm_region_grow(&m, c, RS, 1, &x) == MM_OK && x == 3u);
    JT_CHECK(mm_region_grow(&m, t, RS, 1, &x) == MM_OK && x == 2u);
    JT_CHECK(clean());
}

JT_TEST(mm_clone_of_a_region_is_refused_where_shorter_runs_cannot_hold_it)
{
    uint32_t x;
    /* More runs than a region has extents: one extent of 600 pages and
     * free runs of 63 (ten runs). Refused as before, and the child
     * unmade (as mm's server does) leaves nothing taken. */
    setup_big(BIG_PAGES, every, 64);
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W, RS) == MM_OK);
    JT_REQUIRE(mm_region_grow(&m, t, RS, 600, &x) == MM_OK);
    JT_REQUIRE(hog(31)); /* pages 640, 704, ... 2560 - 64 */
    uint32_t nf = m.nfree;
    JT_CHECK(nf == BIG_PAGES - 631u && mm_clone(&m, t, c) == MM_E_NOMEM);
    JT_CHECK(kreg_in(c) != NULL && kreg_in(c)->next == MM_REGION_EXTENTS && clean());
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, c);
    JT_CHECK(m.nfree == nf && kreg_in(c) == NULL && clean());

    /* A region with all its eight extents (glibc's break, full grown)
     * has none left for a second run: one extent too long for any run is
     * refused, though seven pages would do it. */
    setup_big(BIG_PAGES, every, 64);
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W, RS) == MM_OK);
    for (unsigned i = 0; i < MM_REGION_EXTENTS; i++) {
        JT_REQUIRE(mm_region_grow(&m, t, RS, i == 3u ? 70u : 10u, &x) == MM_OK && x == i);
    }
    JT_REQUIRE(hog(37)); /* (T's 140 pages: the list's head is page 192) */
    nf = m.nfree;
    JT_CHECK(mm_clone(&m, t, c) == MM_E_NOMEM && kreg_in(c) != NULL && kreg_in(c)->ext[3].n == 63u && clean());
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, c);
    JT_CHECK(m.nfree == nf && clean());

    /* Seven extents and one of them in two runs: the eight a region has,
     * and the clone is made. */
    setup_big(BIG_PAGES, every, 64);
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W, RS) == MM_OK);
    for (unsigned i = 0; i < MM_REGION_EXTENTS - 1u; i++) {
        JT_REQUIRE(mm_region_grow(&m, t, RS, i == 3u ? 70u : 10u, &x) == MM_OK && x == i);
        for (uint32_t q = 0; q < (i == 3u ? 70u : 10u); q++) {
            mark(kreg_in(t), i, q, 3);
        }
    }
    JT_REQUIRE(hog(37));
    struct layout l;
    layout_of(kreg_in(t), &l);
    JT_REQUIRE(!l.nomem && l.next == MM_REGION_EXTENTS && l.ext[7] == 3u && l.at[7] == 63u && l.n[7] == 7u);
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(cloned_as(&l, 2, LO + 5u) == 0 && clean());
    /* (and its region is full: the child's next extent is refused) */
    JT_CHECK(mm_region_grow(&m, c, RS, 1, &x) == MM_E_NOMEM);

    /* Too few free pages at all: refused, as before. */
    setup_big(BIG_PAGES, every, 2);
    JT_REQUIRE(mm_region_new(&m, t, LO, 2, MM_W, RS) == MM_OK);
    JT_REQUIRE(mm_region_grow(&m, t, RS, 1000, &x) == MM_OK);
    JT_REQUIRE(hog(780)); /* every second page from 1000 on: 780 free pages left, none beside another */
    nf = m.nfree;
    JT_CHECK(nf == 780u && mm_clone(&m, t, c) == MM_E_NOMEM && clean());
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, c);
    JT_CHECK(m.nfree == nf && clean());
}

/* Random pools, regions and mappings: the clone against the layout worked
 * out apart from mm (layout_of), every page and mapping checked
 * (cloned_as), a refusal undone without a page lost. */
static uint64_t sr_state;
static uint32_t sr(uint32_t n)
{
    sr_state ^= sr_state << 13;
    sr_state ^= sr_state >> 7;
    sr_state ^= sr_state << 17;
    return (uint32_t)((sr_state >> 11) % n);
}

JT_TEST(mm_clone_of_regions_in_random_cut_up_pools)
{
    static const uint32_t gaps[] = {3, 9, 17, 33, 50, 64, 100, 129, 180, 257, 400, 700};
    unsigned made = 0, refused = 0, shorter = 0, whole = 0;
    for (unsigned seed = 0; seed < 400u; seed++) {
        sr_state = 0x9e3779b97f4a7c15ull * (seed + 1u);
        uint32_t gap = gaps[sr(sizeof gaps / sizeof gaps[0])];
        uint64_t first = sr(2) != 0 ? BIG_PAGES : 500u + sr(1500);
        setup_big(first, every, gap);
        JT_REQUIRE(mm_region_new(&m, t, LO, 3, MM_W, RS) == MM_OK);
        /* T's extents: up to eight, 1024 pages in all at most; each
         * mapped in part, writable or not, a page now and then twice. */
        uint32_t np = 1u + sr(sr(2) != 0 ? 4u : MM_REGION_EXTENTS), left = 1024u;
        uint64_t va = LO;
        for (uint32_t i = 0; i < np && left != 0; i++) {
            uint32_t big_one = sr(2) == 0;
            uint32_t n = 1u + sr(big_one ? left : (left < 60u ? left : 60u));
            uint32_t x;
            JT_REQUIRE(mm_region_grow(&m, t, RS, n, &x) == MM_OK && x == i);
            left -= n;
            for (uint32_t q = 0; q < n; q++) {
                mark(kreg_in(t), i, q, seed);
            }
            for (uint32_t q = sr(3); q < n;) {
                uint32_t run = 1u + sr(n - q < 300u ? n - q : 300u);
                uint32_t room = (uint32_t)(JOIST_PT_ENTRIES - va % JOIST_PT_ENTRIES);
                run = run > room ? room : run;
                JT_REQUIRE(joist_region_map(&k, T, RS, i, q, run, va, sr(2) != 0 ? JOIST_MAP_W : 0) == JOIST_OK);
                va += run;
                if (sr(8) == 0 && va % JOIST_PT_ENTRIES != 0) {
                    JT_REQUIRE(joist_region_map(&k, T, RS, i, q, 1, va, 0) == JOIST_OK);
                    va++;
                }
                q += run + sr(4);
            }
        }
        /* D cuts the rest of the pool: some of the pages `gap` apart. */
        uint32_t cuts = BIG_PAGES / gap;
        JT_REQUIRE(hog(sr(4) != 0 ? (cuts < 1024u ? cuts : 1024u) : sr(cuts < 1024u ? cuts + 1u : 1024u)));
        struct layout l;
        layout_of(kreg_in(t), &l);
        uint32_t nf = m.nfree, total = 1024u - left;
        int e = mm_clone(&m, t, c);
        int ok;
        if (l.nomem || nf < total) {
            ok = e == MM_E_NOMEM && clean();
            JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
            mm_task_gone(&m, c);
            ok = ok && m.nfree == nf && clean();
            refused++;
        } else {
            ok = e == MM_OK && m.nfree == nf - total && cloned_as(&l, 3, LO + 3u * JOIST_PT_ENTRIES - 1u) == 0 && clean();
            made++;
            shorter += l.next > kreg_in(t)->next;
            whole += l.next == kreg_in(t)->next;
        }
        JT_CHECK(ok);
        if (!ok) {
            fprintf(stderr, "  seed %u: gap %u, first frame %llu, %u extents, clone %d, the layout %s\n", seed, gap,
                    (unsigned long long)first, kreg_in(t) != NULL ? kreg_in(t)->next : 0u, e,
                    l.nomem ? "refused" : "made");
            break;
        }
    }
    fprintf(stderr, "  coverage mm clone in shorter runs: %u made (%u in more runs than the parent's, %u as the parent's), %u refused\n",
            made, shorter, whole, refused);
    JT_CHECK(made > 100u && shorter > 40u && whole > 40u && refused > 20u);
}


/* ---- Phase 5 step 4: trees, their reservations and ceilings (0028) ---- */

/* A kernel task in root's slot ts, its tables paid from frame mem. */
static int task_made(uint32_t ts, uint32_t memf)
{
    return joist_task_create(&k, root, 20, ts) == JOIST_OK && joist_space_donate(&k, root, ts, memf) == JOIST_OK;
}

static uint32_t tree_of(uint32_t x)
{
    return m.task[x].tree;
}

JT_TEST(mm_tree_ceiling_holds_on_every_path_that_makes_a_page)
{
    setup();
    more_tasks(); /* C in T's tree, D a tree of its own */
    JT_REQUIRE(mm_set_limit(&m, t, 0, ceil_with(6), MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 16, MM_W) == MM_OK);
    /* Demand-zero: six pages, then the ceiling (its pages for anonymous
     * memory: the last of it is kept for files' pages). */
    for (uint64_t i = 0; i < 6; i++) {
        JT_REQUIRE(mm_fault(&m, t, 0x400 + i, MM_ACCESS_WRITE) == 1);
    }
    JT_CHECK(mm_fault(&m, t, 0x406, MM_ACCESS_WRITE) == 0 && m.tree[tree_of(t)].pages == 6u);
    JT_CHECK(mm_fault(&m, t, 0x406, MM_ACCESS_READ) == 0);
    /* A copy on write in C (the same tree): refused at the ceiling, made
     * once a page is given back. */
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(mm_fault(&m, c, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 0);
    JT_REQUIRE(mm_unmap(&m, t, 0x405, 1) == MM_OK && mm_unmap(&m, c, 0x405, 1) == MM_OK);
    JT_CHECK(m.tree[tree_of(t)].pages == 5u);
    JT_CHECK(mm_fault(&m, c, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1);
    JT_CHECK(m.tree[tree_of(t)].pages == 6u);
    /* SHARE that must make a page: refused before it changes anything. */
    struct mm_region before[MM_REGIONS];
    memcpy(before, m.task[t].reg, sizeof before);
    JT_CHECK(mm_share(&m, t, 0x408, 2, d, 0x900) == MM_E_NOMEM);
    JT_CHECK(memcmp(before, m.task[t].reg, sizeof before) == 0 && m.task[d].reg[0].n == 0);
    /* A region's extent: refused past the ceiling. */
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_CHECK(mm_region_grow(&m, t, RS, 1, &x) == MM_E_NOMEM);
    /* D, another tree, isn't held back by T's ceiling. */
    JT_REQUIRE(mm_map_anon(&m, d, 0x400, 8, MM_W) == MM_OK);
    JT_CHECK(mm_fault(&m, d, 0x400, MM_ACCESS_READ) == 1 && m.tree[tree_of(d)].pages > 6u);
    JT_CHECK(clean());
}

JT_TEST(mm_tree_reservation_is_kept_for_it)
{
    setup();
    more_tasks();
    JT_REQUIRE(mm_set_limit(&m, d, 10, POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    /* T may take all but D's 10. */
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, POOL_PAGES, MM_W) == MM_OK);
    for (uint64_t i = 0; i < POOL_PAGES - 10u; i++) {
        JT_REQUIRE(mm_fault(&m, t, 0x400 + i, MM_ACCESS_WRITE) == 1);
    }
    JT_CHECK(mm_fault(&m, t, 0x400 + POOL_PAGES - 10u, MM_ACCESS_WRITE) == 0 && m.nfree == 10u);
    /* D gets its 10, past them nothing (the pool is empty). */
    JT_REQUIRE(mm_map_anon(&m, d, 0x400, 16, MM_W) == MM_OK);
    for (uint64_t i = 0; i < 10; i++) {
        JT_CHECK(mm_fault(&m, d, 0x400 + i, MM_ACCESS_WRITE) == 1);
    }
    JT_CHECK(mm_fault(&m, d, 0x40a, MM_ACCESS_WRITE) == 0 && m.nfree == 0);
    JT_CHECK(clean());
}

JT_TEST(mm_tree_admission_and_limits_refused_when_reservations_dont_fit)
{
    setup();
    JT_REQUIRE(mm_set_limit(&m, t, 40, POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    JT_CHECK(mm_set_limit(&m, t, POOL_PAGES + 1u, POOL_PAGES, MM_MAX_TASKS) == MM_E_NOMEM);
    JT_REQUIRE(task_made(TD, MEMD));
    /* 8 pages left unreserved: the default reservation (32) doesn't fit. */
    JT_CHECK(mm_task_add(&m, TD, &d) == MM_E_NOMEM);
    JT_CHECK(m.tree[1].live == 0 && !m.task[1].live);
    JT_REQUIRE(mm_set_limit(&m, t, POOL_PAGES - MM_TREE_RESERVE, POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mm_task_add(&m, TD, &d) == MM_OK);
    JT_CHECK(m.tree[tree_of(d)].reserve == MM_TREE_RESERVE && m.tree[tree_of(d)].ceil == POOL_PAGES / 2u &&
             m.tree[tree_of(d)].ceil_tasks == MM_MAX_TASKS / 2u);
    /* Every page reserved now: neither may grow its reservation. */
    JT_CHECK(mm_set_limit(&m, d, MM_TREE_RESERVE + 1u, POOL_PAGES, MM_MAX_TASKS) == MM_E_NOMEM);
    JT_CHECK(clean());
}

JT_TEST(mm_tree_tasks_children_counted_kept_and_given_back)
{
    setup();
    JT_REQUIRE(mm_set_limit(&m, t, 4, POOL_PAGES, 2) == MM_OK);
    uint32_t r = tree_of(t);
    JT_REQUIRE(task_made(TC, MEMC) && task_made(TD, MEMD));
    /* A child counts from the moment it is made (pending, 0023): a second
     * is past the task ceiling of 2. */
    JT_REQUIRE(mm_task_add_child(&m, TC, t, &c) == MM_OK);
    JT_CHECK(tree_of(c) == r && m.tree[r].tasks == 2u);
    JT_CHECK(mm_task_add_child(&m, TD, t, &d) == MM_E_NOMEM && m.tree[r].tasks == 2u);
    /* A clone needs its child in its tree. */
    JT_REQUIRE(mm_task_add(&m, TD, &d) == MM_OK);
    JT_CHECK(mm_clone(&m, t, d) == MM_E_STATE);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 4, MM_W) == MM_OK && mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    /* The parent goes: the child stays in the tree, which keeps its pages
     * (the shared one) and its limits. */
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, t);
    JT_CHECK(m.tree[r].live && m.tree[r].tasks == 1u && m.tree[r].pages == 1u && m.tree[r].reserve == 4u);
    JT_CHECK(mm_fault(&m, c, 0x401, MM_ACCESS_WRITE) == 1 && m.tree[r].pages == 2u);
    JT_CHECK(clean());
    /* The last one goes: the tree with it, and everything comes back. */
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, c);
    JT_CHECK(!m.tree[r].live && m.nfree == POOL_PAGES);
    JT_CHECK(clean());
}

JT_TEST(mm_tree_keeps_pages_it_shared_after_its_tasks_go)
{
    setup();
    more_tasks();
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 4, MM_W) == MM_OK && mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 1);
    JT_REQUIRE(mm_share(&m, t, 0x400, 2, d, 0x900) == MM_OK); /* T makes the second page */
    uint32_t r = tree_of(t);
    JT_REQUIRE(mm_set_limit(&m, t, 5, POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    JT_CHECK(m.tree[r].pages == 2u && m.tree[tree_of(d)].pages == 0);
    /* T and its child C go: T's tree stays while D maps its pages, with no
     * reservation; it goes when D lets them go. */
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK && joist_task_destroy(&k, root, TC) == JOIST_OK &&
               k_finish(NULL) == 1);
    mm_task_gone(&m, t);
    mm_task_gone(&m, c);
    JT_CHECK(m.tree[r].live && m.tree[r].tasks == 0 && m.tree[r].reserve == 0 && m.tree[r].pages == 2u);
    JT_CHECK(clean());
    JT_REQUIRE(mm_unmap(&m, d, 0x900, 2) == MM_OK);
    JT_CHECK(!m.tree[r].live && m.nfree == POOL_PAGES);
    JT_CHECK(clean());
}

/* ---- page tables on demand (0021; the owner's design of 2026-11-10) ---- */

/* E, served by mm in a tree of its own, its page tables paid for with 6
 * lent pages (MEME): the first page it maps takes them all (a table and
 * its shadow at each level below the top), each new 2 MiB span after it
 * two more. GROWF holds `runs` runs to lend on demand. */
static uint32_t e;
static joist_cspace E;

static void grow_world(unsigned runs)
{
    grow_on = 1;
    grow_left = (uint64_t)runs * MM_TABLE_GROW + 1u;
    if (joist_boot_frame(&k, root, MEME, MEM_BASE + 96u, 6) != JOIST_OK ||
        joist_boot_frame(&k, root, GROWF, MEM_BASE + 102u, grow_left) != JOIST_OK ||
        joist_task_create(&k, root, 20, TE) != JOIST_OK ||
        joist_space_donate(&k, root, TE, MEME) != JOIST_OK || mm_task_add(&m, TE, &e) != MM_OK ||
        mm_set_limit(&m, e, 0, POOL_PAGES + 4u * MM_TABLE_GROWS * MM_TABLE_GROW, MM_MAX_TASKS) != MM_OK ||
        mm_map_anon(&m, e, 0x400, 48u * JOIST_PT_ENTRIES, MM_W) != MM_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
        return;
    }
    E = k.obj[k.cs[root].slot[TE].obj - 1u].target - 1u;
}

/* A write fault in E's span i (one page): mm's answer. */
static int span_fault(unsigned i)
{
    return mm_fault(&m, e, 0x400 + (uint64_t)i * JOIST_PT_ENTRIES, MM_ACCESS_WRITE);
}

JT_TEST(mm_tables_grow_on_demand)
{
    setup();
    grow_world(3);
    JT_CHECK(span_fault(0) == 1 && m.task[e].ngrow == 0 && donates == 0); /* the 6 lent pages */
    /* Each new span takes two pages: a run of 16 lasts eight spans. */
    for (unsigned i = 1; i <= 8; i++) {
        JT_CHECK(span_fault(i) == 1);
    }
    JT_CHECK(m.task[e].ngrow == 1 && donates == 1 &&
             m.tree[m.task[e].tree].tables == MM_TABLE_GROW);
    JT_CHECK(span_fault(9) == 1 && m.task[e].ngrow == 2 &&
             m.tree[m.task[e].tree].tables == 2u * MM_TABLE_GROW);
    for (unsigned i = 0; i <= 9; i++) {
        JT_CHECK(pte_in(E, 0x400 + (uint64_t)i * JOIST_PT_ENTRIES) != 0);
    }
    JT_CHECK(clean());
}

JT_TEST(mm_tables_refused_when_none_is_left_changes_nothing)
{
    setup();
    grow_world(1);
    for (unsigned i = 0; i <= 8; i++) {
        JT_REQUIRE(span_fault(i) == 1);
    }
    JT_REQUIRE(m.task[e].ngrow == 1);
    uint32_t nmap = m.task[e].nmap, nfree = m.nfree;
    /* No run left: the fault is refused, and nothing has changed. */
    JT_CHECK(span_fault(9) == 0 && donates == 2);
    JT_CHECK(m.task[e].ngrow == 1 && m.tree[m.task[e].tree].tables == MM_TABLE_GROW &&
             m.task[e].nmap == nmap && m.nfree == nfree &&
             pte_in(E, 0x400 + 9u * JOIST_PT_ENTRIES) == 0);
    JT_CHECK(clean());
}

JT_TEST(mm_tables_held_to_the_tree_ceiling)
{
    setup();
    grow_world(3);
    JT_REQUIRE(span_fault(0) == 1);
    /* Room for one more page but not a run: no run is asked for. */
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + MM_TABLE_GROW - 1u), MM_MAX_TASKS) == MM_OK);
    JT_CHECK(span_fault(1) == 0 && donates == 0 && m.task[e].ngrow == 0 && g->tables == 0);
    /* With room for it, it is lent. */
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + MM_TABLE_GROW + 1u), MM_MAX_TASKS) == MM_OK);
    JT_CHECK(span_fault(1) == 1 && m.task[e].ngrow == 1 && g->tables == MM_TABLE_GROW);
    JT_CHECK(clean());
}

JT_TEST(mm_tables_at_most_MM_TABLE_GROWS_a_task)
{
    setup();
    grow_world(MM_TABLE_GROWS + 1u);
    unsigned i = 0;
    while (i < 1u + 8u * MM_TABLE_GROWS) {
        JT_REQUIRE(span_fault(i) == 1);
        i++;
    }
    JT_CHECK(m.task[e].ngrow == MM_TABLE_GROWS && donates == MM_TABLE_GROWS);
    /* A run is left, but the task has its most. */
    JT_CHECK(span_fault(i) == 0 && donates == MM_TABLE_GROWS && m.task[e].ngrow == MM_TABLE_GROWS);
    JT_CHECK(clean());
}

/* A new program's task (TASK_NEW: mm_child_begin with `empty`) starts with
 * one run more than its first (Phase 7 step 9): the maps a program makes
 * itself, of its regions' extents, are not mm's, and mm never grows the
 * tables for them. A clone's child has none lent at its beginning. */
JT_TEST(mm_tables_a_new_programs_task_starts_with_one_run_more)
{
    setup();
    grow_world(3);
    uint32_t r = m.task[e].tree, kid = 99, kid2 = 99;
    JT_REQUIRE(joist_task_create(&k, root, 20, TC) == JOIST_OK && joist_space_donate(&k, root, TC, MEMC) == JOIST_OK &&
               mm_task_add_child(&m, TC, e, &kid) == MM_OK);
    JT_REQUIRE(m.task[kid].tree == r && m.task[kid].ngrow == 0 && m.tree[r].tables == 0);
    mm_child_begin(&m, e, kid, 1);
    JT_CHECK(donates == 1 && m.task[kid].ngrow == 1 && m.tree[r].tables == MM_TABLE_GROW);
    JT_CHECK(m.task[e].ngrow == 0);
    /* A clone's child: nothing lent until a map of mm's needs it. */
    JT_REQUIRE(joist_task_create(&k, root, 20, TD) == JOIST_OK && joist_space_donate(&k, root, TD, MEMD) == JOIST_OK &&
               mm_task_add_child(&m, TD, e, &kid2) == MM_OK);
    mm_child_begin(&m, e, kid2, 0);
    JT_CHECK(donates == 1 && m.task[kid2].ngrow == 0 && m.tree[r].tables == MM_TABLE_GROW);
    /* The run comes back with the task, as any run. */
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK);
    mm_task_gone(&m, kid);
    JT_CHECK(undonates == 1 && nback == 1 && m.tree[r].tables == 0);
    JT_CHECK(clean());
}

/* ... held to its tree's ceiling as any run, and then the task begins with
 * its first run alone; the same with no run left to lend. */
JT_TEST(mm_tables_a_new_programs_run_is_held_to_the_ceiling)
{
    setup();
    grow_world(1);
    uint32_t kid = 99, kid2 = 99;
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    JT_REQUIRE(joist_task_create(&k, root, 20, TC) == JOIST_OK && joist_space_donate(&k, root, TC, MEMC) == JOIST_OK &&
               mm_task_add_child(&m, TC, e, &kid) == MM_OK);
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + MM_TABLE_GROW - 1u), MM_MAX_TASKS) == MM_OK);
    mm_child_begin(&m, e, kid, 1);
    JT_CHECK(donates == 0 && m.task[kid].ngrow == 0 && g->tables == 0);
    JT_CHECK(m.child[kid].build == MM_BUILD_OPEN); /* begun all the same */
    /* With room, the one run there is goes to it; the next new task finds
     * none, and begins without. */
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + 4u * MM_TABLE_GROW), MM_MAX_TASKS) == MM_OK);
    mm_child_begin(&m, e, kid, 1);
    JT_CHECK(donates == 1 && m.task[kid].ngrow == 1 && g->tables == MM_TABLE_GROW);
    JT_REQUIRE(joist_task_create(&k, root, 20, TD) == JOIST_OK && joist_space_donate(&k, root, TD, MEMD) == JOIST_OK &&
               mm_task_add_child(&m, TD, e, &kid2) == MM_OK);
    mm_child_begin(&m, e, kid2, 1);
    JT_CHECK(donates == 2 && m.task[kid2].ngrow == 0 && g->tables == MM_TABLE_GROW &&
             m.child[kid2].build == MM_BUILD_OPEN);
    JT_CHECK(clean());
}

JT_TEST(mm_tables_come_back_when_the_task_goes)
{
    setup();
    grow_world(3);
    for (unsigned i = 0; i <= 9; i++) {
        JT_REQUIRE(span_fault(i) == 1);
    }
    JT_REQUIRE(m.task[e].ngrow == 2);
    uint32_t r = m.task[e].tree;
    JT_REQUIRE(joist_task_destroy(&k, root, TE) == JOIST_OK);
    mm_task_gone(&m, e);
    JT_CHECK(undonates == 2 && nback == 2 && !m.tree[r].live && m.tree[r].tables == 0);
    JT_CHECK(m.nfree == POOL_PAGES && clean());
    /* Lent again: the kernel let them go with E's space. */
    JT_REQUIRE(joist_cap_delete(&k, root, TE) == JOIST_OK && joist_task_create(&k, root, 20, TE) == JOIST_OK);
    uint32_t run = 0;
    JT_CHECK(k_donate(NULL, TE, &run) == 0 && (run == GROW0 || run == GROW0 + 1u) && nback == 1);
}

/* ---- file pages (0033; Phase 6 step 5) ----
 *
 * A simulated backing server: two servers (endpoints in root's SRV0 and
 * SRV0 + 1), four files, each file's capability minted from its server's
 * endpoint with the file's number plus one as badge, so mm tells files and
 * servers apart by cap_read's identity (Part A) and the badge. A file's
 * pages hold a pattern of (file, page) until written back. Calls fail on
 * demand (sim.error), past a file's end, and once a server is dead. The
 * helpers' steps are driven by the tests (helper(), drain()). */
#define SRV0 64u
#define FCAP 70u
#define SIM_FILES 6u
#define SIM_PAGES 16u
static struct {
    uint8_t data[SIM_FILES][SIM_PAGES][JOIST_PAGE_SIZE];
    uint64_t size[SIM_FILES];
    unsigned server[SIM_FILES];
    int dead[2];
    int error;          /* the next call fails */
    uint8_t writable[SIM_FILES]; /* its reads say MM_PGR_WRITABLE (libpager's write_lock false) */
    unsigned calls[MM_PG_EVICTED + 1u];
    unsigned refused;   /* page requests on a badge other than a file's private one */
    uint32_t next_slot;
    uint32_t next_pslot; /* the private capabilities PG_HELLO gives: from the top down */
    int no_pcap;        /* PG_HELLO answers OK but gives none (a pager of before 0033's amendment) */
} sim;
/* A file's private badge (0033's amendment of 2026-11-29): never handed
 * out but to mm, in PG_HELLO's reply; the generation its HELLOs count. */
#define SIM_PRIV(f, gen) (0x1000u + (gen) * 0x10u + (f))
static unsigned sim_pgen[SIM_FILES];
struct ans {
    uint32_t token;
    unsigned kind;
    uint64_t value;
};
static struct ans ans[256];
static unsigned nans;
static uint32_t next_token;

static void k_answer(void *ctx, uint32_t token, unsigned kind, uint64_t value)
{
    (void)ctx;
    if (nans < 256u) {
        ans[nans++] = (struct ans){token, kind, value};
    }
}

/* The answer given token, or 0 (kind) if none yet. */
static unsigned answer_of(uint32_t token, uint64_t *value)
{
    for (unsigned i = nans; i-- > 0;) {
        if (ans[i].token == token) {
            *value = ans[i].value;
            return ans[i].kind;
        }
    }
    return 0;
}

static uint8_t pattern(unsigned f, uint64_t p, unsigned i)
{
    return (uint8_t)(f * 31u + p * 7u + i + 1u);
}

/* The world with files: servers A (files 0, 1, 4, 5) and B (files 2, 3),
 * each file 6 pages but file 3 (2 pages and a half). */
static void file_world(void)
{
    setup();
    memset(&sim, 0, sizeof sim);
    nans = 0;
    next_token = 1;
    for (unsigned f = 0; f < SIM_FILES; f++) {
        sim.server[f] = f < 4u ? f / 2u : 0u; /* files 4 and 5: server A too */
        sim.size[f] = f == 3 ? 2u * JOIST_PAGE_SIZE + 100u : 6u * JOIST_PAGE_SIZE;
        for (uint64_t p = 0; p < SIM_PAGES; p++) {
            for (unsigned i = 0; i < JOIST_PAGE_SIZE; i++) {
                sim.data[f][p][i] = pattern(f, p, i);
            }
        }
    }
    sim.next_slot = FCAP;
    sim.next_pslot = 2u * JOIST_CNODE_LEAF - 1u;
    memset(sim_pgen, 0, sizeof sim_pgen);
    static const struct mm_pops pops = {.ctx = NULL, .answer = k_answer};
    mm_set_pops(&m, &pops);
    if (joist_cspace_grow(&k, root, 1) != JOIST_OK || joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, SRV0) != JOIST_OK ||
        joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, SRV0 + 1u) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the servers could not be made", 0);
    }
}

/* A new capability to file f (minted from its server's endpoint): its
 * slot, identity and badge. */
static uint32_t file_cap(unsigned f, uint64_t *ident)
{
    uint32_t s = sim.next_slot++;
    struct joist_cap cp = {0};
    if (s >= sim.next_pslot ||
        joist_cap_mint(&k, root, SRV0 + sim.server[f], s, JOIST_R_SEND, f + 1u) != JOIST_OK ||
        joist_cap_read(&k, root, s, &cp) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "a file capability could not be made", 0);
    }
    *ident = joist_cap_ident(&k, &cp);
    return s;
}

/* The simulated server's side of a call. As libpager does (0033's
 * amendment of 2026-11-29): PG_HELLO on a file's public badge gives mm a
 * private capability of its own (a new badge, the file's earlier one
 * forgotten); every other request is answered only on that private badge,
 * and refused (counted) on any other. */
static void sim_call(const struct mm_job *j, struct mm_jobres *r)
{
    struct joist_cap cp = {0};
    *r = (struct mm_jobres){0};
    unsigned f = SIM_FILES;
    int priv = 0;
    if (joist_cap_read(&k, root, j->slot, &cp) == JOIST_OK && cp.badge >= 1u && cp.badge <= SIM_FILES) {
        f = (unsigned)cp.badge - 1u;
    }
    for (unsigned g = 0; f == SIM_FILES && g < SIM_FILES; g++) {
        if (cp.badge == SIM_PRIV(g, sim_pgen[g]) && sim_pgen[g] != 0) {
            f = g;
            priv = 1;
        }
    }
    if (f == SIM_FILES) {
        r->status = MM_PR_DEAD; /* not a capability to a file: as a dead one */
        return;
    }
    sim.calls[j->op]++;
    if (sim.dead[sim.server[f]]) {
        r->status = MM_PR_DEAD;
        return;
    }
    if (j->op != MM_PG_HELLO && !priv) {
        sim.refused++;
        r->status = MM_PR_ERROR;
        return;
    }
    if (sim.error) {
        sim.error--;
        r->status = MM_PR_ERROR;
        return;
    }
    uint64_t pages = (sim.size[f] + JOIST_PAGE_SIZE - 1u) / JOIST_PAGE_SIZE;
    switch (j->op) {
    case MM_PG_HELLO:
        r->size = sim.size[f];
        if (!sim.no_pcap) {
            uint32_t ps = sim.next_pslot--;
            sim_pgen[f]++;
            if (ps < sim.next_slot ||
                joist_cap_mint(&k, root, SRV0 + sim.server[f], ps, JOIST_R_SEND, SIM_PRIV(f, sim_pgen[f])) != JOIST_OK) {
                jt_fail(__FILE__, __LINE__, "a private capability could not be made", 0);
            }
            r->pcap = ps;
        }
        break;
    case MM_PG_READ:
        if (j->page >= pages) {
            r->status = MM_PR_PAST_END;
        } else {
            memcpy(j->buf, sim.data[f][j->page], JOIST_PAGE_SIZE);
            r->writable = sim.writable[f];
        }
        break;
    case MM_PG_WRITE:
        if (j->page < SIM_PAGES) {
            memcpy(sim.data[f][j->page], j->buf, JOIST_PAGE_SIZE);
        }
        break;
    default:
        break;
    }
}

/* Helper h's next call made and its outcome given: 1 if there was one. */
static int helper(unsigned h)
{
    struct mm_job j;
    if (!mm_helper_take(&m, h, &j)) {
        return 0;
    }
    struct mm_jobres r;
    sim_call(&j, &r);
    mm_helper_done(&m, h, &r);
    return 1;
}

/* The helpers run until none has work. Bounded, far above any test's need
 * (a round is at least one job done; the longest drain here is a few
 * thousand): a mm that never runs out of work fails a check instead of
 * keeping the tests from ending. That is what happens to a fault at its
 * tree's ceiling when the page just read in for it may be evicted (MM_FRESH
 * ignored): served again it makes its room again (work_step), of that very
 * page, and has it read again, for ever. */
#define DRAIN_ROUNDS 1000000u
static void drain(void)
{
    unsigned rounds = 0;
    for (int any = 1; any;) {
        any = 0;
        for (unsigned h = 0; h < MM_HELPERS; h++) {
            any |= helper(h);
        }
        if (any && ++rounds > DRAIN_ROUNDS) {
            JT_CHECK(rounds <= DRAIN_ROUNDS); /* the helpers never ran out of work */
            return;
        }
    }
}

/* MAP_FILE through to its answer (the helpers drained); fwrite: the
 * capability carries MM_PAGER_W. */
static int mapf_w(uint32_t task, uint64_t va, uint64_t n, uint64_t fpage, unsigned perms, unsigned f, int fwrite)
{
    uint64_t ident;
    uint32_t s = file_cap(f, &ident);
    uint32_t tok = next_token++;
    int er = mm_map_file(&m, task, va, n, fpage, perms, fwrite, s, ident, f + 1u, tok);
    if (er != MM_PENDING) {
        return er;
    }
    drain();
    uint64_t v = 0;
    return answer_of(tok, &v) == MM_ANS_RESULT ? (int)v : -1;
}

static int mapf(uint32_t task, uint64_t va, uint64_t n, uint64_t fpage, unsigned perms, unsigned f)
{
    return mapf_w(task, va, n, fpage, perms, f, 1);
}

/* A fault through to its answer: MM_FAULT_RESUME or MM_FAULT_PASS (*code);
 * MM_FAULT_WAIT if still unanswered after the helpers drained. */
static int fault_f(uint32_t task, uint64_t va, unsigned access, uint64_t *code)
{
    uint32_t tok = next_token++;
    *code = 0;
    int r = mm_fault_at(&m, task, va, access, tok, code);
    if (r != MM_FAULT_WAIT) {
        return r;
    }
    drain();
    unsigned kind = answer_of(tok, code);
    return kind == MM_ANS_RESUME ? MM_FAULT_RESUME : kind == MM_ANS_PASS ? MM_FAULT_PASS : MM_FAULT_WAIT;
}

/* mm's record of the simulation's file f (its badge is f + 1), or MM_FILES. */
static uint32_t mm_file_of(unsigned f)
{
    for (uint32_t i = 0; i < MM_FILES; i++) {
        if (m.file[i].live && m.file[i].badge == f + 1u) {
            return i;
        }
    }
    return MM_FILES;
}

/* The cached page of the simulation's file f's page p, or -1. */
static int64_t cached(unsigned f, uint64_t p)
{
    uint32_t i = mm_file_of(f);
    for (uint32_t q = 0; i < MM_FILES && q < m.npages; q++) {
        if (m.pg[q].file == i + 1u && m.pg[q].fpage == p) {
            return q;
        }
    }
    return -1;
}

JT_TEST(mm_file_read_fault_waits_for_a_helper)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 4, 1, 0, 0) == MM_OK); /* file 0's pages 1-4, read-only, private */
    JT_CHECK(sim.calls[MM_PG_HELLO] == 1 && m.file[0].ready && m.file[0].size == 6u * JOIST_PAGE_SIZE);
    uint64_t code = 0;
    uint32_t tok = next_token++;
    JT_CHECK(mm_fault_at(&m, t, 0x401, MM_ACCESS_READ, tok, &code) == MM_FAULT_WAIT);
    JT_CHECK(pte(0x401) == 0 && clean());
    /* The helper's steps, one at a time: take, the call, done. */
    struct mm_job j;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 1);
    JT_CHECK(j.op == MM_PG_READ && j.page == 2 && j.file == 0 && clean());
    JT_CHECK(mm_helper_take(&m, 1, &j) == 0); /* nothing else */
    struct mm_jobres r;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 0); /* busy */
    j = m.helper[0].job;
    sim_call(&j, &r);
    mm_helper_done(&m, 0, &r);
    uint64_t v = 0;
    JT_CHECK(answer_of(tok, &v) == MM_ANS_RESUME);
    JT_CHECK(seen(0x401) != NULL && seen(0x401)[5] == pattern(0, 2, 5) && (pte(0x401) & JOIST_PTE_W) == 0);
    /* Cached: the next fault there, and another mapping's, are served at once. */
    int64_t p = cached(0, 2);
    JT_CHECK(p >= 0 && m.pg[p].refs == 1 && m.pg[p].tree == m.task[t].tree + 1u);
    JT_CHECK(mm_unmap(&m, t, 0x401, 1) == MM_OK && m.pg[p].refs == 0 && cached(0, 2) == p);
    JT_CHECK(mm_map_anon(&m, t, 0x401, 1, 0) == MM_OK && mm_unmap(&m, t, 0x401, 1) == MM_OK);
    JT_REQUIRE(mapf(t, 0x500, 2, 2, 0, 0) == MM_OK);
    JT_CHECK(mm_fault_at(&m, t, 0x500, MM_ACCESS_READ, 99, &code) == MM_FAULT_RESUME && seen(0x500) == m.k.page(NULL, POOL, m.pg[p].off));
    JT_CHECK(sim.calls[MM_PG_READ] == 1 && sim.calls[MM_PG_HELLO] == 1 && clean());
}

JT_TEST(mm_file_one_record_a_file_one_page_a_file_page)
{
    file_world();
    more_tasks();
    /* Two capabilities to file 0 (two mints): one record, the duplicate
     * deleted; file 1 (another badge, the same server): another record. */
    JT_REQUIRE(mapf(t, 0x400, 4, 0, 0, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 4, 0, MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x900, 4, 0, 0, 1) == MM_OK);
    unsigned live = 0;
    for (uint32_t f = 0; f < MM_FILES; f++) {
        live += m.file[f].live;
    }
    JT_CHECK(live == 2 && sim.calls[MM_PG_HELLO] == 2);
    struct joist_cap cp;
    JT_CHECK(joist_cap_read(&k, root, FCAP + 1u, &cp) == JOIST_E_EMPTY); /* the duplicate */
    uint64_t code;
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(d, 0x901, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    /* One pool page for file 0's page 1, mapped in both; file 1's apart. */
    JT_CHECK(seen(0x401) == seen_in(D, 0x801) && seen_in(D, 0x901) != seen(0x401));
    JT_CHECK(m.pg[cached(0, 1)].refs == 2 && sim.calls[MM_PG_READ] == 2 && clean());
}

JT_TEST(mm_file_private_write_copies_and_never_reaches_the_file)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, MM_W, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 4, 0, 0, 0) == MM_OK);
    uint64_t code;
    JT_REQUIRE(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    int64_t p = cached(0, 0);
    JT_CHECK((pte(0x400) & JOIST_PTE_W) == 0); /* read-only, the region writable */
    uint32_t before = m.nfree;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.nfree == before - 1u && (pte(0x400) & JOIST_PTE_W) != 0 && seen(0x400) != seen_in(D, 0x800));
    JT_CHECK(seen(0x400)[9] == pattern(0, 0, 9)); /* a copy */
    seen(0x400)[9] = 0xee;
    JT_CHECK(seen_in(D, 0x800)[9] == pattern(0, 0, 9) && m.pg[p].refs == 1 && !m.pg[p].dirty);
    /* The copy is anonymous, T's tree's; nothing is ever written back. */
    int64_t mi = -1;
    for (uint32_t i = 0; i < m.task[t].nmap; i++) {
        mi = m.task[t].map[i].va == 0x400 ? (int64_t)i : mi;
    }
    JT_CHECK(mi >= 0 && m.pg[m.task[t].map[mi].page].file == 0 && m.pg[m.task[t].map[mi].page].tree == m.task[t].tree + 1u);
    /* A write fault on a page not there yet: copied at once. */
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x402)[0] == pattern(0, 2, 0) && cached(0, 2) >= 0 && m.pg[cached(0, 2)].refs == 0);
    JT_CHECK(mm_sync(&m, t, 0x400, 4, 5) == MM_OK);
    drain();
    JT_CHECK(sim.calls[MM_PG_WRITE] == 0 && sim.calls[MM_PG_UNLOCK] == 0 && sim.data[0][0][9] == pattern(0, 0, 9));
    JT_CHECK(clean());
}

JT_TEST(mm_file_shared_write_unlocks_dirties_and_syncs)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 4, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK((pte(0x401) & JOIST_PTE_W) == 0);
    /* The first write: a PG_UNLOCK by a helper, then dirty and writable. */
    uint32_t tok = next_token++;
    JT_REQUIRE(mm_fault_at(&m, t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, tok, &code) == MM_FAULT_WAIT);
    struct mm_job j;
    JT_REQUIRE(mm_helper_take(&m, 2, &j) == 1 && j.op == MM_PG_UNLOCK && j.page == 1);
    struct mm_jobres r;
    sim_call(&j, &r);
    mm_helper_done(&m, 2, &r);
    int64_t p = cached(0, 1);
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESUME && m.pg[p].dirty && (pte(0x401) & JOIST_PTE_W) != 0);
    seen(0x401)[3] = 0x77;
    /* D sees it at once (one page), and writes it without an unlock (dirty). */
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen_in(D, 0x801)[3] == 0x77 && sim.calls[MM_PG_UNLOCK] == 1);
    seen_in(D, 0x801)[4] = 0x78;
    JT_CHECK(sim.data[0][1][3] == pattern(0, 1, 3)); /* not yet the file's */
    /* msync: written back, clean, read-only in both again. */
    tok = next_token++;
    JT_REQUIRE(mm_sync(&m, t, 0x400, 4, tok) == MM_PENDING);
    drain();
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESULT && code == MM_OK);
    JT_CHECK(sim.data[0][1][3] == 0x77 && sim.data[0][1][4] == 0x78 && sim.calls[MM_PG_WRITE] == 1);
    JT_CHECK(!m.pg[p].dirty && (pte(0x401) & JOIST_PTE_W) == 0 && (pte_in(D, 0x801) & JOIST_PTE_W) == 0);
    /* Clean: the next write unlocks again; a sync with nothing dirty is done at once. */
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 2 && m.pg[p].dirty);
    JT_CHECK(mm_sync(&m, t, 0x402, 2, 1) == MM_OK);
    JT_CHECK(mm_sync(&m, t, 0x3ff, 2, 1) == MM_E_STATE && clean());
}

JT_TEST(mm_file_past_the_end_passes_bus_adrerr)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 4, 1, 0, 3) == MM_OK); /* file 3: pages 0-2 (the last partial) */
    uint64_t code;
    JT_CHECK(fault_f(t, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME); /* page 2: partial */
    JT_CHECK(fault_f(t, 0x402, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(sim.calls[MM_PG_READ] == 1 && pte(0x402) == 0);
    /* The server says so itself (its file shrank, mm not told): the same. */
    sim.size[3] = JOIST_PAGE_SIZE;
    JT_CHECK(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(cached(3, 1) < 0 && m.nfree == POOL_PAGES - 1u && clean());
}

JT_TEST(mm_file_pager_error_passes_bus_objerr)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, MM_W | MM_SHARED, 2) == MM_OK);
    uint64_t code;
    sim.error = 1;
    JT_CHECK(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_OBJERR);
    JT_CHECK(cached(2, 0) < 0 && m.nfree == POOL_PAGES);
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    sim.error = 1; /* the unlock refused */
    JT_CHECK(fault_f(t, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_PASS && code == MM_BUS_OBJERR);
    JT_CHECK(!m.pg[cached(2, 0)].dirty);
    /* A write-back refused: the page stays dirty, counted, and the sync says so. */
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    sim.error = 1;
    uint32_t tok = next_token++;
    JT_REQUIRE(mm_sync(&m, t, 0x400, 1, tok) == MM_PENDING);
    drain();
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESULT && code == MM_E_PAGER);
    JT_CHECK(m.pg[cached(2, 0)].dirty && m.pg[cached(2, 0)].wberr && m.wb_errors == 1 && clean());
    /* Eviction leaves it; a sync that succeeds clears it. */
    tok = next_token++;
    JT_REQUIRE(mm_sync(&m, t, 0x400, 1, tok) == MM_PENDING);
    drain();
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESULT && code == MM_OK && !m.pg[cached(2, 0)].wberr);
    /* A MAP_FILE whose PG_HELLO fails: refused, its capability let go. */
    sim.error = 1;
    JT_CHECK(mapf(t, 0x600, 1, 0, 0, 1) == MM_E_PAGER);
    unsigned live = 0;
    for (uint32_t f = 0; f < MM_FILES; f++) {
        live += m.file[f].live;
    }
    JT_CHECK(live == 1 && clean());
}

JT_TEST(mm_file_dead_server_keeps_its_cached_pages)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    seen(0x401)[0] = 0x55;
    JT_REQUIRE(mm_unmap(&m, t, 0x402, 1) == MM_OK); /* dirty, unmapped, cached */
    sim.dead[0] = 1;
    uint64_t ident = m.file[0].ident;
    mm_server_gone(&m, ident);
    JT_CHECK(m.file[0].dead && m.lost_dirty == 1 && cached(0, 2) < 0); /* never to be written */
    /* What is cached stays mapped and served, the dirty page too. */
    JT_CHECK(seen(0x400) != NULL && seen(0x401)[0] == 0x55 && seen_in(D, 0x801)[0] == 0x55);
    JT_CHECK(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && seen_in(D, 0x800) == seen(0x400));
    /* Not cached: BUS_OBJERR; a clean page's first write too (no unlock). */
    JT_CHECK(fault_f(t, 0x403, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_OBJERR);
    JT_CHECK(fault_f(t, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_PASS && code == MM_BUS_OBJERR);
    /* The dirty page dropped when its last mapper goes, counted. */
    JT_REQUIRE(mm_unmap(&m, t, 0x401, 1) == MM_OK && cached(0, 1) >= 0);
    JT_REQUIRE(mm_unmap(&m, d, 0x801, 1) == MM_OK);
    JT_CHECK(cached(0, 1) < 0 && m.lost_dirty == 2);
    /* A new MAP_FILE of a dead server's file is refused; a sync says so. */
    JT_CHECK(mapf(t, 0x600, 1, 0, 0, 0) == MM_E_PAGER && mapf(t, 0x600, 1, 0, 0, 1) != MM_OK);
    JT_CHECK(mm_sync(&m, t, 0x400, 1, 7) == MM_E_PAGER && clean());
    /* All mappings gone: the file's record let go with its last page. */
    JT_REQUIRE(mm_unmap(&m, t, 0x400, 6) == MM_OK && mm_unmap(&m, d, 0x800, 6) == MM_OK);
    JT_CHECK(!m.file[0].live && m.nfree == POOL_PAGES && clean());
}

JT_TEST(mm_file_dead_server_mid_call_ends_the_fault)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, 0, 0) == MM_OK);
    uint64_t code;
    JT_REQUIRE(mm_fault_at(&m, t, 0x400, MM_ACCESS_READ, 50, &code) == MM_FAULT_WAIT);
    JT_REQUIRE(mm_fault_at(&m, t, 0x401, MM_ACCESS_READ, 51, &code) == MM_FAULT_WAIT);
    struct mm_job j;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 1 && j.op == MM_PG_READ);
    sim.dead[0] = 1; /* its call ends E_PEER */
    struct mm_jobres r;
    sim_call(&j, &r);
    JT_CHECK(r.status == MM_PR_DEAD);
    mm_helper_done(&m, 0, &r);
    JT_CHECK(answer_of(50, &code) == MM_ANS_PASS && code == MM_BUS_OBJERR);
    JT_CHECK(answer_of(51, &code) == MM_ANS_PASS && code == MM_BUS_OBJERR); /* the other at once */
    JT_CHECK(m.file[0].dead && m.nfree == POOL_PAGES && clean());
}

/* The helper rule (0033, as amended 2026-11-24): one helper busy a file, at
 * most MM_SERVER_HELPERS (3 of the 4) a server, the oldest eligible work
 * first. */

/* Helper h's call, made now. */
static void finish(unsigned h)
{
    struct mm_job j = m.helper[h].job;
    struct mm_jobres r;
    sim_call(&j, &r);
    mm_helper_done(&m, h, &r);
}

JT_TEST(mm_file_one_helper_a_file_a_hung_file_stalls_only_its_own)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (the small build's badge accounts can't hold 3 files' capabilities and their private ones) */
    }
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 0) == MM_OK); /* server A */
    JT_REQUIRE(mapf(t, 0x500, 6, 0, 0, 1) == MM_OK); /* server A, another file */
    JT_REQUIRE(mapf(d, 0x800, 6, 0, 0, 2) == MM_OK); /* server B */
    uint64_t code;
    for (unsigned i = 0; i < 3; i++) {
        JT_REQUIRE(mm_fault_at(&m, t, 0x400 + i, MM_ACCESS_READ, 100 + i, &code) == MM_FAULT_WAIT);
        JT_REQUIRE(mm_fault_at(&m, t, 0x500 + i, MM_ACCESS_READ, 110 + i, &code) == MM_FAULT_WAIT);
        JT_REQUIRE(mm_fault_at(&m, d, 0x800 + i, MM_ACCESS_READ, 120 + i, &code) == MM_FAULT_WAIT);
    }
    /* Helper 0 takes file 0's first and hangs; the others take file 1's
     * (the same server) and file 2's, never file 0's. */
    struct mm_job hung;
    JT_REQUIRE(mm_helper_take(&m, 0, &hung) == 1 && hung.file == mm_file_of(0));
    for (unsigned n = 0; n < 4; n++) {
        for (unsigned h = 1; h < MM_HELPERS; h++) {
            struct mm_job j;
            if (mm_helper_take(&m, h, &j)) {
                JT_CHECK(j.file != hung.file);
                JT_CHECK(clean());
                finish(h);
            }
        }
    }
    for (unsigned i = 0; i < 3; i++) {
        JT_CHECK(answer_of(110 + i, &code) == MM_ANS_RESUME && answer_of(120 + i, &code) == MM_ANS_RESUME);
        JT_CHECK(answer_of(100 + i, &code) == 0);
    }
    /* File 0's work waits for its one helper: never two on it. */
    for (unsigned h = 1; h < MM_HELPERS; h++) {
        struct mm_job j;
        JT_CHECK(mm_helper_take(&m, h, &j) == 0);
    }
    /* Two helpers on one file: mm_check says so. */
    m.helper[1] = m.helper[0];
    m.helper[1].work = 0;
    m.helper[1].pg = 0;
    m.helper[1].job.op = MM_PG_EVICTED;
    JT_CHECK(mm_check(&m, NULL, 0) != 0);
    m.helper[1] = (struct mm_helper){0};
    JT_CHECK(clean());
    finish(0);
    drain();
    for (unsigned i = 0; i < 3; i++) {
        JT_CHECK(answer_of(100 + i, &code) == MM_ANS_RESUME);
    }
    JT_CHECK(clean());
}

/* ext2fs's shape (0033's amendment): the server, paging file 0 in, faults on
 * file 1, which it serves too (its disk image); that fault's page-in must go
 * on while the first is in hand, or neither ever finishes. */
JT_TEST(mm_file_nested_page_in_through_a_second_file_of_the_same_server)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 0) == MM_OK); /* a client's mapping of file 0 */
    JT_REQUIRE(mapf(d, 0x800, 6, 0, 0, 1) == MM_OK); /* the server's own of file 1 */
    uint64_t code;
    JT_REQUIRE(mm_fault_at(&m, t, 0x402, MM_ACCESS_READ, 130, &code) == MM_FAULT_WAIT);
    struct mm_job outer;
    JT_REQUIRE(mm_helper_take(&m, 0, &outer) == 1 && outer.op == MM_PG_READ && outer.file == mm_file_of(0));
    /* Inside its PG_READ the server touches its mapping of file 1. */
    JT_REQUIRE(mm_fault_at(&m, d, 0x803, MM_ACCESS_READ, 131, &code) == MM_FAULT_WAIT);
    struct mm_job inner;
    JT_REQUIRE(mm_helper_take(&m, 1, &inner) == 1);
    JT_CHECK(inner.op == MM_PG_READ && inner.file == mm_file_of(1) && inner.page == 3);
    JT_CHECK(m.file[inner.file].ident == m.file[outer.file].ident && clean());
    finish(1);
    JT_CHECK(answer_of(131, &code) == MM_ANS_RESUME && seen_in(D, 0x803)[9] == pattern(1, 3, 9));
    JT_CHECK(answer_of(130, &code) == 0);
    finish(0); /* the server's page-in finishes */
    JT_CHECK(answer_of(130, &code) == MM_ANS_RESUME && seen(0x402)[9] == pattern(0, 2, 9));
    JT_CHECK(clean());
}

JT_TEST(mm_file_a_hostile_server_holds_at_most_three_helpers)
{
    if (JOIST_MAX_BADGE_ACCTS < 5u) {
        return; /* (the small build's badge accounts can't hold 5 files' capabilities at once) */
    }
    file_world();
    more_tasks();
    static const unsigned afile[4] = {0, 1, 4, 5}; /* server A's */
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(mapf(t, 0x400 + 0x100u * i, 6, 0, 0, afile[i]) == MM_OK);
    }
    JT_REQUIRE(mapf(d, 0x800, 6, 0, 0, 2) == MM_OK); /* server B */
    uint64_t code;
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(mm_fault_at(&m, t, 0x400 + 0x100u * i, MM_ACCESS_READ, 140 + i, &code) == MM_FAULT_WAIT);
    }
    JT_REQUIRE(mm_fault_at(&m, d, 0x800, MM_ACCESS_READ, 150, &code) == MM_FAULT_WAIT); /* the newest */
    /* A takes three helpers and keeps them (hung); the fourth goes to B,
     * though A's fourth file's fault is older. */
    struct mm_job j;
    for (unsigned h = 0; h < MM_SERVER_HELPERS; h++) {
        JT_REQUIRE(mm_helper_take(&m, h, &j) == 1 && j.file == mm_file_of(afile[h]));
    }
    JT_REQUIRE(mm_helper_take(&m, 3, &j) == 1);
    JT_CHECK(j.file == mm_file_of(2) && clean());
    finish(3);
    JT_CHECK(answer_of(150, &code) == MM_ANS_RESUME);
    JT_CHECK(mm_helper_take(&m, 3, &j) == 0); /* A's fourth: barred while three are A's */
    /* Four on one server: mm_check says so. */
    m.helper[3] = m.helper[0];
    m.helper[3].work = 0;
    m.helper[3].pg = 0;
    m.helper[3].job.op = MM_PG_EVICTED;
    m.helper[3].job.file = mm_file_of(5);
    m.helper[3].job.slot = m.file[mm_file_of(5)].slot;
    JT_CHECK(mm_check(&m, NULL, 0) != 0);
    m.helper[3] = (struct mm_helper){0};
    JT_CHECK(clean());
    /* One of A's ends: its fourth file goes on. */
    finish(1);
    JT_CHECK(answer_of(141, &code) == MM_ANS_RESUME);
    JT_REQUIRE(mm_helper_take(&m, 3, &j) == 1 && j.file == mm_file_of(5));
    finish(3);
    finish(0);
    finish(2);
    for (unsigned i = 0; i < 4; i++) {
        JT_CHECK(answer_of(140 + i, &code) == MM_ANS_RESUME);
    }
    JT_CHECK(clean());
}

JT_TEST(mm_file_oldest_eligible_work_first)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (the small build's badge accounts can't hold 3 files' capabilities and their private ones) */
    }
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 0) == MM_OK); /* A */
    JT_REQUIRE(mapf(t, 0x500, 6, 0, 0, 1) == MM_OK); /* A */
    JT_REQUIRE(mapf(d, 0x800, 6, 0, 0, 2) == MM_OK); /* B */
    uint64_t code;
    JT_REQUIRE(mm_fault_at(&m, t, 0x400, MM_ACCESS_READ, 160, &code) == MM_FAULT_WAIT); /* file 0, oldest */
    JT_REQUIRE(mm_fault_at(&m, t, 0x401, MM_ACCESS_READ, 161, &code) == MM_FAULT_WAIT); /* file 0 */
    JT_REQUIRE(mm_fault_at(&m, d, 0x800, MM_ACCESS_READ, 162, &code) == MM_FAULT_WAIT); /* file 2 */
    JT_REQUIRE(mm_fault_at(&m, t, 0x500, MM_ACCESS_READ, 163, &code) == MM_FAULT_WAIT); /* file 1 */
    struct mm_job j;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 1 && j.file == mm_file_of(0) && j.page == 0);
    /* File 0's second is barred (its file busy): the next oldest, file 2's. */
    JT_REQUIRE(mm_helper_take(&m, 1, &j) == 1 && j.file == mm_file_of(2));
    JT_REQUIRE(mm_helper_take(&m, 2, &j) == 1 && j.file == mm_file_of(1));
    JT_CHECK(mm_helper_take(&m, 3, &j) == 0);
    finish(2);
    finish(1);
    JT_CHECK(mm_helper_take(&m, 1, &j) == 0); /* still file 0's alone */
    finish(0);
    JT_REQUIRE(mm_helper_take(&m, 3, &j) == 1 && j.file == mm_file_of(0) && j.page == 1);
    finish(3);
    for (unsigned i = 0; i < 4; i++) {
        JT_CHECK(answer_of(160 + i, &code) == MM_ANS_RESUME);
    }
    JT_CHECK(clean());
}

JT_TEST(mm_file_faults_on_one_page_share_one_read)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 2, 0, 0, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 2, 0, 0, 0) == MM_OK);
    uint64_t code;
    JT_REQUIRE(mm_fault_at(&m, t, 0x400, MM_ACCESS_READ, 60, &code) == MM_FAULT_WAIT);
    JT_REQUIRE(mm_fault_at(&m, d, 0x800, MM_ACCESS_READ, 61, &code) == MM_FAULT_WAIT);
    JT_REQUIRE(mm_fault_at(&m, t, 0x400, MM_ACCESS_READ, 62, &code) == MM_FAULT_WAIT); /* another thread */
    drain();
    JT_CHECK(sim.calls[MM_PG_READ] == 1 && answer_of(60, &code) == MM_ANS_RESUME &&
             answer_of(61, &code) == MM_ANS_RESUME && answer_of(62, &code) == MM_ANS_RESUME);
    JT_CHECK(seen(0x400) == seen_in(D, 0x800) && m.pg[cached(0, 0)].refs == 2 && clean());
}

JT_TEST(mm_file_task_gone_while_its_fault_waits)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 2, 0, 0, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 2, 0, 0, 2) == MM_OK);
    uint64_t code;
    JT_REQUIRE(mm_fault_at(&m, t, 0x400, MM_ACCESS_READ, 70, &code) == MM_FAULT_WAIT);
    JT_REQUIRE(mm_fault_at(&m, d, 0x800, MM_ACCESS_READ, 71, &code) == MM_FAULT_WAIT);
    struct mm_job j;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 1 && j.file == 0); /* T's, in hand */
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK && joist_task_destroy(&k, root, TD) == JOIST_OK &&
               joist_task_destroy(&k, root, TC) == JOIST_OK && k_finish(NULL) == 1);
    mm_task_gone(&m, t);
    mm_task_gone(&m, d);
    mm_task_gone(&m, c);
    JT_CHECK(answer_of(70, &code) == MM_ANS_GONE && answer_of(71, &code) == MM_ANS_GONE && clean());
    struct mm_jobres r;
    sim_call(&j, &r);
    mm_helper_done(&m, 0, &r);
    /* The page came: cached, mm's own now (its tree went), no mapper. */
    int64_t p = cached(0, 0);
    JT_CHECK(p >= 0 && m.pg[p].refs == 0 && m.pg[p].tree == MM_TREE_MM && m.own == 1);
    drain();
    JT_CHECK(sim.calls[MM_PG_READ] == 1 && clean());
}

JT_TEST(mm_file_cached_page_charged_once_then_mms_own)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, 0, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 4, 0, 0, 0) == MM_OK);
    uint64_t code;
    uint32_t rt = m.task[t].tree;
    uint32_t rd = m.task[d].tree;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    /* Each charged to the tree that first faulted it in, once. */
    JT_CHECK(m.tree[rt].pages == 1 && m.tree[rd].pages == 1);
    /* T's tree's last tasks go (T and its child C): its page, still mapped by
     * D, is mm's own; the tree goes with it. */
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK && joist_task_destroy(&k, root, TC) == JOIST_OK &&
               k_finish(NULL) == 1);
    mm_task_gone(&m, t);
    JT_CHECK(m.tree[rt].live && clean());
    mm_task_gone(&m, c);
    JT_CHECK(!m.tree[rt].live && m.own == 1 && m.pg[cached(0, 0)].tree == MM_TREE_MM);
    JT_CHECK(seen_in(D, 0x800) != NULL && clean());
    /* A ceiling of D's own pages doesn't count the cached page D maps. */
    JT_REQUIRE(mm_set_limit(&m, d, 0, 1, MM_MAX_TASKS) == MM_OK);
    JT_CHECK(fault_f(d, 0x802, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(clean());
}

JT_TEST(mm_file_eviction_oldest_clean_first_from_every_mapper)
{
    file_world();
    more_tasks();
    m.low = POOL_PAGES - 8u; /* at most 8 pages in use */
    m.fresh = 1;             /* the newest page read in left alone (8 would be all of them here) */
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x900, 6, 0, MM_W | MM_SHARED, 2) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x600, 4, MM_W) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 4; i++) {
        JT_REQUIRE(fault_f(t, 0x600 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* anonymous: 4 */
    }
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME); /* the oldest */
    JT_REQUIRE(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME); /* the same page */
    JT_REQUIRE(fault_f(d, 0x901, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* dirty */
    seen_in(D, 0x901)[1] = 0x99;
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.nfree == POOL_PAGES - 7u && m.evicted == 0);
    /* Two more: file 0's page 0, the oldest clean, goes from T and D both. */
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x403, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.evicted == 1 && cached(0, 0) < 0 && pte(0x400) == 0 && pte_in(D, 0x800) == 0);
    JT_CHECK(cached(2, 1) >= 0 && cached(0, 3) >= 0); /* the dirty one; the newest */
    JT_CHECK(sim.calls[MM_PG_EVICTED] == m.evicted && clean());
    /* Faulted again: read again. */
    JT_REQUIRE(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && seen_in(D, 0x800)[0] == pattern(0, 0, 0));
    /* Pages 1-3 and the one just read are clean; the dirty one is next only
     * once written: evict all clean ones, then it is written and goes. */
    m.low = POOL_PAGES - 4u;
    mm_evict(&m);
    drain();
    JT_CHECK(cached(2, 1) < 0 && sim.data[2][1][1] == 0x99 && pte_in(D, 0x901) == 0);
    /* Anonymous pages are never evicted. */
    for (uint64_t i = 0; i < 4; i++) {
        JT_CHECK(seen(0x600 + i) != NULL);
    }
    JT_CHECK(cached(0, 0) >= 0 && m.nfree == POOL_PAGES - 5u && clean()); /* the newest kept (fresh) */
}

/* Found by pageroot (Phase 6 step 6): with the pool full of cached pages, a
 * page a tree may have, and a new tree's reservation (0028), are had by
 * evicting clean cached pages, not refused. */
JT_TEST(mm_file_a_full_cache_gives_way_to_a_page_and_a_new_tree)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (the small build's badge accounts can't hold 6 files' capabilities at once) */
    }
    file_world();
    more_tasks();
    JT_REQUIRE(mm_set_limit(&m, t, MM_TREE_RESERVE, POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(m.tree[m.task[t].tree].pages == 0); /* T's 32 kept: D (reserve 0) has 16 of the 48 */
    m.low = 2;
    static const unsigned files[4] = {0, 1, 2, 4};
    uint64_t code;
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(mapf(d, 0x800 + 0x10u * i, 6, 0, 0, files[i]) == MM_OK);
    }
    for (unsigned i = 0; i < 4; i++) {
        for (uint64_t p = 0; p < 6; p++) {
            JT_CHECK(fault_f(d, 0x800 + 0x10u * i + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
            JT_CHECK(seen_in(D, 0x800 + 0x10u * i + p) != NULL &&
                     seen_in(D, 0x800 + 0x10u * i + p)[3] == pattern(files[i], p, 3));
        }
    }
    JT_CHECK(m.evicted >= 8u && clean()); /* 24 read into D's 16 */
    /* An anonymous page of D's: one of its cached ones gives way. */
    JT_REQUIRE(mm_map_anon(&m, d, 0xa00, 4, MM_W) == MM_OK);
    for (uint64_t i = 0; i < 4; i++) {
        JT_CHECK(fault_f(d, 0xa00 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    }
    JT_CHECK(clean());
    /* D goes (its cached pages mm's own now); T, its reservation given up,
     * reads more; then a new tree, whose reservation needs 32 free. */
    mm_task_gone(&m, d);
    JT_REQUIRE(mm_set_limit(&m, t, 0, POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 5) == MM_OK && mapf(t, 0x500, 3, 0, 0, 3) == MM_OK);
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(fault_f(t, 0x400 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    for (uint64_t p = 0; p < 3; p++) {
        JT_CHECK(fault_f(t, 0x500 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(m.nfree < MM_TREE_RESERVE);
    uint32_t d2;
    JT_CHECK(mm_task_add(&m, TD, &d2) == MM_OK && m.nfree >= MM_TREE_RESERVE && clean());
}

/* The owner's answer (2026-11-27): a tree at its own ceiling, its cached
 * file pages filling it, has a page by evicting its own clean cached pages,
 * not SIGBUS. */
JT_TEST(mm_file_a_tree_at_its_ceiling_evicts_its_own_cache)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (as above: 4 files' capabilities at once) */
    }
    file_world();
    more_tasks();
    uint64_t code;
    /* T's cached pages, read first (the oldest): never D's to evict. */
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 5) == MM_OK);
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(t, 0x400 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    static const unsigned files[4] = {0, 1, 2, 4};
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(mapf(d, 0x800 + 0x10u * i, 6, 0, 0, files[i]) == MM_OK);
    }
    JT_REQUIRE(mm_map_anon(&m, d, 0xa00, 2, MM_W) == MM_OK);
    /* Its ceiling, not the pool, binds: 12 pages past its tables. */
    const struct mm_tree *g = &m.tree[m.task[d].tree];
    JT_REQUIRE(mm_set_limit(&m, d, 0, g->tables + 12u, MM_MAX_TASKS) == MM_OK);
    uint64_t evicted0 = m.evicted;
    for (unsigned i = 0; i < 4; i++) {
        for (uint64_t p = 0; p < 6; p++) {
            JT_CHECK(fault_f(d, 0x800 + 0x10u * i + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
            JT_CHECK(seen_in(D, 0x800 + 0x10u * i + p) != NULL &&
                     seen_in(D, 0x800 + 0x10u * i + p)[3] == pattern(files[i], p, 3));
            JT_CHECK(g->pages + g->tables <= g->ceil);
        }
    }
    JT_CHECK(m.evicted >= evicted0 + 12u); /* 24 read into 12 */
    /* An anonymous page too: one of its own cached pages gives way. */
    for (uint64_t i = 0; i < 2; i++) {
        JT_CHECK(fault_f(d, 0xa00 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    }
    JT_CHECK(g->pages + g->tables <= g->ceil && m.nfree > 0 && clean());
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(cached(5, p) >= 0 && pte(0x400 + p) != 0); /* T's untouched */
    }
}

JT_TEST(mm_file_pg_sync_flush_and_return)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 6, 0, MM_W, 0) == MM_OK); /* private */
    uint64_t code;
    for (uint64_t i = 0; i < 3; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
        seen(0x400 + i)[0] = (uint8_t)(0xa0 + i);
    }
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(d, 0x802, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* D's own copy */
    JT_CHECK(seen_in(D, 0x801)[0] == 0xa1 && seen_in(D, 0x802)[0] == 0xa2);
    /* PG_SYNC of page 0: written, the rest still dirty. */
    JT_REQUIRE(mm_pg_sync(&m, 0, 0, 1, 80) == MM_PENDING);
    JT_CHECK(mm_pg_sync(&m, 0, 1, 1, 81) == MM_E_STATE); /* one a file */
    drain();
    JT_CHECK(answer_of(80, &code) == MM_ANS_RESULT && code == MM_OK && sim.data[0][0][0] == 0xa0);
    JT_CHECK(sim.data[0][1][0] == pattern(0, 1, 0) && m.pg[cached(0, 1)].dirty);
    /* PG_FLUSH of page 1: unmapped from T and D, written, dropped. */
    JT_REQUIRE(mm_pg_flush(&m, 0, 1, 1, 0, 82) == MM_PENDING);
    JT_CHECK(pte(0x401) == 0 && pte_in(D, 0x801) == 0 && clean());
    uint64_t c2;
    JT_REQUIRE(mm_fault_at(&m, d, 0x801, MM_ACCESS_READ, 83, &c2) == MM_FAULT_WAIT); /* waits for the flush */
    drain();
    JT_CHECK(answer_of(82, &code) == MM_ANS_RESULT && code == MM_OK && sim.data[0][1][0] == 0xa1);
    JT_CHECK(answer_of(83, &code) == MM_ANS_RESUME && seen_in(D, 0x801)[0] == 0xa1); /* read again */
    /* pager_flush of page 2: the dirty page dropped, not written; D's copy kept. */
    JT_REQUIRE(mm_pg_flush(&m, 0, 2, 1, 1, 84) == MM_OK); /* nothing to wait for */
    JT_CHECK(sim.data[0][2][0] == pattern(0, 2, 0) && cached(0, 2) < 0);
    JT_CHECK(seen_in(D, 0x802)[0] == 0xa2 && pte(0x402) == 0 && m.lost_dirty == 0);
    JT_CHECK(fault_f(t, 0x402, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && seen(0x402)[0] == pattern(0, 2, 0));
    JT_CHECK(clean());
}

JT_TEST(mm_file_pg_size_truncates)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 6, 0, MM_W, 0) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 6; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(fault_f(d, 0x804, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* a private copy */
    JT_REQUIRE(mm_pg_size(&m, 0, 3u * JOIST_PAGE_SIZE + 1u) == MM_OK); /* pages 0-3 */
    JT_CHECK(cached(0, 3) >= 0 && cached(0, 4) < 0 && cached(0, 5) < 0);
    JT_CHECK(pte(0x403) != 0 && pte(0x404) == 0 && pte_in(D, 0x804) == 0); /* copies past it too */
    JT_CHECK(fault_f(t, 0x404, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(fault_f(d, 0x805, MM_ACCESS_WRITE, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(mm_pg_size(&m, 7, 0) == MM_E_STATE && clean());
}

JT_TEST(mm_file_clone_shares_the_cache_and_copies_on_write)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, MM_W, 0) == MM_OK);
    JT_REQUIRE(mapf(t, 0x500, 4, 0, MM_W | MM_SHARED, 1) == MM_OK);
    uint64_t code;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* T's copy */
    JT_REQUIRE(fault_f(t, 0x501, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);  /* clean, shared */
    seen(0x401)[0] = 0x31;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(seen_in(C, 0x400) == seen(0x400) && seen_in(C, 0x401)[0] == 0x31 && seen_in(C, 0x501) == seen(0x501));
    JT_CHECK((pte_in(C, 0x501) & JOIST_PTE_W) == 0); /* clean: read-only, so a write unlocks */
    JT_REQUIRE(fault_f(c, 0x501, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    seen_in(C, 0x501)[0] = 0x42;
    JT_CHECK(seen(0x501)[0] == 0x42); /* one page */
    JT_REQUIRE(fault_f(c, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    seen_in(C, 0x401)[0] = 0x32;
    JT_CHECK(seen(0x401)[0] == 0x31 && clean());
    /* SHARE from a file region is refused; PROTECT across its edge too. */
    JT_CHECK(mm_share(&m, t, 0x400, 1, d, 0x900) == MM_E_STATE);
    JT_REQUIRE(mm_map_anon(&m, t, 0x404, 2, MM_W) == MM_OK);
    JT_CHECK(mm_protect(&m, t, 0x403, 2, 0) == MM_E_STATE);
    JT_CHECK(mm_protect(&m, t, 0x401, 2, 0) == MM_OK && (pte(0x401) & JOIST_PTE_W) == 0);
    JT_CHECK(mm_protect(&m, t, 0x401, 1, MM_W) == MM_OK && clean());
    /* Unmapping the middle of a file region keeps each piece's place in the file. */
    JT_REQUIRE(mm_unmap(&m, t, 0x501, 1) == MM_OK);
    JT_REQUIRE(fault_f(t, 0x502, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x502)[1] == pattern(1, 2, 1) && clean());
}

/* A forked child that has ended, its end not yet heard of by mm (its slots
 * not swept: mm collects a badge later, at a message: its watcher's for
 * the death, or one that comes before it), while the
 * file is truncated under it and its parent: the pages past the new end
 * leave the cache all the same. The kernel refuses to unmap anything from
 * the child, whose space is gone; until Phase 7 step 6 mm then kept the
 * child's records of them, and the pages with them, so that a file grown
 * again showed what it held before it was cut. */
JT_TEST(mm_file_pg_size_beside_a_child_that_has_just_ended)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 6; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK);
    JT_REQUIRE(mm_pg_size(&m, 0, 3u * JOIST_PAGE_SIZE) == MM_OK); /* pages 0-2 */
    JT_CHECK(cached(0, 2) >= 0 && cached(0, 3) < 0 && cached(0, 4) < 0 && cached(0, 5) < 0);
    JT_CHECK(pte(0x402) != 0 && pte(0x403) == 0 && clean());
    mm_task_gone(&m, c);
    JT_CHECK(m.pg[cached(0, 2)].refs == 1 && clean());
    /* Grown again, the pager's page 4 another: read from it, not from before. */
    memset(sim.data[0][4], 0x5c, JOIST_PAGE_SIZE);
    JT_REQUIRE(mm_pg_size(&m, 0, 6u * JOIST_PAGE_SIZE) == MM_OK);
    JT_REQUIRE(fault_f(t, 0x404, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x404)[0] == 0x5c && clean());
}

/* A fork by a tree at its ceiling, most of it its own clean cached pages:
 * the child's page tables, past its first run, count to the ceiling too
 * (grow_tables), and those pages give way to them, as they do to a page
 * (the owner, 2026-11-27: a tree isn't refused by its own cache). Until
 * Phase 7 step 6 such a fork was refused, and refused again. */
JT_TEST(mm_clone_in_a_tree_full_of_its_own_cache)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (as above: 4 files' capabilities at once) */
    }
    file_world();
    grow_world(3);
    m.low = 0; /* (only the ceiling evicts here) */
    uint64_t code;
    /* T's cached pages, read first (the oldest): another tree's, not E's to evict. */
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 5) == MM_OK);
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(t, 0x400 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    /* C: E's child, its first tables as few as E's. */
    JT_REQUIRE(joist_frame_split(&k, root, MEMC, 6, 12) == JOIST_OK &&
               joist_task_create(&k, root, 20, TC) == JOIST_OK &&
               joist_space_donate(&k, root, TC, MEMC) == JOIST_OK && mm_task_add_child(&m, TC, e, &c) == MM_OK);
    C = k.obj[k.cs[root].slot[TC].obj - 1u].target - 1u;
    for (unsigned i = 0; i <= 2; i++) {
        JT_REQUIRE(span_fault(i) == 1);
    }
    static const unsigned files[4] = {0, 1, 2, 4};
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(mapf(e, 0x6400 + 0x10u * i, 6, 0, 0, files[i]) == MM_OK);
        for (uint64_t p = 0; p < 6; p++) {
            JT_REQUIRE(fault_f(e, 0x6400 + 0x10u * i + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
        }
    }
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    JT_REQUIRE(m.task[e].ngrow == 1 && g->tables == MM_TABLE_GROW && g->pages == 3u + 24u);
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables), MM_MAX_TASKS) == MM_OK);
    JT_CHECK(mm_clone(&m, e, c) == MM_OK);
    JT_CHECK(m.task[c].ngrow == 1 && g->tables == 2u * MM_TABLE_GROW && g->pages + g->tables <= anon_top(g->ceil));
    JT_CHECK(m.evicted == MM_TABLE_GROW && clean()); /* no more than the tables took */
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(cached(5, p) >= 0 && pte(0x400 + p) != 0); /* T's untouched */
    }
    /* The last file's pages, the newest, are still there, in both. */
    JT_CHECK(cached(4, 5) >= 0 && pte_in(E, 0x6435) != 0 && pte_in(C, 0x6435) != 0);
    /* One evicted is read again, in the child, at the ceiling still. */
    JT_CHECK(cached(0, 0) < 0 && fault_f(c, 0x6400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen_in(C, 0x6400) != NULL && seen_in(C, 0x6400)[3] == pattern(0, 0, 3));
    JT_CHECK(g->pages + g->tables <= g->ceil && clean());
}

/* A fork of a task whose kernel regions span more 2 MiB tables than the
 * child's first run and the runs its pages took leave room for: the
 * regions' maps grow the child's tables as a page's map does (grow_tables).
 * Until then such a clone failed, MM_E_KERNEL, every time: glibc's
 * processes, their region tables past the child's 16 pages, never forked
 * (Phase 7 step 6; the owner, 2026-12-19). */
#define KL (64u * JOIST_PT_ENTRIES)
JT_TEST(mm_clone_region_maps_grow_the_childs_tables)
{
    setup();
    grow_world(4);
    JT_REQUIRE(joist_frame_split(&k, root, MEMC, 6, 12) == JOIST_OK &&
               joist_task_create(&k, root, 20, TC) == JOIST_OK &&
               joist_space_donate(&k, root, TC, MEMC) == JOIST_OK && mm_task_add_child(&m, TC, e, &c) == MM_OK);
    C = k.obj[k.cs[root].slot[TC].obj - 1u].target - 1u;
    /* E: span 0 (its 6 lent pages), span 1 (a run of 16: 14 left), a
     * region's 4 tables mapped (8 more), spans 2-4 (the run full), span 5
     * (a second run). */
    JT_REQUIRE(span_fault(0) == 1 && span_fault(1) == 1);
    JT_REQUIRE(mm_region_new(&m, e, KL, 4, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, e, RS, 4, &x) == MM_OK);
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(joist_region_map(&k, E, RS, x, i, 1, KL + (uint64_t)i * JOIST_PT_ENTRIES, JOIST_MAP_W) ==
                   JOIST_OK);
        seen_in(E, KL + (uint64_t)i * JOIST_PT_ENTRIES)[7] = (uint8_t)(0x60u + i);
    }
    for (unsigned i = 2; i <= 5; i++) {
        JT_REQUIRE(span_fault(i) == 1);
    }
    JT_REQUIRE(m.task[e].ngrow == 2);
    /* C: its pages take its 6 and 10 of a run; the region's 4 tables need 8. */
    JT_CHECK(mm_clone(&m, e, c) == MM_OK);
    JT_CHECK(m.task[c].ngrow == 2);
    for (unsigned i = 0; i < 4; i++) {
        uint64_t va = KL + (uint64_t)i * JOIST_PT_ENTRIES;
        JT_CHECK(pte_in(C, va) != 0 && seen_in(C, va) != seen_in(E, va) && seen_in(C, va)[7] == 0x60u + i);
    }
    for (unsigned i = 0; i <= 5; i++) {
        JT_CHECK(pte_in(C, 0x400 + (uint64_t)i * JOIST_PT_ENTRIES) != 0);
    }
    JT_CHECK(clean());
}
#undef KL

/* E (grow_world) with its first run of tables full and 24 clean cached
 * pages of its own (files 0, 1, 2 and 4, 6 each, at 0x6400, one span), read
 * after T's 6 (file 5: another tree's, the oldest); its ceiling where it is
 * now and `slack` more. */
static void own_cache_world(uint64_t slack)
{
    file_world();
    grow_world(3);
    m.low = 0; /* (only the ceiling evicts here) */
    uint64_t code;
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 5) == MM_OK);
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(t, 0x400 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    for (unsigned i = 0; i <= 2; i++) {
        JT_REQUIRE(span_fault(i) == 1);
    }
    static const unsigned files[4] = {0, 1, 2, 4};
    for (unsigned i = 0; i < 4; i++) {
        JT_REQUIRE(mapf(e, 0x6400 + 0x10u * i, 6, 0, 0, files[i]) == MM_OK);
        for (uint64_t p = 0; p < 6; p++) {
            JT_REQUIRE(fault_f(e, 0x6400 + 0x10u * i + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
        }
    }
    for (unsigned i = 3; i <= 7; i++) {
        JT_REQUIRE(span_fault(i) == 1); /* the run's last 10 pages */
    }
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    JT_REQUIRE(m.task[e].ngrow == 1 && g->tables == MM_TABLE_GROW && g->pages == 8u + 24u);
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + slack), MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(m.evicted == 0 && clean());
}

/* A fault in a new span by a tree at its ceiling, most of it its own clean
 * cached pages: the span's tables need a run (grow_tables), and those pages
 * give way to it, as to a page and to a clone's runs (the owner,
 * 2026-12-16). Until then the fault was refused. */
JT_TEST(mm_tables_for_a_fault_in_a_tree_full_of_its_own_cache)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (as above) */
    }
    own_cache_world(1); /* (the page itself fits) */
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    JT_CHECK(span_fault(8) == 1);
    JT_CHECK(m.task[e].ngrow == 2 && g->tables == 2u * MM_TABLE_GROW && g->pages + g->tables <= anon_top(g->ceil));
    JT_CHECK(pte_in(E, 0x400 + 8u * JOIST_PT_ENTRIES) != 0);
    JT_CHECK(m.evicted == MM_TABLE_GROW && clean()); /* no more than the run took */
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(cached(5, p) >= 0 && pte(0x400 + p) != 0); /* T's untouched */
        JT_CHECK(cached(0, p) < 0 && cached(1, p) < 0 && cached(4, p) >= 0); /* the oldest went */
    }
    /* One evicted is read again, at the ceiling still. */
    uint64_t code;
    JT_CHECK(fault_f(e, 0x6400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen_in(E, 0x6400) != NULL && seen_in(E, 0x6400)[3] == pattern(0, 0, 3));
    JT_CHECK(g->pages + g->tables <= g->ceil && clean());
}

/* As above, the fault's page a cached one, the oldest of the tree's: it is
 * not the one that gives way (the fault maps it, with no read). */
JT_TEST(mm_tables_for_a_fault_keep_the_page_it_maps)
{
    if (JOIST_MAX_BADGE_ACCTS < 6u) {
        return; /* (as above) */
    }
    own_cache_world(1);
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    JT_REQUIRE(mapf(e, 0x6600, 6, 0, 0, 0) == MM_OK); /* file 0 again, in a new span */
    int64_t p = cached(0, 0);
    unsigned reads = sim.calls[MM_PG_READ];
    uint64_t code;
    JT_CHECK(fault_f(e, 0x6600, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.task[e].ngrow == 2 && g->tables == 2u * MM_TABLE_GROW && g->pages + g->tables <= anon_top(g->ceil));
    JT_CHECK(cached(0, 0) == p && sim.calls[MM_PG_READ] == reads && m.pg[p].refs == 2);
    JT_CHECK(seen_in(E, 0x6600) != NULL && seen_in(E, 0x6600)[3] == pattern(0, 0, 3));
    JT_CHECK(m.evicted == MM_TABLE_GROW - 1u && cached(0, 1) < 0 && clean());
}

/* ---- a clone's file mappings (Phase 7 step 6, item 2): the child counted
 * wherever its parent is ---- */

/* A thread's first write to a MAP_SHARED page: PG_UNLOCK makes it dirty, and
 * the thread, resumed, faults once more on the mapping still read-only. 1 if
 * it can write now. */
static int dirtied(uint32_t task, uint64_t va)
{
    uint64_t code;
    return fault_f(task, va, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME &&
           fault_f(task, va, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME;
}

/* A MAP_SHARED page dirty at the clone is written by both at once, one page;
 * a write-back (here the child's msync) takes W from both and cleans it for
 * both; the first write after it, in either, asks PG_UNLOCK, the other's then
 * nothing. */
JT_TEST(mm_clone_dirty_file_page_written_from_both_tasks)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 4, 1, MM_W | MM_SHARED, 0) == MM_OK); /* pages 1-4 */
    uint64_t code;
    JT_REQUIRE(dirtied(t, 0x401));
    seen(0x401)[0] = 0x21;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    int64_t p = cached(0, 2);
    JT_REQUIRE(p >= 0 && m.pg[p].refs == 2 && m.pg[p].dirty);
    JT_CHECK((pte(0x401) & JOIST_PTE_W) != 0 && (pte_in(C, 0x401) & JOIST_PTE_W) != 0);
    JT_REQUIRE(seen_in(C, 0x401) != NULL && seen_in(C, 0x401) == seen(0x401));
    seen_in(C, 0x401)[1] = 0x22;
    uint32_t tok = next_token++;
    JT_REQUIRE(mm_sync(&m, c, 0x400, 4, tok) == MM_PENDING);
    struct mm_job j;
    struct mm_jobres r;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 1 && j.op == MM_PG_WRITE && j.page == 2);
    JT_CHECK((pte(0x401) & JOIST_PTE_W) == 0 && (pte_in(C, 0x401) & JOIST_PTE_W) == 0 && clean());
    sim_call(&j, &r);
    mm_helper_done(&m, 0, &r);
    drain();
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESULT && code == MM_OK);
    JT_CHECK(sim.data[0][2][0] == 0x21 && sim.data[0][2][1] == 0x22 && !m.pg[p].dirty);
    unsigned unlocks = sim.calls[MM_PG_UNLOCK];
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == unlocks + 1u && m.pg[p].dirty);
    JT_CHECK(mm_fault_at(&m, c, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, 99, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == unlocks + 1u && (pte_in(C, 0x401) & JOIST_PTE_W) != 0 && clean());
}

/* PG_FLUSH and eviction unmap a page from the child as from its parent; a
 * private copy of it, made before the clone, stays in both. */
JT_TEST(mm_clone_file_pages_flushed_and_evicted_from_both_tasks)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(t, 0x500, 6, 0, MM_W, 0) == MM_OK); /* private */
    uint64_t code;
    for (uint64_t i = 0; i < 6; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x502, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x501, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* T's copy */
    seen(0x501)[0] = 0x51;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(pte_in(C, 0x401) != 0 && pte_in(C, 0x402) != 0 && pte_in(C, 0x502) != 0);
    seen_in(C, 0x401)[0] = 0x41; /* the child's write to the dirty page */
    JT_REQUIRE(mm_pg_flush(&m, 0, 1, 2, 0, 80) == MM_PENDING); /* pages 1 (dirty) and 2 */
    JT_CHECK(pte(0x401) == 0 && pte_in(C, 0x401) == 0 && pte(0x402) == 0 && pte_in(C, 0x402) == 0 &&
             pte(0x502) == 0 && pte_in(C, 0x502) == 0);
    drain();
    JT_CHECK(sim.data[0][1][0] == 0x41 && cached(0, 1) < 0 && cached(0, 2) < 0);
    JT_REQUIRE(seen(0x501) != NULL && seen_in(C, 0x501) != NULL);
    JT_CHECK(seen(0x501)[0] == 0x51 && seen_in(C, 0x501)[0] == 0x51 && clean());
    /* The rest evicted, all but the newest: gone from both. */
    m.fresh = 0;
    m.low = POOL_PAGES;
    mm_evict(&m);
    for (uint64_t i = 0; i < 6; i++) {
        JT_CHECK(cached(0, i) < 0 && pte(0x400 + i) == 0 && pte_in(C, 0x400 + i) == 0);
    }
    JT_CHECK(seen_in(C, 0x501) != NULL && seen_in(C, 0x501)[0] == 0x51 && clean());
    m.low = 0;
    /* Read again by the child, then by its parent: one page. */
    JT_REQUIRE(fault_f(c, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x401) == seen_in(C, 0x401) && seen(0x401)[0] == 0x41 && clean());
}

/* The child's regions name the same file, at the same place in it, with the
 * rights their capability gave: a page neither has touched is the right one;
 * a MAP_SHARED mapping through a capability without MM_PAGER_W can't be made
 * writable in the child either, and one with it can. */
JT_TEST(mm_clone_file_regions_keep_their_place_and_rights)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf_w(t, 0x400, 4, 2, MM_SHARED, 0, 0) == MM_OK); /* pages 2-5, no MM_PAGER_W */
    JT_REQUIRE(mapf(t, 0x500, 4, 1, MM_SHARED, 1) == MM_OK);      /* pages 1-4, with it */
    JT_REQUIRE(mapf(t, 0x600, 4, 1, MM_W, 1) == MM_OK);           /* private */
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    uint64_t code;
    JT_REQUIRE(fault_f(c, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(c, 0x502, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen_in(C, 0x401)[7] == pattern(0, 3, 7) && seen_in(C, 0x502)[7] == pattern(1, 3, 7));
    JT_CHECK(mm_protect(&m, c, 0x400, 4, MM_W) == MM_E_RANGE); /* as its parent's */
    JT_CHECK(mm_protect(&m, t, 0x400, 4, MM_W) == MM_E_RANGE);
    JT_REQUIRE(mm_protect(&m, c, 0x500, 4, MM_W) == MM_OK);
    JT_REQUIRE(fault_f(c, 0x502, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    seen_in(C, 0x502)[0] = 0x62;
    /* T's is read-only still, and sees the write; a private one, the child's
     * alone, doesn't reach the file. */
    JT_CHECK(fault_f(t, 0x502, MM_ACCESS_WRITE, &code) == MM_FAULT_PASS);
    JT_REQUIRE(fault_f(t, 0x502, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x502)[0] == 0x62);
    JT_REQUIRE(fault_f(c, 0x602, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    seen_in(C, 0x602)[0] = 0x63;
    JT_REQUIRE(fault_f(t, 0x602, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x602)[0] == 0x62 && seen(0x502)[0] == 0x62 && clean());
}

/* Either's end: the pages go on, with the other's mappings; a dead server's
 * file (whose record mm keeps while a region maps it) until the last of the
 * two has gone. */
JT_TEST(mm_clone_file_mappings_outlive_the_parent)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    JT_REQUIRE(dirtied(t, 0x400));
    seen(0x400)[0] = 0x71;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK);
    mm_task_gone(&m, t);
    int64_t p = cached(0, 0);
    JT_REQUIRE(p >= 0 && m.pg[p].refs == 1 && m.pg[p].dirty && clean());
    JT_CHECK(seen_in(C, 0x400)[0] == 0x71 && (pte_in(C, 0x400) & JOIST_PTE_W) != 0);
    JT_REQUIRE(fault_f(c, 0x403, MM_ACCESS_READ, &code) == MM_FAULT_RESUME); /* one its parent never read */
    JT_CHECK(seen_in(C, 0x403)[2] == pattern(0, 3, 2));
    sim.dead[0] = 1;
    mm_server_gone(&m, m.file[0].ident);
    JT_CHECK(m.file[0].live && m.file[0].dead && seen_in(C, 0x400) != NULL && seen_in(C, 0x400)[0] == 0x71);
    JT_CHECK(fault_f(c, 0x404, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_OBJERR);
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK);
    mm_task_gone(&m, c);
    JT_CHECK(!m.file[0].live && m.nfree == POOL_PAGES && m.lost_dirty == 1 && clean());
}

/* A clone cancelled (the pending child destroyed): nothing of it is left in
 * the file's records, and its parent's are as they were. */
JT_TEST(mm_clone_cancelled_leaves_the_files_records_as_they_were)
{
    file_world();
    more_tasks();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(t, 0x500, 4, 0, MM_W, 1) == MM_OK);
    uint64_t code;
    JT_REQUIRE(dirtied(t, 0x400));
    seen(0x400)[0] = 0x81;
    JT_REQUIRE(fault_f(t, 0x500, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x501, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    uint32_t nfree = m.nfree;
    uint64_t pages = m.tree[m.task[t].tree].pages;
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    JT_CHECK(m.nfree == nfree); /* (no page taken: all shared, or copied later) */
    JT_REQUIRE(joist_task_destroy(&k, root, TC) == JOIST_OK);
    mm_task_gone(&m, c);
    JT_CHECK(m.nfree == nfree && m.tree[m.task[t].tree].pages == pages && m.lost_dirty == 0);
    JT_REQUIRE(cached(0, 0) >= 0 && cached(1, 0) >= 0);
    JT_CHECK(m.pg[cached(0, 0)].refs == 1 && m.pg[cached(0, 0)].dirty && m.pg[cached(1, 0)].refs == 1);
    JT_CHECK((pte(0x400) & JOIST_PTE_W) != 0 && seen(0x400)[0] == 0x81);
    /* T's private copy is its own again: the next write there copies nothing. */
    JT_REQUIRE(fault_f(t, 0x501, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.nfree == nfree && (pte(0x501) & JOIST_PTE_W) != 0 && clean());
}

JT_TEST(mm_file_map_refusals)
{
    file_world();
    uint64_t ident;
    uint32_t s = file_cap(0, &ident);
    JT_CHECK(mm_map_file(&m, t, 0x400, 0, 0, 0, 1, s, ident, 1, 1) == MM_E_RANGE);
    struct joist_cap cp;
    JT_CHECK(joist_cap_read(&k, root, s, &cp) == JOIST_E_EMPTY); /* let go */
    s = file_cap(0, &ident);
    JT_CHECK(mm_map_file(&m, t, 0x400, 2, 0, MM_W | MM_X, 1, s, ident, 1, 1) == MM_E_RANGE);
    s = file_cap(0, &ident);
    JT_CHECK(mm_map_file(&m, t, 0x400, 2, 0, MM_W | MM_SHARED, 0, s, ident, 1, 1) == MM_E_RANGE); /* no write */
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 2, MM_W) == MM_OK);
    JT_CHECK(mapf(t, 0x401, 2, 0, 0, 0) == MM_E_STATE);
    JT_CHECK(mapf(t, 0x500, 2, UINT64_MAX, 0, 0) == MM_E_RANGE);
    unsigned live = 0;
    for (uint32_t f = 0; f < MM_FILES; f++) {
        live += m.file[f].live;
    }
    JT_CHECK(live == 0 && clean());
    /* A MAP_SHARED region with a read-only capability may not be made writable. */
    s = file_cap(0, &ident);
    JT_REQUIRE(mm_map_file(&m, t, 0x500, 2, 0, MM_SHARED, 0, s, ident, 1, 9) == MM_PENDING);
    drain();
    JT_CHECK(mm_protect(&m, t, 0x500, 2, MM_W) == MM_E_RANGE && clean());
}

/* ---- write_lock (Phase 6 step 7, item 5) ----
 *
 * A page whose PG_READ said MM_PGR_WRITABLE (libpager's write_lock false) is
 * written through a MAP_SHARED mapping whose capability carries MM_PAGER_W
 * at once: dirty and writable, no PG_UNLOCK. Anything else as before. The
 * flag is the cached page's: lost with it and at a write-back. */

JT_TEST(mm_file_writable_read_shared_write_needs_no_unlock)
{
    file_world();
    more_tasks();
    sim.writable[0] = 1; /* file 0's reads say so; file 1's (the same server) don't */
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    JT_REQUIRE(mapf(d, 0x800, 6, 0, MM_W | MM_SHARED, 0) == MM_OK); /* a second mapping */
    JT_REQUIRE(mapf(t, 0x500, 6, 0, MM_W | MM_SHARED, 1) == MM_OK);
    uint64_t code;
    /* A write fault on a page not cached: read, then writable and dirty at once. */
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    int64_t p = cached(0, 1);
    JT_CHECK(p >= 0 && m.pg[p].wok && m.pg[p].dirty && (pte(0x401) & JOIST_PTE_W) != 0);
    JT_CHECK(sim.calls[MM_PG_READ] == 1 && sim.calls[MM_PG_UNLOCK] == 0);
    seen(0x401)[3] = 0x77;
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen_in(D, 0x801)[3] == 0x77 && (pte_in(D, 0x801) & JOIST_PTE_W) != 0); /* dirty: writable */
    /* Read first (read-only, clean), written later: still no PG_UNLOCK. */
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    int64_t q = cached(0, 2);
    JT_CHECK(q >= 0 && m.pg[q].wok && !m.pg[q].dirty && (pte(0x402) & JOIST_PTE_W) == 0);
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.pg[q].dirty && (pte(0x402) & JOIST_PTE_W) != 0 && sim.calls[MM_PG_UNLOCK] == 0);
    seen(0x402)[5] = 0x55;
    /* File 1, the same server, without the flag: PG_UNLOCK as before. */
    JT_REQUIRE(fault_f(t, 0x501, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 1 && !m.pg[cached(1, 1)].wok && m.pg[cached(1, 1)].dirty);
    seen(0x501)[1] = 0x11;
    /* msync: both of file 0's writes reach the pager (they were dirty). */
    uint32_t tok = next_token++;
    JT_REQUIRE(mm_sync(&m, t, 0x400, 6, tok) == MM_PENDING);
    drain();
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESULT && code == MM_OK && sim.calls[MM_PG_WRITE] == 2);
    JT_CHECK(sim.data[0][1][3] == 0x77 && sim.data[0][2][5] == 0x55 && sim.data[1][1][1] == pattern(1, 1, 1));
    /* Written back: clean, read-only in both, the flag gone; the next write
     * asks PG_UNLOCK (its next read would decide again). */
    JT_CHECK(!m.pg[p].dirty && !m.pg[p].wok && (pte(0x401) & JOIST_PTE_W) == 0 && (pte_in(D, 0x801) & JOIST_PTE_W) == 0);
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 2 && m.pg[p].dirty && clean());
}

JT_TEST(mm_file_writable_read_not_for_private_nor_without_pager_w)
{
    file_world();
    more_tasks();
    sim.writable[0] = 1;
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W, 0) == MM_OK); /* MAP_PRIVATE, a writable capability */
    JT_REQUIRE(mapf_w(d, 0x800, 6, 0, MM_SHARED, 0, 0) == MM_OK); /* MAP_SHARED, no MM_PAGER_W */
    uint64_t code;
    /* MAP_PRIVATE: a write copies (COW); the file never sees it. */
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    int64_t p = cached(0, 1);
    JT_REQUIRE(p >= 0 && m.pg[p].wok);
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(seen(0x401) != seen_in(D, 0x801) && !m.pg[p].dirty && (pte_in(D, 0x801) & JOIST_PTE_W) == 0);
    seen(0x401)[7] = 0xee;
    JT_CHECK(seen_in(D, 0x801)[7] == pattern(0, 1, 7));
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* not cached before */
    seen(0x402)[7] = 0xef;
    JT_CHECK(cached(0, 2) >= 0 && !m.pg[cached(0, 2)].dirty);
    JT_CHECK(mm_sync(&m, t, 0x400, 6, next_token++) == MM_OK);
    drain();
    JT_CHECK(sim.calls[MM_PG_WRITE] == 0 && sim.calls[MM_PG_UNLOCK] == 0);
    JT_CHECK(sim.data[0][1][7] == pattern(0, 1, 7) && sim.data[0][2][7] == pattern(0, 2, 7));
    /* MAP_SHARED without MM_PAGER_W: not writable at all. */
    JT_CHECK(fault_f(d, 0x801, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_PASS && code == MM_SEGV_ACCERR);
    JT_CHECK(!m.pg[p].dirty && (pte_in(D, 0x801) & JOIST_PTE_W) == 0 && clean());
    /* file_fault's own test of MM_PAGER_W: mm_map_file and mm_protect never
     * make a writable MAP_SHARED region without it, so the record is made
     * by hand here (W, no fwrite): the write asks PG_UNLOCK, as without the
     * flag. */
    int ri = -1;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        ri = m.task[d].reg[i].n != 0 && m.task[d].reg[i].va == 0x800 ? (int)i : ri;
    }
    JT_REQUIRE(ri >= 0 && m.task[d].reg[ri].shared && !m.task[d].reg[ri].fwrite);
    m.task[d].reg[ri].perms = MM_W;
    JT_REQUIRE(fault_f(d, 0x801, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 1 && m.pg[p].dirty);
}

JT_TEST(mm_file_writable_lost_with_the_page)
{
    file_world();
    more_tasks();
    m.fresh = 1; /* (as the eviction test: the newest page read in left alone) */
    sim.writable[0] = 1;
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 3; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
        JT_REQUIRE(m.pg[cached(0, i)].wok);
    }
    /* Eviction: page 0, the oldest, goes; the server now says write_lock. */
    m.low = POOL_PAGES - 2u;
    mm_evict(&m);
    JT_REQUIRE(m.evicted == 1 && cached(0, 0) < 0 && pte(0x400) == 0);
    JT_CHECK(clean());
    m.low = 2;
    sim.writable[0] = 0;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME); /* read again, then PG_UNLOCK */
    JT_CHECK(sim.calls[MM_PG_READ] == 4 && sim.calls[MM_PG_UNLOCK] == 1 && !m.pg[cached(0, 0)].wok);
    JT_CHECK(m.pg[cached(0, 0)].dirty);
    /* (Resumed read-only, as any PG_UNLOCK of a page not mapped yet: the
     * thread's next fault, present, makes it writable.) */
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK((pte(0x400) & JOIST_PTE_W) != 0 && sim.calls[MM_PG_UNLOCK] == 1);
    /* Page 1 kept its own (read with the flag, still cached): at once. */
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 1 && m.pg[cached(0, 1)].dirty);
    seen(0x401)[0] = 0x21;
    /* A flush (PG_FLUSH: written, dropped): its next read decides. */
    uint32_t f0 = mm_file_of(0);
    JT_REQUIRE(mm_pg_flush(&m, f0, 1, 1, 0, 70) == MM_PENDING);
    drain();
    JT_CHECK(answer_of(70, &code) == MM_ANS_RESULT && code == MM_OK && sim.data[0][1][0] == 0x21 && cached(0, 1) < 0);
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 2 && !m.pg[cached(0, 1)].wok && seen(0x401)[0] == 0x21);
    /* PG_SIZE past page 2 (read with the flag) and back: lost too. */
    JT_REQUIRE(m.pg[cached(0, 2)].wok);
    JT_REQUIRE(mm_pg_size(&m, f0, 2u * JOIST_PAGE_SIZE) == MM_OK && cached(0, 2) < 0);
    JT_REQUIRE(mm_pg_size(&m, f0, 6u * JOIST_PAGE_SIZE) == MM_OK);
    JT_REQUIRE(fault_f(t, 0x402, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 3 && !m.pg[cached(0, 2)].wok);
    /* The flag again: a page reread with it is writable at once once more. */
    sim.writable[0] = 1;
    JT_REQUIRE(fault_f(t, 0x403, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_UNLOCK] == 3 && m.pg[cached(0, 3)].wok && m.pg[cached(0, 3)].dirty && clean());
}

/* ---- only mm may page (0033's amendment of 2026-11-29) ----
 *
 * PG_HELLO's reply brings mm a private capability (the simulated server's
 * SIM_PRIV badge); every later call goes on it, and the server refuses a
 * page request on any other (sim.refused). */

/* Whether mm's slot s holds a capability with badge b. */
static int holds_badge(uint32_t s, uint64_t b)
{
    struct joist_cap cp = {0};
    return joist_cap_read(&k, root, s, &cp) == JOIST_OK && cp.badge == b;
}

JT_TEST(mm_file_every_call_after_hello_on_the_private_capability)
{
    file_world();
    more_tasks();
    m.low = POOL_PAGES - 8u; /* eviction, and its PG_EVICTED notices, below */
    m.fresh = 1;
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint32_t f = mm_file_of(0);
    JT_REQUIRE(f < MM_FILES && m.file[f].ready);
    /* The record: the private capability in a slot of its own, beside the
     * one MAP_FILE brought (badge 1) and the one mm gave. */
    JT_CHECK(m.file[f].pslot != 0 && m.file[f].pslot != m.file[f].slot && holds_badge(m.file[f].pslot, SIM_PRIV(0, 1)));
    JT_CHECK(holds_badge(m.file[f].slot, 1u) && sim.calls[MM_PG_HELLO] == 1);
    /* Every kind of call: a READ, an UNLOCK, a WRITE by msync, a flush's
     * WRITE, eviction's write-back and its PG_EVICTED. */
    uint64_t code;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_RESUME);
    seen(0x400)[0] = 0x31;
    uint32_t tok = next_token++;
    JT_REQUIRE(mm_sync(&m, t, 0x400, 6, tok) == MM_PENDING);
    struct mm_job j;
    JT_REQUIRE(mm_helper_take(&m, 0, &j) == 1 && j.op == MM_PG_WRITE && j.slot == m.file[f].pslot);
    struct mm_jobres r;
    sim_call(&j, &r);
    mm_helper_done(&m, 0, &r);
    drain(); /* (the sync is answered at its helper's next take) */
    JT_CHECK(answer_of(tok, &code) == MM_ANS_RESULT && code == MM_OK && sim.data[0][0][0] == 0x31);
    JT_REQUIRE(fault_f(t, 0x401, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    seen(0x401)[0] = 0x32;
    JT_REQUIRE(mm_pg_flush(&m, f, 1, 1, 0, 90) == MM_PENDING); /* pager_return: written back first */
    drain();
    JT_CHECK(sim.data[0][1][0] == 0x32 && cached(0, 1) < 0);
    for (uint64_t i = 2; i < 6; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(mm_map_anon(&m, t, 0x600, 4, MM_W) == MM_OK);
    for (uint64_t i = 0; i < 4; i++) {
        JT_REQUIRE(fault_f(t, 0x600 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    }
    drain();
    JT_CHECK(m.evicted > 0 && sim.calls[MM_PG_EVICTED] == m.evicted);
    JT_CHECK(sim.calls[MM_PG_READ] >= 6 && sim.calls[MM_PG_UNLOCK] >= 2 && sim.calls[MM_PG_WRITE] == 2);
    /* None refused: not one went on the public capability. */
    JT_CHECK(sim.refused == 0 && sim.calls[MM_PG_HELLO] == 1 && clean());
    /* A second file of the same server: its own private capability. */
    JT_REQUIRE(mapf(d, 0x800, 2, 0, 0, 1) == MM_OK);
    uint32_t g = mm_file_of(1);
    JT_REQUIRE(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && seen_in(D, 0x800)[2] == pattern(1, 0, 2));
    JT_CHECK(g < MM_FILES && holds_badge(m.file[g].pslot, SIM_PRIV(1, 1)) && m.file[g].pslot != m.file[f].pslot);
    JT_CHECK(sim.refused == 0 && clean());
}

JT_TEST(mm_file_hello_without_a_private_capability_fails_the_mapping)
{
    file_world();
    sim.no_pcap = 1; /* a pager of before the amendment: OK and the size, no capability */
    JT_CHECK(mapf(t, 0x400, 4, 0, 0, 0) == MM_E_PAGER);
    JT_CHECK(sim.calls[MM_PG_HELLO] == 1 && mm_file_of(0) == MM_FILES); /* the record let go */
    struct joist_cap cp;
    JT_CHECK(joist_cap_read(&k, root, FCAP, &cp) == JOIST_E_EMPTY); /* with the capability MAP_FILE brought */
    uint64_t code;
    JT_CHECK(mm_fault_at(&m, t, 0x400, MM_ACCESS_READ, 1, &code) == MM_FAULT_PASS && code == MM_SEGV_MAPERR);
    JT_CHECK(sim.calls[MM_PG_READ] == 0 && clean());
    /* Two waiting on that PG_HELLO: both refused. */
    more_tasks();
    uint64_t ident;
    uint32_t s1 = file_cap(0, &ident), t1 = next_token++;
    uint32_t s2 = file_cap(0, &ident), t2 = next_token++;
    JT_REQUIRE(mm_map_file(&m, t, 0x400, 2, 0, 0, 1, s1, ident, 1u, t1) == MM_PENDING);
    JT_REQUIRE(mm_map_file(&m, d, 0x800, 2, 0, 0, 1, s2, ident, 1u, t2) == MM_PENDING);
    drain();
    uint64_t v1 = 0, v2 = 0;
    JT_CHECK(answer_of(t1, &v1) == MM_ANS_RESULT && v1 == MM_E_PAGER);
    JT_CHECK(answer_of(t2, &v2) == MM_ANS_RESULT && v2 == MM_E_PAGER && mm_file_of(0) == MM_FILES && clean());
    /* The same pager giving one now: mapped. */
    sim.no_pcap = 0;
    JT_REQUIRE(mapf(t, 0x400, 4, 0, 0, 0) == MM_OK);
    JT_CHECK(fault_f(t, 0x401, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && seen(0x401)[1] == pattern(0, 1, 1));
    JT_CHECK(sim.refused == 0 && clean());
}

JT_TEST(mm_file_private_capability_dropped_with_the_file)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 4, 0, 0, 0) == MM_OK);
    uint32_t f = mm_file_of(0);
    JT_REQUIRE(f < MM_FILES);
    uint32_t ps = m.file[f].pslot, pub = m.file[f].slot;
    uint64_t code;
    JT_REQUIRE(fault_f(t, 0x400, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    /* Its server dies; with no mapping left the record goes, and every
     * capability of it with the record. */
    sim.dead[0] = 1;
    mm_server_gone(&m, m.file[f].ident);
    JT_REQUIRE(mm_unmap(&m, t, 0x400, 4) == MM_OK);
    struct joist_cap cp;
    JT_CHECK(!m.file[f].live && joist_cap_read(&k, root, ps, &cp) == JOIST_E_EMPTY);
    JT_CHECK(joist_cap_read(&k, root, pub, &cp) == JOIST_E_EMPTY && clean());
    /* A file of the other server, mapped again after the record went: a
     * new PG_HELLO, a new private capability. */
    JT_REQUIRE(mapf(t, 0x500, 2, 0, 0, 2) == MM_OK);
    uint32_t g = mm_file_of(2);
    JT_REQUIRE(g < MM_FILES && holds_badge(m.file[g].pslot, SIM_PRIV(2, 1)));
    JT_REQUIRE(fault_f(t, 0x500, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    sim.dead[1] = 1;
    mm_server_gone(&m, m.file[g].ident);
    ps = m.file[g].pslot;
    JT_REQUIRE(mm_unmap(&m, t, 0x500, 2) == MM_OK);
    JT_CHECK(joist_cap_read(&k, root, ps, &cp) == JOIST_E_EMPTY && sim.refused == 0 && clean());
}

/* Found by the refinement test's small build (2026-11-30, seed 39): an
 * msync over pages a PG_FLUSH that writes back first (pager_return) has
 * marked, dirty and their write-back still to come, must wait for those
 * writes: it was answered at once, before the data reached the file. */
JT_TEST(mm_file_msync_waits_for_a_flushs_write_back)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 3; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
        seen(0x400 + i)[0] = (uint8_t)(0xc0 + i);
    }
    uint32_t f = mm_file_of(0);
    /* The msync of pages 1-2 first: its write of page 1 in a helper's hands. */
    uint32_t tok = next_token++;
    JT_REQUIRE(mm_sync(&m, t, 0x401, 2, tok) == MM_PENDING);
    struct mm_job j0;
    JT_REQUIRE(mm_helper_take(&m, 0, &j0) == 1 && j0.op == MM_PG_WRITE && j0.page == 1);
    /* Then pager_return of pages 0-2 (written back first): page 2 is the
     * flush's to write now. */
    JT_REQUIRE(mm_pg_flush(&m, f, 0, 3, 0, 90) == MM_PENDING);
    struct mm_jobres r;
    sim_call(&j0, &r);
    mm_helper_done(&m, 0, &r);
    uint64_t v = 0;
    JT_CHECK(answer_of(tok, &v) == 0 || sim.data[0][2][0] == 0xc2); /* not done before page 2 is */
    struct mm_job j1;
    for (unsigned h = 1; h < MM_HELPERS && answer_of(tok, &v) == 0; h++) {
        if (mm_helper_take(&m, h, &j1) == 1) {
            JT_CHECK(answer_of(tok, &v) == 0 || sim.data[0][2][0] == 0xc2);
            sim_call(&j1, &r);
            mm_helper_done(&m, h, &r);
        }
    }
    drain();
    JT_CHECK(answer_of(tok, &v) == MM_ANS_RESULT && v == MM_OK);
    JT_CHECK(answer_of(90, &v) == MM_ANS_RESULT && v == MM_OK);
    JT_CHECK(sim.data[0][0][0] == 0xc0 && sim.data[0][1][0] == 0xc1 && sim.data[0][2][0] == 0xc2 && clean());
}

/* Found by the exit's refinement test with 10 000 seeds (2026-12-02): a
 * pager_return (PG_FLUSH, dirty pages written first) of a page whose
 * write-back mm's own eviction has in a helper's hands waits for it; that
 * write fails, and the flush must fail with it (MM_E_PAGER), not answer
 * done with the page unwritten. */
JT_TEST(mm_file_a_flush_waiting_on_a_failed_eviction_write_fails)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, MM_W | MM_SHARED, 0) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 2; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
        seen(0x400 + i)[0] = (uint8_t)(0xd0 + i);
    }
    uint32_t f = mm_file_of(0);
    /* Eviction wants every page: the dirty ones marked for write-back, one
     * taken by a helper (mm's own write: no work entry). */
    m.fresh = 1; /* (as the eviction tests: the newest page read in left alone) */
    m.low = POOL_PAGES;
    mm_evict(&m);
    struct mm_job j0;
    JT_REQUIRE(mm_helper_take(&m, 0, &j0) == 1 && j0.op == MM_PG_WRITE && j0.page < 2);
    m.low = 2;
    /* pager_return of the file's pages: it waits for that write. */
    JT_REQUIRE(mm_pg_flush(&m, f, 0, 6, 0, 90) == MM_PENDING);
    uint64_t v = 0;
    JT_CHECK(answer_of(90, &v) == 0);
    struct mm_jobres r;
    sim.error = 1; /* the eviction's write refused */
    sim_call(&j0, &r);
    mm_helper_done(&m, 0, &r);
    drain();
    JT_CHECK(answer_of(90, &v) == MM_ANS_RESULT && v == MM_E_PAGER);
    int64_t pc = cached(0, j0.page);
    JT_CHECK(pc >= 0 && m.pg[pc].dirty && sim.data[0][j0.page][0] != (uint8_t)(0xd0 + j0.page)); /* still mm's, unwritten */
    uint64_t other = 1u - j0.page;
    JT_CHECK(sim.data[0][other][0] == (uint8_t)(0xd0 + other)); /* the other written, as asked */
    JT_CHECK(m.wb_errors == 1 && clean());
}

/* Found by the exit's refinement test with 10 000 seeds (2026-12-02): a
 * fault that maps a page from the cache ends with an eviction pass
 * (mm_fault_at); the page it mapped, the cache's oldest, must not be the
 * one that pass takes, or the thread faults again (and again, under
 * pressure). It is the newest once mapped, as a page just read in is. */
JT_TEST(mm_file_a_page_mapped_from_the_cache_outlives_the_faults_eviction)
{
    file_world();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 0) == MM_OK);
    uint64_t code;
    for (uint64_t i = 0; i < 4; i++) {
        JT_REQUIRE(fault_f(t, 0x400 + i, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(mm_unmap(&m, t, 0x400, 6) == MM_OK); /* all four cached, unmapped; page 0 the oldest */
    JT_REQUIRE(cached(0, 0) >= 0 && cached(0, 3) >= 0);
    JT_REQUIRE(mapf(t, 0x500, 6, 0, 0, 0) == MM_OK);
    m.fresh = 1;          /* only the newest page left alone */
    m.low = m.nfree + 1u; /* the fault's eviction pass wants one page */
    JT_REQUIRE(fault_f(t, 0x500, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.evicted == 1);
    JT_CHECK(cached(0, 0) >= 0 && pte(0x500) != 0 && seen(0x500)[0] == pattern(0, 0, 0)); /* still there */
    JT_CHECK(cached(0, 1) < 0 && clean()); /* the next oldest went instead */
}

/* The region of task x holding page va, or -1. */
static int region_at(uint32_t x, uint64_t va)
{
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &m.task[x].reg[i];
        if (r->n != 0 && va >= r->va && va - r->va < r->n) {
            return (int)i;
        }
    }
    return -1;
}

/* ---- an empty child and its builder (Phase 7 step 7; mm_proto.h) ---- */

/* What a page a builder sends holds. */
static uint8_t sent[JOIST_PAGE_SIZE];

static void fill_sent(unsigned x)
{
    for (unsigned i = 0; i < JOIST_PAGE_SIZE; i++) {
        sent[i] = (uint8_t)(x * 37u + i * 3u + (i >> 8) + 1u);
    }
}

/* C as TASK_NEW leaves it: T's pending child, empty, its builder open. */
static uint64_t new_child(void)
{
    more_tasks();
    mm_child_begin(&m, t, c, 1);
    return mm_builder_badge(&m, c);
}

/* Whether badge b may act, and then on C. */
static int good(uint64_t b)
{
    uint32_t who = 99;
    return mm_builder_of(&m, b, &who) == MM_OK && who == c;
}

/* C's end, as the server ends a task mm made. */
static void end_c(void)
{
    if (joist_task_destroy(&k, root, TC) != JOIST_OK || k_finish(NULL) != 1 ||
        joist_cap_delete(&k, root, TC) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the child could not be destroyed", 0);
    }
    mm_task_gone(&m, c);
}

JT_TEST(mm_builder_badges_are_apart_from_every_other)
{
    setup();
    uint64_t b = new_child();
    JT_CHECK(good(b) && MM_IS_BUILDER_BADGE(b) && MM_BUILDER_TASK(b) == c && MM_BUILDER_GEN(b) == m.gen[c]);
    /* Not a task's, the root's, a helper's, the watcher's or a file's; and
     * none of those is a builder, whatever its file and generation. */
    JT_CHECK(b > MM_MAX_TASKS && b != MM_ROOT_BADGE && !MM_IS_HELPER_BADGE(b) && !MM_IS_FILE_BADGE(b) &&
             b != MM_WATCHER_BADGE);
    JT_CHECK(!good(c + 1u) && !good(MM_ROOT_BADGE) && !good(MM_HELPER_BADGE(0)) && !good(MM_WATCHER_BADGE) &&
             !good(MM_FILE_BADGE(c, m.gen[c])) && !good(0));
    /* Another task's index, one past the table, another generation. */
    JT_CHECK(!good(MM_BUILDER_BADGE(t, m.gen[t])) && !good(MM_BUILDER_BADGE(d, m.gen[d])) &&
             !good(MM_BUILDER_BADGE(MM_MAX_TASKS, 1)) && !good(MM_BUILDER_BADGE(255u, 1)) &&
             !good(MM_BUILDER_BADGE(c, m.gen[c] + 1u)) && !good(MM_BUILDER_BADGE(c, m.gen[c] - 1u)));
    uint32_t who;
    JT_CHECK(mm_builder_of(&m, MM_BUILDER_BADGE(t, m.gen[t]), &who) == MM_E_STATE);
    JT_CHECK(clean());
}

JT_TEST(mm_build_page_holds_what_was_sent)
{
    setup();
    (void)new_child();
    /* Outside every region, a region of its own: here read and executed. */
    fill_sent(1);
    JT_REQUIRE(mm_build_page(&m, c, 0x400, MM_X, sent) == MM_OK);
    JT_CHECK(seen_in(C, 0x400) != NULL && memcmp(seen_in(C, 0x400), sent, sizeof sent) == 0);
    JT_CHECK((pte_in(C, 0x400) & (JOIST_PTE_W | JOIST_PTE_X)) == JOIST_PTE_X);
    JT_CHECK(m.task[c].reg[0].va == 0x400 && m.task[c].reg[0].n == 1 && m.task[c].reg[0].perms == MM_X);
    /* In an anonymous region like it: the page there, the rest zeroes. */
    JT_REQUIRE(mm_map_anon(&m, c, 0x800, 8, MM_W) == MM_OK);
    fill_sent(2);
    JT_REQUIRE(mm_build_page(&m, c, 0x803, MM_W, sent) == MM_OK);
    JT_CHECK(seen_in(C, 0x803) != NULL && memcmp(seen_in(C, 0x803), sent, sizeof sent) == 0 &&
             (pte_in(C, 0x803) & JOIST_PTE_W) != 0 && pte_in(C, 0x802) == 0);
    JT_CHECK(mm_fault(&m, c, 0x802, MM_ACCESS_READ) == 1 && seen_in(C, 0x802) != NULL && seen_in(C, 0x802)[7] == 0);
    JT_CHECK(memcmp(seen_in(C, 0x803), sent, sizeof sent) == 0);
    /* Its own memory: the sender's later bytes don't reach it, and it is
     * the child's alone, charged to the tree. */
    fill_sent(3);
    JT_CHECK(memcmp(seen_in(C, 0x803), sent, sizeof sent) != 0 && pte(0x803) == 0 && pte(0x400) == 0);
    JT_CHECK(m.tree[m.task[t].tree].pages == 3u && m.nfree == POOL_PAGES - 3u);
    JT_CHECK(m.task[t].nmap == 0 && m.task[d].nmap == 0 && clean());
    end_c();
    JT_CHECK(m.tree[m.task[t].tree].pages == 0 && m.nfree == POOL_PAGES && clean());
}

/* C's memory, as mm records it: to see a refusal change nothing. */
static struct mm_task before;
static uint32_t free_before;

static void note(void)
{
    before = m.task[c];
    free_before = m.nfree;
}

static int same(void)
{
    return memcmp(before.reg, m.task[c].reg, sizeof before.reg) == 0 && before.nmap == m.task[c].nmap &&
           before.ngrow == m.task[c].ngrow && free_before == m.nfree && clean();
}

JT_TEST(mm_build_page_refusals_change_nothing)
{
    file_world();
    (void)new_child();
    fill_sent(4);
    JT_REQUIRE(mm_map_anon(&m, c, 0x800, 8, MM_W) == MM_OK && mm_build_page(&m, c, 0x801, MM_W, sent) == MM_OK);
    JT_REQUIRE(mapf(c, 0x900, 4, 0, MM_W, 0) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 1, MM_W) == MM_OK && mm_share(&m, t, 0x400, 1, c, 0xa00) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, c, 0xb00, 2, MM_NONE) == MM_OK);
    note();
    /* As a task's own request: never writable and executable, no unknown
     * permission, no address past the end. */
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W | MM_X, sent) == MM_E_RANGE && same());
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_NONE, sent) == MM_E_RANGE && same());
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_SHARED, sent) == MM_E_RANGE && same());
    JT_CHECK(mm_build_page(&m, c, UINT64_MAX, MM_W, sent) == MM_E_RANGE && same());
    JT_CHECK(mm_build_page(&m, c, 1ull << 40, MM_W, sent) == MM_E_RANGE && same()); /* the kernel's refusal */
    /* A page there already, other permissions, a file's region, one shared, a guard. */
    JT_CHECK(mm_build_page(&m, c, 0x801, MM_W, sent) == MM_E_STATE && same());
    JT_CHECK(mm_build_page(&m, c, 0x802, MM_X, sent) == MM_E_STATE && same());
    JT_CHECK(mm_build_page(&m, c, 0x802, 0, sent) == MM_E_STATE && same());
    JT_CHECK(mm_build_page(&m, c, 0x900, MM_W, sent) == MM_E_STATE && same());
    JT_CHECK(mm_build_page(&m, c, 0xa00, MM_W, sent) == MM_E_STATE && same());
    JT_CHECK(mm_build_page(&m, c, 0xb00, MM_W, sent) == MM_E_STATE && same());
    JT_CHECK(mm_build_page(&m, MM_MAX_TASKS, 0x700, MM_W, sent) == MM_E_STATE && same());
    /* The kernel's map fails: with the region made for it, and in one there. */
    map_fail = maps + 1u;
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W, sent) == MM_E_NOMEM && same() && pte_in(C, 0x700) == 0);
    map_fail = maps + 1u;
    JT_CHECK(mm_build_page(&m, c, 0x802, MM_W, sent) == MM_E_NOMEM && same() && pte_in(C, 0x802) == 0);
    map_fail = 0;
    /* The tree at its ceiling of pages (what T has counts): no page. */
    JT_REQUIRE(mm_set_limit(&m, t, 0, ceil_with(m.tree[m.task[t].tree].pages), MM_MAX_TASKS) == MM_OK);
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W, sent) == MM_E_NOMEM && same());
    JT_REQUIRE(mm_set_limit(&m, t, 0, WHOLE_POOL, MM_MAX_TASKS) == MM_OK);
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W, sent) == MM_OK && clean());
}

JT_TEST(mm_build_page_evicts_its_trees_own_cache)
{
    file_world();
    (void)new_child();
    JT_REQUIRE(mapf(t, 0x400, 6, 0, 0, 0) == MM_OK);
    uint64_t code;
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(t, 0x400 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    m.fresh = 0;
    fill_sent(5);
    JT_REQUIRE(mm_set_limit(&m, t, 0, ceil_with(m.tree[m.task[t].tree].pages), MM_MAX_TASKS) == MM_OK);
    uint64_t was = m.evicted;
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W, sent) == MM_OK && m.evicted == was + 1u && clean());
}

/* E's tables spent, its tree's ceiling full of its own clean cached pages:
 * the run the page's map needs takes their room (fault_tables' rule). */
JT_TEST(mm_build_page_grows_its_tables)
{
    file_world();
    grow_world(2);
    JT_REQUIRE(mm_unmap(&m, e, 0x400, 48u * JOIST_PT_ENTRIES) == MM_OK);
    JT_REQUIRE(mm_builder_open(&m, e) == MM_OK);
    fill_sent(6);
    JT_REQUIRE(mm_build_page(&m, e, 0x400, MM_W, sent) == MM_OK && m.task[e].ngrow == 0);
    JT_CHECK(mm_build_page(&m, e, 0x400 + JOIST_PT_ENTRIES, MM_W, sent) == MM_OK && m.task[e].ngrow == 1);
    JT_CHECK(m.tree[m.task[e].tree].tables == MM_TABLE_GROW && clean());
    /* No room in the ceiling for a run, nothing to evict: refused, nothing left. */
    for (unsigned i = 2; i <= 8; i++) {
        JT_REQUIRE(mm_build_page(&m, e, 0x400 + (uint64_t)i * JOIST_PT_ENTRIES, MM_W, sent) == MM_OK);
    }
    const struct mm_tree *g = &m.tree[m.task[e].tree];
    uint32_t nmap = m.task[e].nmap, nfree = m.nfree;
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + MM_TABLE_GROW - 1u), MM_MAX_TASKS) == MM_OK);
    uint64_t far = 0x400 + 9u * JOIST_PT_ENTRIES;
    JT_CHECK(mm_build_page(&m, e, far, MM_W, sent) == MM_E_NOMEM && m.task[e].nmap == nmap && m.nfree == nfree);
    JT_CHECK(region_at(e, far) < 0 && clean());
    /* Its own cached pages in the way: they go, and the page comes. */
    JT_REQUIRE(mm_set_limit(&m, e, 0, 2u * POOL_PAGES, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mapf(e, 0x500, 6, 0, 0, 0) == MM_OK);
    uint64_t code;
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(e, 0x500 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    m.fresh = 0;
    JT_REQUIRE(mm_set_limit(&m, e, 0, ceil_with(g->pages + g->tables + MM_TABLE_GROW - 2u), MM_MAX_TASKS) == MM_OK);
    JT_CHECK(mm_build_page(&m, e, far, MM_W, sent) == MM_OK && m.task[e].ngrow == 2 && clean());
}

JT_TEST(mm_built_once_with_an_entry_and_a_stack)
{
    setup();
    uint64_t b = new_child();
    fill_sent(7);
    JT_REQUIRE(mm_build_page(&m, c, 0x400, MM_X, sent) == MM_OK && mm_map_anon(&m, c, 0x500, 4, MM_W) == MM_OK);
    uint64_t en = 0x400010, sp = 0x504000;
    /* The entry not executable, or nowhere; the stack not writable, or nowhere. */
    JT_CHECK(mm_built(&m, c, 0x500000, sp) == MM_E_RANGE && mm_built(&m, c, 0x401000, sp) == MM_E_RANGE);
    JT_CHECK(mm_built(&m, c, en, 0x401000) == MM_E_RANGE && mm_built(&m, c, en, 0x500000) == MM_E_RANGE);
    JT_CHECK(mm_built(&m, c, en, 0) == MM_E_RANGE && mm_built(&m, c, en, 0x504001) == MM_E_RANGE);
    JT_CHECK(mm_built(&m, c, UINT64_MAX, sp) == MM_E_RANGE && mm_built(&m, c, en, UINT64_MAX) == MM_E_RANGE);
    JT_CHECK(good(b) && mm_built(&m, t, en, sp) == MM_E_STATE); /* T was never building */
    JT_CHECK(mm_built(&m, c, en, sp) == MM_OK);
    /* The builder is dead at once; the child still pending. */
    JT_CHECK(!good(b) && mm_built(&m, c, en, sp) == MM_E_STATE && m.child[c].parent == mm_id(&m, t) && clean());
    uint32_t who = 99;
    uint64_t en2 = 0, sp2 = 0;
    JT_CHECK(mm_child_done(&m, t, mm_id(&m, c), MM_CLONE_KEEP, &who, &en2, &sp2) == MM_OK && who == c &&
             en2 == en && sp2 == sp);
    JT_CHECK(!good(b) && m.child[c].parent == 0 && clean());
    JT_CHECK(mm_child_done(&m, t, mm_id(&m, c), MM_CLONE_KEEP, &who, &en2, &sp2) == MM_E_STATE);
    JT_CHECK(mm_builder_open(&m, c) == MM_E_STATE); /* never again, for this task */
}

JT_TEST(mm_unbuilt_child_not_kept_and_cancel_ends_its_builder)
{
    setup();
    uint64_t b = new_child();
    uint64_t id = mm_id(&m, c), en = 5, sp = 5;
    uint32_t who = 99;
    JT_CHECK(mm_child_done(&m, t, id, MM_CLONE_KEEP, &who, &en, &sp) == MM_E_STATE && good(b) &&
             m.child[c].parent == mm_id(&m, t)); /* pending still, and building */
    /* Not another task's to keep or cancel, nor by another id, nor another way. */
    JT_CHECK(mm_child_done(&m, d, id, MM_CLONE_CANCEL, &who, &en, &sp) == MM_E_STATE);
    JT_CHECK(mm_child_done(&m, c, id, MM_CLONE_CANCEL, &who, &en, &sp) == MM_E_STATE);
    JT_CHECK(mm_child_done(&m, t, id + (1u << 16), MM_CLONE_CANCEL, &who, &en, &sp) == MM_E_STATE);
    JT_CHECK(mm_child_done(&m, t, MM_ID(MM_MAX_TASKS, 1), MM_CLONE_CANCEL, &who, &en, &sp) == MM_E_STATE);
    JT_CHECK(mm_child_done(&m, t, id, 2, &who, &en, &sp) == MM_E_RANGE && who == 99 && good(b));
    JT_CHECK(mm_child_done(&m, t, id, MM_CLONE_CANCEL, &who, &en, &sp) == MM_OK && who == c && en == 0 && sp == 0);
    JT_CHECK(!good(b) && m.child[c].parent == 0 && clean()); /* dead before the child is destroyed */
    end_c();
    JT_CHECK(!good(b) && clean());
    /* A later child at the same index: the old badge is not its builder. */
    JT_REQUIRE(joist_task_create(&k, root, 20, TC) == JOIST_OK && mm_task_add_child(&m, TC, t, &who) == MM_OK &&
               who == c);
    mm_child_begin(&m, t, c, 1);
    JT_CHECK(!good(b) && good(mm_builder_badge(&m, c)) && mm_builder_badge(&m, c) != b && mm_id(&m, c) != id);
    JT_CHECK(clean());
}

/* A clone is as it was: pending, no builder, kept with neither entry nor
 * stack pointer. */
JT_TEST(mm_clone_has_no_builder)
{
    setup();
    more_tasks();
    mm_child_begin(&m, t, c, 0);
    uint32_t who = 99;
    uint64_t en = 5, sp = 5;
    JT_CHECK(!good(mm_builder_badge(&m, c)) && mm_built(&m, c, 0, 1) == MM_E_STATE);
    JT_CHECK(mm_builder_open(&m, c) == MM_E_STATE); /* a pending child is its parent's */
    JT_CHECK(mm_child_done(&m, t, mm_id(&m, c), MM_CLONE_KEEP, &who, &en, &sp) == MM_OK && en == 0 && sp == 0);
    JT_CHECK(!good(mm_builder_badge(&m, c)) && clean());
}

JT_TEST(mm_orphans_lose_their_builders)
{
    setup();
    uint64_t b = new_child();
    uint64_t tid = mm_id(&m, t);
    JT_CHECK(mm_orphan(&m, mm_id(&m, d)) == MM_MAX_TASKS && good(b));
    JT_REQUIRE(joist_task_destroy(&k, root, TK) == JOIST_OK);
    mm_task_gone(&m, t);
    JT_CHECK(mm_orphan(&m, tid) == c && !good(b)); /* dead though C's end isn't heard of yet */
    JT_CHECK(mm_orphan(&m, tid) == MM_MAX_TASKS && clean());
    end_c();
    JT_CHECK(!good(b) && m.nfree == POOL_PAGES && clean());
}

JT_TEST(mm_empty_child_counts_in_its_tree_from_the_start)
{
    setup();
    JT_REQUIRE(mm_set_limit(&m, t, 0, 2, 2) == MM_OK);
    (void)new_child();
    const struct mm_tree *g = &m.tree[m.task[t].tree];
    uint32_t who = 99;
    JT_CHECK(g->tasks == 2 && mm_task_add_child(&m, TE, t, &who) == MM_E_NOMEM && who == 99);
    /* The tree's pages, whoever's: a third is refused, the builder's or T's. */
    fill_sent(8);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 4, MM_W) == MM_OK && mm_fault(&m, t, 0x400, MM_ACCESS_WRITE) == 1);
    JT_CHECK(mm_build_page(&m, c, 0x400, MM_W, sent) == MM_OK && g->pages == 2);
    JT_CHECK(mm_build_page(&m, c, 0x401, MM_W, sent) == MM_E_NOMEM && g->pages == 2);
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE) == 0 && clean());
    end_c();
    JT_CHECK(g->tasks == 1 && g->pages == 1 && clean());
}

/* MAP_FILE through a builder, its file new: the answer waits for the
 * pager's PG_HELLO. */
static uint32_t builder_maps(uint32_t task)
{
    uint64_t ident;
    uint32_t s = file_cap(0, &ident), tok = next_token++;
    if (mm_map_file(&m, task, 0x600, 2, 0, MM_X, 0, s, ident, 1, tok) != MM_PENDING) {
        jt_fail(__FILE__, __LINE__, "the mapping didn't wait", 0);
    }
    return tok;
}

static int no_file(void)
{
    for (uint32_t f = 0; f < MM_FILES; f++) {
        if (m.file[f].live) {
            return 0;
        }
    }
    return m.nwork == 0;
}

JT_TEST(mm_built_waits_for_its_mappings)
{
    file_world();
    uint64_t b = new_child(), v = 0;
    JT_REQUIRE(mm_map_anon(&m, c, 0x500, 4, MM_W) == MM_OK);
    fill_sent(9);
    JT_REQUIRE(mm_build_page(&m, c, 0x400, MM_X, sent) == MM_OK);
    uint32_t tok = builder_maps(c);
    JT_CHECK(mm_built(&m, c, 0x400000, 0x504000) == MM_E_STATE && good(b));
    drain();
    JT_CHECK(answer_of(tok, &v) == MM_ANS_RESULT && v == MM_OK);
    JT_CHECK(mm_built(&m, c, 0x600000, 0x504000) == MM_OK && clean()); /* its entry in the file */
}

JT_TEST(mm_child_cancelled_while_its_builder_waits_for_a_pager)
{
    for (int inhand = 0; inhand < 2; inhand++) {
        file_world();
        (void)new_child();
        uint32_t tok = builder_maps(c), who;
        struct mm_job j;
        struct mm_jobres r;
        uint64_t en, sp, v = 0;
        JT_REQUIRE(!inhand || mm_helper_take(&m, 0, &j) == 1);
        JT_REQUIRE(mm_child_done(&m, t, mm_id(&m, c), MM_CLONE_CANCEL, &who, &en, &sp) == MM_OK);
        end_c();
        /* Its holder is alive and must not read MM_OK (0). */
        JT_CHECK(answer_of(tok, &v) == MM_ANS_GONE && v == MM_E_STATE && nans == 1 && clean());
        /* A later task at its index is not given the mapping. */
        JT_REQUIRE(joist_task_create(&k, root, 20, TC) == JOIST_OK &&
                   mm_task_add_child(&m, TC, t, &who) == MM_OK && who == c);
        if (inhand) {
            sim_call(&j, &r);
            mm_helper_done(&m, 0, &r);
        }
        drain();
        JT_CHECK(region_at(c, 0x600) < 0 && nans == 1 && m.nwork == 0 && clean());
        JT_CHECK(inhand || no_file());
    }
}

JT_TEST(mm_roots_builder_for_an_empty_adopted_task)
{
    setup();
    more_tasks();
    uint32_t who = 99;
    uint64_t en = 5, sp = 5;
    JT_CHECK(mm_builder_done(&m, d, MM_CLONE_CANCEL, &en, &sp) == MM_E_STATE); /* never opened */
    /* Not for a task with something in it, or none. */
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 1, MM_W) == MM_OK);
    JT_CHECK(mm_builder_open(&m, t) == MM_E_STATE && mm_builder_open(&m, MM_MAX_TASKS) == MM_E_STATE);
    JT_REQUIRE(mm_unmap(&m, t, 0x400, 1) == MM_OK && mm_region_new(&m, t, 0x400, 1, MM_W, 5) == MM_OK);
    JT_CHECK(mm_builder_open(&m, t) == MM_E_STATE);
    JT_CHECK(mm_builder_open(&m, d) == MM_OK && mm_builder_open(&m, d) == MM_E_STATE);
    uint64_t b = mm_builder_badge(&m, d);
    JT_CHECK(mm_builder_of(&m, b, &who) == MM_OK && who == d);
    JT_CHECK(mm_builder_done(&m, d, MM_CLONE_KEEP, &en, &sp) == MM_E_STATE && mm_builder_done(&m, d, 2, &en, &sp) == MM_E_RANGE);
    fill_sent(10);
    JT_REQUIRE(mm_build_page(&m, d, 0x400, MM_X, sent) == MM_OK && mm_build_page(&m, d, 0x401, MM_W, sent) == MM_OK);
    JT_REQUIRE(mm_built(&m, d, 0x400004, 0x402000) == MM_OK);
    JT_CHECK(mm_builder_of(&m, b, &who) == MM_E_STATE && m.task[d].live);
    JT_CHECK(mm_builder_done(&m, d, MM_CLONE_KEEP, &en, &sp) == MM_OK && en == 0x400004 && sp == 0x402000);
    JT_CHECK(mm_builder_done(&m, d, MM_CLONE_KEEP, &en, &sp) == MM_E_STATE && mm_builder_open(&m, d) == MM_E_STATE);
    /* A child's build is its parent's to end, not the root's. */
    mm_child_begin(&m, t, c, 1);
    JT_CHECK(mm_builder_done(&m, c, MM_CLONE_CANCEL, &en, &sp) == MM_E_STATE && good(mm_builder_badge(&m, c)) && clean());
}

JT_TEST(mm_roots_builder_cancelled_while_it_waits_for_a_pager)
{
    for (int inhand = 0; inhand < 2; inhand++) {
        file_world();
        more_tasks();
        JT_REQUIRE(mm_builder_open(&m, d) == MM_OK);
        uint64_t b = mm_builder_badge(&m, d), en, sp, v = 0;
        uint32_t tok = builder_maps(d), who;
        struct mm_job j;
        struct mm_jobres r;
        JT_REQUIRE(!inhand || mm_helper_take(&m, 0, &j) == 1);
        JT_CHECK(mm_builder_done(&m, d, MM_CLONE_CANCEL, &en, &sp) == MM_OK);
        JT_CHECK(mm_builder_of(&m, b, &who) == MM_E_STATE && m.task[d].live);
        JT_CHECK(answer_of(tok, &v) == MM_ANS_RESULT && v == MM_E_STATE && nans == 1 && clean());
        if (inhand) {
            sim_call(&j, &r);
            mm_helper_done(&m, 0, &r);
        }
        drain();
        JT_CHECK(region_at(d, 0x600) < 0 && nans == 1 && m.nwork == 0 && clean());
        JT_CHECK(inhand || no_file());
    }
}

/* ---- room for a program's code at its ceiling (0028's amendment of
 * 2026-12-23): the last pages of a tree's ceiling are for cached pages of
 * files only ----
 *
 * Since Phase 7 step 7 a program's text is mm's cache of its file. A tree
 * whose anonymous pages had pushed that out and filled the ceiling could
 * not bring it back: the threads that deliver the refused fault's signal
 * faulted on their own code, and the program hung (the sigoom selftest). */

/* D's tree with a ceiling of 24 (6 kept for files' pages, 18 for the rest),
 * D's program two files of 6 pages (0 and 1, read-only at 0x800 and 0x810),
 * all 12 read; and 32 pages of anonymous memory at 0xa00, none there yet. */
static void reserve_world_with(uint64_t file1_pages)
{
    file_world();
    sim.size[1] = file1_pages * JOIST_PAGE_SIZE;
    more_tasks();
    m.low = 0;   /* (only the ceiling evicts here) */
    m.fresh = 0; /* (and any page read in may go: the counts below are exact) */
    uint64_t code;
    JT_REQUIRE(mm_set_limit(&m, d, 0, 24, MM_MAX_TASKS) == MM_OK && anon_top(24) == 18u);
    JT_REQUIRE(mapf(d, 0x800, 6, 0, 0, 0) == MM_OK && mapf(d, 0x810, 6, 0, 0, 1) == MM_OK);
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(d, 0x800 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
        JT_REQUIRE(fault_f(d, 0x810 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(mm_map_anon(&m, d, 0xa00, 32, MM_W) == MM_OK);
    JT_REQUIRE(m.tree[m.task[d].tree].pages == 12u && m.evicted == 0 && clean());
}
static void reserve_world(void)
{
    reserve_world_with(6);
}

/* D writes its anonymous pages from 0xa00 on until one is refused: how many
 * it got. Each holds its number. */
static unsigned fill_anon(void)
{
    unsigned n = 0;
    uint64_t code;
    while (n < 32u && fault_f(d, 0xa00 + n, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME) {
        seen_in(D, 0xa00 + n)[0] = (uint8_t)(n + 1u);
        n++;
    }
    return n;
}

/* The amendment's test: a tree filled with anonymous pages to its reserve,
 * its file pages (all evicted on the way) then faulted back. */
JT_TEST(mm_file_reserve_brings_a_trees_code_back_at_its_ceiling)
{
    reserve_world();
    const struct mm_tree *g = &m.tree[m.task[d].tree];
    uint64_t code;
    /* 18 anonymous pages, its 12 cached pages giving way to the last 12 of
     * them; the 19th is refused, 6 pages below the ceiling. */
    JT_CHECK(fill_anon() == 18u && g->pages == 18u && g->ceil == 24u && m.evicted == 12u);
    JT_CHECK(fault_f(d, 0xa00 + 18u, MM_ACCESS_WRITE, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(fault_f(d, 0xa00 + 18u, MM_ACCESS_READ, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(cached(0, p) < 0 && cached(1, p) < 0 && pte_in(D, 0x800 + p) == 0 && pte_in(D, 0x810 + p) == 0);
    }
    /* Its code comes back, into the last 6 pages: read again from its file,
     * nothing evicted for it. */
    unsigned reads = sim.calls[MM_PG_READ];
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(fault_f(d, 0x800 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
        JT_CHECK(seen_in(D, 0x800 + p) != NULL && seen_in(D, 0x800 + p)[3] == pattern(0, p, 3));
        JT_CHECK(g->pages == 19u + p);
    }
    JT_CHECK(g->pages == g->ceil && m.evicted == 12u && sim.calls[MM_PG_READ] == reads + 6u && clean());
    /* More of it than the 6: each page takes the place of the oldest of the
     * tree's cached pages, never of an anonymous one, never past the ceiling. */
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(fault_f(d, 0x810 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
        JT_CHECK(seen_in(D, 0x810 + p) != NULL && seen_in(D, 0x810 + p)[3] == pattern(1, p, 3));
        JT_CHECK(cached(0, p) < 0 && pte_in(D, 0x800 + p) == 0 && g->pages == g->ceil);
    }
    JT_CHECK(m.evicted == 18u);
    for (unsigned i = 0; i < 18u; i++) {
        JT_CHECK(seen_in(D, 0xa00 + i) != NULL && seen_in(D, 0xa00 + i)[0] == i + 1u);
    }
    /* And an anonymous page is refused still. */
    JT_CHECK(fault_f(d, 0xa00 + 18u, MM_ACCESS_WRITE, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(g->pages <= g->ceil && clean());
    /* One given back: one may be made, and no more. */
    JT_REQUIRE(mm_unmap(&m, d, 0xa00, 1) == MM_OK);
    JT_CHECK(fault_f(d, 0xa00 + 18u, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(fault_f(d, 0xa00 + 19u, MM_ACCESS_WRITE, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR && clean());
}

/* Every way an anonymous page is charged to a tree stops the reserve short
 * of the ceiling: a demand-zero fault (a write's page, a read's pages
 * around), a copy on write, SHARE's pages, a region capability's extent
 * (REGION_GROW; a clone's copy of one), a builder's PAGE. T and its child C
 * are one tree, its ceiling 24: 18 pages for all of these, at most. */
JT_TEST(mm_file_reserve_holds_on_every_path_that_makes_an_anonymous_page)
{
    file_world();
    (void)new_child(); /* C: T's child, empty, its builder open; D a tree of its own */
    const struct mm_tree *g = &m.tree[m.task[t].tree];
    JT_REQUIRE(mm_set_limit(&m, t, 0, 24, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 32, MM_W) == MM_OK);
    /* A read's pages around stop at the reserve: 16, then 2 of the next 16. */
    JT_CHECK(mm_fault(&m, t, 0x400, MM_ACCESS_READ) == 1 && g->pages == 16u);
    JT_CHECK(mm_fault(&m, t, 0x410, MM_ACCESS_READ) == 1 && g->pages == 18u && pte(0x411) != 0 && pte(0x412) == 0);
    JT_CHECK(mm_fault(&m, t, 0x412, MM_ACCESS_READ) == 0 && mm_fault(&m, t, 0x412, MM_ACCESS_WRITE) == 0);
    JT_CHECK(g->pages == 18u && g->ceil - g->pages == 6u);
    /* A builder's PAGE, for C. */
    fill_sent(3);
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W, sent) == MM_E_NOMEM && region_at(c, 0x700) < 0);
    /* SHARE that must make a page: refused before it changes anything. */
    struct mm_region regs[MM_REGIONS];
    memcpy(regs, m.task[t].reg, sizeof regs);
    JT_CHECK(mm_share(&m, t, 0x418, 2, d, 0x900) == MM_E_NOMEM);
    JT_CHECK(memcmp(regs, m.task[t].reg, sizeof regs) == 0 && region_at(d, 0x900) < 0);
    /* A region capability's extent. */
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_CHECK(mm_region_grow(&m, t, RS, 1, &x) == MM_E_NOMEM && g->pages == 18u && clean());
    /* With two pages given back, each of them takes one and the next is
     * refused: the PAGE ... */
    JT_REQUIRE(mm_unmap(&m, t, 0x410, 2) == MM_OK && g->pages == 16u);
    JT_CHECK(mm_build_page(&m, c, 0x700, MM_W, sent) == MM_OK && g->pages == 17u);
    JT_CHECK(mm_build_page(&m, c, 0x701, MM_W, sent) == MM_OK && g->pages == 18u);
    JT_CHECK(mm_build_page(&m, c, 0x702, MM_W, sent) == MM_E_NOMEM && g->pages == 18u);
    /* ... the extent (two pages asked for with one to be had: none) ... */
    JT_REQUIRE(mm_unmap(&m, c, 0x701, 1) == MM_OK && g->pages == 17u);
    JT_CHECK(mm_region_grow(&m, t, RS, 2, &x) == MM_E_NOMEM && g->pages == 17u);
    JT_CHECK(mm_region_grow(&m, t, RS, 1, &x) == MM_OK && g->pages == 18u);
    JT_CHECK(mm_region_grow(&m, t, RS, 1, &x) == MM_E_NOMEM && g->pages == 18u);
    /* ... and SHARE's page. */
    JT_REQUIRE(mm_unmap(&m, c, 0x700, 1) == MM_OK && g->pages == 17u);
    JT_CHECK(mm_share(&m, t, 0x418, 2, d, 0x900) == MM_E_NOMEM && g->pages == 17u);
    JT_CHECK(mm_share(&m, t, 0x418, 1, d, 0x900) == MM_OK && g->pages == 18u && clean());
    /* The 6 pages left are a file's to have: all 6 of file 0, and nothing
     * gives way to them. */
    uint64_t code;
    JT_REQUIRE(mapf(t, 0x1000, 6, 0, 0, 0) == MM_OK);
    for (uint64_t p = 0; p < 6; p++) {
        JT_CHECK(fault_f(t, 0x1000 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_CHECK(g->pages == g->ceil && m.evicted == 0 && clean());
}

/* A copy on write, in a tree of a parent and its fork; and the fork itself,
 * whose region capabilities' pages are copies charged to the tree. */
JT_TEST(mm_file_reserve_holds_for_a_copy_on_write_and_a_clones_regions)
{
    setup();
    more_tasks(); /* C in T's tree */
    const struct mm_tree *g = &m.tree[m.task[t].tree];
    JT_REQUIRE(mm_set_limit(&m, t, 0, 24, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mm_map_anon(&m, t, 0x400, 32, MM_W) == MM_OK);
    for (uint64_t i = 0; i < 15; i++) {
        JT_REQUIRE(mm_fault(&m, t, 0x400 + i, MM_ACCESS_WRITE) == 1);
    }
    /* T's region capability of 2 pages: 17. Its clone's copy would be 19. */
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 2, &x) == MM_OK && g->pages == 17u);
    JT_CHECK(mm_clone(&m, t, c) == MM_E_NOMEM && g->pages == 17u);
    /* (As the server does with a clone that failed: the child ended.) */
    end_c();
    JT_REQUIRE(g->pages == 17u && clean());
    /* One page fewer and it fits: 16, and the copy's 2. */
    JT_REQUIRE(mm_unmap(&m, t, 0x40e, 1) == MM_OK && g->pages == 16u);
    JT_REQUIRE(task_made(TC, MEMC) && mm_task_add_child(&m, TC, t, &c) == MM_OK);
    C = k.obj[k.cs[root].slot[TC].obj - 1u].target - 1u;
    JT_CHECK(mm_clone(&m, t, c) == MM_OK && g->pages == 18u && clean());
    /* A copy on write, in either: refused at the reserve; made once a page
     * is given back, and then no second. */
    JT_CHECK(mm_fault(&m, c, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 0);
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 0 && g->pages == 18u);
    JT_REQUIRE(mm_unmap(&m, t, 0x40d, 1) == MM_OK && mm_unmap(&m, c, 0x40d, 1) == MM_OK && g->pages == 17u);
    JT_CHECK(mm_fault(&m, c, 0x400, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 1 && g->pages == 18u);
    JT_CHECK(mm_fault(&m, t, 0x401, MM_ACCESS_WRITE | MM_ACCESS_PRESENT) == 0 && g->pages == 18u);
    JT_CHECK(g->ceil == 24u && clean());
}

/* A write to a private page of a file, in a tree at its reserve: the file's
 * page is read in among the ceiling's last pages, and the copy the write
 * makes is an anonymous page, for which the tree's cached pages give way;
 * with none to give way it is refused, the file's page staying. */
JT_TEST(mm_file_reserve_a_private_write_reads_into_it_and_copies_below_it)
{
    /* (Its data the second half of file 1, 12 pages here: a third file's
     * badge is more than the small build's kernel has accounts for.) */
    reserve_world_with(12);
    m.fresh = 1; /* (the page a fault has just had read in is its to use: MM_FRESH) */
    const struct mm_tree *g = &m.tree[m.task[d].tree];
    uint64_t code;
    JT_REQUIRE(mapf(d, 0x820, 6, 6, MM_W, 1) == MM_OK); /* its data: private, writable */
    for (unsigned i = 0; i < 6u; i++) {
        JT_REQUIRE(fault_f(d, 0xa00 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(g->pages == 18u && m.evicted == 0);
    /* The page read in (19, past the reserve's line, no eviction for it);
     * then the copy: two cached pages, the oldest, go for it (17), and it
     * is made (18). */
    JT_CHECK(fault_f(d, 0x820, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(g->pages == 18u && m.evicted == 2u && cached(0, 0) < 0 && cached(1, 0) < 0 && cached(1, 6) >= 0);
    JT_CHECK(seen_in(D, 0x820) != NULL && seen_in(D, 0x820)[3] == pattern(1, 6, 3) &&
             (pte_in(D, 0x820) & JOIST_PTE_W) != 0 && seen_in(D, 0x820) != pool[cached(1, 6)]);
    JT_CHECK(clean());
    /* Anonymous pages until one is refused: 17 of them, and the newest
     * cached page (the copy's file page), which eviction leaves. */
    JT_CHECK(fill_anon() == 16u && g->pages == 18u && cached(1, 6) >= 0 && m.evicted == 12u);
    /* Another page of its data: read in among the last pages and mapped (a
     * read works); the write's copy is refused, and the page it would have
     * copied stays, read-only (the older cached page went for nothing). */
    JT_CHECK(fault_f(d, 0x821, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && g->pages == 19u);
    JT_CHECK(fault_f(d, 0x821, MM_ACCESS_WRITE | MM_ACCESS_PRESENT, &code) == MM_FAULT_PASS &&
             code == MM_BUS_ADRERR);
    JT_CHECK(cached(1, 7) >= 0 && pte_in(D, 0x821) != 0 && (pte_in(D, 0x821) & JOIST_PTE_W) == 0 &&
             seen_in(D, 0x821)[3] == pattern(1, 7, 3) && cached(1, 6) < 0 && g->pages == 18u);
    /* And one not read in yet: read, mapped, the copy refused. */
    JT_CHECK(fault_f(d, 0x822, MM_ACCESS_WRITE, &code) == MM_FAULT_PASS && code == MM_BUS_ADRERR);
    JT_CHECK(cached(1, 8) >= 0 && pte_in(D, 0x822) != 0 && (pte_in(D, 0x822) & JOIST_PTE_W) == 0);
    JT_CHECK(g->pages <= g->ceil && clean());
}

/* A region capability's extent at the ceiling: room for it is made below
 * the last pages, of the tree's own cached pages, as for a fault's page
 * (to the ceiling alone, its pages would fit and still be refused). */
JT_TEST(mm_file_reserve_a_region_grows_into_room_made_below_it)
{
    reserve_world();
    const struct mm_tree *g = &m.tree[m.task[d].tree];
    uint64_t code;
    for (uint64_t i = 0; i < 8; i++) {
        JT_REQUIRE(fault_f(d, 0xa00 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    }
    /* 8 anonymous pages and 10 of the 12 cached: 18. */
    JT_REQUIRE(g->pages == 18u && m.evicted == 2u);
    JT_REQUIRE(mm_region_new(&m, d, 2u * LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    /* 4 more: 4 cached pages give way, and no more than 4. */
    JT_CHECK(mm_region_grow(&m, d, RS, 4, &x) == MM_OK && x == 0);
    JT_CHECK(g->pages == 18u && m.evicted == 6u && clean());
    /* 6 more: the last 6 cached pages; then 18 anonymous pages, and the
     * next page is refused with the 6 last pages free for a file's. */
    JT_CHECK(mm_region_grow(&m, d, RS, 6, &x) == MM_OK && g->pages == 18u && m.evicted == 12u);
    JT_CHECK(mm_region_grow(&m, d, RS, 1, &x) == MM_E_NOMEM && g->pages == 18u && m.evicted == 12u && clean());
    JT_CHECK(fault_f(d, 0x800, MM_ACCESS_READ, &code) == MM_FAULT_RESUME && g->pages == 19u && clean());
}

/* A clone's region pages where the pool's free pages are too few and a
 * file's cached pages lie among them (Phase 7 step 9's second follow-up):
 * room is made before the runs are looked for, so that the cached pages
 * which give way are free pages then; and a cached page that stays is
 * counted into no run (run_longest as run_take). */
JT_TEST(mm_clone_makes_room_for_a_regions_runs_among_cached_pages)
{
    reserve_world(); /* D's 12 cached pages, read turn about from two files */
    JT_REQUIRE(mm_set_limit(&m, d, 0, WHOLE_POOL, MM_MAX_TASKS) == MM_OK);
    JT_REQUIRE(mm_region_new(&m, t, LO, 1, MM_W, RS) == MM_OK);
    uint32_t x;
    JT_REQUIRE(mm_region_grow(&m, t, RS, 8, &x) == MM_OK);
    JT_REQUIRE(joist_region_map(&k, T, RS, 0, 0, 8, LO, JOIST_MAP_W) == JOIST_OK);
    for (uint64_t i = 0; i < 8; i++) {
        seen(LO + i)[0] = (uint8_t)(0x60u + i);
    }
    /* D takes the free pages but 2, and unmaps its files: their pages stay
     * cached, with no mapper. */
    JT_REQUIRE(hog((uint32_t)m.nfree - 2u) && m.nfree == 2u && m.evicted == 0);
    JT_REQUIRE(mm_unmap(&m, d, 0x800, 6) == MM_OK && mm_unmap(&m, d, 0x810, 6) == MM_OK && m.nfree == 2u);
    /* 8 pages for C's copy: the 6 oldest cached pages give way (each file's
     * first 3, the pool's pages 0 to 5), and with the 2 free pages they are
     * its two runs; the cached pages that stay, next to the first run, are
     * none of it. */
    JT_REQUIRE(mm_clone(&m, t, c) == MM_OK);
    const struct mm_kregion *cr = kreg_in(c);
    JT_REQUIRE(cr != NULL && cr->next == 2u);
    JT_CHECK(m.evicted == 6u && m.nfree == 0 && m.task[c].rpages == 8u);
    JT_CHECK(cr->ext[0].n == 6u && cr->ext[1].n == 2u);
    for (uint64_t q = 0; q < 6; q++) {
        JT_CHECK((cached(0, q) < 0) == (q < 3u) && (cached(1, q) < 0) == (q < 3u));
        int64_t at = cached(q % 2u, 3u + q / 2u);
        JT_CHECK(at >= 0 && m.pg[at].kreg == 0 && m.pg[at].refs == 0);
    }
    for (uint64_t i = 0; i < 8; i++) {
        JT_CHECK(seen_in(C, LO + i) != NULL && seen_in(C, LO + i) != seen(LO + i) &&
                 seen_in(C, LO + i)[0] == (uint8_t)(0x60u + i));
    }
    JT_CHECK(clean());
}

/* The room for a write's copy is not made of the page it copies: that page,
 * the oldest of the tree's cached pages here, stays (the next oldest goes),
 * and is not read a second time. */
JT_TEST(mm_file_reserve_a_copys_room_is_not_the_page_it_copies)
{
    reserve_world();
    m.fresh = 1;
    const struct mm_tree *g = &m.tree[m.task[d].tree];
    uint64_t code;
    JT_REQUIRE(mapf(d, 0x840, 6, 0, MM_W, 0) == MM_OK); /* file 0 again: private, writable */
    for (unsigned i = 0; i < 6u; i++) {
        JT_REQUIRE(fault_f(d, 0xa00 + i, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(g->pages == 18u && m.evicted == 0);
    unsigned reads = sim.calls[MM_PG_READ];
    JT_CHECK(fault_f(d, 0x840, MM_ACCESS_WRITE, &code) == MM_FAULT_RESUME);
    JT_CHECK(sim.calls[MM_PG_READ] == reads && m.evicted == 1u && cached(0, 0) >= 0 && cached(1, 0) < 0);
    JT_CHECK(g->pages == 18u && (pte_in(D, 0x840) & JOIST_PTE_W) != 0 && seen_in(D, 0x840)[3] == pattern(0, 0, 3));
    JT_CHECK(seen_in(D, 0x840) != pool[cached(0, 0)] && pte_in(D, 0x800) != 0 && clean());
}

/* Two threads' faults on two pages of the tree's code, both waiting for
 * their pages at once, the tree at its ceiling (sigoom on two CPUs: the
 * signal thread and the fault thread): each is served, the room for the
 * second made when its turn comes. And a fault that charges the tree
 * nothing (a page mm has, mapped again) takes no page's place. */
JT_TEST(mm_file_reserve_serves_two_faults_waiting_at_the_ceiling)
{
    reserve_world();
    const struct mm_tree *g = &m.tree[m.task[d].tree];
    uint64_t code;
    JT_REQUIRE(fill_anon() == 18u);
    for (uint64_t p = 0; p < 6; p++) {
        JT_REQUIRE(fault_f(d, 0x800 + p, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    }
    JT_REQUIRE(g->pages == g->ceil && m.evicted == 12u);
    uint32_t t1 = next_token++, t2 = next_token++;
    uint64_t c1 = 0, c2 = 0;
    JT_REQUIRE(mm_fault_at(&m, d, 0x810, MM_ACCESS_READ, t1, &c1) == MM_FAULT_WAIT);
    JT_REQUIRE(mm_fault_at(&m, d, 0x811, MM_ACCESS_READ, t2, &c2) == MM_FAULT_WAIT);
    JT_CHECK(m.evicted == 13u); /* (room for one: the first's) */
    drain();
    JT_CHECK(answer_of(t1, &c1) == MM_ANS_RESUME && answer_of(t2, &c2) == MM_ANS_RESUME);
    JT_CHECK(seen_in(D, 0x810) != NULL && seen_in(D, 0x810)[3] == pattern(1, 0, 3) && seen_in(D, 0x811) != NULL &&
             seen_in(D, 0x811)[3] == pattern(1, 1, 3));
    JT_CHECK(g->pages == g->ceil && m.evicted == 14u && clean());
    /* File 0's page 5 again, at another address: mm has it. */
    JT_REQUIRE(mapf(d, 0x830, 6, 0, 0, 0) == MM_OK && cached(0, 5) >= 0);
    unsigned reads = sim.calls[MM_PG_READ];
    JT_CHECK(fault_f(d, 0x835, MM_ACCESS_READ, &code) == MM_FAULT_RESUME);
    JT_CHECK(m.evicted == 14u && sim.calls[MM_PG_READ] == reads && g->pages == g->ceil && clean());
}
