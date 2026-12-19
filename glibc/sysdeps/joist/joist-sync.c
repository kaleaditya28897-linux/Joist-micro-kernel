/* Threads' notifications and the futex queues on them: Mach's gsync calls
   on Joist (Phase 5 step 7, the design's items 5 and 7).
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

/* One in a program, as the name table (joist-ports.h): ld.so's if it is
   dynamic, libc.a's if static.  The futex queues (joist-gsync.c) are
   included here, their environment given below: a notification handle is
   the slot of a capability to signal it in its high half, the slot of one
   to wait on in its low.  */

#include "joist-ports.h"
#include "joist-sys.h"
#include "joist-thread.h"
#include <tls.h>
#include <mach.h>
#include <lowlevellock.h>
#include <libc-lock.h>

#if !(defined SHARED && IS_IN (libc))

/* 16 buckets: 32 names and 16 objects of the task's, made once.  */
#define JG_BUCKETS 16u
/* A bucket's lock, a critical section of the calling thread's (Phase 7
   step 3): its record, as for every Joist lock.  */
#define JG_CRIT_ENTER() __joist_crit_enter (__joist_thread_self ())
#define JG_CRIT_LEAVE() __joist_crit_leave (__joist_thread_self ())
#define JG_WAIT_ENTER() __joist_wait_enter (__joist_thread_self ())
#define JG_WAIT_LEAVE() __joist_wait_leave (__joist_thread_self ())
#include "joist-gsync.c"

#define JOIST_SYS_SIGNAL	14
#define JOIST_SYS_WAIT		15
#define JOIST_SYS_CLOCK		56
#define JOIST_OBJ_NOTIFICATION	2
#define JOIST_E_TIMEOUT		9
#define JOIST_E_STATE		13
#define JOIST_E_ABORTED		14
#define JOIST_SYS_REPLY_SAVE	17
#define JOIST_OBJ_REPLY		5

struct joist_thread __joist_thread0 = { .self = JOIST_SLOT_THREAD };
rtld_hidden_data_def (__joist_thread0)

static struct jg_table table;
static int table_ready;		/* atomic: 1 once the buckets are made */

/* A pinned name for libc's own capability.  */
static int
pinned (uint32_t *name)
{
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_pinned (t, name);
  __joist_ports_unlock ();
  return r;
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

/* A notification in a new name, and NBITS badged capabilities to signal
   it (bit i in SIG[i]): 0, or KERN_RESOURCE_SHORTAGE (nothing kept).  */
static int
make_notification (uint32_t *recv, uint32_t sig[], unsigned int nbits)
{
  uint32_t r = 0, s[2] = { 0, 0 };
  int ok = pinned (&r) == JN_OK
	   && __joist_sys (JOIST_SYS_OBJ_CREATE, JOIST_OBJ_NOTIFICATION, r, 0,
			   0, NULL) == JOIST_OK;
  for (unsigned int i = 0; ok && i < nbits; i++)
    ok = pinned (&s[i]) == JN_OK
	 && __joist_sys (JOIST_SYS_CAP_MINT, r, s[i], JOIST_R_SEND,
			 1ull << i, NULL) == JOIST_OK;
  if (!ok)
    {
      for (unsigned int i = 0; i < nbits; i++)
	unpin (s[i]);
      unpin (r);
      return KERN_RESOURCE_SHORTAGE;
    }
  *recv = r;
  for (unsigned int i = 0; i < nbits; i++)
    sig[i] = s[i];
  return 0;
}

int
__joist_thread_make (struct joist_thread *t, uint32_t self)
{
  uint32_t recv, sig[2];
  int r = make_notification (&recv, sig, 2);
  if (r != 0)
    return r;
  t->self = self;
  t->recv = recv;
  t->sig_gsync = sig[0];
  t->sig_htl = sig[1];
  t->kept = 0;
  __jg_waiter_init (&t->waiter, (uint64_t) sig[0] << 32 | recv);
  return 0;
}
rtld_hidden_def (__joist_thread_make)

/* Its names under one lock: a wait for the lock needs T whole when T is
   the calling thread's own (pt-thread-terminate.c).  Its reply object
   too: a reply still saved there wakes its caller (E_PEER) as it goes.  */
static void
thread_free_locked (struct jn_table *tab, struct joist_thread *t)
{
  uint32_t names[5] = { t->sig_htl, t->sig_gsync, t->sig_wake, t->recv,
			t->reply_obj };
  for (unsigned int i = 0; i < 5; i++)
    if (names[i] != 0)
      {
	(void) __joist_sys (JOIST_SYS_CAP_DELETE, names[i], 0, 0, 0, NULL);
	__jn_unpin (tab, names[i]);
      }
}

void
__joist_thread_free (struct joist_thread *t)
{
  struct jn_table *tab = __joist_ports_lock ();
  thread_free_locked (tab, t);
  __joist_ports_unlock ();
  t->recv = t->sig_gsync = t->sig_htl = t->sig_wake = 0;
  t->reply_obj = t->reply_saved = 0;
}
rtld_hidden_def (__joist_thread_free)

/* The same for an ending thread's own record T, and its thread
   capability THREAD's name forgotten (__joist_thread_forget's result),
   under ONE hold of the names lock, the last lock the thread takes
   (pt-thread-terminate.c); with KEEP, the name is only looked up.  T is whole until the lock is held: the wait
   for it is on T's notification.  A thread that waited for a lock after
   its notification was given back made another (a wait does, for a
   record that has none: __joist_gsync_wait_call), which nothing gave
   back; and making it takes the names lock, so a wait for that lock made
   one more at each turn of its own wait (seen: Phase 7 step 5's faults
   found in review: 224 notifications left by 52 ending threads, 4 CPUs;
   the program's quota of objects ran out and pthread_create was refused).
   After it the thread waits for nothing: the unlock wakes, and the
   section's end polls the signal thread if the thread was marked, a Call
   on registers alone.  */
kern_return_t
__joist_thread_free_last (struct joist_thread *t, thread_t thread, int keep)
{
  struct jn_table *tab = __joist_ports_lock ();
  uint32_t type;
  thread_free_locked (tab, t);
  int known = __jn_type (tab, thread, &type) == JN_OK;
  /* KEEP (Phase 7 step 5, part 2): the name stays taken, with the
     thread's scheduling context in the list of kept ones, until the slot
     is known to be empty (below, at the contexts).  */
  if (known && !keep)
    __jn_unpin (tab, thread);
  /* Gone from T before the lock is let go, as __joist_thread_free
     leaves them: another thread's wake of this one (its record's names)
     must not signal a name that is somebody else's by then.  */
  t->recv = t->sig_gsync = t->sig_htl = t->sig_wake = 0;
  t->reply_obj = t->reply_saved = 0;
  __joist_ports_unlock ();
  return known ? KERN_SUCCESS : KERN_INVALID_ARGUMENT;
}
rtld_hidden_def (__joist_thread_free_last)

static uint64_t
now (void)
{
  uint64_t ns = 0;
  (void) __joist_sys (JOIST_SYS_CLOCK, 0, 0, 0, 0, &ns);
  return ns;
}

int
__joist_reply_obj_make (struct joist_thread *t)
{
  if (t->reply_obj != 0)
    return 0;
  uint32_t r = 0;
  if (pinned (&r) != JN_OK)
    return -1;
  if (__joist_sys (JOIST_SYS_OBJ_CREATE, JOIST_OBJ_REPLY, r, 0, 0, NULL)
      != JOIST_OK)
    {
      unpin (r);
      return -1;
    }
  t->reply_obj = r;
  return 0;
}
rtld_hidden_def (__joist_reply_obj_make)

/* The kernel refused the calling thread T's Wait (JOIST_E_STATE) because
   T holds the reply capability of a call it serves (I10: a Wait with no
   end would strand the caller).  A server's thread waits for locks,
   conditions and sleeps as it serves, as on Mach, so the capability moves
   into T's reply object, and the call's answer goes through it
   (joist-mig.c's server_ipc): 0, and the wait is tried again; or -1 (none
   held, or no object), and the refusal stands.

   The object is made before (__joist_reply_obj_make, at the thread's
   plain receive), never here: this runs inside a wait, maybe for the
   names lock, which making it takes; a second wait for a lock inside the
   first, on the thread's one futex queue entry, loses the first's
   wake-up (the thread then waits for ever: seen as a hang of the pool's
   thread in pthread_create, 2 CPUs).  No lock and no wait here.  */
static int
reply_save (struct joist_thread *t)
{
  if (t->reply_saved || t->reply_obj == 0)
    return -1;			/* refused for another reason, or no object */
  if (__joist_sys (JOIST_SYS_REPLY_SAVE, t->reply_obj, 0, 0, 0, NULL)
      != JOIST_OK)
    return -1;
  t->reply_saved = 1;
  return 0;
}

/* A thread's wait on its own notification (Phase 7 step 5): the kernel's
   Wait, from a stub whose places the signal thread knows.  MARK (the
   thread's crit_pending while its waiter is in a futex queue and the
   wait's end would act on the mark: __joist_thread_wait; a zero
   otherwise) is looked at just before the call: set, there is no wait
   and the result is "aborted".  A thread stopped between that look and
   the call (__joist_wait_about_to up to __joist_wait_sys) can't see a
   mark set then: the signal thread moves it to __joist_wait_in_trap
   itself, with that result (joist-intr.c's __joist_sig_prepare; as
   joist-mig.c's joist_call).  */
extern uint64_t joist_wait_call (uint32_t recv, uint64_t timeout,
				 uint64_t *bits, const uint32_t *mark)
  attribute_hidden;
extern const char __joist_wait_about_to[] attribute_hidden;
extern const char __joist_wait_sys[] attribute_hidden;
extern const char __joist_wait_in_trap[] attribute_hidden;
__asm__ (".text\n"
	 ".type joist_wait_call, @function\n"
	 ".hidden joist_wait_call\n"
	 "joist_wait_call:\n"
	 "	pushq %rbx\n"
	 "	pushq %rbp\n"
	 "	pushq %r12\n"
	 "	pushq %r13\n"
	 "	pushq %r14\n"
	 "	pushq %r15\n"
	 "	movq %rdx, %rbx\n"		/* &bits */
	 "	movq %rcx, %rbp\n"		/* the mark (the call clobbers rcx) */
	 "	xorl %edx, %edx\n"
	 "	xorl %r10d, %r10d\n"
	 "	xorl %r8d, %r8d\n"
	 "	xorl %r9d, %r9d\n"
	 "	movl $15, %eax\n"		/* JOIST_SYS_WAIT */
	 ".hidden __joist_wait_about_to\n"
	 "__joist_wait_about_to:\n"
	 "	cmpl $0, (%rbp)\n"
	 "	jne 2f\n"
	 ".hidden __joist_wait_sys\n"
	 "__joist_wait_sys:\n"
	 "	syscall\n"
	 ".hidden __joist_wait_in_trap\n"
	 "__joist_wait_in_trap:\n"
	 "	movq %rdx, (%rbx)\n"
	 "	popq %r15\n"
	 "	popq %r14\n"
	 "	popq %r13\n"
	 "	popq %r12\n"
	 "	popq %rbp\n"
	 "	popq %rbx\n"
	 "	ret\n"
	 "2:	movl $14, %eax\n"		/* JOIST_E_ABORTED */
	 "	xorl %edx, %edx\n"
	 "	jmp __joist_wait_in_trap\n"
	 ".size joist_wait_call, .-joist_wait_call\n");
_Static_assert (JOIST_SYS_WAIT == 15 && JOIST_E_ABORTED == 14,
		"joist_wait_call's numbers");

void
__joist_wait_intr_pcs (uintptr_t pc[3])
{
  pc[0] = (uintptr_t) __joist_wait_about_to;
  pc[1] = (uintptr_t) __joist_wait_sys;
  pc[2] = (uintptr_t) __joist_wait_in_trap;
}
rtld_hidden_def (__joist_wait_intr_pcs)

int
__joist_thread_wait (struct joist_thread *t, uint64_t bit, uint64_t timeout)
{
  static const uint32_t no_mark;
  if (t->kept & bit)
    {
      t->kept &= ~bit;
      return 0;
    }
  uint64_t deadline = JG_FOREVER;
  if (timeout != JG_FOREVER)
    {
      uint64_t n = now ();
      deadline = timeout < JG_FOREVER - n ? n + timeout : JG_FOREVER - 1;
    }
  for (;;)
    {
      uint64_t left = JG_FOREVER;
      if (deadline != JG_FOREVER)
	{
	  uint64_t n = now ();
	  if (n >= deadline)
	    return 1;
	  left = deadline - n;
	}
      uint64_t bits = 0;
      /* The mark is looked at only when the end of this wait would act on
	 it: the waiter in a futex queue, and the thread in no critical
	 section and no Call's region (the test __joist_wait_leave makes,
	 which then clears the mark and polls).  A wait for a Joist lock is
	 inside a critical section (the names lock's inside a Call's region
	 too): a mark set there stays set until the section ends, so a wait
	 that looked at it returned "aborted" at once, each time it was made
	 again, until the lock was free: a marked thread span where it
	 should have waited, and kept a holder of lower priority on the same
	 CPU from ever running (found in review, 2026-12-13).  Such a wait
	 looks at nothing and is ended by nothing: the signal thread only
	 marks a thread in a critical section (__joist_sig_prepare), and the
	 mark is acted on when the count reaches 0 (__joist_crit_leave, or
	 the region's end).  The three are the thread's own, written by it
	 alone, so they are as read here when the stub looks at the mark.  */
      int look = t->in_wait != 0 && t->crit == 0 && t->in_ipc == 0;
      uint64_t e = joist_wait_call (t->recv, left, &bits,
				    look ? &t->crit_pending : &no_mark);
      if (e == JOIST_E_STATE && reply_save (t) == 0)
	continue;		/* serving a call: its reply saved, again */
      if (e == JOIST_E_ABORTED)
	return 2;		/* thread_abort (a suspend never aborts) */
      if (e != JOIST_OK)
	return 1;		/* E_TIMEOUT; anything else ends it too */
      t->kept |= bits & ~bit;
      if (bits & bit)
	return 0;
    }
}
rtld_hidden_def (__joist_thread_wait)

void
__joist_thread_signal (const struct joist_thread *t, uint64_t bit)
{
  uint32_t s = bit == JOIST_BIT_HTL ? t->sig_htl : t->sig_gsync;
  (void) __joist_sys (JOIST_SYS_SIGNAL, s, 0, 0, 0, NULL);
}
rtld_hidden_def (__joist_thread_signal)

/* The futex queues' environment (joist-gsync.h).  */

void
__joist_gsync_signal (uint64_t notif)
{
  (void) __joist_sys (JOIST_SYS_SIGNAL, notif >> 32, 0, 0, 0, NULL);
}

int
__joist_gsync_wait (uint64_t notif, uint64_t timeout)
{
  uint32_t recv = (uint32_t) notif;
  struct joist_thread *self = __joist_thread_self ();
  if (recv == self->recv)
    /* Its own: the futex queues' bit, htl's kept for it.  */
    return __joist_thread_wait (self, JOIST_BIT_GSYNC, timeout);
  /* A bucket's lock: its one bit (a server's reply saved first, as
     above).  */
  uint64_t bits;
  uint64_t e = __joist_sys (JOIST_SYS_WAIT, recv, timeout, 0, 0, &bits);
  if (e == JOIST_E_STATE && reply_save (self) == 0)
    e = __joist_sys (JOIST_SYS_WAIT, recv, timeout, 0, 0, &bits);
  /* Aborted: 2, and bucket_lock waits again.  */
  return e == JOIST_E_ABORTED ? JOIST_WAIT_ABORTED : e != JOIST_OK;
}

/* A thread lowered its count to 0 with the mark set (joist-thread.h): a
   signal came for it while it held a Joist lock, or while it was in a
   Call the signal thread could not end (hurdsig.c), and waits in its
   sigstate.  The mark is cleared and counted, then libc's hook polls the
   signal thread (Phase 7 step 5: msg_sig_post with signal 0, what the
   Hurd's _hurd_critical_section_unlock does), which delivers what is
   pending now: the thread holds no Joist lock here, so the poll's own RPC
   and the handler's are safe.  A program with no signal thread has no
   hook.  It runs as the last lock is let go, anywhere a Joist lock is
   taken.  */
void (*__joist_crit_hook) (void);
rtld_hidden_data_def (__joist_crit_hook)

void
__joist_crit_pending (struct joist_thread *t)
{
  __joist_crit_clear (t);
  void (*hook) (void) = __joist_crit_hook;
  if (hook != NULL)
    hook ();
}
rtld_hidden_def (__joist_crit_pending)

/* T's capability to signal JOIST_BIT_SIGWAKE (Phase 7 step 5): minted
   from its notification at its first need, kept until the thread ends.  */
uint32_t
__joist_thread_sigwake (struct joist_thread *t)
{
  if (t->sig_wake != 0)
    return t->sig_wake;
  if (t->recv == 0 && __joist_thread_make (t, t->self) != 0)
    return 0;
  uint32_t s = 0;
  if (pinned (&s) != JN_OK)
    return 0;
  if (__joist_sys (JOIST_SYS_CAP_MINT, t->recv, s, JOIST_R_SEND,
		   JOIST_BIT_SIGWAKE, NULL) != JOIST_OK)
    {
      unpin (s);
      return 0;
    }
  t->sig_wake = s;
  return s;
}
rtld_hidden_def (__joist_thread_sigwake)

uint64_t
__joist_gsync_now (void)
{
  return now ();
}

/* Scheduling contexts terminated threads left (pt-thread-terminate.c):
   a thread can't delete its own and go on (the kernel frees a context
   with its last capability, and a thread with none never runs again), so
   it leaves it here, and the next thread started takes it
   (pt-thread-start.c).

   Phase 7 step 5, part 2: the list has room for every context there is,
   and none is ever deleted.  It held 16 before, and a thread that found
   it full deleted its own context: it stopped there for good, in the
   middle of its end, with its kernel thread, its notification, its names
   and its IPC buffer (seen: of 5 000 threads made and ended a few at a
   time, some 75 to 100 stopped so, until the kernel had no thread left;
   the list fills because a thread started while the last one is still
   ending can't have that one's context yet, and made a new one).  Nobody
   in the task can tell when an ending thread is gone, so nobody can
   delete what it left either: the contexts kept are as many as the most
   threads the program had at once, as its signal states are, 8 bytes and
   one kernel object each.  The room is made by the thread that makes a
   context (__joist_sc_need, __joist_sc_grow: it can allocate; an ending
   thread can't be refused).

   With each context stays the name of its thread's capability, still
   taken in the names table.  The thread used to forget its name before
   the delete that ends it (it can do nothing after): for those few
   instructions the name was free in the table and its slot still full in
   the kernel, and whoever was given the name meanwhile was refused there
   (seen: one pthread_create in some thousands EAGAIN, 4 CPUs, threads
   made and ended by four threads at once).  The kernel binds a context
   to a new thread only when its last thread is gone, and a thread of
   libc's is gone when its one capability is deleted: so a bind that
   succeeds says the slot is empty, and the name is freed then
   (pt-thread-start.c).  */
#define KEEP_SC_FIRST 16u
static struct joist_sc_kept kept_first[KEEP_SC_FIRST];
static struct joist_sc_kept *kept_sc = kept_first;
static unsigned int kept_cap = KEEP_SC_FIRST;	/* KEPT_SC's entries */
static unsigned int kept_n;			/* those in use */
static unsigned int sc_made;			/* contexts there are */
__libc_lock_define_initialized (static, sc_lock)

/* sc_lock: a critical section (Phase 7 step 3), as every Joist lock.  */
uint32_t
__joist_sc_reuse (uint32_t *thread)
{
  uint32_t sc = 0;
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (sc_lock);
  if (kept_n != 0)
    {
      /* The one kept longest: its thread is the likeliest to be gone.  */
      sc = kept_sc[0].sc;
      *thread = kept_sc[0].thread;
      kept_sc[0] = kept_sc[--kept_n];
    }
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
  return sc;
}
rtld_hidden_def (__joist_sc_reuse)

void
__joist_sc_keep (uint32_t sc, uint32_t thread)
{
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (sc_lock);
  /* (Room for each was made when it was: a context with none, which
     can't be, is left as it is, one object and a name lost; never
     deleted, which would stop its thread.)  */
  if (kept_n < kept_cap)
    kept_sc[kept_n++] = (struct joist_sc_kept) { sc, thread };
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
}
rtld_hidden_def (__joist_sc_keep)

/* A context is about to be made: 0 if the list has room for it (it is
   counted), else the entries the list should have, for __joist_sc_grow.  */
unsigned int
__joist_sc_need (void)
{
  unsigned int want = 0;
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (sc_lock);
  if (sc_made < kept_cap)
    sc_made++;
  else
    want = kept_cap * 2;
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
  return want;
}
rtld_hidden_def (__joist_sc_need)

/* ARRAY, of CAP entries (the caller's, from malloc), becomes the list if
   it is larger than the list is: what the caller is to free (the old
   list, ARRAY itself if another thread was first, or NULL: the first
   list is no allocation).  */
struct joist_sc_kept *
__joist_sc_grow (struct joist_sc_kept *array, unsigned int cap)
{
  struct joist_sc_kept *old = array;
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (sc_lock);
  if (cap > kept_cap)
    {
      for (unsigned int i = 0; i < kept_n; i++)
	array[i] = kept_sc[i];
      old = kept_sc == kept_first ? NULL : kept_sc;
      kept_sc = array;
      kept_cap = cap;
    }
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
  return old;
}
rtld_hidden_def (__joist_sc_grow)

/* A context counted by __joist_sc_need wasn't made after all.  */
void
__joist_sc_unmade (void)
{
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (sc_lock);
  sc_made--;
  __libc_lock_unlock (sc_lock);
  __joist_crit_leave (self);
}
rtld_hidden_def (__joist_sc_unmade)

int
__joist_sync_init (void)
{
  if (atomic_load_acquire (&table_ready))
    return 0;
  /* Before the second thread: nothing races here (joist-thread.h).  */
  uint64_t notifs[JG_BUCKETS];
  for (unsigned int i = 0; i < JG_BUCKETS; i++)
    {
      uint32_t recv, sig;
      if (make_notification (&recv, &sig, 1) != 0)
	return KERN_RESOURCE_SHORTAGE;	/* those made stay, for a retry */
      notifs[i] = (uint64_t) sig << 32 | recv;
    }
  __jg_init (&table, notifs);
  atomic_store_release (&table_ready, 1);
  return 0;
}
rtld_hidden_def (__joist_sync_init)

/* fork (Phase 7 step 6, the design's item 4), in the child, its one
   thread SELF (its record reset by _Fork, its names table rewritten):
   what the copy brought of the parent's threads made the child's.  The
   kept contexts are the parent's (their names forgotten with every other
   pinned name: __jn_fork_child), so none is kept; the one context is the
   thread's own.  The thread's notification and its two capabilities made
   again; the futex buckets too if the parent had made them (their queues
   held the parent's threads' waiters).  0, or KERN_RESOURCE_SHORTAGE (the
   child can't go on).  No lock is held: no thread was stopped inside a
   critical section (_Fork), and this is the child's one thread.  */
int
__joist_sync_fork_child (struct joist_thread *self)
{
  __libc_lock_init (sc_lock);
  kept_n = 0;
  sc_made = self->sc != 0;
  int ready = atomic_load_relaxed (&table_ready);
  atomic_store_relaxed (&table_ready, 0);
  if (__joist_thread_make (self, self->self) != 0)
    return KERN_RESOURCE_SHORTAGE;
  return ready ? __joist_sync_init () : 0;
}
rtld_hidden_def (__joist_sync_fork_child)

/* The gsync calls (gnumach.defs), on this task's own addresses.  Before
   the table is made the program has one thread: no lock is contended, so
   a wait returns at once and a wake has no one to wake.  */

#define GSYNC_SHARED	0x01
#define GSYNC_QUAD	0x02
#define GSYNC_TIMED	0x04
#define GSYNC_BROADCAST	0x08
#define GSYNC_MUTATE	0x10

kern_return_t
__joist_gsync_wait_call (mach_port_t task, vm_offset_t addr, unsigned int val1,
			 unsigned int val2, natural_t msec, int flags)
{
  if (task != __mach_task_self () || (flags & GSYNC_SHARED))
    return KERN_INVALID_ARGUMENT;	/* another task's word: Phase 7 */
  if (!atomic_load_acquire (&table_ready))
    return KERN_SUCCESS;
  struct joist_thread *self = __joist_thread_self ();
  if (self->recv == 0 && __joist_thread_make (self, self->self) != 0)
    return KERN_RESOURCE_SHORTAGE;
  int quad = (flags & GSYNC_QUAD) != 0;
  uint64_t expect = quad ? (uint64_t) val2 << 32 | val1 : val1;
  uint64_t timeout = (flags & GSYNC_TIMED)
		     ? (uint64_t) msec * 1000000u : JG_FOREVER;
  uint64_t deadline = JG_FOREVER;
  if (timeout != JG_FOREVER)
    {
      uint64_t n = now ();
      deadline = timeout < JG_FOREVER - n ? n + timeout : JG_FOREVER - 1;
    }
  for (;;)
    {
      int r = __jg_wait (&table, &self->waiter, (const void *) addr, expect,
			 quad, timeout);
      if (r != JG_ABORTED)
	return r == JG_TIMEOUT ? KERN_TIMEDOUT : KERN_SUCCESS;
      /* Aborted (thread_abort; Phase 7 step 3, the design's item 3).  gsync_wait_intr (sem_wait's, RPC_gsync_wait.c): Mach's
	 KERN_INTERRUPTED, the caller's EINTR.  gsync_wait, a lock's: the
	 word checked again and the wait made again, for the time left,
	 never EINTR (Mach's mach_msg retries an interrupted receive the
	 same way: mach/msg.c).  */
      if (flags & JOIST_GSYNC_INTR)
	return KERN_INTERRUPTED;
      if (deadline != JG_FOREVER)
	{
	  uint64_t n = now ();
	  if (n >= deadline)
	    return KERN_TIMEDOUT;
	  timeout = deadline - n;
	}
    }
}
rtld_hidden_def (__joist_gsync_wait_call)

kern_return_t
__joist_gsync_wake_call (mach_port_t task, vm_offset_t addr, unsigned int val,
			 int flags)
{
  if (task != __mach_task_self () || (flags & GSYNC_SHARED))
    return KERN_INVALID_ARGUMENT;
  if (!atomic_load_acquire (&table_ready))
    {
      if (flags & GSYNC_MUTATE)
	atomic_store_release ((unsigned int *) addr, val);
      return KERN_SUCCESS;
    }
  (void) __jg_wake (&table, (const void *) addr, (flags & GSYNC_BROADCAST) != 0,
		    (flags & GSYNC_MUTATE) != 0, val, 0);
  return KERN_SUCCESS;
}
rtld_hidden_def (__joist_gsync_wake_call)

kern_return_t
__joist_gsync_requeue_call (mach_port_t task, vm_offset_t src,
			    vm_offset_t dst, boolean_t wake_one, int flags)
{
  if (task != __mach_task_self () || (flags & GSYNC_SHARED))
    return KERN_INVALID_ARGUMENT;
  if (atomic_load_acquire (&table_ready))
    (void) __jg_requeue (&table, (const void *) src, (const void *) dst,
			 wake_one, (flags & GSYNC_BROADCAST) != 0);
  return KERN_SUCCESS;
}
rtld_hidden_def (__joist_gsync_requeue_call)

#endif
