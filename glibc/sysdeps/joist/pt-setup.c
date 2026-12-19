/* Setup thread stack.  Hurd/x86_64 version.
   Copyright (C) 2000-2026 Free Software Foundation, Inc.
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
   License along with the GNU C Library;  if not, see
   <https://www.gnu.org/licenses/>.  */

#include <stdint.h>
#include <assert.h>
#include <mach.h>
#include <hurd.h>

#include <thread_state.h>
#include <pt-internal.h>
#include <tls.h>
#include <libioP.h>
#include "joist-ports.h"
#include "joist-stack.h"

/* Joist's copy of sysdeps/mach/hurd/x86_64/htl/pt-setup.c (Phase 5 step 7,
   the design's item 7), changed in two places: a new thread's Joist
   record (its notification and IPC buffer) is made here, in its TCB, which
   htl has allocated by now, before its registers are set; and a guard page
   that can't be made is EAGAIN, not an assertion (stack_setup).  Phase 7
   step 5, part 2: a stack htl allocated has a record at its top
   (joist-stack.h), the thread starts below it, and a stack used again
   keeps its guard if the new thread's is the same size.  */

/* Set up the stack for THREAD: its stack pointer in *SP.  Joist: 0, or
   EAGAIN if the guard page can't be made (mm out of regions or memory),
   which pthread_create returns, where the Hurd's asserts (the owner's
   choice, 2026-11-08).  */
static error_t
stack_setup (struct __pthread *thread, void **sp)
{
  error_t err;
  uintptr_t bottom, top;

  bottom = (uintptr_t) thread->stackaddr;

  if (!thread->stack)
    {
      /* The program's own stack (pthread_attr_setstack): no guard of
	 ours (guardsize is 0), and no record: every byte of it is the
	 program's, the last ones too.  */
      top = bottom + thread->stacksize;
      *sp = (void *) PTR_ALIGN_DOWN_8_16 (top);
      return 0;
    }

  /* The mapping (__pthread_stack_alloc's: whole pages) and the record at
     its top.  A new mapping's reads as zeros: no guard yet.  A stack used
     again has its last thread's.  */
  size_t guard = __joist_stack_guard (thread->guardsize);
  size_t size = __joist_stack_size (thread->guardsize, thread->stacksize);
  struct joist_stack *rec = __joist_stack_record ((void *) bottom, size);

  if (rec->guard != guard)
    {
      if (rec->guard != 0)
	{
	  /* The old guard accessible again.  The whole mapping is asked
	     for, not the guard alone: mm then holds it as one region
	     again, as when it was new (it never joins two regions), so a
	     stack used with one guard size after another stays two of
	     mm's regions at most.  */
	  err = __vm_protect (__mach_task_self (), (vm_address_t) bottom,
			      size, 0, VM_PROT_READ | VM_PROT_WRITE);
	  if (err)
	    return EAGAIN;
	  rec->guard = 0;
	}
      if (guard != 0)
	{
	  err = __vm_protect (__mach_task_self (), (vm_address_t) bottom,
			      guard, 0, 0);
	  /* The guard is one of mm's regions more.  No room for it: as
	     for the stack itself (pt-stack-alloc.c), every idle stack is
	     unmapped (this one is on no list) and it is tried once more.  */
	  if (err && __joist_stack_flush () != 0)
	    err = __vm_protect (__mach_task_self (), (vm_address_t) bottom,
				guard, 0, 0);
	  if (err)
	    return EAGAIN;
	  rec->guard = guard;
	}
    }
  rec->next = NULL;
  rec->base = bottom;
  rec->size = size;
  rec->off = 0;

  /* Below the record, aligned as the ABI has a function's entry (the
     record's address is a multiple of 16).  */
  *sp = (void *) PTR_ALIGN_DOWN_8_16 ((uintptr_t) rec);
  return 0;
}

int
__pthread_setup (struct __pthread *thread,
		 void (*entry_point) (struct __pthread *, void *(*)(void *),
				      void *), void *(*start_routine) (void *),
		 void *arg)
{
  error_t err;
  struct i386_thread_state state;
  struct i386_fsgs_base_state fsgs_state;

  if (thread->kernel_thread == __hurd_thread_self ())
    /* Fix up the TCB for the main thread.  The C library has already
       installed a TCB, which we want to keep using.  This TCB must not
       be freed so don't register it in the thread structure.  On the
       other hand, it's not yet possible to reliably release a TCB.
       Leave the unused one registered so that it doesn't leak.  */
    return 0;

  /* Joist: stdio's locks on from the second thread, as nptl's
     pthread_create has them (_IO_enable_locks, before the new thread
     runs).  htl never calls it, so on the Hurd the threads of a program
     use one FILE without its lock (vfprintf and the rest skip it while
     _IO_need_lock is false): the fork test's three threads, fprintf and
     rewind on one FILE, met glibc's assertion in
     __printf_buffer_flush_to_file on 2 CPUs (Phase 7 step 6).  */
  _IO_enable_locks ();

  /* Joist: no critical section, no mark and no RPC yet (Phase 7 step 3:
     the record starts so whatever the TCB's memory held).  */
  thread->tcb->joist.crit = 0;
  thread->tcb->joist.crit_pending = 0;
  thread->tcb->joist.crit_fired = 0;
  thread->tcb->joist.intr_port = 0;
  /* Phase 7 step 5: in no Call, nothing set in the kernel for one.  */
  thread->tcb->joist.call_port = 0;
  thread->tcb->joist.in_ipc = 0;
  thread->tcb->joist.win_va[0] = thread->tcb->joist.win_va[1] = 0;
  thread->tcb->joist.win_n[0] = thread->tcb->joist.win_n[1] = 0;
  thread->tcb->joist.sig_wake = 0;
  thread->tcb->joist.in_wait = 0;
  thread->tcb->joist.sig_ended = 0;
  thread->tcb->joist.sig_making = 0;
  /* Its maker may make its signal state by name (hurdsig.c).  */
  if (thread->kernel_thread != __joist_thread_self ()->self)
    __joist_thread_self ()->sig_making = thread->kernel_thread;
  /* Joist: its notification, before anything can wake it, and its IPC
     buffer (joist-mig.c).  */
  if (__joist_thread_make (&thread->tcb->joist, thread->kernel_thread) != 0)
    return EAGAIN;
  if (__joist_ipc_make (&thread->tcb->joist) != 0)
    {
      __joist_thread_free (&thread->tcb->joist);
      return EAGAIN;
    }

  thread->mcontext.pc = entry_point;
  if (stack_setup (thread, &thread->mcontext.sp) != 0)
    {
      __joist_ipc_free (&thread->tcb->joist);
      __joist_thread_free (&thread->tcb->joist);
      return EAGAIN;
    }

  /* Set up the state to call entry_point (thread, start_routine, arg) */
  memset (&state, 0, sizeof (state));
  state.ursp = (uintptr_t) thread->mcontext.sp;
  state.rip = (uintptr_t) thread->mcontext.pc;
  state.rdi = (uintptr_t) thread;
  state.rsi = (uintptr_t) start_routine;
  state.rdx = (uintptr_t) arg;

  err = __thread_set_state (thread->kernel_thread, i386_THREAD_STATE,
			    (thread_state_t) &state,
			    i386_THREAD_STATE_COUNT);
  assert_perror (err);

  /* Set fs_base to the TCB pointer for the thread.  */
  memset (&fsgs_state, 0, sizeof (fsgs_state));
  fsgs_state.fs_base = (uintptr_t) thread->tcb;
  err = __thread_set_state (thread->kernel_thread, i386_FSGS_BASE_STATE,
			    (thread_state_t) &fsgs_state,
			    i386_FSGS_BASE_STATE_COUNT);
  assert_perror (err);

  return 0;
}
libc_hidden_def (__pthread_setup)
