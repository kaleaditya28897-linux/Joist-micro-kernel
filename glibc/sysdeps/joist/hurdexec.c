/* execve on Joist (Phase 7 step 7, the design's item 6).
   Copyright (C) 2026 Aditya Kale.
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


/* Joist's copy of the Hurd's hurd/hurdexec.c.  Kept: its preparation (the
   arguments and the environment packed, the init ports, the ints with the
   signal mask, the pending and the ignored signals, the descriptor table
   without its FD_CLOEXEC entries), inside a Hurd critical section, and
   what it gives back when the exec fails.  Joist's (docs/phase7-plan.md,
   "Step 7: the design of exec and posix_spawn", items 1 and 6): the Hurd
   has its exec server empty the caller's own task and fill it again; on
   Joist nothing empties a task, so the new program is built in a new
   task N, which then takes the caller's place as the process's task
   (0034: a process is its process port).  In order:

   1. The preparation.  The signal thread is held first (hurdsig.c's
      __joist_sig_park), so the signals pending when the ints are packed
      are all the old program ever takes: a later one waits for the new
      program.
   2. N made by mm, pending (MM_REQ_TASK_NEW); each distinct port given
      to N once (joist-exec.c).
   3. file_exec_paths: N's memory built.
   4. N's thread and scheduling context made, the context not bound.
   5. proc_reassign with proof of N: procstub makes N the process's
      task.  THE POINT OF NO RETURN.  Until it, nothing of the caller
      has changed: every failure cancels N and is execve's error.  Past
      it nothing fails but by N's or mm's end, and then the process
      ends, as SIGKILL ends it: the task destroys itself, and procstub
      sees the process port's last sender go.
   6. Every other thread suspended, the signal thread and the fault
      thread first; N kept (MM_REQ_CLONE_DONE), its registers set, its
      context bound; the old task destroyed by itself.  From the first
      suspend to the end this thread makes kernel calls and one call to
      mm on registers, and takes no lock: a stopped thread may hold any.
      A thread that is ending (past htl's table: pt-thread-terminate.c)
      isn't stopped: all it still does is give back its own stack and
      delete its own capability.

   If the old task is killed between 5 and 6, N is still pending: mm
   destroys it, and the parent sees the process end.

   Not here, of the Hurd's: another task than the caller's (posix_spawn
   fills its own new task: spawni.c); the ports the exec server
   deallocates in the caller (the old task goes whole); the
   reauthentication for the saved IDs (one user, no auth server, until
   Phase 8); EXEC_SIGTRAP (no tracing).  */

#include <unistd.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <hurd.h>
#include <hurd/fd.h>
#include <hurd/signal.h>
#include <hurd/id.h>
#include <assert.h>
#include <argz.h>
#include <tls.h>
#include <ldsodefs.h>
#include <lock-intern.h>
#include <htl/pt-internal.h>
#include "joist-exec.h"
#include "joist-ports.h"
#include "joist-sys.h"
#include "joist-thread.h"
#include "joist-stack.h"

#define JOIST_SYS_TASK_DESTROY	31
#define JOIST_SYS_THREAD_SUSPEND 34

extern thread_t __joist_sig_fault_thread;

/* One exec at a time in a task: the second caller waits, and is stopped
   there when the first succeeds.  */
static struct mutex exec_lock;

/* How many turns execve waits for htl's table's lock before it gives up
   (EAGAIN): its holder may be a thread that waits for the signal thread
   held here.  */
#define EXEC_TABLE_TRIES 2000u

/* The process ends here, as a task destroyed from outside does.  */
static void __attribute__ ((noreturn))
exec_end (void)
{
  for (;;)
    (void) __joist_sys (JOIST_SYS_TASK_DESTROY, JOIST_SLOT_TASK, 0, 0, 0,
			NULL);
}

/* Past the point of no return (the caller holds htl's table's lock):
   step 6.  */
static void __attribute__ ((noreturn))
exec_commit (struct joist_newtask *nt)
{
  thread_t me = __joist_thread_self ()->self;
  thread_t first[2] = { _hurd_msgport_thread, __joist_sig_fault_thread };
  for (int i = 0; i < 2; i++)
    if (MACH_PORT_VALID (first[i]) && first[i] != me)
      (void) __joist_sys (JOIST_SYS_THREAD_SUSPEND, first[i], 0, 0, 0, NULL);
  for (int i = 0; i < GL (dl_pthread_num_threads); i++)
    {
      struct __pthread *t = GL (dl_pthread_threads)[i];
      thread_t kt = t != NULL
		    ? __atomic_load_n (&t->kernel_thread, __ATOMIC_ACQUIRE)
		    : MACH_PORT_NULL;
      if (MACH_PORT_VALID (kt) && kt != me)
	(void) __joist_sys (JOIST_SYS_THREAD_SUSPEND, kt, 0, 0, 0, NULL);
    }
  if (__joist_exec_test_hook != NULL)
    __joist_exec_test_hook (2);
  /* N kept and started; if it can't be (mm's or N's end), it is
     cancelled where it is still pending.  Either way this task ends.  */
  if (__joist_newtask_start (nt) != 0 && !nt->kept)
    {
      nt->thread = 0;
      uint64_t msg[4] = { 0x10008u /* MM_REQ_CLONE_DONE */, nt->id,
			  1 /* cancel */, 0 };
      (void) __joist_call (JOIST_MM_SLOT, msg, JOIST_FOREVER);
    }
  exec_end ();
}

/* Overlay TASK, executing FILE with arguments ARGV and environment ENVP.
   Deprecated: use _hurd_exec_paths instead.  */
error_t
_hurd_exec (task_t task, file_t file,
	    char *const argv[], char *const envp[])
{
  return _hurd_exec_paths (task, file, NULL, NULL, argv, envp);
}

link_warning (_hurd_exec,
	      "_hurd_exec is deprecated, use _hurd_exec_paths instead");

/* Overlay TASK, executing FILE with arguments ARGV and environment ENVP.
   ARGV and ENVP are terminated by NULL pointers.  PATH is the relative path to
   FILE and ABSPATH is the absolute path to FILE.  */
error_t
_hurd_exec_paths (task_t task, file_t file,
		   const char *path, const char *abspath,
		   char *const argv[], char *const envp[])
{
  error_t err;
  char *args, *env;
  size_t argslen, envlen;
  int ints[INIT_INT_MAX];
  file_t *dtable;
  unsigned int dtablesize, i;
  struct hurd_port **dtable_cells;
  struct hurd_userlink *ulink_dtable;
  struct hurd_sigstate *ss;

  /* Joist: the caller's own task only.  */
  if (task != __mach_task_self ())
    return EOPNOTSUPP;
  /* No proc server (a program run without a process port): there is no
     process to move to a new task, as there is no fork (ENOSYS).  */
  if (_hurd_ports == NULL
      || _hurd_ports[INIT_PORT_PROC].port == MACH_PORT_NULL)
    return ENOSYS;

  mach_port_t ports[_hurd_nports];
  struct hurd_userlink ulink_ports[_hurd_nports];
#define free_port(i) \
  _hurd_port_free (&_hurd_ports[i], &ulink_ports[i], ports[i])

  /* XXX needs to be hurdmalloc XXX */
  if (argv == NULL)
    args = NULL, argslen = 0;
  else if (err = __argz_create (argv, &args, &argslen))
    return err;
  if (envp == NULL)
    env = NULL, envlen = 0;
  else if (err = __argz_create (envp, &env, &envlen))
    goto outargs;

  __mutex_lock (&exec_lock);

  /* Load up the ports to give to the new program.  */
  for (i = 0; i < _hurd_nports; ++i)
    ports[i] = _hurd_port_get (&_hurd_ports[i], &ulink_ports[i]);

  /* Load up the ints to give the new program.  */
  for (i = 0; i < INIT_INT_MAX; ++i)
    switch (i)
      {
      case INIT_UMASK:
	ints[i] = _hurd_umask;
	break;

      case INIT_SIGMASK:
      case INIT_SIGIGN:
      case INIT_SIGPENDING:
	/* We will set these all below.  */
	break;

      case INIT_TRACEMASK:
	ints[i] = _hurdsig_traced;
	break;

      default:
	ints[i] = 0;
      }

  ss = _hurd_self_sigstate ();

retry:
  assert (! __spin_lock_locked (&ss->critical_section_lock));
  __spin_lock (&ss->critical_section_lock);

  /* Joist: no signal is taken from here on (above); the thread holds no
     lock the signal thread could be waiting for.  */
  __joist_sig_park ();

  _hurd_sigstate_lock (ss);
  struct sigaction *actions = _hurd_sigstate_actions (ss);
  ints[INIT_SIGMASK] = ss->blocked;
  ints[INIT_SIGPENDING] = _hurd_sigstate_pending (ss);
  ints[INIT_SIGIGN] = 0;
  for (i = 1; i < NSIG; ++i)
    if (actions[i].sa_handler == SIG_IGN)
      ints[INIT_SIGIGN] |= __sigmask (i);
  _hurd_sigstate_unlock (ss);

  /* Pack up the descriptor table to give the new program.  */
  __mutex_lock (&_hurd_dtable_lock);

  dtablesize = _hurd_dtable ? _hurd_dtablesize : _hurd_init_dtablesize;

  if (_hurd_dtable != NULL)
    {
      dtable = __alloca (dtablesize * sizeof (dtable[0]));
      ulink_dtable = __alloca (dtablesize * sizeof (ulink_dtable[0]));
      dtable_cells = __alloca (dtablesize * sizeof (dtable_cells[0]));
      for (i = 0; i < dtablesize; ++i)
	{
	  struct hurd_fd *const d = _hurd_dtable[i];
	  if (d == NULL)
	    {
	      dtable[i] = MACH_PORT_NULL;
	      continue;
	    }
	  __spin_lock (&d->port.lock);
	  if (d->flags & FD_CLOEXEC)
	    {
	      /* This descriptor is marked to be closed on exec.
		 So don't pass it to the new program.  */
	      dtable[i] = MACH_PORT_NULL;
	      __spin_unlock (&d->port.lock);
	    }
	  else
	    {
	      dtable[i] = _hurd_port_locked_get (&d->port, &ulink_dtable[i]);
	      dtable_cells[i] = &d->port;
	    }
	}
    }
  else
    {
      dtable = _hurd_init_dtable;
      ulink_dtable = NULL;
      dtable_cells = NULL;
    }

  /* Prune trailing null ports from the descriptor table.  */
  while (dtablesize > 0 && dtable[dtablesize - 1] == MACH_PORT_NULL)
    --dtablesize;

  /* The information is all set up now.  Try to exec the file.  */
  {
    struct joist_newtask nt;
    mach_port_t proof = MACH_PORT_NULL;

    err = __joist_newtask (&nt);
    if (!err)
      err = __joist_exec_into (&nt, file, 0, path, abspath,
			       args, argslen, env, envlen,
			       dtable, dtablesize, ports, _hurd_nports,
			       ints, INIT_INT_MAX);
    if (!err)
      err = __joist_newtask_thread (&nt);
    if (!err)
      {
	proof = __joist_newtask_proof (&nt);
	if (proof == MACH_PORT_NULL)
	  err = EAGAIN;
      }
    if (!err)
      {
	/* htl's table as it is from here on: no thread made or ended
	   while the others are stopped.  */
	unsigned int turns = 0;
	while (__libc_rwlock_tryrdlock (GL (dl_pthread_threads_lock)) != 0)
	  {
	    if (turns >= EXEC_TABLE_TRIES)
	      {
		err = EAGAIN;
		break;
	      }
	    __joist_wait_turn (&turns);
	  }
	if (!err)
	  {
	    if (__joist_exec_test_hook != NULL)
	      __joist_exec_test_hook (1);
	    err = __proc_reassign (ports[INIT_PORT_PROC], proof);
	    if (!err)
	      {
		/* The point of no return is behind.  (A parent's setpgid
		   is refused from now on: POSIX.)  */
		(void) __proc_mark_exec (ports[INIT_PORT_PROC]);
		/* (The starter, if there is one, watches the old task.)  */
		__joist_report_exec ();
		exec_commit (&nt);
	      }
	    __libc_rwlock_unlock (GL (dl_pthread_threads_lock));
	  }
      }

    /* The exec failed: N cancelled (its builder dead with it), and the
       caller as it was.  */
    if (proof != MACH_PORT_NULL)
      __mach_port_deallocate (__mach_task_self (), proof);
    __joist_newtask_end (&nt);
  }

  /* Release references to the file descriptor ports.  */
  if (ulink_dtable != NULL)
    {
      for (i = 0; i < dtablesize; ++i)
	if (dtable[i] != MACH_PORT_NULL)
	  _hurd_port_free (dtable_cells[i], &ulink_dtable[i], dtable[i]);
    }

  /* Release lock on the file descriptor table. */
  __mutex_unlock (&_hurd_dtable_lock);

  /* Safe to let signals happen now.  */
  __joist_sig_unpark ();
  _hurd_critical_section_unlock (ss);
  if (err == EINTR)
    /* Got a signal while inside an RPC of the critical section, retry again */
    goto retry;

  /* Release references to the standard ports.  */
  for (i = 0; i < _hurd_nports; ++i)
    free_port (i);

  __mutex_unlock (&exec_lock);

  free (env);
 outargs:
  free (args);
  return err;
#undef free_port
}
libc_hidden_def (_hurd_exec_paths)
