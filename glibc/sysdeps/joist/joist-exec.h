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


/* docs/phase7-plan.md, "Step 7: the design of exec and posix_spawn", item
   1: the caller fills the new task; the servers never see its ports.  mm
   makes an empty task N, pending, with a builder (MM_REQ_TASK_NEW); the
   caller puts the new program's capabilities straight into N's slots
   (cap_give; the leaves N needs added with cspace_grow, 0036), and
   file_exec_paths asks only for N's memory to be built: its two port
   arrays travel as numbers, N's slots.  The caller makes N's thread and
   its scheduling context, and when the memory is built keeps N
   (MM_REQ_CLONE_DONE), sets the thread's registers and binds the
   context: the program runs.  Until then N is pending: cancelled by the
   caller, or destroyed by mm if the caller ends first.

   N's slots: 1 its task, 2 its thread, 8 mm's (mm gives it), 15 its
   first thread's scheduling context; every port of the descriptor table
   and of the init ports from 16 on, each distinct port once (a
   descriptor opened twice names the same slot twice: joist-names.h's
   __jn_inherit counts them in the new program).  A port the caller may
   not pass on (no GRANT: what its starter gave it for itself alone, as
   the root's console and bootstrap port) is null in the new program, as
   it is in a fork's child.  */

#ifndef _JOIST_EXEC_H
#define _JOIST_EXEC_H 1

#include <stdint.h>
#include <mach.h>
#include <hurd.h>

/* An exec'd program's first thread's scheduling context: a slot start-up
   fixes, never deleted (the thread runs on it).  */
#define JOIST_SLOT_SC 15u

struct joist_newtask_port
{
  mach_port_t name;		/* the caller's name */
  uint32_t slot;		/* N's slot (0: not passed on) */
};

struct joist_newtask
{
  uint64_t id;			/* mm's id of N */
  uint32_t n_task, n_thr, n_sc;	/* the caller's (pinned) names for N's
				   task, thread and context */
  mach_port_t builder;		/* N's builder (a send right) */
  int made;			/* mm has N, pending */
  int kept;			/* N is kept: it is nobody's to cancel */
  int thread;			/* its thread and context are made */
  uint64_t leaves;		/* bit i: N's space has leaf i */
  uint32_t next;		/* N's next free slot */
  uint64_t regs[20];		/* its thread's registers (struct
				   joist_regs), read when it was made */
  struct joist_newtask_port *given;
  uint32_t ngiven, maxgiven;
};

/* NT made: an empty task, pending.  0; EAGAIN (mm has no task or no
   memory for one: the tree is at its limit), ENOMEM.  After any result
   __joist_newtask_end must be called.  */
extern error_t __joist_newtask (struct joist_newtask *nt) attribute_hidden;

/* N's memory built from FILE by file_exec_paths (the Hurd's arguments;
   DTABLE and PORTS the caller's names, given to N here).  0, or the
   error (the file system's, execstub's; EMFILE: more ports than N's
   space holds; ENOMEM).  */
extern error_t __joist_exec_into (struct joist_newtask *nt, file_t file,
				  int flags, const char *path,
				  const char *abspath,
				  const char *args, size_t argslen,
				  const char *env, size_t envlen,
				  const mach_port_t *dtable,
				  unsigned int dtablesize,
				  const mach_port_t *ports,
				  unsigned int nports,
				  const int *ints, unsigned int nints)
  attribute_hidden;

/* N's thread and scheduling context made and given to it; the context
   is not bound, so the thread can't run.  0, or EAGAIN.  */
extern error_t __joist_newtask_thread (struct joist_newtask *nt)
  attribute_hidden;

/* A name for a capability to N that is only proof of it (GRANT alone:
   what procstub takes), a send right of the caller's; or
   MACH_PORT_NULL.  */
extern mach_port_t __joist_newtask_proof (struct joist_newtask *nt)
  attribute_hidden;

/* N kept and its thread started at the entry and stack its builder
   gave: only kernel calls and one call to mm on registers (no lock of
   libc's: execve calls it with every other thread stopped).  0; EAGAIN
   (N is not kept: mm refused, and nothing changed; or it is kept and
   could not be started, which only N's own end does).  */
extern error_t __joist_newtask_start (struct joist_newtask *nt)
  attribute_hidden;

/* The caller is done with NT: N cancelled if it is not kept (mm destroys
   it, and its builder is dead), the caller's names for its objects
   given back.  */
extern void __joist_newtask_end (struct joist_newtask *nt) attribute_hidden;

/* The tests' (user/glibctest/exec.c): if set, called by execve with the
   stage it is at: 1 just before proc_reassign (the caller still whole),
   2 just after the point of no return, the other threads stopped, N
   still pending.  Static programs alone.  */
extern void (*__joist_exec_test_hook) (int stage);

/* hurdsig.c: the signal thread held where it serves nothing (it has no
   request, or holds one it has not begun), and let go.  While it is
   held a signal sent to the process waits in its sender's Call, and
   every thread's poll returns at once (joist-intr.c).  */
extern void __joist_sig_park (void) attribute_hidden;
extern void __joist_sig_unpark (void) attribute_hidden;
extern void __joist_sig_park_point (void) attribute_hidden;
extern int __joist_sig_parked attribute_hidden;
extern int __joist_sig_poll_skipped attribute_hidden;

#endif
