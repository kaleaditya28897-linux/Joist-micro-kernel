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

/* What a client must keep to find a file again when its server has been
   restarted (docs/client-recovery.md, accepted 2026-10-01; the design of
   docs/phase7-plan.md, step 8).  One module owns the records, the
   classification of the RPCs (rpc-class.def) and the entry point; nothing
   restarts before Phase 9, and until then the entry point returns the
   POSIX error of the record's class.

   A record per file description.  Within a process a description is one
   port name (one name per port: Phase 7 step 4, part 2; dup takes another
   reference on the same name), so the table is keyed by the name and a
   record counts the descriptors that hold it.

   The first part of joist-recover.c (the table, the paths, the classes,
   the entry point's verdict) uses nothing of glibc's and is tested on the
   host (glibc/test/test_recover.c); the second part, in libc alone, is
   its lock, its RPC (one io_stat an open) and the places glibc calls.

   The locks: the module's own is the innermost of glibc's, taken inside a
   critical section; nothing is taken, allocated or called while it is
   held, and no RPC is made.  It may be taken with the descriptor table's
   lock or a descriptor's held (dup2, close).  fork holds it while the
   child is made.  */

#ifndef _JOIST_RECOVER_H
#define _JOIST_RECOVER_H 1

#include <stddef.h>
#include <stdint.h>

/* The longest path a record keeps, its end included.  The Hurd has no
   PATH_MAX; this is POSIX's usual one.  A description whose path from the
   root would be longer is unrecoverable (JR_WHY_PATH_LONG); its open
   succeeds.  */
#ifndef JR_PATH_MAX
# define JR_PATH_MAX 4096
#endif

/* A reconnect tries at most this many times (Phase 9; client-recovery 6:
   bounded).  The skeleton tries none.  */
#define JR_ATTEMPTS_MAX 3

/* No file pointer reported yet, or an object that has none (io.defs'
   NEW_OFFSET of -1).  */
#define JR_NO_OFFSET ((int64_t) -1)

/* The class of a description (client-recovery 3 and 6).  */
enum jr_class
{
  JR_RECOVERABLE = 1,		/* found again by its path, identity checked */
  JR_BEST_EFFORT,		/* its server's state is gone with the server */
  JR_UNRECOVERABLE
};

/* Why a description has its class: what the application's error says, and
   what a later phase must lift.  */
enum jr_why
{
  JR_WHY_FILE = 1,		/* a regular file or a directory, its path
				   and identity known: recoverable */
  JR_WHY_PIPE,			/* a pipe or a local socket: best effort */
  JR_WHY_NET,			/* a network socket: ECONNRESET */
  JR_WHY_UNLINKED,		/* no name: O_TMPFILE, tmpfile, no link left */
  JR_WHY_INHERITED,		/* inherited across exec (until Phase 8) */
  JR_WHY_NO_PATH,		/* made without a path (not by open) */
  JR_WHY_DIR_UNKNOWN,		/* opened under a directory whose own path
				   is not known */
  JR_WHY_PATH_LONG,		/* its path is longer than JR_PATH_MAX */
  JR_WHY_NO_MEMORY,		/* no memory for its path */
  JR_WHY_NO_IDENT,		/* io_stat gave no st_ino and st_gen */
  JR_WHY_KIND,			/* a kind of object no class is decided for
				   (a device) */
  JR_WHY_ROOT,			/* a root directory set by chroot: its path
				   under the root before is no key */
  JR_WHY_OTHER_ROOT,		/* opened under a root the process has left */
  JR_WHY_STALE,			/* found again, but another object: ESTALE */
  JR_WHY_NO_RECORD		/* no room in the table: no record at all */
};

/* A record's state: the start of the reconnect's state machine.  Phase 9
   adds its states between GONE and LIVE.  */
enum jr_state
{
  JR_LIVE = 0,
  JR_GONE			/* an RPC found the server gone */
};

/* The class of an RPC (docs/rpc-idempotency.md; rpc-class.def).  */
enum jr_rpc_class
{
  JR_RPC_IDEMPOTENT = 1,
  JR_RPC_CONDITIONAL,
  JR_RPC_NON_IDEMPOTENT,
  JR_RPC_NA			/* not restartable: replay is not the way */
};

/* A conditional RPC's condition.  */
enum jr_rpc_cond
{
  JR_COND_NONE = 0,
  JR_COND_OFFSET_RESTORED,	/* io_read: once the file pointer is restored
				   (an explicit offset: always) */
  JR_COND_NOT_APPEND,		/* io_write: the same, and never with
				   O_APPEND */
  JR_COND_ARGS			/* by its arguments (io_seek: SEEK_SET;
				   dir_lookup: no O_CREAT, no O_TRUNC;
				   dir_readdir: the index order kept), which
				   the entry point is not told: not replayed
				   until Phase 9 passes them */
};

/* The identity a description was opened under (client-recovery 2), so
   that a reconnect authenticates as that principal.  Empty until Phase 8
   brings auth; here so that nothing moves then.  */
struct jr_auth
{
  uint32_t known;		/* 0: not recorded */
  uint32_t handle;		/* the auth port it was opened under */
};

struct jr_record
{
  uint32_t port;		/* the key: the description's port name;
				   0: the slot is free */
  uint32_t refs;		/* the descriptors that hold it */
  uint8_t class;		/* enum jr_class */
  uint8_t why;			/* enum jr_why */
  uint8_t state;		/* enum jr_state */
  uint8_t described;		/* 1: its opener has said what it is */
  uint8_t has_ident;		/* 1: INO and GEN are the file's */
  uint8_t attempts;		/* reconnects tried: at most JR_ATTEMPTS_MAX */
  int flags;			/* the open's flags */
  int modes;			/* the open modes last set (fcntl F_SETFL:
				   io_set_all_openmodes and its kin) */
  int64_t offset;		/* the file pointer the server last reported
				   (io_read, io_write, io_seek), else
				   JR_NO_OFFSET */
  uint64_t ino;			/* st_ino and st_gen at the open (3.1) */
  uint64_t gen;
  uint32_t rootgen;		/* which root the path is from */
  int gone_err;			/* the error of the RPC that found it gone */
  struct jr_auth auth;
  char *path;			/* from the process's root, or NULL; its
				   memory is the caller's (jr_unref and
				   jr_describe give back what to free) */
};

struct jr_table
{
  struct jr_record *slot;	/* CAP of them, a hash of the port names */
  uint32_t cap;
  uint32_t used;
  uint32_t rootgen;		/* raised when the process changes its root */
};

/* What the entry point decides (client-recovery 5 and 6).  */
struct jr_verdict
{
  int err;			/* the POSIX error for the caller */
  int replay;			/* 1: Phase 9 may reconnect and send the call
				   again; 0: it must fail as now */
};

/* The one io_stat an open makes for st_ino and st_gen (the design's item
   2).  Measured (Phase 7 step 8): 1.5 us of an open and close of 4.6, a
   third, past the design's line of 10 percent: the question is the
   owner's again before Phase 8.  With 0 an open asks nothing, and its
   record, having no identity to be validated by, is classed unrecoverable
   (JR_WHY_NO_IDENT, client-recovery 3.1); a descriptor inherited across
   exec and the two directories are still asked, once.  */
#ifndef JOIST_RECOVER_STAT_AT_OPEN
# define JOIST_RECOVER_STAT_AT_OPEN 1
#endif

/* What an open knows of its object: io_stat's answer.  */
struct jr_ident
{
  int have;			/* 0: io_stat failed */
  uint64_t ino, gen;
  uint32_t mode;		/* st_mode */
  uint64_t nlink;
  uint64_t fsid;		/* st_fsid: which filesystem INO and GEN are of */
};

/* ---- the part tested on the host ---- */

extern void jr_table_init (struct jr_table *t, struct jr_record *slots,
			   uint32_t cap);
/* T into SLOTS (CAP of them, more than T has): its records hashed again.
   Returns the old slots, the caller's to free; NULL (nothing done) if CAP
   is not larger.  */
extern struct jr_record *jr_table_grow (struct jr_table *t,
					struct jr_record *slots,
					uint32_t cap);
extern struct jr_record *jr_find (struct jr_table *t, uint32_t port);
/* One more descriptor holds PORT's description: its record's count
   raised, or a new record made (not described: unrecoverable, WHY, which
   is JR_WHY_NO_PATH or JR_WHY_INHERITED).  NULL: no room.  */
extern struct jr_record *jr_ref (struct jr_table *t, uint32_t port,
				 int flags, int why);
/* One descriptor fewer.  At the last the record goes: returns its path
   for the caller to free (or NULL).  */
extern char *jr_unref (struct jr_table *t, uint32_t port);
/* DIR's path and NAME as one path from the root, into OUT (MAX bytes):
   its length, or -1 if it does not fit.  NAME that begins with a slash is
   the path (DIR is the root).  Nothing is resolved: "." and ".." and
   links stay, and a second look-up of the same text from the same root
   walks the same way.  */
extern int jr_path_join (char *out, size_t max, const char *dir,
			 const char *name);
/* The path of NAME looked up under a directory, from the root, into OUT
   (MAX bytes): its length, or -1 with *WHY the reason there is none.  The
   directory: ROOT's record if NAME begins with a slash, else CWD's if
   AT_CWD (open, and openat with AT_FDCWD), else the record of DIRPORT in
   T (openat).  A directory with no path, or with one from a root the
   process has left, gives none (JR_WHY_DIR_UNKNOWN); one that would pass
   MAX gives none (JR_WHY_PATH_LONG).  */
extern int jr_path_from (struct jr_table *t, const struct jr_record *root,
			 const struct jr_record *cwd, int at_cwd,
			 uint32_t dirport, const char *name, char *out,
			 size_t max, int *why);
/* The opener says what R is: its class from ID, FLAGS and PATH (its
   memory now the record's; NULL with WHY_NOT, the reason it has none).
   INHERITED: it came through exec, whatever else is known.  */
extern void jr_describe (struct jr_record *r, char *path, int why_not,
			 int flags, const struct jr_ident *id,
			 uint32_t rootgen, int inherited);
/* The current or the root directory's record REC (they are ports of the
   task, not descriptors: a record each, outside the table) is now PORT's,
   described as jr_describe does.  Returns the path it had, the caller's
   to free.  */
extern char *jr_set_dir (struct jr_record *rec, uint32_t port, char *path,
			 int why_not, const struct jr_ident *id,
			 uint32_t rootgen, int inherited);
/* chroot: ROOT's record is now PORT's, with PATH ("/": a root is "/" to
   everything opened under it; NULL without memory).  T's root is another
   from now on: every path made before stops being a key, and the new
   root itself is unrecoverable (JR_WHY_ROOT).  Returns the old path.  */
extern char *jr_set_root (struct jr_table *t, struct jr_record *root,
			  uint32_t port, char *path,
			  const struct jr_ident *id);
/* A reply said where the file pointer is (io_read's and io_write's
   NEW_OFFSET, io_seek's NEWP); below 0: the object has none.  */
/* Are A and B one object: both known, and the same st_fsid, st_ino and
   st_gen?  (At the start: a current directory that is the root directory
   by another port has the root's path.)  */
extern int jr_same_object (const struct jr_ident *a,
			   const struct jr_ident *b);
extern void jr_set_offset (struct jr_record *r, int64_t offset);
extern void jr_set_modes (struct jr_record *r, int modes);
/* The flags a second open of R's path uses: the first one's without
   those that create, truncate or refuse an existing file.  */
extern int jr_reopen_flags (const struct jr_record *r);
/* Identity validation (3.1): the object found again at R's path has INO
   and GEN.  0 if it is R's object; else R is stale (ESTALE) and stays
   so.  */
extern int jr_validate (struct jr_record *r, uint64_t ino, uint64_t gen);
/* The class of the RPC with message id ID, its condition in *COND:
   rpc-class.def's.  An id not in the table: non-idempotent (never
   replayed).  */
extern int jr_rpc_class (uint32_t id, int *cond);
extern const char *jr_rpc_name (uint32_t id);
/* The verdict for an RPC on R (NULL: a description with no record) that
   found its server gone.  LOST: the request was sent and its reply lost
   (the server died holding it), so what it did is not known; else it was
   never sent.  ID: the RPC's message id (0: not known).  ROOTGEN: the
   table's.  R is marked gone.  */
extern struct jr_verdict jr_verdict (struct jr_record *r, int err, int lost,
				     uint32_t id, uint32_t rootgen);
/* The POSIX error of a class and its reason.  */
extern int jr_class_error (int class, int why);

/* ---- libc's part ---- */

/* The descriptor numbers that name the two directory ports to
   __joist_recover_get, and to the entry point's record.  */
#define JR_FD_CWD (-100000)
#define JR_FD_ROOT (-100001)

/* A record as a program may read it (the tests; a debugger).  */
struct joist_recover_info
{
  uint32_t port, refs;
  int class, why, state, described, has_ident;
  int flags, modes;
  int64_t offset;
  uint64_t ino, gen;
  int gone_err;
  int auth_known;
  char path[JR_PATH_MAX];	/* "" if none */
};

/* FD's record into *INFO: 0, or -1 if FD has none (errno unchanged).  */
extern int __joist_recover_get (int fd, struct joist_recover_info *info);

#if defined _LIBC && !defined _ISOMAC
# include <hurd.h>
# include <hurd/fd.h>

/* The entry point (the design's point 5): an RPC on RECORD's description
   found its server gone with ERR (MACH_SEND_INVALID_DEST: not sent;
   MIG_SERVER_DIED: sent, the reply lost).  Returns the error for the
   caller: until Phase 9 the POSIX error of the record's class, EIO for a
   lost reply of a call that is not idempotent, and never a signal.
   Phase 9 replaces its body: the reconnect starts here.  It is bounded
   (JR_ATTEMPTS_MAX), can be interrupted, and holds no lock across an
   RPC: the skeleton makes none.  Called with the module's lock held
   (__joist_recover_fd and __joist_recover_port, the two places glibc
   reaches it from, take it).  */
extern error_t __joist_recover (struct jr_record *record, error_t err)
  attribute_hidden;

/* fork (_Fork.c): the module's lock held while the child is made, in
   the parent and in the child, so that the child's copy of the table is
   whole: its records are a copy, and each process keeps its own "last
   reported" offset from then on (the design's point 4).  */
extern void __joist_recover_fork_lock (void) attribute_hidden;
extern void __joist_recover_fork_unlock (void) attribute_hidden;

/* The four places glibc calls the module from, and no more:
   1. where a description is made;  */
/* open and openat: PORT is the file looked up under DIRFD (AT_FDCWD: the
   current directory) by NAME with OFLAG.  Makes it a descriptor
   (_hurd_intern_fd, which consumes PORT) and describes its record: one
   io_stat.  Returns the descriptor or -1, as _hurd_intern_fd.  */
extern int __joist_recover_open (io_t port, int dirfd, const char *name,
				 int oflag) attribute_hidden;
/* Another descriptor holds PORT (_hurd_intern_fd, dup, fcntl's
   F_DUPFD).  */
extern void __joist_recover_ref (io_t port, int flags) attribute_hidden;
/* The current (INIT_PORT_CWDIR) or the root directory is now PORT, looked
   up under DIRFD by NAME (chdir, chroot, fchdir).  */
extern void __joist_recover_dir (int which, io_t port, int dirfd,
				 const char *name) attribute_hidden;
/* 2. where one goes: a descriptor lets go of PORT.  */
extern void __joist_recover_unref (io_t port) attribute_hidden;
/* 3. where the offset changes: a reply said PORT's file pointer.  */
extern void __joist_recover_offset (io_t port, loff_t offset)
  attribute_hidden;
/* (and the open modes, which fcntl's F_SETFL sets: the record's other
   field that changes after the open)  */
extern void __joist_recover_modes (io_t port, int modes) attribute_hidden;
/* 4. where an RPC finds its server gone: _hurd_fd_error's and
   _hurd_ports_use's hooks (glibc-patches/0014).  Not hidden: hurd/fd.h
   declares the first for all of libc.  */
extern error_t __joist_recover_fd (int fd, error_t err);
extern error_t __joist_recover_port (int which, error_t err);
#endif

#endif /* joist-recover.h */
