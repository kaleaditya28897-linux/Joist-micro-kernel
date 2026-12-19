/* End a thread, htl on Joist (Phase 5 step 7, the design's item 7): its
   notification and IPC buffer given back, its scheduling context kept for the next
   thread (it can't delete its own and go on: joist-sync.c), then its
   thread capability deleted, which ends it.  Phase 7 step 5, part 2: its
   stack, if htl allocated it, is left on the list of idle stacks, for
   another thread to use again or unmap once this one has stored, with its
   last instruction but the delete, that it is off it (joist-stack.h);
   Mach's thread_terminate_release frees the stack in the kernel, after the
   thread is gone, and Joist's kernel maps nothing (mm does).  A thread on
   a stack the program supplied, and the first thread, store `terminated'
   then, which pthread_join waits for (pt-join.c).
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
#include "joist-ports.h"
#include "joist-stack.h"

void
__pthread_thread_terminate (struct __pthread *thread)
{
  thread_t kernel_thread = thread->kernel_thread;
  int self = kernel_thread == __mach_thread_self ();
  /* What is needed of THREAD and its TCB is read here: once
     __pthread_dealloc_finish has run (or, for a stack not htl's, the
     last store), pthread_create may use THREAD again and free its TCB.  */
  int ours = thread->stack;
  void *stackaddr = thread->stackaddr;
  size_t stacksize = __joist_stack_size (thread->guardsize,
					 thread->stacksize);
  void *last = &thread->terminated;
  /* (Its record too, before the reference is dropped: after
     pthread_create's failed start of a joinable thread the structure is
     marked terminated already, htl's own order, and __pthread_dealloc
     below leaves it free to be used again at once.)  */
  struct joist_thread *rec = thread->tcb != NULL ? &thread->tcb->joist : NULL;

  /* Ending, before the mark (joist-stack.h): a fork's stop that reads
     the mark finds the count above 0 (_Fork.c).  */
  __atomic_fetch_add (&__joist_threads_ending, 1, __ATOMIC_SEQ_CST);
  /* The kernel thread won't be there any more.  */
  __atomic_store_n (&thread->kernel_thread, MACH_PORT_DEAD, __ATOMIC_RELEASE);
  __pthread_dealloc (thread);

  /* After __pthread_dealloc_finish, pthread_create may reuse THREAD and
     free its TCB: when THREAD is the caller, its own TLS, which a lock's
     wait needs (its record).  So what takes a lock is done before, and
     only the kernel's calls after.  pthread_create's failure path has
     freed the TCB already (pt-thread-start.c the record's names).

     And a wait for a lock is on the record's notification, so that is
     given back last, with the thread's own name, under one hold of the
     names lock (__joist_thread_free_last): every other lock (the idle
     stacks', mm's view, the kept contexts', the IPC buffers') is taken
     before.  (Given back first, as it was, a wait for a later lock made
     another, which nobody gave back: joist-sync.c says what was seen.)  */
  kern_return_t err;
  if (rec != NULL)
    {
      if (self && ours)
	{
	  /* Its stack on the idle list, not off yet, and what the list
	     holds over its limit unmapped: the list's lock, and RPCs to
	     mm, which need the IPC buffer.  */
	  struct joist_stack *stack = __joist_stack_record (stackaddr,
							    stacksize);
	  __joist_stack_idle (stack);
	  last = &stack->off;
	}
      /* Its scheduling context left for the next thread, and with it
	 the name of its own capability, which stays taken until the
	 kernel's slot is empty (joist-sync.c): only the calling thread's,
	 which can do nothing after the delete.  */
      uint32_t sc = rec->sc;
      int keep = self && sc != 0;
      if (sc != 0)
	__joist_sc_keep (sc, keep ? kernel_thread : 0);
      rec->sc = 0;
      /* Its IPC buffer: the calls left (the kernel's, and a lock's wait
	 and wake) carry no words.  */
      __joist_ipc_free (rec);
      err = __joist_thread_free_last (rec, kernel_thread, keep);
    }
  else
    /* (A thread that never ran: its name is forgotten after its end,
       below.)  */
    err = KERN_SUCCESS;
  /* Past its last lock: the calling thread only calls the kernel from
     here, and a maker ending a thread that never ran (!SELF) is in htl's
     table itself, for the stop to see.  */
  __atomic_fetch_sub (&__joist_threads_ending, 1, __ATOMIC_RELEASE);

  if (!self)
    {
      /* pthread_create's failure paths: a thread that never ran, ended
	 from outside.  Its stack is nobody's once it is gone: unmapped
	 here (it was left mapped before, as every stack was).  */
      __pthread_dealloc_finish (thread);
      if (__joist_thread_self ()->sig_making == kernel_thread)
	__joist_thread_self ()->sig_making = 0;
      if (err == KERN_SUCCESS)
	err = __joist_thread_end (kernel_thread, 0);
      /* The name after the capability (it was before: free in the table
	 while its slot was full).  */
      if (err == KERN_SUCCESS && rec == NULL)
	err = __joist_thread_forget (kernel_thread);
      if (err == KERN_SUCCESS && ours)
	(void) __vm_deallocate (__mach_task_self (),
				(vm_address_t) stackaddr, stacksize);
      assert_perror (err);
      return;
    }

  /* (Its name wasn't in the table: as before, an assertion, while the
     thread still has a stack to make it on.)  */
  assert_perror (err);

  /* On a stack of htl's the structure is free from here
     (__pthread_dealloc_finish), and the last store is the stack's (OFF).
     On the program's own stack, and for the first thread, the last store
     is `terminated' itself: __pthread_dealloc_finish isn't called, so the
     structure can't be taken from htl's free list (pt-alloc.c looks at
     `terminated'), nor a join return (pt-join.c waits for it), before the
     thread is off the stack.  The structure is never given back to
     malloc, so the store is into memory that stays.  */
  if (last != &thread->terminated)
    __pthread_dealloc_finish (thread);

  /* No lock, no TLS, no stack from the store on.  If the delete fails,
     an illegal instruction.  */
  __joist_thread_last (last, kernel_thread,
		       kernel_thread == JOIST_SLOT_THREAD);
}
