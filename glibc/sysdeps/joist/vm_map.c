/* vm_map on Joist (Phase 5 step 7; a memory object, Phase 6 step 7).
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

/* Anonymous memory (MEMORY_OBJECT null) is vm_allocate's with an
   alignment (MASK, a power of 2 less one) and a protection.  A memory
   object is a file's pager capability (io_map's, decision 0033): mm's
   MM_REQ_MAP_FILE, the capability copied into the message (so mmap's
   mach_port_deallocate after this is still right), private if COPY, else
   shared; OFFSET, the file's, a page boundary; the address placed by
   libc's table as anonymous memory's, the entry marked a file's (Phase 6
   step 7, the design's item 3).  The maximum protection and the
   inheritance are not kept: a task's memory goes with it alone until fork
   (Phase 7).  */

#include <mach-shortcuts-hidden.h>
#include "joist-mem.h"

kern_return_t
__vm_map (mach_port_t target_task, vm_address_t *address, vm_size_t size,
	  vm_address_t mask, boolean_t anywhere, mach_port_t memory_object,
	  vm_offset_t offset, boolean_t copy, vm_prot_t cur_protection,
	  vm_prot_t max_protection, vm_inherit_t inheritance)
{
  uint64_t a = *address;
  kern_return_t r;
  if (memory_object != MACH_PORT_NULL)
    {
      if (offset % __vm_page_size != 0)
	return KERN_INVALID_ARGUMENT;
      r = JOIST_VM_CALL (target_task,
			 __jv_map_file (t, &a, size, mask, anywhere,
					cur_protection, !copy,
					offset / __vm_page_size,
					memory_object));
    }
  else
    r = JOIST_VM_CALL (target_task,
		       __jv_allocate (t, &a, size, mask, anywhere,
				      cur_protection));
  if (r == KERN_SUCCESS)
    *address = a;
  return r;
}
weak_alias (__vm_map, vm_map)
libc_hidden_def (__vm_map)
