/* A signal's code between processes on Joist: msg_sig_post's sigcode
   (Phase 7 step 6, SIGCHLD's; step 9's follow-up, kill's sender).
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

/* msg_sig_post carries a signal's number and one 32-bit word, its code
   (hurd/msg.defs: sigcode, a natural_t), which the receiver takes as the
   int it is (hurdsig.c's _S_msg_sig_post) and a handler's siginfo_t gets
   as si_code.  On the Hurd that is all it carries: si_pid is -1 always.
   On Joist two kinds of code carry more, and this file is the whole of
   what they mean (plain C, no header of glibc's, so that glibc/test
   checks it on the host):

   1. A signal sent by kill (sysdeps/joist/kill.c; the owner, 2026-12-31):
      bit 31 set, bit 30 clear, bits 0-29 the sender's process ID, which
      is 1 to 0x3fffffff.  As an int it is INT_MIN + pid: -2147483647 to
      -1073741825.  A handler's siginfo_t and sigtimedwait's get si_code
      SI_USER (0, what kill sent before) and si_pid the sender; everything
      else that reads a code (a preemptor's range, proc_mark_stop, the
      crash server) gets SI_USER, as before.  A sender whose pid doesn't
      fit sends SI_USER itself, and its signal has si_pid -1, as before.

      The pid is the sender's word: the receiver checks that the sender
      may signal it (msg_sig_post's reference port), not who it is, so a
      process that may signal another can name any pid.  Known and
      accepted for now (the owner, 2026-12-31): Phase 8's proc sends
      kill's signals itself and knows the sender.

   2. SIGCHLD from the process server (user/procstub/procstub.c's
      chld_code; step 6's design, item 5): positive, si_code in bits 0-3
      (CLD_EXITED, 1, to CLD_CONTINUED, 6), si_status in bits 4-11, the
      child's process ID in bits 12-30 (0: not known, si_pid -1).

   Every other code is itself and names nobody: si_pid is -1.  Those are
   the codes of the task's own making, never sent: a fault's (SEGV_MAPERR
   and its like, small and positive, made by hurdsig.c's fault_signal
   from the kernel's fault message), raise's and pthread_kill's (the
   signal's number, as the Hurd's htl gives it), an interval timer's
   (SI_TIMER, negative and small); and 0 from anyone who posts with no
   code (the Hurd's hurd_sig_post, ptrace; a kill by a program linked
   with another libc).  SI_ASYNCIO to SI_QUEUE are -4 to -1: bits 31 and
   30 both set, so none of them is a kill's code.  */

#ifndef _JOIST_SIGCODE_H
#define _JOIST_SIGCODE_H 1

#include <stdint.h>

#define JOIST_SIGCODE_KILL	0x80000000u	/* bit 31 set, bit 30 clear */
#define JOIST_SIGCODE_KILL_MASK	0xc0000000u
#define JOIST_SIGCODE_PID_MAX	0x3fffffff	/* bits 0-29 */

/* What kill sends as its code: SENDER's pid marked as kill's, or 0
   (SI_USER and nobody) if it has none that fits.  */
static inline uint32_t
joist_sigcode_kill (int32_t sender)
{
  return (sender > 0 && sender <= JOIST_SIGCODE_PID_MAX
	  ? JOIST_SIGCODE_KILL | (uint32_t) sender : 0);
}

/* The sender's pid if CODE (a received code, widened from its int) is a
   kill's; 0 if it is any other code.  */
static inline int32_t
joist_sigcode_kill_pid (long int code)
{
  uint32_t c = (uint32_t) code;
  if (code != (long int) (int32_t) c)
    return 0;			/* not an int's value: nobody sent it */
  if ((c & JOIST_SIGCODE_KILL_MASK) != JOIST_SIGCODE_KILL)
    return 0;
  return (int32_t) (c & JOIST_SIGCODE_PID_MAX);	/* (0: no pid, none) */
}

/* CODE for everything that wants a code and no sender: a kill's is 0
   (SI_USER), any other is itself.  */
static inline long int
joist_sigcode_plain (long int code)
{
  return joist_sigcode_kill_pid (code) != 0 ? 0 : code;
}

/* SIGCHLD's code from the process server: 1 and its parts (si_code,
   si_status, si_pid) in *CLD, *STATUS and *PID (-1: not known), or 0 if
   CODE is not one (nothing written).  For a signal that is SIGCHLD only:
   the caller's to check.  */
#define JOIST_SIGCODE_CLD_FIRST	1	/* CLD_EXITED */
#define JOIST_SIGCODE_CLD_LAST	6	/* CLD_CONTINUED */
static inline int
joist_sigcode_chld (long int code, int *cld, int *status, int32_t *pid)
{
  uint32_t c = (uint32_t) code;
  if (code <= 0 || code != (long int) (int32_t) c
      || (c & 0xf) < JOIST_SIGCODE_CLD_FIRST
      || (c & 0xf) > JOIST_SIGCODE_CLD_LAST)
    return 0;
  *cld = (int) (c & 0xf);
  *status = (int) ((c >> 4) & 0xff);
  *pid = (c >> 12) != 0 ? (int32_t) (c >> 12) : -1;
  return 1;
}

#endif
