/* Return the port corresponding to a pager.
   Copyright (C) 1993, 1994 Free Software Foundation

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

/* Joist's copy (Phase 6 step 7; the design's item 2): the port's alias
   (pager-create.c), whose badge carries decision 0033's write bit
   (MM_PAGER_W): a send right made from it lets mm map the file writable
   through MAP_SHARED.  As upstream, the caller makes the send right
   (MACH_MSG_TYPE_MAKE_SEND) from the name returned.  */

#include "priv.h"
#include <mm_proto.h>

/* Return the port (receive right) corresponding to a pager.  It is
   essential that a new send right be created from this port.  */
mach_port_t
pager_get_port (struct pager *p)
{
  return ports_joist_alias_right (p, p->port.joist_badge | MM_PAGER_W);
}
