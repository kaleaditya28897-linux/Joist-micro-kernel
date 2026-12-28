/* Client-side recovery: the skeleton (Joist, Phase 7 step 8).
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

/* See joist-recover.h.  The first part is plain C on plain memory, built
   and tested on the host as it is (glibc/test/test_recover.c): no lock,
   no RPC, no allocation.  The second part is libc's.  */

#ifndef _GNU_SOURCE
# define _GNU_SOURCE 1
#endif
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include "joist-recover.h"

/* ---- the table: a hash of port names, linear probing ---- */

/* The open modes io_set_all_openmodes sets: a description's state in the
   server, like its file pointer.  */
#define JR_MODE_MASK (O_APPEND | O_ASYNC | O_FSYNC | O_NONBLOCK | O_NOATIME)

static uint32_t
jr_home (const struct jr_table *t, uint32_t port)
{
  return (uint32_t) ((port * 2654435761u) % t->cap);
}

void
jr_table_init (struct jr_table *t, struct jr_record *slots, uint32_t cap)
{
  memset (slots, 0, (size_t) cap * sizeof *slots);
  t->slot = slots;
  t->cap = cap;
  t->used = 0;
  t->rootgen = 0;
}

struct jr_record *
jr_find (struct jr_table *t, uint32_t port)
{
  if (port == 0 || t->cap == 0)
    return NULL;
  uint32_t i = jr_home (t, port);
  for (uint32_t n = 0; n < t->cap; n++)
    {
      struct jr_record *r = &t->slot[i];
      if (r->port == port)
	return r;
      if (r->port == 0)
	return NULL;
      i = i + 1 == t->cap ? 0 : i + 1;
    }
  return NULL;
}

/* A free slot for PORT, which the table doesn't have; NULL if full.  */
static struct jr_record *
jr_place (struct jr_table *t, uint32_t port)
{
  if (t->used >= t->cap)
    return NULL;
  uint32_t i = jr_home (t, port);
  while (t->slot[i].port != 0)
    i = i + 1 == t->cap ? 0 : i + 1;
  return &t->slot[i];
}

struct jr_record *
jr_table_grow (struct jr_table *t, struct jr_record *slots, uint32_t cap)
{
  if (cap <= t->cap)
    return NULL;
  struct jr_table old = *t;
  memset (slots, 0, (size_t) cap * sizeof *slots);
  t->slot = slots;
  t->cap = cap;
  for (uint32_t i = 0; i < old.cap; i++)
    if (old.slot[i].port != 0)
      *jr_place (t, old.slot[i].port) = old.slot[i];
  return old.slot;
}

struct jr_record *
jr_ref (struct jr_table *t, uint32_t port, int flags, int why)
{
  if (port == 0)
    return NULL;
  struct jr_record *r = jr_find (t, port);
  if (r != NULL)
    {
      r->refs++;
      return r;
    }
  r = jr_place (t, port);
  if (r == NULL)
    return NULL;		/* no room: the description has no record */
  memset (r, 0, sizeof *r);
  r->port = port;
  r->refs = 1;
  r->class = JR_UNRECOVERABLE;
  r->why = (uint8_t) why;
  r->state = JR_LIVE;
  r->flags = flags;
  r->modes = flags & JR_MODE_MASK;
  r->offset = JR_NO_OFFSET;
  r->rootgen = t->rootgen;
  t->used++;
  return r;
}

char *
jr_unref (struct jr_table *t, uint32_t port)
{
  struct jr_record *r = jr_find (t, port);
  if (r == NULL)
    return NULL;
  if (--r->refs != 0)
    return NULL;
  /* The last descriptor: the record goes.  The slots after it that are
     there only because this one was taken move back, so that every record
     is still found from its home.  */
  char *path = r->path;
  uint32_t hole = (uint32_t) (r - t->slot);
  uint32_t i = hole;
  /* (At most once around: a full table has no free slot to stop at.)  */
  for (uint32_t n = 1; n < t->cap; n++)
    {
      i = i + 1 == t->cap ? 0 : i + 1;
      struct jr_record *s = &t->slot[i];
      if (s->port == 0)
	break;
      uint32_t home = jr_home (t, s->port);
      /* S may move into the hole unless its home lies after the hole on
	 the way to S (cyclically).  */
      int stays = hole <= i ? (home > hole && home <= i)
			    : (home > hole || home <= i);
      if (!stays)
	{
	  t->slot[hole] = *s;
	  hole = i;
	}
    }
  memset (&t->slot[hole], 0, sizeof t->slot[hole]);
  t->used--;
  return path;
}

/* ---- paths ---- */

int
jr_path_join (char *out, size_t max, const char *dir, const char *name)
{
  size_t n = 0;
  if (name[0] == '/')
    {
      /* From the root; its leading slashes are one.  */
      while (name[1] == '/')
	name++;
    }
  else
    {
      size_t d = strlen (dir);
      if (d >= max)
	return -1;
      memcpy (out, dir, d);
      n = d;
      if (name[0] == '\0')
	{
	  out[n] = '\0';
	  return (int) n;
	}
      if (n == 0 || out[n - 1] != '/')
	{
	  if (n + 1 >= max)
	    return -1;
	  out[n++] = '/';
	}
    }
  size_t k = strlen (name);
  if (k >= max - n)
    return -1;
  memcpy (out + n, name, k);
  n += k;
  out[n] = '\0';
  return (int) n;
}

int
jr_path_from (struct jr_table *t, const struct jr_record *root,
	      const struct jr_record *cwd, int at_cwd, uint32_t dirport,
	      const char *name, char *out, size_t max, int *why)
{
  const struct jr_record *dir
    = name[0] == '/' ? root : at_cwd ? cwd : jr_find (t, dirport);
  *why = JR_WHY_DIR_UNKNOWN;
  /* A directory's path counts only under the root it was made under.  */
  if (dir == NULL || dir->port == 0 || dir->path == NULL
      || dir->rootgen != t->rootgen)
    return -1;
  int n = jr_path_join (out, max, dir->path, name);
  if (n < 0)
    *why = JR_WHY_PATH_LONG;
  return n;
}

/* ---- a record's class ---- */

void
jr_describe (struct jr_record *r, char *path, int why_not, int flags,
	     const struct jr_ident *id, uint32_t rootgen, int inherited)
{
  r->described = 1;
  r->flags = flags;
  r->modes = flags & JR_MODE_MASK;
  r->path = path;
  r->rootgen = rootgen;
  r->has_ident = 0;
  if (id != NULL && id->have)
    {
      r->has_ident = 1;
      r->ino = id->ino;
      r->gen = id->gen;
    }
  /* A description just opened has its file pointer at the start; one
     that was inherited has it where nobody here was told.  */
  r->offset = inherited ? JR_NO_OFFSET : 0;

  r->class = JR_UNRECOVERABLE;
  if (inherited)
    r->why = JR_WHY_INHERITED;
  else if (path == NULL)
    {
      r->why = (uint8_t) why_not;
      if (why_not == JR_WHY_PIPE)
	r->class = JR_BEST_EFFORT;
    }
  else if ((flags & O_TMPFILE) == O_TMPFILE
	   || (r->has_ident && id->nlink == 0))
    r->why = JR_WHY_UNLINKED;
  else if (!r->has_ident)
    /* Found again by its path alone it might be another file (3.1).  */
    r->why = JR_WHY_NO_IDENT;
  else if (S_ISREG (id->mode) || S_ISDIR (id->mode))
    {
      r->class = JR_RECOVERABLE;
      r->why = JR_WHY_FILE;
    }
  else if (S_ISFIFO (id->mode) || S_ISSOCK (id->mode))
    {
      r->class = JR_BEST_EFFORT;
      r->why = JR_WHY_PIPE;
    }
  else
    r->why = JR_WHY_KIND;
}

char *
jr_set_dir (struct jr_record *rec, uint32_t port, char *path, int why_not,
	    const struct jr_ident *id, uint32_t rootgen, int inherited)
{
  char *old = rec->path;
  memset (rec, 0, sizeof *rec);
  rec->port = port;
  rec->refs = 1;
  jr_describe (rec, path, why_not, O_RDONLY, id, rootgen, inherited);
  return old;
}

char *
jr_set_root (struct jr_table *t, struct jr_record *root, uint32_t port,
	     char *path, const struct jr_ident *id)
{
  /* Every path made before is from the root before: no key now.  */
  t->rootgen++;
  char *old = jr_set_dir (root, port, path, JR_WHY_NO_MEMORY, id, t->rootgen,
			  0);
  if (root->class == JR_RECOVERABLE)
    {
      /* Where it lies under the root before is not a path of this
	 process's any more.  */
      root->class = JR_UNRECOVERABLE;
      root->why = JR_WHY_ROOT;
    }
  return old;
}

int
jr_same_object (const struct jr_ident *a, const struct jr_ident *b)
{
  return a->have && b->have && a->fsid == b->fsid && a->ino == b->ino
	 && a->gen == b->gen;
}

void
jr_set_offset (struct jr_record *r, int64_t offset)
{
  r->offset = offset < 0 ? JR_NO_OFFSET : offset;
}

void
jr_set_modes (struct jr_record *r, int modes)
{
  r->modes = modes & JR_MODE_MASK;
}

int
jr_reopen_flags (const struct jr_record *r)
{
  return (r->flags & ~(O_CREAT | O_EXCL | O_TRUNC | JR_MODE_MASK))
	 | r->modes;
}

int
jr_validate (struct jr_record *r, uint64_t ino, uint64_t gen)
{
  if (r->has_ident && r->ino == ino && r->gen == gen
      && r->why != JR_WHY_STALE)
    return 0;
  /* Another object has the name now (or the record never knew its own):
     never taken for the one that was open.  */
  r->class = JR_UNRECOVERABLE;
  r->why = JR_WHY_STALE;
  return ESTALE;
}

int
jr_class_error (int class, int why)
{
  (void) class;
  if (why == JR_WHY_STALE)
    return ESTALE;
  if (why == JR_WHY_NET)
    return ECONNRESET;
  /* Recoverable and best effort too, until something restarts (Phase 9):
     never a success that isn't one (client-recovery 1).  */
  return EIO;
}

/* ---- the classification of the RPCs ---- */

static const struct jr_rpc
{
  uint32_t id;
  uint8_t class;
  uint8_t cond;
  const char *name;
} jr_rpcs[] =
{
#define JOIST_RPC(name, id, class, cond) \
  { id, JR_RPC_##class, JR_COND_##cond, #name },
#include "rpc-class.def"
#undef JOIST_RPC
};

static const struct jr_rpc *
jr_rpc_find (uint32_t id)
{
  /* In the order of the ids (the build checks it: rpc-class-check.sh).  */
  size_t lo = 0, hi = sizeof jr_rpcs / sizeof jr_rpcs[0];
  while (lo < hi)
    {
      size_t mid = lo + (hi - lo) / 2;
      if (jr_rpcs[mid].id == id)
	{
	  /* X and X_request are one RPC with one id and one class: the
	     first of its lines, which has its name.  */
	  while (mid > 0 && jr_rpcs[mid - 1].id == id)
	    mid--;
	  return &jr_rpcs[mid];
	}
      if (jr_rpcs[mid].id < id)
	lo = mid + 1;
      else
	hi = mid;
    }
  return NULL;
}

int
jr_rpc_class (uint32_t id, int *cond)
{
  const struct jr_rpc *p = jr_rpc_find (id);
  if (cond != NULL)
    *cond = p != NULL ? p->cond : JR_COND_NONE;
  /* Not in the table (the build refuses that for glibc's own stubs; a
     program's own interface): what it did is not known.  */
  return p != NULL ? p->class : JR_RPC_NON_IDEMPOTENT;
}

const char *
jr_rpc_name (uint32_t id)
{
  const struct jr_rpc *p = jr_rpc_find (id);
  return p != NULL ? p->name : NULL;
}

/* ---- the entry point's verdict ---- */

/* Does R meet a conditional RPC's condition?  */
static int
jr_cond_holds (const struct jr_record *r, int cond)
{
  switch (cond)
    {
    case JR_COND_OFFSET_RESTORED:
      /* The pointer can be put back where the lost call found it.  */
      return r->offset != JR_NO_OFFSET;
    case JR_COND_NOT_APPEND:
      return r->offset != JR_NO_OFFSET && !(r->modes & O_APPEND);
    default:
      /* By arguments the entry point is not told.  */
      return 0;
    }
}

struct jr_verdict
jr_verdict (struct jr_record *r, int err, int lost, uint32_t id,
	    uint32_t rootgen)
{
  struct jr_verdict v = { EIO, 0 };
  if (r == NULL)
    /* No record (the table had no room): unrecoverable.  */
    return v;
  if (r->state == JR_LIVE)
    {
      r->state = JR_GONE;
      r->gone_err = err;
    }
  if (r->class == JR_RECOVERABLE && r->rootgen != rootgen)
    {
      /* Its path is from a root the process has left: no key.  */
      r->class = JR_UNRECOVERABLE;
      r->why = JR_WHY_OTHER_ROOT;
    }
  v.err = jr_class_error (r->class, r->why);
  if (r->class != JR_RECOVERABLE)
    return v;
  if (!lost)
    /* Never sent: after a reconnect it is sent for the first time.  */
    v.replay = 1;
  else
    {
      int cond;
      switch (jr_rpc_class (id, &cond))
	{
	case JR_RPC_IDEMPOTENT:
	  v.replay = 1;
	  break;
	case JR_RPC_CONDITIONAL:
	  v.replay = jr_cond_holds (r, cond);
	  break;
	default:
	  v.replay = 0;
	  break;
	}
      /* Sent, the reply lost, and not safe to send again: whether it
	 happened is not known.  EIO, never a second execution
	 (client-recovery 5).  */
      if (!v.replay)
	v.err = EIO;
    }
  if (r->attempts >= JR_ATTEMPTS_MAX)
    v.replay = 0;
  return v;
}

#if defined _LIBC && !defined _ISOMAC

/* ---- libc's part ---- */

# include <stdlib.h>
# include <unistd.h>
# include <hurd/port.h>
# include <hurd/signal.h>
# include <lock-intern.h>
# include <mach/mig_errors.h>
# include <tls.h>
# include "joist-thread.h"

/* The module's lock: the innermost of glibc's.  Taken inside a critical
   section (a handler's open must not find it held by the thread it
   interrupted), and with the descriptor table's lock or a descriptor's
   held (dup2, close); nothing is taken, allocated or called while it is
   held, and no RPC is made.  fork takes it after its own locks
   (__joist_recover_fork_lock), so the child's copy of the table is
   whole.  */
static struct mutex jr_lock = MUTEX_INITIALIZER;
static struct jr_table jr_tab;
/* The current and the root directory: ports of the task, not
   descriptors; a record each, outside the table.  */
static struct jr_record jr_cwd, jr_root;

/* The table's first size, and the most it grows to: twice the
   descriptors a process may have (a record per descriptor at most).  */
# define JR_SLOTS_MIN 64u
# define JR_SLOTS_MAX (1u << 21)

static void *
jr_enter (void)
{
  void *crit = _hurd_critical_section_lock ();
  __mutex_lock (&jr_lock);
  return crit;
}

static void
jr_leave (void *crit)
{
  __mutex_unlock (&jr_lock);
  _hurd_critical_section_unlock (crit);
}

void
__joist_recover_fork_lock (void)
{
  __mutex_lock (&jr_lock);
}

void
__joist_recover_fork_unlock (void)
{
  __mutex_unlock (&jr_lock);
}

static void jr_start (void);
static int jr_started;

/* Room for one more record: the table made, or made larger when half of
   it is used.  Without memory it stays as it is, and a description that
   finds it full has no record: unrecoverable, its open succeeds.  The
   memory is asked for before the module's lock is taken; its callers may
   hold the descriptor table's lock or a descriptor's, as _hurd_alloc_fd
   does when it makes the table larger.  */
static void
jr_room (void)
{
  uint32_t cap = __atomic_load_n (&jr_tab.cap, __ATOMIC_RELAXED);
  uint32_t used = __atomic_load_n (&jr_tab.used, __ATOMIC_RELAXED);
  if (__glibc_likely (used < cap / 2) || cap >= JR_SLOTS_MAX)
    return;
  uint32_t want = cap == 0 ? JR_SLOTS_MIN : cap * 2;
  struct jr_record *slots = malloc ((size_t) want * sizeof *slots);
  if (slots == NULL)
    return;
  void *crit = jr_enter ();
  struct jr_record *old;
  if (jr_tab.cap == 0)
    {
      jr_table_init (&jr_tab, slots, want);
      old = NULL;
    }
  else
    {
      uint32_t rootgen = jr_tab.rootgen;
      old = jr_table_grow (&jr_tab, slots, want);
      jr_tab.rootgen = rootgen;
      if (old == NULL)
	old = slots;		/* another thread was first */
    }
  jr_leave (crit);
  free (old);
}

/* PORT's identity: one io_stat (the design's point 2; the owner's line
   of 10 percent of an open and a close).  No lock is held.  */
static void
jr_stat (io_t port, struct jr_ident *id)
{
  struct stat64 st;
  memset (id, 0, sizeof *id);
  if (port == MACH_PORT_NULL || __io_stat (port, &st) != 0)
    return;
  id->have = 1;
  id->ino = st.st_ino;
  id->gen = st.st_gen;
  id->mode = st.st_mode;
  id->nlink = st.st_nlink;
  id->fsid = st.st_fsid;
}

/* The port of descriptor FD, or MACH_PORT_NULL.  */
static io_t
jr_fd_port (int fd)
{
  io_t name = MACH_PORT_NULL;
  struct hurd_fd *d = fd >= 0 ? _hurd_fd_get (fd) : NULL;
  if (d != NULL)
    {
      void *crit = _hurd_critical_section_lock ();
      __spin_lock (&d->port.lock);
      name = d->port.port;
      __spin_unlock (&d->port.lock);
      _hurd_critical_section_unlock (crit);
    }
  return name;
}

/* The path of NAME looked up under DIRFD (AT_FDCWD: the current
   directory; DIRPORT: DIRFD's port), from the root, in memory of its
   own: NULL with *WHY the reason there is none.  *ROOTGEN: the root it is
   from.  */
static char *
jr_path_of (int dirfd, io_t dirport, const char *name, int *why,
	    uint32_t *rootgen)
{
  char buf[JR_PATH_MAX];
  void *crit = jr_enter ();
  *rootgen = jr_tab.rootgen;
  int n = jr_path_from (&jr_tab, &jr_root, &jr_cwd, dirfd == AT_FDCWD,
			dirport, name, buf, sizeof buf, why);
  jr_leave (crit);
  if (n < 0)
    return NULL;
  char *path = malloc ((size_t) n + 1);
  if (path == NULL)
    {
      *why = JR_WHY_NO_MEMORY;
      return NULL;
    }
  memcpy (path, buf, (size_t) n + 1);
  return path;
}

void
__joist_recover_ref (io_t port, int flags)
{
  /* (Before the start nothing is counted: it counts what is there.)  */
  if (port == MACH_PORT_NULL
      || !__atomic_load_n (&jr_started, __ATOMIC_ACQUIRE))
    return;
  jr_room ();
  void *crit = jr_enter ();
  (void) jr_ref (&jr_tab, port, flags, JR_WHY_NO_PATH);
  jr_leave (crit);
}

void
__joist_recover_unref (io_t port)
{
  if (port == MACH_PORT_NULL)
    return;
  void *crit = jr_enter ();
  char *path = jr_unref (&jr_tab, port);
  jr_leave (crit);
  free (path);
}

int
__joist_recover_open (io_t port, int dirfd, const char *name, int oflag)
{
  struct jr_ident id;
  int why;
  uint32_t rootgen;
  jr_start ();
  if (JOIST_RECOVER_STAT_AT_OPEN)
    jr_stat (port, &id);
  else
    memset (&id, 0, sizeof id);
  char *path = jr_path_of (dirfd, dirfd >= 0 ? jr_fd_port (dirfd)
					      : MACH_PORT_NULL,
			   name, &why, &rootgen);
  /* The descriptor, its record made with it (intern-fd.c); PORT is
     consumed, and names the description for as long as the descriptor
     holds it.  */
  int fd = _hurd_intern_fd (port, oflag, 1);
  if (fd >= 0)
    {
      void *crit = jr_enter ();
      struct jr_record *r = jr_find (&jr_tab, port);
      /* A record nobody described yet is this open's.  One that is
	 described is a description that was open already (the look-up
	 gave a port the task has: /dev/fd/N): it keeps what it has.  */
      if (r != NULL && !r->described)
	{
	  jr_describe (r, path, why, oflag, &id, rootgen, 0);
	  path = NULL;
	}
      jr_leave (crit);
    }
  free (path);
  return fd;
}

void
__joist_recover_offset (io_t port, loff_t offset)
{
  void *crit = jr_enter ();
  struct jr_record *r = jr_find (&jr_tab, port);
  if (r != NULL)
    jr_set_offset (r, offset);
  jr_leave (crit);
}

void
__joist_recover_modes (io_t port, int modes)
{
  void *crit = jr_enter ();
  struct jr_record *r = jr_find (&jr_tab, port);
  if (r != NULL)
    jr_set_modes (r, modes);
  jr_leave (crit);
}

void
__joist_recover_dir (int which, io_t port, int dirfd, const char *name)
{
  struct jr_ident id;
  int why;
  uint32_t rootgen = 0;
  char *path;
  jr_start ();
  jr_stat (port, &id);
  if (which == INIT_PORT_CRDIR)
    {
      /* A new root is "/" to everything opened under it.  */
      path = malloc (2);
      if (path != NULL)
	memcpy (path, "/", 2);
    }
  else
    path = jr_path_of (dirfd, dirfd >= 0 ? jr_fd_port (dirfd)
					  : MACH_PORT_NULL,
		       name, &why, &rootgen);
  void *crit = jr_enter ();
  char *old;
  if (which == INIT_PORT_CRDIR)
    old = jr_set_root (&jr_tab, &jr_root, port, path, &id);
  else
    old = jr_set_dir (&jr_cwd, port, path, why, &id, rootgen, 0);
  jr_leave (crit);
  free (old);
}

error_t
__joist_recover (struct jr_record *record, error_t err)
{
  /* MIG_SERVER_DIED: the Call was made and the server went before it
     answered (Joist's E_PEER): the reply is lost.  Otherwise the request
     was never sent.  The call's id: joist-mig.c's, the last of this
     thread's that found its server gone.  */
  int lost = err == (error_t) EMIG_SERVER_DIED;
  uint32_t id = lost ? __joist_thread_self ()->gone_id : 0;
  struct jr_verdict v = jr_verdict (record, (int) err, lost, id,
				    jr_tab.rootgen);
  /* Phase 9: with V.REPLAY, the reconnect (the lock released around its
     RPCs, JR_ATTEMPTS_MAX tries, a signal ends it) and the call again.
     Until then the error, and no SIGLOST: the application sees a POSIX
     error (client-recovery 6).  */
  return (error_t) v.err;
}

error_t
__joist_recover_fd (int fd, error_t err)
{
  io_t port = jr_fd_port (fd);
  void *crit = jr_enter ();
  err = __joist_recover (port != MACH_PORT_NULL
			 ? jr_find (&jr_tab, port) : NULL, err);
  jr_leave (crit);
  return err;
}

error_t
__joist_recover_port (int which, error_t err)
{
  if (which != INIT_PORT_CWDIR && which != INIT_PORT_CRDIR)
    return err;			/* not a file's server: as it was */
  void *crit = jr_enter ();
  err = __joist_recover (which == INIT_PORT_CWDIR ? &jr_cwd : &jr_root, err);
  jr_leave (crit);
  return err;
}

int
__joist_recover_get (int fd, struct joist_recover_info *info)
{
  jr_start ();
  io_t port = fd >= 0 ? jr_fd_port (fd) : MACH_PORT_NULL;
  int ret = -1;
  void *crit = jr_enter ();
  const struct jr_record *r
    = fd == JR_FD_CWD ? &jr_cwd : fd == JR_FD_ROOT ? &jr_root
      : port != MACH_PORT_NULL ? jr_find (&jr_tab, port) : NULL;
  if (r != NULL && r->port != 0)
    {
      info->port = r->port;
      info->refs = r->refs;
      info->class = r->class;
      info->why = r->why;
      info->state = r->state;
      info->described = r->described;
      info->has_ident = r->has_ident;
      info->flags = r->flags;
      info->modes = r->modes;
      info->offset = r->offset;
      info->ino = r->ino;
      info->gen = r->gen;
      info->gone_err = r->gone_err;
      info->auth_known = (int) r->auth.known;
      info->path[0] = '\0';
      if (r->path != NULL)
	{
	  size_t n = strlen (r->path);
	  if (n >= sizeof info->path)
	    n = sizeof info->path - 1;
	  memcpy (info->path, r->path, n);
	  info->path[n] = '\0';
	}
      ret = 0;
    }
  jr_leave (crit);
  return ret;
}

/* The start, once: every descriptor the program was given is a
   description inherited across exec: counted, and its identity asked once
   (the design's point 4: unrecoverable until Phase 8's exec server carries
   the records).  The root is "/" by definition; the current directory's
   path is known only if it is the root (the same port, or the same
   object by io_stat).

   Not at _hurd_fd_subinit, where the table is made: glibc's start-up
   hooks run before a static program's IFUNCs are resolved, and memset and
   the stubs' memcpy are IFUNCs.  A constructor of libc's own priority
   instead, before the program's; and open and chdir start it if one of
   the program's constructors came first.  Until then a descriptor made or
   closed has no record to count, and the start counts what is there.  */
static void
jr_start (void)
{
  if (__atomic_exchange_n (&jr_started, 1, __ATOMIC_ACQ_REL))
    return;

  /* The table: room for what was inherited twice over.  */
  void *crit = _hurd_critical_section_lock ();
  __mutex_lock (&_hurd_dtable_lock);
  uint32_t n = (uint32_t) _hurd_dtablesize;
  __mutex_unlock (&_hurd_dtable_lock);
  _hurd_critical_section_unlock (crit);
  uint32_t want = JR_SLOTS_MIN;
  while (want < JR_SLOTS_MAX && want / 4 < n)
    want *= 2;
  struct jr_record *slots = malloc ((size_t) want * sizeof *slots);
  /* The ports to ask, once the locks are let go.  */
  io_t *ask = malloc ((size_t) (n + 1) * sizeof *ask);
  uint32_t nask = 0;
  if (slots != NULL)
    {
      crit = _hurd_critical_section_lock ();
      __mutex_lock (&_hurd_dtable_lock);
      __mutex_lock (&jr_lock);
      if (jr_tab.cap == 0)
	{
	  jr_table_init (&jr_tab, slots, want);
	  slots = NULL;
	}
      for (int i = 0; i < _hurd_dtablesize && (uint32_t) i < n; i++)
	{
	  struct hurd_fd *d = _hurd_dtable[i];
	  if (d == NULL)
	    continue;
	  __spin_lock (&d->port.lock);
	  io_t port = d->port.port;
	  __spin_unlock (&d->port.lock);
	  if (port == MACH_PORT_NULL)
	    continue;
	  struct jr_record *r = jr_ref (&jr_tab, port, 0, JR_WHY_INHERITED);
	  if (r != NULL && r->refs == 1 && ask != NULL)
	    ask[nask++] = port;
	}
      __mutex_unlock (&jr_lock);
      __mutex_unlock (&_hurd_dtable_lock);
      _hurd_critical_section_unlock (crit);
    }
  free (slots);
  for (uint32_t i = 0; i < nask; i++)
    {
      struct jr_ident id;
      jr_stat (ask[i], &id);
      crit = jr_enter ();
      struct jr_record *r = jr_find (&jr_tab, ask[i]);
      if (r != NULL && !r->described)
	jr_describe (r, NULL, JR_WHY_INHERITED, 0, &id, 0, 1);
      jr_leave (crit);
    }
  free (ask);

  /* The two directories: ports of the task.  */
  struct jr_ident rid, cid;
  io_t root = MACH_PORT_NULL, cwd = MACH_PORT_NULL;
  (void) __USEPORT (CRDIR, (root = port, jr_stat (port, &rid), 0));
  (void) __USEPORT (CWDIR, (cwd = port, jr_stat (port, &cid), 0));
  char *rpath = NULL, *cpath = NULL;
  if (root != MACH_PORT_NULL)
    {
      rpath = malloc (2);
      if (rpath != NULL)
	memcpy (rpath, "/", 2);
    }
  /* The current directory is the root by the same port, or by another
     port of the same object.  */
  if (cwd != MACH_PORT_NULL && root != MACH_PORT_NULL
      && (cwd == root || jr_same_object (&cid, &rid)))
    {
      cpath = malloc (2);
      if (cpath != NULL)
	memcpy (cpath, "/", 2);
    }
  crit = jr_enter ();
  if (root != MACH_PORT_NULL && jr_root.port == 0)
    {
      (void) jr_set_dir (&jr_root, root, rpath, JR_WHY_NO_MEMORY, &rid, 0, 1);
      rpath = NULL;
    }
  if (cwd != MACH_PORT_NULL && jr_cwd.port == 0)
    {
      (void) jr_set_dir (&jr_cwd, cwd, cpath, JR_WHY_INHERITED, &cid, 0, 1);
      cpath = NULL;
    }
  jr_leave (crit);
  free (rpath);
  free (cpath);
}

/* (100: the last of the priorities that are the implementation's, so
   before every constructor of the program's.)  */
static void __attribute__ ((constructor (100)))
jr_ctor (void)
{
  jr_start ();
}

#endif /* _LIBC */
