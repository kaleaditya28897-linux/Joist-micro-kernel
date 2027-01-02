/* SPDX-License-Identifier: GPL-3.0-only */
/* mmlib.c - the memory manager's logic (decision 0023). See mmlib.h.
 *
 * The pool of pages, the tasks mm serves, their regions of anonymous
 * memory, unmapping and protection, demand-zero faults (part A of Phase
 * 4's item 6); clone with copy on write, and sharing between tasks (part
 * B). A page's references are its mappings: more than one in private
 * regions is a COW share, read-only in all of them until written; any
 * number in shared regions is a true share, never COW. */
#include "mmlib.h"
#include "mm_proto.h"

#if __STDC_HOSTED__
#include <stdio.h>
#include <string.h>
#else /* the server: the kernel's string functions are linked in */
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
#endif

#define PAGE_BYTES 4096u

/* ---- the pool ---- */

static uint8_t *bytes(const struct mm *m, uint32_t p)
{
    const struct mm_page *g = &m->pg[p];
    return m->k.page(m->k.ctx, m->frame[g->frame].slot, g->off);
}

/* ---- trees (0028) ---- */

/* Every tree's reservation it doesn't use yet: pages mm keeps free. */
static uint64_t unused_all(const struct mm *m)
{
    uint64_t u = 0;
    for (uint32_t r = 0; r < MM_MAX_TASKS; r++) {
        const struct mm_tree *g = &m->tree[r];
        u += g->live && g->reserve > g->pages ? g->reserve - g->pages : 0;
    }
    return u;
}

/* The last pages of a tree's ceiling, kept for cached file pages (0028's
 * amendment of 2026-12-23): MM_FILE_RESERVE, a quarter of the ceiling at
 * most. Since a program's text is mm's cache of its file (Phase 7 step 7),
 * a tree whose anonymous pages filled its ceiling could not bring its own
 * code back, to take the signal of the fault mm refused it. */
static uint64_t file_reserve(const struct mm_tree *g)
{
    uint64_t quarter = g->ceil / 4u;
    return MM_FILE_RESERVE < quarter ? MM_FILE_RESERVE : quarter;
}

/* What tree g may hold once it has taken pages of that kind: its ceiling
 * for a cached page of a file (MM_FOR_FILE), the ceiling less the reserve
 * for everything else (MM_FOR_ANON: an anonymous page, however it is made,
 * and a run of page tables). */
enum { MM_FOR_ANON = 0, MM_FOR_FILE = 1 };
static uint64_t tree_top(const struct mm_tree *g, int kind)
{
    return kind == MM_FOR_FILE ? g->ceil : g->ceil - file_reserve(g);
}

/* Whether tree r may take n more pages of that kind: within its ceiling
 * (tree_top), and, past its reservation, from pages no tree has reserved. */
static int tree_room(const struct mm *m, uint32_t r, uint64_t n, int kind)
{
    const struct mm_tree *g = &m->tree[r];
    uint64_t top = tree_top(g, kind);
    if (n > m->nfree || n > top || g->pages + g->tables > top - n) {
        return 0;
    }
    uint64_t below = g->reserve > g->pages ? g->reserve - g->pages : 0;
    uint64_t own = n < below ? n : below; /* taken from its own reservation */
    return m->nfree - n >= unused_all(m) - own;
}

/* Eviction on demand (found by pageroot, Phase 6 step 6): with the pool
 * full of cached file pages mm keeps only mm.low free, so a new tree's
 * reservation (0028) or a page a tree may have could be refused while clean
 * cached pages wait to be dropped. Where a request or a fault starts (never
 * inside a walk of the tasks' maps, which eviction's scan changes), mm
 * evicts first until what it needs is free. */
static void evict_to(struct mm *m, uint64_t target);
static void evict_n(struct mm *m, uint32_t only, uint64_t want);

/* The free pages tree r's taking n pages needs (tree_room's pool rule). */
static uint64_t room_needed(const struct mm *m, uint32_t r, uint64_t n)
{
    const struct mm_tree *g = &m->tree[r];
    uint64_t below = g->reserve > g->pages ? g->reserve - g->pages : 0;
    uint64_t own = n < below ? n : below;
    return unused_all(m) - own + n;
}

/* Whether evict_for (below) would do anything for tree r's next n pages of
 * that kind: its ceiling or the pool refuses them as things are. */
static int evict_wanted(const struct mm *m, uint32_t r, uint64_t n, int kind)
{
    const struct mm_tree *g = &m->tree[r];
    uint64_t top = tree_top(g, kind);
    return n <= top && (g->pages + g->tables > top - n || !tree_room(m, r, n, kind));
}

/* Room for tree r's next n pages of that kind made, as far as eviction
 * can. Where its own ceiling (tree_top) refuses them, its own clean cached
 * pages go first (the owner, 2026-11-27: a tree reading a large file must
 * not be refused a page by its own cache); where the pool refuses them,
 * anyone's. */
static void evict_for(struct mm *m, uint32_t r, uint64_t n, int kind)
{
    const struct mm_tree *g = &m->tree[r];
    uint64_t top = tree_top(g, kind);
    if (n > top) {
        return;
    }
    if (g->pages + g->tables > top - n) {
        evict_n(m, r + 1u, g->pages + g->tables - (top - n));
        if (g->pages + g->tables > top - n) {
            return; /* not enough of its own clean cached pages (yet) */
        }
    }
    if (!tree_room(m, r, n, kind)) {
        evict_to(m, room_needed(m, r, n));
    }
}

/* Tree r forgotten once it has neither tasks nor pages; with no tasks, its
 * reservation is given back at once. */
static void tree_drop(struct mm *m, uint32_t r)
{
    struct mm_tree *g = &m->tree[r];
    if (g->tasks == 0) {
        g->reserve = 0;
        if (g->pages == 0 && g->tables == 0) {
            memset(g, 0, sizeof *g);
        }
    }
}

/* ---- page tables on demand (0021; the owner's design of 2026-11-10) ----
 *
 * A map that finds its task's lent table pages spent fails with
 * MM_KE_NOMEM and changes nothing (0021). mm then lends the task one more
 * run (kops.donate), if it may have one: fewer than MM_TABLE_GROWS so far,
 * and room for MM_TABLE_GROW more pages within its tree's ceiling, where
 * they count (table pages come from a frame of their own, not the pool, so
 * only the ceiling holds them); and tries the map once more. The runs come
 * back when the task is gone (mm_task_gone). Where the ceiling alone
 * refuses a fault's run, the tree's own clean cached pages give way to it
 * (fault_tables; the owner, 2026-12-16). A run is no cached page of a file,
 * whatever page its map is for: it keeps out of the ceiling's last pages
 * as an anonymous page does (0028's amendment of 2026-12-23). */
static int grow_tables(struct mm *m, uint32_t t)
{
    struct mm_task *tk = &m->task[t];
    struct mm_tree *g = &m->tree[tk->tree];
    uint64_t top = tree_top(g, MM_FOR_ANON); /* (below the last pages: a file's alone) */
    if (m->k.donate == NULL || tk->ngrow >= MM_TABLE_GROWS || MM_TABLE_GROW > top) {
        return 0;
    }
    if (g->pages + g->tables > top - MM_TABLE_GROW) {
        /* The ceiling alone refuses it: a fault makes room (fault_tables). */
        m->tables_short = g->pages + g->tables - (top - MM_TABLE_GROW);
        return 0;
    }
    uint32_t run = 0;
    if (m->k.donate(m->k.ctx, tk->slot, &run) != 0) {
        return 0;
    }
    tk->grow[tk->ngrow++] = run;
    g->tables += MM_TABLE_GROW;
    return 1;
}

/* The kernel's map for task t, its tables grown once if they ran out. */
static int task_map(struct mm *m, uint32_t t, uint32_t frame_slot, uint64_t off, uint64_t n,
                    uint64_t va, unsigned perms)
{
    int e = m->k.map(m->k.ctx, frame_slot, off, n, m->task[t].slot, va, perms);
    if (e == MM_KE_NOMEM && grow_tables(m, t)) {
        e = m->k.map(m->k.ctx, frame_slot, off, n, m->task[t].slot, va, perms);
    }
    return e;
}

static int task_map_replace(struct mm *m, uint32_t t, uint32_t frame_slot, uint64_t off,
                            uint64_t va, unsigned perms, uint32_t old_slot, uint64_t old_off)
{
    int e = m->k.map_replace(m->k.ctx, frame_slot, off, m->task[t].slot, va, perms, old_slot,
                             old_off);
    if (e == MM_KE_NOMEM && grow_tables(m, t)) {
        e = m->k.map_replace(m->k.ctx, frame_slot, off, m->task[t].slot, va, perms, old_slot,
                             old_off);
    }
    return e;
}

/* Page p no longer charged to its tree (or to mm's own count). */
static void page_uncharge(struct mm *m, uint32_t p)
{
    if (m->pg[p].tree == MM_TREE_MM) {
        m->pg[p].tree = 0;
        m->own--;
        return;
    }
    uint32_t r = m->pg[p].tree - 1u;
    m->pg[p].tree = 0;
    m->tree[r].pages--;
    tree_drop(m, r);
}

static void cache_unmapped(struct mm *m, uint32_t p);
static void answer(struct mm *m, uint32_t token, unsigned kind, uint64_t value);
static void work_free(struct mm *m, uint32_t i);
static void files_tidy(struct mm *m);

/* A free page, zeroed, with one reference, charged to tree r; -1 if none
 * is left, or r may not take it. Every anonymous page a tree is charged but
 * a region capability's (mm_region_grow) is made here: a demand-zero
 * fault's, a copy-on-write copy, a share's, a builder's PAGE. */
static int64_t page_new(struct mm *m, uint32_t r)
{
    if (m->free == 0 || !tree_room(m, r, 1, MM_FOR_ANON)) {
        return -1;
    }
    uint32_t p = m->free - 1u;
    m->free = m->pg[p].next;
    m->pg[p].next = 0;
    m->pg[p].refs = 1;
    m->pg[p].tree = r + 1u;
    m->tree[r].pages++;
    m->nfree--;
    memset(bytes(m, p), 0, PAGE_BYTES);
    return p;
}

static void page_unref(struct mm *m, uint32_t p)
{
    if (--m->pg[p].refs == 0 && m->pg[p].file != 0) {
        cache_unmapped(m, p); /* a cached page stays, unless its server is dead and it is dirty */
        return;
    }
    if (m->pg[p].refs == 0) {
        page_uncharge(m, p);
        m->pg[p].next = m->free;
        m->free = p + 1u;
        m->nfree++;
    }
}

/* ---- tasks and their records ---- */

static int task_ok(const struct mm *m, uint32_t t)
{
    return t < MM_MAX_TASKS && m->task[t].live;
}

/* The region of task t holding page va, or -1. */
static int region_of(const struct mm_task *tk, uint64_t va)
{
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        if (r->n != 0 && va >= r->va && va - r->va < r->n) {
            return (int)i;
        }
    }
    return -1;
}

/* The first mapping at or after va (an index into tk->map; nmap if none). */
static uint32_t map_from(const struct mm_task *tk, uint64_t va)
{
    uint32_t lo = 0;
    uint32_t hi = tk->nmap;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        if (tk->map[mid].va < va) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return lo;
}

/* The mapping of page va, or -1. */
static int64_t map_at(const struct mm_task *tk, uint64_t va)
{
    uint32_t i = map_from(tk, va);
    return i < tk->nmap && tk->map[i].va == va ? (int64_t)i : -1;
}

/* Record that task tk maps page p at va (not already mapped there). */
static int map_add(struct mm_task *tk, uint64_t va, uint32_t p)
{
    if (tk->nmap + tk->rpages >= MM_TASK_PAGES) {
        return MM_E_NOMEM;
    }
    uint32_t i = map_from(tk, va);
    memmove(&tk->map[i + 1u], &tk->map[i], (tk->nmap - i) * sizeof tk->map[0]);
    tk->map[i] = (struct mm_map){.va = va, .page = p};
    tk->nmap++;
    return MM_OK;
}

static int bad_range(uint64_t va, uint64_t n)
{
    return n == 0 || va > UINT64_MAX - n;
}

static int bad_perms(unsigned perms)
{
    return (perms & ~(MM_W | MM_X | MM_NONE)) != 0 || perms == (MM_W | MM_X) ||
           ((perms & MM_NONE) != 0 && perms != MM_NONE);
}

/* ---- region capabilities' records (0030) ---- */

/* The region capability task t names by tslot, or -1. */
static int kreg_of(const struct mm *m, uint32_t t, uint32_t tslot)
{
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        const struct mm_kregion *r = &m->kreg[i];
        if (r->live && !r->lost && r->task == t && r->tslot == tslot) {
            return (int)i;
        }
    }
    return -1;
}

static uint64_t kreg_end(const struct mm_kregion *r)
{
    return r->lo + (uint64_t)r->tables * MM_SPAN;
}

/* Whether [va, va + n) meets one of task t's region capabilities. */
static int meets_kreg(const struct mm *m, uint32_t t, uint64_t va, uint64_t n)
{
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        const struct mm_kregion *r = &m->kreg[i];
        if (r->live && !r->lost && r->task == t && va < kreg_end(r) && r->lo < va + n) {
            return 1;
        }
    }
    return 0;
}

static uint64_t kreg_pages(const struct mm_kregion *r)
{
    uint64_t n = 0;
    for (uint32_t x = 0; x < r->next; x++) {
        n += r->ext[x].n;
    }
    return n;
}

/* n free pages in a row of one frame, taken for region capability i and
 * charged to tree r (off the free list, which keeps its order): the
 * first's index, or -1. The caller checked r may take them. */
static int64_t run_take(struct mm *m, uint32_t n, uint32_t i, uint32_t r)
{
    uint32_t len = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        if (m->pg[p].refs != 0 || m->pg[p].kreg != 0 || m->pg[p].file != 0) {
            len = 0; /* in use (a cached page with no mapper too: 0033) */
            continue;
        }
        len = len != 0 && m->pg[p].frame == m->pg[p - 1u].frame ? len + 1u : 1u;
        if (len < n) {
            continue;
        }
        uint32_t first = p + 1u - n;
        for (uint32_t q = first; q <= p; q++) {
            m->pg[q].kreg = i + 1u;
            m->pg[q].tree = r + 1u;
        }
        m->tree[r].pages += n;
        /* Off the free list, and no further along it than the last of
         * them (the list is the whole pool's: Phase 7 step 7). */
        uint32_t left = n;
        for (uint32_t *at = &m->free; *at != 0 && left != 0;) {
            struct mm_page *g = &m->pg[*at - 1u];
            if (g->kreg != 0) {
                *at = g->next;
                g->next = 0;
                left--;
            } else {
                at = &g->next;
            }
        }
        m->nfree -= n;
        return first;
    }
    return -1;
}

/* The longest run of free pages in one frame that run_take would find,
 * n at most: its length (0: no page is free). */
static uint32_t run_longest(const struct mm *m, uint32_t n)
{
    uint32_t best = 0, len = 0;
    for (uint32_t p = 0; p < m->npages && best < n; p++) {
        const struct mm_page *g = &m->pg[p];
        int same = len != 0 && g->frame == m->pg[p - 1u].frame;
        if (g->refs != 0 || g->kreg != 0 || g->file != 0) {
            len = 0; /* in use (a cached page with no mapper too) */
            continue;
        }
        len = same ? len + 1u : 1u;
        best = len > best ? len : best;
    }
    return best;
}

/* Pages [first, first + n) back in the pool, the last first (so they come
 * back out in order: see mm_unmap). */
static void run_give(struct mm *m, uint32_t first, uint32_t n)
{
    for (uint32_t k = n; k-- > 0;) {
        struct mm_page *g = &m->pg[first + k];
        if (g->tree != 0) {
            page_uncharge(m, first + k);
        }
        g->kreg = 0;
        g->next = m->free;
        m->free = first + k + 1u;
        m->nfree++;
    }
}

/* Region capability i's record gone, its pages back in the pool: the kernel
 * maps none of them now (its range unmapped, or its task gone). */
static void kreg_release(struct mm *m, uint32_t i)
{
    struct mm_kregion *r = &m->kreg[i];
    for (uint32_t x = 0; x < r->next; x++) {
        run_give(m, r->ext[x].page, r->ext[x].n);
    }
    memset(r, 0, sizeof *r);
}

/* Pages being mapped into task t with one kernel call: consecutive pages
 * of its space from va, mm's pages from p (so consecutive offsets in one
 * frame), the same permissions, within one table's span (what one call may
 * map). Each is recorded before it joins the run, as if mapped. */
struct run {
    uint32_t t;
    uint32_t p;
    uint64_t va, n;
    unsigned perms;
};

/* The run's records undone: its pages were never mapped. */
static void run_undo(struct mm *m, const struct run *r)
{
    struct mm_task *tk = &m->task[r->t];
    uint32_t i = map_from(tk, r->va);
    for (uint64_t k = r->n; k-- > 0;) {
        page_unref(m, tk->map[i + k].page); /* the last first: see mm_unmap */
    }
    memmove(&tk->map[i], &tk->map[i + r->n], (tk->nmap - i - r->n) * sizeof tk->map[0]);
    tk->nmap -= (uint32_t)r->n;
}

/* Map the run, if it has pages, and empty it. The kernel maps all of it or
 * none: if none, its records go too. */
static int run_flush(struct mm *m, struct run *r)
{
    if (r->n == 0) {
        return MM_OK;
    }
    const struct mm_page *g = &m->pg[r->p];
    int e = task_map(m, r->t, m->frame[g->frame].slot, g->off, r->n, r->va, r->perms) == 0
                ? MM_OK
                : MM_E_KERNEL;
    if (e != MM_OK) {
        run_undo(m, r);
    }
    r->n = 0;
    return e;
}

/* Page p, just recorded at va in task t, mapped with perms: added to the
 * run if it continues it, else the run so far is mapped and a new one
 * begins with it. If that mapping fails, p's record goes too. */
static int run_add(struct mm *m, struct run *r, uint32_t t, uint64_t va, uint32_t p, unsigned perms)
{
    if (r->n != 0 && t == r->t && va == r->va + r->n && va / MM_SPAN == r->va / MM_SPAN &&
        p == r->p + r->n && m->pg[p].frame == m->pg[r->p].frame && perms == r->perms) {
        r->n++;
        return MM_OK;
    }
    int e = run_flush(m, r);
    *r = (struct run){.t = t, .p = p, .va = va, .n = 1, .perms = perms};
    if (e != MM_OK) {
        run_undo(m, r);
        r->n = 0;
    }
    return e;
}

/* ---- set-up ---- */

void mm_init(struct mm *m, const struct mm_kops *k)
{
    memset(m, 0, sizeof *m);
    m->k = *k;
    m->low = MM_LOW;
    m->fresh = MM_FRESH;
}

void mm_set_pops(struct mm *m, const struct mm_pops *p)
{
    m->pops = *p;
}

int mm_add_frame(struct mm *m, uint32_t frame_slot, uint64_t npages)
{
    if (m->nframes == MM_FRAMES || npages == 0 || npages > MM_PAGES - m->npages) {
        return MM_E_NOMEM;
    }
    uint32_t f = m->nframes++;
    m->frame[f] = (struct mm_frame){.slot = frame_slot, .npages = npages};
    for (uint64_t i = npages; i-- > 0;) {
        uint32_t p = m->npages + (uint32_t)i;
        m->pg[p] = (struct mm_page){.frame = f, .off = (uint32_t)i, .refs = 0, .next = m->free};
        m->free = p + 1u;
        m->nfree++;
    }
    m->npages += (uint32_t)npages;
    return MM_OK;
}

/* A free task record for slot, in tree r (whose count it joins). */
static int task_in(struct mm *m, uint32_t slot, uint32_t r, uint32_t *t)
{
    for (uint32_t i = 0; i < MM_MAX_TASKS; i++) {
        if (!m->task[i].live) {
            memset(&m->task[i], 0, sizeof m->task[i]);
            m->task[i].live = 1;
            m->task[i].slot = slot;
            m->task[i].tree = r;
            m->tree[r].tasks++;
            m->gen[i]++;
            *t = i;
            return MM_OK;
        }
    }
    return MM_E_NOMEM;
}

int mm_task_add(struct mm *m, uint32_t slot, uint32_t *t)
{
    uint32_t r = 0;
    while (r < MM_MAX_TASKS && m->tree[r].live) {
        r++;
    }
    /* Admission (0028): its reservation must fit beside the others' (clean
     * cached pages evicted to make it). */
    if (r < MM_MAX_TASKS && m->nfree < unused_all(m) + MM_TREE_RESERVE) {
        evict_to(m, unused_all(m) + MM_TREE_RESERVE);
    }
    if (r == MM_MAX_TASKS || m->nfree < unused_all(m) + MM_TREE_RESERVE) {
        return MM_E_NOMEM;
    }
    m->tree[r] = (struct mm_tree){.live = 1,
                                  .reserve = MM_TREE_RESERVE,
                                  .ceil = (m->npages - m->lost) / 2u,
                                  .ceil_tasks = MM_MAX_TASKS / 2u};
    int e = task_in(m, slot, r, t);
    if (e != MM_OK) {
        memset(&m->tree[r], 0, sizeof m->tree[r]);
    }
    return e;
}

int mm_task_add_child(struct mm *m, uint32_t slot, uint32_t parent, uint32_t *t)
{
    if (!task_ok(m, parent)) {
        return MM_E_STATE;
    }
    uint32_t r = m->task[parent].tree;
    if (m->tree[r].tasks >= m->tree[r].ceil_tasks) {
        return MM_E_NOMEM; /* fork's EAGAIN */
    }
    return task_in(m, slot, r, t);
}

int mm_set_limit(struct mm *m, uint32_t t, uint64_t reserve, uint64_t ceil, uint32_t ceil_tasks)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    struct mm_tree *g = &m->tree[m->task[t].tree];
    uint64_t was = g->reserve > g->pages ? g->reserve - g->pages : 0;
    uint64_t now = reserve > g->pages ? reserve - g->pages : 0;
    if (m->nfree < unused_all(m) - was + now) {
        return MM_E_NOMEM;
    }
    g->reserve = reserve;
    g->ceil = ceil;
    g->ceil_tasks = ceil_tasks;
    return MM_OK;
}

void mm_task_gone(struct mm *m, uint32_t t)
{
    if (!task_ok(m, t)) {
        return;
    }
    struct mm_task *tk = &m->task[t];
    /* Its threads' waiting faults and requests (0033): answered into
     * nothing; one in a helper's hands is let go when the call ends (a page
     * it brings stays cached). */
    for (uint32_t i = 0; i < MM_WORK; i++) {
        struct mm_work *w = &m->work[i];
        if ((w->kind == MM_WK_FAULT || w->kind == MM_WK_MAP || w->kind == MM_WK_SYNC) && w->task == t &&
            !w->gone) {
            answer(m, w->token, MM_ANS_GONE, MM_E_STATE); /* (a builder's holder is there to read it) */
            if (w->busy) {
                w->gone = 1;
            } else {
                work_free(m, i);
            }
        }
    }
    /* Its space is gone with its tables: only mm's records are left. */
    for (uint32_t i = tk->nmap; i-- > 0;) {
        page_unref(m, tk->map[i].page); /* the last first: see mm_unmap */
    }
    /* Its regions' extents went with its space (the kernel releases them):
     * mm's capabilities, dead, go, and the pages come back. */
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        const struct mm_kregion *r = &m->kreg[i];
        if (r->live && !r->lost && r->task == t) {
            (void)m->k.del(m->k.ctx, m->kreg_slot + i);
            kreg_release(m, i);
        }
    }
    uint32_t r = tk->tree;
    /* Its table runs past the first went with its space: lent again later. */
    for (uint32_t i = 0; i < tk->ngrow; i++) {
        if (m->k.undonate != NULL) {
            m->k.undonate(m->k.ctx, tk->grow[i]);
        }
    }
    m->tree[r].tables -= (uint64_t)tk->ngrow * MM_TABLE_GROW;
    memset(tk, 0, sizeof *tk);
    m->child[t] = (struct mm_child){0};
    m->tree[r].tasks--;
    if (m->tree[r].tasks == 0) {
        /* Its tree's last task: the cached pages charged to it are mm's
         * own from now (0033), whoever maps them. */
        for (uint32_t p = 0; p < m->npages; p++) {
            if (m->pg[p].file != 0 && m->pg[p].tree == r + 1u) {
                m->pg[p].tree = MM_TREE_MM;
                m->tree[r].pages--;
                m->own++;
            }
        }
    }
    tree_drop(m, r);
    files_tidy(m);
}

/* ---- requests ---- */

int mm_map_anon(struct mm *m, uint32_t t, uint64_t va, uint64_t n, unsigned perms)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    if (bad_range(va, n) || bad_perms(perms)) {
        return MM_E_RANGE;
    }
    struct mm_task *tk = &m->task[t];
    int free_at = -1;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        if (r->n == 0) {
            free_at = free_at < 0 ? (int)i : free_at;
        } else if (va < r->va + r->n && r->va < va + n) {
            return MM_E_STATE; /* overlaps a region */
        }
    }
    if (meets_kreg(m, t, va, n)) {
        return MM_E_STATE; /* a region capability's: the task maps there itself */
    }
    if (free_at < 0) {
        return MM_E_NOMEM;
    }
    tk->reg[free_at] = (struct mm_region){.va = va, .n = n, .perms = perms};
    return MM_OK;
}

/* Cut [va, va + n) out of task tk's regions: a region inside it goes, one
 * across an edge shrinks, one across both splits in two. Refused, changing
 * nothing, if a split needs a free entry and there is none. */
static int regions_cut(struct mm_task *tk, uint64_t va, uint64_t n)
{
    unsigned splits = 0;
    unsigned free_n = 0;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        free_n += r->n == 0;
        splits += r->n != 0 && r->va < va && va + n < r->va + r->n;
    }
    if (splits > free_n) {
        return MM_E_NOMEM;
    }
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        struct mm_region *r = &tk->reg[i];
        if (r->n == 0 || va + n <= r->va || r->va + r->n <= va) {
            continue;
        }
        uint64_t end = r->va + r->n;
        if (va <= r->va && end <= va + n) {
            r->n = 0; /* all of it */
        } else if (r->va < va && va + n < end) {
            for (unsigned j = 0; j < MM_REGIONS; j++) {
                if (tk->reg[j].n == 0) {
                    tk->reg[j] = (struct mm_region){.va = va + n,
                                                    .n = end - (va + n),
                                                    .foff = r->file != 0 ? r->foff + (va + n - r->va) : 0,
                                                    .perms = r->perms,
                                                    .file = r->file,
                                                    .shared = r->shared,
                                                    .fwrite = r->fwrite};
                    break;
                }
            }
            r->n = va - r->va;
        } else if (r->va < va) {
            r->n = va - r->va; /* its tail */
        } else {
            r->n = end - (va + n); /* its head */
            r->foff += r->file != 0 ? va + n - r->va : 0;
            r->va = va + n;
        }
    }
    return MM_OK;
}

static int kernel_unmap(struct mm *m, struct mm_task *tk, uint64_t va, uint64_t n, uint32_t *last);
static int unmap_pages(struct mm *m, struct mm_task *tk, uint64_t va, uint64_t n);

int mm_unmap(struct mm *m, uint32_t t, uint64_t va, uint64_t n)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    if (bad_range(va, n)) {
        return MM_E_RANGE;
    }
    struct mm_task *tk = &m->task[t];
    int e = regions_cut(tk, va, n);
    if (e != MM_OK) {
        return e;
    }
    e = unmap_pages(m, tk, va, n);
    files_tidy(m); /* a dead server's file no region maps any more */
    return e;
}

/* The kernel's mappings of task tk's pages in [va, va + n) removed, a
 * table's span at a time where mm has pages; mm's records stay. The index
 * past the range's records in *last, if last isn't NULL. */
static int kernel_unmap(struct mm *m, struct mm_task *tk, uint64_t va, uint64_t n, uint32_t *last)
{
    uint32_t i = map_from(tk, va);
    while (i < tk->nmap && tk->map[i].va < va + n) {
        uint64_t lo = tk->map[i].va;
        uint64_t chunk_end = (lo / MM_SPAN + 1u) * MM_SPAN;
        uint64_t hi = chunk_end < va + n ? chunk_end : va + n;
        if (m->k.unmap(m->k.ctx, tk->slot, lo, hi - lo) != 0) {
            return MM_E_KERNEL;
        }
        while (i < tk->nmap && tk->map[i].va < hi) {
            i++;
        }
    }
    if (last != NULL) {
        *last = i;
    }
    return MM_OK;
}

/* The pages task tk has in [va, va + n) unmapped and given back: the
 * kernel first, then the pages, so none is free while still mapped. */
static int unmap_pages(struct mm *m, struct mm_task *tk, uint64_t va, uint64_t n)
{
    uint32_t first = map_from(tk, va);
    uint32_t last;
    if (kernel_unmap(m, tk, va, n, &last) != MM_OK) {
        return MM_E_KERNEL;
    }
    /* The last first, so the free list gives them back in order: pages
     * taken together again are a run in their frame (one map call). */
    for (uint32_t i = last; i-- > first;) {
        page_unref(m, tk->map[i].page); /* unmapped above */
    }
    memmove(&tk->map[first], &tk->map[last], (tk->nmap - last) * sizeof tk->map[0]);
    tk->nmap -= last - first;
    return MM_OK;
}

/* The permissions page p takes in a region with perms: in a private
 * region, no write while COW-shared (it is copied on the first write). A
 * file's page (0033): never writable in a private region (a write copies
 * it); in a MAP_SHARED one, only while dirty (the first write after it is
 * clean is a PG_UNLOCK, or, for a page read with MM_PGR_WRITABLE, marks it
 * dirty at once: file_fault) and not in a helper's hands. */
static unsigned page_perms(const struct mm *m, uint32_t p, unsigned perms, int shared)
{
    const struct mm_page *g = &m->pg[p];
    if (g->file != 0) {
        return shared && g->dirty && g->state == MM_PS_CACHED ? perms : perms & ~MM_W;
    }
    return !shared && g->refs > 1u ? perms & ~MM_W : perms;
}

int mm_protect(struct mm *m, uint32_t t, uint64_t va, uint64_t n, unsigned perms)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    if (bad_range(va, n) || bad_perms(perms)) {
        return MM_E_RANGE;
    }
    struct mm_task *tk = &m->task[t];
    /* Every page of the range must be in a region (as mprotect's ENOMEM). */
    /* ...and all of them shared, or none (the range becomes one region). */
    /* A file's region (0033): the range lies within it, and MAP_SHARED
     * takes W only if its capability allowed writing. */
    uint64_t covered = 0;
    int shared = -1;
    struct mm_region fr = {0};
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        if (r->n != 0 && r->file != 0 && va < r->va + r->n && r->va < va + n) {
            if (va < r->va || va + n > r->va + r->n) {
                return MM_E_STATE;
            }
            if (r->shared && (perms & MM_W) != 0 && !r->fwrite) {
                return MM_E_RANGE;
            }
            fr = *r;
            fr.foff = r->foff + (va - r->va);
        }
        if (r->n != 0 && va < r->va + r->n && r->va < va + n) {
            uint64_t lo = r->va > va ? r->va : va;
            uint64_t hi = r->va + r->n < va + n ? r->va + r->n : va + n;
            covered += hi - lo;
            if (shared >= 0 && shared != r->shared) {
                return MM_E_STATE;
            }
            shared = r->shared;
        }
    }
    if (covered != n) {
        return MM_E_STATE;
    }
    /* Cut the range out and put it back whole with the new permissions.
     * That takes an entry for each region split in two and one for the
     * range; the free entries and the regions wholly inside (which the cut
     * frees) are what there is. */
    unsigned need = 1;
    unsigned have = 0;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        have += r->n == 0 || (va <= r->va && r->va + r->n <= va + n);
        need += r->n != 0 && r->va < va && va + n < r->va + r->n;
    }
    if (need > have) {
        return MM_E_NOMEM;
    }
    (void)regions_cut(tk, va, n);
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        if (tk->reg[i].n == 0) {
            tk->reg[i] = (struct mm_region){.va = va,
                                            .n = n,
                                            .foff = fr.foff,
                                            .perms = perms,
                                            .file = fr.file,
                                            .shared = (uint8_t)shared,
                                            .fwrite = fr.fwrite};
            break;
        }
    }
    /* No access: the kernel's mappings go (x86 has no present entry that
     * refuses reads); mm keeps the pages, mapped again at their first
     * fault once the range is accessible. */
    if (perms == MM_NONE) {
        return kernel_unmap(m, tk, va, n, NULL);
    }
    /* The mapped pages: runs of the same permissions within one span. */
    uint32_t i = map_from(tk, va);
    while (i < tk->nmap && tk->map[i].va < va + n) {
        uint64_t lo = tk->map[i].va;
        unsigned pp = page_perms(m, tk->map[i].page, perms, shared);
        uint32_t j = i + 1u;
        while (j < tk->nmap && tk->map[j].va == lo + (j - i) && tk->map[j].va < va + n &&
               tk->map[j].va / MM_SPAN == lo / MM_SPAN &&
               page_perms(m, tk->map[j].page, perms, shared) == pp) {
            j++;
        }
        if (m->k.protect(m->k.ctx, tk->slot, lo, j - i, pp) != 0) {
            return MM_E_KERNEL;
        }
        i = j;
    }
    return MM_OK;
}

/* ---- faults ---- */

/* Task t's mapping mi is a COW share: give it a copy of its own, mapped in
 * the old page's place with perms, conditionally (0020: the replace fails,
 * changing nothing, unless the old page is still there). */
static int cow_break(struct mm *m, uint32_t t, uint32_t mi, unsigned perms)
{
    struct mm_task *tk = &m->task[t];
    uint32_t p = tk->map[mi].page;
    int64_t q = page_new(m, tk->tree);
    if (q < 0) {
        return MM_E_NOMEM;
    }
    memcpy(bytes(m, (uint32_t)q), bytes(m, p), PAGE_BYTES);
    const struct mm_page *gq = &m->pg[q];
    const struct mm_page *gp = &m->pg[p];
    int e = task_map_replace(m, t, m->frame[gq->frame].slot, gq->off, tk->map[mi].va, perms,
                             m->frame[gp->frame].slot, gp->off);
    if (e == MM_KE_STATE) {
        /* Not mapped (its range was of no access since): map the copy. */
        e = task_map(m, t, m->frame[gq->frame].slot, gq->off, 1, tk->map[mi].va, perms);
    }
    if (e != 0) {
        page_unref(m, (uint32_t)q);
        return MM_E_KERNEL;
    }
    tk->map[mi].page = (uint32_t)q;
    page_unref(m, p);
    return MM_OK;
}

/* Map fresh zeroed pages into task t from va: one for a write, and for a
 * read up to MM_AROUND, while each is unmapped, in the region and in va's
 * span; in runs. It stops at the first page it can't take or map. 1 if the
 * faulting page is there. */
static int demand_zero(struct mm *m, uint32_t t, const struct mm_region *r, uint64_t va,
                       int write)
{
    struct mm_task *tk = &m->task[t];
    uint64_t end = r->va + r->n;
    uint64_t span_end = (va / MM_SPAN + 1u) * MM_SPAN;
    end = end < span_end ? end : span_end;
    unsigned want = write ? 1u : MM_AROUND;
    struct run run = {0};
    for (unsigned k = 0; k < want && va + k < end; k++) {
        uint64_t at = va + k;
        if (map_at(tk, at) >= 0) {
            break;
        }
        int64_t p = page_new(m, tk->tree);
        if (p < 0) {
            break;
        }
        if (map_add(tk, at, (uint32_t)p) != MM_OK) {
            page_unref(m, (uint32_t)p);
            break;
        }
        if (run_add(m, &run, t, at, (uint32_t)p, r->perms) != MM_OK) {
            return map_at(tk, va) >= 0;
        }
    }
    (void)run_flush(m, &run);
    return map_at(tk, va) >= 0;
}

unsigned mm_fault_refusal(const struct mm *m, uint32_t t, uint64_t va, unsigned access)
{
    if (!task_ok(m, t)) {
        return 0; /* not a task mm serves: not a refusal of its asking */
    }
    const struct mm_task *tk = &m->task[t];
    int ri = region_of(tk, va);
    if (ri < 0) {
        return MM_REFUSE_MAPERR; /* outside every region */
    }
    const struct mm_region *r = &tk->reg[ri];
    if (r->perms == MM_NONE) {
        return MM_REFUSE_ACCERR; /* a guard: no access */
    }
    int write = (access & MM_ACCESS_WRITE) != 0;
    if ((write && (r->perms & MM_W) == 0) || ((access & MM_ACCESS_EXEC) && (r->perms & MM_X) == 0)) {
        return MM_REFUSE_ACCERR; /* not allowed by the region */
    }
    return 0;
}

/* A fault mm serves in anonymous region r of task t: 1 if the page is
 * there now. */
static int anon_fault(struct mm *m, uint32_t t, const struct mm_region *r, uint64_t va,
                      unsigned access)
{
    struct mm_task *tk = &m->task[t];
    int write = (access & MM_ACCESS_WRITE) != 0;
    int64_t mi = map_at(tk, va);
    if (mi < 0) {
        return demand_zero(m, t, r, va, write);
    }
    uint32_t p = tk->map[mi].page;
    if ((access & MM_ACCESS_PRESENT) == 0) {
        /* mm has the page but the kernel doesn't map it: another thread's
         * fault got there first (the map finds it there), or its range was
         * of no access since. A COW page goes back read-only; a write then
         * faults again, and copies. */
        int e = task_map(m, t, m->frame[m->pg[p].frame].slot, m->pg[p].off, 1, va,
                         page_perms(m, p, r->perms, r->shared));
        return e == 0 || e == MM_KE_OCCUPIED;
    }
    if (!write) {
        return 1; /* another thread's fault got there first */
    }
    /* A write to a page that is there but not writable: in a private
     * region, a COW share (copy it, unless this is its last reference). */
    if (!r->shared && m->pg[p].refs > 1u) {
        return cow_break(m, t, (uint32_t)mi, r->perms) == MM_OK;
    }
    return m->k.protect(m->k.ctx, tk->slot, va, 1, r->perms) == 0;
}

/* ---- region capabilities (0030) ---- */

/* The kernel's refusal as mm's. */
static int kerr(int e)
{
    if (e == MM_KE_NOMEM) {
        return MM_E_NOMEM;
    }
    if (e == MM_KE_STATE || e == MM_KE_OCCUPIED) {
        return MM_E_STATE; /* a table or region there; the task's slot taken */
    }
    return e == MM_KE_RANGE ? MM_E_RANGE : MM_E_KERNEL;
}

int mm_region_new(struct mm *m, uint32_t t, uint64_t lo, uint32_t tables, unsigned perms,
                  uint32_t tslot)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    if (tables == 0 || tables > MM_REGION_TABLES || lo % MM_SPAN != 0 ||
        lo > UINT64_MAX - (uint64_t)tables * MM_SPAN || (perms & ~(MM_W | MM_X)) != 0) {
        return MM_E_RANGE;
    }
    const struct mm_task *tk = &m->task[t];
    uint64_t n = (uint64_t)tables * MM_SPAN;
    if (kreg_of(m, t, tslot) >= 0 || meets_kreg(m, t, lo, n)) {
        return MM_E_STATE; /* the slot names one already, or the range meets one */
    }
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        if (r->n != 0 && lo < r->va + r->n && r->va < lo + n) {
            return MM_E_STATE; /* mm's own records: anonymous memory there */
        }
    }
    uint32_t i = 0;
    while (i < MM_KREGIONS && m->kreg[i].live) {
        i++;
    }
    if (i == MM_KREGIONS) {
        return MM_E_NOMEM;
    }
    uint32_t slot = m->kreg_slot + i;
    int e = m->k.region_create(m->k.ctx, tk->slot, lo, tables, perms, slot);
    if (e != 0) {
        return kerr(e);
    }
    e = m->k.give(m->k.ctx, tk->slot, slot, tslot, MM_R_MAP);
    if (e != 0) {
        /* Its only capability: deleting it ends it (nothing to unmap). */
        (void)m->k.del(m->k.ctx, slot);
        (void)m->k.finish(m->k.ctx);
        return kerr(e);
    }
    m->kreg[i] = (struct mm_kregion){
        .live = 1, .task = t, .tslot = tslot, .lo = lo, .tables = tables, .perms = perms};
    return MM_OK;
}

int mm_region_grow(struct mm *m, uint32_t t, uint32_t tslot, uint64_t n, uint32_t *ext)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    int i = kreg_of(m, t, tslot);
    if (i < 0) {
        return MM_E_STATE;
    }
    if (n == 0 || n > MM_PAGES) {
        return MM_E_RANGE;
    }
    evict_for(m, m->task[t].tree, n, MM_FOR_ANON);
    struct mm_kregion *r = &m->kreg[i];
    struct mm_task *tk = &m->task[t];
    if (r->next == MM_REGION_EXTENTS || n > MM_TASK_PAGES - tk->nmap - tk->rpages ||
        !tree_room(m, tk->tree, n, MM_FOR_ANON)) {
        return MM_E_NOMEM;
    }
    int64_t p = run_take(m, (uint32_t)n, (uint32_t)i, tk->tree);
    if (p < 0) {
        return MM_E_NOMEM; /* no run that long in one frame */
    }
    for (uint32_t k = 0; k < n; k++) {
        memset(bytes(m, (uint32_t)p + k), 0, PAGE_BYTES);
    }
    const struct mm_page *g = &m->pg[p];
    uint32_t x = 0;
    int e = m->k.region_add(m->k.ctx, m->kreg_slot + (uint32_t)i, m->frame[g->frame].slot, g->off, n,
                            &x);
    if (e != 0) {
        run_give(m, (uint32_t)p, (uint32_t)n);
        return kerr(e);
    }
    r->ext[r->next++] = (struct mm_kextent){.page = (uint32_t)p, .n = (uint32_t)n};
    tk->rpages += (uint32_t)n;
    *ext = x;
    return MM_OK;
}

int mm_region_free(struct mm *m, uint32_t t, uint32_t tslot)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    int i = kreg_of(m, t, tslot);
    if (i < 0) {
        return MM_E_STATE;
    }
    uint32_t slot = m->kreg_slot + (uint32_t)i;
    if (m->k.kill(m->k.ctx, slot) != 0) {
        return MM_E_KERNEL;
    }
    /* Its pages may be handed out again only once the kernel has unmapped
     * them: its range's sweep is on the destruction work list. */
    int done = m->k.finish(m->k.ctx);
    (void)m->k.del(m->k.ctx, slot);
    struct mm_kregion *r = &m->kreg[i];
    m->task[t].rpages -= (uint32_t)kreg_pages(r);
    if (!done) {
        /* Out of the pool for good: no tree pays for them any more. */
        for (uint32_t x = 0; x < r->next; x++) {
            for (uint32_t k = 0; k < r->ext[x].n; k++) {
                page_uncharge(m, r->ext[x].page + k);
            }
            m->lost += r->ext[x].n;
        }
        r->lost = 1;
        r->task = MM_MAX_TASKS;
        return MM_OK;
    }
    kreg_release(m, (uint32_t)i);
    return MM_OK;
}

/* Child region capability j's pages mapped as parent's i maps its own:
 * read back with map_query, a frame of i's extents at a time, and mapped in
 * runs (consecutive pages of one extent, the same permissions). */
struct krun {
    uint32_t ext;
    uint64_t page, va, n;
    unsigned perms;
};

static int krun_flush(struct mm *m, uint32_t j, struct krun *r)
{
    if (r->n == 0) {
        return MM_OK;
    }
    int e = m->k.region_map(m->k.ctx, m->kreg_slot + j, r->ext, r->page, r->n, r->va, r->perms);
    /* The child's tables grown once if they ran out, as for a page
     * (task_map): its first run is fewer than a loader's. */
    if (e == MM_KE_NOMEM && grow_tables(m, m->kreg[j].task)) {
        e = m->k.region_map(m->k.ctx, m->kreg_slot + j, r->ext, r->page, r->n, r->va, r->perms);
    }
    r->n = 0;
    return e == 0 ? MM_OK : MM_E_KERNEL;
}

/* Where a child's extent lies in its parent's region (kreg_clone): the
 * parent's extent and the page of it the child's extent begins at. */
struct kpiece {
    uint32_t ext, at;
};

static int kreg_copy_maps(struct mm *m, uint32_t i, uint32_t j, const struct kpiece *of)
{
    const struct mm_kregion *pr = &m->kreg[i];
    const struct mm_kregion *cr = &m->kreg[j];
    uint32_t pslot = m->task[pr->task].slot;
    uint64_t q[MM_QUERY_MAX];
    for (uint32_t x = 0; x < pr->next; x++) {
        uint32_t f = m->pg[pr->ext[x].page].frame;
        int seen = 0;
        for (uint32_t y = 0; y < x; y++) {
            seen |= m->pg[pr->ext[y].page].frame == f;
        }
        if (seen) {
            continue; /* that frame's pages are done */
        }
        for (uint64_t va = pr->lo; va < kreg_end(pr); va += MM_QUERY_MAX) {
            if (m->k.query(m->k.ctx, pslot, va, MM_QUERY_MAX, m->frame[f].slot, q) != 0) {
                return MM_E_KERNEL;
            }
            struct krun run = {0};
            for (uint32_t k = 0; k < MM_QUERY_MAX; k++) {
                uint64_t w = q[k];
                if ((w & MM_QUERY_PRESENT) == 0 || (w & MM_QUERY_FRAME) == 0) {
                    if (krun_flush(m, j, &run) != MM_OK) {
                        return MM_E_KERNEL;
                    }
                    continue;
                }
                uint32_t off = (uint32_t)(w >> 32);
                unsigned perms = (unsigned)(w & (MM_W | MM_X));
                uint32_t y = 0;
                uint64_t page = 0;
                for (; y < pr->next; y++) {
                    const struct mm_page *g = &m->pg[pr->ext[y].page];
                    if (g->frame == f && off >= g->off && off - g->off < pr->ext[y].n) {
                        page = off - g->off;
                        break;
                    }
                }
                if (y == pr->next) {
                    return MM_E_KERNEL; /* not its extents' (the kernel's I12 says never) */
                }
                /* The child's extent that holds the copy of that page: a
                 * run ends where the child's extent does. */
                uint32_t c = 0;
                for (; c < cr->next; c++) {
                    if (of[c].ext == y && page >= of[c].at && page - of[c].at < cr->ext[c].n) {
                        page -= of[c].at;
                        break;
                    }
                }
                if (c == cr->next) {
                    return MM_E_KERNEL; /* (kreg_clone copied every page) */
                }
                if (run.n != 0 && run.ext == c && run.page + run.n == page &&
                    run.va + run.n == va + k && run.perms == perms) {
                    run.n++;
                    continue;
                }
                if (krun_flush(m, j, &run) != MM_OK) {
                    return MM_E_KERNEL;
                }
                run = (struct krun){.ext = c, .page = page, .va = va + k, .n = 1, .perms = perms};
            }
            if (krun_flush(m, j, &run) != MM_OK) {
                return MM_E_KERNEL;
            }
        }
    }
    return MM_OK;
}

/* The child's region j grown by WANT pages in one run where the pool has
 * a run that long in one frame (mm_region_grow, which makes room for them
 * first: one walk of the pool, as a clone's extent always cost), else by
 * the longest free run in one frame: the new extent's index in *GOT, its
 * pages in *LEN. */
static int kreg_piece(struct mm *m, uint32_t child, uint32_t tslot, uint32_t want, uint32_t *got, uint32_t *len)
{
    uint32_t n = want;
    int e = mm_region_grow(m, child, tslot, n, got);
    if (e == MM_E_NOMEM) {
        /* No run that long: the longest there is. (Refused for the tree's
         * room or the region's extents: refused again.) */
        n = run_longest(m, want);
        if (n == 0) {
            return MM_E_NOMEM;
        }
        e = mm_region_grow(m, child, tslot, n, got);
    }
    *len = n;
    return e;
}

/* The parent's region capabilities made again for the child (mm_clone):
 * the same range, ceiling and slot, the extents holding copies, the same
 * pages mapped. A failure leaves what was made recorded as the child's,
 * for mm_task_gone.
 *
 * The child's extents are the parent's, of the same sizes under the same
 * numbers, wherever the pool has a run that long in one frame. Where it
 * has none (the pool cut up: Phase 7 step 9's second follow-up; the owner,
 * 2027-01-01) the extent's copy is taken in shorter runs, as any region of
 * several runs is made: the child's extent of that number is the copy's
 * first pages, as many as the longest free run holds, and the rest of the
 * copy follows in extents after all of the parent's numbers, the parent's
 * extents in order and each one's pages in order. So a page the child
 * names as its parent did (extent, page) is the copy of the parent's, or
 * past its extent's end (the kernel's E_RANGE): never another page. What
 * the parent had mapped is mapped in the child all the same. Where even
 * that can't be had (no free page, or more runs than a region has
 * extents), the clone fails as before, MM_E_NOMEM. */
static int kreg_clone(struct mm *m, uint32_t parent, uint32_t child)
{
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        const struct mm_kregion *pr = &m->kreg[i];
        if (!pr->live || pr->lost || pr->task != parent) {
            continue;
        }
        int e = mm_region_new(m, child, pr->lo, pr->tables, pr->perms, pr->tslot);
        if (e != MM_OK) {
            return e;
        }
        uint32_t j = (uint32_t)kreg_of(m, child, pr->tslot);
        const struct mm_kregion *cr = &m->kreg[j];
        struct kpiece of[MM_REGION_EXTENTS];
        uint32_t got = 0, len = 0;
        /* Each extent's first pages, under the parent's number. */
        for (uint32_t x = 0; x < pr->next; x++) {
            e = kreg_piece(m, child, pr->tslot, pr->ext[x].n, &got, &len);
            if (e != MM_OK) {
                return e;
            }
            of[got] = (struct kpiece){.ext = x, .at = 0};
        }
        /* The rest of each, where its first run was shorter. */
        for (uint32_t x = 0; x < pr->next; x++) {
            for (uint32_t at = cr->ext[x].n; at < pr->ext[x].n; at += len) {
                e = kreg_piece(m, child, pr->tslot, pr->ext[x].n - at, &got, &len);
                if (e != MM_OK) {
                    return e;
                }
                of[got] = (struct kpiece){.ext = x, .at = at};
            }
        }
        for (uint32_t c = 0; c < cr->next; c++) {
            for (uint32_t k = 0; k < cr->ext[c].n; k++) {
                memcpy(bytes(m, cr->ext[c].page + k), bytes(m, pr->ext[of[c].ext].page + of[c].at + k), PAGE_BYTES);
            }
        }
        e = kreg_copy_maps(m, i, j, of);
        if (e != MM_OK) {
            return e;
        }
    }
    return MM_OK;
}

/* ---- clone and share (part B) ---- */

int mm_clone(struct mm *m, uint32_t parent, uint32_t child)
{
    if (!task_ok(m, parent) || !task_ok(m, child) || parent == child ||
        m->task[child].tree != m->task[parent].tree) {
        return MM_E_STATE; /* the child is made in its parent's tree (mm_task_add_child) */
    }
    struct mm_task *pt = &m->task[parent];
    struct mm_task *ct = &m->task[child];
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        if (ct->reg[i].n != 0) {
            return MM_E_STATE; /* not a new task */
        }
    }
    if (ct->nmap != 0) {
        return MM_E_STATE;
    }
    /* The child's page tables past its first run are charged to the tree's
     * ceiling (grow_tables), as many at most as the parent's: where its own
     * clean cached pages fill it, they give way first, as to a page
     * (evict_for; the owner, 2026-11-27). Before the walks below, which
     * eviction's scan would change. */
    const struct mm_tree *g = &m->tree[pt->tree];
    uint64_t grow = (uint64_t)pt->ngrow * MM_TABLE_GROW;
    uint64_t top = tree_top(g, MM_FOR_ANON); /* (a run of tables': grow_tables) */
    if (grow != 0 && grow <= top && g->pages + g->tables > top - grow) {
        evict_n(m, pt->tree + 1u, g->pages + g->tables - (top - grow));
    }
    memcpy(ct->reg, pt->reg, sizeof ct->reg);
    /* The parent's writable private pages, read-only first (0011: before
     * the child can see them), in runs within one region and one span. */
    uint32_t i = 0;
    while (i < pt->nmap) {
        uint64_t lo = pt->map[i].va;
        int ri = region_of(pt, lo);
        const struct mm_region *r = &pt->reg[ri];
        if (r->shared || (r->perms & MM_W) == 0 || m->pg[pt->map[i].page].refs > 1u) {
            i++; /* shared, or not writable now */
            continue;
        }
        uint32_t j = i + 1u;
        while (j < pt->nmap && pt->map[j].va == lo + (j - i) && region_of(pt, pt->map[j].va) == ri &&
               pt->map[j].va / MM_SPAN == lo / MM_SPAN && m->pg[pt->map[j].page].refs == 1u) {
            j++;
        }
        if (m->k.protect(m->k.ctx, pt->slot, lo, j - i, r->perms & ~MM_W) != 0) {
            return MM_E_KERNEL;
        }
        i = j;
    }
    /* Then every page into the child, in runs: read-only if private, as
     * it is if shared. In order, so the child's table stays sorted. */
    struct run run = {0};
    for (i = 0; i < pt->nmap; i++) {
        const struct mm_map *e = &pt->map[i];
        const struct mm_region *r = &pt->reg[region_of(pt, e->va)];
        ct->map[ct->nmap++] = *e;
        m->pg[e->page].refs++;
        /* Private: read-only (shared by COW now); shared: as it is (a file's
         * page writable only while dirty). */
        unsigned perms = page_perms(m, e->page, r->perms, r->shared);
        if (perms == MM_NONE) {
            continue; /* kept, as in the parent, but not mapped */
        }
        if (run_add(m, &run, child, e->va, e->page, perms) != MM_OK) {
            return MM_E_KERNEL;
        }
    }
    if (run_flush(m, &run) != MM_OK) {
        return MM_E_KERNEL;
    }
    return kreg_clone(m, parent, child);
}

int mm_share(struct mm *m, uint32_t t, uint64_t va, uint64_t n, uint32_t o, uint64_t ova)
{
    if (!task_ok(m, t) || !task_ok(m, o) || t == o) {
        return MM_E_STATE;
    }
    if (bad_range(va, n) || bad_range(ova, n)) {
        return MM_E_RANGE;
    }
    struct mm_task *tk = &m->task[t];
    struct mm_task *ok = &m->task[o];
    int ri = region_of(tk, va);
    if (ri < 0 || va + n > tk->reg[ri].va + tk->reg[ri].n) {
        return MM_E_STATE; /* not within one of t's regions */
    }
    const struct mm_region r = tk->reg[ri];
    if (r.perms == MM_NONE) {
        return MM_E_STATE; /* no pages to share */
    }
    if (r.file != 0) {
        return MM_E_STATE; /* a file's pages are shared by mapping the file (0033) */
    }
    unsigned ofree = 0;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *q = &ok->reg[i];
        ofree += q->n == 0;
        if (q->n != 0 && ova < q->va + q->n && q->va < ova + n) {
            return MM_E_STATE; /* o has a region there */
        }
    }
    if (meets_kreg(m, o, ova, n)) {
        return MM_E_STATE; /* or a region capability */
    }
    /* Room, all of it checked before anything changes: o's table takes n
     * pages, t's the pages not there yet; the pool, those and the COW
     * pages to copy; t's regions, the cut and the new one; o's, one. */
    if (ofree == 0 || n > MM_TASK_PAGES - ok->nmap - ok->rpages) {
        return MM_E_NOMEM;
    }
    uint64_t mapped = 0;
    uint64_t cow = 0;
    for (uint32_t i = map_from(tk, va); i < tk->nmap && tk->map[i].va < va + n; i++) {
        mapped++;
        cow += !r.shared && m->pg[tk->map[i].page].refs > 1u;
    }
    if (n - mapped > MM_TASK_PAGES - tk->nmap - tk->rpages || n - mapped + cow > m->nfree ||
        !tree_room(m, tk->tree, n - mapped + cow, MM_FOR_ANON)) {
        return MM_E_NOMEM; /* the pages it makes are t's tree's (0028) */
    }
    unsigned need = 1;
    unsigned have = 0;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *q = &tk->reg[i];
        have += q->n == 0 || (va <= q->va && q->va + q->n <= va + n);
        need += q->n != 0 && q->va < va && va + n < q->va + q->n;
    }
    if (need > have) {
        return MM_E_NOMEM;
    }
    /* The regions first: shared in both. */
    (void)regions_cut(tk, va, n);
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        if (tk->reg[i].n == 0) {
            tk->reg[i] = (struct mm_region){.va = va, .n = n, .perms = r.perms, .shared = 1};
            break;
        }
    }
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        if (ok->reg[i].n == 0) {
            ok->reg[i] = (struct mm_region){.va = ova, .n = n, .perms = r.perms, .shared = 1};
            break;
        }
    }
    /* Then t's pages: made if not there (mapped in runs), its own if
     * COW-shared, writable as the region says. */
    struct run run = {0};
    for (uint64_t k = 0; k < n; k++) {
        int64_t mi = map_at(tk, va + k);
        if (mi < 0) {
            int64_t p = page_new(m, tk->tree);
            if (p < 0 || map_add(tk, va + k, (uint32_t)p) != MM_OK) {
                (void)run_flush(m, &run);
                return MM_E_NOMEM; /* (checked above: not reached) */
            }
            if (run_add(m, &run, t, va + k, (uint32_t)p, r.perms) != MM_OK) {
                return MM_E_KERNEL;
            }
        } else if (!r.shared && m->pg[tk->map[mi].page].refs > 1u) {
            if (cow_break(m, t, (uint32_t)mi, r.perms) != MM_OK) {
                (void)run_flush(m, &run);
                return MM_E_KERNEL;
            }
        } else if (m->k.protect(m->k.ctx, tk->slot, va + k, 1, r.perms) != 0) {
            (void)run_flush(m, &run);
            return MM_E_KERNEL;
        }
    }
    if (run_flush(m, &run) != MM_OK) {
        return MM_E_KERNEL;
    }
    /* Then all of them into o too, in runs. */
    for (uint64_t k = 0; k < n; k++) {
        uint32_t p = tk->map[map_at(tk, va + k)].page;
        (void)map_add(ok, ova + k, p);
        m->pg[p].refs++;
        if (run_add(m, &run, o, ova + k, p, r.perms) != MM_OK) {
            return MM_E_KERNEL;
        }
    }
    return run_flush(m, &run); /* o's last run */
}

/* ---- file pages (0033; Phase 6 step 5) ----
 *
 * A file region maps pages of a file through mm's page cache: mm.pg's pages
 * with a file. A page not cached is read in by a helper (PG_READ into a
 * pool page) while the fault waits; a MAP_PRIVATE write copies it (the copy
 * anonymous, its tree's); a MAP_SHARED write first makes it dirty (PG_UNLOCK
 * by a helper, unless the page's PG_READ said MM_PGR_WRITABLE and the
 * mapping's capability carries MM_PAGER_W: then at once; Phase 6 step 7,
 * item 5), and it goes back to the file at a sync, a flush or an
 * eviction (PG_WRITE). The helper rule (0033, as amended 2026-11-24): at
 * most one helper busy on one file, and at most MM_SERVER_HELPERS (3 of the
 * 4) on one server (the endpoint identity of the files' capabilities: Part
 * A), the oldest takeable work first. A page-in whose server faults on
 * another of its own files (ext2fs through its disk image) then goes on, a
 * hung file holds one helper and stalls only its own work, and a hostile
 * server never holds every helper. */

static void answer(struct mm *m, uint32_t token, unsigned kind, uint64_t value)
{
    if (m->pops.answer != NULL) {
        m->pops.answer(m->pops.ctx, token, kind, value);
    }
}

static uint64_t file_pages(const struct mm_file *f)
{
    return f->size / PAGE_BYTES + (f->size % PAGE_BYTES != 0);
}

static int file_ok(const struct mm *m, uint32_t f)
{
    return f < MM_FILES && m->file[f].live;
}

/* The cached page (any state) of file f's page fp, or -1. */
static int64_t cache_find(const struct mm *m, uint32_t f, uint64_t fp)
{
    for (uint32_t p = 0; p < m->npages; p++) {
        if (m->pg[p].file == f + 1u && m->pg[p].fpage == fp) {
            return p;
        }
    }
    return -1;
}

static int in_transit(const struct mm_page *g)
{
    return g->state == MM_PS_LOADING || g->state == MM_PS_WRITING || g->state == MM_PS_FLUSH_WRITING;
}

/* A cached page with no mapper dropped: uncharged, back in the pool. */
static void cache_drop(struct mm *m, uint32_t p)
{
    struct mm_page *g = &m->pg[p];
    page_uncharge(m, p);
    g->file = 0;
    g->fpage = 0;
    g->age = 0;
    g->dirty = 0;
    g->state = MM_PS_CACHED;
    g->wbwant = 0;
    g->wberr = 0;
    g->wok = 0; /* lost with the page: its next PG_READ decides again */
    g->next = m->free;
    m->free = p + 1u;
    m->nfree++;
}

/* The last mapping of cached page p went: kept, unless its server is dead
 * and it is dirty (it can never be written: dropped, the loss counted). */
static void cache_unmapped(struct mm *m, uint32_t p)
{
    struct mm_page *g = &m->pg[p];
    if (m->file[g->file - 1u].dead && g->dirty && g->state == MM_PS_CACHED) {
        m->lost_dirty++;
        cache_drop(m, p);
    }
}

/* A page for the cache: refs 0, charged to tree r (or mm's own); -1 if none
 * is left or r may not take it. Not zeroed: a read fills it. The one page
 * that may be among the last of its tree's ceiling (file_reserve). */
static int64_t cache_take(struct mm *m, uint32_t r, uint32_t f, uint64_t fp)
{
    if (m->free == 0 || (r != MM_TREE_MM && !tree_room(m, r, 1, MM_FOR_FILE))) {
        return -1;
    }
    uint32_t p = m->free - 1u;
    struct mm_page *g = &m->pg[p];
    m->free = g->next;
    g->next = 0;
    g->refs = 0;
    m->nfree--;
    if (r == MM_TREE_MM) {
        g->tree = MM_TREE_MM;
        m->own++;
    } else {
        g->tree = r + 1u;
        m->tree[r].pages++;
    }
    g->file = f + 1u;
    g->fpage = fp;
    g->dirty = 0;
    g->state = MM_PS_LOADING;
    g->wbwant = 0;
    g->wberr = 0;
    return p;
}

/* Every mapping, in every task, of a page marked (mm_page.wbwant's
 * neighbour: mark[] below) taken away, the kernel's first: the scan of the
 * tasks' maps (the owner's choice: no reverse map; its cost is counted in
 * scan_maps and measured by test_mm.c). The pages' references go; the
 * caller decides what becomes of them. */
static uint8_t mark[MM_PAGES];

static void unmap_marked(struct mm *m)
{
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        struct mm_task *tk = &m->task[t];
        if (!tk->live) {
            continue;
        }
        uint32_t j = 0;
        for (uint32_t i = 0; i < tk->nmap; i++) {
            m->scan_maps++;
            uint32_t p = tk->map[i].page;
            if (mark[p]) {
                (void)m->k.unmap(m->k.ctx, tk->slot, tk->map[i].va, 1);
                m->pg[p].refs--;
                continue;
            }
            tk->map[j++] = tk->map[i];
        }
        tk->nmap = j;
    }
}

/* Every mapping of the marked pages given the permissions it takes now
 * (page_perms): after a page goes clean, its MAP_SHARED mappers lose W, so
 * the next write faults and marks it dirty again. */
static void remap_marked(struct mm *m)
{
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        const struct mm_task *tk = &m->task[t];
        for (uint32_t i = 0; tk->live && i < tk->nmap; i++) {
            m->scan_maps++;
            uint32_t p = tk->map[i].page;
            if (!mark[p]) {
                continue;
            }
            const struct mm_region *r = &tk->reg[region_of(tk, tk->map[i].va)];
            if (r->perms != MM_NONE) {
                (void)m->k.protect(m->k.ctx, tk->slot, tk->map[i].va, 1,
                                   page_perms(m, p, r->perms, r->shared));
            }
        }
    }
}

/* Cached page p handed to a write-back: clean from now (a write meanwhile
 * faults: read-only everywhere first), in the helper's hands. */
static void write_start(struct mm *m, uint32_t p, uint8_t state)
{
    struct mm_page *g = &m->pg[p];
    g->wbwant = 0;
    g->wok = 0; /* a write-back cleans it: the next write asks PG_UNLOCK (step 7, item 5) */
    g->state = state; /* (page_perms: no W from here) */
    mark[p] = 1;
    remap_marked(m);
    mark[p] = 0;
    g->dirty = 0; /* last: a restart that finds it dirty writes it again (0029) */
}

/* A PG_EVICTED notice for a helper to send (best effort: dropped, counted,
 * when the ring is full). */
static void note_add(struct mm *m, uint32_t f, uint64_t fp)
{
    for (uint32_t i = 0; i < MM_NOTES; i++) {
        if (m->note[i].file == 0) {
            m->note[i] = (struct mm_note){.file = f + 1u, .page = fp};
            m->own_work = 1; /* a notice to send */
            return;
        }
    }
    m->notes_lost++;
}

/* Whether cached page p may be evicted now; clean: as it is, else written
 * first. Never one in a helper's hands or being flushed, nor one whose last
 * write failed (a sync retries it). A dead server's only once unmapped
 * (kept and served while mapped: the plan's choice 6). */
static int evictable(const struct mm *m, uint32_t p, int clean, uint64_t horizon, uint32_t only)
{
    const struct mm_page *g = &m->pg[p];
    if ((only != 0 && g->tree != only) || g->file == 0 || g->state != MM_PS_CACHED || g->wberr || mark[p] || g->age > horizon) {
        return 0;
    }
    if (m->file[g->file - 1u].dead) {
        return g->refs == 0 && clean;
    }
    return clean ? !g->dirty : g->dirty && !g->wbwant;
}

void mm_evict(struct mm *m)
{
    evict_to(m, m->low);
}

/* Evict until `target` pages are free, as far as clean pages allow; dirty
 * ones marked for write-back for the rest. */
static void evict_to(struct mm *m, uint64_t target)
{
    if (m->nfree < target) {
        evict_n(m, 0, target - m->nfree);
    }
}

/* Evict `want` cached pages, oldest clean first, the rest marked for
 * write-back; of every tree's (only 0) or only those charged to the tree
 * `only` names (its index plus one, as a page's tree). */
static void evict_n(struct mm *m, uint32_t only, uint64_t want)
{
    /* Never the last pages read in: one just read for a fault stays until
     * its thread has used it. */
    uint64_t horizon = m->clock > m->fresh ? m->clock - m->fresh : 0;
    /* The oldest clean pages, unmapped from every mapper in one scan. */
    uint64_t marked = 0;
    while (marked < want) {
        int64_t best = -1;
        for (uint32_t p = 0; p < m->npages; p++) {
            if (evictable(m, p, 1, horizon, only) && (best < 0 || m->pg[p].age < m->pg[best].age)) {
                best = p;
            }
        }
        if (best < 0) {
            break;
        }
        mark[best] = 1;
        marked++;
    }
    if (marked != 0) {
        unmap_marked(m);
        for (uint32_t p = 0; p < m->npages; p++) {
            if (mark[p]) {
                mark[p] = 0;
                uint32_t f = m->pg[p].file - 1u;
                uint64_t fp = m->pg[p].fpage;
                cache_drop(m, p);
                m->evicted++;
                if (!m->file[f].dead) {
                    note_add(m, f, fp);
                }
            }
        }
    }
    /* Still short: the oldest dirty ones written back first (a helper's),
     * evicted once clean. */
    uint64_t pending = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        pending += m->pg[p].file != 0 && (only == 0 || m->pg[p].tree == only) &&
                   (m->pg[p].wbwant || m->pg[p].state == MM_PS_WRITING);
    }
    while (marked + pending < want) {
        int64_t best = -1;
        for (uint32_t p = 0; p < m->npages; p++) {
            if (evictable(m, p, 0, horizon, only) && (best < 0 || m->pg[p].age < m->pg[best].age)) {
                best = p;
            }
        }
        if (best < 0) {
            break;
        }
        m->pg[best].wbwant = 1;
        m->own_work = 1; /* a helper's to take */
        pending++;
    }
}

/* ---- the work queue ---- */

static int queue_add(struct mm *m, const struct mm_work *w)
{
    unsigned threads = 0;
    int at = -1;
    for (uint32_t i = 0; i < MM_WORK; i++) {
        const struct mm_work *o = &m->work[i];
        threads += o->kind == MM_WK_FAULT || o->kind == MM_WK_MAP || o->kind == MM_WK_SYNC;
        if (o->kind == MM_WK_NONE) {
            at = at < 0 ? (int)i : at;
        } else if ((w->kind == MM_WK_PGSYNC || w->kind == MM_WK_PGFLUSH) &&
                   (o->kind == MM_WK_PGSYNC || o->kind == MM_WK_PGFLUSH) && o->file == w->file) {
            return -2; /* one a file */
        }
    }
    int thread = w->kind == MM_WK_FAULT || w->kind == MM_WK_MAP || w->kind == MM_WK_SYNC;
    if (at < 0 || (thread && threads >= MM_FAULTERS)) {
        return -1;
    }
    m->work[at] = *w;
    m->work[at].seq = ++m->seq;
    m->nwork++;
    return at;
}

static void work_free(struct mm *m, uint32_t i)
{
    m->nwork -= m->work[i].kind != MM_WK_NONE;
    memset(&m->work[i], 0, sizeof m->work[i]);
}

/* The file a fault at page va of task t would need: its region's, or -1. */
static int fault_file(const struct mm *m, uint32_t t, uint64_t va)
{
    if (!task_ok(m, t)) {
        return -1;
    }
    int ri = region_of(&m->task[t], va);
    return ri < 0 || m->task[t].reg[ri].file == 0 ? -1 : (int)m->task[t].reg[ri].file - 1;
}

static int work_file(const struct mm *m, const struct mm_work *w)
{
    return w->kind == MM_WK_FAULT ? fault_file(m, w->task, w->va) : (int)w->file;
}

/* Whether the helper rule keeps a call on file f from being made now: a
 * helper busy on f itself, or MM_SERVER_HELPERS busy on f's server. */
static int helper_barred(const struct mm *m, uint32_t f)
{
    unsigned on_server = 0;
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        const struct mm_helper *hp = &m->helper[h];
        if (!hp->busy) {
            continue;
        }
        if (hp->job.file == f) {
            return 1; /* one a file */
        }
        on_server += m->file[hp->job.file].ident == m->file[f].ident;
    }
    return on_server >= MM_SERVER_HELPERS; /* at most 3 of the 4 a server */
}

/* Whether file f is in use: a region maps it, an entry or a helper names
 * it, or the cache holds a page of it. */
static int file_used(const struct mm *m, uint32_t f, int pages)
{
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        for (unsigned i = 0; m->task[t].live && i < MM_REGIONS; i++) {
            if (m->task[t].reg[i].n != 0 && m->task[t].reg[i].file == f + 1u) {
                return 1;
            }
        }
    }
    for (uint32_t i = 0; i < MM_WORK; i++) {
        if (m->work[i].kind != MM_WK_NONE && work_file(m, &m->work[i]) == (int)f) {
            return 1;
        }
    }
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        if (m->helper[h].busy && m->helper[h].job.file == f) {
            return 1;
        }
    }
    for (uint32_t p = 0; pages && p < m->npages; p++) {
        if (m->pg[p].file == f + 1u) {
            return 1;
        }
    }
    return 0;
}

/* The capability every call on file f after its PG_HELLO is made on: the
 * private one PG_HELLO's reply brought (0033's amendment of 2026-11-29:
 * the server answers page requests on no other). */
static uint32_t pager_slot(const struct mm *m, uint32_t f)
{
    return m->file[f].pslot;
}

/* File f's record gone: its capabilities deleted. */
static void file_release(struct mm *m, uint32_t f)
{
    for (uint32_t i = 0; i < MM_NOTES; i++) {
        if (m->note[i].file == f + 1u) {
            m->note[i] = (struct mm_note){0};
        }
    }
    (void)m->k.del(m->k.ctx, m->file[f].slot);
    if (m->file[f].mmcap != 0) {
        (void)m->k.del(m->k.ctx, m->file[f].mmcap);
    }
    if (m->file[f].pslot != 0) {
        (void)m->k.del(m->k.ctx, m->file[f].pslot);
    }
    memset(&m->file[f], 0, sizeof m->file[f]);
}

/* Files nothing needs any more (dead, or never answered PG_HELLO) let go. A
 * live one stays, its pages cached for the next mapper, until its record is
 * wanted (mm_map_file). */
static void files_tidy(struct mm *m)
{
    for (uint32_t f = 0; f < MM_FILES; f++) {
        if (!m->file[f].live || !(m->file[f].dead || !m->file[f].ready) || file_used(m, f, 0)) {
            continue;
        }
        /* No region maps it: its pages have no mapper, and a dead server's
         * are never wanted again (a dirty one's loss counted). */
        int held = 0;
        for (uint32_t p = 0; p < m->npages; p++) {
            if (m->pg[p].file == f + 1u) {
                if (in_transit(&m->pg[p])) {
                    held = 1;
                } else {
                    m->lost_dirty += m->pg[p].dirty;
                    cache_drop(m, p);
                }
            }
        }
        if (!held) {
            file_release(m, f);
        }
    }
}

/* ---- faults ---- */

enum { FC_RESUME = 1, FC_PASS, FC_READ, FC_UNLOCK, FC_WAIT };

/* A fault on file region r (index ri) of task t at page va: served from
 * the cache, passed (*code), or work for a helper: read the page (file *f,
 * page *fp) or unlock page *p; or wait (the page is in a helper's hands). */
static int file_fault(struct mm *m, uint32_t t, int ri, uint64_t va, unsigned access, uint64_t *code,
                      uint32_t *f, uint64_t *fp, uint32_t *pp)
{
    struct mm_task *tk = &m->task[t];
    const struct mm_region *r = &tk->reg[ri];
    *f = r->file - 1u;
    *fp = r->foff + (va - r->va);
    const struct mm_file *fl = &m->file[*f];
    int write = (access & MM_ACCESS_WRITE) != 0;
    int64_t mi = map_at(tk, va);
    if (mi < 0) {
        if (*fp >= file_pages(fl)) {
            *code = MM_BUS_ADRERR; /* past the file's end */
            return FC_PASS;
        }
        int64_t c = cache_find(m, *f, *fp);
        if (c < 0) {
            if (fl->dead) {
                *code = MM_BUS_OBJERR;
                return FC_PASS;
            }
            return FC_READ;
        }
        const struct mm_page *g = &m->pg[c];
        if (g->state != MM_PS_CACHED && g->state != MM_PS_WRITING) {
            return FC_WAIT; /* read in or flushed by a helper now */
        }
        if (map_add(tk, va, (uint32_t)c) != MM_OK) {
            *code = MM_BUS_ADRERR;
            return FC_PASS;
        }
        m->pg[c].refs++;
        int e = task_map(m, t, m->frame[g->frame].slot, g->off, 1, va,
                         page_perms(m, (uint32_t)c, r->perms, r->shared));
        if (e != 0 && e != MM_KE_OCCUPIED) {
            int64_t i = map_at(tk, va);
            memmove(&tk->map[i], &tk->map[i + 1], (tk->nmap - (uint32_t)i - 1u) * sizeof tk->map[0]);
            tk->nmap--;
            page_unref(m, (uint32_t)c);
            *code = MM_BUS_ADRERR;
            return FC_PASS;
        }
        /* The newest now, as a page just read in: the eviction pass this
         * fault ends with (mm_fault_at) can't take it before its thread
         * has used it (MM_FRESH; found by the exit's 10 000 seeds,
         * 2026-12-02: the page evicted, the thread faulting again). */
        m->pg[c].age = ++m->clock;
        if (!write) {
            return FC_RESUME;
        }
        mi = map_at(tk, va);
    } else if ((access & MM_ACCESS_PRESENT) == 0) {
        uint32_t p = tk->map[mi].page;
        int e = task_map(m, t, m->frame[m->pg[p].frame].slot, m->pg[p].off, 1, va,
                         page_perms(m, p, r->perms, r->shared));
        if (e != 0 && e != MM_KE_OCCUPIED) {
            *code = MM_BUS_ADRERR;
            return FC_PASS;
        }
        if (!write || (page_perms(m, p, r->perms, r->shared) & MM_W) != 0) {
            return FC_RESUME;
        }
    } else if (!write) {
        return FC_RESUME; /* another thread's fault got there first */
    }
    /* A write to a page that is there, not writable. */
    uint32_t p = tk->map[mi].page;
    const struct mm_page *g = &m->pg[p];
    if (g->file == 0) {
        /* A private copy (anonymous): as anonymous memory's. */
        if (g->refs > 1u) {
            return cow_break(m, t, (uint32_t)mi, r->perms) == MM_OK ? FC_RESUME
                                                                    : (*code = MM_BUS_ADRERR, FC_PASS);
        }
        return m->k.protect(m->k.ctx, tk->slot, va, 1, r->perms) == 0 ? FC_RESUME
                                                                      : (*code = MM_BUS_ADRERR, FC_PASS);
    }
    if (!r->shared) {
        /* MAP_PRIVATE: copied; the copy is anonymous, its tree's. */
        return cow_break(m, t, (uint32_t)mi, r->perms) == MM_OK ? FC_RESUME
                                                                : (*code = MM_BUS_ADRERR, FC_PASS);
    }
    if (g->dirty && g->state == MM_PS_CACHED) {
        return m->k.protect(m->k.ctx, tk->slot, va, 1, r->perms) == 0 ? FC_RESUME
                                                                      : (*code = MM_BUS_ADRERR, FC_PASS);
    }
    if (fl->dead) {
        *code = MM_BUS_OBJERR; /* no PG_UNLOCK to be had */
        return FC_PASS;
    }
    if (g->state != MM_PS_CACHED) {
        return FC_WAIT; /* being written back */
    }
    if (g->wok && r->fwrite) {
        /* Its PG_READ said MM_PGR_WRITABLE (libpager's write_lock false) and
         * this mapping's capability carries MM_PAGER_W: no PG_UNLOCK. */
        m->pg[p].dirty = 1; /* writable at once: dirty from now (as after a PG_UNLOCK) */
        m->pg[p].wberr = 0;
        return m->k.protect(m->k.ctx, tk->slot, va, 1, r->perms) == 0 ? FC_RESUME
                                                                      : (*code = MM_BUS_ADRERR, FC_PASS);
    }
    *pp = p;
    return FC_UNLOCK;
}

static int fault_core(struct mm *m, uint32_t t, uint64_t va, unsigned access, uint64_t *code,
                      uint32_t *f, uint64_t *fp, uint32_t *pp)
{
    if (!task_ok(m, t)) {
        *code = MM_SEGV_MAPERR;
        return FC_PASS;
    }
    unsigned why = mm_fault_refusal(m, t, va, access);
    if (why != 0) {
        *code = why == MM_REFUSE_MAPERR ? MM_SEGV_MAPERR : MM_SEGV_ACCERR;
        return FC_PASS;
    }
    int ri = region_of(&m->task[t], va);
    const struct mm_region *r = &m->task[t].reg[ri];
    if (r->file == 0) {
        if (anon_fault(m, t, r, va, access)) {
            return FC_RESUME;
        }
        *code = MM_BUS_ADRERR; /* no page to be had */
        return FC_PASS;
    }
    return file_fault(m, t, ri, va, access, code, f, fp, pp);
}

/* fault_core, where a table run its tree's ceiling alone refused
 * (grow_tables) failed it, tried again after the tree's own clean cached
 * pages gave way to the run, as to a page (evict_for; the owner,
 * 2026-12-16). Here, not in grow_tables: a map is made inside walks of the
 * maps, which eviction's scan changes, while a failed try has undone what
 * it did. The page the fault wants is made the newest first, as one just
 * read in, so it isn't the one evicted (MM_FRESH). Twice at most: a read's
 * pages around (MM_AROUND) may take some of the room the first made. */
static int fault_tables(struct mm *m, uint32_t t, uint64_t va, unsigned access, uint64_t *code,
                        uint32_t *f, uint64_t *fp, uint32_t *pp)
{
    m->tables_short = 0;
    int r = fault_core(m, t, va, access, code, f, fp, pp);
    for (unsigned i = 0; i < 2u && r == FC_PASS && m->tables_short != 0; i++) {
        const struct mm_task *tk = &m->task[t];
        const struct mm_tree *g = &m->tree[tk->tree];
        int64_t mi = map_at(tk, va);
        int64_t p = mi >= 0 ? (int64_t)tk->map[mi].page
                    : fault_file(m, t, va) >= 0 ? cache_find(m, *f, *fp) : -1;
        if (p >= 0 && m->pg[p].file != 0) {
            m->pg[p].age = ++m->clock;
        }
        uint64_t pages = g->pages;
        evict_n(m, tk->tree + 1u, m->tables_short);
        if (g->pages == pages) {
            break; /* none of its own to give way */
        }
        m->tables_short = 0;
        *code = 0;
        r = fault_core(m, t, va, access, code, f, fp, pp);
    }
    return r;
}

/* Room made (evict_for) for the page a fault at va of task t would charge
 * its tree, of that page's kind, and none where it would charge nothing (a
 * page mm has, to be mapped again or made writable). A cached page of a
 * file where the fault reads one in: it may be among the ceiling's last
 * pages. An anonymous one for a demand-zero page and for a copy. A write to
 * a private page of a file needs both, one after the other: the cached
 * page first, if mm doesn't have it, and the copy when the fault is served
 * again with it (work_step). */
static void fault_room(struct mm *m, uint32_t t, uint64_t va, unsigned access)
{
    if (!task_ok(m, t)) {
        return;
    }
    const struct mm_task *tk = &m->task[t];
    /* Nearly every fault: the tree has room for an anonymous page, so for
     * a file's too (its line is the higher, the pool's rule the same):
     * nothing would give way whatever this fault charges, and its page need
     * not be looked for here and again in fault_tables (cache_find walks the
     * pool: a first touch of a cached page took half as long again with
     * the two, filesbench, 2026-12-23). */
    if (!evict_wanted(m, tk->tree, 1, MM_FOR_ANON)) {
        return;
    }
    if (mm_fault_refusal(m, t, va, access) != 0) {
        return;
    }
    const struct mm_region *r = &tk->reg[region_of(tk, va)];
    int write = (access & MM_ACCESS_WRITE) != 0;
    int64_t mi = map_at(tk, va);
    int64_t p = mi >= 0 ? (int64_t)tk->map[mi].page
                : r->file != 0 ? cache_find(m, r->file - 1u, r->foff + (va - r->va)) : -1;
    int kind;
    if (p < 0) {
        kind = r->file != 0 ? MM_FOR_FILE : MM_FOR_ANON; /* read in, or made */
    } else if (write && !r->shared && (m->pg[p].file != 0 || m->pg[p].refs > 1u)) {
        kind = MM_FOR_ANON; /* copied (cow_break) */
        if (m->pg[p].file != 0 && m->pg[p].state == MM_PS_CACHED) {
            m->pg[p].age = ++m->clock; /* the newest: not the one that gives way to its own
                                        * copy (MM_FRESH; as fault_tables) */
        }
    } else {
        return; /* it charges nothing: no page gives way */
    }
    evict_for(m, tk->tree, 1, kind);
}

int mm_fault_at(struct mm *m, uint32_t t, uint64_t va, unsigned access, uint32_t token,
                uint64_t *code)
{
    uint32_t f = 0;
    uint64_t fp = 0;
    uint32_t p = 0;
    *code = 0;
    fault_room(m, t, va, access); /* (a page it may have, not one the cache holds) */
    int r = fault_tables(m, t, va, access, code, &f, &fp, &p);
    if (r == FC_READ || r == FC_UNLOCK || r == FC_WAIT) {
        struct mm_work w = {.kind = MM_WK_FAULT, .task = t, .va = va, .access = access, .token = token};
        if (queue_add(m, &w) < 0) {
            *code = MM_BUS_ADRERR; /* more waiting than threads: not reached */
            r = FC_PASS;
        } else {
            r = FC_WAIT;
        }
    }
    mm_evict(m);
    return r == FC_RESUME ? MM_FAULT_RESUME : r == FC_PASS ? MM_FAULT_PASS : MM_FAULT_WAIT;
}

int mm_fault(struct mm *m, uint32_t t, uint64_t va, unsigned access)
{
    uint64_t code;
    return mm_fault_at(m, t, va, access, 0, &code) == MM_FAULT_RESUME;
}

/* ---- requests ---- */

/* A file region [va, va + n) for task t, checked as map_anon checks. */
static int file_region_add(struct mm *m, uint32_t t, uint64_t va, uint64_t n, unsigned perms,
                           uint32_t f, uint64_t foff, int fwrite)
{
    struct mm_task *tk = &m->task[t];
    int free_at = -1;
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        const struct mm_region *r = &tk->reg[i];
        if (r->n == 0) {
            free_at = free_at < 0 ? (int)i : free_at;
        } else if (va < r->va + r->n && r->va < va + n) {
            return MM_E_STATE;
        }
    }
    if (meets_kreg(m, t, va, n)) {
        return MM_E_STATE;
    }
    if (free_at < 0) {
        return MM_E_NOMEM;
    }
    tk->reg[free_at] = (struct mm_region){.va = va,
                                          .n = n,
                                          .foff = foff,
                                          .perms = perms & (MM_W | MM_X),
                                          .file = (uint16_t)(f + 1u),
                                          .shared = (perms & MM_SHARED) != 0,
                                          .fwrite = (uint8_t)(fwrite != 0)};
    return MM_OK;
}

/* A file's record to reuse: a live one no region, entry or helper needs,
 * no page of it dirty or in a helper's hands; its clean pages dropped. */
static int file_reclaim(struct mm *m)
{
    for (uint32_t f = 0; f < MM_FILES; f++) {
        if (!m->file[f].live || file_used(m, f, 0)) {
            continue;
        }
        int busy = 0;
        for (uint32_t p = 0; p < m->npages; p++) {
            busy |= m->pg[p].file == f + 1u && (m->pg[p].dirty || m->pg[p].state != MM_PS_CACHED);
        }
        if (busy) {
            continue;
        }
        for (uint32_t p = 0; p < m->npages; p++) {
            if (m->pg[p].file == f + 1u) {
                cache_drop(m, p); /* no region: no mapper */
            }
        }
        file_release(m, f);
        return (int)f;
    }
    return -1;
}

int mm_map_file(struct mm *m, uint32_t t, uint64_t va, uint64_t n, uint64_t fpage, unsigned perms,
                int fwrite, uint32_t slot, uint64_t ident, uint64_t badge, uint32_t token)
{
    int e = MM_OK;
    unsigned p = perms & ~MM_SHARED;
    if (!task_ok(m, t)) {
        e = MM_E_STATE;
    } else if (bad_range(va, n) || fpage > UINT64_MAX - n || (p & ~(MM_W | MM_X)) != 0 ||
               p == (MM_W | MM_X) || ((perms & MM_SHARED) != 0 && (p & MM_W) != 0 && !fwrite)) {
        e = MM_E_RANGE;
    } else {
        const struct mm_task *tk = &m->task[t];
        int room = 0;
        for (unsigned i = 0; i < MM_REGIONS; i++) {
            const struct mm_region *r = &tk->reg[i];
            room |= r->n == 0;
            if (r->n != 0 && va < r->va + r->n && r->va < va + n) {
                e = MM_E_STATE;
            }
        }
        e = e == MM_OK && meets_kreg(m, t, va, n) ? MM_E_STATE : e;
        e = e == MM_OK && !room ? MM_E_NOMEM : e;
    }
    if (e != MM_OK) {
        (void)m->k.del(m->k.ctx, slot);
        return e;
    }
    /* One record a file: the same endpoint and badge are the same file. */
    int f = -1;
    for (uint32_t i = 0; i < MM_FILES; i++) {
        if (m->file[i].live && m->file[i].ident == ident && m->file[i].badge == badge) {
            f = (int)i;
        }
    }
    for (uint32_t i = 0; f < 0 && i < MM_FILES; i++) {
        if (m->file[i].live && m->file[i].ident == ident && m->file[i].dead) {
            (void)m->k.del(m->k.ctx, slot);
            return MM_E_PAGER; /* its server is known dead */
        }
    }
    if (f >= 0) {
        (void)m->k.del(m->k.ctx, slot); /* the duplicate */
        if (m->file[f].dead) {
            return MM_E_PAGER;
        }
        if (m->file[f].ready) {
            return file_region_add(m, t, va, n, perms, (uint32_t)f, fpage, fwrite);
        }
    } else {
        for (uint32_t i = 0; i < MM_FILES && f < 0; i++) {
            f = m->file[i].live ? -1 : (int)i;
        }
        f = f < 0 ? file_reclaim(m) : f;
        if (f < 0) {
            (void)m->k.del(m->k.ctx, slot);
            return MM_E_NOMEM;
        }
        m->file[f] = (struct mm_file){.live = 1, .slot = slot, .ident = ident, .badge = badge};
    }
    struct mm_work w = {.kind = MM_WK_MAP,
                        .file = (uint32_t)f,
                        .task = t,
                        .va = va,
                        .access = perms,
                        .page = fpage,
                        .n = n,
                        .fwrite = (uint8_t)(fwrite != 0),
                        .token = token};
    if (queue_add(m, &w) < 0) {
        files_tidy(m);
        return MM_E_NOMEM;
    }
    return MM_PENDING;
}

/* ---- children not yet confirmed, and builders (Phase 7 step 7) ---- */

_Static_assert(MM_MAX_TASKS <= 256u, "a builder's badge names a task's index in 8 bits");

uint64_t mm_id(const struct mm *m, uint32_t t)
{
    return MM_ID(t, m->gen[t]);
}

void mm_child_begin(struct mm *m, uint32_t parent, uint32_t c, int empty)
{
    m->child[c] = (struct mm_child){.parent = mm_id(m, parent),
                                    .build = empty ? MM_BUILD_OPEN : MM_BUILD_NONE};
    /* A new program's task starts with one run of tables more than its
     * first (Phase 7 step 9). mm lends a run when a map of its own finds
     * the task's tables spent (grow_tables); the maps a program makes
     * itself, of its regions' extents (0030: glibc's break, its windows),
     * are the kernel's and the task's alone, and nothing grows the tables
     * for them. A program the root's loader starts has 32 pages for them
     * (LD_TABLE_PAGES) and a clone's child has what its parent's layout
     * made mm lend; an exec's new task had its first 16 alone, and whether
     * its start could map the break's first extent hung on how many of
     * them its image and stack had left: the exit program's could not (18
     * needed), and glibc's start has no other memory to turn to. Charged
     * and given back as any run; where none can be lent the task starts
     * with its first run, as before. */
    if (empty) {
        (void)grow_tables(m, c); /* (tables_short: set anew by each fault that reads it) */
    }
}

/* Child c's build over: nothing opens it again. */
static void build_end(struct mm *m, uint32_t c)
{
    if (m->child[c].build != MM_BUILD_NONE) {
        m->child[c].build = MM_BUILD_DONE;
    }
}

/* CLONE_DONE's and BUILDER_DONE's checks, and the build's end. */
static int build_done(struct mm *m, uint32_t c, uint64_t how, uint64_t *entry, uint64_t *sp)
{
    struct mm_child *ch = &m->child[c];
    if (how == MM_CLONE_KEEP && ch->build == MM_BUILD_OPEN) {
        return MM_E_STATE; /* not built yet */
    }
    *entry = how == MM_CLONE_KEEP ? ch->entry : 0;
    *sp = how == MM_CLONE_KEEP ? ch->sp : 0;
    build_end(m, c);
    return MM_OK;
}

int mm_child_done(struct mm *m, uint32_t t, uint64_t cid, uint64_t how, uint32_t *c, uint64_t *entry,
                  uint64_t *sp)
{
    uint32_t i = MM_ID_TASK(cid);
    if (how != MM_CLONE_KEEP && how != MM_CLONE_CANCEL) {
        return MM_E_RANGE;
    }
    if (!task_ok(m, t) || !task_ok(m, i) || m->gen[i] != MM_ID_GEN(cid) ||
        m->child[i].parent != mm_id(m, t)) {
        return MM_E_STATE; /* not this task's child, gone, or confirmed already */
    }
    int e = build_done(m, i, how, entry, sp);
    if (e == MM_OK) {
        m->child[i].parent = 0;
        *c = i;
    }
    return e;
}

uint32_t mm_orphan(struct mm *m, uint64_t parent)
{
    for (uint32_t c = 0; c < MM_MAX_TASKS; c++) {
        if (m->task[c].live && m->child[c].parent == parent) {
            m->child[c].parent = 0;
            build_end(m, c); /* before its own end is heard of */
            return c;
        }
    }
    return MM_MAX_TASKS;
}

int mm_builder_open(struct mm *m, uint32_t t)
{
    if (!task_ok(m, t) || m->child[t].parent != 0 || m->child[t].build != MM_BUILD_NONE ||
        m->task[t].nmap != 0) {
        return MM_E_STATE;
    }
    for (unsigned i = 0; i < MM_REGIONS; i++) {
        if (m->task[t].reg[i].n != 0) {
            return MM_E_STATE; /* not empty */
        }
    }
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        if (m->kreg[i].live && !m->kreg[i].lost && m->kreg[i].task == t) {
            return MM_E_STATE;
        }
    }
    m->child[t].build = MM_BUILD_OPEN;
    return MM_OK;
}

int mm_builder_done(struct mm *m, uint32_t t, uint64_t how, uint64_t *entry, uint64_t *sp)
{
    if (how != MM_CLONE_KEEP && how != MM_CLONE_CANCEL) {
        return MM_E_RANGE;
    }
    if (!task_ok(m, t) || m->child[t].parent != 0 ||
        (m->child[t].build != MM_BUILD_OPEN && m->child[t].build != MM_BUILD_BUILT)) {
        return MM_E_STATE;
    }
    int e = build_done(m, t, how, entry, sp);
    if (e != MM_OK || how == MM_CLONE_KEEP) {
        return e;
    }
    /* The task stays, so a mapping still waiting for its pager would be made
     * after the build's end: refused now. */
    for (uint32_t i = 0; i < MM_WORK; i++) {
        struct mm_work *w = &m->work[i];
        if (w->kind == MM_WK_MAP && w->task == t && !w->gone) {
            answer(m, w->token, MM_ANS_RESULT, MM_E_STATE);
            if (w->busy) {
                w->gone = 1;
            } else {
                work_free(m, i);
            }
        }
    }
    files_tidy(m);
    return MM_OK;
}

uint64_t mm_builder_badge(const struct mm *m, uint32_t t)
{
    return MM_BUILDER_BADGE(t, m->gen[t]);
}

int mm_builder_of(const struct mm *m, uint64_t badge, uint32_t *t)
{
    uint32_t i = MM_BUILDER_TASK(badge);
    if (!MM_IS_BUILDER_BADGE(badge) || !task_ok(m, i) || m->gen[i] != MM_BUILDER_GEN(badge) ||
        m->child[i].build != MM_BUILD_OPEN) {
        return MM_E_STATE;
    }
    *t = i;
    return MM_OK;
}

/* A page with the bytes at src, mapped at va of task t with perms: all of
 * it or nothing. */
static int page_put(struct mm *m, uint32_t t, uint64_t va, unsigned perms, const void *src)
{
    struct mm_task *tk = &m->task[t];
    int64_t p = page_new(m, tk->tree);
    if (p < 0) {
        return MM_E_NOMEM;
    }
    if (map_add(tk, va, (uint32_t)p) != MM_OK) {
        page_unref(m, (uint32_t)p);
        return MM_E_NOMEM;
    }
    memcpy(bytes(m, (uint32_t)p), src, PAGE_BYTES);
    const struct mm_page *g = &m->pg[p];
    int e = task_map(m, t, m->frame[g->frame].slot, g->off, 1, va, perms);
    if (e != 0) {
        struct run one = {.t = t, .p = (uint32_t)p, .va = va, .n = 1, .perms = perms};
        run_undo(m, &one);
        return kerr(e);
    }
    return MM_OK;
}

int mm_build_page(struct mm *m, uint32_t t, uint64_t va, unsigned perms, const void *src)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    if (bad_range(va, 1) || bad_perms(perms) || perms == MM_NONE) {
        return MM_E_RANGE;
    }
    struct mm_task *tk = &m->task[t];
    int ri = region_of(tk, va);
    int made = ri < 0;
    if (made) {
        int e = mm_map_anon(m, t, va, 1, perms);
        if (e != MM_OK) {
            return e;
        }
        ri = region_of(tk, va);
    } else if (tk->reg[ri].file != 0 || tk->reg[ri].perms != perms || map_at(tk, va) >= 0) {
        return MM_E_STATE; /* not anonymous memory like it, or a page there (a shared
                            * region has every one of its pages) */
    }
    /* Room made as for a fault (mm_fault_at, fault_tables). */
    evict_for(m, tk->tree, 1, MM_FOR_ANON); /* a page's */
    m->tables_short = 0;
    int e = page_put(m, t, va, perms, src);
    if (e != MM_OK && m->tables_short != 0) {
        evict_n(m, tk->tree + 1u, m->tables_short); /* the page's tables */
        e = page_put(m, t, va, perms, src);
    }
    if (e != MM_OK && made) {
        tk->reg[ri] = (struct mm_region){0};
    }
    mm_evict(m);
    return e;
}

int mm_built(struct mm *m, uint32_t t, uint64_t entry, uint64_t sp)
{
    if (!task_ok(m, t) || m->child[t].build != MM_BUILD_OPEN) {
        return MM_E_STATE;
    }
    for (uint32_t i = 0; i < MM_WORK; i++) {
        if (m->work[i].kind == MM_WK_MAP && m->work[i].task == t && !m->work[i].gone) {
            return MM_E_STATE; /* a mapping still waits for its pager */
        }
    }
    const struct mm_task *tk = &m->task[t];
    int x = region_of(tk, entry / PAGE_BYTES);
    int s = sp == 0 ? -1 : region_of(tk, (sp - 1u) / PAGE_BYTES);
    if (x < 0 || (tk->reg[x].perms & MM_X) == 0 || s < 0 || (tk->reg[s].perms & MM_W) == 0) {
        return MM_E_RANGE;
    }
    m->child[t].build = MM_BUILD_BUILT;
    m->child[t].entry = entry;
    m->child[t].sp = sp;
    return MM_OK;
}

/* Whether file f has a page in [page, page + n) dirty or on its way to the
 * file (in a helper's hands, or being flushed). */
static int range_dirty(const struct mm *m, uint32_t f, uint64_t page, uint64_t n)
{
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        if (g->file == f + 1u && g->fpage >= page && g->fpage - page < n &&
            (g->dirty || g->state != MM_PS_CACHED)) {
            return 1;
        }
    }
    return 0;
}

int mm_sync(struct mm *m, uint32_t t, uint64_t va, uint64_t n, uint32_t token)
{
    if (!task_ok(m, t)) {
        return MM_E_STATE;
    }
    if (bad_range(va, n)) {
        return MM_E_RANGE;
    }
    const struct mm_task *tk = &m->task[t];
    int ri = region_of(tk, va);
    if (ri < 0 || va + n > tk->reg[ri].va + tk->reg[ri].n) {
        return MM_E_STATE; /* within one region */
    }
    const struct mm_region *r = &tk->reg[ri];
    if (r->file == 0 || !r->shared) {
        return MM_OK; /* nothing of it reaches a file */
    }
    uint32_t f = r->file - 1u;
    if (m->file[f].dead) {
        return MM_E_PAGER;
    }
    uint64_t fp = r->foff + (va - r->va);
    if (!range_dirty(m, f, fp, n)) {
        return MM_OK;
    }
    struct mm_work w = {.kind = MM_WK_SYNC, .file = f, .task = t, .page = fp, .n = n, .token = token};
    return queue_add(m, &w) < 0 ? MM_E_NOMEM : MM_PENDING;
}

static int pg_file_ok(const struct mm *m, uint32_t f)
{
    return file_ok(m, f) && m->file[f].ready && !m->file[f].dead;
}

int mm_pg_sync(struct mm *m, uint32_t f, uint64_t page, uint64_t n, uint32_t token)
{
    if (!pg_file_ok(m, f)) {
        return MM_E_STATE;
    }
    if (n == 0 || page > UINT64_MAX - n) {
        return MM_E_RANGE;
    }
    if (!range_dirty(m, f, page, n)) {
        return MM_OK;
    }
    struct mm_work w = {.kind = MM_WK_PGSYNC, .file = f, .page = page, .n = n, .token = token};
    int i = queue_add(m, &w);
    return i == -2 ? MM_E_STATE : i < 0 ? MM_E_NOMEM : MM_PENDING;
}

int mm_pg_flush(struct mm *m, uint32_t f, uint64_t page, uint64_t n, int ret, uint32_t token)
{
    if (!pg_file_ok(m, f)) {
        return MM_E_STATE;
    }
    if (n == 0 || page > UINT64_MAX - n) {
        return MM_E_RANGE;
    }
    for (uint32_t i = 0; i < MM_WORK; i++) {
        if ((m->work[i].kind == MM_WK_PGSYNC || m->work[i].kind == MM_WK_PGFLUSH) && m->work[i].file == f) {
            return MM_E_STATE; /* one a file */
        }
    }
    /* The range's cached pages unmapped from every mapper now (no write can
     * reach them after), clean ones dropped; dirty ones wait for a helper
     * (or are dropped, for pager_flush). One being read in is the file's
     * own: left. */
    int any = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        if (g->file == f + 1u && g->fpage >= page && g->fpage - page < n &&
            (g->state == MM_PS_CACHED || g->state == MM_PS_WRITING)) {
            mark[p] = 1;
            any = 1;
        }
    }
    if (any) {
        unmap_marked(m);
    }
    int left = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        if (!mark[p]) {
            continue;
        }
        mark[p] = 0;
        struct mm_page *g = &m->pg[p];
        if (g->state == MM_PS_WRITING) {
            g->state = MM_PS_FLUSH_WRITING;
            left = 1;
        } else if (g->dirty && !ret) {
            g->state = MM_PS_FLUSHING;
            left = 1;
        } else {
            cache_drop(m, p);
        }
    }
    if (!left) {
        return MM_OK;
    }
    struct mm_work w = {.kind = MM_WK_PGFLUSH, .file = f, .page = page, .n = n, .ret = (uint8_t)(ret != 0),
                        .token = token};
    return queue_add(m, &w) < 0 ? MM_E_NOMEM : MM_PENDING;
}

int mm_pg_size(struct mm *m, uint32_t f, uint64_t bytes)
{
    if (!pg_file_ok(m, f)) {
        return MM_E_STATE;
    }
    m->file[f].size = bytes;
    uint64_t end = file_pages(&m->file[f]);
    /* Every mapping past the end goes (the cache's pages and private
     * copies: as a truncation unmaps them), then the cache's pages. */
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        struct mm_task *tk = &m->task[t];
        for (unsigned i = 0; tk->live && i < MM_REGIONS; i++) {
            const struct mm_region *r = &tk->reg[i];
            if (r->n == 0 || r->file != f + 1u || r->foff + r->n <= end) {
                continue;
            }
            uint64_t lo = r->foff >= end ? r->va : r->va + (end - r->foff);
            (void)unmap_pages(m, tk, lo, r->va + r->n - lo);
        }
    }
    /* A task that has ended but isn't collected yet (a fork's child or
     * parent, say): the kernel refuses to unmap from its space, which is
     * gone, so its records of the cache's pages are left above, and would
     * keep the pages, to be served if the file grows again. They go here,
     * as at a flush or an eviction. */
    int any = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        if (g->file == f + 1u && g->fpage >= end && g->refs != 0) {
            mark[p] = 1;
            any = 1;
        }
    }
    if (any) {
        unmap_marked(m);
        memset(mark, 0, sizeof mark);
    }
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        if (g->file == f + 1u && g->fpage >= end && g->refs == 0 &&
            (g->state == MM_PS_CACHED || g->state == MM_PS_FLUSHING)) {
            cache_drop(m, p); /* (in a helper's hands: at its end) */
        }
    }
    return MM_OK;
}

static void work_settle(struct mm *m, uint32_t i);

void mm_server_gone(struct mm *m, uint64_t ident)
{
    for (uint32_t f = 0; f < MM_FILES; f++) {
        if (m->file[f].live && m->file[f].ident == ident) {
            m->file[f].dead = 1;
        }
    }
    /* Dirty pages no mapper has can never be written: dropped, counted. */
    for (uint32_t p = 0; p < m->npages; p++) {
        struct mm_page *g = &m->pg[p];
        if (g->file == 0 || !m->file[g->file - 1u].dead || in_transit(g)) {
            continue;
        }
        g->wbwant = 0;
        if (g->state == MM_PS_FLUSHING || (g->refs == 0 && g->dirty)) {
            m->lost_dirty += g->dirty;
            cache_drop(m, p);
        }
    }
    /* What waits on it, answered now (no call is needed or possible). */
    for (uint32_t i = 0; i < MM_WORK; i++) {
        int f = m->work[i].kind != MM_WK_NONE && !m->work[i].busy ? work_file(m, &m->work[i]) : -1;
        if (f >= 0 && m->file[f].dead) {
            work_settle(m, i);
        }
    }
    files_tidy(m);
}

/* ---- helpers ---- */

/* Entry i's next step for helper h (MM_HELPERS: none may be given: only
 * what needs no call is done): 1, a call handed out in *job; 0, the entry
 * finished (answered, freed); 2, it waits (a page in another's hands). */
static int work_step(struct mm *m, uint32_t i, unsigned h, struct mm_job *job)
{
    struct mm_work *w = &m->work[i];
    struct mm_helper *hp = h < MM_HELPERS ? &m->helper[h] : NULL;
    switch (w->kind) {
    case MM_WK_FAULT: {
        uint64_t code = 0;
        uint32_t f = 0;
        uint64_t fp = 0;
        uint32_t p = 0;
        /* Room for what it charges now, as when it came (mm_fault_at):
         * others' faults may have taken what was made then, and a write to
         * a private page of a file, its page read in, now wants its copy. */
        fault_room(m, w->task, w->va, w->access);
        int r = fault_tables(m, w->task, w->va, w->access, &code, &f, &fp, &p);
        if (r == FC_RESUME || r == FC_PASS) {
            answer(m, w->token, r == FC_RESUME ? MM_ANS_RESUME : MM_ANS_PASS, code);
            work_free(m, i);
            return 0;
        }
        if (r == FC_WAIT || hp == NULL) {
            return 2;
        }
        if (r == FC_READ) {
            int64_t q = cache_take(m, m->task[w->task].tree, f, fp);
            if (q < 0) {
                mm_evict(m);
                q = cache_take(m, m->task[w->task].tree, f, fp);
            }
            if (q < 0) {
                answer(m, w->token, MM_ANS_PASS, MM_BUS_ADRERR); /* no page to be had */
                work_free(m, i);
                return 0;
            }
            p = (uint32_t)q;
            *job = (struct mm_job){.op = MM_PG_READ, .file = f, .slot = pager_slot(m, f), .page = fp,
                                   .buf = bytes(m, p)};
        } else {
            *job = (struct mm_job){.op = MM_PG_UNLOCK, .file = f, .slot = pager_slot(m, f),
                                   .page = m->pg[p].fpage};
        }
        *hp = (struct mm_helper){.busy = 1, .work = i + 1u, .job = *job, .pg = p + 1u};
        w->busy = (uint8_t)(h + 1u);
        return 1;
    }
    case MM_WK_MAP: {
        struct mm_file *fl = &m->file[w->file];
        if (fl->dead || (fl->ready && !task_ok(m, w->task))) {
            answer(m, w->token, MM_ANS_RESULT, fl->dead ? MM_E_PAGER : MM_E_STATE);
            work_free(m, i);
            files_tidy(m);
            return 0;
        }
        if (fl->ready) {
            int e = file_region_add(m, w->task, w->va, w->n, w->access, w->file, w->page, w->fwrite);
            answer(m, w->token, MM_ANS_RESULT, (uint64_t)e);
            work_free(m, i);
            return 0;
        }
        if (hp == NULL) {
            return 2;
        }
        *job = (struct mm_job){.op = MM_PG_HELLO, .file = w->file, .slot = fl->slot, .badge = w->file + 1u};
        *hp = (struct mm_helper){.busy = 1, .work = i + 1u, .job = *job};
        w->busy = (uint8_t)(h + 1u);
        return 1;
    }
    case MM_WK_SYNC:
    case MM_WK_PGSYNC:
    case MM_WK_PGFLUSH: {
        uint32_t f = w->file;
        int flush = w->kind == MM_WK_PGFLUSH;
        /* The range's page with the lowest file page past the cursor that
         * still wants writing; pager_flush's (or a dead server's) flushed
         * pages dropped on the way. */
        int64_t next = -1;
        for (uint32_t p = 0; p < m->npages; p++) {
            struct mm_page *g = &m->pg[p];
            if (g->file != f + 1u || g->fpage < w->page || g->fpage - w->page >= w->n) {
                continue;
            }
            if (flush ? g->state == MM_PS_FLUSH_WRITING : g->state == MM_PS_WRITING) {
                return 2; /* its write in another's hands (the server's helper: not reached) */
            }
            if (!flush && (g->state == MM_PS_FLUSH_WRITING || (g->state == MM_PS_FLUSHING && g->dirty))) {
                /* A flush's write-back of it (pager_return) to come or in hand: an msync
                 * answers only once its data is the file's (found 2026-11-30); a page
                 * pager_flush drops unwritten is then gone, as the server asked. */
                return 2;
            }
            if (flush && g->state == MM_PS_FLUSHING && (w->ret || m->file[f].dead)) {
                m->lost_dirty += m->file[f].dead && g->dirty;
                cache_drop(m, p); /* pager_flush: dropped, not written */
                continue;
            }
            if (g->fpage - w->page < w->at || m->file[f].dead ||
                !(flush ? g->state == MM_PS_FLUSHING : g->state == MM_PS_CACHED && g->dirty)) {
                continue; /* clean, or tried already (a failed write isn't retried by this request) */
            }
            if (next < 0 || g->fpage < m->pg[next].fpage) {
                next = p;
            }
        }
        if (next >= 0) {
            if (hp == NULL) {
                return 2;
            }
            uint32_t p = (uint32_t)next;
            write_start(m, p, flush ? MM_PS_FLUSH_WRITING : MM_PS_WRITING);
            w->at = m->pg[p].fpage - w->page + 1u;
            *job = (struct mm_job){.op = MM_PG_WRITE, .file = f, .slot = pager_slot(m, f),
                                   .page = m->pg[p].fpage, .buf = bytes(m, p)};
            *hp = (struct mm_helper){.busy = 1, .work = i + 1u, .job = *job, .pg = p + 1u};
            w->busy = (uint8_t)(h + 1u);
            return 1;
        }
        answer(m, w->token, MM_ANS_RESULT, w->failed || m->file[f].dead ? MM_E_PAGER : MM_OK);
        work_free(m, i);
        return 0;
    }
    default:
        work_free(m, i);
        return 0;
    }
}

/* Entry i, its server dead: whatever needs no call, done. */
static void work_settle(struct mm *m, uint32_t i)
{
    (void)work_step(m, i, MM_HELPERS, NULL);
}

int mm_helper_take(struct mm *m, unsigned h, struct mm_job *job)
{
    if (h >= MM_HELPERS || m->helper[h].busy || (m->nwork == 0 && !m->own_work)) {
        return 0;
    }
    /* The oldest entry the helper rule allows (no helper on its file, fewer
     * than MM_SERVER_HELPERS on its server): each tried once a round, a
     * round again whenever one finishes without a call. */
    static uint8_t tried[MM_WORK];
    memset(tried, 0, sizeof tried);
    for (;;) {
        int best = -1;
        for (uint32_t i = 0; i < MM_WORK; i++) {
            const struct mm_work *w = &m->work[i];
            if (w->kind == MM_WK_NONE || w->busy || tried[i]) {
                continue;
            }
            int f = work_file(m, w);
            if (f >= 0 && helper_barred(m, (uint32_t)f)) {
                continue;
            }
            if (best < 0 || w->seq < m->work[best].seq) {
                best = (int)i;
            }
        }
        if (best < 0) {
            break;
        }
        int r = work_step(m, (uint32_t)best, h, job);
        if (r == 1) {
            return 1;
        }
        if (r == 0) {
            memset(tried, 0, sizeof tried);
        } else {
            tried[best] = 1;
        }
    }
    /* mm's own: a write-back eviction asked for, the oldest first ... */
    int64_t best = -1;
    int own = 0; /* any of mm's own left, barred or not */
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        int want = g->file != 0 && g->wbwant && g->state == MM_PS_CACHED && g->dirty && !m->file[g->file - 1u].dead;
        own |= want;
        if (want && !helper_barred(m, g->file - 1u) && (best < 0 || g->age < m->pg[best].age)) {
            best = p;
        }
    }
    if (best >= 0) {
        uint32_t p = (uint32_t)best;
        uint32_t f = m->pg[p].file - 1u;
        write_start(m, p, MM_PS_WRITING);
        *job = (struct mm_job){.op = MM_PG_WRITE, .file = f, .slot = pager_slot(m, f), .page = m->pg[p].fpage,
                               .buf = bytes(m, p)};
        m->helper[h] = (struct mm_helper){.busy = 1, .job = *job, .pg = p + 1u};
        return 1;
    }
    /* ... then a PG_EVICTED notice. */
    for (uint32_t i = 0; i < MM_NOTES; i++) {
        const struct mm_note *n = &m->note[i];
        own |= n->file != 0;
        if (n->file == 0 || helper_barred(m, n->file - 1u)) {
            continue;
        }
        uint32_t f = n->file - 1u;
        *job = (struct mm_job){.op = MM_PG_EVICTED, .file = f, .slot = pager_slot(m, f), .page = n->page};
        m->helper[h] = (struct mm_helper){.busy = 1, .job = *job};
        m->note[i] = (struct mm_note){0};
        return 1;
    }
    m->own_work = (uint8_t)own;
    return 0;
}

/* Queued faults on file f's page fp, cached now: served. */
static void serve_waiting(struct mm *m, uint32_t f, uint64_t fp)
{
    for (uint32_t i = 0; i < MM_WORK; i++) {
        const struct mm_work *w = &m->work[i];
        if (w->kind != MM_WK_FAULT || w->busy || fault_file(m, w->task, w->va) != (int)f) {
            continue;
        }
        const struct mm_region *r = &m->task[w->task].reg[region_of(&m->task[w->task], w->va)];
        if (r->foff + (w->va - r->va) == fp) {
            (void)work_step(m, i, MM_HELPERS, NULL);
        }
    }
}

/* Every PG_FLUSH of file f waiting on its page fp, but `own` (the write's
 * own entry, failed already), marked failed: it answers MM_E_PAGER. */
static void flush_failed(struct mm *m, uint32_t f, uint64_t fp, const struct mm_work *own)
{
    for (uint32_t i = 0; i < MM_WORK; i++) {
        struct mm_work *x = &m->work[i];
        if (x != own && x->kind == MM_WK_PGFLUSH && x->file == f && fp >= x->page && fp - x->page < x->n) {
            x->failed = 1;
        }
    }
}

void mm_helper_done(struct mm *m, unsigned h, const struct mm_jobres *res)
{
    if (h >= MM_HELPERS || !m->helper[h].busy) {
        return;
    }
    struct mm_helper hp = m->helper[h];
    m->helper[h] = (struct mm_helper){0};
    struct mm_work *w = hp.work != 0 ? &m->work[hp.work - 1u] : NULL;
    uint32_t wi = hp.work - 1u;
    if (w != NULL) {
        w->busy = 0;
    }
    uint32_t f = hp.job.file;
    struct mm_file *fl = &m->file[f];
    int st = res->status;
    switch (hp.job.op) {
    case MM_PG_HELLO:
        if (st == MM_PR_OK && res->pcap == 0) {
            st = MM_PR_ERROR; /* no private capability: every pager must give one (0033's amendment) */
        }
        if (st == MM_PR_OK) {
            fl->ready = 1;
            fl->size = res->size;
            fl->mmcap = res->mmcap;
            fl->pslot = res->pcap;
        } else if (res->pcap != 0) {
            (void)m->k.del(m->k.ctx, res->pcap);
        }
        if (w->gone) {
            work_free(m, wi); /* answered into nothing when its task went: no region made */
        } else if (st == MM_PR_OK) {
            (void)work_step(m, wi, MM_HELPERS, NULL);
        } else if (st != MM_PR_DEAD) {
            if (res->mmcap != 0) {
                (void)m->k.del(m->k.ctx, res->mmcap);
            }
            answer(m, w->token, MM_ANS_RESULT, MM_E_PAGER);
            work_free(m, wi);
            /* Others waiting on its PG_HELLO are refused too: the file never
             * was (its record, never ready, is let go below). */
            for (uint32_t i = 0; i < MM_WORK; i++) {
                if (m->work[i].kind == MM_WK_MAP && m->work[i].file == f) {
                    answer(m, m->work[i].token, MM_ANS_RESULT, MM_E_PAGER);
                    work_free(m, i);
                }
            }
        }
        break;
    case MM_PG_READ: {
        uint32_t p = hp.pg - 1u;
        struct mm_page *g = &m->pg[p];
        if (st == MM_PR_OK && g->fpage < file_pages(fl)) {
            g->state = MM_PS_CACHED;
            g->age = ++m->clock;
            g->wok |= (uint8_t)(res->writable != 0); /* (0 till now: a free page's is) */
        } else {
            cache_drop(m, p);
        }
        if (w->gone) {
            work_free(m, wi); /* answered into nothing when its task went */
        } else if (st == MM_PR_OK) {
            (void)work_step(m, wi, MM_HELPERS, NULL); /* served now (or again in the queue) */
        } else {
            answer(m, w->token, MM_ANS_PASS, st == MM_PR_PAST_END ? MM_BUS_ADRERR : MM_BUS_OBJERR);
            work_free(m, wi);
        }
        if (st == MM_PR_OK) {
            serve_waiting(m, f, hp.job.page);
        }
        break;
    }
    case MM_PG_UNLOCK: {
        uint32_t p = hp.pg - 1u;
        struct mm_page *g = &m->pg[p];
        if (st == MM_PR_OK && g->file == f + 1u && g->fpage == hp.job.page && g->state == MM_PS_CACHED) {
            g->dirty = 1;
            g->wberr = 0;
        }
        if (w->gone) {
            work_free(m, wi);
        } else if (st == MM_PR_OK) {
            (void)work_step(m, wi, MM_HELPERS, NULL);
        } else {
            answer(m, w->token, MM_ANS_PASS, MM_BUS_OBJERR);
            work_free(m, wi);
        }
        break;
    }
    case MM_PG_WRITE: {
        uint32_t p = hp.pg - 1u;
        struct mm_page *g = &m->pg[p];
        int flushing = g->state == MM_PS_FLUSH_WRITING;
        g->state = MM_PS_CACHED;
        if (st != MM_PR_OK) {
            g->dirty = 1; /* stays dirty, counted */
            g->wberr = st == MM_PR_ERROR;
            m->wb_errors += st == MM_PR_ERROR;
            if (w != NULL) {
                w->failed = 1;
            }
            if (flushing) {
                /* Another's write (an eviction's, or a sync's) a flush waited on
                 * (mm_pg_flush made it FLUSH_WRITING): the page is CACHED again,
                 * which the flush would pass over as tried, so the flush fails
                 * with it (found by the exit's 10 000 seeds, 2026-12-02: a
                 * pager_return answered done with a page unwritten). */
                flush_failed(m, hp.job.file, g->fpage, w);
            }
        } else {
            g->wberr = 0;
        }
        if ((st == MM_PR_OK && flushing) || (g->refs == 0 && g->fpage >= file_pages(fl) && !fl->dead)) {
            cache_drop(m, p); /* flushed, or past a new end */
        }
        if (w != NULL && w->gone) {
            work_free(m, wi); /* a sync whose task went: the rest left to eviction and later syncs */
        }
        break;
    }
    default:
        break;
    }
    if (st == MM_PR_DEAD) {
        mm_server_gone(m, fl->ident);
    }
    m->own_work = 1; /* (a write-back that failed wants another, and the rule has room now) */
    files_tidy(m);
    mm_evict(m);
}

/* ---- the self-check ---- */

#define FAULT(...)                                                                                 \
    do {                                                                                           \
        if (bad++ == 0 && msg != NULL && msglen > 0) {                                             \
            (void)snprintf(msg, msglen, __VA_ARGS__);                                              \
        }                                                                                          \
    } while (0)

#if !__STDC_HOSTED__
/* In the server: the first fault is reported without its details. */
static int snprintf(char *s, unsigned long n, const char *fmt, ...)
{
    (void)fmt;
    if (n != 0) {
        s[0] = '\0';
    }
    return 0;
}
#endif

/* The file table, the cache, the queue and the helpers (0033). `before`:
 * faults already found (only the first is described). */
static unsigned check_files(const struct mm *m, char *msg, unsigned msglen, unsigned before)
{
    unsigned bad = before;
    for (uint32_t f = 0; f < MM_FILES; f++) {
        const struct mm_file *a = &m->file[f];
        if (!a->live) {
            if (a->ready || a->dead || a->slot != 0 || a->ident != 0 || a->mmcap != 0 || a->pslot != 0) {
                FAULT("mm: free file record %u carries state", f);
            }
            continue;
        }
        if ((a->ready != 0) != (a->pslot != 0) || (a->pslot != 0 && (a->pslot == a->slot || a->pslot == a->mmcap))) {
            FAULT("mm: file %u %s a private capability of its own", f, a->ready ? "ready without" : "not ready with");
        }
        for (uint32_t g = f + 1u; g < MM_FILES; g++) {
            if (m->file[g].live && m->file[g].ident == a->ident && m->file[g].badge == a->badge) {
                FAULT("mm: files %u and %u are one file (endpoint 0x%llx, badge %llu)", f, g,
                      (unsigned long long)a->ident, (unsigned long long)a->badge);
            }
            if (m->file[g].live && m->file[g].ident == a->ident && m->file[g].dead != a->dead) {
                FAULT("mm: files %u and %u of one server, one dead", f, g);
            }
        }
    }
    /* The cache: one page a (file, page), of a file mm has; in a helper's
     * hands exactly when a helper names it; past the end only so. */
    static uint8_t held[MM_PAGES];
    for (uint32_t p = 0; p < MM_PAGES; p++) {
        held[p] = 0;
    }
    uint32_t busy_on[MM_HELPERS];
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        const struct mm_helper *hp = &m->helper[h];
        busy_on[h] = MM_FILES;
        if (!hp->busy) {
            if (hp->work != 0 || hp->pg != 0 || hp->job.op != 0) {
                FAULT("mm: helper %u idle but holds work", h);
            }
            continue;
        }
        if (!file_ok(m, hp->job.file) || hp->job.op < MM_PG_HELLO || hp->job.op > MM_PG_EVICTED ||
            hp->work > MM_WORK || hp->pg > m->npages) {
            FAULT("mm: helper %u holds a call on no file mm has", h);
            continue;
        }
        busy_on[h] = hp->job.file;
        unsigned same_server = 1;
        for (unsigned o = 0; o < h; o++) {
            if (busy_on[o] == hp->job.file) {
                FAULT("mm: helpers %u and %u both busy on file %u", o, h, hp->job.file);
            }
            same_server += busy_on[o] < MM_FILES && m->file[busy_on[o]].ident == m->file[hp->job.file].ident;
        }
        if (same_server > MM_SERVER_HELPERS) {
            FAULT("mm: %u helpers busy on server 0x%llx (at most %u)", same_server,
                  (unsigned long long)m->file[hp->job.file].ident, (unsigned)MM_SERVER_HELPERS);
        }
        if (hp->work != 0 && (m->work[hp->work - 1u].kind == MM_WK_NONE || m->work[hp->work - 1u].busy != h + 1u)) {
            FAULT("mm: helper %u's entry %u isn't marked its", h, hp->work - 1u);
        }
        int wants_page = hp->job.op == MM_PG_READ || hp->job.op == MM_PG_WRITE;
        if (wants_page != (hp->pg != 0) && hp->job.op != MM_PG_UNLOCK) {
            FAULT("mm: helper %u's call %u and its page %u", h, hp->job.op, hp->pg);
        }
        if (wants_page && hp->pg != 0) {
            const struct mm_page *g = &m->pg[hp->pg - 1u];
            int want = hp->job.op == MM_PG_READ ? g->state == MM_PS_LOADING
                                                 : g->state == MM_PS_WRITING || g->state == MM_PS_FLUSH_WRITING;
            if (!want || g->file != hp->job.file + 1u || g->fpage != hp->job.page) {
                FAULT("mm: helper %u's page %u isn't in its hands", h, hp->pg - 1u);
            }
            held[hp->pg - 1u]++;
        }
    }
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        if (g->file == 0) {
            if (g->dirty || g->state != 0 || g->wbwant || g->wberr || g->wok || g->fpage != 0) {
                FAULT("mm: page %u, no file's, carries cache state", p);
            }
            continue;
        }
        if (!file_ok(m, g->file - 1u)) {
            FAULT("mm: page %u is file %u's, not a file mm has", p, g->file);
            continue;
        }
        if ((in_transit(g) ? 1u : 0u) != held[p] || g->state > MM_PS_FLUSH_WRITING) {
            FAULT("mm: page %u in state %u, %u helpers hold it", p, g->state, held[p]);
        }
        if ((g->state == MM_PS_LOADING || g->state == MM_PS_FLUSHING || g->state == MM_PS_FLUSH_WRITING) &&
            g->refs != 0) {
            FAULT("mm: page %u in state %u is mapped", p, g->state);
        }
        if (g->state == MM_PS_LOADING && g->dirty) {
            FAULT("mm: page %u dirty before it is read in", p);
        }
        if (g->wok && in_transit(g)) {
            /* (MM_PGR_WRITABLE: set by its read's outcome, lost at a write-back) */
            FAULT("mm: page %u in state %u marked writable at once", p, g->state);
        }
        if (!in_transit(g) && g->fpage >= file_pages(&m->file[g->file - 1u])) {
            FAULT("mm: page %u is file %u's page %llu, past its end", p, g->file, (unsigned long long)g->fpage);
        }
        if (m->file[g->file - 1u].dead && g->refs == 0 && g->dirty && !in_transit(g)) {
            FAULT("mm: page %u dirty, unmapped, its server dead: not dropped", p);
        }
        for (uint32_t q = p + 1u; q < m->npages; q++) {
            if (m->pg[q].file == g->file && m->pg[q].fpage == g->fpage) {
                FAULT("mm: pages %u and %u are both file %u's page %llu", p, q, g->file,
                      (unsigned long long)g->fpage);
            }
        }
    }
    /* The queue: what a thread waits on, at most MM_FAULTERS; one PG_SYNC or
     * PG_FLUSH a file; busy exactly when a helper holds it. */
    unsigned threads = 0;
    for (uint32_t i = 0; i < MM_WORK; i++) {
        const struct mm_work *w = &m->work[i];
        if (w->kind == MM_WK_NONE) {
            if (w->busy || w->token != 0 || w->seq != 0) {
                FAULT("mm: free entry %u carries state", i);
            }
            continue;
        }
        if (w->kind > MM_WK_PGFLUSH || w->seq == 0 || w->seq > m->seq) {
            FAULT("mm: entry %u of kind %u is malformed", i, w->kind);
            continue;
        }
        int thread = w->kind == MM_WK_FAULT || w->kind == MM_WK_MAP || w->kind == MM_WK_SYNC;
        threads += (unsigned)thread;
        if (thread && !w->gone && !task_ok(m, w->task)) {
            FAULT("mm: entry %u waits for task %u, gone", i, w->task);
        }
        if (w->gone && !w->busy) {
            FAULT("mm: entry %u answered into nothing, still queued", i);
        }
        if (w->kind != MM_WK_FAULT && !file_ok(m, w->file)) {
            FAULT("mm: entry %u names file %u, not one mm has", i, w->file);
        }
        if (w->busy && (w->busy > MM_HELPERS || m->helper[w->busy - 1u].work != i + 1u)) {
            FAULT("mm: entry %u marked busy by helper %u, which doesn't hold it", i, w->busy - 1u);
        }
        for (uint32_t j = i + 1u; !thread && j < MM_WORK; j++) {
            if ((m->work[j].kind == MM_WK_PGSYNC || m->work[j].kind == MM_WK_PGFLUSH) && m->work[j].file == w->file) {
                FAULT("mm: entries %u and %u are both file %u's", i, j, w->file);
            }
        }
    }
    if (threads > MM_FAULTERS) {
        FAULT("mm: %u entries threads wait on, past MM_FAULTERS", threads);
    }
    /* mm_helper_take's fast way out: the count of entries, and own_work set
     * whenever a write-back eviction wants or a notice waits. */
    unsigned used = 0, own = 0;
    for (uint32_t i = 0; i < MM_WORK; i++) {
        used += m->work[i].kind != MM_WK_NONE;
    }
    if (used != m->nwork) {
        FAULT("mm: %u entries in use, counted %u", used, m->nwork);
    }
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        own += g->file != 0 && g->wbwant && g->state == MM_PS_CACHED && g->dirty && !m->file[g->file - 1u].dead;
    }
    for (uint32_t i = 0; i < MM_NOTES; i++) {
        own += m->note[i].file != 0;
        if (m->note[i].file != 0 && !file_ok(m, m->note[i].file - 1u)) {
            FAULT("mm: notice %u names file %u, not one mm has", i, m->note[i].file);
        }
    }
    if (own != 0 && !m->own_work) {
        FAULT("mm: %u write-backs or notices wait, own_work clear", own);
    }
    return bad - before;
}

unsigned mm_check(const struct mm *m, char *msg, unsigned msglen)
{
    unsigned bad = 0;
    static uint32_t refs[MM_PAGES];
    static uint32_t shared_refs[MM_PAGES]; /* of those, mappings in shared regions */
    for (uint32_t p = 0; p < MM_PAGES; p++) {
        refs[p] = 0;
        shared_refs[p] = 0;
    }
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        const struct mm_task *tk = &m->task[t];
        if (!tk->live) {
            if (tk->nmap != 0) {
                FAULT("mm: task %u gone but maps %u pages", t, tk->nmap);
            }
            continue;
        }
        if (tk->nmap > MM_TASK_PAGES) {
            FAULT("mm: task %u maps %u pages, past the table", t, tk->nmap);
            continue;
        }
        for (unsigned i = 0; i < MM_REGIONS; i++) {
            const struct mm_region *a = &tk->reg[i];
            if (a->n == 0) {
                continue;
            }
            if (a->va > UINT64_MAX - a->n || bad_perms(a->perms)) {
                FAULT("mm: task %u region %u wraps or has bad permissions", t, i);
            }
            for (unsigned j = i + 1u; j < MM_REGIONS; j++) {
                const struct mm_region *b = &tk->reg[j];
                if (b->n != 0 && a->va < b->va + b->n && b->va < a->va + a->n) {
                    FAULT("mm: task %u regions %u and %u overlap", t, i, j);
                }
            }
        }
        for (uint32_t i = 0; i < tk->nmap; i++) {
            const struct mm_map *e = &tk->map[i];
            if (i != 0 && tk->map[i - 1u].va >= e->va) {
                FAULT("mm: task %u's mappings out of order at %u", t, i);
            }
            int ri = region_of(tk, e->va);
            if (ri < 0) {
                FAULT("mm: task %u maps page %llu outside its regions", t, (unsigned long long)e->va);
            }
            if (e->page >= m->npages) {
                FAULT("mm: task %u maps a page mm doesn't have", t);
                continue;
            }
            refs[e->page]++;
            shared_refs[e->page] += ri >= 0 && tk->reg[ri].shared && m->pg[e->page].file == 0;
            /* 0033: a file region maps its file's pages at their place (or,
             * MAP_PRIVATE, its own copies); nothing else maps a file's. */
            const struct mm_page *g = &m->pg[e->page];
            const struct mm_region *r = ri >= 0 ? &tk->reg[ri] : NULL;
            if (r != NULL && g->file != 0 &&
                (r->file != g->file || g->fpage != r->foff + (e->va - r->va) ||
                 (g->state != MM_PS_CACHED && g->state != MM_PS_WRITING))) {
                FAULT("mm: task %u maps file %u page %llu at 0x%llx, not its place (state %u)", t, g->file,
                      (unsigned long long)g->fpage, (unsigned long long)e->va, g->state);
            }
            if (r != NULL && g->file == 0 && r->file != 0 && r->shared) {
                FAULT("mm: task %u maps an anonymous page in a MAP_SHARED file region at 0x%llx", t,
                      (unsigned long long)e->va);
            }
        }
        for (unsigned i = 0; i < MM_REGIONS; i++) {
            const struct mm_region *a = &tk->reg[i];
            if (a->n != 0 && a->file != 0 &&
                (a->file > MM_FILES || !m->file[a->file - 1u].live || !m->file[a->file - 1u].ready ||
                 a->foff > UINT64_MAX - a->n)) {
                FAULT("mm: task %u region %u maps file %u, not a file mm has", t, i, a->file);
            }
        }
    }
    /* Children and builders: only a live task is one; a build finished has
     * its entry and stack pointer, one that isn't has neither. */
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        const struct mm_child *c = &m->child[t];
        if (!m->task[t].live && (c->parent != 0 || c->build != MM_BUILD_NONE)) {
            FAULT("mm: free task record %u is a child or has a builder", t);
        }
        if (c->build > MM_BUILD_DONE || (c->build <= MM_BUILD_OPEN && (c->entry != 0 || c->sp != 0)) ||
            (c->build == MM_BUILD_BUILT && c->sp == 0)) {
            FAULT("mm: task %u's build (%u) and its entry don't agree", t, c->build);
        }
        if (m->task[t].live && m->gen[t] == 0) {
            FAULT("mm: task %u has no generation", t);
        }
    }
    /* Region capabilities (0030): each page of an extent is that region's
     * alone, in one frame's run; a task's count is its regions' pages. */
    static uint32_t kpages[MM_PAGES];
    static uint32_t rpages[MM_MAX_TASKS];
    for (uint32_t p = 0; p < MM_PAGES; p++) {
        kpages[p] = 0;
    }
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        rpages[t] = 0;
    }
    for (uint32_t i = 0; i < MM_KREGIONS; i++) {
        const struct mm_kregion *r = &m->kreg[i];
        if (!r->live) {
            if (r->lost || r->next != 0 || r->tables != 0) {
                FAULT("mm: free region record %u carries state", i);
            }
            continue;
        }
        if (r->lost ? r->task != MM_MAX_TASKS : !task_ok(m, r->task)) {
            FAULT("mm: region %u names no task it may", i);
            continue;
        }
        if (r->tables == 0 || r->tables > MM_REGION_TABLES || r->lo % MM_SPAN != 0 ||
            (r->perms & ~(MM_W | MM_X)) != 0 || r->next > MM_REGION_EXTENTS) {
            FAULT("mm: region %u has a bad shape", i);
            continue;
        }
        for (uint32_t x = 0; x < r->next; x++) {
            const struct mm_kextent *e = &r->ext[x];
            if (e->n == 0 || e->page >= m->npages || e->n > m->npages - e->page) {
                FAULT("mm: region %u extent %u is past the pool", i, x);
                continue;
            }
            for (uint32_t k = 0; k < e->n; k++) {
                const struct mm_page *g = &m->pg[e->page + k];
                kpages[e->page + k]++;
                if (g->kreg != i + 1u || g->frame != m->pg[e->page].frame) {
                    FAULT("mm: region %u extent %u's page %u isn't its, in one frame", i, x, k);
                }
            }
        }
        if (r->lost) {
            continue;
        }
        rpages[r->task] += (uint32_t)kreg_pages(r);
        const struct mm_task *tk = &m->task[r->task];
        for (unsigned a = 0; a < MM_REGIONS; a++) {
            if (tk->reg[a].n != 0 && r->lo < tk->reg[a].va + tk->reg[a].n && tk->reg[a].va < kreg_end(r)) {
                FAULT("mm: region %u meets task %u's anonymous region %u", i, r->task, a);
            }
        }
        for (uint32_t j = i + 1u; j < MM_KREGIONS; j++) {
            const struct mm_kregion *o = &m->kreg[j];
            if (o->live && !o->lost && o->task == r->task &&
                (o->tslot == r->tslot || (r->lo < kreg_end(o) && o->lo < kreg_end(r)))) {
                FAULT("mm: regions %u and %u of task %u share a slot or pages", i, j, r->task);
            }
        }
    }
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        const struct mm_task *tk = &m->task[t];
        if (tk->rpages != rpages[t] || (tk->live && tk->nmap + tk->rpages > MM_TASK_PAGES)) {
            FAULT("mm: task %u counts %u region pages, has %u", t, tk->rpages, rpages[t]);
        }
    }
    uint32_t nfree = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        if ((m->pg[p].kreg != 0) != (kpages[p] != 0) || kpages[p] > 1u ||
            (m->pg[p].kreg != 0 && m->pg[p].refs != 0)) {
            FAULT("mm: page %u is in %u extents, marked %u, with %u mappings", p, kpages[p],
                  m->pg[p].kreg, m->pg[p].refs);
        }
        if (m->pg[p].file != 0 && m->pg[p].kreg != 0) {
            FAULT("mm: page %u is a file's and a region capability's", p);
        }
        if (m->pg[p].refs != refs[p]) {
            FAULT("mm: page %u counts %u references, %u mappings name it", p, m->pg[p].refs, refs[p]);
        }
        if (shared_refs[p] != 0 && shared_refs[p] != refs[p]) {
            /* A page shared by COW and truly shared at once: a write would
             * copy it for one mapper and change it under another. */
            FAULT("mm: page %u is mapped in %u shared and %u private regions", p, shared_refs[p],
                  refs[p] - shared_refs[p]);
        }
        nfree += m->pg[p].refs == 0 && m->pg[p].kreg == 0 && m->pg[p].file == 0;
    }
    if (nfree != m->nfree) {
        FAULT("mm: %u pages free, nfree says %u", nfree, m->nfree);
    }
    /* Trees (0028): each page in use charged to one live tree (a lost
     * region's to none), each tree's counts right, and every tree's unused
     * reservation kept free. */
    static uint64_t tpages[MM_MAX_TASKS];
    static uint32_t ttasks[MM_MAX_TASKS];
    static uint64_t ttables[MM_MAX_TASKS]; /* table runs on demand, in pages */
    for (uint32_t r = 0; r < MM_MAX_TASKS; r++) {
        tpages[r] = 0;
        ttasks[r] = 0;
        ttables[r] = 0;
    }
    uint64_t charged = 0;
    uint64_t own = 0;
    for (uint32_t p = 0; p < m->npages; p++) {
        const struct mm_page *g = &m->pg[p];
        int lostp = g->kreg != 0 && g->kreg <= MM_KREGIONS && m->kreg[g->kreg - 1u].lost;
        int used = (g->refs != 0 || g->kreg != 0 || g->file != 0) && !lostp;
        if (g->tree == MM_TREE_MM && g->file != 0) {
            own++; /* a cached page whose tree went: mm's own (0033) */
            continue;
        }
        if ((g->tree != 0) != used || g->tree > MM_MAX_TASKS ||
            (g->tree != 0 && !m->tree[g->tree - 1u].live)) {
            FAULT("mm: page %u charged to tree %u, in use %d", p, g->tree, used);
            continue;
        }
        if (g->tree != 0) {
            tpages[g->tree - 1u]++;
            charged++;
        }
    }
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        const struct mm_task *tk = &m->task[t];
        if (tk->live) {
            if (tk->tree >= MM_MAX_TASKS || !m->tree[tk->tree].live) {
                FAULT("mm: task %u in no live tree", t);
                continue;
            }
            ttasks[tk->tree]++;
            if (tk->ngrow > MM_TABLE_GROWS) {
                FAULT("mm: task %u has %u table runs, past MM_TABLE_GROWS", t, tk->ngrow);
            } else {
                ttables[tk->tree] += (uint64_t)tk->ngrow * MM_TABLE_GROW;
            }
        } else if (tk->ngrow != 0) {
            FAULT("mm: task %u gone but holds %u table runs", t, tk->ngrow);
        }
    }
    for (uint32_t r = 0; r < MM_MAX_TASKS; r++) {
        const struct mm_tree *g = &m->tree[r];
        if (!g->live) {
            if (g->tasks != 0 || g->pages != 0 || g->reserve != 0 || g->tables != 0) {
                FAULT("mm: free tree record %u carries state", r);
            }
            continue;
        }
        if (g->tables != ttables[r]) {
            FAULT("mm: tree %u counts %llu table pages; its tasks hold %llu", r,
                  (unsigned long long)g->tables, (unsigned long long)ttables[r]);
        }
        if (g->tasks != ttasks[r] || g->pages != tpages[r]) {
            FAULT("mm: tree %u counts %u tasks, %llu pages; has %u, %llu", r, g->tasks,
                  (unsigned long long)g->pages, ttasks[r], (unsigned long long)tpages[r]);
        }
        if ((g->tasks == 0 && g->reserve != 0) || (g->tasks == 0 && g->pages == 0)) {
            FAULT("mm: tree %u has no tasks but keeps a reservation, or is kept for nothing", r);
        }
    }
    if (own != m->own) {
        FAULT("mm: %llu pages counted mm's own, %llu charged to it", (unsigned long long)m->own,
              (unsigned long long)own);
    }
    if (m->nfree + m->lost + charged + own != m->npages || m->nfree < unused_all(m)) {
        FAULT("mm: %u free, %llu lost, %llu charged, %llu mm's of %u pages; %llu reserved unused", m->nfree,
              (unsigned long long)m->lost, (unsigned long long)charged, (unsigned long long)own,
              m->npages, (unsigned long long)unused_all(m));
    }
    bad += check_files(m, msg, msglen, bad);
    uint32_t listed = 0;
    for (uint32_t p = m->free; p != 0 && listed <= m->npages; p = m->pg[p - 1u].next) {
        if (p > m->npages || m->pg[p - 1u].refs != 0 || m->pg[p - 1u].kreg != 0 || m->pg[p - 1u].file != 0) {
            FAULT("mm: the free list names page %u, in use or past the pool", p - 1u);
            break;
        }
        listed++;
    }
    if (listed != nfree) {
        FAULT("mm: the free list holds %u pages of %u free", listed, nfree);
    }
    return bad;
}
