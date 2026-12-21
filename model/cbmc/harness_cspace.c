/* SPDX-License-Identifier: GPL-3.0-only */
/* harness_cspace.c - CBMC harness for the capability space (plan §8.1;
 * Phase 1, follow-on to work item 8). Run by `make cbmc` (cbmc/run.sh).
 *
 * Two modes. With JOIST_CBMC_INDUCTIVE (what `make cbmc` runs), a
 * preservation proof: from *any* kernel state joist_check_invariants accepts,
 * one operation with arbitrary arguments, at tiny table sizes. Without it,
 * every sequence of JOIST_CBMC_STEPS operations from boot. Either way every
 * argument is nondeterministic (out-of-range values included). After each
 * step it asserts:
 *
 *   - joist_check_invariants() finds nothing (I1, I3, I4, I5, I8 structure,
 *     task and quota conservation, 0013);
 *   - I8 directly: a derived, minted or granted capability has no right its
 *     source lacks.
 *
 * ("A failed operation changes nothing" is left to the property tests, which
 * compare the whole state against shadow models after every step; a
 * byte-wise comparison of the kernel struct costs CBMC more than everything
 * else here. Operation 36, thread_set_tls, is the exception: the call is so
 * small that the comparison is affordable, and "nothing but the base
 * changes" is what its proof is for: 1 072 s, 7.5 GB, 2026-12-02.)
 *
 * CBMC also checks every array access, pointer and shift on the way, and
 * --unwinding-assertions makes it fail if any loop needed more unwinding than
 * it was given, so a pass is a proof up to the bound. */
#include "internal.h"
#include "joist/core.h"

#include <stddef.h>
#include <string.h>

#ifndef JOIST_CBMC_STEPS
#define JOIST_CBMC_STEPS 3
#endif

unsigned joist__cbmc_line; /* internal.h: the last invariant check that fired */
#if defined(JOIST_CBMC_GROUP) && JOIST_CBMC_GROUP == 1
unsigned jc_cspace_part(const struct joist_kernel *k, char *msg, unsigned msglen); /* cbmc/run.sh */
#endif
unsigned nondet_unsigned(void);
uint64_t nondet_u64(void);
struct joist_kernel nondet_kernel(void);

static struct joist_kernel k;
static uint64_t query[JOIST_QUERY_MAX]; /* map_query's answer (op 16) */
#if defined(JOIST_CBMC_OP) && JOIST_CBMC_OP == 36
static struct joist_kernel k0; /* the state before thread_set_tls (op 36) */
#endif

/* Physical memory, as far as the core sees it (0020, 0021): the pages that
 * hooks.page reaches, holding the page tables' nodes. A node uses only its
 * first JOIST_PT_ENTRIES words (run.sh builds them small), so a page here is
 * that many; the hardware tables paired with the nodes are the kernel's
 * (kernel/mem/vm.c) and never read by the core. */
#ifndef JOIST_CBMC_SIM_PAGES
#define JOIST_CBMC_SIM_PAGES 8u
#endif
#define SIM_BASE 16u /* the first page number simulated */
static uint64_t sim[JOIST_CBMC_SIM_PAGES][JOIST_PT_ENTRIES];

static void *sim_page(void *ctx, uint64_t pfn)
{
    (void)ctx;
    return pfn >= SIM_BASE && pfn - SIM_BASE < JOIST_CBMC_SIM_PAGES ? sim[pfn - SIM_BASE] : NULL;
}

#ifdef JOIST_CBMC_TABLES
/* Every page a live space's tables hold, as a node (its shadow and its
 * hardware page) or on its free list, is held once. The kernel makes it so
 * (take_page hands out each lent page once), but I12's check doesn't look,
 * since that takes storage or time growing with the tables; here, where
 * the tables are tiny, it is assumed of the state before and asserted of
 * the one after. A page is marked as it is met: met twice, or outside the
 * simulated memory (where no lent page is), it fails. Frames don't overlap
 * (I12), so one set of marks serves every space. */
_Static_assert(JOIST_PT_LEVELS == 3u, "the walk below is written for three levels");
static unsigned char held[JOIST_CBMC_SIM_PAGES];

static int hold(uint64_t pfn)
{
    if (pfn < SIM_BASE || pfn - SIM_BASE >= JOIST_CBMC_SIM_PAGES || held[pfn - SIM_BASE]) {
        return 0;
    }
    held[pfn - SIM_BASE] = 1;
    return 1;
}

static int pages_distinct(void)
{
    __CPROVER_array_set(held, 0);
    int ok = 1;
    for (uint32_t s = 0; s < JOIST_MAX_CSPACES; s++) {
        const struct joist_cspace_state *st = &k.cs[s];
        if (!st->live) {
            continue;
        }
        for (unsigned t2 = 0; t2 < JOIST_PT_TOP; t2++) {
            uint64_t e2 = st->pt_top[t2];
            if (e2 == 0) {
                continue;
            }
            ok &= hold(JOIST_PT_SHADOW(e2)) & hold(JOIST_PT_HW(e2));
            const uint64_t *n2 = sim_page(NULL, JOIST_PT_SHADOW(e2));
            for (unsigned t1 = 0; n2 != NULL && t1 < JOIST_PT_ENTRIES; t1++) {
                uint64_t e1 = n2[t1];
                if (e1 == 0) {
                    continue;
                }
                ok &= hold(JOIST_PT_SHADOW(e1)) & hold(JOIST_PT_HW(e1));
                const uint64_t *n1 = sim_page(NULL, JOIST_PT_SHADOW(e1));
                for (unsigned t0 = 0; n1 != NULL && t0 < JOIST_PT_ENTRIES; t0++) {
                    uint64_t e0 = n1[t0];
                    if (e0 != 0) {
                        ok &= hold(JOIST_PT_SHADOW(e0)) & hold(JOIST_PT_HW(e0));
                    }
                }
            }
        }
        uint64_t p = st->pt_free;
        for (unsigned i = 0; p != 0 && i <= JOIST_CBMC_SIM_PAGES; i++) { /* cbmc: free walk */
            ok &= hold(p - 1u);
            const uint64_t *fp = sim_page(NULL, p - 1u);
            p = fp != NULL ? fp[0] : 0;
        }
    }
    return ok;
}
#endif

#ifdef JOIST_CBMC_ROUTES
/* Decision 0027's fault routes (operations 30-34). A slot (plus one) of
 * space cs that a fault would use: an endpoint capability with SEND, alive
 * (fault.c's handler_ep). */
static int usable(uint32_t cs, uint32_t slot1)
{
    const struct joist_cap *c = slot1 == 0 ? NULL : joist__slot_c(&k, cs, slot1 - 1u);
    return c != NULL && c->obj != 0 && c->type == JOIST_OBJ_ENDPOINT &&
           (c->rights & JOIST_R_SEND) != 0 && !k.obj[c->obj - 1u].dead;
}

/* Thread t has somewhere for a fault to go (its exception handler; for a
 * page fault, its pager too), or is the root's, whose fault with nowhere to
 * go ends only the thread. The proofs assume it: a task ended for want of a
 * handler is task destruction (operation 6), whose formula doesn't fit
 * (Makefile); the property tests cover it. */
static int routed(uint32_t t, int page)
{
    const struct joist_thread_rec *r = &k.th[t];
    return k.root == r->cs + 1u || usable(r->cs, r->fault_slot) ||
           usable(r->cs, k.cs[r->cs].fault_slot) || (page && usable(r->cs, k.cs[r->cs].pager_slot));
}
#endif

#ifdef JOIST_CBMC_RENDEZVOUS
/* The endpoint (plus one) a fault of thread t goes to (fault.c's choice:
 * for a page fault the pager, if usable; else the thread's exception
 * handler, else its task's), or 0 if none: for the split by rendezvous. */
static uint32_t fault_ep(uint32_t t, int page)
{
    const struct joist_thread_rec *r = &k.th[t];
    uint32_t s = page && usable(r->cs, k.cs[r->cs].pager_slot) ? k.cs[r->cs].pager_slot
                 : usable(r->cs, r->fault_slot)                ? r->fault_slot
                 : usable(r->cs, k.cs[r->cs].fault_slot)       ? k.cs[r->cs].fault_slot
                                                               : 0;
    return s == 0 ? 0 : joist__slot_c(&k, r->cs, s - 1u)->obj;
}

/* The split itself (cbmc/run.sh, OP/f.qN): the fault's endpoint has
 * receivers waiting (1, the rendezvous: delivery, a wake-up, a loan) or
 * not (0: the fault queues, or there is no endpoint). */
static void rendezvous(uint32_t ep)
{
    int q = ep != 0 && k.obj[ep - 1u].qkind == JOIST_Q_RECEIVERS;
    __CPROVER_assume(q == JOIST_CBMC_RENDEZVOUS);
}
#endif

static uint32_t any(uint32_t n)
{
    uint32_t v = nondet_unsigned();
    __CPROVER_assume(v <= n); /* n itself is one past a valid index */
    return v;
}

int main(void)
{
#ifdef JOIST_CBMC_INDUCTIVE
    /* Preservation: any state the invariant check accepts, with nothing
     * pending, then one operation (JOIST_CBMC_STEPS = 1). A counterexample
     * is either a bug or a missing invariant: a state the check accepts that
     * no execution reaches. */
    k = nondet_kernel();
    /* The host model has no kernel hooks (struct joist_hooks): an arbitrary
     * state would otherwise call arbitrary function pointers. The kernel's
     * hooks are tested by the executor's recorded shadow and by booting.
     * With page tables (JOIST_CBMC_TABLES) the page hook is the harness's:
     * the simulated memory above, of any contents. Without, it stays NULL:
     * no table page is reached there, and CBMC proves it (a call through a
     * pointer with no target is a failed check under --pointer-check), at a
     * fraction of the cost of the simulated memory. */
    k.hooks = (struct joist_hooks){0};
#ifdef JOIST_CBMC_TABLES
    k.hooks.page = sim_page;
    __CPROVER_havoc_object(sim);
    /* Page tables, lent pages and mappings of any shape the check accepts,
     * in frames lent within the simulated memory (what space_donate checks
     * of the frames it takes: their first and last pages reachable). */
    for (uint32_t o = 0; o < JOIST_MAX_OBJECTS; o++) {
        const struct joist_object *f = &k.obj[o];
        __CPROVER_assume(f->lent == 0 ||
                         (f->base >= SIM_BASE && f->npages <= JOIST_CBMC_SIM_PAGES &&
                          f->base - SIM_BASE <= JOIST_CBMC_SIM_PAGES - f->npages));
    }
    __CPROVER_assume(pages_distinct());
#else
    /* No page tables, lent pages or mappings (0020, 0021): the operations
     * proved this way touch them only through a condemned frame's sweep,
     * proved with the tables (JOIST_CBMC_TABLES, the mapping operations). */
    for (uint32_t s = 0; s < JOIST_MAX_CSPACES; s++) {
        struct joist_cspace_state *st = &k.cs[s];
        for (unsigned i = 0; i < JOIST_PT_TOP; i++) {
            st->pt_top[i] = 0;
        }
        st->lent_first = 0;
        st->pt_free = 0;
        st->pt_avail = 0;
        st->pt_used = 0;
        st->tsweep = 0;
    }
    for (uint32_t o = 0; o < JOIST_MAX_OBJECTS; o++) {
        k.obj[o].mapcount = 0;
        k.obj[o].lent = 0;
        k.obj[o].lent_next = 0;
        k.obj[o].water = 0;
    }
    k.frames_dying = 0;
    k.fsweep = 0;
    k.fround = 0;
#endif
#ifdef JOIST_CBMC_FIXED
    /* 0027's fault proofs (31-33) have one space, the root's, and their
     * threads in it, set as constants: a fault with nowhere to go then
     * ends only its thread, and CBMC sees the branch that destroys a task
     * (operation 6's cascade, which never fit) can't be taken, rather than
     * building it and leaving the solver to rule it out. */
    _Static_assert(JOIST_MAX_CSPACES == 1u, "the fault proofs have the root's space alone");
    k.root = 1;
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        k.th[i].cs = 0;
    }
#endif
#ifdef JOIST_CBMC_SPLIT
    /* The split fault proofs (cbmc/run.sh, OP/f): fields the invariants
     * force to one value are given it, so that CBMC's symbolic execution,
     * which doesn't prune by assumptions, knows it (I14: no hold on the
     * queues between operations, nothing noted). The same states as the
     * assumption below allows, no fewer. */
    k.rq_hold = 0;
    k.rq_npend = 0;
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        k.th[i].rq_dirty = 0;
    }
#if defined(JOIST_CBMC_CROUTE) && JOIST_CBMC_OP == 32 && defined(JOIST_CBMC_FIXED)
    /* Reply's split by the caller's route (OP/f.cN), made constant: thread
     * 1 answers (below), holding thread 0's call on route N (0-3), or
     * holding none (4). With the split's assumption below, the same states
     * as that assumption alone allows. */
    k.th[1].reply_to = JOIST_CBMC_CROUTE == 4 ? 0u : 1u;
    if (JOIST_CBMC_CROUTE != 4) {
        k.th[0].fault_route = JOIST_CBMC_CROUTE;
    }
#endif
#if defined(JOIST_CBMC_CROUTE) && JOIST_CBMC_OP == 33 && defined(JOIST_CBMC_FIXED) && \
    JOIST_CBMC_CROUTE != 4
    /* The same for reply_saved (the unheld pass, 33/f.u...v2.cN, too large
     * whole): the caller, thread 0 (FIXED, below), on route N. Only its
     * route is made constant (which object holds the reply is not): with
     * the assumption below, the same states. */
    k.th[0].fault_route = JOIST_CBMC_CROUTE;
#endif
#if defined(JOIST_CBMC_RSLOT) && JOIST_CBMC_OP == 33 && defined(JOIST_CBMC_FIXED)
    /* And reply_saved's caller itself made a constant (33/f...sA.oN; the
     * route alone wasn't enough, the caller being read from the object):
     * the operation's slot a is A, holding a reply capability to object
     * N, which is bound to thread 0. Over A = 0, 1 and N = 0-2, with the
     * no-caller piece (.c4), every case: a caller is thread 0 (FIXED) and
     * is found only through such a capability. Slot 1 lies in the one
     * leaf there can be. Assigned before the invariants are assumed, so
     * the rest of the state is any that fits. */
#if JOIST_CBMC_RSLOT == 0
    struct joist_cap *rcap = &k.cs[0].slot[0];
#else
    k.cs[0].leaf[JOIST_CBMC_RSLOT / JOIST_CNODE_LEAF] = 1u;
    struct joist_cap *rcap = &k.leaf[0].slot[JOIST_CBMC_RSLOT % JOIST_CNODE_LEAF];
#endif
    rcap->obj = JOIST_CBMC_ROBJ + 1u;
    rcap->type = JOIST_OBJ_REPLY;
    k.obj[JOIST_CBMC_ROBJ].type = JOIST_OBJ_REPLY;
    k.obj[JOIST_CBMC_ROBJ].target = 1u;
#endif
#endif
    __CPROVER_assume(joist_check_invariants(&k, NULL, 0) == 0);
    /* The place-in-line counter (64 bits, one step per wake-up or turn)
     * hasn't wrapped: that takes 2^64 steps, centuries at one a nanosecond.
     * An assumption of the proofs, not a check of the kernel's. */
    __CPROVER_assume(k.ready_seq < UINT64_MAX / 2u);
#ifdef JOIST_CBMC_SPLIT
    /* (A queue's kind is one there is: the invariant check says so since
     * the owner's answer of 2026-11-24; CBMC had found it accepted any
     * on an endpoint, 31/f.k1.g2, 2026-11-23. No assumption now.)
     * No thread's call count (64 bits, as ready_seq's above, since the
     * owner's answer of 2026-11-24) has wrapped, so no reply capability,
     * stale or not, names a call still to come: its sequence is at most
     * its caller's call_seq. At 32 bits it wrapped after 2^32 calls through
     * one thread slot, and a stale reply capability matched a new call
     * again (CBMC, 31/f.k7.g2, 2026-11-23: a saved reply object one ahead
     * of its caller became a second valid reply capability when a fault
     * call was delivered; I6). At 64 bits that takes 2^64 calls: an
     * assumption of the proofs, as ready_seq's is. */
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        const struct joist_thread_rec *h = &k.th[t];
        __CPROVER_assume(h->call_seq < UINT64_MAX / 2u);
        __CPROVER_assume(h->reply_to == 0 || h->reply_to > JOIST_MAX_THREADS ||
                         h->reply_seq <= k.th[h->reply_to - 1u].call_seq);
    }
    for (uint32_t o = 0; o < JOIST_MAX_OBJECTS; o++) {
        const struct joist_object *ro = &k.obj[o];
        __CPROVER_assume(ro->type != JOIST_OBJ_REPLY || ro->target == 0 ||
                         ro->target > JOIST_MAX_THREADS ||
                         ro->rseq <= k.th[ro->target - 1u].call_seq);
    }
#endif
#ifdef JOIST_CBMC_NO_BUFFERS
    /* 0025's receiving and waiting proofs (cbmc/run.sh): no thread has an
     * IPC buffer, so no message words are copied (512 words would not fit
     * the formula in memory). Buffers are the unit and property tests'. */
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        __CPROVER_assume(k.th[i].ipc_buf == 0);
    }
#endif
#else
    joist_cspace root;
    joist_init(&k);
    __CPROVER_assert(joist_boot(&k, 6, &root) == JOIST_OK, "boot");
#endif

    for (unsigned step = 0; step < JOIST_CBMC_STEPS; step++) {
#ifdef JOIST_CBMC_OP
        uint32_t op = JOIST_CBMC_OP;
#else
        uint32_t op = any(8);
#endif
        uint32_t cs = any(JOIST_MAX_CSPACES);
        uint32_t to = any(JOIST_MAX_CSPACES);
#if defined(JOIST_CBMC_RSLOT) && JOIST_CBMC_OP == 33 && defined(JOIST_CBMC_FIXED)
        uint32_t a = JOIST_CBMC_RSLOT; /* (33/f...sA, above) */
#else
        uint32_t a = any(JOIST_CSPACE_SLOTS);
#endif
        uint32_t b = any(JOIST_CSPACE_SLOTS);
        joist_rights mask = (joist_rights)any(15);
        joist_badge badge = nondet_u64();
        uint32_t done = 0;
        uint32_t skipped = 0;
        /* Pages, offsets and permissions for the mapping calls, any value. */
        uint64_t off = nondet_u64();
        uint64_t n = nondet_u64();
        uint64_t va = nondet_u64();
        uint64_t off2 = nondet_u64();
        unsigned perms = nondet_unsigned();
        joist_err e;
#ifdef JOIST_CBMC_ROUTES
        /* Each thread's fault route before the operation (0027). */
        uint8_t route0[JOIST_MAX_THREADS];
        for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
            route0[i] = k.th[i].fault_route;
        }
        /* The faulting (or answering) thread fixed (JOIST_CBMC_FIXED,
         * cbmc/run.sh): with two threads in an arbitrary state the two are
         * interchangeable, so thread 0 faulting and thread 1 answering
         * cover every case, and CBMC no longer carries the indices
         * symbolically (with them nondeterministic, 31-33 exhausted 11 GB). */
#ifdef JOIST_CBMC_FIXED
        uint32_t ft = JOIST_CBMC_OP == 31 ? 0u : 1u;
#else
        uint32_t ft = any(JOIST_MAX_THREADS);
#endif
        uint32_t caller = 0;
        int paged = 0;
#if defined(JOIST_CBMC_KIND) && JOIST_CBMC_KIND == 7
        /* 31's split by kind (OP/f.kN): 7, any kind but a page fault (the
         * code treats them alike); the others, that kind alone. */
        uint64_t fkind = any(6);
        __CPROVER_assume(fkind != JOIST_FAULT_PAGE);
#elif defined(JOIST_CBMC_KIND)
        uint64_t fkind = JOIST_CBMC_KIND;
#else
        uint64_t fkind = any(6);
#endif
        struct joist_msg rm = {0};
#ifdef JOIST_CBMC_VERDICT
        rm.r[0] = JOIST_CBMC_VERDICT; /* 32/33's split by verdict (OP/f.vN) */
#else
        rm.r[0] = any(3); /* RESUME, terminate (1), PASS, ... */
#endif
        rm.r[1] = nondet_u64();
#endif

#ifdef JOIST_CBMC_SENDERS
        /* Split a receive's proof (cbmc/run.sh, OP/s and OP/n): slot a of
         * space 0 is an endpoint with callers queued (1), or it isn't (0).
         * The two cover every case. */
        {
            const struct joist_cap *q = joist__slot_c(&k, 0, a);
            int senders = q != NULL && q->obj != 0 && q->type == JOIST_OBJ_ENDPOINT &&
                          k.obj[q->obj - 1u].qkind == JOIST_Q_SENDERS;
            __CPROVER_assume(senders == JOIST_CBMC_SENDERS);
        }
#endif
#ifdef JOIST_CBMC_SLOT_TYPE
        /* Split one operation's proof by the type of the capability in slot
         * a (JOIST_OBJ_NONE also covers out-of-range and empty slots), so
         * each piece is a smaller problem; together the pieces cover every
         * case. */
        const struct joist_cap *sa = cs < JOIST_MAX_CSPACES ? joist__slot_c(&k, cs, a) : NULL;
        if (JOIST_CBMC_SLOT_TYPE == JOIST_OBJ_NONE) {
            __CPROVER_assume(sa == NULL || sa->obj == 0);
        } else {
            __CPROVER_assume(sa != NULL && sa->obj != 0 && sa->type == JOIST_CBMC_SLOT_TYPE);
        }
#endif

        /* 0033: each index's generation and type before the operation. */
        uint32_t gen0[JOIST_MAX_OBJECTS];
        uint8_t type0[JOIST_MAX_OBJECTS];
        for (uint32_t i = 0; i < JOIST_MAX_OBJECTS; i++) {
            gen0[i] = k.obj_gen[i];
            type0[i] = k.obj[i].type;
        }

#if defined(JOIST_CBMC_OP) && JOIST_CBMC_OP == 36
        k0 = k;
        uint64_t base = nondet_u64();
#endif
        switch (op) {
        case 0:
            e = joist_obj_create(&k, cs, (joist_obj_type)any(JOIST_OBJ_REPLY), b);
            break;
        case 1:
            e = joist_cap_derive(&k, cs, a, b, mask);
            break;
        case 2:
            e = joist_cap_mint(&k, cs, a, b, mask, badge);
            break;
        case 3:
            e = joist_cap_delete(&k, cs, a);
            break;
        case 4:
            e = joist__cap_grant(&k, cs, a, to, b, mask);
            break;
        case 5:
            e = joist_task_create(&k, cs, any(3), b);
            break;
        case 7:
        {
            /* 0036: for nobody (cs's own table), or for the task slot a
             * names, which may be cs itself. One leaf and one unit of the
             * space grown, nothing of the other; only through CONTROL. */
            uint32_t leaf = any(JOIST_CNODE_ROOT);
            joist_slot ts = any(1) == 0 ? JOIST_SLOT_NONE : a;
            const struct joist_cap *tc = cs < JOIST_MAX_CSPACES ? joist__slot_c(&k, cs, a) : NULL;
            int ctl = tc != NULL && tc->obj != 0 && tc->type == JOIST_OBJ_TASK &&
                      (tc->rights & JOIST_R_CONTROL) != 0 && !k.obj[tc->obj - 1u].dead;
            uint32_t target = ts == JOIST_SLOT_NONE ? cs + 1u : ctl ? k.obj[tc->obj - 1u].target : 0;
            uint32_t q0[JOIST_MAX_CSPACES];
            uint32_t c0[JOIST_MAX_CSPACES];
            uint32_t l0[JOIST_MAX_CSPACES];
            for (uint32_t i = 0; i < JOIST_MAX_CSPACES; i++) {
                q0[i] = k.cs[i].quota;
                c0[i] = k.cs[i].charged;
                l0[i] = leaf < JOIST_CNODE_ROOT ? k.cs[i].leaf[leaf] : 0;
            }
            e = joist_cspace_grow_task(&k, cs, leaf, ts);
            __CPROVER_assert(e != JOIST_OK || ts == JOIST_SLOT_NONE || ctl,
                             "0036: another task's table grown only through CONTROL over it");
            __CPROVER_assert(e != JOIST_OK || (leaf != 0 && leaf < JOIST_CNODE_ROOT),
                             "0036: a leaf of the table");
            for (uint32_t i = 0; i < JOIST_MAX_CSPACES; i++) {
                uint32_t one = e == JOIST_OK && target == i + 1u ? 1u : 0u;
                __CPROVER_assert(k.cs[i].quota == q0[i] - one && k.cs[i].charged == c0[i] + one,
                                 "0036: the target pays, nobody else");
                __CPROVER_assert(leaf >= JOIST_CNODE_ROOT ||
                                     (one ? l0[i] == 0 && k.cs[i].leaf[leaf] != 0 : k.cs[i].leaf[leaf] == l0[i]),
                                 "0036: the target's table gains the leaf, no other changes");
            }
            break;
        }
        case 8:
            e = joist_cspace_shrink(&k, cs, any(JOIST_CNODE_ROOT));
            break;
        /* Decision 0022. Not in the Makefile's CBMC_OPS yet: run them with
         * `make cbmc CBMC_OPS="9 10"`. The batch's loop is bounded by the
         * table here (JOIST_CSPACE_SLOTS), whatever count says. */
        case 9:
            e = joist_obj_kill(&k, cs, a);
            break;
        case 10:
            e = joist_cap_copy_batch(&k, cs, a, b, any(JOIST_COPY_BATCH + 1u), mask,
                                     any(JOIST_COPY_RECV + 1u), &done, &skipped);
            break;
        /* Decisions 0020 and 0021, with the page tables (JOIST_CBMC_TABLES):
         * a is the frame (or for unmap_range and protect the task), b the
         * task (or for space_donate the frame), to the old frame of a
         * conditional map. */
        case 11:
            e = joist_map(&k, cs, a, off, n, b, va, perms);
            break;
        case 12:
            e = joist_map_replace(&k, cs, a, off, n, b, va, perms, to, off2);
            break;
        case 13:
            e = joist_unmap_range(&k, cs, a, va, n);
            break;
        case 14:
            e = joist_protect(&k, cs, a, va, n, perms);
            break;
        case 15:
            e = joist_space_donate(&k, cs, a, b);
            break;
        case 16:
            /* map_query (0020, amended): b the frame named, or none. */
            if (any(1) == 0) {
                b = JOIST_SLOT_NONE;
            }
            e = joist_map_query(&k, cs, a, va, n, b, query);
            break;
        /* Decision 0025, the fallback context: the calls that bind and
         * unbind one, and those whose paths now take or drop it (receiving
         * and waiting give a loan back; a timeout wakes a thread). Run with
         * two threads (cbmc/run.sh), so a loan can stand. */
        case 17:
            e = joist_sc_bind_fallback(&k, cs, a, b);
            break;
        case 18:
            e = joist_sc_unbind(&k, cs, a);
            break;
        case 19:
            e = joist_recv(&k, any(JOIST_MAX_THREADS), a, any(1) == 0 ? 0 : nondet_u64());
            break;
        case 20:
            e = joist_wait(&k, any(JOIST_MAX_THREADS), a, any(1) == 0 ? 0 : nondet_u64());
            break;
        case 21:
            joist_tick(&k, nondet_u64());
            e = JOIST_OK;
            break;
        /* Decision 0030, regions, with the page tables (JOIST_CBMC_TABLES):
         * a is the region (for region_create, the task), b the frame (for
         * region_create, the slot the region goes in). */
        case 22:
            e = joist_region_create(&k, cs, a, va, any(JOIST_REGION_TABLES + 1u), perms, b);
            break;
        case 23:
            e = joist_region_add(&k, cs, a, b, off, n, &done);
            break;
        case 24:
            e = joist_region_map(&k, cs, a, any(JOIST_REGION_EXTENTS), off, n, va, perms);
            break;
        case 25:
            e = joist_region_unmap(&k, cs, a, va, n);
            break;
        case 26:
            e = joist_region_protect(&k, cs, a, va, n, perms);
            break;
        /* Decision 0032, bulk data through the caller's windows, with the
         * page tables and two threads: the invariants hold after each, and
         * a copy reports no more bytes than asked. (That a copy changes
         * nothing the kernel holds, and which bytes it moves, are the unit
         * and property tests', test_window.c: a comparison of the state
         * before and after is a formula CBMC didn't finish in 15 minutes,
         * nor 46 for the whole state, 2026-11-14.) */
        case 27:
            e = joist_thread_window(&k, any(JOIST_MAX_THREADS), perms, va, n);
            break;
        case 28:
        case 29: {
            joist_thread t = any(JOIST_MAX_THREADS);
            joist_slot slot = any(1) == 0 ? JOIST_SLOT_NONE : a;
            uint64_t got = 0;
            e = op == 28 ? joist_reply_read(&k, t, slot, off, va, n, &got)
                         : joist_reply_write(&k, t, slot, off, off2, n, &got);
            __CPROVER_assert(e != JOIST_OK || got <= n, "no more than asked");
            break;
        }
#ifdef JOIST_CBMC_ROUTES
        /* Decision 0027: the pager's call, the routing of a fault, and the
         * fault replies (resume, terminate, PASS) through a reply held and
         * a saved one; an abort of a fault call. With two threads
         * (cbmc/run.sh) and no IPC buffers: the pass carries no words. */
        case 30:
            e = joist_task_set_pager(&k, cs, a, any(1) == 0 ? JOIST_SLOT_NONE : b, nondet_unsigned());
            break;
        case 31:
            __CPROVER_assume(ft < JOIST_MAX_THREADS && k.th[ft].state == JOIST_T_RUNNING &&
                             routed(ft, fkind == JOIST_FAULT_PAGE));
            paged = fkind == JOIST_FAULT_PAGE && usable(k.th[ft].cs, k.cs[k.th[ft].cs].pager_slot);
#ifdef JOIST_CBMC_ROUTE
            /* Split by route (cbmc/run.sh, 31/r1-3): to the pager, to the
             * exception handler, or nowhere (the root's thread). Together
             * they cover every case routed() admits. */
            {
                const struct joist_thread_rec *fr = &k.th[ft];
                int eh = usable(fr->cs, fr->fault_slot) || usable(fr->cs, k.cs[fr->cs].fault_slot);
                int route = paged ? 1 : eh ? 2 : 3;
                __CPROVER_assume(route == JOIST_CBMC_ROUTE);
            }
#endif
#ifdef JOIST_CBMC_RENDEZVOUS
            rendezvous(fault_ep(ft, fkind == JOIST_FAULT_PAGE));
#endif
#if defined(JOIST_CBMC_SPLIT) && !defined(JOIST_CBMC_UNHELD)
            /* The split proofs run the call as the kernel does, the run
             * queues held for the whole system call (arch/x86_64/run.c):
             * filing is noted and done once, at the settle. The unheld
             * pieces (OP/f.u...) call it as the model's host tests do,
             * each rq_sync outside an inner hold filing at once. */
            joist_sched_hold(&k);
#endif
            e = joist_fault(&k, ft, fkind, va, off, perms);
#if defined(JOIST_CBMC_SPLIT) && !defined(JOIST_CBMC_UNHELD)
            joist_sched_settle(&k);
#endif
            break;
        case 32:
        case 33: {
            /* The caller the reply reaches: the one ft holds (32), or the
             * one bound in the reply object in slot a of ft's space (33). */
            rm.ncaps = 0;
            rm.len = 0;
            __CPROVER_assume(ft < JOIST_MAX_THREADS && k.th[ft].state != JOIST_T_FREE);
            const struct joist_cap *rc = joist__slot_c(&k, k.th[ft].cs, a);
            caller = op == 32 ? k.th[ft].reply_to
                     : rc != NULL && rc->obj != 0 && rc->type == JOIST_OBJ_REPLY
                         ? k.obj[rc->obj - 1u].target
                         : 0;
            __CPROVER_assume(caller == 0 || routed(caller - 1u, 1));
#ifdef JOIST_CBMC_FIXED
            __CPROVER_assume(caller == 0 || caller == 1u); /* thread 0, as 31's */
#endif
#ifdef JOIST_CBMC_VERDICT
            /* Split by verdict (cbmc/run.sh, OP/f.vN): r[0] is any of 0-3,
             * so the four pieces cover every case. */
            __CPROVER_assume(rm.r[0] == JOIST_CBMC_VERDICT);
#endif
#ifdef JOIST_CBMC_CROUTE
            /* Split by the route of the caller's fault call (OP/f.cN): 0-3
             * (none, pager, exception handler, passed; the invariants allow
             * no other), or 4, no caller. */
            __CPROVER_assume((caller == 0 ? 4u : route0[caller - 1u]) == JOIST_CBMC_CROUTE);
#endif
#ifdef JOIST_CBMC_RENDEZVOUS
            /* (Where a pass would go: the caller's exception handler.) */
            rendezvous(caller == 0 ? 0u : fault_ep(caller - 1u, 0));
#endif
#if defined(JOIST_CBMC_SPLIT) && !defined(JOIST_CBMC_UNHELD)
            joist_sched_hold(&k); /* as the kernel does (31, above) */
#endif
            e = op == 32 ? joist_reply(&k, ft, &rm) : joist_reply_saved(&k, ft, a, &rm);
#if defined(JOIST_CBMC_SPLIT) && !defined(JOIST_CBMC_UNHELD)
            joist_sched_settle(&k);
#endif
            break;
        }
        case 34:
        case 37:
        case 38: {
            /* thread_abort (34), and 0010's amendment of 2026-12-03:
             * thread_suspend (37) and thread_resume (38), any space and
             * slot, the thread named in any state the invariants accept
             * (running, ready, on a CPU, blocked each way, stopped,
             * suspended, faulting). What each does to it: */
            const struct joist_cap *tc = cs < JOIST_MAX_CSPACES ? joist__slot_c(&k, cs, a) : NULL;
            uint32_t ct = tc != NULL && tc->obj != 0 && tc->obj <= JOIST_MAX_OBJECTS &&
                                  tc->type == JOIST_OBJ_THREAD
                              ? k.obj[tc->obj - 1u].target
                              : 0;
            /* (The caller's space usable too: thread_of's first check,
             * JOIST_E_DEAD/E_RANGE for the space, before the capability's.) */
            int ctl = tc != NULL && joist__usable(&k, cs) && tc->obj != 0 &&
                      tc->type == JOIST_OBJ_THREAD &&
                      (tc->rights & JOIST_R_CONTROL) != 0 && !k.obj[tc->obj - 1u].dead &&
                      ct != 0 && ct <= JOIST_MAX_THREADS;
            const struct joist_thread_rec *r = ctl ? &k.th[ct - 1u] : &k.th[0];
            uint8_t st0 = r->state;
            uint8_t stop0 = r->stopped;
            uint8_t fault0 = r->faulting;
            uint32_t ep0 = r->ep;
            joist_err res0 = r->result;
            int blocked0 = st0 == JOIST_T_BLOCKED_SEND || st0 == JOIST_T_BLOCKED_RECV ||
                           st0 == JOIST_T_BLOCKED_REPLY || st0 == JOIST_T_BLOCKED_WAIT;
            e = op == 34 ? joist_thread_abort(&k, cs, a)
                : op == 37 ? joist_thread_suspend(&k, cs, a)
                           : joist_thread_resume(&k, cs, a);
            __CPROVER_assert((e != JOIST_OK && e != JOIST_E_STATE) || ctl,
                             "0010: thread control only through CONTROL on a live thread");
            if (ctl && op == 37) {
                __CPROVER_assert(e == JOIST_OK, "0010: suspend never refuses a live thread");
                __CPROVER_assert(blocked0 ? r->state == st0 && r->stopped && r->ep == ep0 &&
                                                r->result == res0
                                          : r->state == JOIST_T_SUSPENDED && !r->stopped,
                                 "0010: suspend stops a blocked thread in its wait, any other now");
            }
            if (ctl && op == 38) {
                __CPROVER_assert(stop0 ? e == JOIST_OK && r->state == st0 && !r->stopped &&
                                             r->ep == ep0 && r->result == res0
                                 : st0 == JOIST_T_SUSPENDED ? e == JOIST_OK && r->state == JOIST_T_RUNNING
                                                            : e == JOIST_E_STATE && r->state == st0,
                                 "0010: resume clears a mark, readies a suspended thread, else E_STATE");
            }
            if (ctl && op == 34) {
                __CPROVER_assert(e == JOIST_OK, "0010: abort never refuses a live thread");
                __CPROVER_assert(!blocked0 ? r->state == st0 && r->stopped == stop0
                                           : r->result == JOIST_E_ABORTED && !r->stopped &&
                                                 r->state == (stop0 || fault0 ? JOIST_T_SUSPENDED
                                                                              : JOIST_T_RUNNING),
                                 "0010: abort ends a wait; a stopped thread is then suspended");
            }
            break;
        }
#endif
        case 35: {
            /* cap_read's identity (0033, 0035): slot a of cs and slot b of
             * to. An identity exactly for a capability to anything but a
             * frame; it names the object's index and the index's
             * generation; two capabilities give the same one exactly when
             * they name one object. */
            struct joist_cap c1 = {0};
            struct joist_cap c2 = {0};
            e = joist_cap_read(&k, cs, a, &c1);
            joist_err e2 = joist_cap_read(&k, to, b, &c2);
            uint64_t i1 = joist_cap_ident(&k, &c1);
            uint64_t i2 = joist_cap_ident(&k, &c2);
            __CPROVER_assert((i1 != 0) == (e == JOIST_OK && c1.type != JOIST_OBJ_FRAME),
                             "0035: an identity exactly for any object but a frame");
            __CPROVER_assert(i1 == 0 || (JOIST_IDENT_OBJ(i1) == c1.obj - 1u &&
                                         JOIST_IDENT_GEN(i1) == k.obj_gen[c1.obj - 1u]),
                             "0035: the identity is the index and its generation");
            __CPROVER_assert(i1 == 0 || e2 != JOIST_OK || c2.type == JOIST_OBJ_FRAME ||
                                 (c1.obj == c2.obj) == (i1 == i2),
                             "0035: one identity an object, one object an identity");
            break;
        }
#if defined(JOIST_CBMC_OP) && JOIST_CBMC_OP == 36
        case 36: {
            /* thread_set_tls (0010's amendment of 2026-12-02): any space,
             * slot and base. It succeeds only through a thread capability
             * with CONTROL, on a live thread, with a user address; then
             * that thread's TLS base is the base and nothing else in the
             * whole state differs; on any error nothing at all does. */
            e = joist_thread_set_tls(&k, cs, a, base);
            const struct joist_cap *tc = cs < JOIST_MAX_CSPACES ? joist__slot_c(&k0, cs, a) : NULL;
            __CPROVER_assert(e != JOIST_OK || (tc != NULL && tc->obj != 0 && tc->type == JOIST_OBJ_THREAD &&
                                               (tc->rights & JOIST_R_CONTROL) != 0 &&
                                               !k0.obj[tc->obj - 1u].dead && JOIST_USER_ADDR(base)),
                             "0010: set_tls only through CONTROL on a live thread, to a user address");
            if (e == JOIST_OK) {
                uint32_t t = k0.obj[tc->obj - 1u].target - 1u;
                __CPROVER_assert(t < JOIST_MAX_THREADS && k.th[t].regs.tls == base,
                                 "0010: set_tls sets the thread's base");
                k0.th[t].regs.tls = base;
            }
            __CPROVER_assert(memcmp(&k0, &k, sizeof k) == 0,
                             "0010: set_tls changes nothing but that base");
            break;
        }
#endif
        default:
            e = joist_task_destroy(&k, cs, a);
            break;
        }
#ifdef JOIST_CBMC_ROUTES
        for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
            __CPROVER_assert(!(route0[i] == JOIST_ROUTE_PASSED && k.th[i].fault_route == JOIST_ROUTE_PAGER),
                             "0027: a passed fault never returns to the pager");
        }
        if (op == 31 && e == JOIST_BLOCKED) {
            __CPROVER_assert(k.th[ft].fault_route ==
                                 (fkind == JOIST_FAULT_PAGE && paged ? JOIST_ROUTE_PAGER : JOIST_ROUTE_HANDLER),
                             "0027: page faults to a usable pager, all else to the exception handler");
        }
        if ((op == 32 || op == 33) && e == JOIST_OK && caller != 0 &&
            route0[caller - 1u] == JOIST_ROUTE_PAGER && rm.r[0] == JOIST_FAULT_PASS) {
            const struct joist_thread_rec *c = &k.th[caller - 1u];
            __CPROVER_assert(c->state == JOIST_T_FREE ||
                                 (c->fault_route == JOIST_ROUTE_PASSED &&
                                  JOIST_FAULT_CODE(c->fault_msg[0]) == (rm.r[1] & 0xffffffffu)),
                             "0027: a pass reaches the exception handler with the pager's code");
        }
        if ((op == 32 || op == 33) && e == JOIST_OK && caller != 0 && route0[caller - 1u] != 0 &&
            route0[caller - 1u] != JOIST_ROUTE_PAGER && rm.r[0] != JOIST_FAULT_RESUME) {
            __CPROVER_assert(k.th[caller - 1u].state == JOIST_T_FREE,
                             "0027: any verdict but RESUME from the exception handler ends the thread");
        }
#endif

        /* 0033: a generation moves only where an object was, and moves
         * wherever one went (an identity read before never names what
         * comes next at its index). */
        for (uint32_t i = 0; i < JOIST_MAX_OBJECTS; i++) {
            __CPROVER_assert(k.obj_gen[i] == gen0[i] || type0[i] != JOIST_OBJ_NONE,
                             "0033: a generation moves only when its object is freed");
            __CPROVER_assert(!(type0[i] != JOIST_OBJ_NONE && k.obj[i].type == JOIST_OBJ_NONE) ||
                                 k.obj_gen[i] != gen0[i],
                             "0033: an object freed moves its index's generation on");
        }

#if defined(JOIST_CBMC_GROUP) && JOIST_CBMC_GROUP != 1
        /* The split proofs by invariant group (cbmc/run.sh, OP/f.gN): every
         * invariant assumed before, one group's check asserted after; the
         * groups are joist_check_invariants' parts (2 ipc, 3 notify, 4
         * task, 5 sched, 6 map, 7 region; 1, its own part, is below), so
         * together they assert it all. */
#if JOIST_CBMC_GROUP == 2
        __CPROVER_assert(joist__check_ipc(&k, NULL, 0, 0) == 0, "invariants hold (ipc)");
#elif JOIST_CBMC_GROUP == 3
        __CPROVER_assert(joist__check_notify(&k, NULL, 0, 0) == 0, "invariants hold (notify)");
#elif JOIST_CBMC_GROUP == 4
        __CPROVER_assert(joist__check_task(&k, NULL, 0, 0) == 0, "invariants hold (task)");
#elif JOIST_CBMC_GROUP == 5
        __CPROVER_assert(joist__check_sched(&k, NULL, 0, 0) == 0, "invariants hold (sched)");
#elif JOIST_CBMC_GROUP == 6
        __CPROVER_assert(joist__check_map(&k, NULL, 0, 0) == 0, "invariants hold (map)");
#elif JOIST_CBMC_GROUP == 7
        __CPROVER_assert(joist__check_region(&k, NULL, 0, 0) == 0, "invariants hold (region)");
#else
#error "harness_cspace.c: JOIST_CBMC_GROUP is 1-7"
#endif
#elif defined(JOIST_CBMC_GROUP)
        /* Group 1 (cbmc/run.sh): joist_check_invariants' own part, by a
         * copy of it (jc_cspace_part) whose calls to the other groups'
         * checks find nothing. */
        __CPROVER_assert(jc_cspace_part(&k, NULL, 0) == 0,
                         "invariants hold (joist_check_invariants' own)");
#elif !defined(JOIST_CBMC_NO_INVARIANTS)
        __CPROVER_assert(joist_check_invariants(&k, NULL, 0) == 0, "invariants hold");
        /* (Read, so the trace keeps it: the line of the check that fired.) */
        __CPROVER_assert(joist__cbmc_line == 0, "no invariant check fired");
#endif
#if defined(JOIST_CBMC_TABLES) && defined(JOIST_CBMC_INDUCTIVE)
        __CPROVER_assert(pages_distinct(), "I12: every table page held once");
#endif
        if (e == JOIST_OK && (op == 1 || op == 2 || op == 4)) {
            uint32_t dst = op == 4 ? to : cs;
            const struct joist_cap *s = joist__slot_c(&k, cs, a);
            const struct joist_cap *d = joist__slot_c(&k, dst, b);
            __CPROVER_assert(s != NULL && d != NULL &&
                                 (d->rights & (joist_rights)~s->rights) == 0,
                             "I8: rights never grow");
        }
        if (e == JOIST_OK && (op == 24 || op == 25 || op == 26)) {
            /* Only through a region capability with MAP (0030). */
            const struct joist_cap *rc = joist__slot_c(&k, cs, a);
            __CPROVER_assert(rc != NULL && rc->type == JOIST_OBJ_REGION && (rc->rights & JOIST_R_MAP) != 0,
                             "0030: a region's pages change only through a capability with MAP");
        }
        if (e == JOIST_OK && (op == 11 || op == 12) && (perms & JOIST_MAP_W) != 0) {
            const struct joist_cap *fc = joist__slot_c(&k, cs, a);
            __CPROVER_assert(fc != NULL && (fc->rights & JOIST_R_WRITE) != 0,
                             "I8: a page is writable only through a frame capability that writes");
        }
        if (e == JOIST_OK && op == 16) {
            /* A frame is reported only through a frame capability with
             * CONTROL; the query changed nothing (the invariants above). */
            const struct joist_cap *fc = b == JOIST_SLOT_NONE ? NULL : joist__slot_c(&k, cs, b);
            for (uint64_t i = 0; i < n && i < JOIST_QUERY_MAX; i++) {
                __CPROVER_assert((query[i] & JOIST_QUERY_FRAME) == 0 ||
                                     (fc != NULL && fc->type == JOIST_OBJ_FRAME &&
                                      (fc->rights & JOIST_R_CONTROL) != 0),
                                 "0020: map_query names only a frame the caller controls");
            }
        }
        if (op == 10 && done != 0) {
            /* I8 for each copy the batch made: slot b + i of the task named
             * by slot a. */
            const struct joist_cap *tc = joist__slot_c(&k, cs, a);
            uint32_t child = k.obj[tc->obj - 1u].target - 1u;
            for (uint32_t i = 0; i < done; i++) {
                const struct joist_cap *s = joist__slot_c(&k, cs, b + i);
                const struct joist_cap *d = joist__slot_c(&k, child, b + i);
                __CPROVER_assert(s == NULL || s->obj == 0 || (skipped >> i & 1u) != 0 ||
                                     (d != NULL && d->obj == s->obj &&
                                      (d->rights & (joist_rights)~s->rights) == 0),
                                 "I8: a batch copy has no right its source lacks");
            }
        }
    }
    return 0;
}
