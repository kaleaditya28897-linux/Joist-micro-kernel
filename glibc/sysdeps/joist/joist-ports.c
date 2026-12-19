/* libc's port names on Joist: the table, its lock and its kernel calls
   (Phase 5 step 7, the design's items 2 and 3).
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

#include "joist-ports.h"

/* One table in a program (joist-ports.h): nothing here in libc.so.  */
#if !(defined SHARED && IS_IN (libc))

#include "joist-sys.h"
#include "joist-names.c"

#include <libc-lock.h>
#include <tls.h>

static struct jn_table table;
static int table_made;
__libc_lock_define_initialized (static, lock)

/* A critical section (Phase 7 step 3, the design's item 1): every RPC
   takes this lock, so a signal handler's RPC on a thread interrupted
   holding it would wait for itself.  The count is the calling thread's:
   __joist_thread0 before its TLS is set up (start-up; tls.h copies it,
   at 0, into the TCB), its TCB's after; a thread ending
   (pt-thread-terminate.c) takes the lock only while its TCB is still its
   own, and the kernel's calls after it take none.  */
struct jn_table *
__joist_ports_lock (void)
{
  __joist_crit_enter (__joist_thread_self ());
  __libc_lock_lock (lock);
  if (!table_made)
    {
      __jn_init (&table, JOIST_FIXED_NAMES);
      table_made = 1;
    }
  return &table;
}
rtld_hidden_def (__joist_ports_lock)

void
__joist_ports_unlock (void)
{
  __libc_lock_unlock (lock);
  __joist_crit_leave (__joist_thread_self ());
}
rtld_hidden_def (__joist_ports_unlock)

rtld_hidden_def (__jn_allocate)
rtld_hidden_def (__jn_deallocate)
rtld_hidden_def (__jn_destroy)
rtld_hidden_def (__jn_get_refs)
rtld_hidden_def (__jn_insert_right)
rtld_hidden_def (__jn_mod_refs)
rtld_hidden_def (__jn_move_member)
rtld_hidden_def (__jn_reply_name)
rtld_hidden_def (__jn_set_payload)
rtld_hidden_def (__jn_type)
rtld_hidden_def (__jn_send_prepare)
rtld_hidden_def (__jn_send_done)
rtld_hidden_def (__jn_landing)
rtld_hidden_def (__jn_arrived)
rtld_hidden_def (__jn_unland)
rtld_hidden_def (__jn_pinned)
rtld_hidden_def (__jn_badge)
rtld_hidden_def (__jn_fork_plan)
rtld_hidden_def (__jn_fork_child)
rtld_hidden_def (__jn_fork_lost)
rtld_hidden_def (__jn_unpin)

/* The table's environment (joist-names.h): the kernel's calls on this
   task's own space, their codes as the kernel gives them.  */

int
__joist_names_endpoint (uint32_t dst)
{
  return __joist_sys (JOIST_SYS_OBJ_CREATE, JOIST_OBJ_ENDPOINT, dst, 0, 0,
		      NULL);
}

int
__joist_names_mint (uint32_t src, uint32_t dst, uint64_t badge)
{
  return __joist_sys (JOIST_SYS_CAP_MINT, src, dst,
		      JOIST_R_SEND | JOIST_R_GRANT, badge, NULL);
}

int
__joist_names_derive (uint32_t src, uint32_t dst)
{
  return __joist_sys (JOIST_SYS_CAP_DERIVE, src, dst,
		      JOIST_R_SEND | JOIST_R_GRANT, 0, NULL);
}

int
__joist_names_delete (uint32_t slot)
{
  return __joist_sys (JOIST_SYS_CAP_DELETE, slot, 0, 0, 0, NULL);
}

int
__joist_names_grow (uint32_t leaf)
{
  return __joist_sys (JOIST_SYS_CSPACE_GROW, leaf, 0, 0, 0, NULL);
}

int
__joist_names_shrink (uint32_t leaf)
{
  return __joist_sys (JOIST_SYS_CSPACE_SHRINK, leaf, 0, 0, 0, NULL);
}

/* cap_read (Joist's call 24): RDX the type | the rights << 8, R8 the
   badge, R10 the object's identity (0033, 0035; a frame's size, which the
   table doesn't ask).  */
int
__joist_names_read (uint32_t slot, uint32_t *type, uint32_t *rights,
		    uint64_t *badge, uint64_t *ident)
{
  register uint64_t r10 __asm__ ("r10") = 0;
  register uint64_t r8 __asm__ ("r8") = 0;
  register uint64_t r9 __asm__ ("r9") = 0;
  uint64_t rax = JOIST_SYS_CAP_READ, rdi = slot, rsi = 0, rdx = 0;
  __asm__ volatile ("syscall"
		    : "+a" (rax), "+D" (rdi), "+S" (rsi), "+d" (rdx),
		      "+r" (r10), "+r" (r8), "+r" (r9)
		    :
		    : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
  *type = (uint32_t) (rdx & 0xff);
  *rights = (uint32_t) ((rdx >> 8) & 0xff);
  *badge = r8;
  *ident = *type != JN_CAP_FRAME ? r10 : 0;
  return (int) rax;
}
rtld_hidden_def (__joist_names_read)

#endif
