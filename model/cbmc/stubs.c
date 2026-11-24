/* SPDX-License-Identifier: GPL-3.0-only */
/* stubs.c - the split fault proofs' stand-ins for the functions whose
 * contracts are in cbmc/contracts.h (cbmc/run.sh, OP/f): each call to F
 * is replaced by a call to jc_stub_F (goto-instrument --replace-calls),
 * which does what CBMC's own contract replacement does: assert the
 * requires, give every location the assigns clause names any value (and
 * nothing else), assume the ensures. Written out by hand because DFCC's
 * replacement doubled the formula (findings, 2026-11-23); the contracts
 * themselves are proved against the real functions with DFCC
 * (--enforce-contract, run.sh's C/NAME). Keep each stub's havoc list equal
 * to its contract's assigns clause. */
#include "contracts.h"

uint8_t nondet_u8(void);
uint32_t nondet_u32(void);
uint64_t nondet_u64_s(void);
struct joist_runq nondet_runq(void);

static void havoc_rq_links(struct joist_kernel *k)
{
    for (uint32_t c = 0; c < JOIST_MAX_CPUS; c++) {
        k->rq[c] = nondet_runq();
    }
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        k->th[i].rq_on = nondet_u8();
        k->th[i].rq_prio = nondet_u8();
        k->th[i].rq_prev = nondet_u32();
        k->th[i].rq_next = nondet_u32();
    }
    k->rq_walks = nondet_u64_s();
}

void jc_stub_rq_file(struct joist_kernel *k, uint32_t t);
void jc_stub_rq_file(struct joist_kernel *k, uint32_t t)
{
#ifdef JOIST_CBMC_SPLIT
    /* The split proofs run each call under the hold (harness_cspace.c), so
     * joist__rq_sync reaches here only when its notes have no room (or for
     * no thread, which the real function ignores). That the notes never
     * run out in 31-33 is asserted, not assumed: a stronger claim than the
     * contract's, and much cheaper than its clauses at every call. */
    if (t >= JOIST_MAX_THREADS) {
        return;
    }
    /* (Not left to symex to see that the hold is on: it doesn't always know
     * the field's value, and would build the clauses below at each call.) */
    (void)k;
    __CPROVER_assert(0, "split proofs: the notes never run out of room under the hold");
    __CPROVER_assume(0); /* (the assertion above reports any call) */
#else
    __CPROVER_assert(jc_rq_file_pre(k, t), "contract joist__rq_file: requires");
    havoc_rq_links(k);
    __CPROVER_assume(jc_rq_file_post(k, t));
#endif
}

void jc_stub_sched_flush(struct joist_kernel *k);
void jc_stub_sched_flush(struct joist_kernel *k)
{
    __CPROVER_assert(jc_flush_pre(k), "contract joist__sched_flush: requires");
    havoc_rq_links(k);
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        k->th[i].rq_dirty = nondet_u8();
    }
    k->rq_npend = nondet_u32();
    __CPROVER_assume(jc_flush_post(k));
}

/* Group 1 of the split by invariant group (run.sh, OP/f.g1): the other
 * groups' checks, replaced by this (--replace-calls), find nothing. */
unsigned jc_check_nothing(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free);
unsigned jc_check_nothing(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free)
{
    (void)k;
    (void)msg;
    (void)msglen;
    (void)msg_free;
    return 0;
}

/* Task destruction (task.c), from fault.c's no_handler: the split proofs,
 * like the whole ones (JOIST_CBMC_FIXED), have the root's space alone, so
 * a fault with nowhere to go ends only its thread and these are never
 * called. CBMC's symbolic execution doesn't see that past the reply's
 * wake-up and built all of task destruction into the pass's formula
 * (findings, 2026-11-23); these stand-ins assert that they are never
 * reached (a checked claim, not an assumption) and end the path. */
void jc_stub_space_destroy(struct joist_kernel *k, uint32_t s);
void jc_stub_space_destroy(struct joist_kernel *k, uint32_t s)
{
    (void)k;
    (void)s;
    __CPROVER_assert(0, "split proofs: no task is destroyed (the root's space alone)");
    __CPROVER_assume(0);
}

int jc_stub_drain_pending(struct joist_kernel *k);
int jc_stub_drain_pending(struct joist_kernel *k)
{
    (void)k;
    __CPROVER_assert(0, "split proofs: no destruction is pending (the root's space alone)");
    __CPROVER_assume(0);
    return 0;
}
