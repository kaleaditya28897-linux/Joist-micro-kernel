/* pager-workers.c - libpager's threads on Joist (Phase 6 step 7; the
   design's item 1): the pager bucket served by libports' bounded pool
   (Phase 5 step 8), at least one thread more than mm lets one server have
   helpers (mmlib.h's MM_SERVER_HELPERS), so every helper busy on this
   server finds a thread even when page-ins nest (ext2fs's shape: a
   page-in faulting on another of the server's objects, Phase 6 step 6).
   Upstream's are in its demuxer.c, worker threads over a queue of
   memory_object_* messages.
   Copyright (C) 2026 Aditya Kale.

   This file is part of Joist's libpager, from the GNU Hurd's.

   It is free software; you can redistribute it and/or modify it under
   the terms of the GNU General Public License as published by the Free
   Software Foundation; either version 2, or (at your option) any later
   version.

   It is distributed in the hope that it will be useful, but WITHOUT ANY
   WARRANTY; without even the implied warranty of MERCHANTABILITY or
   FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
   for more details.  */

#include "priv.h"
#include <mmlib.h>

#define PAGER_JOIST_POOL (MM_SERVER_HELPERS + 1)

struct pager_requests
{
  struct port_bucket *bucket;
};

static void *
manage (void *arg)
{
  struct pager_requests *requests = arg;
  ports_manage_port_operations_multithread (requests->bucket,
					    _pager_joist_demuxer, 0, 0, NULL);
  return NULL;
}

error_t
pager_start_workers (struct port_bucket *pager_bucket,
		     struct pager_requests **out_requests)
{
  struct pager_requests *requests = malloc (sizeof *requests);
  *out_requests = NULL;
  if (requests == NULL)
    return ENOMEM;
  requests->bucket = pager_bucket;
  if (pager_bucket->joist_pool < PAGER_JOIST_POOL)
    ports_set_pool_size (pager_bucket, PAGER_JOIST_POOL);
  pthread_t t;
  error_t err = pthread_create (&t, NULL, manage, requests);
  if (err)
    {
      free (requests);
      return err;
    }
  pthread_detach (t);
  *out_requests = requests;
  return 0;
}

/* Upstream's: requests sent before it are finished, later ones wait, until
   pager_resume_workers.  Here: the bucket's RPCs inhibited (those in hand
   finish; new ones wait in libports before the demuxer, mm's helpers in
   their calls).  */
error_t
pager_inhibit_workers (struct pager_requests *requests)
{
  return ports_inhibit_bucket_rpcs (requests->bucket);
}

void
pager_resume_workers (struct pager_requests *requests)
{
  ports_resume_bucket_rpcs (requests->bucket);
}
