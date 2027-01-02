# Design journal

One file per decision, using the template in §15 of the plan. Numbers are
permanent; a superseded decision keeps its number and gains a
`Status: superseded by NNNN` line rather than being edited away.

## Index

| # | Title | Status | Blocks |
|---|---|---|---|
| 0000 | Project name: Joist | accepted | — |
| 0001 | Native IPC model | accepted; open items settled by the 2026-10-03 amendment | Phase 3 |
| 0002 | Clang everywhere, pre-committed GCC fallback for glibc | accepted (Clang branch) | Phase 7 |
| 0003 | SMP + no runtime allocation + bounded WCET | accepted; carried out by 0016 and 0022 | Phase 3 |
| 0004 | Task and thread objects | accepted; amended 2026-10-05 (parent authority) | — |
| 0005 | Port sets → badge demultiplexing | accepted | Phase 5 |
| 0006 | Out-of-line memory → typed bulk transfer | accepted | Phase 5 |
| 0007 | External memory objects → page-fault IPC | accepted | Phase 6 |
| 0008 | `vm_*` → memory manager RPCs | accepted | Phase 4 |
| 0009 | Exception ports → fault IPC | accepted; revised 2026-10-30 by 0027 (the pager first, for page faults) | Phase 3 |
| 0010 | Thread state and control capabilities | accepted; amended 2026-12-02 (the TLS base by `thread_set_tls`) and 2026-12-03 (a suspend that doesn't abort; the record settled) | Phase 7 (TLS base, signals) |
| 0011 | `fork` / VM inheritance → task create + COW clone | accepted | Phase 4 |
| 0012 | Device interface → IRQ/IO/MMIO/DMA capabilities | accepted | Phase 10 |
| 0013 | Privileged ports → boot-time delegation | accepted | Phase 2 |
| 0014 | Mach features outside §6: futexes, yield, queue limits | accepted | Phase 3 (yield), Phase 7 (futexes) |
| 0015 | Boot protocol: Limine | accepted | Phase 2 |
| 0016 | Kernel concurrency: one lock, interrupts off, preemption points | accepted | Phase 3 |
| 0017 | The kernel lock revisited: one lock kept, the timer written outside it | accepted; amended 2026-12-01 (the timer moved only to a sooner moment) | Phase 3 |
| 0018 | One CPU woken for each thread, in a fixed order | accepted | Phase 3 |
| 0019 | The contended line is a worst case, reported, not held to the stability test | accepted | Phase 3 |
| 0020 | Page-sized mappings: part of a frame, the page tables as the record | accepted | Phase 4 |
| 0021 | Page tables paid for by memory the memory manager donates | accepted | Phase 4 |
| 0022 | Revoke by killing the object; the capability copy for `fork` in batches | accepted | Phase 4 |
| 0023 | `mm`: how it runs (passive), how tasks reach it, what it does | accepted, amended 2026-10-28 (lazy no-senders) and 2026-10-29 (SHARE by both sides' consent; a fork confirmed, an orphan going with its parent); corrected 2026-10-29 (`MM_SLOT` is skipped by a clone's `cap_copy_batch`, not a stop); amended 2026-10-30 (no per-client limit until the process server, Phase 7); revised 2026-10-30 by 0027 (`MM_SLOT` is the pager), 0028 (limits per tree, replacing that amendment) and 0029 (restart from state frames); amended 2026-12-25 (`mm` collects when a task dies) | Phase 4 |
| 0024 | `mm`: guard pages (`MM_NONE`), and what a file-backed region changes | accepted 2026-10-29 (`MM_NONE` keeps a page's contents; a helper thread for file servers) | Phase 4 (guard pages), Phase 6 (files) |
| 0025 | A fallback scheduling context for passive servers (`mm` stranded by a client killed mid-request) | accepted | Phase 4 |
| 0026 | Toolchain trust: reproducible builds, a full-source bootstrap, and diverse double-compiling | accepted | all phases (toolchain) |
| 0027 | Fault routing: a pager for page faults, an exception handler for the rest | accepted 2026-10-30 | Phases 6–7 (the routing, model first; then signals) |
| 0028 | `mm`: a limit per task tree now, set by the process server later | accepted 2026-10-30; amended 2026-11-10 (overcommit) and 2026-12-23 (room for a program's code at its ceiling) | Phase 5 (interim bound), Phase 8 (`proc` sets it) |
| 0029 | `mm`'s restart: the records the kernel can't give back | accepted 2026-10-30 | Phase 11 (class C restart) |
| 0030 | The region capability: a task maps its own pages inside a range `mm` gives it | accepted 2026-10-30 (several frames a region); amended 2027-01-02 | Phase 5 |
| 0031 | Reused Hurd code runs on glibc from Phase 5: the port starts early | accepted 2026-10-30 | Phases 5 and 7 |
| 0032 | Bulk data crosses by a kernel copy through the caller's windows, not by moving pages | accepted 2026-11-14 (amends 0006's move-grant) | Phase 5 step 10 |
| 0033 | The paging protocol: `mm` and the servers that back files | accepted 2026-11-21 (`cap_read` returns an endpoint's identity); amended 2026-11-29 (only `mm` may page) and 2026-12-01 (deaths read by a watcher) | Phase 6 steps 5-8 |
| 0034 | Phase 7's stub servers: `proc`, `exec` and a filesystem on the Hurd's interfaces | accepted 2026-12-02; amended 2026-12-15 (death by no-senders, `SIGCHLD` by a notifier, `pid2task` without CONTROL) and 2026-12-19 (`task2proc` only for the process or its parent; `exec`'s new task filled by its caller) | Phase 7 (replaced in Phase 8) |
| 0035 | An identity for every capability in `cap_read` | accepted 2026-12-15 | Phase 7 step 6 |
| 0036 | `cspace_grow` for another task | accepted 2026-12-19 | Phase 7 step 7 |

**All entries were accepted on 2026-10-01** by the project owner, at the close
of Phase 0 (`docs/phase0-exit.md`). The recommendations taken were: 0002 on
the Clang branch (with two recorded conditions), 0005 with readiness
notifications for `select`, and 0014 as written. Each still has its own open
items (below). Under the journal's rules, a later change of mind is a new,
superseding entry, not an edit. The Phase 1 host model is where several of
these get their first real test.

Later entries and changes, each accepted by the project owner: the
amendment to 0001 that settles its five parameters (2026-10-03, Phase 1
work item 6), the amendment to 0004 on parent authority over descendants
(2026-10-05), and **0015** (2026-10-05, at the start of Phase 2).
**0027–0029** (2026-10-30, after Phase 4's exit) came from a review of the
whole journal against §1.1: fault routing so `mm` never waits on a client,
limits per task tree in `mm` from Phase 5, and `mm`'s restart from state
frames it shares with its restarter.

## §6 coverage

Phase 0's exit criterion requires a decision entry for every row of §6's
Mach-to-Joist mapping table. All 16 rows:

| §6 row | Decision |
|---|---|
| Task | 0004 |
| Thread | 0004 |
| Port receive right | 0001 |
| Port send right | 0001 |
| Send-once right | 0001 |
| Port set | 0005 |
| `mach_msg` RPC | 0001 |
| Out-of-line memory | 0006 |
| No-senders / dead-name notification | 0001 |
| External memory objects (`memory_object_*`) | 0007 |
| `vm_allocate`, `vm_map`, `vm_protect` | 0008 |
| Exception ports | 0009, 0027 |
| `thread_get_state` / `set_state` / `suspend` | 0010 |
| `task_create` with VM inheritance (`fork`) | 0011 |
| Device interface (`device_open`, …) | 0012 |
| `host_priv`, `device_master` | 0013 |

## What the measurements changed

Three entries reached a conclusion the plan did not anticipate, which is the
main argument for having done Phase 0 before Phase 1:

- **0005** downgrades port sets from a "known-hard" row to an ordinary one.
  `mach_port_move_member` fires 41 times in an entire build (7 in the
  configure-only trace first quoted), so runtime reconfiguration, the thing
  that made the row look risky, is not a real pattern. No kernel port-set
  object is needed. **But** client-side `select` waits on several replies
  through a port set, which badges don't cover; the 2026-10-01 amendment
  recommends a readiness-notification protocol.
- **0006** keeps out-of-line memory hard, and bounds it: 54 of 140 OOL
  parameters carry `dealloc`, so exactly those need ownership transfer, and
  `io_read` is one of them while `io_write` is not. Three transfer mechanisms
  selected per parameter, not one.
- **0010** found that 11 136 GDT calls per build on i386 are thread-local
  storage. The x86_64 re-run shows what replaces them: `thread_set_state`
  flavour `i386_FSGS_BASE_STATE` (7 821 sets, 2 472 gets). glibc's x86_64
  port already treats TLS as thread state. Its "`thread_suspend` fires once"
  was withdrawn: 734 per full build, all on shells' signal-delivery path.

- **0014** covers what §6 never listed. Futexes (698 waits per build) go
  into glibc on top of notification objects, not into the kernel; yield is
  one `Yield` call; queue limits disappear (coalescing → notifications,
  packet buffering → 0012's driver rings).

## Still open inside these entries

Each entry has its own open items; the ones that block the earliest work:

- ~~0001 open items 1–5~~: settled by the 2026-10-03 amendment (accepted),
  from the Phase 1 model and new measurements. Item 4's two-level table is
  copied leaf by leaf, which is what 0011's capability-copy loop needs. The
  amendment also replaces bare `Send` with deferred replies.
- ~~0008's delegated-range escape hatch~~: settled by 0030, the region
  capability, built and measured in Phase 5 (`docs/phase5-exit.md`: a
  `malloc`-like churn 2 to 8.7 times cheaper than requests to `mm`);
  glibc's `malloc` runs on it.
- 0007's fault-reply read-ahead: still open, on purpose. 0033 kept one page
  a request so the simple protocol is measured first; read-ahead waits for a
  measurement that shows it is needed. It no longer blocks glibc, which is
  written against one page a request; it belongs with Phase 8's ext2fs
  measurements or Phase 14's fast paths.
- 0012's device-interface conclusion rests on a boot trace with known coverage
  gaps. Re-check after a real boot trace. 0014 adds the network packet path
  (today a deep Mach message queue) to its design items.
- ~~0014's yield count~~: measured 2026-10-01. One start-up `swtch_pri` per
  process, nothing else. Only long-running servers' `thread_switch` is
  unmeasured.
