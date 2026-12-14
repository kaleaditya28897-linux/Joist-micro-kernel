/* Joist replaces sysdeps/mach/hurd/x86_64/sigreturn.c (Phase 7 step 5,
   the design's items 3 and 4): the Hurd's file, with what an interrupted
   RPC holds on Joist put back in the place of Mach's reply port: the
   thread's intr_port (in its Joist record) and its two windows
   (joist-sigframe.h).  The FPU and SSE registers are restored as on the
   Hurd (FXRSTOR from the frame, where the handler's entry stub saved
   them: trampoline.c).  Changes marked "Joist:".

   Copyright (C) 1991-2026 Free Software Foundation, Inc.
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

#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/msg.h>
#include <stdlib.h>

#include <cpuid.h>
#include <string.h>
#include <tls.h>
#include "joist-ports.h"
#include "joist-thread.h"
#include "joist-sigframe.h"

/* Joist: from the moment the interrupted code's FPU and SSE registers are
   put back (sigreturn_finish) to the return into that code, nothing may
   use one of them: what the compiler put in XMM0 there would be the
   interrupted code's XMM0 afterwards.  Two things make it certain.  The
   functions of this file that run then are compiled with the general
   registers alone (the compiler refuses a floating-point or vector
   operation in them, and vectorises nothing).  And what they call in other
   files (the state's unlock, and what that calls to wake a waiter) is
   checked in the linked program: tools/phase7/sigreturn-check.sh, run by
   tools/phase5/glibc-test.sh, follows every call from sigreturn_finish
   and stops the build at an instruction that names such a register
   (found in review, 2026-12-13: nothing used one then either, by the
   compiler's choice alone).  */
#define JOIST_GENERAL_REGS \
  __attribute__ ((__target__ ("general-regs-only")))

/* This is run on the thread stack after restoring it, to be able to
   unlock SS off sigstack.  */
void JOIST_GENERAL_REGS
__sigreturn2 (struct hurd_sigstate *ss, uintptr_t *usp,
              mach_port_t sc_reply_port)
{
  _hurd_sigstate_unlock (ss);

  /* Joist: no reply port to destroy or put back (an RPC is one Call).  */
  (void) sc_reply_port;

  void sigreturn2_trampoline (uintptr_t *usp) __attribute__ ((__noreturn__));
  sigreturn2_trampoline (usp);
}

asm("sigreturn2_trampoline:\n"
                /* Point the stack to the register dump.  */
                "movq %rdi, %rsp\n"
                /* Pop off the registers.  */
                "popq %r8\n"
                "popq %r9\n"
                "popq %r10\n"
                "popq %r11\n"
                "popq %r12\n"
                "popq %r13\n"
                "popq %r14\n"
                "popq %r15\n"
                "popq %rdi\n"
                "popq %rsi\n"
                "popq %rbp\n"
                "popq %rbx\n"
                "popq %rdx\n"
                "popq %rcx\n"
                "popq %rax\n"
                "popfq\n"
                /* Restore %rip and %rsp with a single instruction.  */
                "retq $128" );

static void sigreturn_finish (struct hurd_sigstate *ss,
			      struct sigcontext *scp)
     __attribute__ ((__noreturn__));

int JOIST_GENERAL_REGS
__sigreturn (struct sigcontext *scp)
{
  struct hurd_sigstate *ss;
  struct hurd_userlink *link = (void *) &scp[1];
  uintptr_t *usp;

  /* Stack usage while trampolining back:
   * register dump, 16B round-up, and rough estimation of usage in __sigreturn2
   * before unlocking ss.  */
  size_t tramp_usage = 17 * sizeof (uintptr_t) + 16 + 64;

  if (__glibc_unlikely (scp == NULL || (scp->sc_mask & _SIG_CANT_MASK)))
    return __hurd_fail (EINVAL);

  /* Respect the redzone.  */
  usp = (uintptr_t *) (scp->sc_ursp - 128);

  /* If we are to segfault, do it now before locking the ss.  Joist: by
     writing each byte back as it is, not by clearing: the frame's saved
     FPU state ends right under USP (trampoline.c puts it at the frame's
     end, below the red zone), and is restored only further down.  The
     Hurd's memset clears the last of it (on x86-64, with FXSAVE's form,
     the high halves of XMM10 to XMM15: Phase 7 step 5's FPU test).  */
  for (volatile unsigned char *p = (void *) usp - tramp_usage;
       p < (volatile unsigned char *) usp; p++)
    *p = *p;

  ss = _hurd_self_sigstate ();
  _hurd_sigstate_lock (ss);

  /* Remove the link on the `active resources' chain added by
     _hurd_setup_sighandler.  Its purpose was to make sure
     that we got called; now we have, it is done.  */
  _hurd_userlink_unlink (link);

  /* Restore the set of blocked signals, and the intr_port slot.  Joist:
     the record's (joist-thread.h), and the windows the interrupted code
     had set, if this is a frame of trampoline.c's.  Before the poll
     below: a signal taken there builds its frame from the record.  */
  ss->blocked = scp->sc_mask;
  {
    struct joist_thread *self = __joist_thread_self ();
    struct joist_sigextra *x = joist_sigextra (scp);
    __atomic_store_n (&self->intr_port, scp->sc_intr_port, __ATOMIC_RELAXED);
    if (x->magic == JOIST_SIGEXTRA_MAGIC)
      __joist_sig_restore (x->win_va, x->win_n);
  }

  /* Check for pending signals that were blocked by the old set.  */
  if (_hurd_sigstate_pending (ss) & ~ss->blocked)
    {
      /* There are pending signals that just became unblocked.  Wake up the
	 signal thread to deliver them.  But first, squirrel away SCP where
	 the signal thread will notice it if it runs another handler, and
	 arrange to have us called over again in the new reality.  */
      ss->context = scp;
      _hurd_sigstate_unlock (ss);
      __msg_sig_post (_hurd_msgport, 0, 0, __mach_task_self ());
      /* If a pending signal was handled, sig_post never returned.
	 If it did return, the pending signal didn't run a handler;
	 proceed as usual.  */
      _hurd_sigstate_lock (ss);
      ss->context = NULL;
    }

  if (scp->sc_onstack)
    ss->sigaltstack.ss_flags &= ~SS_ONSTACK;

  /* Joist: the rest in a function of its own, which the check follows
     (above).  */
  sigreturn_finish (ss, scp);
}

static void JOIST_GENERAL_REGS __attribute__ ((__noinline__, __noreturn__))
sigreturn_finish (struct hurd_sigstate *ss, struct sigcontext *scp)
{
  /* Respect the redzone (as __sigreturn's).  */
  uintptr_t *usp = (uintptr_t *) (scp->sc_ursp - 128);
  mach_port_t sc_reply_port;

#ifdef i386_XFLOAT_STATE
  if (scp->xstate)
    {
      if (scp->xstate->initialized)
	{
	  unsigned eax, ebx, ecx, edx;
	  __cpuid_count(0xd, 0, eax, ebx, ecx, edx);
	  switch (scp->xstate->fp_save_kind)
	    {
	    case 0: // FNSAVE
	      /* The save area by its address: a flexible array can't be an
		 "m" operand for clang.  */
	      asm volatile("frstor (%0)" : : "r" (scp->xstate->hw_state)
			   : "memory");
	      break;
	    case 1: // FXSAVE
	      /* Joist: the 64-bit form, as the handler's entry saved it
		 (trampoline.c: fxsave64).  The Hurd's fxrstor reads the
		 x87 instruction and operand pointers in the 32-bit form
		 (an offset and a selector): of a pointer above 4 GB the
		 high half was lost.  */
	      asm volatile("fxrstor64 (%0)" : : "r" (scp->xstate->hw_state), \
			   "a" (eax), "d" (edx) : "memory");
	      break;
	    default: // XSAVE, XSAVEOPT, XSAVEC, XSAVES
	      asm volatile("xrstor (%0)" : : "r" (scp->xstate->hw_state),   \
			   "a" (eax), "d" (edx) : "memory");
	      break;
	    }
	}
    }
  else
#endif
    if (scp->sc_fpused)
      /* Restore the FPU state.  Mach conveniently stores the state
         in the format the i387 `frstor' instruction uses to restore it.  */
      asm volatile ("frstor %0" : : "m" (scp->sc_fpsave));

  /* Copy the registers onto the user's stack, to be able to release the
     altstack (by unlocking sigstate).  Note that unless an altstack is used,
     the sigcontext will itself be located on the user's stack, so we may well
     be overwriting it here (or later in __sigreturn2).

     So: do this very carefully.  First, load sc_reply_port, which is the only
     other bit of sigcontext that __sigreturn2 needs.  Then copy the registers
     without reordering them, but skipping the ones we won't need.  We have to
     copy starting from the larger addresses down, since our register dump is
     located at a larger address than the sigcontext.  */

  sc_reply_port = scp->sc_reply_port;

  *--usp = scp->sc_rip;
  *--usp = scp->sc_rfl;
  *--usp = scp->sc_rax;
  *--usp = scp->sc_rcx;
  *--usp = scp->sc_rdx;
  *--usp = scp->sc_rbx;
  *--usp = scp->sc_rbp;
  *--usp = scp->sc_rsi;
  *--usp = scp->sc_rdi;
  *--usp = scp->sc_r15;
  *--usp = scp->sc_r14;
  *--usp = scp->sc_r13;
  *--usp = scp->sc_r12;
  *--usp = scp->sc_r11;
  *--usp = scp->sc_r10;
  *--usp = scp->sc_r9;
  *--usp = scp->sc_r8;

  void sigreturn_trampoline (struct hurd_sigstate *ss, uintptr_t *usp,
                             mach_port_t sc_reply_port)
                             __attribute__ ((__noreturn__));
  sigreturn_trampoline (ss, usp, sc_reply_port);
}

asm("sigreturn_trampoline:\n"
  /* Switch to the user's stack that we have just prepared, and call
     __sigreturn2.  We align the stack as per the ABI, but pass
     the original usp to __sigreturn2 as an argument.  */
                "movq %rsi, %rsp\n"
                "andq $-16, %rsp\n"
                "call __sigreturn2");

weak_alias (__sigreturn, sigreturn)
