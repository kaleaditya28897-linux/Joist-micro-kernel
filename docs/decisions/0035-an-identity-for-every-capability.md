# 0035 — An identity for every capability in `cap_read`

Date: 2026-12-15
Status: **accepted** (the owner, 2026-12-15, with Phase 7 step 6's design,
`docs/phase7-plan.md`).
Extends: 0033 (`cap_read` returns an endpoint's identity).
Covers: 0004 (tasks and threads), 0034 (`procstub`), 0027 (faults bring a
thread capability).
Blocks: Phase 7 step 6 (`fork`, `kill` between processes).

## Context

Since 0033, `cap_read` returns in `R10` an endpoint's identity: its
object's index plus one in bits 0-31 and the index's generation in bits
32-63, the same for every capability to that endpoint for as long as the
object lasts, different for any other, new when the index is used again.
A frame's capability gives its size there; every other capability gives 0.

Phase 7 needs the same for tasks:

- `procstub` must know which task a task capability names
  (`proc_child`, `proc_task2proc`, the parent it sends `SIGCHLD` for).
- `kill` of another process sends the target's task capability as proof
  (the Hurd's `msg_sig_post` checks that it is the target's own task
  port). With no identity the target can't tell, so step 5 refuses every
  signal from another process but SIGCONT.

And for threads: a fault message brings a thread capability, and step 5's
signal thread has to find the thread by its TLS base for want of a way to
compare it with the capabilities it holds.

## Options considered

- **A. An identity for tasks alone:** the least change, and the next type
  to need one needs another decision.
- **B. An identity for every capability but a frame's**, by 0033's rule:
  tasks, threads, notifications, reply objects, scheduling contexts,
  regions and endpoints.
- **C. A comparison call** (do these two slots name one object?): no value
  to keep, but a server can't then keep a table keyed by object, as
  `mm` and glibc's names table do with endpoints.

## Decision

**B.** `cap_read` returns, in `R10`, for any capability but a frame's, its
object's identity as 0033 defines it; a frame's capability still gives its
size in pages. The kernel keeps a generation for every object index
already (`cspace.c`, at each free), so nothing new is stored: the change
is `joist_cap_ident`'s type test, `abi.c`'s expression, the model's tests
and CBMC's op 35.

An identity grants nothing. It says only whether two capabilities name
the same object, which their holder could learn already by using both.

## Consequences

- `procstub` keys processes by their task's identity; a program checks
  `kill`'s proof against its own task's identity; the signal thread can
  compare a fault's thread capability with its threads'.
- `docs/abi.md`'s `cap_read` row and encoding change; 0033's text for
  endpoints stays true.

## Verification

- The model: `cap_read` of each type gives its identity, two capabilities
  to one object the same one, an index used again a different one; a
  mutation that gives tasks 0, and one that drops the generation.
- CBMC op 35's three assertions widened from endpoints to every type but
  frames.
- The kernel's host tests and a kernel mutation.

## Priority check

Reliability first: an O(1) read that grants nothing, which lets `procstub`
and glibc check what a capability names instead of trusting it. Reuse
(the Hurd's `msg_sig_post` check kept) and POSIX (`kill` between
processes) follow.
