/* SPDX-License-Identifier: GPL-3.0-only */
/* test_mm_refine.c - mm, refined (decision 0023; the plan's Testing: "COW,
 * refined"; Phase 4 step 6, part C).
 *
 * An abstract machine, in which every task owns pages that hold values, a
 * clone copies its private pages and shares its shared ones, and sharing
 * makes two tasks' pages one; against the concrete one: the kernel model,
 * mm's library, and the fault path (a read or write goes through the
 * kernel's page tables, and faults into mm when the page is not there or
 * not writable). Random sequences of map, read, write, unmap, protect,
 * share, clone and exit, seeded and replayable. Phase 5 step 3 adds a region
 * capability (0030) a task asks mm for and maps in itself: its extents' pages
 * hold values; a clone copies them, never shares them. Step 4 adds trees
 * (0028): a clone's child in its parent's tree, some trees with small
 * ceilings and reservations, a refusal only where a tree has no room. Phase
 * 7 step 6 adds `fork` of a task with file regions: a child is pending until
 * its parent confirms or cancels it (0023's amendment of 2026-10-29), and
 * goes with a parent that ends first; steps that follow a fork act on a file
 * page both tasks have (a write in either read in the other, a sync, a flush
 * either way, an eviction, either's end); a capability without MM_PAGER_W,
 * ranges of no access (MM_NONE), and a task gone that mm has not heard of
 * yet (mm collects a death at a message: since 0023's amendment of
 * 2026-12-25 its watcher brings one for the death itself, and until that
 * one is served other requests can still come first, as here: each step
 * a death not yet collected is collected with one chance in four).
 * Step 7: a child made empty
 * (TASK_NEW) and filled through its builder's badge (anonymous memory, pages
 * with contents, file mappings), built, kept, cancelled (with a mapping still
 * waiting for its pager too) and orphaned; a builder no longer good acts on
 * nothing, whatever task has its index since. After every step: every
 * value read must be the abstract one, mm's records and the kernel's
 * invariants must hold, and mm's records must cover the kernel's mappings
 * exactly (no page mapped that mm doesn't know of, none it knows of
 * missing, each naming the page mm says). */
#include "harness.h"
#include "internal.h"
#include "joist/core.h"
#include "mm_proto.h"
#include "mmlib.h"

#include <stdlib.h>
#include <string.h>

/* ---- the concrete machine ---- */

static struct joist_kernel k;
static joist_cspace root;
static struct mm m;

#define NT 6u           /* task places */
#define WLO 0x580u      /* the window of pages the tasks use, across two */
#define WN 0x100u       /* tables' spans (the boundary at 0x600) */
#define MEM_BASE 0x4000u
#define MEM_EACH 32u    /* pages lent to each task for its tables */
#define POOL_BASE 0x9000u
#define POOL_PAGES 512u
#define TSLOT(i) (10u + (i))
#define MSLOT(i) (30u + (i))
#define POOL 3u

static uint64_t mem[NT * MEM_EACH][JOIST_PAGE_SIZE / 8u];
static uint8_t pool[POOL_PAGES][JOIST_PAGE_SIZE];

static void *page(void *ctx, uint64_t pfn)
{
    (void)ctx;
    return pfn >= MEM_BASE && pfn < MEM_BASE + NT * MEM_EACH ? mem[pfn - MEM_BASE] : NULL;
}

static int k_map(void *ctx, uint32_t fs, uint64_t off, uint64_t n, uint32_t ts, uint64_t va,
                 unsigned perms)
{
    (void)ctx;
    return (int)joist_map(&k, root, fs, off, n, ts, va, perms); /* the kernel's code, as mm.c's */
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

static uint8_t *k_page(void *ctx, uint32_t fs, uint64_t off)
{
    (void)ctx;
    return fs == POOL && off < POOL_PAGES ? pool[off] : NULL;
}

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

static int k_finish(void *ctx)
{
    (void)ctx;
    for (unsigned i = 0; i < 1000u; i++) {
        if (joist_continue(&k, 1) != JOIST_BLOCKED) {
            return 1;
        }
    }
    return 0;
}

static void r_answer(void *ctx, uint32_t token, unsigned kind, uint64_t value);

static const struct mm_kops kops = {
    .ctx = NULL, .map = k_map, .map_replace = k_map_replace, .unmap = k_unmap,
    .protect = k_protect, .page = k_page, .region_create = k_region_create,
    .region_add = k_region_add, .region_map = k_region_map, .query = k_query, .give = k_give,
    .kill = k_kill, .del = k_del, .finish = k_finish};

/* ---- the abstract machine ---- */

struct apage {
    uint32_t region; /* 0: in no region; else the region's id */
    uint8_t perms;
    uint8_t shared;
    uint8_t fro;     /* a file region mapped through a capability without MM_PAGER_W */
    uint8_t absent;  /* of no access since it was last mapped: the kernel may not map it */
    uint32_t cell;   /* 0: never written (reads 0, or the file's); else a value cell */
    uint32_t fobj;   /* a file region's page (0033): the file object plus one */
    uint64_t fp;     /* ... and its page in the file */
};

/* What a task's thread waits on (0033): one saved reply at most. */
enum { TK_NONE = 0, TK_ACCESS, TK_MAP, TK_SYNC };
#define SNAP 8u
struct waitrec {
    uint32_t token;    /* 0: not waiting */
    uint8_t kind;
    uint8_t write;
    unsigned tries;
    uint64_t a, n, v;  /* ACCESS: page, -, value; MAP and SYNC: first page, pages */
    uint64_t fpage;    /* MAP */
    unsigned perms;    /* MAP */
    uint8_t fro;       /* MAP */
    uint32_t obj;      /* MAP, SYNC */
    uint32_t ver[SNAP];/* SYNC: each page's shared writes when asked */
    unsigned werrs;    /* SYNC: the file's write-back errors when asked */
};

static struct {
    int live;
    int exiting;
    struct waitrec w;
    uint32_t mt;     /* mm's index for it */
    joist_cspace s;  /* the kernel's space */
    uint32_t tree;   /* its tree, as the abstract machine names them */
    uint32_t id;     /* never used again: 1 for the first task, then on */
    uint32_t parent; /* the task (id) it was cloned from; 0: none */
    int pending;     /* a fork its parent hasn't confirmed */
    int build;       /* made empty (TASK_NEW; Phase 7 step 7): B_* */
    uint64_t badge;  /* ... its builder's */
    uint64_t entry, sp; /* ... what BUILT gave */
    int gone;        /* ended (live 0), mm not yet told */
    struct apage pg[WN];
} at[NT];
enum { B_NONE = 0, B_OPEN, B_BUILT, B_DONE };
/* Builders no longer good (built, cancelled, orphaned), the last ones: no
 * badge of them may ever act again, whatever task has the index now. */
#define NDEADB 32u
static uint64_t deadb[NDEADB];
static unsigned ndeadb;
static uint32_t next_tree;
static uint32_t next_task;

/* Each task's region capability (0030): one table at RLO, its capability
 * in the task's slot RS. Its extents' pages hold values (cells); each page
 * of the range maps one of them, or nothing. */
#define RLO (4u * JOIST_PT_ENTRIES)
#define RN JOIST_PT_ENTRIES
#define RS 9u
#define RX_PAGES 8u /* an extent's pages, at most */
#define KREG 50u    /* mm's region capabilities, in root's slots from here */
struct rmapped {
    uint8_t present, perms, ext;
    uint32_t page;
};
static struct {
    int has;
    unsigned ceil;
    uint32_t next;
    uint32_t n[MM_REGION_EXTENTS];
    uint32_t cell[MM_REGION_EXTENTS][RX_PAGES]; /* 0: zero */
    struct rmapped map[RN];
} ar[NT];

#define NCELLS 200000u
static uint64_t cell[NCELLS];
static uint32_t ncells;
static uint32_t next_region;

static uint32_t cell_new(uint64_t v)
{
    if (ncells + 1u >= NCELLS) {
        return 0;
    }
    cell[++ncells] = v;
    return ncells;
}

/* ---- files (0033): the simulated servers and the abstract files ----
 *
 * Three files, 0 and 1 served by server 0, 2 by server 1. A server dies
 * now and then and may start again: an incarnation, with a new endpoint
 * (so a new identity: Part A). The abstract file object (a file in one
 * incarnation) holds V, what a mapping of it reads: the server's copy
 * (disk) until a MAP_SHARED write changes it; a write reaches disk only by
 * a helper's PG_WRITE, which must carry V (a private write never does);
 * and a page the cache doesn't hold must be on disk as V (nothing written
 * is dropped silently), checked after every step (files_agree). */
#define NF 3u
#define NS 2u
#define FPAGES 24u
#define NINC 4u
#define NOBJ (NF * NINC)
#define EPSLOT 64u /* the servers' endpoints: EPSLOT + server * NINC + incarnation */
#define CAPLO 72u  /* file capabilities, to the end of root's second leaf */
#define LOW 420u   /* mm's low mark in these runs: file pages evicted past 92 pages in use */
/* MM_PGR_WRITABLE's floors (set from a run: about a third of what it did) */
#define FWL_READS 70u
#define FWL_UNLOCKS 9u
#define FWL_AT_ONCE 9u
static struct {
    uint64_t disk[NF][FPAGES];
    uint64_t pages[NF];
    unsigned inc[NS];
    int dead[NS];
    int hung[NS];   /* its calls held by the helpers that took them */
} srv;
struct fobj {
    int made;
    uint64_t ident;
    uint64_t v[FPAGES];
    uint32_t ver[FPAGES]; /* MAP_SHARED writes so far */
    unsigned errs;        /* read and unlock errors injected, not yet seen as BUS_OBJERR */
    unsigned werrs;       /* write-back errors injected */
    /* libpager's write_lock (Phase 6 step 7, item 5), as the server sees each
     * page: locked since its last read or write-back (WL_LOCKED), unlocked
     * by a PG_UNLOCK, or read with MM_PGR_WRITABLE. A PG_UNLOCK of a page
     * read writable, or a write-back of a locked one, is wrong. */
    uint8_t wl[FPAGES];
    /* Its private badge (0033's amendment of 2026-11-29): minted at each
     * PG_HELLO, the earlier one forgotten, given to mm alone; every other
     * request is answered only on it. 0: none yet. */
    uint64_t pbadge;
    uint8_t hello_nomem;  /* its last PG_HELLO could make none (the small build's 4 badge accounts): every
                           * MAP waiting on it is refused, until a PG_HELLO makes one */
};
enum { WL_LOCKED = 0, WL_UNLOCKED, WL_WRITABLE };
#define PRIV_BADGE0 0x1000u /* private badges: PRIV_BADGE0 + a count, never reused */
static uint64_t priv_seq;
static struct fobj fo[NOBJ];
/* The server's own requests (PG_SYNC, PG_FLUSH) waiting, one a file object. */
static struct waitrec sw[NOBJ];

static unsigned file_server(unsigned f)
{
    return f == 2u ? 1u : 0u;
}

static int obj_dead(uint32_t o)
{
    unsigned s = file_server(o / NINC);
    return o % NINC < srv.inc[s] || srv.dead[s];
}

static uint32_t obj_now(unsigned f)
{
    return f * NINC + srv.inc[file_server(f)];
}

static uint32_t token_seq;    /* the saved replies' tokens so far */
static unsigned naq;          /* answers not yet handled */
static char sim_wrong[160];   /* what the simulated server saw that it must never */
static unsigned long cov_evicted, cov_lost;

/* ---- the world ---- */

static uint64_t rng;
static uint32_t pick(uint32_t n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (uint32_t)(rng % n);
}

/* Task place i started: adopted (a tree of its own, which may have the
 * whole pool), or, with parent < NT, a clone's child in its parent's tree. */
static int start_task(unsigned i, unsigned parent)
{
    if (joist_task_create(&k, root, 20, TSLOT(i)) != JOIST_OK ||
        joist_space_donate(&k, root, TSLOT(i), MSLOT(i)) != JOIST_OK) {
        return 0;
    }
    /* An adopted tree: mostly the whole pool; now and then small limits
     * (0028), so that its ceiling and the others' reservations refuse. The
     * whole pool: a ceiling whose last pages, kept for files' cached pages
     * (the amendment of 2026-12-23), lie past it, so that one tree's
     * anonymous pages can still spend the pool; one time in three the
     * pool's size, whose last 64 pages are then for files only; a small
     * ceiling keeps a quarter. */
    uint64_t reserve = pick(6) == 0 ? pick(16) : 0;
    uint64_t ceil = pick(6) == 0 ? 8u + pick(40) : pick(3) == 0 ? POOL_PAGES : POOL_PAGES + 64u;
    uint32_t tasks = pick(6) == 0 ? 2u + pick(3) : MM_MAX_TASKS;
    if (parent < NT ? mm_task_add_child(&m, TSLOT(i), at[parent].mt, &at[i].mt) != MM_OK
                    : mm_task_add(&m, TSLOT(i), &at[i].mt) != MM_OK ||
                          (mm_set_limit(&m, at[i].mt, reserve, ceil, tasks) != MM_OK &&
                           mm_set_limit(&m, at[i].mt, 0, ceil, tasks) != MM_OK)) {
        (void)joist_task_destroy(&k, root, TSLOT(i));
        (void)joist_cap_delete(&k, root, TSLOT(i));
        return 0;
    }
    at[i].tree = parent < NT ? at[parent].tree : ++next_tree;
    at[i].live = 1;
    at[i].id = ++next_task;
    at[i].parent = parent < NT ? at[parent].id : 0;
    at[i].pending = parent < NT;
    at[i].build = B_NONE;
    at[i].badge = 0;
    at[i].s = k.obj[k.cs[root].slot[TSLOT(i)].obj - 1u].target - 1u;
    memset(at[i].pg, 0, sizeof at[i].pg);
    return 1;
}

static int setup(void)
{
    joist_init(&k);
    memset(mem, 0, sizeof mem);
    memset(pool, 0xa5, sizeof pool);
    memset(at, 0, sizeof at);
    memset(ar, 0, sizeof ar);
    next_tree = 0;
    next_task = 0;
    ndeadb = 0;
    ncells = 0;
    next_region = 0;
    k.hooks.page = page;
    if (joist_boot(&k, 512, &root) != JOIST_OK ||
        joist_boot_frame(&k, root, POOL, POOL_BASE, POOL_PAGES) != JOIST_OK) {
        return 0;
    }
    for (unsigned i = 0; i < NT; i++) {
        if (joist_boot_frame(&k, root, MSLOT(i), MEM_BASE + i * MEM_EACH, MEM_EACH) != JOIST_OK) {
            return 0;
        }
    }
    mm_init(&m, &kops);
    m.kreg_slot = KREG;
    m.low = LOW;
    static const struct mm_pops pops = {.ctx = NULL, .answer = r_answer};
    mm_set_pops(&m, &pops);
    /* The files: some pages each, every page holding a value of its own. */
    memset(&srv, 0, sizeof srv);
    memset(fo, 0, sizeof fo);
    memset(sw, 0, sizeof sw);
    priv_seq = 0;
    naq = 0;
    token_seq = 0;
    sim_wrong[0] = '\0';
    if (joist_cspace_grow(&k, root, 1) != JOIST_OK) {
        return 0;
    }
    for (unsigned f = 0; f < NF; f++) {
        srv.pages[f] = 4u + pick(FPAGES - 4u);
        for (uint64_t fp = 0; fp < srv.pages[f]; fp++) {
            srv.disk[f][fp] = (uint64_t)(f + 1u) << 48 | (fp + 1u) << 32 | (rng & 0xffffffu);
        }
    }
    for (unsigned sv = 0; sv < NS; sv++) {
        struct joist_cap c = {0};
        if (joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, EPSLOT + sv * NINC) != JOIST_OK ||
            joist_cap_read(&k, root, EPSLOT + sv * NINC, &c) != JOIST_OK) {
            return 0;
        }
        for (unsigned f = 0; f < NF; f++) {
            if (file_server(f) == sv) {
                fo[f * NINC] = (struct fobj){.made = 1, .ident = joist_cap_ident(&k, &c)};
                memcpy(fo[f * NINC].v, srv.disk[f], sizeof fo[f * NINC].v);
            }
        }
    }
    return mm_add_frame(&m, POOL, POOL_PAGES) == MM_OK && start_task(0, NT);
}

/* The kernel's entry for page va of space s, 0 if none. */
static uint64_t pte(joist_cspace s, uint64_t va)
{
    uint64_t e = k.cs[s].pt_top[va >> JOIST_PT_SHIFT(3)];
    for (unsigned l = 2; e != 0 && l > 0; l--) {
        e = ((const uint64_t *)page(NULL, JOIST_PT_SHADOW(e)))[(va >> JOIST_PT_SHIFT(l)) &
                                                                (JOIST_PT_ENTRIES - 1u)];
    }
    return e == 0 ? 0 : ((const uint64_t *)page(NULL, JOIST_PT_SHADOW(e)))[va & (JOIST_PT_ENTRIES - 1u)];
}

static uint64_t *word(uint64_t e)
{
    const struct joist_object *f = &k.obj[JOIST_PTE_FRAME(e)];
    uint64_t pfn = f->base + JOIST_PTE_OFF(e);
    return pfn >= POOL_BASE && pfn < POOL_BASE + POOL_PAGES ? (uint64_t *)pool[pfn - POOL_BASE] : NULL;
}

/* ---- one step ---- */

static char why[240];

/* What the runs did, so a pass can't be a run of refusals. */
static struct {
    unsigned long reads_written; /* reads of a page holding a value written */
    unsigned long writes;
    unsigned long cow_copies;    /* write faults on a present page that took a new page */
    unsigned long clones, shares, unmaps, protects, exits, refused;
    unsigned long rnew, rgrow, rmaps, rrefused, runmaps, rprotects, rreads, rwrites, rfrees, rclones, rsplit;
    unsigned long trefused, tclones_refused; /* refused by a tree's limits (or a full pool) */
    unsigned long trefused_reserve; /* an anonymous page refused where a file's had room: the reserve */
    unsigned long treserve_used;    /* checks that found a tree's pages among its ceiling's last */
    /* Files (0033). */
    unsigned long fmaps, fmaps_waited, fwaits, fresumes, freads, fshared_writes, fprivate_writes;
    unsigned long fsyncs, pgsyncs, pgflushes, fsizes, fdeaths, frestarts, fobjerr, fadrerr;
    unsigned long fgone, ftakes, fheld, fdisk_checks, fwrites_back;
    unsigned long fsame_server; /* calls taken while another helper was busy on the same server */
    /* MM_PGR_WRITABLE (file 1's reads, mostly): reads that set it, PG_UNLOCKs
     * of file 0 and of file 1 (its reads without it), write-backs of pages
     * written with no PG_UNLOCK. */
    unsigned long fwl_reads, fwl_unlocks0, fwl_unlocks1, fwl_at_once;
    /* fork (Phase 7 step 6). Clones of a task with a shared file page cached
     * and mapped (and of those, dirty), with a private one uncopied, with a
     * private copy; confirmed, cancelled, gone with the parent; steps on a
     * file page two relatives have. */
    unsigned long kshared, kdirty, kprivate, kcopied, kkept, kcancelled, korphans;
    unsigned long kwrites, kpwrites, kflushes, kdrops, ksyncs, kevicts, kends;
    unsigned long late, late_steps, rofiles, nones, dropped;
    /* Empty children built by a builder's holder (Phase 7 step 7): made;
     * pages sent, and read back through the kernel's entry; refused; maps
     * of files, and those that waited; BUILT, refused while a map waits, or
     * for its entry; kept, KEEP refused, cancelled (with a map waiting),
     * orphaned; a thread's own steps in a kept one. */
    unsigned long bnew, bpages, bpages_in, bread, brefused, bfull, banon, bfiles, bbuilt, bwaits, bbad;
    unsigned long bkept, bunkept, bcancelled, bcancelled_wait, borphans, orphans_gone;
} cov;
#define WRONG(...)                                                                                 \
    do {                                                                                           \
        (void)snprintf(why, sizeof why, __VA_ARGS__);                                              \
        return 0;                                                                                  \
    } while (0)

static unsigned live_task(void)
{
    unsigned i = pick(NT);
    for (unsigned j = 0; j < NT && !at[(i + j) % NT].live; j++) {
        if (j + 1u == NT) {
            return NT;
        }
    }
    while (!at[i].live) {
        i = (i + 1u) % NT;
    }
    return i;
}

/* A page in the window, and a run from it, now and then across a span. */
static uint64_t pick_va(void)
{
    return pick(8) == 0 ? 0x5f8u + pick(16) - WLO : pick(WN);
}

/* Mostly a page of task i in a region (a writable one if w), so reads and
 * writes do more than fault and be refused; now and then any page. */
static uint64_t pick_used(unsigned i, int w)
{
    if (pick(4) != 0) {
        uint64_t start = pick(WN);
        for (uint64_t k2 = 0; k2 < WN; k2++) {
            const struct apage *p = &at[i].pg[(start + k2) % WN];
            if (p->region != 0 && (!w || (p->perms & MM_W) != 0)) {
                return (start + k2) % WN;
            }
        }
    }
    return pick(WN);
}

/* The abstract machine's rule for a tree's pages (0028, as amended
 * 2026-12-23): the last pages of its ceiling, 64 or a quarter of it if that
 * is fewer, are for cached pages of files; everything else it is charged
 * (an anonymous page, however made; its tasks' table runs) stays below
 * them. Written out here, not taken from mmlib. */
static uint64_t abs_reserve(uint64_t ceil)
{
    return ceil / 4u < 64u ? ceil / 4u : 64u;
}

/* Whether task i's tree has room for one more page of that kind (an
 * anonymous one, or a file's cached page), by that rule, on mm's records
 * (mm_check checks those records against the pages). */
enum { ANON_PAGE = 0, FILE_PAGE = 1 };
static int tree_room1(unsigned i, int kind)
{
    const struct mm_tree *g = &m.tree[m.task[at[i].mt].tree];
    uint64_t top = kind == FILE_PAGE ? g->ceil : g->ceil - abs_reserve(g->ceil);
    if (m.nfree == 0 || g->pages + g->tables >= top) {
        return 0;
    }
    uint64_t unused = 0;
    for (uint32_t r = 0; r < MM_MAX_TASKS; r++) {
        const struct mm_tree *h = &m.tree[r];
        unused += h->live && h->reserve > h->pages ? h->reserve - h->pages : 0;
    }
    uint64_t own = g->reserve > g->pages ? 1u : 0u;
    return m.nfree - 1u >= unused - own;
}

/* ---- the threads' accesses, the saved replies, the helpers (0033) ---- */

/* A token names its waiter: a task (its index) or a server's request (16 +
 * the file object), in the low byte; a count above it. */
static uint32_t token_for(unsigned owner)
{
    return ++token_seq << 8 | owner;
}

/* For which kinds of page task i's tree has no room now: NO_ANON, NO_FILE
 * (no room for a file's page is no room for an anonymous one). */
enum { NO_ANON = 1, NO_FILE = 2 };
static int no_room(unsigned i)
{
    return (tree_room1(i, ANON_PAGE) ? 0 : NO_ANON) | (tree_room1(i, FILE_PAGE) ? 0 : NO_FILE);
}

/* Answers as mm gives them, handled in order after each call into mm. For
 * a pass with BUS_ADRERR, for which kinds of page the waiter's tree had no
 * room then (no_room; an honest refusal: 0028). */
struct answered {
    uint32_t token;
    unsigned kind;
    uint64_t value;
    int noroom;
};
static struct answered aq[512];

static void r_answer(void *ctx, uint32_t token, unsigned kind, uint64_t value)
{
    (void)ctx;
    unsigned owner = token & 0xffu;
    int noroom = owner < NT && at[owner].live ? no_room(owner) : 0;
    if (naq < 512u) {
        aq[naq++] = (struct answered){token, kind, value, noroom};
    }
}

/* The simulated server's side of a call; errors injected now and then.
 * sim_wrong: what it saw that it must never (a write not carrying V). */
static int obj_of_cap_priv(uint32_t slot, uint32_t *o, int *priv)
{
    struct joist_cap c = {0};
    *priv = 0;
    if (joist_cap_read(&k, root, slot, &c) != JOIST_OK || c.badge == 0) {
        return 0;
    }
    uint64_t id = joist_cap_ident(&k, &c);
    if (c.badge > NF) {
        for (uint32_t i = 0; i < NOBJ; i++) {
            if (fo[i].made && fo[i].pbadge == c.badge && fo[i].ident == id) {
                *o = i;
                *priv = 1;
                return 1;
            }
        }
        return 0;
    }
    unsigned f = (unsigned)c.badge - 1u;
    for (unsigned i = 0; i < NINC; i++) {
        if (fo[f * NINC + i].made && fo[f * NINC + i].ident == id) {
            *o = f * NINC + i;
            return 1;
        }
    }
    return 0;
}

static int obj_of_cap(uint32_t slot, uint32_t *o)
{
    int priv;
    return obj_of_cap_priv(slot, o, &priv);
}

static uint32_t cap_slot(void);

static void sim_call(const struct mm_job *j, struct mm_jobres *r)
{
    *r = (struct mm_jobres){0};
    uint32_t o = 0;
    int priv = 0;
    if (!obj_of_cap_priv(j->slot, &o, &priv) || obj_dead(o)) {
        r->status = MM_PR_DEAD;
        return;
    }
    unsigned f = o / NINC;
    if (j->op != MM_PG_HELLO && !priv) {
        /* As libpager refuses it; and mm must never make it (0033's amendment). */
        if (sim_wrong[0] == '\0') {
            (void)snprintf(sim_wrong, sizeof sim_wrong, "call %u on file %u's public capability, after PG_HELLO",
                           j->op, f);
        }
        r->status = MM_PR_ERROR;
        return;
    }
    switch (j->op) {
    case MM_PG_HELLO: {
        r->size = srv.pages[f] * JOIST_PAGE_SIZE;
        uint32_t ps = cap_slot();
        uint32_t ep = EPSLOT + file_server(f) * NINC + o % NINC;
        uint64_t b = PRIV_BADGE0 + ++priv_seq;
        joist_err me = ps == 0 ? JOIST_E_NOMEM : joist_cap_mint(&k, root, ep, ps, JOIST_R_SEND, b);
        if (me == JOIST_E_NOMEM) {
            fo[o].hello_nomem = 1; /* none made: mm must fail the mappings waiting on it */
            return;
        }
        if (me != JOIST_OK && sim_wrong[0] == '\0') {
            (void)snprintf(sim_wrong, sizeof sim_wrong, "file %u's private capability: %s", f, joist_err_name(me));
        }
        fo[o].pbadge = b; /* the earlier one forgotten */
        fo[o].hello_nomem = 0;
        r->pcap = ps;
        return;
    }
    case MM_PG_READ:
        if (pick(24) == 0) {
            fo[o].errs++;
            r->status = MM_PR_ERROR;
        } else if (j->page >= srv.pages[f]) {
            r->status = MM_PR_PAST_END;
        } else {
            memset(j->buf, 0, JOIST_PAGE_SIZE);
            memcpy(j->buf, &srv.disk[f][j->page], 8);
            /* File 1 (server 0's, as file 0) gives most reads write_lock
             * false; files 0 and 2 never. */
            r->writable = f == 1u && pick(4) != 0;
            cov.fwl_reads += r->writable;
            fo[o].wl[j->page] = r->writable ? WL_WRITABLE : WL_LOCKED;
        }
        return;
    case MM_PG_UNLOCK:
        if (pick(24) == 0) {
            fo[o].errs++;
            r->status = MM_PR_ERROR;
            return;
        }
        if (j->page < FPAGES) {
            if (fo[o].wl[j->page] == WL_WRITABLE && sim_wrong[0] == '\0') {
                (void)snprintf(sim_wrong, sizeof sim_wrong, "PG_UNLOCK of file %u page %llu, read MM_PGR_WRITABLE", f,
                               (unsigned long long)j->page);
            }
            fo[o].wl[j->page] = WL_UNLOCKED;
        }
        cov.fwl_unlocks0 += f == 0u;
        cov.fwl_unlocks1 += f == 1u;
        return;
    case MM_PG_WRITE: {
        if (pick(24) == 0) {
            fo[o].werrs++;
            r->status = MM_PR_ERROR;
            return;
        }
        uint64_t w;
        memcpy(&w, j->buf, 8);
        if (j->page < FPAGES) {
            if (fo[o].wl[j->page] == WL_LOCKED && sim_wrong[0] == '\0') {
                (void)snprintf(sim_wrong, sizeof sim_wrong,
                               "file %u page %llu written back, neither unlocked nor read MM_PGR_WRITABLE", f,
                               (unsigned long long)j->page);
            }
            cov.fwl_at_once += fo[o].wl[j->page] == WL_WRITABLE;
            fo[o].wl[j->page] = WL_LOCKED; /* clean: its next write asks again */
        }
        if (j->page < srv.pages[f]) {
            if (w != fo[o].v[j->page] && sim_wrong[0] == '\0') {
                (void)snprintf(sim_wrong, sizeof sim_wrong,
                               "file %u page %llu written back as 0x%llx, the file's is 0x%llx", f,
                               (unsigned long long)j->page, (unsigned long long)w,
                               (unsigned long long)fo[o].v[j->page]);
            }
            srv.disk[f][j->page] = w;
            cov.fwrites_back++;
        }
        return;
    }
    default:
        return;
    }
}

/* The server a helper's call is for (NS if none). */
static unsigned job_server(const struct mm_job *j)
{
    uint32_t o = 0;
    return obj_of_cap(j->slot, &o) ? file_server(o / NINC) : NS;
}

static int process_answers(void);

/* Whether page a of task i may be passed with code now (0027, 0033). */
static int pass_ok(unsigned i, uint64_t a, int write, uint64_t code, int noroom)
{
    const struct apage *p = &at[i].pg[a];
    uint64_t va = WLO + a;
    if (p->region == 0) {
        if (code != MM_SEGV_MAPERR) {
            WRONG("task %u page 0x%llx (no region) passed 0x%llx", i, (unsigned long long)va, (unsigned long long)code);
        }
        return 1;
    }
    if ((write && (p->perms & MM_W) == 0) || p->perms == MM_NONE) {
        if (code != MM_SEGV_ACCERR) {
            WRONG("task %u page 0x%llx (not allowed) passed 0x%llx", i, (unsigned long long)va, (unsigned long long)code);
        }
        cov.refused++;
        return 1;
    }
    if (p->fobj != 0) {
        uint32_t o = p->fobj - 1u;
        if (code == MM_BUS_OBJERR && !obj_dead(o) && fo[o].errs > 0) {
            fo[o].errs--; /* an error injected (perhaps on a read before a truncation) */
            cov.fobjerr++;
            return 1;
        }
        if (p->fp >= srv.pages[o / NINC] && !obj_dead(o) && p->cell == 0) {
            if (code != MM_BUS_ADRERR) {
                WRONG("task %u page 0x%llx (past the end) passed 0x%llx", i, (unsigned long long)va,
                      (unsigned long long)code);
            }
            cov.fadrerr++;
            return 1;
        }
        if (code == MM_BUS_OBJERR && (obj_dead(o) || fo[o].errs > 0)) {
            fo[o].errs -= !obj_dead(o);
            cov.fobjerr++;
            return 1;
        }
        if (code == MM_BUS_ADRERR && (obj_dead(o) || p->fp >= srv.pages[o / NINC])) {
            cov.fadrerr++;
            return 1; /* a dead server's size is its last known */
        }
    }
    /* The pool spent, or the tree's limits: an honest refusal, if the tree
     * has no room for the kind of page the access needs. A file's page read,
     * or written through a shared mapping, needs at most a cached page,
     * which may be among the ceiling's last; anonymous memory, and a private
     * mapping's write (its copy), an anonymous page, which may not. */
    int needs = p->fobj != 0 && (!write || p->shared) ? NO_FILE : NO_ANON;
    if (code == MM_BUS_ADRERR && (noroom & needs) != 0) {
        cov.trefused++;
        cov.trefused_reserve += needs == NO_ANON && (noroom & NO_FILE) == 0;
        return 1;
    }
    WRONG("%s of task %u page 0x%llx (region %u, file %u page %llu) passed 0x%llx", write ? "write" : "read", i,
          (unsigned long long)va, p->region, p->fobj, (unsigned long long)p->fp, (unsigned long long)code);
}

/* Task i reads (or writes v to) page a: as the task would, a fault into mm
 * if the kernel has nothing there, or nothing writable for a write; a fault
 * that waits leaves the task waiting, its access done when answered. */
static int access_go(unsigned i, uint64_t a, int write, uint64_t v, unsigned tries)
{
    struct apage *p = &at[i].pg[a];
    uint64_t va = WLO + a;
    uint64_t e = pte(at[i].s, va);
    if (e == 0 || (write && (e & JOIST_PTE_W) == 0)) {
        if (tries > 8u) {
            WRONG("task %u page 0x%llx: faulted again %u times", i, (unsigned long long)va, tries);
        }
        uint32_t tok = token_for(i);
        uint64_t code = 0;
        unsigned access = (write ? MM_ACCESS_WRITE : MM_ACCESS_READ) | (e != 0 ? MM_ACCESS_PRESENT : 0u);
        uint32_t before = m.nfree;
        int r = mm_fault_at(&m, at[i].mt, va, access, tok, &code);
        if (r == MM_FAULT_WAIT) {
            at[i].w = (struct waitrec){.token = tok, .kind = TK_ACCESS, .write = (uint8_t)write, .tries = tries,
                                       .a = a, .v = v};
            cov.fwaits++;
            return 1;
        }
        if (r == MM_FAULT_PASS) {
            return pass_ok(i, a, write, code, no_room(i));
        }
        cov.cow_copies += write && e != 0 && m.nfree < before;
        int back = e == 0 && p->absent; /* was of no access: mapped back */
        e = pte(at[i].s, va);
        if (back && write && e != 0 && (e & JOIST_PTE_W) == 0) {
            p->absent = 0;
            return access_go(i, a, write, v, tries + 1u); /* (a COW page goes back read-only: it faults again) */
        }
        if (e == 0 || (write && (e & JOIST_PTE_W) == 0)) {
            WRONG("%s of task %u page 0x%llx: resumed, not mapped so", write ? "write" : "read", i,
                  (unsigned long long)va);
        }
    }
    p->absent = 0;
    if (p->perms == MM_NONE) {
        WRONG("task %u page 0x%llx is mapped, its region of no access", i, (unsigned long long)va);
    }
    if (p->region == 0) {
        WRONG("task %u page 0x%llx is mapped outside its regions", i, (unsigned long long)va);
    }
    if ((e & JOIST_PTE_W) != 0 && (p->perms & MM_W) == 0) {
        WRONG("task %u page 0x%llx is writable where it may not be", i, (unsigned long long)va);
    }
    uint32_t o = p->fobj != 0 ? p->fobj - 1u : 0;
    if (p->fobj != 0 && p->cell == 0 && p->fp >= srv.pages[o / NINC] && !obj_dead(o)) {
        WRONG("task %u page 0x%llx: file %u's page %llu served, past its end (%llu pages)", i,
              (unsigned long long)va, o / NINC, (unsigned long long)p->fp, (unsigned long long)srv.pages[o / NINC]);
    }
    uint64_t *w = word(e);
    if (w == NULL) {
        WRONG("task %u page 0x%llx maps no pool page", i, (unsigned long long)va);
    }
    if (!write) {
        uint64_t want = p->cell != 0 ? cell[p->cell] : p->fobj != 0 ? fo[o].v[p->fp] : 0;
        cov.reads_written += want != 0;
        cov.freads += p->fobj != 0;
        if (*w != want) {
            WRONG("read of task %u page 0x%llx: 0x%llx, the abstract value 0x%llx (file %u page %llu)", i,
                  (unsigned long long)va, (unsigned long long)*w, (unsigned long long)want, p->fobj,
                  (unsigned long long)p->fp);
        }
        return 1;
    }
    *w = v;
    cov.writes++;
    if (p->fobj != 0 && p->shared) {
        fo[o].v[p->fp] = v; /* the file's, every mapper's */
        fo[o].ver[p->fp]++;
        cov.fshared_writes++;
    } else if (p->cell == 0) {
        p->cell = cell_new(v); /* a private file page: its copy from now */
        cov.fprivate_writes += p->fobj != 0;
    } else {
        cell[p->cell] = v;
    }
    return 1;
}

static int do_read(unsigned i, uint64_t a)
{
    return access_go(i, a, 0, 0, 0);
}

static int do_write(unsigned i, uint64_t a, uint64_t v)
{
    return access_go(i, a, 1, v, 0);
}

/* A file mapped into task i: the abstract pages. */
static void map_apply(unsigned i, const struct waitrec *w)
{
    uint32_t id = ++next_region;
    for (uint64_t b = 0; b < w->n; b++) {
        at[i].pg[w->a + b] = (struct apage){.region = id,
                                            .perms = (uint8_t)(w->perms & (MM_W | MM_X)),
                                            .shared = (w->perms & MM_SHARED) != 0,
                                            .fro = w->fro,
                                            .fobj = w->obj + 1u,
                                            .fp = w->fpage + b};
    }
    cov.fmaps++;
}

/* A sync's answer: each page not written since it was asked is on disk. */
static int sync_check(const struct waitrec *w, uint64_t result, const char *who)
{
    uint32_t o = w->obj;
    unsigned f = o / NINC;
    if (result != MM_OK) {
        if (result == MM_E_PAGER && (obj_dead(o) || fo[o].werrs != w->werrs)) {
            return 1;
        }
        WRONG("%s of file %u pages %llu+%llu: %llu", who, f, (unsigned long long)w->fpage, (unsigned long long)w->n,
              (unsigned long long)result);
    }
    for (uint64_t b = 0; b < w->n && b < SNAP; b++) {
        uint64_t fp = w->fpage + b;
        if (fp < srv.pages[f] && fp < FPAGES && fo[o].ver[fp] == w->ver[b] && srv.disk[f][fp] != fo[o].v[fp]) {
            WRONG("%s of file %u done: page %llu is 0x%llx on disk, 0x%llx written", who, f, (unsigned long long)fp,
                  (unsigned long long)srv.disk[f][fp], (unsigned long long)fo[o].v[fp]);
        }
    }
    return 1;
}

static int process_answers(void)
{
    if (sim_wrong[0] != '\0') {
        WRONG("%s", sim_wrong);
    }
    for (unsigned q = 0; q < naq; q++) {
        uint32_t tok = aq[q].token;
        unsigned owner = tok & 0xffu;
        unsigned kind = aq[q].kind;
        uint64_t v = aq[q].value;
        if (owner >= 16u) {
            struct waitrec *w = &sw[owner - 16u];
            if (w->token != tok || kind != MM_ANS_RESULT) {
                WRONG("an answer (kind %u) to server request 0x%x, not waiting", kind, tok);
            }
            struct waitrec done = *w;
            w->token = 0;
            if (!sync_check(&done, v, done.kind == TK_SYNC ? "PG_SYNC" : "PG_FLUSH")) {
                return 0;
            }
            continue;
        }
        struct waitrec *w = &at[owner].w;
        if (at[owner].gone && w->token == tok) {
            w->token = 0; /* into nothing (E_PEER), whatever it is */
            cov.fgone++;
            continue;
        }
        if (!at[owner].live || w->token != tok) {
            WRONG("an answer (kind %u) to task %u's 0x%x, not waiting on it", kind, owner, tok);
        }
        if (kind == MM_ANS_GONE) {
            if (!at[owner].exiting || v != MM_E_STATE) {
                /* (a builder's holder is there to read it) */
                WRONG("task %u's wait answered GONE, %llu%s", owner, (unsigned long long)v,
                      at[owner].exiting ? "" : ", while it lives");
            }
            w->token = 0;
            cov.fgone++;
            continue;
        }
        struct waitrec done = *w;
        w->token = 0;
        switch (done.kind) {
        case TK_ACCESS:
            if (kind == MM_ANS_RESUME) {
                cov.fresumes++;
                if (!access_go(owner, done.a, done.write, done.v, done.tries + 1u)) {
                    return 0;
                }
            } else if (kind != MM_ANS_PASS || !pass_ok(owner, done.a, done.write, v, aq[q].noroom)) {
                if (kind != MM_ANS_PASS) {
                    WRONG("task %u's fault answered with kind %u", owner, kind);
                }
                return 0;
            }
            break;
        case TK_MAP: {
            int clash = 0;
            for (uint64_t b = 0; b < done.n; b++) {
                clash |= at[owner].pg[done.a + b].region != 0;
            }
            if (v == MM_OK && !clash) {
                map_apply(owner, &done);
                cov.fmaps_waited++;
            } else if (v == MM_E_PAGER && !obj_dead(done.obj) && fo[done.obj].hello_nomem) {
                /* its PG_HELLO's reply brought no private capability */
            } else if (!(v == MM_E_PAGER && obj_dead(done.obj)) && !(v == MM_E_STATE && clash) && v != MM_E_NOMEM) {
                WRONG("task %u's MAP_FILE answered %llu (clash %d)", owner, (unsigned long long)v, clash);
            }
            break;
        }
        case TK_SYNC:
            if (!sync_check(&done, v, "msync")) {
                return 0;
            }
            cov.fsyncs++;
            break;
        default:
            WRONG("task %u answered, waiting on nothing", owner);
        }
    }
    naq = 0;
    return 1;
}

/* The helper rule (0033, as amended 2026-11-24), from the test's own view
 * of which file object (a file in one incarnation of its server) each busy
 * helper's capability names: never two helpers on one file object, at most
 * MM_SERVER_HELPERS on one incarnation of a server. Counts the calls taken
 * beside another on the same server (the old rule, one a server, never
 * allowed one). */
static int helper_rule(unsigned took)
{
    uint32_t on[MM_HELPERS];
    unsigned same = 0;
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        on[h] = NOBJ;
        if (m.helper[h].busy && !obj_of_cap(m.helper[h].job.slot, &on[h])) {
            WRONG("helper %u holds a call on no file object", h);
        }
    }
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        if (on[h] == NOBJ) {
            continue;
        }
        unsigned srv_h = file_server(on[h] / NINC), n = 1;
        for (unsigned o = 0; o < MM_HELPERS; o++) {
            if (o == h || on[o] == NOBJ) {
                continue;
            }
            if (on[o] == on[h]) {
                WRONG("helpers %u and %u both busy on file object %u", o, h, on[h]);
            }
            n += file_server(on[o] / NINC) == srv_h && on[o] % NINC == on[h] % NINC;
        }
        if (n > MM_SERVER_HELPERS) {
            WRONG("%u helpers busy on server %u (at most %u)", n, srv_h, (unsigned)MM_SERVER_HELPERS);
        }
        same += h == took && n > 1;
    }
    cov.fsame_server += same;
    return 1;
}

/* Helper h: takes a call, or makes the one it holds (unless its server is
 * hung); sometimes it takes and holds (slow). */
static int helper_step(unsigned h)
{
    if (!m.helper[h].busy) {
        struct mm_job j;
        int took = mm_helper_take(&m, h, &j);
        if (!process_answers()) {
            return 0;
        }
        if (!took) {
            return 1;
        }
        if (!helper_rule(h)) {
            return 0;
        }
        cov.ftakes++;
        if (pick(3) == 0) {
            cov.fheld++;
            return 1;
        }
    }
    struct mm_job j = m.helper[h].job;
    unsigned s = job_server(&j);
    if (s < NS && srv.hung[s]) {
        return 1;
    }
    struct mm_jobres r;
    sim_call(&j, &r);
    mm_helper_done(&m, h, &r);
    return process_answers();
}

/* mm's record of file object o (ready), or MM_FILES. */
static uint32_t mm_file_of(uint32_t o)
{
    for (uint32_t f = 0; f < MM_FILES; f++) {
        if (m.file[f].live && m.file[f].ident == fo[o].ident && m.file[f].badge == o / NINC + 1u) {
            return f;
        }
    }
    return MM_FILES;
}

/* The cache and the files agree with the abstract ones (see above). */
static int files_agree(void)
{
    if (sim_wrong[0] != '\0') {
        WRONG("%s", sim_wrong);
    }
    for (uint32_t o = 0; o < NOBJ; o++) {
        if (!fo[o].made) {
            continue;
        }
        unsigned f = o / NINC;
        uint32_t mf = mm_file_of(o);
        for (uint64_t fp = 0; fp < srv.pages[f] && fp < FPAGES; fp++) {
            int64_t p = -1;
            for (uint32_t q = 0; mf < MM_FILES && q < m.npages; q++) {
                p = m.pg[q].file == mf + 1u && m.pg[q].fpage == fp ? (int64_t)q : p;
            }
            const struct mm_page *g = p >= 0 ? &m.pg[p] : NULL;
            if (g != NULL && g->state != MM_PS_LOADING) {
                uint64_t w;
                memcpy(&w, m.k.page(NULL, POOL, g->off), 8);
                if (w != fo[o].v[fp]) {
                    WRONG("file %u (incarnation %u) page %llu: cached 0x%llx, the file's 0x%llx", f, o % NINC,
                          (unsigned long long)fp, (unsigned long long)w, (unsigned long long)fo[o].v[fp]);
                }
            }
            if (obj_dead(o) || (g != NULL && (g->dirty || (g->state != MM_PS_CACHED && g->state != MM_PS_LOADING)))) {
                continue;
            }
            cov.fdisk_checks++;
            if (srv.disk[f][fp] != fo[o].v[fp]) {
                WRONG("file %u page %llu: 0x%llx on disk, 0x%llx written, and %s", f, (unsigned long long)fp,
                      (unsigned long long)srv.disk[f][fp], (unsigned long long)fo[o].v[fp],
                      g == NULL ? "not cached (dropped unwritten)" : "cached clean");
            }
        }
    }
    return 1;
}

/* A free slot for a file capability, or 0. */
static uint32_t cap_slot(void)
{
    for (uint32_t s = CAPLO; s < 2u * JOIST_CNODE_LEAF; s++) {
        struct joist_cap c;
        if (joist_cap_read(&k, root, s, &c) == JOIST_E_EMPTY) {
            return s;
        }
    }
    return 0;
}

/* MAP_FILE by task i. */
static int map_file_step(unsigned i)
{
    unsigned f = pick(NF);
    uint32_t o = obj_now(f);
    uint64_t a = pick_va();
    uint64_t n = 1u + pick(8);
    n = a + n > WN ? WN - a : n;
    uint64_t fpage = pick(4) == 0 ? pick(FPAGES) : pick((uint32_t)srv.pages[f]); /* mostly inside */
    static const unsigned some[4] = {0, MM_W, MM_W, MM_X};
    unsigned perms = (pick(16) == 0 ? MM_W | MM_X : some[pick(4)]) | (pick(2) == 0 ? MM_SHARED : 0u);
    int fwrite = pick(6) != 0; /* (the server strips MM_PAGER_W off the badge) */
    uint32_t slot = cap_slot();
    if (slot == 0) {
        return 1;
    }
    uint32_t ep = EPSLOT + file_server(f) * NINC + o % NINC;
    joist_err me = joist_cap_mint(&k, root, ep, slot, JOIST_R_SEND, f + 1u);
    if (me == JOIST_E_NOMEM) {
        return 1; /* the kernel's tables (the small build's 4 no-senders accounts) */
    }
    if (me != JOIST_OK) {
        WRONG("a capability to file %u could not be made: %s", f, joist_err_name(me));
    }
    int clash = 0;
    for (uint64_t b = 0; b < n; b++) {
        clash |= at[i].pg[a + b].region != 0;
    }
    uint32_t tok = token_for(i);
    int e = mm_map_file(&m, at[i].mt, WLO + a, n, fpage, perms, fwrite, slot, fo[o].ident, f + 1u, tok);
    struct waitrec w = {.token = tok, .kind = TK_MAP, .a = a, .n = n, .fpage = fpage, .perms = perms,
                        .fro = !fwrite, .obj = o};
    int bad = (perms & (MM_W | MM_X)) == (MM_W | MM_X) ||
              (!fwrite && (perms & MM_SHARED) != 0 && (perms & MM_W) != 0);
    cov.rofiles += !fwrite;
    if (e == MM_PENDING && !bad && !clash) {
        at[i].w = w;
        return process_answers();
    }
    if (e == MM_OK && !bad && !clash) {
        map_apply(i, &w);
    } else if (!(bad ? e == MM_E_RANGE
                     : clash ? e == MM_E_STATE
                             : e == MM_E_NOMEM || (e == MM_E_PAGER && obj_dead(o)))) {
        WRONG("map_file(task %u, 0x%llx, %llu, file %u page %llu, 0x%x): %d (clash %d)", i,
              (unsigned long long)(WLO + a), (unsigned long long)n, f, (unsigned long long)fpage, perms, e, clash);
    }
    return process_answers();
}

/* msync by task i. */
static int sync_step(unsigned i)
{
    uint64_t a = pick_used(i, 0);
    uint64_t n = 1u + pick(SNAP);
    n = a + n > WN ? WN - a : n;
    const struct apage *p = &at[i].pg[a];
    int one = p->region != 0;
    for (uint64_t b = 0; b < n; b++) {
        one &= at[i].pg[a + b].region == p->region;
    }
    uint32_t tok = token_for(i);
    struct waitrec w = {.token = tok, .kind = TK_SYNC, .n = n, .fpage = p->fp, .obj = p->fobj - 1u};
    if (one && p->fobj != 0) {
        for (uint64_t b = 0; b < n; b++) {
            uint64_t fp = p->fp + b;
            w.ver[b] = fp < FPAGES ? fo[p->fobj - 1u].ver[fp] : 0;
        }
        w.werrs = fo[p->fobj - 1u].werrs;
    }
    int e = mm_sync(&m, at[i].mt, WLO + a, n, tok);
    if (!one) {
        if (e != MM_E_STATE) {
            WRONG("msync(task %u, 0x%llx, %llu) across regions: %d", i, (unsigned long long)(WLO + a),
                  (unsigned long long)n, e);
        }
        return 1;
    }
    if (p->fobj == 0 || !p->shared) {
        if (e != MM_OK) {
            WRONG("msync(task %u, 0x%llx, %llu) of no shared file: %d", i, (unsigned long long)(WLO + a),
                  (unsigned long long)n, e);
        }
        return 1;
    }
    if (e == MM_PENDING) {
        at[i].w = w;
        return 1;
    }
    cov.fsyncs += e == MM_OK;
    return sync_check(&w, (uint64_t)e, "msync");
}

/* The server of file object o (mm's record mf) asks for pages [fpage,
 * fpage + n) to be written back (PG_SYNC), written back and dropped
 * (PG_FLUSH, pager_return) or dropped unwritten (pager_flush): the last
 * makes the file's value the server's again, for every mapper. */
enum { PG_SYNC1, PG_RETURN, PG_DROP };
static int server_request(uint32_t o, uint32_t mf, uint64_t fpage, uint64_t n, unsigned how)
{
    if (sw[o].token != 0) {
        return 1;
    }
    /* (kind: TK_SYNC for PG_SYNC, anything else for PG_FLUSH) */
    struct waitrec w = {.token = token_for(16u + o), .kind = how != PG_SYNC1 ? TK_MAP : TK_SYNC, .fpage = fpage,
                        .n = n, .obj = o, .werrs = fo[o].werrs};
    for (uint64_t b = 0; b < w.n; b++) {
        w.ver[b] = w.fpage + b < FPAGES ? fo[o].ver[w.fpage + b] : 0;
    }
    /* What a pager_flush loses: the dirty pages not in a write's hands. */
    uint8_t lost[FPAGES] = {0};
    for (uint32_t q = 0; how == PG_DROP && q < m.npages; q++) {
        const struct mm_page *g = &m.pg[q];
        if (g->file == mf + 1u && g->fpage >= fpage && g->fpage < fpage + n && g->fpage < FPAGES && g->dirty &&
            g->state == MM_PS_CACHED) {
            lost[g->fpage] = 1;
        }
    }
    int e = how == PG_SYNC1 ? mm_pg_sync(&m, mf, fpage, n, w.token)
                            : mm_pg_flush(&m, mf, fpage, n, how == PG_DROP, w.token);
    cov.pgflushes += how != PG_SYNC1;
    cov.pgsyncs += how == PG_SYNC1;
    if (e == MM_E_STATE) {
        return 1; /* one already waiting for the file (mm's, not the test's: a write-back) */
    }
    for (uint64_t fp = 0; fp < FPAGES; fp++) {
        if (lost[fp]) {
            fo[o].v[fp] = srv.disk[o / NINC][fp];
            cov.dropped++;
        }
    }
    if (how != PG_SYNC1) {
        /* Unmapped from every task at once, whoever wrote it. */
        for (unsigned i = 0; i < NT; i++) {
            for (uint64_t a = 0; at[i].live && a < WN; a++) {
                const struct apage *p = &at[i].pg[a];
                if (p->fobj == o + 1u && p->cell == 0 && p->fp >= fpage && p->fp < fpage + n &&
                    pte(at[i].s, WLO + a) != 0) {
                    WRONG("task %u page 0x%llx still maps file %u page %llu after a PG_FLUSH", i,
                          (unsigned long long)(WLO + a), o / NINC, (unsigned long long)p->fp);
                }
            }
        }
    }
    if (e == MM_PENDING) {
        sw[o] = w;
        return process_answers();
    }
    return sync_check(&w, (uint64_t)e, how != PG_SYNC1 ? "PG_FLUSH" : "PG_SYNC") && process_answers();
}

/* Task i's build over: its badge never good again. */
static void builder_dead(unsigned i)
{
    if (at[i].build == B_OPEN) {
        deadb[ndeadb++ % NDEADB] = at[i].badge;
    }
    if (at[i].build != B_NONE) {
        at[i].build = B_DONE;
    }
}

/* mm hears that task place i's task is gone (its badge's no-senders), and,
 * as its server does, destroys the children it left pending, hearing of
 * each in turn. */
static int collect(unsigned i)
{
    at[i].exiting = 1;
    at[i].live = 1; /* (its waits are answered GONE now) */
    int was_late = at[i].gone;
    at[i].gone = 0;
    if (joist_cap_delete(&k, root, TSLOT(i)) != JOIST_OK) {
        WRONG("task %u's capability could not be deleted", i);
    }
    uint64_t id = mm_id(&m, at[i].mt);
    mm_task_gone(&m, at[i].mt);
    if (!process_answers()) {
        return 0;
    }
    if (at[i].w.token != 0) {
        WRONG("task %u went, its wait not answered", i);
    }
    at[i].live = 0;
    at[i].exiting = 0;
    cov.late += was_late != 0;
    for (uint32_t o; (o = mm_orphan(&m, id)) < MM_MAX_TASKS;) {
        unsigned c = 0;
        while (c < NT && !((at[c].live || at[c].gone) && at[c].mt == o)) {
            c++;
        }
        if (c == NT || !at[c].pending || at[c].parent != at[i].id) {
            WRONG("mm's task %u isn't a child task %u left pending", o, i);
        }
        at[c].pending = 0;
        if (at[c].gone) { /* it ended first, mm not told yet: there is nothing left to destroy */
            if (joist_task_destroy(&k, root, TSLOT(c)) != JOIST_E_GONE) {
                WRONG("task %u, left pending and gone, was there to destroy", c);
            }
            cov.orphans_gone++;
        } else {
            cov.borphans += at[c].build == B_OPEN || at[c].build == B_BUILT;
            builder_dead(c);
            if (joist_task_destroy(&k, root, TSLOT(c)) != JOIST_OK || k_finish(NULL) != 1) {
                WRONG("task %u, left pending, could not be destroyed", c);
            }
            memset(&ar[c], 0, sizeof ar[c]);
            cov.korphans++;
            cov.exits++;
            if (!collect(c)) {
                return 0;
            }
        }
    }
    for (unsigned c = 0; c < NT; c++) {
        if (at[c].live && at[c].pending && at[c].parent == at[i].id) {
            WRONG("task %u, pending, outlives its parent %u", c, i);
        }
    }
    return 1;
}

/* Every task gone that mm has not heard of: told now. */
static int collect_all(void)
{
    for (unsigned i = 0; i < NT; i++) {
        if (at[i].gone && !collect(i)) {
            return 0;
        }
    }
    return 1;
}

/* Task i ends, by itself or killed; mm hears at once, or (late) after some
 * more steps, its records still naming a task the kernel refuses. */
static int end_task(unsigned i, int late)
{
    if (joist_task_destroy(&k, root, TSLOT(i)) != JOIST_OK) {
        WRONG("task %u could not be destroyed", i);
    }
    if (k_finish(NULL) != 1) {
        WRONG("task %u's destruction didn't finish", i);
    }
    memset(&ar[i], 0, sizeof ar[i]);
    cov.exits++;
    if (late && at[i].build == B_OPEN) {
        late = 0; /* (its badge is good until mm hears; what it does then no task sees) */
    }
    builder_dead(i);
    if (late) {
        at[i].live = 0;
        at[i].gone = 1;
        return 1;
    }
    return collect(i);
}

/* A server's own requests, a death or a start, a helper's step, mm's
 * eviction; or a waiting task killed. */
static int pager_step(void)
{
    unsigned f = pick(NF);
    unsigned s = file_server(f);
    uint32_t o = obj_now(f);
    uint32_t mf = mm_file_of(o);
    int usable = mf < MM_FILES && m.file[mf].ready && !m.file[mf].dead && !obj_dead(o);
    switch (pick(20)) {
    case 0:
    case 1: { /* PG_SYNC or PG_FLUSH of a few pages */
        unsigned how = pick(2) == 0 ? (pick(4) == 0 ? PG_DROP : PG_RETURN) : PG_SYNC1;
        return !usable || server_request(o, mf, pick(FPAGES), 1u + pick(SNAP), how);
    }
    case 2: { /* PG_SIZE: truncated or grown (grown only with no write of it in hand: findings) */
        if (!usable || pick(4) != 0) {
            return 1;
        }
        uint64_t pages = 1u + pick(FPAGES);
        for (unsigned h = 0; h < MM_HELPERS && pages > srv.pages[f]; h++) {
            if (m.helper[h].busy && m.helper[h].job.op == MM_PG_WRITE && m.helper[h].job.file == mf) {
                return 1;
            }
        }
        if (mm_pg_size(&m, mf, pages * JOIST_PAGE_SIZE) != MM_OK) {
            WRONG("PG_SIZE of file %u refused", f);
        }
        for (uint64_t fp = pages; fp < FPAGES; fp++) {
            srv.disk[f][fp] = 0;
            fo[o].v[fp] = 0;
        }
        srv.pages[f] = pages;
        for (unsigned i = 0; i < NT; i++) {
            for (uint64_t a = 0; at[i].live && a < WN; a++) {
                struct apage *p = &at[i].pg[a];
                if (p->fobj == o + 1u && p->fp >= pages) {
                    p->cell = 0; /* a private copy past the end goes too */
                }
            }
        }
        cov.fsizes++;
        return process_answers();
    }
    case 3: /* a server hangs, or goes on */
        srv.hung[s] = pick(3) == 0;
        return 1;
    case 4: { /* a server dies; or one dead starts again (a new endpoint) */
        if (!srv.dead[s] && pick(12) == 0) {
            srv.dead[s] = 1;
            cov.fdeaths++;
            if (pick(2) == 0) {
                mm_server_gone(&m, fo[o].ident); /* its dead-name notice */
            }
            return process_answers();
        }
        if (srv.dead[s] && srv.inc[s] + 1u < NINC && pick(2) == 0) {
            uint32_t ep = EPSLOT + s * NINC + srv.inc[s] + 1u;
            struct joist_cap c = {0};
            joist_err ce = joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, ep);
            if (ce == JOIST_E_NOMEM) {
                return 1; /* the kernel's tables (the small build's 32 objects) */
            }
            if (ce != JOIST_OK || joist_cap_read(&k, root, ep, &c) != JOIST_OK) {
                WRONG("server %u could not start again: %s", s, joist_err_name(ce));
            }
            srv.inc[s]++;
            srv.dead[s] = 0;
            for (unsigned g = 0; g < NF; g++) {
                if (file_server(g) == s) {
                    uint32_t n = obj_now(g);
                    fo[n] = (struct fobj){.made = 1, .ident = joist_cap_ident(&k, &c)};
                    memcpy(fo[n].v, srv.disk[g], sizeof fo[n].v);
                }
            }
            cov.frestarts++;
        }
        return 1;
    }
    case 5: { /* a waiting task killed */
        unsigned i = pick(NT);
        if (!at[i].live || at[i].w.token == 0 || pick(2) != 0) {
            return 1;
        }
        return end_task(i, pick(4) == 0);
    }
    case 6: /* eviction asked for, deeper than mm's mark */
        m.low = LOW + pick(64);
        mm_evict(&m);
        m.low = LOW;
        return process_answers();
    default:
        return helper_step(pick(MM_HELPERS));
    }
}

/* At a run's end: every server goes on, every helper's call is made, every
 * wait is answered (no saved reply is lost), and the files agree. */
static int settle(void)
{
    if (!collect_all()) {
        return 0;
    }
    srv.hung[0] = srv.hung[1] = 0;
    for (unsigned round = 0; round < 10000u; round++) {
        int any = 0;
        for (unsigned h = 0; h < MM_HELPERS; h++) {
            int busy = m.helper[h].busy;
            unsigned long t0 = cov.ftakes;
            if (!helper_step(h)) {
                return 0;
            }
            any |= busy || cov.ftakes != t0;
            if (m.helper[h].busy && !helper_step(h)) {
                return 0;
            }
        }
        if (!any) {
            break;
        }
    }
    for (unsigned i = 0; i < NT; i++) {
        if (at[i].live && at[i].w.token != 0) {
            WRONG("task %u still waits (kind %u) when every helper is idle", i, at[i].w.kind);
        }
    }
    for (uint32_t o = 0; o < NOBJ; o++) {
        if (sw[o].token != 0) {
            WRONG("file object %u's request still waits when every helper is idle", o);
        }
    }
    for (uint32_t i = 0; i < MM_WORK; i++) {
        if (m.work[i].kind != MM_WK_NONE) {
            WRONG("mm's queue holds entry %u (kind %u) when every helper is idle", i, m.work[i].kind);
        }
    }
    return files_agree();
}

/* Pages past a range that kept region id `id`: a separate region now. */
static void renumber_after(unsigned i, uint64_t a, uint32_t id)
{
    uint32_t fresh = ++next_region;
    for (uint64_t b = a; b < WN && at[i].pg[b].region == id; b++) {
        at[i].pg[b].region = fresh;
    }
}

/* ---- region capabilities (0030) ---- */

static const struct mm_kregion *kreg_of_task(unsigned i)
{
    for (uint32_t r = 0; r < MM_KREGIONS; r++) {
        const struct mm_kregion *g = &m.kreg[r];
        if (g->live && !g->lost && g->task == at[i].mt && g->tslot == RS) {
            return g;
        }
    }
    return NULL;
}

/* The region's page va (an offset in it), as the task reads or writes it. */
static int region_access(unsigned i, uint64_t a, int write, uint64_t v)
{
    const struct rmapped *r = &ar[i].map[a];
    uint64_t e = pte(at[i].s, RLO + a);
    if ((e != 0) != (r->present != 0)) {
        WRONG("task %u region page %llu: the kernel %s it", i, (unsigned long long)a, e != 0 ? "maps" : "doesn't map");
    }
    if (e == 0 || (write && (r->perms & MM_W) == 0)) {
        /* Nothing there, or not writable: a fault mm must refuse (the
         * region is the task's to map, not mm's). */
        unsigned access = (write ? MM_ACCESS_WRITE : MM_ACCESS_READ) | (e != 0 ? MM_ACCESS_PRESENT : 0u);
        if (mm_fault(&m, at[i].mt, RLO + a, access) != 0) {
            WRONG("task %u region page %llu: mm resumed a fault there", i, (unsigned long long)a);
        }
        if (e != 0 && (e & JOIST_PTE_W) != 0) {
            WRONG("task %u region page %llu: writable beyond its permissions", i, (unsigned long long)a);
        }
        cov.rrefused++;
        return 1;
    }
    uint64_t *w = word(e);
    uint32_t *c = &ar[i].cell[r->ext][r->page];
    if (w == NULL) {
        WRONG("task %u region page %llu maps no pool page", i, (unsigned long long)a);
    }
    if (!write) {
        uint64_t want = *c != 0 ? cell[*c] : 0;
        if (*w != want) {
            WRONG("read of task %u region page %llu: 0x%llx, the abstract value 0x%llx", i,
                  (unsigned long long)a, (unsigned long long)*w, (unsigned long long)want);
        }
        cov.rreads += want != 0;
        return 1;
    }
    *w = v;
    if (*c == 0) {
        *c = cell_new(v);
    } else {
        cell[*c] = v;
    }
    cov.rwrites++;
    return 1;
}

static int region_step(unsigned i)
{
    uint32_t t = at[i].mt;
    joist_cspace ts = at[i].s;
    /* Mostly writable (and a ceiling allowing it), so maps and writes do
     * more than be refused; now and then anything. */
    static const unsigned some[4] = {0, MM_W, MM_X, MM_W | MM_X};
    unsigned perms = pick(4) != 0 ? MM_W : some[pick(4)];
    switch (pick(12)) {
    case 0: { /* ask mm for one; or for anonymous memory inside it */
        if (ar[i].has && pick(2) == 0) {
            if (mm_map_anon(&m, t, RLO + pick(RN), 1, MM_W) != MM_E_STATE) {
                WRONG("map_anon inside task %u's region wasn't refused", i);
            }
            return 1;
        }
        unsigned ceil = pick(4) != 0 ? MM_W | (pick(2) != 0 ? MM_X : 0u) : perms;
        int e = mm_region_new(&m, t, RLO, 1, ceil, RS);
        int want = ar[i].has ? MM_E_STATE : MM_OK;
        if (e != want && !(want == MM_OK && e == MM_E_NOMEM)) {
            WRONG("region_new(task %u): %d, expected %d", i, e, want);
        }
        if (e == MM_OK) {
            memset(&ar[i], 0, sizeof ar[i]);
            ar[i].has = 1;
            ar[i].ceil = ceil;
            cov.rnew++;
        }
        return 1;
    }
    case 1: { /* grow it */
        uint32_t n = 1u + pick(RX_PAGES);
        uint32_t x = 99;
        int e = mm_region_grow(&m, t, RS, n, &x);
        int want = !ar[i].has ? MM_E_STATE : ar[i].next == MM_REGION_EXTENTS ? MM_E_NOMEM : MM_OK;
        if (e != want && !(want == MM_OK && e == MM_E_NOMEM)) {
            WRONG("region_grow(task %u, %u): %d, expected %d", i, n, e, want);
        }
        if (e == MM_OK) {
            if (x != ar[i].next) {
                WRONG("region_grow(task %u): extent %u, expected %u", i, x, ar[i].next);
            }
            ar[i].n[ar[i].next++] = n;
            cov.rgrow++;
        }
        return 1;
    }
    case 2:
    case 3:
    case 4: { /* the task maps pages of an extent itself */
        if (!ar[i].has) {
            return 1;
        }
        /* Mostly an extent there, and a run inside it. */
        int fit = ar[i].next != 0 && pick(4) != 0;
        uint32_t x = fit ? pick(ar[i].next) : pick(ar[i].next + 1u);
        uint64_t pg = fit ? pick(ar[i].n[x]) : pick(RX_PAGES + 1u);
        uint64_t n = fit ? 1u + pick((uint32_t)(ar[i].n[x] - pg)) : 1u + pick(4);
        uint64_t a = pick(8) == 0 ? RN - pick(4) : pick(RN);
        joist_err e = joist_region_map(&k, ts, RS, x, pg, n, RLO + a, perms);
        joist_err want = JOIST_OK;
        if (x >= ar[i].next) {
            want = JOIST_E_RANGE;
        } else if (perms == (MM_W | MM_X) || (perms & ~ar[i].ceil) != 0) {
            want = JOIST_E_RIGHTS;
        } else if (pg >= ar[i].n[x] || n > ar[i].n[x] - pg || a + n > RN) {
            want = JOIST_E_RANGE;
        } else {
            for (uint64_t b = 0; b < n; b++) {
                want = ar[i].map[a + b].present ? JOIST_E_OCCUPIED : want;
            }
        }
        if (e != want && !(want == JOIST_OK && e == JOIST_E_NOMEM)) {
            WRONG("region_map(task %u, ext %u, page %llu, %llu at %llu, %u): %d, expected %d", i, x,
                  (unsigned long long)pg, (unsigned long long)n, (unsigned long long)a, perms, e, want);
        }
        if (e == JOIST_OK) {
            for (uint64_t b = 0; b < n; b++) {
                ar[i].map[a + b] = (struct rmapped){
                    .present = 1, .perms = (uint8_t)perms, .ext = (uint8_t)x, .page = (uint32_t)(pg + b)};
            }
            cov.rmaps++;
        }
        return 1;
    }
    case 5: { /* the task unmaps or protects a run */
        if (!ar[i].has) {
            return 1;
        }
        uint64_t a = pick(RN);
        uint64_t n = 1u + pick(16);
        int prot = pick(2) != 0;
        joist_err e = prot ? joist_region_protect(&k, ts, RS, RLO + a, n, perms)
                           : joist_region_unmap(&k, ts, RS, RLO + a, n);
        joist_err want = prot && (perms == (MM_W | MM_X) || (perms & ~ar[i].ceil) != 0) ? JOIST_E_RIGHTS
                         : a + n > RN                                                  ? JOIST_E_RANGE
                                                                                        : JOIST_OK;
        if (e != want) {
            WRONG("region_%s(task %u, %llu, %llu): %d, expected %d", prot ? "protect" : "unmap", i,
                  (unsigned long long)a, (unsigned long long)n, e, want);
        }
        if (e == JOIST_OK) {
            for (uint64_t b = a; b < a + n; b++) {
                if (prot) {
                    ar[i].map[b].perms = (uint8_t)perms;
                } else {
                    ar[i].map[b] = (struct rmapped){0};
                }
            }
            cov.rprotects += prot != 0;
            cov.runmaps += !prot;
        }
        return 1;
    }
    case 6:
    case 7:
    case 8:
    case 9:
    case 10: { /* read or write, mostly a page mapped */
        if (!ar[i].has) {
            return 1;
        }
        /* Mostly a page mapped; a read, mostly one that was written. */
        int write = pick(3) == 0;
        uint64_t a = pick(RN);
        if (pick(4) != 0) {
            for (uint64_t k2 = 0; k2 < RN; k2++) {
                const struct rmapped *r = &ar[i].map[a];
                if (r->present && (write || ar[i].cell[r->ext][r->page] != 0 || k2 > RN / 2u)) {
                    break;
                }
                a = (a + 1u) % RN;
            }
        }
        return region_access(i, a, write, rng | 1u);
    }
    default: { /* free it, now and then; the task deletes its dead capability */
        if (pick(8) != 0) {
            return 1;
        }
        int e = mm_region_free(&m, t, RS);
        if (e != (ar[i].has ? MM_OK : MM_E_STATE)) {
            WRONG("region_free(task %u): %d", i, e);
        }
        if (e == MM_OK) {
            for (uint64_t a = 0; a < RN; a++) {
                if (pte(ts, RLO + a) != 0) {
                    WRONG("task %u region page %llu still mapped after REGION_FREE", i, (unsigned long long)a);
                }
            }
            if (joist_cap_delete(&k, ts, RS) != JOIST_OK) {
                WRONG("task %u couldn't delete its dead region capability", i);
            }
            memset(&ar[i], 0, sizeof ar[i]);
            cov.rfrees++;
        }
        return 1;
    }
    }
}

/* MAP_ANON of [a, a + n) by task i, or its builder. */
static int anon_step(unsigned i, uint64_t a, uint64_t n, unsigned perms)
{
    int clash = 0;
    for (uint64_t b = a; b < a + n; b++) {
        clash |= at[i].pg[b].region != 0;
    }
    int e = mm_map_anon(&m, at[i].mt, WLO + a, n, perms);
    int want = perms == (MM_W | MM_X) ? MM_E_RANGE : clash ? MM_E_STATE : MM_OK;
    if (e != want && !(want == MM_OK && e == MM_E_NOMEM)) {
        WRONG("map_anon(task %u, 0x%llx, %llu, %u): %d, expected %d", i, (unsigned long long)(WLO + a),
              (unsigned long long)n, perms, e, want);
    }
    if (e == MM_OK) {
        uint32_t id = ++next_region;
        for (uint64_t b = a; b < a + n; b++) {
            at[i].pg[b] = (struct apage){.region = id, .perms = (uint8_t)perms};
        }
    }
    return 1;
}

/* A live task whose thread isn't waiting (and has one: not a child still
 * being built, or built and not yet kept), or NT. */
static unsigned ready_task(void)
{
    unsigned i = pick(NT);
    for (unsigned j = 0; j < NT; j++, i = (i + 1u) % NT) {
        if (at[i].live && at[i].w.token == 0 && at[i].build != B_OPEN && at[i].build != B_BUILT) {
            return i;
        }
    }
    return NT;
}

/* ---- what follows a fork (Phase 7 step 6) ---- */

/* The helpers given steps until task i waits on nothing (or the servers it
 * waits on are hung). */
static int unwait(unsigned i)
{
    for (unsigned n = 0; n < 24u && at[i].live && at[i].w.token != 0; n++) {
        if (!helper_step(n % MM_HELPERS)) {
            return 0;
        }
    }
    return 1;
}

/* MM_REQ_CLONE_DONE from task x for its pending child y: kept, unless it is
 * empty and not built, or cancelled. */
static int confirm_step(unsigned x, unsigned y)
{
    int keep = pick(2) == 0, open = at[y].build == B_OPEN;
    uint32_t who = MM_MAX_TASKS;
    uint64_t entry = 1, sp = 1, id = mm_id(&m, at[y].mt);
    int e = mm_child_done(&m, at[x].mt, id, keep ? MM_CLONE_KEEP : MM_CLONE_CANCEL, &who, &entry, &sp);
    if (e != (keep && open ? MM_E_STATE : MM_OK)) {
        WRONG("clone_done(task %u's child %u, %s, build %d): %d", x, y, keep ? "keep" : "cancel", at[y].build, e);
    }
    if (e != MM_OK) {
        cov.bunkept++;
        return 1; /* pending still, its builder good */
    }
    int built = keep && at[y].build == B_BUILT;
    if (who != at[y].mt || entry != (built ? at[y].entry : 0) || sp != (built ? at[y].sp : 0)) {
        WRONG("clone_done(task %u's child %u): task %u, entry 0x%llx, stack 0x%llx", x, y, who,
              (unsigned long long)entry, (unsigned long long)sp);
    }
    at[y].pending = 0;
    if (keep) {
        cov.kkept += at[y].build == B_NONE;
        cov.bkept += at[y].build != B_NONE;
        builder_dead(y);
        return 1;
    }
    cov.kcancelled += at[y].build == B_NONE;
    cov.bcancelled += at[y].build != B_NONE;
    cov.bcancelled_wait += at[y].build != B_NONE && at[y].w.token != 0;
    builder_dead(y);
    return end_task(y, 0);
}

/* What a builder's holder does to the child being built (Phase 7 step 7),
 * each request on the badge: mm must find the child by it. */
static int builder_step(void)
{
    unsigned i = pick(NT);
    for (unsigned j = 0; j < NT && at[i].build != B_OPEN; j++) {
        i = (i + 1u) % NT;
    }
    if (!at[i].live || at[i].build != B_OPEN) {
        return 1;
    }
    uint32_t t = MM_MAX_TASKS;
    if (mm_builder_of(&m, at[i].badge, &t) != MM_OK || t != at[i].mt) {
        WRONG("task %u's builder 0x%llx names task %u", i, (unsigned long long)at[i].badge, t);
    }
    static const unsigned some[4] = {0, MM_W, MM_W, MM_X};
    uint64_t a = pick(WN);
    int waits = at[i].w.token != 0;
    unsigned what = pick(16);
    /* Mostly what it still lacks: something to run, then a stack. */
    int has_x = 0, has_w = 0;
    for (uint64_t b = 0; b < WN; b++) {
        has_x |= at[i].pg[b].region != 0 && (at[i].pg[b].perms & MM_X) != 0;
        has_w |= at[i].pg[b].region != 0 && (at[i].pg[b].perms & MM_W) != 0;
    }
    unsigned lack = pick(4) == 0 ? some[pick(4)] : !has_x ? MM_X : !has_w ? MM_W : some[pick(4)];
    if (waits && what < 14u) {
        return 1; /* its holder waits for the pager */
    }
    if (what < 2u) {
        unsigned long was = cov.fmaps;
        int ok = map_file_step(i);
        cov.bfiles += cov.fmaps != was || at[i].w.token != 0;
        return ok;
    }
    if (what < 4u) {
        cov.banon++;
        return anon_step(i, a, 1u + pick((uint32_t)(WN - a < 24u ? WN - a : 24u)), lack);
    }
    if (what < 10u) { /* MM_REQ_PAGE: mostly where one may go */
        unsigned perms = pick(12) == 0 ? (pick(2) == 0 ? MM_W | MM_X : MM_NONE) : lack;
        if (pick(2) == 0) {
            a = pick_used(i, 1);
            perms = at[i].pg[a].region != 0 && pick(8) != 0 ? at[i].pg[a].perms : perms;
        }
        struct apage *p = &at[i].pg[a];
        int there = pte(at[i].s, WLO + a) != 0;
        static uint64_t send[JOIST_PAGE_SIZE / 8u];
        uint64_t v = rng | 1u;
        for (unsigned w = 0; w < JOIST_PAGE_SIZE / 8u; w++) {
            send[w] = v + w;
        }
        int want = perms == (MM_W | MM_X) || perms == MM_NONE ? MM_E_RANGE
                   : p->region != 0 && (p->fobj != 0 || p->shared || p->perms != perms || there) ? MM_E_STATE : MM_OK;
        unsigned used = 0;
        for (unsigned r = 0; r < MM_REGIONS; r++) {
            used += m.task[t].reg[r].n != 0;
        }
        int e = mm_build_page(&m, t, WLO + a, perms, send);
        if (e != want && !(want == MM_OK && e == MM_E_NOMEM &&
                           (!tree_room1(i, ANON_PAGE) || (p->region == 0 && used == MM_REGIONS)))) {
            WRONG("page(task %u, 0x%llx, %u): %d, expected %d", i, (unsigned long long)(WLO + a), perms, e, want);
        }
        cov.brefused += e == MM_E_RANGE || e == MM_E_STATE;
        cov.bfull += e == MM_E_NOMEM;
        if (e != MM_OK) {
            if (!there && pte(at[i].s, WLO + a) != 0) {
                WRONG("page(task %u, 0x%llx) refused, and mapped", i, (unsigned long long)(WLO + a));
            }
            return process_answers();
        }
        cov.bpages++;
        cov.bpages_in += p->region != 0;
        if (p->region == 0) {
            *p = (struct apage){.region = ++next_region, .perms = (uint8_t)perms};
        }
        p->cell = cell_new(v);
        uint64_t pe = pte(at[i].s, WLO + a);
        const uint64_t *got = pe != 0 ? word(pe) : NULL;
        if (got == NULL || memcmp(got, send, sizeof send) != 0 || ((pe & JOIST_PTE_W) != 0) != (perms == MM_W) ||
            ((pe & JOIST_PTE_X) != 0) != (perms == MM_X)) {
            WRONG("page(task %u, 0x%llx): not mapped as sent", i, (unsigned long long)(WLO + a));
        }
        return process_answers();
    }
    if (what < 14u) { /* what it holds so far, read as its thread will */
        cov.bread++;
        return do_read(i, pick_used(i, 0)) && process_answers() && unwait(i);
    }
    /* MM_REQ_BUILT, mostly with an entry and a stack that can be. */
    uint64_t x = pick(WN), y = pick(WN);
    for (uint64_t q = pick(6) == 0 ? WN : 0; q < WN && (at[i].pg[x].perms & MM_X) == 0; q++) {
        x = (x + 1u) % WN;
    }
    for (uint64_t q = 0; q < WN && (at[i].pg[y].perms & MM_W) == 0; q++) {
        y = (y + 1u) % WN;
    }
    uint64_t entry = (WLO + x) * JOIST_PAGE_SIZE + pick(JOIST_PAGE_SIZE);
    uint64_t sp = (WLO + y) * JOIST_PAGE_SIZE + 1u + pick(JOIST_PAGE_SIZE);
    int mapw = waits && at[i].w.kind == TK_MAP;
    int fit = at[i].pg[x].region != 0 && (at[i].pg[x].perms & MM_X) != 0 && at[i].pg[y].region != 0 &&
              (at[i].pg[y].perms & MM_W) != 0;
    int e = mm_built(&m, t, entry, sp);
    if (e != (mapw ? MM_E_STATE : fit ? MM_OK : MM_E_RANGE)) {
        WRONG("built(task %u, 0x%llx, 0x%llx): %d (waiting %d, fit %d)", i, (unsigned long long)entry,
              (unsigned long long)sp, e, mapw, fit);
    }
    cov.bwaits += mapw != 0;
    cov.bbad += e == MM_E_RANGE;
    if (e == MM_OK) {
        cov.bbuilt++;
        builder_dead(i);
        at[i].build = B_BUILT;
        at[i].entry = entry;
        at[i].sp = sp;
    }
    return 1;
}

/* Builders dead stay dead, and each child's being built names it alone. */
static int builders_agree(void)
{
    uint32_t t;
    for (unsigned q = 0; q < NDEADB && q < ndeadb; q++) {
        if (mm_builder_of(&m, deadb[q], &t) == MM_OK) {
            WRONG("the dead builder 0x%llx acts on task %u", (unsigned long long)deadb[q], t);
        }
    }
    for (unsigned i = 0; i < NT; i++) {
        if (at[i].live && (mm_builder_of(&m, mm_builder_badge(&m, at[i].mt), &t) == MM_OK) != (at[i].build == B_OPEN)) {
            WRONG("task %u (build %d): its builder is %s", i, at[i].build, at[i].build == B_OPEN ? "dead" : "good");
        }
    }
    return 1;
}

static int kin_read(unsigned i, uint64_t a, int *done)
{
    *done = 0;
    if (!at[i].live || at[i].w.token != 0) {
        return 1;
    }
    if (!do_read(i, a) || !process_answers() || !unwait(i)) {
        return 0;
    }
    *done = at[i].live && at[i].w.token == 0;
    return 1;
}

/* A parent and its child (or a pending child confirmed or cancelled), and a
 * file page both have in the same place. */
static int kin_step(void)
{
    unsigned x = NT, y = NT;
    unsigned from = pick(NT * NT);
    for (unsigned q = 0; q < NT * NT && x == NT; q++) {
        unsigned a = (from + q) % (NT * NT) / NT, b = (from + q) % (NT * NT) % NT;
        if (at[a].live && at[b].live && at[b].parent == at[a].id) {
            x = a;
            y = b;
        }
    }
    if (x == NT) {
        return 1;
    }
    if (at[y].pending && pick(3) == 0) { /* MM_REQ_CLONE_DONE from the parent */
        return confirm_step(x, y);
    }
    /* A page of one file's, at one place in it, in both; a writable one if
     * there is. */
    uint64_t a = WN, start = pick(WN);
    for (uint64_t q = 0; q < WN; q++) {
        uint64_t b = (start + q) % WN;
        const struct apage *p = &at[x].pg[b], *c = &at[y].pg[b];
        if (p->fobj != 0 && p->fobj == c->fobj && p->fp == c->fp && p->shared == c->shared) {
            a = a == WN ? b : a;
            if (((p->perms | c->perms) & MM_W) != 0) {
                a = b;
                break;
            }
        }
    }
    if (a == WN) {
        return 1;
    }
    unsigned w = pick(2) == 0 ? x : y, o = w == x ? y : x; /* who acts, and the other */
    const struct apage *p = &at[w].pg[a];
    uint32_t obj = p->fobj - 1u;
    uint64_t fp = p->fp;
    int shared = p->shared, d1 = 0, d2 = 0;
    uint32_t mf = mm_file_of(obj);
    int usable = mf < MM_FILES && m.file[mf].ready && !m.file[mf].dead && !obj_dead(obj);
    /* Mostly both have read it first, so it is cached and in both's maps. */
    if (pick(4) != 0 && (!kin_read(w, a, &d1) || !kin_read(o, a, &d2))) {
        return 0;
    }
    if (pick(2) == 0 && at[w].live && at[w].w.token == 0 && (at[w].pg[a].perms & MM_W) != 0) {
        unsigned long before = cov.writes;
        if (!do_write(w, a, rng | 1u) || !process_answers() || !unwait(w)) {
            return 0;
        }
        int wrote = cov.writes != before;
        if (!kin_read(o, a, &d1)) {
            return 0;
        }
        cov.kwrites += (unsigned long)(wrote && d1 && shared);
        cov.kpwrites += (unsigned long)(wrote && d1 && !shared);
    }
    switch (pick(8)) {
    case 0:
    case 1: { /* the server flushes it, writing it back or not */
        unsigned how = pick(3) == 0 ? PG_DROP : PG_RETURN;
        if (!usable) {
            return 1;
        }
        unsigned long before = cov.pgflushes;
        if (!server_request(obj, mf, fp, 1u + pick(3), how)) {
            return 0;
        }
        cov.kflushes += cov.pgflushes != before && how == PG_RETURN;
        cov.kdrops += cov.pgflushes != before && how == PG_DROP;
        break;
    }
    case 2: /* msync in one, of what the other may have written */
        if (at[w].live && at[w].w.token == 0) {
            uint32_t tok = token_for(w);
            struct waitrec q = {.token = tok, .kind = TK_SYNC, .n = 1, .fpage = fp, .obj = obj,
                                .ver = {fp < FPAGES ? fo[obj].ver[fp] : 0}, .werrs = fo[obj].werrs};
            int e = mm_sync(&m, at[w].mt, WLO + a, 1, tok);
            if (e == MM_PENDING) {
                at[w].w = q;
                cov.ksyncs += (unsigned long)(shared != 0);
            } else if (shared ? !sync_check(&q, (uint64_t)e, "msync") : e != MM_OK) {
                return 0;
            }
        }
        break;
    case 3: /* eviction, as deep as it goes */
    case 4: {
        uint64_t was = m.evicted;
        m.low = POOL_PAGES;
        mm_evict(&m);
        m.low = LOW;
        cov.kevicts += m.evicted != was;
        break;
    }
    case 5: /* one ends */
        if (pick(3) != 0) {
            return 1;
        }
        cov.kends++;
        if (!end_task(w, pick(4) == 0)) {
            return 0;
        }
        break;
    default:
        break;
    }
    return process_answers() && unwait(w) && kin_read(o, a, &d1) && kin_read(w, a, &d2);
}

/* A clone's child C has its parent I's region: the same range and ceiling,
 * its own copies, the same pages mapped (0030). Its extents are the
 * parent's, but where mm's pool had no run as long as one: then (mmlib.c's
 * kreg_clone) the child's extent of that number is the copy's first pages
 * and the rest follows in extents after all of the parent's numbers, the
 * parent's extents in order and each one's pages in order. The sizes are
 * read from mm; that they lay the parent's pages out by that rule is
 * checked here, and the cells and mappings follow them. */
static int region_cloned(uint32_t i, uint32_t c)
{
    ar[c] = ar[i];
    if (!ar[i].has) {
        return 1;
    }
    cov.rclones++;
    const struct mm_kregion *g = kreg_of_task(c);
    if (g == NULL || g->next < ar[i].next) {
        WRONG("clone(task %u into %u): the child's region has %u extents, its parent's %u", i, c,
              g != NULL ? g->next : 0u, ar[i].next);
    }
    struct {
        uint32_t ext, at;
    } of[MM_REGION_EXTENTS];
    uint32_t next = ar[i].next;
    for (uint32_t x = 0; x < ar[i].next; x++) {
        if (g->ext[x].n == 0 || g->ext[x].n > ar[i].n[x]) {
            WRONG("clone(task %u into %u): extent %u has %u pages, its parent's %u", i, c, x, g->ext[x].n,
                  ar[i].n[x]);
        }
        of[x].ext = x;
        of[x].at = 0;
    }
    for (uint32_t x = 0; x < ar[i].next; x++) {
        for (uint32_t has = g->ext[x].n; has < ar[i].n[x]; has += g->ext[next++].n) {
            if (next == g->next || g->ext[next].n == 0 || g->ext[next].n > ar[i].n[x] - has) {
                WRONG("clone(task %u into %u): the rest of extent %u (from page %u of %u) isn't extent %u", i, c, x,
                      has, ar[i].n[x], next);
            }
            of[next].ext = x;
            of[next].at = has;
        }
    }
    if (next != g->next) {
        WRONG("clone(task %u into %u): the child's region has %u extents, its parent's pages fill %u", i, c, g->next,
              next);
    }
    cov.rsplit += next != ar[i].next;
    ar[c].next = next;
    memset(ar[c].cell, 0, sizeof ar[c].cell);
    for (uint32_t y = 0; y < next; y++) {
        ar[c].n[y] = g->ext[y].n;
        for (uint32_t q = 0; q < ar[c].n[y]; q++) {
            uint32_t from = ar[i].cell[of[y].ext][of[y].at + q];
            ar[c].cell[y][q] = from != 0 ? cell_new(cell[from]) : 0;
        }
    }
    for (uint64_t a = 0; a < RN; a++) {
        struct rmapped *r = &ar[c].map[a];
        if (!r->present) {
            continue;
        }
        for (uint32_t y = 0; y < next; y++) {
            if (of[y].ext == ar[i].map[a].ext && r->page >= of[y].at && r->page - of[y].at < ar[c].n[y]) {
                r->ext = (uint8_t)y;
                r->page -= of[y].at;
                break;
            }
        }
    }
    return 1;
}

static int step(void)
{
    for (unsigned g = 0; g < NT; g++) {
        cov.late_steps += at[g].gone != 0;
        if (at[g].gone && pick(4) == 0 && !collect(g)) {
            return 0;
        }
    }
    if (pick(8) == 0) {
        return kin_step(); /* what follows a fork (Phase 7 step 6) */
    }
    if (pick(4) == 0) {
        return pager_step(); /* the servers, the helpers (0033) */
    }
    if (pick(4) == 0) {
        return builder_step(); /* a child being built (Phase 7 step 7) */
    }
    unsigned i = ready_task();
    if (i == NT) {
        if (live_task() != NT) {
            return pager_step(); /* all waiting */
        }
        if (!collect_all()) {
            return 0;
        }
        if (!start_task(0, NT)) {
            WRONG("no task could be started");
        }
        return 1;
    }
    uint32_t t = at[i].mt;
    uint64_t a = pick_va();
    uint64_t n = 1u + pick(pick(4) == 0 ? 64u : 8u);
    if (a + n > WN) {
        n = WN - a;
    }
    /* Half writable, else read-only or executable; now and then W|X. */
    static const unsigned some[4] = {0, MM_W, MM_W, MM_X};
    unsigned perms = pick(16) == 0 ? (MM_W | MM_X) : some[pick(4)];
    switch (pick(24)) {
    case 20:
    case 21: /* map a file (0033) */
        return map_file_step(i);
    case 22: /* msync */
        return sync_step(i);
    case 23: { /* read or write a file's page */
        uint64_t b = pick(WN);
        for (uint64_t k2 = 0; k2 < WN && at[i].pg[b].fobj == 0; k2++) {
            b = (b + 1u) % WN;
        }
        if (pick(2) == 0 && (at[i].pg[b].perms & MM_W) != 0) {
            return do_write(i, b, rng | 1u) && process_answers();
        }
        return do_read(i, b) && process_answers();
    }
    case 0:
    case 1: { /* map anonymous memory */
        return anon_step(i, a, n, perms);
    }
    case 2:
    case 3:
    case 4:
    case 5:
        return do_read(i, pick_used(i, 0));
    case 6:
    case 7:
    case 8:
    case 9:
        return do_write(i, pick_used(i, 1), rng | 1u);
    case 10: { /* unmap */
        int e = mm_unmap(&m, t, WLO + a, n);
        if (e != MM_OK && e != MM_E_NOMEM) {
            WRONG("unmap(task %u, 0x%llx, %llu): %d", i, (unsigned long long)(WLO + a), (unsigned long long)n, e);
        }
        cov.unmaps += e == MM_OK;
        if (e == MM_OK) {
            uint32_t id = a + n < WN ? at[i].pg[a + n].region : 0;
            for (uint64_t b = a; b < a + n; b++) {
                at[i].pg[b] = (struct apage){0};
            }
            if (id != 0 && a > 0 && at[i].pg[a - 1u].region == id) {
                renumber_after(i, a + n, id); /* split in two */
            }
        }
        return 1;
    }
    case 11: { /* protect */
        int covered = 1;
        int mixed = 0;
        int file = 0;
        for (uint64_t b = a; b < a + n; b++) {
            covered &= at[i].pg[b].region != 0;
            mixed |= at[i].pg[b].shared != at[i].pg[a].shared;
            file |= at[i].pg[b].fobj != 0;
        }
        /* A file's region: the range within it (0033). */
        for (uint64_t b = a; file && b < a + n; b++) {
            mixed |= at[i].pg[b].region != at[i].pg[a].region;
        }
        if (file && a > 0 && at[i].pg[a - 1u].region == at[i].pg[a].region) {
            mixed |= 0; /* (a range inside a region: fine) */
        }
        perms = pick(6) == 0 ? MM_NONE : perms;
        int ro = at[i].pg[a].fro && at[i].pg[a].shared && (perms & MM_W) != 0; /* no MM_PAGER_W */
        int e = mm_protect(&m, t, WLO + a, n, perms);
        int want = perms == (MM_W | MM_X) ? MM_E_RANGE : !covered || mixed ? MM_E_STATE : ro ? MM_E_RANGE : MM_OK;
        if (e != want && !(want == MM_OK && e == MM_E_NOMEM)) {
            WRONG("protect(task %u, 0x%llx, %llu, %u): %d, expected %d", i, (unsigned long long)(WLO + a),
                  (unsigned long long)n, perms, e, want);
        }
        cov.protects += e == MM_OK;
        if (e == MM_OK) {
            uint32_t after = a + n < WN ? at[i].pg[a + n].region : 0;
            uint32_t id = ++next_region;
            for (uint64_t b = a; b < a + n; b++) {
                at[i].pg[b].region = id;
                at[i].pg[b].perms = (uint8_t)perms;
                at[i].pg[b].absent |= perms == MM_NONE;
            }
            cov.nones += perms == MM_NONE;
            if (after != 0) {
                renumber_after(i, a + n, after); /* the cut's right side is a region of its own */
            }
        }
        return 1;
    }
    case 12: { /* clone into a free place */
        unsigned c = NT;
        for (unsigned j = 0; j < NT; j++) {
            if (!at[j].live && !at[j].gone) {
                c = j;
                break;
            }
        }
        if (c == NT) {
            return 1;
        }
        if (!start_task(c, i)) {
            cov.tclones_refused++; /* its tree's task ceiling */
            return 1;
        }
        if (pick(5) < 2u) { /* MM_REQ_TASK_NEW: empty, to be built */
            mm_child_begin(&m, t, at[c].mt, 1);
            at[c].build = B_OPEN;
            at[c].badge = mm_builder_badge(&m, at[c].mt);
            cov.bnew++;
            return 1;
        }
        int e = mm_clone(&m, t, at[c].mt);
        if (e == MM_E_NOMEM) {
            /* Its region pages past the tree's limits: undone, as mm's
             * server does. */
            if (joist_task_destroy(&k, root, TSLOT(c)) != JOIST_OK || k_finish(NULL) != 1 ||
                joist_cap_delete(&k, root, TSLOT(c)) != JOIST_OK) {
                WRONG("a refused clone's child could not be destroyed");
            }
            mm_task_gone(&m, at[c].mt);
            at[c].live = 0;
            memset(&ar[c], 0, sizeof ar[c]);
            cov.tclones_refused++;
            return 1;
        }
        if (e != MM_OK) {
            WRONG("clone(task %u into %u): %d", i, c, e);
        }
        mm_child_begin(&m, t, at[c].mt, 0);
        cov.clones++;
        unsigned sh = 0, di = 0, pr = 0, co = 0;
        for (uint64_t b = 0; b < WN; b++) {
            struct apage p = at[i].pg[b];
            uint64_t pe = pte(at[i].s, WLO + b);
            sh += p.fobj != 0 && p.shared && pe != 0;
            di += p.fobj != 0 && p.shared && (pe & JOIST_PTE_W) != 0;
            pr += p.fobj != 0 && !p.shared && p.cell == 0 && pe != 0;
            co += p.fobj != 0 && p.cell != 0;
            if (p.cell != 0 && !p.shared) {
                p.cell = cell_new(cell[p.cell]); /* its own copy */
            }
            at[c].pg[b] = p;
        }
        cov.kshared += sh != 0;
        cov.kdirty += di != 0;
        cov.kprivate += pr != 0;
        cov.kcopied += co != 0;
        /* Its region: the same shape and mappings, its own copies (0030). */
        return region_cloned(i, c);
    }
    case 13: { /* share with another live task: from a page in a region, a short run */
        a = pick_used(i, 0);
        n = 1u + pick(4);
        if (a + n > WN) {
            n = WN - a;
        }
        unsigned o = live_task();
        uint64_t oa = pick_va();
        if (oa + n > WN) {
            oa = WN - n;
        }
        uint32_t id = at[i].pg[a].region;
        int one = id != 0 && at[i].pg[a].fobj == 0 && /* a file's region is never shared so (0033) */
                  at[i].pg[a].perms != MM_NONE;
        int clash = 0;
        for (uint64_t b = 0; b < n; b++) {
            one &= at[i].pg[a + b].region == id;
            clash |= o < NT && at[o].pg[oa + b].region != 0;
        }
        if (o == NT) {
            return 1;
        }
        int e = mm_share(&m, t, WLO + a, n, at[o].mt, WLO + oa);
        int want = o == i || !one || clash ? MM_E_STATE : MM_OK;
        if (e != want && !(want == MM_OK && e == MM_E_NOMEM)) {
            WRONG("share(task %u 0x%llx %llu, task %u 0x%llx): %d, expected %d", i, (unsigned long long)(WLO + a),
                  (unsigned long long)n, o, (unsigned long long)(WLO + oa), e, want);
        }
        cov.shares += e == MM_OK;
        if (e == MM_OK) {
            uint32_t after = a + n < WN ? at[i].pg[a + n].region : 0;
            uint32_t ti = ++next_region;
            uint32_t oi = ++next_region;
            for (uint64_t b = 0; b < n; b++) {
                struct apage *p = &at[i].pg[a + b];
                if (p->cell == 0) {
                    p->cell = cell_new(0);
                }
                p->region = ti;
                p->shared = 1;
                at[o].pg[oa + b] = (struct apage){.region = oi, .perms = p->perms, .shared = 1, .cell = p->cell};
            }
            if (after == id && id != 0) {
                renumber_after(i, a + n, id);
            }
        }
        return 1;
    }
    case 14: /* exit, now and then */
        if (pick(4) != 0) {
            return 1;
        }
        return end_task(i, pick(4) == 0);
    case 15: /* read back a page */
        return do_read(i, pick_used(i, 0));
    default: /* region capabilities (0030) */
        return region_step(i);
    }
}

/* mm's records and the kernel's mappings agree, task by task; and its
 * trees are the abstract machine's. */
/* The reserve (0028's amendment of 2026-12-23), on mm's pages: no tree's
 * anonymous pages (every page charged to it that is not a file's cached
 * page: its tasks' own, their region capabilities') and table runs reach
 * into the last pages of its ceiling. (A tree's limits are set here when it
 * is made, with nothing charged, and never after.) */
static int reserve_kept(void)
{
    static uint64_t anon[MM_MAX_TASKS];
    memset(anon, 0, sizeof anon);
    for (uint32_t p = 0; p < m.npages; p++) {
        const struct mm_page *g = &m.pg[p];
        if (g->tree != 0 && g->tree != MM_TREE_MM && g->file == 0) {
            anon[g->tree - 1u]++;
        }
    }
    for (uint32_t r = 0; r < MM_MAX_TASKS; r++) {
        const struct mm_tree *g = &m.tree[r];
        if (!g->live) {
            continue;
        }
        uint64_t top = g->ceil - abs_reserve(g->ceil);
        if (anon[r] + g->tables > top) {
            WRONG("tree %u: %llu anonymous pages and %llu of tables, its ceiling %llu: more than %llu", r,
                  (unsigned long long)anon[r], (unsigned long long)g->tables, (unsigned long long)g->ceil,
                  (unsigned long long)top);
        }
        if (g->pages + g->tables > g->ceil) {
            WRONG("tree %u: %llu pages and %llu of tables, past its ceiling %llu", r, (unsigned long long)g->pages,
                  (unsigned long long)g->tables, (unsigned long long)g->ceil);
        }
        cov.treserve_used += g->pages + g->tables > top;
    }
    return 1;
}

static int covered(void)
{
    if (!reserve_kept()) {
        return 0;
    }
    for (unsigned i = 0; i < NT; i++) {
        for (unsigned j = i + 1u; at[i].live && j < NT; j++) {
            if (at[j].live && (at[i].tree == at[j].tree) != (m.task[at[i].mt].tree == m.task[at[j].mt].tree)) {
                WRONG("tasks %u and %u: one tree %s, mm says %s", i, j, at[i].tree == at[j].tree ? "yes" : "no",
                      at[i].tree == at[j].tree ? "no" : "yes");
            }
        }
    }
    for (unsigned i = 0; i < NT; i++) {
        if (!at[i].live) {
            continue;
        }
        const struct mm_task *tk = &m.task[at[i].mt];
        uint32_t j = 0;
        for (uint64_t va = WLO; va < WLO + WN; va++) {
            uint64_t e = pte(at[i].s, va);
            int known = j < tk->nmap && tk->map[j].va == va;
            if ((e != 0) != known && !(known && at[i].pg[va - WLO].absent)) {
                WRONG("task %u page 0x%llx: the kernel %s it, mm %s", i, (unsigned long long)va,
                      e != 0 ? "maps" : "doesn't map", known ? "records it" : "doesn't");
            }
            if (known) {
                const struct mm_page *g = &m.pg[tk->map[j].page];
                if (e != 0 && (JOIST_PTE_OFF(e) != g->off || k.cs[root].slot[POOL].obj != JOIST_PTE_FRAME(e) + 1u)) {
                    WRONG("task %u page 0x%llx: the kernel's page isn't mm's", i, (unsigned long long)va);
                }
                j++;
            }
        }
        if (j != tk->nmap) {
            WRONG("task %u: mm records pages outside the window", i);
        }
        /* The region's range: what the task mapped, each the page of mm's
         * record of that extent. */
        const struct mm_kregion *g = kreg_of_task(i);
        if ((g != NULL) != (ar[i].has != 0)) {
            WRONG("task %u: mm %s a region capability for it", i, g != NULL ? "has" : "hasn't");
        }
        uint32_t rp = 0;
        for (uint32_t x = 0; x < ar[i].next; x++) {
            rp += ar[i].n[x];
        }
        if ((g != NULL && g->next != ar[i].next) || tk->rpages != rp) {
            WRONG("task %u: mm's region has %u extents, %u pages; expected %u, %u", i,
                  g != NULL ? g->next : 0u, tk->rpages, ar[i].next, rp);
        }
        for (uint64_t a = 0; a < RN; a++) {
            uint64_t e = pte(at[i].s, RLO + a);
            const struct rmapped *r = &ar[i].map[a];
            if ((e != 0) != (r->present != 0)) {
                WRONG("task %u region page %llu: the kernel %s it", i, (unsigned long long)a,
                      e != 0 ? "maps" : "doesn't map");
            }
            if (e != 0 && g != NULL) {
                const struct mm_page *pg = &m.pg[g->ext[r->ext].page + r->page];
                unsigned perms = ((e & JOIST_PTE_W) != 0 ? MM_W : 0u) | ((e & JOIST_PTE_X) != 0 ? MM_X : 0u);
                if (JOIST_PTE_OFF(e) != pg->off || k.cs[root].slot[POOL].obj != JOIST_PTE_FRAME(e) + 1u ||
                    perms != r->perms) {
                    WRONG("task %u region page %llu: the kernel's page isn't its extent's", i, (unsigned long long)a);
                }
            }
        }
    }
    return 1;
}

static int run(uint64_t seed, unsigned steps)
{
    rng = seed * 0x9e3779b97f4a7c15ull | 1u;
    if (!setup()) {
        (void)snprintf(why, sizeof why, "seed %llu: the world could not be set up", (unsigned long long)seed);
        return 0;
    }
    char msg[200];
    for (unsigned s = 0; s < steps; s++) {
        if (!step() || !process_answers() || !covered() || !files_agree() || !builders_agree()) {
            return 0;
        }
        if (mm_check(&m, msg, sizeof msg) != 0) {
            (void)snprintf(why, sizeof why, "%s", msg);
            return 0;
        }
        if (joist_check_invariants(&k, msg, sizeof msg) != 0) {
            (void)snprintf(why, sizeof why, "kernel: %s", msg);
            return 0;
        }
    }
    if (!settle() || !covered()) {
        return 0;
    }
    if (mm_check(&m, msg, sizeof msg) != 0) {
        (void)snprintf(why, sizeof why, "at the end: %s", msg);
        return 0;
    }
    cov_evicted += m.evicted;
    cov_lost += m.lost_dirty;
    return 1;
}

/* JOIST_MM_SEEDS seeds (default 48: the exit run's M sets more), or the one
 * in JOIST_MM_SEED, to replay a failure. */
JT_TEST(mm_refines_the_abstract_machine)
{
    const char *one = getenv("JOIST_MM_SEED");
    const char *v = getenv("JOIST_MM_SEEDS");
    uint64_t first = one != NULL && *one != '\0' ? strtoull(one, NULL, 0) : 1;
    uint64_t last = one != NULL && *one != '\0' ? first
                    : v != NULL && *v != '\0'   ? strtoull(v, NULL, 0)
                                                 : 48;
    for (uint64_t seed = first; seed <= last; seed++) {
        /* (600 before regions took a fifth of the steps; 750 before files;
         * 1200 before forks of files; 1400 before empty children were built) */
        if (!run(seed, 2400)) {
            fprintf(stderr, "  mm refinement: seed %llu: %s\n", (unsigned long long)seed, why);
            JT_CHECK(0);
            return;
        }
    }
    if (one != NULL && *one != '\0') {
        return; /* one seed: the coverage floors are for many */
    }
    fprintf(stderr,
            "  coverage mm: %lu reads of written pages, %lu writes, %lu COW copies, %lu clones, "
            "%lu shares, %lu unmaps, %lu protects, %lu exits, %lu faults refused\n",
            cov.reads_written, cov.writes, cov.cow_copies, cov.clones, cov.shares, cov.unmaps,
            cov.protects, cov.exits, cov.refused);
    fprintf(stderr,
            "  coverage mm regions: %lu made, %lu grown, %lu maps, %lu unmaps, %lu protects, %lu reads "
            "of written pages, %lu writes, %lu faults refused, %lu frees, %lu cloned (%lu in more runs than "
            "the parent's)\n",
            cov.rnew, cov.rgrow, cov.rmaps, cov.runmaps, cov.rprotects, cov.rreads, cov.rwrites,
            cov.rrefused, cov.rfrees, cov.rclones, cov.rsplit);
    fprintf(stderr, "  coverage mm trees: %lu faults and %lu clones refused at a tree's limits\n",
            cov.trefused, cov.tclones_refused);
    fprintf(stderr,
            "  coverage mm files: %lu maps (%lu waited), %lu faults waited (%lu resumed), %lu file reads, "
            "%lu shared and %lu private writes, %lu msyncs, %lu PG_SYNC, %lu PG_FLUSH, %lu PG_SIZE, "
            "%lu deaths, %lu restarts, %lu BUS_OBJERR, %lu BUS_ADRERR, %lu answered gone, %lu calls taken "
            "(%lu held, %lu beside another on its server), %lu written back, %lu evicted, %lu dirty lost, "
            "%lu disk checks; MM_PGR_WRITABLE: %lu reads, %lu and %lu PG_UNLOCKs of files 0 and 1, "
            "%lu write-backs with none\n",
            cov.fmaps, cov.fmaps_waited, cov.fwaits, cov.fresumes, cov.freads, cov.fshared_writes,
            cov.fprivate_writes, cov.fsyncs, cov.pgsyncs, cov.pgflushes, cov.fsizes, cov.fdeaths, cov.frestarts,
            cov.fobjerr, cov.fadrerr, cov.fgone, cov.ftakes, cov.fheld, cov.fsame_server, cov.fwrites_back, cov_evicted, cov_lost,
            cov.fdisk_checks, cov.fwl_reads, cov.fwl_unlocks0, cov.fwl_unlocks1, cov.fwl_at_once);
    fprintf(stderr,
            "  coverage mm fork: clones of tasks with a shared file page mapped %lu (writable %lu), a private "
            "one %lu, a private copy %lu; %lu confirmed, %lu cancelled, %lu gone with the parent; on a page of "
            "both: %lu shared and %lu private writes read back, %lu flushes, %lu drops (%lu pages lost in all), "
            "%lu msyncs, %lu evictions, %lu ends; %lu deaths heard late (%lu steps), %lu maps without "
            "MM_PAGER_W, %lu ranges of no access\n",
            cov.kshared, cov.kdirty, cov.kprivate, cov.kcopied, cov.kkept, cov.kcancelled, cov.korphans,
            cov.kwrites, cov.kpwrites, cov.kflushes, cov.kdrops, cov.dropped, cov.ksyncs, cov.kevicts, cov.kends,
            cov.late, cov.late_steps, cov.rofiles, cov.nones);
    fprintf(stderr,
            "  coverage mm builders: %lu made; %lu pages sent (%lu in a region there), %lu refused, %lu with no "
            "room, %lu map_anon, %lu map_file, %lu reads; %lu built, %lu refused while a map waits, %lu for the "
            "entry or stack; %lu kept, %lu refused unbuilt, %lu cancelled (%lu with a map waiting), %lu gone with "
            "the parent; %lu pending children gone before their parent, mm not told\n",
            cov.bnew, cov.bpages, cov.bpages_in, cov.brefused, cov.bfull, cov.banon, cov.bfiles, cov.bread,
            cov.bbuilt, cov.bwaits, cov.bbad, cov.bkept, cov.bunkept, cov.bcancelled, cov.bcancelled_wait, cov.borphans,
            cov.orphans_gone);
    /* Floors: each path is taken often enough to mean something. */
    JT_CHECK(cov.reads_written > 2000 && cov.writes > 2000 && cov.cow_copies > 200);
    JT_CHECK(cov.clones > 100 && cov.shares > 100 && cov.unmaps > 200 && cov.protects > 100);
    JT_CHECK(cov.exits > 50 && cov.refused > 100);
    JT_CHECK(cov.rnew > 100 && cov.rgrow > 200 && cov.rmaps > 200 && cov.runmaps > 50 && cov.rprotects > 50);
    /* (Region reads and writes 100, not 120, since 2026-12-02: a page mapped
     * from the cache made the newest changed which pages eviction takes, and
     * so the seeds' course; 121 and 117 of them in the default 48 seeds.) */
    JT_CHECK(cov.rreads > 100 && cov.rwrites > 100 && cov.rrefused > 100 && cov.rfrees > 30 && cov.rclones > 30);
    /* Files (0033): every path, and the simulated server's injections. */
    JT_CHECK(cov.fmaps > 1000 && cov.fmaps_waited > 100 && cov.fwaits > 800 && cov.fresumes > 500);
    JT_CHECK(cov.freads > 1500 && cov.fshared_writes > 400 && cov.fprivate_writes > 150 && cov.fsyncs > 50);
    JT_CHECK(cov.pgsyncs > 300 && cov.pgflushes > 300 && cov.fsizes > 80 && cov.fdeaths > 30 && cov.frestarts > 20);
    JT_CHECK(cov.fobjerr > 200 && cov.fadrerr > 300 && cov.fgone > 50 && cov.ftakes > 1000 && cov.fheld > 300);
    /* (The small build's 4 badge accounts hold two files' capabilities at once since each file has
     * a private one too, 0033's amendment of 2026-11-29: there, 49 and 145 in a run, so lower floors.) */
    JT_CHECK(cov.fsame_server > (JOIST_MAX_BADGE_ACCTS < 8u ? 30u : 100u)); /* the helper rule: two at once on server 0's two files */
    JT_CHECK(cov.fwrites_back > 60 && cov_evicted > (JOIST_MAX_BADGE_ACCTS < 8u ? 100u : 150u) && cov_lost > 5);
    JT_CHECK(cov.fwl_reads > FWL_READS && cov.fwl_unlocks0 > FWL_UNLOCKS && cov.fwl_unlocks1 > FWL_UNLOCKS &&
             cov.fwl_at_once > FWL_AT_ONCE);
    JT_CHECK(cov.trefused > 50 && cov.tclones_refused > 20);
    fprintf(stderr, "  coverage mm reserve: %lu anonymous pages refused where a file's page had room, %lu checks with a tree's pages among its ceiling's last\n",
            cov.trefused_reserve, cov.treserve_used);
    JT_CHECK(cov.trefused_reserve > 20 && cov.treserve_used > 20);
    /* Forks of file mappings (Phase 7 step 6): pages of every kind cloned, each end of a pending
     * child, and each step on a page parent and child both have. */
    JT_CHECK(cov.kshared > 200 && cov.kdirty > 100 && cov.kprivate > 150 && cov.kcopied > 150);
    JT_CHECK(cov.kkept > 150 && cov.kcancelled > 150 && cov.korphans > 100);
    JT_CHECK(cov.kwrites > 150 && cov.kpwrites > 150 && cov.kflushes > 150 && cov.kdrops > 80 && cov.dropped > 20);
    JT_CHECK(cov.ksyncs > 25 && cov.kevicts > 70 && cov.kends > 50);
    JT_CHECK(cov.late > 60 && cov.late_steps > 200 && cov.rofiles > 120 && cov.nones > 8);
    /* Empty children (Phase 7 step 7): built, kept, cancelled and orphaned. */
    JT_CHECK(cov.bnew > 200 && cov.bpages > 300 && cov.bpages_in > 12 && cov.brefused > 120 && cov.bfull > 40);
    JT_CHECK(cov.banon > 180 && cov.bfiles > 130 && cov.bread > 300 && cov.bbuilt > 80 && cov.bwaits > 8 && cov.bbad > 100);
    JT_CHECK(cov.bkept > 30 && cov.bunkept > 100 && cov.bcancelled > 100 && cov.bcancelled_wait > 4 && cov.borphans > 60);
}
