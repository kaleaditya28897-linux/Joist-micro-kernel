/* _hurd_fd_write -- write to a file descriptor; handles job control et al.
   Copyright (C) 1993-2026 Free Software Foundation, Inc.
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

/* Joist's copy of hurd/fd-write.c (Phase 5 step 7; Phase 7 step 4).  One
   io_write passes at most JOIST_IO_WRITE_MAX bytes: what a call carries
   through the caller's read window (decision 0032: JOIST_MIG_WINDOW_MAX,
   8 MiB), where Phase 5's cap was what a message carries in line, 4 KiB
   (Phase 7 step 4, the design's item 6).  A longer write is several
   io_writes (before, a short write, which POSIX doesn't expect of a
   regular file): each goes on where the last ended, at the file pointer
   (the server's, which each io_write moves) or at OFFSET and on, until
   all is written, an io_write writes less than it was given (the server's
   own short write: a full device), or one fails; a failure after some
   bytes were written is the count written, as POSIX has it.  Other
   writers' bytes may come between two of them: a write longer than
   JOIST_IO_WRITE_MAX is not one atomic write.

   A server may be unable to take an array through the window (its stub
   has no memory for it: user/glibcroot's console past 64 KiB, a
   freestanding server): its stub answers MIG_BAD_ARGUMENTS before its
   routine is called, nothing written.  The rest of that write then goes
   in pieces a message carries in line (JOIST_IO_WRITE_INLINE), as all of
   it did in Phase 5.  */

#include <errno.h>
#include <unistd.h>
#include <hurd.h>
#include <hurd/fd.h>
#include <mach/mig_errors.h>
#include "joist_mig.h"
#include "joist-recover.h"

#define JOIST_IO_WRITE_MAX JOIST_MIG_WINDOW_MAX
/* A body is at most JOIST_MIG_WORDS words; io_write's takes the count and
   the offset besides the bytes.  */
#define JOIST_IO_WRITE_INLINE 4096u

/* The write, and what it wrote.  Not a nested function in _hurd_fd_write,
   which clang lacks.  */
struct writefd
{
  const void *buf;
  size_t nbytes;
  loff_t offset;
  vm_size_t wrote;
};

static error_t
writefd (void *ctx, io_t port)
{
  struct writefd *w = ctx;
  /* The reply carries the description's file pointer as the write left
     it (io.defs' NEW_OFFSET: Phase 7 step 8), which its recovery record
     keeps (joist-recover.h: where the offset changes).  */
  loff_t fp;
  error_t err = __io_write (port, w->buf, w->nbytes, w->offset, &w->wrote,
			    &fp);
  if (!err)
    __joist_recover_offset (port, fp);
  return err;
}

error_t
_hurd_fd_write (struct hurd_fd *fd,
		const void *buf, size_t *nbytes, loff_t offset)
{
  size_t done = 0;
  size_t max = JOIST_IO_WRITE_MAX;

  do
    {
      size_t n = *nbytes - done;
      if (n > max)
	n = max;
      struct writefd w = { (const char *) buf + done, n,
			   offset == -1 ? -1 : offset + (loff_t) done, 0 };
      error_t err = HURD_FD_PORT_USE_CANCEL (fd,
					     _hurd_ctty_output (port, ctty,
								writefd, &w));
      vm_size_t wrote = w.wrote;
      if (err == MIG_BAD_ARGUMENTS && n > JOIST_IO_WRITE_INLINE)
	{
	  /* The server's stub couldn't take it through the window: in
	     line from here on.  */
	  max = JOIST_IO_WRITE_INLINE;
	  continue;
	}
      if (err)
	{
	  if (done == 0)
	    return err;
	  break;
	}

      if (__glibc_unlikely (wrote > n))	/* Sanity check for bogus server.  */
	return EGRATUITOUS;

      done += wrote;
      if (wrote < n)
	break;
    }
  while (done < *nbytes);

  *nbytes = done;

  return 0;
}
