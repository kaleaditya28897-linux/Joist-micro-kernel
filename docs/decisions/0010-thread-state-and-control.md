# 0010 — `thread_get_state` / `thread_set_state` / `thread_suspend` → thread control capabilities

Date: 2026-09-23
Status: accepted (2026-10-01)
Covers: §6 row *`thread_get_state` / `thread_set_state` / `thread_suspend`*.

## Context

§6 maps these onto thread control capabilities, used by glibc for signal
delivery, by `proc`, and by debuggers.

**Evidence** (`docs/phase0-data/mach-call-counts.csv`, build workload):
`thread_set_state` 7 265, `thread_get_state` 4 785, `thread_resume` 11 421,
`thread_abort` 2 482, `thread_suspend` **1**, `task_threads` 2 481,
`i386_set_gdt` 7 848, `i386_get_gdt` 3 288.

Three things this says:

1. **`thread_suspend` fires once in an entire build.** The Hurd does not
   suspend threads as a matter of course; `thread_abort` (2 482) is the
   primitive it actually leans on, to interrupt an in-progress RPC.
2. `set_state` exceeding `get_state` by 1.5× is signal delivery: read the
   state once, write it back to enter the handler, write it again to return.
3. **`i386_set_gdt` at 7 848 is thread-local storage**, not scheduling. On
   i386 the Hurd installs a GDT entry per thread for TLS. This is an
   architecture-specific call that has no x86_64 equivalent — x86_64 uses
   `FS`/`GS` base registers — and the testbed being i386 is what made it
   visible. See Consequences.

## Decision

- A **thread control capability** authorises: read register state, write
  register state, abort an in-progress IPC, suspend, resume, terminate. It is
  a capability, so holding it is the authority — there is no ambient "am I
  allowed to poke this thread" check.
- It is handed out in exactly three ways: to the creator of a thread, to a
  fault handler for the faulting thread (0009), and by explicit delegation
  (how a debugger gets one, via `proc`).
- **Register state is an architecture-specific fixed-size record.** The kernel
  exposes exactly one state flavour per architecture, not Mach's family of
  flavours. A fixed record is bounded and needs no kernel-side dispatch.
- **`abort` is specified as part of the IPC contract** (0001), because what it
  means is "cancel this thread's in-progress `Call` and make it return
  `EINTR`". Defining it as a thread operation independently of IPC is how it
  ends up with unclear semantics.
- **TLS is a thread attribute, not a GDT call.** The kernel provides a
  per-thread TLS base register as part of the thread's state record, set at
  create time and via `set_state`. `i386_set_gdt`/`i386_get_gdt` do not map
  across; they are replaced, not ported.

## Consequences

- Easier: one capability covers the whole debug/signal surface, and the fixed
  state record keeps the kernel's arch interface small.
- Harder: glibc's TLS setup must be rewritten rather than adapted — it is
  currently written against the i386 GDT calls. *(Corrected 2026-09-30: true on
  i386 only; the x86_64 port already sets TLS through `set_state`. See the
  amendment.)* On x86_64 this is simpler than
  what it replaces, but it is new code in the riskiest phase (Phase 7).
- **An i386-specific finding on an x86_64-targeted project.** 0002 and the
  testbed document already note the testbed is i386 for availability reasons;
  this row is the first concrete place where the architecture difference
  changes an answer rather than just the numbers. When the x86_64 testbed
  exists, re-run the trace and check what replaces the 11 136 GDT calls.
- `thread_suspend` firing once means it can be implemented simply and need not
  be fast. Do not optimise it. *(Withdrawn 2026-10-01: 734 in the full build,
  all on the signal-delivery path. See the amendment.)*

## Amendment, 2026-09-30: the x86_64 re-run

The trace was re-run on the x86_64 testbed (VM 111) with the same workloads;
`docs/phase0-data/amd64/i386-vs-amd64.csv` has every call side by side, and
`docs/phase0-data/README.md` stage 8 has the provenance. Build workload:

| | i386 | x86_64 |
|---|---:|---:|
| `i386_set_gdt` + `i386_get_gdt` | 11 136 | **0** |
| `thread_set_state` | 7 265 | **15 056** |
| `thread_get_state` | 4 785 | 4 945 |
| `task_threads` (≈ one per fork) | 2 481 | 2 471 |

By flavour on x86_64 (`<mach/x86_64/thread_status.h>`), counted from the
trace arguments:

| Flavour | set | get | What it is |
|---|---:|---:|---|
| 1 `i386_THREAD_STATE` | 2 292 | 0 | full registers, once per process start (= `task_get_special_port`, 2 292) |
| 5 `i386_REGS_SEGS_STATE` | 4 943 | 2 472 | registers + segments: signal delivery and fork |
| 7 `i386_FSGS_BASE_STATE` | **7 821** | **2 472** | TLS base |
| 8 `i386_XFLOAT_STATE` | 0 | 1 | extended FP |

**What replaced the GDT calls:** flavour 7. Its 7 821 sets match the 7 848
`i386_set_gdt` calls to within 0.4%, and its 2 472 gets are one per thread
copied by `fork` (2 471 `task_threads`). glibc's x86_64 port already does
exactly this, in `sysdeps/mach/hurd/x86_64/htl/pt-setup.c:87` and
`htl/pt-machdep.c:66,72`.

This changes two things in this entry:

1. **The Consequences bullet saying glibc's TLS setup "must be rewritten" is
   wrong for x86_64.** The x86_64 port already treats TLS as thread state set
   through `set_state`, which is what the Decision section asks for. The
   rewrite is needed only if Joist ever targets i386, which the plan does not.
2. **"Exactly one state flavour per architecture" has a cost the Decision did
   not state.** glibc writes three flavours and reads two. The TLS base alone
   is 7 821 writes per build, each of which today touches only two registers.
   With a single fixed record, each becomes a whole-record write, or a
   read-modify-write if the caller doesn't hold the rest of the state. Two
   ways to keep the single-record rule without that cost, to be settled
   before Phase 7:
   - make the TLS base a separately settable thread attribute (`set_tls_base`),
     which is honest about it being the hot path; or
   - enable `FSGSBASE` (`CR4.FSGSBASE`) so threads set their own base with
     `wrfsbase` and **no kernel call at all**. That removes ~7.8k calls per build,
     but it makes the base register user-controlled state that the kernel has
     to save and restore on context switch (it already has to, for
     `set_state`).

Status stays `proposed`.

## Amendment, 2026-10-01 (later): `thread_suspend` is on the signal path

The "fires once" figure above came from a trace that stopped at the first
`make`, because of rpctrace's `gsync_wait` deadlock. With that fixed
(`docs/phase0-data/README.md` stage 14), the full build shows
**`thread_suspend` 734**, `thread_abort` 4 146, `thread_get_state` 8 494 and
`thread_set_state` 22 695. All 734 suspends come from shells (`/bin/bash` 419,
`/bin/sh` 315), across 212 processes, and every one of those processes also
aborts. That's glibc's signal delivery: suspend the target thread, abort its
in-flight RPC, rewrite its state, resume. `SIGCHLD` drives it on every child
exit.

So the Consequences bullet "`thread_suspend` firing once means it can be
implemented simply and need not be fast. Do not optimise it" is **withdrawn**.
It's still modest (about 0.16 per `task_create`), and simple is still right,
but it sits on the signal-delivery path. The thing worth designing is that
path as a whole: suspend → abort → get/set state → resume is one operation
from glibc's point of view, and four kernel calls today.

## Accepted, 2026-10-01

Accepted, including the 2026-10-01 amendments. One choice inside it stays
open and must be settled before Phase 7: how the TLS base is set (a separate
`set_tls_base` call, or `FSGSBASE` with no kernel call).

## Amendment, 2026-12-02: the TLS base by `thread_set_tls` (accepted by the owner, 2026-12-02)

Settles the choice the acceptance left open, as `docs/phase7-plan.md`
choice 5 (the owner, 2026-12-02).

**Today** (Phase 5) a thread sets its own TLS base with
`thread_read_regs` and `thread_write_regs` of its own record: two kernel
calls, the whole 20-word record copied each way, and a flag in memory to
tell the write's return (at the read's pc) from the read's. It works, but
it is on glibc's hot path (7 821 writes in the testbed's build) and its
control flow is a trap for anyone who reads it.

**Decision:** a call `thread_set_tls` (system call 90): a thread slot with
CONTROL and a base. It sets the thread's TLS base and nothing else: no
other register, no resume, no change to whether the thread runs. The
base must be a user address (the rule every exit to user mode already
checks for the record's TLS base), else `E_RANGE` and nothing changes.
For the caller's own thread it is in effect when the call returns; for
another, the next time it runs, on whichever CPU (the kernel loads
`FS_BASE` from the thread's record on every switch, as now). The record's
TLS base stays in `thread_read_regs`/`thread_write_regs`, so `fork`,
signals and a debugger see and set it as before.

**Not `FSGSBASE`.** It would need no kernel call, but it lets user code
set `FS` and `GS` bases directly, and the kernel's entry paths (`swapgs`)
then run with a user-controlled `GS` base in the window before `swapgs`:
a known class of mistakes (and of speculative-execution bugs) for a gain
no figure has asked for. Revisit with a measurement.

**Verification:** the model first (the call, its errors, its effect on
the abstract state: only the TLS base changes), unit and property tests,
mutations (the user-address check, the CONTROL check, a set that touches
another register), a CBMC
operation; then the kernel, `user/schedroot`'s "own tls" rewritten to
use it (and kept for the old way, since `thread_write_regs` still allows
it), glibc's `tls.h` on it.

**Priority check:** Reliability (no user-controlled kernel base register;
one small checked call instead of a read-modify-write of the whole
record) over Performance (a kernel entry per set, measured later).

## Amendment, 2026-12-03: a suspend that doesn't abort; a stopped thread's record settled (accepted by the owner, 2026-12-03)

From Phase 7 step 3 (`docs/phase7-plan.md`, part 1's Q1 and Q2; the
owner's answers of 2026-12-03: a kernel change, model first).

**Why.** Joist's `thread_suspend` aborts a blocked thread's operation
before it stops it (`kernel/core/fault.c`). The signal path that step 3's
design accepted (suspend the target; in a critical section, mark and
resume; blocked in a Call, `interrupt_operation` to the server, then
`thread_abort` only if no answer comes) is then impossible: the suspend
has already ended the Call, and the server's answer, with whatever it
finished, gets `E_PEER`. The same suspend ends Calls to `mm` made inside
glibc's critical sections (a region's growth, the windows, the break),
`mm`'s work done and the caller told it failed. Mach's `thread_suspend`
doesn't abort: the thread stays in its wait and stops only when it would
run.

**1. `thread_suspend` stops, never aborts.** A running (or ready) thread
becomes `SUSPENDED`, as now. A blocked thread (send, receive, reply,
wait) stays blocked, on its queue, and is marked *stopped*: its operation
goes on (a Call is received, answered, its reply delivered; a wait's bit
arrives; a deadline passes) and when it would become ready it becomes
`SUSPENDED` instead, its result in its record. `thread_resume` clears the
mark of a blocked thread (it stays blocked) or makes a `SUSPENDED` one
ready, as now; `E_STATE` for a thread neither suspended nor marked.
`thread_abort` of a stopped blocked thread ends its wait with
`E_ABORTED`, and it becomes `SUSPENDED`. A second suspend changes nothing
(no count, as now). A fault left unresolved still suspends, as now.
Every path by which a blocked thread becomes ready honours the mark: the
wake (`joist__wake`) and any direct hand-over (the Call/Reply switch),
which then switches to no one.

**2. Pending outputs settled on a register read or write.** A blocked
call's outputs (RAX, RDX, R9, R12-R15) reach the record when the thread
next runs (the ABI layer, `abi_complete`). A thread that is no longer
blocked but hasn't run since (a suspended thread whose wait ended) shows
the call's number in RAX, and a register write to it loses those
registers at its resume. Now `thread_read_regs` and `thread_write_regs`
first write a non-blocked thread's pending outputs into its record: a
read shows the call's result, a write replaces it (Mach's
`thread_get_state`/`thread_set_state` after `thread_abort`). The ABI
layer only (`kernel/sys/abi.c`); the model's record is unchanged.

**3. A read shows where the thread is.** The register record's spare word
(the 20th) is filled by `thread_read_regs` with the thread's state:
running, suspended, or blocked (send, receive, reply, wait) and whether
it is stopped; ignored by `thread_write_regs`. The signal thread uses it
as the Hurd's `_hurdsig_abort_rpcs` uses the PC in the message trap: to
know whether the target is still in its Call.

**Verification:** the model first: the stopped mark, its invariants (set
only on a blocked thread; a stopped thread is on no run queue; it becomes
`SUSPENDED`, never `RUNNING`, when its wait ends), unit and property tests
(every way a wait ends, while stopped), mutations (the suspend that still
aborts, a wake that ignores the mark, a direct switch that ignores it,
resume that runs a still-blocked thread); CBMC for `thread_suspend`,
`thread_resume`, `thread_abort` and every operation that wakes a thread
(the whole `make cbmc` on container 100); the kernel's ABI tests for 2
and 3; schedroot's suspend tests and step 3's `glibc-abort`.

**Priority check:** Reliability and POSIX: a signal no longer destroys a
server's finished work or `mm`'s answer to a thread inside a critical
section; the cost is a mark on a blocked thread and the wake paths'
check of it, measured.

## Priority check

Respects the order. Dropping Mach's multiple state flavours costs Reuse (glibc
and `proc` need edits) and buys a bounded, fixed-size kernel interface, which
is Reliability.
