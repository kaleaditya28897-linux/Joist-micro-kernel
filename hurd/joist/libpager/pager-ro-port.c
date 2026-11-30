/* Copyright (C) 2021 Free Software Foundation, Inc.

   Written by Sergey Bugaev <bugaevc@gmail.com>.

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

/* Joist's copy (Phase 6 step 7; the design's item 2): no proxy
   (memory_object_create_proxy is Mach's): the read-only capability is a
   send right to the pager's own port, whose badge lacks decision 0033's
   write bit, MM_PAGER_W, so mm refuses a MAP_SHARED writable mapping
   through it.  A send right, as upstream's proxy was: the caller moves
   it.  */

#include "priv.h"

mach_port_t
pager_create_ro_port (struct pager *p)
{
  mach_port_t port = ports_get_right (p);
  if (!MACH_PORT_VALID (port))
    {
      errno = EINVAL;
      return MACH_PORT_NULL;
    }
  error_t err = mach_port_insert_right (mach_task_self (), port, port,
					MACH_MSG_TYPE_MAKE_SEND);
  if (err)
    {
      errno = err;
      return MACH_PORT_NULL;
    }
  return port;
}
