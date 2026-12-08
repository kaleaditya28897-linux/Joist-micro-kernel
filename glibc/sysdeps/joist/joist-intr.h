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

#endif
