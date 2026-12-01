/* joist.c - libpager's requests to mm (Phase 6 step 7; the design's
   item 1): decision 0033's MM_REQ_PG_SYNC, MM_REQ_PG_FLUSH and
   MM_REQ_PG_SIZE, each a Call on the capability mm gave the pager at
   PG_HELLO, answered when mm is done.
   Copyright (C) 2026 Aditya Kale.

   This file is part of Joist's libpager, from the GNU Hurd's.

   It is free software; you can redistribute it and/or modify it under
   the terms of the GNU General Public License as published by the Free
   Software Foundation; either version 2, or (at your option) any later
   version.

   It is distributed in the hope that it will be useful, but WITHOUT ANY
   WARRANTY; without even the implied warranty of MERCHANTABILITY or
   FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
   for more details.  */

#include "priv.h"
#include <mm_proto.h>
#include <mmlib.h>
#include <joist_mig.h>

/* Joist's cap_read (call 24, docs/abi.md): 0 with the capability's type
   and rights (type | rights << 8), badge and, for an endpoint, its
   identity; else the kernel's error.  */
static uint64_t
cap_read (uint64_t slot, uint64_t *type_rights, uint64_t *badge,
	  uint64_t *ident)
{
  register uint64_t r10 __asm__ ("r10") = 0;
  register uint64_t r8 __asm__ ("r8") = 0;
  register uint64_t r9 __asm__ ("r9") = 0;
  uint64_t rax = 24, rdi = slot, rsi = 0, rdx = 0;
  __asm__ volatile ("syscall"
		    : "+a" (rax), "+D" (rdi), "+S" (rsi), "+d" (rdx),
		      "+r" (r10), "+r" (r8), "+r" (r9)
		    :
		    : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
  *type_rights = rdx;
  *badge = r8;
  *ident = r10;
  return rax;
}

#define CAP_ENDPOINT 1u		/* (cap_read's type: an endpoint) */
#define CAP_R_SEND 1u

int
_pager_joist_is_mm_file (mach_port_t name)
{
  uint64_t tr, badge, ident, mtr, mbadge, mident;
  if (cap_read (name, &tr, &badge, &ident) != 0
      || cap_read (MM_SLOT, &mtr, &mbadge, &mident) != 0)
    return 0;
  return (tr & 0xffu) == CAP_ENDPOINT && (tr >> 8 & CAP_R_SEND) != 0
	 && (mtr & 0xffu) == CAP_ENDPOINT && mident != 0
	 && ident == mident && MM_IS_FILE_BADGE (badge);
}

void
_pager_joist_pages (vm_address_t offset, vm_size_t size, uint64_t *page,
		    uint64_t *n)
{
  uint64_t first = offset / vm_page_size;
  uint64_t end = size > UINT64_MAX - offset - (vm_page_size - 1)
		 ? UINT64_MAX / vm_page_size
		 : (offset + size + vm_page_size - 1) / vm_page_size;
  *page = first;
  *n = end > first ? end - first : 0;
}

int
_pager_joist_mm (struct pager *p, uint64_t req, uint64_t a1, uint64_t a2,
		 uint64_t a3)
{
  /* A reference of the call's own: a PG_HELLO meanwhile may replace the
     pager's (demuxer.c).  */
  pthread_mutex_lock (&p->interlock);
  mach_port_t mm = p->mm;
  if (MACH_PORT_VALID (mm)
      && mach_port_mod_refs (mach_task_self (), mm, MACH_PORT_RIGHT_SEND, 1))
    mm = MACH_PORT_NULL;
  pthread_mutex_unlock (&p->interlock);
  if (!MACH_PORT_VALID (mm))
    return 0;
  uint64_t words[1];
  struct joist_mig_msg m = { .r = { req, a1, a2, a3 }, .buf = words };
  int e = joist_mig_call (mm, &m);
  mach_port_deallocate (mach_task_self (), mm);
  if (e != 0)
    return -1;
  return m.r[0] > INT32_MAX ? -1 : (int) m.r[0];
}

error_t
pager_joist_set_size (struct pager *p, vm_size_t size)
{
  /* The pages past the new end: a write-back of one sent before mm learns
     the size is stale (priv.h's PM_TRUNCATED), until mm reads it again.  */
  pthread_mutex_lock (&p->interlock);
  for (vm_size_t i = (size + vm_page_size - 1) / vm_page_size;
       i < p->pagemapsize; i++)
    p->pagemap[i] |= PM_TRUNCATED;
  pthread_mutex_unlock (&p->interlock);
  int r = _pager_joist_mm (p, MM_REQ_PG_SIZE, size, 0, 0);
  return r == MM_OK ? 0 : EIO;
}
