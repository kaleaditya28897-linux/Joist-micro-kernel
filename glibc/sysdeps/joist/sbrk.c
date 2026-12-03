/* Copyright (C) 1991-2026 Free Software Foundation, Inc.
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

/* Joist's copy of sysdeps/mach/hurd/sbrk.c (Phase 7 step 3), changed in
   one place: the break's lock is a Joist critical section too (the
   design's item 1), as in brk.c.  malloc's MORECORE is sbrk, so this is
   the break's lock's common path.  */

#include <errno.h>
#include <hurd.h>
#include <unistd.h>
#include <tls.h>

/* Extend the process's data space by INCREMENT.
   If INCREMENT is negative, shrink data space by - INCREMENT.
   Return the address of the start of the new data space, or -1 for errors.  */
void *
__sbrk (intptr_t increment)
{
  void *result;
  struct joist_thread *self = __joist_thread_self ();

  HURD_CRITICAL_BEGIN;
  __joist_crit_enter (self);
  __mutex_lock (&_hurd_brk_lock);
  result = (void *) _hurd_brk;
  if (increment != 0 && _hurd_set_brk (_hurd_brk + increment) < 0)
    result = (void *) -1;
  __mutex_unlock (&_hurd_brk_lock);
  __joist_crit_leave (self);
  HURD_CRITICAL_END;

  return result;
}
libc_hidden_def (__sbrk)
weak_alias (__sbrk, sbrk)
