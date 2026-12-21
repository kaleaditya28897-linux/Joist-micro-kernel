/* Threads' stacks freed, htl on Joist: the idle stacks, a thread's last
   instructions (Phase 7 step 5, part 2; joist-stack.h).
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

#include <mach.h>
#include <sched.h>
#include <libc-lock.h>
#include <tls.h>
#include "joist-stack.h"
#include "joist-forktime.h"
#include "joist-sys.h"
#include "joist-thread.h"
#include "joist-ports.h"

/* What is kept idle at most: 16 stacks and 40 MiB of addresses (nptl's
   limit is 40 MiB, about four stacks of the default 8 MiB; 16, because
   small stacks would otherwise keep hundreds of mm's regions).  */
#define JOIST_STACKS_KEPT 16u
#define JOIST_STACKS_KEPT_BYTES (40u << 20)

/* The idle stacks, the newest first.  Its lock is taken in a Joist
   critical section, as every Joist lock (joist-thread.h), and no call to
   mm is made while it is held: what is to be unmapped is taken off the
   list under it and unmapped after.  */
static struct joist_stack *idle;
unsigned int __joist_threads_ending;
__libc_lock_define_initialized (static, idle_lock)

static struct joist_thread *
idle_enter (void)
{
  struct joist_thread *self = __joist_thread_self ();
  __joist_crit_enter (self);
  __libc_lock_lock (idle_lock);
  return self;
}

static void
idle_leave (struct joist_thread *self)
{
  __libc_lock_unlock (idle_lock);
  __joist_crit_leave (self);
}

/* Whether the thread of the idle stack R has made its last store: only
   then is the stack anybody else's.  */
static inline int
is_off (const struct joist_stack *r)
{
  return __atomic_load_n (&r->off, __ATOMIC_ACQUIRE) != 0;
}

/* Under the lock.  The stacks over the limit taken off the list: the
   chain of them.  The newest KEPT stacks within KEPT_BYTES stay.  A stack
   whose thread is not off it yet stays and is not counted: it is when the
   list is next looked at, so for a moment the list can hold more than the
   limit by the number of threads ending at once.  */
static struct joist_stack *
over_limit (unsigned int kept, size_t kept_bytes)
{
  struct joist_stack *out = NULL;
  unsigned int n = 0;
  size_t bytes = 0;
  for (struct joist_stack **p = &idle; *p != NULL;)
    {
      struct joist_stack *r = *p;
      if (!is_off (r))
	{
	  p = &r->next;
	  continue;
	}
      if (n < kept && r->size <= kept_bytes - bytes)
	{
	  n++;
	  bytes += r->size;
	  p = &r->next;
	  continue;
	}
      *p = r->next;
      r->next = out;
      out = r;
    }
  return out;
}

/* Outside the lock: each stack of the chain unmapped (its record is in
   it: read first).  How many.  */
static unsigned int
unmap_chain (struct joist_stack *out)
{
  unsigned int n = 0;
  while (out != NULL)
    {
      struct joist_stack *next = out->next;
      (void) __vm_deallocate (__mach_task_self (), out->base, out->size);
      out = next;
      n++;
    }
  return n;
}

void *
__joist_stack_take (size_t size)
{
  struct joist_stack *found = NULL;
  struct joist_thread *self = idle_enter ();
  for (struct joist_stack **p = &idle; *p != NULL; p = &(*p)->next)
    if ((*p)->size == size && is_off (*p))
      {
	found = *p;
	*p = found->next;
	break;
      }
  struct joist_stack *out = over_limit (JOIST_STACKS_KEPT,
					JOIST_STACKS_KEPT_BYTES);
  idle_leave (self);
  (void) unmap_chain (out);
  return found != NULL ? (void *) found->base : NULL;
}

void
__joist_stack_idle (struct joist_stack *rec)
{
  __atomic_store_n (&rec->off, 0, __ATOMIC_RELEASE);
  struct joist_thread *self = idle_enter ();
  rec->next = idle;
  idle = rec;
  struct joist_stack *out = over_limit (JOIST_STACKS_KEPT,
					JOIST_STACKS_KEPT_BYTES);
  idle_leave (self);
  (void) unmap_chain (out);
}

unsigned int
__joist_stack_flush (void)
{
  struct joist_thread *self = idle_enter ();
  struct joist_stack *out = over_limit (0, 0);
  idle_leave (self);
  return unmap_chain (out);
}

/* fork's child (Phase 7 step 6, the design's item 4 and step 5 part 2's
   item 8), its one thread, before any other: the parent's other threads
   are not in the child, and none of them will make its last store.  Every
   stack on the list is off (its thread was ending in the parent), and
   each other thread's stack REC is put on it, off.  The lock as new: no
   thread held it (_Fork stopped none inside a critical section).  */
void
__joist_stack_fork_child (void)
{
  __libc_lock_init (idle_lock);
  for (struct joist_stack *r = idle; r != NULL; r = r->next)
    __atomic_store_n (&r->off, 1, __ATOMIC_RELAXED);
}

void
__joist_stack_adopt (struct joist_stack *rec)
{
  for (struct joist_stack *r = idle; r != NULL; r = r->next)
    if (r == rec)
      return;
  __atomic_store_n (&rec->off, 1, __ATOMIC_RELAXED);
  rec->next = idle;
  idle = rec;
}

/* __joist_thread_last (WORD, THREAD, FIRST): every operand of the calls is
   in a register before the store, the store is one instruction, and the
   delete's `syscall' is the next (for the first thread the kill's, which
   ends it; should it return, the delete follows, its operands from
   registers the kernel keeps: joist-sys.h).  No stack: no push, no call,
   no return.  The kernel takes a system call's registers in its own
   memory.  */
#define JOIST_SYS_THREAD_KILL 33
_Static_assert (JOIST_SYS_CAP_DELETE == 23 && JOIST_SYS_THREAD_KILL == 33,
		"__joist_thread_last's numbers");
__asm__ (".text\n"
	 ".type __joist_thread_last, @function\n"
	 ".hidden __joist_thread_last\n"
	 ".globl __joist_thread_last\n"
	 "__joist_thread_last:\n"
	 "	movq %rdi, %rbx\n"		/* the word */
	 "	movl %esi, %ebp\n"		/* the thread's capability */
	 "	testl %edx, %edx\n"
	 "	movl %ebp, %edi\n"
	 "	movl $0, %esi\n"
	 "	movl $0, %edx\n"
	 "	movl $0, %r10d\n"
	 "	movl $0, %r8d\n"
	 "	movl $0, %r9d\n"
	 "	jnz 1f\n"
	 "	movl $23, %eax\n"		/* JOIST_SYS_CAP_DELETE */
	 "	movb $1, (%rbx)\n"		/* the last store */
	 "	syscall\n"
	 "	ud2\n"
	 "1:	movl $33, %eax\n"		/* JOIST_SYS_THREAD_KILL */
	 "	movb $1, (%rbx)\n"		/* the last store */
	 "	syscall\n"
	 "	movl %ebp, %edi\n"
	 "	movl $0, %esi\n"
	 "	movl $0, %edx\n"
	 "	movl $0, %r10d\n"
	 "	movl $0, %r8d\n"
	 "	movl $0, %r9d\n"
	 "	movl $23, %eax\n"
	 "	syscall\n"
	 "	ud2\n"
	 ".size __joist_thread_last, .-__joist_thread_last\n");

/* The turns that only give up the CPU: the thread waited for is most
   often a few instructions from its store, on another CPU or the next to
   run on this one.  */
#define JOIST_WAIT_YIELDS 8u

/* (joist-forktime.h: a turn counted, and how long it was.)  */
#ifdef JOIST_FORK_TIMING
# define WAIT_TIME_FROM() uint64_t wait_from = joist_fork_tsc ()
# define WAIT_TIME_TO(count, ticks) \
  do									      \
    if (__joist_fork_times != 0)					      \
      {									      \
	__joist_fork_times[count]++;					      \
	__joist_fork_times[ticks] += joist_fork_tsc () - wait_from;	      \
      }									      \
  while (0)
#else
# define WAIT_TIME_FROM() ((void) 0)
# define WAIT_TIME_TO(count, ticks) ((void) 0)
#endif

void
__joist_wait_turn (unsigned int *turns)
{
  struct joist_thread *self = __joist_thread_self ();
  /* (A thread with no notification yet can only give up the CPU: the
     first thread before the second is made.)  */
  if (*turns < JOIST_WAIT_YIELDS || self->recv == 0)
    {
      ++*turns;
      WAIT_TIME_FROM ();
      (void) __sched_yield ();
      WAIT_TIME_TO (FT_YIELDS, FT_YIELD_TICKS);
      return;
    }
  /* A millisecond on the thread's own notification, on a bit nobody
     signals (joist-thread.h): its time running out ends it, or an abort
     (a signal for the thread: the caller looks again either way).  */
  WAIT_TIME_FROM ();
  (void) __joist_thread_wait (self, JOIST_BIT_SLEEP, 1000000u);
  WAIT_TIME_TO (FT_SLEEPS, FT_SLEEP_TICKS);
}
