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
4. **`stubfs` and `procstub`**, with glibc's file calls against them
   (`open`, `read`, `write`, `stat`, directories), `fd-read.c`'s loop.
5. **Signals:** the signal thread as exception handler, `kill` through the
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
