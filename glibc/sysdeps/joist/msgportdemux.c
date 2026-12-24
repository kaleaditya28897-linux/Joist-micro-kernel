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

/* Joist replaces hurd/msgportdemux.c (Phase 5 step 7; Phase 7 steps 4 and
   5).  The Hurd's loop receives with mach_msg and calls the msg and exc
   demuxers as Mach's (mach_msg_header_t); on Joist the demuxers are
   joistmig's, which take Joist messages, and mach_msg isn't provided (the
   Phase 5 design's item 4), so the loop is Joist's own: a request received
   (__joist_mig_receive), served, its answer sent as the next request is
   awaited (__joist_mig_reply_receive), as libports' loops on Joist do.

   Phase 7 step 5 (the design's item 1): the signal thread receives on
   one endpoint, a port set (hurdsig.c's _hurdsig_init), and tells its
   three ports apart by the badge a request came with:

   - the message port: msg.defs, joistmig's demuxer (_S_msg_server).
     msg_sig_post answers for itself when the signal is delivered
     (hurdsig.c's hurdsig_reply, on the reply capability this thread
     holds for the Call) and returns MIG_NO_REPLY;
   - the fault port, the task's exception handler (0027): Joist's fault
     message, made a signal for the faulting thread (hurdsig.c's
     __joist_sig_fault), then answered "resume";
   - the poll port: a thread of this task that found its pending mark
     (joist-intr.c's __joist_sig_poll), served as msg_sig_post with signal
     0 from the task itself.

   Who may ask what (every argument is from outside):
   - the fault port's and the poll port's send rights never leave the
     task, so a message there is the kernel's or one of this task's
     threads'; a fault's words are checked where they are used
     (hurdsig.c's fault_signal and fault_sigstate);
   - msg_sig_post, msg_sig_post_untraced: the Hurd's signal_allowed (the
     reference port: the task's own port, or for SIGCONT the session's,
     for the terminal's signals the terminal's, for SIGIO and SIGURG a
     descriptor's);
   - msg_proc_newids, msg_del_auth: the task's own port (the Hurd's
     checks, hurdauth.c, hurdinit.c); msg_add_auth takes anybody's, as on
     the Hurd (it only ever adds what the caller already holds);
   - msg_get_init_port to msg_set_env_variable (the init ports and ints,
     the descriptors, the environment), msg_describe_ports: the Hurd's
     AUTHCHECK (the task's own port or its auth port), and here, first,
     never a null port: AUTHCHECK compares the caller's port with the
     program's auth port, and a Joist program has none (no auth server
     yet), so a null port would pass;
   - msg_report_wait: nobody's (what threads wait for is public on the
     Hurd too).  */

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

/* hurdsig.c's.  */
extern mach_port_t __joist_sig_set, __joist_sig_fault_port;
extern mach_port_t __joist_sig_poll_port;
extern void __joist_sig_fault (uint64_t r0, uint64_t addr, uint64_t pc,
			       mach_port_t thread);
extern void __joist_sig_poll_serve (void);
extern int __joist_sig_reply_owed;
extern int __joist_sig_waiting;
extern void __joist_sig_retry (void);
extern void __joist_sig_busy (void);
extern void __joist_sig_idle (void);
extern void __joist_sig_park_point (void);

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

/* The msg routines that take the caller's authority as their first port
   (AUTHCHECK's; above): msg.defs' numbers.  */
static int
wants_auth (int id)
{
  /* msg_del_auth (its task port: _hurd_refport_secure_p compares as
     AUTHCHECK does); msg_get_init_port to msg_set_env_variable, but for
     msg_get_environment and msg_get_env_variable, which have no such
     port (the Hurd answers them to whoever has the message port);
     msg_describe_ports.  */
  return id == 23003
	 || (id >= 23004 && id <= 23019 && id != 23016 && id != 23018)
	 || id == 23024;
}

/* Joist: PAGES of the calling thread's stack, below where it is, written
   once so that they are there.  A program at the end of its memory (mm
   has no page for a fault and passes it on: SIGBUS) must still be ended
   by this thread, which then can't have a new page for its own stack
   either (seen: glibc's signal/tst-minsigstksz-5, which hung; glibctest's
   "sigoom").  */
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

/* This is the code that the signal thread runs.  */
void *
_hurd_msgport_receive (void *arg)
{
  /* The messages' bodies: static, the thread is one (its stack is small
     when it isn't a pthread).  */
  static uint64_t in_words[JOIST_MIG_BUF_WORDS], out_words[JOIST_MIG_BUF_WORDS];
  struct joist_mig_msg in = { .buf = in_words }, out = { .buf = out_words };
  int answer = 0;
  uint64_t retry_at = 0;	/* when what waits is tried again; 0 nothing */

  /* Get our own sigstate cached so we never again have to take a lock to
     fetch it.  There is much code in hurdsig.c that operates with some
     sigstate lock held, which will deadlock with _hurd_thread_sigstate.

     Furthermore, in the pthread case this is the convenient spot
     to initialize _hurd_msgport_thread (see hurdsig.c:_hurdsig_init).  */

  /* Joist: 64 KiB of its stack there from the start (post_signal's
     frames, a fatal signal's way out).  */
  stack_there (16);

  _hurd_msgport_thread = _hurd_self_sigstate ()->thread;

  /* The three ports' badges (each has its send right by now: a badge is
     set once).  */
  struct jn_table *t = __joist_ports_lock ();
  uint64_t msg_badge = __jn_badge (t, _hurd_msgport);
  uint64_t fault_badge = __jn_badge (t, __joist_sig_fault_port);
  uint64_t poll_badge = __jn_badge (t, __joist_sig_poll_port);
  __joist_ports_unlock ();
  if (msg_badge == 0 || fault_badge == 0 || poll_badge == 0
      || msg_badge == fault_badge || msg_badge == poll_badge
      || fault_badge == poll_badge)
    __libc_fatal ("Joist: the signal thread's ports have no badges\n");

  /* (Serving, until the first receive: __joist_sig_idle.)  */
  __joist_sig_busy ();

  while (1)
    {
      /* While a signal waits for a thread to be out of a Call no poll
	 follows (hurdsig.c's post_signal), it is tried again a millisecond
	 later: by the clock, not by this receive's timeout alone (the
	 waiting thread's own polls, one at each Hurd critical section's
	 end, come oftener than that, and found the signal still left
	 alone: seen, the signals test's storm on 4 CPUs).  */
      uint64_t wait = JOIST_FOREVER;
      if (__joist_sig_waiting)
	{
	  uint64_t now;
	  __joist_clock (&now, NULL);
	  if (retry_at == 0)
	    retry_at = now + 1000000u;
	  if (now >= retry_at)
	    {
	      __joist_sig_retry ();
	      retry_at = now + 1000000u;
	    }
	  if (__joist_sig_waiting)
	    wait = retry_at > now ? retry_at - now : 1;
	  else
	    retry_at = 0;
	}
      else
	retry_at = 0;
      /* Nothing of any thread's signal state is held here, and none is
	 looked for until the receive is back: the states of threads that
	 ended while the last request was served are nobody's now
	 (hurdsig.c's _hurd_sigstate_delete).  */
      __joist_sig_idle ();
      int err = answer
	? __joist_mig_reply_receive (&out, __joist_sig_set, &in, wait)
	: __joist_mig_receive (__joist_sig_set, &in, wait);
      __joist_sig_busy ();
      /* An exec holds this thread here (hurdsig.c's __joist_sig_park):
	 the request, if there is one, is received and not begun.  */
      __joist_sig_park_point ();
      answer = 0;
      if (err == MACH_RCV_TIMED_OUT)
	continue;		/* (the retry above) */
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
      /* The request's reply is owed until something answers it.  */
      __joist_sig_reply_owed = 1;

      if (in.badge == fault_badge)
	{
	  /* The faulting thread's signal; it goes on, in its handler or
	     at the instruction again, when this is answered (or the task
	     has ended in there).  Any right but the thread's is none of a
	     fault's.  */
	  mach_port_t thread = in.ncaps >= 1 ? in.cap[0] : MACH_PORT_NULL;
	  if (in.ncaps >= 1)
	    in.cap[0] = MACH_PORT_NULL;
	  drop_rights (&in);
	  __joist_sig_fault (in.r[0], in.r[1], in.r[3], thread);
	  out.r[0] = 0;		/* resume */
	  answer = 1;
	  continue;
	}
      if (in.badge == poll_badge)
	{
	  drop_rights (&in);
	  __joist_sig_poll_serve ();
	}
      else if (in.badge != msg_badge)
	{
	  drop_rights (&in);
	  answer = 1;		/* (no such port in the set) */
	  continue;
	}
      else if (wants_auth (joist_mig_code (&in))
	       && !(in.ncaps >= 1 && MACH_PORT_VALID (in.cap[0])))
	{
	  out.r[0] = (uint32_t) EPERM;
	  drop_rights (&in);
	  answer = 1;
	  continue;
	}
      else
	{
	  (void) _S_msg_server (&in, &out);
	  int32_t ret = (int32_t) (uint32_t) out.r[0];
	  if (ret != MIG_NO_REPLY)
	    {
	      if (ret != 0)
		drop_rights (&in);
	      answer = 1;
	      continue;
	    }
	}
      /* A poll, or a routine that answers for itself (msg_sig_post).  If
	 it has not (a path of the Hurd's that sends no reply), the caller
	 must not wait for ever: answered now.  */
      if (__joist_sig_reply_owed)
	{
	  out.r[0] = 0;
	  answer = 1;
	}
    }
}
