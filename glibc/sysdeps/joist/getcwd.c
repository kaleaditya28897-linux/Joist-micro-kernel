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

/* Joist's copy of sysdeps/mach/hurd/getcwd.c (Phase 7 step 4, part 2, and
   step 5; glibc 2.43's, with Joist's patch 0007: its cleanup a macro),
   changed in six places, each a fault of glibc's own in the Hurd's file,
   not Joist's (the Hurd has all six too).  To be reported upstream; this
   copy goes when glibc's file has them mended.

   1. At the root, the size was never checked.  When the directory is
      the root, nothing has been put before the NUL, and the original
      wrote the "/" there whatever SIZE was: with SIZE 1 the NUL is BUF's
      only byte and the "/" went to the byte before BUF (before the
      caller's array, or before malloc's block when BUF is NULL), and the
      call succeeded.  Here a buffer too small for "/" and its NUL is
      ERANGE, as POSIX says and as Linux does, and nothing is written
      outside it.  io/tst-getcwd, run from the root directory, asks
      exactly this (getcwd (NULL, 1), getcwd (buf, 1)).

   2. A name that does not fit SIZE leaked.  Off the root, when a
      directory's name had no room before what was already written and
      SIZE was the caller's (not 0), the original returned ERANGE from
      inside the loop as it stood: the port references it held (the
      parent directory; the identity ports of the directory and of its
      parent, with their filesystems'; the root's identity port) were
      never given back, nor the directory data read, nor the array when
      getcwd had allocated it (getcwd (NULL, n), n too small).  Here that
      return goes the way every other failure in the loop goes
      (inner_errlose: the parent's identity ports, then errlose and
      lose).

   3. `lose' freed the array only when SIZE was 0.  getcwd (NULL, n)
      with n not 0 allocates n bytes too, and any failure after that
      (a look-up or io_identity failing, a directory unlinked) leaked
      them.  Here the array is freed whenever getcwd allocated it
      (ALLOCATED), whatever SIZE was, and never when it is the
      caller's.

   4. The two early failures leaked the array.  When the root
      directory's io_identity failed (a program with no root directory
      port, for one), or the directory's own, the original returned with
      the array it had just allocated (getcwd (NULL, n), any n) still
      allocated.  Here it is freed first, if getcwd allocated it.

   5. A failed look-up of a directory entry leaked two ports.  In the
      search of the parent directory, when the look-up of an entry failed
      the original went to `lose', past the two lines that give back the
      parent's identity port and its filesystem's (DOTID, DOTDEVID), which
      every other failure there goes through (inner_errlose).  Here they
      are given back first; errno stays the look-up's.

   6. A failed realloc leaked everything but the array.  With no size
      given (SIZE 0), when the array had to grow and realloc failed, the
      original freed the array and returned: every port held (the parent
      directory; DOTID, DOTDEVID; THISID, THISDEVID; ROOTID) and the
      directory data stayed.  Here DOTID and DOTDEVID are given back and
      the rest goes the way of every failure (lose: the array, which
      realloc left as it was, then cleanup); errno stays as realloc left
      it.

   On every failing path errno is the failure's own: what gives things
   back afterwards (free, mach_port_deallocate, vm_deallocate) runs with
   errno kept (`lose' and the places marked put it back).  */

#include <errno.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <hurd.h>
#include <hurd/port.h>
#include <dirent.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>


/* Get the canonical absolute name of the given directory port, and put it
   in SIZE bytes of BUF.  Returns NULL if the directory couldn't be
   determined or SIZE was too small.  If successful, returns BUF.  In GNU,
   if BUF is NULL, an array is allocated with `malloc'; the array is SIZE
   bytes long, unless SIZE <= 0, in which case it is as big as necessary.
   If our root directory cannot be reached, the result will not begin with
   a slash to indicate that it is relative to some unknown root directory.  */

char *
__hurd_canonicalize_directory_name_internal (file_t thisdir,
					    char *buf,
					    size_t size)
{
  error_t err;
  mach_port_t rootid, thisid, rootdevid, thisdevid;
  ino64_t rootino, thisino;
  char *file_name;
  char *file_namep;
  file_t parent;
  char *dirbuf = NULL;
  unsigned int dirbufsize = 0;
  const size_t orig_size = size;
  /* Joist: whether FILE_NAME is an array allocated here (BUF was NULL),
     to be freed on failure, rather than the caller's.  (BUF itself is no
     guide later: the loop's realloc assigns it.)  */
  int allocated = 0;

  /* A macro, not a nested function, which clang lacks.  */
#define cleanup()							      \
  do									      \
    {									      \
      if (parent != thisdir)						      \
	__mach_port_deallocate (__mach_task_self (), parent);		      \
									      \
      __mach_port_deallocate (__mach_task_self (), thisid);		      \
      __mach_port_deallocate (__mach_task_self (), thisdevid);		      \
      __mach_port_deallocate (__mach_task_self (), rootid);		      \
									      \
      if (dirbuf != NULL)						      \
	__vm_deallocate (__mach_task_self (),				      \
			 (vm_address_t) dirbuf, dirbufsize);		      \
    }									      \
  while (0)


  if (size <= 0)
    {
      if (buf != NULL)
        return __hurd_fail (EINVAL), NULL;

      size = FILENAME_MAX * 4 + 1;	/* Good starting guess.  */
    }

  if (buf != NULL)
    file_name = buf;
  else
    {
      file_name = malloc (size);
      if (file_name == NULL)
	return NULL;
      allocated = 1;
    }

  file_namep = file_name + size;
  *--file_namep = '\0';

  /* Get a port to our root directory and get its identity.  */

  if (err = __USEPORT (CRDIR, __io_identity (port,
					     &rootid, &rootdevid, &rootino)))
    {
      /* Joist: the array, if it was allocated here (the original
	 returned with it; fault 4).  Before errno is set.  */
      if (allocated)
	free (file_name);
      return __hurd_fail (err), NULL;
    }
  __mach_port_deallocate (__mach_task_self (), rootdevid);

  /* Stat the port to the directory of interest.  */

  if (err = __io_identity (thisdir, &thisid, &thisdevid, &thisino))
    {
      __mach_port_deallocate (__mach_task_self (), rootid);
      /* Joist: and the array (fault 4).  */
      if (allocated)
	free (file_name);
      return __hurd_fail (err), NULL;
    }

  parent = thisdir;
  while (thisid != rootid)
    {
      /* PARENT is a port to the directory we are currently on;
	 THISID, THISDEV, and THISINO are its identity.
	 Look in its parent (..) for a file with the same file number.  */

      struct dirent64 *d;
      mach_port_t dotid, dotdevid;
      ino64_t dotino;
      int mount_point;
      file_t newp;
      char *dirdata;
      mach_msg_type_number_t dirdatasize;
      int direntry, nentries;


      /* Look at the parent directory.  */
      newp = __file_name_lookup_under (parent, "..", O_READ, 0);
      if (newp == MACH_PORT_NULL)
	goto lose;
      if (parent != thisdir)
	__mach_port_deallocate (__mach_task_self (), parent);
      parent = newp;

      /* Get this directory's identity and figure out if it's a mount
         point.  */
      if (err = __io_identity (parent, &dotid, &dotdevid, &dotino))
	goto errlose;
      mount_point = dotdevid != thisdevid;

      if (thisid == dotid)
	{
	  /* `..' == `.' but it is not our root directory.  */
	  __mach_port_deallocate (__mach_task_self (), dotid);
	  __mach_port_deallocate (__mach_task_self (), dotdevid);
	  break;
	}

      /* Search for the last directory.  */
      direntry = 0;
      dirdata = dirbuf;
      dirdatasize = dirbufsize;
      while (!(err = __dir_readdir (parent, &dirdata, &dirdatasize,
				    direntry, -1, 0, &nentries))
	     && nentries != 0)
	{
	  /* We have a block of directory entries.  */

	  unsigned int offset;

	  direntry += nentries;

	  if (dirdata != dirbuf)
	    {
	      /* The data was passed out of line, so our old buffer is no
		 longer useful.  Deallocate the old buffer and reset our
		 information for the new buffer.  */
	      __vm_deallocate (__mach_task_self (),
			       (vm_address_t) dirbuf, dirbufsize);
	      dirbuf = dirdata;
	      dirbufsize = round_page (dirdatasize);
	    }

	  /* Iterate over the returned directory entries, looking for one
	     whose file number is THISINO.  */

	  offset = 0;
	  while (offset < dirdatasize)
	    {
	      d = (struct dirent64 *) &dirdata[offset];
	      offset += d->d_reclen;

	      /* Ignore `.' and `..'.  */
	      if (d->d_name[0] == '.'
		  && (d->d_namlen == 1
		      || (d->d_namlen == 2 && d->d_name[1] == '.')))
		continue;

	      if (mount_point || d->d_ino == thisino)
		{
		  file_t try = __file_name_lookup_under (parent, d->d_name,
							 O_NOLINK, 0);
		  file_t id, devid;
		  ino64_t fileno;
		  if (try == MACH_PORT_NULL)
		    {
		      /* Joist: DOTID and DOTDEVID first (the original went
			 to `lose' with them held; fault 5), errno the
			 look-up's.  */
		      int saved = errno;
		      __mach_port_deallocate (__mach_task_self (), dotid);
		      __mach_port_deallocate (__mach_task_self (), dotdevid);
		      __set_errno (saved);
		      goto lose;
		    }
		  err = __io_identity (try, &id, &devid, &fileno);
		  __mach_port_deallocate (__mach_task_self (), try);
		  if (err)
		    goto inner_errlose;
		  __mach_port_deallocate (__mach_task_self (), id);
		  __mach_port_deallocate (__mach_task_self (), devid);
		  if (id == thisid)
		    goto found;
		}
	    }
	}

      if (err)
	{
	inner_errlose:		/* Goto ERRLOSE: after cleaning up.  */
	  __mach_port_deallocate (__mach_task_self (), dotid);
	  __mach_port_deallocate (__mach_task_self (), dotdevid);
	  goto errlose;
	}
      else if (nentries == 0)
	{
	  /* We got to the end of the directory without finding anything!
	     We are in a directory that has been unlinked, or something is
	     broken.  */
	  err = ENOENT;
	  goto inner_errlose;
	}
      else
      found:
	{
	  /* Prepend the directory name just discovered.  */
	  size_t offset = file_namep - file_name;

	  if (offset < d->d_namlen + 1)
	    {
	      if (orig_size > 0)
		{
		  /* Joist: not a bare return (the original's), which gave
		     back none of the ports held here and freed nothing.
		     As the loop's other failures: DOTID and DOTDEVID, then
		     errno, the array if it was allocated here, and
		     cleanup.  */
		  err = ERANGE;
		  goto inner_errlose;
		}
	      else
		{
		  size *= 2;
		  buf = realloc (file_name, size);
		  if (buf == NULL)
		    {
		      /* Joist: not a return with the array alone freed (the
			 original's; fault 6).  FILE_NAME is still the array
			 (a failed realloc leaves it), which `lose' frees
			 (SIZE 0: getcwd allocated it) with everything
			 cleanup gives back; DOTID and DOTDEVID here.  errno
			 as realloc left it.  */
		      int saved = errno;
		      __mach_port_deallocate (__mach_task_self (), dotid);
		      __mach_port_deallocate (__mach_task_self (), dotdevid);
		      __set_errno (saved);
		      goto lose;
		    }
		  file_namep = &buf[offset + size / 2];
		  file_name = buf;
		  /* Move current contents up to the end of the buffer.
		     This is guaranteed to be non-overlapping.  */
		  memcpy (file_namep, file_namep - size / 2,
			  file_name + size - file_namep);
		}
	    }
	  file_namep -= d->d_namlen;
	  (void) memcpy (file_namep, d->d_name, d->d_namlen);
	  *--file_namep = '/';
	}

      /* The next iteration will find the name of the directory we
	 just searched through.  */
      __mach_port_deallocate (__mach_task_self (), thisid);
      __mach_port_deallocate (__mach_task_self (), thisdevid);
      thisid = dotid;
      thisdevid = dotdevid;
      thisino = dotino;
    }

  if (file_namep == &file_name[size - 1])
    {
      /* We found nothing and got all the way to the root.
	 So the root is our current directory.  */
      if (file_namep == file_name)
	{
	  /* Joist: SIZE is 1, the NUL has it all, and there is no room
	     for the "/" (the original wrote it at file_name[-1]).  SIZE
	     was the caller's (with none given it is FILENAME_MAX * 4 + 1
	     or more), so this is ERANGE; the array is ours to free if
	     the caller gave none.  */
	  if (allocated)
	    free (file_name);
	  cleanup ();
	  return __hurd_fail (ERANGE), NULL;
	}
      *--file_namep = '/';
    }

  memmove (file_name, file_namep, file_name + size - file_namep);
  cleanup ();
  return file_name;

 errlose:
  /* Set errno.  */
  (void) __hurd_fail (err);
 lose:
  /* Joist: whatever SIZE was (the original: only when it was 0, so
     getcwd (NULL, n) leaked its array on every failure), and never the
     caller's.  */
  {
    /* (errno is the failure's: nothing below may change it.)  */
    int saved = errno;
    if (allocated)
      free (file_name);
    cleanup ();
    __set_errno (saved);
  }
  return NULL;
#undef cleanup
}
strong_alias (__hurd_canonicalize_directory_name_internal, _hurd_canonicalize_directory_name_internal)

char *
__canonicalize_directory_name_internal (const char *thisdir, char *buf,
					size_t size)
{
  char *result;
  file_t port = __file_name_lookup (thisdir, 0, 0);
  if (port == MACH_PORT_NULL)
    return NULL;
  result = __hurd_canonicalize_directory_name_internal (port, buf, size);
  __mach_port_deallocate (__mach_task_self (), port);
  return result;
}

/* Get the pathname of the current working directory, and put it in SIZE
   bytes of BUF.  Returns NULL if the directory couldn't be determined or
   SIZE was too small.  If successful, returns BUF.  In GNU, if BUF is
   NULL, an array is allocated with `malloc'; the array is SIZE bytes long,
   unless SIZE <= 0, in which case it is as big as necessary.  */
char *
__getcwd (char *buf, size_t size)
{
  char *cwd =
    __USEPORT (CWDIR,
	       __hurd_canonicalize_directory_name_internal (port,
							    buf, size));
  return cwd;
}
libc_hidden_def (__getcwd)
weak_alias (__getcwd, getcwd)
