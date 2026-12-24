/* libc's port names on Joist: the table and its lock (Phase 5 step 7).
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

/* The task's one name table (joist-names.h), under one lock: the
   mach_port_* calls take it for the whole call, kernel calls included
   (none of them blocks).  Names below JOIST_FIXED_NAMES are the slots
   start-up fills (the design's item 8).  Only the task's own names are
   here: a call naming another task is refused with
   MACH_SEND_INVALID_DEST, as for a task port that names nothing (another
   task's names are Phase 7's, with fork).  */

#ifndef _JOIST_PORTS_H
#define _JOIST_PORTS_H 1

#include <stddef.h>
#include <mach.h>
#include "joist-names.h"

#define JOIST_FIXED_NAMES 16u

/* The table, locked (made on first use).  A program has one table: in
   ld.so if it is dynamic (ld.so runs first; libc.so and libmachuser use
   its table through these and the __jn_* calls, exported at
   GLIBC_PRIVATE: Versions), in libc.a if it is static.  */
extern struct jn_table *__joist_ports_lock (void);
extern void __joist_ports_unlock (void);
rtld_hidden_proto (__joist_ports_lock)
rtld_hidden_proto (__joist_ports_unlock)
rtld_hidden_proto (__jn_allocate)
rtld_hidden_proto (__jn_deallocate)
rtld_hidden_proto (__jn_destroy)
rtld_hidden_proto (__jn_get_refs)
rtld_hidden_proto (__jn_insert_right)
rtld_hidden_proto (__jn_mod_refs)
rtld_hidden_proto (__jn_move_member)
rtld_hidden_proto (__jn_reply_name)
rtld_hidden_proto (__jn_set_payload)
rtld_hidden_proto (__jn_type)
rtld_hidden_proto (__jn_send_prepare)
rtld_hidden_proto (__jn_send_done)
rtld_hidden_proto (__jn_landing)
rtld_hidden_proto (__jn_arrived)
rtld_hidden_proto (__jn_unland)
rtld_hidden_proto (__jn_pinned)
/* (Phase 7 step 5: the signal thread tells its ports apart by it.)  */
rtld_hidden_proto (__jn_badge)
rtld_hidden_proto (__jn_unpin)
/* (Phase 7 step 6: fork, _Fork.c in libc.)  */
rtld_hidden_proto (__jn_fork_plan)
rtld_hidden_proto (__jn_fork_child)
rtld_hidden_proto (__jn_fork_lost)
rtld_hidden_proto (__joist_names_read)
/* MIG's runtime (joist-mig.c, joist_mig.h): one in a program, as the
   table.  */
struct joist_mig_msg;
extern int __joist_mig_call (uint32_t port, struct joist_mig_msg *m);
/* The same, timed: a routine's MIG waittime (milliseconds; Phase 7 step
   3, part 2), as the Call's own timeout.  */
extern int __joist_mig_call_timed (uint32_t port, struct joist_mig_msg *m,
				   uint64_t ms);
extern void *__joist_mig_allocate (size_t size);
extern void __joist_mig_deallocate (void *p, size_t size);
rtld_hidden_proto (__joist_mig_call)
rtld_hidden_proto (__joist_mig_call_timed)
/* Phase 7 step 5.  An interruptible RPC's call (the stubs of the Hurd's
   interruptible interfaces: intr-rpc.h): its port the thread's intr_port
   meanwhile, and sent again when a signal ended it and the signal thread
   left intr_port set.  */
extern int __joist_mig_intr_call (uint32_t port, struct joist_mig_msg *m);
rtld_hidden_proto (__joist_mig_intr_call)
/* Where every RPC's Call is, for the signal thread: PC[0] from where an
   interruptible one looks at the pending mark for the last time, PC[1]
   the Call's instruction, PC[2] where it returns to.  */
extern void __joist_mig_intr_pcs (uintptr_t pc[3]);
rtld_hidden_proto (__joist_mig_intr_pcs)
/* The same of a thread's wait on its own notification (joist-sync.c's
   joist_wait_call).  */
extern void __joist_wait_intr_pcs (uintptr_t pc[3]);
rtld_hidden_proto (__joist_wait_intr_pcs)
/* sigreturn's: the calling thread's two windows set again as a signal's
   frame kept them (VA and N: the record's win_va and win_n then).  */
extern void __joist_sig_restore (const uint64_t va[2], const uint64_t n[2]);
rtld_hidden_proto (__joist_sig_restore)
/* The server's side (joist-mig.c; libports on Joist): receive a request on
   the port or port set NAME for at most TIMEOUT nanoseconds (JOIST_FOREVER:
   no limit); answer the request received last and receive the next; or
   only answer.  0, or a Mach error (MACH_RCV_TIMED_OUT, ...).  */
extern int __joist_mig_receive (mach_port_t name, struct joist_mig_msg *in,
				uint64_t timeout);
extern int __joist_mig_reply_receive (struct joist_mig_msg *out,
				      mach_port_t name,
				      struct joist_mig_msg *in,
				      uint64_t timeout);
extern int __joist_mig_reply (struct joist_mig_msg *out);
rtld_hidden_proto (__joist_mig_receive)
rtld_hidden_proto (__joist_mig_reply_receive)
rtld_hidden_proto (__joist_mig_reply)
/* A request answered later (Phase 7 step 6, procstub): held (its reply
   capability in a reply object, *HELD), answered, or dropped.  */
extern int __joist_mig_reply_hold (mach_port_t *held);
extern int __joist_mig_reply_held (mach_port_t held,
				   struct joist_mig_msg *out);
extern void __joist_mig_reply_drop (mach_port_t held);
rtld_hidden_proto (__joist_mig_reply_hold)
rtld_hidden_proto (__joist_mig_reply_held)
rtld_hidden_proto (__joist_mig_reply_drop)
/* No-senders for a port set (joist-mig.c; libports' notifier): a
   notification bound to its endpoint, in a pinned name *NOTIF; a wait on
   it (0, or EINTR); the next badge that lost its last sender, 0 if none,
   with its port's make-send count as the firing was taken (Mach's
   no-senders' mscount: libports' check for a send right made since).
   0, or a Mach error.  */
extern int __joist_nosenders_bind (mach_port_t set, mach_port_t *notif);
extern int __joist_nosenders_wait (mach_port_t notif);
extern int __joist_nosenders_next (mach_port_t set, uint64_t *badge,
				   mach_port_mscount_t *mscount);
rtld_hidden_proto (__joist_nosenders_bind)
rtld_hidden_proto (__joist_nosenders_wait)
rtld_hidden_proto (__joist_nosenders_next)
/* Threads' notifications and the gsync calls (joist-sync.c, joist-thread.h):
   one in a program, as the table.  */
struct joist_thread;
extern struct joist_thread __joist_thread0;
extern int __joist_thread_make (struct joist_thread *t, uint32_t self);
extern void __joist_thread_free (struct joist_thread *t);
extern kern_return_t __joist_thread_free_last (struct joist_thread *t,
					       thread_t thread, int keep);
extern int __joist_thread_wait (struct joist_thread *t, uint64_t bit,
				uint64_t timeout);
extern void __joist_thread_signal (const struct joist_thread *t,
				   uint64_t bit);
extern int __joist_reply_obj_make (struct joist_thread *t);
extern int __joist_sync_init (void);
/* Scheduling contexts terminated threads left, for the next (joist-sync.c).  */
struct joist_sc_kept
{
  uint32_t sc;			/* the context */
  uint32_t thread;		/* its last thread's name, still taken; or 0 */
};
extern uint32_t __joist_sc_reuse (uint32_t *thread);
extern void __joist_sc_keep (uint32_t sc, uint32_t thread);
/* Room in that list for a context about to be made (Phase 7 step 5,
   part 2: joist-sync.c).  */
extern unsigned int __joist_sc_need (void);
extern struct joist_sc_kept *__joist_sc_grow (struct joist_sc_kept *array,
					      unsigned int cap);
extern void __joist_sc_unmade (void);
/* A thread's IPC buffer made, given back (joist-mig.c).  */
extern int __joist_ipc_make (struct joist_thread *t);
extern void __joist_ipc_free (struct joist_thread *t);
/* fork's child (Phase 7 step 6): joist-mig.c's locks as new, the
   regions' names mm gave it (at most 3, in KEEP: how many); joist-sync.c's
   kept contexts gone, the thread's notification and the futex buckets
   made again (_Fork.c).  */
extern int __joist_mig_fork_child (uint32_t *keep);
extern int __joist_sync_fork_child (struct joist_thread *self);
/* thread_terminate's two halves (RPC_thread_terminate.c): the name
   forgotten, then the kernel's calls alone.  */
extern kern_return_t __joist_thread_forget (thread_t thread);
extern kern_return_t __joist_thread_end (thread_t thread, int self);
/* Not one of Mach's gsync flags: the interruptible gsync_wait_intr
   (RPC_gsync_wait.c), whose aborted wait returns KERN_INTERRUPTED.  */
#define JOIST_GSYNC_INTR 0x10000
extern kern_return_t __joist_gsync_wait_call (mach_port_t task,
					      vm_offset_t addr,
					      unsigned int val1,
					      unsigned int val2,
					      natural_t msec, int flags);
extern kern_return_t __joist_gsync_wake_call (mach_port_t task,
					      vm_offset_t addr,
					      unsigned int val, int flags);
extern kern_return_t __joist_gsync_requeue_call (mach_port_t task,
						 vm_offset_t src,
						 vm_offset_t dst,
						 boolean_t wake_one,
						 int flags);
rtld_hidden_proto (__joist_thread0)
rtld_hidden_proto (__joist_thread_make)
rtld_hidden_proto (__joist_thread_free)
rtld_hidden_proto (__joist_thread_free_last)
rtld_hidden_proto (__joist_thread_wait)
rtld_hidden_proto (__joist_thread_signal)
rtld_hidden_proto (__joist_reply_obj_make)
rtld_hidden_proto (__joist_sync_init)
rtld_hidden_proto (__joist_sc_reuse)
/* The bootstrap port (joist-special.c).  */
extern mach_port_t __joist_bootstrap;
rtld_hidden_proto (__joist_bootstrap)
/* The exit status to the bootstrap port (joist-special.c), when there is
   no proc server: the message's id; and the call.  */
#define JOIST_BOOT_EXIT 0x4a4f0001u
extern void __joist_report_exit (int status);
rtld_hidden_proto (__joist_report_exit)
/* The program's pid from the bootstrap port, when there is no proc server
   (joist-special.c): the message's id; the call, 0 if none came.  */
#define JOIST_BOOT_PID 0x4a4f0002u
/* execve's: the process goes on in another task (joist-special.c).  */
#define JOIST_BOOT_EXEC 0x4a4f0003u
extern void __joist_report_exec (void) attribute_hidden;
extern int __joist_ask_pid (void);
rtld_hidden_proto (__joist_ask_pid)
rtld_hidden_proto (__joist_sc_keep)
rtld_hidden_proto (__joist_sc_need)
rtld_hidden_proto (__joist_sc_grow)
rtld_hidden_proto (__joist_sc_unmade)
rtld_hidden_proto (__joist_ipc_make)
rtld_hidden_proto (__joist_ipc_free)
rtld_hidden_proto (__joist_mig_fork_child)
rtld_hidden_proto (__joist_sync_fork_child)
rtld_hidden_proto (__joist_thread_forget)
rtld_hidden_proto (__joist_thread_end)
rtld_hidden_proto (__joist_gsync_wait_call)
rtld_hidden_proto (__joist_gsync_wake_call)
rtld_hidden_proto (__joist_gsync_requeue_call)
rtld_hidden_proto (__joist_mig_allocate)
rtld_hidden_proto (__joist_mig_deallocate)
/* Bulk data through the caller's windows (joist-mig.c, joist_mig.h;
   Joist's decision 0032).  */
extern int __joist_mig_window (unsigned int kind, const void *va,
			       size_t bytes);
extern void *__joist_mig_window_allocate (size_t bytes);
extern void __joist_mig_window_free (void *p, size_t bytes);
extern int __joist_mig_reply_read (uint64_t off, void *dst, size_t bytes,
				   size_t *done);
extern int __joist_mig_reply_write (uint64_t off, const void *src,
				    size_t bytes, size_t *done);
rtld_hidden_proto (__joist_mig_window)
rtld_hidden_proto (__joist_mig_window_allocate)
rtld_hidden_proto (__joist_mig_window_free)
rtld_hidden_proto (__joist_mig_reply_read)
rtld_hidden_proto (__joist_mig_reply_write)
/* The main arena's break in a region (joist-mig.c; brk.c; Phase 5 step
   11, the owner's choices of 2026-11-18).  __joist_brk_hold: its range
   (8 MiB) held in libc's address table, *LO and *HI its bytes (0, or -1:
   no region break; malloc then uses mmap alone).  __joist_brk_grow: pages
   mapped up to END at least, the region made from mm at the first call,
   grown by doubling extents from 64 KiB; *MAPPED the end of what is mapped (0, or -1:
   no more).  Under the break's lock.  */
extern int __joist_brk_hold (uint64_t *lo, uint64_t *hi);
extern int __joist_brk_grow (uint64_t end, uint64_t *mapped);
rtld_hidden_proto (__joist_brk_hold)
rtld_hidden_proto (__joist_brk_grow)

/* Whether TASK is this task.  */
#define JOIST_PORTS_SELF(task) ((task) == __mach_task_self ())

/* The body of a mach_port_* call on TASK: CALL, with T the table.  */
#define JOIST_PORTS_CALL(task, call)				\
  ({								\
    kern_return_t __r = MACH_SEND_INVALID_DEST;			\
    if (JOIST_PORTS_SELF (task))				\
      {								\
	struct jn_table *t = __joist_ports_lock ();		\
	__r = (call);						\
	__joist_ports_unlock ();				\
      }								\
    __r;							\
  })

#endif
