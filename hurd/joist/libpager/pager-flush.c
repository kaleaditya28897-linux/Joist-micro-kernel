/* Functions for flushing data
   Copyright (C) 1994, 1996 Free Software Foundation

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

/* Joist's copy (Phase 6 step 7; the design's item 1): decision 0033's
   MM_REQ_PG_FLUSH.  As upstream (memory_object_lock_request with
   MEMORY_OBJECT_RETURN_NONE and should_flush), a flush drops the pages
   without writing them back: mm_proto.h's flag 1, "dirty pages dropped
   unwritten".  (pager_return writes them back first: pager-return.c.)
   mm answers when done, so the call always waits.  */

#include "priv.h"
#include <mm_proto.h>

/* Have the kernel flush all pages in the pager; if WAIT is set, then
   wait for them to be finally expunged before returning. */
void
pager_flush (struct pager *p, int wait)
{
  vm_address_t offset;
  vm_size_t len;

  pager_report_extent (p->upi, &offset, &len);
  pager_flush_some (p, offset, len, wait);
}


/* Have the kernel write back some pages of a pager from OFFSET to
   OFFSET+SIZE; if WAIT is set, then wait for them to be finally
   written before returning. */
void
pager_flush_some (struct pager *p, vm_address_t offset,
		 vm_size_t size, int wait)
{
  uint64_t page, n;
  (void) wait;
  _pager_joist_pages (offset, size, &page, &n);
  if (n > 0)
    (void) _pager_joist_mm (p, MM_REQ_PG_FLUSH, page, n, 1);
}
