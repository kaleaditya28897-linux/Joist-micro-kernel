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

/* The signal thread is Phase 7 step 5's; these are what it will call,
   usable now by a test's thread playing it (user/glibctest's "abort").

   Since 0010's amendment of 2026-12-03 (part 2 of step 3) thread_suspend
   aborts nothing: a thread blocked in a call stays in it, stopped, and
   the call goes on (it is received, answered, its reply delivered into
   the thread's record); the thread stops when it ends.  thread_read_regs
   says where the thread is (the record's spare word, JR_STATE), and
   settles a call that has ended into the record.  So the design's item 2
   is built as written: suspend; read; in a critical section, mark and
   resume; blocked in a Call, interrupt_operation to the server first and
   thread_abort only if no answer comes; else leave it stopped.  */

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
  uint32_t p = __atomic_load_n (&rec->intr_port, __ATOMIC_RELAXED);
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

/* The record of the thread whose kernel thread is THREAD, or NULL.  */
static struct joist_thread *
record_of (thread_t thread)
{
  struct joist_thread *rec = NULL;
  __libc_rwlock_rdlock (GL (dl_pthread_threads_lock));
  for (int i = 0; i < __pthread_max_threads && rec == NULL; i++)
    {
      struct __pthread *p = GL (dl_pthread_threads)[i];
      if (p != NULL && p->kernel_thread == thread && p->tcb != NULL)
	rec = &p->tcb->joist;
    }
  __libc_rwlock_unlock (GL (dl_pthread_threads_lock));
  return rec;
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
