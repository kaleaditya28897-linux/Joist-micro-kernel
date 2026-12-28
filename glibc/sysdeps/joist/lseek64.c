/* Copyright (C) 2000-2026 Free Software Foundation, Inc.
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

/* Joist's copy of sysdeps/mach/hurd/lseek64.c (Phase 7 step 8, the
   client-recovery skeleton: docs/phase7-plan.md), changed in one place: io_seek's reply is
   the description's file pointer, which its recovery record keeps
   (joist-recover.h: where the offset changes).  */

#include <unistd.h>
#include <hurd.h>
#include <hurd/fd.h>
#include "joist-recover.h"

/* Seek to OFFSET on FD, starting from WHENCE.  */
off64_t
__libc_lseek64 (int fd, off64_t offset, int whence)
{
  error_t err;
  if (err = HURD_DPORT_USE (fd, ({ error_t e = __io_seek (port, offset,
							    whence, &offset);
				     if (!e)
				       __joist_recover_offset (port, offset);
				     e; })))
    return __hurd_dfail (fd, err);
  return offset;
}

weak_alias (__libc_lseek64, __lseek64)
weak_alias (__libc_lseek64, lseek64)
