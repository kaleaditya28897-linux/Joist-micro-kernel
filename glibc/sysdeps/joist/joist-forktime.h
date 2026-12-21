/* Where a fork's time goes (Phase 7 step 7, the design's item 10): time
   stamps, in a build with JOIST_FORK_TIMING alone.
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

#ifndef _JOIST_FORKTIME_H
#define _JOIST_FORKTIME_H 1

/* _Fork.c, _exit.c and joist-stack.c store the TSC at the points below in
   the page __joist_fork_times names, if it names one: a page the parent
   and its children share (MAP_SHARED), set by the measuring program
   (user/glibctest/fork.c's forkbench), which reads it after each round.
   mm (servers/mm/mm.c) and procstub (user/procstub/procstub.c) keep their
   own, under the same flag.  Off by default: `make JOIST_FORK_TIMING=yes'
   for glibc, -DJOIST_FORK_TIMING for the others.  */

enum
{
  /* The parent, in order.  */
  FT_START,		/* (the program) before fork */
  FT_ENTER,		/* _Fork */
  FT_LOCKED,		/* the fork locks held */
  FT_STOPPED,		/* the other threads stopped */
  FT_PLANNED,		/* the names to copy chosen: mm is called next */
  FT_CLONED,		/* mm's answer */
  FT_GROWN,		/* the child's capability leaves there */
  FT_SPAWNED,		/* its thread made, the registers set, and a context */
  FT_COPIED,		/* the capabilities copied */
  FT_RESUMED,		/* the other threads running again */
  FT_PROOF,		/* procstub's proof made */
  FT_CHILD,		/* proc_child answered */
  FT_TASK2PROC,		/* proc_task2proc */
  FT_TASK2PID,		/* proc_task2pid */
  FT_KEPT,		/* MM_REQ_CLONE_DONE */
  FT_RUN,		/* the child's thread let run */
  FT_LEAVE,		/* _Fork's return */
  FT_FORKED,		/* (the program) fork returned, waitpid next */
  FT_WAITED,		/* (the program) waitpid returned */
  /* The child, in order.  */
  FT_C_START,		/* fork_child */
  FT_C_NAMES,		/* the names table rewritten */
  FT_C_THREADS,		/* its thread's objects, the thread table */
  FT_C_HOOKS,		/* the Hurd's part, the hooks */
  FT_C_SIGNAL,		/* the signal and fault threads made */
  FT_C_MSGPORT,		/* proc_setmsgport */
  FT_C_PIDS,		/* proc_getpids */
  FT_C_LEAVE,		/* _Fork's return */
  FT_C_EXIT,		/* _hurd_exit */
  FT_C_MARKED,		/* proc_mark_exit */
  FT_C_END,		/* task_terminate next */
  /* __joist_wait_turn's, in the parent and the child: the turns that gave
     up the CPU, those that slept, and the TSC ticks of either.  */
  FT_YIELDS, FT_YIELD_TICKS, FT_SLEEPS, FT_SLEEP_TICKS,
  FT_N
};

#ifdef JOIST_FORK_TIMING
# include <stdint.h>
extern volatile uint64_t *__joist_fork_times;
static inline uint64_t
joist_fork_tsc (void)
{
  uint32_t lo, hi;
  __asm__ __volatile__ ("lfence; rdtsc" : "=a" (lo), "=d" (hi));
  return (uint64_t) hi << 32 | lo;
}
# define FORK_TIME(i) \
  do									      \
    if (__joist_fork_times != 0)					      \
      __joist_fork_times[i] = joist_fork_tsc ();			      \
  while (0)
#else
# define FORK_TIME(i) ((void) 0)
#endif

#endif
