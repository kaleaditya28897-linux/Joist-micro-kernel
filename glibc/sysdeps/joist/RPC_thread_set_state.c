/* thread_set_state on Joist (Phase 5 step 7): i386_THREAD_STATE into the
   thread's register record (read, changed, written), another thread's
   only; i386_FSGS_BASE_STATE, the TLS base, by thread_set_tls (Phase 7
   step 2, 0010's amendment of 2026-12-02), one call that sets the base
   and nothing else, the calling thread's own included (tls.h's
   _hurd_tls_new and _hurd_tls_fork, htl's pt-setup.c: every place glibc
   sets the base comes here).  No path writes the calling thread's own
   record any more, so none comes back to the read's return (docs/abi.md,
   "A thread writing its own record": the flag Phase 5 kept for it is
   gone).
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

#include "joist-state.h"
#include <tls.h>

kern_return_t
__thread_set_state (thread_t thread, int flavor, thread_state_t state,
		    mach_msg_type_number_t count)
{
  /* i386_REGS_SEGS_STATE: as i386_THREAD_STATE (RPC_thread_get_state.c).  */
  if (flavor == i386_THREAD_STATE || flavor == i386_REGS_SEGS_STATE
      ? count < i386_THREAD_STATE_COUNT
      : flavor == i386_FSGS_BASE_STATE ? count < i386_FSGS_BASE_STATE_COUNT
      : 1)
    return KERN_INVALID_ARGUMENT;
  if (flavor == i386_FSGS_BASE_STATE)
    /* The base alone.  gs_base has nowhere to go (Joist's record has the
       FS base only, and FSGSBASE is off): ignored, as before.  A base that
       isn't a user address is refused, as any capability error is.  */
    return __joist_sys (JOIST_SYS_THREAD_SET_TLS, thread,
			((const struct i386_fsgs_base_state *) state)->fs_base,
			0, 0, NULL) == JOIST_OK
	   ? KERN_SUCCESS : KERN_INVALID_ARGUMENT;
  if (thread == __joist_thread_self ()->self)
    return KERN_INVALID_ARGUMENT;	/* its own pc and sp: as Mach, no */
  struct joist_regs j;
  kern_return_t r = joist_regs_read (thread, &j);
  if (r != KERN_SUCCESS)
    return r;
  joist_regs_from_mach (&j, (const struct i386_thread_state *) state);
  return __joist_sys (JOIST_SYS_THREAD_WRITE_REGS, thread, (uintptr_t) &j, 0,
		      0, NULL) == JOIST_OK ? KERN_SUCCESS : KERN_INVALID_ARGUMENT;
}
weak_alias (__thread_set_state, thread_set_state)
