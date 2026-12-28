/* The runtime of MIG's Joist mode in glibc: joist_mig_call and the memory
   for out-of-line data (Phase 5 step 7, the design's item 4).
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

/* An RPC is one Call (decision 0001) on the slot the port's name is, with
   no timeout.  Its rights are made from the name table first (a send
   right from a receive right is minted into a slot of its own, deleted
   after; a move gives up one user reference once sent); rights that come
   back land in two names kept for them, and take the name the task has
   for their port (one name per port: joist-names.h), or become send
   rights there.  The table's lock is not held across the Call.  */

#include "joist-mem.h"
#include "joist-ports.h"
#include "joist-sys.h"
#include "joist-thread.h"
#include <joist_mig.h>
#include <mach.h>
#include <mach/mig_errors.h>
#include <tls.h>
#include <libc-lock.h>
#include <errno.h>

/* One in a program, as the name table (joist-ports.h).  */
#if !(defined SHARED && IS_IN (libc))

#define JOIST_SYS_RECV_SLOTS	16
#define JOIST_SYS_IPC_BUFFER	72
#define JOIST_SLOT_NONE16	0xffffu
#define JOIST_E_TIMEOUT		9
#define JOIST_E_GONE		10
#define JOIST_E_PEER		11
#define JOIST_E_ABORTED		14

/* A thread's IPC buffer, in its record (joist-thread.h, the design's item
   7): made by pthread_create (pt-setup.c), so that a thread that runs has
   one whatever memory is left by then; the first thread's on its first
   call.  Only a thread can register its own: it does on its first call.
   Given back when the thread ends (pt-thread-terminate.c).  The pages
   come IPC_CHUNK at a time, one mm region for that many threads (a task
   has few regions), and a page given back is kept for the next thread,
   on a list through the pages' first words: never returned, so the most
   threads alive at once bound them, as the stacks htl keeps.

   Phase 7 step 6 (fork): the pages come from a region of the task's own
   (0030; ipc_region_grow, below), one page table of them, as the window
   region's: a kernel region is copied for a fork's child and stays
   writable in the parent, where mm's clone makes every private page
   read-only.  The kernel writes a message into an IPC buffer only
   through a writable mapping (it takes no fault: hk_copy_msg copies
   nothing into a page it can't write), so a stopped thread's call
   answered while its parent forks, or a request it receives, would
   otherwise lose its words.  Past the region's 512 buffers (or if mm
   refuses one), IPC_CHUNK pages at a time from vm_allocate, as before:
   a fork then can lose such a thread's words (findings, Phase 7 step 6).  */
#define IPC_CHUNK 16u
#define IPC_PAGE (JOIST_MIG_BUF_WORDS * 8)
static uint64_t *ipc_free;
__libc_lock_define_initialized (static, ipc_lock)
static int ipc_region_grow (uint64_t *va, uint32_t *n);

/* ipc_lock and win_lock are critical sections of the calling thread's
   (Phase 7 step 3, the design's item 1), as every Joist lock: the count
   is the caller's record's (T here may be another thread's).  */
int
__joist_ipc_make (struct joist_thread *t)
{
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (ipc_lock);
  if (ipc_free == NULL)
    {
      uint64_t a = 0;
      uint32_t n = IPC_CHUNK;
      if (ipc_region_grow (&a, &n) != 0)
	{
	  vm_address_t v = 0;
	  n = IPC_CHUNK;
	  if (__vm_allocate (__mach_task_self (), &v, IPC_CHUNK * IPC_PAGE, 1)
	      != KERN_SUCCESS)
	    {
	      __libc_lock_unlock (ipc_lock);
	      __joist_crit_leave (self);
	      return KERN_RESOURCE_SHORTAGE;
	    }
	  a = v;
	}
      for (unsigned int i = n; i-- > 0;)
	{
	  uint64_t *p = (uint64_t *) (a + i * IPC_PAGE);
	  *p = (uint64_t) (uintptr_t) ipc_free;
	  ipc_free = p;
	}
    }
  uint64_t *p = ipc_free;
  ipc_free = (uint64_t *) (uintptr_t) *p;
  __libc_lock_unlock (ipc_lock);
  __joist_crit_leave (self);
  t->ipc_buf = p;
  t->ipc_on = 0;
  return 0;
}
rtld_hidden_def (__joist_ipc_make)

void
__joist_ipc_free (struct joist_thread *t)
{
  uint64_t *p = t->ipc_buf;
  t->ipc_buf = NULL;
  t->ipc_on = 0;
  if (p == NULL)
    return;
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (ipc_lock);
  *p = (uint64_t) (uintptr_t) ipc_free;
  ipc_free = p;
  __libc_lock_unlock (ipc_lock);
  __joist_crit_leave (self);
}
rtld_hidden_def (__joist_ipc_free)

static uint64_t *
ipc_buffer (void)
{
  struct joist_thread *self = __joist_thread_self ();
  if (__glibc_likely (self->ipc_on))
    return self->ipc_buf;
  if (self->ipc_buf == NULL && __joist_ipc_make (self) != 0)
    return NULL;
  /* A page of vm_allocate's, after a fork, may be read-only until
     written (joist-sys.h); the region's never are.  */
  __joist_touch (self->ipc_buf, IPC_PAGE);
  if (__joist_sys (JOIST_SYS_IPC_BUFFER, (uintptr_t) self->ipc_buf, 0, 0, 0,
		   NULL) != JOIST_OK)
    return NULL;
  self->ipc_on = 1;
  return self->ipc_buf;
}

/* Call on SLOT for at most TIMEOUT nanoseconds (JOIST_FOREVER: no
   limit): registers R and the capabilities and word count in *R9 go out,
   the reply comes back in them.

   Every RPC's Call is this one instruction (Phase 7 step 5), so the
   signal thread knows a thread stopped in an RPC's Call by its pc
   (__joist_call_in_trap, where the Call returns to; a thread in a fault's
   call, or in another system call, is elsewhere), as the Hurd's knows
   _hurd_intr_rpc_msg_in_trap.  MARK not null (an interruptible RPC's:
   the thread's crit_pending): a signal marked pending since the thread
   last looked must not wait for the Call to return, which may be never
   (a read of a terminal), so the mark is looked at last thing, and the
   Call not made if it is set (JOIST_E_ABORTED, as if it had been made and
   aborted at once: the caller runs the handler, then sends again, or
   returns EINTR).  A thread stopped between the look and the Call
   (__joist_call_about_to up to __joist_call_sys) can't see a mark set
   then: the signal thread moves it to __joist_call_in_trap itself, with
   that result (the Hurd's _hurd_intr_rpc_msg_about_to).  */
extern uint64_t joist_call (uint32_t slot, uint64_t timeout, uint64_t r[4],
			    uint64_t *r9, const uint32_t *mark)
  attribute_hidden;
extern const char __joist_call_about_to[] attribute_hidden;
extern const char __joist_call_sys[] attribute_hidden;
extern const char __joist_call_in_trap[] attribute_hidden;
__asm__ (".text\n"
	 ".type joist_call, @function\n"
	 ".hidden joist_call\n"
	 "joist_call:\n"
	 "	pushq %rbx\n"
	 "	pushq %rbp\n"
	 "	pushq %r12\n"
	 "	pushq %r13\n"
	 "	pushq %r14\n"
	 "	pushq %r15\n"
	 "	movq %rdx, %rbx\n"		/* r[] */
	 "	movq %rcx, %rbp\n"		/* &r9 */
	 "	movq %r8, %rcx\n"		/* the mark (the Call clobbers rcx) */
	 "	movq (%rbp), %r9\n"
	 "	movq 0(%rbx), %r12\n"
	 "	movq 8(%rbx), %r13\n"
	 "	movq 16(%rbx), %r14\n"
	 "	movq 24(%rbx), %r15\n"
	 "	xorl %edx, %edx\n"
	 "	xorl %r10d, %r10d\n"
	 "	xorl %r8d, %r8d\n"
	 "	movl $10, %eax\n"		/* JOIST_SYS_CALL */
	 "	testq %rcx, %rcx\n"
	 "	jz __joist_call_sys\n"
	 ".hidden __joist_call_about_to\n"
	 "__joist_call_about_to:\n"
	 "	cmpl $0, (%rcx)\n"
	 "	jne 2f\n"
	 ".hidden __joist_call_sys\n"
	 "__joist_call_sys:\n"
	 "	syscall\n"
	 ".hidden __joist_call_in_trap\n"
	 "__joist_call_in_trap:\n"
	 "	movq %r12, 0(%rbx)\n"
	 "	movq %r13, 8(%rbx)\n"
	 "	movq %r14, 16(%rbx)\n"
	 "	movq %r15, 24(%rbx)\n"
	 "	movq %r9, (%rbp)\n"
	 "	popq %r15\n"
	 "	popq %r14\n"
	 "	popq %r13\n"
	 "	popq %r12\n"
	 "	popq %rbp\n"
	 "	popq %rbx\n"
	 "	ret\n"
	 "2:	movl $14, %eax\n"		/* JOIST_E_ABORTED */
	 "	jmp __joist_call_in_trap\n"
	 ".size joist_call, .-joist_call\n");
_Static_assert (JOIST_SYS_CALL == 10 && JOIST_E_ABORTED == 14,
		"joist_call's numbers");

void
__joist_mig_intr_pcs (uintptr_t pc[3])
{
  pc[0] = (uintptr_t) __joist_call_about_to;
  pc[1] = (uintptr_t) __joist_call_sys;
  pc[2] = (uintptr_t) __joist_call_in_trap;
}
rtld_hidden_def (__joist_mig_intr_pcs)

/* The region in which what a Call holds outside the thread's registers
   is in use (joist-thread.h's in_ipc): no handler runs on the thread
   inside it, and a signal marked pending meanwhile is found as it
   ends.  */
static inline void
ipc_enter (struct joist_thread *self)
{
  __atomic_store_n (&self->in_ipc, 1, __ATOMIC_RELAXED);
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
}

static inline void
ipc_leave (struct joist_thread *self)
{
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
  __atomic_store_n (&self->in_ipc, 0, __ATOMIC_RELAXED);
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
  if (self->crit == 0
      && __atomic_load_n (&self->crit_pending, __ATOMIC_RELAXED))
    __joist_crit_pending (self);
}

/* The task's own task port as a reference port (Phase 7 step 5): the
   Hurd's msg routines take "refport == mach_task_self ()" for the task's
   own authority.  Since step 6 a task capability that arrives is named
   by its identity (0035): the task's own lands as mach_task_self ()
   whoever sent it (joist-names.c's __jn_arrived), and step 5's private
   self port, which stood in for it in the task's messages to itself,
   is gone.  */

/* The rights a disposition passes: a send-once right can't be passed on
   (it has no GRANT).  */
static uint64_t
mask_of (int disp)
{
  return disp == MACH_MSG_TYPE_MOVE_SEND_ONCE
	 || disp == MACH_MSG_TYPE_MAKE_SEND_ONCE
	 ? JOIST_R_SEND : JOIST_R_SEND | JOIST_R_GRANT;
}

static int
mach_error_of (uint64_t e)
{
  switch (e)
    {
    case JOIST_OK:
      return KERN_SUCCESS;
    case JOIST_E_PEER:
      return MIG_SERVER_DIED;	/* the server went before it answered */
    case JOIST_E_ABORTED:
      /* The Call aborted (thread_abort: Phase 7 step 3, the design's
	 items 2 and 3; a suspend never ends it, 0010's amendment of
	 2026-12-03): its reply capability is dead, so a late
	 answer of the server's goes nowhere, and the RPC can't be waited
	 for again or sent again (what the server did of it is unknown).
	 EINTR, the Hurd's result for an RPC whose server didn't answer the
	 interrupt (hurdsig.c sets the trap's return to EINTR, intr-msg.c
	 returns it).  */
      return EINTR;
    case JOIST_E_TIMEOUT:
      /* A timed Call (a routine's waittime: joist_mig_call_timed) that
	 ran out, before or after the server received it: it ended as an
	 aborted one does (the reply capability dead, a late answer lost).
	 Mach's result for an RPC whose reply didn't come in its time.  */
      return MACH_RCV_TIMED_OUT;
    case JOIST_E_NOMEM:
      return MACH_SEND_NO_BUFFER;
    default:			/* the port: not one, or dead (E_GONE) */
      return MACH_SEND_INVALID_DEST;
    }
}

/* INTR: an interruptible RPC's (__joist_mig_intr_call).  *AGAIN set if
   its Call was ended by a signal and must be made again.  */
static int
mig_call (uint32_t port, struct joist_mig_msg *m, uint64_t timeout, int intr,
	  int *again)
{
  uint32_t slot[JOIST_MIG_CAPS], land[JOIST_MIG_CAPS];
  uint32_t sent_as[JOIST_MIG_CAPS];
  int temp[JOIST_MIG_CAPS], sdisp[JOIST_MIG_CAPS], extra[JOIST_MIG_CAPS];
  uint32_t n = 0, nland = 0;
  int err = KERN_SUCCESS;

  if (m->ncaps > JOIST_MIG_CAPS || m->len > JOIST_MIG_BUF_WORDS)
    return MACH_SEND_INVALID_HEADER;	/* more than a message holds */
  /* The routine's id, which the reply overwrites: kept for a call that
     finds its server gone (below).  */
  uint32_t id = joist_mig_code (m);
  uint64_t *buf = ipc_buffer ();
  if (buf == NULL)
    return MACH_SEND_NO_BUFFER;
  joist_mig_nulls_out (m);	/* null ports: marked, not sent */

  struct joist_thread *self = __joist_thread_self ();
  ipc_enter (self);
  struct jn_table *t = __joist_ports_lock ();
  uint32_t type;
  if (__jn_type (t, port, &type) != JN_OK || !(type & JN_TYPE_SEND))
    err = MACH_SEND_INVALID_DEST;
  for (; err == KERN_SUCCESS && n < m->ncaps; n++)
    {
      sent_as[n] = m->cap[n];
      sdisp[n] = m->disp[n];
      extra[n] = 0;
      if (intr && sdisp[n] == MACH_MSG_TYPE_MOVE_SEND
	  && __jn_mod_refs (t, sent_as[n], JN_RIGHT_SEND, 1) == JN_OK)
	/* An interruptible RPC may be sent again after its server took
	   the request and its right (the Hurd's intr-msg.h): one more
	   reference, given back below unless that happens.  */
	extra[n] = 1;
      if (__jn_send_prepare (t, sent_as[n], sdisp[n], &slot[n], &temp[n])
	  != JN_OK)
	{
	  if (extra[n])
	    (void) __jn_deallocate (t, sent_as[n]);
	  err = MACH_SEND_INVALID_RIGHT;
	  break;			/* this one made nothing */
	}
    }
  while (err == KERN_SUCCESS && nland < JOIST_MIG_CAPS)
    {
      if (__jn_landing (t, &land[nland]) != JN_OK)
	err = MACH_RCV_TOO_LARGE;	/* no name left for a right to land in */
      else
	nland++;
    }
  __joist_ports_unlock ();

  uint64_t r9 = 0, e = JOIST_E_GONE;
  uint32_t got = 0, len = 0;
  if (err == KERN_SUCCESS)
    {
      (void) __joist_sys (JOIST_SYS_RECV_SLOTS, land[0], land[1],
			  JOIST_MIG_CAPS, 0, NULL);
      r9 = n;
      for (uint32_t i = 0; i < n; i++)
	r9 |= (uint64_t) slot[i] << (2 + 20 * i)
	      | mask_of (sdisp[i]) << (18 + 20 * i);
      r9 |= (uint64_t) m->len << 48;
      if (m->len > 0)
	memcpy (buf, m->buf, (size_t) m->len * 8);
      /* The port of the Call the thread is in, for the signal thread
	 (joist-thread.h).  In Joist's record, not the sigstate: this runs
	 in ld.so too (a dynamic program's RPCs), where there is none, and
	 before the signal state exists (start-up).  */
      __atomic_store_n (&self->call_port, port, __ATOMIC_RELAXED);
      __atomic_signal_fence (__ATOMIC_SEQ_CST);
      e = joist_call (port, timeout, m->r, &r9,
		      intr ? &self->crit_pending : NULL);
      __atomic_signal_fence (__ATOMIC_SEQ_CST);
      __atomic_store_n (&self->call_port, 0, __ATOMIC_RELAXED);
      err = mach_error_of (e);
      if (e == JOIST_OK)
	{
	  got = (uint32_t) (r9 & 3);
	  len = (uint32_t) ((r9 >> 48) & 0x3ff);
	  if (len > JOIST_MIG_BUF_WORDS)
	    len = 0;
	  if (len > 0)
	    memcpy (m->buf, buf, (size_t) len * 8);
	}
    }

  /* An interruptible RPC a signal ended, which the signal thread left to
     be sent again (intr_port still set: the Hurd's intr-msg.h): the Call
     aborted, or answered EINTR by its server with nothing else.  */
  int redo = 0;
  if (intr && __atomic_load_n (&self->intr_port, __ATOMIC_RELAXED) != 0
      && (e == JOIST_E_ABORTED
	  || (e == JOIST_OK && got == 0 && len == 0
	      && (uint32_t) m->r[0] == (uint32_t) EINTR
	      && (m->r[0] >> 32) == 0)))
    redo = 1;

  t = __joist_ports_lock ();
  for (uint32_t i = 0; i < n; i++)
    {
      __jn_send_done (t, sent_as[i], sdisp[i], slot[i], temp[i],
		      e == JOIST_OK);
      if (extra[i] && !(redo && e == JOIST_OK))
	(void) __jn_deallocate (t, sent_as[i]);
    }
  for (uint32_t i = 0; i < nland; i++)
    {
      uint32_t s = i < got ? (uint32_t) ((r9 >> (2 + 20 * i)) & 0xffff)
			   : JOIST_SLOT_NONE16;
      if (s != JOIST_SLOT_NONE16 && s == land[i])
	/* The name the task has for the port (one name per port: Phase 7
	   step 4, part 2), which may be another than the slot it landed
	   in.  */
	m->cap[i] = __jn_arrived (t, s);
      else
	{
	  __jn_unland (t, land[i]);
	  if (i < got)
	    m->cap[i] = MACH_PORT_NULL;
	}
    }
  __joist_ports_unlock ();
  /* Nothing of the Call is left outside M: a signal marked pending while
     it was is taken here (its handler may not return: a longjmp).  */
  ipc_leave (self);

  if (redo)
    {
      *again = 1;
      return EINTR;
    }
  if (err != KERN_SUCCESS)
    {
      /* Its server gone, before the request was sent or with its reply
	 lost: which call it was, for the client-recovery module (Phase 7
	 step 8; joist-thread.h's gone_id).  */
      if (err == MACH_SEND_INVALID_DEST || err == MIG_SERVER_DIED)
	self->gone_id = id;
      return err;
    }
  m->ncaps = got;
  m->len = len;
  (void) joist_mig_nulls_in (m);	/* the reply's null ports back in place */
  return KERN_SUCCESS;
}

int
__joist_mig_call (uint32_t port, struct joist_mig_msg *m)
{
  int again;
  return mig_call (port, m, JOIST_FOREVER, 0, &again);
}
rtld_hidden_def (__joist_mig_call)

/* An interruptible RPC's call (Phase 7 step 5; the Hurd's
   _hurd_intr_rpc_mach_msg, hurd/intr-msg.c): the stubs of the Hurd's
   interruptible interfaces make it (sysdeps/joist/intr-rpc.h).  The port
   is recorded as the thread's intr_port for the Call, by which the signal
   thread knows it may end it (interrupt_operation to the server, then
   thread_abort); ended, it is sent again after the handler, unless the
   signal thread cleared intr_port (a handler without SA_RESTART: EINTR).
   Sent again, the message is as the stub made it: its header kept here
   (the first attempt marks its null ports and an answer overwrites the
   registers), its words untouched (a Call that is sent again brought no
   words back).  */
int
__joist_mig_intr_call (uint32_t port, struct joist_mig_msg *m)
{
  struct joist_thread *self = __joist_thread_self ();
  struct joist_mig_msg keep = *m;
  for (;;)
    {
      int again = 0;
      __atomic_store_n (&self->intr_port, port, __ATOMIC_RELAXED);
      __atomic_signal_fence (__ATOMIC_SEQ_CST);
      int err = mig_call (port, m, JOIST_FOREVER, 1, &again);
      __atomic_signal_fence (__ATOMIC_SEQ_CST);
      if (!again)
	{
	  __atomic_store_n (&self->intr_port, 0, __ATOMIC_RELAXED);
	  return err;
	}
      *m = keep;
    }
}
rtld_hidden_def (__joist_mig_intr_call)

/* A routine's waittime (Phase 7 step 3, part 2; the owner, 2026-12-03),
   MS milliseconds, as the Call's own timeout (the kernel's, in
   nanoseconds; one too large for it is no limit).  0 (Mach's "don't wait
   for the reply") still sends: 1 ns, the least the kernel takes, so a
   server waiting to receive gets the request.  */
int
__joist_mig_call_timed (uint32_t port, struct joist_mig_msg *m, uint64_t ms)
{
  uint64_t ns = ms == 0 ? 1
		: ms >= JOIST_FOREVER / 1000000u ? JOIST_FOREVER
		: ms * 1000000u;
  int again;
  return mig_call (port, m, ns, 0, &again);
}
rtld_hidden_def (__joist_mig_call_timed)

/* ---- the server's side (libports on Joist, Phase 5 step 8) ----

   A request received on a port or port set (its endpoint: the names
   table's), its rights landing in names as a call's reply's do; an answer
   whose rights are made from names as a call's are.  Joist gives every
   received call a reply capability of its own (the design's item 4): the
   answer goes back on it, and a caller gone since makes the answer go
   nowhere (Joist's E_PEER), which is no error for a server.  */

#define JOIST_SYS_RECV		11
#define JOIST_SYS_REPLY		12
#define JOIST_SYS_REPLY_RECV	13
#define JOIST_SYS_REPLY_SAVED	18

/* An IPC call NR (Recv, Reply, ReplyRecv) on SLOT: registers R and the
   capabilities and word count in *R9 go out and come back, the received
   badge in *BADGE.  */
static uint64_t
joist_ipc (uint64_t nr, uint32_t slot, uint64_t timeout, uint64_t r[4],
	   uint64_t *r9, uint64_t *badge)
{
  register uint64_t rr9 __asm__ ("r9") = *r9;
  register uint64_t r12 __asm__ ("r12") = r[0];
  register uint64_t r13 __asm__ ("r13") = r[1];
  register uint64_t r14 __asm__ ("r14") = r[2];
  register uint64_t r15 __asm__ ("r15") = r[3];
  register uint64_t r10 __asm__ ("r10") = 0;
  register uint64_t r8 __asm__ ("r8") = 0;
  uint64_t rax = nr, rdi = slot, rsi = timeout, rdx = 0;
  __asm__ volatile ("syscall"
		    : "+a" (rax), "+D" (rdi), "+S" (rsi), "+d" (rdx),
		      "+r" (r10), "+r" (r8), "+r" (rr9), "+r" (r12),
		      "+r" (r13), "+r" (r14), "+r" (r15)
		    :
		    : "rcx", "r11", "memory");
  r[0] = r12;
  r[1] = r13;
  r[2] = r14;
  r[3] = r15;
  *r9 = rr9;
  *badge = rdx;
  return rax;
}

/* The answer's rights made, its words in the IPC buffer: 0, or a Mach
   error (nothing made).  */
static int
answer_prepare (struct jn_table *t, const struct joist_mig_msg *out,
		uint64_t *buf, uint32_t slot[], int temp[], uint64_t *r9)
{
  if (out->ncaps > JOIST_MIG_CAPS || out->len > JOIST_MIG_BUF_WORDS)
    return MACH_SEND_INVALID_HEADER;
  uint32_t n = 0;
  for (; n < out->ncaps; n++)
    if (__jn_send_prepare (t, out->cap[n], out->disp[n], &slot[n], &temp[n])
	!= JN_OK)
      {
	while (n-- > 0)
	  __jn_send_done (t, out->cap[n], out->disp[n], slot[n], temp[n], 0);
	return MACH_SEND_INVALID_RIGHT;
      }
  *r9 = n;
  for (uint32_t i = 0; i < n; i++)
    *r9 |= (uint64_t) slot[i] << (2 + 20 * i)
	   | mask_of (out->disp[i]) << (18 + 20 * i);
  *r9 |= (uint64_t) out->len << 48;
  if (out->len > 0)
    memcpy (buf, out->buf, (size_t) out->len * 8);
  return 0;
}

/* The Mach error of a receive's refusal.  */
static int
rcv_error_of (uint64_t e)
{
  switch (e)
    {
    case JOIST_E_TIMEOUT:
      return MACH_RCV_TIMED_OUT;
    case JOIST_E_ABORTED:
      return MACH_RCV_INTERRUPTED;
    default:			/* not a receive right or port set of ours */
      return MACH_RCV_INVALID_NAME;
    }
}

/* Send an answer: registers R, its rights and words prepared (R9), on the
   thread's reply capability, or through its reply object if the reply was
   saved (joist-sync.c's reply_save: the thread waited as it served).  ERR
   not 0 (its rights refused), or the kernel's refusal (the reply
   capability then still the thread's, or the object's): an error alone
   answers instead, so the caller never waits for ever and the thread's
   next receive isn't refused (the kernel's I10), which a server's loop
   would take for its port set gone.  The kernel's result for the answer
   (E_PEER: its caller gone, no error).

   Whether the reply is saved is read here, just before the system call:
   any lock taken before (the names lock, say) may have been waited for,
   and that wait saves the reply.  */
static uint64_t
answer_send (struct joist_thread *self, const uint64_t r_in[4], uint64_t r9,
	     int err)
{
  uint64_t badge, e = JOIST_E_GONE;
  int saved = self->reply_saved;
  uint64_t nr = saved ? JOIST_SYS_REPLY_SAVED : JOIST_SYS_REPLY;
  uint32_t obj = saved ? self->reply_obj : 0;
  if (err == 0)
    {
      uint64_t r[4];
      memcpy (r, r_in, sizeof r);
      e = joist_ipc (nr, obj, 0, r, &r9, &badge);
    }
  if (e != JOIST_OK && e != JOIST_E_PEER)
    {
      uint64_t r0[4] = { (uint32_t) (err != 0 ? err
				     : MACH_SEND_INVALID_REPLY), 0, 0, 0 };
      uint64_t r90 = 0;
      (void) joist_ipc (nr, obj, 0, r0, &r90, &badge);
    }
  self->reply_saved = 0;
  return e;
}

/* Answer OUT (if not NULL), then (if IN isn't NULL) receive on NAME for at
   most TIMEOUT nanoseconds (JOIST_FOREVER: no limit) into IN.  An answer
   with rights goes alone first (its rights' refusal must not be taken for
   the receive's); one without, with the receive in one step.  An answer
   whose reply was saved goes alone too (answer_send).  */
static int
server_ipc_in (struct joist_thread *self, struct joist_mig_msg *out,
	       mach_port_t name, struct joist_mig_msg *in, uint64_t timeout)
{
  uint32_t slot[JOIST_MIG_CAPS], land[JOIST_MIG_CAPS], recv = 0;
  int temp[JOIST_MIG_CAPS];
  uint64_t *buf = ipc_buffer ();
  if (buf == NULL)
    return MACH_SEND_NO_BUFFER;
  if (out != NULL)
    joist_mig_nulls_out (out);	/* the answer's null ports: marked, not sent */

  if (out == NULL && self->reply_obj == 0)
    /* A server thread's first receive (it holds no reply: it may wait):
       its reply object, for reply_save (joist-sync.c) to use later.  Not
       made, its waits while it serves stay refused (they return at once),
       as before reply_save.  */
    (void) __joist_reply_obj_make (self);
  if (out != NULL && (in == NULL || out->ncaps > 0 || self->reply_saved))
    {
      uint64_t r9 = 0;
      struct jn_table *t = __joist_ports_lock ();
      int err = answer_prepare (t, out, buf, slot, temp, &r9);
      __joist_ports_unlock ();
      uint64_t e = answer_send (self, out->r, r9, err);
      if (err != 0)
	return err;
      int sent = e == JOIST_OK || e == JOIST_E_PEER;
      t = __joist_ports_lock ();
      for (uint32_t i = 0; i < out->ncaps; i++)
	__jn_send_done (t, out->cap[i], out->disp[i], slot[i], temp[i], sent);
      __joist_ports_unlock ();
      out = NULL;
      if (in == NULL)
	return 0;
    }

  /* The receive: its endpoint, and names for rights to land in.  */
  struct jn_table *t = __joist_ports_lock ();
  recv = __jn_recv_slot (t, name);
  uint32_t nland = 0;
  int err = recv == 0 ? MACH_RCV_INVALID_NAME : 0;
  while (err == 0 && nland < JOIST_MIG_CAPS)
    {
      if (__jn_landing (t, &land[nland]) != JN_OK)
	err = MACH_RCV_TOO_LARGE;
      else
	nland++;
    }
  uint64_t r9 = 0;
  if (err == 0 && out != NULL)
    err = answer_prepare (t, out, buf, slot, temp, &r9);	/* no rights */
  __joist_ports_unlock ();
  if (out != NULL && (err != 0 || self->reply_saved))
    {
      /* Not with the receive: refused (an error alone answers it), or its
	 reply saved as the lock above was waited for (it goes through the
	 reply object).  */
      (void) answer_send (self, out->r, r9, err);
      out = NULL;
      r9 = 0;
    }

  uint64_t e = JOIST_E_GONE, badge = 0;
  if (err == 0)
    {
      (void) __joist_sys (JOIST_SYS_RECV_SLOTS, land[0], land[1],
			  JOIST_MIG_CAPS, 0, NULL);
      uint64_t r[4] = { 0, 0, 0, 0 };
      if (out != NULL)
	memcpy (r, out->r, sizeof r);
      e = joist_ipc (out != NULL ? JOIST_SYS_REPLY_RECV : JOIST_SYS_RECV, recv,
		     timeout, r, &r9, &badge);
      if (e == JOIST_OK)
	memcpy (in->r, r, sizeof r);
      else
	err = rcv_error_of (e);
    }

  t = __joist_ports_lock ();
  uint32_t got = e == JOIST_OK ? (uint32_t) (r9 & 3) : 0;
  for (uint32_t i = 0; i < nland; i++)
    {
      uint32_t s = i < got ? (uint32_t) ((r9 >> (2 + 20 * i)) & 0xffff)
			   : JOIST_SLOT_NONE16;
      if (s != JOIST_SLOT_NONE16 && s == land[i])
	{
	  in->cap[i] = __jn_arrived (t, s);	/* the port's name (above) */
	}
      else
	{
	  __jn_unland (t, land[i]);
	  if (i < got)
	    in->cap[i] = MACH_PORT_NULL;
	}
    }
  __joist_ports_unlock ();
  if (err != 0)
    return err;
  in->ncaps = got;
  in->badge = badge;
  in->len = (uint32_t) ((r9 >> 48) & 0x3ff);
  if (in->len > JOIST_MIG_BUF_WORDS)
    in->len = 0;
  if (in->len > 0)
    memcpy (in->buf, buf, (size_t) in->len * 8);
  (void) joist_mig_nulls_in (in);	/* the request's null ports back in place */
  return 0;
}

/* The whole of it in the region no handler runs in (in_ipc): the
   answer's words and the request's are in the IPC buffer, the receive
   slots named.  A thread stopped in the receive itself is aborted by the
   signal thread (MACH_RCV_INTERRUPTED), so the region ends and the
   handler runs.  */
static int
server_ipc (struct joist_mig_msg *out, mach_port_t name,
	    struct joist_mig_msg *in, uint64_t timeout)
{
  struct joist_thread *self = __joist_thread_self ();
  ipc_enter (self);
  int r = server_ipc_in (self, out, name, in, timeout);
  ipc_leave (self);
  return r;
}

int
__joist_mig_receive (mach_port_t name, struct joist_mig_msg *in,
		     uint64_t timeout)
{
  return server_ipc (NULL, name, in, timeout);
}
rtld_hidden_def (__joist_mig_receive)

int
__joist_mig_reply_receive (struct joist_mig_msg *out, mach_port_t name,
			   struct joist_mig_msg *in, uint64_t timeout)
{
  return server_ipc (out, name, in, timeout);
}
rtld_hidden_def (__joist_mig_reply_receive)

int
__joist_mig_reply (struct joist_mig_msg *out)
{
  return server_ipc (out, MACH_PORT_NULL, NULL, 0);
}
rtld_hidden_def (__joist_mig_reply)

/* A request answered later (Phase 7 step 6: procstub's proc_wait, and its
   proc_getmsgport of a child that has no message port yet): its reply
   capability moved into a reply object of its own (reply_save, the 0001
   amendment), so the serving thread receives again and never waits for
   the event.  Called by the routine serving it, which then returns
   MIG_NO_REPLY.  *HELD the object's name, for __joist_mig_reply_held or
   __joist_mig_reply_drop; 0, or an error and the request still the
   thread's to answer.  */

#define JOIST_SYS_REPLY_SAVE	17
#define JOIST_OBJ_REPLY		5

static void
reply_obj_delete (uint32_t obj)
{
  struct jn_table *t = __joist_ports_lock ();
  (void) __joist_names_delete (obj);
  __jn_unpin (t, obj);
  __joist_ports_unlock ();
}

int
__joist_mig_reply_hold (mach_port_t *held)
{
  struct joist_thread *self = __joist_thread_self ();
  uint32_t obj = 0;
  struct jn_table *t = __joist_ports_lock ();
  int ok = __jn_pinned (t, &obj) == JN_OK;
  __joist_ports_unlock ();
  if (!ok)
    return KERN_RESOURCE_SHORTAGE;
  if (__joist_sys (JOIST_SYS_OBJ_CREATE, JOIST_OBJ_REPLY, obj, 0, 0, NULL)
      != JOIST_OK)
    {
      t = __joist_ports_lock ();
      __jn_unpin (t, obj);
      __joist_ports_unlock ();
      return KERN_RESOURCE_SHORTAGE;
    }
  if (self->reply_saved)
    {
      /* A wait as it served (the names lock's, above, say) saved it in
	 the thread's own object already: that one is held, the new one
	 the thread's.  */
      *held = self->reply_obj;
      self->reply_obj = obj;
      self->reply_saved = 0;
      return 0;
    }
  if (__joist_sys (JOIST_SYS_REPLY_SAVE, obj, 0, 0, 0, NULL) != JOIST_OK)
    {
      reply_obj_delete (obj);
      return KERN_FAILURE;
    }
  *held = obj;
  return 0;
}
rtld_hidden_def (__joist_mig_reply_hold)

/* OUT answers the request held in HELD, which goes (the caller gone since:
   no error, as for any answer).  0, or the answer's refusal (an error
   alone answered it then, as answer_send does).  */
int
__joist_mig_reply_held (mach_port_t held, struct joist_mig_msg *out)
{
  uint32_t slot[JOIST_MIG_CAPS];
  int temp[JOIST_MIG_CAPS];
  uint64_t *buf = ipc_buffer ();
  if (buf == NULL)
    return MACH_SEND_NO_BUFFER;
  struct joist_thread *self = __joist_thread_self ();
  joist_mig_nulls_out (out);
  ipc_enter (self);
  uint64_t r9 = 0, badge, e = JOIST_E_GONE;
  struct jn_table *t = __joist_ports_lock ();
  int err = answer_prepare (t, out, buf, slot, temp, &r9);
  __joist_ports_unlock ();
  if (err == 0)
    {
      uint64_t r[4];
      memcpy (r, out->r, sizeof r);
      e = joist_ipc (JOIST_SYS_REPLY_SAVED, held, 0, r, &r9, &badge);
    }
  if (e != JOIST_OK && e != JOIST_E_PEER)
    {
      uint64_t r0[4] = { (uint32_t) (err != 0 ? err
				     : MACH_SEND_INVALID_REPLY), 0, 0, 0 };
      uint64_t r90 = 0;
      (void) joist_ipc (JOIST_SYS_REPLY_SAVED, held, 0, r0, &r90, &badge);
    }
  ipc_leave (self);
  if (err == 0)
    {
      int sent = e == JOIST_OK || e == JOIST_E_PEER;
      t = __joist_ports_lock ();
      for (uint32_t i = 0; i < out->ncaps; i++)
	__jn_send_done (t, out->cap[i], out->disp[i], slot[i], temp[i], sent);
      __joist_ports_unlock ();
    }
  reply_obj_delete (held);
  return err != 0 ? err : e == JOIST_OK || e == JOIST_E_PEER ? 0
			  : MACH_SEND_INVALID_REPLY;
}
rtld_hidden_def (__joist_mig_reply_held)

/* The request held in HELD never answered: its object goes, and its
   caller, if still waiting, wakes with the server gone (Joist's E_PEER,
   I10: MIG_SERVER_DIED).  */
void
__joist_mig_reply_drop (mach_port_t held)
{
  reply_obj_delete (held);
}
rtld_hidden_def (__joist_mig_reply_drop)

/* No-senders for a port set (libports' notifier, the owner's design of
   2026-11-12): a notification bound to the set's endpoint, which the
   kernel signals when a port of the set loses its last sender (I4); the
   ports' badges collected one at a time.  */

#define JOIST_SYS_WAIT_NS	15
#define JOIST_SYS_NOSENDERS_NEXT 63
#define JOIST_SYS_BIND_NOSENDERS 64
#define JOIST_OBJ_NOTIFICATION_NS 2

int
__joist_nosenders_bind (mach_port_t set, mach_port_t *notif)
{
  struct jn_table *t = __joist_ports_lock ();
  uint32_t ep = __jn_recv_slot (t, set), r = 0, sig = 0;
  int ok = ep != 0 && __jn_pinned (t, &r) == JN_OK
	   && __jn_pinned (t, &sig) == JN_OK;
  __joist_ports_unlock ();
  ok = ok
       && __joist_sys (JOIST_SYS_OBJ_CREATE, JOIST_OBJ_NOTIFICATION_NS, r, 0,
		       0, NULL) == JOIST_OK
       && __joist_sys (JOIST_SYS_CAP_MINT, r, sig, JOIST_R_SEND, 1, NULL)
	  == JOIST_OK
       && __joist_sys (JOIST_SYS_BIND_NOSENDERS, ep, sig, 0, 0, NULL)
	  == JOIST_OK;
  /* The binding holds what it needs: the signalling capability goes.  */
  if (sig != 0)
    (void) __joist_sys (JOIST_SYS_CAP_DELETE, sig, 0, 0, 0, NULL);
  t = __joist_ports_lock ();
  if (sig != 0)
    __jn_unpin (t, sig);
  if (!ok && r != 0)
    {
      __joist_ports_unlock ();
      (void) __joist_sys (JOIST_SYS_CAP_DELETE, r, 0, 0, 0, NULL);
      t = __joist_ports_lock ();
      __jn_unpin (t, r);
    }
  __joist_ports_unlock ();
  if (!ok)
    return ep == 0 ? KERN_INVALID_NAME : KERN_RESOURCE_SHORTAGE;
  *notif = r;
  return KERN_SUCCESS;
}
rtld_hidden_def (__joist_nosenders_bind)

int
__joist_nosenders_wait (mach_port_t notif)
{
  uint64_t bits = 0;
  uint64_t e = __joist_sys (JOIST_SYS_WAIT_NS, notif, JOIST_FOREVER, 0, 0,
			    &bits);
  return e == JOIST_OK ? 0 : e == JOIST_E_ABORTED ? EINTR : EINVAL;
}
rtld_hidden_def (__joist_nosenders_wait)

int
__joist_nosenders_next (mach_port_t set, uint64_t *badge,
			mach_port_mscount_t *mscount)
{
  /* The firing taken and the count read under the table's lock, as every
     make-send counts and mints under it: a send right made before is
     counted (and, made after the firing, took it back: I4), one made
     after isn't, so libports sees a send right it handed out since (its
     own count past this one) and ignores the firing, as on Mach.  */
  struct jn_table *t = __joist_ports_lock ();
  uint32_t ep = __jn_recv_slot (t, set), ms = 0;
  uint64_t e = JOIST_E_GONE;
  *badge = 0;
  if (ep != 0)
    {
      e = __joist_sys (JOIST_SYS_NOSENDERS_NEXT, ep, 0, 0, 0, badge);
      if (e == JOIST_OK && *badge != 0)
	(void) __jn_mscount_by_badge (t, ep, *badge, &ms);	/* (gone: 0) */
    }
  __joist_ports_unlock ();
  *mscount = ms;
  return e == JOIST_OK ? KERN_SUCCESS : KERN_INVALID_NAME;
}
rtld_hidden_def (__joist_nosenders_next)

void *
__joist_mig_allocate (size_t size)
{
  vm_address_t a = 0;
  if (__vm_allocate (__mach_task_self (), &a, size != 0 ? size : 1, 1)
      != KERN_SUCCESS)
    return NULL;
  return (void *) a;
}
rtld_hidden_def (__joist_mig_allocate)

void
__joist_mig_deallocate (void *p, size_t size)
{
  if (p != NULL)
    __vm_deallocate (__mach_task_self (), (vm_address_t) p,
		     size != 0 ? size : 1);
}
rtld_hidden_def (__joist_mig_deallocate)

/* ---- bulk data through the caller's windows (Joist's decision 0032) ----

   The kernel's calls 86-88 (kernel/sys/abi.h).  A copy goes through the
   reply the thread holds for the call it serves: its own (the slot
   JOIST_SLOT_NONE32), or, if it waited while serving, the reply object it
   was saved into (joist-sync.c's reply_save): read at each copy, as
   answer_send reads it, since anything before may have waited.  */

#define JOIST_SYS_THREAD_WINDOW	86
#define JOIST_SYS_REPLY_READ	87
#define JOIST_SYS_REPLY_WRITE	88
#define JOIST_SLOT_NONE32	0xffffffffu

/* The window as the thread set it is kept in its record (Phase 7 step
   5): a signal's frame saves the two, and sigreturn sets them again
   (__joist_sig_restore), since a handler's RPCs set and clear their
   own.  Recorded before the kernel is told when it is being set, after
   when it is being cleared: a frame made in between sets again a window
   that is at most about to be cleared.  */
int
__joist_mig_window (unsigned int kind, const void *va, size_t bytes)
{
  struct joist_thread *self = __joist_thread_self ();
  if (kind < 2 && bytes != 0)
    {
      self->win_va[kind] = (uintptr_t) va;
      self->win_n[kind] = bytes;
      __atomic_signal_fence (__ATOMIC_SEQ_CST);
    }
  int r = __joist_sys (JOIST_SYS_THREAD_WINDOW, kind, (uintptr_t) va, bytes,
		       0, NULL) == JOIST_OK ? 0 : -1;
  if (kind < 2 && (bytes == 0 || r != 0))
    {
      __atomic_signal_fence (__ATOMIC_SEQ_CST);
      self->win_va[kind] = 0;
      self->win_n[kind] = 0;
    }
  return r;
}
rtld_hidden_def (__joist_mig_window)

void
__joist_sig_restore (const uint64_t va[2], const uint64_t n[2])
{
  struct joist_thread *self = __joist_thread_self ();
  for (unsigned int k = 0; k < 2; k++)
    if (self->win_va[k] != va[k] || self->win_n[k] != n[k])
      (void) __joist_mig_window (k, (const void *) (uintptr_t) va[k], n[k]);
}
rtld_hidden_def (__joist_sig_restore)

/* The write window's memory (the owner's choice of 2026-11-16): a write
   window must lie in one of the task's regions (0030, 0032), and libc's
   vm_allocate memory is mm's demand-zero pages, no region.  So libc keeps
   one region for every thread's windows, made at the first need: 32 page
   tables (64 MiB, JW_PAGES) held in its address table (vm_allocate never
   places anything there; vm_deallocate and vm_protect of it are refused),
   then asked of mm (MM_REQ_REGION_NEW, writable; its capability, MAP
   alone, in a pinned name's slot).  It grows by extents of zeroed pages
   (MM_REQ_REGION_GROW), each mapped writable by the task itself
   (region_map), doubling (joist-winmem.h), only as far as a call needs;
   pages stay mapped once grown.  A call's window is a run of whole pages
   of the mapped part, first fit (joist-winmem.c), given back after the
   call.  One lock over it all, held across mm's requests: a call that
   needs the region grown waits for it either way.

   NULL when mm refuses (the region, an extent), when the region is full,
   or when as many slices are out as there may be: the stub then offers no
   window (in line, or MIG_ARRAY_TOO_LARGE past the message), as before.
   A refused request is asked again at the next need; an extent mm grew
   but the kernel refused to map stops the region's growth for good (its
   pages are mm's, counted against the task, until the task ends).

   fork: mm gives a fork's child its parent's regions, copied, at the same
   slots (0030), and the child's libc has its parent's table, address
   table and names, so this state holds in the child as it is; the slices
   other threads had out at the fork are never given back there (their
   threads aren't in the child): at most JW_RUNS - 1 slices' pages.  fork
   is refused in Phase 5 (_Fork.c); Phase 7's must take this lock across
   it, as it takes libc's others.  */

#include "joist-winmem.c"

#define JOIST_SYS_REGION_MAP	82
#define JOIST_MM_REGION_NEW	0x10009u
#define JOIST_MM_REGION_GROW	0x1000au
#define JOIST_MM_W		1u	/* mm's MM_W, the kernel's JOIST_MAP_W */
#define WIN_TABLE		512u	/* pages a page table maps */
#define WIN_PAGE_SHIFT		12

_Static_assert (JW_PAGES == 32u * WIN_TABLE,
		"the window region: 32 page tables");

static struct jw_table win;
static uint64_t win_first;	/* the region's first page: 0 until made */
static uint32_t win_slot;	/* the name holding its capability */
static int win_stuck;		/* an extent left unmapped: no more growth */
__libc_lock_define_initialized (static, win_lock)

/* region_map (82): pages [PAGE, PAGE + N) of extent EXT at virtual page
   VA, with PERMS (VA's in R8, the permissions in R9).  */
static uint64_t
region_map (uint32_t slot, uint64_t ext, uint64_t page, uint64_t n,
	    uint64_t va, uint64_t perms)
{
  register uint64_t r10 __asm__ ("r10") = n;
  register uint64_t r8 __asm__ ("r8") = va;
  register uint64_t r9 __asm__ ("r9") = perms;
  uint64_t rax = JOIST_SYS_REGION_MAP, rdi = slot, rsi = ext, rdx = page;
  __asm__ volatile ("syscall"
		    : "+a" (rax), "+D" (rdi), "+S" (rsi), "+d" (rdx),
		      "+r" (r10), "+r" (r8), "+r" (r9)
		    :
		    : "rcx", "r11", "r12", "r13", "r14", "r15", "memory");
  return rax;
}

/* A request to mm: its result (mm's, or -1 if the kernel refused the
   Call); its reply's second word in *R1.  */
static int
win_mm (uint64_t req, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t *r1)
{
  uint64_t msg[4] = { req, a1, a2, a3 };
  if (__joist_call (JOIST_MM_SLOT, msg, JOIST_FOREVER) != JOIST_OK)
    return -1;
  if (r1 != NULL)
    *r1 = msg[1];
  return msg[0] > INT32_MAX ? -1 : (int) msg[0];
}

/* The region, made if it isn't yet: 0, or -1 (nothing kept).  */
static int
win_region (void)
{
  if (win_first != 0)
    return 0;
  uint64_t first;
  struct jv_table *vt = __joist_vm_lock ();
  int e = __jv_hold (vt, JW_PAGES, WIN_TABLE, &first);
  __joist_vm_unlock ();
  if (e != JV_OK)
    return -1;
  uint32_t slot = 0;
  struct jn_table *t = __joist_ports_lock ();
  int ok = __jn_pinned (t, &slot) == JN_OK;
  __joist_ports_unlock ();
  ok = ok && win_mm (JOIST_MM_REGION_NEW, first,
		     (JW_PAGES / WIN_TABLE) | JOIST_MM_W << 8, slot, NULL) == 0;
  if (!ok)
    {
      /* mm puts the capability in the slot only when it made the region:
	 the name is empty, given back as it is.  */
      if (slot != 0)
	{
	  t = __joist_ports_lock ();
	  __jn_unpin (t, slot);
	  __joist_ports_unlock ();
	}
      vt = __joist_vm_lock ();
      (void) __jv_unhold (vt, first);
      __joist_vm_unlock ();
      return -1;
    }
  __jw_init (&win);
  win_slot = slot;
  win_first = first;
  return 0;
}

/* The next extent grown by mm and mapped here, writable, a page table at
   a time (a mapping can't cross one): 0, or -1.  */
static int
win_grow (void)
{
  uint32_t n = __jw_extent_pages (&win);
  uint64_t ext = 0;
  if (n == 0 || win_stuck
      || win_mm (JOIST_MM_REGION_GROW, win_slot, n, 0, &ext) != 0)
    return -1;
  uint64_t va = win_first + win.mapped;
  for (uint32_t at = 0; at < n;)
    {
      uint32_t k = WIN_TABLE - (uint32_t) ((va + at) % WIN_TABLE);
      if (k > n - at)
	k = n - at;
      if (region_map (win_slot, ext, at, k, va + at, JOIST_MM_W) != JOIST_OK)
	{
	  win_stuck = 1;
	  return -1;
	}
      at += k;
    }
  return __jw_grow (&win, n) == JW_OK ? 0 : -1;
}

/* The IPC buffers' region (above, at __joist_ipc_make; ipc_lock held):
   one page table's range held in libc's address table and a region of
   mm's there, made at the first need; each call grows it by its next
   extent (IPC_FIRST pages twice, then doubling: 8 extents, the 512
   pages), mapped writable here, its first page in *VA and its pages in
   *N.  0, or -1: mm refused (asked again at the next need) or the region
   is full or stuck (an extent the kernel wouldn't map).  */
#define IPC_FIRST	4u
#define IPC_EXTENTS	8u
_Static_assert (IPC_FIRST << (IPC_EXTENTS - 1) == WIN_TABLE,
		"the IPC region: its extents (4, 4, 8, ... 256) fill one table");
static uint64_t ipc_first;	/* the region's first page: 0 until made */
static uint32_t ipc_slot;	/* its capability's name */
static uint32_t ipc_ext;	/* extents grown */
static uint32_t ipc_mapped;	/* pages mapped */
static int ipc_stuck;

static int
ipc_region_grow (uint64_t *va, uint32_t *n)
{
  if (ipc_stuck || ipc_ext == IPC_EXTENTS)
    return -1;
  if (ipc_slot == 0)
    {
      uint64_t first;
      struct jv_table *vt = __joist_vm_lock ();
      int e = __jv_hold (vt, WIN_TABLE, WIN_TABLE, &first);
      __joist_vm_unlock ();
      if (e != JV_OK)
	{
	  ipc_stuck = 1;
	  return -1;
	}
      uint32_t slot = 0;
      struct jn_table *t = __joist_ports_lock ();
      int ok = __jn_pinned (t, &slot) == JN_OK;
      __joist_ports_unlock ();
      ok = ok && win_mm (JOIST_MM_REGION_NEW, first, 1u | JOIST_MM_W << 8,
			 slot, NULL) == 0;
      if (!ok)
	{
	  if (slot != 0)
	    {
	      t = __joist_ports_lock ();
	      __jn_unpin (t, slot);
	      __joist_ports_unlock ();
	    }
	  vt = __joist_vm_lock ();
	  (void) __jv_unhold (vt, first);
	  __joist_vm_unlock ();
	  ipc_stuck = 1;	/* vm_allocate's pages from now on */
	  return -1;
	}
      ipc_first = first;
      ipc_slot = slot;
    }
  uint32_t k = ipc_ext < 2 ? IPC_FIRST : IPC_FIRST << (ipc_ext - 1);
  uint64_t ext = 0;
  if (win_mm (JOIST_MM_REGION_GROW, ipc_slot, k, 0, &ext) != 0)
    return -1;
  if (region_map (ipc_slot, ext, 0, k, ipc_first + ipc_mapped, JOIST_MM_W)
      != JOIST_OK)
    {
      ipc_stuck = 1;
      return -1;
    }
  *va = (ipc_first + ipc_mapped) << WIN_PAGE_SHIFT;
  *n = k;
  ipc_mapped += k;
  ipc_ext++;
  return 0;
}

void *
__joist_mig_window_allocate (size_t bytes)
{
  if (bytes == 0 || bytes > (size_t) JW_PAGES << WIN_PAGE_SHIFT)
    return NULL;
  uint32_t pages = (uint32_t) ((bytes + (1u << WIN_PAGE_SHIFT) - 1)
			       >> WIN_PAGE_SHIFT);
  void *p = NULL;
  uint32_t grow = 0, g = 0, at;
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (win_lock);
  if (win_region () == 0 && __jw_plan (&win, pages, &grow) == JW_OK)
    {
      while (g < grow && win_grow () == 0)
	g++;
      if (g == grow && __jw_take (&win, pages, &at) == JW_OK)
	p = (void *) (uintptr_t) ((win_first + at) << WIN_PAGE_SHIFT);
    }
  __libc_lock_unlock (win_lock);
  __joist_crit_leave (self);
  return p;
}
rtld_hidden_def (__joist_mig_window_allocate)

void
__joist_mig_window_free (void *p, size_t bytes)
{
  if (p == NULL || bytes == 0)
    return;
  uint64_t page = (uintptr_t) p >> WIN_PAGE_SHIFT;
  uint32_t pages = (uint32_t) ((bytes + (1u << WIN_PAGE_SHIFT) - 1)
			       >> WIN_PAGE_SHIFT);
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (win_lock);
  if (win_first != 0 && page >= win_first && page - win_first < JW_PAGES)
    (void) __jw_give (&win, (uint32_t) (page - win_first), pages);
  __libc_lock_unlock (win_lock);
  __joist_crit_leave (self);
}
rtld_hidden_def (__joist_mig_window_free)

static int
reply_copy (uint64_t nr, uint64_t off, uintptr_t va, size_t bytes,
	    size_t *done)
{
  struct joist_thread *self = __joist_thread_self ();
  uint32_t reply = self->reply_saved ? self->reply_obj : JOIST_SLOT_NONE32;
  uint64_t n = 0;
  uint64_t e = JOIST_E_RANGE;
  for (unsigned int i = 0; i < JOIST_TOUCH_TRIES && e == JOIST_E_RANGE; i++)
    {
      if (nr == JOIST_SYS_REPLY_READ)
	__joist_touch ((void *) va, bytes);	/* after a fork (joist-sys.h) */
      else if (i > 0)
	break;			/* (a write into the reply: no touch to make) */
      e = __joist_sys (nr, reply, off, va, bytes, &n);
    }
  *done = e == JOIST_OK ? (size_t) n : 0;
  return e == JOIST_OK ? 0 : -1;
}

int
__joist_mig_reply_read (uint64_t off, void *dst, size_t bytes, size_t *done)
{
  return reply_copy (JOIST_SYS_REPLY_READ, off, (uintptr_t) dst, bytes,
		     done);
}
rtld_hidden_def (__joist_mig_reply_read)

int
__joist_mig_reply_write (uint64_t off, const void *src, size_t bytes,
			 size_t *done)
{
  return reply_copy (JOIST_SYS_REPLY_WRITE, off, (uintptr_t) src, bytes,
		     done);
}
rtld_hidden_def (__joist_mig_reply_write)

/* ---- the main arena's break in a region (Phase 5 step 11) ----

   The owner's choice of 2026-11-18: malloc's main arena (MORECORE: brk and
   sbrk, brk.c) in one region from mm, as 0030 and 0031 meant (step 7's
   design item 6); the thread arenas keep mmap (each is a 64 MiB heap
   aligned to 64 MiB, a region's most). Its range, 4 page tables (8 MiB),
   is held in libc's address table from start-up (so sbrk (0) has an
   address, and vm_allocate never places anything there); the region is
   made from mm at the first growth and grown by doubling extents (64 KiB,
   64 KiB, 128 KiB, ... 4 MiB: 8 MiB in a region's 8), each mapped by the
   task. An extent's frames are taken whole, where Mach's brk takes only
   the pages touched: so the first is small (a first extent of 1 MiB was
   all of hello's tree in the selftests, and its next fault was refused),
   and what is taken is at most twice what the break has reached (the
   owner's choice, 2026-11-18). Pages stay mapped when the break comes back
   down. Past 8 MiB the break refuses, and malloc goes on with mmap, as it
   does whenever sbrk fails.  */

#define BRK_FIRST	16u		/* the first extent's pages: 64 KiB */
#define BRK_PAGES	(BRK_FIRST << 7)	/* 8 extents, 2048 pages: 8 MiB */

_Static_assert (BRK_PAGES % WIN_TABLE == 0,
		"the break's region: whole page tables");

static uint64_t brk_first;	/* the range's first page: 0 if not held */
static uint64_t brk_mapped;	/* pages of it mapped */
static uint32_t brk_slot;	/* the region's name: 0 until made */
static uint32_t brk_ext;	/* extents grown */
static int brk_stuck;		/* mm refused, or a map failed: no more */

int
__joist_brk_hold (uint64_t *lo, uint64_t *hi)
{
  if (brk_first == 0)
    {
      uint64_t first;
      struct jv_table *vt = __joist_vm_lock ();
      int e = __jv_hold (vt, BRK_PAGES, WIN_TABLE, &first);
      __joist_vm_unlock ();
      if (e != JV_OK)
	return -1;
      brk_first = first;
    }
  *lo = brk_first << WIN_PAGE_SHIFT;
  *hi = (brk_first + BRK_PAGES) << WIN_PAGE_SHIFT;
  return 0;
}
rtld_hidden_def (__joist_brk_hold)

/* The region, made if it isn't yet: 0, or -1.  */
static int
brk_region (void)
{
  if (brk_slot != 0)
    return 0;
  uint32_t slot = 0;
  struct jn_table *t = __joist_ports_lock ();
  int ok = __jn_pinned (t, &slot) == JN_OK;
  __joist_ports_unlock ();
  ok = ok && win_mm (JOIST_MM_REGION_NEW, brk_first,
		     (BRK_PAGES / WIN_TABLE) | JOIST_MM_W << 8, slot, NULL) == 0;
  if (!ok)
    {
      if (slot != 0)
	{
	  t = __joist_ports_lock ();
	  __jn_unpin (t, slot);
	  __joist_ports_unlock ();
	}
      brk_stuck = 1;
      return -1;
    }
  brk_slot = slot;
  return 0;
}

int
__joist_brk_grow (uint64_t end, uint64_t *mapped)
{
  if (brk_first == 0 || brk_stuck)
    return -1;
  uint64_t want = ((end + (1u << WIN_PAGE_SHIFT) - 1) >> WIN_PAGE_SHIFT);
  if (want < brk_first || want - brk_first > BRK_PAGES)
    return -1;
  want -= brk_first;
  if (want > brk_mapped && brk_region () != 0)
    return -1;
  while (brk_mapped < want)
    {
      uint64_t n = brk_ext == 0 ? BRK_FIRST : (uint64_t) BRK_FIRST << (brk_ext - 1);
      if (n > BRK_PAGES - brk_mapped)
	n = BRK_PAGES - brk_mapped;
      uint64_t ext = 0;
      if (n == 0 || win_mm (JOIST_MM_REGION_GROW, brk_slot, n, 0, &ext) != 0)
	{
	  brk_stuck = 1;
	  return -1;
	}
      uint64_t va = brk_first + brk_mapped;
      for (uint64_t at = 0; at < n;)
	{
	  uint64_t k = WIN_TABLE - (va + at) % WIN_TABLE;
	  if (k > n - at)
	    k = n - at;
	  if (region_map (brk_slot, ext, at, k, va + at, JOIST_MM_W) != JOIST_OK)
	    {
	      brk_stuck = 1;
	      return -1;
	    }
	  at += k;
	}
      brk_mapped += n;
      brk_ext++;
    }
  *mapped = (brk_first + brk_mapped) << WIN_PAGE_SHIFT;
  return 0;
}
rtld_hidden_def (__joist_brk_grow)

/* fork (Phase 7 step 6, the design's item 4), in the child, its one
   thread, before anything else.  The locks as new (no thread holds one:
   _Fork stopped none inside a critical section, and none is left but
   this one).  The regions' names, which mm gave the child at the same
   slots (0030), put in KEEP (at most 3): how many.  */
int
__joist_mig_fork_child (uint32_t *keep)
{
  __libc_lock_init (ipc_lock);
  __libc_lock_init (win_lock);
  int n = 0;
  if (win_first != 0)
    keep[n++] = win_slot;
  if (brk_slot != 0)
    keep[n++] = brk_slot;
  if (ipc_slot != 0)
    keep[n++] = ipc_slot;
  return n;
}
rtld_hidden_def (__joist_mig_fork_child)

#endif
