/* A thread's kernel resources, htl on Joist (Phase 5 step 7, the design's
   item 7).  The first call is for the main thread, which exists: its
   notification is made now, if it hasn't been.  Every other is a new
   thread, which doesn't run until pt-thread-start.c gives it a scheduling
   context; before the first of them, the futex queues are made (no lock
   can have been contended yet).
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

#include <assert.h>
#include <errno.h>
#include <mach.h>
#include <pt-internal.h>
#include <tls.h>

int
__pthread_thread_alloc (struct __pthread *thread)
{
  static int do_create;

  if (!do_create)
    {
      assert (__pthread_total == 0);
      struct joist_thread *t = __joist_thread_self ();
      if (t->recv == 0 && __joist_thread_make (t, t->self) != 0)
	return EAGAIN;
      thread->kernel_thread = t->self;
      do_create = 1;
      return 0;
    }
  if (__joist_sync_init () != 0)
    return EAGAIN;
  /* Phase 7 step 6: a structure htl uses again (pt-alloc.c) is in htl's
     table already, its TCB the last thread's, freed there but still
     pointed to until pt-create.c stores the new one.  The kernel thread's
     name makes it a live thread to a fork's stop (_Fork.c's stop_others,
     which reads the record in the TCB), so the TCB is gone from it first:
     a fork that read the freed TCB found a critical section in it and
     waited, the new thread resumed, for its maker, stopped, to leave it
     (the fork test's thread churn, 2 CPUs under KVM, most boots).  htl's
     own failure path then frees no TCB twice (pt-alloc.c frees the
     pointer it finds).  */
  thread->tcb = NULL;
  if (__thread_create (__mach_task_self (), &thread->kernel_thread)
      != KERN_SUCCESS)
    return EAGAIN;
  return 0;
}
