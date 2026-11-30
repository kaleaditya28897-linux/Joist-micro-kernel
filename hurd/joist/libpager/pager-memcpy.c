/* Fault-safe copy into or out of pager-backed memory.
   Copyright (C) 1996,97,99, 2000,01,02 Free Software Foundation, Inc.
   Written by Roland McGrath.

   This program is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   This program is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA. */

/* Joist's copy (Phase 6 step 7; the design's items 1 and 3): the same
   windows onto the pager's object, mapped with vm_map (glibc's, which
   makes it decision 0033's MM_REQ_MAP_FILE) and copied through with
   memcpy, a window at a time.  Upstream's is GCC's nested functions, which
   clang (Joist's compiler for the Hurd's libraries) hasn't, and catches a
   fault in the window with a signal preemptor: signals are Phase 7's, so
   here a fault mm passes on (the pager's error, the object's end, its
   server dead) goes to the task's exception handler, and a server without
   one ends (the design's item 4).  vm_copy's path is gone with Mach's
   vm_copy.  */

#include "priv.h"
#include "pager.h"
#include <string.h>

/* Pages a window maps at most.  */
#define WINDOW_PAGES 32

/* Try to copy *SIZE bytes between the region OTHER points to
   and the region at OFFSET in the pager indicated by PAGER and MEMOBJ.
   If PROT is VM_PROT_READ, copying is from the pager to OTHER;
   if PROT contains VM_PROT_WRITE, copying is from OTHER into the pager.
   *SIZE is always filled in the actual number of bytes successfully copied.
   Returns an error code if the pager-backed memory faults;
   if there is no fault, returns 0 and *SIZE will be unchanged.  */
error_t
pager_memcpy (struct pager *pager, memory_object_t memobj,
	      vm_offset_t offset, void *other, size_t *size,
	      vm_prot_t prot)
{
  size_t n = *size;
  char *at = other;
  (void) pager;

  while (n > 0)
    {
      size_t pageoff = offset & (vm_page_size - 1);
      vm_size_t window_size = WINDOW_PAGES * vm_page_size;
      size_t copy_count = window_size - pageoff;

      /* A standard-sized window, unless that is more than is left.  */
      if (copy_count > n)
	{
	  copy_count = n;
	  window_size = round_page (pageoff + n);
	}
      vm_address_t window = 0;
      error_t err = vm_map (mach_task_self (), &window, window_size, 0, 1,
			    memobj, offset - pageoff, 0, prot, prot,
			    VM_INHERIT_NONE);
      if (err)
	{
	  *size -= n;
	  return err;
	}
      if (prot == VM_PROT_READ)
	memcpy (at, (const char *) window + pageoff, copy_count);
      else
	memcpy ((char *) window + pageoff, at, copy_count);
      vm_deallocate (mach_task_self (), window, window_size);
      offset += copy_count;
      at += copy_count;
      n -= copy_count;
    }
  return 0;
}
