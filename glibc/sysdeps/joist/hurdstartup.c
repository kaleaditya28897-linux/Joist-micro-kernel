/* Initial program startup for running under the GNU Hurd.  On Joist.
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

/* Joist replaces hurd/hurdstartup.c (Phase 5 step 7, the design's item 8).
   There is no exec server to ask: the root (Joist's own code, which plays
   it) laid the new task's stack out as the Hurd's would after its
   exec_startup_get_info: ARGPTR is argc, then argv and envp (each ending
   in a null pointer), then a struct hurd_startup_data, all on the stack,
   and the arrays it points to (the descriptor table, the init ports and
   the init ints) in pages of their own, which glibc may deallocate.  The
   names in them are the task's slots.  */

#include <stdint.h>
#include <hurd.h>
#include "hurdstartup.h"
#ifndef SHARED
# include "joist-ports.h"	/* __joist_ask_pid, __jn_inherit: below */
#endif

mach_port_t *_hurd_init_dtable;
mach_msg_type_number_t _hurd_init_dtablesize;

extern void __mach_init (void);

#ifndef SHARED
/* exec (Phase 7 step 7, the design's item 6): the arrays' names past the
   start-up ones are ordinary send rights, each with as many references
   as the arrays name it (joist-names.h's __jn_inherit), so that closing
   the last descriptor of a port deletes the capability.  Before any name
   is allocated: called by _hurd_stack_setup (Joist's init-first.c) before
   the pre-init hooks, one of which makes an RPC, and an RPC allocates
   names (Phase 7 step 9: in _hurd_startup until then, after the hooks,
   and the first RPC's region took one of exec's names).  ARGPTR as
   _hurd_startup's; the block itself is read there as it always was.  A
   static program's start-up only, as the pid below: dynamic programs are
   step 10's, and their table is ld.so's.  */
void
attribute_hidden
__joist_startup_names (void **argptr)
{
  intptr_t *argcptr = (intptr_t *) argptr;
  char **argv = (char **) &argcptr[1];
  char **envp = &argv[argcptr[0] + 1];
  int envc = 0;
  while (envp[envc] != NULL)
    envc++;
  struct hurd_startup_data *d = (void *) &envp[envc + 1];
  struct jn_table *t = __joist_ports_lock ();
  (void) __jn_inherit (t, (uint32_t *) d->portarray, d->portarraysize);
  (void) __jn_inherit (t, (uint32_t *) d->dtable, d->dtablesize);
  __joist_ports_unlock ();
}
#endif

void
_hurd_startup (void **argptr, void (*main) (intptr_t *data, void *ctx),
	       void *ctx)
{
  __mach_init ();

  intptr_t *argcptr = (intptr_t *) argptr;
  char **argv = (char **) &argcptr[1];
  char **envp = &argv[argcptr[0] + 1];
  int envc = 0;
  while (envp[envc] != NULL)
    envc++;
  struct hurd_startup_data *d = (void *) &envp[envc + 1];
  _hurd_init_dtable = d->dtable;
  _hurd_init_dtablesize = d->dtablesize;

  /* (exec's names, the arrays': entered in libc's table by
     __joist_startup_names, above, which init-first.c calls before the
     pre-init hooks: Phase 7 step 9.)  */

#ifndef SHARED
  /* No proc server to give the program its pid: its starter does, through
     the bootstrap port (joist-special.c); without one it stays 0.  A
     static program's start-up only: ld.so takes this file from libc_pic.a,
     where _hurd_pid would pull libc's pid code into it; a dynamic
     program's libc will ask from its own initialisation when dynamic
     programs run on Joist.  */
  if (d->portarraysize <= INIT_PORT_PROC
      || d->portarray[INIT_PORT_PROC] == MACH_PORT_NULL)
    _hurd_pid = __joist_ask_pid ();
#endif

  (*main) (argcptr, ctx);

  /* Not reached: MAIN doesn't return.  */
  __builtin_trap ();
}
