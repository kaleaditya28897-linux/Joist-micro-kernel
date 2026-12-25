/* Faults in the signal thread, on Joist.
   Copyright (C) 1994-2026 Free Software Foundation, Inc.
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

/* Joist replaces hurd/hurdfault.c (Phase 5 step 7; Phase 7 step 5).  The
   Hurd catches a fault in the signal thread by having the proc server
   forward its exception to a port of the signal thread's, and the proc
   server sets the thread's state to code that receives the forwarded
   message and, if the fault was expected (_hurdsig_catch_fault), jumps
   back (longjmp).  On Joist a fault is fault IPC (0009, 0027): the
   faulting thread is blocked in the fault's call until a handler
   answers, and the signal thread, the task's exception handler, can't
   answer its own.  So it has a handler of its own (thread_set_fault): a
   second small thread, the fault thread, which serves nothing else.  An
   expected fault: the signal thread's registers are set to faulted
   (below) on a stack of its own and the fault answered "resume"; any
   other ends the task with the fault's signal's status (the design's
   item 2).  No proc server is needed for it.  What the rest of glibc
   uses (the preemptor and the jump buffer of _hurdsig_catch_fault, and
   the faultexc routines the generated demuxer calls) is kept, as glibc
   exports it.  */

#include <sched.h>
#include <hurd.h>
#include <hurd/signal.h>
#include "hurdfault.h"
#include <setjmp.h>
#include "faultexc_server.h"	/* mig-generated header for our exc server.  */
#include <stdint.h>
#include <stdio.h>	/* __libc_fatal */
#include <sys/wait.h>
#include <pthreadP.h>
#include <atomic.h>
/* htl's count of the program's threads (htl/pt-internal.h, which isn't in
   this subdirectory's path).  */
extern unsigned int __pthread_total;
libc_hidden_proto (__pthread_total)
#include "joist_mig.h"
#include "joist-sys.h"
#include "joist-ports.h"
#include "joist-state.h"
#include "joist-thread.h"

#define JOIST_SYS_THREAD_SET_FAULT	37

jmp_buf _hurdsig_fault_env;
struct hurd_signal_preemptor _hurdsig_fault_preemptor = {0};

/* XXX temporary to deal with spelling fix */
weak_alias (_hurdsig_fault_preemptor, _hurdsig_fault_preempter)

/* No exception is forwarded to this task (above): none is expected.  */
kern_return_t
_hurdsig_fault_catch_exception_raise (mach_port_t port,
				      thread_t thread,
				      task_t task,
#ifdef EXC_MASK_ALL		/* New interface flavor.  */
				      exception_type_t exception,
				      exception_data_t code,
				      mach_msg_type_number_t codeCnt
#else				/* Vanilla Mach 3.0 interface.  */
				      integer_t exception,
				      integer_t code, long_integer_t subcode
#endif
				      )
{
  return EPERM;
}

#ifdef EXC_MASK_ALL
kern_return_t
_hurdsig_fault_catch_exception_raise_state
(mach_port_t port,
 exception_type_t exception,
 exception_data_t code,
 mach_msg_type_number_t codeCnt,
 int *flavor,
 thread_state_t old_state,
 mach_msg_type_number_t old_stateCnt,
 thread_state_t new_state,
 mach_msg_type_number_t *new_stateCnt)
{
  return KERN_FAILURE;
}

kern_return_t
_hurdsig_fault_catch_exception_raise_state_identity
(mach_port_t exception_port,
 thread_t thread,
 task_t task,
 exception_type_t exception,
 exception_data_t code,
 mach_msg_type_number_t codeCnt,
 int *flavor,
 thread_state_t old_state,
 mach_msg_type_number_t old_stateCnt,
 thread_state_t new_state,
 mach_msg_type_number_t *new_stateCnt)
{
  return KERN_FAILURE;
}
#endif

/* Where the signal thread goes on after a fault it expected, on
   FAULTSTACK (the Hurd's faulted, without the message to receive).  */
static void
faulted (void)
{
  _hurdsig_fault_preemptor.signals = 0;
  longjmp (_hurdsig_fault_env, 1);
}

static char faultstack[4096] __attribute__ ((aligned (16)));

/* The port the signal thread's faults come to, and the thread that
   serves it (hurdsig.c: never stopped).  */
static mach_port_t fault_port;
extern thread_t __joist_sig_fault_thread;
extern void __joist_sig_fault_fork_child (void) attribute_hidden;

/* Joist: PAGES of the calling thread's stack, below where it is, written
   once so that they are there.  A program at the end of its memory (mm
   has no page for a fault and passes it on: SIGBUS) must still be ended
   by this thread, which then can't have a new page for its own stack
   either (msgportdemux.c's).  */
static void __attribute__ ((noinline))
stack_there (unsigned int pages)
{
  /* The compiler doesn't know where P points: it cut an array's pages
     down to the bytes written.  */
  char *p = __builtin_alloca (pages * 4096u);
  __asm__ ("" : "+r" (p));
  for (unsigned int i = 0; i < pages; i++)
    {
      p[i * 4096u] = 0;
      __asm__ volatile ("" : : "r" (p) : "memory");
    }
}

/* The fault thread.  A fault message's words are the kernel's (the
   port's send right is this task's alone, named to the kernel as the
   signal thread's handler and given to nobody), or mm's code passed on;
   they are used only to tell whether the fault is the one the signal
   thread said it expects: the signal (a passed code's, if it is one mm
   gives; else SIGSEGV for a page fault or a general protection fault) and
   the address, compared with the preemptor's range, never followed.  */
static void *
fault_thread (void *arg)
{
  stack_there (4);
  static uint64_t in_words[JOIST_MIG_BUF_WORDS];
  struct joist_mig_msg in = { .buf = in_words };
  struct hurd_sigstate *ss = _hurd_self_sigstate ();

  /* No signal is ever delivered to this thread: none unblocked, and not
     one of the threads a signal to the process may go to.  That mark its
     maker gave the state when it made it (fault_start); it is not
     changed here, on a state the signal thread may be looking at.  */
#ifdef JOIST_SIG_TEST_PAUSE
  /* The tests' build: the lock taken with the signal thread made to wait
     for it inside _hurd_sigstate_lock (joist-thread.h).  */
  __joist_sig_test_lock (ss);
#else
  __spin_lock (&ss->lock);
#endif
  ss->blocked = ~(sigset_t) 0;
  __spin_unlock (&ss->lock);
#ifdef JOIST_SIG_TEST_PAUSE
  __joist_sig_test_unlocked ();
#endif
  __joist_sig_fault_thread = ss->thread;

  for (;;)
    {
      int err = __joist_mig_receive (fault_port, &in, JOIST_FOREVER);
      if (err == MACH_RCV_INVALID_NAME || err == MACH_RCV_PORT_DIED)
	__libc_fatal ("Joist: the fault thread's port is gone\n");
      if (err)
	continue;
      uint64_t r0 = in.r[0], addr = in.r[1];
      unsigned int kind = r0 & 0xff;
      int signo;
      long int code = 0;
      /* The thread capability the message brought (a new name each
	 time): the thread is the signal thread, known already.  */
      for (uint32_t i = 0; i < in.ncaps; i++)
	if (MACH_PORT_VALID (in.cap[i]))
	  (void) __mach_port_deallocate (__mach_task_self (), in.cap[i]);
      switch (kind)
	{
	case 1:			/* a page fault */
	  code = (long int) addr;
	  signo = (r0 & 0x10000u) && ((r0 >> 48) & 0xff) == 7
		  ? SIGBUS : SIGSEGV;
	  break;
	case 2:			/* general protection */
	  signo = SIGSEGV;
	  break;
	case 3:
	  signo = SIGILL;
	  break;
	case 4:
	  signo = SIGFPE;
	  break;
	default:
	  signo = SIGSEGV;
	  break;
	}
      struct joist_regs j;
      if (!HURD_PREEMPT_SIGNAL_P (&_hurdsig_fault_preemptor, signo, code)
	  || joist_regs_read (_hurd_msgport_thread, &j) != KERN_SUCCESS)
	/* A fault the signal thread didn't expect: the task ends, with
	   the signal's status (the Hurd: "BUG: unexpected fault in signal
	   thread").  */
	_hurd_exit (W_EXITCODE (0, signo));
      /* Expected: the signal thread goes on in faulted.  Its registers
	 are written while it is in the fault's call; the answer resumes
	 it with them (docs/abi.md, Faults).  */
      j.pc = (uintptr_t) faulted;
      j.sp = (uintptr_t) (faultstack + sizeof faultstack) - 8;
      j.flags &= ~(uint64_t) 0x400;	/* DF clear at a function's entry */
      if (__joist_sys (JOIST_SYS_THREAD_WRITE_REGS, _hurd_msgport_thread,
		       (uintptr_t) &j, 0, 0, NULL) != JOIST_OK)
	_hurd_exit (W_EXITCODE (0, signo));
      struct joist_mig_msg out = { .r = { 0, 0, 0, 0 } };	/* resume */
      (void) __joist_mig_reply (&out);
    }
}

static void fault_start (void);

/* The signal thread's faults go to the fault thread: a port of its own
   (not in the signal thread's set: that thread is the one blocked), its
   send right named as the signal thread's handler.  */
void
_hurdsig_fault_init (void)
{
  error_t err;

  if (_hurd_msgport_thread == MACH_PORT_NULL || fault_port != MACH_PORT_NULL)
    return;
  err = __mach_port_allocate (__mach_task_self (),
			      MACH_PORT_RIGHT_RECEIVE, &fault_port);
  if (!err)
    err = __mach_port_insert_right (__mach_task_self (), fault_port,
				    fault_port, MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    __libc_fatal ("Joist: no port for the signal thread's faults\n");
  fault_start ();
}

/* The fault thread made, and named as the signal thread's fault handler
   (above, and a fork's child: __joist_sig_fault_fork_child).  */
static void
fault_start (void)
{
  pthread_t thread;
#pragma weak __libc_pthread_create
#pragma weak __pthread_detach
  /* (Not a receiver of the process's signals, from its state's making
     on: joist-thread.h, sig_own_thread.)  */
  __joist_thread_self ()->sig_own_thread = 1;
  int err = !__libc_pthread_create
	    || __libc_pthread_create (&thread, NULL, &fault_thread, NULL) != 0;
  __joist_thread_self ()->sig_own_thread = 0;
  if (err)
    __libc_fatal ("Joist: can't start the fault thread\n");
  __pthread_detach (thread);
  /* Not one of the program's threads (hurdsig.c, the signal thread's).  */
  atomic_fetch_add_relaxed (&__pthread_total, -1);
  while (__joist_sig_fault_thread == MACH_PORT_NULL)
    __sched_yield ();	/* Joist: Mach's swtch_pri is no call of its */
  if (__joist_sys (JOIST_SYS_THREAD_SET_FAULT, _hurd_msgport_thread,
		   fault_port, 0, 0, NULL) != JOIST_OK)
    __libc_fatal ("Joist: can't set the signal thread's fault handler\n");
}

/* fork's child (Phase 7 step 6, the design's item 4), after its signal
   thread is made again (hurdsig.c's __joist_sig_fork_child): the parent's
   fault thread isn't in it; its port is, a new receive right under the
   same name (the names table's rewrite).  Nothing if the parent had no
   fault thread.  */
void
__joist_sig_fault_fork_child (void)
{
  if (fault_port == MACH_PORT_NULL)
    return;
  __joist_sig_fault_thread = MACH_PORT_NULL;
  fault_start ();
}
