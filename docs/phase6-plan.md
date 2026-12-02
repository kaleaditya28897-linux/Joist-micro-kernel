# Phase 6 plan: fault routing, the paging protocol and libpager

**Status: accepted by the project owner, 2026-11-20,** with its proposed
choices: a pool of 4 helpers, at most one busy on any one backing server,
no timeout (choice 3); a dead server's cached pages kept (choice 6);
eviction by a scan of the tasks' maps, measured (choice 5).

Phase 6 of §11: *Paging protocol and libpager*.

## The goals this plan answers to

§1.1, in order. Every choice below ends with how it ranks against them.

1. **Reliability (QNX):** `mm` is one passive server every task depends
   on. Nothing in this phase may let a client, a file server or an
   exception handler stop it serving other tasks (0024, 0027).
2. **Resilience (Minix 3):** a file server that dies is a fault the
   program sees (`SIGBUS`), never a hang (0007), and it is settled here,
   not in Phase 9 (`docs/client-recovery.md`, the `mmap` row).
3. **POSIX:** `mmap` of a file, `MAP_PRIVATE` and `MAP_SHARED`, `msync`,
   `SIGSEGV` and `SIGBUS` with their codes.
4. **Reuse of the Hurd:** libpager's interface to its users
   (`pager_read_page`, `pager_write_page`, `pager_unlock_page`,
   `pager_report_extent`, `pager_notify_evict`) kept, so ext2fs's and
   storeio's pager code moves over unchanged in Phase 8.
5. **Performance:** a fault served from a file page, measured against a
   demand-zero fault and against Phase 4's figures.

## Inputs

- **The plan's Phase 6** (`joist-microkernel-plan.md` §11):
  - define the page-fault-to-server protocol that replaces Mach's external
    memory objects (§5.5);
  - split fault routing (0027): a task's pager gets page faults only and
    may pass one on (`JOIST_FAULT_PASS`, with a POSIX code) to the task's
    exception handler, which gets every other fault. Model first; `mm`
    moves to `task_set_pager`;
  - rewrite libpager against the protocol;
  - exercise it with a synthetic pager and Phase 4's `mm`, no filesystem
    server yet.
  - **Exit:** a synthetic userspace pager services faults correctly under
    stress, including concurrent faults, eviction, and pager death;
    libpager's test translator runs; a fault the pager passes on reaches
    the exception handler, and a hung exception handler doesn't stop the
    memory manager serving other tasks.
- **Decisions:**
  - 0007 (option C): the kernel knows one pager shape, a synchronous fault
    Call answered with resume. `mm` is the only pager the kernel talks to.
    File servers answer `mm` with ordinary requests; they never face the
    kernel. A dead backing server is `SIGBUS`, not a hang. No kernel page
    cache, no kernel-initiated pageout. Read-ahead left out of the first
    protocol.
  - 0027: two fault roles a task, `task_set_pager` and `JOIST_FAULT_PASS`,
    at most one pass; the model's tests, CBMC and mutations listed there.
  - 0024 §2 (accepted): file-backed regions in `mm`. A request that needs a
    file server goes to a helper thread of `mm`'s (the fault's reply saved
    with `reply_save`); a per-file page cache; `MAP_SHARED` dirty tracking
    and write-back; truncation and a dead server as `SIGBUS`. Left open:
    the helper's scheduling context.
  - 0022 (`mm` hands no frame to anyone), 0023 (`mm` passive), 0028 (limits
    per tree), 0029 (`mm`'s restart state), 0032 (bulk data through the
    caller's windows), 0001 (`reply_save`).
- **What exists:** `mm` serves anonymous memory only, from one passive
  thread, with no eviction and no helper threads. The kernel has one fault
  role per task (`task_set_fault`). libports, joistmig, libtrivfs and glibc
  run on Joist (Phase 5). The Hurd's libpager is 27 files, about 3 000
  lines, all `memory_object_*` underneath; the Hurd has no test translator
  for it, so this phase writes one.

## Choices this plan makes (proposed)

1. **Fault routing (0027, accepted) first, model first.**
   - `task_set_pager(task, slot, flags)`, one slot and a flags byte a
     task; `JOIST_FAULT_PASS` with a POSIX code in `r[1]`; at most one pass.
   - The model, its property tests, CBMC and mutations, then the kernel
     call; `mm` installs `MM_SLOT` as the pager at adoption, and replies
     `PASS` (`SEGV_MAPERR`, `SEGV_ACCERR`) where it now ends the thread.
   - glibc's signal thread is Phase 7. Here a test exception handler
     (a thread of the test's own) receives the passed faults.
   - *Priority check:* removes the only path by which a client could stall
     `mm` (0027).
2. **The paging protocol: `mm` and a backing server** (a new decision,
   0033, written at step 4 for acceptance; its shape proposed here).
   - **Mapping a file:** a client gets a *pager capability* for the file
     from its server (the Hurd's `io_map`, which returns memory object
     ports today), and passes it to `mm` in a new `MM_REQ_MAP_FILE`
     (address, length, offset, permissions, private or shared). glibc's
     `mmap` of a file becomes `io_map` then `MM_REQ_MAP_FILE`, where it was
     `io_map` then `vm_map` of the memory object.
   - **`mm`'s requests to the backing server:** read one page at an offset
     (the reply: the page, or past the end, or an error), write one page
     back, and the file's size. A page crosses in the IPC buffer (4 KiB,
     0001), the helper's buffer being the destination pool page, so the
     kernel's copy lands in place (0024). One page a request; read-ahead
     waits for a measurement (0007).
   - **Who faces whom:** the backing server never sees a client's fault
     or a kernel Call; `mm` never makes a synchronous call from its main
     loop to a backing server (0024). The kernel is unchanged by this
     protocol.
   - *Priority check:* one kernel-facing shape (0007); a backing server can
     slow only the faults on its own files (choice 3).
3. **`mm`'s helpers** (0024's option 1, its open point).
   - A fault on a file page that isn't cached: `mm` saves the fault's reply
     (`reply_save`), queues the request to a helper, and goes back to its
     loop. The helper calls the backing server, puts the page in the cache,
     maps it, and answers the saved reply (resume, or `PASS` with
     `BUS_OBJERR`/`BUS_ADRERR`).
   - **Proposed:** a fixed pool of helper threads (4), each with its own
     scheduling context (`mm`'s, budgeted), and **at most one helper
     busy on any one backing server**. A hung server then holds one
     helper, and its own files' faults wait in its queue; other servers'
     faults go on. *Amended (the owner, 2026-11-24): one busy a file, at
     most 3 a server, since a server's page-in can fault into another of
     its own pager objects (ext2fs's disk image; 0033).* No timeout on a backing server's reply (a slow disk is
     not an error); a dead one ends the call (`E_PEER`).
   - Rejected for now: time lent by the faulting client through a second
     endpoint (the client's context would be held by a server it didn't
     call, and `reply_save` already separates the fault from the work).
   - *Priority check:* bounded threads and contexts; one hostile server
     stalls only its own files.
4. **File pages in `mm`.**
   - **A page cache:** (backing server, file, page) → a pool page, shared
     by every mapping of that page; a bounded table.
   - **`MAP_PRIVATE`:** the cached page mapped read-only; a write copies
     it, as COW does now, and the copy is anonymous from then on.
   - **`MAP_SHARED`:** mapped read-only first; the first write fault marks
     the page dirty and maps it writable. `msync` (a new `MM_REQ_SYNC`),
     unmap and eviction write dirty pages back.
   - **Past the end of the file:** `PASS` with `BUS_ADRERR`.
   - **Accounting (0028):** a cached page is charged to the tree that
     first faulted it in; a mapping of a cached page charges nothing more
     until it copies.
5. **Eviction.** `mm` evicts file pages when its pool falls below a low
   mark: clean pages are dropped, dirty ones written back first (by a
   helper). A page is unmapped from every task that maps it. **Proposed:**
   found by a scan of the tasks' maps (bounded: `MM_MAX_TASKS` tasks), not
   a reverse map (a new record a page). Measured, and replaced if the scan
   costs too much. Anonymous memory is not evicted (swap is a default
   pager's job, later).
6. **A backing server that dies** (0007, `client-recovery.md`):
   - faults on its pages not in the cache: `PASS` with `BUS_OBJERR`;
   - pages already cached and mapped: **proposed:** kept and still
     served (clean ones from the cache); dirty ones can't be written back
     and are dropped at unmap or eviction, the loss counted. Phase 9's
     client recovery may later re-attach a region to a restarted server;
     nothing here stops that.
   - The death is seen through its capability's lifetime notification (I4),
     as `mm` sees a task's.
7. **libpager on Joist.**
   - Rewritten underneath, its users' interface kept: the pager capability
     is a libports port (a badge, 0005), its demuxer serves 0033's
     requests (read a page, write a page, the size) by calling
     `pager_read_page`, `pager_write_page`, `pager_report_extent`;
     `pager_sync`, `pager_flush` and `pager_return` become requests to
     `mm`; `pager_notify_evict` is called on `mm`'s eviction notice.
   - Joist's files laid over the Hurd's in `hurd/joist/libpager/`, as for
     libtrivfs and libports.
   - Functions with no meaning without Mach's memory objects
     (`pager_offer_page`, attributes, the precious-page protocol) are
     listed and refused or reduced.
8. **libpager's test translator** (new; the Hurd has none). A libtrivfs
   translator serving one file of a few MiB through libpager: its pages
   computed from their offset, writable, written pages kept in its memory.
   A test client maps it through glibc's `mmap` (`MAP_PRIVATE` and
   `MAP_SHARED`), reads, writes, `msync`s, and checks what a second
   mapping and the translator see. Killed mid-run: the client gets
   `SIGBUS`-shaped passes (no signals until Phase 7: the test's exception
   handler sees them).
9. **The synthetic pager** for the stress test: a backing server of
   Joist's own (no libpager), with fault injection: slow pages, errors,
   short files, death at a chosen request. Clients on 1, 2 and 4 CPUs
   fault concurrently on shared and private mappings while the pool is
   kept small enough to force eviction.

## Testing

| What | How |
|---|---|
| Fault routing (0027) | the model first: unit tests for every route (0027's list), the invariant (a thread in at most one fault Call; a passed fault never returns to the pager), property tests with `task_set_pager`, CBMC on the changed fault paths, 0027's four mutations; the kernel's ABI test; user tests: `SEGV`-shaped passes reach a handler thread through `mm`, and a hung exception handler while `mm` serves other tasks |
| `mm`'s file pages | the refinement test's abstract machine gains files (a page's value is the file's until written; a shared write reaches the file at sync); host tests with a simulated backing server; mutations (a dirty page dropped silently, a private write reaching the file, a page past the end served, a cached page charged twice) |
| Helpers | host tests: a hung backing server holds one helper, other servers' faults finish; a dead one ends its faults with `BUS_OBJERR`; never more than one helper busy on one server |
| Eviction | clean and dirty pages under a small pool; every mapper unmapped; a dirty page written before it goes |
| The synthetic pager, on Joist | stress on 1, 2 and 4 CPUs, emulated and under KVM: concurrent faults on one page and many, eviction forced, the pager killed mid-run, fault injection seeds |
| libpager and its translator | the test client through glibc's `mmap`; killed mid-run |
| Measured, recorded | a file-page fault (cached; from the server) against a demand-zero fault; eviction's scan |
| Phase 5's suites | all of them, unchanged, in every full run |

## Order of work

1. ~~**This plan,** accepted by the owner.~~ Done 2026-11-20.
2. ~~**Fault routing in the model:** `task_set_pager`, `PASS`, the
   invariant, property tests, CBMC, mutations.~~ Done 2026-11-21
   (*Progress*).
3. ~~**Fault routing in the kernel and `mm`:** the ABI call, `mm` as the
   pager, `PASS` for what it now ends; the user tests, including the hung
   exception handler.~~ Done 2026-11-21 (*Progress*).
4. ~~**Decision 0033, the paging protocol** (choices 2-6 written out), for
   the owner's acceptance.~~ Accepted 2026-11-21 (*Progress*).
5. ~~**File pages in `mmlib`, host side:** the page cache, private and
   shared mappings, write-back, eviction, a dead server; the refinement
   test with files; mutations.~~ Done 2026-11-22 (*Progress*).
6. ~~**`mm` on Joist with helpers;** the synthetic pager and the stress
   test.~~ Done 2026-11-26 (*Progress*).
7. **libpager on Joist,** and glibc's `mmap` of a file.
8. **libpager's test translator.**
9. **Exit:** the exit run, the measurements, the record.

## Risks

- **`mm` grows.** Helpers, a page cache, write-back and eviction roughly
  double it. Its restart (0029) must still be possible: each new record is
  listed against 0029 as it is made.
- **`reply_save` in a passive server with helpers** has not been used on
  this scale. The saved replies are bounded (one a faulting thread), but
  a fault whose task dies while a helper works on it must be answered
  into nothing, not leaked.
- **Eviction's scan** may be too slow with many tasks; the fallback, a
  reverse map, is a record a cached page.
- **libpager's internals** assume Mach's asynchronous memory-object
  protocol (precious pages, lock requests). Phase 8's ext2fs depends on
  what is kept; anything dropped is listed now.
- **Bare metal** is still not available; every real-CPU figure is under
  KVM on the P53.

## Accepted (2026-11-20)

The plan as written, with its three proposals the owner was asked about:
the helpers (choice 3), a dead server's cached pages (choice 6) and
eviction's scan (choice 5).

## Progress

### Step 2: fault routing in the model (2026-11-20 to 2026-11-21)

Decision 0027 built in the kernel core, as accepted (by a P53 hand-off,
`/srv/joist/handoff/p6-routing`); the choices inside it are the
implementation's, so *(changeable)*.

- **Built:** `joist_task_set_pager(k, cs, task_slot, slot, flags)`, task
  level only, checked as `task_set_fault` (a slot in the task's own space
  or none; `NO_THREAD_CAP` the only flag); one slot and a flags byte in the
  space record. A page fault goes to the pager if its slot names an
  endpoint with SEND, alive; otherwise (no pager, an empty slot, a dead
  endpoint) and for every other kind, to the exception handler (the
  thread's, then the task's), as before.
- **PASS:** `JOIST_FAULT_PASS` (2) from the pager, with a code in `r[1]`.
  Nothing else of that reply reaches the thread (no words, no
  capabilities); the thread wakes, its context back, and the kernel makes
  the fault Call to the exception handler: the same `r[1]`-`r[3]`
  (address, architecture code, pc), and in `r[0]` beside kind and access
  `JOIST_FAULT_PASSED` (bit 16) and the code's low 32 bits (bits 32-63:
  four message registers, all used). At most one pass: a PASS from the
  exception handler, passed or not, ends the thread like any verdict but
  RESUME. No usable exception handler: the task ends (the root's thread
  alone), 0009's rule. Both calls on the faulting thread's context.
- **What the thread record keeps:** the route of its fault call (1 byte,
  in existing padding) and the fault as first sent (4 words): the
  kernel's thread record 384 → 416 bytes, the space record +8; 4 608
  bytes in all at the kernel's 128 threads and 64 spaces.
- **Invariant (`joist__check_ipc`):** faulting exactly when on a route;
  the pager's and a passed call are page faults; the passed mark exactly
  on the passed route. "A passed fault never returns to the pager": a
  per-step check in the property executor and an assertion in CBMC (a
  thread on the passed route before an operation is never on the pager's
  after it).
- **Tests:** 16 unit tests (`test_fault.c`), one for each route 0027
  lists and the edges (a PASS reply's capabilities not delivered; the
  handler dead meanwhile; the root; a pass queued, and left unanswered:
  suspended; through a saved reply; both hops charged to the faulting
  thread; a pager in the faulting task passing with no handler; one
  endpoint in both roles). The property executor gains `task_set_pager`,
  page faults half the time, PASS verdicts from `reply`, `reply_saved` and
  `reply_recv`, and checks of each fault's route and each pass's code;
  floors: 557 faults to a pager, 36 passes, 16 that ended the task, 29
  PASS from an exception handler in the full run. 323 tests in each of the
  six builds of `make -C model check`.
- **Mutations:** 0027's four (a second pass allowed; a page fault to the
  exception handler with a pager set; another fault to the pager; the
  code dropped) and 12 more (`route-*`), 3 for `mm`'s codes; four older
  ones re-pointed at the moved code. `make -C model mutate`: 391 of 391.
- **CBMC:** operations 30 (`task_set_pager`, 418 s) and 34
  (`thread_abort`, 940 s) verify on joist-dev2, with two threads and no
  IPC buffers; each operation keeps every invariant, the 0027 one
  included, and no thread goes from the passed route to the pager's. 31-33
  (`joist_fault`, and `reply` and `reply_saved` with any verdict) are in
  the harness but **did not fit** joist-dev2's 11 GB: with three threads,
  two, one space, the threads fixed (`JOIST_CBMC_FIXED`), split by the
  fault's route (`31/r1`-`r3`), one thread, and the root's space fixed so
  no task can be destroyed, each run was killed while CBMC built its
  formula (425 to 3 479 s). Left out of `CBMC_OPS` and to the unit and
  property tests and the mutations, as 3, 6 and 19 are. Tried again on
  the laptop (23 GB, capped at 20 GB), the owner's choice: op 31 ran out
  of memory in 209 s, op 32 passed 16 GB within half an hour, and the
  owner stopped them (2026-11-21): **31-33 are a known limit**, beside
  Phase 5's 3, 6 and 19. Then on `joist-cbmc`, a 26 GB container on pve1
  (`docs/testbed.md`), at the owner's suggestion: all three killed by the
  out-of-memory killer at 25.9 GiB, 31 in propositional reduction after
  610 s, 32 and 33 still converting SSA after 37 minutes; none reached a
  verdict (`/srv/joist/handoff/p6-cbmc-watch/findings.md`).
  Cut into paths (CBMC's `--paths lifo`, at the owner's asking): memory
  fell to about 1 GB, but op 31 checked 5 791 paths in 12 hours without
  finishing, op 32 4 573 in 9; none failed. Stopped (2026-11-23): the
  owner chose to split them by function instead, the routing code proved
  with task destruction and the scheduler's loan bookkeeping replaced by
  over-approximating stubs. Found on the way: a first op-31 result in
  216 s meant nothing, since my 4-word copy loop failed its unwinding
  assertion and CBMC cuts every path past one (the loop is unrolled now).
- **CBMC, split by function (2026-11-23, a P53 hand-off,
  `/srv/joist/handoff/p6-cbmc-split`):** 31-33 **verify in pieces**,
  `make -C model cbmc-split` (`CBMC_SPLIT_OPS`, 94 pieces; run.sh's
  `OP/f`), on joist-dev2 and joist-cbmc at once, up to 9.5 GB a piece.
  What made them fit:
  - *Contracts* for the run queues' filing and flush (`cbmc/contracts.h`,
    DFCC; `-include`d only by these runs), each proved against the real
    function with `--enforce-contract` (`C/rqfile`, `C/flush`, two
    threads; three by hand). In the pieces the calls go to
    `cbmc/stubs.c`'s stand-ins (`goto-instrument --replace-calls`), which
    do what CBMC's replacement does (assert the requires, havoc the
    assigns, assume the ensures): DFCC's own replacement doubled the
    formula.
  - *The kernel's hold:* each call runs under `joist_sched_hold`/`settle`,
    as the kernel makes every system call (`arch/x86_64/run.c`), so
    filing is noted and done once, by the flush. `rq_file` is then never
    reached, nor is task destruction (the root's space alone: a fault
    with nowhere to go ends only its thread); their stand-ins *assert* so
    and end the path. The one contract the pieces assume is the flush's,
    and it is proved. Thread destruction and the loans are the real code.
  - *Constants, not assumptions:* CBMC's symbolic execution doesn't prune
    by `__CPROVER_assume`, so a split by assumption shrinks nothing (why
    the splits by route of 2026-11-20/21 never helped). The pieces fix
    the verdict (`.vN`), the fault's kind (`.k1` page, `.k7` any other)
    and 32's caller route (`.cN`, `.c4` no caller) as values, and assign
    the fields the invariants force (no hold, nothing noted). Symex had
    built all of task destruction into the pass before the stand-ins.
  - *Invariant groups:* each piece assumes every invariant and asserts one
    group after the call (`.g1`-`.g7`: `joist_check_invariants`' own part,
    ipc, notify, task, sched, map, region), with `--slice-formula`;
    together, every invariant. 0027's and 0033's assertions are in every
    piece.
  Results: 87 of 94 pieces verified on the final files (every one of
  32's, 33's but its pass's groups 5-7, 31's groups 1-4 and 7, both
  contracts; 60 s to 11 min each); the other seven (31's groups 5 and 6
  for both kinds, 33's pass's 5-7) need more than joist-dev2's 9 GB and
  were left queued on joist-cbmc when pve1 went unreachable (31/f.k1.g5
  and .g6 had verified there on the files before the two assumptions
  below). 0027's four mutations, each run once on a piece
  whose path it changes, are caught: a page fault to the exception
  handler with a pager set, and another fault to the pager (31/f.k1,
  31/f.k7: "page faults to a usable pager, all else to the exception
  handler"); the code dropped (32/f.v2.c1: "a pass reaches the exception
  handler with the pager's code"); a second pass (32/f.v2.c2: "any verdict
  but RESUME from the exception handler ends the thread"); 33's runs of
  the last two wait for joist-cbmc.
  **Found** (neither in the routing; both assumptions of the split harness
  until the owner decides): the invariant check accepts an endpoint whose
  queue kind is out of range, which the kernel never stores; and the
  32-bit call sequences wrap, so after 2^32 Calls through one thread
  slot a stale reply capability (a saved reply object, an unanswered
  `reply_to`) is valid again for a new call (I6). Assumed beside the full
  harness's (the root's space alone, two threads, no IPC buffers,
  `routed`): the flush's contract (proved), the hold (the kernel's), queue
  kinds in range, no call count wrapped. Not covered: the model's own
  unheld calls' intermediate filing, and a fault in a task other than the
  root's (task destruction), as before.
  **The owner's answers (2026-11-24):** add the queue-kind check to the
  invariant check, so that assumption goes; widen `call_seq`, `reply_seq`
  and `rseq` to 64 bits, as `ready_seq` is, model first; attempt the
  unheld form's proofs too; and finish the seven large pieces and 33's two
  mutation runs on joist-cbmc. Those changes touch what every piece
  covers, so all the pieces are run again on the final code (a next
  hand-off). pve1 had restarted abruptly on 2026-11-23 with nothing
  logged (not memory: the container's out-of-memory kills stay inside
  it), then ran with a wrong clock and no network until 2026-11-24.
- **CBMC, the owner's three answers and every piece again (2026-11-24, a
  P53 hand-off, `/srv/joist/handoff/p6-cbmc-2`):**
  - *The queue kind:* `joist__check_ipc` reports any endpoint or
    notification whose `qkind` is past `JOIST_Q_WAITERS` (a unit test with
    CBMC's counterexample; mutation `qkind-unchecked`); the split harness's
    assumption is gone. `make -C model check` passes.
  - *64-bit call sequences:* `call_seq`, `reply_seq`, `rseq` and every
    local or parameter carrying one (ipc.c, task.c) are `uint64_t`. A unit
    test answers a stale reply object across what was the 32-bit wrap (the
    caller's count set to 2^32), and one keeps a slot's count past 2^32
    through `thread_spawn`; the IPC property test's odd seeds and the
    executor's starting world start the counts just below 2^32; six
    mutations cut a sequence to 32 bits, each caught. Cost: 8 bytes a
    thread record (416 to 424), nothing a reply object (the field filled
    padding): 1 KB at the kernel's 128 threads. Nothing ABI-visible: no
    call takes or returns a sequence; docs/abi.md unchanged. The split
    harness keeps its no-wrap assumption, at 64 bits.
  - *The unheld form:* 31-33 called without the hold, as the host tests
    call them (`OP/f.u...`, `CBMC_UNHELD_OPS`, run by `cbmc-split`). The
    real filing was too large (more than half of every piece: 262 k
    symbolic steps for 31, 425 k for 33's pass), and `rq_file`'s contract
    can't serve mid-operation (it asks every other thread to be in place,
    and `sc_giveback` changes two threads before filing one). So a second
    contract, M: lists well formed and contexts valid suffice; t ends where
    it belongs and in order with its neighbours; every other thread keeps
    its list, priority and order among the others; proved against the real
    function (`C/rqfilem`, two threads, and `C/rqfilem3`, three, where
    `rq_insert`'s walk back runs; four run-queue mutations each caught).
    The group-5 piece of each split (the one check that reads the queues)
    files through M and asserts I14 at the end; the other groups' pieces
    (`.h`) let the filing set the queue fields to anything (still well
    linked), which no other check reads.
  - *Every piece again, on the final code* (joist-dev2 at 9.5 GB, joist-cbmc
    at 9.5-14 GB, its largest alone at 22 GB): **all 94 held pieces of
    `CBMC_SPLIT_OPS` verify** (both contracts; up to 9.9 GB; the seven
    that had waited for joist-cbmc among them), and 0027's four mutations
    are caught in all six runs (33's two included). **Of the 94 unheld
    pieces, 93 verify** (up to 16.1 GB, 31's group-5 pieces), contract M's
    four mutations caught. **The gap: 33's pass, group 5, unheld**
    (`33/f.u.v2.g5`: I14 at the end of a `reply_saved` that passes a fault
    on, and the requires of every intermediate filing on that path). It
    ran out of memory alone under 22 GB in every form tried: whole, with
    CBMC's own checks off (`.n`; they are the `.h` pieces'), cut by the
    caller's route and by the reply object and slot made constants (`.cN`,
    `.sA.oN`: 196 k symbolic steps, against 156 k held), with CaDiCaL. What
    it costs is the chain of filings through M, each a havoc and an assumed
    ensures that no slicing removes. That path's other invariants and
    memory safety are proved (`33/f.u.h.v2.g*`), and the host tests, which
    run unheld, check I14 after every step. **Recorded as a known gap**
    (the owner, 2026-11-26): not attempted further now. If it is taken up
    again, the next thing to try is a cut in the middle of the pass,
    between the caller's wake-up and the second fault call, with a
    predicate assumed on one side and asserted on the other.
  - The P53's runs: `make -C model check` passes (351 tests in each
    configuration), model mutate 428 of 428 caught, `make -C kernel test`
    61 tests, kernel mutate 64 of 64. `make -C kernel check` on joist-dev2
    passes; a first run failed the selftest `smp4-sched`, a wall-clock
    share measured on 4 TCG-emulated CPUs: under load main fails it as the
    final tree does, idle both pass 6 of 6.

### Step 3: fault routing in the kernel and `mm` (2026-11-20 to 2026-11-21)

- **The call:** system call 89, `task_set_pager` (task, pager slot,
  flags), `docs/abi.md`, `j_task_set_pager` in `user/lib/joist.h` with
  `J_FAULT_PASS`, `J_FAULT_PASSED`, `J_FAULT_CODE` and the codes; a host
  test (`abi_task_set_pager_takes_its_registers`), the user library's
  numbers checked against the kernel's, the ABI fuzzer's list, 2 kernel
  mutations. `run.c`'s root-task check counts a pager for page faults.
- **`mm`:** installs `MM_SLOT` with `task_set_pager` at adoption; answers
  PASS with `SEGV_MAPERR` (outside every region) or `SEGV_ACCERR` (a
  guard, or an access the region forbids), decided by `mm_fault_refusal`
  in `mmlib` (one host test, 3 mutations). A fault it would serve but
  can't (no page: the tree's ceiling, the pool, the kernel refusing)
  passes `SIGBUS`/`BUS_ADRERR` (the owner, 2026-11-21).
  `MM_REPORT_REFUSED` prints passed faults with their code.
- **What changed for the programs that relied on `mm` ending a thread:**
  with no exception handler the task now goes where the thread went.
  `mmroot`'s read-only write, outside and guard cases now check the task
  is gone and `mm` forgets it. `faultroot` doesn't use `mm` (unchanged).
  `cowstress` makes no access `mm` refuses (its runs pass unchanged).
  `glibcroot`: a program a passed fault ends is gone at once (its thread
  count falls: "the program ended", "no exit status", as for a thread
  ended before), so a multi-threaded program no longer lingers to TIMEOUT
  with its other threads; comments updated; no glibc change (no exception
  handler until Phase 7).
- **User tests** (`mmroot`, run on 1, 2 and 4 CPUs emulated, on 1, 2 and 4
  under KVM, and on the checking kernel): "passed": a client's three bad
  accesses (outside, a write to a read-only region, a guard) reach a
  handler of the root's own with kind, the passed mark, the code, address,
  access and pc; the handler rewrites the registers (past the 3-byte
  access, RAX set) and resumes; faults `mm` serves never reach it. "hung
  handler": a handler that takes the passed fault and keeps it
  (`reply_save`) for ever, while `mm` serves a fork's demand-zero and
  copy-on-write faults and a basic client; then the client goes and `mm`
  forgets it.
- **Runs:** `make -C kernel check` (joist-dev2: the P53 has no Limine) all
  passing, 103 selftests, 33 artifacts reproducible; `make -C kernel
  mutate` 63 of 63; `make -C model check` and `mutate` whole; `make -C
  glibc/test check`. glibc not rebuilt (no glibc file changed).
- **Found:** my first user test left the root's receive slots pointing at
  its handler's capability slot, so a later fork's child capabilities
  missed; and each client costs the root its image's pages for good, so
  the hung test runs a basic client, not a steady one, to leave the trees
  test its pages. Three 4-CPU KVM timing tests failed once beside a CBMC
  proof and mutation jobs; quiet, they pass on this tree and on 25dbe81.
- **The owner's answers (2026-11-21):** glibc's codes alone don't name the
  signal (`SEGV_ACCERR` and `BUS_ADRERR` are both 2), so a pass's code
  carries glibc's `si_code` in bits 0-15 and the signal in bits 16-23
  (`JOIST_PASS_CODE`, `JOIST_PASS_SIGNAL`, `JOIST_PASS_SI_CODE`; the kernel
  carries it untouched); and a fault `mm` would serve but can't passes
  `SIGBUS`/`BUS_ADRERR`, so with no handler the task ends, not the thread
  alone. Applied in the review.

### Step 4: decision 0033, the paging protocol (2026-11-21, accepted)

`docs/decisions/0033-the-paging-protocol-mm-and-backing-servers.md`: a
pager capability a file (`io_map`'s result) passed to `mm` in
`MM_REQ_MAP_FILE`; five requests from `mm`'s helpers (`PG_HELLO`,
`PG_READ`, `PG_WRITE`, `PG_UNLOCK`, `PG_EVICTED`), one page each through
the IPC buffer pointed at the pool page; three from the server
(`MM_REQ_PG_SYNC`, `FLUSH`, `SIZE`) on a capability `mm` badges a file;
the page cache, private and shared mappings, eviction and a dead server as
the plan chose; passes with signal and code (the owner, 2026-11-21: glibc's
code in bits 0-15, the signal in 16-23; a fault `mm` can't serve for want
of pages passes `SIGBUS`/`BUS_ADRERR`). The owner's choice: `cap_read`
returns an endpoint capability's identity (object index and generation),
so `mm` can tell two capabilities to one file or one server apart: a small
kernel change, model first, in step 5.

### Step 5: file pages in `mmlib`, host side; `cap_read`'s endpoint identity (2026-11-22, by a P53 hand-off, `/srv/joist/handoff/p6-step5`)

Decision 0033 built in `mmlib` and the kernel core, as accepted (by a P53
hand-off, `/srv/joist/handoff/p6-step5`); the choices inside it are the
implementation's, so *(changeable)*.

- **`cap_read`'s identity (Part A):** for an endpoint capability, `R10`
  holds its object's index plus one (bits 0-31) and the index's generation
  (bits 32-63); 0 for any other but a frame (its size, as before). The
  generation is new: `obj_gen[JOIST_MAX_OBJECTS]` beside `obj_next` in the
  kernel record, bumped at each free (never back to 0), 4 bytes an object
  (1 KiB at 256), one store a free. An invariant (an index never used has
  generation 0, a free one below the high-water mark not), 7 unit tests,
  the property executor's `cap_read` against a shadow that retires an
  index's identity when its endpoint goes, 4 model mutations, CBMC
  operation 35 and, for every operation, "a generation moves exactly where
  an object was freed". The ABI: `docs/abi.md`, `j_endpoint_ident` in
  `user/lib/joist.h`, a host test, a kernel mutation.
- **The file table** (`MM_FILES` 64): mm's capability to the pager, its
  endpoint identity, badge, size, the capability to mm it gave at
  `PG_HELLO`, ready and dead marks. One record a (identity, badge): a
  second capability to a file mm has is deleted. `mm_map_file`
  (`MM_REQ_MAP_FILE`): MM_OK, or MM_PENDING while a helper says PG_HELLO.
- **The page cache is mm's page records** (file, file page, dirty, a state
  while a helper holds it, an age): bounded by the pool; a page shared by
  every mapping of it. MAP_PRIVATE: mapped read-only, a write copies (the
  copy anonymous, its tree's). MAP_SHARED: read-only while clean, the
  first write a PG_UNLOCK, then dirty and writable; a write-back makes every
  mapper read-only first. Past the end: `SIGBUS`/`BUS_ADRERR`; the pager's
  error or death: `BUS_OBJERR` (`mm_fault_at`: RESUME, PASS with the code,
  or WAIT).
- **The work queue and helpers:** `MM_WORK` = 128 entries threads wait on
  (a fault, MAP_FILE's PG_HELLO, `MM_REQ_SYNC`) + one PG_SYNC/PG_FLUSH a
  file; mm's own write-backs (a page mark) and PG_EVICTED notices (a ring of
  64, best effort) after them. `mm_helper_take`/`mm_helper_done`: the
  oldest entry whose server (endpoint identity) has no helper busy; what
  needs no call is done at once; faults on one page share one read. A
  task gone while its fault waits is answered into nothing; a page that
  comes stays cached. `mm_pg_sync`, `mm_pg_flush` (and pager_return),
  `mm_pg_size`, `mm_sync`, `mm_server_gone`; answers through a new ops
  table, `struct mm_pops`.
- **Eviction** below `mm.low`: the oldest clean file pages first, unmapped
  from every mapper by one scan of the tasks' maps, then dirty ones
  written back first; never anonymous memory, never a page in a helper's
  hands, never the last `mm.fresh` (8) pages read in (found by the
  refinement test: a page could be evicted before its waiting thread used
  it, for ever). **Measured** on the host (mm alone): about 2 ns a mapping
  scanned plus ~3 us; 64 tasks x 1000 pages, 0.14 ms a pass (a pass evicts
  as many pages as it is short of). A reverse map is not needed on these
  figures; Joist's (with the kernel's unmaps) are step 6's.
- **A dead server:** its cached pages kept, mapped and served; a dirty one
  dropped (counted) at its last unmap or when its file's last region goes;
  faults on what isn't cached, and a clean page's first write, BUS_OBJERR;
  a new MAP_FILE of it refused.
- **Accounting (0028):** a cached page charged to the tree that faulted it
  in, once; mm's own (`MM_TREE_MM`, `mm.own`) when that tree's last task
  goes, mapped by another or not.
- **`mm_check`** gains the file table, the cache, the queue and the
  helpers, at most one busy a server. Each new record is listed against
  0029 in the hand-off's findings: the file table, the regions' file
  fields and the cache are restartable from the state frames (the dirty
  bit by the write order: cleared after the mappers are made read-only);
  the queue, saved replies, helpers and notices are not.
- **Tests:** 17 unit tests (`test_mm.c`) with a simulated backing server
  (two endpoints, four files, slow, error, past-the-end and death on
  demand; the helpers' steps driven by the test); the eviction scan's
  measurement (`test_mm_scan.c`); the refinement test's abstract machine
  gains files: three files on two servers that die and start again (a new
  endpoint, a new identity), V per file incarnation, MAP_SHARED writes
  reaching disk only through a helper's PG_WRITE carrying V, nothing written
  dropped silently, msync/PG_SYNC/PG_FLUSH checked on their answer, tasks
  waiting on their saved replies, helpers held (slow) and servers hung at
  random, errors injected, waiting tasks killed; every wait answered at the
  end. 1200 steps a seed (750 before). 348 tests in each of the six builds
  of `make -C model check`.
- **Mutations:** 30 new (4 `ident-*`, 26 `mmf-*`: 0033's six and 20 more),
  one re-pointed; `make -C model mutate`: 421 of 421.
- **Runs:** `make -C model check` and `mutate` whole (P53); `make -C kernel
  check` on joist-dev2 (103 selftests, `mmroot` emulated and under KVM on 1,
  2 and 4 CPUs, 33 artifacts reproducible), `make -C kernel mutate` 64 of
  64; CBMC: every operation of CBMC_OPS and 35 verified on joist-dev2 (31-33
  stay the known limit).
- **Found on the way** (each fixed, with a mutation): region capabilities'
  runs could take a cached page with no mapper; a MAP_FILE whose task died
  while its PG_HELLO was in hand was answered twice and could map into the
  next task with that index; a fresh record for a server known dead; a
  sync retrying a failed write; eviction livelock (above).
- **The owner's answer (2026-11-23):** a write-back in flight while the
  server shrinks a file and grows it again would reach the server as stale
  data inside the file, which `mm` can't prevent alone. So `PG_WRITE` will
  carry the file size `mm` knew when it sent the write, and libpager (step
  7) drops a write for a page at or past that size if the file was
  truncated since. Until then the refinement test grows a file only when
  none of its writes is in a helper's hands.
- **Not in this step:** `mm.c` is unchanged (it builds with the new
  `mmlib`, anonymous memory only; `mm.elf` 29 -> 50 KB of text, 287 -> 373
  KB of bss); helpers, `reply_save` and the real IPC are step 6.

### Step 6: the design of `mm`'s helpers on Joist (2026-11-24, accepted)

Step 5 left `mmlib` ready to be driven: a fault or request that needs a
pager returns `MM_FAULT_WAIT` or `MM_PENDING` with a token;
`mm_helper_take` gives a helper its next pager call and `mm_helper_done`
takes its outcome; `mm_pops.answer` answers what waited. `mm.c` is one
passive thread (`ReplyRecv` on `MM_S_EP`, a fallback context, 0025) and
`mmlib` is not thread-safe. The design:

1. **Threads.** The main thread stays as it is. At `MM_REQ_INIT`, `mm`
   makes 4 helpers in its own task (`thread_spawn` on `MM_S_SELF`), each
   with a stack in `mm`'s image, an IPC buffer page of its own and a
   scheduling context of `mm`'s (`sc_create`; 0033: "a scheduling context
   of mm's, budgeted"). The root's donation to `mm` grows by what these and
   item 3's objects cost (`HOST_MM_DONATION`).
2. **No locks: the helpers ask the main loop.** A helper never touches
   `mm`'s records. It calls `mm`'s own endpoint with a helper badge: its
   last call's outcome (`mm_jobres`) in, its next job (`mm_job`) out. The
   main thread runs `mm_helper_done` and `mm_helper_take` and replies; with
   no job ready, it saves the helper's reply (a reply object a helper) and
   answers it when work appears (after every request and outcome). So every
   record is touched by one thread; the helpers' own time pays for these
   calls (a Call lends the helper's context to the passive main thread).
   The page data doesn't go through the main loop: a READ's or WRITE's
   pool page is mapped in `mm`'s space (`MM_POOL_VA`), the helper points its
   IPC buffer at it (call 72) for the pager call, and `mmlib` keeps the page
   the helper's between take and done. The cost: two extra IPCs a pager
   call, beside the pager's own round trip.
3. **Saved replies.** A fault or request that waits is saved
   (`reply_save`) into a reply object from a pool made at `MM_REQ_INIT`, one
   a work entry (`MM_WORK`: 192, plus 4 for the helpers); the token is the
   object's index. Answered by `reply_saved`; `E_PEER` (the task went) is
   `mmlib`'s "answered into nothing". Bounded: a full pool can't happen,
   since one entry a faulting thread is `mmlib`'s own bound.
4. **Files and servers.** `MM_REQ_MAP_FILE` brings the pager capability in
   the message; `mm` moves it to a slot of a new leaf (`MM_S_FILE`, 64
   slots) and reads its identity (`cap_read`, step 5). A server's
   capability to `mm` (given at `PG_HELLO`) carries a file badge, in a
   range apart from tasks' and the root's, and its `MM_REQ_PG_SYNC`,
   `FLUSH` and `SIZE` come to the main loop. A server's death: a
   dead-name notice on each file's capability (call 65), collected in the
   main loop as no-senders are; or a helper's call ending `E_PEER`/`E_GONE`;
   either is `mm_server_gone`.
5. **The synthetic pager** (`user/pagerd`, new): a task serving 0033's
   requests on its endpoint, each page a function of (file, page), writes
   kept in a table of its own, with fault injection set by the root
   (a delay a page, an error at a page, a size, death after N requests, a
   hang).
6. **The stress test** (`user/pageroot`, a new root beside `mmroot`):
   `mm`, two synthetic pagers, and clients (new `mmclient` roles) mapping
   files private and shared, several threads faulting the same and
   different pages, writing, `msync`ing and checking what the pager and a
   second mapping see, with a pool small enough to force eviction; a pager
   killed mid-run (the clients' faults on pages not cached pass
   `SIGBUS`/`BUS_OBJERR` to the root as their exception handler; cached
   pages still served) and a pager that hangs (the other pager's files
   served throughout). On 1, 2 and 4 CPUs, emulated and under KVM, and on
   the checking kernel.
7. **Measured** on the P53: a fault on a cached file page, on one read from
   the pager, and a demand-zero fault.
8. **Not in this step:** glibc's `mmap` of a file and libpager (step 7).

Accepted by the owner (2026-11-24), with item 2's coordination through
`mm`'s own endpoint (no locks), and the helpers' contexts at the priority
of `mm`'s fallback with a budget of 2 ms in 10 ms each, no priority
inheritance from the faulting client in this step (measured instead).
The helper rule changes in this step too (the owner, 2026-11-24; 0033's
amendment): one busy a file, at most 3 of the 4 a server, so a page-in that
faults into another of the same server's pager objects goes on (ext2fs
reads its disk image through a mapping); `mmlib`'s rule and its host tests
and mutations change with it, and the stress test adds a pager whose
page-in faults on a second object of its own.

### Step 6: `mm` on Joist with helpers; the synthetic pager and the stress test (2026-11-26, by a P53 hand-off, `/srv/joist/handoff/p6-step6`)

Step 6's design (accepted 2026-11-24) built, item by item; the choices
inside it are the implementation's, so *(changeable)*.

- **The helper rule** (0033's amendment), host first: `mmlib`'s
  `helper_barred` (one busy a file, at most `MM_SERVER_HELPERS` = 3 of the
  4 a server; for queued work, eviction's write-backs and PG_EVICTED
  notices alike), the oldest eligible work first; `mm_check` holds both
  bounds. Host tests: a nested page-in through a second file of the same
  server goes on (ext2fs's shape), a hostile server holds at most 3 (the
  fourth helper serves another server's newer fault), a hung file stalls
  only its own file, the oldest eligible first; the refinement test checks
  the rule after every take from its own view and has a floor of calls
  taken beside another on one server (199; the old rule makes it 0).
  Mutations: two helpers on one file, a fourth on one server, the old rule
  (fails the nested test), the newest first: caught. Proposed wording for
  0033's *Verification*: "helpers: never two busy on one file nor more than
  3 of the 4 on one server; a page-in that faults on another file of the
  same server goes on; a hung file stalling only its own file's work", and
  among the mutations "two helpers on one file, a fourth on one server, the
  old one-a-server rule (the nested case deadlocks)".
- **`mm.c`:** at MM_REQ_INIT 4 helper threads (`thread_spawn` on
  MM_S_SELF, a 16 KiB stack and an IPC buffer page each in mm's image, a
  context each at the fallback's priority, `MM_FALLBACK_PRIO` 200, 2 ms in
  10 ms, no priority inheritance). A helper calls mm's endpoint with its
  badge, its last call's outcome in and its next out; the main loop runs
  `mm_helper_done`/`mm_helper_take`, and saves an idle helper's reply until
  there is work, so one thread touches the records. A READ or WRITE points
  the helper's IPC buffer at the pool page (call 72). Waiting faults and
  requests are saved in a pool of MM_WORK + 4 reply objects (MM_S_REPLY,
  two leaves), the token an object's index plus one; E_PEER is "answered
  into nothing". MM_REQ_MAP_FILE (the pager capability in the message, in
  a slot of MM_S_FILE, 128 slots, its identity by `cap_read`), MM_REQ_SYNC;
  a server's MM_REQ_PG_SYNC/FLUSH/SIZE on a capability badged
  MM_FILE_BADGE(file, generation) (bit 56; the generation counts PG_HELLOs
  at the index, so an earlier file's capability can't act on a later one).
  The wire format of mm's requests to a pager (MM_PG_REQ, MM_PGR_*) is in
  `mm_proto.h`. A server's death: a dead-name notice (call 65; a bit a
  server, read whenever the loop holds no reply, since the kernel's Wait
  refuses while it does) or a helper's E_PEER/E_GONE, either
  `mm_server_gone`. Write permission: a badge bit, MM_PAGER_W *(the
  owner's question 1)*. MM_REQ_FILE_STATUS (root) counts evictions, lost
  dirty pages, deaths seen, write-back errors. Every new record against
  0029: the saved replies, tokens, helpers' state, badge generations and
  dead-name registrations are not restartable (a restart fails the waiting
  faults as it fails a request in hand, makes the helpers again and
  registers again; the servers' capabilities to mm wait for their files'
  next PG_HELLO); the reply objects, helpers' threads and contexts are made
  again at INIT; the file table and cache are step 5's.
- **The root's donation** (`HOST_MM_DONATION`) grows by MM_HELPER_QUOTA =
  196 reply objects + 4 threads + 4 contexts + 3 leaves + 1 notification =
  **208 units** (592 -> 800 at the user programs' 16 tasks); mm's image by
  80 KiB of stacks and buffers (`mm.elf` text 50 -> 56 KB, bss 373 -> 458
  KB).
- **`user/pagerd`** (new): 0033's requests from four threads, eight files,
  pages PGD_VAL(id, file, page, word), writes kept, PGD_REQ_PEEK for
  clients; fault injection from its work page (a delay a read, an error at
  a page, sizes, death at the Nth request with one in hand, a hang); a
  recursive mode (a read of one file reads another of its own through its
  own mapping from mm); the root's requests to mm made on the capability
  PG_HELLO brought.
- **`user/pageroot`** (new) and `mmclient`'s file roles (MMC_FREAD,
  MMC_FSHARED, MMC_FPROBE, MMC_FBENCH; every file access resumable by the
  root as exception handler): private reads by 4 threads; shared writes by
  4 (their own words and one all write), msync, checked at the pager and
  through a second mapping, a private mapping's write reaching neither; an
  injected error (BUS_OBJERR), the end of a file (BUS_ADRERR), PG_SIZE,
  PG_SYNC, PG_FLUSH; two 200-page files and a shared writer at once in a
  256-page pool, one pager slow (~2 200 pages evicted, PG_EVICTED
  reaching the pagers); the recursive pager (32 nested page-ins, no
  deadlock); a hung pager while the other's files are served, then killed
  (its client's faults BUS_OBJERR); a pager killed mid-run (cached pages
  served through a second mapping, the rest BUS_OBJERR); one dying by
  itself mid-read. mm serves nothing and has every page back at the end.
  `kernel/test/selftest.sh`: on 1, 2 and 4 CPUs emulated and under KVM, and
  on the checking kernel (`chk-kvm-smp2-pageroot`, longer waits: its
  eviction test takes 90 s there).
- **Found and fixed:** (1) with the pool full of cached pages mm kept only
  `mm.low` free, so a new tree's reservation (0028) and a page a tree may
  have past its reservation were refused though clean cached pages could
  go: mmlib now evicts on demand at admission, a fault and REGION_GROW
  (where the pool, not the tree's ceiling, refuses; never inside a walk of
  the maps); a host test and two mutations. (2) Each message offered every
  idle helper work by full scans of the queue and the pool, which made a
  request 3.8 times and a demand-zero fault 1.6 times their cost: an O(1)
  way out in `mm_helper_take` (a count of entries and a flag for mm's own
  work, both in `mm_check`), and the loop stops at the first idle helper
  that gets nothing; three mutations. After: within 1-7 % of main.
- **Measured** (KVM on joist-dev2, `docs/phase6-data/step6-mm-helpers/measurements.txt`): 1
  CPU, 10 boots: a fault on a cached file page 3 635 cycles (1.4 us), one
  read from the pager 18 907 (7.3 us), a demand-zero write fault 7 075; of
  the fault from the pager, the helper's two extra IPCs ~2 910 (the job to
  the parked helper 2 140, its outcome Call 770), the pager's own round trip
  with the page ~4 400, the helper's two ipc_buffer calls 620. On 2 CPUs a
  fault from the pager is ~100 us: each thread woken (the helper, the
  pager's, the client) lands on the other, halted vCPU, ~30 us each under
  nested KVM *(the owner's question 5)*.
- **Runs:** `make -C model check` (P53): 355 tests in each of the six builds
  (two new tests return at once in `small`, whose 4 badge accounts can't hold
  their files' capabilities); `make -C model mutate` **436 of 436** (run in
  two parts: the first was stopped at a tool's time limit after 176, all
  caught; the other 260 run after, all caught); `make -C kernel test` 61
  tests; `make -C kernel mutate` 64 of 64; `make -C kernel check` on
  joist-dev2 with GLIBCTEST and HELLO: exit 0, 110 selftests (`pageroot`'s
  seven and `mmroot`'s seven among them), 35 artifacts reproducible. A first
  `make -C kernel check` failed every `mmroot` run: the root out of memory,
  `mmclient`'s new roles adding 2 pages to each of its ~25 images; the file
  roles are now built only for pageroot (`-DMMC_FILES`).
- **The owner's answers (2026-11-27):**
  1. *Write permission:* the badge bit `MM_PAGER_W` stays; libpager mints
     the two capabilities in step 7.
  2. *Dead-name notices read only when no reply is held:* accepted as is;
     a death nothing asks about is seen late, and a helper's call sees it
     at once. Open: a non-blocking read of a notification's word (a kernel
     change) if late detection ever matters.
  3. *A tree at its own ceiling of cached pages:* **fixed** (2026-11-27):
     where a tree's own ceiling refuses a page (a fault, REGION_GROW), mm
     first evicts the clean cached pages charged to that tree, oldest
     first, its dirty ones marked for write-back (`evict_for`, `evict_n`
     with the tree as filter); only where the pool refuses does it evict
     anyone's. Host test `mm_file_a_tree_at_its_ceiling_evicts_its_own_cache`
     (24 pages read into a ceiling of 12, an anonymous page after, another
     tree's cached pages untouched); mutations `mmf-no-eviction-at-own-ceiling`,
     `mmf-own-ceiling-evicts-anyones`, both caught.
  4. *Two hostile servers can hold all four helpers (3 + 1):* accepted;
     open, a pool sized against it later.
  5. *A fault from the pager ~100 us on 2 CPUs (nested KVM):* to be
     measured on the bare P53 at the exit before any kernel change (wake
     placement, 0018).
  6. *The kernel's 64 badge accounts and 32 dead-name registrations:*
     enough for now; open for Phase 8's servers.
- **Not in this step:** glibc's `mmap` of a file, libpager (step 7).

### Step 7: the design of libpager and glibc's `mmap` of a file on Joist (2026-11-27, accepted)

From the inventory (`docs/phase6-data/step7-libpager/README.md`), 0033,
and step 6's `mm`. What exists: `mm` serves `MM_REQ_MAP_FILE`,
`MM_REQ_SYNC`, a pager's `MM_REQ_PG_SYNC`/`FLUSH`/`SIZE`, and sends 0033's
five `PG_*` requests (`MM_PG_REQ(op)` in `r[0]`, the page in the IPC
buffer) from its helpers; `user/pagerd` answers them by hand. libports,
libiohelp, libfshelp and libtrivfs run on Joist (Phase 5); libpager isn't
built. glibc's `vm_map` refuses a memory object; `mmap` of a file calls
`io_map` then `vm_map`; `msync` calls `vm_region` then `vm_object_sync` on
the object. The design:

1. **libpager built,** Joist's files laid over the Hurd's in
   `hurd/joist/libpager/` and added to `tools/phase5/hurd-libs.sh`; its
   users' interface (`pager.h`, the callbacks) unchanged.
   - **A new `demuxer.c`:** a request whose `r[0]` is `MM_PG_REQ(op)` is
     0033's; anything else is MIG's, as now. `PG_HELLO`: keep the
     capability to `mm` it brings (one a pager, for its own requests);
     answer `pager_report_extent`'s size. `PG_READ`: `pager_read_page`
     into its buffer, copied to the reply's IPC buffer (4 KiB, as
     `pagerd`), the buffer freed; `PG_PAST_END` past the extent; the
     callback's `write_lock` carried in the reply (item 5). `PG_WRITE`:
     `pager_write_page` from the request's buffer, unless the page is at or
     past the size `mm` sent and the extent is smaller now (0033's rule
     against stale writes); an error kept (`pager_get_error`) and returned.
     `PG_UNLOCK`: `pager_unlock_page`. `PG_EVICTED`: `pager_notify_evict`
     if the pager asked for it.
   - **Its calls to `mm`:** `pager_sync`/`_some` are `MM_REQ_PG_SYNC`,
     `pager_flush`/`_some` `MM_REQ_PG_FLUSH`, `pager_return`/`_some` the
     same with `pager_return`'s flag, each a Call on the capability
     `PG_HELLO` brought (nothing to do before it: no page is cached).
     A size change is `MM_REQ_PG_SIZE`, sent by a new
     `pager_joist_set_size` that libdiskfs (Phase 8) and the test
     translator call where the Hurd lets the kernel learn the size at the
     next request.
   - **Threads:** the pager bucket's own libports pool (Phase 5 step 8's
     bounded pool), at least `MM_SERVER_HELPERS + 1` threads, so every
     helper `mm` lets a server have finds a thread even when page-ins nest
     (ext2fs's recursion, step 6). `pager_start_workers`,
     `pager_inhibit_workers` and `pager_resume_workers` map onto it.
   - **Shutdown, as upstream:** `pager_shutdown` syncs and flushes (so
     `mm` writes back and drops every cached page) and then destroys the
     port; a request after it is answered `EOPNOTSUPP` by libports, which
     `mm` passes as `SIGBUS`/`BUS_OBJERR`. No protocol change: a
     dead-name notice is the whole server's death (it fires only when the
     endpoint goes), not a file's.
   - **Reduced or refused:** `pager_offer_page` `EOPNOTSUPP`;
     `pager_change_attributes`, `may_cache`, `copy_strategy` accepted and
     ignored; `pager_write_pages` unused; the asynchronous protocol's
     files (`data-request.c` and the rest, the inventory's list) not
     built.
2. **The two capabilities** (0033: "with or without write permission";
   step 6's `MM_PAGER_W`): `pager_get_port` gives the port's capability
   with `MM_PAGER_W` in its badge, `pager_create_ro_port` the same port's
   without it. Both must reach the one `port_info`: Joist's libports gains
   an alias badge a port (`ports_joist_alias`, one more entry in its badge
   table, removed with the port). *(Question 2.)* `io_map` returns both,
   as `memory_object_t`s (capabilities in its reply).
3. **glibc:**
   - `vm_map` of a memory object becomes `MM_REQ_MAP_FILE` (the
     capability copied into the message, so `mmap`'s
     `mach_port_deallocate` after it is still right; `copy` is a private
     mapping, else `MM_SHARED`; `cur_protection` the permissions); the
     address from the reservation table, as anonymous memory's, the entry
     marked a file's. `vm_deallocate`, `vm_protect` and `vm_region` work on
     it as on anonymous memory (`mm` unmaps a file region, step 5).
   - `msync` (Joist's own file over the Hurd's): `MM_REQ_SYNC` for each
     file region in the range, `MS_ASYNC` as `MS_SYNC` (POSIX allows it),
     `MS_INVALIDATE` a no-op (pages are shared through `mm`'s cache, so
     there is nothing stale to drop); `EINVAL`/`ENOMEM` as POSIX says.
   - `mmap` itself unchanged (the Hurd's): it already handles `io_map`'s
     two objects, `EACCES` for a `MAP_SHARED` write without the writable
     one, and `ENODEV` for a file without `io_map`.
   - `libpager`'s own `pager_memcpy` maps its object into the server
     through the same `vm_map`.
4. **What a fault past the file's end or on a dead server looks like to
   a program:** a pass (`SIGBUS`/`BUS_ADRERR` or `BUS_OBJERR`) to the
   task's exception handler; glibc has no signals until Phase 7, so a
   program without a handler of its own ends, as an anonymous fault does
   today.
5. **`write_lock`** (the inventory; *the owner's answer: `mm` uses it
   now*): `PG_READ`'s reply carries `MM_PGR_WRITABLE` in `r[1]`
   (`mm_proto.h`) when `pager_read_page` gave `write_lock` false. `mm` then
   maps the page writable at once for a write fault through a `MAP_SHARED`
   mapping whose capability carries `MM_PAGER_W` (dirty from then, as after
   a `PG_UNLOCK`), and read-only otherwise; a pager that never sets it (all
   before step 7, `pagerd` by default) gets `PG_UNLOCK` as now. A page that
   was writable at once and is written back stays writable only if its
   next `PG_READ` says so again: a flush or eviction drops it.
6. **The test translator** (the plan's choice 8, step 8): a libtrivfs
   translator serving one file of a few MiB through libpager, its pages
   computed from their offset, writable, written pages kept; `io_map`
   returning both capabilities; `pager_joist_set_size` on `io_truncate`.
   A test client (glibc, static) maps it through `mmap`, `MAP_PRIVATE`
   and `MAP_SHARED`, reads, writes, `msync`s, and checks what a second
   mapping, `io_read` through the translator and the translator itself
   see; past the end (`BUS_ADRERR`); the translator killed mid-run
   (cached pages served, the rest `BUS_OBJERR`); a truncation; an error
   from `pager_read_page`. In `kernel/test/selftest.sh` on 1, 2 and 4 CPUs,
   emulated and under KVM, and on the checking kernel. *(Question 1: one
   hand-off for steps 7 and 8.)*
7. **Measured** under KVM on joist-dev2: a fault from the translator
   through libpager, beside step 6's from `pagerd` (what libports' pool
   and libpager's demuxer add), and `mmap` plus first touch of a page
   against `io_read` of it.
8. **Kept from libpager's own sources:** `pager-memcpy.c` (onto `vm_map`),
   `pager-attr.c` (reduced), `pager-create.c`, `get-upi.c`,
   `pager-port.c`, `pager-shutdown.c`, `pager-sync.c`, `pager-flush.c`,
   `pager-return.c`, `pager-workers.c` as far as they fit, each said in the
   hand-off's record; anything rewritten carries upstream's copyright and
   licence.
9. **Not in this step:** libdiskfs and ext2fs (Phase 8); read-ahead and
   zero-copy (measured first, 0033); fork's inheritance of file mappings
   (Phase 7).

Accepted by the owner (2026-11-27), with:
- *Question 1:* two hand-offs at once, split by what each machine has:
  the P53 builds libpager, glibc's `vm_map` and `msync` and the test
  translator (steps 7 and 8: it has the glibc build and KVM); pve1's
  container 100 makes `mm` use `write_lock` (item 5: `mmlib` host first,
  `mm.c`, `pagerd`'s option to set the flag, tests and mutations), which
  needs only clang and QEMU without KVM. The two meet at `MM_PGR_WRITABLE`,
  defined before either starts; I merge them at review and run the KVM and
  checking-kernel selftests of the whole on joist-dev2.
- *Question 2:* the alias badge in libports (item 2).
- *Question 3:* `mm` uses `write_lock` now (item 5).

### Steps 7 and 8: libpager on Joist, glibc's `mmap` of a file, libpager's test translator (2026-11-27, by a P53 hand-off, `/srv/joist/handoff/p6-step7`)

Step 7's design (accepted 2026-11-27) built, item by item; the choices
inside it are the implementation's, so *(changeable)*. Item 5 (`mm` acting
on `write_lock`) is pve1's hand-off; here libpager sets `MM_PGR_WRITABLE`
and the tests check data, so they pass with either `mm`.

- **libports' alias badge** (item 2): `ports_joist_alias (port, badge)`,
  `ports_joist_alias_right (port)`: a second receive right in the port's
  bucket, its payload the alias badge, in a table of aliases beside the
  table of badges; looked up as the port; its senders hold a reference
  until their own no-senders; removed with the port (destroyed: its
  senders' reference deferred as the port's own; cleaned). glibc's name
  table moves its counter badges to `[1 << 62, 1 << 63)`, so a payload may
  carry bit 63 (`MM_PAGER_W`) and a port without one never reads as
  writable *(the owner's question 5)*. libports' test gains `part_alias`.
- **libpager** (items 1, 2, 8), Joist's files over the Hurd's in
  `hurd/joist/libpager/`, built by `tools/phase5/hurd-libs.sh` (19 objects;
  the asynchronous protocol's 10 files and MIG's `memory_object` server not
  built): a new `demuxer.c` serving 0033's `PG_*` (HELLO keeps mm's
  capability and answers the extent; READ copies `pager_read_page`'s page
  into the reply, `PG_PAST_END` past the extent, `write_lock` clear as
  `MM_PGR_WRITABLE`; WRITE drops stale writes, 0033's rule and a page cut
  off by a shrink until mm reads it again; UNLOCK; EVICTED if asked), the
  rest MIG's; `pager_sync`/`_some` `MM_REQ_PG_SYNC`, `pager_flush`/`_some`
  `MM_REQ_PG_FLUSH` dropping dirty pages, `pager_return`/`_some` writing
  them back first (upstream's meaning: *the owner's question 1*),
  `pager_joist_set_size` `MM_REQ_PG_SIZE`, all waiting for mm's answer;
  `pager_start_workers` the bucket's libports pool (at least
  `MM_SERVER_HELPERS + 1`), inhibit and resume the bucket's RPCs;
  `pager_shutdown` upstream's; `pager_offer_page` `EOPNOTSUPP`, attributes
  kept without effect; `pager_get_port` the writable (alias) capability,
  `pager_create_ro_port` the port's own; `pager-memcpy.c` rewritten for
  clang, no fault recovery until Phase 7's signals.
- **glibc** (item 3): `vm_map` of a memory object is `MM_REQ_MAP_FILE` (the
  capability copied into the message; private if `copy`); the reservation
  marked a file's (shared or private), kept by every cut; `vm_deallocate`,
  `vm_protect` as for anonymous memory; `vm_region` says shared; Joist's own
  `msync.c` (`MM_REQ_SYNC` for each shared part, `MS_ASYNC` as `MS_SYNC`,
  `MS_INVALIDATE` nothing; `EINVAL`, `ENOMEM` checked first). `mmap`
  unchanged: its read-write case fails `EACCES` with two objects *(the
  owner's question 2)*. `glibc/test`'s `test_vm.c` gains file kinds,
  `__jv_map_file` in the property test and msync's plan against the model;
  10 mutations. glibc rebuilt in `~/joist-p5s10/wg`.
- **The test translator** (item 6): `user/pagertr` (`pagertr.c`, a
  libtrivfs translator over libpager, one 3 MiB file, pages from their
  offset, written pages kept, `io_map` returning both capabilities,
  `file_set_size` (the Hurd has no `io_truncate`) calling
  `pager_joist_set_size`, an injected `pager_read_page` error, io_read and
  io_write through `pager_memcpy`; `pagertest.c`, a glibc client with its
  own exception handler), built by `tools/phase6/pagertr.sh`, started by
  `glibcroot -DGT_PAGER`. Checked: private reads and writes (a private
  write seen by nothing else), shared writes seen by a second mapping and
  io_read at once, by the translator after msync; msync's errors; a shared
  write through the read-only capability `EACCES` from mmap and refused by
  mm through vm_map; past the end `BUS_ADRERR`; the error `BUS_OBJERR`;
  `pager_sync`, `pager_return`, `pager_flush`, `pager_offer_page`; a
  truncation (pages past it `BUS_ADRERR` though mm had them); the
  translator killed mid-run (cached pages served through a second mapping,
  the rest `BUS_OBJERR`, io_read failing, mmap refused). On 1, 2 and 4 CPUs,
  emulated and under KVM, and on the checking kernel. Found: a client may
  send the pager's requests itself, `PG_WRITE` through the read-only
  capability included *(the owner's question 3)*.
- **Measured** (item 7; `docs/phase6-data/step7-libpager/measurements.txt`,
  KVM on joist-dev2, 1 CPU, 10 boots): a fault from the translator 275 454
  cycles against pagerd's 18 534; libpager's own round trip 19 256 with a
  page (pagerd's 3 772: the page's buffer is an mmap and a first-touch
  fault) and 3 192 without (pagerd's 1 824); ~100 000 cycles on each hop
  between mm's helper and the translator's thread unexplained *(the
  owner's question 4)*. mmap + first touch against io_read of a page:
  307 732 / 319 251 from the translator, 30 541 / 26 151 cached.
- **Runs:** `make -C model check` 356 tests in each of six builds, `mutate` 438 of 438; `make -C kernel test` 61, `mutate` 64 of 64; `make -C glibc/test check`, `mutate` 51 of 51; `make -C kernel check` on joist-dev2 with GLIBCTEST, HELLO and PAGERTR: exit 0, 117 selftests (the seven `pagertr` runs among them), 35 artifacts reproducible; libports' test seeds 1-7 on 1, 2 and 4 CPUs (one failure in 50 runs, also seen on main).
- **Not in this step:** libdiskfs and ext2fs (Phase 8); `pager_memcpy`'s
  fault recovery (Phase 7's signals); fork's inheritance of file mappings.

### Step 7, item 5: `mm` acts on libpager's `write_lock` (2026-11-27, by a pve1 container-100 hand-off, `/root/handoff/p6-wlock`)

Item 5 of step 7's design (accepted 2026-11-27), built in `mm`, `pagerd` and
`pageroot`; the choices inside it are the implementation's, so *(changeable)*.

- **`mmlib`, host first:** a cached page carries `wok`, set when its
  PG_READ's outcome says MM_PGR_WRITABLE (`mm_jobres.writable`). A write to a
  present read-only page of a MAP_SHARED file region whose capability carries
  MM_PAGER_W (`fwrite`), with `wok`: dirty and writable at once, no PG_UNLOCK.
  Without `wok`, MAP_PRIVATE (COW, as before), a page in a helper's hands
  (waits) or a dead server's (BUS_OBJERR, as a clean page's first write was):
  as before. `wok` goes with the page (eviction, PG_FLUSH and pager_return,
  PG_SIZE, a failed read) and at every write-back (sync, flush, eviction's), so
  the next read decides again; a page read for a read fault with it and written
  later needs no PG_UNLOCK either. `mm_check`: no `wok` on a page with no file or
  in a helper's hands. MM_PAGER_W's test there is defence in depth: a MAP_SHARED
  region never holds W without it (`mm_map_file` and `mm_protect` refuse), so
  its host test makes that record by hand.
- **Tests:** 3 unit tests (`test_mm.c`: the simulated server sets the flag per
  file): a write fault on a page not cached and one read first, both with no
  PG_UNLOCK, a second mapping seeing them, msync writing both; file 1 of the
  same server without the flag PG_UNLOCKing; after a write-back the flag gone;
  MAP_PRIVATE never reaching the file; without MM_PAGER_W refused; the flag lost
  by eviction (reread without it: PG_UNLOCK), by PG_FLUSH and by PG_SIZE, kept
  by a page still cached. The refinement test: file 1's reads mostly set the
  flag (files 0 and 2, the same and the other server, never), and its server
  holds each page's lock as libpager would (locked, unlocked by PG_UNLOCK, read
  writable) and refuses a PG_UNLOCK of a page read writable and a write-back of
  one neither unlocked nor read writable; floors on reads with the flag,
  PG_UNLOCKs of both files and write-backs never unlocked (220, 63, 29, 28 a
  run). 359 tests in each of the six builds of `make -C model check`.
- **Mutations:** 7 new (`mmf-writable-*`): the flag ignored, never taken from
  the outcome, honoured without MM_PAGER_W, honoured for MAP_PRIVATE, kept with
  the page dropped, kept across a write-back, a page made writable but not
  dirty: each caught by a behavioural check (PG_UNLOCK counts, the pager's
  data), all but the MM_PAGER_W one by the refinement test too. `make -C model
  mutate`: **445 of 445** (MUTATE_JOBS=8, the whole list, 2 h 28 min).
- **`mm.c`:** a READ's outcome (the pager's r[1], which the helper returns in
  r[3]) passes MM_PGR_WRITABLE to `mmlib`.
- **`pagerd`:** PGD_WRITABLE, a mask of files whose reads say MM_PGR_WRITABLE
  (0 by default); PG_UNLOCKs counted a file (`user/lib/work.h`).
- **`pageroot`:** `test_write_lock`, on a pager of its own: shared writes by
  four threads to a file read writable and by two to another of the same pager
  without, at once, msync, checked at the pager and through a second mapping;
  no PG_UNLOCK reaches the first, the second asks a page at least; then 400
  pages read through the 256-page pool evict everything and the first file is
  written again, each page read writable again, still no PG_UNLOCK.
  `kernel/test/selftest.sh` expects "page: write_lock ok" in every pageroot run.
- **Runs (pve1, container 100: no KVM):** `make -C model check` (exit 0) and
  `make -C model mutate` 445 of 445; `make -C kernel test` 61 tests.
  **The selftests were not booted:** the container has no Limine (no
  `/usr/share/limine`, no source to build it, no downloads), so no ISO can be
  made; the kernel and every user program of the pageroot and mmroot builds
  were built (`-Werror`), and `pageroot`'s new test has never run. pageroot and
  mmroot on 1, 2 and 4 CPUs emulated, under KVM and on the checking kernel are
  for joist-dev2 at the merge.
- **Found on the way:** a write fault on a MAP_SHARED page not yet mapped that
  needs PG_UNLOCK resumes with the page read-only (the re-step finds it mapped
  and doesn't protect it), so the thread faults once more before it can write;
  one extra fault, not a wrong result; left as it was (a page writable at once
  doesn't have it).
- **Not in this item:** libpager setting the flag (the P53's hand-off).

- **The owner's answers (2026-11-29) to both hand-offs' questions:**
  - *`pager_flush` and `pager_return`:* upstream's meaning kept (`pager_return`
    writes dirty pages back, `pager_flush` drops them); 0033's table and
    `mm`'s comments, which had them reversed, corrected.
  - *glibc's `mmap` of a file read-write:* Joist gets its own `mmap.c`, the
    Hurd's with one change: with both of `io_map`'s objects valid, a
    `MAP_SHARED` mapping uses the writable one and a `MAP_PRIVATE` one the
    read-only one (next commit).
  - *A client sending 0033's requests itself:* a hole; 0033 amended so that
    `PG_HELLO`'s reply gives `mm` a capability of its own for every later
    request, and libpager serves page requests only on it (next commit,
    before anything is pushed).
  - *The ~100 000 cycles a hop between `mm`'s helper and a glibc server's
    thread:* investigated next, with a kernel trace, before Phase 8; with
    the bare-P53 measurement of step 6's question 5.
  - *The name table's counter badges below bit 63; libports' test failing 1
    in 21 on 4 CPUs on main too; a dead server's page read writable refused
    at its first write:* accepted as they are (the flaky test for Phase 7).
  - *The flag after a write-back:* cleared, as built (the design's rule),
    not kept as Mach keeps a page unlocked through a sync.
  - *pve1 could not boot (no Limine in container 100):* pageroot's new
    test, and every selftest, run on joist-dev2 at the merge.
- **At the merge (2026-11-29):** both patches applied cleanly together. On
  its first boot, pageroot's `write_lock` test failed in all seven runs:
  its two writers wrote 32 + 24 pages to one `pagerd`, which keeps 48, so
  the second `msync`'s write-back found the store full. That was the
  test's mistake, not `mm`'s. The second writer now writes 16 pages
  (`cfg_wl_small`, the test's bounds with it). Its five clients and a
  pager then left the root out of memory two tests later (the root keeps
  every image it loads), so pageroot's root pool is 16 MiB
  (`RUN_POOL_PAGES=1024u` in `selftest.sh`, as glibc's tests set it). Then `make -C kernel check`
  on joist-dev2, with GLIBCTEST, HELLO and PAGERTR from step 7's rebuild:
  see the commit.


### Step 7, follow-up: only `mm` may page (0033's amendment of 2026-11-29), and Joist's own `mmap.c` (2026-11-30, by a P53 hand-off, `/srv/joist/handoff/p6-pgauth`)

0033's amendment and the owner's answer to step 7's question 2, built;
the choices inside them are the implementation's, so *(changeable)*.

- **`mmlib`, host first:** a file's record keeps the pager's private
  capability (`mm_file.pslot`), brought by `PG_HELLO`'s reply
  (`mm_jobres.pcap`). A HELLO answered OK without one is the pager's
  error: the mapping, and every MAP waiting on that HELLO, fail
  `MM_E_PAGER`. Every later call (READ, UNLOCK, WRITE, EVICTED) is made on
  it (`pager_slot`); HELLO and the dead-name registration keep the
  capability MAP_FILE brought. Deleted with the file. `mm_check`: ready
  exactly when it has one. The simulated servers (unit, refinement, scan)
  mint a private badge at HELLO and answer page requests only on it; the
  refinement test counts a call on a public badge as something mm must
  never do. Host tests: every kind of call on the private capability, none
  refused; a HELLO without one failing the mapping; the capability dropped
  with the file. Mutations: `mmf-public-capability-after-hello` (0033's),
  `mmf-hello-without-private-capability-accepted`,
  `mmf-private-capability-kept-with-the-file-gone`, all caught.
- **`mm.c`:** the private capability in a leaf of its own, `MM_S_PFILE`
  (896), at `MM_S_PFILE + f`. A second range of `MM_S_FILE` would leave
  no slot for a duplicate in transit with 64 files live. One more quota
  unit (`MM_HELPER_QUOTA`'s leaves 3 -> 4, so `HOST_MM_DONATION` + 1). Each
  helper offers a receive slot of its own (`MM_S_HELPER + 16 + h`, emptied
  before each call). At a HELLO's outcome the main loop keeps what landed
  there only if it is a send capability to the same endpoint as the file's
  (cap_read's identity).
- **libports:** a port has up to `PORTS_JOIST_ALIASES` = 3 aliases (the
  writable one, mm's private one, the next while it replaces the last),
  in one table by badge; `ports_joist_alias_right (port, badge)`; new
  `ports_joist_alias_destroy (port, badge)` (its badge then finds nothing:
  EOPNOTSUPP; its senders' reference deferred as a destroyed port's).
  `ports_joist_alias`: EEXIST, ENOSPC. libports' test: several aliases, a
  fourth ENOSPC, one destroyed with a right to it held, the port cleaned
  once. Seeds 1-7 on 1, 2 and 4 CPUs: 21 of 21.
- **libpager:** `PG_HELLO` checked: the capability it brings must have
  the identity of the task's own capability to mm (`MM_SLOT`, cap_read)
  and a file badge; else `MM_PGR_ERROR`, nothing changed. Then a private
  badge (`3 << 62 |` a count, never reused: Joist can't revoke a badge on
  a send capability) is minted with `ports_joist_alias` and returned as
  the reply's capability; mm's capability and the badge replace an
  earlier HELLO's, the old alias destroyed. Page requests are served on
  that badge only (`MM_PGR_ERROR` otherwise, EVICTED ignored).
- **`pagerd`:** the same (`PGD_PRIV(f, gen)`, `PGD_N_REFUSED`,
  `PGD_N_HREFUSED`). **`pageroot`:** no new image or pager. `mmclient`'s
  `MMC_FREAD`/`MMC_FSHARED` gain `FW_FORGE`: before the role, thread 0
  sends a `PG_READ`, a `PG_WRITE`, a `PG_HELLO` with a capability to mm
  badged for its own task (minted by the root with GRANT: a task's own
  `MM_SLOT` has SEND alone) and one with its pager capability, all
  refused, the page unchanged at the pager. The role after it needs mm's
  private capability intact. On in `test_read` (read-only capability) and
  `test_shared` (writable).
- **glibc:** Joist's own `sysdeps/joist/mmap.c`, the Hurd's (FSF
  copyright, LGPL) with one change: `PROT_READ|PROT_WRITE` with both of
  io_map's objects valid maps the writable one for `MAP_SHARED` and the
  read-only one for `MAP_PRIVATE`, the other deallocated. Rebuilt in
  `~/joist-p5s10/wg` (`make-pgauth.log`, `install-pgauth.log`); the Hurd
  libraries, GLIBCTEST, HELLO, the translator and its client in
  `~/joist-p5s10/pgauth-bins` (joist-dev2: `~/joist-p5s7/p6-pgauth/bins`).
- **`pagertest`:** read-write mappings of the file opened read-write map:
  shared (written, seen by io_read, after msync by the translator), private
  (never reaching it). The client's own `PG_READ`/`PG_WRITE` through the
  read-only and through the writable capability refused, the file
  unchanged (step 7's finding, flipped); a forged `PG_HELLO` refused (with
  a task's capability to mm, with a pager capability), mm's capability
  kept.
- **Mutations by selftest** (each shown by one run of the mutant, not in
  `mutations.txt`): pagerd not checking the badge, pagerd not checking
  PG_HELLO's capability: caught by `pageroot` (`kvm-smp1-pageroot`);
  libpager not checking the badge, libpager not checking PG_HELLO's
  capability: caught by `pagertest` (`kvm-smp1-pagertr`).
- **Found and fixed, an old `mmlib` bug** (the refinement test's small
  build, seed 39, reached it once the private badges changed its course):
  an msync (or `PG_SYNC`) over a page a `pager_return` flush had marked,
  dirty, its write-back still to come, was answered OK before the data
  was the file's. A sync now waits for such a page. Host test
  `mm_file_msync_waits_for_a_flushs_write_back`, mutation
  `mmf-sync-ignores-a-flushs-write-back`: caught. The small build's 4
  badge accounts hold two files now, so two of its refinement coverage
  floors are lower there (calls beside another on one server 30, pages
  evicted 100), and two unit tests that need 6 accounts return at once
  there.
- **Runs:** `make -C model check` 363 tests in each of six builds; `make -C model mutate`
  449 of 449; `make -C kernel test` 61, `mutate` 64 of 64; `make -C glibc/test check`, `mutate`
  51 of 51; libports' test seeds 1-7 on 1, 2 and 4 CPUs, 21 of 21; `make -C kernel check` on
  joist-dev2 with GLIBCTEST, HELLO and PAGERTR from this rebuild: exit 0, 117 selftests (pageroot's
  and pagertr's seven each among them), 35 artifacts reproducible.
- **Not in this step:** a revocable badge (a kernel question);
  the kernel's 64 badge accounts, now two a file mapped (the owner's
  question 1 of this hand-off).
- **The owner's answers (2026-12-01):**
  - *Two badge accounts a file mapped:* accepted; the kernel's 64
    accounts stay open for Phase 8 (the answer of 2026-11-27).
  - *Old private badges never reused, since Joist can't revoke a badge
    (0005); `PG_HELLO` answered on any badge of the file, its capability
    check being what guards it; the forged `PG_HELLO` tested with a
    capability stronger than any task holds; a reply that can't be
    delivered keeping its reference until the next `PG_HELLO`, as
    upstream does:* accepted as built.

### Step 7's question 4: the stall between `mm`'s helper and a glibc server (2026-12-01)

- **Found** with a trace built into the kernel (`-DRUN_TRACE`, off by
  default: a TSC-stamped ring of every kernel entry and exit, idle's
  sleeps and every timer write, printed when the root exits;
  `tools/phase6/trace.py` reads it). The time went to writes of the
  one-shot timer: each leaves the virtual machine, about 34 000 cycles
  under KVM in KVM (`run.c` had said 6 300). Every slow page-in from the
  translator made five: 183 000 of its cycles. The translator's glibc
  threads each run on a scheduling context of their own, and so does
  `mm`'s helper. Every switch between them moved the next event (the
  running context's budget end) and so the timer. `pagerd`'s threads run
  on their caller's context, so they never moved it.
- **Removed** by 0017's amendment (the owner, 2026-12-01): the timer is
  moved only to a sooner moment, or once it has fired. A later moment
  keeps the earlier setting, which fires early and is set right.
  `RUN_LAZY_TIMER=0` builds the old rule. Traced, one CPU: a fault from
  the translator 275 454 -> 65 746 cycles, each hop about 124 000 ->
  22 000, a write fault answered by `PG_UNLOCK` 218 266 -> 22 130; timer
  writes in the bench 10 819 -> 414, early timer interrupts 33 -> 71.
  `docs/phase6-data/stall/measurements.txt`. The benches, both rules
  alternating (5 boots on one CPU, 3 on two): a fault from the
  translator 282 082 -> 60 426 on one CPU, 454 310 -> 353 530 on two
  (the rest there is step 6's question 5); `pagerd` unchanged.
- **Tested:** `sched` gains `test_sooner` (1 ms sleeps beside a spinner
  below the root). A kernel that never moves the timer sooner fails it
  (its sleeps 10 072 us) and passes every other `sched` test.
- **The benches repaired:** since only `mm` may page, both benches'
  direct `PG_READ`s (and the translator's `PG_UNLOCK`) were refused and
  both benches failed (`make check` runs neither, so it went unseen).
  Their direct round trips are now the refused ones: for the translator a
  `PG_UNLOCK` through glibc's server loop, libports and libpager's
  demuxer up to its badge check; for `pagerd` a `PG_READ` up to its own.
- **Seen on the way, not changed:** `schedroot`'s `test_donation` leaves
  its workers running, so a test after it must not need the CPU below
  priority 60 (`test_sooner` runs before it).

### A dead server's cache kept while `mm` was quiet (2026-12-01)

- **Found** at the translator bench's teardown: every bench boot since
  step 7 (all ten of step 7's, unnoticed: its script counted lines) ended
  "mm didn't forget the translator and its client, or lost pages", with
  no tasks left but 128 pages held. A dump of `mm`'s records (a scratch
  build) showed the translator's file live and not dead, its 128 cached
  pages charged to `mm`. `mm`'s main thread read the dead-name
  notification only while it held no reply (the kernel's Wait refuses
  otherwise), so only after a request it couldn't answer at once. After
  the teardown only `STATUS` came, answered at once, and the death was
  never read. The normal `pagertr` test passed because its client went on
  faulting after the translator was killed.
- **Fixed** by 0033's amendment of 2026-12-01 (the owner chose it): a
  watcher thread of `mm`'s own waits on the notification and brings its
  bits to the main thread as a message (`MM_REQ_DEATHS`). Two quota units,
  nothing on the fault path. Tests that read `mm`'s status right after a
  death now give it a moment (`expect_mm_soon`).
- **Tested:** pageroot's `test_quiet_death` (a pager's file cached, its
  client gone, the pager killed, then only status requests): the death
  counted and the 64 pages freed before the first wait. A `mm` that
  ignores the watcher's bits fails it (192 of 256 pages free, no death
  after 200 waits). The translator bench ends "glibcroot: all ok".

### Step 9: the exit run (2026-12-01, by a P53 hand-off, `/srv/joist/handoff/p6-exit`)

The exit run on c660763's files, and the record, `docs/phase6-exit.md`
(accepted by the owner, 2026-12-02).

- **The run:** the host suites, `make -C kernel check`, the stress run, libports'
  test, the benches and glibc's own tests on joist-dev2; `make -C model cbmc` on pve1's
  container 100; the Joist programs built on the P53. Every file the same in
  all three places.
- **New:** `tools/phase6/exit-stress.sh`, after Phase 4's `tools/exit-run.sh`:
  `pageroot` and `pagertr` booted N times on 1, 2 and 4 CPUs under KVM and
  N_CHK on the checking kernel, and `mm`'s refinement test with M seeds
  (M_SLOW under msan and tsan). The counts chosen: N = 50, N_CHK = 20, M =
  10 000, M_SLOW = 1 000 *(for the owner to confirm)*.
- **Passed:** model check (363 tests in each of six builds), model mutate 449 of 449,
  kernel test 61, kernel mutate 64 of 64, glibc/test check and mutate 51 of 51, the
  mig-test's three parts, `kernel check` (117 selftests, 35 artifacts reproducible),
  every stress boot (340 of 340), libports' test 21 of 21, the benches.
- **Failed: `mm`'s refinement test at 10 000 seeds** (9 seeds; it runs 48 in
  `make check`). It has failed at 10 000 since step 5, unseen. Two faults in
  `mmlib`: a `pager_return` (`MM_REQ_PG_FLUSH`) answered done while a page it
  waited on, whose write-back failed, stays dirty and unwritten; and a fault
  answered RESUME whose page `mm_fault_at`'s own eviction pass took before the
  thread ran. Fixed with the owner's answers (below, e4a3175).
- **glibc's own tests** (`phase6-data/exit-glibc-tests/`): 1 930 PASS, 41 UNSUPPORTED,
  1 000 FAIL, 14 TIMEOUT, 75 NO-STATUS of 3 060. 21 changed from Phase 5. Fourteen
  are the glibc-test kernel's 2 048 objects, which `mm`'s helpers now crowd (with
  2 304 they come back; now 2 560, below); five are 0027's routing (a thread's fault with no handler
  now ends its task, where the program used to wait out its time); two are
  timeouts.
- **The benches** (`phase6-data/exit-bench/`): one CPU as the stall's; on two, a
  fault from the translator 483 816 cycles against the stall's 353 530 (bisected
  below). The exit run's own bench shared the P53 with the hand-off's jobs
  and was repeated quiet.
- **Found:** `mm`'s `MM_REPORT_REFUSED` build didn't compile (a shadowed variable; fixed below).
- **CBMC:** `make -C model cbmc`, all 30 operations verified (container 100, 23 h 28 min).

### The exit run's findings, fixed before the exit (2026-12-02)

The exit run (`/srv/joist/handoff/p6-exit`, a P53 hand-off) passed every
suite but one: `mm`'s refinement test with 10 000 seeds (the exit's stress
run, `tools/phase6/exit-stress.sh`) failed in every build, at 9 seeds, for
two faults in `mmlib`, both there since step 5. `make check` runs 48 seeds,
which reached neither. The owner's answers (2026-12-02): fix both, raise
the glibc tests' kernel objects, bisect the 2-CPU figure, the stress sizes
as run.

- **A, `pager_return` answered done with a page unwritten** (seeds 267,
  2903, 7954): `mm`'s own eviction write of a page was in a helper's hands
  when the server's `pager_return` came; `mm_pg_flush` marked the page
  `FLUSH_WRITING` and waited. The write failed: the page went back to
  `CACHED` and dirty, which the flush passed over as tried, and it answered
  `MM_OK`. Now a failed write of a page a flush waits on fails that flush
  (`flush_failed`: `MM_E_PAGER`, as a failed write of its own does). Host
  test `mm_file_a_flush_waiting_on_a_failed_eviction_write_fails`;
  mutation `mmf-flush-ignores-a-failed-eviction-write`.
- **B, a fault's page evicted before its thread ran** (seeds 313, 518,
  2492, 7462, 8566, 9951): a fault that maps a page from the cache ends
  with an eviction pass (`mm_fault_at`), which could take that very page,
  the cache's oldest; the thread faulted again, and under pressure again.
  Now a page mapped from the cache is made the newest, as a page just read
  in is, so the pass can't take it (`MM_FRESH`). Host test
  `mm_file_a_page_mapped_from_the_cache_outlives_the_faults_eviction`;
  mutation `mmf-cache-hit-keeps-its-age`. The change of course moved two of
  the refinement test's region floors (reads 121, writes 117 in 48 seeds):
  120 -> 100.
- **The refinement test with many seeds in every step's runs** (the owner):
  `make -C model refine`, 10 000 seeds under plain, ASan and UBSan, 1 000
  under MSan and TSan.
- **glibc's tests' kernel:** 2 560 objects, not 2 048
  (`tools/phase5/glibc-tests-run.sh`, `GT_KSIZES`): 14 of glibc's tests
  had stopped for want of objects since `mm`'s helpers and watcher took
  about 210 more.
- **`MM_REPORT_REFUSED` built again** (a variable shadowing another).
- **The 2-CPU figure, bisected (not a fault; recorded, not changed):** a
  fault from the translator on 2 CPUs took about 480 000 cycles at
  `c660763` against about 350 000 at `a0d0d83` (median of each boot's
  median, 4 boots each; on 1 CPU both about 60 000). Two experiments on
  `c660763`: the main loop's `j_wait(MM_S_DEADN, 0)` poll put back (the
  watcher kept) about 348 000; the watcher removed (the poll still gone)
  about 475 000. So it is not the watcher's work: removing the poll changed
  where `mm`'s threads ran on the two vCPUs, and traces of both show
  `unmap` costing a mean of 28 700 cycles against 8 300 (a TLB shootdown
  to the other vCPU). In both, `reply_saved` costs about 86 000 cycles on
  2 CPUs: the wake of a thread on the other, halted vCPU, step 6's
  question 5, measured on bare metal at the end.
