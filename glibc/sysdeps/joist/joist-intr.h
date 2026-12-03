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
#define JOIST_INTR_IN_RPC	2	/* suspended, in an RPC (its port) */

/* Pthread ID's Joist record, its kernel thread in *KTHREAD; NULL if
   there is no such thread.  */
extern struct joist_thread *__joist_pthread_record (pthread_t id,
						    thread_t *kthread);
/* What the signal thread will do first (step 5): THREAD (its record REC)
   suspended; if it is in a critical section, marked pending and resumed
   (JOIST_INTR_DEFERRED); else left suspended, JOIST_INTR_STOPPED, or
   JOIST_INTR_IN_RPC with the RPC's port in *PORT (if not NULL).  */
extern int __joist_thread_interrupt (thread_t thread,
				     struct joist_thread *rec,
				     uint32_t *port);
/* libports' interrupt_operation on THREAD, one of this task's in an RPC:
   its blocking call aborted unless it is in a critical section.  0
   aborted, 1 not (in a critical section), ESRCH not a thread of htl's.  */
extern int __joist_thread_cancel (thread_t thread);

#endif
