/* _hurd_fd_read -- read from a file descriptor; handles job control et al.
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

/* Joist's copy of hurd/fd-read.c (Phase 7 step 4, the design's item 6;
   carried forward from Phase 5's exit).  One io_read brings at most
   JOIST_MIG_WINDOW_MAX bytes (8 MiB: the caller's write window, decision
   0032), so a longer read came back short, which POSIX doesn't expect of
   a regular file.  A read longer than that, of a regular file, is several
   io_reads: each goes on where the last ended, at the file pointer (the
   server's, which each io_read moves) or at OFFSET and on, and only while
   the last one brought all it could carry; an io_read that brings less
   (the end of the file) ends the read.  Whether it is a regular file is
   asked (io_stat) only when a first io_read has brought a whole window
   and more is wanted: a terminal, a pipe or a socket gives what it has
   now, as one io_read does on the Hurd, and is never asked again (it
   might block, with bytes already read).  A failure after some bytes were
   read is the count read.  */

#include <errno.h>
#include <unistd.h>
#include <hurd.h>
#include <hurd/fd.h>
#include <string.h>
#include <sys/stat.h>
#include "joist_mig.h"
#include "joist-recover.h"

/* The read, and where its data goes.  Not a nested function in
   _hurd_fd_read, which clang lacks.  */
struct readfd
{
  char *data;
  mach_msg_type_number_t nread;
  loff_t offset;
  size_t nbytes;
};

static error_t
readfd (void *ctx, io_t port)
{
  struct readfd *r = ctx;
  /* The reply carries the description's file pointer as the read left it
     (io.defs' NEW_OFFSET: Phase 7 step 8), which its recovery record
     keeps (joist-recover.h: where the offset changes).  */
  loff_t fp;
  error_t err = __io_read (port, &r->data, &r->nread, r->offset, r->nbytes,
			   &fp);
  if (!err)
    __joist_recover_offset (port, fp);
  return err;
}

/* Is FD's object a regular file?  (Any doubt: no.)  */
static int
regular (struct hurd_fd *fd)
{
  struct stat64 st;
  error_t err = HURD_FD_PORT_USE (fd, __io_stat (port, &st));
  return !err && S_ISREG (st.st_mode);
}

error_t
_hurd_fd_read (struct hurd_fd *fd, void *buf, size_t *nbytes, loff_t offset)
{
  size_t done = 0;

  do
    {
      size_t n = *nbytes - done;
      if (n > JOIST_MIG_WINDOW_MAX)
	n = JOIST_MIG_WINDOW_MAX;
      char *to = (char *) buf + done;
      struct readfd r = { to, n, offset == -1 ? -1 : offset + (loff_t) done,
			  n };
      error_t err = HURD_FD_PORT_USE_CANCEL (fd,
					     _hurd_ctty_input (port, ctty,
							       readfd, &r));
      if (err)
	{
	  if (done == 0)
	    return err;
	  break;
	}
      char *data = r.data;
      mach_msg_type_number_t nread = r.nread;

      if (__glibc_unlikely (nread > n))	/* Sanity check for bogus server.  */
	{
	  if (data != to)
	    __vm_deallocate (__mach_task_self (), (vm_address_t) data, nread);
	  return EGRATUITOUS;
	}

      if (data != to)
	{
	  memcpy (to, data, nread);
	  __vm_deallocate (__mach_task_self (), (vm_address_t) data, nread);
	}

      done += nread;
      if (nread < n)
	break;
      /* A whole window, and more wanted: on, if it is a regular file
	 (asked once: the first time here).  */
      if (done < *nbytes && done == n && !regular (fd))
	break;
    }
  while (done < *nbytes);

  *nbytes = done;
  return 0;
}
