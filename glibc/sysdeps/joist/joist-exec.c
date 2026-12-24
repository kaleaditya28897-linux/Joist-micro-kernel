/* A new task made, filled and started: execve and posix_spawn on Joist
   (Phase 7 step 7, the design's items 1, 6 and 7).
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


/* joist-exec.h says what this is.  */

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/fs.h>
#include "joist-exec.h"
#include "joist-ports.h"
#include "joist_mig.h"
#include "joist-names.h"
#include "joist-sys.h"
#include "joist-thread.h"
#include "joist-state.h"

#define JOIST_SYS_RECV_SLOTS	16
#define JOIST_SYS_CAP_GIVE	25
#define JOIST_SYS_THREAD_SPAWN	32
#define JOIST_SYS_SC_CREATE	50
#define JOIST_SYS_SC_BIND	51
#define JOIST_SLOT_NONE16	0xffffu
#define JOIST_E_RIGHTS		4
#define JOIST_E_EMPTY		2
/* mm's requests (Joist's servers/mm/mm_proto.h).  */
#define JOIST_MM_CLONE_DONE	0x10008u
#define JOIST_MM_TASK_NEW	0x1000eu
#define JOIST_MM_CLONE_KEEP	0u
#define JOIST_MM_CLONE_CANCEL	1u

_Static_assert (sizeof (struct joist_regs)
		== sizeof (((struct joist_newtask *) 0)->regs),
		"the record's room for the registers");

void (*__joist_exec_test_hook) (int stage);

/* _Fork.c's.  */
static uint32_t
pin (void)
{
  uint32_t name = 0;
  struct jn_table *t = __joist_ports_lock ();
  if (__jn_pinned (t, &name) != JN_OK)
    name = 0;
  __joist_ports_unlock ();
  return name;
}

static void
unpin (uint32_t name)
{
  if (name == 0)
    return;
  (void) __joist_sys (JOIST_SYS_CAP_DELETE, name, 0, 0, 0, NULL);
  struct jn_table *t = __joist_ports_lock ();
  __jn_unpin (t, name);
  __joist_ports_unlock ();
}

static int
mm_call (uint64_t msg[4])
{
  if (__joist_call (JOIST_MM_SLOT, msg, JOIST_FOREVER) != JOIST_OK)
    return -1;
  return msg[0] > INT32_MAX ? -1 : (int) msg[0];
}

error_t
__joist_newtask (struct joist_newtask *nt)
{
  memset (nt, 0, sizeof *nt);
  nt->leaves = 1;
  nt->next = JOIST_FIXED_NAMES;
  nt->n_task = pin ();
  nt->n_thr = pin ();
  nt->n_sc = pin ();
  if (!(nt->n_task && nt->n_thr && nt->n_sc))
    return ENOMEM;

  /* Where the builder arrives: a landing slot, a send right's name when
     it has (the task's capability is no port: a pinned name).  */
  uint32_t land;
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_landing (t, &land);
  __joist_ports_unlock ();
  if (r != JN_OK)
    return ENOMEM;

  (void) __joist_sys (JOIST_SYS_RECV_SLOTS, nt->n_task, land, 2, 0, NULL);
  uint64_t msg[4] = { JOIST_MM_TASK_NEW, 0, 0, 0 };
  int e = mm_call (msg);
  (void) __joist_sys (JOIST_SYS_RECV_SLOTS, JOIST_SLOT_NONE16,
		      JOIST_SLOT_NONE16, 0, 0, NULL);

  uint32_t type = 0, rights = 0;
  uint64_t badge, ident;
  int got_task = e == 0
    && __joist_names_read (nt->n_task, &type, &rights, &badge, &ident) == 0
    && type == JN_CAP_TASK;
  int got_builder = e == 0
    && __joist_names_read (land, &type, &rights, &badge, &ident) == 0
    && type == JN_CAP_ENDPOINT;
  t = __joist_ports_lock ();
  if (got_builder)
    nt->builder = __jn_arrived (t, land);
  else
    __jn_unland (t, land);
  __joist_ports_unlock ();
  if (e == 0)
    {
      /* mm has N, whatever arrived of it: cancelled by its id.  */
      nt->made = 1;
      nt->id = msg[1];
    }
  if (!got_task || !got_builder || nt->builder == MACH_PORT_NULL)
    /* mm out of tasks or of pages for one (the tree's limit), or a
       capability lost on its way.  */
    return EAGAIN;
  return 0;
}

/* The caller's port NAME given to N: *SLOT its slot there, the same for
   the same name; 0 for a name that is none, that names nothing now, or
   that the caller may not pass on (no GRANT).  */
static error_t
give (struct joist_newtask *nt, mach_port_t name, uint32_t *slot)
{
  *slot = 0;
  if (!MACH_PORT_VALID (name))
    return 0;
  for (uint32_t i = 0; i < nt->ngiven; i++)
    if (nt->given[i].name == name)
      {
	*slot = nt->given[i].slot;
	return 0;
      }

  uint32_t src = 0, dst = 0;
  int temp = 0;
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_send_prepare (t, name, JN_COPY_SEND, &src, &temp);
  __joist_ports_unlock ();
  error_t err = 0;
  if (r == JN_OK)
    {
      dst = nt->next;
      if (dst >= JN_NAMES)
	err = EMFILE;
      uint32_t leaf = dst / JN_LEAF;
      if (!err && !(nt->leaves >> leaf & 1))
	{
	  /* N's quota pays for its leaf (0036).  */
	  if (__joist_sys (JOIST_SYS_CSPACE_GROW, leaf, nt->n_task + 1, 0, 0,
			   NULL) != JOIST_OK)
	    err = ENOMEM;
	  else
	    nt->leaves |= 1ull << leaf;
	}
      if (!err)
	{
	  uint64_t e = __joist_sys (JOIST_SYS_CAP_GIVE, nt->n_task, src, dst,
				    JOIST_R_SEND | JOIST_R_GRANT, NULL);
	  if (e == JOIST_E_RIGHTS || e == JOIST_E_EMPTY)
	    /* Not the caller's to pass on; or a name with nothing under it
	       (a fork's child has its parent's bootstrap name and no
	       capability there: fork gives none).  */
	    dst = 0;
	  else if (e != JOIST_OK)
	    err = EAGAIN;	/* (N is gone: killed) */
	  else
	    nt->next++;
	}
      t = __joist_ports_lock ();
      __jn_send_done (t, name, JN_COPY_SEND, src, temp, 0);
      __joist_ports_unlock ();
    }
  if (err)
    return err;
  nt->given[nt->ngiven].name = name;
  nt->given[nt->ngiven].slot = dst;
  nt->ngiven++;
  *slot = dst;
  return 0;
}

error_t
__joist_exec_into (struct joist_newtask *nt, file_t file, int flags,
		   const char *path, const char *abspath,
		   const char *args, size_t argslen,
		   const char *env, size_t envlen,
		   const mach_port_t *dtable, unsigned int dtablesize,
		   const mach_port_t *ports, unsigned int nports,
		   const int *ints, unsigned int nints)
{
  error_t err = 0;
  if (dtablesize + nports < dtablesize || dtablesize + nports > JN_NAMES)
    return EMFILE;
  /* Every array before the first port is given: nothing is allocated
     between (execve's caller holds the signal thread).  */
  uint32_t *slots = malloc ((dtablesize + nports + 1) * sizeof (uint32_t));
  /* (Called again for the same task, posix_spawnp's second try with the
     shell: what was given stays given, under the same slots.)  */
  struct joist_newtask_port *g
    = realloc (nt->given, ((size_t) nt->ngiven + dtablesize + nports + 1)
			  * sizeof (struct joist_newtask_port));
  if (g != NULL)
    {
      nt->given = g;
      nt->maxgiven = nt->ngiven + dtablesize + nports;
    }
  if (slots == NULL || g == NULL)
    {
      free (slots);
      return ENOMEM;
    }
  uint32_t *dslots = slots, *pslots = slots + dtablesize;
  /* The init ports first: the lowest slots, whatever the descriptors.  */
  for (unsigned int i = 0; i < nports && !err; i++)
    err = give (nt, ports[i], &pslots[i]);
  for (unsigned int i = 0; i < dtablesize && !err; i++)
    err = give (nt, dtable[i], &dslots[i]);

  if (!err)
    {
      /* Not interrupted (the Hurd's hurdexec.c and spawni.c block every
	 signal here too): the caller that gives up cancels N.  */
      sigset_t old, new;
      __sigfillset (&new);
      __sigprocmask (SIG_SETMASK, &new, &old);
      err = __file_exec_paths (file, nt->builder, flags,
			       path ? path : "", abspath ? abspath : "",
			       args, argslen, env, envlen,
			       (mach_port_t *) dslots,
			       MACH_MSG_TYPE_COPY_SEND, dtablesize,
			       (mach_port_t *) pslots,
			       MACH_MSG_TYPE_COPY_SEND, nports,
			       (int *) ints, nints, NULL, 0, NULL, 0);
      __sigprocmask (SIG_SETMASK, &old, NULL);
    }
  free (slots);
  return err;
}

error_t
__joist_newtask_thread (struct joist_newtask *nt)
{
  struct joist_regs j;
  /* The thread where it can't go on (address 0) until its registers
     are set: __joist_newtask_start.  */
  if (__joist_sys (JOIST_SYS_THREAD_SPAWN, nt->n_task, nt->n_thr, 0, 0, NULL)
      != JOIST_OK
      || joist_regs_read (nt->n_thr, &j) != KERN_SUCCESS
      || __joist_sys (JOIST_SYS_SC_CREATE, nt->n_sc, JOIST_THREAD_PRIO,
		      JOIST_THREAD_PERIOD, JOIST_THREAD_PERIOD, NULL)
	 != JOIST_OK
      /* Its own task, its thread, its context.  */
      || __joist_sys (JOIST_SYS_CAP_GIVE, nt->n_task, nt->n_task,
		      JOIST_SLOT_TASK, JOIST_R_ALL, NULL) != JOIST_OK
      || __joist_sys (JOIST_SYS_CAP_GIVE, nt->n_task, nt->n_thr,
		      JOIST_SLOT_THREAD, JOIST_R_ALL, NULL) != JOIST_OK
      || __joist_sys (JOIST_SYS_CAP_GIVE, nt->n_task, nt->n_sc, JOIST_SLOT_SC,
		      JOIST_R_ALL, NULL) != JOIST_OK)
    return EAGAIN;
  memcpy (nt->regs, &j, sizeof j);
  nt->thread = 1;
  return 0;
}

mach_port_t
__joist_newtask_proof (struct joist_newtask *nt)
{
  uint32_t land;
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_landing (t, &land);
  __joist_ports_unlock ();
  if (r != JN_OK)
    return MACH_PORT_NULL;
  int ok = __joist_sys (JOIST_SYS_CAP_DERIVE, nt->n_task, land, JOIST_R_GRANT,
			0, NULL) == JOIST_OK;
  t = __joist_ports_lock ();
  mach_port_t name = MACH_PORT_NULL;
  if (ok)
    name = __jn_arrived (t, land);
  else
    __jn_unland (t, land);
  __joist_ports_unlock ();
  return name;
}

error_t
__joist_newtask_start (struct joist_newtask *nt)
{
  if (!nt->made || !nt->thread || nt->kept)
    return EAGAIN;
  uint64_t msg[4] = { JOIST_MM_CLONE_DONE, nt->id, JOIST_MM_CLONE_KEEP, 0 };
  if (mm_call (msg) != 0)
    return EAGAIN;
  nt->kept = 1;
  struct joist_regs j;
  memcpy (&j, nt->regs, sizeof j);
  j.pc = msg[1];
  j.sp = msg[2];
  /* (Refused only if N is gone already: killed.)  */
  if (__joist_sys (JOIST_SYS_THREAD_WRITE_REGS, nt->n_thr, (uintptr_t) &j, 0,
		   0, NULL) != JOIST_OK
      || __joist_sys (JOIST_SYS_SC_BIND, nt->n_sc, nt->n_thr, 0, 0, NULL)
	 != JOIST_OK)
    return EAGAIN;
  return 0;
}

void
__joist_newtask_end (struct joist_newtask *nt)
{
  if (nt->made && !nt->kept)
    {
      uint64_t msg[4] = { JOIST_MM_CLONE_DONE, nt->id, JOIST_MM_CLONE_CANCEL,
			  0 };
      (void) mm_call (msg);
    }
  nt->made = 0;
  if (nt->builder != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), nt->builder);
  nt->builder = MACH_PORT_NULL;
  unpin (nt->n_thr);
  unpin (nt->n_sc);
  unpin (nt->n_task);
  nt->n_thr = nt->n_sc = nt->n_task = 0;
  free (nt->given);
  nt->given = NULL;
}

/* execve's (hurdexec.c): the process goes on in another task from here.
   Told to the starter, if the program has one, since a starter watches
   the task it made: its end is then not the program's (the new program
   reports its exit as any other).  Joist's own message, JOIST_BOOT_EXEC,
   no body.  Phase 8's proc makes it unneeded.  */
void
__joist_report_exec (void)
{
  if (__joist_bootstrap == MACH_PORT_NULL)
    return;
  uint64_t buf[JOIST_MIG_BUF_WORDS];
  struct joist_mig_msg m;
  m.r[0] = JOIST_BOOT_EXEC;
  m.r[1] = m.r[2] = m.r[3] = 0;
  m.ncaps = 0;
  m.cap[0] = m.cap[1] = 0;
  m.disp[0] = m.disp[1] = 0;
  m.len = 0;
  m.buf = buf;
  m.badge = 0;
  (void) __joist_mig_call (__joist_bootstrap, &m);
}
