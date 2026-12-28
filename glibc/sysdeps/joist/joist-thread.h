/* A thread's Joist record (Phase 5 step 7, the design's items 5 and 7).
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

/* Each thread has one notification (the design's item 5) on which it alone
   waits.  Two badged capabilities signal it: bit 0 for the futex queues
   (joist-gsync), bit 1 for htl's block and wake-up (the owner's choice,
   2026-11-06: one notification a thread, two badges).  A wait of one kind
   that gets the other's bit keeps it in KEPT, for the next wait of that
   kind: a notification's bits are cleared when a Wait returns them.

   The record is the last member of the TCB (tls.h); the first thread uses
   __joist_thread0 until its TLS is set up, which copies it into its TCB.  */

#ifndef _JOIST_THREAD_H
#define _JOIST_THREAD_H 1

#include <stdint.h>
#include "joist-gsync.h"

/* The slots start-up fixes (the design's item 8): the task's own
   capability, the first thread's, the bootstrap port, the host's name;
   mm's is 8.  */
#define JOIST_SLOT_TASK		1u
#define JOIST_SLOT_THREAD	2u
#define JOIST_SLOT_BOOTSTRAP	3u
/* The host: a name with no capability (mach_host_self.c).  */
#define JOIST_SLOT_HOST		4u

/* A new thread's scheduling context until start-up gives the task its
   parameters (the design's items 7 and 8): a priority below the root's
   servers', and all of its time.  */
#define JOIST_THREAD_PRIO	100u
#define JOIST_THREAD_PERIOD	10000000u	/* ns: 10 ms, all of it */

#define JOIST_BIT_GSYNC		1u
#define JOIST_BIT_HTL		2u
/* A bit no one signals: a sleep's wait (clock_nanosleep.c), which only
   its time running out or an abort ends.  */
#define JOIST_BIT_SLEEP		4u
/* The signal thread's wake-up of a sigsuspend or sigtimedwait (Phase 7
   step 5; the message the Hurd's sends to ss->suspended).  */
#define JOIST_BIT_SIGWAKE	8u

struct joist_thread
{
  struct jg_waiter waiter;	/* in the futex queues; its notif: below */
  uint32_t self;		/* its own thread capability */
  uint32_t recv;		/* its notification (to wait on), 0 none yet */
  uint32_t sig_gsync;		/* capabilities to signal it, bits 0 and 1 */
  uint32_t sig_htl;
  uint32_t sc;			/* its scheduling context, 0 none of its own */
  uint32_t ipc_on;		/* 1 once it has registered ipc_buf itself */
  uint64_t kept;		/* bits a wait of the other kind took */
  uint64_t *ipc_buf;		/* its IPC buffer (joist-mig.c) */
  /* A server thread that must wait while it serves a call (a lock, a
     condition, a sleep): the kernel refuses a Wait while the thread holds
     the call's reply capability (I10), so the capability is moved into
     the thread's reply object first (reply_save, made at its first need)
     and the answer goes through it (reply_saved, joist-mig.c).  */
  uint32_t reply_obj;		/* its reply object, 0 none yet */
  uint32_t reply_saved;		/* 1: the call it serves is answered there */
  /* Critical sections (Phase 7 step 3, the design's item 1): CRIT counts
     the Joist locks of glibc's (the names table, the futex buckets, the
     IPC buffer pool, the scheduling contexts, mm's view and the windows,
     the break) the thread holds or is taking: raised before each is
     taken, lowered after it is released.  Written by the thread alone;
     read by the signal thread only while the thread is suspended, which
     marks CRIT_PENDING then instead of running a handler, and the thread,
     lowering CRIT to 0, finds the mark and calls __joist_crit_pending.
     No system call: the suspend's entry into the kernel orders the two
     threads' accesses, and a compiler barrier each side of every change
     keeps the lock's own accesses on their side of it.  */
  uint32_t crit;
  uint32_t crit_pending;	/* 1: a signal waits for CRIT to reach 0 */
  uint32_t crit_fired;		/* times __joist_crit_pending ran (tests) */
  /* The port of the interruptible RPC the thread is in (Phase 7 step 3,
     the design's item 2; the Hurd's ss->intr_port): set by
     __joist_mig_intr_call just before its Call, cleared just after; 0 when
     in none.  Phase 7 step 5: only the stubs of the Hurd's interruptible
     interfaces set it (intr-rpc.h), as on the Hurd; the signal thread
     clears it when the signal taken ends the RPC with EINTR (no
     SA_RESTART), and a signal's frame keeps it across the handler.  */
  uint32_t intr_port;
  /* Phase 7 step 5.  The port of the Call the thread is in, whichever
     stub made it (joist-mig.c's mig_call), set just before the Call and
     cleared just after: by it the signal thread knows the thread whose
     own msg_sig_post it is serving.  */
  uint32_t call_port;
  /* 1 while what a Call holds for the thread outside its registers is in
     use: from before the request's words go into the IPC buffer and its
     receive slots are named to the kernel, until the reply's words are
     out of the buffer (joist-mig.c's mig_call).  No handler runs on the
     thread meanwhile (it would use the buffer and the slots for its own
     RPCs): the signal thread, having ended the Call if it is an
     interruptible RPC's, marks CRIT_PENDING, which the names lock mig_call
     takes next finds.  One exception, the thread's own msg_sig_post being
     served, whose reply has no words and no rights: answered, the handler
     run with IN_IPC 0, and sigreturn sets it again.  Written by the
     thread (and by the signal thread while it is suspended).  */
  uint32_t in_ipc;
  /* The thread's two windows as it last set them (thread_window: 0 read,
     1 write; joist-mig.c's __joist_mig_window).  A handler's RPCs set and
     clear them for themselves, so a signal's frame keeps them and
     sigreturn sets them again (__joist_sig_restore).  */
  uint64_t win_va[2];
  uint64_t win_n[2];
  /* The capability that signals JOIST_BIT_SIGWAKE to the thread (minted
     at its first sigsuspend or sigtimedwait; the Hurd's ss->suspended is
     its name while the thread waits): 0 none yet.  */
  uint32_t sig_wake;
  /* Nonzero while the thread's waiter is in a futex queue (joist-gsync.c's
     __jg_wait, from before it queues itself until it is off the queue;
     Phase 7 step 5).  No handler runs on the thread meanwhile: its own
     lock waits would queue the one waiter a second time.  The signal
     thread ends the wait (thread_abort, or the wait's stub moved past its
     call: joist-sync.c) and marks CRIT_PENDING; the wait's end, off the
     queue, finds the mark.  Inside a critical section (a wait for a Joist
     lock) the wait is neither ended nor looks at the mark: the mark waits
     for the section's end (__joist_thread_wait).  (libports' cancel ends
     such a wait as before: it looks at CRIT alone.)  */
  uint32_t in_wait;
  /* 1 from the thread's own _hurd_sigstate_delete on (hurdsig.c; Phase 7
     step 5, part 2), set under the siglock before its signal state leaves
     the list: the thread is ending, and nobody makes it a state again
     (_hurd_thread_sigstate, asked by name by pthread_kill, pthread_cancel
     or libports' cancel, made a second one, on which the signal thread
     could begin a handler on a thread already off its stack).  */
  uint32_t sig_ended;
  /* The name of the thread this thread is making, from __pthread_setup
     until it is in htl's table (__pthread_thread_start) or given up
     (__pthread_thread_terminate), else 0: the one thread not in the table
     for which a signal state is made by name, by this thread alone
     (hurdsig.c's thread_ending).  */
  uint32_t sig_making;
  /* 1 while this thread makes one of glibc's own threads (the signal
     thread, the fault thread, the itimer thread: around its
     pthread_create): the new thread's signal state is made not a receiver
     of the process's signals (pt-sigstate-init.c), so that mark never
     changes on a state already on the list.  */
  uint32_t sig_own_thread;
  /* The message id of this thread's last Call that found its server gone
     (MACH_SEND_INVALID_DEST or MIG_SERVER_DIED: joist-mig.c's mig_call;
     Phase 7 step 8).  The client-recovery module reads it for the class
     of the call that failed (joist-recover.c's __joist_recover).  */
  uint32_t gone_id;
};

/* A thread's signal state, made (if it has none) a receiver of the
   process's signals or not: marked before it is on the list
   (hurdsig.c).  */
struct hurd_sigstate;
extern struct hurd_sigstate *__joist_thread_sigstate_new (unsigned int thread,
							  int rcv);

/* The tests' build (tools/phase7/mutants.sh turns it on; off in every
   other build): each of glibc's own threads that is made late (the fault
   thread, the itimer thread) meets the signal thread at its start.  It
   waits, its signal state's lock not held, for the signal thread to be
   about to look at every state (post_all_pending_signals; 20 ms at most),
   takes its state's lock while the signal thread stands there, lets it
   go on and keeps the lock for 2 ms more: the signal thread is then
   inside _hurd_sigstate_lock of that very state, the mark read, waiting
   for the state's lock.  A mark changed under that lock before it is
   released leaves the global state's lock held for ever, every time (as
   it did by chance once in 25 to 100 boots: p7-trace, 2026-12-24); with
   the mark never changed on a listed state nothing happens.  A pause in
   the starting thread alone does not do it: with the lock held it keeps
   the signal thread in post_signal's search for a receiver, which takes
   the state's own lock, until the mark has changed.  */
/* #define JOIST_SIG_TEST_PAUSE 1 */
#ifdef JOIST_SIG_TEST_PAUSE
/* The starting thread: SS's lock taken as said above.  */
extern void __joist_sig_test_lock (struct hurd_sigstate *ss);
/* ... and after it has released it.  */
extern void __joist_sig_test_unlocked (void);
#endif

/* The mark found: what the Hurd's _hurd_critical_section_unlock does when
   signals are pending (joist-sync.c).  T the calling thread's record.  */
extern void __joist_crit_pending (struct joist_thread *t);
/* One in a program, ld.so's if it is dynamic (joist-ports.h's rule); here,
   before the inline functions below use it.  (The host tests have no
   libc-symbols.h.)  */
#ifdef rtld_hidden_proto
rtld_hidden_proto (__joist_crit_pending)
#endif

/* The mark cleared, the firing counted: what __joist_crit_pending does
   first (and all it does in a program with no signal thread).  */
static inline void __attribute__ ((unused))
__joist_crit_clear (struct joist_thread *t)
{
  __atomic_store_n (&t->crit_pending, 0, __ATOMIC_RELAXED);
  __atomic_store_n (&t->crit_fired, t->crit_fired + 1, __ATOMIC_RELAXED);
}

/* T (the calling thread's record) enters a critical section: before the
   lock is taken.  */
static inline void __attribute__ ((unused))
__joist_crit_enter (struct joist_thread *t)
{
  __atomic_store_n (&t->crit, t->crit + 1, __ATOMIC_RELAXED);
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
}

/* T leaves one: after the lock is released.  At 0 with the mark set, the
   hook, once (it clears the mark); not inside a Call's region (IN_IPC:
   the hook makes a Call of its own), whose end looks at the mark itself
   (joist-mig.c's ipc_leave).  The count is stored before the mark
   is read: a signal thread that suspends T between the two sees 0 and
   doesn't mark; one that suspends it before sees 1 and marks, and T then
   reads the mark.  */
static inline void __attribute__ ((unused))
__joist_crit_leave (struct joist_thread *t)
{
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
  uint32_t n = t->crit - 1;
  __atomic_store_n (&t->crit, n, __ATOMIC_RELAXED);
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
  if (n == 0 && __atomic_load_n (&t->crit_pending, __ATOMIC_RELAXED)
      && t->in_ipc == 0 && t->in_wait == 0)
    __joist_crit_pending (t);
}

/* T's waiter goes into a futex queue, and is out of it (IN_WAIT, above):
   at its end the mark is looked at, as at a critical section's.  */
static inline void __attribute__ ((unused))
__joist_wait_enter (struct joist_thread *t)
{
  __atomic_store_n (&t->in_wait, 1, __ATOMIC_RELAXED);
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
}

static inline void __attribute__ ((unused))
__joist_wait_leave (struct joist_thread *t)
{
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
  __atomic_store_n (&t->in_wait, 0, __ATOMIC_RELAXED);
  __atomic_signal_fence (__ATOMIC_SEQ_CST);
  if (t->crit == 0 && t->in_ipc == 0
      && __atomic_load_n (&t->crit_pending, __ATOMIC_RELAXED))
    __joist_crit_pending (t);
}

/* What __joist_crit_pending calls after clearing the mark, if not null
   (Phase 7 step 5): libc's poll of its signal thread (hurdsig.c's
   _hurdsig_init sets it; a program with no signal thread has none).  A
   pointer, since the mark's hook is ld.so's in a dynamic program and the
   signal code libc's.  */
extern void (*__joist_crit_hook) (void);
#ifdef rtld_hidden_proto
rtld_hidden_proto (__joist_crit_hook)
#endif
/* T's capability to signal JOIST_BIT_SIGWAKE to it, minted if it has
   none (T the calling thread's record): its name, or 0.  */
extern uint32_t __joist_thread_sigwake (struct joist_thread *t);
#ifdef rtld_hidden_proto
rtld_hidden_proto (__joist_thread_sigwake)
#endif

/* The first thread's record until its TLS is set up (tls.h).  */
extern struct joist_thread __joist_thread0;

/* T's notification and the capabilities to signal it, its thread
   capability SELF: 0, or a Mach error (KERN_RESOURCE_SHORTAGE).  */
extern int __joist_thread_make (struct joist_thread *t, uint32_t self);
/* T's notification and capabilities given back.  */
extern void __joist_thread_free (struct joist_thread *t);
/* Wait for BIT on T's notification (T the calling thread's) for at most
   TIMEOUT nanoseconds (JG_FOREVER: no limit): 0 when it came, 1 when the
   time ran out, 2 when the wait was aborted (thread_abort: Mach's
   MACH_RCV_INTERRUPTED; the caller waits again, or returns EINTR).  A
   suspend ends no wait (0010, amended 2026-12-03): the thread stays in it,
   stopped, and the wait's result is its own when it is resumed.  A server thread serving a call
   saves its reply first (reply_obj above).  */
#define JOIST_WAIT_ABORTED 2
extern int __joist_thread_wait (struct joist_thread *t, uint64_t bit,
				uint64_t timeout);
/* Signal BIT to T.  */
extern void __joist_thread_signal (const struct joist_thread *t,
				   uint64_t bit);
/* T's reply object made (T the calling thread, holding no reply: its
   waits are allowed), if it has none: 0, or -1.  A server thread's plain
   receive does it (joist-mig.c's server_ipc), so that reply_save, which
   runs inside a refused wait, never makes one: making it takes the names
   lock, and a wait for that lock inside a wait for it (on the same
   thread's futex queue entry) would lose the first wait's wake-up.  */
extern int __joist_reply_obj_make (struct joist_thread *t);
/* The futex queues' table made: before the second thread exists (htl's
   pt-thread-alloc); until then no lock can be contended.  */
extern int __joist_sync_init (void);

#endif
