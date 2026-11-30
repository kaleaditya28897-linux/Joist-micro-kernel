/* 
   Copyright (C) 1995, 1996 Free Software Foundation, Inc.
   Written by Michael I. Bushnell.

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

/* Joist's copy (Phase 6 step 7): the pager's last sender gone (mm's and
   every client's capability, both badges), its structure freed with
   _pager_free_structure, here now (upstream's is object-terminate.c's,
   which isn't built): the capability to mm given up, the page map
   freed.  */

#include "priv.h"

void
_pager_free_structure (struct pager *p)
{
  if (MACH_PORT_VALID (p->mm))
    mach_port_deallocate (mach_task_self (), p->mm);
  p->mm = MACH_PORT_NULL;
  free (p->pagemap);
  p->pagemap = 0;
  p->pagemapsize = 0;
}

/* Called by port management routines when the last send-right
   to a pager has gone away.  This is a dual of pager_create.  */
void
_pager_clean (void *arg)
{
  struct pager *p = arg;

  pthread_mutex_lock (&p->interlock);
  _pager_free_structure (p);
  pthread_mutex_unlock (&p->interlock);

  pager_clear_user_data (p->upi);
}
