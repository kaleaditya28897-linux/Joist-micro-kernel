/* joist.c - libports on Joist (Phase 5 step 8; the owner's design of
   2026-11-12): ports found by badge, a request served, no-senders
   collected by a thread a bucket, a server thread's RPC interrupted; a
   port's alias badge (Phase 6 step 7).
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

/* Aliases (ports_joist_alias, Phase 6 step 7): a second badge for a port,
   in a table of their own (an entry's place is a field of the port_info,
   one a table).  Under _ports_htable_lock, as the table above.  */

static struct hurd_ihash aliases
  = HURD_IHASH_INITIALIZER (offsetof (struct port_info, joist_alias_entry));

/* The port PAYLOAD names, its own badge or its alias's (no reference).  */
static struct port_info *
find_payload (uintptr_t payload)
{
  struct port_info *pi = hurd_ihash_find (&badges, payload);
  return pi != NULL ? pi : hurd_ihash_find (&aliases, payload);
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
  mach_port_t name = pi == NULL ? MACH_PORT_NULL
		     : payload == pi->joist_badge ? pi->port_right
		     : pi->joist_alias_right;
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
      if (!MACH_PORT_VALID (pi->port_right)
	  || MACH_PORT_VALID (pi->joist_alias_right)
	  || find_payload (badge) != NULL)
	err = EEXIST;
      else
	{
	  pi->joist_alias_badge = badge;
	  pi->joist_alias_mscount = 0;
	  pi->joist_alias_senders = 0;
	  err = hurd_ihash_add (&aliases, badge, pi);
	  if (!err)
	    pi->joist_alias_right = right;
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
ports_joist_alias_right (void *port)
{
  struct port_info *pi = port;
  pthread_mutex_lock (&_ports_lock);
  mach_port_t right = pi->joist_alias_right;
  if (!MACH_PORT_VALID (pi->port_right) || !MACH_PORT_VALID (right))
    right = MACH_PORT_NULL;
  else
    {
      pi->joist_alias_mscount++;
      if (!pi->joist_alias_senders)
	{
	  /* Its senders' reference, as ports_get_right's (no request for a
	     notification: the bucket's no-senders comes by badge).  */
	  pi->joist_alias_senders = 1;
	  refcounts_ref (&pi->refcounts, NULL);
	}
    }
  pthread_mutex_unlock (&_ports_lock);
  return right;
}

mach_port_t
_ports_joist_alias_remove (struct port_info *pi, int *senders)
{
  mach_port_t right = pi->joist_alias_right;
  *senders = 0;
  if (!MACH_PORT_VALID (right))
    return MACH_PORT_NULL;
  hurd_ihash_locp_remove (&aliases, pi->joist_alias_entry);
  pi->joist_alias_right = MACH_PORT_NULL;
  *senders = pi->joist_alias_senders;
  pi->joist_alias_senders = 0;
  return right;
}

/* The alias's last sender gone (the bucket's notifier, as ports_no_senders
   for the port's own): its reference dropped, unless a send right was
   made from it since the firing was taken.  */
static void
alias_no_senders (struct port_info *pi, mach_port_mscount_t mscount)
{
  int drop = 0;
  pthread_mutex_lock (&_ports_lock);
  if (pi->joist_alias_senders && mscount >= pi->joist_alias_mscount)
    {
      pi->joist_alias_senders = 0;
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
		alias_no_senders (pi, mscount);	/* (an alias's) */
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

   Another thread's state is refused in Phase 5 (step 7's item 10), so the
   Hurd's hurd_thread_cancel, which aborts a call the thread is blocked
   in, becomes its cancel flag alone: the RPC sees it at its next
   hurd_check_cancel (or ports_self_interrupted), and a call it is
   blocked in runs to its end.  Phase 7 brings the abort, once Joist's own
   locks are critical sections.  */

error_t
_ports_joist_cancel (thread_t thread)
{
  struct hurd_sigstate *ss = _hurd_thread_sigstate (thread);
  if (ss == NULL)
    return ESRCH;
  _hurd_sigstate_lock (ss);
  ss->cancel = 1;
  _hurd_sigstate_unlock (ss);
  return 0;
}
