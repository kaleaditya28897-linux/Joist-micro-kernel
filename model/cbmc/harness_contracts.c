/* SPDX-License-Identifier: GPL-3.0-only */
/* harness_contracts.c - proofs of the contracts in cbmc/contracts.h
 * (cbmc/run.sh, pieces C/NAME): the real function, from any kernel state
 * its requires accepts, with any arguments, ends in a state its ensures
 * accepts, and writes nothing outside its assigns clause
 * (goto-instrument --dfcc main --enforce-contract F). A contract proved
 * here is no longer an assumption of the split fault proofs (OP/f). */
#include "internal.h"
#include "joist/core.h"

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
#else
#error "harness_contracts.c: JOIST_CBMC_CONTRACT names no contract"
#endif
    return 0;
}
