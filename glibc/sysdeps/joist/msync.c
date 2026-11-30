/* msync on Joist (Phase 6 step 7; the design's item 3).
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

/* The Hurd's msync asks vm_region for each region's memory object and
   syncs it (vm_object_sync).  On Joist mm holds the pages (decision
   0033): each part of the range that is a file's MAP_SHARED mapping is
   mm's MM_REQ_SYNC, answered when its dirty pages are written back.
   MS_ASYNC is done as MS_SYNC (POSIX allows it); MS_INVALIDATE is nothing
   to do (every mapping of a page shares mm's one copy, so none is stale).
   EINVAL for an address not on a page or a flag POSIX hasn't (on the Hurd
   MS_SYNC is 0, so MS_SYNC with MS_ASYNC can't be told from MS_ASYNC);
   ENOMEM for a page of the range no mapping holds (checked first, so
   nothing is written then); EIO if the file's server refused a page or
   is gone.  The table's lock is held while a part is found, not across
   mm's write-back: a server syncing its own file serves the write-back
   itself, and its pager may need the table (vm_allocate).  */

#include <sys/types.h>
#include <sys/mman.h>
#include <errno.h>
#include <sysdep-cancel.h>
#include <hurd.h>
#include "joist-mem.h"
#include "joist-sys.h"

int
msync (void *addr, size_t length, int flags)
{
  uintptr_t a = (uintptr_t) addr;
  if (a % __vm_page_size != 0
      || (flags & ~(MS_ASYNC | MS_SYNC | MS_INVALIDATE)) != 0)
    return __hurd_fail (EINVAL);
  if (length == 0)
    return 0;
  if (length > UINT64_MAX - a - (__vm_page_size - 1))
    return __hurd_fail (ENOMEM);
  uint64_t page = a / __vm_page_size;
  uint64_t end = (a + length + __vm_page_size - 1) / __vm_page_size;

  /* Every page of it mapped.  */
  struct jv_table *t = __joist_vm_lock ();
  int e = JV_OK;
  uint64_t at = page, n = 0;
  while (e == JV_OK && at < end)
    {
      e = __jv_sync_next (t, &at, end, &n);
      at += e == JV_OK ? n : 0;
    }
  __joist_vm_unlock ();
  if (e == JV_INVALID_ADDRESS)
    return __hurd_fail (ENOMEM);

  int cancel_oldtype = LIBC_CANCEL_ASYNC ();
  int err = 0;
  for (at = page; err == 0 && at < end; at += n)
    {
      t = __joist_vm_lock ();
      e = __jv_sync_next (t, &at, end, &n);
      __joist_vm_unlock ();
      if (e == JV_NO_SPACE)
	break;
      if (e != JV_OK)
	{
	  err = ENOMEM;		/* unmapped meanwhile */
	  break;
	}
      uint64_t msg[4] = { JOIST_MM_SYNC, at, n, 0 };
      if (__joist_call (JOIST_MM_SLOT, msg, JOIST_FOREVER) != JOIST_OK)
	err = EIO;
      else if (msg[0] == 3)
	err = ENOMEM;		/* (mm's MM_E_STATE: not one region now) */
      else if (msg[0] != 0)
	err = EIO;
    }
  LIBC_CANCEL_RESET (cancel_oldtype);
  return err ? __hurd_fail (err) : 0;
}
