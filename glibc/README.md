# Joist's files for glibc

What Joist adds to glibc 2.43 to run the Hurd's programs on Joist
(`docs/phase5-plan.md`, *Step 7: the design of `sysdeps/joist`*, accepted
2026-11-05). glibc's own files that Joist changes are patches in
`tools/phase5/glibc-patches/`; the files here are new ones, added to
glibc's source tree as they are.

## License

**Everything under `sysdeps/` is LGPL-2.1-or-later**, as the rest of glibc
(the owner's decision, 2026-11-05): it is linked into every program, which
must stay linkable as with any glibc, and it is written to go upstream. The
tests under `test/` are not part of glibc and are Joist's own, GPL-3.0-only,
as the rest of this repository.

## What is here

`tools/phase5/glibc-cross.sh` copies `sysdeps/joist` into glibc's source
and configures it with `--enable-joist` (patch 0011), which puts
`sysdeps/joist` before the first of the Mach layer's directories (for
`x86_64-gnu`, the front of the list): a file here replaces the Mach
layer's file of the same name, among them the stubs glibc generates from
Mach's `.defs` (`mach_port_allocate.c`, `RPC_mach_port_mod_refs.c`, ...).

- `sysdeps/joist/joist-gsync.{c,h}`: the futex queues (0014 B): a
  notification per thread and a fixed table of FIFO waiter queues, under
  Mach's `gsync_wait`, `gsync_wake` and `gsync_requeue`.
- `sysdeps/joist/joist-names.{c,h}`: Mach port names on capability slots
  (the design's items 2 and 3), one name per port (Phase 7 step 4, part 2:
  a right that arrives with SEND and GRANT takes the name the task has for
  its port, found by the endpoint's identity and the badge; one without
  GRANT, a send-once right, always a name of its own), tested against the
  kernel model
  (`model/test/test_names.c`).
- `sysdeps/joist/joist-ports.{c,h}`, `joist-sys.h`: the program's one name
  table under a lock (in ld.so for a dynamic program, which libc.so and
  libmachuser use through its GLIBC_PRIVATE exports in `Versions`; in
  libc.a for a static one), its kernel calls, and the `mach_port_*` calls
  on it (`mach_port_allocate.c`, `RPC_mach_port_mod_refs.c`, ...: each
  replaces the generated stub of that name). A call naming another task
  is refused (`MACH_SEND_INVALID_DEST`).
- `sysdeps/joist/mach_reply_port.c`, `mig-reply.c`: reply names, which
  stand for a call's own reply capability; `mig_get_reply_port` gives one
  for the task, the reply sentinel. `msg.c`, `mach_msg_trap.c`:
  `mach_msg` is not provided (`MACH_SEND_INVALID_HEADER`).
- `sysdeps/joist/joist-vm.{c,h}`: the task's address reservations (the
  design's item 6): libc chooses every address `mm` maps, first fit in a
  window (4 GiB to 64 TiB) or where it is told, and answers `vm_region`;
  checked before any change, so a refusal changes nothing. Host-tested
  against a page-level model (`test/test_vm.c`). The `vm_*` calls on it
  are not here yet.
  Phase 6 step 7: `vm_map` of a memory object (a file's pager
  capability, `io_map`'s) is `mm`'s `MM_REQ_MAP_FILE` (decision 0033), its
  reservation marked a file's (`JV_FILE`, `JV_FILE_SHARED`), kept by every
  cut; `vm_region` says whether it is shared; `msync.c` is Joist's own:
  `MM_REQ_SYNC` for each shared part of the range (`__jv_sync_next`).
  glibc's `mmap` itself is the Hurd's, unchanged.
- Phase 7 step 3, critical sections and aborts (`docs/phase7-plan.md`):
  `sysdeps/joist/joist-thread.h`'s count and pending mark
  (`__joist_crit_enter`, `__joist_crit_leave`; the hook
  `__joist_crit_pending` in `joist-sync.c`) around every Joist lock in
  glibc (the names table, the futex buckets, the IPC buffer pool, the
  scheduling contexts, `mm`'s view and the windows, the break: `brk.c`
  and a Joist copy of the Hurd's `sbrk.c`); `__joist_mig_call` records
  the port of the RPC it waits in (`intr_port`), and an aborted Call
  returns EINTR; `joist-intr.{c,h}`: a thread stopped (or deferred) as the
  signal thread will, and libports' cancel; a lock's futex wait goes on
  after an abort, `gsync_wait_intr`'s returns `KERN_INTERRUPTED`.
- Phase 7 step 8, the client-recovery skeleton (`docs/phase7-plan.md`,
  choice 9 and step 8's design; `docs/client-recovery.md`):
  `sysdeps/joist/joist-recover.{c,h}`: a record for each open file
  description (keyed by its port name, counted by its descriptors): its
  path from the process's root (built from the directory's own record:
  `open`, `openat`, the current directory), flags and open modes, the
  offset the server last reported, `st_ino` and `st_gen` (one `io_stat` at
  the open), an empty slot for the identity it was opened under, and its
  class. The first part (the table, the paths, the classes, the entry
  point's verdict) is plain C, tested on the host (`test/test_recover.c`);
  the second is libc's: the lock, the `io_stat`, and the places glibc
  calls it from, each a Joist copy of the Hurd's file with one or two
  lines added (`open.c`, `open_nocancel.c`, `openat.c`,
  `openat_nocancel.c`, `intern-fd.c`, `dup3.c`, `fcntl.c`, `fd-close.c`,
  `close_range.c`, `lseek64.c`, `sendfile64.c`, `hurdchdir.c`,
  `hurdfchdir.c`; `fd-read.c` and `fd-write.c` were Joist's already). The
  entry point `__joist_recover (record, err)` is reached from
  `_hurd_fd_error` and `_hurd_ports_use` (two hooks:
  `tools/phase5/glibc-patches/0014`) when an RPC finds its server gone:
  until something restarts (Phase 9) it returns the POSIX error of the
  record's class (`EIO`; `ESTALE`, `ECONNRESET`), and no `SIGLOST` is
  raised. Everywhere else (a port a call looked up itself: `mkdir`,
  `unlink`, `rename` and their like) `__hurd_fail` gives `EIO` for a
  server gone, not the Hurd's `EIEIO` (Phase 7 step 9; one hook,
  `tools/phase5/glibc-patches/0015`, defined in `sysdeps/joist/Makefile`). `rpc-class.def`: the idempotency class of every routine MIG
  generates a stub for, checked by the build against the stubs and
  against `docs/rpc-idempotency.md` (`rpc-class-check.sh`). The Hurd's
  `io.defs` is patched (`tools/phase5/hurd-patches/`): `io_read`'s and
  `io_write`'s replies carry the file pointer. The module starts from a
  constructor, not from glibc's start-up hooks: those run before a static
  program's IFUNCs are resolved.
- Phase 7 step 9's follow-up, the sender of a signal from `kill`
  (`docs/phase7-plan.md`, step 9's entry, the owner's answer 1):
  `sysdeps/joist/joist-sigcode.h` says what a signal's code means between
  processes (`msg_sig_post`'s `sigcode`). `kill.c` sends `SI_USER` with
  the sender's pid in it (bit 31 set, bit 30 clear, the pid in bits 0-29);
  a handler's `siginfo_t` (`trampoline.c`) and `sigwaitinfo`'s and
  `sigtimedwait`'s (`sigtimedwait.c`) get `si_code` `SI_USER` and `si_pid`
  from it, as they get `SIGCHLD`'s pid and status from `procstub`'s code
  since step 6; a preemptor's range, `proc_mark_stop` and the crash server
  see `SI_USER` (`hurdsig.c`). Every other signal has `si_pid` -1, as on
  the Hurd. The pid is the sender's word (it can write any): accepted
  until Phase 8's `proc` posts `kill`'s signals itself. The codes are
  plain C, tested on the host (`test/test_sigcode.c`).
- `test/`: host tests (`make check`: the futex queues with real threads on
  an exact emulation of Joist's notifications, aborts included, the
  buckets' locks counted as critical sections; the critical-section count
  with a POSIX signal handler playing the signal thread (`test_crit.c`);
  the reservations against their model; the recovery records
  (`test_recover.c`); and a signal's codes (`test_sigcode.c`), under ASan,
  UBSan, MSan and TSan; the RPCs' table
  against the document), mutations (`make mutate`: each mutant's tests
  under a limit of their address space, 256 MiB, a mutant stopped by it
  listed as "over the memory limit", not as caught) and CBMC proofs
  (`make cbmc`).
