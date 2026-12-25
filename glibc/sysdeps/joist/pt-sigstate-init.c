/* Initialize the signal state of a new thread.  Joist version.
   Copyright (C) 2002-2026 Free Software Foundation, Inc.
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
   License along with the GNU C Library;  if not, see
   <https://www.gnu.org/licenses/>.  */

#include <pthread.h>
#include <pt-internal.h>
#include <hurd/signal.h>
#include <ldsodefs.h>
#include "joist-thread.h"

/* The Hurd's (sysdeps/mach/hurd/htl/pt-sigstate-init.c) makes the new
   thread's state, which puts it on the list of states, and then marks it
   a receiver of the process's signals; and glibc's own threads on Joist
   (the fault thread, the itimer thread) took their mark off again when
   they started.  The signal thread looks at every state on the list
   between _hurd_sigstate_lock and _hurd_sigstate_unlock, which take and
   release the global state's lock by that mark: a mark changed in
   between leaves the global lock held for ever, or releases it under its
   holder.  Here the state is made with its mark, before anybody else can
   see it, and the mark never changes after (hurdsig.c,
   __joist_thread_sigstate_new): a receiver, unless the maker says the
   thread is one of glibc's own (joist-thread.h, sig_own_thread).

   As on the Hurd, the first thread (the main thread, made while
   _hurd_global_sigstate is not there yet) and the next (the signal
   thread) are left alone; the main thread is marked by _hurdsig_init,
   before there is another thread.  */
error_t
__pthread_sigstate_init (struct __pthread *thread)
{
  static int do_init_global;

  if (do_init_global)
    __joist_thread_sigstate_new (thread->kernel_thread,
				 !__joist_thread_self ()->sig_own_thread);
  else if (GL (dl_pthread_num_threads) >= 2)
    do_init_global = 1;

  return 0;
}

libc_hidden_def (__pthread_sigstate_init)
