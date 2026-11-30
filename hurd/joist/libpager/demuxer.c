/* Demuxer for pager library
   Copyright (C) 1993-2014 Free Software Foundation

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
   requests from mm's helpers, served on libports' bounded pool
   (pager-workers.c) instead of upstream's worker threads over a queue of
   memory_object_* messages.  A request whose r[0] is MM_PG_REQ (op) is
   0033's (servers/mm/mm_proto.h): r[1] the file page, r[2] (PG_WRITE) the
   size mm knew, a page in the IPC buffer (PG_WRITE's request, PG_READ's
   reply), PG_HELLO's capability to mm in the message; its answer's r[0]
   one of MM_PGR_*.  Anything else is MIG's (libports' interrupt and
   notify servers).  Each request is one synchronous Call answered once,
   so nothing here waits on another request: there is no queue, and no
   order to keep between requests to one object (mm has at most one
   helper busy a file).  */

#include <errno.h>
#include <string.h>
#include <mach/mig_errors.h>
#include "priv.h"
#include <mm_proto.h>
#include <mmlib.h>

#define PAGE_WORDS (JOIST_MIG_BUF_WORDS)
_Static_assert (PAGE_WORDS * 8 == 4096, "a page is the IPC buffer");

static vm_size_t
extent_of (struct pager *p)
{
  vm_address_t offset = 0;
  vm_size_t size = 0;
  if (pager_report_extent (p->upi, &offset, &size) != 0)
    return 0;
  return size;
}

/* PG_HELLO: mm's capability kept (one a pager: a later PG_HELLO, mm's for
   the file again after it forgot it, replaces it), the size answered.  */
static void
pg_hello (struct pager *p, struct joist_mig_msg *in,
	  struct joist_mig_msg *out)
{
  if (in->ncaps != 1 || !MACH_PORT_VALID (in->cap[0]))
    {
      out->r[0] = MM_PGR_ERROR;
      return;
    }
  mach_port_t old;
  pthread_mutex_lock (&p->interlock);
  old = p->mm;
  p->mm = in->cap[0];
  pthread_mutex_unlock (&p->interlock);
  in->ncaps = 0;		/* (kept: not the request's to drop) */
  if (MACH_PORT_VALID (old))
    mach_port_deallocate (mach_task_self (), old);
  out->r[0] = MM_PGR_OK;
  out->r[1] = extent_of (p);
}

/* PG_READ: pager_read_page's page, copied into the reply, its buffer
   freed; past the extent PG_PAST_END; its write_lock carried as
   MM_PGR_WRITABLE (the design's item 5).  */
static void
pg_read (struct pager *p, vm_offset_t offset, struct joist_mig_msg *out)
{
  if (offset >= extent_of (p))
    {
      out->r[0] = MM_PGR_PAST_END;
      return;
    }
  vm_address_t buf = 0;
  int write_lock = 1;
  error_t err = pager_read_page (p->upi, offset, &buf, &write_lock);
  pthread_mutex_lock (&p->interlock);
  if (_pager_pagemap_resize (p, offset + vm_page_size) == 0)
    {
      short *pm = &p->pagemap[offset / vm_page_size];
      *pm &= ~PM_TRUNCATED;	/* mm has it afresh */
    }
  _pager_mark_object_error (p, offset, vm_page_size, err ? EIO : 0);
  pthread_mutex_unlock (&p->interlock);
  if (err)
    {
      out->r[0] = MM_PGR_ERROR;
      return;
    }
  memcpy (out->buf, (const void *) buf, vm_page_size);
  vm_deallocate (mach_task_self (), buf, vm_page_size);
  out->len = PAGE_WORDS;
  out->r[0] = MM_PGR_OK;
  out->r[1] = write_lock ? 0 : MM_PGR_WRITABLE;
}

/* PG_WRITE: pager_write_page from the request's page, unless it is stale
   (0033: a write sent before mm learned the file shrank): the page is at
   or past the extent and the extent is less than the size mm sent, or the
   page was cut off by a shrink and mm hasn't read it since
   (PM_TRUNCATED).  A write's error is kept for pager_get_error.  */
static void
pg_write (struct pager *p, vm_offset_t offset, uint64_t mm_size,
	  struct joist_mig_msg *in, struct joist_mig_msg *out)
{
  if (in->len != PAGE_WORDS)
    {
      out->r[0] = MM_PGR_ERROR;
      return;
    }
  vm_size_t extent = extent_of (p);
  int stale = offset >= extent && extent < mm_size;
  pthread_mutex_lock (&p->interlock);
  if (offset / vm_page_size < p->pagemapsize
      && (p->pagemap[offset / vm_page_size] & PM_TRUNCATED))
    stale = 1;
  pthread_mutex_unlock (&p->interlock);
  if (stale)
    {
      out->r[0] = MM_PGR_OK;	/* (dropped: nothing of it is the file's) */
      return;
    }
  error_t err = pager_write_page (p->upi, offset, (vm_address_t) in->buf);
  pthread_mutex_lock (&p->interlock);
  if (_pager_pagemap_resize (p, offset + vm_page_size) == 0)
    _pager_mark_object_error (p, offset, vm_page_size, err);
  pthread_mutex_unlock (&p->interlock);
  out->r[0] = err ? MM_PGR_ERROR : MM_PGR_OK;
}

static int
pg_request (struct pager *p, struct joist_mig_msg *in,
	    struct joist_mig_msg *out)
{
  uint64_t op = MM_PG_OP (in->r[0]);
  vm_offset_t offset = (vm_offset_t) in->r[1] * vm_page_size;
  out->r[0] = MM_PGR_ERROR;
  out->r[1] = out->r[2] = out->r[3] = 0;
  out->len = 0;
  out->ncaps = 0;
  if (p->pager_state != NORMAL)
    return 1;
  switch (op)
    {
    case MM_PG_HELLO:
      pg_hello (p, in, out);
      break;
    case MM_PG_READ:
      pg_read (p, offset, out);
      break;
    case MM_PG_WRITE:
      pg_write (p, offset, in->r[2], in, out);
      break;
    case MM_PG_UNLOCK:
      out->r[0] = pager_unlock_page (p->upi, offset) ? MM_PGR_ERROR
						      : MM_PGR_OK;
      break;
    case MM_PG_EVICTED:
      if (p->notify_on_evict)
	pager_notify_evict (p->upi, offset);
      out->r[0] = MM_PGR_OK;
      break;
    default:
      break;
    }
  return 1;
}

int
_pager_joist_demuxer (struct joist_mig_msg *in, struct joist_mig_msg *out)
{
  uint64_t op = MM_PG_OP (in->r[0]);
  if (in->r[0] >= MM_PG_REQ (0) && op >= MM_PG_HELLO && op <= MM_PG_EVICTED)
    {
      struct pager *p = ports_lookup_payload (NULL, in->badge, _pager_class);
      if (p == NULL)
	{
	  out->r[0] = EOPNOTSUPP;
	  return 1;
	}
      int r = pg_request (p, in, out);
      ports_port_deref (p);
      return r;
    }
  return ports_interrupt_server (in, out) || ports_notify_server (in, out);
}
