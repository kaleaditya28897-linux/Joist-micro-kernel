/* SPDX-License-Identifier: GPL-3.0-only */
/* harness_contracts.c - proofs of the contracts in cbmc/contracts.h
 * (cbmc/run.sh, pieces C/NAME): the real function, from any kernel state
 * its requires accepts, with any arguments, ends in a state its ensures
 * accepts, and writes nothing outside its assigns clause
 * (goto-instrument --dfcc main --enforce-contract F). A contract proved
 * here is no longer an assumption of the split fault proofs (OP/f). */
#include "internal.h"
#include "joist/core.h"
#ifdef JOIST_CBMC_CONTRACT
#include "contracts.h"
#endif

unsigned joist__cbmc_line; /* internal.h: the last invariant check that fired */
unsigned nondet_unsigned(void);
uint64_t nondet_u64(void);
struct joist_kernel nondet_kernel(void);

static struct joist_kernel k;

int main(void)
{
    k = nondet_kernel();
    /* No kernel hooks (as harness_cspace.c): the host model has none. */
    k.hooks = (struct joist_hooks){0};
#if JOIST_CBMC_CONTRACT == 1
    joist__rq_file(&k, nondet_unsigned());
#elif JOIST_CBMC_CONTRACT == 2
    joist__sched_flush(&k);
#elif JOIST_CBMC_CONTRACT == 3
    /* rq_file mid-operation (contracts.h): DFCC assumes the requires and
     * checks the assigns; the ensures, which compares with the state
     * before, is asserted here. */
    uint32_t t = nondet_unsigned();
    struct jc_rq_snap s;
    if (t < JOIST_MAX_THREADS) {
        jc_rq_snap_take(&k, t, &s);
    }
    joist__rq_file(&k, t);
    __CPROVER_assert(jc_rqm_post(&k, t, &s), "contract joist__rq_file (mid-operation): ensures");
#else
#error "harness_contracts.c: JOIST_CBMC_CONTRACT names no contract"
#endif
    return 0;
}
