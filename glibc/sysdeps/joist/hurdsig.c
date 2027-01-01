/* Joist replaces hurd/hurdsig.c (Phase 7 step 5, the design's items 1-3):
   the Hurd's file, with what it does through Mach done Joist's way.  What
   differs, each marked "Joist:" where it is:

   - a thread's signal state carries its Joist record (joist-thread.h),
     where the port of its interruptible RPC is (the Hurd's ss->intr_port)
     and its critical sections' count;
   - a thread is made ready for a handler by __joist_sig_prepare
     (joist-intr.c) in the place of thread_abort and _hurdsig_abort_rpcs:
     a thread no handler can run on now is marked, the signal kept
     pending, and it polls when it can (the Hurd does this for its own
     critical sections only);
   - msg_sig_post is answered on the reply capability of the Call being
     served (no reply port), and the poll port's Call is served as
     msg_sig_post with signal 0 from the task itself;
   - sigsuspend's thread is woken by its notification (no message);
   - the threads are stopped and resumed here, by the signal states' list
     (no task_threads, and procstub has no right to them);
   - a signal sent to the process is never given to a thread htl doesn't
     know yet (one being made: its signal state exists before its mask is
     set, and it has no record to stop it by), and one that had to wait
     for its thread (marked) stays the process's, so that it isn't lost
     if that thread ends first (_hurd_sigstate_delete polls then);
   - a thread's signal state is not freed when the thread ends: the
     signal thread may be using it (the Hurd's own fault too).  It is
     marked ended under its lock, kept until the signal thread is between
     two requests, and used again for a later thread (_hurd_sigstate_delete
     says how and why);
   - faults arrive as Joist's fault messages on the fault port
     (__joist_sig_fault; the Hurd's catch-exc.c and exc2signal.c);
   - the message port, the fault port and the poll port are one endpoint
     (a port set), which the signal thread receives on.

   Copyright (C) 1991-2026 Free Software Foundation, Inc.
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

#include <sched.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <lock-intern.h>	/* For `struct mutex'.  */
#include <pthreadP.h>
#include <atomic.h>
/* htl's count of the program's threads (htl/pt-internal.h, which isn't in
   this subdirectory's path).  */
extern unsigned int __pthread_total;
libc_hidden_proto (__pthread_total)
#include <mach.h>
#include <mach/setup-thread.h>
#include <mach/thread_switch.h>
#include <mach/mig_support.h>
#include <mach/vm_param.h>

#include <hurd.h>
#include <hurd/id.h>
#include <hurd/signal.h>

#include "hurdfault.h"
#include "hurdmalloc.h"		/* XXX */
#include "../locale/localeinfo.h"

#include <libc-diag.h>

/* Joist: */
#include <stddef.h>
#include <stdint.h>
#include <tls.h>
#include <hurd/msg.h>
#include "joist_mig.h"
#include "joist-sys.h"
#include "joist-ports.h"
#include "joist-state.h"
#include "joist-thread.h"
#include "joist-intr.h"
#include "joist-sigframe.h"
#include "joist-stack.h"	/* __joist_wait_turn */
#include "joist-exec.h"
#include <mach/exception.h>

#define JOIST_SYS_SIGNAL		14
#define JOIST_SYS_TASK_SET_FAULT	38

/* A build for tests, never the one installed (tools/phase7/mutants.sh's
   sig-state-released-early turns it on by this line): a signal state that
   nobody may hold any more is written over (state_release), and the
   signal thread waits a moment where it holds a state without its lock
   (post_pending), so that a state let go too early is met often.  */
/* #define JOIST_SIG_CHECK_STATES 1 */

/* Joist: a signal state and its thread's Joist record (NULL for the
   global one, and until the thread or the signal thread first needs it).
   The Hurd's structure first: every pointer to it is one to this.  */
struct joist_sigstate
{
  struct hurd_sigstate ss;
  struct joist_thread *rec;
  /* The word of the thread's cancel_lock (htl's), which no handler is
     run on the thread while it is nonzero (joist-intr.h,
     __joist_sig_prepare's HOLD): NULL until the signal thread first
     needs it.  */
  const unsigned int *hold;
  /* The signal thread's alone: a signal waits for the thread to be out
     of a Call that is no RPC's (a fault being served: post_signal's
     JOIST_SIG_WAIT), which no poll of the thread's follows.  */
  int wait_call;
  /* Nonzero once the thread has ended (_hurd_sigstate_delete), or is
     found gone: set under SS.lock, with every signal blocked.  Whoever
     holds SS.lock and finds it 0 knows the thread has not got past its
     _hurd_sigstate_delete: its kernel thread, its record and its names
     are there.  Found nonzero, nothing of the thread's is touched.  */
  int dead;
};

/* SS's thread's record, or NULL (the thread unknown to htl, or ended:
   its record went with it).  */
static struct joist_thread *
rec_of (struct hurd_sigstate *ss)
{
  struct joist_sigstate *js = (struct joist_sigstate *) ss;
  if (js->dead)
    return NULL;
  if (js->rec == NULL && ss->thread != MACH_PORT_NULL)
    js->rec = __joist_thread_record (ss->thread);
  return js->rec;
}

/* The word of SS's thread's cancel_lock, or NULL.  Looked up before the
   thread is stopped.  */
static const unsigned int *
hold_of (struct hurd_sigstate *ss)
{
  struct joist_sigstate *js = (struct joist_sigstate *) ss;
  if (js->dead)
    return NULL;
  if (js->hold == NULL && ss->thread != MACH_PORT_NULL)
    {
      struct joist_thread *rec = __joist_thread_record_hold (ss->thread,
							     &js->hold);
      if (js->rec == NULL)
	js->rec = rec;
    }
  return js->hold;
}

struct joist_thread *
__joist_sig_rec (struct hurd_sigstate *ss)
{
  return rec_of (ss);
}

/* The fault port and the poll port (in the message port's set), and the
   set the signal thread receives on (msgportdemux.c).  */
mach_port_t __joist_sig_set, __joist_sig_fault_port;
/* Nonzero while a signal waits for a thread to be out of a Call no poll
   follows (post_signal's JOIST_SIG_WAIT; __joist_sig_retry).  The signal
   thread's alone.  */
int __joist_sig_waiting;
/* Nonzero while a SIGALRM waits so, from the moment it is left for its
   thread until a later look (__joist_sig_retry) has not left it again:
   delivered then, or pending as any blocked signal is.  Written by the
   signal thread alone; setitimer.c's timer thread reads it (an alarm so
   left is still on its way).  The second: set whenever one is left, for
   __joist_sig_retry to know whether its look left one.  */
int __joist_sig_alarm_waits;
static int alarm_left;
/* Set when a signal sent to the process was put back in its pending set
   because the thread chosen for it had ended (post_signal): every thread
   is looked at again before the signal thread is done with the request.
   The signal thread's alone.  */
static int sig_again;
/* How often the signal thread found that a state it had chosen had ended
   (post_signal's two places).  For the tests, which say it; the signal
   thread's alone to write.  */
int __joist_sig_ended_met;
/* 1 while the request the signal thread is serving has not been answered
   (msgportdemux.c sets it; hurdsig_reply answers once).  */
int __joist_sig_reply_owed;
/* The thread serving the signal thread's own faults (hurdfault.c): never
   stopped, as the signal thread isn't.  */
thread_t __joist_sig_fault_thread;
/* fork's child (Phase 7 step 6): the signal thread and the fault thread
   made again (below, and hurdfault.c).  */
extern void __joist_sig_fork_child (void) attribute_hidden;
extern void __joist_sig_fault_fork_child (void) attribute_hidden;
/* The thread whose fault the signal thread is serving, or none: it is in
   the fault's call until the signal thread answers.  */
static thread_t fault_served;

const char *_hurdsig_getenv (const char *);

struct mutex _hurd_siglock;
int _hurd_stopped;

/* Port that receives signals and other miscellaneous messages.  */
mach_port_t _hurd_msgport;

/* Thread listening on it.  */
thread_t _hurd_msgport_thread;

/* These are set up by _hurdsig_init.  */
unsigned long int __hurd_sigthread_stack_base;
unsigned long int __hurd_sigthread_stack_end;

/* Linked-list of per-thread signal state.  */
struct hurd_sigstate *_hurd_sigstates;

/* Sigstate for the task-global signals.  */
struct hurd_sigstate *_hurd_global_sigstate;

/* Timeout for RPC's after interrupt_operation. */
mach_msg_timeout_t _hurd_interrupted_rpc_timeout = 60000;

/* Joist: signal states whose threads have ended (_hurd_sigstate_delete
   says why they are kept).  */
/* Under the siglock: ended states the signal thread may still hold, and
   those nobody holds (chained by NEXT).  */
static struct hurd_sigstate *states_ended;
static struct hurd_sigstate *states_free;
/* 1 while the signal thread is serving a request: stored by it alone,
   before it looks at the list (__joist_sig_busy), and read under the
   siglock by a thread that has just taken its state off the list.  */
static int sig_serving;

/* The siglock, for a thread that is not the signal thread
   (_hurd_thread_sigstate, _hurd_sigstate_delete): taken in a Joist
   critical section.  The Hurd's, and this file until 2026-12-13, took it
   as any lock: a signal that found the thread with the siglock held ran
   its handler there, and the handler's return (sigreturn asks for the
   thread's own state: _hurd_self_sigstate, which looks on the list when
   the thread has not asked before, as a thread that never used a signal
   call hasn't) waited for the siglock its own thread held, for ever;
   every thread that then made or ended a thread, and the signal thread,
   waited behind it (seen: the test of threads ending, 2 CPUs emulated, a
   handler begun inside _hurd_sigstate_delete).  In the section the
   signal marks the thread and the handler runs after the unlock, at the
   section's end (the poll: made without the siglock, as it must be).  */
static inline void
siglock_lock (void)
{
  __joist_crit_enter (__joist_thread_self ());
  __mutex_lock (&_hurd_siglock);
}

static inline void
siglock_unlock (void)
{
  __mutex_unlock (&_hurd_siglock);
  __joist_crit_leave (__joist_thread_self ());
}

/* With the siglock held: SS (ended, off the list) is nobody's.  */
static void
state_release (struct hurd_sigstate *ss)
{
#ifdef JOIST_SIG_CHECK_STATES
  /* The tests' build: a state nobody may hold is written over, its locks
     too, so that whoever still uses it stops there (a lock that is never
     free) or faults.  */
  memset (ss, 0xa5, sizeof (struct joist_sigstate));
#endif
  ss->next = states_free;
  states_free = ss;
}

/* The signal thread has a request to serve (msgportdemux.c, as its
   receive returns), and has none: the states that ended meanwhile are
   nobody's.  */
void
__joist_sig_busy (void)
{
  /* (A full barrier: the store is seen by __joist_sig_park before this
     thread reads its flag at the park point, or that read sees the
     flag.)  */
  __atomic_store_n (&sig_serving, 1, __ATOMIC_SEQ_CST);
}

/* exec (Phase 7 step 7, the design's item 6; hurdexec.c).  The signal
   thread held from before execve reads the signal state it gives the new
   program until the exec has failed (or the task is gone): what is
   pending then is exactly what the new program is told, and a signal
   that comes later is not taken by the old program at all.  Its sender
   waits in its Call (received and not begun, or not received), which
   fails when the old task ends; kill then asks procstub for the message
   port again (HURD_MSGPORT_RPC), and procstub answers when the new
   program has given its own (proc_reassign forgot the old one): the
   signal reaches the new program.  If the exec fails the request is
   served as any other.

   The signal thread holds nothing where it is held: no state's lock, no
   siglock, no request begun.  A thread that finds its pending mark
   meanwhile doesn't poll (it would wait in the poll's Call, perhaps
   holding a lock execve needs: htl's table's): the poll is skipped and
   made once by the thread that lets the signal thread go.  */
int __joist_sig_parked;
int __joist_sig_poll_skipped;
static int sig_held;

void
__joist_sig_park (void)
{
  if (_hurd_msgport_thread == 0)
    return;
  __atomic_store_n (&__joist_sig_parked, 1, __ATOMIC_SEQ_CST);
  unsigned int turns = 0;
  while (__atomic_load_n (&sig_serving, __ATOMIC_SEQ_CST) != 0
	 && __atomic_load_n (&sig_held, __ATOMIC_SEQ_CST) == 0)
    __joist_wait_turn (&turns);
}

void
__joist_sig_unpark (void)
{
  if (__atomic_load_n (&__joist_sig_parked, __ATOMIC_SEQ_CST) == 0)
    return;
  __atomic_store_n (&__joist_sig_parked, 0, __ATOMIC_SEQ_CST);
  if (__atomic_exchange_n (&__joist_sig_poll_skipped, 0, __ATOMIC_SEQ_CST))
    __joist_sig_poll ();
}

/* The signal thread's, each time it has become busy (msgportdemux.c).  */
void
__joist_sig_park_point (void)
{
  if (__atomic_load_n (&__joist_sig_parked, __ATOMIC_SEQ_CST) == 0)
    return;
  __atomic_store_n (&sig_held, 1, __ATOMIC_SEQ_CST);
  unsigned int turns = 0;
  while (__atomic_load_n (&__joist_sig_parked, __ATOMIC_SEQ_CST) != 0)
    __joist_wait_turn (&turns);
  __atomic_store_n (&sig_held, 0, __ATOMIC_SEQ_CST);
}

void
__joist_sig_idle (void)
{
  /* (Looked at without the lock: a state put there after this look, by a
     thread that read sig_serving before the store below, waits for the
     next time.)  */
  if (atomic_load_relaxed (&states_ended) != NULL)
    {
      __mutex_lock (&_hurd_siglock);
      while (states_ended != NULL)
	{
	  struct hurd_sigstate *ss = states_ended;
	  states_ended = ss->next;
	  state_release (ss);
	}
      __mutex_unlock (&_hurd_siglock);
    }
  atomic_store_release (&sig_serving, 0);
}

static void
default_sigaction (struct sigaction actions[NSIG])
{
  int signo;

  __sigemptyset (&actions[0].sa_mask);
  actions[0].sa_flags = SA_RESTART;
  actions[0].sa_handler = SIG_DFL;

  for (signo = 1; signo < NSIG; ++signo)
    actions[signo] = actions[0];
}

/* Joist: the Hurd's makes a new state with the siglock held: its malloc,
   the reference it adds and the global state's lock all inside.  Two
   faults in that, the second the Hurd's own too.  A thread holding the
   siglock must make no poll (joist-thread.h: the end of any Joist lock's
   section or of an RPC polls if a signal is marked, and the signal thread,
   which serves the poll, takes the siglock): so nothing but the list is
   touched under it here.  And post_signal takes the siglock with the
   global state's lock held, where this took them the other way round: a
   signal to the process while a thread was being made could stop both
   threads for ever (seen: the signals test's threads starting and ending,
   4 CPUs).  The actions are copied under the global state's lock alone,
   before the state is on the list.  */
/* Joist (Phase 7 step 5, part 2): what _hurd_thread_sigstate gives for a
   thread that has deleted its state and not yet ended: nobody's, never on
   the list, dead from the start, every signal blocked.  A signal set
   pending in it is lost with the thread, and a cancellation marked in it
   reaches nobody; the signal thread never sees it.  Its lock is held only
   for those few stores.  */
static struct joist_sigstate ended_state
  = { .ss = { .blocked = ~(sigset_t) 0, .lock = __SPIN_LOCK_INITIALIZER,
	      .critical_section_lock = __SPIN_LOCK_INITIALIZER },
      .dead = 1 };
/* Times it was given (the tests read it).  */
int __joist_sig_ended_asked;

/* Whether THREAD, which has no signal state on the list, is to have none
   made: it has deleted its own and is ending (joist-thread.h's
   sig_ended), or, another thread than the caller, it is not in htl's
   table under that name and not the thread the caller is making: it has
   ended altogether since the caller read the name (pthread_kill and
   pthread_cancel read it from the thread's structure with no lock), and a
   state made now would wait, with what was sent, for the next thread
   given the name (seen: one state left after 36000 signals, 2 emulated
   CPUs).  A thread being made is not in the table when its maker asks for
   its first state (__pthread_create_internal): the maker's record names
   it (sig_making).  Not with the siglock held (the table's lock).  */
static int
thread_ending (thread_t thread)
{
  struct joist_thread *self = __joist_thread_self ();
  struct joist_thread *rec = self;
  if (self->self != thread)
    {
      rec = __joist_thread_record (thread);
      if (rec == NULL)
	return self->sig_making != thread;
    }
  return __atomic_load_n (&rec->sig_ended, __ATOMIC_ACQUIRE);
}

/* Joist: RCV: a state made here is made a receiver of the process's
   signals (the mark _hurd_sigstate_is_global_rcv reads), before it is on
   the list.  The mark is never changed on a listed state: a thread
   between _hurd_sigstate_lock and _hurd_sigstate_unlock of that state
   takes the global state's lock by the mark and releases it by the mark,
   and one changed in between left the global lock held for ever (seen: a
   signal in the first third of a millisecond of a program, while its
   fault thread cleared its own mark; p7-trace, 2026-12-24), or released
   it under its holder.  A state that is there already is left as it
   is.  */
static struct hurd_sigstate *
thread_sigstate (thread_t thread, int rcv)
{
  struct hurd_sigstate *ss;
  struct joist_sigstate *js = NULL;
  siglock_lock ();
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    if (ss->thread == thread)
       break;
  /* Joist: none, and the thread has had one and deleted it: it is ending
     (the mark is set, under the siglock, before the state leaves the
     list: none found here means the mark is there to be read).  No second
     state for it.  */
  if (ss == NULL && thread != MACH_PORT_NULL)
    {
      siglock_unlock ();
      if (thread_ending (thread))
	{
	  __atomic_add_fetch (&__joist_sig_ended_asked, 1, __ATOMIC_RELAXED);
	  return &ended_state.ss;
	}
      siglock_lock ();
      for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
	if (ss->thread == thread)
	  break;
    }
  /* Joist: none: an ended thread's, if one is free (_hurd_sigstate_delete).  */
  if (ss == NULL && states_free != NULL)
    {
      js = (struct joist_sigstate *) states_free;
      states_free = js->ss.next;
    }
  siglock_unlock ();
  if (ss == NULL)
    {
      /* Joist: with room for the record's pointer.  */
      if (js == NULL)
	{
	  js = malloc (sizeof (*js));
	  if (js == NULL)
	    __libc_fatal ("hurd: Can't allocate sigstate\n");
	  __spin_lock_init (&js->ss.lock);
	}
#ifdef JOIST_SIG_CHECK_STATES
      else
	__spin_lock_init (&js->ss.lock);	/* (it was written over) */
#endif
      ss = &js->ss;
      /* Joist: under its lock, which a state used again keeps as it is:
	 a thread that got the pointer before the last thread ended (htl's
	 pthread_kill, between its look-up and its lock) may hold it or
	 wait for it.  */
      __spin_lock (&ss->lock);
      js->rec = NULL;
      js->hold = NULL;
      js->wait_call = 0;
      js->dead = 0;
      ss->next = NULL;
      __spin_lock_init (&ss->critical_section_lock);
      ss->thread = thread;

      /* Initialize default state.  */
      __sigemptyset (&ss->blocked);
      __sigemptyset (&ss->pending);
      memset (&ss->sigaltstack, 0, sizeof (ss->sigaltstack));
      ss->sigaltstack.ss_flags |= SS_DISABLE;
      ss->preemptors = NULL;
      ss->suspended = MACH_PORT_NULL;
      ss->intr_port = MACH_PORT_NULL;
      ss->context = NULL;
      ss->active_resources = NULL;
      ss->cancel = 0;
      ss->cancel_hook = NULL;
      ss->cancel_hook_arg = NULL;
      __spin_unlock (&ss->lock);

      if (thread == MACH_PORT_NULL)
	{
	  /* Process-wide sigstate, use the system defaults.  */
	  default_sigaction (ss->actions);

	  /* The global sigstate is not added to the _hurd_sigstates list.
	     It is created with _hurd_thread_sigstate (MACH_PORT_NULL)
	     but should be accessed through _hurd_global_sigstate.  */
	}
      else
	{
	  error_t err;
	  struct hurd_sigstate *other;

	  /* Use the global actions as a default for new threads.  */
	  struct hurd_sigstate *s = _hurd_global_sigstate;
	  if (s)
	    {
	      __spin_lock (&s->lock);
	      memcpy (ss->actions, s->actions, sizeof (s->actions));
	      __spin_unlock (&s->lock);
	    }
	  else
	    default_sigaction (ss->actions);
	  /* Joist: its mark, now: nobody else has the state yet.  (The
	     global state's own is clear: actions[0] is no signal's, and
	     only this mark is ever stored there.)  */
	  ss->actions[0].sa_handler = rcv ? SIG_IGN : SIG_DFL;

	  /* Joist: its record, if the thread asks for its own state (its
	     first _hurd_self_sigstate), so the signal thread needn't look
	     for it in htl's table.  */
	  {
	    struct joist_thread *self = __joist_thread_self ();
	    if (self->self == thread)
	      js->rec = self;
	  }

	  /* Joist: on the list, unless it was made meanwhile (a thread's
	     state is made by its maker or by itself; a signal sent to it
	     makes one too).  */
	  siglock_lock ();
	  for (other = _hurd_sigstates; other != NULL; other = other->next)
	    if (other->thread == thread)
	      break;
	  if (other == NULL)
	    {
	      ss->next = _hurd_sigstates;
	      _hurd_sigstates = ss;
	    }
	  else
	    {
	      /* (Never on the list: nobody's, at once.)  */
	      js->dead = 1;
	      state_release (ss);
	    }
	  siglock_unlock ();
	  if (other != NULL)
	    return other;

	  err = __mach_port_mod_refs (__mach_task_self (), thread,
				      MACH_PORT_RIGHT_SEND, 1);
	  if (err)
	    __libc_fatal ("hurd: Can't add reference on Mach thread\n");
	}
    }
  /* Joist: a thread asking for its own state, made by its maker, leaves
     its record there too (the same pointer whoever stores it).  */
  if (thread != MACH_PORT_NULL
      && ((struct joist_sigstate *) ss)->rec == NULL)
    {
      struct joist_thread *self = __joist_thread_self ();
      if (self->self == thread)
	((struct joist_sigstate *) ss)->rec = self;
    }
  return ss;
}

struct hurd_sigstate *
_hurd_thread_sigstate (thread_t thread)
{
  return thread_sigstate (thread, 0);
}
libc_hidden_def (_hurd_thread_sigstate)

struct hurd_sigstate *
__joist_thread_sigstate_new (unsigned int thread, int rcv)
{
  return thread_sigstate (thread, rcv);
}

/* Destroy a sigstate structure.  Called by libpthread just before the
 * corresponding thread is terminated.  */
/* Joist: the Hurd's unlinks the state under the siglock and frees it,
   without its lock.  The signal thread finds a state under the siglock
   (post_signal's search, post_all_pending_signals, fault_sigstate), lets
   the siglock go and goes on using the state, its lock held or, in
   post_pending, between its unlock and post_signal's lock, not: a thread
   that ended meanwhile freed it under the signal thread, which then wrote
   to freed memory (the Hurd's own fault too; found in review, 2026-12-13).
   Taking the state's lock here before the free is not enough, because of
   that gap, and the two locks can't be held together by any thread but
   the signal thread, which takes them in both orders.  So:

   1. under the state's lock, every signal is blocked and the state marked
      ended (DEAD).  The signal thread holds that lock from the moment it
      has chosen the state until it is done with the thread, so this waits
      for it, and after this it finds the state ended and touches nothing
      of the thread's: a signal sent to the process goes back to the
      process (post_signal), one sent to the thread is dropped with it;
   2. under the siglock, the state is taken off the list, so nobody finds
      it again;
   3. it is not freed.  If the signal thread is serving a request
      (sig_serving) it may still hold the pointer: the state goes on
      STATES_ENDED, and the signal thread itself moves that list to
      STATES_FREE when it next has no request (__joist_sig_idle: every
      pointer to a state it holds it found on the list since it last was
      there).  If it is not serving, or there is none, it holds no
      pointer, and the state goes on STATES_FREE at once.
      _hurd_thread_sigstate takes a new thread's state from STATES_FREE
      before it allocates one.

   Why used again and not freed, as the review proposed (freed by the
   signal thread at the top of its loop): the signal thread is not the
   only one to keep such a pointer.  htl's pthread_kill and
   __pthread_do_cancel (the Hurd's files) and libports' cancel look a
   thread's state up and then lock and write it, with nothing to keep the
   thread from ending in between; freed, that is a write to freed memory
   too, and this file can't make them hold anything.  Kept as a signal
   state for good, with its lock's word left as it is when it is used
   again, the worst such a late write does is set a signal pending in a
   state that has ended (lost, as the thread is) or, if a new thread took
   the state in those few instructions, give that thread the signal: the
   mistake htl's pthread_kill can make anyway, since it finds the thread
   by a name the kernel may have given to a new thread.  Nothing is
   written outside a signal state.  The cost: the states of the most
   threads the program ever had at once stay allocated.  */

void
_hurd_sigstate_delete (thread_t thread)
{
  struct hurd_sigstate **ssp, *ss;

  /* Found; the thread itself, or its maker if it never ran, is the only
     one to delete it.  */
  siglock_lock ();
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    if (ss->thread == thread)
      break;
#ifdef JOIST_SIG_CHECK_STATES
  /* The tests' build: time, with the siglock held, for a signal to find
     this thread here (siglock_lock says what it then must not do).  */
  {
    uint64_t t0, t1;
    __joist_clock (&t0, NULL);
    do
      __joist_clock (&t1, NULL);
    while (t1 - t0 < 200000u);
  }
#endif
  /* Joist (Phase 7 step 5, part 2): the thread itself, ending: marked
     so, under the siglock, before its state leaves the list (step 2
     below), so that nobody who finds no state for it makes it another
     (_hurd_thread_sigstate).  */
  {
    struct joist_thread *self = __joist_thread_self ();
    if (self->self == thread)
      __atomic_store_n (&self->sig_ended, 1, __ATOMIC_RELEASE);
  }
  siglock_unlock ();
  if (ss == NULL)
    return;

  /* 1.  Not with the siglock held: the signal thread takes the siglock
     with a state's lock held (post_signal's preemptors) and the other way
     round (post_all_pending_signals).  */
  __spin_lock (&ss->lock);
  __sigfillset (&ss->blocked);
  ((struct joist_sigstate *) ss)->dead = 1;
  __spin_unlock (&ss->lock);

  /* 2 and 3.  */
  siglock_lock ();
  for (ssp = &_hurd_sigstates; *ssp != NULL; ssp = &(*ssp)->next)
    if (*ssp == ss)
      {
	*ssp = ss->next;
	break;
      }
  if (sig_serving)
    {
      ss->next = states_ended;
      states_ended = ss;
    }
  else
    state_release (ss);
  siglock_unlock ();
  /* (SS is not this thread's to touch from here on.)  */

  if (thread != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), thread);

  /* Joist: a signal to the process may have been waiting for this
     thread to be able to run its handler (post_signal: marked, the
     signal left pending for the process).  The thread ends without
     polling: the signal thread is asked to look again, so that
     another thread takes it.  (Rarely: only while the process has a
     signal pending.)  By the bare poll, not msg_sig_post: an
     interruptible RPC would make this thread a signal state again.  */
  if (_hurd_global_sigstate != NULL
      && _hurd_global_sigstate->pending != 0)
    __joist_sig_poll ();
}
libc_hidden_def (_hurd_sigstate_delete)

/* Make SS a global receiver, with pthread signal semantics.  */
void
_hurd_sigstate_set_global_rcv (struct hurd_sigstate *ss)
{
  assert (ss->thread != MACH_PORT_NULL);
  ss->actions[0].sa_handler = SIG_IGN;
}
libc_hidden_def (_hurd_sigstate_set_global_rcv)

/* Retrieve a thread's full set of pending signals, including the global
   ones if appropriate.  SS must be locked.  */
sigset_t
_hurd_sigstate_pending (const struct hurd_sigstate *ss)
{
  sigset_t pending = ss->pending;
  if (_hurd_sigstate_is_global_rcv (ss))
    __sigorset (&pending, &pending, &_hurd_global_sigstate->pending);
  return pending;
}
libc_hidden_def (_hurd_sigstate_pending)

/* Clear a pending signal and return the associated detailed
   signal information. SS must be locked, and must have signal SIGNO
   pending, either directly or through the global sigstate.  */
/* Joist: *FROM_GLOBAL says whether it was the process's (post_signal
   keeps it the process's if SS's thread can't take it now).  */
static struct hurd_signal_detail
sigstate_clear_pending (struct hurd_sigstate *ss, int signo, int *from_global)
{
  *from_global = 0;
  if (_hurd_sigstate_is_global_rcv (ss)
      && __sigismember (&_hurd_global_sigstate->pending, signo))
    {
      __sigdelset (&_hurd_global_sigstate->pending, signo);
      *from_global = 1;
      return _hurd_global_sigstate->pending_data[signo];
    }

  assert (__sigismember (&ss->pending, signo));
  __sigdelset (&ss->pending, signo);
  return ss->pending_data[signo];
}

/* Retrieve a thread's action vector.  SS must be locked.  */
struct sigaction *
_hurd_sigstate_actions (struct hurd_sigstate *ss)
{
  if (_hurd_sigstate_is_global_rcv (ss))
    return _hurd_global_sigstate->actions;
  else
    return ss->actions;
}


/* Signal delivery itself is on this page.  */

#include <hurd/fd.h>
#include <hurd/crash.h>
#include <hurd/resource.h>
#include <hurd/paths.h>
#include <setjmp.h>
#include <fcntl.h>
#include <sys/wait.h>
#include <thread_state.h>
#include <hurd/msg_server.h>
#include <hurd/msg_reply.h>	/* For __msg_sig_post_reply.  */
#include <hurd/interrupt.h>
#include <unistd.h>


/* Call the crash dump server to mummify us before we die.
   Returns nonzero if a core file was written.  */
static int
write_corefile (int signo, const struct hurd_signal_detail *detail)
{
  error_t err;
  mach_port_t coreserver;
  file_t file, coredir;
  const char *name;

  /* Don't bother locking since we just read the one word.  */
  rlim_t corelimit = _hurd_rlimits[RLIMIT_CORE].rlim_cur;

  if (corelimit == 0)
    /* No core dumping, thank you very much.  Note that this makes
       `ulimit -c 0' prevent crash-suspension too, which is probably
       what the user wanted.  */
    return 0;

  /* XXX RLIMIT_CORE:
     When we have a protocol to make the server return an error
     for RLIMIT_FSIZE, then tell the corefile fs server the RLIMIT_CORE
     value in place of the RLIMIT_FSIZE value.  */

  /* First get a port to the core dumping server.  */
  coreserver = MACH_PORT_NULL;
  name = _hurdsig_getenv ("CRASHSERVER");
  if (name != NULL)
    coreserver = __file_name_lookup (name, 0, 0);
  if (coreserver == MACH_PORT_NULL)
    coreserver = __file_name_lookup (_SERVERS_CRASH, 0, 0);
  if (coreserver == MACH_PORT_NULL)
    return 0;

  /* Get a port to the directory where the new core file will reside.  */
  file = MACH_PORT_NULL;
  name = _hurdsig_getenv ("COREFILE");
  if (name == NULL)
    name = "core";
  coredir = __file_name_split (name, (char **) &name);
  if (coredir != MACH_PORT_NULL)
    /* Create the new file, but don't link it into the directory yet.  */
    __dir_mkfile (coredir, O_WRONLY|O_CREAT,
		  0600 & ~_hurd_umask, /* XXX ? */
		  &file);

  /* Call the core dumping server to write the core file.  */
  err = __crash_dump_task (coreserver,
			   __mach_task_self (),
			   file,
			   signo, joist_sigcode_plain (detail->code),
			   detail->error,
			   detail->exc, detail->exc_code, detail->exc_subcode,
			   _hurd_ports[INIT_PORT_CTTYID].port,
			   MACH_MSG_TYPE_COPY_SEND);
  __mach_port_deallocate (__mach_task_self (), coreserver);

  if (! err && file != MACH_PORT_NULL)
    /* The core dump into FILE succeeded, so now link it into the
       directory.  */
    err = __dir_link (coredir, file, name, 1);
  __mach_port_deallocate (__mach_task_self (), file);
  __mach_port_deallocate (__mach_task_self (), coredir);
  return !err && file != MACH_PORT_NULL;
}


/* The lowest-numbered thread state flavor value is 1,
   so we use bit 0 in machine_thread_all_state.set to
   record whether we have done thread_abort.  */
#define THREAD_ABORTED 1

/* The reply owed to a sig_post message: sent once, by hurdsig_reply.
   Joist: on the reply capability the signal thread holds for the Call it
   is serving (the caller's msg_sig_post, or its poll): there is no reply
   port, PORT says only whether the reply is still owed.  */
struct hurdsig_reply
{
  mach_port_t port;
  mach_msg_type_name_t port_type;
  __typeof (__msg_sig_post_reply) *rpc;
};

/* Send REPLY's reply, if it is owed.  */
static void
hurdsig_reply (struct hurdsig_reply *reply)
{
  if (reply == NULL || reply->port == MACH_PORT_NULL)
    return;
  reply->port = MACH_PORT_NULL;
  if (!__joist_sig_reply_owed)
    return;
  __joist_sig_reply_owed = 0;
  struct joist_mig_msg out = { .r = { 0, 0, 0, 0 } };
  /* A caller gone since is no error (the Hurd ignores a dead reply
     port).  */
  (void) __joist_mig_reply (&out);
}

static void
hurdsig_reply_cb (void *reply)
{
  hurdsig_reply (reply);
}

#include <hurd/sigpreempt.h>

/* Timeout on interrupt_operation calls.  */
mach_msg_timeout_t _hurdsig_interrupt_timeout = 1000;

/* Joist: hurd_thread_cancel's use (hurd/thread-cancel.c): SS->thread is
   suspended; the interruptible RPC it is blocked in, if any, is ended
   (interrupt_operation to its server, the answer awaited, else
   thread_abort), and returns EINTR unless SIGNO's handler has SA_RESTART.
   The signal thread itself uses __joist_sig_prepare (joist-intr.c), which
   does this among the rest.  Nothing of the thread's registers changes
   here (*STATE_CHANGE 0) and there is no reply port to wait on
   (MACH_PORT_NULL).  */
mach_port_t
_hurdsig_abort_rpcs (struct hurd_sigstate *ss, int signo, int sigthread,
		     struct machine_thread_all_state *state, int *state_change,
		     struct hurdsig_reply *reply)
{
  *state_change = 0;
  struct joist_thread *rec = rec_of (ss);
  if (rec != NULL)
    __joist_sig_end_rpc (ss->thread, rec,
			 signo != 0
			 && (_hurd_sigstate_actions (ss) [signo].sa_flags
			     & SA_RESTART));
  hurdsig_reply (reply);
  return MACH_PORT_NULL;
}

/* Joist: the Hurd's abort_all_rpcs (every other thread's interruptible
   RPC interrupted when the task stops or ends, its reply awaited) isn't
   done.  A stopped thread stays in its Call, stopped when it returns (a
   suspend ends nothing: 0010); a task that ends has its Calls ended by
   the kernel, each server told by its reply's refusal.  */

/* Joist: SS's thread stopped where the signal thread can go on without
   it: in no Joist critical section (it may hold the names lock there,
   which every RPC of the signal thread's takes).  One found in one is let
   run on and stopped again; it holds no lock of a thread stopped before
   it (those were stopped outside every section), so this ends.  */
/* Is the lock of one of the process's port cells (_hurd_ports) held?  */
static int
ports_lock_held (void)
{
  if (_hurd_ports == NULL)
    return 0;
  for (unsigned int i = 0; i < (unsigned int) _hurd_nports; i++)
    if (__spin_lock_locked (&_hurd_ports[i].lock))
      return 1;
  return 0;
}

/* Nor with the lock of one of the process's port cells held (Phase 7
   step 9): the signal thread goes on to use them (_hurd_exit's and
   suspend's proc port, a core file's directories), and a cell's lock in a
   stopped thread's hands is waited for for ever.  Seen in the exit
   program's "a child ended by SIGTERM" (3 boots of about 1100 on 2
   emulated CPUs with the host busy): the child, still in fork_child's
   _hurd_port_free with the proc port's cell locked, was stopped there,
   and its signal thread waited in _hurd_exit's _hurd_port_get; the child
   never ended and its parent waited for it.  A cell's lock is held for a
   few instructions and nothing waits inside it, so a thread stopped
   while any cell's lock is held is let run on like one in a section:
   when it is stopped with none held it holds none, and can take none.
   (The Hurd, stopping the threads by proc_dostop, has the same window;
   its critical section, in which the cells' locks are taken, keeps a
   handler out, not the process's end.)  */
static void
stop_thread (struct hurd_sigstate *ss)
{
  struct joist_thread *rec = rec_of (ss);
  /* (Bounded: a thread that faulted inside a section never leaves it;
     it is left stopped there.)  */
  for (unsigned int i = 0;; i++)
    {
      if (__thread_suspend (ss->thread) != KERN_SUCCESS)
	return;
      if (ss->thread == fault_served || i >= 100000)
	return;
      if ((rec == NULL
	   || __atomic_load_n (&rec->crit, __ATOMIC_RELAXED) == 0)
	  && !ports_lock_held ())
	return;
      (void) __thread_resume (ss->thread);
      __sched_yield ();	/* Joist: Mach's swtch_pri is no call of its */
    }
}

/* Joist: every thread but the signal thread and its fault thread
   stopped (the Hurd's proc_dostop, which suspends them by task_threads:
   Joist has no such call, and procstub no right to the threads), by the
   list of signal states, as abort_all_rpcs goes over them: a thread of
   htl's has one before it runs.  The siglock held meanwhile, so no
   stopped thread holds it.  */
static void
stop_all_threads (void)
{
  struct hurd_sigstate *ss;
  __mutex_lock (&_hurd_siglock);
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    if (ss->thread != _hurd_msgport_thread
	&& ss->thread != __joist_sig_fault_thread)
      stop_thread (ss);
  __mutex_unlock (&_hurd_siglock);
}

/* Wake up any sigsuspend or pselect call that is blocking SS->thread.  SS must
   be locked.  Joist: SS->suspended is the name of the capability that
   signals the thread's notification (JOIST_BIT_SIGWAKE: sigsuspend.c),
   not a port to send to.  */
static void
wake_sigsuspend (struct hurd_sigstate *ss)
{
  mach_port_t wake = ss->suspended;
  if (wake == MACH_PORT_NULL)
    return;
  ss->suspended = MACH_PORT_NULL;
  (void) __joist_sys (JOIST_SYS_SIGNAL, wake, 0, 0, 0, NULL);
}

struct hurd_signal_preemptor *_hurdsig_preemptors = 0;
sigset_t _hurdsig_preempted_set;

/* XXX temporary to deal with spelling fix */
weak_alias (_hurdsig_preemptors, _hurdsig_preempters)

/* Mask of stop signals.  */
#define STOPSIGS (__sigmask (SIGTTIN) | __sigmask (SIGTTOU) \
		  | __sigmask (SIGSTOP) | __sigmask (SIGTSTP))

/* Actual delivery of a single signal.  Called with SS unlocked.  When
   the signal is delivered, return SS, locked (or, if SS was originally
   _hurd_global_sigstate, the sigstate of the actual thread the signal
   was delivered to).  If the signal is being traced, return NULL with
   SS unlocked.   */
/* post_signal's helpers: functions with their context as parameters, not
   the nested functions they were, which clang lacks.  */

/* Mark the signal as pending.  */
static void
post_mark_pending (struct hurd_sigstate *ss, int signo,
		   const struct hurd_signal_detail *detail)
{
  __sigaddset (&ss->pending, signo);
  /* Save the details to be given to the handler when SIGNO is
     unblocked.  */
  ss->pending_data[signo] = *detail;
}

/* Suspend the process with SIGNO.  Joist: the threads stopped here
   (stop_all_threads), proc told as on the Hurd.  */
static void
post_suspend (int signo, struct machine_thread_all_state *thread_state,
	      struct hurdsig_reply *reply,
	      const struct hurd_signal_detail *detail)
{
  /* Stop all other threads and mark ourselves stopped.  */
  stop_all_threads ();
  __USEPORT (PROC,
	     ({
	       __proc_dostop (port, _hurd_msgport_thread);
	       hurdsig_reply (reply);
	       __proc_mark_stop (port, signo,
				 joist_sigcode_plain (detail->code));
	     }));
  hurdsig_reply (reply);
  _hurd_stopped = 1;
}

/* Resume the process after a suspension.  If HANDLING, the thread
   HANDLER_THREAD will run a handler and is kept suspended
   (*SS_SUSPENDED set).  Joist: by the signal states' list, as they were
   stopped (no thread was made or ended meanwhile: none ran).  */
static void
post_resume (int handling, thread_t handler_thread, int *ss_suspended)
{
  struct hurd_sigstate *ss;

  if (! _hurd_stopped)
    return;

  /* Tell the proc server we are continuing.  */
  __USEPORT (PROC, __proc_mark_cont (port));
  __mutex_lock (&_hurd_siglock);
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    {
      if (ss->thread == _hurd_msgport_thread
	  || ss->thread == __joist_sig_fault_thread)
	continue;
      if (handling && ss->thread == handler_thread)
	/* The thread that will run the handler is kept suspended.  */
	*ss_suspended = 1;
      else
	(void) __thread_resume (ss->thread);
    }
  __mutex_unlock (&_hurd_siglock);
  _hurd_stopped = 0;
}

/* The handler a preemptor on the list PE (not null) gives *SIGNO, or
   SIG_ERR.  */
static sighandler_t
post_try_preemptor (struct hurd_signal_preemptor *pe,
		    struct hurd_sigstate *ss, int *signo,
		    struct hurd_signal_detail *detail)
{
  do
    {
      if (HURD_PREEMPT_SIGNAL_P (pe, *signo, detail->exc_subcode))
	{
	  if (pe->preemptor)
	    {
	      sighandler_t handler = (*pe->preemptor) (pe, ss,
						       signo, detail);
	      if (handler != SIG_ERR)
		return handler;
	    }
	  else
	    return pe->handler;
	}
      pe = pe->next;
    } while (pe != 0);
  return SIG_ERR;
}

/* Joist: FROM_GLOBAL: the signal is one sent to the process, taken from
   its pending set for SS's thread (post_pending).  */
static struct hurd_sigstate *
post_signal (struct hurd_sigstate *ss,
	     int signo, struct hurd_signal_detail *detail,
	     int untraced, struct hurdsig_reply *reply, int from_global)
{
  struct machine_thread_all_state thread_state;
  enum { stop, ignore, core, term, handle } act;
  int ss_suspended;

  /* sigaction for preemptors */
  struct sigaction preempt_sigaction = {
    .sa_flags = SA_RESTART
  };

  struct sigaction *action;

  /* The helpers above, with this call's context (SS as it is then).  */
#define mark_pending() post_mark_pending (ss, signo, detail)
  /* Joist: a signal a thread must wait for (it is marked, and polls):
     the process's stays the process's (the global state's lock is held
     with a global receiver's), so that another thread can take it if
     this one ends first.  */
#define mark_waiting() \
  post_mark_pending (global && _hurd_sigstate_is_global_rcv (ss)	      \
		     ? _hurd_global_sigstate : ss, signo, detail)
#define suspend() post_suspend (signo, &thread_state, reply, detail)
#define resume() post_resume (act == handle, ss->thread, &ss_suspended)
#define try_preemptor(pe) post_try_preemptor (pe, ss, &signo, detail)

  error_t err;
  sighandler_t handler;

  if (signo == 0)
    {
      if (untraced)
	{
	  /* This is PTRACE_CONTINUE.  */
	  act = ignore;
	  resume ();
	}

      /* This call is just to check for pending signals.  */
      _hurd_sigstate_lock (ss);
      return ss;
    }

  thread_state.set = 0;		/* We know nothing.  */

  /* Joist: whether the signal is the process's.  */
  int global = from_global || ss->thread == MACH_PORT_NULL;

  _hurd_sigstate_lock (ss);

  /* If this is a global signal, try to find a thread ready to accept
     it right away.  This is especially important for untraced signals,
     since going through the global pending mask would de-untrace them.  */
  if (ss->thread == MACH_PORT_NULL)
  {
    struct hurd_sigstate *rss;

    __mutex_lock (&_hurd_siglock);
    for (rss = _hurd_sigstates; rss != NULL; rss = rss->next)
      {
	if (! _hurd_sigstate_is_global_rcv (rss))
	  continue;

	/* Joist: nor a thread htl doesn't know yet (pthread_create makes
	   its signal state before it sets its mask, the creator's, and
	   before the thread is in htl's table: a signal given to it then
	   would be one its creator has blocked, and there is no record to
	   stop it by).  */
	if (rec_of (rss) == NULL)
	  continue;

	/* The global sigstate is already locked.  */
	__spin_lock (&rss->lock);
	if (! __sigismember (&rss->blocked, signo))
	  {
	    ss = rss;
	    break;
	  }
	__spin_unlock (&rss->lock);
      }
    __mutex_unlock (&_hurd_siglock);
  }

  /* Joist: SS's thread ended after SS was found (post_pending's gap, or
     a state the caller found before its thread got to
     _hurd_sigstate_delete).  Nothing of the thread is touched.  A signal
     sent to the process is the process's still: back in its pending set
     (the global state's lock is held with a global receiver's), and
     every thread is looked at again for it (sig_again), so that another
     takes it.  One sent to the thread goes with the thread.  A state
     that has ended is never chosen again (it blocks everything, and
     pending_signals leaves it), so this can't go round.  */
  if (((struct joist_sigstate *) ss)->dead)
    {
      __joist_sig_ended_met++;
      if (global && _hurd_sigstate_is_global_rcv (ss))
	{
	  post_mark_pending (_hurd_global_sigstate, signo, detail);
	  sig_again = 1;
	}
      return ss;
    }

  /* We want the preemptors to be able to update the blocking mask
     without affecting the delivery of this signal, so we save the
     current value to test against later.  */
  sigset_t blocked = ss->blocked;

  /* Check for a preempted signal.  Preempted signals can arrive during
     critical sections.  */
  {
    handler = ss->preemptors ? try_preemptor (ss->preemptors) : SIG_ERR;

    /* If no thread-specific preemptor, check for a global one.  */
    if (handler == SIG_ERR && __sigismember (&_hurdsig_preempted_set, signo))
      {
	__mutex_lock (&_hurd_siglock);
	handler = try_preemptor (_hurdsig_preemptors);
	__mutex_unlock (&_hurd_siglock);
      }
  }

  ss_suspended = 0;

  if (handler == SIG_IGN)
    /* Ignore the signal altogether.  */
    act = ignore;
  else if (handler != SIG_ERR)
    {
      /* Run the preemption-provided handler.  */
      action = &preempt_sigaction;
      act = handle;
    }
  else
    {
      /* No preemption.  Do normal handling.  */

      action = & _hurd_sigstate_actions (ss) [signo];

      if (!untraced && __sigismember (&_hurdsig_traced, signo))
	{
	  /* We are being traced.  Stop to tell the debugger of the signal.  */
	  if (_hurd_stopped)
	    /* Already stopped.  Mark the signal as pending;
	       when resumed, we will notice it and stop again.  */
	    mark_pending ();
	  else
	    suspend ();
	  _hurd_sigstate_unlock (ss);
	  hurdsig_reply (reply);
	  return NULL;
	}

      handler = action->sa_handler;

      if (handler == SIG_DFL)
	/* Figure out the default action for this signal.  */
	switch (signo)
	  {
	  case 0:
	    /* A sig_post msg with SIGNO==0 is sent to
	       tell us to check for pending signals.  */
	    act = ignore;
	    break;

	  case SIGTTIN:
	  case SIGTTOU:
	  case SIGSTOP:
	  case SIGTSTP:
	    act = stop;
	    break;

	  case SIGCONT:
	  case SIGIO:
	  case SIGURG:
	  case SIGCHLD:
	  case SIGWINCH:
	    act = ignore;
	    break;

	  case SIGQUIT:
	  case SIGILL:
	  case SIGTRAP:
	  case SIGIOT:
	  case SIGEMT:
	  case SIGFPE:
	  case SIGBUS:
	  case SIGSEGV:
	  case SIGSYS:
	    act = core;
	    break;

	  case SIGINFO:
	    if (_hurd_pgrp == _hurd_pid)
	      {
		/* We are the process group leader.  Since there is no
		   user-specified handler for SIGINFO, we use a default one
		   which prints something interesting.  We use the normal
		   handler mechanism instead of just doing it here to avoid
		   the signal thread faulting or blocking in this
		   potentially hairy operation.  */
		act = handle;
		handler = _hurd_siginfo_handler;
	      }
	    else
	      act = ignore;
	    break;

	  default:
	    act = term;
	    break;
	  }
      else if (handler == SIG_IGN)
	act = ignore;
      else
	act = handle;

      if (__sigmask (signo) & STOPSIGS)
	/* Stop signals clear a pending SIGCONT even if they
	   are handled or ignored (but not if preempted).  */
	__sigdelset (&ss->pending, SIGCONT);
      else
	{
	  if (signo == SIGCONT)
	    /* Even if handled or ignored (but not preempted), SIGCONT clears
	       stop signals and resumes the process.  */
	    ss->pending &= ~STOPSIGS;

	  if (_hurd_stopped && act != stop && (untraced || signo == SIGCONT))
	    resume ();
	}
    }

  if (_hurd_orphaned && act == stop
      && (__sigmask (signo) & (__sigmask (SIGTTIN) | __sigmask (SIGTTOU)
			       | __sigmask (SIGTSTP))))
    {
      /* If we would ordinarily stop for a job control signal, but we are
	 orphaned so no one would ever notice and continue us again, we just
	 quietly die, alone and in the dark.  */
      detail->code = signo;
      signo = SIGKILL;
      act = term;
    }

  /* Handle receipt of a blocked signal, or any signal while stopped.  */
  if (__sigismember (&blocked, signo) || (signo != SIGKILL && _hurd_stopped))
    {
      mark_pending ();
      act = ignore;
    }

  /* Perform the chosen action for the signal.  */
  switch (act)
    {
    case stop:
      if (_hurd_stopped)
	{
	  /* We are already stopped, but receiving an untraced stop
	     signal.  Instead of resuming and suspending again, just
	     notify the proc server of the new stop signal.  */
	  error_t err = __USEPORT (PROC, __proc_mark_stop
				   (port, signo,
				    joist_sigcode_plain (detail->code)));
	  assert_perror (err);
	}
      else
	/* Suspend the process.  */
	suspend ();
      break;

    case ignore:
      if (detail->exc)
	/* Blocking or ignoring a machine exception is fatal.
	   Otherwise we could just spin on the faulting instruction.  */
	goto fatal;

      /* Nobody cares about this signal.  If there was a call to resume
	 above in SIGCONT processing and we've left a thread suspended,
	 now's the time to set it going. */
      if (ss_suspended)
	{
	  assert (ss->thread != MACH_PORT_NULL);
	  err = __thread_resume (ss->thread);
	  assert_perror (err);
	  ss_suspended = 0;
	}
      break;

    sigbomb:
      /* We got a fault setting up the stack frame for the handler.
	 Nothing to do but die; BSD gets SIGILL in this case.  */
      detail->code = signo;	/* XXX ? */
      signo = SIGILL;

    fatal:
      act = core;
      /* FALLTHROUGH */

    case term:			/* Time to die.  */
    case core:			/* And leave a rotting corpse.  */
      /* Joist: all other threads in our task stopped (the Hurd has the
	 proc server do it).  A thread whose fault is being served is in
	 the fault's call and runs nothing.  */
      stop_all_threads ();
      /* No more user instructions will be executed.
	 The signal can now be considered delivered.  */
      hurdsig_reply (reply);

      {
	int status = W_EXITCODE (0, signo);
	/* Do a core dump if desired.  Only set the wait status bit saying we
	   in fact dumped core if the operation was actually successful.  */
	if (act == core && write_corefile (signo, detail))
	  status |= WCOREFLAG;
	/* Tell proc how we died and then stick the saber in the gut.  */
	_hurd_exit (status);
	/* NOTREACHED */
      }

    case handle:
      /* Call a handler for this signal.  */
      {
	struct sigcontext *scp, ocontext;
	struct joist_thread *rec;
	int prep;

	assert (ss->thread != MACH_PORT_NULL);

	/* Joist: the thread stopped and made ready (joist-intr.c), in the
	   place of thread_suspend, thread_abort and _hurdsig_abort_rpcs.
	   The Hurd's own critical section first, as there (it is counted
	   with the Joist ones so that the thread is marked and let go
	   on): any RPC in it is ended without restart.  */
	rec = rec_of (ss);
	if (rec == NULL)
	  {
	    /* Not a thread of htl's (or not yet: pending_signals, and the
	       search above, leave such a thread alone): there is no record
	       to stop it by.  Its own fault is fatal; any other signal
	       waits.  */
	    if (detail->exc)
	      goto fatal;
	    mark_waiting ();
	    break;
	  }
	if (ss_suspended)
	  {
	    /* Left suspended by SIGCONT's resume: counted once more by
	       the suspend below.  */
	    err = __thread_resume (ss->thread);
	    assert_perror (err);
	    ss_suspended = 0;
	  }
	{
	  /* Joist: the Hurd's critical section is looked at with the
	     thread stopped, as the Hurd does (suspended, then
	     __spin_lock_locked): __joist_sig_prepare reads the lock after
	     its suspend, and it is read again here only where the thread
	     is still stopped (JOIST_SIG_DELIVER).  Until 2026-12-13 it
	     was read here, before the thread was stopped: a thread that
	     entered a critical section between the two was given a
	     handler in it (seen: the handler's pwrite waiting for
	     _hurd_dtable_lock, which the thread held below it, for
	     ever).  */
	  int crit = 0;
	  int is_fault = fault_served != MACH_PORT_NULL
			 && ss->thread == fault_served;
	  prep = __joist_sig_prepare (ss->thread, rec,
				      (action->sa_flags & SA_RESTART) != 0,
				      is_fault, hurdsig_reply_cb, reply,
				      hold_of (ss),
				      (const unsigned int *)
				      &ss->critical_section_lock);
	  if (prep == JOIST_SIG_DELIVER)
	    crit = __spin_lock_locked (&ss->critical_section_lock);
	  if (prep == JOIST_SIG_GONE)
	    {
	      /* Joist: no such thread, though its state had not ended (a
		 thread that went without _hurd_sigstate_delete; htl's
		 always call it first, and wait there for SS's lock, which
		 is held here).  The state is ended here, so that it is
		 never chosen again; the signal, if it was sent to the
		 process, stays the process's for another thread, as above
		 (the Hurd's, and this file until 2026-12-13, dropped
		 it).  */
	      __sigfillset (&ss->blocked);
	      ((struct joist_sigstate *) ss)->dead = 1;
	      __joist_sig_ended_met++;
	      if (global && _hurd_sigstate_is_global_rcv (ss))
		{
		  post_mark_pending (_hurd_global_sigstate, signo, detail);
		  sig_again = 1;
		}
	      break;
	    }
	  if (prep == JOIST_SIG_FATAL || (is_fault && crit))
	    /* A fault where no handler can run and the instruction can't
	       be gone past.  */
	    goto fatal;
	  if (prep == JOIST_SIG_DELIVER && crit)
	    {
	      /* The thread is in a (Hurd) critical section.  Mark the
		 signal as pending.  When it finishes the critical
		 section, it will check for pending signals.  */
	      mark_waiting ();
	      __thread_resume (ss->thread);
	      break;
	    }
	  if (prep == JOIST_SIG_WAIT)
	    {
	      /* Joist: in a Call that is no RPC's (a fault mm or a pager
		 is serving, or one waiting for this thread): it can't be
		 ended, and the thread polls at nothing when it returns.
		 Or htl's cancel_lock of the thread is held, which a
		 handler's cancellation point would wait for for ever
		 (joist-intr.h).
		 Pending, the thread running; this thread looks again
		 shortly (__joist_sig_retry: msgportdemux.c's receive
		 waits no longer than that while one is so).  */
	      mark_waiting ();
	      ((struct joist_sigstate *) ss)->wait_call = 1;
	      __joist_sig_waiting = 1;
	      if (signo == SIGALRM)
		{
		  alarm_left = 1;
		  __atomic_store_n (&__joist_sig_alarm_waits, 1,
				    __ATOMIC_RELEASE);
		}
	      break;
	    }
	  if (prep == JOIST_SIG_DEFER)
	    {
	      /* Joist: no handler can run on it now; it is marked and
		 running, and polls when it can (joist-intr.c).  Pending
		 until then (pending_signals, below, leaves it).  */
	      mark_waiting ();
	      break;
	    }
	}
	thread_state.set = 0;

	if (ss->context)
	  {
	    /* We have a previous sigcontext that sigreturn was about
	       to restore when another signal arrived.  */

	    if (_hurdsig_catch_memory_fault (ss->context))
	      {
		/* We faulted reading the thread's stack.  Forget that
		   context and pretend it wasn't there.  It almost
		   certainly crash if this handler returns, but that's it's
		   problem.  */
		ss->context = NULL;
	      }
	    else
	      {
		/* Copy the context from the thread's stack before
		   we start diddling the stack to set up the handler.
		   Joist: and the FPU state it points to, which is in the
		   same frame (trampoline.c).  */
		ocontext = *ss->context;
		ss->context = &ocontext;
		__joist_sig_keep_xstate (&ocontext);
	      }
	    _hurdsig_end_catch_fault ();

	    assert (! __spin_lock_locked (&ss->critical_section_lock));
	  }

	/* Call the machine-dependent function to set the thread up
	   to run the signal handler, and preserve its old context.  */
	scp = _hurd_setup_sighandler (ss, action, handler, signo, detail,
				      0, &thread_state);
	if (scp == NULL)
	  goto sigbomb;

	/* Set the machine-independent parts of the signal context.  */

	{
	  /* Joist: no reply port.  */
	  scp->sc_reply_port = MACH_PORT_NULL;

	  /* Save the intr_port in use by the interrupted code,
	     and clear the cell before running the trampoline.  Joist: the
	     record's.  After a sigreturn that was interrupted it is what
	     that sigreturn had already put back (sigreturn.c).  */
	  scp->sc_intr_port = rec->intr_port;
	  __atomic_store_n (&rec->intr_port, 0, __ATOMIC_RELAXED);

	  ss->context = NULL;
	}

	/* Backdoor extra argument to signal handler.  */
	scp->sc_error = detail->error;

	/* Block requested signals while running the handler.  */
	scp->sc_mask = ss->blocked;
	__sigorset (&ss->blocked, &ss->blocked, &action->sa_mask);

	/* Also block SIGNO unless we're asked not to.  */
	if (! (action->sa_flags & (SA_RESETHAND | SA_NODEFER)))
	  __sigaddset (&ss->blocked, signo);

	/* Reset to SIG_DFL if requested.  SIGILL and SIGTRAP cannot
           be automatically reset when delivered; the system silently
           enforces this restriction.  */
	if (action->sa_flags & SA_RESETHAND
	    && signo != SIGILL && signo != SIGTRAP)
	  action->sa_handler = SIG_DFL;

	/* Any sigsuspend call must return after the handler does.  */
	wake_sigsuspend (ss);

	/* Start the thread running the handler (or possibly waiting for an
	   RPC reply before running the handler).  */
	err = __thread_set_state (ss->thread, MACHINE_THREAD_STATE_FLAVOR,
				  (natural_t *) &thread_state.basic,
				  MACHINE_THREAD_STATE_COUNT);
	assert_perror (err);
	err = __thread_resume (ss->thread);
	assert_perror (err);
	thread_state.set = 0;	/* Everything we know is now wrong.  */
	break;
      }
    }

  return ss;
#undef mark_pending
#undef mark_waiting
#undef suspend
#undef resume
#undef try_preemptor
}

/* Return the set of pending signals in SS which should be delivered. */
static sigset_t
pending_signals (struct hurd_sigstate *ss)
{
  /* We don't worry about any pending signals if we are stopped, nor if
     SS is in a critical section.  We are guaranteed to get a sig_post
     message before any of them become deliverable: either the SIGCONT
     signal, or a sig_post with SIGNO==0 as an explicit poll when the
     thread finishes its critical section.  */
  if (_hurd_stopped || __spin_lock_locked (&ss->critical_section_lock))
    return 0;

  /* Joist: nor if its thread has ended (its record is gone with it).  */
  if (((struct joist_sigstate *) ss)->dead)
    return 0;

  /* Joist: nor if its thread is marked (no handler could run on it when
     the signal came: joist-intr.c); it polls, as a thread leaving a
     critical section does.  Nor if it is in a Call that isn't an RPC's
     (post_signal's JOIST_SIG_WAIT): __joist_sig_retry looks again.  Nor if htl doesn't know the thread yet (one
     being made: post_signal): its own unblocking of its signals, when it
     starts, polls.  */
  if (ss->thread != MACH_PORT_NULL)
    {
      struct joist_thread *rec = rec_of (ss);
      if (rec == NULL
	  || ((struct joist_sigstate *) ss)->wait_call
	  || __atomic_load_n (&rec->crit_pending, __ATOMIC_RELAXED) != 0)
	return 0;
    }

  return _hurd_sigstate_pending (ss) & ~ss->blocked;
}

/* Post the specified pending signals in SS and return 1.  If one of
   them is traced, abort immediately and return 0.  SS must be locked on
   entry and will be unlocked in all cases.  */
static int
post_pending (struct hurd_sigstate *ss, sigset_t pending,
	      struct hurdsig_reply *reply)
{
  int signo;
  struct hurd_signal_detail detail;

  /* Make sure SS corresponds to an actual thread, since we assume it won't
     change in post_signal. */
  assert (ss->thread != MACH_PORT_NULL);

  for (signo = 1; signo < NSIG; ++signo)
    if (__sigismember (&pending, signo))
      {
	int from_global;
	detail = sigstate_clear_pending (ss, signo, &from_global);
	_hurd_sigstate_unlock (ss);
#ifdef JOIST_SIG_CHECK_STATES
	/* The tests' build (state_release): SS is not locked here, and its
	   thread may end.  Time for it to, so that what follows meets an
	   ended state often and not once in a great while.  */
	{
	  uint64_t t0, t1;
	  __joist_clock (&t0, NULL);
	  do
	    {
	      __sched_yield ();
	      __joist_clock (&t1, NULL);
	    }
	  while (t1 - t0 < 300000u);
	}
#endif

	/* Will reacquire the lock, except if the signal is traced.  */
	if (! post_signal (ss, signo, &detail, 0, reply, from_global))
	  return 0;
      }

  /* No more signals pending; SS->lock is still locked.  */
  _hurd_sigstate_unlock (ss);

  return 1;
}

#ifdef JOIST_SIG_TEST_PAUSE
/* The tests' build (joist-thread.h).  0: nobody; 1: a thread of glibc's
   own is at its start and waits, its state's lock not held; 2: the signal
   thread is about to look at every state and waits for it; 3: the
   starting thread holds its state's lock, and the signal thread goes
   on.  Every wait is bounded and yields the CPU (one CPU will do).  */
static int sig_test_step;
#define SIG_TEST_WAIT_NS 20000000u
#define SIG_TEST_HOLD_NS 2000000u

static int
sig_test_until (int step, unsigned int ns)
{
  uint64_t t0, t1;
  __joist_clock (&t0, NULL);
  do
    {
      if (__atomic_load_n (&sig_test_step, __ATOMIC_SEQ_CST) == step)
	return 1;
      __sched_yield ();
      __joist_clock (&t1, NULL);
    }
  while (t1 - t0 < ns);
  return 0;
}

void
__joist_sig_test_lock (struct hurd_sigstate *ss)
{
  int two = 2;
  __atomic_store_n (&sig_test_step, 1, __ATOMIC_SEQ_CST);
  (void) sig_test_until (2, SIG_TEST_WAIT_NS);
  __spin_lock (&ss->lock);
  if (__atomic_compare_exchange_n (&sig_test_step, &two, 3, 0,
				   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    /* The signal thread goes on, into its wait for this lock.  */
    (void) sig_test_until (-1, SIG_TEST_HOLD_NS);
  else
    __atomic_store_n (&sig_test_step, 0, __ATOMIC_SEQ_CST);
}

void
__joist_sig_test_unlocked (void)
{
  __atomic_store_n (&sig_test_step, 0, __ATOMIC_SEQ_CST);
}

/* The signal thread, about to look at every state.  */
static void
sig_test_meet (void)
{
  int one = 1;
  /* A program whose fault thread has not started yet: it is about to.  */
  if (__joist_sig_fault_thread == MACH_PORT_NULL)
    (void) sig_test_until (1, SIG_TEST_WAIT_NS);
  if (__atomic_compare_exchange_n (&sig_test_step, &one, 2, 0,
				   __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST))
    (void) sig_test_until (3, SIG_TEST_WAIT_NS);
}
#endif

/* Post all the pending signals of all threads and return 1.  If a traced
   signal is encountered, abort immediately and return 0.  */
static int
post_all_pending_signals (struct hurdsig_reply *reply)
{
  struct hurd_sigstate *ss;
  sigset_t pending = 0;

#ifdef JOIST_SIG_TEST_PAUSE
  sig_test_meet ();
#endif
  for (;;)
    {
      /* Joist: every thread is looked at from here (post_signal).  */
      sig_again = 0;
      __mutex_lock (&_hurd_siglock);
      for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
        {
	  _hurd_sigstate_lock (ss);

	  pending = pending_signals (ss);
	  if (pending)
	    /* post_pending() below will unlock SS. */
	    break;

	  _hurd_sigstate_unlock (ss);
	}
      __mutex_unlock (&_hurd_siglock);

      if (! pending)
	return 1;
      if (! post_pending (ss, pending, reply))
	return 0;
    }
}

/* Deliver a signal.  SS is not locked.  */
void
_hurd_internal_post_signal (struct hurd_sigstate *ss,
			    int signo, struct hurd_signal_detail *detail,
			    mach_port_t reply_port,
			    mach_msg_type_name_t reply_port_type,
			    int untraced)
{
  /* Reply to this sig_post message.  */
  struct hurdsig_reply reply_to =
    {
      .port = reply_port,
      .port_type = reply_port_type,
      .rpc = (untraced ? __msg_sig_post_untraced_reply : __msg_sig_post_reply),
    };
  struct hurdsig_reply *reply = &reply_to;

  ss = post_signal (ss, signo, detail, untraced, reply, 0);
  if (! ss)
    return;

  /* The signal was neither fatal nor traced.  We still hold SS->lock.  */
  if (signo != 0 && ss->thread != MACH_PORT_NULL)
    {
      /* The signal has either been ignored or is now being handled.  We can
	 consider it delivered and reply to the killer.  */
      hurdsig_reply (reply);

      /* Post any pending signals for this thread.  */
      if (! post_pending (ss, pending_signals (ss), reply))
	return;
      /* Joist: and for every thread, if one of the process's went back
	 to it (post_signal: its thread had ended).  */
      if (sig_again && ! post_all_pending_signals (reply))
	return;
    }
  else
    {
      /* If this was a process-wide signal or a poll request, we need
	 to check for pending signals for all threads.  */
      _hurd_sigstate_unlock (ss);
      if (! post_all_pending_signals (reply))
	return;

      /* All pending signals delivered to all threads.
	 Now we can send the reply message even for signal 0.  */
      hurdsig_reply (reply);
    }
}

/* Decide whether REFPORT enables the sender to send us a SIGNO signal.
   Returns zero if so, otherwise the error code to return to the sender.  */

static error_t
signal_allowed (int signo, mach_port_t refport)
{
  if (signo < 0 || signo >= NSIG)
    return EINVAL;

  if (refport == __mach_task_self ())
    /* Can send any signal.  */
    goto win;

  /* Avoid needing to check for this below.  */
  if (refport == MACH_PORT_NULL)
    return EPERM;

  switch (signo)
    {
    case SIGINT:
    case SIGQUIT:
    case SIGTSTP:
    case SIGHUP:
    case SIGINFO:
    case SIGTTIN:
    case SIGTTOU:
    case SIGWINCH:
      /* Job control signals can be sent by the controlling terminal.  */
      if (__USEPORT (CTTYID, port == refport))
	goto win;
      break;

    case SIGCONT:
      {
	/* A continue signal can be sent by anyone in the session.  */
	mach_port_t sessport;
	if (! __USEPORT (PROC, __proc_getsidport (port, &sessport)))
	  {
	    __mach_port_deallocate (__mach_task_self (), sessport);
	    if (refport == sessport)
	      goto win;
	  }
      }
      break;

    case SIGIO:
    case SIGURG:
      {
	/* Any io object a file descriptor refers to might send us
	   one of these signals using its async ID port for REFPORT.

	   This is pretty wide open; it is not unlikely that some random
	   process can at least open for reading something we have open,
	   get its async ID port, and send us a spurious SIGIO or SIGURG
	   signal.  But BSD is actually wider open than that!--you can set
	   the owner of an io object to any process or process group
	   whatsoever and send them gratuitous signals.

	   Someday we could implement some reasonable scheme for
	   authorizing SIGIO and SIGURG signals properly.  */

	int d;
	int lucky = 0;		/* True if we find a match for REFPORT.  */
	__mutex_lock (&_hurd_dtable_lock);
	for (d = 0; !lucky && (unsigned) d < (unsigned) _hurd_dtablesize; ++d)
	  {
	    struct hurd_userlink ulink;
	    io_t port;
	    mach_port_t asyncid;
	    if (_hurd_dtable[d] == NULL)
	      continue;
	    port = _hurd_port_get (&_hurd_dtable[d]->port, &ulink);
	    if (! __io_get_icky_async_id (port, &asyncid))
	      {
		if (refport == asyncid)
		  /* Break out of the loop on the next iteration.  */
		  lucky = 1;
		__mach_port_deallocate (__mach_task_self (), asyncid);
	      }
	    _hurd_port_free (&_hurd_dtable[d]->port, &ulink, port);
	  }
	__mutex_unlock (&_hurd_dtable_lock);
	/* If we found a lucky winner, we've set D to -1 in the loop.  */
	if (lucky)
	  goto win;
      }
    }

  /* If this signal is legit, we have done `goto win' by now.
     When we return the error, mig deallocates REFPORT.  */
  return EPERM;

 win:
  /* Deallocate the REFPORT send right; we are done with it.  */
  __mach_port_deallocate (__mach_task_self (), refport);

  return 0;
}

/* Implement the sig_post RPC from <hurd/msg.defs>;
   sent when someone wants us to get a signal.  */
kern_return_t
_S_msg_sig_post (mach_port_t me,
		 mach_port_t reply_port, mach_msg_type_name_t reply_port_type,
		 int signo, natural_t sigcode,
		 mach_port_t refport)
{
  error_t err;
  struct hurd_signal_detail d;

  if (err = signal_allowed (signo, refport))
    return err;

  /* Joist: as the int it is (SI_TIMER and its like are negative).  The
     Hurd's widens the natural_t to exc_subcode's long without the sign,
     so on x86-64 a preemptor for SI_TIMER (setitimer's reload) never
     matches.  A kill's code has its sender's pid in it (joist-sigcode.h),
     which is the siginfo's alone (trampoline.c, sigtimedwait.c): a
     preemptor's range sees SI_USER, as before.  */
  d.code = (int) sigcode;
  d.exc_subcode = joist_sigcode_plain (d.code);
  d.exc = 0;

  /* Post the signal to a global receiver thread (or mark it pending in
     the global sigstate).  This will reply when the signal can be
     considered delivered.  */
  /* Joist: the reply is owed on the Call being served (hurdsig_reply):
     MACH_PORT_DEAD says so, there is no port.  */
  _hurd_internal_post_signal (_hurd_global_sigstate,
			      signo, &d, MACH_PORT_DEAD, reply_port_type,
			      0); /* Stop if traced.  */

  return MIG_NO_REPLY;		/* Already replied.  */
}

/* Implement the sig_post_untraced RPC from <hurd/msg.defs>;
   sent when the debugger wants us to really get a signal
   even if we are traced.  */
kern_return_t
_S_msg_sig_post_untraced (mach_port_t me,
			  mach_port_t reply_port,
			  mach_msg_type_name_t reply_port_type,
			  int signo, natural_t sigcode,
			  mach_port_t refport)
{
  error_t err;
  struct hurd_signal_detail d;

  if (err = signal_allowed (signo, refport))
    return err;

  /* Joist: as the int it is (SI_TIMER and its like are negative).  The
     Hurd's widens the natural_t to exc_subcode's long without the sign,
     so on x86-64 a preemptor for SI_TIMER (setitimer's reload) never
     matches.  A kill's code has its sender's pid in it (joist-sigcode.h),
     which is the siginfo's alone (trampoline.c, sigtimedwait.c): a
     preemptor's range sees SI_USER, as before.  */
  d.code = (int) sigcode;
  d.exc_subcode = joist_sigcode_plain (d.code);
  d.exc = 0;

  /* Post the signal to the designated signal-receiving thread.  This will
     reply when the signal can be considered delivered.  */
  _hurd_internal_post_signal (_hurd_global_sigstate,
			      signo, &d, MACH_PORT_DEAD, reply_port_type,
			      1); /* Untraced flag. */

  return MIG_NO_REPLY;		/* Already replied.  */
}

/* Joist: what waited for a thread to be out of a Call that is no RPC's
   (post_signal's JOIST_SIG_WAIT) is tried again: msgportdemux.c's loop,
   when its receive has waited a millisecond with __joist_sig_waiting
   set.  A thread still in its Call is left once more.  */

void
__joist_sig_retry (void)
{
  struct hurd_sigstate *ss;
  __joist_sig_waiting = 0;
  __mutex_lock (&_hurd_siglock);
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    ((struct joist_sigstate *) ss)->wait_call = 0;
  __mutex_unlock (&_hurd_siglock);
  alarm_left = 0;
  (void) post_all_pending_signals (NULL);
  /* No SIGALRM was left for its thread again: none waits (one a poll or
     its thread's fault had delivered meanwhile is known gone here, no
     earlier).  */
  if (!alarm_left)
    __atomic_store_n (&__joist_sig_alarm_waits, 0, __ATOMIC_RELEASE);
}

/* Joist: the poll (joist-intr.c's __joist_sig_poll: a thread that found
   its pending mark), served as msg_sig_post with signal 0 from the task
   itself: the poll port's send right is the task's alone.  The reply is
   owed on the Call being served.  */
void
__joist_sig_poll_serve (void)
{
  struct hurd_signal_detail d;
  struct hurd_sigstate *ss;
  d.code = d.exc_subcode = 0;
  d.exc = 0;
  /* A thread found in its poll before the poll was received was left
     for later (__joist_sig_prepare's JOIST_SIG_WAIT): this may be its
     poll, so every such thread is looked at again now (one still
     waiting to be received, or in its fault's Call, is left once
     more).  */
  __mutex_lock (&_hurd_siglock);
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    ((struct joist_sigstate *) ss)->wait_call = 0;
  __mutex_unlock (&_hurd_siglock);
  _hurd_internal_post_signal (_hurd_global_sigstate, 0, &d, MACH_PORT_DEAD,
			      MACH_MSG_TYPE_MAKE_SEND_ONCE, 0);
}

/* Joist: the signal state of the thread whose thread capability THREAD
   came with a fault, or NULL.  A thread capability has no identity, so
   the thread is found by its TLS base (read through the capability),
   which is its TCB, where its Joist record is: no pointer from outside is
   followed.  */
static struct hurd_sigstate *
fault_sigstate (mach_port_t thread)
{
  struct joist_regs j;
  struct hurd_sigstate *ss;
  if (!MACH_PORT_VALID (thread)
      || joist_regs_read (thread, &j) != KERN_SUCCESS)
    return NULL;
  __mutex_lock (&_hurd_siglock);
  for (ss = _hurd_sigstates; ss != NULL; ss = ss->next)
    {
      struct joist_thread *rec = rec_of (ss);
      if (rec != NULL
	  && (uintptr_t) rec - offsetof (tcbhead_t, joist) == j.tls)
	break;
    }
  __mutex_unlock (&_hurd_siglock);
  return ss;
}

/* Joist: the first opcode byte and the ModRM byte of the instruction at
   PC, past its prefixes; 0 if it can't be read.  */
static int
fault_opcode (uintptr_t pc, unsigned int *op, unsigned int *modrm)
{
  const unsigned char *volatile p = (const unsigned char *) pc;
  int ok = 0;
  if (_hurdsig_catch_fault (__sigmask (SIGSEGV) | __sigmask (SIGBUS),
			    p, p + 16))
    return 0;
  for (int i = 0; i < 14; i++)
    {
      unsigned int b = p[i];
      if (b == 0x66 || b == 0x67 || b == 0xf0 || b == 0xf2 || b == 0xf3
	  || b == 0x2e || b == 0x36 || b == 0x3e || b == 0x26 || b == 0x64
	  || b == 0x65 || (b & 0xf0) == 0x40)
	continue;
      *op = b;
      *modrm = p[i + 1];
      ok = 1;
      break;
    }
  _hurdsig_end_catch_fault ();
  return ok;
}

/* Joist: a fault message (0009, 0027; docs/abi.md) made the signal and
   the detail the Hurd's _hurd_exception2signal makes of a Mach exception.
   Every word is from outside the signal thread (the kernel's, or mm's
   code passed on): the kind is one of the five or the fault is SIGSEGV's;
   a passed code gives a signal and si_code only if they are ones mm
   gives; the addresses are only ever reported (si_addr) or compared (a
   preemptor's range), never followed, but for the pc, read under
   _hurdsig_catch_memory_fault.  */
static int
fault_signal (uint64_t r0, uint64_t addr, uint64_t pc, uint64_t flags,
	      struct hurd_signal_detail *d)
{
  unsigned int kind = r0 & 0xff, access = (r0 >> 8) & 0xff;
  unsigned int op = 0, modrm = 0;
  d->error = 0;
  d->exc_code = kind;
  d->exc_subcode = 0;
  switch (kind)
    {
    case 1:			/* a page fault */
    default:
      d->exc = EXC_BAD_ACCESS;
      d->exc_subcode = kind == 1 ? addr : 0;
      if (kind == 1 && (r0 & 0x10000u))
	{
	  /* Passed on by the pager with its code (mm's: the signal in
	     bits 16-23, Linux's numbers; si_code below).  */
	  unsigned int msig = (r0 >> 48) & 0xff, mcode = (r0 >> 32) & 0xffff;
	  if (msig == 7 && (mcode == BUS_ADRERR || mcode == BUS_OBJERR))
	    {
	      d->code = mcode;
	      d->error = d->exc_code = KERN_MEMORY_ERROR;
	      return SIGBUS;
	    }
	  if (msig == 11 && (mcode == SEGV_MAPERR || mcode == SEGV_ACCERR))
	    {
	      d->code = mcode;
	      d->error = d->exc_code = (mcode == SEGV_MAPERR
					? KERN_INVALID_ADDRESS
					: KERN_PROTECTION_FAILURE);
	      return SIGSEGV;
	    }
	}
      /* No pager, or a code that isn't one of its: by the access (bit 3:
	 the page was there).  The error is Mach's exception code for it,
	 as the Hurd's _hurd_exception2signal leaves it (a preemptor's
	 hurd_catch_signal returns it).  */
      d->code = kind == 1 && !(access & 0x8) ? SEGV_MAPERR : SEGV_ACCERR;
      d->error = d->exc_code = (d->code == SEGV_MAPERR
				? KERN_INVALID_ADDRESS
				: KERN_PROTECTION_FAILURE);
      return SIGSEGV;
    case 2:			/* general protection: no address */
      {
	/* A breakpoint instruction is this on Joist (the kernel's gate
	   for #BP isn't the user's to call: #GP, the pc at the int3):
	   SIGTRAP, and the caller moves the pc past it, where #BP would
	   have left it.  */
	const unsigned char *volatile p = (const unsigned char *) pc;
	int bp = 0;
	if (!_hurdsig_catch_memory_fault (p))
	  {
	    bp = *p == 0xcc;
	    _hurdsig_end_catch_fault ();
	  }
	if (bp)
	  {
	    d->exc = EXC_BREAKPOINT;
	    d->code = TRAP_BRKPT;
	    return SIGTRAP;
	  }
      }
      d->exc = EXC_BAD_ACCESS;
      d->code = SEGV_ACCERR;
      return SIGSEGV;
    case 3:			/* invalid opcode */
      d->exc = EXC_BAD_INSTRUCTION;
      d->code = ILL_ILLOPC;
      return SIGILL;
    case 4:			/* #DE, #MF, #XM */
      d->exc = EXC_ARITHMETIC;
      /* The kernel doesn't say which; a division's is told by its
	 instruction (F6 or F7, /6 or /7).  Which floating-point exception
	 it is is in the thread's FPU state, which its record doesn't hold
	 (docs/abi.md): FPE_FLTINV for them all.  */
      d->code = (fault_opcode (pc, &op, &modrm)
		 && (op == 0xf6 || op == 0xf7) && ((modrm >> 3) & 7) >= 6)
		? FPE_INTDIV : FPE_FLTINV;
      return SIGFPE;
    case 5:			/* any other exception */
      {
	/* A breakpoint (the pc is after its int3) or a single step (the
	   trap flag) is SIGTRAP; anything else (#SS, #AC, ...) SIGSEGV
	   with no address.  */
	const unsigned char *volatile p = (const unsigned char *) (pc - 1);
	int bp = 0;
	if (!_hurdsig_catch_memory_fault (p))
	  {
	    bp = *p == 0xcc;
	    _hurdsig_end_catch_fault ();
	  }
	if (bp || (flags & 0x100))
	  {
	    d->exc = EXC_BREAKPOINT;
	    d->code = bp ? TRAP_BRKPT : TRAP_TRACE;
	    return SIGTRAP;
	  }
	d->exc = EXC_BAD_ACCESS;
	d->code = SEGV_ACCERR;
	return SIGSEGV;
      }
    }
}

/* Joist: a fault message served (the Hurd's _S_catch_exception_raise,
   hurd/catch-exc.c): R0 the kind and code, ADDR the address, PC the
   faulting pc, THREAD the faulting thread's capability as it arrived.
   The signal is posted to that thread, which is in the fault's call
   until the caller answers "resume": it then runs its handler, or the
   instruction again if a preemptor's handler mended things.  A fault no
   handler can be run for ends the task here with the signal's status
   (post_signal's fatal case), as does one from a thread the signal state
   doesn't know.  */
void
__joist_sig_fault (uint64_t r0, uint64_t addr, uint64_t pc, mach_port_t thread)
{
  struct hurd_signal_detail d;
  struct hurd_sigstate *ss = fault_sigstate (thread);
  struct joist_regs j = { .pc = ~(uint64_t) 0 };
  uint64_t flags = 0;
  int signo;

  if (MACH_PORT_VALID (thread) && joist_regs_read (thread, &j) == KERN_SUCCESS)
    {
      flags = j.flags;
      /* The pc is the thread's own, as the kernel has it, not the
	 message's.  */
      pc = j.pc;
    }
  signo = fault_signal (r0, addr, pc, flags, &d);
  if (signo == SIGTRAP && (r0 & 0xff) == 2 && pc == j.pc)
    {
      /* An int3 that came as #GP (fault_signal): on past it.  */
      j.pc += 1;
      (void) __joist_sys (JOIST_SYS_THREAD_WRITE_REGS, thread, (uintptr_t) &j,
			  0, 0, NULL);
    }
  /* The capability was this message's (a new name each time).  */
  if (MACH_PORT_VALID (thread))
    (void) __mach_port_deallocate (__mach_task_self (), thread);

  if (ss == NULL || ss->thread == _hurd_msgport_thread
      || ss->thread == __joist_sig_fault_thread)
    {
      /* Not a thread a handler can run on.  */
      stop_all_threads ();
      _hurd_exit (W_EXITCODE (0, signo));
    }

  fault_served = ss->thread;
  /* (Out of its Call when this is answered: what waited for that is
     posted below.)  */
  ((struct joist_sigstate *) ss)->wait_call = 0;
  /* Deliver it to the faulting thread; then what else is pending for it
     (signals that came while its fault waited to be served).  */
  ss = post_signal (ss, signo, &d, 0, NULL, 0);
  if (ss != NULL)
    (void) post_pending (ss, pending_signals (ss), NULL);
  fault_served = MACH_PORT_NULL;
  if (sig_again)
    (void) post_all_pending_signals (NULL);
}

extern void __mig_init (void *);

#include <mach/task_special_ports.h>

/* Initialize the message port, _hurd_global_sigstate, and start the
   signal thread.  */

/* The signal thread made, as a pthread, and its name known
   (_hurdsig_init, and a fork's child: __joist_sig_fork_child).  */
static void
sig_thread_start (void)
{
  pthread_t thread;
  pthread_attr_t attr;
  void *addr;
  size_t size;

  /* When pthread is being used, we need to make the signal thread a
     proper pthread.  Otherwise it cannot use mutex_lock et al, which
     will be the pthread versions.  Various of the message port RPC
     handlers need to take locks, so we need to be able to call into
     pthread code and meet its assumptions about how our thread and
     its stack are arranged.  Since pthread puts it there anyway,
     we'll let the signal thread's per-thread variables be found as for
     any normal pthread, and just leave the magic __hurd_sigthread_*
     values all zero so they'll be ignored.  */

#pragma weak __libc_pthread_create
#pragma weak __pthread_detach
#pragma weak __pthread_getattr_np
#pragma weak __pthread_attr_getstack
  /* Joist: its failure checked (the wait below would never end).  Not a
     receiver of the process's signals, from its state's making on
     (joist-thread.h, sig_own_thread): in a fork's child too, where htl
     would mark it.  */
  __joist_thread_self ()->sig_own_thread = 1;
  int cerr = __libc_pthread_create (&thread, NULL, &_hurd_msgport_receive,
				    NULL);
  __joist_thread_self ()->sig_own_thread = 0;
  if (cerr != 0)
    __libc_fatal ("Joist: can't start the signal thread\n");

  /* Record signal thread stack layout for fork() */
  __pthread_getattr_np (thread, &attr);
  __pthread_attr_getstack (&attr, &addr, &size);
  __hurd_sigthread_stack_base = (uintptr_t) addr;
  __hurd_sigthread_stack_end = __hurd_sigthread_stack_base + size;

  __pthread_detach(thread);

  /* Joist: the signal thread isn't one of the program's threads: its
     making counted it in htl's __pthread_total, and it never ends, so
     the last thread of the program to leave by pthread_exit would
     not end the program (seen: glibc's htl/tst-basic3 and
     tst-cleanup0 with a process port).  The Hurd's pt-sysdep.c takes
     one off before the signal thread is made; Joist's doesn't (a
     program with no process port has no signal thread), so it is
     taken off here.  */
  atomic_fetch_add_relaxed (&__pthread_total, -1);

  /* XXX We need the thread port for the signal thread further on
     in this thread (see hurdfault.c:_hurdsigfault_init).
     Therefore we block until _hurd_msgport_thread is initialized
     by the newly created thread.  This really shouldn't be
     necessary; we should be able to fetch the thread port for a
     pthread from here.  */
  while (_hurd_msgport_thread == 0)
    __sched_yield ();	/* Joist: Mach's swtch_pri is no call of its */
}

void
_hurdsig_init (const int *intarray, size_t intarraysize)
{
  error_t err;
  vm_size_t stacksize;
  struct hurd_sigstate *ss;

  __mutex_init (&_hurd_siglock);

  err = __mach_port_allocate (__mach_task_self (),
			      MACH_PORT_RIGHT_RECEIVE,
			      &_hurd_msgport);
  assert_perror (err);

  /* Joist: into the signal thread's set (below) first: a port joins a
     set only while it has no send right (0005: its badge is the set's
     endpoint's from then on).  */
  err = __mach_port_allocate (__mach_task_self (),
			      MACH_PORT_RIGHT_PORT_SET, &__joist_sig_set);
  assert_perror (err);
  err = __mach_port_move_member (__mach_task_self (), _hurd_msgport,
				 __joist_sig_set);
  assert_perror (err);

  /* Make a send right to the signal port.  */
  err = __mach_port_insert_right (__mach_task_self (),
				  _hurd_msgport,
				  _hurd_msgport,
				  MACH_MSG_TYPE_MAKE_SEND);
  assert_perror (err);

  /* Joist: the message port, the fault port and the poll port are
     members of one set, the endpoint the signal thread receives on, told
     apart by the port a request came to (its badge: 0005).  The fault
     port's and the poll port's send rights stay in this task: a message
     on either is the kernel's (the task's exception handler, set below)
     or one of this task's own threads'.  */
  {
    mach_port_t *p[2] = { &__joist_sig_fault_port, &__joist_sig_poll_port };
    for (int i = 0; i < 2; i++)
      {
	mach_port_t name;
	err = __mach_port_allocate (__mach_task_self (),
				    MACH_PORT_RIGHT_RECEIVE, &name);
	assert_perror (err);
	err = __mach_port_move_member (__mach_task_self (), name,
				       __joist_sig_set);
	assert_perror (err);
	err = __mach_port_insert_right (__mach_task_self (), name, name,
					MACH_MSG_TYPE_MAKE_SEND);
	assert_perror (err);
	*p[i] = name;
      }
  }
  /* A thread that finds its pending mark polls (joist-thread.h).  */
  __joist_crit_hook = __joist_sig_poll;

  /* Initialize the global signal state.  */
  _hurd_global_sigstate = _hurd_thread_sigstate (MACH_PORT_NULL);

  /* We block all signals, and let actual threads pull them from the
     pending mask.  */
  __sigfillset(& _hurd_global_sigstate->blocked);

  /* Initialize the main thread's signal state.  */
  ss = _hurd_self_sigstate ();

  /* Mark it as a process-wide signal receiver.  Threads in this set use
     the common action vector in _hurd_global_sigstate.  */
  _hurd_sigstate_set_global_rcv (ss);

  /* Copy inherited signal settings from our parent (or pre-exec process
     state) */
  if (intarraysize > INIT_SIGMASK)
    ss->blocked = intarray[INIT_SIGMASK];
  if (intarraysize > INIT_SIGPENDING)
    _hurd_global_sigstate->pending = intarray[INIT_SIGPENDING];
  if (intarraysize > INIT_SIGIGN && intarray[INIT_SIGIGN] != 0)
    {
      int signo;
      for (signo = 1; signo < NSIG; ++signo)
	if (intarray[INIT_SIGIGN] & __sigmask(signo))
	  _hurd_global_sigstate->actions[signo].sa_handler = SIG_IGN;
    }

  /* Start the signal thread listening on the message port.  */

#pragma weak __libc_pthread_create
  if (!__libc_pthread_create)
    {
      err = __thread_create (__mach_task_self (), &_hurd_msgport_thread);
      assert_perror (err);

      stacksize = __vm_page_size * 8; /* Small stack for signal thread.  */
      err = __mach_setup_thread_call (__mach_task_self (),
				      _hurd_msgport_thread,
				      _hurd_msgport_receive,
				      (vm_address_t *) &__hurd_sigthread_stack_base,
				      &stacksize);
      assert_perror (err);
      err = __mach_setup_tls (_hurd_msgport_thread);
      assert_perror (err);

      __hurd_sigthread_stack_end = __hurd_sigthread_stack_base + stacksize;

      /* Reinitialize the MiG support routines so they will use a per-thread
	 variable for the cached reply port.  */
      __mig_init ((void *) __hurd_sigthread_stack_base);

      err = __thread_resume (_hurd_msgport_thread);
      assert_perror (err);
    }
  else
    sig_thread_start ();

  /* Receive exceptions on the signal port.  Joist: the fault port is the
     task's exception handler (0027): every fault mm passes on, and every
     other fault, of any thread without a handler of its own (the signal
     thread has one: hurdfault.c).  The handler is named by the slot its
     send right is in, the port's own name.  */
  if (__joist_sys (JOIST_SYS_TASK_SET_FAULT, JOIST_SLOT_TASK,
		   __joist_sig_fault_port, 0, 0, NULL) != JOIST_OK)
    __libc_fatal ("Joist: can't set the task's fault handler\n");

  /* Sanity check.  Any pending, unblocked signals should have been
     taken by our predecessor incarnation (i.e. parent or pre-exec state)
     before packing up our init ints.  This assert is last (not above)
     so that signal handling is all set up to handle the abort.  */
  assert ((ss->pending &~ ss->blocked) == 0);

  /* Joist, exec (Phase 7 step 7): a signal that came to the old program
     once its execve had begun was left pending for this one (the init
     ints' INIT_SIGPENDING, in the process's pending set above).  What
     this thread doesn't block is delivered now: the signal thread is
     asked to look, as a thread that finds its mark asks.  The Hurd's
     start-up never looks: there such a signal waits for the next one.  */
  if ((_hurd_global_sigstate->pending & ~ss->blocked) != 0)
    __joist_sig_poll ();
}
/* fork's child (Phase 7 step 6, the design's item 4; _Fork.c), its one
   thread: the parent's signal thread isn't in it.  Its ports are, as new
   receive rights under the same names (the names table's rewrite: the
   message port, the set, the fault and poll ports), so only the thread
   is made again, and the task's fault handler named (a new task has
   none); then the fault thread (hurdfault.c).  Nothing if the parent had
   no signal thread (no process port).  */
void
__joist_sig_fork_child (void)
{
  if (_hurd_msgport == MACH_PORT_NULL || _hurd_msgport_thread == 0)
    return;
  _hurd_msgport_thread = 0;
  /* (No alarm waits for a thread here: the pending sets are empty, and
     the parent's signal thread, that would have said so, isn't.)  */
  alarm_left = 0;
  __atomic_store_n (&__joist_sig_alarm_waits, 0, __ATOMIC_RELEASE);
  sig_thread_start ();
  if (__joist_sys (JOIST_SYS_TASK_SET_FAULT, JOIST_SLOT_TASK,
		   __joist_sig_fault_port, 0, 0, NULL) != JOIST_OK)
    __libc_fatal ("Joist: can't set the task's fault handler\n");
  __joist_sig_fault_fork_child ();
  /* Neither is a receiver of the process's signals, as in the parent:
     each was made so (sig_own_thread; pt-sigstate-init.c).  htl's rule
     alone (every thread made after the first two is one) marked both
     here, its count of threads being the parent's, and a signal sent to
     the process could be given to the signal thread, which then stops
     itself to deliver it (seen: kill of itself in a fork's child never
     returned).  Until 2026-12-25 the marks were cleared here, on states
     already on the list.  */
}

				/* XXXX */
/* Reauthenticate with the proc server.  */

static void
reauth_proc (mach_port_t new)
{
  error_t err;
  mach_port_t ref, newproc;

  ref = __mach_reply_port ();
  err = HURD_PORT_USE (&_hurd_ports[INIT_PORT_PROC],
		       __proc_reauthenticate (port, ref,
					      MACH_MSG_TYPE_MAKE_SEND));
  if (err)
    {
      __mach_port_destroy (__mach_task_self (), ref);
      return;
    }

  err = __auth_user_authenticate (new, ref,
                                  MACH_MSG_TYPE_MAKE_SEND,
                                  &newproc);
  __mach_port_destroy (__mach_task_self (), ref);
  if (err)
    return;

  if (newproc == MACH_PORT_NULL)
    {
      /* Old versions of the proc server did not recreate the process
         port when reauthenticating, and passed MACH_PORT_NULL through
         the auth server.  That must be what we're dealing with.  */

      /* Set the owner of the process here too. */
      __mutex_lock (&_hurd_id.lock);
      if (!_hurd_check_ids ())
	HURD_PORT_USE (&_hurd_ports[INIT_PORT_PROC],
		       __proc_setowner (port,
					(_hurd_id.gen.nuids
					 ? _hurd_id.gen.uids[0] : 0),
					!_hurd_id.gen.nuids));
      __mutex_unlock (&_hurd_id.lock);

      return;
    }

  err = __proc_reauthenticate_complete (newproc);
  if (err)
    {
      __mach_port_deallocate (__mach_task_self (), newproc);
      return;
    }

  _hurd_port_set (&_hurd_ports[INIT_PORT_PROC], newproc);

  (void) &reauth_proc;		/* Silence compiler warning.  */
}
text_set_element (_hurd_reauth_hook, reauth_proc);

/* Like `getenv', but safe for the signal thread to run.
   If the environment is trashed, this will just return NULL.  */

const char *
_hurdsig_getenv (const char *variable)
{
  if (__libc_enable_secure)
    return NULL;

  if (_hurdsig_catch_memory_fault (__environ))
    /* We bombed in getenv.  */
    return NULL;
  else
    {
      const size_t len = strlen (variable);
      char *value = NULL;
      char *volatile *ep = __environ;
      while (*ep)
	{
	  const char *p = *ep;
	  _hurdsig_fault_preemptor.first = (unsigned long int) p;
	  _hurdsig_fault_preemptor.last = (unsigned long int) -1;
	  if (! strncmp (p, variable, len) && p[len] == '=')
	    {
	      size_t valuelen;
	      p += len + 1;
	      valuelen = strlen (p);
	      _hurdsig_fault_preemptor.last = (long int) (p + valuelen);
	      value = malloc (++valuelen);
	      if (value)
		memcpy (value, p, valuelen);
	      break;
	    }
	  _hurdsig_fault_preemptor.first = (unsigned long int) ++ep;
	  _hurdsig_fault_preemptor.last = (unsigned long int) (ep + 1);
	}
      _hurdsig_end_catch_fault ();
      return value;
    }
}
