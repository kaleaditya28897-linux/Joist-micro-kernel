/* fork on Joist (Phase 7 step 6, the design's items 3 and 4).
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

/* The Hurd's sysdeps/mach/hurd/_Fork.c kept where it can be: its hooks,
   _hurd_fork_locks, its order (the locks, the stop, the child made, its
   ports, proc_child last before the child runs; in the child the port
   cells, the signal states, the hooks, the signal thread), with Joist's
   work under it (docs/phase7-plan.md, step 6, items 3 and 4):

   Parent.  The other threads suspended through their capabilities (the
   task holds them; the Hurd asks proc_dostop): the signal thread first,
   then the fault thread, then htl's table, each only if it isn't
   suspended already (and so resumed only if this did it); none may be in
   a Joist critical section (it would hold one of libc's own locks, the
   names table's, the reservations', the IPC buffers', the windows', the
   contexts', a futex bucket's, the idle stacks'), else those inside one
   are resumed alone, to leave it, and it is tried again.  mm's MM_REQ_CLONE makes the child, pending, with a
   copy of the memory and the regions (0011, 0023, 0030).  The child's one
   thread first grows its capability space's leaves (cspace_grow is a
   task's own call: a stub, __joist_fork_grow); then the parent copies the
   names __jn_fork_plan lists (cap_copy_batch, 32 at a time, the slot the
   same) and gives the child its task (name 1), its thread (the caller's
   thread's name) and its scheduling context; the threads stopped are
   resumed.  procstub is told (proc_child, with a capability to the child
   that is only proof: GRANT), gives the child's process port
   (proc_task2proc), which goes to the child's INIT_PORT_PROC name; the
   pid (proc_task2pid).  MM_REQ_CLONE_DONE keeps the child, and its
   thread runs: at __joist_fork_resume, with the callee-saved registers,
   the stack pointer, MXCSR and the x87 control word the caller saved
   (__joist_fork_save, as setjmp), so that it returns from _Fork with 0,
   on the copy of the caller's stack.  Any failure before CLONE_DONE:
   CLONE_DONE cancel (mm destroys the child: nothing of it is left, and a
   parent killed half way leaves nothing either, mm's pending rule); once
   procstub knows it, the child's zombie waited for.

   Child (fork_child, below): the thread's record made the child's, the
   names table rewritten (__jn_fork_child: receive rights made again under
   their names, the parent's per-thread names forgotten), the futex
   buckets and the thread's notification made again, the other threads
   gone from htl's table and their stacks idle, then the Hurd's: the port
   cells unlocked, the signal states, the hooks; the signal thread and the
   fault thread made again, the message port given to procstub, the
   pids.  */

#include <errno.h>
#include <unistd.h>
#include <hurd.h>
#include <hurd/signal.h>
#include <hurd/port.h>
#include <hurd/fd.h>
#include <assert.h>
#include <tls.h>
#include <lowlevellock.h>
#include <ldsodefs.h>
#include <htl/pt-internal.h>
#include <malloc/malloc-internal.h>
#include <unwind-link.h>
#include "set-hooks.h"
#include "hurdmalloc.h"		/* XXX */
#include "joist-ports.h"
#include "joist-names.h"
#include "joist-sys.h"
#include "joist-thread.h"
#include "joist-state.h"
#include "joist-stack.h"

#undef __fork

/* Things that want to be locked while forking.  */
symbol_set_declare (_hurd_fork_locks)

/* Things that want to be called before we fork, to prepare the parent for
   task_create, when the new child task will inherit our address space.  */
DEFINE_HOOK (_hurd_fork_prepare_hook, (void));

/* Things that want to be called when we are forking, with the above all
   locked.  They are passed the task port of the child.  The child process
   is all set up except for doing proc_child, and has no threads yet.  */
DEFINE_HOOK (_hurd_fork_setup_hook, (void));

/* Things to be run in the child fork.  */
DEFINE_HOOK (_hurd_fork_child_hook, (void));

/* Things to be run in the parent fork.  */
DEFINE_HOOK (_hurd_fork_parent_hook, (void));

extern void __joist_sig_fork_child (void) attribute_hidden;
extern thread_t __joist_sig_fault_thread;
/* htl's list of structures free for the next thread (pt-alloc.c).  */
extern struct __pthread *__pthread_free_threads;
extern pthread_mutex_t __pthread_free_threads_lock;

#define JOIST_SYS_RECV_SLOTS	16
#define JOIST_SYS_CAP_GIVE	25
#define JOIST_SYS_CAP_COPY_BATCH 28
#define JOIST_SYS_TASK_DESTROY	31
#define JOIST_SYS_THREAD_SPAWN	32
#define JOIST_SYS_THREAD_SUSPEND 34
#define JOIST_SYS_THREAD_RESUME	35
#define JOIST_SYS_SC_CREATE	50
#define JOIST_SYS_SC_BIND	51
#define JOIST_SYS_YIELD		54
#define JOIST_OBJ_TASK		3
#define JOIST_COPY_BATCH	32u
#define JOIST_SLOT_NONE16	0xffffu
#define JOIST_MM_CLONE		0x10004u
#define JOIST_MM_CLONE_DONE	0x10008u
#define JOIST_MM_CLONE_KEEP	0u
#define JOIST_MM_CLONE_CANCEL	1u

/* What the caller saves and its child's thread loads (the stubs below):
   the callee-saved registers, the stack pointer and the return address
   __joist_fork_save returns to, MXCSR and the x87 control word (a
   spawned thread starts from FNINIT's and MXCSR 0x1f80: docs/abi.md).  */
struct fork_regs
{
  uint64_t rbx, rbp, r12, r13, r14, r15, rsp, pc;
  uint32_t mxcsr;
  uint16_t fcw;
  uint16_t pad;
};
_Static_assert (__builtin_offsetof (struct fork_regs, mxcsr) == 64
		&& __builtin_offsetof (struct fork_regs, fcw) == 68,
		"the stubs' offsets");

/* 0, as setjmp; 1 when the child's thread arrives through
   __joist_fork_resume.  */
extern int __joist_fork_save (struct fork_regs *r)
  __attribute__ ((returns_twice)) attribute_hidden;
extern void __joist_fork_resume (void) attribute_hidden;
extern void __joist_fork_grow (void) attribute_hidden;

/* The grow stub's word when it is done, in RBX (the parent reads it):
   FORK_GROWN, or FORK_GROWN | FORK_GROW_ERR | the kernel's error.  */
#define FORK_GROWN	0x666f726b00000000ull	/* "fork" */
#define FORK_GROW_ERR	0x100ull

__asm__ (".text\n"
	 ".type __joist_fork_save, @function\n"
	 ".hidden __joist_fork_save\n"
	 ".globl __joist_fork_save\n"
	 "__joist_fork_save:\n"
	 "	movq %rbx, 0(%rdi)\n"
	 "	movq %rbp, 8(%rdi)\n"
	 "	movq %r12, 16(%rdi)\n"
	 "	movq %r13, 24(%rdi)\n"
	 "	movq %r14, 32(%rdi)\n"
	 "	movq %r15, 40(%rdi)\n"
	 "	leaq 8(%rsp), %rax\n"
	 "	movq %rax, 48(%rdi)\n"
	 "	movq (%rsp), %rax\n"
	 "	movq %rax, 56(%rdi)\n"
	 "	stmxcsr 64(%rdi)\n"
	 "	fnstcw 68(%rdi)\n"
	 "	xorl %eax, %eax\n"
	 "	ret\n"
	 ".size __joist_fork_save, .-__joist_fork_save\n"
	 /* The child's thread, RDI the saved record (in the copy of the
	    caller's stack): the registers loaded, and a return from
	    __joist_fork_save with 1.  */
	 ".type __joist_fork_resume, @function\n"
	 ".hidden __joist_fork_resume\n"
	 ".globl __joist_fork_resume\n"
	 "__joist_fork_resume:\n"
	 "	movq 0(%rdi), %rbx\n"
	 "	movq 8(%rdi), %rbp\n"
	 "	movq 16(%rdi), %r12\n"
	 "	movq 24(%rdi), %r13\n"
	 "	movq 32(%rdi), %r14\n"
	 "	movq 40(%rdi), %r15\n"
	 "	ldmxcsr 64(%rdi)\n"
	 "	fldcw 68(%rdi)\n"
	 "	movq 48(%rdi), %rsp\n"
	 "	movl $1, %eax\n"
	 "	jmpq *56(%rdi)\n"
	 ".size __joist_fork_resume, .-__joist_fork_resume\n"
	 /* The child's thread's first run, before the parent copies the
	    capabilities: RBX the leaves to grow (bit i: leaf i; 0 is built
	    in), on registers alone (no stack); cspace_grow (26) for each,
	    then RBX the word above, and yield (54) until the parent stops
	    the thread.  The kernel keeps RBX, RBP, RDI and RSI.  */
	 ".type __joist_fork_grow, @function\n"
	 ".hidden __joist_fork_grow\n"
	 ".globl __joist_fork_grow\n"
	 "__joist_fork_grow:\n"
	 "	movl $1, %ebp\n"
	 "1:	cmpl $64, %ebp\n"
	 "	jae 3f\n"
	 "	btq %rbp, %rbx\n"
	 "	jnc 2f\n"
	 "	movl $26, %eax\n"
	 "	movl %ebp, %edi\n"
	 "	xorl %esi, %esi\n"
	 "	xorl %edx, %edx\n"
	 "	xorl %r10d, %r10d\n"
	 "	xorl %r8d, %r8d\n"
	 "	xorl %r9d, %r9d\n"
	 "	syscall\n"
	 "	testq %rax, %rax\n"
	 "	jnz 4f\n"
	 "2:	incl %ebp\n"
	 "	jmp 1b\n"
	 "3:	movabsq $0x666f726b00000000, %rbx\n"
	 "	jmp 5f\n"
	 "4:	movabsq $0x666f726b00000100, %rbx\n"
	 "	orq %rax, %rbx\n"
	 "5:	movl $54, %eax\n"
	 "	xorl %edi, %edi\n"
	 "	xorl %esi, %esi\n"
	 "	xorl %edx, %edx\n"
	 "	xorl %r10d, %r10d\n"
	 "	xorl %r8d, %r8d\n"
	 "	xorl %r9d, %r9d\n"
	 "	syscall\n"
	 "	jmp 5b\n"
	 ".size __joist_fork_grow, .-__joist_fork_grow\n");

/* ---- the parent ---- */

static uint32_t
pin (void)
{
  uint32_t name = 0;
  struct jn_table *t = __joist_ports_lock ();
  if (__jn_pinned (t, &name) != JN_OK)
    name = 0;
  __joist_ports_unlock ();
  return name;
}

/* A pinned name's capability deleted and the name given back.  */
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

/* The threads this fork stopped.  */
struct stopped
{
  thread_t *names;
  unsigned int n, max;
};

static void
resume_stopped (struct stopped *s)
{
  for (unsigned int i = s->n; i-- > 0;)
    (void) __joist_sys (JOIST_SYS_THREAD_RESUME, s->names[i], 0, 0, 0, NULL);
  s->n = 0;
}

/* NAME resumed if this fork stopped it (and no longer counted as
   stopped): 1; 0 if it didn't.  */
static int
resume_one (struct stopped *s, thread_t name)
{
  for (unsigned int i = 0; i < s->n; i++)
    if (s->names[i] == name)
      {
	(void) __joist_sys (JOIST_SYS_THREAD_RESUME, name, 0, 0, 0, NULL);
	s->names[i] = s->names[--s->n];
	return 1;
      }
  return 0;
}

/* NAME suspended unless it is SELF or suspended already (or stopped: a
   suspend that came before); its record REC (NULL if it has none yet)
   must not be in a critical section.  0; 1 if it is (try again); the
   thread gone is no error.  */
static int
stop_one (struct stopped *s, thread_t name, thread_t self)
{
  if (!MACH_PORT_VALID (name) || name == self)
    return 0;
  for (unsigned int i = 0; i < s->n; i++)
    if (s->names[i] == name)
      return 0;
  struct joist_regs j;
  if (joist_regs_read (name, &j) != KERN_SUCCESS)
    return 0;
  uint64_t st = j.r[JR_STATE];
  if (JOIST_RS_STATE (st) == JOIST_RS_SUSPENDED || (st & JOIST_RS_STOPPED))
    return 0;
  if (s->n == s->max
      || __joist_sys (JOIST_SYS_THREAD_SUSPEND, name, 0, 0, 0, NULL)
	 != JOIST_OK)
    return 0;
  s->names[s->n++] = name;
  return 0;
}

/* NAME is the thread of an entry of htl's table (whose lock the stop
   holds).  */
static int
in_table (thread_t name)
{
  for (int i = 0; i < GL (dl_pthread_num_threads); i++)
    {
      struct __pthread *t = GL (dl_pthread_threads)[i];
      if (t != NULL
	  && __atomic_load_n (&t->kernel_thread, __ATOMIC_RELAXED) == name)
	return 1;
    }
  return 0;
}

/* How many turns the siglock may stay out of reach before the stop backs
   off (stop_others' result 1).  */
#define STOP_TRIES 100u
/* How many turns of the stop a thread may be ending before it backs off
   (below).  */
#define STOP_ENDING 32u
/* How many turns a back-off waits at most for the threads ending
   (_Fork).  */
#define STOP_DRAIN 1000u

/* Every other thread stopped, none in a critical section (the caller
   holds htl's table's lock, read, and SS's lock, let go while it waits
   for the threads inside one to leave it): 0, the siglock and SS's lock
   held.  The signal thread first: it is the one that suspends threads
   itself (a signal's delivery), and once it is stopped no other thread is
   suspended but by this one.  1 if the siglock wasn't to be had again
   (below): neither lock held, some threads still stopped, for the caller
   to back off.  */
static int
stop_others (struct stopped *s, thread_t self, struct hurd_sigstate *ss)
{
  unsigned int turns = 0, ending = 0;
  for (;;)
    {
      (void) stop_one (s, _hurd_msgport_thread, self);
      (void) stop_one (s, __joist_sig_fault_thread, self);
      for (int i = 0; i < GL (dl_pthread_num_threads); i++)
	{
	  struct __pthread *t = GL (dl_pthread_threads)[i];
	  if (t != NULL)
	    (void) stop_one (s, t->kernel_thread, self);
	}
      /* Read while the threads are suspended (the suspend's entry into
	 the kernel orders it: joist-thread.h's CRIT).  A thread suspended
	 by somebody else is looked at too: it may hold a lock.  */
      int busy = 0;
      for (int i = 0; i < GL (dl_pthread_num_threads); i++)
	{
	  struct __pthread *t = GL (dl_pthread_threads)[i];
	  thread_t kt = t != NULL
			? __atomic_load_n (&t->kernel_thread, __ATOMIC_ACQUIRE)
			: MACH_PORT_NULL;
	  if (kt == self || !MACH_PORT_VALID (kt))
	    continue;
	  /* (A thread being made may be resumed here, its maker with it:
	     the TCB read once, the old one's NULL before the name is valid,
	     pt-thread-alloc.c.)  */
	  tcbhead_t *tcb = __atomic_load_n (&t->tcb, __ATOMIC_ACQUIRE);
	  if (tcb != NULL
	      && __atomic_load_n (&tcb->joist.crit, __ATOMIC_RELAXED) != 0)
	    {
	      busy = 1;
	      (void) resume_one (s, kt);
	    }
	}
      /* A thread ending (joist-stack.h) is out of sight once its entry
	 says MACH_PORT_DEAD (read above after its count went up), and from
	 there it takes the idle stacks', the kept contexts', the IPC
	 buffers' and the names locks.  So the stop waits until no thread is
	 ending, and lets go of any it stopped under a name read before the
	 mark: suspended between the read and the suspend, it held the
	 names lock, seen by nobody as busy, and this thread waited for that
	 lock for ever after the stop (the fork test's thread churn, 4 CPUs
	 emulated, about one boot in two; made certain, 2 CPUs under KVM, by
	 a build that holds an ending thread at the mark until the stop has
	 read its name).  (Not the threads htl's table still has: the signal
	 and fault threads are in it too.)  A detached thread ending waits
	 for the table's lock (htl's __pthread_dealloc), which this one
	 holds: the back-off (STOP_TRIES) lets it through.  */
      if (__atomic_load_n (&__joist_threads_ending, __ATOMIC_SEQ_CST) != 0)
	{
	  busy = 1;
	  ending++;
	  for (unsigned int k = s->n; k-- > 0;)
	    if (!in_table (s->names[k]))
	      (void) resume_one (s, s->names[k]);
	}
      else
	ending = 0;
      if (!busy)
	return 0;
      /* Only the threads inside a section run again: every Joist lock is
	 taken inside one, so whoever holds one of them runs, and each
	 leaves its section.  The others stay stopped, so that the next
	 look finds fewer of them busy.  (Every thread let go each time, as
	 first written: three threads at malloc, stdio and the names table
	 on three other CPUs were seldom all outside at once, and a fork
	 waited for ever: the fork test, KVM, 4 CPUs.)  The siglock is let
	 go too: a thread makes, finds or ends its signal state with the
	 siglock taken inside a critical section (hurdsig.c's siglock_lock,
	 step 5), so a thread there waits for the siglock this one holds,
	 and stayed in its section for ever (the fork test's threads, 2 and
	 4 CPUs emulated, 4 under KVM: a worker's _hurd_thread_sigstate).
	 It is the one fork lock any section waits for: the others (the
	 Hurd's _hurd_fork_locks, malloc's, the port cells, htl's table) are
	 never taken inside one.  Taken again before any thread is stopped
	 again, so no stopped thread holds it; SS's lock only by a try with
	 the siglock held (the Hurd takes the two in both orders: the
	 signal thread, a state's lock and then the siglock, for
	 post_signal's preemptors), or both let go again and another turn.  */
      __spin_unlock (&ss->lock);
      __mutex_unlock (&_hurd_siglock);
      /* Every waiter for either woken, not one.  An unlock wakes one, and
	 that one may be a thread this fork stopped in its wait (the siglock
	 is taken outside a section too: the signal thread's post_signal,
	 preempt-sig.c, report-wait.c), which can't take the lock; this
	 thread's lock again below finds the lock free and leaves it marked
	 uncontended, so no later unlock wakes anybody, and a waiter inside
	 a section, which this loop waits for, slept for ever (the fork
	 test's thread churn: 2 CPUs under KVM, most boots; seen with the
	 thread waiting in __jg_wait for the siglock, its section's count 1).
	 A stopped waiter woken only stops at the end of its wait, and asks
	 again once it is resumed.  */
      lll_wake (ss->lock, GSYNC_BROADCAST);
      lll_wake (*(int *) &_hurd_siglock, GSYNC_BROADCAST);
      /* The siglock by a try, not a wait.  A thread let run here may take
	 it outside any section and then wait, holding it, for what this
	 one or a stopped thread holds: the signal thread's post_signal
	 takes it bare and then htl's table's lock for a thread's record
	 (joist-intr.c's record_of), which this one holds (on the Hurd a
	 mutex: __libc_rwlock_rdlock is __libc_lock_lock,
	 sysdeps/mach/libc-lock.h); it may want a port cell too (__USEPORT), which this one holds.  A
	 wait here was for ever (the fork test's thread churn, 2 CPUs under
	 KVM: the signal thread in __jg_wait for the table's lock, the
	 siglock taken).  So, after STOP_TRIES turns, the caller backs off
	 (_Fork).  */
      for (unsigned int tries = 0;; tries++)
	{
	  __joist_wait_turn (&turns);
	  /* An ending thread may wait for what this one holds: htl's
	     table's lock (its own __pthread_dealloc is the last one when
	     its joiner's came first: pt-join.c waits for `terminated' only
	     for a stack not htl's), which no turn lets go of; seen: the
	     thread churn, 2 CPUs under KVM, the stop's turns for ever.  So
	     after STOP_ENDING turns of it, the back-off too.  */
	  if (ending >= STOP_ENDING)
	    return 1;
	  if (__mutex_trylock (&_hurd_siglock))
	    {
	      if (__spin_try_lock (&ss->lock))
		break;
	      __mutex_unlock (&_hurd_siglock);
	    }
	  if (tries >= STOP_TRIES)
	    return 1;
	}
    }
}

/* A call to mm on registers alone: its result, or -1 (the kernel's
   refusal).  */
static int
mm_call (uint64_t msg[4])
{
  if (__joist_call (JOIST_MM_SLOT, msg, JOIST_FOREVER) != JOIST_OK)
    return -1;
  return msg[0] > INT32_MAX ? -1 : (int) msg[0];
}

/* A name holding a capability to the task in SLOT with GRANT alone (the
   proof procstub takes: it can't control the task), as a send right of
   the names table's; or MACH_PORT_NULL.  */
static mach_port_t
proof_of (uint32_t slot)
{
  uint32_t land;
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_landing (t, &land);
  __joist_ports_unlock ();
  if (r != JN_OK)
    return MACH_PORT_NULL;
  int ok = __joist_sys (JOIST_SYS_CAP_DERIVE, slot, land, JOIST_R_GRANT, 0,
			NULL) == JOIST_OK;
  t = __joist_ports_lock ();
  mach_port_t name = MACH_PORT_NULL;
  if (ok)
    name = __jn_arrived (t, land);
  else
    __jn_unland (t, land);
  __joist_ports_unlock ();
  return name;
}

/* The names the child keeps of the copy, besides what __jn_fork_plan
   lists: its thread's, its context's, mm's regions' (at most 3).  */
#define FORK_KEEP 5

/* What the child reads of what the parent decided before the clone: in
   memory, so the copy has it (static: one fork at a time, under
   _hurd_fork_locks and the critical section).  */
static struct
{
  uint32_t sc;			/* the child's context's name */
} fork_child_names;

static pid_t fork_child (struct hurd_sigstate *ss);

/* Where the last fork that failed failed (_Fork.c's line) and what it was
   told there (mm's answer, or 0): what a test says of it
   (user/glibctest/fork.c).  EAGAIN.  */
extern unsigned int __joist_fork_failed_at, __joist_fork_failed_why;
unsigned int __joist_fork_failed_at, __joist_fork_failed_why;
static error_t
fork_fail (unsigned int line, int why)
{
  __joist_fork_failed_at = line;
  __joist_fork_failed_why = (unsigned int) why;
  return EAGAIN;
}

/* A test's (user/glibctest/fork.c): if set, called in the parent just
   after mm's clone, before anything else of the child is made (a parent
   that ends there: mm's pending child goes with it).  Not in libc.so's
   interface: static programs alone.  */
extern void (*__joist_fork_test_hook) (void);
void (*__joist_fork_test_hook) (void);

/* Clone the calling process, creating an exact copy.
   Return -1 for errors, 0 to the new process,
   and the process ID of the new process to the old process.  */
pid_t
_Fork (void)
{
  pid_t pid;
  size_t i;
  error_t err;
  struct hurd_sigstate *volatile ss;

  /* No proc server (a program run without a process port): there is no
     pid to give, as there was no fork before Phase 7 (ENOSYS).  */
  if (_hurd_ports == NULL
      || _hurd_ports[INIT_PORT_PROC].port == MACH_PORT_NULL)
    return __hurd_fail (ENOSYS);

  ss = _hurd_self_sigstate ();

retry:
  __spin_lock (&ss->critical_section_lock);

  struct fork_regs fr;
  struct joist_thread *self = __joist_thread_self ();
  thread_t me = self->self;
  uint32_t n_task = 0, n_thr = 0, n_sc = 0, child_sc = 0;
  uint64_t child_id = 0;
  int cloned = 0, resumed = 0, ports_locked = 0, siglocked = 0;
  mach_port_t proof = MACH_PORT_NULL, newproc = MACH_PORT_NULL;
  pid_t newpid = 0;
  int known = 0;		/* procstub has the child (proc_child) */
  struct stopped stopped = { NULL, 0, 0 };
  uint64_t copy[JN_FORK_COPY_WORDS];
  uint64_t leaves = 0;

  /* Run things that prepare for forking before we create the task.  */
  RUN_HOOK (_hurd_fork_prepare_hook, ());

  /* Lock things that want to be locked before we fork.  */
  {
    void *const *p;
    for (p = symbol_set_first_element (_hurd_fork_locks);
	 ! symbol_set_end_p (_hurd_fork_locks, p);
	 ++p)
      __mutex_lock (*p);
  }
  __mutex_lock (&_hurd_siglock);
  siglocked = 1;

  /* Acquire malloc locks.  This needs to come last because fork
     handlers may use malloc, and the libio list lock has an
     indirect malloc dependency as well (via the getdelim
     function).  */
  _hurd_malloc_fork_prepare ();

  /* Joist: the names the child's objects take here (pinned before the
     clone, so the child's table has them, forgotten there but its
     thread's and its context's).  */
  n_task = pin ();
  n_thr = pin ();
  n_sc = pin ();
  err = n_task && n_thr && n_sc ? 0 : fork_fail (__LINE__, 0);
  /* The child's thread is named as the caller's is (the Hurd's: ss->thread
     the same in both); its context as the caller's, if it has one of its
     own (the first thread hasn't).  */
  child_sc = self->sc != 0 ? self->sc : n_sc;
  fork_child_names.sc = child_sc;

  /* Lock all the port cells for the standard ports while we copy the
     address space.  We want to insert all the send rights into the
     child with the same names.  */
  for (i = 0; i < _hurd_nports; ++i)
    __spin_lock (&_hurd_ports[i].lock);
  ports_locked = 1;

  /* htl's table as it is: no slot added or emptied while the others are
     stopped.  A new structure is in the table only once its thread may
     run; one htl uses again is in it all along, with the new kernel
     thread's name from pt-thread-alloc.c on (that thread runs only once
     its maker, stopped too, starts it).  */
  __libc_rwlock_rdlock (GL (dl_pthread_threads_lock));
  if (!err)
    {
      unsigned int max = GL (dl_pthread_num_threads) + 2;
      stopped.names = __alloca (max * sizeof (thread_t));
      stopped.max = max;
      /* Keep our SS locked while stopping other threads, so they don't
	 get a chance to have it locked in the copied space.  */
      __spin_lock (&ss->lock);
      while (stop_others (&stopped, me, ss) != 0)
	{
	  /* The back-off: what was taken after the siglock let go, in the
	     reverse order, and every thread resumed, so that whoever holds
	     the siglock can finish; then the siglock waited for as the
	     Hurd's order has it (only fork.c's malloc locks held, as on the
	     Hurd), and the rest again.  The table may have grown
	     meanwhile.  */
	  resume_stopped (&stopped);
	  __libc_rwlock_unlock (GL (dl_pthread_threads_lock));
	  for (i = 0; i < _hurd_nports; ++i)
	    __spin_unlock (&_hurd_ports[i].lock);
	  /* The threads ending let finish first (a while at most), the
	     table's lock let go: one may wait for it (stop_others), and an
	     unlock wakes its waiter but doesn't hand it the lock, so this
	     thread took it again below before the woken one ran, at each
	     back-off (seen: the thread churn, 2 CPUs under KVM, 50
	     back-offs and the ending thread still in its wait).  None
	     begins to end meanwhile: a thread's end frees memory first
	     (malloc's locks, held here).  */
	  for (unsigned int drain = 0;
	       drain < STOP_DRAIN
	       && __atomic_load_n (&__joist_threads_ending,
				   __ATOMIC_ACQUIRE) != 0;)
	    __joist_wait_turn (&drain);
	  __mutex_lock (&_hurd_siglock);
	  for (i = 0; i < _hurd_nports; ++i)
	    __spin_lock (&_hurd_ports[i].lock);
	  __libc_rwlock_rdlock (GL (dl_pthread_threads_lock));
	  if (GL (dl_pthread_num_threads) + 2 > stopped.max)
	    {
	      stopped.max = GL (dl_pthread_num_threads) + 2;
	      stopped.names = __alloca (stopped.max * sizeof (thread_t));
	    }
	  __spin_lock (&ss->lock);
	}
      __spin_unlock (&ss->lock);

      /* The plan, from the table as the clone copies it (nothing changes
	 it until the copy's end: the other threads are stopped, and this
	 one only adds names past it).  */
      struct jn_table *t = __joist_ports_lock ();
      __jn_fork_plan (t, copy);
      leaves = t->leaves;
      __joist_ports_unlock ();
      /* Not copied: the caller's own task, its first thread (another
	 thread's, or the caller's, which the child gets anew), the
	 bootstrap port (the child has no starter: __joist_bootstrap), mm's
	 (mm gives the child its own; it has no GRANT), the process port
	 (the child's own goes there), the caller's thread.  */
      const uint32_t own[] = { JOIST_SLOT_TASK, JOIST_SLOT_THREAD,
			       JOIST_SLOT_BOOTSTRAP, JOIST_MM_SLOT,
			       _hurd_ports[INIT_PORT_PROC].port };
      for (i = 0; i < sizeof own / sizeof own[0]; i++)
	if (own[i] < JN_NAMES)
	  copy[own[i] / 64u] &= ~(1ull << (own[i] % 64u));
      copy[me / 64u] &= ~(1ull << (me % 64u));
    }

  if (!err && __joist_fork_save (&fr) != 0)
    /* The child's thread, in the child.  */
    return fork_child (ss);

  if (!err)
    {
      /* The child: mm's copy of the memory and the regions, pending, its
	 task capability in N_TASK.  */
      (void) __joist_sys (JOIST_SYS_RECV_SLOTS, n_task, JOIST_SLOT_NONE16, 1,
			  0, NULL);
      uint64_t msg[4] = { JOIST_MM_CLONE, 0, 0, 0 };
      int e = mm_call (msg);
      (void) __joist_sys (JOIST_SYS_RECV_SLOTS, JOIST_SLOT_NONE16,
			  JOIST_SLOT_NONE16, 0, 0, NULL);
      uint32_t type, rights;
      uint64_t badge, ident;
      if (e == 0 && __joist_names_read (n_task, &type, &rights, &badge, &ident)
		    == 0 && type == JOIST_OBJ_TASK)
	{
	  cloned = 1;
	  child_id = msg[1];
	  if (__joist_fork_test_hook != NULL)
	    __joist_fork_test_hook ();
	}
      else
	err = fork_fail (__LINE__, e);	/* mm out of tasks or pages (item 7) */
    }

  /* Unlock the global signal state lock, so we do not
     block the signal thread any longer than necessary.  */
  __mutex_unlock (&_hurd_siglock);
  siglocked = 0;

  if (!err)
    {
      /* The child's thread, at the grow stub, on a context of its own
	 (the parent's: it makes it); then stopped, once it has grown the
	 leaves.  */
      struct joist_regs j;
      unsigned int turns = 0;
      if (__joist_sys (JOIST_SYS_THREAD_SPAWN, n_task, n_thr,
		       (uintptr_t) &__joist_fork_grow, 0, NULL) != JOIST_OK
	  || joist_regs_read (n_thr, &j) != KERN_SUCCESS)
	err = fork_fail (__LINE__, 0);
      else
	{
	  j.r[JR_RBX] = leaves;
	  if (__joist_sys (JOIST_SYS_THREAD_WRITE_REGS, n_thr, (uintptr_t) &j,
			   0, 0, NULL) != JOIST_OK
	      || __joist_sys (JOIST_SYS_SC_CREATE, n_sc, JOIST_THREAD_PRIO,
			      JOIST_THREAD_PERIOD, JOIST_THREAD_PERIOD, NULL)
		 != JOIST_OK
	      || __joist_sys (JOIST_SYS_SC_BIND, n_sc, n_thr, 0, 0, NULL)
		 != JOIST_OK)
	    err = fork_fail (__LINE__, 0);
	}
      while (!err)
	{
	  if (joist_regs_read (n_thr, &j) != KERN_SUCCESS
	      || JOIST_RS_STATE (j.r[JR_STATE]) == JOIST_RS_SUSPENDED)
	    err = fork_fail (__LINE__, 0);	/* gone, or a fault (nobody handles it) */
	  else if ((j.r[JR_RBX] & ~0xffffffffull) == FORK_GROWN)
	    break;
	  else
	    __joist_wait_turn (&turns);
	}
      if (!err && (j.r[JR_RBX] & FORK_GROW_ERR))
	err = fork_fail (__LINE__, 0);	/* the child's quota: a leaf */
      if (!err
	  && (__joist_sys (JOIST_SYS_THREAD_SUSPEND, n_thr, 0, 0, 0, NULL)
	      != JOIST_OK
	      || joist_regs_read (n_thr, &j) != KERN_SUCCESS))
	err = fork_fail (__LINE__, 0);
      if (!err)
	{
	  j.pc = (uintptr_t) &__joist_fork_resume;
	  j.sp = fr.rsp;
	  j.r[JR_RDI] = (uintptr_t) &fr;
	  j.tls = (uintptr_t) THREAD_SELF;
	  if (__joist_sys (JOIST_SYS_THREAD_WRITE_REGS, n_thr, (uintptr_t) &j,
			   0, 0, NULL) != JOIST_OK)
	    err = fork_fail (__LINE__, 0);
	}
    }

  if (!err)
    {
      /* The names the plan lists, run by run (a run never crosses a
	 name the plan leaves out: the kernel copies every capability with
	 GRANT in its range).  */
      for (uint32_t n = 1; n < JN_NAMES && !err;)
	{
	  if (!(copy[n / 64u] >> (n % 64u) & 1))
	    {
	      n++;
	      continue;
	    }
	  uint32_t first = n;
	  while (n < JN_NAMES && n - first < JOIST_COPY_BATCH
		 && (copy[n / 64u] >> (n % 64u) & 1))
	    n++;
	  uint64_t done = 0;
	  if (__joist_sys (JOIST_SYS_CAP_COPY_BATCH, n_task, first, n - first,
			   JOIST_R_ALL, &done) != JOIST_OK
	      || done != n - first)
	    err = fork_fail (__LINE__, 0);
	}
      /* Its own task, its thread, its context.  */
      if (!err
	  && (__joist_sys (JOIST_SYS_CAP_GIVE, n_task, n_task, JOIST_SLOT_TASK,
			   JOIST_R_ALL, NULL) != JOIST_OK
	      || __joist_sys (JOIST_SYS_CAP_GIVE, n_task, n_thr, me,
			      JOIST_R_ALL, NULL) != JOIST_OK
	      || __joist_sys (JOIST_SYS_CAP_GIVE, n_task, n_sc, child_sc,
			      JOIST_R_ALL, NULL) != JOIST_OK))
	err = fork_fail (__LINE__, 0);
    }

  /* The copy is done: the others run again (the Hurd resumes them at the
     end; nothing after needs them stopped).  */
  resume_stopped (&stopped);
  resumed = 1;
  __libc_rwlock_unlock (GL (dl_pthread_threads_lock));

  if (!err)
    {
      mach_port_t proc = _hurd_ports[INIT_PORT_PROC].port;
      proof = proof_of (n_task);
      if (proof == MACH_PORT_NULL)
	err = fork_fail (__LINE__, 0);
      /* Register the child with the proc server.  The Hurd's does it
	 last, its proc knowing every task already; procstub knows a task
	 from proc_child on (0034), so before task2proc.  */
      if (!err)
	err = __proc_child (proc, proof);
      if (!err)
	{
	  known = 1;
	  err = __proc_task2proc (proc, proof, &newproc);
	}
      if (!err)
	err = __proc_task2pid (proc, proof, &newpid);
      /* The child's process port at the name of the parent's (the
	 cell's, which the child's copy of the cells keeps; the plan left
	 it out).  */
      if (!err
	  && __joist_sys (JOIST_SYS_CAP_GIVE, n_task, newproc, proc,
			  JOIST_R_ALL, NULL) != JOIST_OK)
	err = fork_fail (__LINE__, 0);
    }

  if (!err)
    {
      uint64_t msg[4] = { JOIST_MM_CLONE_DONE, child_id, JOIST_MM_CLONE_KEEP,
			  0 };
      if (mm_call (msg) != 0)
	err = fork_fail (__LINE__, 0);
    }
  if (!err)
    {
      /* This must be the absolutely last thing we do; we can't assume that
	 the child will remain alive for even a moment once we do this.  */
      (void) __joist_sys (JOIST_SYS_THREAD_RESUME, n_thr, 0, 0, 0, NULL);
      pid = newpid;
    }
  else if (cloned)
    {
      /* mm destroys the child; once procstub has it, its zombie (its
	 port's last sender gone: the child's, with the child, and ours,
	 below) is waited for, so that nothing of it is left.  */
      uint64_t msg[4] = { JOIST_MM_CLONE_DONE, child_id,
			  JOIST_MM_CLONE_CANCEL, 0 };
      (void) mm_call (msg);
    }

  if (ports_locked)
    for (i = 0; i < _hurd_nports; ++i)
      __spin_unlock (&_hurd_ports[i].lock);
  if (!resumed)
    {
      resume_stopped (&stopped);
      __libc_rwlock_unlock (GL (dl_pthread_threads_lock));
    }
  if (siglocked)
    __mutex_unlock (&_hurd_siglock);

  /* The parent's names for the child's objects: the child holds its own
     (the thread and the context live on in it).  */
  if (newproc != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), newproc);
  if (proof != MACH_PORT_NULL)
    __mach_port_deallocate (__mach_task_self (), proof);
  unpin (n_thr);
  unpin (n_sc);
  unpin (n_task);
  if (err && known && newpid > 0)
    {
      int status, sigcode;
      rusage_t rusage;
      pid_t got;
      (void) __USEPORT (PROC, __proc_wait (port, newpid, 0, &status,
					   &sigcode, &rusage, &got));
    }

  /* Release malloc locks.  */
  _hurd_malloc_fork_parent ();

  /* Run things that want to run in the parent to restore it to
     normality.  Usually prepare hooks and parent hooks are
     symmetrical: the prepare hook arrests state in some way for the
     fork, and the parent hook restores the state for the parent to
     continue executing normally.  */
  RUN_HOOK (_hurd_fork_parent_hook, ());

  /* Unlock things we locked before creating the child task.
     They are locked in both the parent and child tasks.  */
  {
    void *const *p;
    for (p = symbol_set_first_element (_hurd_fork_locks);
	 ! symbol_set_end_p (_hurd_fork_locks, p);
	 ++p)
      __mutex_unlock (*p);
  }

  _hurd_critical_section_unlock (ss);

  if (err == EINTR)
    /* Got a signal while inside an RPC of the critical section, retry again */
    goto retry;

  return err ? __hurd_fail (err) : pid;
}
libc_hidden_def (_Fork)

/* ---- the child ---- */

/* The child can't go on (its kernel refused it what it needs): it ends,
   as a task destroyed from outside does (procstub: killed by SIGKILL),
   having said why through the kernel's debug write (the console may be
   what it can't reach): STEP 1 its names table (WHY __jn_fork_lost:
   where), 2 its thread's notification or the futex buckets (WHY the
   code).  */
static void __attribute__ ((noreturn))
child_lost (unsigned int step, uint64_t why)
{
  char line[] = "glibc: a fork's child can't start (step 0, code 0x0000000000000000): it ends\n";
  char *p = __builtin_strchr (line, '0');
  *p = (char) ('0' + step % 10u);
  p = __builtin_strchr (line, 'x') + 1;
  for (int k = 15; k >= 0; k--, why >>= 4)
    p[k] = "0123456789abcdef"[why & 15u];
  (void) __joist_sys (1 /* debug_write */, (uint64_t) (uintptr_t) line,
		      sizeof line - 1, 0, 0, NULL);
  for (;;)
    (void) __joist_sys (JOIST_SYS_TASK_DESTROY, JOIST_SLOT_TASK, 0, 0, 0,
			NULL);
}

/* htl's table: every thread but SELF gone from it (it isn't in the
   child), its structure free for the next pthread_create, its IPC buffer
   back in the pool and its stack, if htl's, idle (the design's item 4;
   step 5 part 2's item 8: no other thread will ever store its OFF).  */
static struct __pthread *fork_dead_threads;

static void
child_threads (struct __pthread *self)
{
  __libc_rwlock_init (GL (dl_pthread_threads_lock));
  __pthread_free_threads_lock = (pthread_mutex_t) PTHREAD_MUTEX_INITIALIZER;
  __joist_stack_fork_child ();
  for (int i = 0; i < GL (dl_pthread_num_threads); i++)
    {
      struct __pthread *t = GL (dl_pthread_threads)[i];
      if (t == NULL || t == self)
	continue;
      GL (dl_pthread_threads)[i] = NULL;
      /* A structure with no live thread's name may have a freed TCB (one
	 htl uses again, before pt-thread-alloc.c drops it); a thread that
	 ended gave its IPC buffer back itself.  */
      if (t->tcb != NULL && MACH_PORT_VALID (t->kernel_thread))
	__joist_ipc_free (&t->tcb->joist);
      if (t->stack && t->stackaddr != NULL)
	__joist_stack_adopt (__joist_stack_record
			     (t->stackaddr,
			      __joist_stack_size (t->guardsize, t->stacksize)));
      t->kernel_thread = MACH_PORT_DEAD;
      t->terminated = TRUE;
      /* Off any queue of the parent's it was on (a condition's waiters:
	 the child's copy of that queue still names it, as on the Hurd;
	 the state of an object another thread held at the fork is
	 undefined in the child).  */
      t->next = NULL;
      t->prevp = NULL;
      __pthread_enqueue (&fork_dead_threads, t);
    }
}

/* The parent's other threads' structures, freed (htl's free list) only
   once the child's signal and fault threads are made: those would take
   two of them, with their IDs, and a stale ID of the parent's (the
   fork's test: pthread_kill of one, ESRCH) would name the signal
   thread.  */
static void
child_threads_free (void)
{
  while (fork_dead_threads != NULL)
    {
      struct __pthread *t = fork_dead_threads;
      __pthread_dequeue (t);
      __pthread_enqueue (&__pthread_free_threads, t);
    }
}

static pid_t
fork_child (struct hurd_sigstate *ss)
{
  size_t i;
  error_t err;
  struct hurd_sigstate *oldstates;
  struct joist_thread *self = __joist_thread_self ();

  /* Joist: the thread's record is the child's: its thread and context
     at the names the parent gave, nothing else of the parent's (each
     other name forgotten below), its IPC buffer registered anew.  */
  self->sc = fork_child_names.sc;
  self->recv = self->sig_gsync = self->sig_htl = self->sig_wake = 0;
  self->kept = 0;
  self->ipc_on = 0;
  self->reply_obj = self->reply_saved = 0;
  self->crit_pending = 0;
  self->intr_port = self->call_port = 0;
  self->in_ipc = self->in_wait = 0;
  self->win_va[0] = self->win_va[1] = self->win_n[0] = self->win_n[1] = 0;
  self->sig_making = 0;

  /* The names table rewritten (joist-names.h): the kept names its
     thread's, its context's, mm's regions'.  */
  uint32_t keep[FORK_KEEP];
  uint32_t nkeep = 0;
  keep[nkeep++] = self->self;
  keep[nkeep++] = self->sc;
  nkeep += __joist_mig_fork_child (keep + nkeep);
  struct jn_table *t = __joist_ports_lock ();
  int r = __jn_fork_child (t, keep, nkeep);
  __joist_ports_unlock ();
  if (r != JN_OK)
    child_lost (1, __jn_fork_lost);
  r = __joist_sync_fork_child (self);
  if (r != 0)
    child_lost (2, (uint64_t) (unsigned int) r);
  child_threads (_pthread_self ());
  /* No starter: the exit status goes to procstub alone.  */
  __joist_bootstrap = MACH_PORT_NULL;

  /* We are the child task.  Unlock the standard port cells, which were
     locked in the parent when we copied its memory.  The parent has
     inserted send rights with the names that were in the cells then.  */
  for (i = 0; i < _hurd_nports; ++i)
    __spin_unlock (&_hurd_ports[i].lock);

  /* Joist: the descriptors' cells too.  HURD_FD_PORT_USE holds a
     descriptor's port lock (and then its ctty's) for a few instructions
     inside a Hurd critical section; stop_others looks only at Joist's
     sections, so a thread of the parent's may have been stopped there and
     the child's copy of the cell would stay locked for good (seen: the
     child of test_threads spinning on its log's descriptor).  The Hurd's
     fork has the same window: its threads are stopped by proc_dostop
     wherever they are.  The dtable lock is held (a fork lock) and no other
     thread runs here, so no one holds a cell in this task; the users
     lists are cleared by fork_child_dtable, below.  */
  for (i = 0; i < _hurd_dtablesize; ++i)
    if (_hurd_dtable[i] != NULL)
      {
	__spin_lock_init (&_hurd_dtable[i]->port.lock);
	__spin_lock_init (&_hurd_dtable[i]->ctty.lock);
      }

  /* Claim our sigstate structure and unchain the rest: the
     threads existed in the parent task but don't exist in this
     task (the child process).  Delay freeing them until later
     because some of the further setup and unlocking might be
     required for free to work.  (Joist: the signal thread is made
     again, below, with a state of its own: none is reclaimed.)  */
  oldstates = _hurd_sigstates;
  if (oldstates == ss)
    oldstates = ss->next;
  else
    {
      while (_hurd_sigstates->next != ss)
	_hurd_sigstates = _hurd_sigstates->next;
      _hurd_sigstates->next = ss->next;
    }
  ss->next = NULL;
  _hurd_sigstates = ss;
  __mutex_unlock (&_hurd_siglock);

  /* Earlier on, the global sigstate may have been tainted and now needs to
     be reinitialized.  Nobody is interested in its present state anymore:
     we're not, the signal thread will be restarted, and there are no other
     threads.  Only reinitialize the lock -- otherwise we might have to do
     additional setup as done in hurdsig.c:_hurdsig_init.  */
  __spin_lock_init (&_hurd_global_sigstate->lock);

  /* We are one of the (exactly) two threads in this new task, we
     will take the task-global signals.  */
  _hurd_sigstate_set_global_rcv (ss);

  /* Forking clears the trace flag and pending masks.  */
  __sigemptyset (&_hurdsig_traced);
  __sigemptyset (&_hurd_global_sigstate->pending);
  __sigemptyset (&ss->pending);

  __libc_unwind_link_after_fork ();

  /* Release malloc locks.  */
  _hurd_malloc_fork_child ();
  call_function_static_weak (__malloc_fork_unlock_child);
  /* Joist: the loader's locks too (fork.c does it again after), before
     the threads below are made (a stopped thread may have held one).  */
  __rtld_lock_initialize (GL(dl_load_lock));
  __rtld_lock_initialize (GL(dl_load_tls_lock));

  /* Run things that want to run in the child task to set up.  */
  RUN_HOOK (_hurd_fork_child_hook, ());

  /* Joist: the signal thread and the fault thread made again (the
     Hurd's resumes the copied signal thread, and _hurdsig_fault_init
     its fault recovery), then the message port given to procstub: a
     kill of the child waits for it there until now (procstub).  */
  __joist_sig_fork_child ();
  child_threads_free ();
  err = 0;
  if (_hurd_msgport != MACH_PORT_NULL)
    {
      mach_port_t old = MACH_PORT_NULL;
      err = __USEPORT (PROC, __proc_setmsgport (port, _hurd_msgport, &old));
      if (!err && old != MACH_PORT_NULL)
	__mach_port_deallocate (__mach_task_self (), old);
    }

  /* Fetch our new process IDs from the proc server.  No need to
     refetch our pgrp; it is always inherited from the parent (so
     _hurd_pgrp is already correct), and the proc server will send us a
     proc_newids notification when it changes.  */
  if (!err)
    err = __USEPORT (PROC, __proc_getpids (port, &_hurd_pid, &_hurd_ppid,
					   &_hurd_orphaned));

  /* Free the old sigstate structures.  */
  while (oldstates != NULL)
    {
      struct hurd_sigstate *next = oldstates->next;
      free (oldstates);
      oldstates = next;
    }

  /* XXX what to do if we have any errors here? */
  (void) err;

  /* Unlock things we locked before creating the child task.
     They are locked in both the parent and child tasks.  */
  {
    void *const *p;
    for (p = symbol_set_first_element (_hurd_fork_locks);
	 ! symbol_set_end_p (_hurd_fork_locks, p);
	 ++p)
      __mutex_unlock (*p);
  }

  _hurd_critical_section_unlock (ss);
  return 0;
}
