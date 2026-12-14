/* SPDX-License-Identifier: GPL-3.0-only */
/* tst-libports.c - libports on Joist, a server under fault injection
 * (Phase 5 step 8, the plan's Testing row: clients killed mid-call,
 * no-senders exactly once, the thread pool never exceeded). One task:
 * the servers and their clients are its threads, calling through
 * joistmig's user stubs (lpt.defs), but for the rights the destroyed-port
 * and destroyed-alias checks call on, which a client in a task of its own
 * holds (below: Phase 7 step 4, part 2); a client is killed with
 * thread_terminate while its call is in the server, or queued for a
 * thread. Seeded (argv[1], default 1) and replayable: the seed picks the
 * calls' arguments, the work's lengths and the order of the kill rounds.
 *
 * Checked: answers right in both loops; the multithreaded loop's threads
 * never more than its pool (3), and more than one used; every object made
 * cleaned exactly once, after its last send right went, with get-and-drop
 * racing the no-senders thread (a firing taken while a right is being
 * handed out must be ignored); a destroyed port's requests answered
 * EOPNOTSUPP; an RPC interrupted (EINTR); a killed client's server thread
 * goes on serving (its reply fails, E_PEER, and is dropped), and a killed
 * queued client is never served; and every thread the test makes starts,
 * with its argument (a kernel bug after a kill: spawn). Each part prints a
 * line as it ends (stdout a line at a time). Exit 0 if all hold.
 *
 * Phase 6 step 7: a port's alias (ports_joist_alias, libpager's second
 * pager capability): its requests served as the port's, one alias a port
 * and a badge taken refused, its send rights keeping the port as the
 * port's own do until their no-senders (cleaned once, after both kinds
 * went), the alias gone with its port, destroyed or cleaned.
 *
 * Phase 7 step 3: an RPC whose server thread is blocked in one sleep,
 * interrupted by the client's interrupt_operation (as its signal thread
 * will send it): libports' hurd_thread_cancel aborts the server thread's
 * sleep (where Phase 5 set its flag only, and the sleep ran to its end),
 * and the server answers with what it did, the time it slept. The client's
 * thread records the RPC's port while it waits (glibc's intr_port, the
 * Hurd's ss->intr_port), and clears it after.
 *
 * Phase 7 step 4, part 2 (one name per port; the owner's answer of
 * 2026-12-11): a right to one of this task's own ports that comes back to
 * it is now the receive right's own name, as on Mach, so destroying the
 * port (or an alias) leaves a dead name, and a call on it fails at the
 * caller's end (MACH_SEND_INVALID_DEST) without reaching the server. The
 * checks of the server's answer for a destroyed port or alias
 * (EOPNOTSUPP), and of the cleaning after it (the calls are also the
 * quiescent points b1's thread must pass), therefore need their rights
 * held in another task: lpt-client.c, which the root starts beside the
 * test and whose port is the test's root directory port (getcrdir: the
 * arrangement is lpt-client.c's header's). The test tells it what to get,
 * call and drop (lptc.defs: cl_make, cl_alias, cl_alias_n, cl_add,
 * cl_drop below); every check is still here, and every other right is
 * still this task's own. */
#define _GNU_SOURCE 1
#include <errno.h>
#include <hurd/ports.h>
#include <mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <hurd.h>
#include <hurd/interrupt.h>
#include "lpt_types.h"
#include "lpt_U.h"
#include "lpt_S.h"
#include "lptc_U.h"
#include "joist-intr.h"

int lpt_server (struct joist_mig_msg *in, struct joist_mig_msg *out);

/* The test's requests, and interrupt_operation (libports' own server), as
   a Hurd server's demuxer chains them.  */
static int
lpt_demux (struct joist_mig_msg *in, struct joist_mig_msg *out)
{
  return lpt_server (in, out) || ports_interrupt_server (in, out);
}

#define POOL 3
#define IDS 256

struct lpt_obj
{
  struct port_info pi;
  int id;
};

static struct port_class *objc;
static struct port_bucket *b1, *b2;
static int failures;

#define CHECK(c)                                                            \
  do                                                                        \
    if (!(c))                                                               \
      {                                                                     \
	printf ("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                \
	__atomic_add_fetch (&failures, 1, __ATOMIC_SEQ_CST);                \
      }                                                                     \
  while (0)

static uint64_t rs;
static uint32_t
rnd (void)
{
  rs ^= rs << 13;
  rs ^= rs >> 7;
  rs ^= rs << 17;
  return (uint32_t) rs;
}

static uint64_t
now_ms (void)
{
  struct timespec t;
  clock_gettime (CLOCK_MONOTONIC, &t);
  return (uint64_t) t.tv_sec * 1000 + (uint64_t) t.tv_nsec / 1000000;
}

static void
sleep_ms (int ms)
{
  struct timespec t = { ms / 1000, (long) (ms % 1000) * 1000000 };
  nanosleep (&t, NULL);
}

/* Wait (at most LIMIT ms) for COND.  */
#define WAIT_FOR(cond, limit)                                               \
  ({                                                                        \
    uint64_t _end = now_ms () + (limit);                                    \
    while (!(cond) && now_ms () < _end)                                     \
      sleep_ms (2);                                                         \
    (cond);                                                                 \
  })

/* ---- the server's side ---- */

static int made[IDS], cleaned[IDS];
static mach_port_t names[IDS];
static pthread_mutex_t names_lock = PTHREAD_MUTEX_INITIALIZER;
static int cur, peak, arrived, served, hold_open, hooks;

lpt_obj_t
lpt_in (mach_port_t name)
{
  return ports_lookup_port (NULL, name, objc);
}

lpt_obj_t
lpt_in_payload (unsigned long payload)
{
  return ports_lookup_payload (NULL, payload, objc);
}

void
lpt_done (lpt_obj_t o)
{
  if (o != NULL)
    ports_port_deref (o);
}

static void
obj_clean (void *p)
{
  struct lpt_obj *o = p;
  if (o->id >= 0 && o->id < IDS)
    __atomic_add_fetch (&cleaned[o->id], 1, __ATOMIC_SEQ_CST);
}

kern_return_t
S_lpt_add (lpt_obj_t o, int a, int b, int *c)
{
  if (o == NULL)
    return EOPNOTSUPP;
  *c = a + b;
  return 0;
}

kern_return_t
S_lpt_slow (lpt_obj_t o, int ms, int *pk)
{
  if (o == NULL)
    return EOPNOTSUPP;
  int n = __atomic_add_fetch (&cur, 1, __ATOMIC_SEQ_CST);
  int p = __atomic_load_n (&peak, __ATOMIC_SEQ_CST);
  while (n > p && !__atomic_compare_exchange_n (&peak, &p, n, 0,
						__ATOMIC_SEQ_CST,
						__ATOMIC_SEQ_CST))
    ;
  __atomic_add_fetch (&arrived, 1, __ATOMIC_SEQ_CST);
  kern_return_t r = 0;
  if (ms < 0)
    WAIT_FOR (__atomic_load_n (&hold_open, __ATOMIC_SEQ_CST), 10000);
  else
    for (int i = 0; i < ms; i++)
      {
	if (ports_self_interrupted ())
	  {
	    r = EINTR;
	    break;
	  }
	sleep_ms (1);
      }
  __atomic_sub_fetch (&cur, 1, __ATOMIC_SEQ_CST);
  __atomic_add_fetch (&served, 1, __ATOMIC_SEQ_CST);
  *pk = __atomic_load_n (&peak, __ATOMIC_SEQ_CST);
  return r;
}

kern_return_t
S_lpt_sleep (lpt_obj_t o, int ms, int *slept)
{
  if (o == NULL)
    return EOPNOTSUPP;
  __atomic_add_fetch (&arrived, 1, __ATOMIC_SEQ_CST);
  struct timespec t = { ms / 1000, (ms % 1000) * 1000000L }, rem = { 0, 0 };
  int r = nanosleep (&t, &rem);
  int left = r == 0 ? 0 : (int) (rem.tv_sec * 1000 + rem.tv_nsec / 1000000);
  *slept = ms - left;
  return 0;
}

static kern_return_t
make_obj (struct port_bucket *b, int id, mach_port_t *right)
{
  struct lpt_obj *o;
  error_t err = ports_create_port (objc, b, sizeof *o, &o);
  if (err)
    return err;
  o->id = id;
  *right = ports_get_right (o);
  pthread_mutex_lock (&names_lock);
  names[id] = o->pi.port_right;
  made[id]++;
  pthread_mutex_unlock (&names_lock);
  ports_port_deref (o);
  return 0;
}

kern_return_t
S_lpt_make (lpt_obj_t o, int id, mach_port_t *obj)
{
  if (o == NULL)
    return EOPNOTSUPP;
  if (id < 0 || id >= IDS)
    return EINVAL;
  return make_obj (o->pi.bucket, id, obj);
}

static struct lpt_obj *
find (int id)
{
  pthread_mutex_lock (&names_lock);
  mach_port_t n = names[id];
  pthread_mutex_unlock (&names_lock);
  struct lpt_obj *p = n ? ports_lookup_port (NULL, n, objc) : NULL;
  if (p != NULL && p->id != id)
    {
      ports_port_deref (p);
      p = NULL;
    }
  return p;
}

kern_return_t
S_lpt_get (lpt_obj_t o, int id, mach_port_t *obj)
{
  if (o == NULL)
    return EOPNOTSUPP;
  if (id < 0 || id >= IDS)
    return EINVAL;
  struct lpt_obj *p = find (id);
  if (p == NULL)
    return ENOENT;
  *obj = ports_get_right (p);
  ports_port_deref (p);
  return 0;
}

kern_return_t
S_lpt_alias (lpt_obj_t o, int id, mach_port_t *obj)
{
  if (o == NULL)
    return EOPNOTSUPP;
  if (id < 0 || id >= IDS)
    return EINVAL;
  struct lpt_obj *p = find (id);
  if (p == NULL)
    return ENOENT;
  error_t err = 0;
  uintptr_t ab = p->pi.joist_badge | 1ull << 63;
  if (!MACH_PORT_VALID (ports_payload_get_name (ab)))
    err = ports_joist_alias (p, ab);
  if (!err)
    {
      *obj = ports_joist_alias_right (p, ab);
      err = MACH_PORT_VALID (*obj) ? 0 : EINVAL;
    }
  ports_port_deref (p);
  return err;
}

/* Alias N's badge of the port with badge B (0033's amendment: libpager's
   private badges are of this range, bits 63 and 62).  */
#define LPT_ALIAS_N(b, n) (3ull << 62 | (uint64_t) (b) << 8 | (uint64_t) (n))

kern_return_t
S_lpt_alias_n (lpt_obj_t o, int id, int n, mach_port_t *obj)
{
  if (o == NULL)
    return EOPNOTSUPP;
  if (id < 0 || id >= IDS || n < 1 || n > 255)
    return EINVAL;
  struct lpt_obj *p = find (id);
  if (p == NULL)
    return ENOENT;
  error_t err = 0;
  uintptr_t b = LPT_ALIAS_N (p->pi.joist_badge, n);
  if (!MACH_PORT_VALID (ports_payload_get_name (b)))
    err = ports_joist_alias (p, b);
  if (!err)
    {
      *obj = ports_joist_alias_right (p, b);
      err = MACH_PORT_VALID (*obj) ? 0 : EINVAL;
    }
  ports_port_deref (p);
  return err;
}

kern_return_t
S_lpt_unalias (lpt_obj_t o, int id, int n)
{
  if (o == NULL)
    return EOPNOTSUPP;
  if (id < 0 || id >= IDS || n < 1 || n > 255)
    return EINVAL;
  struct lpt_obj *p = find (id);
  if (p == NULL)
    return ENOENT;
  error_t err = ports_joist_alias_destroy (p, LPT_ALIAS_N (p->pi.joist_badge, n));
  ports_port_deref (p);
  return err;
}

static void *
one_thread (void *arg)
{
  ports_manage_port_operations_one_thread (arg, lpt_demux, 0);
  return NULL;
}

static void
hook (void)
{
  __atomic_add_fetch (&hooks, 1, __ATOMIC_SEQ_CST);
}

static void *
multithread (void *arg)
{
  ports_manage_port_operations_multithread (arg, lpt_demux, 0, 0, hook);
  return NULL;
}

/* ---- clients ---- */

/* A thread of the test's, started through a hand-off as well as its
   argument, and checked: its failure to be made or to start is counted (a
   client never started would otherwise look like a call never served).

   The hand-off is for the kernel's bug found in Phase 5 step 8
   (kernel/sys/abi.c): a thread killed while blocked in a system call
   leaves its slot's call "pending", and the next thread spawned into that
   slot has its first registers overwritten by that call's outputs (RDX,
   its start argument, becomes 0).  Such a start is a failure, named; the
   thread goes on with the argument handed off, so the parts after a kill
   still test libports.  Only main spawns, one at a time.  */
static struct
{
  void *(*fn) (void *);
  void *arg;
  int taken;
} handoff;

static void *
trampoline (void *a)
{
  void *(*fn) (void *) = handoff.fn;
  void *arg = handoff.arg;
  __atomic_store_n (&handoff.taken, 1, __ATOMIC_SEQ_CST);
  if (a != arg)
    {
      printf ("FAIL kernel: a new thread's start argument lost (%p, not %p):"
	      " a killed thread's pending call (sys/abi.c)\n", a, arg);
      __atomic_add_fetch (&failures, 1, __ATOMIC_SEQ_CST);
    }
  return fn (arg);
}

static int
spawn (pthread_t *t, void *(*fn) (void *), void *arg)
{
  handoff.fn = fn;
  handoff.arg = arg;
  __atomic_store_n (&handoff.taken, 0, __ATOMIC_SEQ_CST);
  int e = pthread_create (t, NULL, trampoline, arg);
  if (e != 0)
    {
      printf ("FAIL pthread_create: %d\n", e);
      __atomic_add_fetch (&failures, 1, __ATOMIC_SEQ_CST);
      return e;
    }
  if (!WAIT_FOR (__atomic_load_n (&handoff.taken, __ATOMIC_SEQ_CST), 5000))
    {
      printf ("FAIL a thread made never started\n");
      __atomic_add_fetch (&failures, 1, __ATOMIC_SEQ_CST);
      return EAGAIN;
    }
  return 0;
}

static mach_port_t s1, s2;	/* send rights to the two root objects */

struct client
{
  pthread_t t;
  mach_port_t self;		/* its thread, for thread_terminate */
  int ms, n, bad;
  int together;			/* wait for GO */
  kern_return_t r;
};

/* A part's clients made one at a time (spawn) start their calls together
   once all are made: GO, set by the part.  */
static int go;

static void
wait_go (void)
{
  WAIT_FOR (__atomic_load_n (&go, __ATOMIC_SEQ_CST), 5000);
}

static void *
slow_client (void *arg)
{
  struct client *c = arg;
  __atomic_store_n (&c->self, mach_thread_self (), __ATOMIC_SEQ_CST);
  if (c->together)
    wait_go ();
  for (int i = 0; i < c->n; i++)
    {
      int pk;
      kern_return_t r = lpt_slow (s2, c->ms, &pk);
      if (r != 0)
	c->bad++;
      c->r = r;
    }
  return NULL;
}

static int race_bad, race_gone;
#ifndef RACE_ROOT
# define RACE_ROOT s1
#endif

/* Get a right to object 100, use it, drop it; remake it if it's gone.  */
static void *
race_client (void *arg)
{
  struct client *c = arg;
  wait_go ();
  for (int i = 0; i < c->n; i++)
    {
      mach_port_t n = MACH_PORT_NULL;
      kern_return_t r = lpt_get (RACE_ROOT, 100, &n);
      if (r == ENOENT)
	{
	  __atomic_add_fetch (&race_gone, 1, __ATOMIC_SEQ_CST);
	  r = lpt_make (RACE_ROOT, 100, &n);
	}
      if (r != 0)
	{
	  printf ("race: get/make %d\n", r);
	  __atomic_add_fetch (&race_bad, 1, __ATOMIC_SEQ_CST);
	  continue;
	}
      int sum;
      r = lpt_add (n, i, 1, &sum);
      if (r != 0 || sum != i + 1)
	{
	  /* A right handed out, its port freed: a stale firing acted on.  */
	  printf ("race: a held right refused (%d) i %d sum %d n %u self %u\n", r, i, sum, n, mach_thread_self ());
	  __atomic_add_fetch (&race_bad, 1, __ATOMIC_SEQ_CST);
	}
      if (rnd () % 4 == 0)
	sched_yield ();
      mach_port_deallocate (mach_task_self (), n);
    }
  return NULL;
}

/* The client in a task of its own (lpt-client.c): its port, and its
   calls.  Each answers what the lpt call it made answered there; a
   failure to reach the client, or its refusal, is that error.  The
   places it keeps rights in:  */
static mach_port_t cl;
enum { CL_N, CL_Q2, CL_B };

static kern_return_t
cl_make (int id, int slot)
{
  int r = EIO;
  kern_return_t e = lptc_make (cl, id, slot, &r);
  return e ? e : r;
}

static kern_return_t
cl_alias (int id, int slot)
{
  int r = EIO;
  kern_return_t e = lptc_alias (cl, id, slot, &r);
  return e ? e : r;
}

static kern_return_t
cl_alias_n (int id, int n, int slot)
{
  int r = EIO;
  kern_return_t e = lptc_alias_n (cl, id, n, slot, &r);
  return e ? e : r;
}

static kern_return_t
cl_add (int slot, int a, int b, int *c)
{
  int r = EIO;
  kern_return_t e = lptc_add (cl, slot, a, b, &r, c);
  return e ? e : r;
}

static kern_return_t
cl_drop (int slot)
{
  int r = EIO;
  kern_return_t e = lptc_drop (cl, slot, &r);
  return e ? e : r;
}

static int
all_cleaned (int from, int to)
{
  for (int id = from; id < to; id++)
    if (__atomic_load_n (&cleaned[id], __ATOMIC_SEQ_CST)
	!= __atomic_load_n (&made[id], __ATOMIC_SEQ_CST))
      return 0;
  return 1;
}

/* ---- the parts ---- */

static void
part_add (void)
{
  for (int i = 0; i < 2000; i++)
    {
      int a = (int) (rnd () % 100000), b = (int) (rnd () % 100000), c = -1;
      kern_return_t r = lpt_add (i % 2 ? s1 : s2, a, b, &c);
      if (r != 0 || c != a + b)
	{
	  printf ("add %d: %d, %d + %d = %d\n", i, r, a, b, c);
	  failures++;
	  return;
	}
    }
  printf ("add: 2000 answers right, both loops\n");
}

static void
part_pool (void)
{
  struct client c[6];
  memset (c, 0, sizeof c);
  __atomic_store_n (&go, 0, __ATOMIC_SEQ_CST);
  for (int i = 0; i < 6; i++)
    {
      c[i].ms = 5 + (int) (rnd () % 20);
      c[i].n = 4;
      c[i].together = 1;
      spawn (&c[i].t, slow_client, &c[i]);
    }
  __atomic_store_n (&go, 1, __ATOMIC_SEQ_CST);
  int bad = 0;
  for (int i = 0; i < 6; i++)
    {
      pthread_join (c[i].t, NULL);
      bad += c[i].bad;
    }
  int pk = __atomic_load_n (&peak, __ATOMIC_SEQ_CST);
  int h = __atomic_load_n (&hooks, __ATOMIC_SEQ_CST);
  printf ("pool: 24 calls by 6 clients, %d refused; at most %d at once, %d threads (pool %d)\n",
	  bad, pk, h, POOL);
  CHECK (bad == 0);
  CHECK (pk <= POOL && h <= POOL);
  CHECK (pk >= 2);
}

static void
part_nosenders (void)
{
  mach_port_t n[40];
  for (int i = 0; i < 40; i++)
    {
      CHECK (lpt_make (i % 2 ? s1 : s2, i, &n[i]) == 0);
      int c;
      CHECK (lpt_add (n[i], i, i, &c) == 0 && c == 2 * i);
    }
  CHECK (!all_cleaned (0, 40));
  /* A second right to some, from the server: no-senders waits for both. */
  mach_port_t again[10];
  for (int i = 0; i < 10; i++)
    CHECK (lpt_get (s1, i, &again[i]) == 0);
  for (int i = 0; i < 40; i++)
    mach_port_deallocate (mach_task_self (), n[i]);
  CHECK (WAIT_FOR (all_cleaned (10, 40), 5000));
  sleep_ms (100);
  for (int i = 0; i < 10; i++)
    CHECK (cleaned[i] == 0);
  for (int i = 0; i < 10; i++)
    mach_port_deallocate (mach_task_self (), again[i]);
  CHECK (WAIT_FOR (all_cleaned (0, 40), 5000));
  sleep_ms (200);
  int twice = 0;
  for (int i = 0; i < 40; i++)
    twice += cleaned[i] != 1;
  printf ("no-senders: 40 objects, each cleaned once after its last right (%d not)\n",
	  twice);
  CHECK (twice == 0);
}

static void
part_race (void)
{
  struct client c[3];
  memset (c, 0, sizeof c);
  __atomic_store_n (&go, 0, __ATOMIC_SEQ_CST);
  for (int i = 0; i < 3; i++)
    {
      c[i].n = 300;
      spawn (&c[i].t, race_client, &c[i]);
    }
  __atomic_store_n (&go, 1, __ATOMIC_SEQ_CST);
  for (int i = 0; i < 3; i++)
    pthread_join (c[i].t, NULL);
  CHECK (WAIT_FOR (all_cleaned (100, 101), 5000));
  sleep_ms (100);
  printf ("race: 900 get/use/drop, %d objects made and cleaned, %d remade, %d refused\n",
	  made[100], race_gone, race_bad);
  CHECK (race_bad == 0);
  CHECK (cleaned[100] == made[100]);
}

static void
part_destroyed (void)
{
  /* The right held by the client's task (CL_N): in this one it would be
     the receive right's name, dead once the port is destroyed.  */
  CHECK (cl_make (200, CL_N) == 0);
  struct lpt_obj *o = find (200);
  CHECK (o != NULL);
  if (o == NULL)
    return;
  ports_destroy_right (o);
  ports_port_deref (o);
  int c;
  kern_return_t r = cl_add (CL_N, 1, 2, &c);
  printf ("destroyed: a held right's call answered %d\n", r);
  CHECK (r == EOPNOTSUPP);
  CHECK (cl_drop (CL_N) == 0);
  CHECK (WAIT_FOR (all_cleaned (200, 201), 2000));
}

static void
part_alias (void)
{
  mach_port_t n, a, a2;
  int c = 0;
  CHECK (lpt_make (s2, 210, &n) == 0);
  CHECK (lpt_alias (s2, 210, &a) == 0 && MACH_PORT_VALID (a) && a != n);
  CHECK (lpt_alias (s2, 210, &a2) == 0 && MACH_PORT_VALID (a2));
  struct lpt_obj *o = find (210);
  CHECK (o != NULL);
  if (o == NULL)
    return;
  uintptr_t ab = o->pi.joist_badge | 1ull << 63;
  /* A badge taken (an alias's, a port's own) refused.  */
  CHECK (ports_joist_alias (o, ab) == EEXIST);
  /* (211 in b1, the one-thread loop, as part_destroyed's: a destroyed
     port's last reference is dropped once every thread of its bucket has
     passed a quiescent point, and b2's idle threads pass one only as
     their 10 s receive ends.)  */
  mach_port_t n2;
  CHECK (lpt_make (s1, 211, &n2) == 0);
  struct lpt_obj *o2 = find (211);
  CHECK (o2 != NULL);
  if (o2 != NULL)
    {
      CHECK (ports_joist_alias (o2, ab) == EEXIST);
      CHECK (ports_joist_alias (o2, o->pi.joist_badge) == EEXIST);
    }
  /* Served as the port.  */
  struct lpt_obj *x = ports_lookup_payload (NULL, ab, objc);
  CHECK (x == o);
  if (x != NULL)
    ports_port_deref (x);
  CHECK (ports_payload_get_name (ab) == o->pi.joist_alias[0].right
	 && MACH_PORT_VALID (o->pi.joist_alias[0].right));
  CHECK (lpt_add (a, 3, 4, &c) == 0 && c == 7);
  CHECK (lpt_add (a2, 30, 40, &c) == 0 && c == 70);
  ports_port_deref (o);
  /* The port's own right gone: its alias's keep it.  */
  mach_port_deallocate (mach_task_self (), n);
  sleep_ms (200);
  CHECK (cleaned[210] == 0);
  CHECK (lpt_add (a, 1, 1, &c) == 0 && c == 2);
  mach_port_deallocate (mach_task_self (), a);
  sleep_ms (200);
  CHECK (cleaned[210] == 0);
  mach_port_deallocate (mach_task_self (), a2);
  CHECK (WAIT_FOR (all_cleaned (210, 211), 5000));
  x = ports_lookup_payload (NULL, ab, NULL);
  CHECK (x == NULL);
  /* (0033's amendment of 2026-11-29) Several aliases a port, one destroyed
     alone: on 211, in b1, whose one thread passes the quiescent points a
     destroyed alias's senders' deferred reference needs.  Three at once,
     a fourth ENOSPC; each served as the port; one destroyed with a send
     right to it held: its calls EOPNOTSUPP, its badge found nowhere, a
     second destroy ENOENT, the others still served; its place taken
     again; the port's references kept right (not cleaned while its own
     right is held, cleaned once below).  */
  mach_port_t q1 = MACH_PORT_NULL, q3 = MACH_PORT_NULL;
  mach_port_t q4 = MACH_PORT_NULL;
  CHECK (lpt_alias_n (s1, 211, 1, &q1) == 0 && MACH_PORT_VALID (q1));
  /* (Alias 2, the one destroyed with a right to it held: the client's
     task's, CL_Q2.)  */
  CHECK (cl_alias_n (211, 2, CL_Q2) == 0);
  CHECK (lpt_alias_n (s1, 211, 3, &q3) == 0 && MACH_PORT_VALID (q3));
  CHECK (lpt_alias_n (s1, 211, 4, &q4) == ENOSPC);
  CHECK (lpt_add (q1, 2, 3, &c) == 0 && c == 5);
  CHECK (cl_add (CL_Q2, 20, 30, &c) == 0 && c == 50);
  CHECK (lpt_unalias (s1, 211, 2) == 0);
  kern_return_t r2 = cl_add (CL_Q2, 2, 3, &c);
  CHECK (r2 == EOPNOTSUPP);
  CHECK (lpt_unalias (s1, 211, 2) == ENOENT);
  uintptr_t b211 = o2 != NULL ? o2->pi.joist_badge : 0;
  x = ports_lookup_payload (NULL, LPT_ALIAS_N (b211, 2), NULL);
  CHECK (x == NULL);
  CHECK (lpt_add (q1, 3, 4, &c) == 0 && c == 7);
  CHECK (lpt_add (q3, 1, 1, &c) == 0 && c == 2);
  CHECK (lpt_alias_n (s1, 211, 4, &q4) == 0 && MACH_PORT_VALID (q4));
  CHECK (lpt_add (q4, 4, 4, &c) == 0 && c == 8);
  CHECK (cl_drop (CL_Q2) == 0);
  CHECK (lpt_unalias (s1, 211, 1) == 0 && lpt_unalias (s1, 211, 3) == 0
	 && lpt_unalias (s1, 211, 4) == 0);
  mach_port_deallocate (mach_task_self (), q1);
  mach_port_deallocate (mach_task_self (), q3);
  mach_port_deallocate (mach_task_self (), q4);
  for (int i = 0; i < 4; i++)
    CHECK (lpt_add (s1, i, 1, &c) == 0 && c == i + 1);	/* (b1's quiescent points) */
  sleep_ms (200);
  CHECK (cleaned[211] == 0);
  printf ("alias: several a port, one destroyed alone (its call %d, a fourth's %d)\n", r2, ENOSPC);
  /* Destroyed with its alias held: the alias's calls answered EOPNOTSUPP,
     the alias gone, cleaned once both kinds of right went.  */
  /* (The alias's right the client's task's, CL_B.)  */
  CHECK (cl_alias (211, CL_B) == 0);
  uintptr_t ab2 = o2 != NULL ? o2->pi.joist_badge | 1ull << 63 : 0;
  if (o2 != NULL)
    {
      ports_destroy_right (o2);
      ports_port_deref (o2);
    }
  kern_return_t r = cl_add (CL_B, 1, 2, &c);
  CHECK (r == EOPNOTSUPP);
  x = ports_lookup_payload (NULL, ab2, NULL);
  CHECK (x == NULL);
  CHECK (cl_drop (CL_B) == 0);
  mach_port_deallocate (mach_task_self (), n2);
  /* Its two deferred references (the port's senders', the alias's) go a
     generation apart: one quiescent point of b1's thread each.  */
  CHECK (lpt_add (s1, 5, 6, &c) == 0 && c == 11);
  CHECK (WAIT_FOR (all_cleaned (211, 212), 5000));
  sleep_ms (100);
  printf ("alias: served as its port, kept it until its own no-senders, gone with it (cleaned %d, %d; destroyed's call %d)\n",
	  cleaned[210], cleaned[211], r);
  CHECK (cleaned[210] == 1 && cleaned[211] == 1);
}

static void
part_interrupt (void)
{
  struct client c = { .ms = 3000, .n = 1 };
  int a0 = __atomic_load_n (&arrived, __ATOMIC_SEQ_CST);
  uint64_t t0 = now_ms ();
  spawn (&c.t, slow_client, &c);
  CHECK (WAIT_FOR (__atomic_load_n (&arrived, __ATOMIC_SEQ_CST) > a0, 2000));
  pthread_mutex_lock (&names_lock);
  mach_port_t rn = names[IDS - 1];
  pthread_mutex_unlock (&names_lock);
  struct lpt_obj *r2 = ports_lookup_port (b2, rn, objc);
  CHECK (r2 != NULL);
  if (r2 != NULL)
    {
      ports_interrupt_rpcs (r2);
      ports_port_deref (r2);
    }
  pthread_join (c.t, NULL);
  uint64_t took = now_ms () - t0;
  printf ("interrupt: answered %d after %llu ms\n", c.r,
	  (unsigned long long) took);
  CHECK (c.r == EINTR && took < 2500);
}

/* Phase 7 step 3: the server thread blocked in one sleep; the client's
   interrupt_operation ends it, and the answer is the time slept.  */
struct sleeper
{
  pthread_t t;
  int ms, slept;
  kern_return_t r;
};

static void *
sleep_client (void *arg)
{
  struct sleeper *c = arg;
  c->r = lpt_sleep (s2, c->ms, &c->slept);
  return NULL;
}

static void
part_interrupt_blocked (void)
{
  struct sleeper c = { .ms = 3000 };
  int a0 = __atomic_load_n (&arrived, __ATOMIC_SEQ_CST);
  uint64_t t0 = now_ms ();
  spawn (&c.t, sleep_client, &c);
  CHECK (WAIT_FOR (__atomic_load_n (&arrived, __ATOMIC_SEQ_CST) > a0, 2000));
  sleep_ms (50);		/* in its sleep */
  /* The client's thread waits in its Call, the port recorded.  (Phase 7
     step 5: lpt.defs is no interruptible interface, and since then only
     those interfaces' stubs record INTR_PORT, as on the Hurd; every
     Call's port is in CALL_PORT.  INTR_PORT's own tests are glibctest's
     "signals".)  */
  struct joist_thread *rec = __joist_pthread_record (c.t, NULL);
  uint32_t port = rec != NULL ? __atomic_load_n (&rec->call_port,
						 __ATOMIC_SEQ_CST) : 0;
  CHECK (rec != NULL && __atomic_load_n (&rec->intr_port,
					 __ATOMIC_SEQ_CST) == 0);
  CHECK (port == s2);
  kern_return_t ir = interrupt_operation (s2, 1000);
  pthread_join (c.t, NULL);
  uint64_t took = now_ms () - t0;
  uint32_t after = rec != NULL ? __atomic_load_n (&rec->call_port,
						  __ATOMIC_SEQ_CST) : 1;
  printf ("interrupt, blocked: the RPC's port %s while it waited; "
	  "interrupt_operation %d; answered %d, slept %d of %d ms, after %llu ms\n",
	  port == s2 ? "recorded" : "NOT recorded", ir, c.r, c.slept, c.ms,
	  (unsigned long long) took);
  CHECK (ir == 0 && c.r == 0 && c.slept >= 40 && c.slept < 2000
	 && took < 2500 && after == 0);
}

/* A client killed while the server works on its call: the server's reply
   fails and is dropped, and it goes on serving.  */
static void
kill_in_server (void)
{
  __atomic_store_n (&hold_open, 0, __ATOMIC_SEQ_CST);
  int a0 = __atomic_load_n (&arrived, __ATOMIC_SEQ_CST);
  int s0 = __atomic_load_n (&served, __ATOMIC_SEQ_CST);
  struct client *c = calloc (1, sizeof *c);	/* (never joined: leaked) */
  c->ms = -1;
  c->n = 1;
  spawn (&c->t, slow_client, c);
  CHECK (WAIT_FOR (__atomic_load_n (&arrived, __ATOMIC_SEQ_CST) > a0, 2000));
  CHECK (thread_terminate (__atomic_load_n (&c->self, __ATOMIC_SEQ_CST)) == 0);
  sleep_ms ((int) (rnd () % 5));
  __atomic_store_n (&hold_open, 1, __ATOMIC_SEQ_CST);
  CHECK (WAIT_FOR (__atomic_load_n (&served, __ATOMIC_SEQ_CST) > s0, 2000));
  int x;
  CHECK (lpt_add (s2, 2, 3, &x) == 0 && x == 5);
}

/* The pool full of held calls and one more client queued in the kernel,
   killed there: never served; the held ones answered.  */
static void
kill_queued (void)
{
  __atomic_store_n (&hold_open, 0, __ATOMIC_SEQ_CST);
  int a0 = __atomic_load_n (&arrived, __ATOMIC_SEQ_CST);
  struct client h[POOL];
  memset (h, 0, sizeof h);
  for (int i = 0; i < POOL; i++)
    {
      h[i].ms = -1;
      h[i].n = 1;
      spawn (&h[i].t, slow_client, &h[i]);
    }
  CHECK (WAIT_FOR (__atomic_load_n (&arrived, __ATOMIC_SEQ_CST) == a0 + POOL,
		   2000));
  struct client *v = calloc (1, sizeof *v);	/* (never joined) */
  v->ms = 0;
  v->n = 1;
  spawn (&v->t, slow_client, v);
  WAIT_FOR (__atomic_load_n (&v->self, __ATOMIC_SEQ_CST) != 0, 2000);
  sleep_ms (30 + (int) (rnd () % 20));	/* in its call, queued */
  CHECK (thread_terminate (__atomic_load_n (&v->self, __ATOMIC_SEQ_CST)) == 0);
  __atomic_store_n (&hold_open, 1, __ATOMIC_SEQ_CST);
  int bad = 0;
  for (int i = 0; i < POOL; i++)
    {
      pthread_join (h[i].t, NULL);
      bad += h[i].bad;
    }
  sleep_ms (50);
  CHECK (bad == 0);
  CHECK (__atomic_load_n (&arrived, __ATOMIC_SEQ_CST) == a0 + POOL);
  int x;
  CHECK (lpt_add (s2, 4, 5, &x) == 0 && x == 9);
}

static void
part_kills (void)
{
  int k1 = 0, k2 = 0;
  for (int i = 0; i < 6; i++)
    if (rnd () % 2)
      {
	kill_in_server ();
	k1++;
      }
    else
      {
	kill_queued ();
	k2++;
      }
  printf ("kills: %d clients killed in the server's work, %d queued; served on, pool %d of %d\n",
	  k1, k2, __atomic_load_n (&hooks, __ATOMIC_SEQ_CST), POOL);
  CHECK (__atomic_load_n (&hooks, __ATOMIC_SEQ_CST) <= POOL);
}

int
main (int argc, char **argv)
{
  unsigned seed = argc > 1 ? (unsigned) atoi (argv[1]) : 1;
  rs = 0x9e3779b97f4a7c15ull * (seed + 1);
  /* A line at a time: a run that hangs still shows the parts it ended
     (the console isn't a terminal, so stdout would be fully buffered).  */
  setvbuf (stdout, NULL, _IOLBF, 0);
  printf ("tst-libports: seed %u\n", seed);
  objc = ports_create_class (obj_clean, NULL);
  b1 = ports_create_bucket ();
  b2 = ports_create_bucket ();
  if (objc == NULL || b1 == NULL || b2 == NULL)
    {
      printf ("FAIL: no class or bucket\n");
      return 1;
    }
  ports_set_pool_size (b2, POOL);
  /* The roots: ids IDS-2 (b1) and IDS-1 (b2), with send rights of the
     test's own.  */
  struct lpt_obj *r1, *r2;
  if (ports_create_port (objc, b1, sizeof *r1, &r1) != 0
      || ports_create_port (objc, b2, sizeof *r2, &r2) != 0)
    {
      printf ("FAIL: no root\n");
      return 1;
    }
  r1->id = IDS - 2;
  r2->id = IDS - 1;
  names[IDS - 2] = r1->pi.port_right;
  names[IDS - 1] = r2->pi.port_right;
  s1 = ports_get_send_right (r1);
  s2 = ports_get_send_right (r2);
  pthread_t t1, t2;
  pthread_create (&t1, NULL, one_thread, b1);
  pthread_create (&t2, NULL, multithread, b2);
  /* The client in a task of its own, given the b1 root (s1: the objects
     it holds rights to are made there).  */
  cl = getcrdir ();
  kern_return_t ce = MACH_PORT_VALID (cl) ? lptc_root (cl, s1) : ENOENT;
  if (ce != 0)
    {
      printf ("FAIL: no client task (%d): run with lpt-client as glibcroot's"
	      " stub (tools/phase5/libports-test.sh)\n", ce);
      return 1;
    }

  part_add ();
  part_pool ();
  part_nosenders ();
  part_race ();
  part_destroyed ();
  part_alias ();
  part_interrupt ();
  part_interrupt_blocked ();
  part_kills ();

  printf ("tst-libports: %s (%d failed)\n", failures ? "FAIL" : "PASS",
	  failures);
  fflush (stdout);
  _exit (failures ? 1 : 0);
}
