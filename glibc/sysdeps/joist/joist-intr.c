/* Stopping a thread as the signal thread will, and libports' cancel
   (Phase 7 step 3, the design's items 1 and 2).
   Copyright (C) 2026 Aditya Kale.
   This file is part of the GNU C Library.

   The GNU C Library is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public
   License as published by the Free Software Foundation; either
   version 2.1 of the License, or (at your option) any later version.

   The GNU C Library is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the GNU C Library; if not, see
   <https://www.gnu.org/licenses/>.  */

/* Since 0010's amendment of 2026-12-03 (part 2 of step 3) thread_suspend
   aborts nothing: a thread blocked in a call stays in it, stopped, and
   the call goes on (it is received, answered, its reply delivered into
   the thread's record); the thread stops when it ends.  thread_read_regs
   says where the thread is (the record's spare word, JR_STATE), and
   settles a call that has ended into the record.

   Phase 7 step 5: the signal thread (hurdsig.c) stops a thread it is to
   run a handler on with __joist_sig_prepare, below.
   __joist_thread_interrupt is step 3's, kept for its test (user/glibctest's
   "abort"): suspend; read; in a critical section, mark and resume;
   blocked in an interruptible RPC's Call, interrupt_operation to the
   server first and thread_abort only if no answer comes; else leave it
   stopped.  */

#include <pt-internal.h>
#include <ldsodefs.h>
#include <mach.h>
#include <tls.h>
#include <errno.h>
#include <time.h>
#include <sched.h>
#include <hurd/interrupt.h>
#include "joist-ports.h"
#include "joist-state.h"
#include "joist-intr.h"
#include "joist-sys.h"

/* The Hurd's interrupt timeout (hurd/hurdsig.c), in milliseconds: how
   long interrupt_operation may take, and then how long the thread's own
   Call is given to be answered before it is aborted.  */
extern mach_msg_timeout_t _hurdsig_interrupt_timeout;

struct joist_thread *
__joist_pthread_record (pthread_t id, thread_t *kthread)
{
  struct __pthread *p = __pthread_getid (id);
  if (p == NULL || p->tcb == NULL)
    return NULL;
  if (kthread != NULL)
    *kthread = p->kernel_thread;
  return &p->tcb->joist;
}

/* THREAD's state word (JR_STATE): where it is, as the kernel says; 0 if
   it can't be read.  */
static uint64_t
state_of (thread_t thread)
{
  struct joist_regs j;
  if (joist_regs_read (thread, &j) != KERN_SUCCESS)
    return 0;
  return j.r[JR_STATE];
}

static int
in_call (uint64_t w)
{
  return JOIST_RS_STATE (w) == JOIST_RS_BLOCKED_SEND
	 || JOIST_RS_STATE (w) == JOIST_RS_BLOCKED_REPLY;
}

static uint64_t
now_ns (void)
{
  struct timespec t;
  __clock_gettime (CLOCK_MONOTONIC, &t);
  return (uint64_t) t.tv_sec * 1000000000u + (uint64_t) t.tv_nsec;
}

/* Wait up to MS milliseconds for THREAD (stopped in its Call) to leave
   the Call: 1 if it has (answered: it is suspended with the answer in its
   record), 0 if it is still in it.  The thread is stopped, so nothing
   but the Call's end can change its state meanwhile.  Its state polled:
   first between yields (a server answers an interrupt at once, usually),
   then every millisecond.  */
static int
answered_within (thread_t thread, unsigned int ms)
{
  uint64_t end = now_ns () + (uint64_t) ms * 1000000u;
  for (unsigned int i = 0;; i++)
    {
      if (!in_call (state_of (thread)))
	return 1;
      if (now_ns () >= end)
	return 0;
      if (i < 64)
	__sched_yield ();
      else
	{
	  struct timespec t = { 0, 1000000L };
	  (void) __clock_nanosleep (CLOCK_MONOTONIC, 0, &t, NULL);
	}
    }
}

int
__joist_thread_interrupt (thread_t thread, struct joist_thread *rec,
			  uint32_t *port)
{
  /* Stopped: off its CPU, or if it is in a wait, marked to stop when the
     wait ends, the wait going on.  */
  if (__thread_suspend (thread) != KERN_SUCCESS)
    return -1;
  /* Its record is still (the kernel's entry ordered its last writes
     before this read), or it is blocked in a call, where it writes
     nothing of it.  */
  uint64_t w = state_of (thread);
  uint32_t crit = __atomic_load_n (&rec->crit, __ATOMIC_RELAXED);
  /* The port of the Call it is in, whichever stub's (step 3 recorded
     every RPC's as intr_port; since step 5 that is the interruptible
     ones' alone, and call_port is every one's).  */
  uint32_t p = __atomic_load_n (&rec->call_port, __ATOMIC_RELAXED);
  if (port != NULL)
    *port = p;
  if (crit != 0)
    {
      /* In a critical section: marked, and let go on (its wait, if it is
	 in one, goes on as if nothing had happened); it calls
	 __joist_crit_pending as it leaves the last (joist-thread.h).  */
      __atomic_store_n (&rec->crit_pending, 1, __ATOMIC_RELAXED);
      (void) __thread_resume (thread);
      return JOIST_INTR_DEFERRED;
    }
  if (p != 0 && in_call (w))
    {
      /* Blocked in an RPC's Call, sent or waiting for the reply: the
	 server is asked to end it (the Hurd's _hurdsig_abort_rpcs), and
	 its answer, EINTR or what it finished, is the RPC's.  Only if none
	 comes is the Call aborted (EINTR, the server's late answer lost).
	 Resumed either way: the RPC returns, as on the Hurd before the
	 handler runs.  */
      int r;
      kern_return_t ir = __interrupt_operation (p, _hurdsig_interrupt_timeout);
      if (answered_within (thread, ir == KERN_SUCCESS
				   ? _hurdsig_interrupt_timeout : 0))
	r = JOIST_INTR_ANSWERED;
      else
	{
	  (void) __thread_abort (thread);
	  r = JOIST_INTR_ABORTED;
	}
      (void) __thread_resume (thread);
      return r;
    }
  /* Left suspended (or stopped in a wait that isn't an RPC's: a lock, a
     sleep, a receive), for the caller to run a handler on it, then
     resume it.  JOIST_INTR_IN_RPC: about to make an RPC or just back
     from one (its port recorded, but not in the Call).  */
  return p != 0 ? JOIST_INTR_IN_RPC : JOIST_INTR_STOPPED;
}

/* The record of the thread whose kernel thread is THREAD, or NULL.
   htl's table is walked as far as it is in use (dl_pthread_num_threads),
   not as far as it is allocated (__pthread_max_threads): __pthread_alloc
   sets an entry only when it gives the slot out, and a table it has
   grown is malloc's memory beyond that, not zeros.  (Phase 7 step 5,
   part 2: both walks went to __pthread_max_threads and read such an
   entry as a thread's structure once a program had had more than 64
   threads at once; seen as a general protection fault in pthread_create,
   which asks for a new thread's record now, hurdsig.c.)  */
static struct joist_thread *
record_of (thread_t thread)
{
  struct joist_thread *rec = NULL;
  __libc_rwlock_rdlock (GL (dl_pthread_threads_lock));
  for (int i = 0; i < GL (dl_pthread_num_threads) && rec == NULL; i++)
    {
      struct __pthread *p = GL (dl_pthread_threads)[i];
      if (p != NULL && p->kernel_thread == thread && p->tcb != NULL)
	rec = &p->tcb->joist;
    }
  __libc_rwlock_unlock (GL (dl_pthread_threads_lock));
  return rec;
}

struct joist_thread *
__joist_thread_record (thread_t thread)
{
  return record_of (thread);
}

/* The same, and in *HOLD the address of the word of the thread's
   cancel_lock (htl's: nonzero while it is held), for
   __joist_sig_prepare.  htl keeps a thread's structure for good, so the
   address stays readable whatever becomes of the thread.  Looked up once
   a thread (hurdsig.c keeps both), never with the thread stopped: the
   list's lock may be the stopped thread's.  */
struct joist_thread *
__joist_thread_record_hold (thread_t thread, const unsigned int **hold)
{
  struct joist_thread *rec = NULL;
  *hold = NULL;
  __libc_rwlock_rdlock (GL (dl_pthread_threads_lock));
  for (int i = 0; i < GL (dl_pthread_num_threads) && rec == NULL; i++)
    {
      struct __pthread *p = GL (dl_pthread_threads)[i];
      if (p != NULL && p->kernel_thread == thread && p->tcb != NULL)
	{
	  rec = &p->tcb->joist;
	  *hold = &p->cancel_lock.__lock;
	}
    }
  __libc_rwlock_unlock (GL (dl_pthread_threads_lock));
  return rec;
}

/* ---- Phase 7 step 5: what the signal thread does to a thread ---- */

#define JOIST_E_ABORTED 14

/* The poll: what a thread does when it finds its pending mark (the
   record's crit_pending: joist-thread.h), as the Hurd's
   _hurd_critical_section_unlock sends msg_sig_post with signal 0 to the
   thread's own message port.  Not that RPC: a Call of its own on the poll
   port (hurdsig.c: a port in the signal thread's set whose send right is
   the task's alone), with no words and no rights, so nothing of it is
   outside the thread's registers, and at an instruction of its own
   (__joist_sig_poll_in_trap), so the signal thread knows a thread it is
   serving the poll of and can run a handler on it there: it answers
   first, which ends the Call, then writes the frame.  A handler that
   doesn't return (a longjmp) leaves nothing behind.  Aborted (libports'
   cancel of a thread in it), it is made again: the signals are still
   pending.  */
extern uint64_t joist_sig_poll_call (uint32_t slot) attribute_hidden;
extern const char __joist_sig_poll_in_trap[] attribute_hidden;
__asm__ (".text\n"
	 ".type joist_sig_poll_call, @function\n"
	 ".hidden joist_sig_poll_call\n"
	 "joist_sig_poll_call:\n"
	 "	pushq %r12\n"
	 "	pushq %r13\n"
	 "	pushq %r14\n"
	 "	pushq %r15\n"
	 "	movq $-1, %rsi\n"		/* JOIST_FOREVER */
	 "	xorl %edx, %edx\n"
	 "	xorl %r10d, %r10d\n"
	 "	xorl %r8d, %r8d\n"
	 "	xorl %r9d, %r9d\n"
	 "	xorl %r12d, %r12d\n"
	 "	xorl %r13d, %r13d\n"
	 "	xorl %r14d, %r14d\n"
	 "	xorl %r15d, %r15d\n"
	 "	movl $10, %eax\n"		/* JOIST_SYS_CALL */
	 "	syscall\n"
	 ".hidden __joist_sig_poll_in_trap\n"
	 "__joist_sig_poll_in_trap:\n"
	 "	popq %r15\n"
	 "	popq %r14\n"
	 "	popq %r13\n"
	 "	popq %r12\n"
	 "	ret\n"
	 ".size joist_sig_poll_call, .-joist_sig_poll_call\n");
_Static_assert (JOIST_SYS_CALL == 10 && JOIST_FOREVER == (uint64_t) -1,
		"joist_sig_poll_call's numbers");

/* The poll port's name (its send right), set by _hurdsig_init; 0 none
   (no signal thread).  */
mach_port_t __joist_sig_poll_port;

/* hurdsig.c's (joist-exec.h): an exec holds the signal thread.  */
extern int __joist_sig_parked attribute_hidden;
extern int __joist_sig_poll_skipped attribute_hidden;

void
__joist_sig_poll (void)
{
  mach_port_t port = __joist_sig_poll_port;
  if (port == MACH_PORT_NULL)
    return;
  /* Again while the mark is set: a signal posted to this thread while
     its poll waited to be received found it in a Call no signal ends,
     marked it and left the signal pending; the poll, served after that,
     leaves a marked thread alone (hurdsig.c's pending_signals), and
     nothing else would look at the mark (seen: a signal to the process
     never handled, with other threads' polls and signals between; 2 and
     4 CPUs).  Stopped between the Call's return and the look, the thread
     is in no Call and no region: the handler runs there.  */
  struct joist_thread *t = __joist_thread_self ();
  for (;;)
    {
      /* An exec holds the signal thread (hurdsig.c's __joist_sig_park):
	 no Call that would wait for it; the thread that lets it go polls
	 for all.  (Looked at again after the mark: an unpark between the
	 two finds the mark or has not yet read it.)  */
      if (__atomic_load_n (&__joist_sig_parked, __ATOMIC_SEQ_CST) != 0)
	{
	  __atomic_store_n (&__joist_sig_poll_skipped, 1, __ATOMIC_SEQ_CST);
	  if (__atomic_load_n (&__joist_sig_parked, __ATOMIC_SEQ_CST) != 0)
	    return;
	}
      if (joist_sig_poll_call (port) == JOIST_E_ABORTED)
	continue;
      if (__atomic_load_n (&t->crit_pending, __ATOMIC_RELAXED) == 0)
	break;
      __joist_crit_clear (t);
    }
}

static int
regs_write (thread_t thread, const struct joist_regs *j)
{
  return __joist_sys (JOIST_SYS_THREAD_WRITE_REGS, thread, (uintptr_t) j, 0,
		      0, NULL) == JOIST_OK ? 0 : -1;
}

/* Wait for THREAD, stopped in a Call that has just been answered or
   aborted, to be out of it (the kernel delivers an answer before the
   Reply returns, so this doesn't loop; bounded all the same).  */
static void
settled (thread_t thread)
{
  for (unsigned int i = 0; i < 1000 && in_call (state_of (thread)); i++)
    __sched_yield ();
}

/* THREAD (suspended) is in an interruptible RPC's Call on PORT, sent or
   waiting for the reply: the server is asked to end it (the Hurd's
   _hurdsig_abort_rpcs), and its answer, EINTR or what it finished, is the
   RPC's.  Only if none comes is the Call aborted (EINTR, the server's
   late answer lost).  The RPC is sent again when its call has put the
   reply away and the handler has run, unless !RESTART (a handler set
   without SA_RESTART; intr_port cleared: the Hurd's rule).  */
static void
end_rpc (thread_t thread, struct joist_thread *rec, uint32_t port, int restart)
{
  kern_return_t ir = __interrupt_operation (port, _hurdsig_interrupt_timeout);
  if (!answered_within (thread, ir == KERN_SUCCESS
				? _hurdsig_interrupt_timeout : 0))
    {
      (void) __thread_abort (thread);
      settled (thread);
    }
  if (!restart)
    __atomic_store_n (&rec->intr_port, 0, __ATOMIC_RELAXED);
}

void
__joist_sig_end_rpc (thread_t thread, struct joist_thread *rec, int restart)
{
  uintptr_t pcs[3];
  struct joist_regs j;
  uint32_t port = __atomic_load_n (&rec->intr_port, __ATOMIC_RELAXED);
  __joist_mig_intr_pcs (pcs);
  if (port != 0 && joist_regs_read (thread, &j) == KERN_SUCCESS
      && in_call (j.r[JR_STATE]) && j.pc == pcs[2])
    end_rpc (thread, rec, port, restart);
}

int
__joist_sig_prepare (thread_t thread, struct joist_thread *rec, int restart,
		     int fault, void (*answer) (void *), void *answer_arg,
		     const unsigned int *hold, const unsigned int *hurd_crit)
{
  uintptr_t pcs[3];
  struct joist_regs j;

  if (__thread_suspend (thread) != KERN_SUCCESS)
    return JOIST_SIG_GONE;
  if (joist_regs_read (thread, &j) != KERN_SUCCESS)
    {
      (void) __thread_resume (thread);
      return JOIST_SIG_GONE;
    }
  /* The Hurd's critical section, read now that the thread can't enter
     or leave one: an RPC in it is ended without restart.  */
  if (hurd_crit != NULL && __atomic_load_n (hurd_crit, __ATOMIC_RELAXED) != 0)
    restart = 0;
  uint64_t w = j.r[JR_STATE];
  unsigned int st = JOIST_RS_STATE (w);
  uint32_t crit = __atomic_load_n (&rec->crit, __ATOMIC_RELAXED);
  uint32_t in_ipc = __atomic_load_n (&rec->in_ipc, __ATOMIC_RELAXED);
  uint32_t in_wait = __atomic_load_n (&rec->in_wait, __ATOMIC_RELAXED);
  uint32_t port = __atomic_load_n (&rec->intr_port, __ATOMIC_RELAXED);
  /* htl's cancel_lock of the thread is held (joist-intr.h): by the
     thread itself, stopped between taking it and giving it back, or for
     an instant by a thread cancelling it.  */
  int held = hold != NULL && __atomic_load_n (hold, __ATOMIC_RELAXED) != 0;
  __joist_mig_intr_pcs (pcs);

  if (fault)
    {
      /* In the fault's call this thread is serving: nothing to end, its
	 registers are the fault's.  In a Joist critical section or a
	 Call's region no handler can run (the lock is held, the buffer in
	 use) and the instruction can't be gone past: the caller ends the
	 task.  */
      if (crit != 0 || in_ipc != 0 || in_wait != 0)
	return JOIST_SIG_FATAL;
      /* A mark left by a signal that came while the fault waited to be
	 served (below): the caller posts what is pending after this
	 one.  */
      __atomic_store_n (&rec->crit_pending, 0, __ATOMIC_RELAXED);
      return JOIST_SIG_DELIVER;
    }

  if (crit != 0)
    goto defer;

  if (in_wait != 0)
    {
      /* Its waiter is in a futex queue (joist-thread.h's in_wait): the
	 wait is ended, or not begun if the thread has looked at the mark
	 for the last time and not yet made the call; the handler runs
	 when the waiter is off the queue.  */
      uintptr_t wpcs[3];
      __joist_wait_intr_pcs (wpcs);
      if (st == JOIST_RS_BLOCKED_WAIT)
	(void) __thread_abort (thread);
      else if (!in_call (w) && j.pc >= wpcs[0] && j.pc <= wpcs[1])
	{
	  j.pc = wpcs[2];
	  j.r[JR_RAX] = JOIST_E_ABORTED;
	  j.r[JR_RDX] = 0;
	  (void) regs_write (thread, &j);
	}
      goto defer;
    }

  if (in_call (w))
    {
      if (j.pc == (uintptr_t) __joist_sig_poll_in_trap
	  && st == JOIST_RS_BLOCKED_REPLY && answer != NULL)
	{
	  /* Its poll, being served: answered, which ends it; then the
	     handler.  */
	  answer (answer_arg);
	  settled (thread);
	  if (held)
	    goto wait;
	  return JOIST_SIG_DELIVER;
	}
      if (j.pc == pcs[2] && port != 0)
	end_rpc (thread, rec, port, restart);
      /* Any other Call can't be ended by a signal (the Hurd's rule): the
	 handler runs when it returns.  An RPC's is in its region, whose
	 end looks at the mark, and the poll looks again when it returns
	 (__joist_sig_poll).  A Call that is neither (the thread's fault,
	 being served or waiting to be) is followed by no look: not
	 marked, the caller tries again.  */
      if (in_ipc == 0 && j.pc != (uintptr_t) __joist_sig_poll_in_trap)
	goto wait;
      /* Its poll, sent and not yet received (the signal thread is busy
	 with this): left pending and NOT marked, as a thread in a Call
	 no poll follows (the caller looks again: at once when it next
	 serves a poll, which may be this one, and by the clock).  A
	 marked thread is left alone by the very service of its poll
	 (hurdsig.c's pending_signals): it came back, cleared the mark,
	 polled again, and was marked again, while it waited to be
	 received, by the service of another thread's poll.  With a signal
	 sent to the process and two or more threads that have it
	 unblocked polling in turn, each one marked whenever its own poll
	 was served, that went on for seconds, the signal handled by none
	 (seen: Phase 7 step 5's faults found in review, the test of
	 threads ending, 4 CPUs emulated: the signal pending for more than
	 5 s with three threads in their polls).  Not marked, the thread is
	 found so when its poll is served, in the branch above.  */
      if (j.pc == (uintptr_t) __joist_sig_poll_in_trap
	  && st == JOIST_RS_BLOCKED_SEND)
	goto wait;
      goto defer;
    }

  if (in_ipc != 0)
    {
      /* In a Call's region, not in the Call.  A server's receive is
	 ended (MACH_RCV_INTERRUPTED); an interruptible RPC that has
	 looked at the mark for the last time and not yet made its Call
	 is moved past it.  */
      if (st == JOIST_RS_BLOCKED_RECV)
	(void) __thread_abort (thread);
      else if (port != 0 && j.pc >= pcs[0] && j.pc <= pcs[1])
	{
	  j.pc = pcs[2];
	  j.r[JR_RAX] = JOIST_E_ABORTED;
	  (void) regs_write (thread, &j);
	}
      goto defer;
    }

  /* In none of those.  A wait (a futex, a sleep, a sigsuspend, a
     receive) is ended first, so its result is in the thread's record
     before the frame is made from it (step 3, part 2's note): the wait
     returns "aborted" after the handler, and its caller waits again or
     returns EINTR.  */
  if (held)
    goto wait;			/* (before any wait of its is ended) */
  if (st == JOIST_RS_BLOCKED_RECV || st == JOIST_RS_BLOCKED_WAIT)
    (void) __thread_abort (thread);
  return JOIST_SIG_DELIVER;

 wait:
  (void) __thread_resume (thread);
  return JOIST_SIG_WAIT;

 defer:
  __atomic_store_n (&rec->crit_pending, 1, __ATOMIC_RELAXED);
  (void) __thread_resume (thread);
  return JOIST_SIG_DEFER;
}

/* libports' interrupt_operation (hurd/joist/libports/joist.c): the
   blocking call of THREAD, a thread of this task in the middle of an
   RPC, ended (thread_abort), where Phase 5 set its cancel flag only: so
   a server waiting in a call of its own, a condition or a sleep answers
   now (EINTR, or what it has done).  The Hurd's hurd_thread_cancel's
   order: suspended (which ends nothing: 0010, amended 2026-12-03), its
   count read while it can't change, aborted unless it is in a critical
   section, resumed.  In one, its wait is for a Joist lock (a lock's wait
   goes on after an abort anyway) or a Call to mm, which an abort would
   end with mm's work done and the caller told it failed: left to its
   flag, which the caller has set, seen at its next hurd_check_cancel.
   Part 1's race (the count read with the thread running, which could
   enter a critical section and Call mm before the abort) is gone.  0
   aborted (or not blocked: nothing to end), 1 left to its flag (in a
   critical section, or the calling thread itself), ESRCH not one of
   htl's.  */
int
__joist_thread_cancel (thread_t thread)
{
  struct joist_thread *rec = record_of (thread);
  if (rec == NULL)
    return ESRCH;
  if (rec == __joist_thread_self ())
    return 1;			/* (hurd_thread_cancel: the flag alone) */
  if (__thread_suspend (thread) != KERN_SUCCESS)
    return ESRCH;
  int crit = __atomic_load_n (&rec->crit, __ATOMIC_RELAXED) != 0;
  if (!crit)
    (void) __thread_abort (thread);
  (void) __thread_resume (thread);
  return crit;
}
