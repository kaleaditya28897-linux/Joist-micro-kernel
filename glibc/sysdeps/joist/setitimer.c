/* Joist replaces sysdeps/mach/hurd/setitimer.c (Phase 7 step 5): the
   Hurd's file, its timer thread made Joist's way.  The Hurd's is a bare
   Mach thread that times out in mach_msg on a port nobody sends to, sends
   msg_sig_post with that port for the reply, and is suspended, aborted
   and resumed to be told of a new value.  Joist has no mach_msg, so the
   timer thread is a thread of htl's that waits on its own notification
   for the time left, sends msg_sig_post (SIGALRM) as any thread does, and
   is told of a new value by a signal to its notification.  It is never
   ended: disarmed, it waits for the next value.  No signal is delivered
   to it.  The reload in the signal thread (restart_itimer) is the Hurd's.
   Changes marked "Joist:".

   Copyright (C) 1994-2026 Free Software Foundation, Inc.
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
#include <stddef.h>
#include <errno.h>
#include <sys/time.h>
#include <time.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/sigpreempt.h>
#include <hurd/msg_request.h>
#include <mach.h>
#include <mach/message.h>
#include <mach/setup-thread.h>
#include <pthreadP.h>
#include <tls.h>
#include "joist-sys.h"
#include "joist-ports.h"
#include "joist-thread.h"
#include "joist-stack.h"

#define JOIST_SYS_SIGNAL 14

/* XXX Temporary cheezoid implementation of ITIMER_REAL/SIGALRM.  */

spin_lock_t _hurd_itimer_lock = SPIN_LOCK_INITIALIZER;
struct itimerval _hurd_itimerval; /* Current state of the timer.  */
mach_port_t _hurd_itimer_port;	/* Port the timer thread blocks on.  */
thread_t _hurd_itimer_thread;	/* Thread waiting for timeout.  */
int _hurd_itimer_thread_suspended; /* Nonzero if that thread is suspended.  */
vm_address_t _hurd_itimer_thread_stack_base; /* Base of its stack.  */
vm_size_t _hurd_itimer_thread_stack_size; /* Size of its stack.  */
struct timeval _hurd_itimer_started; /* Time the thread started waiting.  */

/* Joist: the capability that wakes the timer thread (its notification's
   JOIST_BIT_SIGWAKE), once it runs; whether it has been started; and a
   count of the values set, by which it knows the one it waited for is
   still the one.  */
static mach_port_t itimer_wake;
static int itimer_starting;
static unsigned int itimer_gen;
/* Joist: 1 from the moment the timer thread finds a value's time out
   until the SIGALRM it then has posted is delivered, or marked pending
   (its msg_sig_post answered).  Under _hurd_itimer_lock.  __setitimer
   waits for it to be 0 before it sets a value: an alarm on its way when
   a program stops or sets its timer has run its handler (or is pending,
   if blocked) before setitimer returns, and none comes after a stop.
   (Without it one came after setitimer had returned with a zero value,
   whenever the call met a value's end: seen 4 to 22 times in 300 stops
   timed so, on 1 and 4 CPUs; the Hurd's has the same window.)
   A SIGALRM the signal thread left for a thread in a Call that is no
   RPC's (a page fault's: hurdsig.c's JOIST_SIG_WAIT) is answered too, and
   delivered a millisecond later: still on its way, and the timer thread
   keeps this 1 until the signal thread has looked again and not left it
   (__joist_sig_alarm_waits).  (Without that: an alarm after a stop
   whenever the stopping thread was in a fault as it came; the glibctest
   signals mode's 200 stops in page faults, 46 of them on 4 CPUs.)  */
static int itimer_posting;
extern int __joist_sig_alarm_waits;

static void
quantize_timeval (struct timeval *tv)
{
  static time_t quantum = -1;

  if (quantum == -1)
    quantum = 1000000 / __getclktck ();

  tv->tv_usec = ((tv->tv_usec + (quantum - 1)) / quantum) * quantum;
  if (tv->tv_usec >= 1000000)
    {
      ++tv->tv_sec;
      tv->tv_usec -= 1000000;
    }
}

static inline void
subtract_timeval (struct timeval *from, const struct timeval *subtract)
{
  from->tv_usec -= subtract->tv_usec;
  from->tv_sec -= subtract->tv_sec;
  while (from->tv_usec < 0)
    {
      --from->tv_sec;
      from->tv_usec += 1000000;
    }
}

/* Function run by the itimer thread.  Joist: a thread of htl's (above).
   It waits for the time left of the value set, and if that value is
   still the one when the time is out, has SIGALRM posted; the signal
   thread reloads or disables the timer before it delivers it
   (restart_itimer).  */

static void *
timer_thread (void *arg)
{
  struct joist_thread *self = __joist_thread_self ();
  struct hurd_sigstate *ss = _hurd_self_sigstate ();

  /* No signal is ever delivered to this thread: none unblocked, and its
     state was made not a receiver of the process's signals (its maker,
     below); that mark is not changed here, on a state the signal thread
     may be looking at.  */
#ifdef JOIST_SIG_TEST_PAUSE
  /* The tests' build: the lock taken with the signal thread made to wait
     for it inside _hurd_sigstate_lock (joist-thread.h).  */
  __joist_sig_test_lock (ss);
#else
  __spin_lock (&ss->lock);
#endif
  ss->blocked = ~(sigset_t) 0;
  __spin_unlock (&ss->lock);
#ifdef JOIST_SIG_TEST_PAUSE
  __joist_sig_test_unlocked ();
#endif

  mach_port_t wake = __joist_thread_sigwake (self);
  __spin_lock (&_hurd_itimer_lock);
  _hurd_itimer_thread = ss->thread;
  itimer_wake = wake;
  __spin_unlock (&_hurd_itimer_lock);
  if (wake == MACH_PORT_NULL)
    return NULL;

  while (1)
    {
      unsigned int gen;
      uint64_t left = JOIST_FOREVER;
      time_value_t tv;

      __host_get_time (__mach_host_self (), &tv);
      __spin_lock (&_hurd_itimer_lock);
      gen = itimer_gen;
      if ((_hurd_itimerval.it_value.tv_sec
	   | _hurd_itimerval.it_value.tv_usec) != 0)
	{
	  /* What is left of it: its value, less the time since it was
	     set.  */
	  int64_t us = ((int64_t) _hurd_itimerval.it_value.tv_sec * 1000000
			+ _hurd_itimerval.it_value.tv_usec)
		       - (((int64_t) tv.seconds * 1000000 + tv.microseconds)
			  - ((int64_t) _hurd_itimer_started.tv_sec * 1000000
			     + _hurd_itimer_started.tv_usec));
	  left = us > 0 ? (uint64_t) us * 1000u : 0;
	}
      __spin_unlock (&_hurd_itimer_lock);

      /* 0: woken (a new value: looked at again); 1: the time is out; 2:
	 aborted (looked at again).  */
      if (__joist_thread_wait (self, JOIST_BIT_SIGWAKE, left) != 1)
	continue;
      __spin_lock (&_hurd_itimer_lock);
      int due = gen == itimer_gen;
      if (due)
	{
	  /* Not twice for one value: the signal thread's reload (or
	     disabling) makes the next one.  */
	  itimer_gen++;
	  itimer_posting = 1;
	}
      __spin_unlock (&_hurd_itimer_lock);
      if (due)
	{
	  /* Answered when the signal thread has reloaded the timer and
	     delivered the signal or marked it pending.  */
	  (void) __msg_sig_post (_hurd_msgport, SIGALRM, SI_TIMER,
				 __mach_task_self ());
	  /* (As __setitimer waits for this thread: the signal thread
	     looks again by the clock, a millisecond after it left one.)  */
	  unsigned int turns = 0;
	  while (__atomic_load_n (&__joist_sig_alarm_waits,
				  __ATOMIC_ACQUIRE) != 0)
	    __joist_wait_turn (&turns);
	  __spin_lock (&_hurd_itimer_lock);
	  itimer_posting = 0;
	  __spin_unlock (&_hurd_itimer_lock);
	}
    }
}

/* Forward declaration.  */
static int setitimer_locked (const struct itimerval *new,
			     struct itimerval *old, void *crit,
			     int hurd_siglocked);

static sighandler_t
restart_itimer (struct hurd_signal_preemptor *preemptor,
		struct hurd_sigstate *ss,
		int *signo, struct hurd_signal_detail *detail)
{
  /* This function gets called in the signal thread
     each time a SIGALRM is arriving (even if blocked).  */
  struct itimerval it;

  /* Either reload or disable the itimer.  */
  __spin_lock (&_hurd_itimer_lock);
  it.it_value = it.it_interval = _hurd_itimerval.it_interval;
  setitimer_locked (&it, NULL, NULL, 1);

  /* Continue with normal delivery (or hold, etc.) of SIGALRM.  */
  return SIG_ERR;
}


/* Called before any normal SIGALRM signal is delivered.
   Reload the itimer, or disable the itimer.  */

static int
setitimer_locked (const struct itimerval *new, struct itimerval *old,
		  void *crit, int hurd_siglocked)
{
  struct itimerval newval;
  struct timeval now, remaining, elapsed;
  struct timeval old_interval;
  error_t err;

  if (!new)
    {
      /* Just return the current value in OLD without changing anything.
	 This is what BSD does, even though it's not documented. */
      if (old)
	*old = _hurd_itimerval;
      spin_unlock (&_hurd_itimer_lock);
      _hurd_critical_section_unlock (crit);
      return 0;
    }

  newval = *new;
  quantize_timeval (&newval.it_interval);
  quantize_timeval (&newval.it_value);
  if ((newval.it_value.tv_sec | newval.it_value.tv_usec) != 0)
    {
      /* Make sure the itimer thread is set up.  */

      /* Set up a signal preemptor global for all threads to
	 run `restart_itimer' each time a SIGALRM would arrive.  */
      static struct hurd_signal_preemptor preemptor =
	{
	  __sigmask (SIGALRM), SI_TIMER, SI_TIMER,
	  &restart_itimer,
	};
      if (!hurd_siglocked)
	__mutex_lock (&_hurd_siglock);
      if (! preemptor.next && _hurdsig_preemptors != &preemptor)
	{
	  preemptor.next = _hurdsig_preemptors;
	  _hurdsig_preemptors = &preemptor;
	  _hurdsig_preempted_set |= preemptor.signals;
	}
      if (!hurd_siglocked)
	__mutex_unlock (&_hurd_siglock);

      /* Joist: the timer thread is running by now (__setitimer started
	 it before taking the lock; the signal thread's reload is of a
	 timer that was set).  */
      if (itimer_wake == MACH_PORT_NULL)
	{
	  err = EAGAIN;
	  goto out;
	}
    }

  if ((newval.it_value.tv_sec | newval.it_value.tv_usec) != 0 || old != NULL)
    {
      /* Calculate how much time is remaining for the pending alarm.  */
      {
	time_value_t tv;
	__host_get_time (__mach_host_self (), &tv);
	now.tv_sec = tv.seconds;
	now.tv_usec = tv.microseconds;
      }
      elapsed = now;
      subtract_timeval (&elapsed, &_hurd_itimer_started);
      remaining = _hurd_itimerval.it_value;
      if (timercmp (&remaining, &elapsed, <))
	{
	  /* Hmm.  The timer should have just gone off, but has not been reset.
	     This is a possible timing glitch.  The alarm will signal soon. */
	  /* XXX wrong */
	  remaining.tv_sec = 0;
	  remaining.tv_usec = 0;
	}
      else
	subtract_timeval (&remaining, &elapsed);

      /* Remember the old reload interval before changing it.  */
      old_interval = _hurd_itimerval.it_interval;

      /* Record the starting time that the timer interval relates to.  */
      _hurd_itimer_started = now;
    }

  /* Load the new itimer value.  */
  _hurd_itimerval = newval;

  /* Joist: the timer thread told to look at the value again, whatever it
     is now (disarmed, it waits with no limit).  */
  itimer_gen++;
  if (itimer_wake != MACH_PORT_NULL)
    (void) __joist_sys (JOIST_SYS_SIGNAL, itimer_wake, 0, 0, 0, NULL);

  __spin_unlock (&_hurd_itimer_lock);
  _hurd_critical_section_unlock (crit);

  if (old != NULL)
    {
      old->it_value = remaining;
      old->it_interval = old_interval;
    }
  return 0;

 out:
  __spin_unlock (&_hurd_itimer_lock);
  _hurd_critical_section_unlock (crit);
  return __hurd_fail (err);
}

/* Set the timer WHICH to *NEW.  If OLD is not NULL,
   set *OLD to the old value of timer WHICH.
   Returns 0 on success, -1 on errors.  */
int
__setitimer (enum __itimer_which which, const struct itimerval *new,
	     struct itimerval *old)
{
  void *crit;
  int ret;
  unsigned int turns = 0;

  switch (which)
    {
    default:
      return __hurd_fail (EINVAL);

    case ITIMER_VIRTUAL:
    case ITIMER_PROF:
      return __hurd_fail (ENOSYS);

    case ITIMER_REAL:
      break;
    }

  /* Joist: the timer thread started, the first time a timer is set: here,
     before the critical section and the lock (it is a thread of htl's:
     pthread_create takes locks and may wait).  */
  if (new != NULL
      && (new->it_value.tv_sec | new->it_value.tv_usec) != 0)
    {
      int start;
      __spin_lock (&_hurd_itimer_lock);
      start = !itimer_starting;
      itimer_starting = 1;
      __spin_unlock (&_hurd_itimer_lock);
      if (start)
	{
	  pthread_t thread;
#pragma weak __libc_pthread_create
#pragma weak __pthread_detach
	  /* (Not a receiver of the process's signals, from its state's
	     making on: joist-thread.h, sig_own_thread.)  */
	  __joist_thread_self ()->sig_own_thread = 1;
	  int cerr = !__libc_pthread_create
		     || __libc_pthread_create (&thread, NULL, &timer_thread,
					       NULL);
	  __joist_thread_self ()->sig_own_thread = 0;
	  if (cerr)
	    {
	      __spin_lock (&_hurd_itimer_lock);
	      itimer_starting = 0;
	      __spin_unlock (&_hurd_itimer_lock);
	      return __hurd_fail (EAGAIN);
	    }
	  __pthread_detach (thread);
	}
      /* (Another thread's start, or this one's, has run that far.)  */
      while (_hurd_itimer_thread == MACH_PORT_NULL)
	__sched_yield ();	/* Joist: Mach's swtch_pri is no call of its */
    }

retry:
  crit = _hurd_critical_section_lock ();
  __spin_lock (&_hurd_itimer_lock);
  /* Joist: an alarm on its way (itimer_posting): waited for, outside the
     lock and the critical section, whose end runs the handler if the
     signal was left pending for this thread meanwhile.  A handler that
     sets the timer (SIGALRM's own, often) waits here only until the
     timer thread has its answer, which doesn't wait for the handler.  */
  if (new != NULL && itimer_posting)
    {
      __spin_unlock (&_hurd_itimer_lock);
      _hurd_critical_section_unlock (crit);
      /* Phase 7 step 5, part 2: the first turns give up the CPU, later
	 ones sleep a millisecond (joist-stack.h's __joist_wait_turn), so
	 that the timer thread runs whatever its priority; giving up the
	 CPU alone lets only threads of this one's priority run.  */
      __joist_wait_turn (&turns);
      goto retry;
    }
  ret = setitimer_locked (new, old, crit, 0);
  if (ret == -1 && errno == EINTR)
    /* Got a signal while inside an RPC of the critical section, retry again */
    goto retry;

  return ret;
}

static void
fork_itimer (void)
{
  /* We must restart the itimer in the child.  */

  struct itimerval it;

  __spin_lock (&_hurd_itimer_lock);
  _hurd_itimer_thread = MACH_PORT_NULL;
  /* Joist: no timer thread in the child until a timer is set there
     (fork is Phase 7 step 6's).  */
  itimer_wake = MACH_PORT_NULL;
  itimer_starting = 0;
  itimer_posting = 0;		/* (no alarm is on its way here) */
  it = _hurd_itimerval;
  it.it_value = it.it_interval;

  setitimer_locked (&it, NULL, NULL, 0);

  (void) &fork_itimer;		/* Avoid gcc optimizing out the function.  */
}
text_set_element (_hurd_fork_child_hook, fork_itimer);

weak_alias (__setitimer, setitimer)
