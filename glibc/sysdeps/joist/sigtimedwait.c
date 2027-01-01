/* Joist replaces sysdeps/mach/hurd/sigtimedwait.c (Phase 7 step 5): the
   Hurd's waits by receiving on a port nobody sends to (mach_msg, which
   Joist doesn't provide), for the time out or for the handler's longjmp.
   Here the thread waits on its own notification.  Changes marked
   "Joist:".

   Implementation of sigtimedwait function from POSIX.1b.
   Copyright (C) 1996-2026 Free Software Foundation, Inc.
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

#include <errno.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/msg.h>
#include <hurd/sigpreempt.h>
#include <assert.h>
#include <string.h>
#include <sysdep-cancel.h>
#include <time.h>
#include <tls.h>
#include "joist-sys.h"
#include "joist-ports.h"
#include "joist-thread.h"
#include "joist-sigframe.h"

/* A wait: its preemptor, and what the preemptor and handler use.  Not the
   nested functions there were, which clang lacks: preempt_fun is given
   the preemptor; handler (run in the waiting thread) finds the wait whose
   signal has come, the innermost first.  */
struct waiter
{
  struct hurd_signal_preemptor preemptor;
  int signo;
  siginfo_t *info;
  sigset_t mask, blocked;
  jmp_buf buf;
};

static sighandler_t
preempt_fun (struct hurd_signal_preemptor *pe,
	     struct hurd_sigstate *ss,
	     int *sigp,
	     struct hurd_signal_detail *detail)
{
  struct waiter *w = (struct waiter *) pe;
  siginfo_t *info = w->info;

  if (w->signo)
    /* We've already been run; don't interfere. */
    return SIG_ERR;

  w->signo = *sigp;

  if (info)
    {
      info->si_signo = w->signo;
      info->si_errno = detail->error;
      info->si_code = detail->code;

      /* XXX */
      info->si_pid = -1;
      info->si_uid = -1;
      info->si_addr = (void *) NULL;
      info->si_status = 0;
      info->si_band = 0;
      info->si_value.sival_int = 0;
      /* Joist: SIGCHLD's pid, status and code, and a kill's sender
	 (joist-sigframe.h).  */
      joist_sig_info (w->signo, detail->code, info);
    }

  /* Make sure this is all kosher */
  assert (__sigismember (&w->mask, w->signo));

  /* Restore the blocking mask. */
  ss->blocked = w->blocked;

  return pe->handler;
}

static void
handler (int sig)
{
  struct hurd_sigstate *ss = _hurd_self_sigstate ();
  struct hurd_signal_preemptor *pe;

  for (pe = ss->preemptors; pe != NULL; pe = pe->next)
    if (pe->preemptor == &preempt_fun && ((struct waiter *) pe)->signo)
      break;
  assert (pe != NULL);
  struct waiter *w = (struct waiter *) pe;
  assert (sig == w->signo);
  longjmp (w->buf, 1);
}

int
__sigtimedwait (const sigset_t *set, siginfo_t *info,
		const struct timespec *timeout)
{
  struct hurd_sigstate *ss;
  sigset_t ready;
  int signo = 0;
  struct waiter w = { .info = info };
  struct hurd_signal_preemptor *const preemptor = &w.preemptor;
  int cancel_oldtype;
  /* Joist: the calling thread's record, and when the wait ends.  */
  struct joist_thread *self = __joist_thread_self ();
  struct timespec now;
  uint64_t end = JOIST_FOREVER;
  /* 1 if the wait has an end (END).  */
  int limited = 0;

  /* Joist: a time that is none is EINVAL (POSIX; the Hurd's doesn't
     look, and this file until 2026-12-13 added it up as it was).  */
  if (timeout != NULL
      && (timeout->tv_sec < 0
	  || timeout->tv_nsec < 0 || timeout->tv_nsec > 999999999))
    return __hurd_fail (EINVAL);

  /* (Its notification made, if it has none yet.)  */
  if (__joist_thread_sigwake (self) == MACH_PORT_NULL)
    return __hurd_fail (EAGAIN);

  if (set != NULL)
    /* Crash before locking */
    w.mask = *set;
  else
    __sigemptyset (&w.mask);

  ss = _hurd_self_sigstate ();
  cancel_oldtype = LIBC_CANCEL_ASYNC();
  _hurd_sigstate_lock (ss);

  /* See if one of these signals is currently pending.  */
  sigset_t pending = _hurd_sigstate_pending (ss);
  __sigandset (&ready, &pending, &w.mask);
  if (! __sigisemptyset (&ready))
    {
      for (signo = 1; signo < NSIG; signo++)
	if (__sigismember (&ready, signo))
	  {
	    __sigdelset (&ready, signo);
	    /* Joist: and no longer pending, in the thread's set or the
	       process's (locked with SS when the thread receives the
	       process's signals, and only then part of PENDING).  The
	       Hurd's leaves it pending: the next sigwait takes the same
	       signal again, and unblocked it is delivered as well.  Its
	       code kept for the siginfo below: the Hurd's gives the
	       signal's number alone, Joist SIGCHLD's pid, status and code
	       too (glibc's posix/tst-wait4 and tst-waitid take a stopped
	       child's SIGCHLD with sigwaitinfo), and a kill's sender.  */
	    long int code;
	    if (__sigismember (&ss->pending, signo))
	      {
		__sigdelset (&ss->pending, signo);
		code = ss->pending_data[signo].code;
	      }
	    else
	      {
		__sigdelset (&_hurd_global_sigstate->pending, signo);
		code = _hurd_global_sigstate->pending_data[signo].code;
	      }
	    if (info)
	      {
		memset (info, 0, sizeof *info);
		info->si_signo = signo;
		info->si_pid = -1;
		info->si_uid = -1;
		joist_sig_info (signo, code, info);
	      }
	    goto all_done;
	  }
      /* Huh?  Where'd it go? */
      abort ();
    }

  /* Wait for one of them to show up.  */

  if (!setjmp (w.buf))
    {
      /* Make the preemptor */
      preemptor->signals = w.mask;
      preemptor->first = 0;
      preemptor->last = -1;
      preemptor->preemptor = preempt_fun;
      preemptor->handler = handler;

      /* Install this preemptor */
      preemptor->next = ss->preemptors;
      ss->preemptors = preemptor;

      /* Unblock the expected signals */
      w.blocked = ss->blocked;
      ss->blocked &= ~w.mask;

      _hurd_sigstate_unlock (ss);

      /* Joist: wait on the thread's notification until the time is out
	 (for ever with no TIMEOUT: only the handler's longjmp ends it).
	 A signal that isn't one of the set's runs its handler and comes
	 back here (its delivery aborts the wait): waited again, for what
	 is left.  */
      /* A TIMEOUT longer than JOIST_SIGWAIT_LONGEST seconds (126 years)
	 is no limit: its nanoseconds added to the clock's would pass
	 2^64 and END be in the past, the wait over at once with EAGAIN
	 (found in review, 2026-12-13: TIMEOUT.tv_sec of 2^34 was enough).
	 Below it nothing overflows: 4 * 10^18 and the clock's count are
	 each under 2^62.  */
#define JOIST_SIGWAIT_LONGEST 4000000000u
      if (timeout && (uint64_t) timeout->tv_sec <= JOIST_SIGWAIT_LONGEST)
	{
	  __clock_gettime (CLOCK_MONOTONIC, &now);
	  end = (uint64_t) now.tv_sec * 1000000000u + (uint64_t) now.tv_nsec
		+ (uint64_t) timeout->tv_sec * 1000000000u
		+ (uint64_t) timeout->tv_nsec;
	  limited = 1;
	}
      for (;;)
	{
	  uint64_t left = JOIST_FOREVER;
	  if (limited)
	    {
	      __clock_gettime (CLOCK_MONOTONIC, &now);
	      uint64_t n = (uint64_t) now.tv_sec * 1000000000u
			   + (uint64_t) now.tv_nsec;
	      if (n >= end)
		break;
	      left = end - n;
	    }
	  if (__joist_thread_wait (self, JOIST_BIT_SIGWAKE, left) == 1
	      && limited)
	    break;
	}

      /* Timed out.  Joist: the preemptor is still there (the Hurd leaves
	 it, on the stack of a function that has returned): taken away,
	 the mask as it was, unless a signal of the set came at this very
	 moment (its handler's longjmp then comes instead of the return).  */
      _hurd_sigstate_lock (ss);
      if (w.signo == 0 && ss->preemptors == preemptor)
	{
	  ss->preemptors = preemptor->next;
	  ss->blocked = w.blocked;
	}
      _hurd_sigstate_unlock (ss);
      signo = __hurd_fail (EAGAIN);
      /* (ALL_DONE unlocks: held again for it.)  */
      _hurd_sigstate_lock (ss);
    }
  else
    {
      signo = w.signo;
      assert (signo);

      _hurd_sigstate_lock (ss);

      /* Delete our preemptor. */
      assert (ss->preemptors == preemptor);
      ss->preemptors = preemptor->next;
    }


all_done:
  _hurd_sigstate_unlock (ss);
  LIBC_CANCEL_RESET (cancel_oldtype);

  return signo;
}
libc_hidden_def (__sigtimedwait)
weak_alias (__sigtimedwait, sigtimedwait)
