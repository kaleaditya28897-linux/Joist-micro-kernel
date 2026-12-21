/* Copyright (C) 1993-2026 Free Software Foundation, Inc.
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

/* Joist's copy of sysdeps/mach/hurd/_exit.c (Phase 5 step 7, the design's
   item 11 d; Phase 7 step 4), changed in one place: the exit status goes
   to the bootstrap port too, if there is one (the program's starter:
   user/glibcroot), in a message of Joist's own (joist-special.c), before
   the task ends itself.  */

#include <unistd.h>
#include <hurd.h>
#include <hurd/port.h>
#include <sysdep.h>
#include <sys/wait.h>
#include "joist-ports.h"
#if IS_IN (rtld)
# undef JOIST_FORK_TIMING	/* (the stamps are _Fork.c's, not ld.so's) */
#endif
#include "joist-forktime.h"

void
_hurd_exit (int status)
{
  FORK_TIME (FT_C_EXIT);
  if (_hurd_ports != NULL)
    /* Give the proc server our exit status.  */
    __USEPORT (PROC, __proc_mark_exit (port, status, 0));
  FORK_TIME (FT_C_MARKED);
  /* Joist: and the program's starter, if it has one (a bootstrap port:
     user/glibcroot, which is no client of the process server and learns
     the status here, with a proc server or without; Phase 7 step 4).  */
  __joist_report_exit (status);

  FORK_TIME (FT_C_END);
  /* Commit suicide.  */
  __task_terminate (__mach_task_self ());

  /* Perhaps the cached mach_task_self was bogus.  */
  __task_terminate ((__mach_task_self) ());

  /* This sucker really doesn't want to die.  */
  while (1)
    {
#ifdef LOSE
      LOSE;
#else
      volatile const int zero = 0, one = 1;
      volatile int lossage = one / zero;
#endif
    }
}

void
_exit (int status)
{
  _hurd_exit (W_EXITCODE (status, 0));
}
libc_hidden_def (_exit)
#ifndef NO_RTLD_HIDDEN
rtld_hidden_def (_exit)
#endif
weak_alias (_exit, _Exit)
