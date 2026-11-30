/* Wrapper for unsolicited memory_object_data_supply
   Copyright (C) 1996, 1997, 2000 Free Software Foundation, Inc.
   Written by Michael I. Bushnell, p/BSG.

   This file is part of the GNU Hurd.

   The GNU Hurd is free software; you can redistribute it and/or
   modify it under the terms of the GNU General Public License as
   published by the Free Software Foundation; either version 2, or (at
   your option) any later version.

   The GNU Hurd is distributed in the hope that it will be useful, but
   WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with this program; if not, write to the Free Software
   Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111, USA. */

/* Joist's copy (Phase 6 step 7; the design's item 1): refused.  Decision
   0033 has no page a pager pushes to mm unasked; a user that prefetches
   reads through its own mapping instead.  The call returns nothing, so
   the refusal is errno, EOPNOTSUPP.  */

#include "priv.h"

void
pager_offer_page (struct pager *p,
		  int precious,
		  int writelock,
		  vm_offset_t offset,
		  vm_address_t buf)
{
  (void) p;
  (void) precious;
  (void) writelock;
  (void) offset;
  (void) buf;
  errno = EOPNOTSUPP;
}
