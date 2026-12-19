# 0034 — Phase 7's stub servers: `proc`, `exec` and a filesystem on the Hurd's interfaces

Date: 2026-12-02
Status: **accepted** (the owner, 2026-12-02, as written). `docs/phase7-plan.md` choices 2, 6 and 8 (the owner,
2026-12-02).
Covers: 0004 (tasks), 0011 (`fork`), 0023 (`mm` builds tasks), 0027 (the
signal thread), 0028 (a tree's limit, set by `proc` in Phase 8), 0033
(file pages through libpager).
Blocks: Phase 7 steps 4-10; Phase 8 replaces what it builds.

## Context

glibc on the Hurd does nothing about processes, programs or files by
itself: `fork`, `wait`, `kill` and `getpid` call the process server
(`proc.defs`); `execve` calls the file's server (`file_exec_paths`), which
hands the file to the exec server (`exec.defs`); `open` and the rest are
`fs.defs` and `io.defs` on a filesystem. The plan brings the Hurd's `proc`,
`exec` and filesystems in Phase 8. Phase 7's exit needs a program using
files, `fork`, `exec` and signals, against a stub filesystem.

The Hurd's `proc` and `exec` are written against Mach task ports
(`task_info`, `task_threads`, `vm_write` into another task), which is
what Phase 8's port is about. Writing them for Joist now would move most
of Phase 8 into the riskiest phase.

## Options considered

- **A. Stubs on the Hurd's interfaces** (the plan's choice): small Joist
  programs serving the part of `proc.defs`, `exec.defs`, `fs.defs` and
  `io.defs` glibc calls, so glibc's `sysdeps/mach/hurd` code runs as it
  is and Phase 8's servers drop in behind the same interfaces.
- **B. The Hurd's `proc` and `exec` now:** no throwaway code; Phase 7
  grows by most of Phase 8's port.
- **C. Joist-only calls in glibc** (a loader and a process table inside
  glibc, files from a boot module): least code now, but glibc's paths
  diverge from the Hurd's, and Phase 8 rewrites them.

## Decision

A. Three programs in `user/`, each a MIG server built with joistmig from
the Hurd's own `.defs`, serving only the routines listed; any other is
`MIG_BAD_ID` (`EOPNOTSUPP` to glibc), so a missing piece shows as an error,
never as a wrong answer.

1. **`procstub`** (`proc.defs`): one per boot, started by the test root
   with the right to make tasks through `mm`.
   - *Routines:* `proc_child`, `proc_wait`, `proc_mark_exit`,
     `proc_getpids` (pid, parent pid, orphaned), `proc_task2proc`, `proc_pid2task`, `proc_task2pid`,
     `proc_getmsgport`, `proc_setmsgport`, `proc_dostop`,
     `proc_mark_stop`/`cont`, `proc_getpgrp`, `proc_setpgrp`,
     `proc_getsid`, `proc_setsid` as far as `kill(0, ...)` and the exit
     program need. Each is added when a step needs it, with a test.
   - *Records:* a fixed table of processes (pid, parent, process group,
     session, the task capability, the message port, exit status, a
     waiter's saved reply); pids from 2 upward, never reused within a run.
   - *A task's death* is a dead-name notice on its capability (0033's
     watcher pattern): the record becomes a zombie, the parent's waiter
     is answered, `SIGCHLD` sent through the parent's message port.
   - *Never waits on a client* (§1.1 Reliability): `proc_wait` saves its
     reply (`reply_save`) and answers later; sending `SIGCHLD` is a
     one-way send that may be dropped if the queue is full.
2. **`execstub`** (`exec.defs`, `exec_exec_paths` and `exec_exec_file_name`,
   and `exec_startup_get_info` for the new program):
   - validates the ELF by the kernel's loader's rules (one PT_TLS, every
     PT_LOAD in the user half, page-aligned, no overlap);
   - has `mm` map each segment of the file into the task (Phase 6's file
     mappings: text shared through the cache, data private COW, bss
     demand-zero), the stack, and for a dynamic program `ld.so` the same
     way, from its file on the filesystem;
   - passes the Hurd's startup data (argv, envp, the port and fd arrays,
     the interpreter's base) through `exec_startup_get_info`;
   - in place of the caller's image (`execve`), or into a new task
     (`posix_spawn`, `__spawni`), as `exec.defs`'s flags say.
3. **`stubfs`** (`fs.defs`, `io.defs`, `fsys.defs` as far as needed): a
   directory tree in memory.
   - *A read-only part* from a boot module (an archive: the exit
     program, `ld.so`, `libc.so`, the test programs) and *writable files*
     in memory up to a fixed size (a page pool; `ENOSPC` past it).
   - `dir_lookup`, `dir_mkfile`/`dir_link`/`dir_unlink` as needed,
     `io_read`, `io_write`, `io_seek`, `io_stat` (with `st_gen` per node,
     for the recovery record), `io_map` through libpager (Phase 6),
     `file_exec_paths` (forwarding to `execstub`).
   - Not a filesystem: no persistence, no permissions beyond the mode
     bits glibc checks, one user.

**Their lifetime:** Phase 8 replaces `procstub` by the Hurd's `proc` and
`execstub` by the Hurd's `exec` (or keeps `execstub`, if the port shows it
the better fit: Phase 8's decision), and `stubfs` stays as a test fixture
beside ext2fs. None of them is a system server: they run only in test
roots, and nothing outside `user/` may depend on them.

**Bounds:** each is a passive server with fixed tables (processes 64,
files 128, the writable pool 4 MiB, sized at build time); a request past a
bound is an error to the caller.

## Consequences

- glibc's `fork`, `wait`, `kill`, `execve`, `posix_spawn` and file calls
  run through the Hurd's own code in `sysdeps/mach/hurd`, unchanged; what
  Joist changes is below them.
- Three servers to write and to throw away (or keep as fixtures): about
  1 500-2 500 lines, an estimate.
- The routines a stub serves are a list Phase 8 checks the Hurd's servers
  against: the stubs are the Phase 7 test of what glibc needs.
- `kill` between processes and `SIGCHLD` work only through `procstub`'s
  records, so the exit's tests run under a root that starts it.

## Verification

- Each routine with a test in its step's test root (`forkroot`,
  `sigroot`, `execroot`), on 1, 2 and 4 CPUs, emulated and under KVM, in
  `kernel check`.
- glibc's own tests under `stubfs` and `procstub` (`posix/`, `signal/`,
  `io/`, `elf/`), against Phase 5's figures.
- A killed client never stops a stub serving others (as `pageroot`'s
  hung-pager test).

## Priority check

Reuse first in the shape of the work (the Hurd's interfaces and glibc's
code kept), at the cost of throwaway servers; Reliability kept (passive
stubs with fixed tables, never waiting on a client); the riskiest phase
kept to its own scope.

## Amendment (2026-12-15, accepted by the owner with Phase 7 step 6's design)

Three points of `procstub`, as step 6's design (`docs/phase7-plan.md`)
builds them:

- **A process's death** is its process port losing its last sender (its
  task's death drops the send right), not a dead-name notice on the task
  capability: the kernel gives dead-name notices for endpoints only, and
  `procstub` binds no-senders already.
- **`SIGCHLD` is sent by a second thread of `procstub`'s**, the notifier,
  as `msg_sig_post` with a timeout of 100 ms, one pending notice a parent:
  Joist has no one-way send (every message is a `Call`), and the serving
  thread never waits on a client.
- **`proc_pid2task` gives a task capability without CONTROL** (GRANT
  only): enough to name the task (0035) and prove a `kill`, no power over
  it. With one user, the Hurd's rule would give every process control of
  every other. Phase 8's `proc` decides again.

## Amendment (2026-12-19, accepted by the owner at step 6's review)

- **`proc_task2proc` gives a process's port only to that process itself, or
  once to the parent that forked it**, between `proc_child` and the child's
  start; to anyone else EPERM. The Hurd's takes a task port as authority
  enough, which there is control of the task. Here `proc_pid2task` gives
  any process a proof of any other (the amendment above), so the proof
  would have bought the process's port: the power to mark its exit, to
  replace its message port, and, by holding the port, to keep its death
  from being seen (a death is the port's last sender gone).

## Amendment (2026-12-19, accepted by the owner with Phase 7 step 7's design)

`execstub` and the calls to it, as step 7's design (`docs/phase7-plan.md`)
builds them. A Joist message carries at most two capabilities, so the
Hurd's calls with arrays of rights can't be carried as they are.

- **The caller fills the new task.** `execve` and `posix_spawn` make an
  empty task through `mm` and put the program's ports in it themselves. The
  port arrays of `file_exec_paths` and `exec_exec_paths` are numbers: the
  new task's slots. glibc's `_hurd_exec_paths` and the end of `__spawni`
  are therefore Joist's, not the Hurd's as "Consequences" said.
- **`execstub` builds memory only**, through a capability to `mm` (a
  *builder*) that acts on that one empty task until it is built. It holds
  no descriptor of the program's and no control of its task, and keeps
  nothing between requests.
- **`exec_startup_get_info` isn't served:** the start-up data is written on
  the new program's stack, where `hurdstartup.c` reads it already.
- **`execve` gives the process a new task** (`proc_reassign`, added to
  `procstub`'s list with `proc_mark_exec`), not the old one emptied.
- **Not possible this way:** a set-user-ID program, whose caller must not
  control it. Phase 8, with users, decides how its exec server gets the
  rights.
