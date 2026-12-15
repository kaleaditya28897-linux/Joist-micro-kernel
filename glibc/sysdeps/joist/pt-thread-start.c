/* Start a thread, htl on Joist (Phase 5 step 7, the design's item 7): a
   scheduling context of its own, bound to it; it runs from here.  The
   main thread runs already.  A context a terminated thread left is used
   again first (pt-thread-terminate.c).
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

#include <assert.h>
#include <errno.h>
#include <mach.h>
#include <stdlib.h>
#include <pt-internal.h>
#include <tls.h>
#include "joist-ports.h"
#include "joist-sys.h"

#define JOIST_SYS_SC_CREATE	50
#define JOIST_SYS_SC_BIND	51

/* Kept contexts tried before a new one is made.  */
#define SC_TRIES 4

static int
start (struct __pthread *thread)
{
  /* A context a terminated thread left, if one is free by now: its
     thread may not have finished dying, and the kernel then refuses the
     bind.  Phase 7 step 5, part 2: a few are tried, not one, since each
     context made stays for good (joist-sync.c), and what was tried in
     vain goes back.  The record has the context before the bind, at which
     the thread may run, and end.  */
  struct joist_sc_kept tried[SC_TRIES];
  unsigned int n = 0;
  int bound = 0;
  while (!bound && n < SC_TRIES)
    {
      uint32_t last = 0;
      uint32_t sc = __joist_sc_reuse (&last);
      if (sc == 0)
	break;
      thread->tcb->joist.sc = sc;
      if (__joist_sys (JOIST_SYS_SC_BIND, sc, thread->kernel_thread, 0, 0,
		       NULL) == JOIST_OK)
	{
	  bound = 1;
	  /* Its last thread is gone, then, and that thread's capability
	     with it: the name, kept taken until now, is free
	     (joist-sync.c).  */
	  if (last != 0)
	    {
	      struct jn_table *t = __joist_ports_lock ();
	      __jn_unpin (t, last);
	      __joist_ports_unlock ();
	    }
	}
      else
	{
	  thread->tcb->joist.sc = 0;
	  tried[n++] = (struct joist_sc_kept) { sc, last };
	}
    }
  while (n > 0)
    {
      n--;
      __joist_sc_keep (tried[n].sc, tried[n].thread);
    }
  if (bound)
    return 0;

  /* A new one: room for it in the list of kept ones first, which this
     thread can allocate and the thread that ends on it can't.  */
  unsigned int want;
  while ((want = __joist_sc_need ()) != 0)
    {
      struct joist_sc_kept *array = malloc (want * sizeof (*array));
      if (array == NULL)
	return EAGAIN;
      free (__joist_sc_grow (array, want));
    }
  uint32_t sc = 0;
    {
      struct jn_table *t = __joist_ports_lock ();
      int r = __jn_pinned (t, &sc);
      __joist_ports_unlock ();
      if (r != JN_OK)
	{
	  __joist_sc_unmade ();
	  return EAGAIN;
	}
      if (__joist_sys (JOIST_SYS_SC_CREATE, sc, JOIST_THREAD_PRIO,
		       JOIST_THREAD_PERIOD, JOIST_THREAD_PERIOD, NULL)
	  != JOIST_OK)
	{
	  t = __joist_ports_lock ();
	  __jn_unpin (t, sc);
	  __joist_ports_unlock ();
	  __joist_sc_unmade ();
	  return EAGAIN;
	}
    }
  thread->tcb->joist.sc = sc;
  if (__joist_sys (JOIST_SYS_SC_BIND, sc, thread->kernel_thread, 0, 0, NULL)
      != JOIST_OK)
    {
      __joist_sc_keep (sc, 0);
      thread->tcb->joist.sc = 0;
      return EAGAIN;
    }
  return 0;
}

int
__pthread_thread_start (struct __pthread *thread)
{
  static int do_start;

  /* It is in htl's table now (hurdsig.c's thread_ending).  */
  __joist_thread_self ()->sig_making = 0;

  if (!do_start)
    {
      /* The main thread is already running: do nothing.  */
      assert (__pthread_total == 1);
      do_start = 1;
      return 0;
    }
  int err = start (thread);
  if (err != 0)
    {
      /* pthread_create frees the TCB next, not what the record holds
	 (pt-setup.c made it).  */
      __joist_thread_free (&thread->tcb->joist);
      __joist_ipc_free (&thread->tcb->joist);
    }
  return err;
}
libc_hidden_def (__pthread_thread_start)
