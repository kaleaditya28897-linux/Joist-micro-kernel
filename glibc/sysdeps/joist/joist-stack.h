/* Threads' stacks freed, htl on Joist (Phase 7 step 5, part 2).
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

/* The end of a thread is a system call made on its own stack, and unmapping
   takes locks, so a thread can't unmap its own stack: another does, once the
   thread has said, with its last store, that it will touch the stack no
   more.

   The top 64 bytes of every stack htl allocates are a record
   (struct joist_stack); the thread starts below it (pt-setup.c).  A stack
   the program supplied (pthread_attr_setstack) has none: none of its bytes
   are ours.  An ending thread puts its record on the list of idle stacks
   with OFF 0 while it can still take locks (__joist_stack_idle), and its
   last instructions (__joist_thread_last) store 1 there and delete the
   thread's capability, on registers alone.  Whoever reads OFF as 1 may
   unmap the stack or give it to a new thread (__joist_stack_take).  At
   most JOIST_STACKS_KEPT idle stacks and JOIST_STACKS_KEPT_BYTES of
   addresses are kept; what is over is unmapped by the next thread to end
   or to be created.  */

#ifndef _JOIST_STACK_H
#define _JOIST_STACK_H 1

#include <stddef.h>
#include <stdint.h>
#include <mach.h>

struct joist_stack
{
  struct joist_stack *next;	/* in the idle list (its lock) */
  uintptr_t base;		/* the mapping's first byte */
  size_t size;			/* its bytes, whole pages, the guard's too */
  size_t guard;			/* bytes at BASE with no access, whole pages */
  /* 0 while the thread may use the stack; 1 from its last store (the low
     byte, by __joist_thread_last; read whole).  */
  uint32_t off;
  uint32_t unused[7];
};
#define JOIST_STACK_RECORD 64u
_Static_assert (sizeof (struct joist_stack) == JOIST_STACK_RECORD,
		"the record at a stack's top");

/* The mapping of a stack htl allocates: GUARDSIZE and STACKSIZE as
   pthread_create has them (the guard rounded up to pages, as it asks
   __pthread_stack_alloc), the whole rounded up to pages, as vm_map
   does.  */
static inline size_t __attribute__ ((unused))
__joist_stack_guard (size_t guardsize)
{
  return (guardsize + __vm_page_size - 1) / __vm_page_size * __vm_page_size;
}

static inline size_t __attribute__ ((unused))
__joist_stack_size (size_t guardsize, size_t stacksize)
{
  return (__joist_stack_guard (guardsize) + stacksize + __vm_page_size - 1)
	 / __vm_page_size * __vm_page_size;
}

/* The record of the stack mapped at BASE, SIZE bytes (whole pages).  */
static inline struct joist_stack * __attribute__ ((unused))
__joist_stack_record (void *base, size_t size)
{
  return (struct joist_stack *) ((uintptr_t) base + size
				 - JOIST_STACK_RECORD);
}

/* An idle stack of SIZE bytes (whole pages) whose thread is off it, taken
   from the list: its base, or NULL.  What the list holds over its limit
   is unmapped.  */
extern void *__joist_stack_take (size_t size) attribute_hidden;
/* The calling thread, ending, puts its own stack's record REC on the
   list, OFF 0, and unmaps what the list holds over its limit.  It takes a
   lock and calls mm: before the thread's last lock
   (pt-thread-terminate.c).  */
extern void __joist_stack_idle (struct joist_stack *rec) attribute_hidden;
/* Every idle stack whose thread is off it unmapped (mm has no room for a
   new one): how many.  */
extern unsigned int __joist_stack_flush (void) attribute_hidden;

/* fork's child (_Fork.c, Phase 7 step 6): every stack on the list off,
   and another thread's stack REC put on it, off (once).  The child's one
   thread only, before it makes another.  */
extern void __joist_stack_fork_child (void) attribute_hidden;
extern void __joist_stack_adopt (struct joist_stack *rec) attribute_hidden;

/* How many threads are ending: counted before htl's entry for the thread
   says MACH_PORT_DEAD, and no longer once the thread is past its last
   lock (pt-thread-terminate.c).  From the mark on a fork's stop neither
   suspends the thread nor sees it, so it waits until the count is 0
   (_Fork.c's stop_others).  */
extern unsigned int __joist_threads_ending attribute_hidden;
/* The calling thread's last instructions: 1 stored in the byte at WORD
   (its stack's record's OFF, or its structure's `terminated'), then the
   kernel's delete of its own capability THREAD, which ends it; for the
   task's first thread (FIRST), whose capability may not be the last, the
   kernel's kill of itself before.  After the store it touches no memory.
   If the delete returns, an illegal instruction.  */
extern void __joist_thread_last (void *word, thread_t thread, int first)
  __attribute__ ((__noreturn__)) attribute_hidden;

/* A wait for something another thread is about to do, a few instructions
   or a call away (an ending thread's last store, pt-join.c; an alarm on
   its way, setitimer.c): one turn of it.  The first turns give up the CPU;
   later ones sleep a millisecond each, so that the thread waited for
   runs whatever its priority.  *TURNS counts them: 0 at first.  Not a
   cancellation point; it holds no lock.  */
extern void __joist_wait_turn (unsigned int *turns) attribute_hidden;

#endif
