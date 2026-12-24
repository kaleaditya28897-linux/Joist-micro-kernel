/* spawn a new process running an executable.  Hurd version, on Joist.
   Copyright (C) 2001-2026 Free Software Foundation, Inc.
   This file is part of the GNU C Library.

   The GNU C Library is free software; you can redistribute it and/or
   modify it under the terms of the GNU Lesser General Public License as
   published by the Free Software Foundation; either version 2.1 of the
   License, or (at your option) any later version.

   The GNU C Library is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
   Lesser General Public License for more details.

   You should have received a copy of the GNU Lesser General Public
   License along with the GNU C Library; see the file COPYING.LIB.  If
   not, see <https://www.gnu.org/licenses/>.  */

#include <errno.h>
#include <fcntl.h>
#include <paths.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/fd.h>
#include <hurd/id.h>
#include <hurd/lookup.h>
#include <hurd/resource.h>
#include <assert.h>
#include <argz.h>
#include "spawn_int.h"
#include "joist-exec.h"

/* Joist's copy of the Hurd's sysdeps/mach/hurd/spawni.c (Phase 7 step 7,
   docs/phase7-plan.md, "Step 7: the design of exec and posix_spawn", item
   7).  Kept: the attributes, the file actions, the look-up of the file
   with the child's ports, the descriptor table and the init ports packed.
   Joist's, each marked "Joist:" below:

   - the new task is mm's, empty and pending (MM_REQ_TASK_NEW:
     joist-exec.c's __joist_newtask), not task_create's; it is named to
     procstub by a proof of it (a capability with GRANT alone), in
     _Fork's order: proc_child, proc_task2proc, proc_task2pid;
   - the exec is __joist_exec_into: the parent gives the child's ports to
     the new task itself and file_exec_paths builds only its memory (item
     1); then the child's thread is made, proc_mark_exec tells procstub
     that the child has called exec (a later setpgid of it by its parent
     is EACCES, POSIX), and the child is kept and started;
   - a failure cancels the new task (mm destroys it), and its zombie, if
     procstub knew it, is waited for, as in _Fork: nothing of it is left;
   - a closed descriptor's cell is not kept (the Hurd's own fault: a
     file action that grows the table then moves a link never made);
   - POSIX_SPAWN_SETSIGDEF resets its set's signals only (the Hurd's
     resets every ignored one: its own fault);
   - no auth server (one user until Phase 8): without an auth port
     POSIX_SPAWN_RESETIDS changes nothing, the real IDs being the
     effective ones.  */

/* __spawni's helpers: functions given their context, not the nested
   functions they were, which clang lacks.  The context points at
   __spawni's locals, which change as it goes.  */
struct spawn
{
  struct hurd_lookup_ctx ctx;	/* child_init_port, child_fd.  */
  const short int *flags;
  const auth_t *auth;
  file_t *ccwdir;		/* Child current working dir.  */
  file_t *rcrdir, *rcwdir;
  file_t **dtable;
  unsigned int *dtablesize;
  struct hurd_port ***dtable_cells;
  struct hurd_userlink **ulink_dtable;
};

/* For POSIX_SPAWN_RESETIDS, this reauthenticates our root/current
   directory ports with the new AUTH port.  */
static error_t
sp_reauthenticate (struct spawn *s, int which, file_t *result)
{
  error_t err;
  mach_port_t ref;
  auth_t auth = *s->auth;
  if (*result != MACH_PORT_NULL)
    return 0;
  ref = __mach_reply_port ();
  if (which == INIT_PORT_CWDIR && *s->ccwdir != MACH_PORT_NULL)
    {
      err = __io_reauthenticate (*s->ccwdir, ref, MACH_MSG_TYPE_MAKE_SEND);
      if (!err)
	err = __auth_user_authenticate (auth,
					ref, MACH_MSG_TYPE_MAKE_SEND,
					result);
    }
  else
    err = HURD_PORT_USE
      (&_hurd_ports[which],
       ({
	 err = __io_reauthenticate (port, ref, MACH_MSG_TYPE_MAKE_SEND);
	 if (!err)
	   err = __auth_user_authenticate (auth,
					   ref, MACH_MSG_TYPE_MAKE_SEND,
					   result);
	 err;
       }));
  __mach_port_destroy (__mach_task_self (), ref);
  return err;
}

/* Reauthenticate one of our file descriptors for the child.  A null
   element of DTABLE_CELLS indicates a descriptor that was already
   reauthenticated, or was newly opened on behalf of the child.  */
static error_t
sp_reauthenticate_fd (struct spawn *s, int fd)
{
  file_t *dtable = *s->dtable;
  struct hurd_port **dtable_cells = *s->dtable_cells;
  if (dtable_cells[fd] != NULL && dtable[fd] != MACH_PORT_NULL)
    {
      file_t newfile;
      mach_port_t ref = __mach_reply_port ();
      error_t err = __io_reauthenticate (dtable[fd],
					 ref, MACH_MSG_TYPE_MAKE_SEND);
      if (!err)
	err = __auth_user_authenticate (*s->auth,
					ref, MACH_MSG_TYPE_MAKE_SEND,
					&newfile);
      __mach_port_destroy (__mach_task_self (), ref);
      if (err)
	return err;
      _hurd_port_free (dtable_cells[fd], &(*s->ulink_dtable)[fd], dtable[fd]);
      dtable_cells[fd] = NULL;
      dtable[fd] = newfile;
    }
  return 0;
}

/* These callbacks are for looking up file names on behalf of the child.  */
static error_t
child_init_port (const struct hurd_lookup_ctx *ctx, int which,
		 struct hurd_port_op *op)
{
  struct spawn *s = (struct spawn *) ctx;
  if (*s->flags & POSIX_SPAWN_RESETIDS)
    switch (which)
      {
      case INIT_PORT_AUTH:
	return (*op->fn) (op, *s->auth);
      case INIT_PORT_CRDIR:
	return (sp_reauthenticate (s, INIT_PORT_CRDIR, s->rcrdir)
		?: (*op->fn) (op, *s->rcrdir));
      case INIT_PORT_CWDIR:
	return (sp_reauthenticate (s, INIT_PORT_CWDIR, s->rcwdir)
		?: (*op->fn) (op, *s->rcwdir));
      }
  else
    switch (which)
      {
      case INIT_PORT_CWDIR:
	if (*s->ccwdir != MACH_PORT_NULL)
	  return (*op->fn) (op, *s->ccwdir);
	break;
      }
  assert (which != INIT_PORT_PROC);
  return _hurd_ports_use_op (which, op);
}

static file_t
child_fd (const struct hurd_lookup_ctx *ctx, int fd)
{
  struct spawn *s = (struct spawn *) ctx;
  file_t *dtable = *s->dtable;
  if ((unsigned int) fd < *s->dtablesize && dtable[fd] != MACH_PORT_NULL)
    {
      if (*s->flags & POSIX_SPAWN_RESETIDS)
	{
	  /* Reauthenticate this descriptor right now,
	     since it is going to be used on behalf of the child.  */
	  errno = sp_reauthenticate_fd (s, fd);
	  if (errno)
	    return MACH_PORT_NULL;
	}
      __mach_port_mod_refs (__mach_task_self (), dtable[fd],
			    MACH_PORT_RIGHT_SEND, +1);
      return dtable[fd];
    }
  return __hurd_fail (EBADF), MACH_PORT_NULL;
}

static inline error_t
sp_child_lookup (struct spawn *s, const char *file, int oflag, mode_t mode,
		 file_t *result)
{
  return __hurd_file_name_lookup_c (&s->ctx, file, oflag, mode, result);
}

static error_t
sp_child_chdir (struct spawn *s, const char *name)
{
  file_t new_ccwdir;
  size_t len;

  /* Append trailing "/." to directory name to force ENOTDIR if
     it's not a directory and EACCES if we don't have search
     permission.  */
  len = strlen (name);
  const char *lookup = name;
  if (len >= 2 && name[len - 2] == '/' && name[len - 1] == '.')
    lookup = name;
  else if (len == 0)
    /* Special-case empty file name according to POSIX.  */
    return __hurd_fail (ENOENT);
  else
    {
      char *n = alloca (len + 3);
      memcpy (n, name, len);
      n[len] = '/';
      n[len + 1] = '.';
      n[len + 2] = '\0';
      lookup = n;
    }

  error_t err = sp_child_lookup (s, lookup, 0, 0, &new_ccwdir);
  if (!err)
    {
      if (*s->ccwdir != MACH_PORT_NULL)
	__mach_port_deallocate (__mach_task_self (), *s->ccwdir);
      *s->ccwdir = new_ccwdir;
    }

  return err;
}

/* The child's lookups, its cwd STARTDIR.  */
struct spawn_under
{
  struct hurd_lookup_ctx ctx;
  struct spawn *s;
  file_t startdir;
};

static error_t
under_init_port (const struct hurd_lookup_ctx *ctx, int which,
		 struct hurd_port_op *op)
{
  const struct spawn_under *u = (const struct spawn_under *) ctx;
  return (which == INIT_PORT_CWDIR ? (*op->fn) (op, u->startdir)
	  : child_init_port (&u->s->ctx, which, op));
}

static file_t
under_child_fd (const struct hurd_lookup_ctx *ctx, int fd)
{
  const struct spawn_under *u = (const struct spawn_under *) ctx;
  return child_fd (&u->s->ctx, fd);
}

static inline error_t
sp_child_lookup_under (struct spawn *s, file_t startdir, const char *file,
		       int oflag, mode_t mode, file_t *result)
{
  struct spawn_under u =
    { { under_init_port, under_child_fd, NULL }, s, startdir };
  return __hurd_file_name_lookup_c (&u.ctx, file, oflag, mode, result);
}

static error_t
sp_child_fchdir (struct spawn *s, int fd)
{
  file_t new_ccwdir;
  error_t err;
  file_t *dtable = *s->dtable;
  struct hurd_port **dtable_cells = *s->dtable_cells;

  if ((unsigned int)fd >= *s->dtablesize
      || dtable[fd] == MACH_PORT_NULL)
    return EBADF;

  /* We look up "." to force ENOTDIR if it's not a directory and EACCES if
     we don't have search permission.  */
  if (dtable_cells[fd] != NULL)
      err = HURD_PORT_USE (dtable_cells[fd],
		({
		  sp_child_lookup_under (s, port, ".", O_NOTRANS, 0,
					 &new_ccwdir);
		 }));
  else
      err = sp_child_lookup_under (s, dtable[fd], ".", O_NOTRANS, 0,
				   &new_ccwdir);

  if (!err)
    {
      if (*s->ccwdir != MACH_PORT_NULL)
	__mach_port_deallocate (__mach_task_self (), *s->ccwdir);
      *s->ccwdir = new_ccwdir;
    }

  return err;
}

/* Close a file descriptor in the child.  */
static error_t
sp_do_close (struct spawn *s, int fd)
{
  file_t *dtable = *s->dtable;
  struct hurd_port **dtable_cells = *s->dtable_cells;
  if ((unsigned int)fd < *s->dtablesize
      && dtable[fd] != MACH_PORT_NULL)
    {
      if (dtable_cells[fd] == NULL)
	__mach_port_deallocate (__mach_task_self (), dtable[fd]);
      else
	{
	  _hurd_port_free (dtable_cells[fd],
			   &(*s->ulink_dtable)[fd], dtable[fd]);
	}
      dtable_cells[fd] = NULL;
      dtable[fd] = MACH_PORT_NULL;
      return 0;
    }
  return EBADF;
}

/* Close file descriptors in the child.  */
static error_t
sp_do_closefrom (struct spawn *s, int lowfd)
{
  while ((unsigned int) lowfd < *s->dtablesize)
    {
      error_t err = sp_do_close (s, lowfd);
      if (err != 0 && err != EBADF)
	return err;
      lowfd++;
    }
  return 0;
}

/* The exec of FILE into NT's task, with the rest of what the child
   inherits.  Joist: the ports are given to the new task by this one, and
   file_exec_paths builds its memory (joist-exec.c, which blocks the
   signals for the call as the Hurd's code here does).  */
static error_t
sp_exec (file_t file, struct joist_newtask *nt, const char *relpath,
	 const char *abspath, char *args, size_t argslen, char *env,
	 size_t envlen, file_t *dtable, unsigned int dtablesize,
	 mach_port_t *ports, int *ints)
{
  return __joist_exec_into (nt, file, 0, relpath, abspath, args, argslen,
			    env, envlen, dtable, dtablesize, ports,
			    _hurd_nports, ints, INIT_INT_MAX);
}

/* Spawn a new process executing PATH with the attributes describes in *ATTRP.
   Before running the process perform the actions described in FILE-ACTIONS. */
int
__spawni (pid_t *pid, const char *file,
	  const posix_spawn_file_actions_t *file_actions,
	  const posix_spawnattr_t *attrp,
	  char *const argv[], char *const envp[],
	  int xflags)
{
  pid_t new_pid;
  char *path, *p, *name;
  char *concat_name = NULL;
  const char *relpath, *abspath;
  int res;
  size_t len;
  size_t pathlen;
  short int flags;

  /* The generic POSIX.1 implementation of posix_spawn uses fork and exec.
     In traditional POSIX systems (Unix, Linux, etc), the only way to
     create a new process is by fork, which also copies all the things from
     the parent process that will be immediately wiped and replaced by the
     exec.

     This Hurd implementation works by doing an exec on a fresh task,
     without ever doing all the work of fork.  The only work done by fork
     that remains visible after an exec is registration with the proc
     server, and the inheritance of various values and ports.  All those
     inherited values and ports are what get collected up and passed in the
     file_exec_paths RPC by an exec call.  So we do the proc server
     registration here, following the model of fork (see fork.c).  We then
     collect up the inherited values and ports from this (parent) process
     following the model of exec (see hurd/hurdexec.c), modify or replace each
     value that fork would (plus the specific changes demanded by ATTRP and
     FILE_ACTIONS), and make the file_exec_paths RPC on the requested
     executable file with the child process's task port rather than our own.
     This should be indistinguishable from the fork + exec implementation,
     except that all errors will be detected here (in the parent process)
     and return proper errno codes rather than the child dying with 127.

     XXX The one exception to this supposed indistinguishableness is that
     when posix_spawn_file_actions_addopen has been used, the parent
     process can do various filesystem RPCs on the child's behalf, rather
     than the child process doing it.  If these block due to a broken or
     malicious filesystem server or just a blocked network fs or a serial
     port waiting for carrier detect (!!), the parent's posix_spawn call
     can block arbitrarily rather than just the child blocking.  Possible
     solutions include:
     * punt to plain fork + exec implementation if addopen was used
     ** easy to do
     ** gives up all benefits of this implementation in that case
     * if addopen was used, don't do any file actions at all here;
       instead, exec an installed helper program e.g.:
	/libexec/spawn-helper close 3 dup2 1 2 open 0 /file 0x123 0666 exec /bin/foo foo a1 a2
     ** extra exec might be more or less overhead than fork
     * could do some weird half-fork thing where the child would inherit
       our vm and run some code here, but not do the full work of fork

     XXX Actually, the parent opens the executable file on behalf of
     the child, and that has all the same issues.

     I am favoring the half-fork solution.  That is, we do task_create with
     vm inheritance, and we setjmp/longjmp the child like fork does.  But
     rather than all the fork hair, the parent just packs up init/dtable
     ports and does a single IPC to a receive right inserted in the child.  */

  error_t err;
  /* Joist: the new task (mm's), and the proof of it procstub takes.  */
  struct joist_newtask nt;
  mach_port_t task = MACH_PORT_NULL;
  int known = 0;
  file_t execfile;
  process_t proc;
  auth_t auth;
  int ints[INIT_INT_MAX];
  file_t *dtable;
  unsigned int dtablesize, orig_dtablesize, i;
  struct hurd_port **dtable_cells;
  char *dtable_cloexec;
  struct hurd_userlink *ulink_dtable = NULL;
  struct hurd_sigstate *ss;

  /* Child current working dir */
  file_t ccwdir = MACH_PORT_NULL;

  /* For POSIX_SPAWN_RESETIDS, this reauthenticates our root/current
     directory ports with the new AUTH port.  */
  file_t rcrdir = MACH_PORT_NULL, rcwdir = MACH_PORT_NULL;

  struct spawn sp =
    {
      { child_init_port, child_fd, NULL }, &flags, &auth, &ccwdir,
      &rcrdir, &rcwdir, &dtable, &dtablesize, &dtable_cells, &ulink_dtable
    };
  /* The helpers above, with this call's context.  */
#define reauthenticate(which, result) sp_reauthenticate (&sp, which, result)
#define reauthenticate_fd(fd) sp_reauthenticate_fd (&sp, fd)
#define child_lookup(file, oflag, mode, result) \
  sp_child_lookup (&sp, file, oflag, mode, result)
#define child_chdir(name) sp_child_chdir (&sp, name)
#define child_fchdir(fd) sp_child_fchdir (&sp, fd)
#define do_close(fd) sp_do_close (&sp, fd)
#define do_closefrom(lowfd) sp_do_closefrom (&sp, lowfd)
#define exec(file) \
  sp_exec (file, &nt, relpath, abspath, args, argslen, env, envlen, \
	   dtable, dtablesize, ports, ints)


  /* Do this once.  */
  flags = attrp == NULL ? 0 : attrp->__flags;

  /* Generate the new process.  We create a task that does not inherit our
     memory, and then register it as our child like fork does.  See fork.c
     for comments about the sequencing of these proc operations.  */

  /* Joist: no proc server (a program run without a process port): no
     process can be made, as fork says too.  */
  if (_hurd_ports == NULL
      || _hurd_ports[INIT_PORT_PROC].port == MACH_PORT_NULL)
    return __hurd_fail (ENOSYS);
  new_pid = 0;
  proc = MACH_PORT_NULL;
  auth = MACH_PORT_NULL;
  /* Joist: an empty task of mm's, pending; TASK the proof of it.  */
  err = __joist_newtask (&nt);
  if (!err)
    {
      task = __joist_newtask_proof (&nt);
      if (task == MACH_PORT_NULL)
	err = EAGAIN;
    }
  if (err)
    {
      __joist_newtask_end (&nt);
      if (task != MACH_PORT_NULL)
	__mach_port_deallocate (__mach_task_self (), task);
      return __hurd_fail (err);
    }
  // From here down we must end NT and deallocate TASK and PROC before returning.
  /* Joist: _Fork's order (procstub knows a task from proc_child on).  */
  err = __USEPORT (PROC, __proc_child (port, task));
  if (!err)
    {
      known = 1;
      err = __USEPORT (PROC, __proc_task2proc (port, task, &proc));
    }
  if (!err)
    err = __USEPORT (PROC, __proc_task2pid (port, task, &new_pid));
  if (err)
    goto out;

  /* Joist: no auth server, so nothing to reauthenticate with: the one
     user's real IDs are its effective ones.  */
  if (_hurd_ports[INIT_PORT_AUTH].port == MACH_PORT_NULL)
    flags &= ~POSIX_SPAWN_RESETIDS;

  /* Load up the ints to give the new program.  */
  memset (ints, 0, sizeof ints);
  ints[INIT_UMASK] = _hurd_umask;
  ints[INIT_TRACEMASK] = _hurdsig_traced;

  ss = _hurd_self_sigstate ();

retry:
  assert (! __spin_lock_locked (&ss->critical_section_lock));
  __spin_lock (&ss->critical_section_lock);

  _hurd_sigstate_lock (ss);
  ints[INIT_SIGMASK] = ss->blocked;
  ints[INIT_SIGPENDING] = 0;
  ints[INIT_SIGIGN] = 0;
  /* Unless we were asked to reset all handlers to SIG_DFL,
     pass down the set of signals that were set to SIG_IGN.  */
  {
    struct sigaction *actions = _hurd_sigstate_actions (ss);
    /* Joist: POSIX_SPAWN_SETSIGDEF resets the signals of its set
       (posix_spawnattr_setsigdefault), not every one: an ignored signal
       outside the set stays ignored in the child, as POSIX has it.  The
       Hurd's code passes no ignored signal at all once the flag is set
       (glibc's own fault).  */
    for (i = 1; i < NSIG; ++i)
      if (actions[i].sa_handler == SIG_IGN
	  && ((flags & POSIX_SPAWN_SETSIGDEF) == 0
	      || !__sigismember (&attrp->__sd, i)))
	ints[INIT_SIGIGN] |= __sigmask (i);
  }

  /* We hold the critical section lock until the exec has failed so that no
     signal can arrive between when we pack the blocked and ignored signals,
     and when the exec actually happens.  A signal handler could change what
     signals are blocked and ignored.  Either the change will be reflected
     in the exec, or the signal will never be delivered.  Setting the
     critical section flag avoids anything we call trying to acquire the
     sigstate lock.  */

  _hurd_sigstate_unlock (ss);

  /* Set signal mask.  */
  if ((flags & POSIX_SPAWN_SETSIGMASK) != 0)
    ints[INIT_SIGMASK] = attrp->__ss;

#ifdef _POSIX_PRIORITY_SCHEDULING
  /* Set the scheduling algorithm and parameters.  */
# error implement me
  if ((flags & (POSIX_SPAWN_SETSCHEDPARAM | POSIX_SPAWN_SETSCHEDULER))
      == POSIX_SPAWN_SETSCHEDPARAM)
    {
      if (__sched_setparam (0, &attrp->__sp) == -1)
	_exit (SPAWN_ERROR);
    }
  else if ((flags & POSIX_SPAWN_SETSCHEDULER) != 0)
    {
      if (__sched_setscheduler (0, attrp->__policy,
				(flags & POSIX_SPAWN_SETSCHEDPARAM) != 0
				? &attrp->__sp : NULL) == -1)
	_exit (SPAWN_ERROR);
    }
#endif

  if (!err && (flags & POSIX_SPAWN_SETSID) != 0)
    err = __proc_setsid (proc);

  /* Set the process group ID.  */
  if (!err && (flags & POSIX_SPAWN_SETPGROUP) != 0)
    err = __proc_setpgrp (proc, new_pid, attrp->__pgrp);

  /* Set the effective user and group IDs.  */
  if (!err && (flags & POSIX_SPAWN_RESETIDS) != 0)
    {
      /* We need a different auth port for the child.  */

      __mutex_lock (&_hurd_id.lock);
      err = _hurd_check_ids (); /* Get _hurd_id up to date.  */
      if (!err && _hurd_id.rid_auth == MACH_PORT_NULL)
	{
	  /* Set up _hurd_id.rid_auth.  This is a special auth server port
	     which uses the real uid and gid (the first aux uid and gid) as
	     the only effective uid and gid.  */

	  if (_hurd_id.aux.nuids < 1 || _hurd_id.aux.ngids < 1)
	    /* We do not have a real UID and GID.  Lose, lose, lose!  */
	    err = EGRATUITOUS;

	  /* Create a new auth port using our real UID and GID (the first
	     auxiliary UID and GID) as the only effective IDs.  */
	  if (!err)
	    err = __USEPORT (AUTH,
			     __auth_makeauth (port,
					      NULL, MACH_MSG_TYPE_COPY_SEND, 0,
					      _hurd_id.aux.uids, 1,
					      _hurd_id.aux.uids,
					      _hurd_id.aux.nuids,
					      _hurd_id.aux.gids, 1,
					      _hurd_id.aux.gids,
					      _hurd_id.aux.ngids,
					      &_hurd_id.rid_auth));
	}
      if (!err)
	{
	  /* Use the real-ID auth port in place of the normal one.  */
	  assert (_hurd_id.rid_auth != MACH_PORT_NULL);
	  auth = _hurd_id.rid_auth;
	  __mach_port_mod_refs (__mach_task_self (), auth,
				MACH_PORT_RIGHT_SEND, +1);
	}
      __mutex_unlock (&_hurd_id.lock);
    }
  else if (!err && _hurd_ports[INIT_PORT_AUTH].port != MACH_PORT_NULL)
    /* Copy our existing auth port.  (Joist: if there is one.)  */
    err = __USEPORT (AUTH, __mach_port_mod_refs (__mach_task_self (),
						 (auth = port),
						 MACH_PORT_RIGHT_SEND, +1));

  if (err)
    {
      _hurd_critical_section_unlock (ss);

      if (err == EINTR)
	{
	  /* Got a signal while inside an RPC of the critical section, retry again */
	  if (auth != MACH_PORT_NULL)
	    __mach_port_deallocate (__mach_task_self (), auth);
	  auth = MACH_PORT_NULL;
	  goto retry;
	}

      goto out;
    }

  /* Pack up the descriptor table to give the new program.
     These descriptors will need to be reauthenticated below
     if POSIX_SPAWN_RESETIDS is set.  */
  __mutex_lock (&_hurd_dtable_lock);
  dtablesize = _hurd_dtablesize;
  orig_dtablesize = _hurd_dtablesize;
  dtable = __alloca (dtablesize * sizeof (dtable[0]));
  ulink_dtable = __alloca (dtablesize * sizeof (ulink_dtable[0]));
  dtable_cells = __alloca (dtablesize * sizeof (dtable_cells[0]));
  dtable_cloexec = __alloca (orig_dtablesize);
  for (i = 0; i < dtablesize; ++i)
    {
      struct hurd_fd *const d = _hurd_dtable[i];
      if (d == NULL)
	{
	  dtable[i] = MACH_PORT_NULL;
	  dtable_cells[i] = NULL;
	  continue;
	}
      /* Note that this might return MACH_PORT_NULL.  */
      dtable[i] = _hurd_port_get (&d->port, &ulink_dtable[i]);
      /* Joist: a closed descriptor's cell (its port null) is no cell of
	 the child's: _hurd_port_get links nothing for a null port, and
	 the Hurd's code keeps the cell, so NEW_ULINK_TABLE below moved a
	 link that was never made (whatever the stack held) as soon as a
	 file action grew the table past a closed descriptor: SIGSEGV in
	 _hurd_userlink_move, seen in the exec test.  glibc's own fault.  */
      dtable_cells[i] = dtable[i] != MACH_PORT_NULL ? &d->port : NULL;
      dtable_cloexec[i] = (d->flags & FD_CLOEXEC) != 0;
    }
  __mutex_unlock (&_hurd_dtable_lock);

  /* Safe to let signals happen now.  */
  _hurd_critical_section_unlock (ss);

  /* Execute the file actions.  */
  if (file_actions != NULL)
    for (i = 0; i < file_actions->__used; ++i)
      {
	/* Make sure the dtable can hold NEWFD.  */
#define EXPAND_DTABLE(newfd)						      \
	({								      \
	  if ((unsigned int)newfd >= dtablesize				      \
	      && newfd < _hurd_rlimits[RLIMIT_OFILE].rlim_cur)		      \
	    {								      \
	      /* We need to expand the dtable for the child.  */	      \
	      NEW_TABLE (dtable, newfd);				      \
	      NEW_ULINK_TABLE (ulink_dtable, newfd);			      \
	      NEW_TABLE (dtable_cells, newfd);				      \
	      dtablesize = newfd + 1;					      \
	    }								      \
	  ((unsigned int)newfd < dtablesize ? 0 : EMFILE);		      \
	})
#define NEW_TABLE(x, newfd) \
  do { __typeof (x) new_##x = __alloca ((newfd + 1) * sizeof (x[0]));	      \
  memcpy (new_##x, x, dtablesize * sizeof (x[0]));			      \
  memset (&new_##x[dtablesize], 0, (newfd + 1 - dtablesize) * sizeof (x[0])); \
  x = new_##x; } while (0)
#define NEW_ULINK_TABLE(x, newfd) \
  do { __typeof (x) new_##x = __alloca ((newfd + 1) * sizeof (x[0]));	      \
  unsigned i;								      \
  for (i = 0; i < dtablesize; i++)					      \
    if (dtable_cells[i] != NULL)					      \
      _hurd_port_move (dtable_cells[i], &new_##x[i], &x[i]);		      \
    else								      \
      memset (&new_##x[i], 0, sizeof (new_##x[i]));			      \
  memset (&new_##x[dtablesize], 0, (newfd + 1 - dtablesize) * sizeof (x[0])); \
  x = new_##x; } while (0)

	struct __spawn_action *action = &file_actions->__actions[i];

	switch (action->tag)
	  {
	  case spawn_do_close:
	    err = do_close (action->action.close_action.fd);
	    break;

	  case spawn_do_dup2:
	    if ((unsigned int)action->action.dup2_action.fd < dtablesize
		&& dtable[action->action.dup2_action.fd] != MACH_PORT_NULL)
	      {
		const int fd = action->action.dup2_action.fd;
		const int newfd = action->action.dup2_action.newfd;
		// dup2 always clears any old FD_CLOEXEC flag on the new fd.
		if (newfd < orig_dtablesize)
		  dtable_cloexec[newfd] = 0;
		if (fd == newfd)
		  // Same is same as same was.
		  break;
		err = EXPAND_DTABLE (newfd);
		if (!err)
		  {
		    /* Close the old NEWFD and replace it with FD's
		       contents, which can be either an original
		       descriptor (DTABLE_CELLS[FD] != 0) or a new
		       right that we acquired in this function.  */
		    do_close (newfd);
		    dtable_cells[newfd] = dtable_cells[fd];
		    if (dtable_cells[newfd] != NULL)
		      dtable[newfd] = _hurd_port_get (dtable_cells[newfd],
						      &ulink_dtable[newfd]);
		    else
		      {
			dtable[newfd] = dtable[fd];
			err = __mach_port_mod_refs (__mach_task_self (),
						    dtable[fd],
						    MACH_PORT_RIGHT_SEND, +1);
		      }
		  }
	      }
	    else
	      // The old FD specified was bogus.
	      err = EBADF;
	    break;

	  case spawn_do_open:
	    /* Open a file on behalf of the child.

	       XXX note that this can subject the parent to arbitrary
	       delays waiting for the files to open.  I don't know what the
	       spec says about this.  If it's not permissible, then this
	       whole forkless implementation is probably untenable.  */
	    {
	      const int fd = action->action.open_action.fd;

	      do_close (fd);
	      if (fd < orig_dtablesize)
		dtable_cloexec[fd] = 0;
	      err = EXPAND_DTABLE (fd);
	      if (err)
		break;

	      err = child_lookup (action->action.open_action.path,
				  action->action.open_action.oflag,
				  action->action.open_action.mode,
				  &dtable[fd]);
	      dtable_cells[fd] = NULL;
	      break;
	    }

	  case spawn_do_chdir:
	    err = child_chdir (action->action.chdir_action.path);
	    break;

	  case spawn_do_fchdir:
	    err = child_fchdir (action->action.fchdir_action.fd);
	    break;

	  case spawn_do_closefrom:
	    err = do_closefrom (action->action.closefrom_action.from);
	    break;

	  case spawn_do_tcsetpgrp:
	    {
	      pid_t pgrp;
	      /* Check if it is possible to avoid an extra syscall.  */
	      if ((attrp->__flags & POSIX_SPAWN_SETPGROUP)
		  != 0 && attrp->__pgrp != 0)
		pgrp = attrp->__pgrp;
	      else
		err = __proc_getpgrp (proc, new_pid, &pgrp);
	      if (!err)
		err = __tcsetpgrp (action->action.setpgrp_action.fd, pgrp);
	    }
	  }

	if (err)
	  goto out;
      }

  /* Only now can we perform FD_CLOEXEC.  We had to leave the descriptors
     unmolested for the file actions to use.  Note that the DTABLE_CLOEXEC
     array is never expanded by file actions, so it might now have fewer
     than DTABLESIZE elements.  */
  for (i = 0; i < orig_dtablesize; ++i)
    if (dtable[i] != MACH_PORT_NULL && dtable_cloexec[i])
      {
	assert (dtable_cells[i] != NULL);
	_hurd_port_free (dtable_cells[i], &ulink_dtable[i], dtable[i]);
	dtable[i] = MACH_PORT_NULL;
      }

  /* Prune trailing null ports from the descriptor table.  */
  while (dtablesize > 0 && dtable[dtablesize - 1] == MACH_PORT_NULL)
    --dtablesize;

  if (flags & POSIX_SPAWN_RESETIDS)
    {
      /* Reauthenticate all the child's ports with its new auth handle.  */

      mach_port_t ref;
      process_t newproc;

      /* Reauthenticate with the proc server.  */
      ref = __mach_reply_port ();
      err = __proc_reauthenticate (proc, ref, MACH_MSG_TYPE_MAKE_SEND);
      if (!err)
	err = __auth_user_authenticate (auth,
					ref, MACH_MSG_TYPE_MAKE_SEND,
					&newproc);
      __mach_port_destroy (__mach_task_self (), ref);
      if (err)
        goto out;
      if (newproc == MACH_PORT_NULL)
        {
          /* Old versions of the proc server did not recreate the process
             port when reauthenticating, and passed MACH_PORT_NULL through
             the auth server.  That must be what we're dealing with.  Just
             keep the existing proc port in this case.  */
        }
      else
        {
          err = __proc_reauthenticate_complete (newproc);
          if (err)
            {
              __mach_port_deallocate (__mach_task_self (), newproc);
              goto out;
            }
          else
	    {
	      __mach_port_deallocate (__mach_task_self (), proc);
	      proc = newproc;
	    }
        }

      if (!err)
	err = reauthenticate (INIT_PORT_CRDIR, &rcrdir);
      if (!err)
	err = reauthenticate (INIT_PORT_CWDIR, &rcwdir);

      /* We must reauthenticate all the fds except those that came from
	 `spawn_do_open' file actions, which were opened using the child's
	 auth port to begin with.  */
      for (i = 0; !err && i < dtablesize; ++i)
	err = reauthenticate_fd (i);
    }
  if (err)
    goto out;

  /* Now we are ready to open the executable file using the child's ports.
     We do this after performing all the file actions so the order of
     events is the same as for a fork, exec sequence.  This affects things
     like the meaning of a /dev/fd file name, as well as which error
     conditions are diagnosed first and what side effects (file creation,
     etc) can be observed before what errors.  */

  if ((xflags & SPAWN_XFLAGS_USE_PATH) == 0 || strchr (file, '/') != NULL)
    /* The FILE parameter is actually a path.  */
    err = child_lookup (relpath = file, O_EXEC, 0, &execfile);
  else
    {
      /* We have to search for FILE on the path.  */
      path = getenv ("PATH");
      if (path == NULL)
	{
	  /* There is no `PATH' in the environment.
	     The default search path is the current directory
	     followed by the path `confstr' returns for `_CS_PATH'.  */
	  len = __confstr (_CS_PATH, (char *) NULL, 0);
	  path = (char *) __alloca (1 + len);
	  path[0] = ':';
	  (void) __confstr (_CS_PATH, path + 1, len);
	}

      len = strlen (file) + 1;
      pathlen = strlen (path);
      name = __alloca (pathlen + len + 1);
      /* Copy the file name at the top.  */
      name = (char *) memcpy (name + pathlen + 1, file, len);
      /* And add the slash.  */
      *--name = '/';

      p = path;
      do
	{
	  char *startp;

	  path = p;
	  p = __strchrnul (path, ':');

	  if (p == path)
	    /* Two adjacent colons, or a colon at the beginning or the end
	       of `PATH' means to search the current directory.  */
	    startp = name + 1;
	  else
	    startp = (char *) memcpy (name - (p - path), path, p - path);

	  /* Try to open this file name.  */
	  err = child_lookup (startp, O_EXEC, 0, &execfile);
	  switch (err)
	    {
	    case EACCES:
	    case ENOENT:
	    case ESTALE:
	    case ENOTDIR:
	      /* Those errors indicate the file is missing or not executable
		 by us, in which case we want to just try the next path
		 directory.  */
	      continue;

	    case 0:		/* Success! */
	    default:
	      /* Some other error means we found an executable file, but
		 something went wrong executing it; return the error to our
		 caller.  */
	      break;
	    }

	  // We only get here when we are done looking for the file.
	  relpath = startp;
	  break;
	}
      while (*p++ != '\0');
    }
  if (err)
    goto out;

  if (relpath[0] == '/')
    {
      /* Already an absolute path */
      abspath = relpath;
    }
  else
    {
      /* Relative path */
      char *cwd = __getcwd (NULL, 0);
      if (cwd == NULL)
	{
	  err = errno;
	  goto out;
	}

      res = __asprintf (&concat_name, "%s/%s", cwd, relpath);
      free (cwd);
      if (res == -1)
	{
	  err = errno;
	  goto out;
	}

      abspath = concat_name;
    }

  /* Almost there!  */
  {
    mach_port_t ports[_hurd_nports];
    struct hurd_userlink ulink_ports[_hurd_nports];
    char *args = NULL, *env = NULL;
    size_t argslen = 0, envlen = 0;


    /* Now we are out of things that can fail before the file_exec RPC,
       for which everything else must be prepared.  The only thing left
       to do is packing up the argument and environment strings,
       and the array of init ports.  */

    if (argv != NULL)
      err = __argz_create (argv, &args, &argslen);
    if (!err && envp != NULL)
      err = __argz_create (envp, &env, &envlen);

    /* Load up the ports to give to the new program.
       Note the loop/switch below must parallel exactly to release refs.  */
    for (i = 0; i < _hurd_nports; ++i)
      {
	switch (i)
	  {
	  case INIT_PORT_AUTH:
	    ports[i] = auth;
	    continue;
	  case INIT_PORT_PROC:
	    ports[i] = proc;
	    continue;
	  case INIT_PORT_CRDIR:
	    if (flags & POSIX_SPAWN_RESETIDS)
	      {
		ports[i] = rcrdir;
		continue;
	      }
	    break;
	  case INIT_PORT_CWDIR:
	    if (flags & POSIX_SPAWN_RESETIDS)
	      {
		ports[i] = rcwdir;
		continue;
	      }
	    if (ccwdir != MACH_PORT_NULL)
	      {
		ports[i] = ccwdir;
		continue;
	      }
	    break;
	  }
	ports[i] = _hurd_port_get (&_hurd_ports[i], &ulink_ports[i]);
      }

    /* Finally, try executing the file we opened.  */
    if (!err)
      err = exec (execfile);
    __mach_port_deallocate (__mach_task_self (), execfile);

    if ((err == ENOEXEC) && (xflags & SPAWN_XFLAGS_TRY_SHELL) != 0)
      {
	/* The file is accessible but it is not an executable file.
	   Invoke the shell to interpret it as a script.  */
	err = 0;
	if (!argslen)
	  err = __argz_insert (&args, &argslen, args, relpath);
	if (!err)
	  err = __argz_insert (&args, &argslen, args, _PATH_BSHELL);
	if (!err)
	  err = child_lookup (_PATH_BSHELL, O_EXEC, 0, &execfile);
	if (!err)
	  {
	    err = exec (execfile);
	    __mach_port_deallocate (__mach_task_self (), execfile);
	  }
      }

    /* Release the references just packed up in PORTS.
       This switch must always parallel the one above that fills PORTS.  */
    for (i = 0; i < _hurd_nports; ++i)
      {
	switch (i)
	  {
	  case INIT_PORT_AUTH:
	  case INIT_PORT_PROC:
	    continue;
	  case INIT_PORT_CRDIR:
	    if (flags & POSIX_SPAWN_RESETIDS)
	      continue;
	    break;
	  case INIT_PORT_CWDIR:
	    if (flags & POSIX_SPAWN_RESETIDS)
	      continue;
	    if (ccwdir != MACH_PORT_NULL)
	      continue;
	    break;
	  }
	_hurd_port_free (&_hurd_ports[i], &ulink_ports[i], ports[i]);
      }

    free (args);
    free (env);
  }

  /* Joist: the child's memory is built and its ports are in it.  Its
     thread and scheduling context made; procstub told that it has called
     exec; then it is kept (mm's: nobody's to cancel any more) and its
     context bound: it runs.  */
  if (!err)
    err = __joist_newtask_thread (&nt);
  if (!err)
    {
      (void) __proc_mark_exec (proc);
      err = __joist_newtask_start (&nt);
    }

  /* We did it!  We have a child!  */
  if (!err && pid != NULL)
    *pid = new_pid;

 out:
  /* Clean up all the references we are now holding.  */

  /* Joist: on a failure the new task is cancelled here (mm destroys it,
     and its builder is dead: what a late execstub still does changes
     nothing); kept, it is the child's own.  */
  __joist_newtask_end (&nt);
  if (task != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), task);
  if (auth != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), auth);
  if (proc != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), proc);
  if (err && known && new_pid > 0)
    {
      /* Its zombie (its process port's last sender gone, with the task
	 and with PROC above) waited for, as in _Fork.  */
      int status, sigcode;
      rusage_t rusage;
      pid_t got;
      (void) __USEPORT (PROC, __proc_wait (port, new_pid, 0, &status,
					   &sigcode, &rusage, &got));
    }
  if (ccwdir != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), ccwdir);
  if (rcrdir != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), rcrdir);
  if (rcwdir != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), rcwdir);

  if (ulink_dtable)
    /* Release references to the file descriptor ports.  */
    for (i = 0; i < dtablesize; ++i)
      if (dtable[i] != MACH_PORT_NULL)
	{
	  if (dtable_cells[i] == NULL)
	    __mach_port_deallocate (__mach_task_self (), dtable[i]);
	  else
	    _hurd_port_free (dtable_cells[i], &ulink_dtable[i], dtable[i]);
	}

  free (concat_name);

  if (err)
    /* This hack canonicalizes the error code that we return.  */
    err = (__hurd_fail (err), errno);

  return err;
#undef reauthenticate
#undef reauthenticate_fd
#undef child_lookup
#undef child_chdir
#undef child_fchdir
#undef do_close
#undef do_closefrom
#undef exec
}
