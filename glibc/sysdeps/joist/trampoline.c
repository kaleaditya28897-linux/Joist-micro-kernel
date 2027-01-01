/* Joist replaces sysdeps/mach/hurd/x86/trampoline.c (Phase 7 step 5, the
   design's items 3 and 4): the Hurd's file for x86-64, with these
   differences, each marked "Joist:" where it is:

   - the FPU and SSE registers aren't read from the kernel (Joist's
     register record doesn't hold them: docs/abi.md, decision 0010): the
     handler is entered through a stub that saves them with FXSAVE into
     the frame before anything else runs, and the Hurd's sigreturn puts
     them back with FXRSTOR;
   - no "wait for the RPC's reply" entry: on Joist the interrupted RPC's
     Call has ended before the frame is made (joist-intr.c);
   - the frame keeps the interrupted thread's two windows
     (joist-sigframe.h).

   Set up thread_state for proc_handle_exceptions.  x86 version.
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

#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/userlink.h>
#include <thread_state.h>
#include <mach/exception.h>
#include <mach/machine/eflags.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
#include "hurdfault.h"
#include <sys/ucontext.h>
#include <tls.h>
#include "joist-thread.h"
#include "joist-intr.h"
#include "joist-sigframe.h"

#ifndef __x86_64__
# error "Joist is x86-64"
#endif

/* Fill in a siginfo_t structure for SA_SIGINFO-enabled handlers.  */
static void fill_siginfo (siginfo_t *si, int signo,
			  const struct hurd_signal_detail *detail,
			  const struct machine_thread_all_state *state)
{
  si->si_signo = signo;
  si->si_errno = detail->error;
  si->si_code = detail->code;

  /* XXX We would need a protocol change for sig_post to include
   * this information.  (Joist: a kill's code has its sender's pid,
   * below.)  */
  si->si_pid = -1;
  si->si_uid = -1;

  /* Address of the faulting instruction or memory access.  */
  if (detail->exc == EXC_BAD_ACCESS)
    si->si_addr = (void *) detail->exc_subcode;
  else
    {
      si->si_addr = (void *) state->basic.rip;
    }

  /* XXX On SIGCHLD, this should be the exit status of the child
   * process.  We would need a protocol change for the proc server
   * to send this information along with the signal.  */
  si->si_status = 0;

  /* Joist (Phase 7 step 6, the design's item 5): procstub's SIGCHLD
     carries them in its code; and a kill's code its sender's pid (step
     9's follow-up).  joist-sigframe.h, joist-sigcode.h.  */
  joist_sig_info (signo, detail->code, si);

  si->si_band = 0;              /* SIGPOLL is not supported yet.  */
  si->si_value.sival_int = 0;   /* sigqueue() is not supported yet.  */
}

/* Fill in a ucontext_t structure SA_SIGINFO-enabled handlers.  */
static void fill_ucontext (ucontext_t *uc, const struct sigcontext *sc)
{
  uc->uc_flags = 0;
  uc->uc_link = NULL;
  uc->uc_sigmask = sc->sc_mask;
  uc->uc_stack.ss_sp = (__ptr_t) sc->sc_ursp;
  uc->uc_stack.ss_size = 0;
  uc->uc_stack.ss_flags = 0;

  /* Registers.  */
  memcpy (&uc->uc_mcontext.gregs[REG_R8], &sc->sc_r8,
          (REG_ERR - REG_R8) * sizeof (long));
  uc->uc_mcontext.gregs[REG_TRAPNO] = 0;
  uc->uc_mcontext.gregs[REG_ERR] = 0;

  /* XXX FPU state.  */
  memset (&uc->uc_mcontext.fpregs, 0, sizeof (fpregset_t));
}


/* Joist: the FPU state of a context whose sigreturn a new signal
   interrupted (hurdsig.c's __joist_sig_keep_xstate), for the new frame:
   the signal thread's own copy, as its copy of the sigcontext is.  */
static struct
{
  struct i386_xfloat_state head;
  unsigned char hw[JOIST_FXSAVE_SIZE];
} kept_xstate __attribute__ ((aligned (64)));
static int kept_xstate_valid;

void
__joist_sig_keep_xstate (struct sigcontext *scp)
{
  kept_xstate_valid = 0;
  if (scp->xstate != NULL)
    {
      memcpy (&kept_xstate, scp->xstate, JOIST_XSTATE_SIZE);
      kept_xstate_valid = 1;
    }
}

struct sigcontext *
_hurd_setup_sighandler (struct hurd_sigstate *ss, const struct sigaction *action,
			__sighandler_t handler,
			int signo, struct hurd_signal_detail *detail,
			int rpc_wait,
			struct machine_thread_all_state *state)
{
  void trampoline (void);
  void firewall (void);
  void *sigsp;
  struct sigcontext *scp;
  int from_context = 0;
  struct
    {
      union
        {
          int signo;
          /* Make sure signo takes up a pointer-sized slot on the stack.
             (This should already be the case considering the siginfop
             pointer below, but better be explicit.)  */
          void *_pointer_sized;
        };
      union
	{
	  /* Extra arguments for traditional signal handlers */
	  struct
	    {
	      long int sigcode;
	      struct sigcontext *scp;       /* Points to ctx, below.  */
	    } legacy;

	  /* Extra arguments for SA_SIGINFO handlers */
	  struct
	    {
	      siginfo_t *siginfop;          /* Points to siginfo, below.  */
	      ucontext_t *uctxp;            /* Points to uctx, below.  */
	    } posix;
	};

      void *_pad;
      void *sigreturn_addr;
      void *sigreturn_returns_here;
      struct sigcontext *return_scp; /* Same; arg to sigreturn.  */

      /* NB: sigreturn assumes link is next to ctx.  */
      struct sigcontext ctx;
      struct hurd_userlink link;
      /* Joist: and this next to link (joist-sigframe.h).  */
      struct joist_sigextra joist;
      ucontext_t ucontext;
      siginfo_t siginfo;
      char _pad2[16];
      char xstate[];
      /* Don't add anything after xstate, as it's dynamically
         sized. */
    } *stackframe;

  _Static_assert (offsetof (typeof (*stackframe), sigreturn_addr) % 16 == 0,
                  "sigreturn_addr must be 16-byte aligned");
  /* The FXSAVE area (after xstate's header) must be 16-byte aligned; as
     on the Hurd it is 64-byte aligned, the frame being so.  */
  _Static_assert ((sizeof (*stackframe) + sizeof (struct i386_xfloat_state))
		  % 64 == 0,
                  "stackframe size must be multiple of 64-byte minus "
                  "sizeof(struct i386_xfloat_state), please adjust _pad2");
  _Static_assert (offsetof (typeof (*stackframe), joist)
		  == offsetof (typeof (*stackframe), link)
		     + sizeof (struct hurd_userlink),
		  "joist_sigextra is right after link");

  /* Joist: the thread's record (the signal thread found it before it
     stopped the thread: hurdsig.c).  */
  struct joist_thread *rec = __joist_sig_rec (ss);
  if (rec == NULL)
    return NULL;
  (void) rpc_wait;		/* (never: above) */

  if (ss->context)
    {
      /* We have a previous sigcontext that sigreturn was about
	 to restore when another signal arrived.  We will just base
	 our setup on that.  */
      if (! _hurdsig_catch_memory_fault (ss->context))
	{
	  memcpy (&state->basic, &ss->context->sc_i386_thread_state,
		  sizeof (state->basic));
	  state->set |= (1 << i386_REGS_SEGS_STATE);
	  from_context = 1;
	}
    }

  if (! machine_get_basic_state (ss->thread, state))
    return NULL;

  /* Save the original SP in the gratuitous `esp' slot.
     We may need to reset the SP (the `uesp' slot) to avoid clobbering an
     interrupted RPC frame.  */
  state->basic.rsp = state->basic.ursp;

  if ((action->sa_flags & SA_ONSTACK)
      && !(ss->sigaltstack.ss_flags & (SS_DISABLE|SS_ONSTACK)))
    {
      sigsp = ss->sigaltstack.ss_sp + ss->sigaltstack.ss_size;
      ss->sigaltstack.ss_flags |= SS_ONSTACK;
    }
  else
    {
      /* Per the ABI, we're not supposed to clobber 128 bytes below
         SP -- the red zone.  */
      sigsp = (char *) state->basic.ursp - 128;
    }

  /* Push the arguments to call `trampoline' on the stack.  Joist: the
     extended state is FXSAVE's, always.  */
  sigsp -= sizeof (*stackframe) + JOIST_XSTATE_SIZE;

  /* Align SP at 64 bytes. This is needed for two reasons:
   * - sigreturn_addr is 16-byte aligned within the stackframe
   *   struct, and this ensures that it ends up on a 16-byte aligned
   *   address, as required by the ABI.
   * - the save area needs its alignment, so we align the stackframe also
   *   at 64 bytes and add the required padding at the end, see the _pad2
   *   field.
   */
  sigsp = (void *) ((uintptr_t) sigsp & ~63UL);

  stackframe = sigsp;

  if (_hurdsig_catch_memory_fault (stackframe))
    {
      /* We got a fault trying to write the stack frame.
	 We cannot set up the signal handler.
	 Returning NULL tells our caller, who will nuke us with a SIGILL.  */
      return NULL;
    }
  else
    {
      extern void _hurdsig_longjmp_from_handler (void *, jmp_buf, int);

      /* Add a link to the thread's active-resources list.  We mark this as
	 the only user of the "resource", so the cleanup function will be
	 called by any longjmp which is unwinding past the signal frame.
	 The cleanup function (in sigunwind.c) will make sure that all the
	 appropriate cleanups done by sigreturn are taken care of.  */
      stackframe->link.cleanup = &_hurdsig_longjmp_from_handler;
      stackframe->link.cleanup_data = &stackframe->ctx;
      stackframe->link.resource.next = NULL;
      stackframe->link.resource.prevp = NULL;
      stackframe->link.thread.next = ss->active_resources;
      stackframe->link.thread.prevp = &ss->active_resources;
      if (stackframe->link.thread.next)
	stackframe->link.thread.next->thread.prevp
	  = &stackframe->link.thread.next;
      ss->active_resources = &stackframe->link;

      /* Set up the sigcontext from the current state of the thread.  */

      scp = &stackframe->ctx;
      scp->sc_onstack = ss->sigaltstack.ss_flags & SS_ONSTACK ? 1 : 0;

      /* struct sigcontext is laid out so that starting at sc_gs mimics a
	 struct i386_thread_state.  */
      _Static_assert (offsetof (struct sigcontext, sc_i386_thread_state)
		      % __alignof__ (struct i386_thread_state) == 0,
		      "sc_i386_thread_state layout mismatch");
      memcpy (&scp->sc_i386_thread_state,
	      &state->basic, sizeof (state->basic));

      /* Joist: the FPU and SSE registers.  The thread's own are saved by
	 the entry stub (below) into the frame, in the form sigreturn
	 restores (FXSAVE's); the signal thread writes the header.  After
	 an interrupted sigreturn they are the ones of the context it was
	 returning to, which the signal thread kept: copied, and the stub
	 told not to save (the thread's own are the ended handler's).  */
      struct i386_xfloat_state *xs = (void *) stackframe->xstate;
      memset (xs, 0, JOIST_XSTATE_SIZE);
      xs->initialized = 1;
      xs->fp_save_kind = 1;	/* FXSAVE */
      state->basic.r12 = (uintptr_t) xs->hw_state;
      if (from_context)
	{
	  if (kept_xstate_valid)
	    {
	      memcpy (xs, &kept_xstate, JOIST_XSTATE_SIZE);
	      state->basic.r12 = 0;
	    }
	  kept_xstate_valid = 0;
	}
      scp->xstate = xs;
      scp->sc_fpused = 0;
      assert ((uintptr_t) xs->hw_state % 64 == 0);

      /* Joist: the thread's windows as it set them (sigreturn sets them
	 again).  */
      stackframe->joist.magic = JOIST_SIGEXTRA_MAGIC;
      for (int k = 0; k < 2; k++)
	{
	  stackframe->joist.win_va[k] = rec->win_va[k];
	  stackframe->joist.win_n[k] = rec->win_n[k];
	}

      /* Set up the arguments for the signal handler.  */
      stackframe->signo = signo;
      if (action->sa_flags & SA_SIGINFO)
	{
	  stackframe->posix.siginfop = &stackframe->siginfo;
	  stackframe->posix.uctxp = &stackframe->ucontext;
	  fill_siginfo (&stackframe->siginfo, signo, detail, state);
	  fill_ucontext (&stackframe->ucontext, scp);
	}
      else
	{
	  /* Joist: a fault's detail is made by hurdsig.c's fault_signal,
	     which has no legacy codes: the POSIX code is given.  */
	  if (! detail->exc)
	    detail->code = 0;

	  stackframe->legacy.sigcode = detail->code;
	  stackframe->legacy.scp = &stackframe->ctx;
	}

      /* Set up the bottom of the stack.  */
      stackframe->sigreturn_addr = &__sigreturn;
      stackframe->sigreturn_returns_here = firewall; /* Crash on return.  */
      stackframe->return_scp = &stackframe->ctx;

      _hurdsig_end_catch_fault ();
    }

  /* Modify the thread state to call the trampoline code on the new stack.  */
  state->basic.rip = (uintptr_t) trampoline;
  state->basic.ursp = (uintptr_t) sigsp;
  /* We pass the handler function to the trampoline code in %r13.  */
  state->basic.r13 = (uintptr_t) handler;

  /* The x86 ABI says the DF bit is clear on entry to any function.  */
  state->basic.rfl &= ~EFL_DF;

  return scp;
}

/* The trampoline code follows.  Joist: the FPU and SSE registers saved
   first, into the area whose address is in %r12 (0: nothing to save),
   then the x87 state set as a function expects it (FNINIT; the Hurd's
   FNCLEX clears the pending exceptions alone).  MXCSR stays the
   interrupted code's, as on the Hurd.  */

asm ("trampoline:\n"
     "testq %r12, %r12\n"
     "jz 1f\n"
     "fxsave64 (%r12)\n"
     "1:\n"
     "fninit\n"
     /* Entry point for running the handler normally.  The arguments to the
        handler function are on the top of the stack:

        0(%rsp)  SIGNO
        8(%rsp)  SIGCODE
        16(%rsp) SCP

        Pop them off to the registers, to pass as arguments to the handler.
     */
     "popq %rdi\n"
     "popq %rsi\n"
     "popq %rdx\n"
     /* Pop the _pad member to make the stack 16-byte aligned, as per the
        ABI.  */
     "addq $8, %rsp\n"
     "call *%r13\n"		/* Call the handler function.  */
     /* The word at the top of stack is &__sigreturn; following are a dummy
        word to fill the slot for the address for __sigreturn to return to,
        and a copy of SCP for __sigreturn's argument.  Load the SCP as for a
        call, and "return" to calling __sigreturn (SCP); this call never
        returns.  */
     "movq 16(%rsp), %rdi\n"
     "ret");

asm ("firewall:\n"
     "hlt");
