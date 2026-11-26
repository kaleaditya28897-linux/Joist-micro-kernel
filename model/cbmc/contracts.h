/* SPDX-License-Identifier: GPL-3.0-only */
/* contracts.h - CBMC function contracts for the split fault proofs (Phase 6;
 * cbmc/run.sh, OP/f). Included before every source (gcc's -include) only
 * in those runs, so nothing here reaches the kernel or the host tests.
 *
 * Operations 31-33 (decision 0027's fault, reply and reply_saved) never fit
 * in memory whole. Their routing code is proved here with heavy callees
 * replaced by their contracts (goto-instrument --dfcc main
 * --replace-call-with-contract F): at each call the contract's requires is
 * asserted, everything its assigns clause names is havocked (and nothing
 * else changes), and its ensures is assumed. So the proof covers every
 * behaviour of the real function that meets its contract, and is only as
 * sound as the contract: each contract below says what backs it, a CBMC
 * proof of the real function against it (--enforce-contract,
 * cbmc/harness_contracts.c, run.sh's C/NAME pieces) or only tests.
 *
 * The predicates read the kernel without changing it, and are written for
 * the small sizes of run.sh (one CPU is enough, more are allowed). */
#ifndef JOIST_CBMC_CONTRACTS_H
#define JOIST_CBMC_CONTRACTS_H

#include "internal.h"
#include "joist/core.h"

/* The predicates are specification, not kernel code: in the split proofs
 * their own array and pointer checks are left out (JOIST_CBMC_SPEC_CHECKS
 * keeps them), since each stub would otherwise carry a copy of every check
 * at every call. Every index in them is guarded by hand, and the contract
 * proofs (C/NAME), which run every check, run them with the checks on. */
#ifndef JOIST_CBMC_SPEC_CHECKS
#pragma CPROVER check push
#pragma CPROVER check disable "bounds"
#pragma CPROVER check disable "pointer"
#pragma CPROVER check disable "signed-overflow"
#pragma CPROVER check disable "undefined-shift"
#endif

/* ---- the run queues (sched.c; I14) ---- */

/* sched.c's can_run, with its index guarded: thread t is running, on a
 * context, and the context has time (or was due a refill). */
static inline int jc_can_run(const struct joist_kernel *k, uint32_t t)
{
    const struct joist_thread_rec *r = &k->th[t];
    if (r->state != JOIST_T_RUNNING || r->run_sc == 0 || r->run_sc > JOIST_MAX_OBJECTS) {
        return 0;
    }
    const struct joist_object *sc = &k->obj[r->run_sc - 1u];
    return sc->remaining != 0 || sc->refill_at <= k->tick_now;
}

/* I14: thread t belongs on a queue (it can run and is on no CPU). */
static inline int jc_want(const struct joist_kernel *k, uint32_t t)
{
    return k->th[t].state != JOIST_T_FREE && k->th[t].cpu == 0 && jc_can_run(k, t);
}

static inline uint32_t jc_home(const struct joist_kernel *k, uint32_t t)
{
#if JOIST_MAX_CPUS == 1
    (void)k;
    (void)t;
    return 0; /* (one CPU: every queue is its) */
#else
    return k->th[t].home < JOIST_MAX_CPUS ? k->th[t].home : 0u;
#endif
}

/* The lists' structure (check_sched's I14 walk, order aside): each list
 * well linked, its bit, head and tail agreeing, each member saying which
 * list it is on; and a thread says it is queued exactly when a list holds
 * it. Order, and who should be queued, are jc_rq_placed's. */
static inline int jc_rq_struct(const struct joist_kernel *k)
{
    uint32_t walked = 0;
    for (uint32_t c = 0; c < JOIST_MAX_CPUS; c++) {
        const struct joist_runq *q = &k->rq[c];
        uint32_t used = JOIST_PRIOS - (JOIST_PRIO_WORDS - 1u) * 64u;
        if (used < 64u && (q->bits[JOIST_PRIO_WORDS - 1u] >> used) != 0) {
            return 0;
        }
        for (uint32_t p = 0; p < JOIST_PRIOS; p++) {
            int bit = (int)((q->bits[p / 64u] >> (p % 64u)) & 1u);
            if (bit != (q->list[p].head != 0) || (q->list[p].head == 0) != (q->list[p].tail == 0)) {
                return 0;
            }
            uint32_t prev = 0;
            uint32_t cur = q->list[p].head;
            for (uint32_t n = 0; cur != 0; n++) {
                if (cur > JOIST_MAX_THREADS || n >= JOIST_MAX_THREADS) {
                    return 0;
                }
                const struct joist_thread_rec *r = &k->th[cur - 1u];
                if (r->rq_on != c + 1u || r->rq_prio != p || r->rq_prev != prev) {
                    return 0;
                }
                prev = cur;
                cur = r->rq_next;
                walked++;
            }
            if (q->list[p].tail != prev) {
                return 0;
            }
        }
    }
    uint32_t on = 0;
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        if (k->th[t].rq_on > JOIST_MAX_CPUS) {
            return 0;
        }
        on += k->th[t].rq_on != 0;
    }
    return on == walked;
}

/* Every thread outside `skip` (a bit per thread) is where it belongs: on a
 * queue exactly when it can run and is on no CPU, then on its home CPU's
 * list for its context's priority; and on each list the threads outside
 * skip are in order of place, strictly. (Threads in skip may be anywhere
 * the structure allows: noted to be filed, or being filed.) */
static inline int jc_rq_placed(const struct joist_kernel *k, uint32_t skip)
{
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        if ((skip >> t & 1u) != 0) {
            continue;
        }
        int w = jc_want(k, t);
        if (w != (k->th[t].rq_on != 0)) {
            return 0;
        }
        if (w && (k->th[t].rq_on != jc_home(k, t) + 1u ||
                  k->th[t].rq_prio != k->obj[k->th[t].run_sc - 1u].prio)) {
            return 0;
        }
    }
    for (uint32_t c = 0; c < JOIST_MAX_CPUS; c++) {
        for (uint32_t p = 0; p < JOIST_PRIOS; p++) {
            uint32_t cur = k->rq[c].list[p].head;
            int have = 0;
            uint64_t last = 0;
            for (uint32_t n = 0; cur != 0 && cur <= JOIST_MAX_THREADS && n < JOIST_MAX_THREADS;
                 n++) {
                const struct joist_thread_rec *r = &k->th[cur - 1u];
                if ((skip >> (cur - 1u) & 1u) == 0) {
                    if (have && last >= r->ready_seq) {
                        return 0;
                    }
                    have = 1;
                    last = r->ready_seq;
                }
                cur = r->rq_next;
            }
        }
    }
    return 1;
}

/* Every context a thread runs on is one (a scheduling context, of a
 * priority the queues have), so filing can index its list. */
static inline int jc_rq_contexts(const struct joist_kernel *k)
{
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        uint32_t s = k->th[t].run_sc;
        if (s > JOIST_MAX_OBJECTS || (s != 0 && (k->obj[s - 1u].type != JOIST_OBJ_SCHED ||
                                                 k->obj[s - 1u].prio >= JOIST_PRIOS))) {
            return 0;
        }
    }
    return 1;
}

/* Thread t's place is shared by no other thread that belongs on the same
 * list (else no order is strict): I14's "running threads share no place". */
static inline int jc_place_free(const struct joist_kernel *k, uint32_t t)
{
    if (!jc_want(k, t)) {
        return 1;
    }
    for (uint32_t u = 0; u < JOIST_MAX_THREADS; u++) {
        if (u != t && jc_want(k, u) && jc_home(k, u) == jc_home(k, t) &&
            k->obj[k->th[u].run_sc - 1u].prio == k->obj[k->th[t].run_sc - 1u].prio &&
            k->th[u].ready_seq == k->th[t].ready_seq) {
            return 0;
        }
    }
    return 1;
}

/* The threads noted under a hold (rq_pend), as bits; 0 if the notes are
 * malformed (jc_notes_ok says). */
static inline uint32_t jc_noted(const struct joist_kernel *k)
{
    uint32_t m = 0;
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        if (i < k->rq_npend && k->rq_pend[i] < JOIST_MAX_THREADS) {
            m |= 1u << k->rq_pend[i];
        }
    }
    return m;
}

/* The notes are well formed: no more than there is room for, each a
 * thread, and a thread marked noted is in them. */
static inline int jc_notes_ok(const struct joist_kernel *k)
{
    if (k->rq_npend > JOIST_MAX_THREADS) {
        return 0;
    }
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        if (i < k->rq_npend && k->rq_pend[i] >= JOIST_MAX_THREADS) {
            return 0;
        }
    }
    uint32_t m = jc_noted(k);
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        if (k->th[t].rq_dirty != 0 && (m >> t & 1u) == 0) {
            return 0;
        }
    }
    return 1;
}

static inline int jc_places_free(const struct joist_kernel *k)
{
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        if (!jc_place_free(k, t)) {
            return 0;
        }
    }
    return 1;
}

static inline int jc_no_dirty(const struct joist_kernel *k)
{
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        if (k->th[t].rq_dirty != 0) {
            return 0;
        }
    }
    return 1;
}

/* ---- joist__rq_file mid-operation (the unheld pieces, OP/f.u...) ----
 * Called without the hold, the filing runs while other threads may be out
 * of place (sc_giveback changes two threads, then files one), so its
 * contract can't ask that every other thread be where it belongs. This one
 * asks only that the lists be well formed and the contexts valid, and says
 * what filing t does to them: t ends where it belongs, in order with its
 * neighbours; every other thread stays on its list, at its priority, in the
 * same order among the others (the list read with t passed over); and the
 * links of threads on no list are untouched. Whether the lists are right
 * at the end is then the pieces' own check (group 5), not the contract's. */

/* What the frame below compares: before the call. */
struct jc_rq_snap {
    uint8_t on[JOIST_MAX_THREADS];
    uint8_t prio[JOIST_MAX_THREADS];
    uint32_t prev[JOIST_MAX_THREADS];
    uint32_t next[JOIST_MAX_THREADS];           /* on a list: the next, t passed over */
    uint32_t head[JOIST_MAX_CPUS][JOIST_PRIOS]; /* the same for the heads */
};

/* Thread link v (plus one), with t passed over. */
static inline uint32_t jc_skip(const struct joist_kernel *k, uint32_t v, uint32_t t)
{
    return v == t + 1u ? k->th[t].rq_next : v;
}

static inline void jc_rq_snap_take(const struct joist_kernel *k, uint32_t t, struct jc_rq_snap *s)
{
    for (uint32_t u = 0; u < JOIST_MAX_THREADS; u++) {
        s->on[u] = k->th[u].rq_on;
        s->prio[u] = k->th[u].rq_prio;
        s->prev[u] = k->th[u].rq_prev;
        s->next[u] = k->th[u].rq_on != 0 ? jc_skip(k, k->th[u].rq_next, t) : k->th[u].rq_next;
    }
    for (uint32_t c = 0; c < JOIST_MAX_CPUS; c++) {
        for (uint32_t p = 0; p < JOIST_PRIOS; p++) {
            s->head[c][p] = jc_skip(k, k->rq[c].list[p].head, t);
        }
    }
}

static inline int jc_rqm_pre(const struct joist_kernel *k, uint32_t t)
{
    return t < JOIST_MAX_THREADS && jc_rq_struct(k) && jc_rq_contexts(k);
}

static inline int jc_rqm_post(const struct joist_kernel *k, uint32_t t, const struct jc_rq_snap *s)
{
    if (!jc_rq_struct(k)) {
        return 0;
    }
    const struct joist_thread_rec *r = &k->th[t];
    int w = jc_want(k, t);
    if (w != (r->rq_on != 0) ||
        (w && (r->rq_on != jc_home(k, t) + 1u || r->rq_prio != k->obj[r->run_sc - 1u].prio))) {
        return 0;
    }
    if (r->rq_on != 0 && ((r->rq_prev != 0 && k->th[r->rq_prev - 1u].ready_seq > r->ready_seq) ||
                          (r->rq_next != 0 && k->th[r->rq_next - 1u].ready_seq < r->ready_seq))) {
        return 0;
    }
    if (r->rq_on == 0 && (s->on[t] != 0 ? r->rq_prev != 0 || r->rq_next != 0
                                        : r->rq_prev != s->prev[t] || r->rq_next != s->next[t])) {
        return 0;
    }
    for (uint32_t u = 0; u < JOIST_MAX_THREADS; u++) {
        if (u == t) {
            continue;
        }
        const struct joist_thread_rec *v = &k->th[u];
        if (v->rq_on != s->on[u] || v->rq_prio != s->prio[u]) {
            return 0;
        }
        if (v->rq_on != 0 ? jc_skip(k, v->rq_next, t) != s->next[u]
                          : v->rq_prev != s->prev[u] || v->rq_next != s->next[u]) {
            return 0;
        }
    }
    for (uint32_t c = 0; c < JOIST_MAX_CPUS; c++) {
        for (uint32_t p = 0; p < JOIST_PRIOS; p++) {
            if (jc_skip(k, k->rq[c].list[p].head, t) != s->head[c][p]) {
                return 0;
            }
        }
    }
    return 1;
}

#ifndef JOIST_CBMC_SPEC_CHECKS
#pragma CPROVER check pop
#endif

/* The queue fields of every thread record, for the assigns clauses (the
 * sizes of run.sh: at most three threads, one CPU). */
#define JC_RQ_TH(i) k->th[i].rq_on, k->th[i].rq_prio, k->th[i].rq_prev, k->th[i].rq_next
#if JOIST_MAX_THREADS == 1
#define JC_RQ_THREADS JC_RQ_TH(0)
#define JC_RQ_DIRTY   k->th[0].rq_dirty
#elif JOIST_MAX_THREADS == 2
#define JC_RQ_THREADS JC_RQ_TH(0), JC_RQ_TH(1)
#define JC_RQ_DIRTY   k->th[0].rq_dirty, k->th[1].rq_dirty
#elif JOIST_MAX_THREADS == 3
#define JC_RQ_THREADS JC_RQ_TH(0), JC_RQ_TH(1), JC_RQ_TH(2)
#define JC_RQ_DIRTY   k->th[0].rq_dirty, k->th[1].rq_dirty, k->th[2].rq_dirty
#else
#error "contracts.h: the assigns clauses are written for at most three threads"
#endif

/* The contracts' clauses, as functions: the DFCC contracts below (proved
 * against the real functions) and the stubs that stand in for them in the
 * split proofs (cbmc/stubs.c) use the same ones. */
static inline int jc_rq_file_pre(const struct joist_kernel *k, uint32_t t)
{
    return t < JOIST_MAX_THREADS && jc_rq_struct(k) && jc_notes_ok(k) && jc_rq_contexts(k) &&
           jc_rq_placed(k, jc_noted(k) | 1u << t) && jc_place_free(k, t);
}

static inline int jc_rq_file_post(const struct joist_kernel *k, uint32_t t)
{
    return jc_rq_struct(k) && (jc_noted(k) == 0 ? jc_rq_placed(k, 0)
                                                : jc_rq_placed(k, jc_noted(k) | 1u << t) &&
                                                      jc_want(k, t) == (k->th[t].rq_on != 0));
}

static inline int jc_flush_pre(const struct joist_kernel *k)
{
    return k->rq_hold == 0 && jc_notes_ok(k) && jc_rq_struct(k) && jc_rq_contexts(k) &&
           jc_rq_placed(k, jc_noted(k)) && jc_places_free(k);
}

static inline int jc_flush_post(const struct joist_kernel *k)
{
    return jc_rq_struct(k) && jc_rq_placed(k, 0) && jc_no_dirty(k) && k->rq_npend == 0;
}

/* joist__rq_file(k, t): put thread t where it belongs now.
 *   requires: the lists well formed; every thread but t and those noted
 *     under a hold where it belongs; contexts valid; t's place unshared.
 *   assigns: the lists and every record's links (a thread's neighbours
 *     change when it moves), the walk counter. Nothing else: not the notes.
 *   ensures: the lists well formed; with nothing noted, every thread where
 *     it belongs; with notes (a hold whose notes ran out of room), every
 *     thread but t and the noted ones where it belongs, and t queued
 *     exactly when it should be.
 * Backed by: --enforce-contract on the real joist__rq_file (run.sh piece
 * C/rqfile), a proof. */
#if defined(JOIST_CBMC_CONTRACT) && JOIST_CBMC_CONTRACT == 3
/* The mid-operation contract (above), C/rqfilem: the requires and the
 * assigns here, the ensures (which compares with the state before) asserted
 * by harness_contracts.c around the call. Backed by: that proof. */
void joist__rq_file(struct joist_kernel *k, uint32_t t) __CPROVER_requires(jc_rqm_pre(k, t))
    __CPROVER_assigns(k->rq, JC_RQ_THREADS, k->rq_walks);
#else
void joist__rq_file(struct joist_kernel *k, uint32_t t) __CPROVER_requires(jc_rq_file_pre(k, t))
    __CPROVER_assigns(k->rq, JC_RQ_THREADS, k->rq_walks) __CPROVER_ensures(jc_rq_file_post(k, t));
#endif

/* joist__sched_flush(k), from joist_sched_settle (hold already 0): file
 * every noted thread.
 *   requires: the notes well formed; the lists well formed; every thread
 *     not noted where it belongs; contexts valid; no two threads that
 *     belong on one list share a place.
 *   assigns: the lists, every record's links and mark, the count of notes,
 *     the walk counter.
 *   ensures: the lists well formed, every thread where it belongs, nothing
 *     noted.
 * Backed by: --enforce-contract on the real joist__sched_flush (run.sh
 * piece C/flush), a proof. */
void joist__sched_flush(struct joist_kernel *k) __CPROVER_requires(jc_flush_pre(k))
    __CPROVER_assigns(k->rq, JC_RQ_THREADS, JC_RQ_DIRTY, k->rq_npend, k->rq_walks)
        __CPROVER_ensures(jc_flush_post(k));

#endif
