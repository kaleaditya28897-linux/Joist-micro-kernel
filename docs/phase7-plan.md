# Phase 7 plan: the glibc port

**Status: accepted by the project owner, 2026-12-02,** with every choice
as proposed: a stub `proc` and a stub exec server on the Hurd's interfaces,
replaced in Phase 8 (choices 2, 6); `set_tls_base`, a kernel call (choice
5); the signal path's four calls kept and measured first (choice 4); `fork`
with file mappings carried over in `mm` (choice 3); a small in-memory stub
filesystem (choice 8). Each choice ends with how it ranks against §1.1's
goals.

Phase 7 of §11: *glibc port* (3-5 months). The plan calls it the riskiest
phase and gives it its own exit criterion so that an overrun shows.

## The goals this plan answers to

§1.1, in order. Every choice below ends with how it ranks against them.

1. **Reliability (QNX):** no glibc mechanism may let one program stop a
   server or `mm` serving others: a signal, a `fork` or an `exec` is the
   program's own work, never a server's wait on it (0024, 0027).
2. **Resilience (Minix 3):** the client-recovery module's skeleton lands
   now (`docs/client-recovery.md` §7), so Phase 9's restarts have a record
   per descriptor to work from.
3. **POSIX:** files, `fork`, `exec`, `posix_spawn`, signals with their
   codes, threads, statically and then dynamically linked.
4. **Reuse of the Hurd:** `sysdeps/mach/hurd` kept as it is wherever it can
   be; Joist's own files in `sysdeps/joist` (0031), and the Hurd's RPC
   interfaces (`proc.defs`, `exec.defs`, `fs.defs`, `io.defs`) kept, so
   Phase 8's servers drop in for Phase 7's stubs.
5. **Performance:** `fork`, `exec`, a signal's delivery and a dynamic
   program's start measured against Phase 4-6's figures and the testbed's.

## Inputs

- **The plan's Phase 7** (`joist-microkernel-plan.md` §11):
  - continue `sysdeps/joist` from Phase 5 (0031), `sysdeps/mach/hurd`
    edits minimal;
  - static linking first; dynamic linking and the loader second, as a
    step shown on its own;
  - `fork` (task create, `mm`'s COW clone, the capability copy),
    `posix_spawn`, signals over native fault IPC (the signal thread as the
    exception handler of 0027, `SIGSEGV` and `SIGBUS` with their codes),
    pthreads on native threads;
  - the client-recovery module's skeleton (§7.3);
  - **exit:** a statically linked C program using files, `fork`, `exec`,
    signals and threads runs correctly against a stub filesystem; then the
    same dynamically linked.
- **What is there** (Phase 5's `sysdeps/joist`, 87 files): the Mach layer
  on capabilities (names, ports, MIG through the windows, 0032), `htl` on
  Joist threads, futexes (`gsync` over per-thread notifications, 0014 B),
  `malloc` over a region, `mmap` of anonymous memory and (Phase 6) of a
  file, `msync`. `_Fork` refuses (`ENOSYS`); there is no signal thread, no
  `exec`, no `proc`. glibc builds with Clang (0002's first condition met
  in Phase 5), and its dynamic objects build (`ld.so` holds the name
  table) but no dynamic program has run on Joist.
- **Below glibc:** `mm` forks a task (COW clone, 0011, 0023's amendment of
  2026-10-29), the kernel copies capabilities in batches (0022), a fault
  goes to the pager and then to an exception handler with a POSIX code
  (0027, Phase 6), threads can be suspended, aborted, read and written
  (0010), and a file can be mapped through `mm` from a server running
  libpager (0033, Phase 6).
- **Left to Phase 7 by earlier phases:**
  - 0010: how the TLS base is set (a `set_tls_base` call, or `FSGSBASE`),
    "settled before Phase 7"; and the signal path (suspend, abort, get/set
    state, resume) designed as one operation.
  - Phase 5: `fork` must take the window lock; Joist's own locks in glibc
    become critical sections before a thread can be aborted mid-call;
    robust mutexes can't see an owner's death (`htl/tst-robust*`); `htl`
    leaks a stack a thread; `fd-read.c` must loop past 8 MiB on a regular
    file; `fd-write.c`'s 4 KiB cap.
  - Phase 6: libpager's `pager_memcpy` fault recovery (needs signals);
    `fork`'s inheritance of file mappings; libports' test fails about 1 in
    21 on 4 CPUs (on main too).
  - Phase 5 (0031): thread arenas' heaps in regions, if measured worth it.
- **Not Phase 7:** the process server (`proc`) and the Hurd's file servers
  are Phase 8 (0028's correction); restarts are Phase 9; bare-metal
  measurements wait for the end (the owner).

## Choices this plan makes (accepted 2026-12-02)

1. **The order: static to the exit's program, then dynamic.** Steps
   below (*Order of work*). Each mechanism is modelled or host-tested
   before it runs on Joist, as in Phases 4-6. *(changeable)*
   Ranks: Reliability first (each piece tested alone), POSIX second.

2. **Processes before Phase 8: a stub `proc` speaking `proc.defs`.**
   glibc's `fork`, `wait`, `kill`, `getpid` and the signal paths call the
   process server. The Hurd's `proc` leans on Mach task ports throughout
   (`task_info`, `task_threads`, another task's memory) and is Phase 8's.
   Proposed: `user/procstub`, a Joist program that serves the subset of
   `proc.defs` glibc calls (`proc_child`, `proc_wait`, `proc_mark_exit`,
   `proc_getpids`, `proc_task2proc`/`proc_pid2task` on Joist capabilities,
   `proc_getmsgport`/`proc_setmsgport`, `proc_dostop`, process groups as
   far as `kill(0, ...)` needs). glibc's `sysdeps/mach/hurd` calls stay
   unchanged; Phase 8 replaces the stub with the Hurd's `proc`.
   Alternative: bring `proc` forward into Phase 7 (larger, and the riskiest
   phase gets bigger). Ranks: Reuse (the interface kept) over the cost of
   a throwaway server.

3. **`fork`: `mm`'s clone, the capability copy, one thread.** `_Fork` on
   Joist: take the window lock and the name table's lock, ask `mm` for the
   COW clone (anonymous memory copied on write; a `MAP_SHARED` file mapping
   stays shared, a private one COW: `mm`'s file records, new), copy the
   capability space in batches (0022), start the child's one thread at the
   return point with the parent's registers, and in the child make again
   what is per task (the signal thread, `mm`'s and the windows' state, the
   reply names). The Hurd's `_Fork` is kept where it can be (its lock
   order, `__fork_child_hook`s, `proc_child`). Ranks: POSIX, Reuse.

4. **Signals: the signal thread is the task's exception handler (0027).**
   A synchronous fault (`SIGSEGV`, `SIGBUS`, `SIGILL`, `SIGFPE`) reaches
   the signal thread as a fault message with its code; it runs the
   handler on the faulting thread by rewriting its registers (0010), as
   `hurdsig.c` does with `thread_set_state`. An asynchronous signal
   (`kill`) is `msg_sig_post` to the program's message port, which the
   stub `proc` hands out, as on the Hurd. Interrupting a blocked RPC is
   `thread_abort` (Joist's `E_PEER` on the call, Phase 5), which first
   needs Joist's own locks in glibc to be critical sections (*Risks*).
   The 0010 amendment's question, the signal path as one kernel
   operation: **measured first**, the four calls kept until a figure says
   otherwise. Ranks: POSIX, Reuse (hurdsig.c's logic kept), then
   Performance measured.

5. **The TLS base (0010's open choice): a `set_tls_base` call.** A thread
   sets its own base with one small kernel call (model first, CBMC), not a
   read-modify-write of its register record. `FSGSBASE` would make it no
   call at all but puts a user-controlled base under the kernel's entry
   paths (`swapgs`), a security surface for a gain measured nowhere yet.
   *(changeable)* Ranks: Reliability over Performance.

6. **`exec`: a stub exec server speaking `exec.defs`.** On the Hurd,
   `execve` is `file_exec_paths` on the file's server, which hands the
   file to the exec server; the exec server builds the new image in the
   task. Proposed: `user/execstub`, a Joist program serving
   `exec_exec_paths`: it validates the ELF (the kernel's validator's
   rules), has `mm` map its segments from the file (Phase 6's file
   mappings, so text pages are shared through the cache), sets up the
   stack and the Hurd's startup data (`exec_startup_get_info`), and starts
   the task. The same server loads `ld.so` for a dynamic program. Phase 8
   decides whether the Hurd's `exec` replaces it. Alternative: the loader
   inside glibc (the caller builds the image), which saves a server but
   isn't the Hurd's path. Ranks: Reuse (`exec.defs` and glibc's `execve`
   unchanged), Reliability (a program can't corrupt another's image).

7. **`posix_spawn`: the Hurd's `__spawni`**, which uses `exec` and `proc`
   directly (no `fork`), over the two stubs. Ranks: POSIX, Reuse.

8. **The stub filesystem: `user/stubfs`, a MIG server on the Hurd's
   interfaces, with libpager** (libtrivfs serves one node only; libnetfs
   and libdiskfs aren't ported). A small server holding a directory tree in memory: a
   read-only part from a boot module (the programs, `ld.so`, `libc.so`)
   and writable files; `dir_lookup`, `io_read`/`io_write`/`io_seek`/
   `io_stat`, `file_exec_paths`, `io_map` through libpager (Phase 6), the
   few `fs.defs` calls the exit program needs. It is a test fixture, not
   a filesystem: Phase 8 brings ext2fs. Ranks: POSIX (the exit), Reuse
   (the interfaces are the Hurd's).

9. **Client recovery: the skeleton only** (`docs/client-recovery.md` §7):
   the module in `sysdeps/joist`, a recovery record per descriptor (the
   server, the path, the open flags, the offset, `st_gen` where known),
   the classification table, and a reconnect entry point that returns the
   POSIX error until Phase 9. Every descriptor glibc opens gets its record
   from the first. Ranks: Resilience (built in, not retrofitted).

10. **Dynamic linking second, its own step:** `ld.so` started by the exec
    stub, `libc.so` mapped from `stubfs` through `mm`, the name table in
    `ld.so` (already so). glibc's dynamic tests run as a separate figure.
    Ranks: POSIX.

## Testing

- The model first for kernel changes (`set_tls_base`; anything the signal
  path needs), CBMC on the new operation, mutations as in every phase.
- Host tests for what glibc's Joist files decide without the kernel (the
  recovery record, the classification table, `fork`'s name-table copy).
- On Joist: a test root per mechanism (`forkroot`, `sigroot`, `execroot`),
  each on 1, 2 and 4 CPUs, emulated and under KVM, in `kernel check`.
- glibc's own tests, the Phase 5 harness (`tools/phase5/glibc-tests-run.sh`)
  with `stubfs` under it: `posix/`, `signal/`, `htl/`, `elf/` (dynamic),
  `io/`, compared with Phase 5's figures and the testbed's.
- `mm`'s refinement test, 10 000 seeds, in each step's full runs (the
  owner, 2026-12-02), now with `fork` of file mappings in the abstract
  machine.

## Order of work

1. **The plan** (this file) and the decisions it needs: 0010's TLS choice
   settled (an amendment), and a new decision for the stub servers and
   their replacement in Phase 8.
2. **`set_tls_base`**, model first, then the kernel.
3. **Locks as critical sections** in Joist's glibc files, so a thread can
   be aborted mid-call; then `thread_abort` on a blocked RPC.
4. **`stubfs`**, with glibc's file calls against it (`open`, `read`,
   `write`, `stat`, directories), `fd-read.c`'s loop. (`procstub` moved
   to step 5: the owner, 2026-12-08.)
5. **`procstub` and signals:** the signal thread as exception handler, `kill` through the
   message port, `sigaction`, handlers, `SA_RESTART`, `pager_memcpy`'s
   recovery.
6. **`fork`:** `mm`'s clone with file mappings, the capability copy,
   `_Fork`; `wait`, `SIGCHLD`.
7. **`exec` and `posix_spawn`:** `execstub`, `execve`, `__spawni`.
8. **The client-recovery skeleton.**
9. **The exit program, static.**
10. **Dynamic linking:** `ld.so`, `libc.so`, the exit program again,
    dynamically linked.
11. **The exit run.**

## Risks

- **The phase's size.** 3-5 months in the plan; most likely to overrun.
  Each step ends with something that runs on Joist, so an overrun shows
  at a step, not at the exit.
- **Aborting a thread mid-call.** Joist's locks in glibc (the name table,
  the windows, `gsync`) were written assuming a thread runs to the end of
  a call. Getting them to critical sections is step 3, before signals
  depend on it.
- **0002's budget:** one month of this phase for Clang's glibc work, the
  GCC fallback decided in advance. Phase 5's static build came through
  with patches (`tools/phase5/glibc-patches/`); dynamic linking (`ld.so`'s self-relocation, IFUNCs) is where Clang trouble is
  likeliest.
- **Stubs that outlive their phase.** `procstub`, `execstub` and `stubfs`
  must stay small and keep to the Hurd's interfaces, or Phase 8 replaces
  more than servers.
- **Measurements under KVM in KVM only**, as in Phase 6: bare metal at
  the end, with the owner.

## Accepted (2026-12-02)

The owner accepted the plan with every choice as proposed. The same day,
before any code: 0010's amendment (choice 5's call, named
`thread_set_tls`, system call 90) and 0034 (the stub servers of choices
2, 6 and 8), both accepted as written.

## Progress

### Step 2: `thread_set_tls`, model first, then the kernel and glibc (2026-12-02 to 2026-12-03)

0010's amendment of 2026-12-02 (choice 5, the call named `thread_set_tls`,
system call 90), built as accepted by a P53 hand-off
(`/srv/joist/handoff/p7-tls`).

- **Built:** `joist_thread_set_tls(k, cs, th_slot, base)` in the kernel
  core (`kernel/core/fault.c`): `thread_write_regs`'s checks (space, then
  `E_RANGE`, `E_EMPTY`, `E_TYPE`, `E_RIGHTS` for CONTROL, `E_GONE`), then
  `E_RANGE` for a base that isn't a user address, nothing changed; then
  the thread's `regs.tls`, and nothing else: no other register, not its
  state, queues or CPU. Unlike `write_regs` it doesn't take a thread off
  another CPU: the way in never saves the base and the way out always
  loads it, so nothing overwrites a set, and a thread running elsewhere
  takes the new base at its next way out (*Questions*, Q1).
- **One rule for a user address:** `JOIST_USER_TOP` and `JOIST_USER_ADDR`
  in `core.h` (2^47 at the hardware's sizes); the way out's check of the
  record's base (`run.c`, `enter()`) now uses it, and `run.c` asserts its
  `USER_TOP` equal, so the call and the exit can't disagree.
- **Tests:** 6 unit tests (`test_tls.c`): every error in order, the
  whole model compared unchanged after each; the caller's own thread and
  another; suspended (stays so); blocked waiting to be received and for
  the reply (the record after the reply as without the set, but the base);
  on another CPU (no hook, no change of CPU or `resched`). The property
  executor's `thread_set_tls` compares the whole model before and after
  each call (on success only that base differs; on failure nothing), with
  floors for sets on running, blocked and suspended threads and for each
  refusal. 371 tests in each of the six builds of `make -C model check`.
  Invariants unchanged (none needed to change).
- **Mutations:** 10 (`tls-*`): the address check dropped, the top
  allowed, a non-user base stored as 0, a refusal that sets, CONTROL
  dropped, another register set, the whole record set, a set that resumes,
  one that wakes, one that takes the thread off its CPU. `make -C model
  mutate`: 461 of 461.
- **CBMC:** operation 36, with two threads: from any state the invariants
  accept, any space, slot and base; success only through CONTROL on a
  live thread and to a user address, then that thread's base is the base,
  and the whole state (`memcmp` of the kernel struct) is otherwise
  unchanged, on success or error. **Verified** on joist-dev2: 0 of 13 113
  properties failed, 1 072 s, 7.5 GB (`memcmp`'s loop needs its own
  unwinding bound, `run.sh`). Op 0 again with the changed harness: 638 s,
  verified.
- **The kernel:** call 90 (`kernel/sys/abi.c`): the thread slot in `RDI`,
  the base in `RSI`; out `RAX` alone. 3 host tests (`test_abi.c`: the
  registers in and out, its own, the refusals, blocked in `Wait` and
  suspended); 4 kernel mutations (the address check, the top, the base's
  register, the slot's width): `make -C kernel mutate` 68 of 68.
  `docs/abi.md` (the table, the encoding, "A thread writing its own
  record"), `user/lib/joist.h` (`j_thread_set_tls`), `trace.py` (90).
- **schedroot, "set tls"** (beside "own tls", which stays): a thread sets
  its own base with the call and reads `%fs:0` through it, two refused
  bases leaving it as it was; another's set before it first runs, and
  again while suspended, the record showing it, seen after resume. In
  every `sched` selftest (1, 2, 4 CPUs).
- **glibc:** every place that sets only the TLS base goes through
  `__thread_set_state`'s `i386_FSGS_BASE_STATE` (`tls.h`'s `_hurd_tls_new`
  for start-up's `TLS_INIT_TP`, `_hurd_tls_fork`, htl's `pt-setup.c`);
  `RPC_thread_set_state.c` makes it the one call 90. No path writes a
  thread's own record any more, so the flag for the second arrival is
  gone. The Hurd's code unchanged. glibc rebuilt on the P53 and the
  programs with it (`~/joist-p5s10/p7tls-wg`, `p7tls-bins`).
- **Measured** (joist-dev2, 1 CPU under KVM, TSC cycles, the median of 5
  boots' medians; `glibctest tlsbench`, one kernel, glibctest linked with
  the exit's glibc or the new one): setting the own base through glibc
  **1 766 → 316** (5.6 times less; the bare calls 1 732-1 734 the old way,
  296-300 call 90); htl's `pthread_create` **17 132 → 16 474** (3.8 % less);
  create and join 42 856 → 42 780, inside the spread between boots.
- **Runs:** `make -C model check` (371 tests in each of six builds),
  `mutate` 461 of 461, `refine` 10 000 seeds under plain, ASan and
  UBSan and 1 000 under MSan and TSan; `make -C kernel test` 64,
  `mutate` 68 of 68; `make -C glibc/test check`, `mutate` 51 of 51;
  libports' test seeds 1-7 on 1, 2 and 4 CPUs, 21 of 21; `make -C kernel
  check` on joist-dev2 with GLIBCTEST, HELLO and PAGERTR from the rebuild:
  exit 0, 117 selftests, 35 artifacts reproducible.
- **The owner's answer (2026-12-03):** Q1, a thread running on another
  CPU when its base is set, keeps the old base until it next enters the
  kernel: kept as built. `FSGSBASE` stays off, to be revisited with a
  measurement (the amendment).

### Step 3: the design of aborting a thread mid-call (2026-12-03, accepted)

Accepted by the owner, 2026-12-03, as written: every one of the six
locks a critical section (item 1), the interrupt first and the abort as
the fallback (item 2), the rest as proposed; built by a P53 hand-off.

What a signal (step 5) needs before it can stop a thread anywhere: Joist's
own locks in glibc made critical sections, and a thread blocked in a call
brought out of it without losing what the call did. Phase 5 left both
here ("Joist's own locks ... become critical sections before a thread can
be aborted mid-call"; interrupting an RPC "a flag only").

**The hazard.** On the Hurd a signal handler that makes an RPC never meets
a lock the interrupted code held: Mach's port calls are kernel calls. On
Joist they aren't: every RPC takes the names table's lock in user mode
(`joist-mig.c`, `joist-ports.c`). A handler calling `write` (which POSIX
allows: it is async-signal-safe) on a thread interrupted while holding
that lock waits for itself for ever. The same holds for each lock below
that an async-signal-safe call can reach.

**Joist's own locks in glibc** (all in `sysdeps/joist`):

| Lock | Guards | Reached from |
|---|---|---|
| the names table (`__joist_ports_lock`) | port names on capability slots | every RPC, every `mach_port_*`, thread creation and end |
| the futex buckets (`joist-gsync.c`, a spin bit each) | each bucket's queue of waiters | every contended lock, `sem_post`, condition variables |
| the IPC buffer pool (`ipc_lock`, `joist-mig.c`) | free per-thread IPC pages | thread creation and end |
| the scheduling contexts (`sc_lock`, `joist-sync.c`) | a server thread's borrowed context | a server's loop |
| `mm`'s view (`__joist_vm_lock`, `joist-mem.c`) | regions, the windows' slices | `vm_*`, `mmap`, bulk data through the windows (0032) |
| the break (`_hurd_brk_lock`, a Hurd mutex) | the heap's end | `malloc`'s `MORECORE` |

**1. Critical sections (proposed: every one of these locks).** A thread
holding any of them is in a critical section: a per-thread count in its
Joist record (`struct joist_thread`, in its TCB), raised before the lock is
taken and lowered after it is released, and a per-thread "signal pending"
mark. No system call: a plain count, read only by the thread itself and
by the signal thread while the thread is suspended. The signal thread
(step 5) suspends the target (`thread_suspend`, which takes it off its
CPU), reads the count: non-zero, it marks the signal pending and resumes
it; the target, lowering the count to zero, finds the mark and posts the
signal to itself, as the Hurd's `_hurd_critical_section_unlock` does. The
Hurd's own critical sections (`ss->critical_section_lock`) stay as they
are; the signal thread checks both. Alternative: only the locks an
async-signal-safe call can reach (the names table, the buckets, `mm`'s
view); fewer places changed, but a list to keep right as glibc changes.

**2. A blocked call: interrupt first, abort as the fallback (proposed).**
On the Hurd, `thread_abort` ends the client's wait for the reply, and
glibc then sends `interrupt_operation` to the server and waits for the
same reply again (`intr-msg.c`): the server ends the operation and
answers (`EINTR`, or a partial count), and nothing it did is lost. Joist's
abort ends the call itself: the reply capability dies, and the server's
answer gets `E_PEER`. A `write` the server had finished would be lost
with its count. So on Joist the order is reversed:
- the signal thread Calls `interrupt_operation` on the port the target is
  blocked on (the Hurd's `ss->intr_port`, which Joist's MIG call records
  before the Call), with the Hurd's interrupt timeout;
- the server (libports' `ports_interrupt_rpcs`, now able to abort its own
  thread's blocking call: same task) ends the operation and answers; the
  client's Call returns that answer as any other;
- only if no answer comes in time, `thread_abort`: the Call returns
  `MACH_SEND_INTERRUPTED`, glibc `EINTR`, and the server's late answer is
  lost, as with a dead server (the idempotency table's cases).
Alternative: abort at once (simpler; loses finished non-idempotent work).

**3. Each kind of wait, after an abort** (`JOIST_E_ABORTED`):
- a Call (an RPC): as 2; the window slice of the call's bulk data freed
  by the caller (a server's late `reply_write` meets a dead reply
  capability, so nothing lands in a freed slice: tested);
- a server thread's receive (libports' loop): goes round again, its
  cancel flag seen (`hurd_check_cancel`);
- a futex wait for a lock (`pthread_mutex_lock`): checks again and waits
  again, never `EINTR`;
- an interruptible wait (`pt-block-intr.c`, `sem_wait`, condition
  variables, `sigsuspend`): `EINTR`;
- a sleep (`clock_nanosleep`): `EINTR` with the time left.

**4. The kernel unchanged.** `thread_suspend`, `thread_abort`,
`thread_read_regs`/`write_regs` and Calls with a timeout are there (0010).
If the build finds the kernel must change, it stops and asks.

**5. Tests**, before signals exist: host tests for the count and the
pending mark; on Joist a test root whose second thread plays the signal
thread: a thread suspended while holding the names lock is deferred until
it releases it, and a "handler" (its registers rewritten to run a
function) making an RPC then never deadlocks; a client blocked on a slow
server's RPC gets the server's answer through `interrupt_operation`, and
`EINTR` by the abort when the server doesn't answer; a futex wait goes on
waiting; each on 1, 2 and 4 CPUs. Mutations: the count not raised for
the names lock; the abort before the interrupt.

### Step 3, part 1: Joist's glibc locks as critical sections, and each wait after an abort (2026-12-03)

The design accepted 2026-12-03 (above), built by a P53 hand-off
(`/srv/joist/handoff/p7-abort`) as far as the kernel allows: **item 2's
order can't be built on this kernel** (Q1: `thread_suspend` aborts the
blocking operation of the thread it stops, so a suspended thread is never
still blocked in its Call), so that branch waits for the owner; the rest is
built. No kernel change.

- **Critical sections (item 1):** a count, a pending mark and the hook's
  count in `struct joist_thread`; `__joist_crit_enter` before each of the
  Joist locks is taken and `__joist_crit_leave` after it is let go (the
  count stored, then the mark read; a compiler barrier each side), at every
  one of them: the names table, the futex buckets, the IPC buffer pool, the
  scheduling contexts, `mm`'s view, the windows' lock (`win_lock`, held
  across Calls to `mm`: under "`mm`'s view" in the design's table), the
  break (`brk.c`, and a Joist copy of the Hurd's `sbrk.c`, malloc's
  MORECORE, which takes the same lock). Lowered to 0 with the mark set, it
  calls `__joist_crit_pending` (ld.so's in a dynamic program), which until
  step 5 clears the mark and counts it; step 5 makes it the Hurd's
  `msg_sig_post`. Start-up counts in `__joist_thread0` (copied at 0 into
  the TCB); a new thread's fields are zeroed in `pt-setup.c`; a thread's
  end takes its locks while its TCB is its own and only kernel calls after.
- **The port recorded (item 2):** `__joist_mig_call` sets the record's
  `intr_port` just before its Call and clears it after (the record, not
  the sigstate: the code is in ld.so too, runs before the sigstate exists,
  and the sigstate is made with a lock and a malloc). An aborted Call
  returns **EINTR** (was `MACH_SEND_INTERRUPTED`).
- **The signal thread's first move (item 2, half):** `joist-intr.c`'s
  `__joist_thread_interrupt`: suspend; in a critical section, mark and
  resume (DEFERRED); else left suspended, STOPPED or IN_RPC with the
  port. The interrupt-then-abort branch: Q1.
- **libports (item 2):** `interrupt_operation` now sets the cancel flag,
  calls the thread's `cancel_hook` (as `hurd_thread_cancel` does; Joist's
  never did, so a server in `hurd_condition_wait` wasn't woken) and
  `thread_abort`s the server thread unless it is in a critical section
  (glibc's `__joist_thread_cancel`; the count read without a suspend: a
  race Q1's answer would close).
- **Each wait after an abort (item 3):** a lock's futex wait waits again
  (`JG_ABORTED` from `__jg_wait`, the word checked again, the time left);
  `gsync_wait_intr` (`sem_wait`) returns `KERN_INTERRUPTED`, EINTR (before,
  both were one call and an untimed lock wait returned `KERN_TIMEDOUT`);
  htl's blocks, `clock_nanosleep`, the server's receive, the no-senders
  thread as they were (again; EINTR; EINTR with the time left; round
  again); the Calls to `mm` inside critical sections fail (Q1). The list of
  every wait is in the hand-off's findings.
- **Tests:** host: `test_crit.c` (nesting, the mark, a signal handler on
  the target's own thread playing the signal thread at any instruction:
  every mark fires once and on time); `test_gsync.c` (the buckets' locks
  counted; aborts directed and at random in the stress); 11 new mutations,
  `make -C glibc/test mutate` 62 of 62. On Joist: glibctest's `abort` mode
  (`user/glibctest/abort.c`), a thread of the test playing the signal
  thread: the names lock's holder deferred and its mark fired; 60 "handlers"
  (registers rewritten to run a function that makes RPCs) never deadlock;
  a slow server (Joist's own loop) answers through `interrupt_operation`
  with a partial result, and without an answer the client gets EINTR by the
  abort after the Hurd's 1 000 ms, its slice freed and the late
  `reply_write` refused; a lock's futex wait goes on after aborts;
  `sem_wait` and `clock_nanosleep` EINTR (the time left). Six selftests
  (`glibc-abort` on 1, 2, 4 CPUs, emulated and KVM). libports' test: a
  server blocked in one sleep, ended by the client's `interrupt_operation`.
  Mutants run on Joist: the names lock's count not raised (the holder
  stopped, and the test's next RPC waits for ever), a futex wait returning
  on an abort, the abort before the interrupt: each caught.
- **Found:** Q1 (above); Q2: a call's outputs are written when its thread
  next runs, so after a suspend that aborted a call, `thread_read_regs`
  shows the call's number in RAX and the handler's RAX, RDX, R9, R12-R15
  are overwritten at resume (the test's handler entry saves them; step 5's
  trampoline must too, or the kernel settles pending outputs on a register
  read or write); Joist's MIG ignores `waittime`; step 5's handler must save
  the IPC buffer's words, the receive slots and `intr_port`; schedroot's
  "set tls" (step 2) failed once under load because its suspend aborted a
  sleeping thread's Recv (fixed in the test).
- **Measured** (joist-dev2, 1 CPU under KVM, TSC cycles, the median of 5
  boots' medians; `glibctest abortbench`, one kernel, glibctest linked with
  step 2's glibc or this one): an uncontended `pthread_mutex_lock` and
  unlock **50 → 50** (no Joist lock: the control); the names lock taken and
  let go **48 → 54**; an RPC's round trip to a server thread of the
  program's own **2 434 → 2 460** (1.1 %).
- **Runs:** `make -C model check` exit 0, `mutate` 461 of 461, `refine`
  10 000 seeds under plain, ASan and UBSan and 1 000 under MSan and TSan;
  `make -C kernel test` exit 0, `mutate` 68 of 68; `make -C glibc/test
  check` exit 0, `mutate` 62 of 62; libports' test seeds 1-7 on 1, 2 and 4
  CPUs 20 of 21 (seed 3 on 1 CPU left an empty log; two reruns 7 of 7);
  `make -C kernel check` on joist-dev2 with GLIBCTEST, HELLO and PAGERTR
  from the rebuild: exit 0, 123 selftests, 35 artifacts reproducible.
- **The owner's answers (2026-12-03):** Q1, a kernel change, model first:
  `thread_suspend` no longer aborts what it stops (Mach's suspend; a
  blocked thread stays blocked, its reply delivered while suspended;
  `thread_abort` the one way to end a wait), so the interrupt comes first
  as designed. Q2, the kernel's ABI layer settles a thread's pending
  outputs on `thread_read_regs` and `thread_write_regs`. Joist's MIG
  passes a routine's `waittime` to the Call's timeout. These are part 2
  (0010's amendment first, for the owner's acceptance); part 1, built
  here, is committed as it is.

### Step 3, part 2: a suspend that doesn't abort, and the interrupt before the abort (2026-12-03 to 2026-12-07)

0010's amendment of 2026-12-03 (items 1-3, accepted by the owner, model
first) and the owner's answers to part 1's Q1 and Q2 and its `waittime`
note, built by a P53 hand-off (`/srv/joist/handoff/p7-suspend`). Design
item 2 is now built as written.

- **The model (item 1):** a *stopped* mark, a field of the thread record
  (`stopped`), not a state: a stopped thread is in its wait (its queue, its
  deadline, the reply capability naming it, a server's windows on it), so
  every invariant and path keyed on the four blocked states holds as it
  was. `thread_suspend` of a blocked thread marks it and leaves it on its
  queue; of any other, SUSPENDED as before (off its CPU either way). Every
  way out of a wait goes through `joist__wake`, which now makes a stopped
  thread SUSPENDED, its result in its record: a Call delivered to a
  stopped receiver, a reply (held or saved) to a stopped caller, a fault's
  verdict, a notification's bits, a deadline, a server's or an object's
  death, an abort; the kill paths free the record, the mark with it; the
  fallback context (0025) is given as before; the direct switch
  (`joist_sched_handed`) already refused a `to` not RUNNING, so it switches
  to no one (`run.c` unchanged). A pager's PASS keeps the mark into the
  second fault call (`joist__stop_again`; Q1 below). `thread_resume`
  clears a mark (the thread stays blocked) or readies a SUSPENDED thread,
  else E_STATE; `thread_abort` of a stopped thread: E_ABORTED, SUSPENDED.
  Invariants: the mark 0 or 1, only on a blocked thread (so never RUNNING,
  SUSPENDED or FREE); that a stopped or suspended thread is on no run
  queue is I14's (queued exactly when it can run). A
  stopped caller's loan stays with its server (its Call goes on).
- **Tests:** `test_stop.c` (16: each way a wait ends while stopped, the
  direct switch to no one, a fault's verdict, a PASS, the invariants);
  `test_fault.c` and `test_sched.c`'s suspend tests rewritten, a stopped
  passive receiver on its fallback; the executor checks suspend, resume and
  abort against a shadow over every state and, after every step, that a
  stopped thread is still marked while it waits and SUSPENDED when its wait
  ends; the direct switch's differential test suspends and resumes at
  random. 388 tests in each of the six builds. 16 mutations (`stop-*`:
  the suspend that aborts, a wake (and the Call's, the reply's, the
  tick's, the signal's) ignoring the mark, the direct switch to a
  suspended thread, resume running a blocked thread or keeping or refusing
  the mark, abort leaving a stopped thread ready, the PASS losing it, the
  invariants dropped). `mm`'s refinement test doesn't use suspend.
- **The kernel (items 2, 3):** `thread_read_regs` and `thread_write_regs`
  first write a non-blocked thread's pending outputs into its record
  (`kernel/sys/abi.c`, `settle`); a read fills the spare (20th) word with
  the thread's state (`JOIST_RS_*` in `core.h`, the model's state values in
  bits 0-7, `JOIST_RS_STOPPED` 0x100; `docs/abi.md`'s table), a write
  ignores it. 4 host tests, 9 mutations.
- **CBMC:** the state now has the mark and its invariants (the harness
  takes any state the invariants accept); new operations 37
  (`thread_suspend`) and 38 (`thread_resume`), and 34 (`thread_abort`)
  asserting what each does to the thread named. All 33 operations, and the
  split pieces of 31-33 (94 held, 94 unheld), verify. The first run found
  two faults of the proof, not of the kernel (the owner's review,
  2026-12-07): the harness's `ctl` didn't require the caller's space
  usable, so ops 34, 37 and 38 met the kernel's `JOIST_E_DEAD` and failed
  "never refuses a live thread" (`joist__usable` added to `ctl`); and an
  invariant line of mine, "a stopped or suspended thread is on no run
  queue", repeated I14 and failed in the 11 unheld `.h` pieces of group 2,
  whose stand-ins havoc the queue fields (the line dropped from
  `joist__check_ipc`; I14 says it). Peak memory 19.9 GB for one piece
  (`op33-split-u-v2-g5`), 26 GB on container 100.
- **glibc (item 2 of the design):** `__joist_thread_interrupt`: suspend;
  read the state word, the count and `intr_port`; in a critical section,
  mark and resume; blocked in an RPC's Call (send or reply), the Hurd's
  `interrupt_operation` with 1 000 ms, the Call's answer awaited as long
  (the thread stays stopped; its state word polled), `thread_abort` only if
  none comes, resume; else left suspended. libports' cancel
  (`__joist_thread_cancel`) is the Hurd's sequence (suspend, read, abort
  or flag, resume): part 1's race gone. The waits' comments that said a
  suspend aborts them: corrected (none relied on it).
- **`waittime`:** joistmig gives a routine with one (`interrupt_operation`,
  `io_select`, `startup_dosync`) `joist_mig_call_timed`, the Call's own
  timeout (0 → 1 ns: Q2); a Call that runs out ends as an abort does and
  returns `MACH_RCV_TIMED_OUT`. MIG's test checks the value passed; 2
  mutations.
- **On Joist:** glibctest's `abort` mode uses glibc's function: a client
  suspended mid-RPC keeps its Call (state word: waiting for the reply,
  stopped) and gets the whole answer while suspended; the slow server's
  answer through `interrupt_operation`; EINTR by the abort after 1 000 ms
  with no answer; `interrupt_operation`'s waittime on a port nobody serves;
  a thread making Calls to `mm` inside critical sections (the break's
  growth, `vm_allocate`) stopped in them again and again, none failing; the
  handler test without part 1's register-saving stub, no RPC ended by a
  suspend. schedroot's "stop" (items 1-3 on the kernel) and "set tls"
  strict again (its `J_E_ABORTED` case gone). On main's kernel the new test
  fails (the Call lost, 51 RPCs restored wrong). Part 1's three mutants
  rebuilt on this glibc, the abort-before-interrupt one in glibc's own
  function: each caught.
- **Measured** (joist-dev2, 1 CPU under KVM, median of 5 boots' medians,
  main's kernel and this one, the same programs): a Call/Reply round trip
  1 916 → 1 920 cycles, one address space 1 436 → 1 440; a notification's
  signal and wait (a new ipcbench ping-pong) 3 544 → 3 544; the signal
  thread's function on a thread blocked in an RPC, suspend to resume,
  11 030 TSC counts.
- **Runs:** `make -C model check` exit 0 (388 tests in each of the six
  builds), `mutate` 477 of 477, `refine` 10 000 seeds under plain, ASan and
  UBSan and 1 000 under MSan and TSan; `make -C kernel test` exit 0 (68
  tests), `mutate` 77 of 77; `make -C glibc/test check` exit 0, `mutate`
  62 of 62; MIG's `test` and `fuzz` exit 0 (2 671 582 fuzz runs), `mutate`
  36 of 36; CBMC on container 100: 33 of 33 operations, 94 of 94 split
  pieces held and 94 of 94 unheld; libports' test seeds 1-7 on 1, 2 and 4
  CPUs 21 of 21; `make -C kernel check` on joist-dev2 with GLIBCTEST, HELLO
  and PAGERTR from the rebuild: exit 0, 123 selftests, 35 artifacts
  reproducible. The model's and kernel's check, test and mutate rerun
  after the owner's two proof fixes (2026-12-07), and CBMC's 34, 37, 38
  and every split piece: all pass.
- **For step 5:** a thread found in an RPC's Call is resumed with its
  answer, so the handler runs after the RPC returns; one stopped in
  another wait must be aborted before its registers are rewritten (the
  kernel can't settle a call still going on). A stopped caller's loan
  stays with its server (its Call goes on, on the caller's time).
- **The owner's answers (2026-12-07):** Q1, a pager's PASS of a stopped
  thread's fault keeps it stopped into its second fault call: confirmed.
  Q2, `waittime` 0 becomes 1 ns (a Joist Call can't have 0): confirmed.
  The two CBMC failures were the proof's (above), fixed by the owner.

### Step 4: the design of the stub filesystem (2026-12-08, accepted)

Accepted by the owner, 2026-12-08, as written: `procstub` moves to step
5 (item 1, the order of work changed), `stubfs` as items 2-7; built by a
P53 hand-off.

0034 decided the three stub servers; this settles what step 4 builds of
them and how a program meets them.

**1. `stubfs` in step 4, `procstub` with signals (step 5).** A program
given a process server's port (`INIT_PORT_PROC`) runs the Hurd's
`_hurd_proc_init`: it starts the signal thread and registers its message
port (`proc_setmsgport`), and the signal thread's loop needs the message
port and `mach_msg` that step 5 brings (Phase 5 left `mach_msg`
unprovided). So step 4 builds `stubfs` and glibc's file calls against it,
with programs started as now (no proc port; the pid from the bootstrap
port), and `procstub` moves to step 5, where the signal thread first
needs it; `fork`'s and `wait`'s parts follow in step 6. *(changes the
plan's order of work: step 4 was "stubfs and procstub")*

**2. What `stubfs` is.** A glibc program on libports (Phase 5's, ported),
one port per open (the Hurd's *peropen*: its offset and open modes), each
naming a node; serving `fs.defs` and `io.defs` through joistmig, and
`io_map` through libpager as `pagertr` does (Phase 6). Nodes: a fixed
table (128, 0034); directories as lists of names; file data in pages from
a pool (4 MiB writable, 0034), the read-only part's data in the boot
module's pages, not copied. Single-threaded first (libports' one thread):
a second thread only if a test needs one.

**3. The read-only part: a `ustar` archive** as a boot module (the
programs, later `ld.so` and `libc.so`): standard, made by `tar --format
ustar` with no new tool, a header a file, easy to check. Read once at
start-up into the node table; a malformed archive stops `stubfs` with
the reason.

**4. Routines in step 4** (each with a test; any other `MIG_BAD_ID`, 0034):
- `fs.defs`: `dir_lookup` (paths of several components, `.` and `..`
  within the tree, `O_CREAT`, `O_EXCL`, `O_TRUNC`, `O_DIRECTORY`; no
  symlinks or translators: `ENOENT`/`ENOTDIR` as POSIX),
  `dir_mkdir`, `dir_rmdir`, `dir_unlink`, `dir_rename` (within the tree),
  `dir_readdir`, `file_set_size`, `file_chmod` (mode bits only);
- `io.defs`: `io_read`, `io_write`, `io_seek`, `io_stat` (with `st_gen`
  per node: the recovery record of step 8), `io_map` (read-only and
  writable objects), `io_get_openmodes`/`set_all_openmodes`,
  `io_duplicate`, `io_identity`.
Permissions: one user, the mode bits glibc and the tests check;
`EACCES` for a write to the read-only part.

**5. How a program meets it.** A test root (`stubroot`, after
`glibcroot`, which plays the exec server as now) starts `mm`, then
`stubfs` with the archive, gets its root (`fsys_getroot`), and starts the
glibc program with it as `INIT_PORT_CRDIR` and `INIT_PORT_CWDIR`, the
console as its descriptors 0-2.

**6. glibc:** Phase 5's carried items on the file path: `fd-read.c` loops
for a regular file past the windows' 8 MiB (`JOIST_MIG_WINDOW_MAX`), and
`fd-write.c`'s 4 KiB cap raised to the window's size; `opendir`/
`readdir` over `dir_readdir`.

**7. Tests:** glibctest's `files` mode on Joist: create, write, read
back, seek, stat, truncate, rename, unlink, directories made, listed and
removed; a file past 8 MiB read in one `read`; `mmap` of a `stubfs` file,
private and shared, written and `msync`ed; `ENOSPC` past the pool,
`EACCES` on the read-only part, `ENOENT`/`ENOTDIR`/`EEXIST`/`ENOTEMPTY`.
A client killed mid-request doesn't stop `stubfs` serving another (as
`pageroot`'s hung pager). Selftests on 1, 2 and 4 CPUs, emulated and
under KVM, in `kernel check`. glibc's own `io/`, `dirent/` and `stdio-common/`
tests with `stubfs` under them, against Phase 5's figures (where Phase 5
had no filesystem, its "no filesystem" failures should now pass or fail
for a named reason). Mutations: `stubfs` serving a write on the
read-only part; `fd-read.c` not looping; `dir_lookup` letting `..` out of
the root.

### Step 5: the design of signals and `procstub` (2026-12-08, accepted)

Accepted by the owner, 2026-12-08, as written: the FPU and SSE registers
saved in user mode (item 4), the rest as proposed; built after step 4 is
committed.

What step 5 builds: the Hurd's signal machinery (`hurd/hurdsig.c`,
`sysdeps/mach/hurd/x86/trampoline.c`, `x86_64/sigreturn.c`) running on
Joist, with `procstub` (0034) under it. Steps 2-3 built the pieces it
stands on: `thread_set_tls`, the critical sections, a suspend that doesn't
abort, the interrupt before the abort (`__joist_thread_interrupt`), and
MIG's `waittime`.

**1. The signal thread's loop.** Joist's `msgportdemux.c` (today a fatal
stub) becomes a receive/reply loop on one endpoint the program makes at
start-up, told apart by badge: the message port (`msg.defs`, joistmig's
demuxer: `msg_sig_post` and the rest glibc serves) and the task's
exception handler (item 2). `mach_msg` stays unprovided: nothing else in
glibc's signal path needs it (to check).

**2. Faults become signals (0027).** `_hurdsig_fault_init` makes the
signal thread's endpoint the task's exception handler (`task_set_fault`,
the fault badge). A fault the pager passes on, or any other fault,
arrives as Joist's fault message with its kind and POSIX code; the signal
thread turns it into the signal and `si_code` (`SIGSEGV`, `SIGBUS`,
`SIGILL`, `SIGFPE`, `SIGTRAP`) and delivers it to the faulting thread, as
the Hurd's `_S_catch_exception_raise` does through `_hurd_raise_signal`,
then answers the fault call so the thread resumes in its handler. A fault
in the signal thread itself, or with no handler and the default action,
ends the task with that signal's status. (How the fault reply resumes a
thread whose registers the signal thread rewrote: the build checks it
against 0009 and the ABI, and stops if the kernel must change.)

**3. Delivery to a thread** (`hurdsig.c`'s `post_signal`, `abort_thread`):
the target suspended and read through `__joist_thread_interrupt` (step
3): in a critical section, marked pending and resumed (the mark's hook,
`__joist_crit_pending`, now posts the signal to its own message port, as
`_hurd_critical_section_unlock` does); blocked in an RPC, interrupted
first and aborted only without an answer, the handler then running when
the RPC returns (`SA_RESTART` restarts it, the Hurd's `intr-msg.c`); in
another wait (a lock, a sleep, a receive), aborted first so its record is
settled (step 3, part 2's note). Around the handler the trampoline keeps,
besides the registers, what an interrupted RPC holds in user space:
the IPC buffer's words, the receive slots, `intr_port` (the Hurd's
`sc_intr_port`), a server thread's saved reply (step 3, part 1's notes).

**4. The FPU and SSE registers: saved in user mode.** The
Hurd's trampoline reads them with `thread_get_state(i386_XFLOAT_STATE)`;
Joist's record doesn't hold them (`docs/abi.md`). Proposed: the handler
is entered through a small Joist stub that `fxsave`s into the
sigcontext's area before anything else runs, and the Hurd's
`sigreturn.c` already restores them with `fxrstor` in user mode, so no
kernel change. Alternative: a kernel call to read and write a stopped
thread's FXSAVE area (model first, CBMC): the Hurd's way, more kernel.

**5. `procstub`, the part signals need:** `_hurd_proc_init`'s calls
(`proc_setmsgport`, `proc_set_arg_locations`, `proc_setowner` if
reached), the pid (`proc_getpids`, `proc_pid`), and `kill`'s
(`proc_getmsgport` by pid, `proc_getpgrppids` and `proc_getsidport` as
far as `kill(0, ...)` and `kill(-pgrp, ...)` need); `proc_dostop` and
`proc_mark_stop`/`cont` for `SIGSTOP`/`SIGCONT` within a task. Each with a
test; every other routine `MIG_BAD_ID` (0034). `fork`'s and `wait`'s parts
(`proc_child`, `proc_wait`, `proc_mark_exit`) are step 6's. The test root
gives programs `procstub`'s port as `INIT_PORT_PROC`, and the pid comes
from it (the bootstrap port's `JOIST_BOOT_PID` stays for programs without
one). Built from the owner's start (`user/procstub`, carried by step 4's
hand-off, unwired).

**6. Tests:** glibctest's `signals` mode on Joist: `raise`, `kill` of
itself through `procstub`, `sigaction` handlers with `SA_SIGINFO` (codes
and addresses checked), `SA_RESTART` and `EINTR` across a slow server's
RPC, `sigprocmask`, `sigsuspend`, `pthread_kill` to a thread in a futex
wait, in a sleep and in an RPC, a handler calling `write` while the
interrupted thread held the names lock (step 3's case, now real),
`SIGSEGV` and `SIGBUS` from real faults with `si_code` and `si_addr`,
`setitimer`/`alarm`, the FPU state kept across a handler that uses SSE,
`SIGSTOP`/`SIGCONT`, default actions ending the task with the right
status. On 1, 2 and 4 CPUs, emulated and under KVM, in `kernel check`.
glibc's own `signal/` and the signal tests of `posix/`, `rt/`, `htl/`,
against Phase 5's figures. Measured: a signal from `kill` to the handler
and back, `raise`, a fault to its handler. Mutations: the FPU not saved;
a pending mark never posted; a signal delivered inside a critical
section; `SA_RESTART` ignored.

### Step 4: `stubfs`, the stub filesystem, and glibc's file calls against it (2026-12-07 to 2026-12-09)

The design accepted 2026-12-08 (items 2-7; item 1 moved `procstub` to
step 5), built on the owner's start of 2026-12-07 by a P53 hand-off
(`/srv/joist/handoff/p7-stubfs2`; the owner's answer to Q2 by
`p7-stubfs-q2`). No kernel, `mm` or decision changed; no
Hurd file of glibc changed.

- **`user/stubfs`:** a glibc program on libports, in two parts. `fstree.c`
  is the tree, with nothing of Joist in it: a table of 128 nodes (`st_gen`
  from a counter bumped when a node is made), directories as lists of
  names (59 bytes at most), a 4 MiB pool of writable pages (`ENOSPC` past
  it), the path walk (`.` and `..` held inside the root: the root has no
  parent), and the read-only part read from a `ustar` archive in place
  (its files' bytes stay in the boot module's pages; every header checked,
  a malformed archive stops stubfs with the reason; a write, truncation,
  unlink, rename or chmod there is `EACCES`). `stubfs.c` serves it: a port
  an open (the peropen: node, modes, file pointer; `io_duplicate`'s ports
  share one), item 4's seventeen routines and the six the owner added
  (2026-12-09): `dir_mkfile`, `file_utimens`, `file_check_access`,
  `file_sync`, `file_statfs`, `io_readable`; 23 in all, through joistmig,
  any other `MIG_BAD_ID`; one thread serves the files. `io_map` through
  libpager (a pager a mapped file, in a bucket of its own that libpager's
  workers serve): the read-only object for an open for reading, the
  writable one for an open for writing; reads, writes and truncations kept
  coherent with a mapping (`pager_sync`, `pager_return`, `pager_flush`,
  `pager_joist_set_size`). A build with `STUBFS_EXTRA`
  (`stubfs-extra.elf`) serves the start's 8 others too.
- **Host tests** (`user/stubfs/test`, the tree with small tables so every
  bound is reached; plain, ASan, UBSan, MSan): the archive's parser (good
  archives, 18 kinds of bad ones each refused with its reason, `tar`'s own
  cut at every block), the node table, paths, names, the pool, the
  read-only part, 200 seeded random runs with the tree's invariants after
  every operation: 818 443 checks. 38 mutations, all caught.
- **The test root:** `glibcroot` built with `GT_FS` (not a new root: it
  must do all glibcroot does, and glibc's tests' harness builds it): `mm`,
  then stubfs with the archive module mapped into it, its root directory
  handed over on its bootstrap port (`stubreg.defs`, the start's; one
  message where `fsys_startup` and `fsys_getroot` are two and a control
  port), then the program with that port as `INIT_PORT_CRDIR` and
  `INIT_PORT_CWDIR` (with GRANT: glibc passes it on), the console as 0-2,
  no proc port. `GT_FS_VICTIM` starts a second client.
- **glibc** (`sysdeps/joist`, Joist's own files): `fd-read.c` (new) loops
  past the window's 8 MiB for a regular file (asked by `io_stat` once, so
  a console or pipe still returns what it had); `fd-write.c`'s cap is the
  window's size, a longer write several `io_write`s, with a fall-back to
  4 KiB pieces for a server whose stub can't take a windowed array;
  `_exit.c` reports the status to the starter always; `msgportdemux.c` is
  the signal thread's loop (step 5's: never entered without a proc port).
  `opendir`/`readdir` needed nothing.
- **Found on the way:** a server doesn't know its own port when it
  arrives as an argument (`dir_rename`: two names for one port on Joist;
  stubfs asks the kernel, `cap_read`); for the same reason glibc's
  `getcwd` fails (it compares identity ports by name: Q1); the
  kernel's 64 badge accounts give `ENFILE` at a program's 46th open (Q3: a
  build-time size); a root must give a port a program passes on with
  GRANT; a wide-oriented stream on a file jumps to 0 in a static program
  (glibc's weak `_IO_wfile_doallocate`; not Joist's); Phase 5's glibctest
  checked the short write this step ends (updated).
- **The owner's start's `pthread_create` failure** (with a proc port):
  the signal thread's stack is asked for writable *and executable*
  (`_hurdsig_init` runs before `_dl_non_dynamic_init` has read
  `PT_GNU_STACK`, so `dl_stack_prot_flags` is still x86-64's default) and
  Joist's `vm_map` refuses W+X: `KERN_PROTECTION_FAILURE`, which
  `pt-stack-alloc.c` passes on. With that one request gone (a diagnostic
  build) the program runs with its proc port and `procstub` serves it. For
  step 5.
- **On Joist:** glibctest's `files` mode, 98 checks (the six routines
  among them): every case of item 7 (the archive read and not written;
  create, write, read back, seek, stat, truncate, rename, unlink;
  directories made, listed, removed; `st_gen`; 8 400 953 bytes in one
  `read`; `mmap` private and shared with `msync`, read and write agreeing
  with the mapping; `ENOSPC` at exactly 4 MiB and the space back;
  `EACCES`, `ENOENT`, `ENOTDIR`, `EISDIR`, `EEXIST`, `ENOTEMPTY`,
  `ENAMETOOLONG`, `EBADF`; the unserved routines `MIG_BAD_ID`; opens until
  `ENFILE` and all given back), and a second client destroyed *inside a
  request* (the root finds it waiting for stubfs's reply before it
  destroys it) while the first is served, stubfs serving on. Selftests
  `stubfs` on 1, 2 and 4 CPUs emulated and under KVM, and `stubfs-extra`
  twice, in `kernel check` (input `STUBFS`, the stubs' directory; skipped
  with a line without it). The design's three mutants, each built as
  programs and shown failing that selftest (the two of stubfs caught on
  the host as well; `fd-read.c`'s on Joist alone).
- **glibc's own tests** (`io/`, `dirent/`, `stdio-common/`: 416, the
  2 560-object kernel; the harness's new `GT_STUBFS` mode gives each test
  stubfs with an archive of its own inputs, the old mode unchanged): 125
  PASS without a filesystem, as Phase 5's and Phase 6's exits line for
  line; **165 PASS with stubfs** (238 FAIL, 4 UNSUPPORTED, 2 TIMEOUT, 7
  NO-STATUS; hand-off p7-stubfs-q2, the 23-routine stubfs). Against no
  filesystem: 39 FAIL → PASS and 1 NO-STATUS → PASS (the test's
  temporary file can be made, and `utime`, `futimesat`, `faccessat`,
  `posix_fallocate` and `tmpfile` are served), 1 → UNSUPPORTED (names
  past 59 bytes), 5 FAIL → NO-STATUS (a wide-oriented stream on a file
  jumps to 0 in a static program: glibc's weak `_IO_wfile_doallocate`,
  not Joist's; `tst-fflush-all-input` joined the four once `tmpfile`
  worked). The rest that fail each have their reason in p7-stubfs2's
  `data/gt-comparison.txt` (168 need a format argument their Makefile's
  script gives; symbolic links 12; `/proc` 9; pipes and sockets 9;
  locales 7; …). The same 165 test for test with `stubfs-extra`: the
  eight routines left behind the flag change no test's result.
- **Open:** Q1 (`getcwd`: one name a port, in glibc's
  `joist-names.c`): **accepted as its own step**, after this one. Q2
  (which of the start's other routines join item 4's list): **done**
  (2026-12-09: the six above added, the eight others kept behind
  `STUBFS_EXTRA`; the selftests, `kernel check` with 131 selftests, the
  four mutants and glibc's tests run again on that build). Q3 (the
  kernel's 64 badge accounts, `ENFILE` at a program's 46th open):
  **kept** as it is.
- **Measured** (joist-dev2, 1 CPU under KVM, the P53 idle, 10 boots of
  2 000 rounds, 200 for the 1 MiB read; median of the boots' medians, in
  TSC counts, 2 594 547 a millisecond): `open` + `close` 10 148 (3.9 µs);
  `stat` 13 101 (5.0 µs), `fstat` 3 909; a 4 KiB `pread` 6 167 (2.4 µs)
  and `pwrite` 6 002 (2.3 µs); a 1 MiB `pread` 2 215 482 (854 µs);
  `mmap` of a page of a stubfs file 15 168 (5.8 µs) and its first touch,
  through libpager, 297 399 (115 µs; Phase 6's `pagertr`: 275 454), a
  page `mm` already has 7 930; `munmap` 5 175.
- **Runs:** `make -C model check` exit 0 (388 tests in each of the six
  builds), `mutate` 477 of 477, `refine` 10 000 seeds under plain, ASan
  and UBSan and 1 000 under MSan and TSan; `make -C kernel test` exit 0
  (68 tests), `mutate` 77 of 77; `make -C glibc/test check` exit 0,
  `mutate` 62 of 62; MIG's `test` and `fuzz` exit 0 (2 114 357 fuzz runs),
  `mutate` 36 of 36; libports' test seeds 1-7 on 1, 2 and 4 CPUs 21 of 21;
  stubfs's host tests exit 0, 38 of 38 mutations; `make -C kernel check`
  on joist-dev2 with GLIBCTEST, HELLO, PAGERTR and STUBFS from the
  rebuild: exit 0, 131 selftests, 35 artifacts reproducible. After Q2's
  change (p7-stubfs-q2): stubfs's host tests and 38 of 38 mutations, the
  eight `stubfs` selftests, `kernel check` exit 0 with 131 selftests, the
  four mutants caught, glibc's tests again. No CBMC (the kernel is
  unchanged).
- **For step 5:** `procstub` is in the tree as the start left it (8
  routines; `glibcroot`'s `GT_PROC` starts it); the signal thread needs
  its stack non-executable; `hurdmsg.c`'s `AUTHCHECK` compares names (Q1).

### Step 4, part 2: the design of one name per port (2026-12-10, accepted)

Accepted by the owner, 2026-12-10, as written, with item 7 written down
only (no change to libports' badges); built by a P53 hand-off. Item 2
replaced by the owner, 2026-12-12 (a race found in review), and items 1,
3 and 8 with it.

Step 4's Q1, accepted by the owner 2026-12-09 as its own step, before
step 5: on Joist, two send rights to one port that arrive separately get
two names, so Hurd code that compares ports by name breaks. glibc's
`getcwd` (identity ports), `hurdmsg.c`'s `AUTHCHECK` (step 5's `msg_*`
on a program's own message port), and libports' `ports_lookup_port`
for its own port given as an argument (`dir_rename`, worked round inside
`stubfs`) are the three met so far. Mach gives a task one name per port;
this step does the same, in glibc's name table (`joist-names.c`) alone.
When `joist-names.h` was written the kernel couldn't say whether two
capabilities name one object; since 0033, `cap_read` can: an
endpoint's identity (its object's index and generation), the same for
every capability to one endpoint and never reused while the object
lasts. A port on Joist is a badge on an endpoint (0005), so **(identity,
badge)** is a port's key.

**1. A right that arrives takes the name the task has for its port.**
When a message lands a capability (`__jn_arrived`, under the ports
lock), the table reads it (`cap_read`: type, rights, badge, identity)
and, if it has SEND and GRANT (item 2), looks its key up:
- a **send right** the task already names: one more user reference on
  that name, the landed slot deleted (Mach's urefs);
- one of the task's **own receive rights** (its key: the set's or its own
  endpoint, and its badge): the receive right's name gains a send
  reference, as Mach's does; the capability goes into its slot if it had
  none, otherwise the landed slot is deleted;
- a **fixed or pinned name** (start-up ports, libc's own): that name, the
  landed slot deleted (fixed names count no references, as now);
- **nothing**, or not an endpoint (identity 0: a task, thread, frame or
  region), or a right without GRANT (item 2), or the name's references at
  their maximum: a new name, as now.

The message then carries the name found, so MIG's stubs and the code
above them see Mach's names.

**2. Only a capability with SEND and GRANT has a key.** A right without
GRANT (a send-once right, mostly: the holder may use it, not pass it on)
always gets a name of its own: never merged with another name and never
in the index, even when the task has a send right, a fixed name or the
receive right of the same port. Its references and its end are its own.
Mach never merges a send-once right with a send right either. The same
rule holds for the fixed names read at start-up: without GRANT, no key.
So every name that shares is alike, and an arrival never changes the
capability a kept name's slot holds: the landed slot is deleted, the kept
one left alone. It must be so: a thread calls through a name's slot
without the table's lock (`mig_call`), and a slot emptied and filled
again under a live name would fail a call made in between
(MACH_SEND_INVALID_DEST for a port that is there). A slot is deleted only
when its name stops being a send right, and filled only when it is empty
and the name has no send right. (As first accepted, item 2 kept "the
stronger right": the kept slot deleted and derived into again when an
arrival had GRANT and the kept one had not. That was the race; replaced
2026-12-12 before the step was committed.) Where Joist differs from
Mach: a plain send right given without GRANT also has a name of its own;
glibc's own senders never give one. Written down in `joist-names.h`.

**3. The table keeps a key per name.** Each entry gains the identity (8
bytes; a send right's badge goes in the existing field), and an index
from key to name: open addressing, twice the names' count, 4-byte names.
The table grows from 192 KiB to 320 KiB of bss, touched only as names
are used. A key enters the index when a name becomes a send right with
SEND and GRANT (or a receive right gets its badge) and leaves it on every
way a name stops being one: the last reference gone, `destroy`, `MOVE_SEND` out, a
receive right destroyed. The fixed names are read once at start-up
(`cap_read` of each) and those with SEND and GRANT entered.

**4. `mach_port_insert_right` keeps the rule.** A `COPY_SEND` or
`MOVE_SEND` to a name other than the one the task has for that port is
`KERN_RIGHT_EXISTS` (21), as on Mach. A copy into its own name is one
more reference, as now.

**5. What it costs.** One `cap_read` (a system call) and a hash look-up
per right received, under the ports lock. Measured: a Call bringing back
one right, before and after; `open` + `close` on `stubfs` (step 4's
figure, 3.9 µs).

**6. What it fixes, and what goes.** `getcwd`; `AUTHCHECK`, for step 5;
libports' own lookup. `stubfs`'s work-round (`stubfs_begin`'s `cap_read`
and `arg_name`) is removed: `ports_lookup_port` finds the port by its
name again, and the server deallocates its argument as the Hurd's do.
`joist-names.h`'s list of where Joist differs from Mach loses its first
item and says why.

**7. What stays different, written down in `joist-names.h`.** A badge
used again on one endpoint is the same key: a right to a port destroyed
and a right to a new port with the old one's badge (libports' payload, a
pointer, may be reused) share a name. The kernel already delivers both to
the same place, so a task can't tell them apart with or without this
step. A send right whose port dies still stays a send right.

**8. Tests.**
- *Host* (`model/test/test_names.c`, the table on the model's kernel):
  each case of item 1 and item 2 (a send-once and a send right to one
  port: two names, in both orders, each one's references and end its own,
  the kept slot's capability untouched by any arrival), references
  counted, the index after every way a name ends, the fallbacks (identity
  0, references at their maximum), `KERN_RIGHT_EXISTS`; a seeded random
  run checking after every operation that no two live names share a key
  and the index holds exactly the live keys, and at every arrival that no
  slot but the landing slot is deleted or changed.
- *Mutations:* the merge skipped; the badge left out of the key; the
  identity left out; the index not cleared on deallocate; a right without
  GRANT given a key (arriving, and a fixed name's); a kept slot emptied
  and filled again; the reference maximum not checked.
- *On Joist:* glibctest: a right sent to oneself twice is one name with
  two references; a receive right's own port arriving gets its name;
  `getcwd` at the root, in a directory, after `chdir`; `stubfs`'s
  `dir_rename` test with the work-round gone; libports' test seeds 1-7 on
  1, 2 and 4 CPUs; `kernel check`; glibc's `io/`, `dirent/` and
  `stdio-common/` tests under `stubfs` (`io/tst-getcwd` expected to pass;
  every other change explained).
- No kernel, `mm` or decision change, so no model, CBMC or kernel
  mutation runs beyond `make -C model check`, which builds the table's
  tests.

Built by a P53 hand-off; then step 5, on its commit.

### Step 4, part 2: one name per port (2026-12-12)

The design accepted 2026-12-10, its item 2 replaced 2026-12-12; built by
three P53 hand-offs (`/srv/joist/handoff/p7-names`, `p7-names2`,
`p7-names3`). No kernel, `mm`, decision or Hurd file changed; glibc's
`sysdeps/joist`, the model's tests, glibctest, `stubfs`, libports' test,
the selftest list and `tools/phase7/mutants.sh`.

- **The key and the index** (`joist-names.[ch]`): a port's key is its
  endpoint's identity (0033: index and generation, from `cap_read`) and
  its badge. An index of twice the names (open addressing, backward-shift
  removal) maps a key to the task's name for it. A key enters when a name
  becomes a send right with SEND and GRANT, a receive right gets its badge
  or a fixed name with SEND and GRANT is read at start-up; it leaves on
  every way a name ends (`free_name`).
- **A right arriving** (`__jn_arrived`, called by both of `joist-mig.c`'s
  receive paths, which put the name it returns into the message): the
  landed slot is read; a capability with SEND and GRANT to a port the task
  already names is merged into that name, one reference more, the landed
  slot given back. Otherwise the slot is a new name. Where Mach's rule
  can't hold (references at the maximum, two fixed names with one port, a
  badge used again: item 7), the second name is a *spare*, counted, and
  becomes the key's name when the first ends; the key's name carries a
  flag so that the search for a spare runs only when it has one.
- **A right without GRANT has no key** (item 2 as replaced): a send-once
  right always gets a name of its own, never merged and never in the
  index, also when it is to one of the task's own receive rights. The
  design first kept "the stronger right" by deleting the kept slot and
  deriving into it again; review found that a thread calling through that
  name without the table's lock (`mig_call`) could meet the empty slot and
  get MACH_SEND_INVALID_DEST for a live port (found by reading, never
  reproduced). Now no live name's slot is emptied and filled again: a slot
  is deleted only when its name stops being a send right, and filled only
  when empty with no send right. The entry's `rights` field went with the
  old rule. A plain send right given without GRANT also has a name of its
  own, a difference from Mach written down in `joist-names.h`; glibc's own
  senders never give one.
- **`mach_port_insert_right`:** a copy under a name other than the
  port's is `KERN_RIGHT_EXISTS`, as on Mach; under its own, one
  reference more.
- **`stubfs`'s work-round removed:** `ports_lookup_port` finds a
  server's own port by its name; `dir_rename` and `dir_link` deallocate
  their argument as libdiskfs does. `joist-names.h`'s list of differences
  from Mach loses "two send rights, two names" and says why; it gains
  item 7, the references-maximum spare and the send right without GRANT.
- **Tests:** the model's `test_names.c` (7 new tests; the index and every
  entry's key checked against the kernel after every step; at every
  arrival, no slot but the landing slot deleted or changed; the property
  test with rights of the task's own arriving, with and without GRANT:
  123 merges and 68 names of their own a run); 10 new mutations, all
  caught (487 in the list; the last full run, 485 of 485, was before item
  2 was replaced; since then the 25 `names` mutations, all caught, and no
  anchor stale). glibctest on Joist: a right sent to oneself twice is one
  name, two references more; a receive right's own port arriving gets its
  name; `insert_right`'s RIGHT_EXISTS; `getcwd` at the root, in a
  directory and after `chdir`; `dir_rename` without the work-round. In
  `kernel check` (131 selftests).
- **What it costs** (KVM, 1 CPU, medians of 10 boots): a received right
  about 250 ns more (`cap_read` and the look-up): a Call bringing back a
  right to a port the task names 1 193 → 1 440 ns, `io_duplicate` 2 955 →
  about 3 200 ns, `open` + `close` on `stubfs` 3 888 → about 4 100 ns.
- **Found on the way:** clang made a clearing loop in `__jn_init` a call
  to `memset`, an IFUNC, before a static program's IRELATIVE relocations
  (the first lock is in `first_init`): every program jumped to 0 at
  start-up. Code that runs that early must not call a string function,
  not even implicitly (glibc's `inhibit_loop_to_libcall` is empty under
  clang); the loop has an empty asm.
- **libports' test** (the owner's answers, 2026-12-11 and 2026-12-12): its
  servers and clients are one task, so a right a client gets back is now
  the receive right's own name, dead once the port is destroyed, and a
  call on it fails at the caller's end (MACH_SEND_INVALID_DEST, Mach's
  rule) where the test checks the server's EOPNOTSUPP. The rights its
  destroyed-port and destroyed-alias checks call on are now held by a
  client in a task of its own (`libports-test/lpt-client.c`, `lptc.defs`),
  which the test tells what to get, call and drop; every check is the
  test's, unchanged. The root starts the client where it starts `stubfs`
  (`GT_FS`), and the test has its port as its root directory port:
  `glibcroot` unchanged. 21 of 21 (seeds 1-7 on 1, 2, 4 CPUs).
- **glibc's `getcwd`** (the owner's answers, 2026-12-11 and 2026-12-12):
  `sysdeps/joist/getcwd.c` is a copy of glibc's Hurd `getcwd.c` with three
  faults of glibc's own mended, to be reported upstream (not yet): at the
  root the size was never checked (`getcwd (buf, 1)` wrote the "/" one
  byte before `buf` and succeeded; now `ERANGE`); a name that did not fit
  the caller's size returned `ERANGE` with every port it held and the
  array it had allocated; and a failure freed the allocated array only
  when the size given was 0. glibctest checks the first, and that 300
  failing `getcwd (NULL, n)` calls off the root leave the port names,
  their references and the heap as they were. `tools/phase7/mutants.sh`
  has a fifth mutant, the root's check taken out; caught.
- **glibc's tests:** with `stubfs` 166 PASS (165 before: `io/tst-getcwd`
  now passes, which needed both the identity comparison this step fixes
  and the size check), 125 without, no other test's result different.
- **Open, the owner's answer 2026-12-12:** three more leaks of glibc's own
  in `getcwd.c`, on rarer failure paths (the two `io_identity` calls before
  the loop failing; an entry's look-up failing; `realloc` failing): to be mended
  in step 5's hand-off, and for the upstream report with the other three.

### Step 5: signals and `procstub` (2026-12-12; the review's faults mended 2026-12-13)

The design accepted 2026-12-08; built by one P53 hand-off
(`/srv/joist/handoff/p7-signals`), reviewed, and the review's faults mended
by a second (`/srv/joist/handoff/p7-signals2`). No kernel, `mm`, decision,
joistmig or Hurd file changed; glibc's `sysdeps/joist`, `procstub`, the test
root, glibctest, the selftest list, `tools/phase7/mutants.sh`, a build check
(`tools/phase7/sigreturn-check.sh`), libports' test.

Where it differs from the design as written (1-5 accepted by the owner
2026-12-13; 6-8 came with the review's faults and were committed with the
owner's go-ahead of 2026-12-14):

1. No handler runs while a Call's buffer or slots are in use (`in_ipc`);
   the frame keeps `intr_port` and the two windows only.
2. A fault in the signal thread is served by a second small thread, the
   fault thread, which ends the task.
3. The mark's poll is a bare Call on a third port of the set, not
   `msg_sig_post`.
4. `__joist_sig_prepare`, not step 3's `__joist_thread_interrupt`.
5. `procstub` serves four routines the design doesn't list
   (`proc_getpgrp`, `proc_getsid`, `proc_get_arg_locations`,
   `proc_mark_exit`).
6. A thread's signal state is used again, never freed: at most 1 992 bytes
   for each of the most threads the program had at once.
7. `setitimer` waits for an alarm already on its way.
8. Phase 5's leak of notifications by an ending thread is mended here,
   because this step's tests can't pass without it.

- **The signal thread** (`hurdsig.c`, `msgportdemux.c`): one endpoint, a
  port set of three ports told apart by badge: the message port
  (`msg.defs`; `msg_sig_post` answers for itself on the saved reply
  capability), the fault port (the task's exception handler, 0027) and the
  poll port. Nothing else in the signal path needed `mach_msg`: the Hurd
  files that use it are replaced by `sysdeps/joist` ones or are outside the
  path.
- **Faults become signals**: Joist's fault message, its kind and the pager's
  code, made SIGSEGV, SIGBUS, SIGILL, SIGFPE or SIGTRAP with `si_code` and
  `si_addr`, delivered to the faulting thread, the fault answered "resume".
  The kernel didn't change. A fault in the signal thread is served by a
  second small thread and ends the task with the signal's status. Faults a
  program recovers from by a signal preemptor work with no more.
- **Delivery** (`joist-intr.c`'s `__joist_sig_prepare`): the thread
  suspended and read, the Hurd's critical section lock with it (read
  before the suspend at first: a handler could begin inside a section; 3
  boots of 130 on 2 emulated CPUs hung by it); in a critical section, in a
  Call's region (`in_ipc`) or with its waiter queued (`in_wait`), marked
  and resumed, the handler entered when the region ends, from the thread's
  poll (a bare Call on the poll port); in an interruptible RPC,
  `interrupt_operation` first and `thread_abort` only without an answer,
  sent again after `SA_RESTART`; in another wait, aborted first. No handler
  runs while a Call's buffer or slots are in use, so the frame keeps
  `intr_port` and the two windows only; a signal to a thread in an RPC that
  can't be interrupted waits for it (a difference from the Hurd). A thread
  in a Call no poll follows, in its poll not yet received, or holding htl's
  `cancel_lock`, is left unmarked and tried again (when a poll is next
  served, and a millisecond later).
- **A marked thread that waits for a Joist lock waits** (`joist-sync.c`):
  the futex wait looks at the mark only where its end can act on it (no
  critical section, no Call's region). Before, it returned "aborted" round
  and round until the lock was free; with the holder at a lower priority
  on one CPU, for ever.
- **Signal states are never freed** (`hurdsig.c`): an ending thread's state
  is marked ended under its own lock, taken off the list and used again by
  a later thread; the signal thread, which keeps pointers to states with
  the list's lock let go, finds an ended one ended. A signal sent to the
  process that met an ending thread goes back to the process and every
  thread is looked at again. The siglock is taken inside a Joist critical
  section by the two functions a thread's own code calls
  (`_hurd_thread_sigstate`, `_hurd_sigstate_delete`): a handler begun with
  it held waited for it for ever in `sigreturn`.
- **The FPU and SSE registers**: `fxsave64` in the handler's entry stub,
  `fxrstor64` in Joist's `sigreturn.c`, in user mode (item 4 as accepted).
  Nothing after the restore may touch them: the functions are compiled
  `general-regs-only`, and the build follows every call after the restore
  in the linked program and stops at an x87, SSE or AVX register.
- **`sigtimedwait`**: a bad `timespec` is EINVAL; a timeout too large to
  add to the clock is no limit. **`setitimer`**: no alarm after the call
  that stopped the timer has returned (it waits for one on its way).
- **`procstub`** (0034): 14 routines on a host-tested table (`proctab.c`),
  every argument checked there; the rest `MIG_BAD_ID`. The test root gives a
  program its port as `INIT_PORT_PROC` (`GT_PROC`) and can start a second
  process. `kill` of another task is EPERM but for SIGCONT: a task
  capability has no identity (a decision for step 6).
- **`getcwd.c`**: three more leaks of glibc's own mended (six in all, listed
  in its header for upstream); two of the six paths can't be reached on
  Joist and are by reading.
- **An ending thread leaked notifications** (Phase 5 step 7's
  `pt-thread-terminate.c`: the record given back before the last wait for
  the names lock, which made its notifications again): a program that made
  and ended a few hundred threads while others used the names lock ran out
  of its 512 kernel objects. The record's objects are now freed and the
  thread's name forgotten under one hold of the lock
  (`__joist_thread_free_last`). Found by this step's tests; not a fault of
  the step.
- **Tests**: glibctest's `signals` mode (92 checks: every case of the
  design's item 6, the races, the message port's and `procstub`'s argument
  checks, a second process stopped, continued and ended by SIGSEGV; a
  marked thread waiting for a lock, sampled; threads ending while signals
  are sent to the process; threads that poll in turn; a thread ending as
  the signal thread comes back to it; a thread in and out of a Hurd
  critical section; timers stopped as an alarm is due) on 1, 2 and 4 CPUs,
  emulated and under KVM, with `sigbomb` and `sigoom`, in `kernel check`;
  the image built with `-DMM_REGIONS=768u -DGT_MM_TABLES=240u` (the mode
  makes about 240 threads). The whole mode 30 of 30 boots at the end and
  100 of 100 on 2 emulated CPUs. Twenty-six mutants in
  `tools/phase7/mutants.sh` (three of them `getcwd`'s leaks, built on
  request; one stopped by the build's check), all caught but one of chance
  (`sig-queued-poll-marked`: about one boot in two on 4 emulated CPUs);
  `procstub`'s
  host test 19 of 19 mutations. glibc's own signal/posix/rt/htl tests: 182
  pass with no process port (Phase 6: 169; none lost), 220 with one;
  io/dirent/stdio-common 125 and 166 as step 4, part 2.
- **Found in glibc itself** (the Hurd has them; mended in Joist's copies
  unless said, none reported): `sigtimedwait` leaving a taken signal
  pending, and not checking its timeout; `sigreturn`'s stack probe clearing
  the end of the saved FPU state, and its 32-bit `fxrstor`;
  `_S_msg_sig_post` losing a code's sign; a lock order between
  `_hurd_thread_sigstate` and `post_signal`; `compute_reltime` rounding a
  timeout down; htl's `cancel_lock`, taken outside any critical section by
  every cancellation point; `_hurd_sigstate_delete` freeing a state the
  signal thread may be using; the siglock taken outside any critical
  section (`hurd_preempt_signals` still does: not mended); `pthread_kill`
  and `__pthread_do_cancel` looking a state up and locking it later (not
  mended: the signal is lost with the thread, memory-safe on Joist now).
- **The first hand-off's one unexplained failure** ("an interruptible RPC
  to a server deaf to interrupt_operation", once in ten boots, no log
  kept) **has not come again and is not explained**: the case alone 680
  rounds over 1, 2 and 4 CPUs, emulated and under KVM, and every boot of
  the whole mode since (some 500), none failed.
- **Measured** (1 CPU, KVM): `raise` 18.2 µs, `kill` of itself through
  `procstub` 21.9 µs, a fault to its handler and back 13.6 µs (4.2 µs out by
  `siglongjmp`); the review's mends cost `raise` and `kill` about 2 %. A
  bare Call 956 ns (945 before the step); open + close, read and write
  within 2 % of before the step.
- **Runs**: `make -C kernel check` exit 0 on joist-dev2 with the rebuilt
  programs (141 selftests); `make -C model check`, `make -C glibc/test
  check` and `mutate` (62 of 62), stubfs's host tests (38 of 38),
  libports' seeds 21 of 21.

**For step 6:** a task capability needs an identity before `kill` can reach
another task and before `proc_pid2task` means anything; `proc_child`,
`proc_wait` and a real `proc_mark_exit` are `procstub`'s next routines (the
table has parents, groups and sessions already); the Hurd's `abort_all_rpcs`
isn't done; **threads' stacks are still never freed** (the `signals` mode's
240 threads are its image's whole budget); `fork` must make the child's
signal thread, fault thread and three ports anew (`_hurdsig_init` runs
once; `setitimer`'s fork hook is the only part written for a second run).

### Step 5, part 2: the design of freeing threads' stacks (2026-12-14, accepted)

Accepted by the owner, 2026-12-14, as written, with items 6 (a supplied
stack and `pthread_join`) and 7 (`setitimer`'s wait).

On Joist a thread's stack stays mapped after the thread has ended, for the
program's life: Phase 5 step 7 left it so, as htl does where the kernel has
no `thread_terminate_release`. Each is two of `mm`'s regions (the stack
and its guard page) and the pages it touched. `mm` gives a task 256 regions
(`MM_REGIONS`), so a program can make little more than a hundred threads in
all, however few run at once; then `pthread_create` returns EAGAIN. Step
5's test image needs 768. A server that makes a thread per request would
stop serving, so this is goal 1's, and it comes before step 6 (`fork` copies
every region, the dead stacks' too). Only glibc's `sysdeps/joist` changes: no
kernel, `mm` or decision change.

**1. Why the thread can't do it itself.** The end of a thread is a system
call made on its own stack. Unmapping first would take the stack from under
it; and `vm_deallocate` takes the reservation table's lock, whose wait and
release need a stack. So another thread unmaps it, and must know when the
dying thread has used its stack for the last time. `terminated`
(`__pthread_dealloc_finish`) doesn't say that: it is set by a function still
running on the stack.

**2. The last word.** 64 bytes at the top of each stack htl allocates are
kept for a record (`pt-setup.c` starts the thread below them): the next
record, the stack's base and size, its guard's size, and a word `off`. An
ending thread puts its record on a list of idle stacks, `off` 0, before it
takes its last lock (`__joist_thread_free_last`). Its very last step becomes
a few instructions of assembly that use registers only: store 1 in `off`,
then `cap_delete` of the thread's own capability, which ends it. After the
store it touches no memory. Nothing else can use that stack then: its
signal state has ended, so no handler is begun on it, and the kernel saves a
thread's registers in its own memory. Whoever reads `off` as 1 may unmap the
stack or give it to a new thread. If the delete fails, the thread stops at
an illegal instruction, where today it asserts.

**3. Used again, or unmapped.** `__pthread_stack_alloc` first looks for an
idle stack of the size asked, with `off` 1; that also saves a new thread the
`vm_map` and its first page faults. A stack used again isn't cleared, as in
nptl. At most **16 idle stacks and 40 MiB of addresses** are kept (40 MiB is
nptl's limit, about four stacks of the default 8 MiB; 16 because small stacks
would otherwise keep hundreds of regions). What is over the limit is
unmapped by the next thread to end or to be created, outside the list's
lock; an ending thread does it while it can still make calls. If `mm` has
no room for a new stack, every idle one is unmapped and the map tried once
more before EAGAIN. Stacks whose threads are still between the list and
`off` are counted when they are next looked at, so for a moment the total can
pass the limit by the number of threads ending at once.

**4. The guard page.** A stack used again may have been made with another
guard size. The record keeps the old one; `stack_setup` compares, changes
nothing if they are equal (one call to `mm` less), and otherwise makes the old
guard accessible and protects the new one. A fresh stack's record reads as
zeros.

**5. Threads that never ran.** `pthread_create`'s failure paths end the
kernel thread from outside; the stack is then unmapped directly, after the
thread is gone. Today it leaks there too.

**6. A stack the program supplied** (`pthread_attr_setstack`) isn't ours to
free, but it has the same fault from the other side: `pthread_join` returns
when the thread has *said* it is ending, while it still runs on the
program's stack for some microseconds. POSIX lets the program reuse or free
that memory after the join, and doing so can corrupt the ending thread. The
Hurd has this too; read in the code, not seen. Proposed: for such a thread
the last store of item 2 goes to `terminated`, and a Joist copy of
`pt-join.c` waits for it (giving up the CPU a few times, then sleeping a
millisecond at a time) before it returns. Threads on htl's own stacks join as
they do now. For the owner's list of upstream reports.

**7. `setitimer`'s wait.** Step 5's waits for an alarm on its way by giving up
the CPU again and again, which lets only threads of the same priority run.
Every glibc thread has the same priority today (`pthread_setschedparam` is
ENOSYS), so it works; with priorities it could keep the timer's thread from
ever running. The same wait as item 6's replaces it.

**8. For step 6.** In a `fork`'s child only the calling thread exists, and no
other thread's `off` will ever be stored: the child's fork hook must take
every other thread's stack as idle. Written down here, built there.

**9. Tests.**

- glibctest, a new mode `stacks` on 1, 2 and 4 CPUs, with **`mm`'s default
  256 regions**: 2 000 threads made and joined, 2 000 detached, and several
  threads making and ending others at once, none refused; the program's
  regions (`vm_region`'s walk) no more at the end than after the first
  round and the limit. 60 threads alive at once, then ended: the idle
  stacks come down to the limit at the next creation.
- A stack used again with a larger, a smaller and no guard: a touch of the
  guard is SIGSEGV, the pages above it are usable.
- `pthread_create` failing at each of its steps: no region left behind.
- A program's own stack overwritten as soon as `pthread_join` returns, many
  times.
- Mutants: `off` stored before the last use of the stack, and the idle list
  taken without looking at `off` (both with a build that unmaps at once); no
  limit; the old guard left; a failed creation's stack left; the join's wait
  taken out.
- The `signals` image's `MM_REGIONS` and `GT_MM_TABLES` brought back down as
  far as they go. `kernel check`, glibc's signal/posix/rt/htl tests and
  libports' seeds, no result worse; `tlsbench`'s `pthread_create` and
  create-and-join before and after.

**10. How it ranks.** Goal 1: a long-running program no longer runs out of
threads. Goal 3: joins on a supplied stack as POSIX has them. Goal 4: one
more copied htl file (`pt-join.c`). Goal 5: expected to make creating a thread
cheaper; to be measured.

**Rejected:**

- *A kernel call that ends a thread and unmaps its stack* (Mach's way):
  `mm` owns the mappings, not the kernel (0023).
- *A thread that only frees stacks:* one more thread in every program, and
  stacks wait for it to be scheduled.
- *Unmapping always, keeping none:* simpler, but each creation pays for the
  map and the faults again.
- *Keeping each stack with htl's thread structure,* which is reused already:
  a program that once had 200 threads would keep 200 stacks.

Built by a P53 hand-off, on step 5's commit.

### Step 5, part 2: freeing threads' stacks (2026-12-14)

The design accepted 2026-12-14 with items 6 and 7; built by one P53
hand-off (`/srv/joist/handoff/p7-stacks`) on df88475. Only glibc's
`sysdeps/joist`, glibctest, the selftest list and
`tools/phase7/mutants.sh` changed: no kernel, `mm`, decision, joistmig or
Hurd file.

**Built as designed.** Each stack htl allocates has a 64-byte record at
its top (`joist-stack.h`); an ending thread puts it on the list of idle
stacks before its last lock, and its last instructions
(`__joist_thread_last`, assembly on registers alone) store 1 in the
record's `off` and delete the thread's capability with the next
instruction. `__pthread_stack_alloc` takes an idle stack of the size
asked whose `off` is 1; at most 16 stacks and 40 MiB are kept, the rest
unmapped by the next thread to end or be created, outside the list's
lock; when `mm` has no room for a stack (or for its guard's region) every
idle stack is unmapped and the call tried once more. A stack used again
with another guard size has the old guard opened and the new one
protected. A thread that never ran has its stack unmapped once it is
gone. For a stack the program supplied, and the first thread, the last
store goes to `terminated`, which a Joist copy of `pt-join.c` waits for
(every join variant); `setitimer` uses the same wait (eight turns that
give up the CPU, then a millisecond's sleep a turn) in place of its
`sched_yield` loop. Item 8 (`fork`) is step 6's.

**Four faults that were not the design's**, three of them main's, each
mended with a test and a mutant: an ending thread that found the list of
kept scheduling contexts full deleted its own context and stopped for
ever half ended (Phase 5 step 7; contexts are never deleted now); an
ending thread's capability name was free in glibc's table before the
kernel's slot was (the name is kept until the old context's next bind
shows the thread gone); `pthread_kill`, `pthread_cancel` and libports'
cancel made a second signal state for a thread that had deleted its own,
on which a handler could begin after the last store (step 5's; such a
thread gets a dummy state); and `joist-intr.c` walked htl's table of
threads past the entries in use, which faulted once a program had 65
threads at once (step 3's; found by glibc's `tst-mutex7` and
`tst-once2`).

**Measured.** On main a program's 122nd `pthread_create` is EAGAIN with
`mm`'s 256 regions; now the `stacks` mode makes 5 000 threads with none
refused and ends with 51 to 57 regions (13 at its start). `pthread_create`
costs 2.3 µs where it cost 6.5 (2.8 times less), create and join 5.6 µs
where it cost 16.3 (KVM, 1 CPU). The `signals` image needs 40 of `mm`'s
regions and 44 pages of tables where it needed 768 and 240; it is built
with 64 and 64. A join on a supplied stack, the stack written over at
once: on main every boot on 2 and 4 CPUs failed (8 of 8); now none (60
of 60). `sigbench` and filesbench are as they were.

**Tested.** `glibctest stacks` (43 checks: the 5 000 threads joined,
detached and made by four makers at once; the limits; the guard used
again larger, smaller and absent; alignment, stacks of 16 KiB and one
page, a supplied stack's edges; 4 500 joins on a supplied stack written
over at once, by all four joins; signals sent to threads as they end;
`pthread_create` refused at each step with nothing left behind) on 1, 2
and 4 CPUs emulated and under KVM, and `stacksmain` (68 threads at once
into a table grown over dirty memory; the first thread's `pthread_exit`
and its join): 8 selftests more, 149. From the final tree: `make -C
kernel check` exit 0; the `stacks`, `signals` and `stacksmain` modes 30
of 30 boots each; `make -C model check` 395 tests, 0 failed; `make -C
glibc/test check` exit 0 and `mutate` 62 of 62; libports' seeds 21 of
21; glibc's signal/posix/rt/htl tests 185 and 223 of 405 (182 and 220:
three more pass, one that failed now runs out of time, none worse), io/
dirent/stdio-common 125 and 166 of 416, no test different. 12 mutants
more in `tools/phase7/mutants.sh` (38): every one caught; three by
chance and only on 2 or 4 CPUs (`join-no-wait` every boot there,
`thread-name-freed-early` 8 of 10 on 4 under KVM,
`sig-state-for-ending` 18 of 20 on 2 under KVM). Not run: CBMC, the
kernel's `mutate`, the model's full `mutate`.

**Open, for the owner** (the hand-off's questions): contexts never
deleted; the dummy signal state and the step 5 files it is in; the name
kept until the next bind; the mutants' machines in the tree's script;
the join of the first thread and the wait's missing limit.

The owner accepted, 2026-12-15: the four mends outside the design (F1
contexts kept for good, F2 a thread's name freed at its context's next bind,
A the dummy signal state, F3 the table walks' bound) with this step, and the
join's wait for the first thread and without a limit.

### Step 6: the design of `fork`, `wait` and `SIGCHLD` (2026-12-15, accepted)

Accepted by the owner, 2026-12-15, as written, with decision 0035 and
0034's amendment of 2026-12-15.

What step 6 builds: glibc's `fork` on Joist (choice 3), `wait` and its
relatives, `SIGCHLD`, and `kill` between processes (step 5 left it EPERM
but for SIGCONT). Most of the pieces are there: `mm`'s clone with its
pending child and confirmation (0011, 0023's amendment of 2026-10-29),
`cap_copy_batch` (0022), `cap_give`, `thread_spawn`, `thread_write_regs`,
`thread_set_tls`, `procstub`'s table of parents, groups and sessions, and
its no-senders on each process's port (a task's death drops its send
right). What is missing is below: one small kernel change (item 1), one
in `mm` (item 2), and the rest in glibc and `procstub`.

**1. An identity for every capability (a kernel change: a new decision,
0035).** `cap_read` gives an endpoint's identity since 0033 (its object's
index plus one and the index's generation, in `R10`) and 0 for everything
but frames. A task capability needs one: `procstub` must know which task a
capability names (`proc_child`, `proc_task2proc`), and a program must know
whether the task capability `kill` sends as proof is its own (the Hurd's
`msg_sig_post` check, step 5's EPERM). Thread capabilities need one too
(step 5's fault path finds a thread by its TLS base for want of it).
Proposed: `cap_read` returns the identity, by the same rule, for every
capability but a frame's (which keeps its size): tasks, threads,
notifications, reply objects, scheduling contexts, regions. The
generation is kept for every object index already (`cspace.c`); the change
is the one expression in `abi.c`, the model's `cap_read`, its tests and
CBMC's proof of it. An identity grants nothing: it only says whether two
capabilities name the same object. Rejected: an identity for tasks alone
(the same cost, and the next type needing one would need another
decision).

**2. `mm`'s clone of file mappings.** `mm_clone` copies the parent's
regions, file regions with them, but Phase 6 left their inheritance to
this step: the file's records (its mappers, the pages' mappings, what a
`PG_FLUSH` or an eviction unmaps, the dirty pages of a `MAP_SHARED` region
now written from two tasks) must count the child. A `MAP_SHARED` region
stays shared, a `MAP_PRIVATE` one is copied on write, as anonymous memory
is. Model first: the refinement test's abstract machine gets `fork` with
file mappings (the owner's rule of 2026-12-02), and `mm`'s mutations.

**3. `_Fork` in the parent** (`sysdeps/joist/_Fork.c`, the Hurd's kept
where it can be: its hooks, `_hurd_fork_locks`, its order):

- The fork locks taken, Joist's own among them (the names table, the
  reservation table, the kept contexts, the idle stacks, the IPC buffers),
  so that no other thread holds one when it is stopped.
- Every other thread stopped: htl's threads, the signal thread and the
  fault thread, suspended by the caller through their capabilities. The
  Hurd asks `proc_dostop` because only `proc` holds its task port; on Joist
  the task holds its threads' capabilities itself.
- `MM_REQ_CLONE`: the child, pending, with its memory and regions, and a
  task capability.
- `cap_copy_batch` over the caller's space, 32 slots a call, receive
  rights skipped (Mach doesn't inherit them). Capabilities without GRANT
  are skipped by the kernel: `mm`'s, and any the child must not have.
- The child's fixed slots: its own task capability and its thread's
  (`cap_give`); `mm` gave it `MM_SLOT`.
- One thread in the child (`thread_spawn`), a scheduling context for it,
  its TLS base the caller's TCB (the memory is the same), and registers
  that make it return 0 from `_Fork` on the caller's stack: the caller
  saves its callee-saved registers, stack pointer, MXCSR and x87 control
  word in a buffer the child, starting at a small stub, loads.
- `proc_task2proc` and `proc_child` to `procstub`, the child's process
  port put in its `INIT_PORT_PROC` slot, the caller's copy deleted.
- `MM_REQ_CLONE_DONE` keep, the child's thread resumed, the others
  resumed, the locks let go. On any failure, `CLONE_DONE` cancel: `mm`
  destroys the child, and nothing of it is left (`mm`'s pending rule
  covers a parent killed half way).

**4. The child's start** (`_Fork`'s child path, one thread, before
anything else):

- *What the copy brought that isn't the child's:* capabilities to the
  parent's per-thread objects (notifications, reply objects, scheduling
  contexts, thread capabilities: the other threads' records, the kept
  contexts, the gsync buckets) and send rights to the parent's own
  receive rights. Each name of the first kind is deleted and freed, by the
  records that list them; or the objects are held without GRANT so that
  the copy skips them (the hand-off chooses, and says why).
- *Receive rights, as on Mach:* for each name that was a receive right in
  the parent, a new endpoint at the same slot (the slot is empty: the copy
  skipped it); each send right that named the parent's port is made again
  from the new endpoint with the same badge, so the child's names mean
  what the parent's did, about its own ports. The names table's index
  (identity, badge) built again. This rewrite is a pure function of the
  table and the kernel's answers: host-tested first (the plan's
  *Testing*: "fork's name-table copy").
- *Made again:* the thread's record (notification, IPC buffer), the gsync
  buckets, the reservation table's held window region (its capability
  came with the regions), the signal thread, the fault thread and their
  three ports (`_hurdsig_init` and `hurdfault.c` made for a second run),
  the message port given to `procstub` (`proc_setmsgport`), `setitimer`'s
  fork hook (written in step 5).
- *htl:* every thread but the caller gone from its table; their stacks
  taken as idle (step 5 part 2's item 8: no other thread will ever store
  its `off`), as are the kept contexts and their names; `sig_making`
  cleared; `pthread_atfork`'s child handlers, as glibc runs them.

**5. `procstub`'s new routines** (0034's list):

- `proc_child (parent, task)`: a record for the child, its parent the
  caller, pid new, process group and session the parent's; `procstub`
  keeps the task capability (identity recorded). `proc_task2proc` gives
  the child's process port, refused for a task that is no process's.
- `proc_mark_exit (status)`: kept. The process's port losing its last
  sender (the task gone) makes the record a **zombie**, with the status
  marked, or "killed by SIGKILL" if none was (a task destroyed from
  outside, or a fault that ended it before glibc could mark).
- `proc_wait (pid, options)`: answered at once if a child of the caller
  matches (`pid` > 0, -1, 0, < -1 by process group) and is a zombie, or
  stopped and `WUNTRACED`; `WNOHANG` answers 0; no child at all is
  ECHILD; otherwise the reply is saved (`reply_save`) and answered when a
  child changes. A zombie waited for leaves the table. The waiter's own
  death drops its saved reply.
- A process that dies leaves its children to pid 1, which is nobody: they
  are reaped by `procstub` when they die, as `init` would.
- `proc_pid2task (pid)`: a capability to the task **without CONTROL**
  (GRANT only): proof that names the task, enough for `kill`'s check, but
  no power over it. The Hurd's gives a full task port to a process of the
  same user; there is one user here, so a full one would give every
  process control of every other (goal 1 over goal 4). Phase 8's `proc`,
  with users, decides again.
- **`SIGCHLD`** (0034 says "a one-way send", which Joist doesn't have:
  every message is a `Call`): `procstub`'s serving thread never sends it.
  A second thread of `procstub`'s, the notifier, sends `msg_sig_post
  (SIGCHLD)` to the parent's message port with a timeout of 100 ms, one
  pending notice a parent (signals don't queue: two children ending at
  once are one `SIGCHLD`, as POSIX allows), the parent's task capability
  as proof. A parent that doesn't answer costs the notifier its 100 ms,
  never the server; its `wait` works all the same. (An amendment to 0034.)
  *Amended 2026-12-31: a wait for a child is answered only after that
  child's `SIGCHLD` post was tried; see "Step 9's follow-up" in Progress.*

**6. `kill` of another process** (step 5's `kill.c`): `proc_getmsgport`
and `proc_pid2task` as on the Hurd; the target's `msg_sig_post` compares
the proof's identity with its own task's (item 1), so any process may
signal any other, as one user may on the Hurd. `kill (0, ...)` and
`kill (-pgrp, ...)` through the group's pids. Step 5's EPERM goes.

**7. Tests.** A host test of the child's name-table rewrite (item 4), every
kind of name and every badge, against an expected table. The model's and
CBMC's for item 1; `mm`'s refinement test with forks of file mappings for
item 2. On Joist, a glibctest mode `fork` with `procstub` and `stubfs`, on
1, 2 and 4 CPUs, emulated and under KVM, in `kernel check`:

- `fork`, `_exit`, `waitpid`: the status; `WNOHANG`, `WUNTRACED`, `wait`
  with no child (ECHILD); 500 children one after another and 30 at once;
  a child killed by SIGSEGV (`WIFSIGNALED`); a grandchild orphaned, then
  reaped by `procstub`.
- Memory: a write in either is not seen by the other; `MAP_SHARED` of a
  file and of anonymous memory seen by both, `MAP_PRIVATE` copied; a file's
  page flushed while two tasks map it.
- A multithreaded parent: the child has one thread, can make threads, take
  every lock (malloc's, stdio's, the names table's) and fork again;
  `pthread_atfork`'s handlers in order.
- Ports: the child's capability space read slot by slot after start: no
  capability to the parent's per-thread objects, none to the parent's
  receive rights; a descriptor shared (one offset, as POSIX has it); the
  child's own message port answers.
- `SIGCHLD` with `SA_SIGINFO` (`si_pid`, `si_status`, `si_code`); a parent
  that ignores it; a parent whose signal thread is stopped does not stop
  `procstub` serving others (the deaf-client rule of 0034).
- `kill` of a child, of the parent, of a group; `proc_pid2task`'s
  capability can't control the task.
- Failures: `mm` out of tasks or pages (EAGAIN, nothing left behind); a
  parent killed between `CLONE` and `CLONE_DONE` (the child gone with it).
- Mutants in `tools/phase7/mutants.sh`; glibc's `posix/` tests (the fork
  and wait ones were ENOSYS) against step 5 part 2's figures, every
  difference explained.

**8. Measured:** `fork` + `_exit` + `waitpid`, with a small and a large
parent (1 MiB and 64 MiB touched), against GNU Mach's on the testbed and
Linux's; 0011 expects Joist slower during bring-up and `posix_spawn` (step
7) to be the fast path.

**9. How it ranks.** Goal 3 first (`fork`, `wait`, `SIGCHLD`, `kill`).
Goal 1: `procstub` never waits on a client; a fork that fails or whose
parent dies leaves nothing; `pid2task` gives proof, not control. Goal 4:
the Hurd's `_Fork` order and hooks kept, Joist's work under them. Goal 5:
measured, with `posix_spawn` as the answer for `fork`-then-`exec`.

**Rejected:**

- *A kernel `fork`:* 0011's option A, an unbounded loop in the kernel.
- *`procstub` sending `SIGCHLD` from its serving thread with a short
  timeout:* every parent's slowness would be every client's wait.
- *A dead-name notice on the task capability* (0034's text): the kernel
  has dead-name notices for endpoints only, and the process port's
  no-senders already says the same thing with nothing new.
- *Receive rights not remade in the child* (a child's names for its
  parent's ports meaning the parent's): libports and the Hurd's `_Fork`
  expect Mach's rule.

**Order of work:** item 1 (the kernel, with its decision) and item 2
(`mm`) first, model first, by one hand-off; then items 3-8 by a second,
on its commit.

### Step 6, items 1 and 2: an identity for every capability (0035) and `mm`'s clone of file mappings (2026-12-15)

Built by one P53 hand-off (`/srv/joist/handoff/p7-fork1`) on cd1a929.

- **Item 1, as 0035 has it.** `cap_read` gives every capability but a
  frame's its object's identity in `R10` (index plus one, the index's
  generation in bits 32-63); a frame's size stays. The change is
  `joist_cap_ident`'s type test and `abi.c`'s expression, with `core.h`,
  `abi.h`, `docs/abi.md`, and `user/lib/joist.h` (`j_cap_ident`; and
  `j_frame_pages`, which read `R10` for any type and now checks for a frame:
  the one user that assumed 0 for a non-frame). glibc's names table keeps
  only an endpoint's identity, so its keys are unchanged. Nine model unit
  tests (one per type: two capabilities one identity, another object
  another, kept while a capability is left, the index used again a new
  generation; frames none; a dead space none); the property executor's
  identity shadow covers every type; one ABI host test; CBMC op 35 widened
  to every type but frames: successful, 0 of 13 172 failed, 199 s, 4.80 GB.
  Mutations: model 7 (tasks given 0, endpoints alone, the generation dropped
  or kept for endpoints alone, a frame given one), kernel 3; all caught.
- **Item 2.** `mm` keeps no per-file list of mappers: every per-file walk
  (eviction, `PG_FLUSH`, write-back's write-protect, `file_used`) scans each
  task's regions and pages. So main's `mm_clone`, which copies a file region
  whole and counts the child in each page's `refs`, already did most of it:
  MAP_SHARED stays shared, MAP_PRIVATE is copied on write, `MM_PAGER_W` is
  kept, a dirty page written from two tasks is one mark, and a write-back
  takes W from both. The refinement test's abstract machine got `fork` with
  file regions (a pending child confirmed, cancelled or orphaned; then
  writes in either, sync, flush either way, eviction, either's end, no
  `MM_PAGER_W`, MM_NONE, deaths `mm` hears of late). It failed on main's
  `mm` at seeds 43 and 139. Two mends:
  - `mm_pg_size` now takes out of `mm`'s records what the kernel refuses to
    unmap for a task that has died but isn't collected yet. Before, the
    pages past the new end stayed cached and were served again when the
    file grew.
  - `mm_clone`, in a tree at its ceiling full of its own clean cache, evicts
    what the child's table runs need before it starts. Before, it refused
    the fork part way.

  Seven unit tests and 14 `mmfk-*` mutations, all caught. On Joist, selftest
  `mmroot-files` (mmroot with `pagerd`, mmclient's `MMC_FFORK`) runs twice
  per boot on 1, 2 and 4 CPUs, emulated, under KVM and on the checking
  kernel. It covers:
  - each task's MAP_SHARED writes seen by the other, MAP_PRIVATE ones by
    neither;
  - the child's msync, the pager's flush, an eviction and a truncation
    under both tasks;
  - a cancelled clone;
  - a child that outlives its parent;
  - 0035's task identity.

  It passes on main's `mm` too: the mended cases don't come up on the real
  kernel there.
- **Runs**: `model check` (411 tests under 6 builds), `mutate` 504 of 504,
  `refine` 10 000 seeds (1 000 under msan and tsan), `kernel test` 69 of
  69, its `mutate` 79 of 79, `glibc/test check`, and `kernel check` on
  joist-dev2 (156 of 156 selftests, builds reproducible): all pass.
- **For items 3-8:** `j_cap_ident` gives `procstub` and glibc a task's or a
  thread's identity. glibc's `SELF_PORT`, which exists because a task
  capability had no identity, can be reconsidered. `grow_tables` at a fault
  doesn't evict the tree's own clean cache, as the clone now does (a
  question for the owner).

The owner accepted, 2026-12-16: the clone's eviction of the tree's own
clean cached pages (rather than refusing the fork), and the same eviction
for a fault's table run (`grow_tables`), to be built with items 3-8.

### Step 6, items 3-8: `fork` in glibc, the child's start, `procstub`'s `wait` and `SIGCHLD`, `kill` between processes (2026-12-16 to 2026-12-19)

Built by one P53 hand-off (p7-fork2), then reviewed; the review's change to
`procstub` is below. No kernel source changed.

- **Item 3, the parent's stop.** Every other thread is suspended, rather
  than Joist's own locks being taken: they have no order among them, and
  the forker needs them. The signal thread goes first, then the fault
  thread, then htl's table. A thread found inside a Joist critical section
  is let run to leave it. The Hurd's fork locks are taken in the Hurd's
  order. Faults of the stop found on 2 and 4 CPUs and mended:
  - the siglock held while a thread inside a section waits for it;
  - a lost wake, and a lock-order inversion with the signal thread: wakes
    are broadcast, and the stop backs off after 100 turns (everyone
    resumed, the locks let go, the stop begun again);
  - a thread ending, unseen once its htl entry is marked dead: threads
    ending are counted, and the stop waits for them.
- **Item 4, the copy and the child's start.** `__jn_fork_plan` says which
  names are copied, `__jn_fork_child` rewrites the child's table (both
  host-tested). The child's thread first grows its capability space, on
  registers alone, then starts at a stub that loads the caller's registers,
  MXCSR, x87 control word and TLS base. IPC buffers live in a kernel region
  of their own, so a stopped thread's message isn't lost to a page the
  clone made read-only. The signal and fault threads are made again; the
  descriptors' cell locks are reset.
- **Item 5, `procstub`**: `proc_child` (before `proc_task2proc`, the Hurd's
  order reversed), `proc_task2pid`, `proc_pid2task` (GRANT only),
  `proc_wait` with WNOHANG and WUNTRACED, its reply held; zombies;
  `SIGCHLD` from a notifier with a 100 ms timeout; `proc_setpgrp` with
  `msg_proc_newids`; EAGAIN for a full table.
- **The review's change:** `proc_task2proc` gave any process's port to
  whoever held the proof `proc_pid2task` gives everyone. Now only to the
  process itself, or once to the parent that forked it (0034's amendment of
  2026-12-19); 3 new mutations, and 2 checks in the `fork` mode.
- **Item 6**: any process may signal any other; SIGKILL is posted to the
  target's message port. Step 5's EPERM went.
- **`mm`**, three changes, each accepted by the owner, with model tests
  and mutations (the second's reuse of a run is `mm.c`'s, tested by the
  fork selftests):
  - a fault's table run evicts the tree's own clean cached pages
    (`fault_tables`; 2026-12-16);
  - a task index's table run is lent again once the kernel has finished the
    last task's destruction (`lend_tables`; 2026-12-19). Before, runs were
    lost and forks refused from about the 270th child on 1 CPU;
  - a clone's region maps grow the child's tables (`krun_flush`;
    2026-12-19).
- **`SELF_PORT` is gone**: an arriving task capability is compared with the
  task's own by identity (0035).
- **Item 7, tests.** glibctest's modes `fork` and `forkfill` (the tree out
  of memory) in `kernel check` on 1, 2 and 4 CPUs; `forkanon` fails and
  isn't in it (MAP_SHARED anonymous memory, below). 19 mutants in
  `tools/phase7/mutants.sh`: 13 directed, all caught; 6 by chance, their
  caught boots of 30: `stdio-locks-off` 24, `fork-siglock-held` 30,
  `fork-turn-wakes-one` 14, `fork-turn-siglock-waited` 14,
  `fork-ending-unseen` 3, `fork-reused-tcb-kept` 0. The last one's line
  stays: it avoids a read of freed memory (accepted).
- **Item 8, forkbench** (KVM, 1 CPU): `fork`, `_exit` and `waitpid` 7.95 ms
  with 1 MiB touched, 7.62 ms with 64 MiB. Linux in a like guest: 106 and
  133 us. GNU Mach: not measured.
- **Runs of the hand-off:** `model mutate` 520 of 520 and the new `mm`
  mutations, `refine` 10 000 seeds, `kernel test` 69 of 69, the host tests
  of glibc, `procstub` and `stubfs` with every mutant caught, libports'
  seeds 21 of 21. glibc's tests: 185 of 223 and 125 of 166 as before, 235
  pass with forks. Its `kernel check` passed every selftest, but the IPC
  gate's null call measured 708 cycles (limit 620) in two runs, 456 alone;
  a stray process held a CPU of the P53 then.
- **Runs of what is committed** (2026-12-19, the stray process stopped):
  `kernel check` exit 0, 165 selftests, the null call 456 cycles; the
  `fork` mode 30 of 30 boots; `forkfill`, signals and stacks 6 of 6 each;
  `model check` 417 tests under 6 builds; `procstub`'s `check`, and its
  mutants 50 of 50.

The owner accepted, 2026-12-19, the differences from the design above, and:

- **to step 7:** the program's pages given to `mm` when it is loaded (the
  fork images do it in glibcroot, `GT_MM_IMAGE`); the defaults too small for
  forks (`JOIST_MAX_BADGE_ACCTS` 64, `MM_CHILD_QUOTA` 32: the fork images
  build with 1024 and 128); a profile of `fork`'s fixed cost;
- **later:** MAP_SHARED anonymous memory across a fork; `WCONTINUED` and
  `CLD_CONTINUED` (EINVAL now; glibc's `tst-wait3`, `tst-wait4` and
  `tst-waitid` time out); a dropped `SIGCHLD` sent again; kernel regions
  copied, not shared, at a clone; IPC buffers past 512 threads; the
  kernel's copy-out taking no fault; header dependencies of Joist's
  `RPC_*.c` files.

Five faults of glibc's own were found, for the owner to report: htl never
calls `_IO_enable_locks`; the Hurd's `fork` can leave a descriptor's cell
locked in the child; `sigwaitinfo` gives only a pending signal's number;
`hurd/fd.h` can't be included by clang outside glibc; `pthread_create` frees
a TCB twice after `__pthread_thread_alloc` fails.

### Step 7: the design of `exec` and `posix_spawn` (2026-12-19, accepted)

Accepted by the owner, 2026-12-19, as written, with decision 0036, 0034's
amendment of the same day, and `#!` scripts left to Phase 8.

What step 7 builds: `execve` and its relatives, and `posix_spawn`, on
Joist (choices 6 and 7), with `execstub`; the three things step 6 left to
it (programs loaded into `mm`'s memory, the defaults too small for forks, a
profile of `fork`). Static programs only: `ld.so` is step 10.

**What the code said first.** Two facts decide the shape:

- *A Joist message carries at most two capabilities* (`JOIST_MSG_CAPS`),
  and `file_exec_paths`, `exec_exec_paths` and `exec_startup_get_info` each
  carry two arrays of rights (the init ports and the descriptor table).
  joistmig makes their stubs return an error today: "not carried yet:
  Phases 7-8".
- *A process on Joist is its process port* (0034): it dies when the port's
  last sender goes. So a process can change its task, if the new one holds
  the port before the old one ends.

**1. The caller fills the new task; the servers never see its ports.**
`execve` and `posix_spawn` work the same way: `mm` makes an empty task N,
the caller puts the new program's capabilities straight into N (`cap_give`,
which a task capability with CONTROL allows), and `file_exec_paths` asks
only for N's *memory* to be built. Its two port arrays travel as numbers,
the slots in N. For `execve`, N then takes the caller's place as the
process's task (item 6).

- *Why not in the caller's own task, as the Hurd does:* nothing on Joist
  empties another task's capability table or memory, and a failure half
  way would leave no program. With a new task the old program is whole
  until one point, and any failure before it is `execve`'s error.
- *What it gains:* `stubfs` and `execstub` hold none of the program's
  descriptors and no control of its task.
- *What it costs:* `_hurd_exec_paths` and the end of `__spawni` are
  Joist's, not the Hurd's. Two tasks exist for a moment, so an `exec` in a
  tree at its limit of tasks or pages fails (EAGAIN or ENOMEM).
- *What it can't do:* a set-user-ID program, whose caller must not control
  it. There is one user until Phase 8, whose exec server must then make the
  task itself and be given the rights some other way.
- *Alternative:* rights pulled by the server from the caller through a
  declared range of slots, as 0032 does for bytes. It keeps the Hurd's
  calls as they are and serves Phase 8's other port arrays too, but it is
  two new kernel calls with their model and CBMC proofs, and each server on
  the way would hold every descriptor. Phase 8 can still add it when its
  servers show what they need.

**2. `cspace_grow` for another task (a kernel change: a new decision,
0036).** A task is born with 128 slots, and only the task itself can add
more. N has no code yet, so a program with more descriptors than fit could
not `exec`. Proposed: `cspace_grow` takes an optional task capability with
CONTROL; the leaf is paid by that task, as if it had asked itself. CONTROL
already allows running any code there, so it gives no new power. `_Fork`'s
grow stub, with its first run of the child's thread and the wait for it,
goes. Model, mutations, CBMC's proof of the operation and the ABI text, as
for 0035.

**3. `mm`: an empty child, built by somebody else.** New requests, with
model tests and mutations first:

- `TASK_NEW`: as `CLONE` with nothing copied: a child in the caller's tree,
  pending (destroyed if its parent ends first or cancels). The reply brings
  its task capability and a **builder**: a capability to `mm` badged for
  this child and generation.
- On a builder only: map a file, map anonymous memory, and `PAGE`, one
  anonymous page whose contents come in the message's IPC buffer. Then
  `BUILT`, with the entry and the stack pointer, after which the builder
  does nothing more. It acts on that child's memory alone, and stops
  working when the child is kept, cancelled or dead.
- `CLONE_DONE` keeps or cancels the child as for a fork, and refuses to
  keep one that isn't built. Keeping returns the entry and stack pointer.
- For the root: a builder for an empty task it has adopted (item 8).

**4. `execstub`** (`user/execstub`): `exec_exec_paths` with the file and the
builder, two capabilities exactly. It keeps nothing between requests.

- Reads the ELF header and program headers (`io_read`) into its own memory
  and checks them by the kernel's validator's rules (`kernel`'s `elf.c`,
  shared, taking the file's size apart from the bytes read): static, sorted,
  no overlap, never writable and executable. Anything else is ENOEXEC: a
  program with an interpreter until step 10, and `#!` scripts (Phase 8).
- Text and read-only data: the file mapped MAP_PRIVATE through the pager
  `io_map` gives, so programs share text through `mm`'s cache. Data the
  same, writable. The page where a segment's file bytes end goes as a
  `PAGE` with its rest zero; what follows is anonymous memory.
- The stack: 8 MiB of anonymous memory, unmapped below; `mm` gives pages
  as they are touched.
- The start-up block on the stack, laid out as `glibcroot` does now
  (arguments, environment, `struct hurd_startup_data`, the arrays in pages
  of their own). So `hurdstartup.c` stays as it is and
  `exec_startup_get_info` isn't served: 0034's list is amended. Arguments
  and environment: 128 KiB at most together, else E2BIG.

**5. `stubfs`'s `file_exec_paths`.** It checks a regular file with an
execute bit (EACCES), opens it for reading for `execstub`, holds the reply,
and lets a second thread make the call: `execstub` reads the file from
`stubfs` itself, so the serving thread must not wait. At most 8 wait
(EAGAIN past it), each at most 10 s. A caller that gives up cancels N, and
the builder with it, so a late `execstub` changes nothing.

joistmig learns these routines' form: several `in` arrays packed into the
one read window, and port arrays marked as names. The generated demux is
fuzzed as the others are.

**6. `execve`** (`sysdeps/joist`, `hurdexec.c`'s copy), in order:

1. The Hurd's own preparation: signals blocked, the ints, the descriptor
   table without its FD_CLOEXEC entries.
2. `TASK_NEW`; leaves grown; each distinct port given to N once, a
   descriptor opened twice naming the same slot.
3. `file_exec_paths`. Any error up to here: cancel, and return it.
4. N's thread and scheduling context made, the context not yet bound: the
   thread can't run.
5. `proc_reassign` with proof of N: `procstub` makes N the process's task.
   It keeps the pid, parent, group, session and children; forgets the
   message port (a `kill` waits for the new one, as for a fork's child),
   and any stop; refuses a process that has marked its exit. **This is the
   point of no return**: past it a failure ends the process, as SIGKILL
   does.
6. Every other thread suspended, the signal thread too, so nothing of the
   old program runs beside the new one; N kept; its context bound; the old
   task destroyed by itself.

If the old task is killed between 5 and 6, N is still pending, `mm`
destroys it, and the parent sees the process end.

In the new program, slots past the start-up ones are ordinary send rights,
each with as many references as the block's arrays name it, not start-up
names that are never deleted: closing the last descriptor must reach the
server (a pipe's end of file). `__jn_init` gets that rule, host-tested.

**7. `posix_spawn`** (`spawni.c`, patched): `TASK_NEW` in place of
`task_create`; then `proc_child`, `proc_task2proc`, `proc_task2pid` with the
proof, in `_Fork`'s order; the Hurd's attributes and file actions as they
are; then item 6's steps 2-4 and the child kept and started.
`proc_mark_exec` is served, for both: a parent's `setpgid` of a child that
has called `exec` is EACCES (POSIX). A failure cancels N, and the zombie is
waited for, as in `_Fork`.

**8. Programs in `mm`'s memory from their start.** In images with
`stubfs`, `glibcroot` starts the test program through `execstub` from
`stubfs`'s archive: an empty task adopted, a builder asked for, the ports
given. `GT_MM_IMAGE` and its stage go. The servers that must run before it
(`mm`, `stubfs`, `procstub`, `execstub`) stay with the loader, and so do
images without a filesystem.

**9. The defaults.** `JOIST_MAX_BADGE_ACCTS` 64 to 1024 (32 bytes each: 32
KiB of the kernel's memory, up from 2), `MM_CHILD_QUOTA` 32 to 128, `mm`'s
own quota where it starts raised to match. The model and CBMC keep their
small sizes. The hand-off measures what the longer table costs where it is
scanned (minting a badge), and reports it before the new size is kept.

**10. `fork`'s 7.9 ms, profiled first.** Time stamps in `_Fork`, the
child's start, `mm`'s clone and `procstub`'s calls, in a build flag of
forkbench's: where the time goes, on 1 CPU and 4. One suspect is the
waiting by turns (`__joist_wait_turn` sleeps 1 ms after its first yields).
Item 2 and a wait that sleeps for nothing may be mended here; anything
larger comes back to the owner with the figures.

**11. Tests.** Host tests: the validator on a header and a size, the
start-up block, `__jn_init`'s inherited names, `procstub`'s table
(`reassign`, `mark_exec`), each with mutations. On Joist a glibctest mode
`exec`, on 1, 2 and 4 CPUs, emulated and under KVM, in `kernel check`:

- `execve` of a second program from `stubfs`: arguments, environment,
  working directory, umask, the same pid and parent, children still
  waitable;
- descriptors: kept with their offsets, FD_CLOEXEC ones closed, `dup`ed
  ones closed only with the last, 200 open at once;
- signals: the mask and the ignored kept, handlers reset, a pending one
  delivered; a `kill` sent during an `exec`;
- `exec` with other threads busy at `malloc`, stdio and RPCs: none is seen
  again; 200 `exec`s in a chain, then 500 children that each `exec`, with
  `mm`'s and the kernel's counts level after;
- failures, each leaving the caller whole: no file, no execute bit, a
  directory, a damaged ELF of each kind, E2BIG, `mm` out of tasks and out of
  pages, `execstub` killed during a request;
- the caller killed during an `exec`, before and after the point of no
  return: the parent's `wait` ends;
- a builder used after `BUILT`, after a cancel, and for another task:
  refused;
- `posix_spawn` and `posix_spawnp`: every file action, `SETSID`,
  `SETPGROUP`, the mask and defaults, `PATH`, its errors in the parent;
- `execvp`, `fexecve`, and `fork` then `exec`.

glibc's own `posix/` tests for `exec` and `spawn`, against their figures
before.

**12. Measured:** `posix_spawn`, and `fork` then `exec`, each with `_exit`
and `waitpid`, on Joist and on Linux in a like guest; `fork` again, after
items 2 and 10.

**Not in this step:** `#!` scripts, dynamic programs (step 10),
set-user-ID programs, an `alarm` kept across `exec` (the timer is a thread
of the old program, as on the Hurd), ETXTBSY.

**The build, two hand-offs.** First the kernel and `mm` (items 2, 3 and 9)
with `fork`'s profile (10) and `_Fork` on the new call. Then the rest, on
its commit.

**Decided by the owner (2026-12-19):**

- item 1: the caller fills the new task, rather than a kernel call to carry
  arrays of rights, with 0034 amended to say so and to drop
  `exec_startup_get_info`;
- item 2: `cspace_grow` for another task, as decision 0036;
- `#!` scripts left to Phase 8.

Ranks: Reliability (the old program whole until one point; servers that
hold no more than they need) over Reuse (two of glibc's files copied);
POSIX; Performance (`posix_spawn` copies nothing).

### Step 7, items 2, 3, 9 and 10: `cspace_grow` for another task, `mm`'s empty child and its builder, the larger defaults, and `fork` profiled (2026-12-19)

Built by one P53 hand-off (p7-exec1). The kernel changed only as decision
0036 says, and in one size.

- **Item 2, `cspace_grow` for another task (0036), model first.** The
  core's `joist_cspace_grow_task` takes a slot; its capability is checked as
  `cap_give`'s is (a task, CONTROL, not dead or dying), and from there on the
  call is that task's: its table, its quota. In the system call the second
  argument is the task's slot **plus one**, so 0 goes on meaning "my own
  table"; a value past the table is `E_RANGE`, never "none". Five unit
  tests, the property and the model-comparison executors, six mutations, a
  host test of the encoding with four more, the ABI fuzzer. CBMC, the one
  operation: 0 of 13 232 checks failed, 618 s, 6.4 GB. The TLA+
  specification says nothing of leaves and is unchanged.
- **`_Fork` on it.** The grow stub, the wait for it and the child's extra
  stop are gone: the parent grows the child's leaves, makes its thread at
  the resume stub with its registers set, and binds its context last.
- **Item 3, `mm`.** `MM_REQ_TASK_NEW`, and on a builder `MM_REQ_MAP_FILE`,
  `MM_REQ_MAP_ANON`, `MM_REQ_PAGE` and `MM_REQ_BUILT`;
  `MM_REQ_CLONE_DONE` refuses to keep an unbuilt child and returns the
  entry and stack pointer of a built one; for the root `MM_REQ_BUILDER` and
  `MM_REQ_BUILDER_DONE`, for a task it adopted empty. The state (a child's
  parent, its build, each index's generation) moved from `mm.c` into
  `mmlib`, where the model's tests reach it.
  - A builder's badge has a range of its own (kind 2 in the top byte), the
    task's index and that index's generation. It is good only while the
    build is open: `BUILT`, keep, cancel, or the end of the child or of its
    parent close it for good.
  - A holder can make four requests, each acting on the badge's task alone;
    every other one, a fault's message included, is `MM_E_RANGE`, and on a
    builder no longer good everything is `MM_E_STATE`.
  - `PAGE` without all 512 words, or whose words the kernel couldn't read,
    is `MM_E_RANGE`. A sender with no IPC buffer registered fails at its own
    call (`E_RANGE` from the kernel); nothing is sent.
  - `BUILT` is refused while a file mapping still waits for its pager. If
    the child is cancelled meanwhile, the waiting call is answered
    `MM_E_STATE` and the late answer maps nothing.
- **Item 9.** `JOIST_MAX_BADGE_ACCTS` 1024 in the kernel's `KSIZES` (the
  model and CBMC keep theirs); `MM_CHILD_QUOTA` 128, and the root's donation
  to `mm` with it. The kernel's data grows by 38 656 bytes; its page-table
  pool doesn't change. Minting a new badge and deleting it: 680 cycles with
  64 entries (944 nearly full), 1 538 with 1024 and the table empty, 3 854
  half full, 5 892 nearly full (2.3 us).
- **Item 10, `fork` profiled** (stamps in glibc, `mm` and `procstub` behind
  `JOIST_FORK_TIMING`, off by default). Step 6's 7.9 ms was an empty
  parent's at both sizes: the compiler had dropped forkbench's `memset`
  (mended). Medians over 10 boots, KVM, in us, after items 2 and 3:

  | | 1 MiB, 1 CPU | 1 MiB, 4 CPUs | 64 MiB, 1 CPU | 64 MiB, 4 CPUs |
  | --- | ---: | ---: | ---: | ---: |
  | the parent: its threads stopped, the names to copy chosen | 21 | 40 | 22 | 26 |
  | `mm`: the memory copied (its regions, the maps) | 1280 | 1434 | 2040 | 2277 |
  | `mm`: the rest of `CLONE` (a record, the task, tables) | 178 | 153 | 188 | 157 |
  | the child's leaves, its thread, the capabilities, the threads resumed | 15 | 40 | 15 | 40 |
  | `procstub` prints "forked" | 1581 | 1660 | 1600 | 1696 |
  | `procstub`'s calls otherwise, `CLONE_DONE` | 36 | 82 | 38 | 85 |
  | the child's start: names, its thread's objects, hooks | 171 | 225 | 176 | 238 |
  | the child's signal and fault threads | 100 | 490 | 938 | 1389 |
  | its message port, pids, return, `_exit` | 12 | 63 | 15 | 56 |
  | `procstub` prints "marked its exit" | 2177 | 2274 | 2223 | 2319 |
  | the task destroyed, until `procstub` hears of it | 126 | 238 | 133 | 272 |
  | `procstub` prints "gone" | 1666 | 1713 | 1683 | 1758 |
  | its message taken, `waitpid` answered | 104 | 119 | 105 | 129 |
  | not explained (the medians' difference) | -94 | -3 | 12 | -7 |
  | **whole** | 7374 | 8526 | 9188 | 10435 |

  - **The three lines `procstub` writes to the serial console are 5.4 ms of
    it** (74% for the small parent, 60% for the large one), a byte at a time
    with everybody waiting.
  - Most of `mm`'s clone for a small parent is one loop: `run_take`, which takes a
    kernel region's pages, walks the whole free list of `mm`'s pool each
    time.
  - Measured with both removed, in scratch copies: **0.96 ms** and 1.88 (1
    MiB), 2.90 and 3.80 (64 MiB). Neither is built: questions to the owner.
  - `__joist_wait_turn` never slept in a fork, before or after; there was
    no wait to mend.
- **Where the build differs from the design.** `PAGE` may also fill a page
  of an anonymous region that is there (same permissions, no page yet), so a
  stack's start-up block goes into the stack's one region. `BUILT` checks
  its values: an entry in executable memory, a stack pointer in (or at the
  end of) writable memory. The root's build ends with a request of its own,
  `MM_REQ_BUILDER_DONE`, since its task isn't anybody's child; cancelled, the
  task is the root's to destroy, and a task has one builder in its life.
- **Images that had to follow**: `pagertr`'s `ROOT_BUDGET` 5632 (4096 before:
  `mm`'s share of it grew by 16 * 96, and `kernel check` failed on it until then);
  `selftest.sh`'s `big` sizes and the two
  kernels `glibc-tests-run.sh` builds (1024 accounts); `mmroot`'s memory 16
  MiB (it keeps every image it loads); `mmclient`'s quota test, which now
  grows leaves to spend 128.
- **Verified** (2026-12-20): `kernel check` exit 0, 165 selftests, the IPC bench in its gate;
  the model's check, refinement (10 000 seeds) and 557 mutations; the
  kernel's 83, `glibc/test`'s 62 and `procstub`'s 50; `_Fork.c`'s ten mutants;
  `fork` 30 of 30, `forkfill`, `signals` and `stacks` 6 of 6 each; libports 7 of 7 on 1, 2
  and 4 CPUs; glibc's signal, posix, rt and htl tests 185 and 235 as before.

- **The owner's answers (2026-12-21)** to the hand-off's four questions:
  `procstub`'s "forked" and "gone" lines go, and "marked its exit" stays
  only for the programs the root starts (the second hand-off); `mm`'s
  `run_take` stops at the last page it takes, with a model test, a mutation
  and the refinement run (the second hand-off); a hash for the badge
  accounts waits for Phase 8, when its servers fill the table; `smp4-sched`'s
  chance failures (about 3% of boots, on main too) are looked into later,
  its bounds untouched.

### Step 7, items 1, 4-8, 11 and 12, and the fixes after review: joistmig's port arrays, `execstub`, `file_exec_paths`, `execve`, `posix_spawn`, the start through `execstub`; a tree's last pages kept for its files (0028's amendment), stubfs's limits tested, the console passed on (2026-12-21 to 2026-12-24)

Built as designed but for the points p7-exec2's findings list under "Where the build
differs", of which the review closed four (below). `kernel check` exit 0.

- **Item 1, joistmig.** The two port arrays of `file_exec_paths` and
  `exec_exec_paths` travel as numbers, by a table of routine and parameter
  names; every other array of rights is refused as before. `tools/mig-test`:
  round trip (77 000 calls), a directed test with 70 000 bytes of arguments
  and 3 000 descriptors, four demuxers fuzzed, 3 new mutations.
- **Item 4, `execstub`** (`user/execstub/`). `exec_exec_paths` with the file
  and the builder: the head checked by the kernel's validator (now
  `elf_validate_part`, the file's size apart from the bytes read;
  `elf_validate` is it with the two equal; the file shared with the kernel,
  accepted by the owner), the file mapped through its pager, the page where
  a segment's bytes end as a `PAGE`, anonymous memory after, a stack of 8
  MiB, the start-up block as `hurdstartup.c` reads it. It keeps nothing
  between requests. Host test with 52 mutations.
- **Item 5, stubfs.** `file_exec_paths`: a regular file with an execute bit
  (EACCES), opened for reading for `execstub`, the reply held; one thread
  makes the calls to `execstub`, 10 s each at most, 8 waiting at most
  (EAGAIN past them). **The limits are tested** (the review): the selftest
  `execlimits` with an `execstub` built to answer late or never
  (`EXECSTUB_TEST_DELAYS`, in that build alone): a ninth exec refused at
  once, a late answer ETIMEDOUT after 10 s with the caller whole, the
  eighth of 8 unanswered after 80 s, every place free again; six mutants.
- **Item 6, `execve`.** `_hurd_exec_paths` on Joist: the new task from `mm`,
  its capabilities given by the caller, the names it will hold told as
  numbers; `proc_reassign` is the point of no return (the task changed, the
  message port and any stop forgotten; a process that marked its exit is
  refused), `proc_mark_exec` and `setpgid`'s EACCES after it. The signal
  thread is held from before the signal state is read until the exec has
  failed or the task is gone. The new program counts the names it inherits
  as send rights (`__jn_inherit`, called by `hurdstartup.c`). `procstub`
  keeps what it must tell a process while that process has no message port.
- **Item 7, `posix_spawn`.** Joist's `spawni.c`, the Hurd's with three faults
  of its mended in the copy (told to the owner, not upstream).
  `POSIX_SPAWN_SETSID` is refused (tested): `procstub` has no `proc_setsid`;
  left to Phase 8's `proc`.
- **Item 8, the start.** In images with stubfs glibcroot starts the program
  from the archive's `/bin/program` through `execstub`; `GT_MM_IMAGE` and
  its stage are gone. **The root gives the test programs their console with
  GRANT** (the review), so it is passed on: a fork's child writes to its
  standard output, a program made by `exec` has descriptors 0 to 2.
- **The owner's answers.** (a) `procstub` prints no "forked" and no "gone";
  "marked its exit" only for a program the root started. (b) `mm`'s
  `run_take` stops at the last page it takes: a model test and two
  mutations.
- **A program at its page ceiling (the review; 0028's amendment of
  2026-12-23).** A program's text is `mm`'s cache of its file since item 4,
  and at the ceiling those pages gave way first: the threads that would
  deliver SIGBUS faulted on their own code and the program hung (`sigoom`
  failed). Now the last pages of a tree's ceiling (`MM_FILE_RESERVE`, 64;
  a quarter of the ceiling at most) are for cached pages of files alone:
  an anonymous page however made (a fault, a copy on write, `REGION_GROW`,
  SHARE, a builder's `PAGE`) and a run of page tables are refused where
  they would leave fewer below the ceiling; a file's page may use them, the
  tree's other clean cached pages giving way first. A fault makes room for
  the kind of page it will charge, none if it charges nothing, and again
  when it is served after waiting. Model first: 8 unit tests, the
  refinement test's abstract machine with the reserve, 23 mutations.
  Measured: SIGBUS at its default action took 29 of the 64 pages (25 of
  code, 4 of read-only data). The `exec` mode has "`mm` out of pages":
  ENOMEM, the caller whole.
- **Item 11, tests.** glibctest's `exec` mode (every relative of `execve`,
  each failure before the point of no return leaving the caller whole,
  `mm` out of pages among them, signals at 22 moments of an exec,
  descriptors and close-on-exec, 700 execs with the kernel's and `mm`'s
  counts level, **`mm`'s free pages to the page** (the review: the page
  that was not back was a page of the program's own file read at its first
  touch; the test reads the whole file in first), then 1300 chained execs
  and 1100 children for the badge accounts, `mm` out of tasks, `execstub`
  killed) in `kernel check` on 1, 2 and 4 CPUs, emulated and under KVM;
  `execlimits` under KVM on 1 CPU (the other three, emulated on 1 CPU and
  under KVM on 2 and 4, with `SELFTEST_LONG=1`: the owner, to keep
  `kernel check` 6 minutes shorter). The model's
  `names_inherited` tests and 15 mutations; the kernel's ELF tests and 3;
  18 mutants in `tools/phase7/mutants.sh` for the step.
- **glibc, found by the way (the review).** `setitimer`'s "no alarm after it
  has returned" did not hold for a thread that was in a page fault as the
  alarm came (the signal is left for it, and the timer thread took its
  answer for the delivery). The timer thread now waits until a left alarm
  is gone (`hurdsig.c`, `setitimer.c`); a test with the thread in page
  faults, which failed before on 2 and 4 CPUs, and two mutants.
- **Item 12, measured** (KVM, 1 CPU, medians of 10 boots, the P53 quiet,
  2026-12-23): `posix_spawn`, `_exit` and `waitpid` **1.80 ms**; `fork`,
  `exec`, `_exit` and `waitpid` **2.82 ms**; `fork`, `_exit` and `waitpid`
  **0.97 ms** with 1 MiB touched and **2.90 ms** with 64 MiB (7.21 and 8.96
  on main the same hour). Linux in joist-dev2 (one level of KVM less): 193,
  228, 75 and 101 us. GNU Mach: not measured. filesbench: `munmap` and
  "mmap again" 4% and 8% above main's since item 4 (cause not shown); a
  first touch of a page `mm` has moves by 20% with where the compiler puts
  `cache_find`'s loop, which walks the pool.
- **The owner's answers to the review's questions (2026-12-24).** The
  three readings of the amendment kept: a run of page tables keeps out of
  the reserve; a fault makes room only for the kind of page it charges;
  a fault that waited makes its room again when served. 64 kept; a handler
  and a dynamic program measured at step 10. `mm`'s diagnostics taken out.
  The unit tests' helper loops bounded (`drain`, `s_drain`: a failed check
  after a million rounds; with `MM_FRESH` ignored a fault at the ceiling
  livelocks, a mutant's fault, now caught). `setitimer`'s mend taken; its
  cost recorded: `setitimer` now waits while another thread's page fault
  that an alarm was left for is unserved (a stuck pager), to be revisited
  in Phase 9. An index (file, page) to cached page in place of
  `cache_find`'s walk, at a later step. `malloc/tst-trim1`,
  `tst-trim1-threaded-main` and `signal/tst-minsigstksz-5` die of SIGBUS at
  their ceiling of 64 MiB, which is right.
- **Left open:** on 2 and 4 CPUs the `exec` mode sometimes stalls for a
  minute at "the caller killed after the point of no return" and, rarely,
  hangs (2 boots of the 60 in two runs of 30 from the final programs; 1 of
  20 with p7-exec2's programs in its tree). **Found since by the kernel's
  trace (hand-off p7-trace, 2026-12-24); not the kernel:** the exec's pending
  new task holds the process port's last sender, and only `mm` destroys
  it; `mm` hears of the old task's death only at its next message from
  anyone (0023's amendment of 2026-10-28), so every such exec waits for an
  unrelated fault or Call: up to a second in the test, and a minute when
  the watchdog thread has just made its last fault. A fix in `mm` (its
  endpoint's no-senders bound to its watcher's notification) waits for an
  amendment of 0023; the hangs are still being hunted. `POSIX_SPAWN_SETSID` and a
  direct check of badge accounts (Phase 8). A handler's first write to a
  new page at the ceiling is still refused (the reserve is for files'
  pages). `fork-reused-tcb-kept` is still not caught.
- **Verified** (2026-12-23 and 24): `kernel check` **exit 0**: 175 selftests, the
  IPC bench in its gate (444, 1920, 1440 cycles); after the owner's edits
  again **exit 0**, 172 selftests (three `execlimits` now with
  `SELFTEST_LONG`), the four `execlimits` boots ok with it, and the model's
  check exit 0; the model's check (446
  tests in six builds), refinement (10 000 seeds) and 595
  mutations; `kernel test` 71 of 71; `glibc/test`'s 62, `procstub`'s 92,
  stubfs's 38 and `execstub`'s 52 mutations; every mutant of `mutants.sh`
  that touches a file the review changed (16), and by chance in 30 boots
  `fork-turn-wakes-one` 22, `sig-state-for-ending` 7,
  `sig-queued-poll-marked` 16; `exec` 30 of 30 (28 of 30 in the run
  before: the two hangs above), `fork` 30 of 30, `forkfill`, `signals` and
  `stacks` 6 of 6 each; glibc's signal, posix, rt and htl tests 185 and 240
  (236 before: four passes by the console, one hang at the ceiling now a
  SIGBUS), io, dirent and stdio-common 125 and 166 as before. p7-exec2's
  runs of what the review did not touch stand (mig-test's 39 mutations,
  the ELF mutations, libports 7 of 7, `mutants.sh` 66 of 67).

### Step 7, the fixes after p7-trace: `mm` collects when a task dies (0023's amendment of 2026-12-25), glibc's global signal state's lock, the kernel's trace kept (2026-12-24 to 2026-12-25)

Hand-offs p7-trace (2026-12-24) and p7-exec4 (2026-12-25), on the entry
above. No decision changed but 0023's amendment, accepted by the owner
before it was built; no ABI change; the kernel changed by its trace points
alone.

- **The stall and the hang of the `exec` mode, traced (p7-trace,
  2026-12-24): neither was the kernel's.** The kernel has a trace for such
  questions, kept in the tree under `#ifdef RUN_TRACE` (a ring of records
  per CPU at the scheduler's, IPC's, the notifications' and the
  destructions' points, a detector that prints the ring and the kernel's
  state when no thread has run for `RUN_TRACE_STALL` seconds or when a
  chosen line is written; `tools/phase6/trace-events.py` and
  `trace-stacks.py` read it). A build without `RUN_TRACE` is the same
  image byte for byte. (1) The minute's stall at "the caller killed after
  the point of no return": the exec's new task, made by `mm` and never
  started, held the last sender of the process port, and `mm`, passive,
  collected a dead task's children only at its next message; with a second
  CPU the test's watchdog could have taken its one page fault before the
  death, and then nothing reached `mm` until its 60 s line. (2) The hang at
  "a kill during an exec": glibc's, below.
- **`mm` collects when a task dies (decision 0023's amendment of
  2026-12-25).** At `MM_REQ_INIT` `mm` binds its own endpoint's no-senders
  to its dead-name notification with bit 63 (`SERVERS` is 63 now); the
  watcher thread of 0033 brings it as `MM_REQ_DEATHS`, and `mm` collects
  before that message as before any. The watcher's context has its whole
  period at `MM_FALLBACK_PRIO`. The root binds nothing (`user/lib/mmhost.h`).
  **If the binding fails `MM_REQ_INIT` fails (`MM_E_KERNEL`) and `mm` never
  becomes ready**: it does not run without it. Nothing of the protocol
  changed. Tests: `mmroot-gone` (a pending task goes with its maker with
  no message to `mm`: 39 us to 3.1 ms after the death; without the binding
  the root's wait reaches its 2 s limit) on 1, 2, 4 CPUs, emulated and
  KVM; `mmroot-killloop` (a tree at priority 100 that clones and kills
  without pause beside two trees at 50: the one that computes keeps 72 to
  114 percent of its progress, bound 50; the one that asks `mm` 20 to 69
  percent beside the loop at 2 ms in 10, bound 10, and on 4 CPUs beside
  the loop with its whole period 18 to 20 percent emulated and 4 to 5
  under KVM, bound 2: `mm` is one thread and the loop is above it); the
  `exec` mode's boots emulated on 4 CPUs are no longer with the tree's `mm`
  than with the base's (51452 against 51802 ticks, the same programs). Three
  mutations and one refusal in `tools/phase7/mm-mutants.sh`, each caught
  (the watcher at a helper's budget by boot lengths: 19 percent
  longer).
- **glibc: the global signal state's lock left held (p7-trace's second
  finding; mended 2026-12-25).** `_hurd_sigstate_lock` and `_unlock`
  choose the global state's lock by the state's "receiver of the
  process's signals" mark; the new fault thread and the new itimer thread
  cleared their marks after their states were listed, and a signal to the
  process in that third of a millisecond took the global lock by the mark
  and left it by its absence: every later lock of it waited for ever (a
  `kill` during an exec never returned, 3 boots in 70). Now a state's mark
  is set before the state is listed and never changed after (`hurdsig.c`'s
  `thread_sigstate`, Joist's own `pt-sigstate-init.c`, the maker saying
  which threads are glibc's own); the fork child's clearing went the same
  way. A test build (`JOIST_SIG_TEST_PAUSE`) makes the two threads meet
  inside the pair: the glibc before the mend hangs in 8 boots of 8 (`exec`
  and `signals` modes), the mended one passes 8 of 8; two mutants, each
  caught 4 of 4. 400 plain boots of the `exec` mode on 2 and 4 CPUs: no
  hang, no stall.
- **Two loose ends closed.** The kernel's `joist_destruction_pending` reads
  `npending` and `frames_dying` but not `regions_dying`: it cannot matter,
  since a region has at most 32 tables and the kernel's preemption point is
  32 steps; two model tests, a `_Static_assert` and a mutation
  (`region-end-count-not-its-own`) fail if that bound is broken. The `exec`
  mode's "second more" in one boot of seven is the test program's own
  watchdog (below).
- **The owner's answers (2026-12-25).** (1) The fork bench's 14 percent is
  accepted with the amendment: where the collection is paid, not more
  work. (2) The test switch `JOIST_SIG_TEST_PAUSE` with its half in
  `hurdsig.c` is accepted. (3) The kill loop's bounds say "not starved" and
  no more; the order in which `mm` serves its callers is for a later
  decision. (4) The `exec` mode's watchdog is to be mended (not joined, or
  its sleep in pieces) with step 8's work. (5) The emulated boot's 4.7
  percent is noted, not hunted. (6) Every thread's mark set before it is
  listed (Joist's own `pt-sigstate-init.c`) is accepted. (7) A refused
  `MM_REQ_INIT` is enough for now; `mm` saying so on the console too comes
  with step 8. (8) `tools/phase7/mm-mutants.sh` stays its own script and
  joins Phase 7's exit run. (9) `sig-state-for-ending`'s 4 of 30 is chance.
  (10) The hang of p7-exec2's own programs at "killed during an exec" is the
  same wait, which the amendment removes.
- **Item 12, measured** (KVM, 1 CPU, medians of 10 boots, the P53 quiet,
  2026-12-25): `posix_spawn`, `_exit` and `waitpid` **1.87 ms**; `fork`,
  `exec`, `_exit` and `waitpid` **2.84 ms**; `fork`, `_exit` and `waitpid`
  **1.11 ms** with 1 MiB touched and **3.14 ms** with 64 MiB (on
  2026-12-23: 1.80, 2.82, 0.97 and 2.90; the base the same hour 1.80,
  2.84, 0.99, 2.89). The fork's 14 percent are the amendment, and no more
  work: the dead child is collected before `waitpid` returns (the watcher
  at priority 200), where before the parent's next message to `mm` paid
  for it after the bench had read its clock; from one child's death to
  the next both take 1.17 to 1.18 ms. Linux in joist-dev2 (one level of KVM less,
  2026-12-23): 193, 228, 75 and 101 us. GNU Mach: not measured. filesbench: as on
  2026-12-23 (`munmap` and "mmap again" 4% and 8% above main's since item
  4, cause not shown; a first touch of a page `mm` has moves by 20% with
  where the compiler puts `cache_find`'s loop).
- **Left open:** `POSIX_SPAWN_SETSID` and a direct check of badge accounts
  (Phase 8). A handler's first write to a new page at the ceiling is still
  refused (the reserve is for files' pages). `fork-reused-tcb-kept` is
  still not caught. The `exec` mode's end waits up to a second for its own
  watchdog thread (the "second more" in one boot of seven: the test
  program's, described, not changed). The emulated `exec` boot is 4.7 percent longer with the
  mended glibc's programs than with the ones before (not under KVM): not
  explained.
- **Verified** (2026-12-25): `kernel check` **exit 0**: 185
  selftests, the IPC bench in its gate (444, 1920, 1440 cycles); the model's check
  (448 tests in six builds), refinement (10 000 seeds) and 596
  mutations; `kernel test` 71 of 71; `glibc/test`'s 62, `procstub`'s 92,
  stubfs's 38 and `execstub`'s 52 mutations; the twelve mutants of
  `mutants.sh` that touch a file this hand-off changed (11 caught in every
  boot, `sig-state-for-ending` by chance in 4 of 30); `exec` 30 of 30 with
  no stall, `fork` 30 of 30, `forkfill`, `signals` and `stacks` 6 of 6
  each; glibc's signal, posix, rt and htl tests 185 and 240, io, dirent and
  stdio-common 125 and 166, malloc 80 and 88, no test differing from
  2026-12-23's but one that ends two ways by chance. p7-exec2's runs of
  what neither the review nor this hand-off touched stand (mig-test's 39

### Step 8: the design of the client-recovery skeleton (2026-12-26, accepted)

What the plan asks (choice 9): the module in `sysdeps/joist`, a record per
description, the classification table, and a reconnect entry point that
returns the POSIX error until Phase 9; every descriptor glibc opens gets its
record from the first. `docs/client-recovery.md` (accepted 2026-10-01) has
the rules; this step builds their client half and nothing that restarts.

**1. The module: `glibc/sysdeps/joist/joist-recover.{c,h}`.** It owns the
records, the table and the entry point (client-recovery §7: one module, not
scattered). glibc's own files call it from four places only: where a
description is made (`open`, `openat`, `dup`/`dup2`/`fcntl(F_DUPFD)`, the
cwd and root at start), where one goes (`close`, the last reference), where
the offset changes (the `io_read`, `io_write`, `io_seek` replies), and
where an RPC on a descriptor finds its server gone (below, 5).

**2. The record, one per description.** Within a process a description is
one port name (one name per port, step 4 part 2; `dup` takes another
reference on the same name), so the table is keyed by that name and
reference-counted by the descriptors that share it. Fields, as §2 and §4.1
list them:
- the reconnect key: the path from the process's root, made at open from
  the directory's own record and the name looked up (so `openat` and a
  relative path work), and the file's `st_ino` and `st_gen` (§3.1);
- the open flags, and the open modes last set (`io_set_all_openmodes`);
- the offset last reported (3);
- the auth state: the identity it was opened under. Empty until Phase 8
  brings `auth`; the field is there so nothing moves later;
- the class (§3): recoverable for regular files and directories,
  unrecoverable for a file unlinked while open (`O_TMPFILE`, `tmpfile`),
  best-effort and unrecoverable for the kinds Phase 8-10 bring (pipes,
  sockets), each with its POSIX error.
Bounded: one record per descriptor at most, in a table glibc allocates
with the descriptor table; a path longer than `PATH_MAX`, or an open that
can't get its record, gives the description the class unrecoverable,
never a failed `open`. `st_gen` costs one `io_stat` per open: measured
(open, then `close`, against the base); if it costs more than 10 percent
the question comes back before Phase 8.

**3. The offset: the decided protocol change (§4.1), now.** `io_read`,
`io_write` and `io_seek` replies carry the resulting offset (a change to
the Hurd's `io.defs`, kept as a patch beside glibc's, as §4.1 decided).
Every implementer on Joist today is ours: `stubfs` and `pagertr` (its
`trivfs_S_io_read`); Phase 8's ext2fs gets it as it is ported. Done now
because there are two implementers, not forty. **The
other way**, for the owner: no protocol change; the record counts the
bytes each call moved from the last `io_seek` reply. Exact for a
description one process uses and not `O_APPEND`, wrong for an append
(where the server puts the bytes) and for a description shared after
`fork`. That would amend §4.1; I don't recommend it.

**4. `fork` and `exec`.** `fork`: the child's memory is a copy, so its
records are a copy; each process keeps its own "last reported" offset.
The race of §4 item 2 (two processes reconnecting one description, the
loser adopting the winner's result) needs something both can see, which
is the restarted server or DS: Phase 9, written down here so it is not
lost. `exec`: the new program gets the descriptors' ports, not glibc's
memory. **Proposed: no records through `exec` in this step.** An inherited
description starts with a record that says so (its class unrecoverable,
"inherited across exec", its `st_ino`/`st_gen` from one `io_stat` at the
start). Phase 8 replaces `execstub` with the Hurd's exec server, and that
is where the records should travel (in the exec request beside the
descriptor table): designing the carrying now for `execstub` would be
done twice. §4 item 3 already makes some inherited descriptions
unrecoverable; this makes all of them so until Phase 8.

**5. The entry point.** Upstream glibc, when an RPC on a descriptor
finds its server gone (`MACH_SEND_INVALID_DEST`, `MIG_SERVER_DIED`),
raises `SIGLOST` (`_hurd_fd_error`: its default action ends the process)
and returns the Mach error. Joist's copy calls `__joist_recover (record,
err)` instead, which until Phase 9 returns the class's POSIX error: `EIO`
for recoverable and best-effort (no restarter yet; §6's "never fake
transparency"), `ESTALE` and `ECONNRESET` where §3 says so; **no
`SIGLOST`** (client-recovery §6: the application sees a POSIX error;
POSIX ranks above the Hurd's own signal, and a process killed for its
file server's death could not be recovered in Phase 9 at all). One place, so
Phase 9 replaces its body and nothing else. It is the reconnect's state
machine's start: bounded, interruptible (§6), and it holds no lock across
an RPC. The cwd and root ports go the same way (§3).

**6. The classification table: `glibc/sysdeps/joist/rpc-class.def`.** One
line per routine of every `.defs` file glibc's Joist build compiles: the
routine, its class (idempotent, conditional with its condition,
non-idempotent, n/a), as `docs/rpc-idempotency.md` has them. **Unclassified
is a build error** (§5): a script run by glibc's Joist build lists the
routines `joistmig` generated and fails on any not in the table, or in
the table and not generated. `docs/rpc-idempotency.md` is checked
against it by the same script. `__joist_recover` reads the class of the
call that failed (lost reply on a non-idempotent call: `EIO`, §5).

**7. With it, the two things deferred to step 8** (the owner, 2026-12-25):
the `exec` mode's watchdog not joined (or its sleep in pieces of 10 ms),
and `mm` saying on the console why it refused `MM_REQ_INIT`.

**Tests.** Host tests (`glibc/test`): the table's life (open, `dup`,
`close`, `fork`'s copy, the last reference), paths made from `openat`,
the bounds (`PATH_MAX`, the table full: unrecoverable, never a failed
open), the offset from each reply, the entry point's error for each class
and for a lost reply by class; mutations of each. The build check: a
routine removed from `rpc-class.def` fails the build, shown. On Joist: a
selftest (`recover` mode of glibctest, with `stubfs`) that reads and seeks
a file, checks its record (path, `st_gen`, offset, class), then has the
root kill `stubfs`: `read` returns `EIO`, not `EIEIO`, the cwd the same,
on 1, 2 and 4 CPUs, KVM and emulated; the offset reported by `stubfs` and
`pagertr` checked against `lseek`. glibc's test
sets against step 7's figures, every difference explained. Measured: open
and close, read and write of 4 KiB, against step 7's base.

**Not in this step:** restarting anything (Phase 9), DS, the race between
processes (Phase 9), records through `exec` (Phase 8, proposed above),
record locks (unrecoverable by §3; nothing to record), `mmap`ped files
(settled by 0033: `SIGBUS` when the pager dies).

**Accepted by the owner (2026-12-26), with each recommendation:** the
`io.defs` change now; no records through `exec` until Phase 8; `st_gen`
by one `io_stat` per open, with the 10 percent line; `EIO` and no
`SIGLOST` for a dead file server.

**The questions as they were put:** (1) the offset: the decided `io.defs` change
now (recommended), or counting on the client (an amendment of §4.1)?
(2) records through `exec`: deferred to Phase 8's exec server
(recommended), or carried now through `execstub`? (3) `st_gen` by one
`io_stat` per open, measured, with the 10 percent line? (4) a dead file
server: `EIO` and no `SIGLOST` (recommended), or the Hurd's `SIGLOST`
kept?

(Written here; the plan in the tree is not edited.)

### Step 8: the client-recovery skeleton (2026-12-26)

Hand-off p7-recover, on the design above. No kernel change, no decision
changed, no ABI change; one protocol change, the one the design decided:
the replies of `io_read` and `io_write`.

- **The offset is in the replies.** `io_read` and `io_write` end with
  `out new_offset: loff_t`, the description's file pointer as the call
  left it (`io_seek` answered with it already). The Hurd's `io.defs` and
  `io_reply.defs` are patched by the scripts that unpack its headers
  (`tools/phase5/hurd-patches/`, `patches-apply.sh`: each patch once,
  never by hand), its `libtrivfs` and `hello` by `hurd-libs.sh`. Every
  implementer on Joist reports it (`stubfs`, `pagertr`, which got a file
  pointer per open to report, `libtrivfs`, the root's console) and each
  is shown against `lseek` by a test.
- **A record for each open file description**
  (`glibc/sysdeps/joist/joist-recover.{c,h}`), keyed by its port name and
  counted by the descriptors that share it: the path from the process's
  root, built at the open from the directory's own record and the name as
  given (`open`, `openat`, relative names; nothing resolved); the flags
  and the open modes last set; the offset last reported; `st_ino` and
  `st_gen` by one `io_stat` at the open; an empty slot for the identity
  it was opened under; its class with the reason. Bounded as the design
  says: a path past `PATH_MAX`, or no room for the record, makes the
  description unrecoverable, never a failed `open`. `fork`'s child has
  the parent's table; a descriptor inherited across `exec` is recorded as
  such (unrecoverable, its identity asked once at the start). The module
  starts from a constructor: glibc's start-up hooks run before a static
  program's IFUNCs are resolved.
- **The entry point**, `__joist_recover (record, err)`, reached from
  `_hurd_fd_error` and `_hurd_ports_use` when an RPC finds its server
  gone (`MACH_SEND_INVALID_DEST`: not sent; `MIG_SERVER_DIED`: sent, the
  reply lost; the MIG runtime notes the routine's id). Until something
  restarts (Phase 9) it marks the record gone and returns the class's
  POSIX error: `EIO`, and no `SIGLOST`; a lost reply of a non-idempotent
  call is `EIO` whatever the class. It makes no RPC and holds its lock
  across none.
- **`rpc-class.def`**: one line for each of the 553 routines MIG
  generates a stub for in glibc's Joist build, classed as
  `docs/rpc-idempotency.md` says (62 from the document, 491 classed in
  this step, listed in the hand-off's findings for the owner to check).
  glibc's build fails on a routine generated and not in the table, in the
  table and not generated, or classed otherwise than the document.
- **Measured** (KVM, 1 CPU, medians of 10 boots, against main the same
  hour): open and close **6.41 us against 4.59** (+40 %): the `io_stat`
  is 1.54 us of it, a third of main's open and close, past the design's
  line of 10 percent, and the records themselves 5 %. **The question is
  the owner's again before Phase 8**; the tree does what was accepted.
  `read` and `write` of 4 KiB at the file pointer 2.47 and 2.39 us
  against 2.42 and 2.35 (+2 %); `lseek` 1.49 against 1.46 (+2 %). A
  program's start asks its inherited descriptors and its two directories
  once: `posix_spawn` + `_exit` + `waitpid` 1.98 ms against 1.84 (+7.6 %).
- **Tests.** On the host (`glibc/test/test_recover.c`, 82 million
  checks under ASan, UBSan, MSan, TSan): the table's life, paths, the
  bounds, the offset, the entry point's error by class and for a lost
  reply, the RPC table; 67 mutations, all caught (129 of 129 in all). On
  Joist: glibctest's `recover` mode with `stubfs` (a file's record
  against `fstat` and `lseek` after each call; `chdir`, `fchdir`,
  `openat`, `dup`, `fork`, `exec`; then the root destroys `stubfs` and
  `read`, `write`, `lseek`, `fstat` and an `open` under the current
  directory return `EIO`, no Mach error, no `SIGLOST`), a selftest on 1,
  2, 4 CPUs, emulated and KVM, in `kernel check`; nine mutants of the
  glue (`tools/phase7/mutants.sh`), each caught.
- **Two deferred items of step 7.** The `exec` mode's watchdog is not
  joined: the mode ends 0 ms after its last test in 30 boots of 30 (up to
  a second before). (Its sleep in pieces of 10 ms, tried first, made
  every piece a timer interrupt on every CPU: the boot's tick count, by
  which `bootlen.sh` tells its length, went from 54 000 to 95 000 on four
  emulated CPUs. Taken back.) `mm` says on the console why it refused
  `MM_REQ_INIT` (`mm: MM_REQ_INIT refused (4): its endpoint's no-senders
  could not be bound ...`), but nothing for the second INIT every root
  sends to see it refused.
- **Found on the way.** glibc for Joist did not build from nothing since
  step 7 (`hurdexec.c` needs a header `csu/` generates after `hurd/` is
  made); mended in `sysdeps/joist/Makefile`. Not covered by the entry
  point: the calls that make their RPC on a directory port they split
  off themselves (`mkdir`, `unlink`, `rename` and the like) still give
  `EIEIO` for a dead server, as on the Hurd; a
  program whose image is paged from the dead server gets `SIGBUS` at its
  next untouched page (0033).
- **The owner's answers (2026-12-28), each as recommended.** (1) The
  `io_stat` at open stays, at 40 percent of open and close, until Phase 8;
  then `dir_lookup`'s reply carries `st_ino` and `st_gen` (a protocol
  change, designed with Phase 8's servers). The 7.6 percent at a
  program's start stays: it is the root's console answering no `io_stat`.
  (2) The eight shared callers by patch 0014. (3) The call places beyond
  the design's four, and the two hooks, accepted. (4), (6), (7), (9),
  (10), (12), (13) accepted as they are. (5) A dead server's
  `MACH_SEND_INVALID_DEST` and `MIG_SERVER_DIED` become `EIO` in Joist's
  `__hurd_fail`, in step 9. (8) The 491 classes are provisional, each
  checked when Phase 9 first relies on it. (11) The gaps in what the
  records follow are known limits for Phases 8 and 9. (14) Generated
  stubs depending on their `.defs`, (15) a selftest image keyed by its
  programs' path, (16) `fork-turn-wakes-one` 30 boots on 4 CPUs: all in
  step 9.
- **Left open:** the `io_stat` at open (the owner's, before Phase 8); the
  491 classes to be checked; `EIEIO` from `mkdir` and its like; the
  records of descriptors that do not come through `_hurd_intern_fd`, and
  after re-authentication; nothing reconnects yet (Phase 9).
- **Verified** (2026-12-27): `kernel check` **exit 0**: 191 selftests
  (185 and `recover`'s six); the model's check, refine and mutate (596 of
  596); `glibc/test` (129 of 129 mutations); the stubs' tests and
  mutations (92, 38, 52); `tools/mig-test`; `exec`, `recover`, `fork` 30
  boots of 30 each; the 31 mutants of `mutants.sh` that touch a changed
  file and `mm-mutants.sh`'s four, each caught; glibc's test sets as
  step 7 left them (185, 240, 125, 166; malloc 80, 88).

### Step 9: the design of the exit program, static (2026-12-28, accepted)

The exit criterion (§11, this plan's Inputs): *a statically linked C
program using files, `fork`, `exec`, signals and threads runs correctly
against a stub filesystem.* Step 9 writes that program and makes it pass;
step 11 runs it, and everything else, as the exit run.

**1. The program: `user/exitprog/exitprog.c`, plain POSIX.** It includes
only POSIX and pthread headers, nothing of Joist's or the Hurd's, so it is
a program anyone could have written. One source, built two ways: statically
for Joist with Joist's glibc, and natively on Linux in joist-dev2 with
Linux's glibc. It prints one line per check (`files: dup shares the
offset: ok`, or the value it got against the one it wanted) and exits 0
only if every check passed. What it checks:
- **Files:** create, `write`, `read`, `lseek`, `pread`, `pwrite`,
  `ftruncate`, `fstat` and `stat`; `O_APPEND`; `rename`, `unlink`,
  `mkdir`, `rmdir`; `opendir`/`readdir` (names sorted before printing);
  `dup`/`dup2` sharing one offset; `fcntl`'s flags; stdio (`fopen`,
  `fprintf`, `fgets`); a file mapped `MAP_SHARED` and `MAP_PRIVATE`,
  `msync`, and `SIGBUS` past the file's end.
- **`fork`:** a child that changes a file and exits with a status the
  parent reads with `waitpid`; the child sharing the parent's offset; 16
  children at once; a `fork` while another thread runs (the child has one
  thread).
- **`exec`:** a forked child execs the program itself in a child mode,
  with arguments and an environment; a descriptor kept across `exec` and
  read by the new program, one with `O_CLOEXEC` closed in it; `execve`
  of a missing file (`ENOENT`) and of one without its execute bit
  (`EACCES`) leaving the caller whole; `posix_spawn` with file actions
  (`addopen`, `adddup2`) and its status.
- **Signals:** an `SA_SIGINFO` handler for `SIGUSR1` sent by `kill` to
  itself and to a child; `SIGCHLD`; `sigprocmask`, a pending signal,
  `sigsuspend`; `alarm` and `setitimer`; `SIGSEGV` with `SEGV_MAPERR` and
  `SEGV_ACCERR` and its `si_addr`, left by `siglongjmp`; `abort` in a
  child (`WIFSIGNALED`, `SIGABRT`).
- **Threads:** 8 threads counting under a mutex; a condition variable
  between a producer and a consumer; `pthread_once`; `__thread` per
  thread; `pthread_kill` to a thread with a handler; a signal to the
  process taken by the one thread that leaves it unblocked; join values.
- **Correctly means: what Linux says.** The two transcripts must be the
  same, line for line. The program prints nothing that differs by system
  (no process IDs, no addresses, no times); a line that must differ is a
  fault in the program, not an exception to the rule.

**2. On Joist.** `stubfs`'s archive holds `/bin/exitprog`; `glibcroot`
starts it as it starts the test programs, with `stubfs`, `procstub` and
`execstub`. A selftest `exitprog` on 1, 2 and 4 CPUs, KVM and emulated, in
`kernel check`, which compares the serial log's transcript with Linux's,
kept in the tree. Also `exitprog -j 4`: four copies at once by
`posix_spawn`, each on its own files, which must each pass. In the step's
runs: 30 boots on each of the six machines, and `-j 4` 10 boots on each.

**3. What its runs find.** A check that fails on Joist and passes on
Linux is a fault to mend, where it is in glibc's Joist files, the stubs or
`mm` and needs no decision; otherwise it stops at a question for the
owner. Every mutant of `tools/phase7/mutants.sh` and `mm-mutants.sh` is
also run once under `exitprog`, as a measure of what it covers: the count
it catches is reported, not required.

**4. Step 8's four, as the owner decided (2026-12-28):** a dead server's
`MACH_SEND_INVALID_DEST` and `MIG_SERVER_DIED` become `EIO` in Joist's
`__hurd_fail` (`mkdir`, `unlink` and their like; the `recover` mode then
checks them); generated stubs depending on their `.defs` under Clang; a
selftest's image keyed by its programs' path, so a program from another
directory can't stay in it; `fork-turn-wakes-one` 30 boots on 4 CPUs.

**5. What earlier phases left to Phase 7, checked.** The Inputs list
items left by Phases 5 and 6. Each gets its state in the Progress entry,
with where it was done: `thread_set_tls` (step 2), locks as critical
sections (step 3), `fd-read.c`'s loop and `fd-write.c`'s cap (step 4),
`htl`'s stack (step 5), `pager_memcpy`'s recovery (step 5), `fork`'s
window lock and file mappings (step 6), libports' 1 in 21 on 4 CPUs.
Two are not done as far as the plan's entries show: robust mutexes seeing
an owner's death (`htl/tst-robust*`), and thread arenas' heaps in regions
("if measured worth it"). The step finds whether each holds today and
proposes where each goes.

**Not in it:** pipes, sockets and terminals (no `pflocal` or `term` until
Phase 8; a `fork` and `exec` test without a pipe uses files); `#!`
scripts and set-user-ID programs (Phase 8, step 7's design); dynamic
linking (step 10).

**Tests and numbers.** The program is its own test, against Linux. The
selftests in `kernel check`; every run of the earlier steps again from
the final tree; `exitprog`'s time on Joist (KVM, 1 CPU, the P53 quiet)
against Linux's in joist-dev2, as a figure for the exit record, not a
gate.

**Accepted by the owner (2026-12-28), with each recommendation:**
Linux's transcript is what "correctly" means; the exit without pipes;
robust mutexes and arenas found and proposed by this step.

**The questions as they were put:** (1) Linux's transcript as what "correctly"
means (recommended), or the program's own checks alone? (2) The exit
without pipes, since the criterion names files, `fork`, `exec`, signals
and threads and Phase 8 brings `pflocal`? (3) Robust mutexes and arenas:
found and proposed by this step (recommended), or left to the exit run?

### Step 9: the exit program, static (2026-12-28)

- **Built:** `user/exitprog/exitprog.c`, 39 checks of files, `fork`, `exec`, signals and threads in plain POSIX, static with Joist's glibc and native on Linux; its Linux transcripts in the tree (`tools/phase7/exitprog-linux.sh`). `/bin/exitprog` in `stubfs`'s archive, started by `glibcroot`; the `exitprog` selftest on six machines compares the transcript with Linux's line for line.
- **Found and mended:** (1) a new program's task starts with one run of page tables more (`mm_child_begin`); (2) `mprotect` to write of a shared read-only mapping of a file open for writing; (3) exec's names entered before the pre-init hooks (`init-first.c`), so a new program's IPC buffers are in their region; (4) a thread is not left stopped with a port cell's lock held when a signal ends the process (`stop_thread`): a hang seen 5 times in about 2 500 boots, always with the host busy. Each with a test that fails before it; (4)'s fails on 1 CPU only.
- **Step 8's four:** `EIO` from `__hurd_fail` for a dead server (patch 0015); stubs depend on their `.defs` under Clang (0016); a selftest's image keyed by its programs' paths; `fork-turn-wakes-one` 19 of 30 boots on 4 CPUs.
- **Runs:** `exitprog` 0 of 180 boots (the two `si_pid` lines in every boot; the `SIGCHLD` line in 2); `-j 4` 0 of 60; `exec`, `recover`, `fork` 30 of 30; `signals`, `stacks`, `forkfill`, `execlimits` all ok; glibc's sets 185, 240, 125, 166 and malloc 80, 88, no test different from step 8's; model check 450 tests, 599 mutations caught, refine as step 8; `glibc/test` 133, procstub 92, stubfs 38, execstub 52, mig-test 39 mutations; `mutants.sh` 87 and `mm-mutants.sh` 5, of which one `exitprog` boot catches 12 and 2. `exitprog` takes 1.56 s on Joist and 1.35 s on Linux (0.39 and 0.19 s without its timers).
- **Inputs:** all done but four: robust mutexes (proposed: `pid2task` through the process server, step 10 or Phase 8); thread arenas (measured: a fresh page costs the same as in the main arena's region; proposed: stay on `mmap`); `pager_memcpy` itself still has no preemptor; libports' 1 in 21 not explained, not seen since step 3.
- **Left open:** `si_pid` of a signal from `kill` (the owner's: it needs a protocol change; `kernel check` fails on it); `-j 4` against mm's 48 tasks; a reaped child's `SIGCHLD` arriving late; a way for a task to ask mm for page tables; the core dump's path under fault (4)'s class.
- **`kernel check`:** exit 2; 197 selftests, 191 ok, the six `exitprog`
  runs failed on the two `si_pid` lines only.
- **The owner's answers (2026-12-31), each as recommended:** (1) `si_pid`:
  the sender's pid in `msg_sig_post`'s code for a signal from `kill` now,
  `kill` through the process server with Phase 8's `proc`; (2) `-j 4`
  keeps mm's 48 tasks, its "children at once" sized to the copies; (3)
  `procstub` answers a wait only after that child's `SIGCHLD` post was
  tried (step 6's design changed); (4) mm lending tables on a fault in a
  region's range: a design item for step 10 or Phase 8, the fixed run
  kept now; (5) robust mutexes by `pid2task` through `procstub` in step
  10, a dead owner thread in a live process a known limit; arenas stay on
  `mmap`; `pager_memcpy`'s preemptor and libports' 1 in 21 to step 11;
  (6) the core dump's path checked in step 11. Items 1-3 and the stubs'
  mutations under a memory limit go to a follow-up hand-off.

### Step 9's follow-up: `si_pid`, `-j 4`'s children, the wait after `SIGCHLD`, mutations under a memory limit (2026-12-31)

- **`si_pid` of a signal from `kill`:** the sender's pid is in `msg_sig_post`'s code (bit 31 set, bit 30 clear, pid in bits 0-29; `glibc/sysdeps/joist/joist-sigcode.h` is the whole encoding); a handler's `siginfo_t` and `sigtimedwait`'s read it; preemptors, `proc_mark_stop` and the crash server see `SI_USER` as before. A sender can name any pid (accepted until Phase 8's `proc` sends `kill`'s signals).
- **`-j 4`:** each copy forks 16 divided by the copies ("4 children at once"); mm's 48 tasks stay. The `-j 4` Linux transcript changed in that line only.
- **`procstub` answers a wait for a child only after that child's `SIGCHLD` post was tried** (step 6's design amended: `PT_CHLD_OWED`, `PT_CHLD_TRYING`, `pt_notice_tried`). With `main`'s `procstub` 300, 300 and 267 of 300 `SIGCHLD`s came after their child's wait on 1, 2 and 4 CPUs; now none. `forkbench`'s medians are unchanged.
- **The host mutation sets run under `ulimit -v`** (2 GiB; `tools/mutate/memlimit.c`); "over the memory limit" is counted apart from "caught". One mutant grew, `stubfs`'s `pool-no-limit`, through the test's own unbounded loop (bounded now); step 9's run had counted it as caught when the OOM killer ended it.
- **Runs:** `exitprog` 180 of 180 boots, `-j 4` 60 of 60; `exec`, `recover`, `fork`, `signals` 30 of 30; glibc's sets 185, 240, 125, 166 and malloc 80, 88, one test different from step 9's (`malloc/tst-mallocfork3`, FAIL where it was TIMEOUT: a `fork` refused by mm for want of 1024 pages in a row, which item 3's timing reaches every time and `main` sometimes); host mutation sets 147, 107, 38, 52, none over the limit; the model's check, 599 mutations and refinement; `make -C kernel check` exit 0, 197 selftests.
- **Left open:** mm's pool cut up until a `fork` is refused (above); a blocking `waitpid` with a `SIGCHLD` handler without `SA_RESTART` now returns `EINTR` every time (Linux: the child); `WNOHANG` says "none yet" while the post is on its way; `raise (SIGCHLD)` is read as a child's; `si_uid`; limits in the tree for the model's and mig-test's mutation sets.
- **Step 6's design, amended (the owner, 2026-12-31):** Step 6's design, point 5, `SIGCHLD`, said: "A parent that doesn't answer costs the notifier its 100 ms, never the server; its `wait` works all the same." That last clause changes. As the owner decided on 2026-12-31: **`procstub` answers a wait for a child only after that child's `SIGCHLD` post was tried.** A child's death or stop (where the parent is told of stops) makes its `SIGCHLD` *owed*; when the notifier takes the parent's notice, every owed child of that parent is *being tried* (signals do not queue: the one post stands for each); when the post has been answered, refused or timed out, or there was no message port to send it to, they owe nothing and the notifier answers the parent's held waits. Until then a wait reports nothing of such a child: a blocking wait is held, a `WNOHANG` wait says none yet, and if it is the only child that matches the wait is still not `ECHILD`. So a handler never sees, after `waitpid` returned, the `SIGCHLD` of a child already waited for. What is kept: the serving thread never sends; one pending notice a parent; a parent that does not answer costs the notifier 100 ms, and now its own wait for that child the same 100 ms, and nobody else anything. A notice whose post failed is kept for the parent's next message port as before; a wait that reports the child it names drops it (its `SIGCHLD` would come after the wait), and a new message port makes that child owed again. Stops are treated as deaths are (`WUNTRACED`). A parent that is a zombie is told nothing and its children owe nothing; children moved to pid 1 owe nothing. Two consequences are Questions 1 and 2.
- **The owner's answers (2027-01-01), each as recommended:** (1) a wait
  interrupted for its own child's `SIGCHLD` is answered with the child
  (to do); (2) `WNOHANG`'s "none yet" kept, a known difference; (3) mm's
  `kreg_clone` takes a child's region in shorter runs when no long run is
  free (to do); (4) a mutant over the limit fails the run; (5) the
  selftest doesn't require all 300 `SIGCHLD`s; (6) the limit 256 MiB and
  (7) the same limit for the model's and mig-test's sets (to do); (8)
  `raise (SIGCHLD)` and (9) `si_uid` in Phase 8; (10) known. The "to do"
  items go to a second follow-up.

### Step 9's second follow-up: the interrupted wait, a clone in shorter runs, every mutation set under 256 MiB (2027-01-02)

Done: (1) `procstub` answers a held wait with the child, not `EINTR`, when the waiter's `interrupt_operation` comes while that child's `SIGCHLD` is being tried (`pt_wait_interrupted`; glibctest `fork` test 5c: `EINTR` 0 of 300 on 1, 2, 4 CPUs where `main` had 300; 8 mutations, 2 Joist-level mutants); an interrupt for another signal in that window cannot be told apart and is answered the same (open: the signal's number in the protocol, or accepted). (2) mm's `kreg_clone` takes a child's extent in shorter runs where the pool has no run that long (5 model tests, 20 mutations, an `mmroot` test and its mutant); **it does not mend `malloc/tst-mallocfork3`** (FAIL 6 of 6 as on `main`): glibc's full-grown break has all 8 extents, so its copy has none to spare (open: mm keeping long runs whole, a child's region laid out anew, or more extents). (3), (4) every mutation set runs under 256 MiB (the four host sets, the model's, mig-test's with ASan's quarantine at 64 MiB there), "over the memory limit" counted apart; unmutated peaks 2.4 to 155 MiB. (5) All runs from the final tree: `exitprog` 180 of 180 and `-j 4` 60 of 60 boots; `exec`, `recover`, `fork`, `signals` 30 of 30; glibc's six sets unchanged from the first follow-up; mutation sets 147, 115, 38, 52, 39 and the model's 618 of 618; `make -C kernel check` exit 0, 197 selftests ok. Found on the way, both on `main` too and open: **a process whose window region's capability is in slot 128 or above cannot fork** (mm gives the child its regions before `_Fork` adds the child's capability leaves; the `fork` selftest fails about 1 boot in 40 on 4 CPUs: 4 of 150 on `main`, 3 of 150 with the tree); **mm's page-fault path is 25% slower when `fault_core` lies at 0 modulo 64** (`filesbench`'s fault on a cached page 9400 against 7500 TSC counts; `main`'s own code shows it with `-falign-functions=64`; this tree's mm lies so in that build). `forkbench` with 64 MiB is 3.5% slower than `main`'s and follows the longer glibctest binary, not mm or `procstub`. 0030's sentence on a fork's regions needs the amendment proposed in the findings.

**The owner's answers (2027-01-02), each as recommended:** (1) mm keeps
its long runs whole (single pages from short runs first), measured with
`malloc/tst-mallocfork3`: to do; (2) an interrupt for another signal in
the window is accepted until Phase 8's `proc`; (3) 0030 amended as
proposed (below, in 0030); (4) mig-test's quarantine of 64 MiB, the
limits in `mutate` only, and `run.sh mutate`'s exit status confirmed;
(6) the window region in slot 128 or above: mm adds a child's missing
capability leaf itself where the give finds it absent (the child's quota
pays; an amendment of 0023's clone and 0036's leaves to be written with
it), `_Fork.c` taking `E_OCCUPIED` from its own `cspace_grow` as done:
to do; (7) the fault path's dependence on where it is linked found and
removed, or its alignment pinned: to do. The "to do" items go to a third
follow-up.

