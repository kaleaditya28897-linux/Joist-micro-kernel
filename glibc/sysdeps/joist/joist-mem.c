/* The task's address reservations in libc (Phase 5 step 7).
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

#include "joist-mem.h"

/* One table in a program (joist-mem.h): nothing here in libc.so.  */
#if !(defined SHARED && IS_IN (libc))

#include "joist-sys.h"
#include "joist-ports.h"
#include "joist-vm.c"

#include <libc-lock.h>
#include <tls.h>

static struct jv_table table;
__libc_lock_define_initialized (static, lock)

/* The table starts empty (bss): what start-up mapped (the program, its
   stack) is not in it, so vm_allocate can't place anything there.  */
/* A critical section (Phase 7 step 3, the design's item 1), as every
   Joist lock: mm's view is reached from vm_allocate, mmap and malloc.  */
struct jv_table *
__joist_vm_lock (void)
{
  __joist_crit_enter (__joist_thread_self ());
  __libc_lock_lock (lock);
  return &table;
}
rtld_hidden_def (__joist_vm_lock)

void
__joist_vm_unlock (void)
{
  __libc_lock_unlock (lock);
  __joist_crit_leave (__joist_thread_self ());
}
rtld_hidden_def (__joist_vm_unlock)

rtld_hidden_def (__jv_allocate)
rtld_hidden_def (__jv_deallocate)
rtld_hidden_def (__jv_vm_protect)
rtld_hidden_def (__jv_vm_region)
rtld_hidden_def (__jv_hold)
rtld_hidden_def (__jv_unhold)
rtld_hidden_def (__jv_map_file)
rtld_hidden_def (__jv_sync_next)

/* The table's environment (joist-vm.h): a request to mm, its result; a
   Call the kernel refused is none of mm's results (KERN_FAILURE).  */
int
__joist_vm_mm (int req, uint64_t page, uint64_t pages, uint32_t perms)
{
  static const uint32_t reqs[] =
    {
      [JV_MM_MAP_ANON] = JOIST_MM_MAP_ANON,
      [JV_MM_UNMAP] = JOIST_MM_UNMAP,
      [JV_MM_PROTECT] = JOIST_MM_PROTECT,
    };
  uint64_t msg[4] = { reqs[req], page, pages, perms };
  if (__joist_call (JOIST_MM_SLOT, msg, JOIST_FOREVER) != JOIST_OK)
    return -1;
  return msg[0] > INT32_MAX ? -1 : (int) msg[0];
}

/* MM_REQ_MAP_FILE (Phase 6 step 7): the pager capability OBJ copied into
   the message as joist_mig_call copies a right (the name keeps its own:
   mmap deallocates it after), the Call made with the names' lock let
   go.  mm answers when the file is ready (its PG_HELLO, a helper's).  */
int
__joist_vm_mm_file (uint64_t page, uint64_t pages, uint32_t perms,
		    uint64_t file_page, uint32_t obj)
{
  uint32_t slot;
  int temp;
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_send_prepare (t, obj, MACH_MSG_TYPE_COPY_SEND, &slot, &temp);
  __joist_ports_unlock ();
  if (r != JN_OK)
    return 1;			/* not a send right: as mm's refusal of one */
  register uint64_t r9 __asm__ ("r9")
    = 1u | (uint64_t) slot << 2 | (uint64_t) JOIST_R_SEND << 18;
  register uint64_t r12 __asm__ ("r12") = JOIST_MM_MAP_FILE;
  register uint64_t r13 __asm__ ("r13") = page;
  register uint64_t r14 __asm__ ("r14") = pages | (uint64_t) perms << 32;
  register uint64_t r15 __asm__ ("r15") = file_page;
  uint64_t rax = JOIST_SYS_CALL, rdx, rdi = JOIST_MM_SLOT,
	   rsi = JOIST_FOREVER;
  __asm__ volatile ("syscall"
		    : "+a" (rax), "+D" (rdi), "+S" (rsi), "=d" (rdx),
		      "+r" (r9), "+r" (r12), "+r" (r13), "+r" (r14),
		      "+r" (r15)
		    :
		    : "rcx", "r11", "r8", "r10", "memory");
  t = __joist_ports_lock ();
  __jn_send_done (t, obj, MACH_MSG_TYPE_COPY_SEND, slot, temp,
		  rax == JOIST_OK);
  __joist_ports_unlock ();
  if (rax != JOIST_OK)
    return -1;
  return r12 > INT32_MAX ? -1 : (int) r12;
}

#endif
