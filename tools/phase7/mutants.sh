#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# mutants.sh - Phase 7 steps 4, 5 and 6. Step 4 (docs/phase7-plan.md, step
# 4's design, item 7): the three injected bugs the design names (four
# mutants: one of the bugs is built two ways), and a fifth mutant, step 4,
# part 2's; each built as programs for the `stubfs` selftest
# (kernel/test/selftest.sh), which must fail with each of the five:
#
#   read-not-looping        glibc's sysdeps/joist/fd-read.c doing one
#                           io_read a read (a copy of GLIBCWORK, the one
#                           file changed, glibc's make again, glibctest
#                           linked with it)
#   ro-open-for-writing     stubfs letting a file of the read-only part be
#                           opened for writing
#   ro-write-served         stubfs serving a write on the read-only part
#                           (both of fstree.c's checks gone: the open's and
#                           the write's; either alone still refuses)
#   dotdot-out-of-the-root  dir_lookup's ".." going above the root
#   getcwd-root-unchecked   glibc's sysdeps/joist/getcwd.c without its size
#                           check at the root (glibc's own getcwd again:
#                           getcwd (buf, 1) there writes the byte before
#                           buf and succeeds); built as read-not-looping is
#
# Phase 7 step 5 (step 5's design, item 6, and the work's item 5): the four
# injected bugs the design names, in glibc's signal code, and one of
# procstub's argument checks; each built as programs for the `signals`
# selftest, which must fail with each of the six:
#
#   sig-fpu-not-saved       sysdeps/joist/trampoline.c: a handler's frame
#                           without the FPU and SSE registers (nothing
#                           saved at its entry, nothing for sigreturn to
#                           put back)
#   sig-mark-never-posted   sysdeps/joist/joist-intr.c: a thread that finds
#                           its pending mark doesn't poll the signal thread
#   sig-in-critical-section sysdeps/joist/joist-intr.c: a handler run on a
#                           thread inside a Joist critical section
#   sig-restart-ignored     sysdeps/joist/joist-intr.c: an interrupted RPC
#                           never sent again, whatever SA_RESTART says
#   sig-cancel-lock-ignored sysdeps/joist/joist-intr.c: a handler run on a
#                           thread that holds htl's cancel_lock (found by
#                           `kernel check`, not one of the design's four:
#                           a handler's cancellation point then waits for
#                           the lock for ever)
#   procstub-stop-unchecked user/procstub/proctab.c: proc_mark_stop taking
#                           any signal number (the host test catches it
#                           too: user/procstub/test/mutations.txt's
#                           stop-signal-unchecked)
#
# Phase 7 step 5, the faults found in review (2026-12-13): each mend's
# mutant, the fault put back (and one of Phase 5 step 7's, which this
# step's tests showed: thread-end-notification-first); the `signals`
# selftest must fail with each but the last, and the last must not build:
#
#   sig-lock-wait-looks     sysdeps/joist/joist-sync.c: a wait for a Joist
#                           lock looks at the thread's mark inside a
#                           critical section too (a marked thread spins
#                           until the lock is free)
#   sig-state-released-early  sysdeps/joist/hurdsig.c: an ended thread's
#                           signal state is nobody's at once, though the
#                           signal thread may hold it. Built with
#                           JOIST_SIG_CHECK_STATES (hurdsig.c: such a
#                           state is written over, and the signal thread
#                           waits where it holds one unlocked), without
#                           which the fault shows once in a great while.
#                           Caught by signals.c's 5e (a thread that ends
#                           as the signal thread comes back to it), 2 or 4
#                           CPUs: the signal thread waits for ever for the
#                           lock of what was a state
#   sig-ended-signal-dropped  sysdeps/joist/hurdsig.c: a signal sent to the
#                           process is dropped when the thread chosen for
#                           it has ended (JOIST_SIG_CHECK_STATES too: the
#                           signal thread meets an ended state in 5e;
#                           2 or 4 CPUs)
#   sig-siglock-no-section  sysdeps/joist/hurdsig.c: a thread making or
#                           ending its signal state takes the siglock
#                           outside any critical section (a handler begun
#                           there waits for the siglock at its return, for
#                           ever). JOIST_SIG_CHECK_STATES too: the thread
#                           stays 200 us with the siglock held
#   sig-queued-poll-marked  sysdeps/joist/joist-intr.c: a thread found in
#                           its poll, not yet received, is marked (threads
#                           polling in turn mark one another, and a signal
#                           to the process is handled by none)
#   sigtimedwait-overflow   sysdeps/joist/sigtimedwait.c: a timeout too
#                           long to add to the clock is added to it
#   sigtimedwait-no-einval  sysdeps/joist/sigtimedwait.c: a timeout that
#                           is no time is not refused
#   thread-end-notification-first  sysdeps/joist/pt-thread-terminate.c: an
#                           ending thread gives its notification back
#                           before its last waits for a lock (Phase 5 step
#                           7's order: each such wait makes another, which
#                           nobody gives back; the tests of threads made
#                           and ended while others take the names lock
#                           showed it, 2 and 4 CPUs). Since step 5, part
#                           2, the thread's name is kept, not forgotten,
#                           at its end: the mutant takes the names lock
#                           there all the same, as the old order did
#   itimer-stop-no-wait     sysdeps/joist/setitimer.c: setitimer doesn't
#                           wait for an alarm on its way (one comes after
#                           the timer was stopped; a boot of the whole mode
#                           in about forty failed by it, 4 CPUs emulated)
#   itimer-left-alarm-not-waited  sysdeps/joist/setitimer.c: the timer
#                           thread doesn't wait for an alarm the signal
#                           thread left for a thread in its fault's Call
#                           (one comes after the timer was stopped: the
#                           signals mode's stops in page faults, 2 and 4
#                           CPUs)
#   sig-left-alarm-never-gone  sysdeps/joist/hurdsig.c: the signal thread
#                           never says that an alarm it left is left no
#                           longer (setitimer waits for ever after the
#                           first such: the same test never ends)
#   sig-hurd-crit-read-early  sysdeps/joist/hurdsig.c: the signal thread
#                           looks at the thread's Hurd critical section
#                           before it stops the thread, not after (a
#                           thread that enters one between the two has
#                           the handler run in it; two boots of the whole
#                           mode in five hung by it, 2 CPUs emulated)
#   sig-fxrstor-32          sysdeps/joist/sigreturn.c: the FPU state put
#                           back with the 32-bit fxrstor (caught under
#                           KVM on a CPU that keeps the x87 operand
#                           pointer at an exception; the emulation keeps
#                           none and can't show it)
#   sig-sse-after-restore   sysdeps/joist/joist-sync.c: an SSE register
#                           written in a function that runs after
#                           sigreturn has restored them (the futex wake of
#                           the state's unlock). Not a program to run: the
#                           build must stop at tools/phase7/
#                           sigreturn-check.sh, and this script says
#                           whether it did
#
# Phase 7 step 5, part 2 (threads' stacks freed; its design's item 9): the
# six injected bugs the design names, one more of the same kind
# (stack-guard-no-retry), and five for the faults mended on the way (two of
# Phase 5's which the new tests showed; one of step 5's found in the audit
# of the last instructions, two mutants; one of step 3's which glibc's own
# tests showed); the `stacks` selftest must fail
# with each (join-no-wait, thread-name-freed-early and sig-state-for-ending
# by chance, and only on 2 or 4 CPUs: the hand-off's findings say how
# often):
#
#   stack-off-early         sysdeps/joist/joist-stack.c: a stack's `off' is
#                           set when it goes on the idle list, its thread
#                           still on it; built to keep no idle stack (the
#                           stack is unmapped at once, under its thread)
#   stack-idle-off-unread   sysdeps/joist/joist-stack.c: the idle list
#                           taken without looking at `off'; built to keep
#                           no idle stack too
#   stack-no-limit          sysdeps/joist/joist-stack.c: the idle list
#                           without its limit
#   stack-old-guard-left    sysdeps/joist/pt-setup.c: a stack used again
#                           keeps its last thread's guard, the new one's
#                           protected on top of it
#   stack-guard-no-retry    sysdeps/joist/pt-setup.c: no room in mm for a
#                           new stack's guard is EAGAIN at once, the idle
#                           stacks left mapped
#   stack-failed-create-left  sysdeps/joist/pt-thread-terminate.c: the
#                           stack of a thread that was never started stays
#                           mapped (as every stack did)
#   join-no-wait            sysdeps/joist/pt-join.c: a join returns while
#                           the thread is still on the stack the program
#                           supplied (htl's own pt-join.c)
#   sc-kept-deleted         sysdeps/joist/joist-sync.c: an ending thread
#                           whose scheduling context finds the list of
#                           kept ones full (16) deletes it, as Phase 5 step
#                           7 had it: the context is the thread's own, and
#                           the thread never runs again (its stack is
#                           never off, its capability never deleted)
#   thread-name-freed-early sysdeps/joist/joist-sync.c, pt-thread-start.c:
#                           an ending thread's own name is free in the
#                           table before the kernel's slot is (the delete
#                           is the thread's last instruction): a thread
#                           made meanwhile is given the name and refused
#                           by the kernel
#   sig-state-for-ending    sysdeps/joist/hurdsig.c: a thread that has
#                           deleted its signal state and is still in
#                           htl's table is made another by whoever asks
#                           by its name (pthread_kill): the signal thread
#                           can begin a handler on a thread past its last
#                           store, and the state stays on the list
#   thread-table-past-used  sysdeps/joist/joist-intr.c: a thread's record
#                           is looked for in htl's table as far as the
#                           table is allocated, not as far as it is in
#                           use (Phase 7 step 3's walk): an entry never
#                           set is read as a thread's structure (the
#                           `stacksmain` selftest fails, not `stacks`)
#   sig-state-for-ended     sysdeps/joist/hurdsig.c: the same for a name
#                           whose thread has ended altogether: the state,
#                           and the signal pending in it, wait for the
#                           next thread given the name
#
# Phase 7 step 6 (fork, wait, SIGCHLD; the design's item 7): the faults
# found on the way, each put back (and one of glibc's own on the Hurd,
# stdio-locks-off); each built as programs for the `fork` selftest, which
# must fail with each (stdio-locks-off, fork-siglock-held,
# fork-reused-tcb-kept, fork-turn-wakes-one, fork-turn-siglock-waited and
# fork-ending-unseen by chance, and only on 2 or 4 CPUs: the hand-off's
# findings say how often):
#
#   fork-proc-port-by-index  sysdeps/joist/_Fork.c: the child's process
#                           port given at INIT_PORT_PROC (an index, 3), not
#                           at the cell's name: the child goes on with its
#                           parent's (its getpid is the parent's)
#   fork-sig-global-receiver  sysdeps/joist/hurdsig.c: the child's signal
#                           thread, made again after the caller, is given
#                           htl's mark of a global receiver (its maker
#                           doesn't say it is glibc's own): a signal
#                           to the child can go to its signal thread, which
#                           runs no handler (kill of itself never returns)
#   fork-thread-ids-reused  sysdeps/joist/_Fork.c: the parent's other
#                           threads' records freed at once in the child, so
#                           that its new signal and fault threads take
#                           their IDs (pthread_kill of a parent's thread
#                           finds one)
#   fork-fpu-not-restored   sysdeps/joist/_Fork.c: the child's resume stub
#                           without MXCSR and the x87 control word (the
#                           child runs with the kernel's first FPU state)
#   fork-names-receive-copied  sysdeps/joist/joist-names.c: the plan of the
#                           copy takes every receive right's name (the
#                           parent's endpoints in the child's space)
#   stdio-locks-off         sysdeps/joist/pt-setup.c: no _IO_enable_locks
#                           (htl's own behaviour: a program's threads use a
#                           FILE without its lock)
#   fork-siglock-held       sysdeps/joist/_Fork.c: the parent's stop keeps
#                           the siglock while it waits for a thread to
#                           leave its critical section (a thread making or
#                           finding its signal state waits for the siglock
#                           inside one: the fork waits for ever; by chance,
#                           2 or 4 CPUs)
#   fork-dcell-locks-kept   sysdeps/joist/_Fork.c: the child keeps the
#                           descriptors' cells' locks as the parent's
#                           stopped threads held them (the child's use of
#                           the descriptor spins for ever)
#   fork-reused-tcb-kept    sysdeps/joist/pt-thread-alloc.c: a thread
#                           structure htl uses again keeps its freed TCB's
#                           pointer until pt-create.c stores the new one,
#                           with the new kernel thread's name already in
#                           htl's table: the parent's stop reads `crit'
#                           from freed memory and may wait for ever (the
#                           fork test's thread churn; by chance, 2 or 4
#                           CPUs)
#   fork-turn-wakes-one     sysdeps/joist/_Fork.c: the parent's stop lets
#                           the siglock and its state's lock go for a turn
#                           without waking every waiter: the one wake may
#                           go to a thread it stopped, and a waiter inside
#                           a critical section sleeps for ever, the fork
#                           with it (the thread churn; by chance, 2 or 4
#                           CPUs)
#   regs-read-untouched     sysdeps/joist/joist-state.h: a thread's
#                           registers read into a buffer not written first
#                           (__joist_touch): after a fork the reader's
#                           stack page is read-only and the kernel refuses
#                           the read (thread_get_state; pthread_create's
#                           thread_set_state, its assertion): the fork
#                           test's register reader is refused about once
#                           a fork (run on 2 CPUs under KVM)
#   regs-touch-once         sysdeps/joist/joist-sys.h: such a read (and a
#                           reply's) made once after its touch, not again
#                           when a fork came between the touch and the
#                           call (E_RANGE): the reader is refused some
#                           times a boot (2 CPUs under KVM)
#   fork-turn-siglock-waited  sysdeps/joist/_Fork.c: the parent's stop
#                           takes the siglock back after a turn by a wait,
#                           with no back-off: the signal thread, let run,
#                           takes it and waits for htl's table's lock,
#                           which the fork holds (a mutex on the Hurd;
#                           the thread churn; by chance, 2 or 4
#                           CPUs)
#   fork-ending-unseen      sysdeps/joist/_Fork.c: the parent's stop
#                           doesn't wait for threads ending: one past
#                           htl's MACH_PORT_DEAD mark, suspended under the
#                           name read before it, holds the names lock seen
#                           by nobody, and the fork waits for that lock
#                           for ever (the thread churn; by chance, 4 CPUs
#                           emulated)
#   fork-ending-waited      sysdeps/joist/_Fork.c: the stop waits for an
#                           ending thread with no back-off: one waits for
#                           htl's table's lock, which the fork holds (the
#                           thread churn, 2 CPUs under KVM)
#   fork-ending-not-drained sysdeps/joist/_Fork.c: the back-off takes
#                           htl's table's lock again at once: the ending
#                           thread woken for it never gets it (an unlock
#                           wakes, it doesn't hand over; the thread churn,
#                           2 CPUs under KVM)
#   sigwait-chld-undecoded  sysdeps/joist/sigtimedwait.c: SIGCHLD's siginfo
#                           from sigtimedwait (pending, or waited for)
#                           without procstub's pid, status and code
#   procstub-setpgrp-silent user/procstub/proctab.c: proc_setpgrp sends no
#                           msg_proc_newids to the process it moved (both
#                           marks gone: its own, and ids_after's for a
#                           changed group; the Hurd's setpgid (0, ...)
#                           waits for one: the child's setpgid never
#                           returns; the host test catches it too:
#                           setpgrp-not-told). (Removing the first alone,
#                           as first written, changes only a setpgid to
#                           the group a process already has, which the
#                           fork selftest doesn't make: it survived.)
#   procstub-held-kept      user/procstub/procstub.c: a held request's slot
#                           (a blocking wait's reply, a proc_getmsgport)
#                           stays taken once it is answered or dropped:
#                           the fork selftest's waiter test, 70 waiters
#                           killed in waitpid, runs past the 64 slots.
#                           (The drop's alone, as first written, is
#                           covered by waits_check, which answers a dead
#                           waiter's held wait (ECHILD) and frees its
#                           slot: it survived.)
#
# And three of sysdeps/joist/getcwd.c's leaks (Phase 7 step 4's faults 3
# and 4), built only with GETCWD_LEAK_MUTANTS=1 in the environment or when
# named (each is a glibc build more, and step 4's tests have not changed
# since they were shown caught):
#
#   getcwd-root-identity-leaks  the root's io_identity failing returns
#                           with the array: the `glibc` selftest must fail
#                           (a program with no root directory; `stubfs`
#                           doesn't reach it)
#   getcwd-dir-identity-leaks   the directory's io_identity failing
#                           returns with the array: `stubfs` must fail (a
#                           walk from a null port; `glibc` doesn't reach
#                           it)
#   getcwd-lose-leaks       `lose' frees the array only when SIZE was 0:
#                           `stubfs` must fail
#
# The two bugs of stubfs (its three mutants) are
# user/stubfs/test/mutations.txt's (which the host test catches: make -C
# user/stubfs/test mutate); fd-read.c and getcwd.c have no host test, so
# glibc's two mutants are caught here alone.
#
# Phase 7 step 7 (exec and posix_spawn; the hand-off's list): the six
# injected bugs the hand-off names (one of them two ways) and three more;
# each built as programs
# for the `exec` selftest, which must fail with each:
#
#   exec-return-point-early  sysdeps/joist/hurdexec.c: proc_reassign before
#                           the new program is built, not after (an exec
#                           that then fails has given its process to a
#                           task it cancels)
#   exec-builder-kept       user/execstub/execstub.c: execstub keeps its
#                           reference to the builder when it answers
#   exec-cloexec-ignored    sysdeps/joist/hurdexec.c: a descriptor marked
#                           FD_CLOEXEC is given to the new program
#   exec-names-left-fixed   sysdeps/joist/hurdstartup.c: __jn_inherit not
#                           called: the names the new program was given
#                           past the start-up ones are no names of its
#                           table at all (its working directory, its
#                           process port: nothing of it works)
#   exec-names-inherited-fixed  sysdeps/joist/joist-names.c: __jn_inherit
#                           makes them start-up names, with no references
#                           counted and never deleted: everything works,
#                           but closing the last descriptor of an open
#                           doesn't reach the server (stubfs keeps an
#                           unlinked file's node)
#   exec-reassign-keeps-msgport  user/procstub (proctab.c, procstub.c):
#                           proc_reassign keeps the old program's message
#                           port (a signal sent after the point of no
#                           return goes to the old program's)
#   exec-stubfs-waits       user/stubfs/stubfs.c: file_exec_paths' serving
#                           thread waits for execstub's answer (execstub
#                           reads the file from that very thread)
#   spawn-mark-exec-missing  sysdeps/joist/spawni.c: posix_spawn doesn't
#                           tell procstub that the child has called exec
#   exec-bit-unchecked      user/stubfs/stubfs.c: file_exec_paths runs a
#                           file with no execute bit
#   exec-old-threads-run    sysdeps/joist/hurdexec.c: the old program's
#                           other threads are not stopped at the point of
#                           no return
#
# stubfs's limits for file_exec_paths (p7-exec3); each built as programs
# for the `execlimits` selftest, which must fail with each:
#
#   exec-waiting-unbounded  user/stubfs/stubfs.c: no EAGAIN however many
#                           requests are unanswered
#   exec-waiting-nine       ... EXEC_WAITING 9: a ninth waits
#   exec-waiting-seven      ... EXEC_WAITING 7: the eighth is refused
#   exec-waiting-never-freed  ... an answered request still counts as
#                           waiting
#   exec-call-20s           tools/phase7/stubs.sh: stubfs's call to the
#                           exec server bounded by 20 s, not 10
#                           (STUBFS_EXEC_WAIT_MS)
#   exec-call-5s            ... by 5 s
#
# Phase 7 step 7, p7-exec4 (glibc's global signal state's lock left held;
# p7-trace's question 2): the mark of a receiver of the process's signals
# changed on a signal state already on the list, as it was for each of
# glibc's own two threads that are made late. Each is built with the
# tests' meeting at the thread's start (JOIST_SIG_TEST_PAUSE,
# sysdeps/joist/joist-thread.h: the signal thread is made to wait for the
# state's lock inside _hurd_sigstate_lock while the starting thread holds
# it), which makes the signal thread meet the change every time a signal
# to the process is pending just then; without it the hang came once in
# 25 to 100 boots:
#
#   sig-fault-mark-after-listing  sysdeps/joist/hurdfault.c: the fault
#                           thread is made a receiver like any thread and
#                           takes the mark off its own state when it
#                           starts (the `exec` selftest: a kill during an
#                           exec never returns)
#   sig-itimer-mark-after-listing  sysdeps/joist/setitimer.c: the same for
#                           the itimer thread (the `signals` selftest:
#                           its first test, signals to the process while
#                           the itimer thread starts, never ends)
#
# and a build that is no mutant, made only when named: the meeting alone,
# in both threads, with which every selftest must still pass:
#
#   sig-pause-only          sysdeps/joist/joist-thread.h
#
# Phase 7 step 8 (the client-recovery skeleton; the plan's step 8, item
# 6): the pure part's mutations are glibc/test/mutations.txt's (rc-*,
# tbl-*); these are of the glue, which no host test reaches; each built as
# programs for the `recover` selftest, which must fail with each:
#
#   recover-read-offset-dropped  sysdeps/joist/fd-read.c: the offset of
#                           io_read's reply not given to the record
#   recover-write-offset-dropped  sysdeps/joist/fd-write.c: io_write's
#   recover-seek-offset-dropped  sysdeps/joist/lseek64.c: io_seek's
#   recover-close-keeps-record  sysdeps/joist/fd-close.c: close doesn't
#                           let the description's record go
#   recover-open-no-stat    sysdeps/joist/joist-recover.c: no io_stat at
#                           the open (no st_ino, no st_gen in the record)
#   recover-gone-error-raw  sysdeps/joist/joist-recover.c: a descriptor's
#                           RPC that finds its server gone returns the
#                           Mach error as it was (EIEIO to the program)
#   recover-cwd-error-raw   sysdeps/joist/joist-recover.c: the same for
#                           the current directory's
#   recover-stubfs-read-offset-old  user/stubfs/stubfs.c: io_read's reply
#                           carries the file pointer as it was before the
#                           read
#   recover-stubfs-write-offset-old  user/stubfs/stubfs.c: io_write's
#
# Phase 7 step 9 (the exit program's finds, each mend's mutant, the fault
# put back). The first two built as programs for the `stubfs` selftest,
# the third for `exec`, which must fail with each; and every mutant's set
# now has the exit program too (exitprog.elf: a glibc mutant's linked with
# its glibc), for the `exitprog` selftest, which measures what it sees of
# each:
#
#   mmap-shared-read-object  sysdeps/joist/mmap.c: a MAP_SHARED mapping
#                           made to read takes the read-only object though
#                           the file is open to write (mprotect can never
#                           open it to writes)
#   vm-protect-refusal-raw  sysdeps/joist/joist-vm.c: mm's refusal of W
#                           for a shared file's pages goes back as it is
#                           (mprotect: errno 1, not EACCES)
#   startup-names-after-hooks  sysdeps/joist/init-first.c, hurdstartup.c:
#                           exec's names entered in libc's table in
#                           _hurd_startup, after the pre-init hooks and
#                           their RPC (a new program's IPC buffers are
#                           vm_allocate's pages: a fork, then waitpid at
#                           once, loses proc_wait's reply)
#   stop-thread-cell-lock-ignored  sysdeps/joist/hurdsig.c: a thread is
#                           left stopped for the process's end with a port
#                           cell's lock held, as until step 9: the signal
#                           thread waits for the lock in _hurd_exit and the
#                           process never ends (the fork selftest's "a
#                           child whose six threads ..." on 1 CPU; on
#                           more, under KVM, not caught)
#
# Phase 7 step 9's follow-up (a kill's sender in its signal's code; a wait
# answered after the child's SIGCHLD): the first four must fail the
# `signals` selftest, the last two the `fork` selftest:
#
#   kill-sender-not-sent    sysdeps/joist/kill.c: kill sends SI_USER and
#                           no pid, as until 2026-12-31 (si_pid is -1)
#   siginfo-sender-not-read  sysdeps/joist/joist-sigframe.h: a kill's code
#                           is not read for a siginfo_t (a handler's
#                           si_code is the raw code, si_pid -1)
#   sigwait-sender-not-read  sysdeps/joist/sigtimedwait.c: sigwaitinfo's
#                           and sigtimedwait's siginfo_t without the
#                           sender (a handler's has it)
#   sig-sender-in-preemptors-code  sysdeps/joist/hurdsig.c: the code a
#                           preemptor's range is held against is the one
#                           with the sender in it (a preemptor for SI_USER
#                           misses a kill's signal)
#   procstub-wait-before-sigchld  user/procstub/proctab.c: a wait reports
#                           a child before its SIGCHLD was tried, and the
#                           notice that names the child stays, as until
#                           2026-12-31 (without the second part the
#                           notice goes with the report and no SIGCHLD is
#                           sent at all: the selftest's line passes, as
#                           first written, 0 of 9 boots; the fork
#                           selftest's "300 children
#                           ...": with main's procstub 300, 300 and 267
#                           of the 300 SIGCHLDs came after their child's
#                           wait, on 1, 2 and 4 CPUs under KVM; the host
#                           test catches the first part alone:
#                           user/procstub/test/mutations.txt's
#                           chld-wait-before-sigchld)
#   procstub-tried-waits-not-answered  user/procstub/procstub.c: the
#                           notifier doesn't answer the parent's waits
#                           after its post (a wait held for a child that
#                           dies is answered only when something else
#                           happens: the fork selftest stands still)
#
# Phase 7 step 9's second follow-up (a wait interrupted for its own child's
# SIGCHLD is answered with the child); it must fail the `fork` selftest:
#
#   procstub-interrupted-wait-eintr  user/procstub/procstub.c: a held wait
#                           whose caller is interrupted is answered EINTR
#                           whatever its children owe, as until
#                           2027-01-01 (the fork selftest's "300 children
#                           ... waitpid called once for each under a
#                           SIGCHLD handler without SA_RESTART": with
#                           main's procstub EINTR 300, 300 and 300 of 300
#                           on 1, 2 and 4 CPUs under KVM; the host test's
#                           part: user/procstub/test/mutations.txt's
#                           intr-* mutations)
#
# and a build that is no mutant, made only when named, for the measurement
# of what an open costs without its io_stat (with it the `recover`
# selftest fails as with recover-open-no-stat: the file's record has no
# identity and is classed unrecoverable):
#
#   recover-no-stat-at-open  sysdeps/joist/joist-recover.h:
#                           JOIST_RECOVER_STAT_AT_OPEN 0
#
# usage: tools/phase7/mutants.sh GLIBCWORK HURDLIBS BINS OUT
#   GLIBCWORK, HURDLIBS  as tools/phase7/stubs.sh's
#   BINS  the directory with the unmutated glibctest.elf (and its
#         .console.o), stubfs.elf and fsroot.o
#   OUT   OUT/NAME/ gets each mutant's set (glibctest.elf, its .console.o,
#         stubfs.elf, stubfs-extra.elf, procstub.elf, fsroot.o,
#         exitprog.elf): the
#         selftest's GLIBCTEST and STUBFS. OUT/NAME-wg is the copy of
#         GLIBCWORK of each of glibc's mutants.
#   $5... (optional) the mutants to build; without, all ninety-three (the
#         three of getcwd's leaks too with GETCWD_LEAK_MUTANTS=1).
# The working tree is never touched. Then, where QEMU is, from kernel/, for
# each NAME (a build directory of its own, or make keeps the last ELFs):
#   GLIBCTEST=OUT/NAME/glibctest.elf STUBFS=OUT/NAME test/selftest.sh
# or the hand-off's scripts/mutrun.sh, which runs the one selftest (stubfs
# for the first five, signals for step 5's, stacks for step 5, part 2's;
# for getcwd's three the one named above).
set -eu
[ $# -ge 4 ] || { echo "usage: $0 GLIBCWORK HURDLIBS BINS OUT [NAME...]" >&2; exit 2; }
W=$(cd "$1" && pwd)
H=$(cd "$2" && pwd)
BINS=$(cd "$3" && pwd)
mkdir -p "$4"
OUT=$(cd "$4" && pwd)
shift 4
ONLY=" $* "
wanted() { [ "$ONLY" = "  " ] || case $ONLY in *" $1 "*) true ;; *) false ;; esac; }
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)

# FILE's text FIND (exactly once) replaced by REPLACE.
swap() {
    python3 - "$1" "$2" "$3" <<'PY'
import sys
p, a, b = sys.argv[1:]
s = open(p).read()
if s.count(a) != 1:
    sys.exit("mutants.sh: %s: the text to change isn't there once (stale)" % p)
open(p, 'w').write(s.replace(a, b))
PY
}

# A stubfs mutant: a copy of user/stubfs, changed, built by stubs.sh.
stubfs_mutant() { # NAME
    name=$1
    rm -rf "$OUT/$name" "$OUT/$name-src"
    mkdir -p "$OUT/$name"
    cp -r "$repo/user/stubfs" "$OUT/$name-src"
    case $name in
    ro-open-for-writing | ro-write-served)
        swap "$OUT/$name-src/fstree.c" '    if (n->ro && (flags & (FS_WRITE | FS_TRUNC))) {' '    if (0) {'
        [ "$name" = ro-open-for-writing ] ||
            swap "$OUT/$name-src/fstree.c" '    if (n->ro) {
        return EACCES; /* the read-only part (the design'"'"'s item 4) */
    }
    if (cnt == 0) {' '    if (cnt == 0) {' ;;
    dotdot-out-of-the-root)
        swap "$OUT/$name-src/fstree.c" '            at = at == FS_ROOT ? FS_ROOT : nodes[at].parent;' \
            '            at = nodes[at].parent;' ;;
    esac
    STUBFS_SRC="$OUT/$name-src" sh "$here/stubs.sh" "$W" "$H" "$OUT/$name" > "$OUT/$name/stubs.log" 2>&1 ||
        { echo "$name: DID NOT BUILD ($OUT/$name/stubs.log)"; return 1; }
    cp "$BINS/glibctest.elf" "$BINS/glibctest.elf.console.o" "$OUT/$name/"
    echo "$name: built in $OUT/$name"
}

# A procstub mutant: a copy of user/procstub, FILE changed, built by
# stubs.sh (with the unmutated stubfs beside it).
procstub_mutant() { # NAME FILE FIND REPLACE [FIND REPLACE]... (one file)
    name=$1
    rm -rf "$OUT/$name" "$OUT/$name-src"
    mkdir -p "$OUT/$name"
    cp -r "$repo/user/procstub" "$OUT/$name-src"
    f="$OUT/$name-src/$2"
    shift 2
    while [ $# -ge 2 ]; do
        swap "$f" "$1" "$2" || return 1
        shift 2
    done
    PROCSTUB_SRC="$OUT/$name-src" sh "$here/stubs.sh" "$W" "$H" "$OUT/$name" > "$OUT/$name/stubs.log" 2>&1 ||
        { echo "$name: DID NOT BUILD ($OUT/$name/stubs.log)"; return 1; }
    cp "$BINS/glibctest.elf" "$BINS/glibctest.elf.console.o" "$OUT/$name/"
    echo "$name: built in $OUT/$name"
}

# A mutant of a stub's (stubfs, procstub or execstub): a copy of its
# directory, changed (each FILE FIND REPLACE), built by stubs.sh with the
# unmutated others beside it.
stub_mutant() { # NAME STUB FILE FIND REPLACE [FILE FIND REPLACE]...
    name=$1 which=$2
    rm -rf "$OUT/$name" "$OUT/$name-src"
    mkdir -p "$OUT/$name" "$OUT/$name-src/user" "$OUT/$name-src/kernel"
    # (The copy where the repository has it: execstub is built with
    # ../../kernel/elf/elf.c.)
    cp -r "$repo/user/$which" "$OUT/$name-src/user/$which"
    cp -r "$repo/kernel/elf" "$OUT/$name-src/kernel/elf"
    src="$OUT/$name-src/user/$which"
    shift 2
    while [ $# -ge 3 ]; do
        swap "$src/$1" "$2" "$3" || return 1
        shift 3
    done
    case $which in
    stubfs) STUBFS_SRC="$src" sh "$here/stubs.sh" "$W" "$H" "$OUT/$name" > "$OUT/$name/stubs.log" 2>&1 ;;
    procstub) PROCSTUB_SRC="$src" sh "$here/stubs.sh" "$W" "$H" "$OUT/$name" > "$OUT/$name/stubs.log" 2>&1 ;;
    execstub) EXECSTUB_SRC="$src" sh "$here/stubs.sh" "$W" "$H" "$OUT/$name" > "$OUT/$name/stubs.log" 2>&1 ;;
    esac || { echo "$name: DID NOT BUILD ($OUT/$name/stubs.log)"; return 1; }
    cp "$BINS/glibctest.elf" "$BINS/glibctest.elf.console.o" "$OUT/$name/"
    echo "$name: built in $OUT/$name"
}

# hurdsig.c's line that turns its tests' build on (JOIST_SIG_CHECK_STATES).
CHECK_OFF='/* #define JOIST_SIG_CHECK_STATES 1 */'
CHECK_ON='#define JOIST_SIG_CHECK_STATES 1'

# A mutant of glibc: GLIBCWORK copied, FILE of sysdeps/joist changed there
# (FIND, exactly once, replaced by REPLACE; then each further FILE FIND
# REPLACE), glibc made again and installed, glibctest linked with it.
# MUTANT_STOPS=check: the link's check (sigreturn-check.sh) must stop it.
glibc_mutant() { # NAME FILE FIND REPLACE [FILE FIND REPLACE]...
    name=$1
    M=$OUT/$name-wg
    rm -rf "$OUT/$name" "$M"
    mkdir -p "$OUT/$name"
    cp -a "$W" "$M"
    # (The copy's own paths: its build was configured in $W.  Each file's
    # time kept, and Joist's sources copied only where they differ (Phase
    # 7 step 9): make then makes again what the mutant changes and no
    # more.  With new times on config.make, on every dependency file and
    # on all of sysdeps/joist, each mutant rebuilt the whole of glibc.)
    python3 - "$W" "$M" "$repo/glibc/sysdeps/joist" <<'PY' || return 1
import os, sys
w, m, joist = sys.argv[1:]
a, b = w.encode(), m.encode()
for top in (os.path.join(m, 'build'), os.path.join(m, 'bin')):
    for root, dirs, files in os.walk(top):
        for f in files:
            p = os.path.join(root, f)
            if os.path.islink(p):
                continue
            with open(p, 'rb') as fh:
                data = fh.read()
            if b'\0' in data[:4096] or a not in data:
                continue
            st = os.stat(p)
            with open(p, 'wb') as fh:
                fh.write(data.replace(a, b))
            os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns))
dst = os.path.join(m, 'src', 'glibc-2.43', 'sysdeps', 'joist')
for root, dirs, files in os.walk(joist):
    rel = os.path.relpath(root, joist)
    os.makedirs(os.path.join(dst, rel), exist_ok=True)
    for f in files:
        s, d = os.path.join(root, f), os.path.join(dst, rel, f)
        with open(s, 'rb') as fh:
            data = fh.read()
        try:
            with open(d, 'rb') as fh:
                same = fh.read() == data
        except OSError:
            same = False
        if not same:
            with open(d, 'wb') as fh:
                fh.write(data)
PY
    shift
    while [ $# -ge 3 ]; do
        swap "$M/src/glibc-2.43/sysdeps/joist/$1" "$2" "$3" || return 1
        # (A header: every file of Joist's made again. glibc's objects of
        # the RPC stubs, Joist's RPC_*.c among them, have no dependency
        # files (mach/ and hurd/ keep only .o.dt), so make wouldn't see a
        # header change and would keep the old object: seen, p7-fork2.)
        case $1 in *.h) touch "$M"/src/glibc-2.43/sysdeps/joist/*.c ;; esac
        shift 3
    done
    (cd "$M/build" && make -k -j"${MUTATE_JOBS:-4}" > "$OUT/$name/make.log" 2>&1) ||
        { echo "$name: glibc DID NOT BUILD ($OUT/$name/make.log)"; return 1; }
    (cd "$M/build" && make -k install DESTDIR="$M/sysroot" > "$OUT/$name/install.log" 2>&1) ||
        { echo "$name: glibc's install failed ($OUT/$name/install.log)"; return 1; }
    if [ "${MUTANT_STOPS:-}" = check ]; then
        if sh "$repo/tools/phase5/glibc-test.sh" "$M" "$OUT/$name/glibctest.elf" > "$OUT/$name/glibctest.log" 2>&1; then
            echo "$name: BUILT: the build's check missed it (SURVIVED)"
            return 1
        fi
        grep -q '^sigreturn-check: FAILED' "$OUT/$name/glibctest.log" ||
            { echo "$name: glibctest DID NOT BUILD, and not by the check ($OUT/$name/glibctest.log)"; return 1; }
        echo "$name: caught: the build stopped at its check: $(grep -A1 '^sigreturn-check: FAILED' "$OUT/$name/glibctest.log" | tail -1 | sed 's/^ *//')"
        return 0
    fi
    sh "$repo/tools/phase5/glibc-test.sh" "$M" "$OUT/$name/glibctest.elf" > "$OUT/$name/glibctest.log" 2>&1 ||
        { echo "$name: glibctest DID NOT BUILD ($OUT/$name/glibctest.log)"; return 1; }
    cp "$BINS/stubfs.elf" "$BINS/stubfs-extra.elf" "$BINS/procstub.elf" "$BINS/execstub.elf" "$BINS/fsroot.o" "$OUT/$name/"
    # The exit program (Phase 7 step 9) with the mutant's glibc.
    sh "$here/exitprog.sh" "$M" "$OUT/$name" > "$OUT/$name/exitprog.log" 2>&1 ||
        { echo "$name: exitprog DID NOT BUILD ($OUT/$name/exitprog.log)"; return 1; }
    echo "$name: built in $OUT/$name"
}

r=0
! wanted ro-open-for-writing || stubfs_mutant ro-open-for-writing || r=1
! wanted ro-write-served || stubfs_mutant ro-write-served || r=1
! wanted dotdot-out-of-the-root || stubfs_mutant dotdot-out-of-the-root || r=1
! wanted read-not-looping || glibc_mutant read-not-looping fd-read.c '  while (done < *nbytes);' '  while (0);' || r=1
! wanted getcwd-root-unchecked || glibc_mutant getcwd-root-unchecked getcwd.c '      if (file_namep == file_name)
' '      if (0)
' || r=1
# Phase 7 step 5.
! wanted sig-fpu-not-saved || glibc_mutant sig-fpu-not-saved trampoline.c '      scp->xstate = xs;
      scp->sc_fpused = 0;
' '      scp->xstate = NULL;
      state->basic.r12 = 0;
      scp->sc_fpused = 0;
' || r=1
! wanted sig-mark-never-posted || glibc_mutant sig-mark-never-posted joist-intr.c '  mach_port_t port = __joist_sig_poll_port;
  if (port == MACH_PORT_NULL)
    return;
' '  mach_port_t port = __joist_sig_poll_port;
  if (1 || port == MACH_PORT_NULL)
    return;
' || r=1
! wanted sig-in-critical-section || glibc_mutant sig-in-critical-section joist-intr.c '  if (crit != 0)
    goto defer;

  if (in_wait != 0)
' '  if (in_wait != 0)
' || r=1
! wanted sig-restart-ignored || glibc_mutant sig-restart-ignored joist-intr.c '  if (!restart)
    __atomic_store_n (&rec->intr_port, 0, __ATOMIC_RELAXED);
' '  (void) restart;
  __atomic_store_n (&rec->intr_port, 0, __ATOMIC_RELAXED);
' || r=1
! wanted sig-cancel-lock-ignored || glibc_mutant sig-cancel-lock-ignored joist-intr.c '  int held = hold != NULL && __atomic_load_n (hold, __ATOMIC_RELAXED) != 0;
' '  int held = 0;
  (void) hold;
' || r=1
! wanted procstub-stop-unchecked || procstub_mutant procstub-stop-unchecked proctab.c '    if (signo < 1 || signo > PT_MAX_SIGNO) {
        return t->e.einval;
    }
' '' || r=1
# Phase 7 step 5, the faults found in review.
! wanted sig-lock-wait-looks || glibc_mutant sig-lock-wait-looks joist-sync.c \
    '      int look = t->in_wait != 0 && t->crit == 0 && t->in_ipc == 0;' '      int look = t->in_wait != 0;' || r=1
! wanted sig-state-released-early || glibc_mutant sig-state-released-early hurdsig.c "$CHECK_OFF" "$CHECK_ON" \
    hurdsig.c '  if (sig_serving)
    {
      ss->next = states_ended;' '  if (0)
    {
      ss->next = states_ended;' || r=1
! wanted sig-ended-signal-dropped || glibc_mutant sig-ended-signal-dropped hurdsig.c "$CHECK_OFF" "$CHECK_ON" \
    hurdsig.c '      __joist_sig_ended_met++;
      if (global && _hurd_sigstate_is_global_rcv (ss))
' '      __joist_sig_ended_met++;
      if (0)
' || r=1
! wanted sig-siglock-no-section || glibc_mutant sig-siglock-no-section hurdsig.c "$CHECK_OFF" "$CHECK_ON" \
    hurdsig.c '  __joist_crit_enter (__joist_thread_self ());
  __mutex_lock (&_hurd_siglock);' '  __mutex_lock (&_hurd_siglock);' \
    hurdsig.c '  __mutex_unlock (&_hurd_siglock);
  __joist_crit_leave (__joist_thread_self ());' '  __mutex_unlock (&_hurd_siglock);' || r=1
! wanted sig-queued-poll-marked || glibc_mutant sig-queued-poll-marked joist-intr.c \
    '	  && st == JOIST_RS_BLOCKED_SEND)
	goto wait;' '	  && st == JOIST_RS_BLOCKED_SEND)
	goto defer;' || r=1
! wanted sigtimedwait-overflow || glibc_mutant sigtimedwait-overflow sigtimedwait.c \
    '      if (timeout && (uint64_t) timeout->tv_sec <= JOIST_SIGWAIT_LONGEST)' '      if (timeout)' || r=1
! wanted sigtimedwait-no-einval || glibc_mutant sigtimedwait-no-einval sigtimedwait.c '  if (timeout != NULL
      && (timeout->tv_sec < 0' '  if (0 && timeout != NULL
      && (timeout->tv_sec < 0' || r=1
! wanted sig-fxrstor-32 || glibc_mutant sig-fxrstor-32 sigreturn.c \
    'asm volatile("fxrstor64 (%0)"' 'asm volatile("fxrstor (%0)"' || r=1
! wanted thread-end-notification-first || glibc_mutant thread-end-notification-first pt-thread-terminate.c \
    '      __joist_ipc_free (rec);
      err = __joist_thread_free_last (rec, kernel_thread, keep);' '      __joist_thread_free (rec);
      __joist_ipc_free (rec);
      {
	/* (The names lock once more, as __joist_thread_forget took it
	   there: the wait this mutant is about.  The name stays taken
	   with KEEP, as in the tree.)  */
	struct jn_table *tab_ = __joist_ports_lock ();
	uint32_t type_;
	int known_ = __jn_type (tab_, kernel_thread, &type_) == JN_OK;
	if (known_ && !keep)
	  __jn_unpin (tab_, kernel_thread);
	__joist_ports_unlock ();
	err = known_ ? KERN_SUCCESS : KERN_INVALID_ARGUMENT;
      }' || r=1
! wanted itimer-stop-no-wait || glibc_mutant itimer-stop-no-wait setitimer.c \
    '  if (new != NULL && itimer_posting)' '  if (0 && new != NULL && itimer_posting)' || r=1
! wanted itimer-left-alarm-not-waited || glibc_mutant itimer-left-alarm-not-waited setitimer.c \
    '	  while (__atomic_load_n (&__joist_sig_alarm_waits,' '	  while (0 && __atomic_load_n (&__joist_sig_alarm_waits,' || r=1
! wanted sig-left-alarm-never-gone || glibc_mutant sig-left-alarm-never-gone hurdsig.c \
    '  if (!alarm_left)
    __atomic_store_n' '  if (0)
    __atomic_store_n' || r=1
! wanted sig-hurd-crit-read-early || glibc_mutant sig-hurd-crit-read-early hurdsig.c \
    '	  int crit = 0;
	  int is_fault = fault_served != MACH_PORT_NULL
			 && ss->thread == fault_served;
	  prep = __joist_sig_prepare (ss->thread, rec,
				      (action->sa_flags & SA_RESTART) != 0,
				      is_fault, hurdsig_reply_cb, reply,
				      hold_of (ss),
				      (const unsigned int *)
				      &ss->critical_section_lock);
	  if (prep == JOIST_SIG_DELIVER)
	    crit = __spin_lock_locked (&ss->critical_section_lock);
' '	  int crit = __spin_lock_locked (&ss->critical_section_lock);
	  int is_fault = fault_served != MACH_PORT_NULL
			 && ss->thread == fault_served;
	  prep = __joist_sig_prepare (ss->thread, rec,
				      (action->sa_flags & SA_RESTART) != 0,
				      is_fault, hurdsig_reply_cb, reply,
				      hold_of (ss),
				      (const unsigned int *)
				      &ss->critical_section_lock);
' || r=1
# Phase 7 step 5, part 2.
KEPT_16='#define JOIST_STACKS_KEPT 16u'
KEPT_0='#define JOIST_STACKS_KEPT 0u'
! wanted stack-off-early || glibc_mutant stack-off-early joist-stack.c \
    '  __atomic_store_n (&rec->off, 0, __ATOMIC_RELEASE);
  struct joist_thread *self = idle_enter ();' '  __atomic_store_n (&rec->off, 1, __ATOMIC_RELEASE);
  struct joist_thread *self = idle_enter ();' joist-stack.c "$KEPT_16" "$KEPT_0" || r=1
! wanted stack-idle-off-unread || glibc_mutant stack-idle-off-unread joist-stack.c \
    '  return __atomic_load_n (&r->off, __ATOMIC_ACQUIRE) != 0;' '  return r != NULL;' \
    joist-stack.c "$KEPT_16" "$KEPT_0" || r=1
! wanted stack-no-limit || glibc_mutant stack-no-limit joist-stack.c \
    "$KEPT_16" '#define JOIST_STACKS_KEPT 1000000u' \
    joist-stack.c '#define JOIST_STACKS_KEPT_BYTES (40u << 20)' '#define JOIST_STACKS_KEPT_BYTES ((size_t) 1 << 46)' || r=1
! wanted stack-old-guard-left || glibc_mutant stack-old-guard-left pt-setup.c \
    '      if (rec->guard != 0)
	{
	  /* The old guard accessible again.' '      if (0)
	{
	  /* The old guard accessible again.' || r=1
! wanted stack-guard-no-retry || glibc_mutant stack-guard-no-retry pt-setup.c \
    '	  if (err && __joist_stack_flush () != 0)' '	  if (0 && __joist_stack_flush () != 0)' || r=1
! wanted stack-failed-create-left || glibc_mutant stack-failed-create-left pt-thread-terminate.c \
    '      if (err == KERN_SUCCESS && ours)
	(void) __vm_deallocate' '      if (0 && ours)
	(void) __vm_deallocate' || r=1
! wanted join-no-wait || glibc_mutant join-no-wait pt-join.c \
    '      if (!pthread->stack)
	{
	  unsigned int turns = 0;' '      if (0)
	{
	  unsigned int turns = 0;' || r=1
! wanted sc-kept-deleted || glibc_mutant sc-kept-deleted joist-sync.c \
    '  if (kept_n < kept_cap)
    kept_sc[kept_n++] = (struct joist_sc_kept) { sc, thread };
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
}
rtld_hidden_def (__joist_sc_keep)' '  if (kept_n < 16)
    {
      kept_sc[kept_n++] = (struct joist_sc_kept) { sc, thread };
      sc = 0;
    }
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
  if (sc != 0)
    unpin (sc);
}
rtld_hidden_def (__joist_sc_keep)' || r=1
! wanted thread-name-freed-early || glibc_mutant thread-name-freed-early joist-sync.c \
    '  if (known && !keep)
    __jn_unpin (tab, thread);' '  if (known)
    __jn_unpin (tab, thread);' \
    pt-thread-start.c '	  if (last != 0)
	    {
	      struct jn_table *t = __joist_ports_lock ();' '	  if (0)
	    {
	      struct jn_table *t = __joist_ports_lock ();' || r=1
! wanted sig-state-for-ending || glibc_mutant sig-state-for-ending hurdsig.c \
    '  return __atomic_load_n (&rec->sig_ended, __ATOMIC_ACQUIRE);' '  return 0;' || r=1
! wanted thread-table-past-used || glibc_mutant thread-table-past-used joist-intr.c \
    '  for (int i = 0; i < GL (dl_pthread_num_threads) && rec == NULL; i++)
    {
      struct __pthread *p = GL (dl_pthread_threads)[i];
      if (p != NULL && p->kernel_thread == thread && p->tcb != NULL)
	rec = &p->tcb->joist;' '  for (int i = 0; i < __pthread_max_threads && rec == NULL; i++)
    {
      struct __pthread *p = GL (dl_pthread_threads)[i];
      if (p != NULL && p->kernel_thread == thread && p->tcb != NULL)
	rec = &p->tcb->joist;' || r=1
! wanted sig-state-for-ended || glibc_mutant sig-state-for-ended hurdsig.c \
    '	return self->sig_making != thread;' '	return 0;' || r=1
MUTANT_STOPS=check
! wanted sig-sse-after-restore || glibc_mutant sig-sse-after-restore joist-sync.c \
    '__joist_gsync_wake_call (mach_port_t task, vm_offset_t addr, unsigned int val,
			 int flags)
{
' '__joist_gsync_wake_call (mach_port_t task, vm_offset_t addr, unsigned int val,
			 int flags)
{
  __asm__ volatile ("pxor %%xmm0, %%xmm0" : : : "xmm0");
' || r=1
MUTANT_STOPS=
# Phase 7 step 6.
! wanted fork-proc-port-by-index || glibc_mutant fork-proc-port-by-index _Fork.c \
    '	  && __joist_sys (JOIST_SYS_CAP_GIVE, n_task, newproc, proc,' \
    '	  && __joist_sys (JOIST_SYS_CAP_GIVE, n_task, newproc, INIT_PORT_PROC,' || r=1
! wanted fork-sig-global-receiver || glibc_mutant fork-sig-global-receiver hurdsig.c \
    '  __joist_thread_self ()->sig_own_thread = 1;
  int cerr = __libc_pthread_create (&thread, NULL, &_hurd_msgport_receive,' \
    '  int cerr = __libc_pthread_create (&thread, NULL, &_hurd_msgport_receive,' || r=1
! wanted fork-thread-ids-reused || glibc_mutant fork-thread-ids-reused _Fork.c \
    '      __pthread_enqueue (&fork_dead_threads, t);' '      __pthread_enqueue (&__pthread_free_threads, t);' || r=1
! wanted fork-fpu-not-restored || glibc_mutant fork-fpu-not-restored _Fork.c \
    '	 "	ldmxcsr 64(%rdi)\n"
	 "	fldcw 68(%rdi)\n"
' '' || r=1
! wanted fork-names-receive-copied || glibc_mutant fork-names-receive-copied joist-names.c \
    '	  c = e->minted && e->refs > 0 && e->set == 0 && e->ep == 0;' '	  c = 1;' || r=1
! wanted stdio-locks-off || glibc_mutant stdio-locks-off pt-setup.c '  _IO_enable_locks ();
' '' || r=1
! wanted fork-siglock-held || glibc_mutant fork-siglock-held _Fork.c \
    '      __spin_unlock (&ss->lock);
      __mutex_unlock (&_hurd_siglock);
      /* Every waiter' '      __spin_unlock (&ss->lock);
      /* Every waiter' _Fork.c \
    '      for (unsigned int tries = 0;; tries++)
	{
' '      for (;;)
	{
' _Fork.c \
    '	  if (__mutex_trylock (&_hurd_siglock))
	    {
	      if (__spin_try_lock (&ss->lock))
		break;
	      __mutex_unlock (&_hurd_siglock);
	    }
	  if (tries >= STOP_TRIES)
	    return 1;
' '	  __spin_lock (&ss->lock);
	  break;
' || r=1
! wanted fork-dcell-locks-kept || glibc_mutant fork-dcell-locks-kept _Fork.c \
    '	__spin_lock_init (&_hurd_dtable[i]->port.lock);
	__spin_lock_init (&_hurd_dtable[i]->ctty.lock);' '	;' || r=1
! wanted fork-reused-tcb-kept || glibc_mutant fork-reused-tcb-kept pt-thread-alloc.c \
    '  thread->tcb = NULL;
' '' || r=1
! wanted fork-turn-wakes-one || glibc_mutant fork-turn-wakes-one _Fork.c \
    '      lll_wake (ss->lock, GSYNC_BROADCAST);
      lll_wake (*(int *) &_hurd_siglock, GSYNC_BROADCAST);
' '' || r=1
! wanted fork-turn-siglock-waited || glibc_mutant fork-turn-siglock-waited _Fork.c \
    '      for (unsigned int tries = 0;; tries++)
	{
' '      for (;;)
	{
' _Fork.c \
    '	  if (__mutex_trylock (&_hurd_siglock))
	    {
	      if (__spin_try_lock (&ss->lock))
		break;
	      __mutex_unlock (&_hurd_siglock);
	    }
	  if (tries >= STOP_TRIES)
	    return 1;
' '	  __mutex_lock (&_hurd_siglock);
	  if (__spin_try_lock (&ss->lock))
	    break;
	  __mutex_unlock (&_hurd_siglock);
' || r=1
! wanted fork-ending-unseen || glibc_mutant fork-ending-unseen _Fork.c \
    '      if (__atomic_load_n (&__joist_threads_ending, __ATOMIC_SEQ_CST) != 0)
' '      if (0)
' || r=1
! wanted fork-ending-waited || glibc_mutant fork-ending-waited _Fork.c \
    '	  if (ending >= STOP_ENDING)
' '	  if (ending >= STOP_ENDING && 0)
' || r=1
! wanted fork-ending-not-drained || glibc_mutant fork-ending-not-drained _Fork.c \
    '	       drain < STOP_DRAIN
' '	       0 && drain < STOP_DRAIN
' || r=1
! wanted regs-read-untouched || glibc_mutant regs-read-untouched joist-state.h \
    '      __joist_touch (j, sizeof *j);	/* after a fork (joist-sys.h) */
' '' || r=1
! wanted regs-touch-once || glibc_mutant regs-touch-once joist-sys.h \
    '#define JOIST_TOUCH_TRIES	4' '#define JOIST_TOUCH_TRIES	1' || r=1
! wanted sigwait-chld-undecoded || glibc_mutant sigwait-chld-undecoded sigtimedwait.c \
    '      joist_sig_info (w->signo, detail->code, info);
' '      if (joist_sigcode_kill_pid (detail->code) != 0)
	joist_sig_info (w->signo, detail->code, info);
' sigtimedwait.c '		joist_sig_info (signo, code, info);
' '		if (joist_sigcode_kill_pid (code) != 0)
		  joist_sig_info (signo, code, info);
' || r=1
! wanted procstub-setpgrp-silent || procstub_mutant procstub-setpgrp-silent proctab.c \
    '    p->newids = 1; /* (told even if its group is the same, as the Hurd'"'"'s) */
    p->ids_late = 0;
    ids_after(t, &b);
' '' || r=1
! wanted procstub-held-kept || procstub_mutant procstub-held-kept procstub.c \
    '                __joist_mig_reply_drop(held[h].reply);
                held[h].kind = HELD_FREE;' '                __joist_mig_reply_drop(held[h].reply);' \
    '    (void)__joist_mig_reply_held(held[h].reply, &out_msg);
    held[h].kind = HELD_FREE;' '    (void)__joist_mig_reply_held(held[h].reply, &out_msg);' || r=1
# Phase 7 step 7.
! wanted exec-return-point-early || glibc_mutant exec-return-point-early hurdexec.c \
    '	proof = __joist_newtask_proof (&nt);
	if (proof == MACH_PORT_NULL)
	  err = EAGAIN;
' '	(void) 0;
' hurdexec.c '	    err = __proc_reassign (ports[INIT_PORT_PROC], proof);
' '	    err = 0;
' hurdexec.c '    err = __joist_newtask (&nt);
    if (!err)
      err = __joist_exec_into (&nt, file, 0, path, abspath,' '    err = __joist_newtask (&nt);
    if (!err)
      {
	proof = __joist_newtask_proof (&nt);
	err = (proof == MACH_PORT_NULL ? EAGAIN
	       : __proc_reassign (ports[INIT_PORT_PROC], proof));
      }
    if (!err)
      err = __joist_exec_into (&nt, file, 0, path, abspath,' || r=1
! wanted exec-builder-kept || stub_mutant exec-builder-kept execstub execstub.c \
    '    if (MACH_PORT_VALID(oldtask)) {
        (void)mach_port_deallocate(mach_task_self(), oldtask);
    }
' '' || r=1
! wanted exec-cloexec-ignored || glibc_mutant exec-cloexec-ignored hurdexec.c \
    '	  if (d->flags & FD_CLOEXEC)
' '	  if (0)
' || r=1
! wanted exec-names-left-fixed || glibc_mutant exec-names-left-fixed hurdstartup.c \
    '  (void) __jn_inherit (t, (uint32_t *) d->portarray, d->portarraysize);
  (void) __jn_inherit (t, (uint32_t *) d->dtable, d->dtablesize);
' '' || r=1
! wanted exec-names-inherited-fixed || glibc_mutant exec-names-inherited-fixed joist-names.c \
    '      e->kind = JN_SEND;	/* an ordinary right, counted */' '      e->kind = JN_FIXED;' \
    joist-names.c '      if (e->kind == JN_SEND)
	{
	  /* Named again: one more reference (a descriptor opened twice).  */' '      if (e->kind == JN_FIXED)
	{
	  /* Named again: one more reference (a descriptor opened twice).  */' || r=1
! wanted exec-reassign-keeps-msgport || stub_mutant exec-reassign-keeps-msgport procstub proctab.c \
    '    p->fresh = 1; /* until the new program'"'"'s proc_setmsgport */
' '' procstub.c '    tasks[i] = newtask; /* kept */
    if (MACH_PORT_VALID(msgports[i])) {
        mach_port_deallocate(mach_task_self(), msgports[i]);
    }
    msgports[i] = MACH_PORT_NULL;
' '    tasks[i] = newtask; /* kept */
' || r=1
! wanted exec-stubfs-waits || stub_mutant exec-stubfs-waits stubfs stubfs.c \
    '        return MIG_NO_REPLY; /* the builder is the job'"'"'s now */
' '        for (;;) {
            pthread_mutex_lock(&lock);
            unsigned waiting = exec_waiting;
            pthread_mutex_unlock(&lock);
            if (waiting == 0) {
                break;
            }
            usleep(1000);
        }
        return MIG_NO_REPLY;
' || r=1
! wanted spawn-mark-exec-missing || glibc_mutant spawn-mark-exec-missing spawni.c \
    '      (void) __proc_mark_exec (proc);
' '' || r=1
! wanted exec-bit-unchecked || stub_mutant exec-bit-unchecked stubfs stubfs.c \
    '    } else if (!S_ISREG(n->mode) || !(n->mode & S_IXUSR)) {' '    } else if (!S_ISREG(n->mode)) {' || r=1
! wanted exec-old-threads-run || glibc_mutant exec-old-threads-run hurdexec.c \
    '      if (MACH_PORT_VALID (kt) && kt != me)
	(void) __joist_sys (JOIST_SYS_THREAD_SUSPEND, kt, 0, 0, 0, NULL);
' '      (void) kt;
' || r=1
! wanted exec-waiting-unbounded || stub_mutant exec-waiting-unbounded stubfs stubfs.c \
    '    } else if (exec_waiting >= EXEC_WAITING) {' '    } else if (0) {' || r=1
! wanted exec-waiting-nine || stub_mutant exec-waiting-nine stubfs stubfs.c \
    '#define EXEC_WAITING 8u' '#define EXEC_WAITING 9u' || r=1
! wanted exec-waiting-seven || stub_mutant exec-waiting-seven stubfs stubfs.c \
    '#define EXEC_WAITING 8u' '#define EXEC_WAITING 7u' || r=1
! wanted exec-waiting-never-freed || stub_mutant exec-waiting-never-freed stubfs stubfs.c \
    '        exec_waiting--;
' '' || r=1
! wanted exec-call-20s || STUBFS_EXEC_WAIT_MS=20000 stub_mutant exec-call-20s stubfs || r=1
! wanted exec-call-5s || STUBFS_EXEC_WAIT_MS=5000 stub_mutant exec-call-5s stubfs || r=1
PAUSE_OFF='/* #define JOIST_SIG_TEST_PAUSE 1 */'
PAUSE_ON='#define JOIST_SIG_TEST_PAUSE 1'
! wanted sig-fault-mark-after-listing || glibc_mutant sig-fault-mark-after-listing hurdfault.c \
    '  __joist_thread_self ()->sig_own_thread = 1;
  int err = !__libc_pthread_create' '  int err = !__libc_pthread_create' hurdfault.c \
    '  ss->blocked = ~(sigset_t) 0;
  __spin_unlock (&ss->lock);' '  ss->blocked = ~(sigset_t) 0;
  ss->actions[0].sa_handler = SIG_DFL;
  __spin_unlock (&ss->lock);' joist-thread.h "$PAUSE_OFF" "$PAUSE_ON" || r=1
! wanted sig-itimer-mark-after-listing || glibc_mutant sig-itimer-mark-after-listing setitimer.c \
    '	  __joist_thread_self ()->sig_own_thread = 1;
	  int cerr = !__libc_pthread_create' '	  int cerr = !__libc_pthread_create' setitimer.c \
    '  ss->blocked = ~(sigset_t) 0;
  __spin_unlock (&ss->lock);' '  ss->blocked = ~(sigset_t) 0;
  ss->actions[0].sa_handler = SIG_DFL;
  __spin_unlock (&ss->lock);' joist-thread.h "$PAUSE_OFF" "$PAUSE_ON" || r=1
! wanted recover-read-offset-dropped || glibc_mutant recover-read-offset-dropped fd-read.c \
    '  if (!err)
    __joist_recover_offset (port, fp);
' '' || r=1
! wanted recover-write-offset-dropped || glibc_mutant recover-write-offset-dropped fd-write.c \
    '    __joist_recover_offset (port, fp);
' '    (void) fp;
' || r=1
! wanted recover-seek-offset-dropped || glibc_mutant recover-seek-offset-dropped lseek64.c \
    '				       __joist_recover_offset (port, offset);
' '				       (void) 0;
' || r=1
! wanted recover-close-keeps-record || glibc_mutant recover-close-keeps-record fd-close.c \
    '      __joist_recover_unref (fd->port.port);
' '' || r=1
! wanted recover-open-no-stat || glibc_mutant recover-open-no-stat joist-recover.c \
    '  if (JOIST_RECOVER_STAT_AT_OPEN)
    jr_stat (port, &id);
' '  if (0)
    jr_stat (port, &id);
' || r=1
! wanted recover-gone-error-raw || glibc_mutant recover-gone-error-raw joist-recover.c \
    '  err = __joist_recover (port != MACH_PORT_NULL
			 ? jr_find (&jr_tab, port) : NULL, err);
' '  (void) port;
' || r=1
! wanted recover-cwd-error-raw || glibc_mutant recover-cwd-error-raw joist-recover.c \
    '  err = __joist_recover (which == INIT_PORT_CWDIR ? &jr_cwd : &jr_root, err);
' '' || r=1
! wanted recover-stubfs-read-offset-old || stub_mutant recover-stubfs-read-offset-old stubfs stubfs.c \
    '    *cnt = (mach_msg_type_number_t)k;
    if (offset == -1) {
        po->off += (loff_t)k;
    }
    *new_offset = po->off;' '    *cnt = (mach_msg_type_number_t)k;
    *new_offset = po->off;
    if (offset == -1) {
        po->off += (loff_t)k;
    }' || r=1
! wanted recover-stubfs-write-offset-old || stub_mutant recover-stubfs-write-offset-old stubfs stubfs.c \
    '        if (offset == -1) {
            po->off = at + (loff_t)cnt;
        }
        *new_offset = po->off;' '        *new_offset = po->off;
        if (offset == -1) {
            po->off = at + (loff_t)cnt;
        }' || r=1
# Phase 7 step 9.
! wanted mmap-shared-read-object || glibc_mutant mmap-shared-read-object mmap.c \
    '	    if (!copy && wobj != robj
		&& MACH_PORT_VALID (robj) && MACH_PORT_VALID (wobj))' '	    if (0)' || r=1
! wanted vm-protect-refusal-raw || glibc_mutant vm-protect-refusal-raw joist-vm.c \
    '  if (r == 1 && (perms & JV_MM_W) && shared_file_in (t, page, pages))' \
    '  if (0 && shared_file_in (t, page, pages))' || r=1
! wanted startup-names-after-hooks || glibc_mutant startup-names-after-hooks init-first.c \
    '  __joist_startup_names (argptr);
' '' hurdstartup.c '  _hurd_init_dtable = d->dtable;
' '  _hurd_init_dtable = d->dtable;
#ifndef SHARED
  __joist_startup_names (argptr);
#endif
' || r=1
! wanted stop-thread-cell-lock-ignored || glibc_mutant stop-thread-cell-lock-ignored hurdsig.c \
    '	  && !ports_lock_held ())
' '	  )
' || r=1
# Phase 7 step 9's follow-up.
! wanted kill-sender-not-sent || glibc_mutant kill-sender-not-sent kill.c \
    '    return __msg_sig_post (msgport, sig, joist_sigcode_kill (_hurd_pid),
			   refport);' '    return __msg_sig_post (msgport, sig, SI_USER, refport);' || r=1
! wanted siginfo-sender-not-read || glibc_mutant siginfo-sender-not-read joist-sigframe.h \
    '  if (sender != 0)
    {
      si->si_code = SI_USER;
      si->si_pid = sender;
    }
  else if (signo == SIGCHLD' '  if (signo == SIGCHLD' || r=1
! wanted sigwait-sender-not-read || glibc_mutant sigwait-sender-not-read sigtimedwait.c \
    '      joist_sig_info (w->signo, detail->code, info);
' '      if (joist_sigcode_kill_pid (detail->code) == 0)
	joist_sig_info (w->signo, detail->code, info);
      else
	info->si_code = SI_USER;
' sigtimedwait.c '		joist_sig_info (signo, code, info);
' '		if (joist_sigcode_kill_pid (code) == 0)
		  joist_sig_info (signo, code, info);
' || r=1
! wanted sig-sender-in-preemptors-code || glibc_mutant sig-sender-in-preemptors-code hurdsig.c \
    '  d.exc_subcode = joist_sigcode_plain (d.code);
  d.exc = 0;

  /* Post the signal to a global receiver thread' '  d.exc_subcode = d.code;
  d.exc = 0;

  /* Post the signal to a global receiver thread' || r=1
! wanted procstub-wait-before-sigchld || procstub_mutant procstub-wait-before-sigchld proctab.c \
    '        if (c->chld != (interrupted ? PT_CHLD_TRYING : PT_CHLD_NONE)) {
' '        if (interrupted && c->chld != PT_CHLD_TRYING) {
' '            me->notice = 0;
            me->late = 0;
' '' || r=1
! wanted procstub-tried-waits-not-answered || procstub_mutant procstub-tried-waits-not-answered procstub.c \
    '            pt_notice_tried(&table, k, whose);
            waits_check();
        }
    }
    return NULL;' '            pt_notice_tried(&table, k, whose);
        }
    }
    return NULL;' || r=1
! wanted procstub-interrupted-wait-eintr || procstub_mutant procstub-interrupted-wait-eintr procstub.c \
    '                if (held[h].kind == HELD_WAIT &&
' '                if (0 && held[h].kind == HELD_WAIT &&
' || r=1
# (No mutant: only when named.)
named() { [ "$ONLY" != "  " ] && wanted "$1"; }
! named recover-no-stat-at-open || glibc_mutant recover-no-stat-at-open joist-recover.h \
    '# define JOIST_RECOVER_STAT_AT_OPEN 1' '# define JOIST_RECOVER_STAT_AT_OPEN 0' || r=1
! named sig-pause-only || glibc_mutant sig-pause-only joist-thread.h "$PAUSE_OFF" "$PAUSE_ON" || r=1
# Step 4's getcwd leaks: with GETCWD_LEAK_MUTANTS=1, or named.
leak() { [ "$ONLY" != "  " ] && wanted "$1" || { [ "$ONLY" = "  " ] && [ "${GETCWD_LEAK_MUTANTS:-0}" = 1 ]; }; }
! leak getcwd-root-identity-leaks || glibc_mutant getcwd-root-identity-leaks getcwd.c \
    '      /* Joist: the array, if it was allocated here (the original
	 returned with it; fault 4).  Before errno is set.  */
      if (allocated)
	free (file_name);
' '' || r=1
! leak getcwd-dir-identity-leaks || glibc_mutant getcwd-dir-identity-leaks getcwd.c \
    '      /* Joist: and the array (fault 4).  */
      if (allocated)
	free (file_name);
' '' || r=1
! leak getcwd-lose-leaks || glibc_mutant getcwd-lose-leaks getcwd.c '    int saved = errno;
    if (allocated)
      free (file_name);
    cleanup ();' '    int saved = errno;
    if (orig_size == 0)
      free (file_name);
    cleanup ();' || r=1
exit $r
