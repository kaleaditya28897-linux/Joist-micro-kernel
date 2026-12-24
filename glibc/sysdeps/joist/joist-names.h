/* Mach port names on Joist's capability slots (Phase 5 step 7, items 2
   and 3 of the design; Joist decision 0005).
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

/* A Mach port name is a slot of the task's capability space.  The table
   here says what each name is, and counts its user references, which the
   kernel doesn't (Mach's urefs: a send right's capability goes when they
   reach 0).

   - A **send right**: its slot holds a capability with SEND (and GRANT).
   - A **port set**: its slot holds an endpoint, every right (0005: a set
     is one endpoint, and its ports are badges on it).
   - A **receive right** is made lazily (0005: membership is fixed before
     any send right exists).  Its badge is its protected payload if one is
     set, otherwise a counter's next value, fixed by its first send right.
     A port in a set is that badge on the set's endpoint; a port in none
     gets an endpoint of its own, in a name of the table's (HIDDEN).  Its
     slot holds a send capability with that badge only while the name has
     send references: the receiver's own copy would otherwise count as a
     sender, and no-senders would never fire.  Once it has a badge, its
     set and payload no longer change (KERN_INVALID_RIGHT, as 0005 says).
   - A **dead name** holds nothing.
   - A **reply name** (mach_reply_port) holds nothing either: it stands for
     the reply capability every call has of its own (the design's item 4).
     It reads as a receive right, and goes as one (mod_refs of RECEIVE by
     -1, or destroy); nothing else may be done with it.

   **One name per port** (Phase 7 step 4, part 2).  A port on Joist is a
   badge on an endpoint (0005), so a port's key is (the endpoint's
   identity, the badge): the kernel's cap_read gives both (0033: an
   endpoint's identity is the same for every capability to it, and never
   another endpoint's while the object lasts).  The table keeps a name's
   key in its entry and an index from key to name, and a right that
   arrives (__jn_arrived) takes the name the task already has for its
   port: a send right's (one more user reference, the landed slot
   deleted), a receive right's (it gains a send reference; the capability
   goes into its slot if it had none), or a fixed name's (no references
   counted).  It gets a new name, as before, when the task has none for
   the port, when the capability is no endpoint (identity 0: a task,
   thread, frame or region), or when the name's references are at their
   maximum, or carries more than SEND and GRANT (a receive right's
   endpoint, say: never deleted for a merge).

   **Only a capability with SEND and GRANT has a key.**  One without
   GRANT (what a send-once disposition gives: the holder may use it, not
   pass it on) always gets a name of its own: never merged with another
   name, never in the index, its references and its end its own, even
   when the task has a send right, a fixed name or the receive right of
   the same port.  Mach never merges a send-once right with a send right
   either.  The same holds for a fixed name read at start-up: without
   GRANT, no key.  So every name that shares is alike, and a right that
   arrives never changes the capability a name's slot already holds: the
   landed slot is deleted, the kept one left alone.  It must be: a thread
   calls through a name's slot without the table's lock (joist-mig.c), so
   a slot emptied and filled again under a live name would fail a call
   made in between (MACH_SEND_INVALID_DEST for a port that is there).  A
   slot is deleted only when its name stops being a send right (the last
   reference gone, destroy, the receive right's end), and filled only
   when it is empty and the name has no send right: a new name, or a
   receive right gaining its first send reference.

   A key enters the index when a name becomes a send right with one, when
   a receive right gets its badge, and for each fixed name at start-up
   (read once); it leaves when the name stops being one.  A second name
   with a key already in the index (references at their maximum; two
   fixed names given one port at start-up; item 7 below) is a *spare*: it
   works as any name, and becomes the key's name if the first one goes
   (found by a scan of the table, made only when the name going is marked
   as having had one: rare, so a name's end costs no scan otherwise).

   Where Joist differs from Mach, by construction:
   - destroying a receive right in a set doesn't revoke the badged rights
     other tasks hold: their messages still reach the set, with a badge its
     server no longer knows;
   - a send right whose port dies stays a send right: its calls fail;
   - a badge used again on one endpoint is the same key: a right to a port
     destroyed and a right to a new port given the old one's badge
     (libports' payload, a pointer, may be reused) share a name (the new
     port's receive right takes it, the old right's name staying a
     spare).  The kernel delivers both to the same place, so a task can't
     tell them apart with or without one name per port;
   - a send right that arrives when its name's references are at their
     maximum gets a name of its own, a spare (Mach counts it as an
     overflow on the one name);
   - a send right given without GRANT has a name of its own each time it
     arrives, as a send-once right has (above).  glibc's own dispositions
     never give one (a send right travels with SEND and GRANT, a
     send-once right with SEND alone: joist-mig.c's mask_of), but a task
     that is not glibc's may; on Mach a plain send right always takes the
     port's one name.  Such a name reads as a send right
     (mach_port_type), a send-once right's too.
   Until Phase 7 step 4, part 2, this list began with "two send rights to
   one port that arrive separately get two names": the kernel couldn't say
   whether two capabilities name one object.  0033's identity can, and
   glibc's getcwd, hurdmsg.c's AUTHCHECK and libports' ports_lookup_port
   for its own port given as an argument all compare ports by name.

   The kernel's calls are the environment's (below); every check is made
   before any of them, and the table changes only after they succeed, so
   a refused call changes nothing.  Bounded: one table, a slot per name;
   finding a free name scans it once; the index is open addressing at
   twice the names' count, so a look-up probes a few entries.  */

#ifndef _JOIST_NAMES_H
#define _JOIST_NAMES_H 1

#include <stdint.h>

/* The table's size: the space's (Joist: 64 leaves of 128 slots).  */
#ifndef JN_LEAF
# define JN_LEAF 128u
#endif
#ifndef JN_LEAVES
# define JN_LEAVES 64u
#endif
#define JN_NAMES (JN_LEAF * JN_LEAVES)

/* What the table needs from its environment: the kernel's calls on the
   caller's own space (sysdeps/joist; the model in the host tests).  0, or
   the kernel's error (its E_NOMEM is JN_KERN_NOMEM).  */
#define JN_KERN_NOMEM 5
extern int __joist_names_endpoint (uint32_t dst);
extern int __joist_names_mint (uint32_t src, uint32_t dst, uint64_t badge);
extern int __joist_names_derive (uint32_t src, uint32_t dst);
extern int __joist_names_delete (uint32_t slot);
extern int __joist_names_grow (uint32_t leaf);
/* A leaf grown for a call that then failed, given back (it is empty).  */
extern int __joist_names_shrink (uint32_t leaf);
/* The capability in SLOT (the kernel's cap_read): its type, its rights,
   its badge and its object's identity (0033 for endpoints, 0035 for every
   other type; 0 for a frame, whose size cap_read gives there).  The
   table keys endpoints only; a task's identity tells its own task
   capability when one arrives (__jn_arrived).  */
extern int __joist_names_read (uint32_t slot, uint32_t *type,
			       uint32_t *rights, uint64_t *badge,
			       uint64_t *ident);
#define JN_CAP_ENDPOINT 1u		/* cap_read's type: an endpoint */
#define JN_CAP_TASK 3u			/* a task */
#define JN_CAP_FRAME 7u			/* a frame */
/* The name start-up gives the task's own task capability (Joist's slot 1,
   mach_task_self ()).  */
#define JN_TASK_NAME 1u
#define JN_CAP_SEND 0x1u		/* its rights */
#define JN_CAP_GRANT 0x8u
#define JN_CAP_RIGHTS 0xfu

enum jn_kind
{
  JN_FREE,
  JN_FIXED,			/* given at start-up: no references counted */
  JN_SEND,
  JN_RECEIVE,
  JN_PORTSET,
  JN_DEAD,
  JN_HIDDEN,			/* a receive right's own endpoint */
  JN_LANDING,			/* where a capability may arrive */
  JN_REPLY			/* stands for a call's reply capability */
};

struct jn_entry
{
  uint8_t kind;
  uint8_t minted : 1;		/* a receive right: its badge is fixed */
  uint8_t spared : 1;		/* the index's name for a key another name
				   has too (a spare): set when one came */
  uint16_t refs;		/* send (or dead-name) references */
  uint32_t set;			/* a receive right: its set's name, or 0 */
  uint32_t ep;			/* a receive right: its own endpoint's, or 0 */
  uint32_t mscount;		/* a receive right: Mach's make-send count */
  uint64_t badge;		/* a receive right: payload, then its badge;
				   a send right: its capability's */
  uint64_t ident;		/* the port's endpoint's identity (0033): a
				   send or fixed name's whose capability
				   has SEND and GRANT, a receive right's
				   once it has its badge, a port set's or
				   HIDDEN endpoint's own; 0, no key */
};

/* The index: names by key, open addressing (linear probing), twice the
   names' count, 0 an empty entry.  */
#define JN_INDEX (2u * JN_NAMES)

struct jn_table
{
  struct jn_entry e[JN_NAMES];
  uint32_t index[JN_INDEX];
  uint64_t leaves;		/* bit i: leaf i is in the space */
  uint64_t next_badge;		/* for receive rights with no payload */
  uint32_t hint;		/* where the search for a free name starts */
  uint32_t fixed;		/* names below this are JN_FIXED */
  uint32_t keys;		/* the index's entries */
  uint32_t spares;		/* names with a key the index gives another */
};

/* Results: Mach's (mach/kern_return.h), so the wrappers pass them on.  */
#define JN_OK			0
#define JN_INVALID_VALUE	18	/* KERN_INVALID_VALUE */
#define JN_INVALID_NAME		15	/* KERN_INVALID_NAME */
#define JN_INVALID_RIGHT	17	/* KERN_INVALID_RIGHT */
#define JN_NO_SPACE		3	/* KERN_NO_SPACE */
#define JN_NAME_EXISTS		13	/* KERN_NAME_EXISTS */
#define JN_UREFS_OVERFLOW	19	/* KERN_UREFS_OVERFLOW */
#define JN_RESOURCE_SHORTAGE	6	/* KERN_RESOURCE_SHORTAGE */
#define JN_FAILURE		5	/* KERN_FAILURE */
#define JN_RIGHT_EXISTS		21	/* KERN_RIGHT_EXISTS */

/* Rights and dispositions: Mach's numbers.  */
#define JN_RIGHT_SEND		0
#define JN_RIGHT_RECEIVE	1
#define JN_RIGHT_SEND_ONCE	2
#define JN_RIGHT_PORT_SET	3
#define JN_RIGHT_DEAD_NAME	4
#define JN_MOVE_SEND		17
#define JN_MOVE_SEND_ONCE	18
#define JN_COPY_SEND		19
#define JN_MAKE_SEND		20
#define JN_MAKE_SEND_ONCE	21
/* Type bits (MACH_PORT_TYPE_*).  */
#define JN_TYPE_SEND		(1u << 16)
#define JN_TYPE_RECEIVE		(1u << 17)
#define JN_TYPE_PORT_SET	(1u << 19)
#define JN_TYPE_DEAD_NAME	(1u << 20)

#define JN_MAX_REFS 0xffffu

/* T, its names below FIXED given at start-up (each read once, its key
   entered); leaf 0 is in every space.  */
extern void __jn_init (struct jn_table *t, uint32_t fixed);

/* exec (Phase 7 step 7, the design's item 6).  The new program's starter
   filled its slots itself, and the start-up block's arrays (the
   descriptor table, the init ports) name them.  The names below FIXED
   stay as start-up gave them, never deleted; a slot past them is an
   ordinary send right, with as many user references as the arrays name
   it: the starter put each distinct port in one slot and named it once
   for each descriptor or init port that is it, and closing the last of
   them must delete the capability, so that its server sees its last
   sender go (a pipe's end of file).  NAMES[0..N) is one array, called
   once for each, before the task's names are otherwise used.  A name that
   holds nothing, or is past the table, is written 0 (MACH_PORT_NULL: what
   the task then has); MACH_PORT_NULL and MACH_PORT_DEAD are passed over.
   JN_OK; or JN_FAILURE, when a name is already something else in the
   table (the caller used names before this: nothing of that name is
   changed, and it is written 0 too).  */
extern int __jn_inherit (struct jn_table *t, uint32_t *names, uint32_t n);

/* mach_port_allocate: a new receive right, port set or dead name.  */
extern int __jn_allocate (struct jn_table *t, int right, uint32_t *name);
/* mach_reply_port: a reply name.  */
extern int __jn_reply_name (struct jn_table *t, uint32_t *name);
/* mach_port_deallocate: one user reference of a send right or dead
   name.  */
extern int __jn_deallocate (struct jn_table *t, uint32_t name);
/* mach_port_mod_refs.  */
extern int __jn_mod_refs (struct jn_table *t, uint32_t name, int right,
			  int delta);
/* mach_port_destroy: every right the name has.  */
extern int __jn_destroy (struct jn_table *t, uint32_t name);
/* mach_port_get_refs, mach_port_type.  */
extern int __jn_get_refs (const struct jn_table *t, uint32_t name, int right,
			  uint32_t *refs);
extern int __jn_type (const struct jn_table *t, uint32_t name,
		      uint32_t *type);
/* mach_port_insert_right: MAKE_SEND on a receive right's own name, or
   COPY_SEND / MOVE_SEND of the send right POLY to NAME (the port's own
   name, or a new one for a capability with no key; to another name the
   task has none of, a port with a name is JN_RIGHT_EXISTS, as on
   Mach).  */
extern int __jn_insert_right (struct jn_table *t, uint32_t name,
			      uint32_t poly, int disposition);
/* mach_port_move_member (SET 0: out of its set).  */
extern int __jn_move_member (struct jn_table *t, uint32_t member,
			     uint32_t set);
/* mach_port_set_protected_payload (0 clears it).  */
extern int __jn_set_payload (struct jn_table *t, uint32_t name,
			     uint64_t payload);

/* Messages.  A right to send: the slot to name in the message, and
   whether it is a slot made for this message alone (TEMP: delete it after
   the call).  MAKE_SEND on a receive right; COPY_SEND or MOVE_SEND of a
   send right.  */
extern int __jn_send_prepare (struct jn_table *t, uint32_t name,
			      int disposition, uint32_t *slot, int *temp);
/* After the call: SENT if the kernel took the message.  A MOVE_SEND then
   gives up one reference; a TEMP slot is deleted either way.  */
extern void __jn_send_done (struct jn_table *t, uint32_t name,
			    int disposition, uint32_t slot, int temp,
			    int sent);
/* A free name kept for a capability to arrive in.  */
extern int __jn_landing (struct jn_table *t, uint32_t *slot);
/* The kernel put a capability in the landing slot SLOT: one more send
   reference on the name the task has for its port, the landed slot then
   given back (the name's own slot untouched); or SLOT itself a send
   right, one reference: no name for the port yet, or a capability with
   no key (the header's comment: without GRANT, always).  The name the
   message must carry.  */
extern uint32_t __jn_arrived (struct jn_table *t, uint32_t slot);
/* A landing slot nothing arrived in, given back.  */
extern void __jn_unland (struct jn_table *t, uint32_t slot);
/* A name for libc's own use (a thread, its notification, a scheduling
   context): pinned, as the names start-up fixes are, so a caller's
   deallocate or destroy never deletes it; and given back.  */
extern int __jn_pinned (struct jn_table *t, uint32_t *name);
extern void __jn_unpin (struct jn_table *t, uint32_t name);
/* The slot of the endpoint a receive right or port set receives on, or
   0 (a receive right not yet made).  */
extern uint32_t __jn_recv_slot (const struct jn_table *t, uint32_t name);
/* A receive right's badge (0 until its first send right).  */
extern uint64_t __jn_badge (const struct jn_table *t, uint32_t name);
/* The receive right receiving on endpoint slot EP (a port set's or its
   own; __jn_recv_slot's) whose badge is BADGE: its make-send count (send
   rights made from it, as Mach counts them: every MAKE_SEND, made into a
   message or into its own name, not MAKE_SEND_ONCE) in *MSCOUNT, and
   JN_OK; or JN_INVALID_NAME, none.  libports' no-senders reads it when it
   takes a firing (glibc's joist-mig.c), under the same lock.  */
extern int __jn_mscount_by_badge (const struct jn_table *t, uint32_t ep,
				  uint64_t badge, uint32_t *mscount);
/* The name the index gives the port with key (IDENT, BADGE), or 0.  */
extern uint32_t __jn_key_name (const struct jn_table *t, uint64_t ident,
			       uint64_t badge);

/* fork (Phase 7 step 6, the design's item 4).  The parent copies its space
   into the child slot to slot (cap_copy_batch), the table unchanged from
   the clone to the copy's end; the child rewrites its copy of the table
   (__jn_fork_child) before anything else uses it.  Mach's rule (glibc's
   sysdeps/mach/hurd/_Fork.c): a send right and a dead name go to the
   child as they are; a receive right is made again there, under its name,
   and a send right to one of the parent's own ports names the child's
   port of that name; nothing of the parent's threads does.

   The names whose capability the parent copies, a bit each in COPY
   (JN_NAMES bits): a send right to another task's port; a name start-up
   fixed (but the caller's own: _Fork gives the child its own task, thread
   and process port); a receive right whose port set or endpoint is gone,
   as its send capability is (it names nothing).  Never: a receive right's
   own send capability, a port set's or a receive right's endpoint (the
   kernel skips receive rights: the child makes its own), a send right to
   one of the task's own ports (the child makes it from its own port), a
   pinned name (libc's own objects: a thread's notifications, its reply
   object, a context, a region; mm gives the child its regions), a landing
   slot.  The kernel skips, besides, what has no GRANT (a send-once
   right): the child forgets those names (__jn_fork_child).  */
extern void __jn_fork_plan (const struct jn_table *t, uint64_t *copy);
#define JN_FORK_COPY_WORDS (JN_NAMES / 64u)
/* The child's table: T is its parent's as it was at the clone, the space
   holds what the parent copied (__jn_fork_plan's names) and what _Fork
   gave (the fixed names, KEEP).  Each port set and each receive right's
   own endpoint a new endpoint at its name; each receive right with send
   references its send capability again, its badge kept, from its new
   endpoint; each send right to one of the parent's own ports the same,
   from the child's port of that name; a send right whose slot is empty
   (the copy skipped it) forgotten, as a send-once right is on Mach; every
   pinned name forgotten but the NKEEP of KEEP (what _Fork gave the
   child: its thread, its context; mm's regions); every landing slot
   forgotten; the index made again from the names' keys.  Its kernel calls
   are the environment's, on the child's own space (the caller is the
   child's one thread).  JN_OK, or the kernel's refusal (the child can't go
   on: its caller ends it).  */
extern int __jn_fork_child (struct jn_table *t, const uint32_t *keep,
			    uint32_t nkeep);
/* Where it failed: the step, the kernel's code and the name (joist-names.c).  */
extern uint64_t __jn_fork_lost;

#endif
