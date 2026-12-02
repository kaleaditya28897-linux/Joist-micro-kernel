# Phase 6 exit

**Status: accepted by the owner, 2026-12-02.** Phase 6 (§11, *Paging
protocol and libpager*): its exit criterion, its scope as
`docs/phase6-plan.md` set it and the follow-ups the owner asked for along
the way, and the exit run of every suite on c660763 and of what the fixes
touched on e4a3175 (*Verification*). The work, step by step, is in
`docs/phase6-plan.md`, *Progress*; data in `docs/phase6-data/`.

**The exit run found two faults in `mm`'s library, fixed in e4a3175.** The
refinement test's 10 000 seeds, part of the stress run, failed on 9 seeds,
for two causes in `mmlib` (*Found at the exit*). The test ran 48 seeds in
`make check`, and no step ran more, so neither had been seen. The owner
chose the fixes (2026-12-02); with them all 10 000 seeds pass in every
build, and `make -C model refine` now runs them. Every other suite passed
(*Verification*). CBMC verified all 30 operations (23 h 28 min); the fixes
touch `mm` only, not the kernel core CBMC checks.

## Exit criterion

| Criterion (`joist-microkernel-plan.md` §11, Phase 6) | Met by | Evidence |
|---|---|---|
| A synthetic userspace pager services faults correctly under stress, including concurrent faults, eviction, and pager death | `user/pagerd` (0033's five requests, fault injection: delays, errors, sizes, death at the Nth request, a hang, a recursive mode) under `user/pageroot`: private and shared mappings faulted by four threads at once on the same and different pages, writes and `msync` checked at the pager and through a second mapping; two 200-page files and a shared writer in a 256-page pool (eviction, `PG_EVICTED`); a hung pager while the other's files are served; a pager killed mid-run, one dying by itself mid-read, one killed while `mm` is quiet. `mm`'s refinement test against an abstract machine with files | **Met, after two fixes** (2026-12-01, `tools/phase6/exit-stress.sh`). `pageroot` booted 50 times on each of 1, 2 and 4 CPUs under KVM and 20 times on the checking kernel: 170 of 170 ok, every test's line in each boot, every page back at the end. `kernel check`'s seven `pageroot` runs (emulated 1, 2, 4 CPUs too) also ok. `mm`'s refinement test failed at 10 000 seeds on c660763 (9 seeds: a `pager_return` answered done with a dirty page unwritten, and a fault answered RESUME with its page evicted before the thread ran; *Found at the exit*); fixed in e4a3175, where 10 000 seeds pass under plain, ASan and UBSan and 1 000 under MSan and TSan, and `kernel check` again passes 117 selftests |
| libpager's test translator runs | `user/pagertr`: the Hurd's libpager (Joist's files over it, `hurd/joist/libpager/`) on libtrivfs, libports and glibc, one 3 MiB file; its client `pagertest` maps it through glibc's `mmap` (private and shared, read-only and read-write), reads, writes, `msync`s; past the end, an injected error, a truncation, `pager_sync`/`return`/`flush`, forged paging requests refused, the translator killed mid-run | **Met.** `pagertr` booted 50 times on each of 1, 2 and 4 CPUs under KVM and 20 times on the checking kernel: 170 of 170 ok ("pagertest: all ok"); its seven `kernel check` runs (emulated and KVM, 1, 2, 4 CPUs, the checking kernel) ok |
| A fault the pager passes on reaches the exception handler | 0027: `task_set_pager`, `JOIST_FAULT_PASS` with a code (signal and `si_code`), at most one pass; `mm` the pager of every task it adopts, passing what it refuses (`SEGV_MAPERR`, `SEGV_ACCERR`, `BUS_ADRERR`, `BUS_OBJERR`) | **Met.** `mmroot`'s "passed" (a client's three bad accesses reach the root's handler with kind, the passed mark, code, address, access and pc; resumed), on 1, 2 and 4 CPUs emulated and under KVM and on the checking kernel (7 runs, `kernel check`); `pageroot`'s and `pagertest`'s `BUS_OBJERR` and `BUS_ADRERR` passes. The model: 16 unit tests, the property executor, 0027's four mutations among 449 caught; CBMC op 30 and 31-33 in pieces (`cbmc-split`, 2026-11-24/26; one gap, `33/f.u.v2.g5`) |
| A hung exception handler doesn't stop the memory manager serving other tasks | the pass is a second fault Call on the faulting thread's own context; `mm` answers PASS and goes back to its loop, never waiting on a handler | **Met.** `mmroot`'s "hung handler" (a handler keeps a passed fault for ever while `mm` serves a fork's demand-zero and COW faults and another client), in all 7 `mmroot` runs of `kernel check`; `pageroot`'s hung pager (another pager's files served throughout) in all 170 stress boots |

## What was built

| Scope (`phase6-plan.md`) | Status |
|---|---|
| Fault routing (0027): the model first, then the kernel call and `mm` as pager (choice 1) | done (steps 2-3): `task_set_pager` (system call 89), `JOIST_FAULT_PASS`, the invariant ("a passed fault never returns to the pager"), 16 unit tests, property tests, 0027's four mutations and 12 more; CBMC on 30 and 34 whole, 31-33 in 94 pieces held and 94 unheld (one gap, below). A pass's code carries the signal and glibc's `si_code` (the owner, 2026-11-21). The 32-bit call sequences widened to 64 bits (the owner, 2026-11-24) |
| The paging protocol (choice 2): decision 0033 | accepted 2026-11-21 (step 4); `cap_read` returns an endpoint's identity (step 5, model first, CBMC op 35). Amended three times: helpers one a file, at most 3 a server (2026-11-24); **only `mm` may page** (2026-11-29: `PG_HELLO` checked, a private badge for `mm`, page requests served only on it); **`mm`'s death watcher** (2026-12-01) |
| `mm`'s helpers (choice 3) | done (step 6): 4 helper threads, each on a context of `mm`'s (priority 200, 2 ms in 10 ms), coordinated through `mm`'s own endpoint (no locks), saved replies from a pool of 196 reply objects; one busy a file, at most 3 of 4 a server (0033's amendment of 2026-11-24) |
| File pages in `mm` (choice 4): the page cache, `MAP_PRIVATE`, `MAP_SHARED`, `msync`, past the end, accounting | done (step 5 host side, step 6 on Joist): the cache is `mm`'s page records; private writes copy; shared pages dirty after `PG_UNLOCK` or at once with libpager's `write_lock` (step 7 item 5); a cached page charged once to the tree that faulted it in; a tree at its own ceiling evicts its own cache first (the owner, 2026-11-27) |
| Eviction by a scan of the tasks' maps (choice 5) | done (step 5): oldest clean pages first, dirty ones written back first, never the last 8 read in; on demand at admission, a fault and `REGION_GROW`. Measured on the host (0.14 ms a pass at 64 tasks x 1 000 pages); not measured on Joist (*Carried forward*) |
| A dead backing server (choice 6) | done: its cached pages kept and served, dirty ones dropped and counted, the rest `SIGBUS`/`BUS_OBJERR`. Seen by a dead-name notice; since 0033's amendment of 2026-12-01 by a watcher thread of `mm`'s (`MM_REQ_DEATHS`), so a death is read even while `mm` is quiet |
| libpager on Joist (choice 7) | done (step 7): Joist's `demuxer.c` and calls to `mm` over the Hurd's libpager, its users' interface unchanged; 19 objects, the asynchronous protocol's 10 files not built; `pager_offer_page` refused, attributes kept without effect; libports' alias badges (the writable capability, `mm`'s private one); glibc's `vm_map` of a memory object is `MM_REQ_MAP_FILE`, Joist's own `msync.c` and `mmap.c` (the latter: a `MAP_SHARED` read-write mapping uses `io_map`'s writable object, the owner, 2026-11-29) |
| libpager's test translator (choice 8) | done (step 8): `user/pagertr` and `pagertest` |
| The synthetic pager and the stress test (choice 9) | done (step 6): `user/pagerd`, `user/pageroot`, `mmclient`'s file roles |

Follow-ups the owner asked for during the phase, built and in the exit run:

- **Only `mm` may page** (0033's amendment of 2026-11-29; step 7's
  follow-up, 2026-11-30): a client holding a file's pager capability could
  send `PG_WRITE` through the read-only one. Now `PG_HELLO` is checked
  (the capability it brings must name `mm`'s endpoint and carry a file
  badge), its reply gives `mm` a private badge, and page requests are
  served only on it; `mm` keeps it in `MM_S_PFILE`. Tested by `pagerd`
  and libpager, a client's forgeries refused in `pageroot` and `pagertest`.
- **The timer moved only to a sooner moment** (0017's amendment of
  2026-12-01): each write of the one-shot timer leaves the virtual machine
  (about 34 000 cycles under KVM in KVM); a switch between threads on
  different contexts moved it at every switch. Now it is written only when
  the next event is sooner, or once it has fired; `RUN_LAZY_TIMER=0` builds
  the old rule. A fault from the translator 275 454 -> 65 746 cycles (one
  CPU, traced). Tested by `schedroot`'s `test_sooner`.
- **`mm`'s death watcher** (0033's amendment of 2026-12-01): `mm` read
  dead-name notices only while it held no reply, so a death that came
  while it was quiet stayed unseen (the translator bench's teardown left
  128 pages held). A watcher thread brings the notification's bits as a
  message. Tested by `pageroot`'s `test_quiet_death`.
- **The invariant check rejects an out-of-range queue kind** and the call
  sequences are 64 bits (the owner, 2026-11-24, from CBMC's split).
- **A tree at its own ceiling evicts its own cached pages** (the owner,
  2026-11-27).

Decisions this phase: 0033 (new, accepted 2026-11-21, amended 2026-11-24,
2026-11-29 and 2026-12-01); 0027 built; 0017 amended (2026-12-01).

## Measurements

KVM on joist-dev2 (nested on the P53), so the VM's figures, not bare
metal's; cycles of the TSC.

| What | Result | Data |
|---|---|---|
| A fault on a cached file page, one from `pagerd`, a demand-zero fault (step 6; 1 CPU, 10 boots) | 3 635, 18 907, 7 075 cycles. Of the fault from the pager: the helper's two extra IPCs ~2 910, the pager's round trip with the page ~4 400. On 2 CPUs a fault from the pager is ~100 us: each woken thread lands on the other, halted vCPU (step 6's question 5, open) | `step6-mm-helpers/` |
| Eviction's scan (step 5, host) | about 2 ns a mapping scanned plus ~3 us; 0.14 ms a pass at 64 tasks x 1 000 pages: no reverse map needed | `phase6-plan.md`, step 5 |
| A fault from the translator through libpager (step 7; 1 CPU, 10 boots) | 275 454 cycles against `pagerd`'s 18 534; `mmap` + first touch against `io_read` of a page: 307 732 / 319 251 from the translator, 30 541 / 26 151 cached | `step7-libpager/` |
| The stall (0017's amendment; both timer rules, 5 boots on one CPU, 3 on two) | a fault from the translator 282 082 -> 60 426 cycles on one CPU, 454 310 -> 353 530 on two; `pagerd` unchanged. Traced: timer writes over the bench 10 819 -> 414 | `stall/` |
| The exit benches (c660763: 5 boots on one CPU, 3 on two, of the translator's and `pagerd`'s) | one CPU as the stall's: a fault from the translator 59 044 cycles, `pagerd`'s cached 3 610, from the pager 17 930, demand-zero 6 986. Two CPUs: `pagerd`'s from the pager 248 144 (stall 255 152), **the translator's 483 816 (stall 353 530)**: bisected, a change of where `mm`'s threads run, not a fault (below). The exit run's own benches shared the P53 with the hand-off's jobs and read 15-20 % high; the figures here are a quiet rerun | `exit-bench/` |
| The 2-CPU figure, bisected (2026-12-02; a fault from the translator, median of each boot's median, 4 boots each) | a0d0d83 ~350 000 cycles, c660763 ~480 000; c660763 with the main loop's `j_wait(MM_S_DEADN, 0)` poll put back ~348 000, with the watcher taken out (no poll) ~475 000. So the poll's removal, not the watcher's work: it moved `mm`'s threads across the two vCPUs, and `unmap` went from a mean of 8 300 to 28 700 cycles (a TLB shootdown to the other vCPU, traced). In both, `reply_saved` ~86 000 on 2 CPUs: the wake of a thread on the other, halted vCPU (step 6's question 5). One CPU: ~60 000 in all | `phase6-plan.md`, *The exit run's findings* |

## Found along the way

- **Kernel and model:**
  - The invariant check accepted an endpoint whose queue kind was out of
    range (CBMC's split harness had to assume it); now checked.
  - The 32-bit call sequences wrapped: after 2^32 Calls through one thread
    slot a stale reply capability was valid again (I6). Widened to 64 bits.
  - Each write of the one-shot timer costs about 34 000 cycles under KVM in
    KVM, not Phase 3's 6 300; with a glibc server's threads on contexts of
    their own it was most of a page-in from the translator (0017's
    amendment).
  - CBMC: 31-33 (`joist_fault`, `reply`, `reply_saved` with any verdict)
    did not fit in 11, 20 or 26 GB whole, nor finish by paths; they verify
    split by function, with contracts for the run queues proved against the
    real code. A first op-31 result in 216 s meant nothing (a 4-word copy
    loop failed its unwinding assertion and cut every path).
- **`mm`:**
  - Region capabilities' runs could take a cached page with no mapper; a
    `MAP_FILE` whose task died while its `PG_HELLO` was in hand was
    answered twice; a fresh record for a server known dead; a sync retrying
    a failed write; eviction livelock (a page evicted before its waiting
    thread used it: the last 8 read in are kept). All step 5, each with a
    mutation.
  - With the pool full of cached pages, a new tree's reservation and a
    page past it were refused though clean pages could go: eviction on
    demand (step 6).
  - Each message offered every idle helper work by full scans: a request
    3.8 times and a demand-zero fault 1.6 times their cost; now O(1) (step 6).
  - A tree at its own ceiling of cached pages was refused rather than
    evicting its own (the owner's question 3, fixed 2026-11-27).
  - An `msync` over a page a `pager_return` flush had marked, its
    write-back still to come, was answered before the data was the file's
    (step 7's follow-up; found by the refinement test's small build).
  - A dead server's cache was kept while `mm` was quiet (the watcher).
  - A write fault on a `MAP_SHARED` page not yet mapped that needs
    `PG_UNLOCK` resumes read-only and faults once more (left as is).
- **The protocol:** a client could send 0033's requests to the server
  itself, a `PG_WRITE` through the read-only capability included (only
  `mm` may page now). A write-back in flight across a shrink and regrowth
  could land stale data: `PG_WRITE` carries the size `mm` knew, libpager
  drops such a write (the owner, 2026-11-23).
- **libpager and glibc:** `pager_flush` and `pager_return` were reversed
  in 0033's table and `mm`'s comments (upstream's meaning kept); glibc's
  `mmap` of a file read-write failed `EACCES` with two objects (Joist's own
  `mmap.c`).
- **Tests:**
  - `mmroot`'s first user test left the root's receive slots on its
    handler's slot; each client costs the root its image's pages for good.
  - `mmclient`'s file roles left the root out of memory in every `mmroot`
    run: built only for `pageroot` now (`-DMMC_FILES`).
  - At the merge of step 7, `pageroot`'s `write_lock` test filled `pagerd`'s
    store (the test's mistake), then the root ran out of memory: its pool
    is 16 MiB.
  - Both benches had been broken since only `mm` may page (their direct
    `PG_READ`s refused), and `make check` runs neither; the translator
    bench's teardown had reported a leak in every boot since step 7,
    unnoticed because its script counted lines.
  - `schedroot`'s `test_donation` leaves its workers running.
- **Machines:** pve1 restarted abruptly on 2026-11-23 with nothing logged,
  then ran with a wrong clock and no network until 2026-11-24. Container
  100 has no Limine: no ISO can be made there.
- **At the exit** (all fixed in e4a3175 but the 2-CPU figure, which is
  recorded):
  - **`mm`'s refinement test failed at 10 000 seeds** (9 of 10 000: 267,
    2 903 and 7 954; 313, 518, 2 492, 7 462, 8 566 and 9 951). It ran 48
    in `make check` and no step ran more. At 10 000 it has failed on every
    commit since file pages came in (step 5: 6c0e4f4, e4fa5e8, c02ce82,
    16aafb2, on the `msync` fault 0b47a05 fixed). Two causes, both in
    `mmlib`, traced in a scratch copy:
    - *A `pager_return` answered done with a page unwritten* (3 seeds).
      `mm`'s own eviction write-back of a page is in a helper's hands when
      the server's `MM_REQ_PG_FLUSH` (`pager_return`, write back first)
      comes. The page is marked FLUSH_WRITING, and the flush waits for that
      write. The write fails (the pager's error): the page goes back to
      CACHED and dirty, and only the write's own work, here none, is marked
      failed. The flush finds the page CACHED, skips it as "tried already",
      and answers `MM_OK`.
    - *A fault answered RESUME with its page gone* (6 seeds).
      `mm_fault_at` maps a cached file page, then calls `mm_evict`, which
      evicts that page (2-5 pages a time) before the thread resumes. On
      Joist the thread faults again. Under pool pressure it can lose the
      page each time (the livelock step 5 closed for pages read in, with
      `mm.fresh`, but not for a page mapped from the cache).
    - Fixed: a failed write of a page a flush waits on fails that flush
      (`flush_failed`, `MM_E_PAGER`); a page mapped from the cache is made
      the newest (`age = ++clock`), as a page just read in is. A host test
      and a mutation each (`mmf-flush-ignores-a-failed-eviction-write`,
      `mmf-cache-hit-keeps-its-age`). The refinement test's region floors
      moved with B (reads 121, writes 117 in 48 seeds): 120 -> 100.
  - Fourteen of glibc's tests changed because the glibc-test kernel's 2 048
    objects ran short: `mm` takes about 210 more since step 6 (the helpers'
    reply objects, threads, contexts, the watcher). With 2 304 they return
    to Phase 5's results (`exit-glibc-tests/`). Now 2 560
    (`glibc-tests-run.sh`, `GT_KSIZES`); the 21 rerun with it: the 14 back,
    and `stdlib/tst-strtod-round` and `math/test-float128-fma` FAIL or
    TIMEOUT by run, as in Phase 5 (float128 failures; strtod-round ends
    right at the 60 s limit).
  - `mm`'s `-DMM_REPORT_REFUSED` build didn't compile (a shadowed `r` in
    `mm.c`); fixed.
  - The benches' 2-CPU figure for a fault from the translator is 37 % above
    the stall's: bisected to the main loop's poll that the watcher replaced
    (*Measurements*), a change of thread placement; recorded, not changed.

## Decided at the exit

- **The stress run's counts** (`tools/phase6/exit-stress.sh`, after Phase
  4's `tools/exit-run.sh`): `pageroot` and `pagertr` each booted 50 times a
  configuration under KVM on 1, 2 and 4 CPUs and 20 times on the checking
  kernel (2 CPUs); `mm`'s refinement test with 10 000 seeds under plain,
  asan and ubsan and 1 000 under msan and tsan. Confirmed by the owner
  (2026-12-02).
- **The faults the refinement test found** (*Found at the exit*): fixed as
  proposed (the owner, 2026-12-02): a failed write of a page a flush waits
  on fails that flush (`MM_E_PAGER`, as a failed write of its own does);
  the page a fault has just mapped from the cache made the newest, so that
  fault's own eviction pass can't take it. 10 000 seeds again, and a
  mutation for each (e4a3175).
- **Many seeds in every step's runs** (the owner): `make -C model refine`,
  10 000 seeds under plain, ASan and UBSan, 1 000 under MSan and TSan.
- **The glibc tests' kernel objects** raised to 2 560 (the owner).
- **The 2-CPU figure** bisected now under KVM (the owner): thread
  placement, recorded (*Measurements*); the wake cost goes with step 6's
  question 5 to bare metal.

## Carried forward / open

- **Bare metal:** every figure is under KVM in KVM on joist-dev2. The
  owner: bare metal at the very end, after everything else. With it: wake
  placement on 2 CPUs (step 6's question 5: a fault from a pager ~100 us,
  each woken thread landing on the other, halted vCPU; 0018), and the
  2-CPU cost of a fault from the translator (353 530 cycles after the
  stall's fix, 483 816 at the exit: `exit-bench/`; the difference is where
  `mm`'s threads land, with the cross-vCPU `unmap` and wake it brings).
- **The kernel:**
  - Its 64 badge accounts, now two a file mapped (the writable alias and
    `mm`'s private one), and 32 dead-name registrations: enough now, open
    for Phase 8's servers.
  - A revocable badge: Joist can't revoke a badge on a send capability
    (0005), so libpager's old private badges are never reused.
  - A non-blocking read of a notification's word, if late death detection
    ever matters again (the watcher answers it for now).
- **`mm`:**
  - Two hostile servers can hold all four helpers (3 + 1); a pool sized
    against it later.
  - Eviction's scan measured on the host only; on Joist, with the kernel's
    unmaps, not yet.
  - 0029 for the new records: the file table, the regions' file fields and
    the cache are restartable from the state frames; the saved replies,
    tokens, helpers' state, badge generations and dead-name registrations
    are not (a restart fails the waiting faults, makes the helpers and the
    watcher again, registers again). New since step 6: the private
    capability (after a restart `mm` asks `PG_HELLO` again, and libpager
    replaces the badge) and a page's `wok` flag (lost: the next read decides
    again).
- **libpager:** `pager_memcpy`'s fault recovery (Phase 7's signals); fork's
  inheritance of file mappings (Phase 7); read-ahead and zero-copy,
  measured first (0033).
- **Phase 8:** libdiskfs and ext2fs on libpager.
- **CBMC:** the known gap `33/f.u.v2.g5` (I14 at the end of an unheld
  `reply_saved` that passes a fault on; the owner, 2026-11-26), beside
  Phase 5's 3, 6 and 19; and 31-33 whole stay out of `CBMC_OPS` (they
  verify only in `cbmc-split`'s pieces).
- **Tests:**
  - libports' test fails about 1 in 21 on 4 CPUs, on main too (Phase 7).
  - `schedroot`'s `test_donation` leaves its workers running, so a test
    after it must not need the CPU below priority 60.
  - The benches are outside `make check`, which let both break unseen
    (the refused `PG_READ`s, the teardown's leak).
  - `smp4-sched` can fail a wall-clock share on 4 emulated CPUs under load.
  - `mm`'s refinement test runs 48 seeds in `make check`; `make -C model
    refine` (10 000) is now part of each step's full runs.
  - `MM_REPORT_REFUSED` builds again but is not in `make check`.
  - glibc's `stdlib/tst-strtod-round` ends at the harness's 60 s limit, so
    it is FAIL or TIMEOUT by run.

## The kernel at exit

Counted as Phase 5's record counts (non-blank, non-comment lines; `.c`,
`.h`; "All" every line), at c660763.

| | Code | All | Phase 5's exit (code) |
|---|---:|---:|---:|
| `kernel/core` (the object layer) | 5 440 | 6 409 | 5 340 |
| `kernel/include/joist` | 563 | 1 449 | 537 |
| `kernel/mem` | 589 | 784 | 589 |
| `kernel/sys` | 642 | 844 | 635 |
| `kernel/elf` | 151 | 201 | 151 |
| `kernel/lib` | 83 | 102 | 83 |
| **Portable C** | **7 468** | **9 789** | **7 335** |
| `kernel/arch/x86_64` (C) | 2 530 | 3 340 | 2 423 |
| Assembly (`isr.S`, `syscall.S`) | 130 | 186 | 130 |
| **Kernel total** | **10 128** | **13 315** | **9 888** |
| `servers/mm` (not the kernel; at e4a3175) | 4 130 | 5 163 | 2 037 |
| `glibc/sysdeps/joist` (not the kernel) | 5 659 | 8 978 | 5 338 |
| `hurd/joist` (Joist's files over the Hurd's) | 1 988 | 3 662 | 1 092 |
| `third_party/mig/joistmig.c` | 1 291 | 1 505 | 1 291 |

`hurd/joist`'s "All": Phase 5's record gives 2 010 lines; the counter
used here finds 2 018 at that commit (and 3 662 now), a plain `wc -l` of
its `.c` and `.h` files 2 010 (and 3 654 now). The 8 lines are the
counter's, at both commits; its code lines agree with Phase 5's.

Against the tripwire (§5.1: about 15 000 lines of C in the core kernel,
excluding arch-specific code), portable C is 7 468, 133 more than at Phase
5's exit (0027's routing, `cap_read`'s identity, the 64-bit sequences, the
lazy timer; the kernel is the same at e4a3175); `mm` doubled (2 037 ->
4 130), as the plan's risks foresaw.

| | |
|---|---|
| Model tests | 365 at e4a3175, 363 at c660763 (`JT_TEST` in 31 files), under plain, ASan, UBSan, MSan, TSan and the small build (Phase 5: 306); CBMC on 30 operations (`CBMC_OPS`; Phase 5: 27), and 31-33 in `cbmc-split`'s 94 held and 94 unheld pieces |
| Kernel host tests | 61, in five builds (Phase 5: 59) |
| Boot self-tests | 80 `run` lines in `kernel/test/selftest.sh` (Phase 5: 78); 117 selftests run by `kernel check` |
| Mutations | 451 in `model/test` at e4a3175, 449 at c660763 (Phase 5: 372), 64 in `kernel/test` (61), 34 in `tools/mig-test` (34), 51 in `glibc/test` (41) |
| User programs | 34 in `user/` (Phase 5's 31 and `pagerd`, `pageroot`, `pagertr`); `servers/mm`; the Hurd's `trans/hello` and libpager |

## Verification

The exit run, on c660763 (and `tools/phase6/exit-stress.sh`, new), started
2026-12-01 16:08-16:12 UTC: joist-dev2 (KVM, nested on the P53) unless
said; CBMC on pve1's container 100; the Joist programs built on the P53.

| Suite | Result |
|---|---|
| `make -C model check` | 363 tests, 0 failed, under plain, ASan, UBSan, MSan, TSan and the small build (16:09-16:29) |
| `make -C model mutate` | 449 of 449 caught (MUTATE_JOBS=6, 2 h 31 min) |
| `make -C kernel test` | 61 tests, 0 failed |
| `make -C kernel mutate` | 64 of 64 caught |
| `glibc/test` check and mutate | `test-vm` 2 000 seeds ok and `test-gsync` 0 failed in every build; 51 of 51 caught |
| mig-test: round trips, fuzz, mutate | 74 000 calls over 1 000 seeds, 0 failed (-O1 and -O2); 5 050 469 fuzz runs in 601 s, no crash; 34 of 34 caught |
| `make -C kernel check` (`GLIBCTEST`, `HELLO`, `PAGERTR` from the P53's build of c660763) | exit 0: host tests 61 of 61 in each of five builds; **117 selftests ok, none failed** (`mmroot`'s, `pageroot`'s and `pagertr`'s seven each, `sched`'s four with `smp4-sched`); 35 artifacts reproducible; clang-tidy and scan-build clean; BIOS and UEFI boots (19:22-19:42) |
| The stress run (`tools/phase6/exit-stress.sh`, N = 50, 20 on the checking kernel; M = 10 000, 1 000 under msan and tsan) | **Failed on c660763; its refinement part passes on e4a3175 (below).** Boots: `kvm-smp1/2/4-pageroot` 50 of 50 each, `chk-kvm-smp2-pageroot` 20 of 20 (5 815 s), `kvm-smp1/2/4-pagertr` 50 of 50 each, `chk-kvm-smp2-pagertr` 20 of 20: 340 of 340. **The refinement test failed in all five builds** at seed 267 (`PG_FLUSH of file 0 done: page 9 is ... on disk, ... written`). Rerun as it ran (joist-dev2, quiet): the same. Every seed alone, on the P53: 9 of 10 000 fail (*Found at the exit*); with both causes worked around in a scratch copy, 0 of 10 000 |
| libports' test server, fault injection | 21 of 21: seeds 1-7 on 1, 2 and 4 CPUs |
| The benches (5 boots on one CPU, 3 on two) | 16 of 16 ok, twice (the second quiet; `exit-bench/`) |
| glibc's own tests (`phase6-data/exit-glibc-tests/`) | 1 930 PASS, 41 UNSUPPORTED, 1 000 FAIL, 14 TIMEOUT, 75 NO-STATUS of 3 060 (Phase 5: 1 938, 41, 1 003, 21, 57); 21 changed, each rerun alone with the same result and explained: 14 the kernel's objects, 5 0027's routing, 2 timeouts |
| `make -C model cbmc` (container 100 on pve1, CBMC_JOBS=1) | **all 30 operations verified** ("cbmc: all 30 operations verified", exit 0), 2026-12-01 16:08 to 2026-12-02 15:36 (23 h 28 min; the longest op 24, 10 746 s); `exit-cbmc/`. Phase 5: 27 in 14.7 h |

Where these ran: CBMC on container 100 from 16:08; the rest on joist-dev2
(`host-suites.sh`, then `chain.sh`, then `chain2.sh`), 16:09-22:20.
The Joist programs were built on the P53 (`~/joist-p5s10/exit-build.status`,
every step exit 0). The files are the same in all three places (the
SHA-256 of every tracked file). Nothing was cut off by a restart.

Again on e4a3175 (2026-12-02), for what the fixes touch (`mmlib`, `mm.c`,
the model's tests, the glibc tests' sizes; the kernel unchanged):

| Suite | Result |
|---|---|
| `make -C model check` (P53) | 365 tests, 0 failed, in each of the six builds |
| `make -C model mutate` (P53, MUTATE_JOBS=3) | 451 of 451 caught, the two new ones included (6 h 13 min) |
| `make -C model refine` (P53) | 10 000 seeds ok under plain, ASan and UBSan; 1 000 under MSan and TSan |
| `make -C kernel check` (joist-dev2) | exit 0, 117 selftests ok |
| glibc's 21 changed tests, rerun with 2 560 objects (joist-dev2) | the 14 capacity cases back at Phase 5's results; the two float128 tests as in Phase 5, twice alone on a quiet machine |
| `MM_REPORT_REFUSED` | builds (with the glibc tests' `mm` sizes) |
