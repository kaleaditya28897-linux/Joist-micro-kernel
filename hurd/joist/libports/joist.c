/* joist.c - libports on Joist (Phase 5 step 8; the owner's design of
   2026-11-12): ports found by badge, a request served, no-senders
   collected by a thread a bucket, a server thread's RPC interrupted; a
   port's alias badges (Phase 6 step 7; several, and one destroyed alone,
   by 0033's amendment of 2026-11-29).
   Copyright (C) 2026 Aditya Kale.

   This file is part of Joist's libports, from the GNU Hurd's.

   It is free software; you can redistribute it and/or modify it under
   the terms of the GNU General Public License as published by the Free
   Software Foundation; either version 2, or (at your option) any later
   version.

   It is distributed in the hope that it will be useful, but WITHOUT ANY
   WARRANTY; without even the implied warranty of MERCHANTABILITY or
   FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
   for more details.  */

#include "ports.h"
#include "joist-server.h"
#include <errno.h>
#include <stddef.h>
#include <pthread.h>
#include <hurd/ihash.h>
#include <hurd/signal.h>
#include <mach/mig_errors.h>
#include <assert-backtrace.h>

/* ---- the table of live ports by badge ----

   A port's badge is a serial number, its protected payload
   (create-internal.c), never reused: Joist keeps a badge on every send
   capability handed out, so a request can come for a port gone since,
   and the Hurd's way, the port_info's address as the payload, would then
   be a pointer to freed memory.  Under _ports_htable_lock, as libports'
   other tables.  */

static struct hurd_ihash badges
  = HURD_IHASH_INITIALIZER (offsetof (struct port_info, joist_badge_entry));
static uintptr_t last_badge;

error_t
_ports_joist_badge_add (struct port_info *pi)
{
  pi->joist_badge = __atomic_add_fetch (&last_badge, 1, __ATOMIC_RELAXED);
  return hurd_ihash_add (&badges, pi->joist_badge, pi);
}

void
_ports_joist_badge_remove (struct port_info *pi)
{
  hurd_ihash_locp_remove (&badges, pi->joist_badge_entry);
}

/* Aliases (ports_joist_alias, Phase 6 step 7; several a port since
   0033's amendment of 2026-11-29): other badges for a port, in a table of
   their own, by badge (no place in the port_info: a port has several).
   Under _ports_htable_lock, as the table above; an alias's record in its
   port_info under _ports_lock too.  */

static struct hurd_ihash aliases = HURD_IHASH_INITIALIZER (HURD_IHASH_NO_LOCP);

/* The port PAYLOAD names, its own badge or one of its aliases' (no
   reference).  */
static struct port_info *
find_payload (uintptr_t payload)
{
  struct port_info *pi = hurd_ihash_find (&badges, payload);
  return pi != NULL ? pi : hurd_ihash_find (&aliases, payload);
}

/* PI's alias BADGE's record, or NULL.  */
static struct ports_joist_alias *
alias_of (struct port_info *pi, uintptr_t badge)
{
  for (int i = 0; i < PORTS_JOIST_ALIASES; i++)
    if (MACH_PORT_VALID (pi->joist_alias[i].right)
	&& pi->joist_alias[i].badge == badge)
      return &pi->joist_alias[i];
  return NULL;
}

void *
ports_lookup_payload (struct port_bucket *bucket, uintptr_t payload,
		      struct port_class *class)
{
  pthread_rwlock_rdlock (&_ports_htable_lock);
  struct port_info *pi = find_payload (payload);
  if (pi != NULL && bucket != NULL && pi->bucket != bucket)
    pi = NULL;
  if (pi != NULL && class != NULL && pi->class != class)
    pi = NULL;
  if (pi != NULL)
    refcounts_unsafe_ref (&pi->refcounts, NULL);
  pthread_rwlock_unlock (&_ports_htable_lock);
  return pi;
}

mach_port_t
ports_payload_get_name (uintptr_t payload)
{
  pthread_rwlock_rdlock (&_ports_htable_lock);
  struct port_info *pi = find_payload (payload);
  mach_port_t name = MACH_PORT_NULL;
  if (pi != NULL && payload == pi->joist_badge)
    name = pi->port_right;
  else if (pi != NULL)
    {
      struct ports_joist_alias *a = alias_of (pi, payload);
      name = a != NULL ? a->right : MACH_PORT_NULL;
    }
  pthread_rwlock_unlock (&_ports_htable_lock);
  return name;
}

error_t
ports_joist_alias (void *port, uintptr_t badge)
{
  struct port_info *pi = port;
  mach_port_t right;
  error_t err = mach_port_allocate (mach_task_self (),
				    MACH_PORT_RIGHT_RECEIVE, &right);
  if (err)
    return err;
  /* Its badge before any send right, and in the port's set: fixed from
     its first send right on (0005).  */
  err = mach_port_set_protected_payload (mach_task_self (), right, badge);
  if (!err)
    err = mach_port_move_member (mach_task_self (), right,
				 pi->bucket->portset);
  if (!err)
    {
      pthread_mutex_lock (&_ports_lock);
      pthread_rwlock_wrlock (&_ports_htable_lock);
      struct ports_joist_alias *a = NULL;
      for (int i = 0; i < PORTS_JOIST_ALIASES && a == NULL; i++)
	if (!MACH_PORT_VALID (pi->joist_alias[i].right))
	  a = &pi->joist_alias[i];
      if (!MACH_PORT_VALID (pi->port_right) || find_payload (badge) != NULL)
	err = EEXIST;
      else if (a == NULL)
	err = ENOSPC;
      else
	{
	  err = hurd_ihash_add (&aliases, badge, pi);
	  if (!err)
	    *a = (struct ports_joist_alias) { .right = right, .badge = badge };
	}
      pthread_rwlock_unlock (&_ports_htable_lock);
      pthread_mutex_unlock (&_ports_lock);
    }
  if (err)
    (void) mach_port_mod_refs (mach_task_self (), right,
			       MACH_PORT_RIGHT_RECEIVE, -1);
  return err;
}

mach_port_t
ports_joist_alias_right (void *port, uintptr_t badge)
{
  struct port_info *pi = port;
  pthread_mutex_lock (&_ports_lock);
  struct ports_joist_alias *a = alias_of (pi, badge);
  mach_port_t right = MACH_PORT_NULL;
  if (MACH_PORT_VALID (pi->port_right) && a != NULL)
    {
      right = a->right;
      a->mscount++;
      if (!a->senders)
	{
	  /* Its senders' reference, as ports_get_right's (no request for a
	     notification: the bucket's no-senders comes by badge).  */
	  a->senders = 1;
	  refcounts_ref (&pi->refcounts, NULL);
	}
    }
  pthread_mutex_unlock (&_ports_lock);
  return right;
}

error_t
ports_joist_alias_destroy (void *port, uintptr_t badge)
{
  struct port_info *pi = port;
  pthread_mutex_lock (&_ports_lock);
  pthread_rwlock_wrlock (&_ports_htable_lock);
  struct ports_joist_alias *a = alias_of (pi, badge);
  struct ports_joist_alias gone = { .right = MACH_PORT_NULL };
  if (a != NULL)
    {
      gone = *a;
      hurd_ihash_remove (&aliases, badge);
      *a = (struct ports_joist_alias) { .right = MACH_PORT_NULL };
    }
  pthread_rwlock_unlock (&_ports_htable_lock);
  pthread_mutex_unlock (&_ports_lock);
  if (!MACH_PORT_VALID (gone.right))
    return ENOENT;
  error_t err = mach_port_mod_refs (mach_task_self (), gone.right,
				    MACH_PORT_RIGHT_RECEIVE, -1);
  assert_perror_backtrace (err);
  /* Its senders' reference: a request with the badge may be in a thread's
     hands still, as ports_destroy_right's port's senders'.  */
  if (gone.senders)
    _ports_port_deref_deferred (pi);
  return 0;
}

int
_ports_joist_alias_remove (struct port_info *pi,
			   mach_port_t rights[PORTS_JOIST_ALIASES])
{
  int senders = 0;
  for (int i = 0; i < PORTS_JOIST_ALIASES; i++)
    {
      struct ports_joist_alias *a = &pi->joist_alias[i];
      rights[i] = a->right;
      if (!MACH_PORT_VALID (a->right))
	continue;
      hurd_ihash_remove (&aliases, a->badge);
      senders += a->senders != 0;
      *a = (struct ports_joist_alias) { .right = MACH_PORT_NULL };
    }
  return senders;
}

/* Alias BADGE's last sender gone (the bucket's notifier, as
   ports_no_senders for the port's own): its reference dropped, unless a
   send right was made from it since the firing was taken.  */
static void
alias_no_senders (struct port_info *pi, uintptr_t badge,
		  mach_port_mscount_t mscount)
{
  int drop = 0;
  pthread_mutex_lock (&_ports_lock);
  struct ports_joist_alias *a = alias_of (pi, badge);
  if (a != NULL && a->senders && mscount >= a->mscount)
    {
      a->senders = 0;
      drop = 1;
    }
  pthread_mutex_unlock (&_ports_lock);
  if (drop)
    ports_port_deref (pi);
}

/* ---- one request ---- */

/* A failed request's rights: dropped, as mach_msg_server's
   mach_msg_destroy does (a receive right by its reference).  */
static void
drop_rights (struct joist_mig_msg *in)
{
  for (uint32_t i = 0; i < in->ncaps; i++)
    if (MACH_PORT_VALID (in->cap[i])
	&& mach_port_deallocate (mach_task_self (), in->cap[i]) != 0)
      (void) mach_port_mod_refs (mach_task_self (), in->cap[i],
				 MACH_PORT_RIGHT_RECEIVE, -1);
  in->ncaps = 0;
}

int
_ports_joist_serve (struct port_bucket *bucket, ports_demuxer_type demuxer,
		    struct joist_mig_msg *in, struct joist_mig_msg *out)
{
  out->r[0] = (uint32_t) MIG_BAD_ID;
  out->r[1] = out->r[2] = out->r[3] = 0;
  out->ncaps = 0;
  out->len = 0;
  struct port_info *pi = ports_lookup_payload (bucket, in->badge, NULL);
  if (pi == NULL)
    /* A port gone (or never this bucket's): as the Hurd's loops answer
       a port they don't serve.  */
    out->r[0] = (uint32_t) EOPNOTSUPP;
  else
    {
      /* (No cancel threshold: Joist's messages have no sequence number,
	 so ports_interrupt_self_on_notification's early cancel isn't
	 seen here; the RPC's own interrupt_operation still is.)  */
      struct rpc_info link;
      error_t err = ports_begin_rpc (pi, joist_mig_code (in), &link);
      if (err)
	out->r[0] = (uint32_t) err;
      else
	{
	  (void) demuxer (in, out);
	  ports_end_rpc (pi, &link);
	}
      ports_port_deref (pi);
    }
  int32_t ret = (int32_t) (uint32_t) out->r[0];
  if (ret == MIG_NO_REPLY)
    return 0;
  if (ret != 0)
    drop_rights (in);
  return 1;
}

void
ports_set_pool_size (struct port_bucket *bucket, unsigned int n)
{
  bucket->joist_pool = n > 0 ? n : 1;
}

/* ---- no-senders ----

   The kernel queues a port's badge on its bucket's endpoint when its last
   sender goes, and signals the bucket's notification (I4); a mint of that
   badge before the queue is read takes the firing back (I4, amended
   2026-11-12).  A send right ports_get_right hands out is made later, as
   its reply is sent, so the firing comes with glibc's make-send count as
   it was taken: the Hurd's ports_no_senders then ignores it if a right
   was handed out since (the port's own count past it), as on Mach.  */

static void *
notifier (void *arg)
{
  struct port_bucket *bucket = arg;
  for (;;)
    {
      int err = __joist_nosenders_wait (bucket->joist_nosenders);
      if (err != 0 && err != EINTR)
	break;
      uint64_t badge;
      mach_port_mscount_t mscount;
      while (__joist_nosenders_next (bucket->portset, &badge, &mscount) == 0
	     && badge != 0)
	{
	  struct port_info *pi = ports_lookup_payload (bucket, badge, NULL);
	  if (pi != NULL)
	    {
	      if (badge != pi->joist_badge)
		alias_no_senders (pi, badge, mscount);	/* (an alias's) */
	      else
		ports_no_senders (pi, mscount);
	      ports_port_deref (pi);
	    }
	}
    }
  return NULL;
}

error_t
_ports_joist_nosenders_start (struct port_bucket *bucket)
{
  error_t err = __joist_nosenders_bind (bucket->portset,
					&bucket->joist_nosenders);
  if (err)
    return err;
  pthread_t t;
  err = pthread_create (&t, NULL, notifier, bucket);
  if (err == 0)
    pthread_detach (t);
  return err;
}

/* ---- interrupting a server thread's RPC ----

   The Hurd's hurd_thread_cancel: the thread's cancel flag, which the RPC
   sees at its next hurd_check_cancel (or ports_self_interrupted), and
   since Phase 7 step 3 (the design's item 2) the call it is blocked in
   aborted (thread_abort: a thread of the same task), so that it answers
   now: a call of its own to another server returns EINTR, an
   interruptible wait (a condition, a sleep) EINTR, a wait for a lock
   goes on (glibc's sysdeps/joist).  Phase 5 set the flag only, and a
   call the thread was blocked in ran to its end.  Not aborted while the
   thread is in one of glibc's Joist critical sections (glibc's
   joist-intr.c says why); the flag stands then.  Since step 3's part 2
   glibc does this as the Hurd does: the thread suspended (which ends
   nothing), its count read while it can't change, aborted or not,
   resumed, so a thread entering a critical section can no longer be
   aborted in it (part 1's race).  The flag first: the abort wakes the
   thread, which may look at it at once.

   And its cancel hook, as hurd_thread_cancel calls it: hurd_condition_wait
   sets it to take the thread off the condition's queue and wake it (its
   block isn't an interruptible one, so the abort alone leaves it
   waiting).  Called with the sigstate's lock held: the waiter sets and
   clears the hook under that lock, so the hook and its argument are the
   waiter's own while it runs, and the waiter takes that lock before the
   condition's, as the hook does here, so the two can't deadlock.  */

error_t
_ports_joist_cancel (thread_t thread)
{
  struct hurd_sigstate *ss = _hurd_thread_sigstate (thread);
  if (ss == NULL)
    return ESRCH;
  _hurd_sigstate_lock (ss);
  ss->cancel = 1;
  if (ss->cancel_hook != NULL)
    (*ss->cancel_hook) (ss->cancel_hook_arg);
  _hurd_sigstate_unlock (ss);
  (void) __joist_thread_cancel (thread);
  return 0;
}
