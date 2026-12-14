/* Stopping a thread as the signal thread will, and libports' cancel
   (joist-intr.c; Phase 7 step 3).  Stand-alone, as joist-thread.h: a
   test program and libports include it.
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

#ifndef _JOIST_INTR_H
#define _JOIST_INTR_H 1

#include <stdint.h>
#include <pthread.h>
#include <mach.h>
#include "joist-thread.h"

/* __joist_thread_interrupt's results (or -1: the suspend refused).  */
#define JOIST_INTR_STOPPED	0	/* suspended, in no critical section */
#define JOIST_INTR_DEFERRED	1	/* in one: marked, resumed */
#define JOIST_INTR_IN_RPC	2	/* suspended, about to make an RPC or
					   just back from one (its port) */
#define JOIST_INTR_ANSWERED	3	/* was in an RPC's Call: interrupted,
					   answered by the server, resumed */
#define JOIST_INTR_ABORTED	4	/* ... no answer: aborted (EINTR),
					   resumed */

/* Pthread ID's Joist record, its kernel thread in *KTHREAD; NULL if
   there is no such thread.  */
extern struct joist_thread *__joist_pthread_record (pthread_t id,
						    thread_t *kthread);
/* What the signal thread will do first (step 5; the design's item 2):
   THREAD (its record REC) suspended (which ends no wait: 0010, amended
   2026-12-03) and its state read (thread_read_regs' state word, REC's
   count and RPC port, the port in *PORT if not NULL).  In a critical
   section: marked pending and resumed (JOIST_INTR_DEFERRED).  Blocked in
   an RPC's Call: interrupt_operation to its port (the Hurd's
   _hurdsig_interrupt_timeout, 1000 ms), its answer awaited as long, and
   the Call aborted only if none comes; resumed (JOIST_INTR_ANSWERED or
   JOIST_INTR_ABORTED).  Else left suspended: JOIST_INTR_STOPPED, or
   JOIST_INTR_IN_RPC with the RPC's port.  */
extern int __joist_thread_interrupt (thread_t thread,
				     struct joist_thread *rec,
				     uint32_t *port);
/* libports' interrupt_operation on THREAD, one of this task's in an RPC:
   suspended, its blocking call aborted unless it is in a critical
   section, resumed (the Hurd's hurd_thread_cancel).  0 aborted, 1 not
   (in a critical section, or THREAD the caller), ESRCH not a thread of
   htl's.  */
extern int __joist_thread_cancel (thread_t thread);

/* ---- Phase 7 step 5 ---- */

/* The record of the thread whose kernel thread is THREAD (a thread of
   htl's), or NULL.  */
extern struct joist_thread *__joist_thread_record (thread_t thread);
/* The same, and in *HOLD the address of the word of the thread's htl
   cancel_lock (__joist_sig_prepare's HOLD).  */
extern struct joist_thread *__joist_thread_record_hold (thread_t thread,
						       const unsigned int **hold);

/* The poll (the mark's hook: joist-thread.h's __joist_crit_hook): a Call
   on the poll port, which the signal thread serves as msg_sig_post with
   signal 0 from the task itself.  */
extern mach_port_t __joist_sig_poll_port;
extern void __joist_sig_poll (void);

/* THREAD (its record REC) made ready for a handler, as the Hurd's
   post_signal does with thread_suspend, thread_abort and
   _hurdsig_abort_rpcs:
   JOIST_SIG_DELIVER  suspended, out of every call and wait (a wait
		      aborted, the poll being served answered by
		      ANSWER (ANSWER_ARG)), in no critical section: its
		      registers may be read, the frame written, and it is
		      resumed by the caller;
   JOIST_SIG_DEFER    no handler can run on it now (in a critical
		      section; in a Call's region, the Call ended first if
		      it is an interruptible RPC's, and left to be sent
		      again only if RESTART; in a Call no signal ends): its
		      record marked (crit_pending) and it is resumed; it
		      polls when it can, and the caller keeps the signal
		      pending until then;
   JOIST_SIG_WAIT     in a Call that is no RPC's and not its poll (a fault
		      of its being served), or htl's cancel_lock of the
		      thread is held (*HOLD nonzero; below): resumed, not
		      marked (it polls at nothing when the Call returns, or
		      the lock is given back); the caller keeps the signal
		      pending and tries again shortly.  Or in its poll,
		      sent and not yet received (2026-12-13: marked there,
		      it was left alone when the poll was served): the
		      caller tries again when it serves a poll, too;
   JOIST_SIG_FATAL    FAULT, and the fault is inside a critical section
		      or a Call's region;
   JOIST_SIG_GONE     no such thread.
   FAULT: the thread is in the fault's call the caller is serving (it is
   stopped there; the caller's answer resumes it).
   HOLD (or NULL): the word of the thread's cancel_lock.  htl takes that
   lock, a plain mutex, in every cancellation point
   (__pthread_enable_asynccancel, pthread_testcancel, pthread_setcancel*,
   pthread_cond_wait), outside any critical section, and a handler that
   calls a cancellation point (write, which is async-signal-safe) takes
   it too: a signal that stopped the thread with the lock held would have
   its handler wait for it for ever.  (Upstream's own fault: the Hurd's
   signal thread doesn't look.  Found by the storm of signals at a thread
   making file calls, one boot in about sixty.)  A fault can't wait, and
   doesn't: a thread that faults with the lock held is inside htl.
   HURD_CRIT (or NULL): the word of the thread's Hurd critical section
   lock (its signal state's critical_section_lock), read once the thread
   is stopped: while it is held RESTART counts as 0 (the Hurd's rule: an
   RPC in a critical section is ended without restart).  The caller
   reads it again, to keep the handler for the section's end, only on
   JOIST_SIG_DELIVER, when the thread is still stopped.  */
/* THREAD (suspended): the interruptible RPC it is blocked in, if any,
   ended (hurd_thread_cancel's _hurdsig_abort_rpcs).  */
extern void __joist_sig_end_rpc (thread_t thread, struct joist_thread *rec,
				 int restart);
#define JOIST_SIG_DELIVER	0
#define JOIST_SIG_DEFER		1
#define JOIST_SIG_FATAL		2
#define JOIST_SIG_WAIT		3
#define JOIST_SIG_GONE		(-1)
extern int __joist_sig_prepare (thread_t thread, struct joist_thread *rec,
				int restart, int fault,
				void (*answer) (void *), void *answer_arg,
				const unsigned int *hold,
				const unsigned int *hurd_crit);

#endif
