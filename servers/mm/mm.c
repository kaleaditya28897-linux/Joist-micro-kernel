/* SPDX-License-Identifier: GPL-3.0-only */
/* mm.c - the memory manager (decision 0023; Phase 4 step 6, part D).
 *
 * A passive server: one thread with no scheduling context of its own,
 * answering on its endpoint (MM_S_EP) with ReplyRecv, on the time each
 * caller lends it. The logic is mmlib's; this is the loop around it and the
 * kernel calls mmlib makes (struct mm_kops).
 *
 * The root task fills mm's first slots (mm_proto.h), starts its thread with
 * a context, makes the first call (MM_REQ_INIT) and takes the context away:
 * from then on mm runs only when called. The root then hands it tasks
 * (MM_REQ_ADOPT). Each gets its own badged capability to mm in MM_SLOT,
 * which is also its fault handler, and a run of pages for its tables. A
 * task asks mm for a child (MM_REQ_CLONE), which mm makes the same way from
 * its own quota, and for pages shared with a task that agreed to take them
 * (MM_REQ_SHARE, after the other's MM_REQ_SHARE_ACCEPT).
 *
 * A child is pending until its parent confirms the fork (MM_REQ_CLONE_DONE,
 * once the child's thread runs) or cancels it. A parent collected with a
 * child still pending (killed mid-fork, or gone without confirming) takes
 * that child with it: nobody else would ever start or destroy it (0023's
 * amendment of 2026-10-29, "orphans").
 *
 * An empty child (MM_REQ_TASK_NEW; Phase 7 step 7) is pending the same
 * way. Its memory is filled by whoever holds its builder, a capability to
 * mm's endpoint badged for that child and nothing else (mm_proto.h,
 * MM_BUILDER_BADGE); mmlib says what a badge may act on, so a holder
 * reaches no other task's memory, and nothing at all once the build is
 * over. MM_REQ_PAGE's contents come in this thread's IPC buffer.
 *
 * A task gone: when its slots are swept, the last capability with its badge
 * goes and the kernel queues the badge on mm's endpoint (no-senders). mm
 * collects whatever is queued at the start of every message it gets, before
 * looking at it. A badge is only ever used again once collected (mm_task_add
 * reuses a task's index only after mm_task_gone), so a late collection never
 * mistakes a new task for an old one. Being passive, mm can't be woken to
 * collect; so that a death is collected when it happens and not at some
 * later message (0023's amendment of 2026-12-25: a pending task holds other
 * servers' capabilities, which wait for it to go), mm binds the endpoint's
 * no-senders itself, at MM_REQ_INIT, to one bit (MM_GONE_BIT) of its
 * dead-name notification, and the watcher's message for that bit is the
 * message that collects. mm does not run without the binding: if it can't
 * be made, MM_REQ_INIT fails, mm never becomes ready and adopts no task.
 *
 * Files (0033; Phase 6 step 6, the owner's design of 2026-11-24). A fault
 * or request that needs a pager is saved (reply_save) in a reply object of
 * a pool made at MM_REQ_INIT, one a work entry; its token is the object's
 * index plus one, and mmlib answers it later (mm_pops.answer: reply_saved,
 * E_PEER being "answered into nothing"). The pager calls are made by four
 * helper threads of mm's own, each with its own context. A helper never
 * touches mm's records: it calls mm's endpoint with its badge, the outcome
 * of its last call in and its next call out, so this thread alone runs
 * mm_helper_done and mm_helper_take, and every record has one writer; with
 * nothing to do, a helper's reply waits in a reply object of its own until
 * there is. A page's data never goes through this loop: the helper points
 * its IPC buffer at the pool page (call 72) for its PG_READ or PG_WRITE.
 * A server's death comes as a dead-name notice (call 65) on a notification
 * of mm's (a bit a server), which the watcher, a thread of mm's own, waits
 * on and brings to this loop as a message (MM_REQ_DEATHS), or as a
 * helper's call ending E_PEER or E_GONE (mmlib's MM_PR_DEAD); either is
 * mm_server_gone. (Until 2026-12-01 this thread read the notification
 * itself, which it may only while it holds no reply: a death that came
 * while mm answered at once, or with nothing more to do, waited for a
 * request mm could not answer at once, its file's cached pages kept.) */
#include "../../user/lib/joist.h"
#include "mm_proto.h"
#include "mmlib.h"

void _start(void);

static struct mm M;
static int ready;
static uint64_t tables_left;              /* pages left to lend in MM_S_TABLES */
_Static_assert(MM_S_ROOT - MM_S_FREE >= MM_MAX_TASKS, "a slot for each task record's table run");
static uint64_t next_slot = MM_S_FREE;    /* mm's own slots, up to MM_S_ROOT */
static uint64_t table_run[MM_MAX_TASKS];  /* the run lent to the task with that index */
/* Table runs lent on demand (mmlib's kops.donate): their slots from
 * MM_S_GROW, split off MM_S_TABLES past the first runs still owed; a run
 * given back (its task's space gone) is lent again first. */
#define GROW_SLOTS 128u
static uint64_t grow_next = MM_S_GROW;
static uint32_t grow_back[GROW_SLOTS];
static uint32_t nback;
static int build_out;                     /* MM_S_BUILD holds a builder a reply carries */
static uint8_t mbuf[J_PAGE] __attribute__((aligned(4096))); /* this thread's IPC buffer: MM_REQ_PAGE's 4 KiB */
/* Each task's pending acceptance of a share (MM_REQ_SHARE_ACCEPT): from
 * the task with id `from`, n pages at va; n == 0: none. */
static struct {
    uint64_t from, va, n;
} accept[MM_MAX_TASKS];

/* ---- files and helpers (0033; Phase 6 step 6) ---- */

_Static_assert(MM_S_REPLY % 128u == 0 && MM_S_REPLY + MM_REPLIES <= MM_S_HELPER &&
                   MM_S_HELPER + 5u * MM_HELPERS + 3u <= MM_S_FILE && MM_S_FILE % 128u == 0 &&
                   MM_S_PFILE == MM_S_FILE + 128u && MM_FILES < 128u && MM_HELPERS <= 4u,
               "mm's slots for its files and helpers");
_Static_assert(MM_SEGV_MAPERR == J_SEGV_MAPERR && MM_SEGV_ACCERR == J_SEGV_ACCERR &&
                   MM_BUS_ADRERR == J_BUS_ADRERR && MM_BUS_OBJERR == J_BUS_OBJERR,
               "mmlib's pass codes are the kernel's");
#define H_THREAD(h) (MM_S_HELPER + (h))
#define H_SC(h)     (MM_S_HELPER + 4u + (h))
#define H_EP(h)     (MM_S_HELPER + 8u + (h))
#define H_HELLO(h)  (MM_S_HELPER + 12u + (h))
#define H_PCAP(h)   (MM_S_HELPER + 16u + (h)) /* the helper's receive slot: a PG_HELLO reply's capability */
#define W_THREAD    (MM_S_HELPER + 20u) /* the watcher's (MM_WATCHER_BADGE) */
#define W_SC        (MM_S_HELPER + 21u)
#define W_EP        (MM_S_HELPER + 22u)
#define F_PCAP(f)   (MM_S_PFILE + (f))
#define H_ROBJ(h)   (MM_S_REPLY + MM_WORK + (h))
#define TOK_ROBJ(t) (MM_S_REPLY + (t) - 1u)
#define HELPER_STACK 16384u

static uint8_t hstack[MM_HELPERS][HELPER_STACK] __attribute__((aligned(16)));
static uint8_t wstack[HELPER_STACK] __attribute__((aligned(16)));
static uint8_t hbuf[MM_HELPERS][J_PAGE] __attribute__((aligned(4096)));
static uint8_t hbusy[MM_HELPERS];   /* a call handed out, its outcome not yet in */
static uint8_t hop[MM_HELPERS];     /* ... which call */
static uint8_t hparked[MM_HELPERS]; /* its reply saved in H_ROBJ(h): nothing to do */
static uint32_t hfile[MM_HELPERS];  /* ... on which file */
static uint64_t fgen[MM_FILES];     /* PG_HELLOs handed out at each file index (MM_FILE_BADGE) */
/* The tokens: reply objects for faults and requests that wait, free or in
 * use (a saved reply mmlib will answer). */
static uint8_t tok_used[MM_WORK];
/* Servers with a dead-name registration: bit i of MM_S_DEADN's word. An
 * entry goes only when its notice comes (a registration can't be taken
 * back), so a bit never names two servers. */
#define SERVERS 63u
/* ... and its last bit (0023's amendment of 2026-12-25) is the no-senders
 * binding of mm's own endpoint: a task of mm's is gone. The watcher brings
 * it as it brings a server's death, and nothing reads it: the message
 * itself collects, collect() running before every message. */
#define MM_GONE_BIT (1ull << 63)
_Static_assert(SERVERS < 64u && (MM_GONE_BIT >> SERVERS) == 1u, "the bit after the servers' is the tasks'");
static struct {
    uint8_t used;
    uint64_t ident;
} srv[SERVERS];
static uint64_t deaths_seen, peer_answers, tok_short, deadname_skipped;

/* ---- the kernel, for mmlib ---- */

_Static_assert(MM_KE_OCCUPIED == J_E_OCCUPIED && MM_KE_STATE == J_E_STATE,
               "mmlib's copies of the kernel's errors");

static int k_map(void *ctx, uint32_t frame, uint64_t off, uint64_t n, uint32_t task, uint64_t va,
                 unsigned perms)
{
    (void)ctx;
    return (int)j_map_run(frame, off, n, task, va, perms); /* J_OK is 0 */
}

static int k_map_replace(void *ctx, uint32_t frame, uint64_t off, uint32_t task, uint64_t va,
                         unsigned perms, uint32_t old_frame, uint64_t old_off)
{
    (void)ctx;
    return (int)j_map_replace(frame, off, 1, task, va, perms, old_frame, old_off);
}

static int k_unmap(void *ctx, uint32_t task, uint64_t va, uint64_t n)
{
    (void)ctx;
    return j_unmap_range(task, va, n) == J_OK ? 0 : 1;
}

static int k_protect(void *ctx, uint32_t task, uint64_t va, uint64_t n, unsigned perms)
{
    (void)ctx;
    return j_protect(task, va, n, perms) == J_OK ? 0 : 1;
}

/* mm's one frame, mapped at MM_POOL_VA by init(). */
static uint8_t *k_page(void *ctx, uint32_t frame, uint64_t off)
{
    (void)ctx;
    (void)frame;
    return (uint8_t *)(uintptr_t)(MM_POOL_VA + off * J_PAGE);
}

/* Regions (0030): mm's capabilities in MM_S_REGION on. */
_Static_assert(MM_KE_NOMEM == J_E_NOMEM && MM_KE_RANGE == J_E_RANGE && MM_R_MAP == J_R_MAP &&
                   MM_QUERY_MAX == J_QUERY_MAX && MM_QUERY_PRESENT == J_QUERY_PRESENT &&
                   MM_QUERY_FRAME == J_QUERY_FRAME,
               "mmlib's copies of the kernel's region constants");
_Static_assert(MM_S_REGION % 128u == 0 && MM_KREGIONS <= 128u, "mm's region capabilities: one leaf");

static int k_region_create(void *ctx, uint32_t task, uint64_t lo, uint32_t tables, unsigned ceil,
                           uint32_t dst)
{
    (void)ctx;
    return (int)j_region_create(task, lo, tables, ceil, dst);
}

static int k_region_add(void *ctx, uint32_t region, uint32_t frame, uint64_t off, uint64_t n,
                        uint32_t *ext)
{
    (void)ctx;
    uint64_t x = 0;
    uint64_t e = j_region_add(region, frame, off, n, &x);
    *ext = (uint32_t)x;
    return (int)e;
}

static int k_region_map(void *ctx, uint32_t region, uint32_t ext, uint64_t page, uint64_t n,
                        uint64_t va, unsigned perms)
{
    (void)ctx;
    return (int)j_region_map(region, ext, page, n, va, perms);
}

static int k_query(void *ctx, uint32_t task, uint64_t va, uint64_t n, uint32_t frame, uint64_t *out)
{
    (void)ctx;
    return (int)j_map_query(task, va, n, frame, out);
}

static int k_give(void *ctx, uint32_t task, uint32_t src, uint32_t dst, unsigned mask)
{
    (void)ctx;
    return (int)j_cap_give(task, src, dst, mask);
}

static int k_kill(void *ctx, uint32_t slot)
{
    (void)ctx;
    return (int)j_obj_kill(slot);
}

static int k_del(void *ctx, uint32_t slot)
{
    (void)ctx;
    return (int)j_cap_delete(slot);
}

/* The kernel's pending destruction, run on mm's caller's time, as destroy()
 * does: 1 if it all finished. */
static int k_finish(void *ctx)
{
    (void)ctx;
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        if (j_continue(0, &more) != J_OK) {
            return 0;
        }
    }
    return !more;
}

/* The pages of MM_S_TABLES that the first runs not yet made need. */
static uint64_t first_runs_owed(void)
{
    uint64_t n = 0;
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        n += table_run[t] == 0 ? MM_TABLE_PAGES : 0u;
    }
    return n;
}

static int k_donate(void *ctx, uint32_t task, uint32_t *run)
{
    (void)ctx;
    for (uint32_t i = 0; i < nback; i++) {
        if (j_space_donate(task, grow_back[i]) == J_OK) {
            *run = grow_back[i];
            grow_back[i] = grow_back[--nback];
            return 0;
        }
    }
    /* A new run, leaving the first runs owed and the page table_run_new
     * keeps (it splits only what is past it). */
    if (tables_left <= first_runs_owed() + MM_TABLE_GROW || grow_next >= MM_S_GROW + GROW_SLOTS) {
        return MM_KE_NOMEM;
    }
    uint64_t r = grow_next;
    if (j_frame_split(MM_S_TABLES, tables_left - MM_TABLE_GROW, r) != J_OK) {
        return MM_KE_NOMEM;
    }
    grow_next++;
    tables_left -= MM_TABLE_GROW;
    uint64_t e = j_space_donate(task, r);
    if (e != J_OK) {
        grow_back[nback++] = (uint32_t)r; /* kept for the next */
        return (int)e;
    }
    *run = (uint32_t)r;
    return 0;
}

static void k_undonate(void *ctx, uint32_t run)
{
    (void)ctx;
    if (nback < GROW_SLOTS) {
        grow_back[nback++] = run;
    }
}

static const struct mm_kops kops = {
    .ctx = 0,
    .map = k_map,
    .map_replace = k_map_replace,
    .unmap = k_unmap,
    .protect = k_protect,
    .page = k_page,
    .region_create = k_region_create,
    .region_add = k_region_add,
    .region_map = k_region_map,
    .query = k_query,
    .give = k_give,
    .kill = k_kill,
    .del = k_del,
    .finish = k_finish,
    .donate = k_donate,
    .undonate = k_undonate,
};

/* ---- MM_TIMING (a measurement build, Phase 6 step 6): a fault's way
 * through a helper, stamped (TSC) at each step, for one fault at a time;
 * MM_REQ_TIMING (the root's) prints each step's median. ---- */
#ifdef MM_TIMING
static inline uint64_t tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
#define TS_N 64u
enum { TS_FAULT, TS_DISP, TS_HJOB, TS_HPG0, TS_HPG1, TS_HOUT, TS_HIN, TS_ANS, TS_STAMPS };
static volatile uint64_t ts[TS_STAMPS];
enum { TD_SAVE, TD_IPC1, TD_HBUF, TD_PAGER, TD_IPC2, TD_DONE, TD_N };
static uint64_t td[TD_N][TS_N];
static unsigned ntd;
#define STAMP(i) (ts[i] = tsc())
/* At a waited fault's answer: its steps, if every stamp is this fault's. */
static void ts_take(void)
{
    if (ntd >= TS_N || ts[TS_FAULT] == 0 || !(ts[TS_FAULT] < ts[TS_DISP] && ts[TS_DISP] < ts[TS_HJOB] &&
                                               ts[TS_HJOB] < ts[TS_HPG0] && ts[TS_HPG0] < ts[TS_HPG1] &&
                                               ts[TS_HPG1] < ts[TS_HOUT] && ts[TS_HOUT] < ts[TS_HIN] &&
                                               ts[TS_HIN] < ts[TS_ANS])) {
        return;
    }
    td[TD_SAVE][ntd] = ts[TS_DISP] - ts[TS_FAULT];
    td[TD_IPC1][ntd] = ts[TS_HJOB] - ts[TS_DISP];
    td[TD_HBUF][ntd] = ts[TS_HPG0] - ts[TS_HJOB] + ts[TS_HOUT] - ts[TS_HPG1];
    td[TD_PAGER][ntd] = ts[TS_HPG1] - ts[TS_HPG0];
    td[TD_IPC2][ntd] = ts[TS_HIN] - ts[TS_HOUT];
    td[TD_DONE][ntd] = ts[TS_ANS] - ts[TS_HIN];
    ntd++;
    ts[TS_FAULT] = 0;
}
static void ts_report(void)
{
    static const char *const what[TD_N] = {
        "fault in to its job sent (mmlib, reply_save, dispatch)", "job to the helper (reply_saved, the switch)",
        "the helper's two ipc_buffer calls", "the pager's round trip (PG_READ, a page)",
        "outcome to mm (the helper's Call)", "outcome in to the fault's answer (mmlib, the mapping)"};
    for (unsigned k = 0; k < TD_N; k++) {
        for (unsigned i = 1; i < ntd; i++) {
            uint64_t x = td[k][i];
            unsigned j = i;
            for (; j > 0 && td[k][j - 1u] > x; j--) {
                td[k][j] = td[k][j - 1u];
            }
            td[k][j] = x;
        }
        j_puts("mm timing: ");
        j_puts(what[k]);
        j_puts(": median ");
        j_putu(ntd != 0 ? td[k][ntd / 2u] : 0);
        j_puts(", min ");
        j_putu(ntd != 0 ? td[k][0] : 0);
        j_puts(" cycles (");
        j_putu(ntd);
        j_puts(" faults)\n");
    }
}
#else
#define STAMP(i) ((void)0)
#endif

/* ---- JOIST_FORK_TIMING (a measurement build, Phase 7 step 7; the plan's
 * step 7, item 10): where a clone's time goes here, stamped (TSC), a line a
 * clone printed at MM_REQ_TIMING (the root's). glibc and procstub keep
 * theirs under the same flag (glibc/sysdeps/joist/joist-forktime.h). ---- */
#ifdef JOIST_FORK_TIMING
static inline uint64_t fork_tsc(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return (uint64_t)hi << 32 | lo;
}
enum { MF_IN, MF_RECORD, MF_TASK, MF_TABLES, MF_BADGE, MF_COPIED, MF_DONE_IN, MF_DONE_OUT, MF_STAMPS };
#define MF_N 256u
static uint64_t mf[MF_N][MF_STAMPS];
static unsigned nmf; /* clones begun */
/* One of the clone going on (or, a CLONE_DONE's, the last). */
#define MF(i)                                                              \
    do {                                                                   \
        if (nmf != 0 && nmf <= MF_N) {                                     \
            mf[nmf - 1u][i] = fork_tsc();                                  \
        }                                                                  \
    } while (0)
#define MF_NEW() ((void)nmf++)
static void mf_report(void)
{
    for (unsigned k = 0; k < nmf && k < MF_N; k++) {
        j_puts("forktime mm");
        for (unsigned i = 0; i < MF_STAMPS; i++) {
            j_puts(" ");
            j_putu(mf[k][i]);
        }
        j_puts("\n");
    }
}
#else
#define MF(i) ((void)0)
#define MF_NEW() ((void)0)
#endif

/* ---- saved replies (0033): the tokens ---- */

static uint32_t tok_get(void)
{
    for (uint32_t i = 0; i < MM_WORK; i++) {
        if (!tok_used[i]) {
            tok_used[i] = 1;
            return i + 1u;
        }
    }
    tok_short++;
    return 0;
}

static void tok_put(uint32_t t)
{
    if (t != 0 && t <= MM_WORK) {
        tok_used[t - 1u] = 0;
    }
}

/* The reply now in hand saved under token t (mmlib waits with it). */
static void tok_save(uint32_t t)
{
    if (j_reply_save(TOK_ROBJ(t)) != J_OK) {
        j_puts("mm: reply_save failed\n"); /* a reply object still bound: can't happen */
    }
}

/* mmlib's answer to a reply that waited. MM_ANS_GONE: its task went; the
 * saved reply is consumed all the same (E_PEER), so the object is free; a
 * builder's holder, which is there still, reads MM_E_STATE. */
static void p_answer(void *ctx, uint32_t token, unsigned kind, uint64_t value)
{
    (void)ctx;
    if (token == 0 || token > MM_WORK || !tok_used[token - 1u]) {
        return;
    }
    struct j_msg a = {0};
#ifdef MM_TIMING
    if (kind == MM_ANS_RESUME) {
        STAMP(TS_ANS);
        ts_take();
    }
#endif
    a.r[0] = kind == MM_ANS_RESUME ? J_FAULT_RESUME : kind == MM_ANS_PASS ? J_FAULT_PASS : value;
    a.r[1] = kind == MM_ANS_PASS ? value : 0;
    peer_answers += j_reply_saved(TOK_ROBJ(token), &a) == J_E_PEER;
    tok_put(token);
}

static const struct mm_pops pops = {.ctx = 0, .answer = p_answer};

/* ---- the helpers' threads ---- */

/* Helper h's life: its next call from mm, made, its outcome back. It reads
 * nothing of mm's records; the pool page a READ or WRITE names is its own
 * until it reports (mmlib.h). */
static void helper_main(unsigned h)
{
    (void)j_ipc_buffer(hbuf[h]);
    (void)j_recv_slots(H_PCAP(h), J_SLOT_NONE, 1); /* a PG_HELLO reply's private capability */
    struct j_msg m = {.r = {MM_REQ_HELPER, 0, 0, 0}};
    for (;;) {
        if (j_call(H_EP(h), &m, J_FOREVER) != J_OK) {
            m = (struct j_msg){.r = {MM_REQ_HELPER, 0, 0, 0}}; /* can't happen: mm's own endpoint */
            continue;
        }
        STAMP(TS_HJOB);
        unsigned op = (unsigned)(m.r[0] & 0xffu);
        uint64_t slot = m.r[0] >> 8;
        uint64_t arg = m.r[2];
        int paged = op == MM_PG_READ || op == MM_PG_WRITE;
        struct j_msg p = {.r = {MM_PG_REQ(op), m.r[1], m.r[3], 0}};
        if (op == MM_PG_WRITE) {
            p.caps = J_WORDS_SET(J_MSG_WORDS);
        } else if (op == MM_PG_HELLO) {
            p.caps = J_CAPS1(arg, J_R_SEND);
        }
        if (paged) {
            (void)j_ipc_buffer((void *)(uintptr_t)arg); /* the pool page itself (call 72) */
        }
        (void)j_cap_delete(H_PCAP(h)); /* (empty: what lands there is this call's reply's) */
        STAMP(TS_HPG0);
        uint64_t e = j_call(slot, &p, J_FOREVER);
        STAMP(TS_HPG1);
        if (paged) {
            (void)j_ipc_buffer(hbuf[h]);
        }
        if (op != MM_PG_HELLO) {
            (void)j_cap_delete(H_PCAP(h)); /* a capability no other reply should bring */
        }
        int st = e == J_E_PEER || e == J_E_GONE ? MM_PR_DEAD
                 : e != J_OK                     ? MM_PR_ERROR
                 : p.r[0] == MM_PGR_OK && (op != MM_PG_READ ||
                                           (J_WORDS(p.caps) == J_MSG_WORDS && !J_LOST(p.caps)))
                     ? MM_PR_OK
                 : p.r[0] == MM_PGR_PAST_END && op == MM_PG_READ ? MM_PR_PAST_END
                                                                 : MM_PR_ERROR;
        m = (struct j_msg){.r = {MM_REQ_HELPER, 1, (uint64_t)st, e == J_OK ? p.r[1] : 0}};
        STAMP(TS_HOUT);
    }
}

static void helper0(void)
{
    helper_main(0);
}
static void helper1(void)
{
    helper_main(1);
}
static void helper2(void)
{
    helper_main(2);
}
static void helper3(void)
{
    helper_main(3);
}
static void (*const helper_entry[4])(void) = {helper0, helper1, helper2, helper3};

/* The watcher's life (MM_REQ_DEATHS): the dead-name notification waited
 * on, its bits brought to the main thread, which collects the tasks gone
 * (MM_GONE_BIT: as before every message) and marks the servers' files dead
 * while answering. It reads nothing of mm's records. mm's main thread runs
 * on this thread's context meanwhile: a task's death is paid for here. */
static void watcher(void)
{
    for (;;) {
        uint64_t bits = 0;
        if (j_wait(MM_S_DEADN, J_FOREVER, &bits) != J_OK || bits == 0) {
            continue;
        }
        struct j_msg m = {.r = {MM_REQ_DEATHS, bits, 0, 0}};
        (void)j_call(W_EP, &m, J_FOREVER);
    }
}

/* Helper h's next call, from mmlib, in a reply to it: 1, or 0 if it has
 * none. A PG_HELLO's capability to mm (a file badge) is minted here; if it
 * can't be (no badge account left), the call fails at once. */
static int helper_job(unsigned h, struct j_msg *out)
{
    struct mm_job j;
    while (mm_helper_take(&M, h, &j)) {
        uint64_t arg = (uint64_t)(uintptr_t)j.buf;
        if (j.op == MM_PG_HELLO) {
            (void)j_cap_delete(H_HELLO(h));
            if (j_cap_mint(MM_S_EP, H_HELLO(h), J_R_SEND | J_R_GRANT, MM_FILE_BADGE(j.file, fgen[j.file] + 1u)) !=
                J_OK) {
                struct mm_jobres r = {.status = MM_PR_ERROR};
                mm_helper_done(&M, h, &r);
                continue;
            }
            fgen[j.file]++;
            arg = H_HELLO(h);
        }
        *out = (struct j_msg){.r = {j.op | (uint64_t)j.slot << 8, j.page, arg, M.file[j.file].size}};
        hbusy[h] = 1;
        hop[h] = (uint8_t)j.op;
        hfile[h] = j.file;
        return 1;
    }
    return 0;
}

/* Every helper waiting with nothing to do given its next call, if any:
 * until one finds none (which call mmlib gives doesn't depend on which idle
 * helper asks), so after a message that made no work this costs one
 * mm_helper_take, and that one O(1) when nothing is queued. */
static void dispatch(void)
{
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        struct j_msg out;
        if (hparked[h]) {
            if (!helper_job(h, &out)) {
                return;
            }
            hparked[h] = 0;
            STAMP(TS_DISP);
            (void)j_reply_saved(H_ROBJ(h), &out);
        }
    }
}

/* A PG_HELLO reply's capability, in helper h's receive slot: file f's
 * private capability (0033's amendment of 2026-11-29) if it is a send
 * capability to the same endpoint as the file's public one, moved to the
 * file's own slot (F_PCAP), which is returned; else deleted, and 0 (the
 * mapping then fails). */
static uint32_t pcap_take(unsigned h, uint32_t f)
{
    struct j_regs c = {.rax = J_SYS_CAP_READ, .rdi = H_PCAP(h)};
    j_syscall(&c);
    uint32_t got = 0;
    if (c.rax == J_OK && (c.rdx & 0xffu) == J_ENDPOINT && (c.rdx >> 8 & J_R_SEND) != 0 && c.r10 != 0 &&
        f < MM_FILES && c.r10 == M.file[f].ident) {
        (void)j_cap_delete(F_PCAP(f)); /* (empty: deleted with the file's last record) */
        if (j_cap_derive(H_PCAP(h), F_PCAP(f), J_R_SEND) == J_OK) {
            got = F_PCAP(f);
        }
    }
    (void)j_cap_delete(H_PCAP(h));
    return got;
}

/* A helper's call: its outcome taken, its next call given (1: reply now),
 * or its reply saved (0). */
static int helper_msg(unsigned h, const struct j_msg *in, struct j_msg *out)
{
    if (hbusy[h] && in->r[1] == 1) {
        /* r[3]: the pager's reply's r[1], a PG_HELLO's size or a PG_READ's
         * MM_PGR_WRITABLE (libpager's write_lock false: Phase 6 step 7). */
        struct mm_jobres r = {.status = (int)in->r[2],
                              .size = in->r[3],
                              .mmcap = 0,
                              .writable = (uint8_t)(hop[h] == MM_PG_READ && (in->r[3] & MM_PGR_WRITABLE) != 0)};
        if (r.status < MM_PR_OK || r.status > MM_PR_DEAD) {
            r.status = MM_PR_ERROR;
        }
        if (hop[h] == MM_PG_HELLO) {
            (void)j_cap_delete(H_HELLO(h)); /* the server has its own (mm keeps none) */
            r.pcap = pcap_take(h, hfile[h]);
        }
        hbusy[h] = 0;
        mm_helper_done(&M, h, &r);
    }
    if (hbusy[h]) {
        out->r[0] = MM_E_STATE; /* (a helper never calls with a call in hand) */
        return 1;
    }
    if (helper_job(h, out)) {
        return 1;
    }
    if (j_reply_save(H_ROBJ(h)) == J_OK) {
        hparked[h] = 1;
    }
    return 0;
}

/* Dead-name notices, the bits the watcher brought: each server's files
 * marked dead. */
static void deaths(uint64_t bits)
{
    for (unsigned i = 0; i < SERVERS; i++) {
        if ((bits >> i & 1u) != 0 && srv[i].used) {
            srv[i].used = 0;
            deaths_seen++;
            mm_server_gone(&M, srv[i].ident);
        }
    }
}

/* A dead-name registration for the server of the endpoint capability in
 * slot (identity ident), unless it has one: best effort (a full table, or
 * the kernel's, leaves the death to a helper's E_PEER). */
static void deadname(uint64_t slot, uint64_t ident)
{
    int at = -1;
    for (unsigned i = 0; i < SERVERS; i++) {
        if (srv[i].used && srv[i].ident == ident) {
            return;
        }
        at = at < 0 && !srv[i].used ? (int)i : at;
    }
    if (at < 0 || j_cap_mint(MM_S_DEADN, MM_S_NTMP, J_R_SEND, 1ull << at) != J_OK) {
        deadname_skipped++;
        return;
    }
    if (j_request_deadname(slot, MM_S_NTMP) == J_OK) {
        srv[at].used = 1;
        srv[at].ident = ident;
    } else {
        deadname_skipped++;
    }
    (void)j_cap_delete(MM_S_NTMP);
}

/* A free slot of MM_S_FILE's leaf for a pager capability: 0 if none. */
static uint64_t file_slot(void)
{
    for (uint64_t s = MM_S_FILE; s < MM_S_FILE + 128u; s++) {
        struct j_regs r = {.rax = J_SYS_CAP_READ, .rdi = s};
        j_syscall(&r);
        if (r.rax == J_E_EMPTY) {
            return s;
        }
    }
    return 0;
}

/* MM_REQ_MAP_FILE from task t: 1 to reply now (out), 0 if the reply was
 * saved for a helper's PG_HELLO. */
static int map_file(uint32_t t, const struct j_msg *in, struct j_msg *out)
{
    unsigned perms = (unsigned)(in->r[2] >> 32);
    uint64_t n = in->r[2] & 0xffffffffu;
    struct j_regs c = {.rax = J_SYS_CAP_READ, .rdi = MM_S_RX};
    if (J_CAPS_COUNT(in->caps) != 1 || J_CAPS_SLOT(in->caps, 0) != MM_S_RX ||
        (perms & ~(MM_W | MM_X | MM_SHARED)) != 0) {
        out->r[0] = MM_E_RANGE;
        return 1;
    }
    j_syscall(&c);
    if (c.rax != J_OK || (c.rdx & 0xffu) != J_ENDPOINT || (c.rdx >> 8 & J_R_SEND) == 0 || c.r10 == 0) {
        out->r[0] = MM_E_RANGE; /* not a pager capability */
        return 1;
    }
    uint64_t badge = c.r8, ident = c.r10;
    uint64_t slot = file_slot();
    if (slot == 0 || j_cap_derive(MM_S_RX, slot, J_R_SEND) != J_OK) {
        out->r[0] = MM_E_NOMEM;
        return 1;
    }
    (void)j_cap_delete(MM_S_RX);
    deadname(slot, ident);
    uint32_t tok = tok_get();
    if (tok == 0) {
        (void)j_cap_delete(slot);
        out->r[0] = MM_E_NOMEM;
        return 1;
    }
    int e = mm_map_file(&M, t, in->r[1], n, in->r[3], perms, (badge & MM_PAGER_W) != 0, (uint32_t)slot, ident,
                        badge & ~MM_PAGER_W, tok);
    if (e == MM_PENDING) {
        tok_save(tok);
        return 0;
    }
    tok_put(tok);
    out->r[0] = (uint64_t)e;
    return 1;
}

/* A request mmlib may answer later (MM_PENDING with the token): 1 to reply
 * now with e, 0 if saved. */
static int maybe_wait(int e, uint32_t tok, struct j_msg *out)
{
    if (e == MM_PENDING) {
        tok_save(tok);
        return 0;
    }
    tok_put(tok);
    out->r[0] = (uint64_t)e;
    return 1;
}

/* A pager's request on its file capability (MM_FILE_BADGE). */
static int pager_msg(uint64_t b, const struct j_msg *in, struct j_msg *out)
{
    uint32_t f = MM_FILE_BADGE_FILE(b);
    if (!ready || f >= MM_FILES || !M.file[f].live || !M.file[f].ready || MM_FILE_BADGE_GEN(b) != fgen[f]) {
        out->r[0] = MM_E_STATE; /* not a file mm has, or an earlier one at its index */
        return 1;
    }
    if (in->r[0] == MM_REQ_PG_SIZE) {
        out->r[0] = (uint64_t)mm_pg_size(&M, f, in->r[1]);
        return 1;
    }
    if (in->r[0] != MM_REQ_PG_SYNC && in->r[0] != MM_REQ_PG_FLUSH) {
        out->r[0] = MM_E_RANGE;
        return 1;
    }
    uint32_t tok = tok_get();
    if (tok == 0) {
        out->r[0] = MM_E_NOMEM;
        return 1;
    }
    int e = in->r[0] == MM_REQ_PG_SYNC ? mm_pg_sync(&M, f, in->r[1], in->r[2], tok)
                                       : mm_pg_flush(&M, f, in->r[1], in->r[2], in->r[3] != 0, tok);
    return maybe_wait(e, tok, out);
}

/* Why MM_REQ_INIT was refused, for the console (Phase 7 step 8, the
 * owner's of 2026-12-25: the root sees a number; whoever reads the log
 * sees which step of the start failed). */
static const char *init_why = "";
static uint64_t init_refused(uint64_t e, const char *why)
{
    init_why = why;
    return e;
}

/* At MM_REQ_INIT: the leaves, the reply objects, the dead-name
 * notification, the helpers, each running (it calls in at once and waits
 * there until there is work), the endpoint's no-senders bound to that
 * notification, and the watcher (it waits on the notification). */
static uint64_t helpers_start(void)
{
    if (j_cspace_grow(MM_S_REPLY / 128u) != J_OK || j_cspace_grow(MM_S_REPLY / 128u + 1u) != J_OK ||
        j_cspace_grow(MM_S_FILE / 128u) != J_OK || j_cspace_grow(MM_S_PFILE / 128u) != J_OK) {
        return init_refused(MM_E_NOMEM, "no leaf of its capability space for the reply objects or the files");
    }
    for (uint32_t i = 0; i < MM_REPLIES; i++) {
        if (j_obj_create(J_REPLY, MM_S_REPLY + i) != J_OK) {
            return init_refused(MM_E_NOMEM, "a reply object could not be made");
        }
    }
    if (j_ipc_buffer(mbuf) != J_OK || j_obj_create(J_NOTIFICATION, MM_S_DEADN) != J_OK ||
        j_recv_slots(MM_S_RX, J_SLOT_NONE, 1) != J_OK) {
        return init_refused(MM_E_NOMEM, "its IPC buffer, its notification or its receive slot could not be set up");
    }
    /* The endpoint's no-senders bound to the notification's last bit: the
     * watcher hears of a task gone. Without it mm must not run (a pending
     * task would outlive its maker until some unrelated message): INIT
     * fails and mm stays not ready. */
    if (j_cap_mint(MM_S_DEADN, MM_S_NTMP, J_R_SEND, MM_GONE_BIT) != J_OK) {
        return init_refused(MM_E_NOMEM, "the notification's capability for no-senders could not be minted");
    }
    uint64_t be = j_bind_nosenders(MM_S_EP, MM_S_NTMP);
    (void)j_cap_delete(MM_S_NTMP);
    if (be != J_OK) {
        return init_refused(MM_E_KERNEL,
                            "its endpoint's no-senders could not be bound to its notification (bind_nosenders): "
                            "it would not hear of a task gone");
    }
    mm_set_pops(&M, &pops);
    for (unsigned h = 0; h < MM_HELPERS; h++) {
        uint64_t sp = (uint64_t)(uintptr_t)(hstack[h] + HELPER_STACK - 8u);
        if (j_cap_mint(MM_S_EP, H_EP(h), J_R_SEND, MM_HELPER_BADGE(h)) != J_OK ||
            j_thread_spawn(MM_S_SELF, H_THREAD(h), (uint64_t)(uintptr_t)helper_entry[h], sp) != J_OK ||
            j_sc_create(H_SC(h), MM_FALLBACK_PRIO, MM_HELPER_BUDGET, MM_HELPER_PERIOD) != J_OK ||
            j_sc_bind(H_SC(h), H_THREAD(h)) != J_OK) {
            return init_refused(MM_E_NOMEM, "a helper thread could not be made");
        }
    }
    uint64_t wsp = (uint64_t)(uintptr_t)(wstack + HELPER_STACK - 8u);
    if (j_cap_mint(MM_S_EP, W_EP, J_R_SEND, MM_WATCHER_BADGE) != J_OK ||
        j_thread_spawn(MM_S_SELF, W_THREAD, (uint64_t)(uintptr_t)watcher, wsp) != J_OK ||
        j_sc_create(W_SC, MM_FALLBACK_PRIO, MM_WATCHER_BUDGET, MM_WATCHER_PERIOD) != J_OK ||
        j_sc_bind(W_SC, W_THREAD) != J_OK) {
        return init_refused(MM_E_NOMEM, "the watcher thread could not be made");
    }
    return MM_OK;
}

/* ---- the root's requests ---- */

/* Map the pool into mm's own space, and take it and the table pages on. */
static uint64_t init(void)
{
    if (ready) {
        /* (No line on the console: every root asks a second time, to see
         * it refused, and a started mm has nothing to say of its start.) */
        return init_refused(MM_E_STATE, 0);
    }
    uint64_t n = j_frame_pages(MM_S_POOL);
    if (n == 0 || n > MM_PAGES) {
        return init_refused(MM_E_RANGE, "no pool frame, or one of more pages than it was built for (MM_PAGES)");
    }
    for (uint64_t off = 0; off < n; off += MM_SPAN) {
        uint64_t k = n - off < MM_SPAN ? n - off : MM_SPAN;
        if (j_map_run(MM_S_POOL, off, k, MM_S_SELF, MM_POOL_VA / J_PAGE + off, J_MAP_W) != J_OK) {
            return init_refused(MM_E_KERNEL, "the pool could not be mapped into its own space");
        }
    }
    mm_init(&M, &kops);
    if (mm_add_frame(&M, MM_S_POOL, n) != MM_OK) {
        return init_refused(MM_E_NOMEM, "the pool could not be taken on (no room for its map)");
    }
    tables_left = j_frame_pages(MM_S_TABLES);
    /* A table run for every task record (0028, found in Phase 5 step 4):
     * with fewer, a fork bomb could spend them all below its tree's task
     * ceiling, and no other tree could make a task. */
    if (tables_left < (uint64_t)MM_MAX_TASKS * MM_TABLE_PAGES + 1u) {
        return init_refused(MM_E_NOMEM, "fewer pages for page tables than a run for every task record");
    }
    /* The second leaf, for the tasks mm makes (MM_S_CHILD on), and the
     * third, for its region capabilities (MM_S_REGION on). */
    if (j_cspace_grow(MM_S_CHILD / 128u) != J_OK || j_cspace_grow(MM_S_REGION / 128u) != J_OK ||
        j_cspace_grow(MM_S_GROW / 128u) != J_OK) {
        return init_refused(MM_E_NOMEM, "no leaf of its capability space for the tasks it makes or their regions");
    }
    M.kreg_slot = MM_S_REGION;
    uint64_t e = helpers_start();
    if (e != MM_OK) {
        return e;
    }
    ready = 1;
    return MM_OK;
}

/* A run of MM_TABLE_PAGES pages split off the end of MM_S_TABLES, in a slot
 * of mm's own; 0 if none is left. */
static uint64_t table_run_new(void)
{
    if (tables_left <= MM_TABLE_PAGES || next_slot >= MM_S_ROOT) {
        return 0;
    }
    uint64_t run = next_slot;
    if (j_frame_split(MM_S_TABLES, tables_left - MM_TABLE_PAGES, run) != J_OK) {
        return 0;
    }
    next_slot++;
    tables_left -= MM_TABLE_PAGES;
    return run;
}

static void collect(void);

/* Records for a new task, whose capability is (or is to be) in `slot`: a
 * fresh generation for its index and not a pending child (mmlib's), and no
 * acceptance pending. Adopted (parent MM_MAX_TASKS), a tree of its own;
 * otherwise in its parent's tree (0028). */
static int task_new(uint64_t slot, uint32_t parent, uint32_t *t)
{
    int e = parent < MM_MAX_TASKS ? mm_task_add_child(&M, (uint32_t)slot, parent, t)
                                  : mm_task_add(&M, (uint32_t)slot, t);
    if (e == MM_OK) {
        accept[*t].n = 0;
    }
    return e;
}

/* Lend task t, in slot, a run of table pages. This also checks slot holds
 * a task with CONTROL. A run lent to a task that had this index before is
 * used again if the kernel let it go with that task's space. */
static uint64_t lend_tables(uint32_t t, uint64_t slot)
{
    uint64_t run = table_run[t];
    if (run != 0 && j_space_donate(slot, run) == J_OK) {
        return MM_OK;
    }
    if (run != 0) {
        /* The task that had this index may still be being destroyed:
         * collect() deletes its capability, and the kernel finishes the
         * destruction on its own time (abi.md, "Who finishes it"), the
         * run still lent to the dead space until then. Finished here, on
         * the caller's time, and lent again. Before, a new run was taken
         * and the old one lost to mm for good: a parent forking and
         * reaping fast ran mm out of runs after some 40 children
         * (Phase 7 step 6; the owner, 2026-12-19). */
        int more = 1;
        for (unsigned i = 0; more && i < 1000u; i++) {
            if (j_continue(0, &more) != J_OK) {
                break;
            }
        }
        if (j_space_donate(slot, run) == J_OK) {
            return MM_OK;
        }
    }
    run = table_run_new();
    if (run == 0) {
        return MM_E_NOMEM;
    }
    table_run[t] = run;
    return j_space_donate(slot, run) == J_OK ? MM_OK : MM_E_KERNEL;
}

/* Give task t, in slot, its badged capability to mm in MM_SLOT, and make it
 * its pager (0027: page faults only; the task's exception handler, if it
 * has one, is its own). On failure the badge has no sender left: its firing
 * is queued, and collecting it forgets the task (and drops mm's capability
 * to it) before its index can be used again. */
static uint64_t give_badge(uint32_t t, uint64_t slot)
{
    if (j_cap_mint(MM_S_EP, MM_S_TMP, J_R_SEND | J_R_GRANT, t + 1u) != J_OK) {
        return MM_E_NOMEM; /* the no-senders accounts are full: no badge yet */
    }
    uint64_t g = j_cap_give(slot, MM_S_TMP, MM_SLOT, J_R_SEND);
    (void)j_cap_delete(MM_S_TMP);
    if (g != J_OK) {
        return MM_E_KERNEL;
    }
    if (j_task_set_pager(slot, MM_SLOT, J_FAULT_NO_THREAD_CAP) != J_OK) {
        /* Can't happen once space_donate took the capability: it stays
         * served, and goes when its badge does. */
        return MM_E_KERNEL;
    }
    return MM_OK;
}

/* Serve the task the root put a task capability for in `slot`: its badge in
 * *badge. */
static uint64_t adopt(uint64_t slot, uint64_t *badge)
{
    if (slot < MM_S_ROOT || slot >= MM_S_CHILD) {
        return MM_E_RANGE;
    }
    uint32_t t;
    int e = task_new(slot, MM_MAX_TASKS, &t);
    if (e != MM_OK) {
        return (uint64_t)e;
    }
    /* Its tables first, before anything is minted for it. */
    uint64_t r = lend_tables(t, slot);
    if (r != MM_OK) {
        mm_task_gone(&M, t);
        return r;
    }
    r = give_badge(t, slot);
    if (r != MM_OK) {
        /* No badge minted (MM_E_NOMEM): forget it here. A badge minted
         * but not given has queued its firing: collection forgets it. A
         * badge given (only its fault handler failed): it stays served,
         * and goes when its badge does, so that its badge can never name
         * a later task with its index. */
        collect();
        if (r == MM_E_NOMEM) {
            mm_task_gone(&M, t);
        }
        return r;
    }
    *badge = t + 1u;
    return MM_OK;
}

/* Destroy the task mm made in slot, and finish its destruction (on the
 * caller's time). Its badge's firing is then queued, if it had a sender. */
static void destroy(uint64_t slot)
{
    (void)j_task_destroy(slot);
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        if (j_continue(0, &more) != J_OK) {
            break;
        }
    }
}

/* Undo a clone: the child destroyed and forgotten. Collection forgets it if
 * its badge had a sender (the last one went with its slots); otherwise it
 * is forgotten here. */
static void unmake(uint32_t t)
{
    uint64_t slot = M.task[t].slot;
    destroy(slot);
    collect();
    if (M.task[t].live && M.task[t].slot == slot) {
        (void)j_cap_delete(slot);
        mm_task_gone(&M, t);
    }
}

/* Task t's builder in MM_S_BUILD, for a reply to carry: 0 if it can't be
 * minted (the kernel's badge accounts are full). */
static int builder_mint(uint32_t t)
{
    build_out = j_cap_mint(MM_S_EP, MM_S_BUILD, J_R_SEND | J_R_GRANT, mm_builder_badge(&M, t)) == J_OK;
    return build_out;
}

/* MM_REQ_CLONE (0023): an empty task made from mm's own quota, as the
 * loader makes one (tables lent, its badge given, its fault handler set),
 * then the parent's memory cloned into it; MM_REQ_TASK_NEW (empty): its
 * builder made instead. The child's index and id in *t and *id. */
static uint64_t clone(uint32_t parent, int empty, uint32_t *t, uint64_t *id)
{
    MF_NEW();
    MF(MF_IN);
    int e = task_new(0, parent, t);
    MF(MF_RECORD);
    if (e != MM_OK) {
        return (uint64_t)e;
    }
    uint64_t slot = MM_S_CHILD + *t;
    M.task[*t].slot = (uint32_t)slot;
    if (j_task_create(MM_CHILD_QUOTA, slot) != J_OK) {
        mm_task_gone(&M, *t);
        return MM_E_NOMEM; /* mm's quota, or the kernel's tables */
    }
    MF(MF_TASK);
    uint64_t r = lend_tables(*t, slot);
    MF(MF_TABLES);
    if (r == MM_OK) {
        r = give_badge(*t, slot);
    }
    MF(MF_BADGE);
    if (r == MM_OK && !empty && mm_clone(&M, parent, *t) != MM_OK) {
        r = MM_E_KERNEL; /* the child's tables too few for the parent's pages */
    }
    if (r == MM_OK && empty && !builder_mint(*t)) {
        r = MM_E_NOMEM;
    }
    MF(MF_COPIED);
    if (r != MM_OK) {
        unmake(*t);
        return r;
    }
    mm_child_begin(&M, parent, *t, empty);
    *id = mm_id(&M, *t);
    return MM_OK;
}

/* MM_REQ_CLONE_DONE: task t's pending child, named by its id, confirmed
 * (an ordinary task from now on; one made empty, only once it is built) or
 * cancelled (destroyed now). */
static uint64_t clone_done(uint32_t t, const struct j_msg *in, struct j_msg *out)
{
    uint32_t c = 0;
    int e = mm_child_done(&M, t, in->r[1], in->r[2], &c, &out->r[1], &out->r[2]);
    if (e == MM_OK && in->r[2] == MM_CLONE_CANCEL) {
        unmake(c);
    }
    return (uint64_t)e;
}

/* A request on a builder: the child it names filled, until it is BUILT. */
static int builder_msg(uint64_t b, const struct j_msg *in, struct j_msg *out)
{
    uint32_t t;
    if (!ready || mm_builder_of(&M, b, &t) != MM_OK) {
        out->r[0] = MM_E_STATE; /* built, kept, cancelled, or the child gone */
        return 1;
    }
    switch (in->r[0]) {
    case MM_REQ_MAP_FILE:
        return map_file(t, in, out);
    case MM_REQ_MAP_ANON:
        out->r[0] = in->r[3] > (MM_W | MM_X | MM_NONE)
                        ? MM_E_RANGE
                        : (uint64_t)mm_map_anon(&M, t, in->r[1], in->r[2], (unsigned)in->r[3]);
        return 1;
    case MM_REQ_PAGE:
        out->r[0] = J_WORDS(in->caps) != J_MSG_WORDS || J_LOST(in->caps) || in->r[2] > (MM_W | MM_X | MM_NONE)
                        ? MM_E_RANGE
                        : (uint64_t)mm_build_page(&M, t, in->r[1], (unsigned)in->r[2], mbuf);
        return 1;
    case MM_REQ_BUILT:
        out->r[0] = (uint64_t)mm_built(&M, t, in->r[1], in->r[2]);
        return 1;
    default:
        out->r[0] = MM_E_RANGE;
        return 1;
    }
}

/* The root's builder (MM_REQ_BUILDER) for the task with that badge, adopted
 * and empty. */
static uint64_t root_builder(uint64_t badge)
{
    if (!ready || badge == 0 || badge > MM_MAX_TASKS) {
        return MM_E_RANGE;
    }
    uint32_t t = (uint32_t)(badge - 1u);
    if (!builder_mint(t)) {
        return MM_E_NOMEM; /* nothing opened: the root may ask again */
    }
    return (uint64_t)mm_builder_open(&M, t); /* (refused, the next message deletes it) */
}

/* MM_REQ_SHARE: only into a task, named by its id, that has accepted
 * exactly this: pages from this sharer, this many. The acceptance is used
 * up by the attempt. */
static uint64_t share(uint32_t t, uint64_t va, uint64_t n, uint64_t oid)
{
    uint32_t o = MM_ID_TASK(oid);
    if (o >= MM_MAX_TASKS || !M.task[o].live || mm_id(&M, o) != oid) {
        return MM_E_STATE; /* gone, or a later task with its index */
    }
    if (accept[o].n == 0 || accept[o].from != mm_id(&M, t) || accept[o].n != n) {
        return MM_E_STATE; /* not agreed to */
    }
    accept[o].n = 0;
    return (uint64_t)mm_share(&M, t, va, n, o, accept[o].va);
}

static uint64_t status(struct j_msg *out)
{
    uint64_t n = 0;
    for (uint32_t t = 0; t < MM_MAX_TASKS; t++) {
        n += M.task[t].live;
    }
    char msg[128];
    unsigned bad = ready ? mm_check(&M, msg, sizeof msg) : 0;
    if (bad != 0) {
        j_puts("mm: ");
        j_puts(msg);
        j_puts("\n");
    }
    out->r[1] = n;
    out->r[2] = M.nfree;
    out->r[3] = bad;
    return MM_OK;
}

/* ---- tasks gone ---- */

/* Forget every task whose badge has gone. A task forgotten takes its
 * pending children with it: each is destroyed, and its own badge's firing,
 * queued by that, is collected by the same loop. */
static void collect(void)
{
    uint64_t b;
    while (j_nosenders_next(MM_S_EP, &b) == J_OK && b != 0) {
        if (b > MM_MAX_TASKS || !M.task[b - 1u].live) {
            continue; /* not a task's (the root's never goes) */
        }
        uint32_t t = (uint32_t)(b - 1u);
        uint64_t id = mm_id(&M, t);
        (void)j_cap_delete(M.task[t].slot);
        mm_task_gone(&M, t);
        for (uint32_t c; (c = mm_orphan(&M, id)) < MM_MAX_TASKS;) {
            destroy(M.task[c].slot);
        }
    }
}

/* ---- the loop ---- */

/* One message: 1 to reply with out now, 0 if its reply was saved (a helper
 * answers it later, through mmlib). */
static int handle(const struct j_msg *in, struct j_msg *out)
{
    uint64_t r0 = in->r[0];
    uint64_t b = in->badge;
    if (MM_IS_HELPER_BADGE(b) && b - MM_HELPER_BADGE(0) < MM_HELPERS && ready) {
        STAMP(TS_HIN);
        return helper_msg((unsigned)(b - MM_HELPER_BADGE(0)), in, out);
    }
    if (b == MM_WATCHER_BADGE && ready) {
        if (r0 == MM_REQ_DEATHS) {
            deaths(in->r[1]);
        }
        out->r[0] = MM_OK;
        return 1;
    }
    if (MM_IS_FILE_BADGE(b)) {
        return pager_msg(b, in, out);
    }
    if (MM_IS_BUILDER_BADGE(b)) {
        return builder_msg(b, in, out);
    }
    if (b == MM_ROOT_BADGE) {
        switch (r0) {
        case MM_REQ_INIT:
            out->r[0] = init();
            if (out->r[0] != MM_OK && init_why != 0) {
                /* The root has the number; the console the reason. */
                j_puts("mm: MM_REQ_INIT refused (");
                j_putu(out->r[0]);
                j_puts("): ");
                j_puts(init_why);
                j_puts("\n");
            }
            return 1;
        case MM_REQ_ADOPT:
            out->r[0] = ready ? adopt(in->r[1], &out->r[1]) : MM_E_STATE;
            return 1;
        case MM_REQ_STATUS:
            out->r[0] = status(out);
            return 1;
#if defined(MM_TIMING) || defined(JOIST_FORK_TIMING)
        case MM_REQ_TIMING:
#ifdef MM_TIMING
            ts_report();
#endif
#ifdef JOIST_FORK_TIMING
            mf_report();
#endif
            out->r[0] = MM_OK;
            return 1;
#endif
        case MM_REQ_BUILDER:
            out->r[0] = root_builder(in->r[1]);
            if (out->r[0] == MM_OK) {
                out->caps = J_CAPS1(MM_S_BUILD, J_R_SEND | J_R_GRANT);
            }
            return 1;
        case MM_REQ_BUILDER_DONE:
            out->r[0] = !ready || in->r[1] == 0 || in->r[1] > MM_MAX_TASKS
                            ? MM_E_RANGE
                            : (uint64_t)mm_builder_done(&M, (uint32_t)(in->r[1] - 1u), in->r[2], &out->r[1],
                                                        &out->r[2]);
            return 1;
        case MM_REQ_FILE_STATUS:
            out->r[0] = MM_OK;
            out->r[1] = M.evicted;
            out->r[2] = M.lost_dirty;
            out->r[3] = (deaths_seen & 0xffffffffu) | M.wb_errors << 32;
            return 1;
        case MM_REQ_SET_LIMIT:
            /* r[1] a task's badge: its tree's limits (0028). */
            out->r[0] = !ready || in->r[1] == 0 || in->r[1] > MM_MAX_TASKS || in->r[3] > UINT32_MAX
                            ? MM_E_RANGE
                            : (uint64_t)mm_set_limit(&M, (uint32_t)(in->r[1] - 1u),
                                                     in->r[2] & 0xffffffffu, in->r[2] >> 32,
                                                     (uint32_t)in->r[3]);
            return 1;
        default:
            out->r[0] = MM_E_RANGE;
            return 1;
        }
    }
    int served = ready && b != 0 && b <= MM_MAX_TASKS && M.task[b - 1u].live;
    if (r0 < MM_REQ_BASE) { /* a fault */
        STAMP(TS_FAULT);
        int pf = served && J_FAULT_KIND(r0) == J_FAULT_PAGE;
        /* A page fault: resumed; passed on to the task's exception handler
         * (0027; with none, the kernel ends the task) with mmlib's code:
         * SIGSEGV's for an access the task's regions don't allow, SIGBUS's
         * BUS_ADRERR for a fault mm would serve but can't (no page: its
         * tree's limits, 0028, or the pool; the kernel refusing: the owner,
         * 2026-11-21) or past a file's end, BUS_OBJERR for a pager's error
         * or death (0033); or saved, to be answered when a helper has the
         * page (a file page not cached, a MAP_SHARED page's first write).
         * A fault of another kind, or from a task mm doesn't serve, ends the
         * thread. */
        uint64_t code = 0;
        int r = 0;
        if (pf) {
            uint32_t tok = tok_get();
            r = tok == 0 ? MM_FAULT_PASS
                         : mm_fault_at(&M, (uint32_t)(b - 1u), in->r[1] / J_PAGE, (unsigned)J_FAULT_ACCESS(r0),
                                       tok, &code);
            code = tok == 0 ? MM_BUS_ADRERR : code;
            if (r == MM_FAULT_WAIT) {
                tok_save(tok);
                return 0;
            }
            tok_put(tok);
        }
        int resume = r == MM_FAULT_RESUME;
        out->r[0] = resume ? J_FAULT_RESUME : pf ? J_FAULT_PASS : 1u;
        out->r[1] = resume || !pf ? 0 : code;
#ifdef MM_REPORT_REFUSED
        unsigned why = code == MM_SEGV_MAPERR || code == MM_SEGV_ACCERR;
        /* A build for a new program's first runs: each fault refused. */
        if (!resume) {
            j_puts(why != 0 ? "mm: passed fault (code " : "mm: refused fault (");
            j_putu(out->r[1]);
            j_puts("): kind and access ");
            j_putu(r0);
            j_puts(", address ");
            j_putu(in->r[1]);
            j_puts(", pc ");
            j_putu(in->r[3]);
            if (served) {
                /* Which region holds it, how many are in use, the pool's free pages. */
                const struct mm_task *tk = &M.task[b - 1u];
                uint64_t page = in->r[1] / J_PAGE;
                unsigned used = 0;
                int at = -1;
                for (unsigned i = 0; i < MM_REGIONS; i++) {
                    const struct mm_region *rg = &tk->reg[i];
                    used += rg->n != 0;
                    if (rg->n != 0 && page >= rg->va && page - rg->va < rg->n && at < 0) {
                        at = (int)i;
                    }
                }
                j_puts(", region ");
                j_putu(at < 0 ? 99999u : (uint64_t)at);
                if (at >= 0) {
                    j_puts(" perms ");
                    j_putu(tk->reg[at].perms);
                }
                j_puts(", regions used ");
                j_putu(used);
                j_puts(", pool free ");
                j_putu(M.nfree);
            }
            j_puts("\n");
        }
#endif
        return 1;
    }
    if (!served) {
        out->r[0] = MM_E_STATE;
        return 1;
    }
    uint32_t t = (uint32_t)(b - 1u);
    if ((r0 == MM_REQ_MAP_ANON || r0 == MM_REQ_PROTECT) && in->r[3] > (MM_W | MM_X | MM_NONE)) {
        out->r[0] = MM_E_RANGE;
        return 1;
    }
    switch (r0) {
    case MM_REQ_MAP_ANON:
        out->r[0] = (uint64_t)mm_map_anon(&M, t, in->r[1], in->r[2], (unsigned)in->r[3]);
        return 1;
    case MM_REQ_UNMAP:
        out->r[0] = (uint64_t)mm_unmap(&M, t, in->r[1], in->r[2]);
        return 1;
    case MM_REQ_PROTECT:
        out->r[0] = (uint64_t)mm_protect(&M, t, in->r[1], in->r[2], (unsigned)in->r[3]);
        return 1;
    case MM_REQ_CLONE: {
        uint32_t c;
        out->r[0] = clone(t, 0, &c, &out->r[1]);
        if (out->r[0] == MM_OK) {
            out->caps = J_CAPS1(MM_S_CHILD + c, J_R_CONTROL | J_R_GRANT);
        }
        return 1;
    }
    case MM_REQ_TASK_NEW: {
        uint32_t c;
        out->r[0] = clone(t, 1, &c, &out->r[1]);
        if (out->r[0] == MM_OK) {
            out->caps = J_CAPS2(MM_S_CHILD + c, J_R_CONTROL | J_R_GRANT, MM_S_BUILD, J_R_SEND | J_R_GRANT);
        }
        return 1;
    }
    case MM_REQ_SHARE:
        out->r[0] = share(t, in->r[1], in->r[2], in->r[3]);
        return 1;
    case MM_REQ_ID:
        out->r[0] = MM_OK;
        out->r[1] = mm_id(&M, t);
        return 1;
    case MM_REQ_SHARE_ACCEPT:
        accept[t].from = in->r[1];
        accept[t].va = in->r[2];
        accept[t].n = in->r[3];
        out->r[0] = MM_OK;
        return 1;
    case MM_REQ_CLONE_DONE:
        MF(MF_DONE_IN);
        out->r[0] = clone_done(t, in, out);
        MF(MF_DONE_OUT);
        return 1;
    case MM_REQ_REGION_NEW:
        out->r[0] = in->r[2] >> 8 > (MM_W | MM_X) || in->r[3] > UINT32_MAX
                        ? MM_E_RANGE
                        : (uint64_t)mm_region_new(&M, t, in->r[1], (uint32_t)(in->r[2] & 0xffu),
                                                  (unsigned)(in->r[2] >> 8), (uint32_t)in->r[3]);
        return 1;
    case MM_REQ_REGION_GROW: {
        uint32_t x = 0;
        out->r[0] = in->r[1] > UINT32_MAX
                        ? MM_E_RANGE
                        : (uint64_t)mm_region_grow(&M, t, (uint32_t)in->r[1], in->r[2], &x);
        out->r[1] = x;
        return 1;
    }
    case MM_REQ_REGION_FREE:
        out->r[0] = in->r[1] > UINT32_MAX ? MM_E_RANGE
                                          : (uint64_t)mm_region_free(&M, t, (uint32_t)in->r[1]);
        return 1;
    case MM_REQ_MAP_FILE:
        return map_file(t, in, out);
    case MM_REQ_SYNC: {
        uint32_t tok = tok_get();
        if (tok == 0) {
            out->r[0] = MM_E_NOMEM;
            return 1;
        }
        return maybe_wait(mm_sync(&M, t, in->r[1], in->r[2], tok), tok, out);
    }
    default: /* INIT, ADOPT and STATUS are the root's */
        out->r[0] = MM_E_STATE;
        return 1;
    }
}

/* A capability a message brought and nothing kept (MM_S_RX) let go. */
static void rx_clear(const struct j_msg *in)
{
    if (J_CAPS_COUNT(in->caps) != 0) {
        (void)j_cap_delete(MM_S_RX);
    }
}

void _start(void)
{
    struct j_msg m = {0};
    uint64_t e = j_recv(MM_S_EP, &m, J_FOREVER);
    for (;;) {
        struct j_msg out = {0};
        if (e == J_OK) {
            if (build_out) {
                (void)j_cap_delete(MM_S_BUILD); /* the last reply's builder: its holder's alone now */
                build_out = 0;
            }
            collect();
            int now = handle(&m, &out);
            rx_clear(&m);
            if (ready) {
                dispatch();
            }
            if (now) {
                m = out;
                e = j_reply_recv(MM_S_EP, &m, J_FOREVER);
                continue;
            }
        }
        m = (struct j_msg){0};
        e = j_recv(MM_S_EP, &m, J_FOREVER);
    }
}
