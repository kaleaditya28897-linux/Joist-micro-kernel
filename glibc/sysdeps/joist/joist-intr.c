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

   The design's item 2 (interrupt a blocked RPC first, abort it only if
   the server doesn't answer in time) is not built here: on this kernel
   thread_suspend aborts the blocking operation of the thread it stops
   (kernel/core/fault.c), so a thread found blocked in a Call after the
   suspend never is: its Call has already ended, JOIST_E_ABORTED, the
   reply capability dead.  The owner's question (the hand-off's
   findings.md, Q1).  __joist_thread_interrupt says so in its result.  */

#include <pt-internal.h>
#include <ldsodefs.h>
#include <mach.h>
#include <tls.h>
#include <errno.h>
#include "joist-ports.h"
#include "joist-intr.h"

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

int
__joist_thread_interrupt (thread_t thread, struct joist_thread *rec,
			  uint32_t *port)
{
  if (__thread_suspend (thread) != KERN_SUCCESS)
    return -1;
  /* Suspended: its record is still (the kernel's entry ordered its last
     writes before this read).  */
  if (__atomic_load_n (&rec->crit, __ATOMIC_RELAXED) != 0)
    {
      /* In a critical section: marked, and let go on; it calls
	 __joist_crit_pending as it leaves the last (joist-thread.h).  */
      __atomic_store_n (&rec->crit_pending, 1, __ATOMIC_RELAXED);
      (void) __thread_resume (thread);
      return JOIST_INTR_DEFERRED;
    }
  uint32_t p = __atomic_load_n (&rec->intr_port, __ATOMIC_RELAXED);
  if (port != NULL)
    *port = p;
  /* Left suspended, for the caller to run a handler on it, then resume
     it.  In an RPC (its port recorded): if it was blocked in the Call,
     the suspend ended it (the Call returns EINTR when the thread runs
     again); if it was about to make it, or had just come back, nothing
     was ended.  */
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
   now (EINTR, or what it has done).  Not while it is in a critical
   section: there its wait is for a Joist lock (a lock's wait goes on
   after an abort anyway) or a Call to mm, which an abort would end with
   mm's work done and the caller told it failed; its flag, which the
   caller has set, is seen at its next hurd_check_cancel.  The count is
   read without stopping the thread (a suspend would abort the very
   Call it guards: Q1), so a thread that enters a critical section
   between the read and the abort can still be aborted in it: Q1's
   remaining case.  0 aborted (or not blocked: nothing to end), 1 left
   to its flag (in a critical section), ESRCH not one of htl's.  */
int
__joist_thread_cancel (thread_t thread)
{
  struct joist_thread *rec = record_of (thread);
  if (rec == NULL)
    return ESRCH;
  if (__atomic_load_n (&rec->crit, __ATOMIC_RELAXED) != 0)
    return 1;
  (void) __thread_abort (thread);
  return 0;
}
