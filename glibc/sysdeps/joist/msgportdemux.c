/* The signal thread's message port, on Joist.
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

/* Joist replaces hurd/msgportdemux.c (Phase 5 step 7; Phase 7 step 4).
   The Hurd's loop receives with mach_msg and calls the msg and exc
   demuxers as Mach's (mach_msg_header_t); on Joist the demuxers are
   joistmig's, which take Joist messages, and mach_msg isn't provided (the
   Phase 5 design's item 4), so the loop is Joist's own: a request received
   on the message port (__joist_mig_receive), msg.defs' server called, its
   answer sent as the next request is awaited (__joist_mig_reply_receive),
   as libports' loops on Joist do.

   Phase 7 step 4: the signal thread is started as soon as a program has
   a process server (_hurd_new_proc_init, which gives proc this port), so
   the loop must serve from then on: the msg routines that only read or
   set the program's state (its init ports and ints, its descriptors, its
   environment) are answered here.  What step 5 (signals) adds: Joist's
   fault messages in the exception server's place (0027: this thread is
   the task's exception handler), and msg_sig_post's own reply (it
   answers through its reply port and returns MIG_NO_REPLY, which here
   leaves the request unanswered until its reply capability is saved).  */

#include <hurd.h>
#include <hurd/signal.h>
#include <mach/mig_errors.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>	/* __libc_fatal */
#include "joist_mig.h"
#include "joist-sys.h"
#include "joist-ports.h"

extern int _S_msg_server (struct joist_mig_msg *in, struct joist_mig_msg *out);

/* A failed request's rights: dropped, as mach_msg_server's
   mach_msg_destroy does (a receive right by its reference).  */
static void
drop_rights (struct joist_mig_msg *in)
{
  for (uint32_t i = 0; i < in->ncaps; i++)
    if (MACH_PORT_VALID (in->cap[i])
	&& __mach_port_deallocate (__mach_task_self (), in->cap[i]) != 0)
      (void) __mach_port_mod_refs (__mach_task_self (), in->cap[i],
				   MACH_PORT_RIGHT_RECEIVE, -1);
  in->ncaps = 0;
}

/* This is the code that the signal thread runs.  */
void *
_hurd_msgport_receive (void *arg)
{
  /* The messages' bodies: static, the thread is one (its stack is small
     when it isn't a pthread).  */
  static uint64_t in_words[JOIST_MIG_BUF_WORDS], out_words[JOIST_MIG_BUF_WORDS];
  struct joist_mig_msg in = { .buf = in_words }, out = { .buf = out_words };
  int answer = 0;

  /* Get our own sigstate cached so we never again have to take a lock to
     fetch it.  There is much code in hurdsig.c that operates with some
     sigstate lock held, which will deadlock with _hurd_thread_sigstate.

     Furthermore, in the pthread case this is the convenient spot
     to initialize _hurd_msgport_thread (see hurdsig.c:_hurdsig_init).  */

  _hurd_msgport_thread = _hurd_self_sigstate ()->thread;

  while (1)
    {
      int err = answer
	? __joist_mig_reply_receive (&out, _hurd_msgport, &in, JOIST_FOREVER)
	: __joist_mig_receive (_hurd_msgport, &in, JOIST_FOREVER);
      answer = 0;
      if (err == MACH_RCV_INVALID_NAME || err == MACH_RCV_PORT_DIED)
	/* The message port is gone: nothing can reach this thread again
	   (never in a running program; not a loop that spins).  */
	__libc_fatal ("Joist: the signal thread's message port is gone\n");
      if (err)
	continue;		/* the answer refused; the next request */

      out.r[0] = (uint32_t) MIG_BAD_ID;
      out.r[1] = out.r[2] = out.r[3] = 0;
      out.ncaps = 0;
      out.len = 0;
      (void) _S_msg_server (&in, &out);
      int32_t ret = (int32_t) (uint32_t) out.r[0];
      if (ret == MIG_NO_REPLY)
	continue;
      if (ret != 0)
	drop_rights (&in);
      answer = 1;
    }
}
