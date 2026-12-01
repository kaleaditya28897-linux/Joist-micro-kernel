/* Private data for pager library.
   Copyright (C) 1994-1997, 1999, 2000, 2011 Free Software Foundation, Inc.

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

/* Joist's copy (Phase 6 step 7; docs/phase6-plan.md, step 7's design,
   accepted 2026-11-27): libpager on decision 0033's paging protocol.  A
   pager is a libports port whose requests come from mm's helpers (PG_*,
   demuxer.c), the page requests on a private badge only mm holds (0033's
   amendment of 2026-11-29); its calls to mm (sync, flush, return, a size)
   go on the capability mm gave it at PG_HELLO (joist.c).  The asynchronous memory
   object protocol's state (lock and attribute requests, the control and
   name ports, the init and terminate handshake) is gone with it; what is
   left is the user's info, the attributes (kept, without effect), the
   capability to mm, and the page map's per-page errors.  */

#ifndef _LIBPAGER_PRIV_H
#define _LIBPAGER_PRIV_H

#include <mach.h>
#include <hurd.h>
#include <sys/mman.h>
#include <pthread.h>
#include "pager.h"
#include <hurd/ports.h>

struct pager
{
  struct port_info port;
  struct user_pager_info *upi;

  enum
    {
      NORMAL,			/* while running */
      SHUTDOWN,			/* ignore all further requests */
    } pager_state;

  pthread_mutex_t interlock;

  /* Accepted and ignored (mm always caches; there are no copy
     strategies): pager_create's and pager_change_attributes'.  */
  boolean_t may_cache;
  memory_object_copy_strategy_t copy_strategy;
  boolean_t notify_on_evict;

  /* Joist: the capability to mm PG_HELLO brought (MACH_PORT_NULL before:
     nothing is cached, so sync, flush and a size have nothing to do).  */
  mach_port_t mm;
  /* Joist (0033's amendment of 2026-11-29, "only mm may page"): the
     private badge PG_HELLO's reply gave mm, an alias of this port
     (ports_joist_alias) never handed out to anyone else; page requests
     are served on it alone.  0: none yet.  */
  uintptr_t mm_badge;

  short *pagemap;
  vm_size_t pagemapsize;	/* number of elements in PAGEMAP */
};

enum page_errors
{
  PAGE_NOERR,
  PAGE_ENOSPC,
  PAGE_EIO,
  PAGE_EDQUOT,
};

extern int _pager_page_errors[];

/* Pagemap format: the error bits as upstream's (mark-error.c), and
   PM_TRUNCATED (Joist): the page was past the file's end when its size
   last shrank, and mm hasn't read it since, so a PG_WRITE of it is a
   stale write-back sent before mm learned the new size (0033's rule
   against stale writes): dropped.  mm has one helper busy a file, so no
   PG_READ of the page can overtake a PG_WRITE of it in flight.  */
#define PM_TRUNCATED  0x0400

#define PM_ERROR(byte) (((byte) & 0xc) >> 2)
#define SET_PM_ERROR(byte,err) (((byte) & ~0xc) | ((err) << 2))
#define PM_NEXTERROR(byte) ((byte) & 0x3)
#define SET_PM_NEXTERROR(byte,err) (((byte) & ~0x3) | (err))

extern struct port_class *_pager_class;

error_t _pager_pagemap_resize (struct pager *, vm_address_t);
void _pager_mark_next_request_error (struct pager *, vm_address_t,
				     vm_size_t, error_t);
void _pager_mark_object_error (struct pager *, vm_address_t,
			       vm_size_t, error_t);
void _pager_free_structure (struct pager *);
void _pager_clean (void *arg);
void _pager_real_dropweak (void *arg);

/* Joist (joist.c): whether NAME is a capability a PG_HELLO may bring (0033's
   amendment of 2026-11-29): a send capability to mm's own endpoint (its
   identity, cap_read's, that of this task's capability to mm, MM_SLOT)
   with a file badge (MM_IS_FILE_BADGE).  A task's capability to mm names
   the same endpoint, but with its task's badge.  */
int _pager_joist_is_mm_file (mach_port_t name);

/* Joist (joist.c): a request to mm on P's capability (MM_REQ_PG_*), its
   three arguments; mm's answer (MM_OK, an MM_E_*), or -1 if the call
   failed; 0 with nothing done if mm has no capability of P's yet.  */
int _pager_joist_mm (struct pager *p, uint64_t req, uint64_t a1,
		     uint64_t a2, uint64_t a3);
/* The pages [OFFSET, OFFSET + SIZE) touches: first in *PAGE, count in
   *N.  */
void _pager_joist_pages (vm_address_t offset, vm_size_t size,
			 uint64_t *page, uint64_t *n);

/* The demuxer for a pager bucket (demuxer.c): 0033's requests, then
   libports' own (interrupt, notify).  */
int _pager_joist_demuxer (struct joist_mig_msg *in, struct joist_mig_msg *out);

#endif
