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

#include "joist-names.h"

#include <stddef.h>

/* Badges for receive rights without a payload: from FIRST_BADGE, above
   any address, so never one a payload (a pointer) could be; a payload in
   their range, [FIRST_BADGE, LAST_BADGE), is refused.  Below bit 63
   (Phase 6 step 7): a pager capability's badge has decision 0033's write
   bit there (mm_proto.h's MM_PAGER_W), which libpager's alias badge needs
   in a payload, and which a port without one must not read as.  */
#define FIRST_BADGE (1ull << 62)
#define LAST_BADGE (1ull << 63)

_Static_assert (sizeof (struct jn_entry) == 32,
		"an entry: 32 bytes (the design's item 3)");
_Static_assert ((JN_INDEX & (JN_INDEX - 1)) == 0,
		"the index's size: a power of two");

/* ---- the index: a port's key, (identity, badge), to its name ----  */

struct jn_key
{
  uint64_t ident;
  uint64_t badge;
};

/* What a port's key is made of: both halves (the identity says which
   endpoint, the badge which port on it).  */
static struct jn_key
key_of (uint64_t ident, uint64_t badge)
{
  struct jn_key k = { ident, badge };
  return k;
}

static struct jn_key
entry_key (const struct jn_entry *e)
{
  return key_of (e->ident, e->badge);
}

static int
key_eq (struct jn_key a, struct jn_key b)
{
  return a.ident == b.ident && a.badge == b.badge;
}

static uint32_t
key_hash (struct jn_key k)
{
  uint64_t h = k.ident * 0x9e3779b97f4a7c15ull
	       ^ k.badge * 0xc2b2ae3d27d4eb4full;
  h ^= h >> 31;
  h *= 0xbf58476d1ce4e5b9ull;
  h ^= h >> 29;
  return (uint32_t) h & (JN_INDEX - 1u);
}

/* Whether E is a name with a key: a send right, fixed name or receive
   right whose identity is known.  (A right without GRANT is given no
   identity here: __jn_arrived's and __jn_init's rule.)  */
static int
keyed (const struct jn_entry *e)
{
  return e->ident != 0
	 && (e->kind == JN_SEND || e->kind == JN_FIXED
	     || e->kind == JN_RECEIVE);
}

/* The index's entry holding K's name, or the empty one where it would
   go.  */
static uint32_t
key_slot (const struct jn_table *t, struct jn_key k)
{
  uint32_t i = key_hash (k);
  while (t->index[i] != 0 && !key_eq (entry_key (&t->e[t->index[i]]), k))
    i = (i + 1u) & (JN_INDEX - 1u);
  return i;
}

uint32_t
__jn_key_name (const struct jn_table *t, uint64_t ident, uint64_t badge)
{
  if (ident == 0)
    return 0;
  return t->index[key_slot (t, key_of (ident, badge))];
}

/* NAME's key entered: its name now, or, if the key has one, NAME a spare
   (OVER: NAME the key's name, the one it had a spare).  */
static void
key_enter (struct jn_table *t, uint32_t name, int over)
{
  uint32_t i = key_slot (t, entry_key (&t->e[name]));
  uint32_t n = t->index[i];
  if (n == 0)
    t->keys++;
  else if (n != name)
    t->spares++;
  if (n == 0 || over)
    t->index[i] = name;
  if (n != 0 && n != name)
    t->e[t->index[i]].spared = 1;	/* the key's name has a spare */
}

/* NAME's key gone with it: out of the index if NAME is its name (the
   entries after it in its run moved up, so that no look-up stops short),
   and a spare with that key, if there is one, its name now.  */
static void
key_leave (struct jn_table *t, uint32_t name)
{
  struct jn_key k = entry_key (&t->e[name]);
  uint32_t i = key_slot (t, k);
  if (t->index[i] != name)
    {
      t->spares--;		/* a spare: the index has another */
      return;
    }
  t->keys--;
  for (uint32_t j = i;;)
    {
      j = (j + 1u) & (JN_INDEX - 1u);
      uint32_t n = t->index[j];
      if (n == 0)
	break;
      uint32_t h = key_hash (entry_key (&t->e[n]));
      /* N stays if its home is cyclically in (I, J].  */
      if (i <= j ? (h <= i || h > j) : (h <= i && h > j))
	{
	  t->index[i] = n;
	  i = j;
	}
    }
  t->index[i] = 0;
  if (!t->e[name].spared)
    return;
  /* The first spare with the key is its name now, marked if there is
     another.  */
  uint32_t first = 0;
  for (uint32_t n = 1; n < JN_NAMES; n++)
    if (n != name && keyed (&t->e[n]) && key_eq (entry_key (&t->e[n]), k))
      {
	if (first != 0)
	  {
	    t->e[first].spared = 1;
	    return;
	  }
	first = n;
	t->spares--;
	key_enter (t, n, 0);
      }
}

void
__jn_init (struct jn_table *t, uint32_t fixed)
{
  if (fixed == 0)
    fixed = 1;			/* name 0 is MACH_PORT_NULL: never a name */
  for (uint32_t i = 0; i < JN_NAMES; i++)
    {
      struct jn_entry *e = &t->e[i];
      e->kind = i < fixed ? JN_FIXED : JN_FREE;
      e->minted = 0;
      e->spared = 0;
      e->refs = 0;
      e->set = e->ep = 0;
      e->mscount = 0;
      e->badge = 0;
      e->ident = 0;
    }
  /* Cleared by hand, never by memset: the first lock comes before a
     static program's IRELATIVE relocations (_hurd_stack_setup's
     first_init deallocates a port), and memset is an IFUNC whose slot is
     0 until then.  The empty asm keeps the compiler from making the loop
     a call to it (clang has no -fno-tree-loop-distribute-patterns:
     glibc's inhibit_loop_to_libcall is empty under it).  */
  for (uint32_t i = 0; i < JN_INDEX; i++)
    {
      t->index[i] = 0;
      __asm__ ("" : : : "memory");
    }
  t->leaves = 1;
  t->next_badge = FIRST_BADGE;
  t->hint = fixed;
  t->fixed = fixed;
  t->keys = 0;
  t->spares = 0;
  /* The fixed names' keys, read once: what start-up gave is never
     changed (a fixed name is never deleted).  */
  for (uint32_t i = 1; i < fixed && i < JN_NAMES; i++)
    {
      uint32_t type, rights;
      uint64_t badge, ident;
      if (__joist_names_read (i, &type, &rights, &badge, &ident) != 0)
	continue;
      struct jn_entry *e = &t->e[i];
      /* As for a right that arrives (__jn_arrived): without GRANT, no
	 key.  */
      if (type == JN_CAP_ENDPOINT && (rights & JN_CAP_SEND)
	  && (rights & JN_CAP_GRANT) && ident != 0)
	{
	  e->badge = badge;
	  e->ident = ident;
	  key_enter (t, i, 0);
	}
    }
}

int
__jn_inherit (struct jn_table *t, uint32_t *names, uint32_t n)
{
  int result = JN_OK;
  for (uint32_t i = 0; i < n; i++)
    {
      uint32_t name = names[i];
      if (name == ~0u || name < t->fixed)
	continue;		/* dead, or a start-up name (null among them) */
      if (name >= JN_NAMES)
	{
	  names[i] = 0;
	  continue;
	}
      struct jn_entry *e = &t->e[name];
      if (e->kind == JN_SEND)
	{
	  /* Named again: one more reference (a descriptor opened twice).  */
	  if (e->refs != JN_MAX_REFS)
	    e->refs++;
	  else
	    names[i] = 0;
	  continue;
	}
      if (e->kind != JN_FREE)
	{
	  result = JN_FAILURE;
	  names[i] = 0;
	  continue;
	}
      uint32_t type = 0, rights = 0;
      uint64_t badge = 0, ident = 0;
      if (__joist_names_read (name, &type, &rights, &badge, &ident) != 0)
	{
	  names[i] = 0;		/* nothing there */
	  continue;
	}
      /* The leaf is in the space: its starter grew it.  */
      t->leaves |= 1ull << (name / JN_LEAF);
      rights &= JN_CAP_RIGHTS;
      /* Its key, by __jn_arrived's rule.  */
      if (rights != (JN_CAP_SEND | JN_CAP_GRANT) || type != JN_CAP_ENDPOINT)
	ident = 0;
      e->kind = JN_SEND;	/* an ordinary right, counted */
      e->refs = 1;
      e->badge = badge;
      e->ident = ident;
      if (ident != 0)
	key_enter (t, name, 0);	/* its name; or a spare (a start-up name's
				   port, or a port given in two slots) */
    }
  return result;
}

static int
kern (int e)
{
  return e == 0 ? JN_OK
	 : e == JN_KERN_NOMEM ? JN_RESOURCE_SHORTAGE : JN_FAILURE;
}

/* The entry of NAME, if NAME is one a caller may use (not a free name, or
   one the table keeps for itself).  */
static struct jn_entry *
lookup (struct jn_table *t, uint32_t name)
{
  if (name == 0 || name >= JN_NAMES)
    return NULL;
  struct jn_entry *e = &t->e[name];
  if (e->kind == JN_FREE || e->kind == JN_HIDDEN || e->kind == JN_LANDING)
    return NULL;
  return e;
}

static const struct jn_entry *
lookup_c (const struct jn_table *t, uint32_t name)
{
  return lookup ((struct jn_table *) t, name);
}

/* A free name, made KIND: in a leaf the space has, or in the first leaf
   it hasn't, grown for it (its index in *GREW, else -1).  */
static int
take_name (struct jn_table *t, int kind, uint32_t *name, int *grew)
{
  *grew = -1;
  for (uint32_t n = 0; n < JN_NAMES; n++)
    {
      uint32_t i = t->hint + n;
      if (i >= JN_NAMES)
	i -= JN_NAMES - t->fixed;
      if (i < t->fixed)
	continue;
      if ((t->leaves >> (i / JN_LEAF) & 1) && t->e[i].kind == JN_FREE)
	{
	  t->e[i].kind = (uint8_t) kind;
	  t->hint = i + 1 < JN_NAMES ? i + 1 : t->fixed;
	  *name = i;
	  return JN_OK;
	}
    }
  for (uint32_t leaf = 1; leaf < JN_LEAVES; leaf++)
    if (!(t->leaves >> leaf & 1))
      {
	int e = kern (__joist_names_grow (leaf));
	if (e != JN_OK)
	  return e == JN_RESOURCE_SHORTAGE ? JN_NO_SPACE : e;
	t->leaves |= 1ull << leaf;
	uint32_t i = leaf * JN_LEAF;
	t->e[i].kind = (uint8_t) kind;
	t->hint = i + 1;
	*name = i;
	*grew = (int) leaf;
	return JN_OK;
      }
  return JN_NO_SPACE;
}

static void
free_name (struct jn_table *t, uint32_t name)
{
  struct jn_entry *e = &t->e[name];
  if (keyed (e))
    key_leave (t, name);	/* every way a name ends comes here */
  e->kind = JN_FREE;
  e->minted = 0;
  e->spared = 0;
  e->refs = 0;
  e->set = e->ep = 0;
  e->mscount = 0;
  e->badge = 0;
  e->ident = 0;
}

/* A name taken for a call that then failed, given back with the leaf
   grown for it (GREW, or -1).  */
static void
untake (struct jn_table *t, uint32_t name, int grew)
{
  free_name (t, name);
  if (grew >= 0)
    {
      (void) __joist_names_shrink ((uint32_t) grew);
      t->leaves &= ~(1ull << grew);
    }
}

/* What a call that fails part way puts back: the table's own state
   besides the names it took (which untake gives back).  */
struct undo
{
  uint32_t hint;
  uint64_t next_badge;
  struct jn_entry e;		/* the receive right fix_badge changed */
  uint32_t hidden;		/* the endpoint it made, or 0 */
  int grew;			/* the leaf grown for it, or -1 */
};

static void
undo_begin (struct jn_table *t, uint32_t name, struct undo *u)
{
  u->hint = t->hint;
  u->next_badge = t->next_badge;
  u->e = t->e[name];
  u->hidden = 0;
  u->grew = -1;
}

static void
undo_all (struct jn_table *t, uint32_t name, const struct undo *u)
{
  if (u->hidden != 0)
    {
      (void) __joist_names_delete (u->hidden);
      untake (t, u->hidden, u->grew);
    }
  t->e[name] = u->e;
  t->hint = u->hint;
  t->next_badge = u->next_badge;
}

/* The identity of the endpoint in SLOT, one the table made (0 if the
   kernel can't say: the ports on it then have no key, as before).  */
static uint64_t
endpoint_ident (uint32_t slot)
{
  uint32_t type, rights;
  uint64_t badge, ident;
  if (__joist_names_read (slot, &type, &rights, &badge, &ident) != 0
      || type != JN_CAP_ENDPOINT)
    return 0;
  return ident;
}

/* A receive right's badge fixed, and the endpoint it is on made (its own,
   if it is in no set); its key is then the endpoint's identity and the
   badge (entered by the caller, once nothing can fail).  */
static int
fix_badge (struct jn_table *t, uint32_t name, struct undo *u)
{
  struct jn_entry *e = &t->e[name];
  if (e->minted)
    return JN_OK;
  if (e->set == 0)
    {
      uint32_t h;
      int g;
      int r = take_name (t, JN_HIDDEN, &h, &g);
      if (r != JN_OK)
	return r;
      r = kern (__joist_names_endpoint (h));
      if (r != JN_OK)
	{
	  untake (t, h, g);
	  return r;
	}
      t->e[h].ident = endpoint_ident (h);
      e->ep = h;
      u->hidden = h;
      u->grew = g;
    }
  if (e->badge == 0)
    e->badge = t->next_badge++;
  e->minted = 1;
  e->ident = t->e[e->set != 0 ? e->set : e->ep].ident;
  return JN_OK;
}

/* A receive right given its badge by a call that has now succeeded (U:
   what it was before): its key entered, the receive right the key's name
   (a spare with that key, item 7's, stays one).  */
static void
badge_fixed (struct jn_table *t, uint32_t name, const struct undo *u)
{
  if (!u->e.minted && keyed (&t->e[name]))
    key_enter (t, name, 1);
}

/* A send capability with a receive right's badge, into DST.  */
static int
mint_into (struct jn_table *t, uint32_t name, uint32_t dst)
{
  struct jn_entry *e = &t->e[name];
  uint32_t src = e->set != 0 ? e->set : e->ep;
  if (src == 0)
    return JN_FAILURE;		/* its set was destroyed */
  return kern (__joist_names_mint (src, dst, e->badge));
}

int
__jn_allocate (struct jn_table *t, int right, uint32_t *name)
{
  uint32_t n, hint = t->hint;
  int r, g;
  switch (right)
    {
    case JN_RIGHT_RECEIVE:
      return take_name (t, JN_RECEIVE, name, &g);
    case JN_RIGHT_PORT_SET:
      r = take_name (t, JN_PORTSET, &n, &g);
      if (r != JN_OK)
	return r;
      r = kern (__joist_names_endpoint (n));
      if (r != JN_OK)
	{
	  untake (t, n, g);
	  t->hint = hint;
	  return r;
	}
      t->e[n].ident = endpoint_ident (n);	/* its ports' keys' half */
      *name = n;
      return JN_OK;
    case JN_RIGHT_DEAD_NAME:
      r = take_name (t, JN_DEAD, &n, &g);
      if (r != JN_OK)
	return r;
      t->e[n].refs = 1;
      *name = n;
      return JN_OK;
    default:
      return JN_INVALID_VALUE;
    }
}

int
__jn_reply_name (struct jn_table *t, uint32_t *name)
{
  int g;
  return take_name (t, JN_REPLY, name, &g);
}

/* A send right's (or receive right's own send right's) references to
   NEW, the capability deleted at 0.  */
static int
set_send_refs (struct jn_table *t, uint32_t name, uint32_t new)
{
  struct jn_entry *e = &t->e[name];
  if (new == 0)
    {
      int r = kern (__joist_names_delete (name));
      if (r != JN_OK)
	return r;
      if (e->kind == JN_SEND)
	free_name (t, name);
      else
	e->refs = 0;
      return JN_OK;
    }
  e->refs = (uint16_t) new;
  return JN_OK;
}

static int
has_send (const struct jn_entry *e)
{
  return e->kind == JN_SEND || (e->kind == JN_RECEIVE && e->refs > 0);
}

int
__jn_deallocate (struct jn_table *t, uint32_t name)
{
  struct jn_entry *e = lookup (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  if (e->kind == JN_FIXED)
    return JN_OK;
  if (has_send (e))
    return set_send_refs (t, name, e->refs - 1u);
  if (e->kind == JN_DEAD)
    {
      if (--e->refs == 0)
	free_name (t, name);
      return JN_OK;
    }
  return JN_INVALID_RIGHT;
}

/* A receive right's end: its own endpoint, its send capability; the
   name a dead name if it had send references, else free.  */
static int
end_receive (struct jn_table *t, uint32_t name)
{
  struct jn_entry *e = &t->e[name];
  if (e->refs > 0)
    {
      int r = kern (__joist_names_delete (name));
      if (r != JN_OK)
	return r;
    }
  if (e->ep != 0)
    {
      (void) __joist_names_delete (e->ep);	/* its senders' calls fail */
      free_name (t, e->ep);
    }
  uint16_t refs = e->refs;
  free_name (t, name);
  if (refs > 0)
    {
      e->kind = JN_DEAD;
      e->refs = refs;
    }
  return JN_OK;
}

static int
end_portset (struct jn_table *t, uint32_t name)
{
  int r = kern (__joist_names_delete (name));
  if (r != JN_OK)
    return r;
  for (uint32_t i = t->fixed; i < JN_NAMES; i++)
    if (t->e[i].kind == JN_RECEIVE && t->e[i].set == name)
      t->e[i].set = 0;		/* a minted one can make no more rights */
  free_name (t, name);
  return JN_OK;
}

int
__jn_mod_refs (struct jn_table *t, uint32_t name, int right, int delta)
{
  struct jn_entry *e = lookup (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  if (e->kind == JN_FIXED)
    return right == JN_RIGHT_SEND || right == JN_RIGHT_SEND_ONCE
	   ? JN_OK : JN_INVALID_RIGHT;
  switch (right)
    {
    case JN_RIGHT_SEND:
    case JN_RIGHT_SEND_ONCE:
    case JN_RIGHT_DEAD_NAME:
      {
	int dead = right == JN_RIGHT_DEAD_NAME;
	if (dead ? e->kind != JN_DEAD : !has_send (e))
	  return delta == 0 && !dead && e->kind == JN_RECEIVE
		 ? JN_OK : JN_INVALID_RIGHT;
	int64_t n = (int64_t) e->refs + delta;
	if (n < 0)
	  return JN_INVALID_VALUE;
	if (n > JN_MAX_REFS)
	  return JN_UREFS_OVERFLOW;
	if (dead)
	  {
	    if (n == 0)
	      free_name (t, name);
	    else
	      e->refs = (uint16_t) n;
	    return JN_OK;
	  }
	return set_send_refs (t, name, (uint32_t) n);
      }
    case JN_RIGHT_RECEIVE:
      if (e->kind != JN_RECEIVE && e->kind != JN_REPLY)
	return JN_INVALID_RIGHT;
      if (delta < -1 || delta > 0)
	return JN_INVALID_VALUE;
      if (delta == 0)
	return JN_OK;
      if (e->kind == JN_REPLY)
	{
	  free_name (t, name);
	  return JN_OK;
	}
      return end_receive (t, name);
    case JN_RIGHT_PORT_SET:
      if (e->kind != JN_PORTSET)
	return JN_INVALID_RIGHT;
      if (delta < -1 || delta > 0)
	return JN_INVALID_VALUE;
      return delta == 0 ? JN_OK : end_portset (t, name);
    default:
      return JN_INVALID_VALUE;
    }
}

int
__jn_destroy (struct jn_table *t, uint32_t name)
{
  struct jn_entry *e = lookup (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  switch (e->kind)
    {
    case JN_FIXED:
      return JN_OK;
    case JN_SEND:
      return set_send_refs (t, name, 0);
    case JN_RECEIVE:
      {
	int r = end_receive (t, name);
	if (r == JN_OK && t->e[name].kind == JN_DEAD)
	  free_name (t, name);
	return r;
      }
    case JN_PORTSET:
      return end_portset (t, name);
    default:			/* JN_DEAD, JN_REPLY */
      free_name (t, name);
      return JN_OK;
    }
}

int
__jn_get_refs (const struct jn_table *t, uint32_t name, int right,
	       uint32_t *refs)
{
  const struct jn_entry *e = lookup_c (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  switch (right)
    {
    case JN_RIGHT_SEND:
      *refs = e->kind == JN_FIXED ? 1u : has_send (e) ? e->refs : 0u;
      return JN_OK;
    case JN_RIGHT_SEND_ONCE:
      *refs = 0;
      return JN_OK;
    case JN_RIGHT_RECEIVE:
      *refs = e->kind == JN_RECEIVE || e->kind == JN_REPLY;
      return JN_OK;
    case JN_RIGHT_PORT_SET:
      *refs = e->kind == JN_PORTSET;
      return JN_OK;
    case JN_RIGHT_DEAD_NAME:
      *refs = e->kind == JN_DEAD ? e->refs : 0u;
      return JN_OK;
    default:
      return JN_INVALID_VALUE;
    }
}

int
__jn_type (const struct jn_table *t, uint32_t name, uint32_t *type)
{
  const struct jn_entry *e = lookup_c (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  uint32_t ty = 0;
  if (e->kind == JN_FIXED || has_send (e))
    ty |= JN_TYPE_SEND;
  if (e->kind == JN_RECEIVE || e->kind == JN_REPLY)
    ty |= JN_TYPE_RECEIVE;
  if (e->kind == JN_PORTSET)
    ty |= JN_TYPE_PORT_SET;
  if (e->kind == JN_DEAD)
    ty |= JN_TYPE_DEAD_NAME;
  *type = ty;
  return JN_OK;
}

/* One more send reference on a receive right's own name, its capability
   minted at the first.  */
static int
make_send (struct jn_table *t, uint32_t name)
{
  struct jn_entry *e = &t->e[name];
  if (e->refs == JN_MAX_REFS)
    return JN_UREFS_OVERFLOW;
  struct undo u;
  undo_begin (t, name, &u);
  int r = fix_badge (t, name, &u);
  if (r == JN_OK && e->refs == 0)
    r = mint_into (t, name, name);
  if (r != JN_OK)
    {
      undo_all (t, name, &u);
      return r;
    }
  e->refs++;
  badge_fixed (t, name, &u);
  return JN_OK;
}

/* NAME, if it is free, made usable: its leaf grown if the space hasn't
   it.  */
static int
claim (struct jn_table *t, uint32_t name, int kind, int *grew)
{
  *grew = -1;
  if (name < t->fixed || name >= JN_NAMES)
    return JN_INVALID_VALUE;
  if (t->e[name].kind != JN_FREE)
    return JN_NAME_EXISTS;
  uint32_t leaf = name / JN_LEAF;
  if (!(t->leaves >> leaf & 1))
    {
      int r = kern (__joist_names_grow (leaf));
      if (r != JN_OK)
	return r == JN_RESOURCE_SHORTAGE ? JN_NO_SPACE : r;
      t->leaves |= 1ull << leaf;
      *grew = (int) leaf;
    }
  t->e[name].kind = (uint8_t) kind;
  return JN_OK;
}

int
__jn_insert_right (struct jn_table *t, uint32_t name, uint32_t poly,
		   int disposition)
{
  if (disposition == JN_MAKE_SEND || disposition == JN_MAKE_SEND_ONCE)
    {
      /* Mach's way of giving a receive right a send right of its own.  */
      struct jn_entry *e = lookup (t, poly);
      if (e == NULL)
	return JN_INVALID_NAME;
      if (e->kind != JN_RECEIVE)
	return JN_INVALID_RIGHT;
      if (name != poly)
	return JN_INVALID_VALUE;	/* one name per port, here as in Mach */
      int r = make_send (t, name);
      if (r == JN_OK && disposition == JN_MAKE_SEND)
	e->mscount++;
      return r;
    }
  if (disposition != JN_COPY_SEND && disposition != JN_MOVE_SEND
      && disposition != JN_MOVE_SEND_ONCE)
    return JN_INVALID_VALUE;
  struct jn_entry *p = lookup (t, poly);
  if (p == NULL)
    return JN_INVALID_NAME;
  if (p->kind != JN_FIXED && !has_send (p))
    return JN_INVALID_RIGHT;
  int move = disposition != JN_COPY_SEND;
  if (name != poly && keyed (p))
    {
      /* The port has a name: NAME must be it (POLY a spare of it).  */
      uint32_t n = __jn_key_name (t, p->ident, p->badge);
      if (n != name)
	return JN_RIGHT_EXISTS;
      struct jn_entry *e = &t->e[n];
      if (e->kind != JN_FIXED)
	{
	  if (e->refs == JN_MAX_REFS)
	    return JN_UREFS_OVERFLOW;
	  if (e->kind == JN_RECEIVE && e->refs == 0)
	    {
	      int r = kern (__joist_names_derive (poly, n));
	      if (r != JN_OK)
		return r;
	    }
	  e->refs++;
	}
      return move ? __jn_deallocate (t, poly) : JN_OK;
    }
  if (name == poly)
    {
      /* A copy into its own name is one more reference; a move, none.  */
      if (move || p->kind == JN_FIXED)
	return JN_OK;
      if (p->refs == JN_MAX_REFS)
	return JN_UREFS_OVERFLOW;
      p->refs++;
      return JN_OK;
    }
  int g;
  int r = claim (t, name, JN_SEND, &g);
  if (r != JN_OK)
    return r;
  r = kern (__joist_names_derive (poly, name));
  if (r != JN_OK)
    {
      untake (t, name, g);
      return r;
    }
  t->e[name].refs = 1;
  return move ? __jn_deallocate (t, poly) : JN_OK;
}

int
__jn_move_member (struct jn_table *t, uint32_t member, uint32_t set)
{
  struct jn_entry *e = lookup (t, member);
  if (e == NULL)
    return JN_INVALID_NAME;
  if (e->kind != JN_RECEIVE)
    return JN_INVALID_RIGHT;
  if (set != 0)
    {
      struct jn_entry *s = lookup (t, set);
      if (s == NULL)
	return JN_INVALID_NAME;
      if (s->kind != JN_PORTSET)
	return JN_INVALID_RIGHT;
    }
  if (e->set == set)
    return JN_OK;
  if (e->minted)
    return JN_INVALID_RIGHT;	/* 0005: nothing moves once it has a badge */
  e->set = set;
  return JN_OK;
}

int
__jn_set_payload (struct jn_table *t, uint32_t name, uint64_t payload)
{
  struct jn_entry *e = lookup (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  if (e->kind != JN_RECEIVE)
    return JN_INVALID_RIGHT;
  if (e->badge == payload)
    return JN_OK;
  if (e->minted || (payload >= FIRST_BADGE && payload < LAST_BADGE))
    return JN_INVALID_RIGHT;
  e->badge = payload;
  return JN_OK;
}

int
__jn_send_prepare (struct jn_table *t, uint32_t name, int disposition,
		   uint32_t *slot, int *temp)
{
  struct jn_entry *e = lookup (t, name);
  if (e == NULL)
    return JN_INVALID_NAME;
  switch (disposition)
    {
    case JN_MAKE_SEND:
    case JN_MAKE_SEND_ONCE:
      {
	if (e->kind != JN_RECEIVE)
	  return JN_INVALID_RIGHT;
	struct undo u;
	undo_begin (t, name, &u);
	int r = fix_badge (t, name, &u);
	uint32_t s = 0;
	int g = -1;
	if (r == JN_OK)
	  r = take_name (t, JN_LANDING, &s, &g);
	if (r == JN_OK)
	  {
	    r = mint_into (t, name, s);
	    if (r != JN_OK)
	      untake (t, s, g);
	  }
	if (r != JN_OK)
	  {
	    undo_all (t, name, &u);
	    return r;
	  }
	if (disposition == JN_MAKE_SEND)
	  e->mscount++;
	badge_fixed (t, name, &u);
	*slot = s;
	*temp = 1;
	return JN_OK;
      }
    case JN_COPY_SEND:
    case JN_MOVE_SEND:
    case JN_MOVE_SEND_ONCE:
      if (e->kind != JN_FIXED && !has_send (e))
	return JN_INVALID_RIGHT;
      *slot = name;
      *temp = 0;
      return JN_OK;
    default:
      return JN_INVALID_VALUE;
    }
}

void
__jn_send_done (struct jn_table *t, uint32_t name, int disposition,
		uint32_t slot, int temp, int sent)
{
  if (temp)
    {
      (void) __joist_names_delete (slot);
      free_name (t, slot);
      return;
    }
  if (sent && (disposition == JN_MOVE_SEND
	       || disposition == JN_MOVE_SEND_ONCE))
    (void) __jn_deallocate (t, name);
}

int
__jn_landing (struct jn_table *t, uint32_t *slot)
{
  int g;
  return take_name (t, JN_LANDING, slot, &g);
}

/* The capability landed in SLOT, one with SEND and GRANT, taken by NAME,
   the name the task has for its port: one more reference, the landed slot
   given back.  The capability NAME's slot holds is never touched: a
   thread may be calling through it (joist-mig.c uses a name's slot
   without the table's lock), so a live name's slot is never emptied and
   filled again.  Only a receive right with no send right, whose slot is
   empty, takes the capability.  JN_OK, or the kernel's refusal (nothing
   changed).  */
static int
merge (struct jn_table *t, uint32_t name, uint32_t slot)
{
  struct jn_entry *e = &t->e[name];
  if (e->refs == 0 && e->kind == JN_RECEIVE)
    {
      /* A receive right with no send right: the capability goes into its
	 slot, as Mach's receive right gains a send right.  */
      int r = kern (__joist_names_derive (slot, name));
      if (r != JN_OK)
	return r;
    }
  (void) __joist_names_delete (slot);
  free_name (t, slot);
  if (e->kind != JN_FIXED)
    e->refs++;
  return JN_OK;
}

uint32_t
__jn_arrived (struct jn_table *t, uint32_t slot)
{
  if (slot >= JN_NAMES || t->e[slot].kind != JN_LANDING)
    return slot;
  uint32_t type = 0, rights = 0;
  uint64_t badge = 0, ident = 0;
  if (__joist_names_read (slot, &type, &rights, &badge, &ident) != 0)
    {
      rights = 0;
      ident = 0;
    }
  rights &= JN_CAP_RIGHTS;
  if (type == JN_CAP_TASK && ident != 0 && JN_TASK_NAME < t->fixed)
    {
      /* The task's own task capability, whoever sent it (Phase 7 step 6:
	 0035 gives a task's identity): its own name for it, as on Mach,
	 where every send right to a port has one name.  The Hurd's
	 msg routines take "refport == mach_task_self ()" for the task's
	 own authority (signal_allowed, AUTHCHECK): a kill from another
	 process proves it with proc_pid2task's capability, the task's
	 own does so with its own.  (Step 5's private SELF_PORT stood in
	 for this while a task capability had no identity.)  A start-up
	 name is never deleted, nor its references counted: the copy that
	 came goes.  */
      uint32_t ttype, trights;
      uint64_t tbadge, own;
      if (__joist_names_read (JN_TASK_NAME, &ttype, &trights, &tbadge, &own)
	  == 0 && ttype == JN_CAP_TASK && own == ident)
	{
	  (void) __joist_names_delete (slot);
	  free_name (t, slot);
	  return JN_TASK_NAME;
	}
    }
  /* A key: an endpoint's capability with SEND and GRANT, and no more.
     One without GRANT (a send-once right, mostly) has none: a name of
     its own each time, never merged and never in the index, as Mach's
     send-once right is never merged with a send right.  So the names
     that share are all alike, and none ever needs a stronger capability
     put in its slot.  */
  if (type != JN_CAP_ENDPOINT || rights != (JN_CAP_SEND | JN_CAP_GRANT))
    ident = 0;			/* no key: a name of its own */
  uint32_t name = ident != 0 ? __jn_key_name (t, ident, badge) : 0;
  if (name != 0)
    {
      const struct jn_entry *e = &t->e[name];
      if ((e->kind == JN_FIXED || e->refs < JN_MAX_REFS)
	  && merge (t, name, slot) == JN_OK)
	return name;
    }
  struct jn_entry *l = &t->e[slot];
  l->kind = JN_SEND;
  l->refs = 1;
  l->badge = badge;
  l->ident = ident;
  if (ident != 0)
    key_enter (t, slot, 0);	/* its name; or a spare, past the maximum */
  return slot;
}

int
__jn_pinned (struct jn_table *t, uint32_t *name)
{
  int g;
  return take_name (t, JN_FIXED, name, &g);
}

void
__jn_unpin (struct jn_table *t, uint32_t name)
{
  if (name >= t->fixed && name < JN_NAMES && t->e[name].kind == JN_FIXED)
    free_name (t, name);
}

void
__jn_unland (struct jn_table *t, uint32_t slot)
{
  if (slot < JN_NAMES && t->e[slot].kind == JN_LANDING)
    free_name (t, slot);
}

uint32_t
__jn_recv_slot (const struct jn_table *t, uint32_t name)
{
  const struct jn_entry *e = lookup_c (t, name);
  if (e == NULL)
    return 0;
  if (e->kind == JN_PORTSET)
    return name;
  if (e->kind == JN_RECEIVE)
    return e->set != 0 ? e->set : e->ep;
  return 0;
}

uint64_t
__jn_badge (const struct jn_table *t, uint32_t name)
{
  const struct jn_entry *e = lookup_c (t, name);
  return e != NULL && e->kind == JN_RECEIVE && e->minted ? e->badge : 0;
}

int
__jn_mscount_by_badge (const struct jn_table *t, uint32_t ep, uint64_t badge,
		       uint32_t *mscount)
{
  /* A search of the names in the space: a firing is rare, and a table by
     badge would be one more thing to keep in step.  */
  if (ep == 0 || badge == 0)
    return JN_INVALID_NAME;
  for (uint32_t i = 0; i < JN_NAMES; i++)
    {
      if (!(t->leaves >> (i / JN_LEAF) & 1))
	{
	  i += JN_LEAF - 1 - i % JN_LEAF;
	  continue;
	}
      const struct jn_entry *e = &t->e[i];
      if (e->kind == JN_RECEIVE && e->minted && e->badge == badge
	  && (e->set != 0 ? e->set : e->ep) == ep)
	{
	  *mscount = e->mscount;
	  return JN_OK;
	}
    }
  return JN_INVALID_NAME;
}

/* ---- fork (the header's; Phase 7 step 6, the design's item 4) ----  */

/* Port sets whose identities __jn_fork_plan keeps at hand; past them, it
   scans the names (a task with that many sets is rare: libports makes one
   a bucket, the signal thread one).  */
#define FORK_SETS 64u

/* Whether the send right E (a name of T's) is to one of T's own ports: a
   receive right of T's has its key, or its identity is one of T's port
   sets' (a port whose receive right is gone from the set: its senders'
   messages still reach the set).  SETS: NSETS of the sets' identities, or
   NSETS past FORK_SETS (scan).  */
static int
own_port (const struct jn_table *t, const struct jn_entry *e,
	  const uint64_t *sets, uint32_t nsets)
{
  if (e->ident == 0)
    return 0;
  uint32_t r = __jn_key_name (t, e->ident, e->badge);
  if (r != 0 && t->e[r].kind == JN_RECEIVE)
    return 1;
  if (nsets <= FORK_SETS)
    {
      for (uint32_t i = 0; i < nsets; i++)
	if (sets[i] == e->ident)
	  return 1;
      return 0;
    }
  for (uint32_t n = 1; n < JN_NAMES; n++)
    if ((t->e[n].kind == JN_PORTSET || t->e[n].kind == JN_HIDDEN)
	&& t->e[n].ident == e->ident)
      return 1;
  return 0;
}

void
__jn_fork_plan (const struct jn_table *t, uint64_t *copy)
{
  uint64_t sets[FORK_SETS];
  uint32_t nsets = 0;
  for (uint32_t i = 0; i < JN_FORK_COPY_WORDS; i++)
    copy[i] = 0;
  for (uint32_t n = 1; n < JN_NAMES; n++)
    if (t->e[n].kind == JN_PORTSET)
      {
	if (nsets < FORK_SETS)
	  sets[nsets] = t->e[n].ident;
	nsets++;
      }
  for (uint32_t n = 1; n < JN_NAMES; n++)
    {
      if (!(t->leaves >> (n / JN_LEAF) & 1))
	{
	  n += JN_LEAF - 1 - n % JN_LEAF;
	  continue;
	}
      const struct jn_entry *e = &t->e[n];
      int c;
      switch (e->kind)
	{
	case JN_FIXED:
	  c = n < t->fixed;
	  break;
	case JN_SEND:
	  c = !own_port (t, e, sets, nsets);
	  break;
	case JN_RECEIVE:
	  /* Its send capability, if its port set (or endpoint) is gone: it
	     names nothing the child could make again.  */
	  c = e->minted && e->refs > 0 && e->set == 0 && e->ep == 0;
	  break;
	default:
	  c = 0;
	  break;
	}
      if (c)
	copy[n / 64u] |= 1ull << (n % 64u);
    }
}

/* NAME forgotten in the child's table while its index is being made
   again (free_name without the index).  */
static void
fork_forget (struct jn_table *t, uint32_t name)
{
  struct jn_entry *e = &t->e[name];
  e->kind = JN_FREE;
  e->minted = 0;
  e->spared = 0;
  e->refs = 0;
  e->set = e->ep = 0;
  e->mscount = 0;
  e->badge = 0;
  e->ident = 0;
}

/* Where the child's rewrite failed (__jn_fork_child), for the message the
   child leaves before it ends (_Fork.c's child_lost): STEP (1 a port's
   endpoint, 2 a send right to one of its own ports, 3 a receive right's
   send capability) << 48 | the kernel's code << 32 | the name.  */
uint64_t __jn_fork_lost;

static int
fork_lost (unsigned int step, uint32_t name, int kcode, int r)
{
  __jn_fork_lost = (uint64_t) step << 48 | (uint64_t) (kcode & 0xffff) << 32 | name;
  return r;
}

int
__jn_fork_child (struct jn_table *t, const uint32_t *keep, uint32_t nkeep)
{
  /* 1. A new endpoint for each port set and each receive right's own,
     under its name (the slot is empty: the copy skips receive rights).
     The parent's identity is kept in the entry's badge (unused for these
     two kinds) until the send rights are done; neither kind is in the
     index, so the parent's index still finds every key.  */
  for (uint32_t n = 1; n < JN_NAMES; n++)
    {
      struct jn_entry *e = &t->e[n];
      if (e->kind != JN_PORTSET && e->kind != JN_HIDDEN)
	continue;
      int e0 = __joist_names_endpoint (n);
      int r = kern (e0);
      if (r != JN_OK)
	return fork_lost (1, n, e0, r);
      e->badge = e->ident;
      e->ident = endpoint_ident (n);
      if (e->ident == 0)
	return JN_FAILURE;
    }
  /* 2. Which send rights are to the parent's own ports (the parent's
     index and keys, unchanged so far): the endpoint each is made from in
     the child, kept in its entry's EP (unused for a send right).  */
  uint64_t sets[FORK_SETS];
  uint32_t setn[FORK_SETS], nsets = 0;
  for (uint32_t n = 1; n < JN_NAMES; n++)
    if (t->e[n].kind == JN_PORTSET)
      {
	if (nsets < FORK_SETS)
	  {
	    sets[nsets] = t->e[n].badge;
	    setn[nsets] = n;
	  }
	nsets++;
      }
  for (uint32_t n = 1; n < JN_NAMES; n++)
    {
      struct jn_entry *e = &t->e[n];
      if (e->kind != JN_SEND || e->ident == 0)
	continue;
      uint32_t r = __jn_key_name (t, e->ident, e->badge), ep = 0;
      if (r != 0 && t->e[r].kind == JN_RECEIVE)
	ep = t->e[r].set != 0 ? t->e[r].set : t->e[r].ep;
      else if (nsets <= FORK_SETS)
	{
	  for (uint32_t i = 0; i < nsets && ep == 0; i++)
	    if (sets[i] == e->ident)
	      ep = setn[i];
	}
      else
	for (uint32_t m = 1; m < JN_NAMES && ep == 0; m++)
	  if (t->e[m].kind == JN_PORTSET && t->e[m].badge == e->ident)
	    ep = m;
      e->ep = ep;
    }
  /* 3. The index emptied, to be made again from the names' new keys.
     Only what changes is written: the table is the parent's pages,
     copied by mm at the first write to each (80 pages written for
     nothing would be 80 pages more for every child: the fork test's
     children found their tree's ceiling).  */
  for (uint32_t i = 0; i < JN_INDEX; i++)
    if (t->index[i] != 0)
      t->index[i] = 0;
  t->keys = 0;
  t->spares = 0;
  for (uint32_t n = 1; n < JN_NAMES; n++)
    {
      struct jn_entry *e = &t->e[n];
      if (e->kind == JN_FREE)
	continue;
      if (e->spared)
	e->spared = 0;
      switch (e->kind)
	{
	case JN_SEND:
	  if (e->ep != 0)
	    {
	      /* To the parent's own port: the child's of that name.  */
	      uint32_t ep = e->ep;
	      e->ep = 0;
	      (void) __joist_names_delete (n);
	      int e0 = __joist_names_mint (ep, n, e->badge);
	      int r = kern (e0);
	      if (r != JN_OK)
		return fork_lost (2, n, e0, r);
	      e->ident = t->e[ep].ident;
	    }
	  else
	    {
	      /* Copied, or skipped by the kernel (no GRANT): then gone.  */
	      uint32_t type, rights;
	      uint64_t badge, ident;
	      if (__joist_names_read (n, &type, &rights, &badge, &ident) != 0)
		fork_forget (t, n);
	    }
	  break;
	case JN_RECEIVE:
	  if (e->minted && (e->set != 0 || e->ep != 0))
	    {
	      uint32_t src = e->set != 0 ? e->set : e->ep;
	      e->ident = t->e[src].ident;
	      if (e->refs > 0)
		{
		  int e0 = __joist_names_mint (src, n, e->badge);
		  int r = kern (e0);
		  if (r != JN_OK)
		    return fork_lost (3, n, e0, r);
		}
	    }
	  break;
	case JN_FIXED:
	  if (n >= t->fixed)
	    {
	      uint32_t i = 0;
	      while (i < nkeep && keep[i] != n)
		i++;
	      if (i == nkeep)
		fork_forget (t, n);
	    }
	  else
	    {
	      /* Start-up's, as __jn_init reads them: the child's own task,
		 thread and process port are new ones.  */
	      uint32_t type, rights;
	      uint64_t badge, ident;
	      e->badge = 0;
	      e->ident = 0;
	      if (__joist_names_read (n, &type, &rights, &badge, &ident) == 0
		  && type == JN_CAP_ENDPOINT && (rights & JN_CAP_SEND)
		  && (rights & JN_CAP_GRANT) && ident != 0)
		{
		  e->badge = badge;
		  e->ident = ident;
		}
	    }
	  break;
	case JN_LANDING:
	  fork_forget (t, n);
	  break;
	case JN_PORTSET:
	case JN_HIDDEN:
	  e->badge = 0;
	  break;
	default:
	  break;
	}
    }
  /* 4. The keys: receive rights first, so that each is its key's name
     (badge_fixed's rule), then the fixed names and the send rights.  */
  for (int pass = 0; pass < 2; pass++)
    for (uint32_t n = 1; n < JN_NAMES; n++)
      if (keyed (&t->e[n]) && (t->e[n].kind == JN_RECEIVE) == (pass == 0))
	key_enter (t, n, 0);
  if (t->hint < t->fixed || t->hint >= JN_NAMES)
    t->hint = t->fixed;
  return JN_OK;
}
