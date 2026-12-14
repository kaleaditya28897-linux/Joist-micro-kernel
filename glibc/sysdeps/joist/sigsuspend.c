/* Joist replaces sysdeps/mach/hurd/sigsuspend.c (Phase 7 step 5): the
   Hurd's waits for a message on a fresh port the signal thread sends to
   (mach_msg, which Joist doesn't provide).  Here the thread waits on its
   own notification, and SS->suspended is the name of the capability
   that signals it (hurdsig.c's wake_sigsuspend).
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

#include <errno.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/msg.h>
#include <sysdep-cancel.h>
#include <tls.h>
#include "joist-sys.h"
#include "joist-ports.h"
#include "joist-thread.h"

/* Change the set of blocked signals to SET,
   wait until a signal arrives, and restore the set of blocked signals.  */
int
__sigsuspend (const sigset_t *set)
{
  struct hurd_sigstate *ss;
  sigset_t newmask, oldmask, pending;
  int cancel_oldtype;

  if (set != NULL)
    /* Crash before locking.  */
    newmask = *set;

  /* Joist: the capability the signal thread wakes this thread by; a
     wake-up left from an earlier wait is taken first, so that only one
     sent from now on ends this wait.  */
  struct joist_thread *self = __joist_thread_self ();
  mach_port_t wake = __joist_thread_sigwake (self);
  if (wake == MACH_PORT_NULL)
    return __hurd_fail (EAGAIN);
  (void) __joist_thread_wait (self, JOIST_BIT_SIGWAKE, 0);

  ss = _hurd_self_sigstate ();

  _hurd_sigstate_lock (ss);

  oldmask = ss->blocked;
  if (set != NULL)
    /* Change to the new blocked signal mask.  */
    ss->blocked = newmask & ~_SIG_CANT_MASK;

  /* Notice if any pending signals just became unblocked.  */
  pending = _hurd_sigstate_pending (ss) & ~ss->blocked;

  /* Tell the signal thread to message us when a signal arrives.  */
  ss->suspended = wake;
  _hurd_sigstate_unlock (ss);

  if (pending)
    /* Tell the signal thread to check for pending signals.  */
    __msg_sig_post (_hurd_msgport, 0, 0, __mach_task_self ());

  /* Wait for the signal thread's wake-up: it comes when a handler has
     been set running on this thread (which then runs before the wait
     returns).  A wait ended otherwise (the handler's delivery aborts it)
     is made again until the wake-up is there.  */

  cancel_oldtype = LIBC_CANCEL_ASYNC();
  while (__joist_thread_wait (self, JOIST_BIT_SIGWAKE, JOIST_FOREVER) != 0)
    ;
  LIBC_CANCEL_RESET (cancel_oldtype);

  /* Restore the old mask and check for pending signals again.  */
  _hurd_sigstate_lock (ss);
  ss->blocked = oldmask;
  pending = _hurd_sigstate_pending(ss) & ~ss->blocked;
  _hurd_sigstate_unlock (ss);

  if (pending)
    /* Tell the signal thread to check for pending signals.  */
    __msg_sig_post (_hurd_msgport, 0, 0, __mach_task_self ());

  /* We've been interrupted!  And a good thing, too.
     Otherwise we'd never return.
     That's right; this function always returns an error.  */
  return __hurd_fail (EINTR);
}
libc_hidden_def (__sigsuspend)
weak_alias (__sigsuspend, sigsuspend)
