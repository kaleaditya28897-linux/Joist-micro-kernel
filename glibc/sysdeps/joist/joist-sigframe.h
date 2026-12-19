/* Joist's part of a signal's frame (Phase 7 step 5, the design's items 3
   and 4): what trampoline.c puts there beside the Hurd's, and sigreturn.c
   takes back.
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

#ifndef _JOIST_SIGFRAME_H
#define _JOIST_SIGFRAME_H 1

#include <stdint.h>
#include <signal.h>
#include <hurd/userlink.h>
#include <mach/machine/thread_status.h>

/* In the frame right after the sigcontext's link (which sigreturn already
   takes to be next to the sigcontext): the interrupted thread's two
   windows (joist-thread.h's win_va, win_n), which a handler's RPCs set
   and clear for themselves; sigreturn sets them again.  MAGIC says the
   frame is one of trampoline.c's.  (The rest of what an interrupted RPC
   holds outside the registers, the IPC buffer's words and the receive
   slots, needs no place here: no handler runs while they are in use,
   joist-thread.h's in_ipc.  intr_port is in the sigcontext, as on the
   Hurd.)  */
struct joist_sigextra
{
  uint64_t magic;
  uint64_t win_va[2];
  uint64_t win_n[2];
};
#define JOIST_SIGEXTRA_MAGIC 0x4a53494746524d31ull	/* "JSIGFRM1" */

static inline struct joist_sigextra *
joist_sigextra (struct sigcontext *scp)
{
  return (struct joist_sigextra *) ((struct hurd_userlink *) &scp[1] + 1);
}

/* The FPU and SSE registers (item 4): saved by the handler's entry stub
   with FXSAVE, in the frame, in the form the Hurd's sigcontext points to
   (struct i386_xfloat_state, fp_save_kind 1: FXSAVE), so sigreturn's
   FXRSTOR puts them back.  */
#define JOIST_FXSAVE_SIZE 512
#define JOIST_XSTATE_SIZE (sizeof (struct i386_xfloat_state) + JOIST_FXSAVE_SIZE)

/* hurdsig.c's, when a signal comes to a thread inside sigreturn: SCP is
   the signal thread's copy of the context being returned to, whose frame
   the new one is about to be written over; its FPU state copied too
   (trampoline.c keeps the copy for the new frame).  */
extern void __joist_sig_keep_xstate (struct sigcontext *scp) attribute_hidden;
/* SS's thread's Joist record, or NULL (hurdsig.c).  */
struct hurd_sigstate;
struct joist_thread;
extern struct joist_thread *__joist_sig_rec (struct hurd_sigstate *ss)
  attribute_hidden;

/* SIGCHLD's siginfo from its code (Phase 7 step 6, the design's item 5):
   procstub's SIGCHLD carries si_code in bits 0-3 (CLD_EXITED ..
   CLD_CONTINUED), si_status in bits 4-11, the child's pid in bits 12-30
   (0: not known); user/procstub/procstub.c's chld_code.  The Hurd's proc
   sends no more than a code, and its glibc leaves si_status 0 and si_pid
   -1.  Anything else is left as it is.  For a handler's siginfo
   (trampoline.c) and sigtimedwait's (sigtimedwait.c).  */
static inline void
joist_chld_info (int signo, long int code, siginfo_t *si)
{
  if (signo == SIGCHLD && code > 0
      && (code & 0xf) >= CLD_EXITED && (code & 0xf) <= CLD_CONTINUED)
    {
      unsigned int c = (unsigned int) code;
      si->si_code = c & 0xf;
      si->si_status = (c >> 4) & 0xff;
      si->si_pid = (c >> 12) != 0 ? (pid_t) (c >> 12) : -1;
    }
}

#endif
