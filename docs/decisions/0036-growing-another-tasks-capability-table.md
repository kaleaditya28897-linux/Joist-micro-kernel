# 0036 — `cspace_grow` for another task

Date: 2026-12-19
Status: **accepted** (the owner, 2026-12-19, with Phase 7 step 7's design,
`docs/phase7-plan.md`).
Extends: `cspace_grow` (`docs/abi.md`, system call 26).
Covers: 0004 (CONTROL over a task), 0011 (`fork`).
Blocks: Phase 7 step 7 (`exec`, `posix_spawn`).

## Context

A task's capability table starts with one leaf of 128 slots. More leaves
are added with `cspace_grow`, which works on the caller's own table only.

Whoever makes a task fills its table from outside (`cap_give`,
`cap_copy_batch`), and both refuse a slot in a leaf the task doesn't have:

- `fork` (step 6) therefore starts the child's thread at a stub that grows
  the leaves, waits for it, stops it, copies the capabilities and sets its
  registers again.
- `exec` (step 7) gives the new program's descriptors to a task that has no
  code yet: no stub can run there, and past 128 slots nothing fits.

## Options considered

- **A. A stub page in every new task** that grows the table, as `fork`
  does: no kernel change, but `mm` has to put a page of code in each empty
  task, and every maker runs and waits for a thread there.
- **B. An optional task capability with CONTROL** as `cspace_grow`'s second
  argument: the leaf is added to that task's table.
- **C. `cap_give` and `cap_copy_batch` add missing leaves themselves:** no
  extra call, but a copy then allocates, half way through a batch.

## Decision

**B.** `cspace_grow(leaf, task)`: with no task given, the caller's own table
as today; with a task capability's slot, that task's, checked as `cap_give`
checks its task (type, CONTROL, not dying or destroyed). Every other check
and error is as today, applied to the target.

**The target pays** for the leaf from its own quota, as if it had made the
call itself: the leaf is counted where it is used, and goes with the task.

CONTROL over a task already lets its holder start a thread there with any
registers, so it could always have made the task grow its own table. The
call gives no new power; it removes the detour.

How "no task" is encoded so that today's callers (which pass 0) keep their
meaning is `docs/abi.md`'s to say.

## Consequences

- `_Fork`'s grow stub goes, with its wait and its extra stop of the
  child's thread.
- `exec` and `posix_spawn` can give a new task as many descriptors as its
  quota pays leaves for.
- A holder of CONTROL can spend the target's quota on leaves: as it could
  by running code there.

## Verification

- The model: growth of another task's table, the charge on the target and
  not on the caller, every refusal (no capability, a wrong type, no
  CONTROL, a dead task, a leaf already there, the target's quota spent)
  leaving both tables unchanged; mutations for the CONTROL check and for
  the wrong payer.
- CBMC's proof of the operation, with a target that is the caller, another
  task, and none.
- The kernel's host tests, a kernel mutation, and the ABI fuzzer's
  arguments.

## Priority check

Reliability: one bounded operation under an authority that exists already,
in place of a thread run for its side effect. Performance (`fork`'s fixed
cost) and POSIX (`exec` with many descriptors) follow.
