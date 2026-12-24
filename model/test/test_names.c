/* SPDX-License-Identifier: GPL-3.0-only */
/* test_names.c - glibc/sysdeps/joist/joist-names.c (Mach port names on
 * capability slots; Phase 5 step 7, items 2 and 3 of its design) against
 * the kernel model.
 *
 * The table's kernel calls are the model's, on the space the test says is
 * calling. Checked after every operation (names_agree): each name is what
 * the space holds in its slot (a send right a capability with SEND, a
 * receive right its badged send capability exactly while it has send
 * references, a port set or a receive right's own endpoint an endpoint,
 * free names, dead names, landing slots and reply names nothing), and no capability is
 * in a slot the table doesn't account for. A refused operation must change
 * neither the table nor the space. Directed tests follow libports' uses
 * and transfers between two tasks (no-senders included); the property test
 * runs seeded sequences of every operation.
 *
 * One name per port (Phase 7 step 4, part 2): each name's key (the
 * endpoint's identity, the badge) is what the kernel says of its slot, and
 * the index agrees with the names (index_agree): it holds exactly the live
 * names' keys, each once, at its own name or, for a second name of a key
 * (a spare), another; no two live names share a key but spares. Only a
 * capability with SEND and GRANT has a key (the design's item 2): a name
 * has one exactly when its capability is an endpoint's with those two
 * rights and no more. And a right that arrives changes the capability in
 * no slot but its own landing slot's, except to fill the empty slot of a
 * receive right with no send right (arrived: checked at every arrival, so
 * that no live name's slot is ever emptied and filled again under a
 * caller). Directed tests take each case of the design's items 1, 2 and 4
 * in turn. */
#include "harness.h"
#include "joist-names.h"
#include "joist/core.h"

#include <stdlib.h>
#include <string.h>

static struct joist_kernel k;
static joist_cspace A, B, cur; /* the two tasks; the one calling */
static struct jn_table TA, TB;
/* A's fixed slots: 1 B's task capability, 2 and 3 a notification and a
 * badged capability to signal it (for no-senders). */
enum { A_TASK_B = 1, A_NOTE = 2, A_SIG = 3, A_FIXED = 4, B_FIXED = 1 };

/* The environment: the model, on `cur`. */
static int kerr(joist_err e)
{
    return e == JOIST_OK ? 0 : e == JOIST_E_NOMEM ? JN_KERN_NOMEM : (int)e + 100;
}
int __joist_names_endpoint(uint32_t dst)
{
    return kerr(joist_obj_create(&k, cur, JOIST_OBJ_ENDPOINT, dst));
}
int __joist_names_mint(uint32_t src, uint32_t dst, uint64_t badge)
{
    return kerr(joist_cap_mint(&k, cur, src, dst, JOIST_R_SEND | JOIST_R_GRANT, badge));
}
int __joist_names_derive(uint32_t src, uint32_t dst)
{
    return kerr(joist_cap_derive(&k, cur, src, dst, JOIST_R_SEND | JOIST_R_GRANT));
}
/* While an arrival is being taken (arrived(), below): a delete of any slot
 * but the landing slot is counted. */
static uint32_t arr_land;
static int arr_on, arr_bad_delete;
/* Set by arrived() when an arrival changed a slot it must not (the line
 * of its check); agree() then fails. */
static int arrival_touched;
int __joist_names_delete(uint32_t slot)
{
    if (arr_on && slot != arr_land) {
        arr_bad_delete++;
    }
    return kerr(joist_cap_delete(&k, cur, slot));
}
int __joist_names_grow(uint32_t leaf)
{
    return kerr(joist_cspace_grow(&k, cur, leaf));
}
int __joist_names_shrink(uint32_t leaf)
{
    return kerr(joist_cspace_shrink(&k, cur, leaf));
}
int __joist_names_read(uint32_t slot, uint32_t *type, uint32_t *rights, uint64_t *badge, uint64_t *ident)
{
    struct joist_cap c;
    joist_err e = joist_cap_read(&k, cur, slot, &c);
    if (e != JOIST_OK) {
        return kerr(e);
    }
    *type = c.type;
    *rights = c.rights;
    *badge = c.badge;
    *ident = c.type != JOIST_OBJ_FRAME ? joist_cap_ident(&k, &c) : 0u;
    return 0;
}

/* The identity of the capability in cs's slot (0: none, or not an
 * endpoint). */
static uint64_t ident_of(joist_cspace cs, uint32_t slot)
{
    struct joist_cap c;
    if (joist_cap_read(&k, cs, slot, &c) != JOIST_OK || c.type != JOIST_OBJ_ENDPOINT) {
        return 0;
    }
    return joist_cap_ident(&k, &c);
}

static int clean(void)
{
    char msg[200];
    unsigned n = joist_check_invariants(&k, msg, sizeof msg);
    if (n != 0) {
        fprintf(stderr, "  invariants: %u violation(s), first: %s\n", n, msg);
    }
    return n == 0;
}

/* The table and the space agree (the header comment). 0, or a line saying
 * which name is wrong. */
static int names_agree(const struct jn_table *t, joist_cspace cs, uint32_t fixed)
{
    for (uint32_t n = fixed; n < JN_NAMES; n++) {
        const struct jn_entry *e = &t->e[n];
        struct joist_cap c;
        joist_err r = joist_cap_read(&k, cs, n, &c);
        int leaf = (t->leaves >> (n / JN_LEAF)) & 1;
        if (r == JOIST_E_RANGE) {
            if (leaf || e->kind != JN_FREE) {
                return (int)__LINE__;
            }
            continue;
        }
        if (!leaf) {
            return (int)__LINE__; /* the space has a leaf the table thinks it hasn't */
        }
        int has = r == JOIST_OK;
        switch (e->kind) {
        case JN_FIXED:
            break; /* pinned (__jn_pinned): libc's own, whatever it holds */
        case JN_FREE:
        case JN_DEAD:
        case JN_LANDING:
        case JN_REPLY:
            if (has || (e->kind == JN_DEAD && e->refs == 0) || e->ident != 0) {
                return (int)__LINE__;
            }
            break;
        case JN_SEND:
            /* (Or a task's capability with GRANT alone: proof of a task,
             * as procstub's proc_pid2task gives, Phase 7 step 6.) */
            if (!has || e->refs == 0 ||
                !((c.rights & JOIST_R_SEND) || (c.type == JOIST_OBJ_TASK && c.rights == JOIST_R_GRANT))) {
                return (int)__LINE__;
            }
            /* Its key is what the kernel says of its capability. */
            if (e->ident != 0 && (e->ident != joist_cap_ident(&k, &c) || e->badge != c.badge)) {
                return (int)__LINE__;
            }
            /* A key exactly when the capability is an endpoint's with
             * SEND and GRANT and no more (every send right here arrived,
             * or was made from one that did): one without GRANT never. */
            if ((e->ident != 0) != (c.type == JOIST_OBJ_ENDPOINT && c.rights == (JOIST_R_SEND | JOIST_R_GRANT))) {
                return (int)__LINE__;
            }
            break;
        case JN_RECEIVE:
            if (has != (e->refs > 0)) {
                return (int)__LINE__;
            }
            /* Its own send capability: SEND and GRANT, whether minted for
             * it or arrived (one without GRANT never goes into it). */
            if (has && (c.type != JOIST_OBJ_ENDPOINT || c.badge != e->badge || !e->minted ||
                        c.rights != (JOIST_R_SEND | JOIST_R_GRANT))) {
                return (int)__LINE__;
            }
            if (!e->minted && (e->refs != 0 || e->ep != 0 || e->ident != 0)) {
                return (int)__LINE__;
            }
            /* A minted one's key: its endpoint's identity (the set's or
             * its own, while it has one) and its badge. */
            if (e->minted && (e->ident == 0 || (has && joist_cap_ident(&k, &c) != e->ident) ||
                              ((e->set != 0 || e->ep != 0) &&
                               ident_of(cs, e->set != 0 ? e->set : e->ep) != e->ident))) {
                return (int)__LINE__;
            }
            if (e->ep != 0 && (e->set != 0 || t->e[e->ep].kind != JN_HIDDEN)) {
                return (int)__LINE__;
            }
            if (e->set != 0 && t->e[e->set].kind != JN_PORTSET) {
                return (int)__LINE__;
            }
            break;
        case JN_PORTSET:
        case JN_HIDDEN:
            if (!has || c.type != JOIST_OBJ_ENDPOINT || !(c.rights & JOIST_R_RECV) || c.badge != 0 ||
                e->ident != joist_cap_ident(&k, &c)) {
                return (int)__LINE__;
            }
            break;
        default:
            return (int)__LINE__;
        }
        /* A badge names one port of its endpoint. */
        if (e->kind == JN_RECEIVE && e->minted) {
            for (uint32_t m = n + 1u; m < JN_NAMES; m++) {
                const struct jn_entry *f = &t->e[m];
                if (f->kind == JN_RECEIVE && f->minted && f->badge == e->badge && f->set == e->set &&
                    e->set != 0) {
                    return (int)__LINE__;
                }
            }
        }
    }
    return 0;
}

/* The fixed names: one has a key only if its capability is an endpoint's
 * with SEND and GRANT, and then the key is the kernel's. 0, or the line. */
static int fixed_agree(const struct jn_table *t, joist_cspace cs)
{
    for (uint32_t n = 1; n < t->fixed; n++) {
        const struct jn_entry *e = &t->e[n];
        struct joist_cap c;
        if (e->kind != JN_FIXED || e->ident == 0) {
            continue;
        }
        if (joist_cap_read(&k, cs, n, &c) != JOIST_OK || c.type != JOIST_OBJ_ENDPOINT ||
            (c.rights & (JOIST_R_SEND | JOIST_R_GRANT)) != (JOIST_R_SEND | JOIST_R_GRANT) ||
            e->ident != joist_cap_ident(&k, &c) || e->badge != c.badge) {
            return (int)__LINE__;
        }
    }
    return 0;
}

/* Whether a name has a key (joist-names.c's keyed). */
static int has_key(const struct jn_entry *e)
{
    return e->ident != 0 && (e->kind == JN_SEND || e->kind == JN_FIXED || e->kind == JN_RECEIVE);
}

/* The index and the names agree (the header comment). 0, or the line. */
static int index_agree(const struct jn_table *t)
{
    uint32_t entries = 0, keyed = 0, spares = 0;
    for (uint32_t i = 0; i < JN_INDEX; i++) {
        uint32_t n = t->index[i];
        if (n == 0) {
            continue;
        }
        entries++;
        /* A live name with a key, found by that key where it is. */
        if (n >= JN_NAMES || !has_key(&t->e[n]) || __jn_key_name(t, t->e[n].ident, t->e[n].badge) != n) {
            return (int)__LINE__;
        }
    }
    if (entries != t->keys) {
        return (int)__LINE__;
    }
    for (uint32_t n = 1; n < JN_NAMES; n++) {
        const struct jn_entry *e = &t->e[n];
        if (!has_key(e)) {
            continue;
        }
        keyed++;
        uint32_t m = __jn_key_name(t, e->ident, e->badge);
        if (m == 0) {
            return (int)__LINE__; /* a live key the index lacks */
        }
        if (m != n) {
            spares++;
            if (!t->e[m].spared) {
                return (int)__LINE__; /* the key's name must say it has a spare */
            }
        }
    }
    /* Two live names share a key only as a key's name and its spares. */
    if (spares != t->spares || keyed != entries + spares) {
        return (int)__LINE__;
    }
    return 0;
}

static void setup(void)
{
    joist_init(&k);
    arrival_touched = 0;
    if (joist_cspace_create(&k, 400, &A) != JOIST_OK ||
        joist_task_create(&k, A, 200, A_TASK_B) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 1);
    }
    B = k.obj[k.cs[A].slot[A_TASK_B].obj - 1u].target - 1u;
    cur = A;
    __jn_init(&TA, A_FIXED);
    cur = B;
    __jn_init(&TB, B_FIXED);
    cur = A;
}

static int agree(void)
{
    int a = names_agree(&TA, A, TA.fixed), b = names_agree(&TB, B, TB.fixed);
    int ia = index_agree(&TA), ib = index_agree(&TB);
    int fa = fixed_agree(&TA, A), fb = fixed_agree(&TB, B);
    if (a || b || ia || ib || fa || fb) {
        fprintf(stderr,
                "  names disagree: A at line %d, B at line %d; the index: A at line %d, B at line %d; the fixed "
                "names: A at line %d, B at line %d\n",
                a, b, ia, ib, fa, fb);
    }
    if (arrival_touched) {
        fprintf(stderr, "  an arrival changed a slot other than its own (line %d)\n", arrival_touched);
    }
    return a == 0 && b == 0 && ia == 0 && ib == 0 && fa == 0 && fb == 0 && arrival_touched == 0 && clean();
}

/* __jn_arrived for the capability in the landing slot LAND of T, the table
 * of space CS (the one calling), with what an arrival may do to the space
 * checked: every slot that held a capability before holds the same one
 * after, but the landing slot itself, which may be given back empty; a
 * slot that was empty is filled only if it is a receive right's that had
 * no send right and has one now; and no slot but the landing slot is
 * deleted on the way (__joist_names_delete counts), so a slot emptied and
 * filled again with an equal capability would show too. */
static uint32_t arrived(struct jn_table *t, joist_cspace cs, uint32_t land)
{
    static struct joist_cap before[JN_NAMES];
    static joist_err had[JN_NAMES];
    static uint16_t refs[JN_NAMES];
    static uint8_t kind[JN_NAMES];
    for (uint32_t n = 0; n < JN_NAMES; n++) {
        had[n] = joist_cap_read(&k, cs, n, &before[n]);
        refs[n] = t->e[n].refs;
        kind[n] = t->e[n].kind;
    }
    arr_land = land;
    arr_bad_delete = 0;
    arr_on = 1;
    uint32_t name = __jn_arrived(t, land);
    arr_on = 0;
    if (arr_bad_delete) {
        arrival_touched = (int)__LINE__; /* a slot other than the landing slot deleted */
    }
    for (uint32_t n = 0; n < JN_NAMES; n++) {
        struct joist_cap c;
        joist_err r = joist_cap_read(&k, cs, n, &c);
        if (n == land) {
            /* Its own slot: the capability as it landed, or gone (merged). */
            if (r == JOIST_OK ? memcmp(&c, &before[n], sizeof c) != 0 || name != land : name == land) {
                arrival_touched = (int)__LINE__;
            }
        } else if (had[n] == JOIST_OK) {
            if (r != JOIST_OK || memcmp(&c, &before[n], sizeof c) != 0) {
                arrival_touched = (int)__LINE__; /* a kept slot's capability changed */
            }
        } else if (r == JOIST_OK) {
            /* Filled: the receive right the arrival was merged into, which
             * had no send right. */
            if (n != name || kind[n] != JN_RECEIVE || refs[n] != 0 || t->e[n].kind != JN_RECEIVE ||
                t->e[n].refs != 1) {
                arrival_touched = (int)__LINE__;
            }
        }
    }
    return name;
}

/* Move a capability A prepared to B's landing slot, as a message's
 * delivery does (cap_give: a copy with the disposition's rights, MASK); the
 * name B's table gives it, or 0. */
static uint32_t give_to_b_mask(uint32_t aslot, joist_rights mask)
{
    uint32_t land;
    cur = B;
    if (__jn_landing(&TB, &land) != JN_OK) {
        return 0;
    }
    cur = A;
    if (joist_cap_give(&k, A, A_TASK_B, aslot, land, mask) != JOIST_OK) {
        cur = B;
        __jn_unland(&TB, land);
        cur = A;
        return 0;
    }
    cur = B;
    uint32_t name = arrived(&TB, B, land);
    cur = A;
    return name;
}

/* With SEND and GRANT: a send right's. */
static uint32_t give_to_b(uint32_t aslot)
{
    return give_to_b_mask(aslot, JOIST_R_SEND | JOIST_R_GRANT);
}

/* A right to one of A's own ports arriving in A (a message A sent itself,
 * or one a server is sent): the capability in A's slot SRC copied, with
 * MASK, into a landing slot of A's (BADGE 0: as it is), or minted there
 * from endpoint SRC with BADGE; the name A's table gives it, or 0. */
static uint32_t arrive_in_a(uint32_t src, joist_rights mask, joist_badge badge)
{
    uint32_t land;
    cur = A;
    if (__jn_landing(&TA, &land) != JN_OK) {
        return 0;
    }
    joist_err e = badge == 0 ? joist_cap_derive(&k, A, src, land, mask) : joist_cap_mint(&k, A, src, land, mask, badge);
    if (e != JOIST_OK) {
        __jn_unland(&TA, land);
        return 0;
    }
    return arrived(&TA, A, land);
}

JT_TEST(names_libports_port)
{
    setup();
    uint32_t set, port, type, refs;
    /* A bucket and a port in it, its payload a pointer (create-internal.c). */
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &port) == JN_OK);
    JT_CHECK(set >= A_FIXED && port != set);
    JT_CHECK(__jn_move_member(&TA, port, set) == JN_OK);
    JT_CHECK(__jn_set_payload(&TA, port, 0x7f0012345670ull) == JN_OK);
    JT_CHECK(__jn_recv_slot(&TA, port) == set && __jn_recv_slot(&TA, set) == set);
    JT_CHECK(__jn_badge(&TA, port) == 0); /* none before its first send right */
    JT_CHECK(agree());
    /* ports_get_right: a send right under its own name. */
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_badge(&TA, port) == 0x7f0012345670ull);
    JT_CHECK(__jn_type(&TA, port, &type) == JN_OK && type == (JN_TYPE_SEND | JN_TYPE_RECEIVE));
    JT_CHECK(__jn_get_refs(&TA, port, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(agree());
    /* 0005: fixed now. */
    uint32_t set2;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set2) == JN_OK);
    JT_CHECK(__jn_move_member(&TA, port, set2) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_move_member(&TA, port, set) == JN_OK); /* where it is: no change */
    JT_CHECK(__jn_set_payload(&TA, port, 0x1000) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_set_payload(&TA, port, 0x7f0012345670ull) == JN_OK);
    /* Its send right gone: the capability goes, the receive right stays. */
    JT_CHECK(__jn_deallocate(&TA, port) == JN_OK);
    JT_CHECK(__jn_type(&TA, port, &type) == JN_OK && type == JN_TYPE_RECEIVE);
    JT_CHECK(__jn_deallocate(&TA, port) == JN_INVALID_RIGHT);
    JT_CHECK(agree());
    /* And again, the same badge. */
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_mod_refs(&TA, port, JN_RIGHT_SEND, 4) == JN_OK);
    JT_CHECK(__jn_get_refs(&TA, port, JN_RIGHT_SEND, &refs) == JN_OK && refs == 5);
    JT_CHECK(__jn_mod_refs(&TA, port, JN_RIGHT_SEND, -6) == JN_INVALID_VALUE);
    JT_CHECK(__jn_badge(&TA, port) == 0x7f0012345670ull);
    JT_CHECK(agree());
    /* The receive right destroyed with send references: a dead name. */
    JT_CHECK(__jn_mod_refs(&TA, port, JN_RIGHT_RECEIVE, -1) == JN_OK);
    JT_CHECK(__jn_type(&TA, port, &type) == JN_OK && type == JN_TYPE_DEAD_NAME);
    JT_CHECK(__jn_get_refs(&TA, port, JN_RIGHT_DEAD_NAME, &refs) == JN_OK && refs == 5);
    JT_CHECK(__jn_mod_refs(&TA, port, JN_RIGHT_DEAD_NAME, -5) == JN_OK);
    JT_CHECK(__jn_type(&TA, port, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_destroy(&TA, set) == JN_OK && __jn_destroy(&TA, set2) == JN_OK);
    JT_CHECK(agree());
}

JT_TEST(names_transfer_and_nosenders)
{
    setup();
    uint32_t set, port, slot;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &port) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TA, port, set) == JN_OK);
    /* No-senders on the set's endpoint, bound to a notification of A's. */
    JT_REQUIRE(joist_obj_create(&k, A, JOIST_OBJ_NOTIFICATION, A_NOTE) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, A, A_NOTE, A_SIG, JOIST_R_SEND, 1) == JOIST_OK);
    JT_REQUIRE(joist_bind_nosenders(&k, A, set, A_SIG) == JOIST_OK);
    /* A message with MAKE_SEND: a slot for it alone, deleted after. */
    JT_CHECK(__jn_send_prepare(&TA, port, JN_MAKE_SEND, &slot, &temp) == JN_OK && temp == 1);
    uint32_t got = give_to_b(slot);
    JT_REQUIRE(got != 0);
    __jn_send_done(&TA, port, JN_MAKE_SEND, slot, temp, 1);
    uint64_t badge = __jn_badge(&TA, port);
    JT_CHECK(badge >= (1ull << 62) && badge < (1ull << 63)); /* no payload: the counter's */
    struct joist_cap c;
    JT_CHECK(joist_cap_read(&k, B, got, &c) == JOIST_OK && c.badge == badge);
    /* MOVE_SEND gives up one reference once sent, none if not. */
    cur = A;
    uint32_t mv;
    JT_REQUIRE(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_REQUIRE(__jn_mod_refs(&TA, port, JN_RIGHT_SEND, 1) == JN_OK);
    JT_CHECK(__jn_send_prepare(&TA, port, JN_MOVE_SEND, &mv, &temp) == JN_OK && mv == port && temp == 0);
    __jn_send_done(&TA, port, JN_MOVE_SEND, mv, temp, 0);
    uint32_t r2;
    JT_CHECK(__jn_get_refs(&TA, port, JN_RIGHT_SEND, &r2) == JN_OK && r2 == 2);
    __jn_send_done(&TA, port, JN_MOVE_SEND, mv, temp, 1);
    JT_CHECK(__jn_get_refs(&TA, port, JN_RIGHT_SEND, &r2) == JN_OK && r2 == 1);
    JT_CHECK(__jn_deallocate(&TA, port) == JN_OK);
    JT_CHECK(agree());
    /* B's own name for it, a copy under another name, a move back. */
    uint32_t type, refs;
    cur = B;
    JT_CHECK(__jn_type(&TB, got, &type) == JN_OK && type == JN_TYPE_SEND);
    JT_CHECK(__jn_insert_right(&TB, got, got, JN_COPY_SEND) == JN_OK);
    JT_CHECK(__jn_get_refs(&TB, got, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    uint32_t other = got + 3u;
    /* Under another name: refused, the port has one (Mach's
     * KERN_RIGHT_EXISTS); one more reference instead. */
    JT_CHECK(__jn_insert_right(&TB, other, got, JN_COPY_SEND) == JN_RIGHT_EXISTS);
    JT_CHECK(__jn_insert_right(&TB, other, got, JN_MOVE_SEND) == JN_RIGHT_EXISTS);
    JT_CHECK(__jn_type(&TB, other, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_insert_right(&TB, got, got, JN_COPY_SEND) == JN_OK);
    JT_CHECK(__jn_get_refs(&TB, got, JN_RIGHT_SEND, &refs) == JN_OK && refs == 3);
    JT_CHECK(agree());
    cur = A;
    JT_CHECK(agree());
    /* Every sender in B gone: the badge is queued on A's set, once. */
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, got) == JN_OK);
    JT_CHECK(__jn_deallocate(&TB, got) == JN_OK);
    joist_badge q = 0;
    JT_CHECK(joist_nosenders_next(&k, A, set, &q) == JOIST_OK && q == 0);
    JT_CHECK(__jn_deallocate(&TB, got) == JN_OK);
    JT_CHECK(joist_nosenders_next(&k, A, set, &q) == JOIST_OK && q == badge);
    JT_CHECK(joist_nosenders_next(&k, A, set, &q) == JOIST_OK && q == 0);
    cur = A;
    JT_CHECK(agree());
    /* A's own send right doesn't hold no-senders off once given up. */
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_deallocate(&TA, port) == JN_OK);
    JT_CHECK(joist_nosenders_next(&k, A, set, &q) == JOIST_OK && q == badge);
    JT_CHECK(agree());
}

/* The make-send count (libports' no-senders, Phase 5 step 8): every
 * MAKE_SEND counts, into a message or into the port's own name, minted or
 * not; MAKE_SEND_ONCE doesn't; found by the badge a firing names. */
JT_TEST(names_mscount)
{
    setup();
    uint32_t set, port, other, slot, ms = 99u;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &port) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &other) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TA, port, set) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TA, other, set) == JN_OK);
    JT_REQUIRE(__jn_set_payload(&TA, port, 5u) == JN_OK); /* libports' serial */
    JT_REQUIRE(__jn_set_payload(&TA, other, 6u) == JN_OK);
    JT_REQUIRE(joist_obj_create(&k, A, JOIST_OBJ_NOTIFICATION, A_NOTE) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, A, A_NOTE, A_SIG, JOIST_R_SEND, 1) == JOIST_OK);
    JT_REQUIRE(joist_bind_nosenders(&k, A, set, A_SIG) == JOIST_OK);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_INVALID_NAME); /* not minted yet */
    /* One into a message, given to B. */
    JT_CHECK(__jn_send_prepare(&TA, port, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    uint32_t got = give_to_b(slot);
    JT_REQUIRE(got != 0);
    __jn_send_done(&TA, port, JN_MAKE_SEND, slot, temp, 1);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_OK && ms == 1u);
    /* Two into its own name (one mint), a send-once not counted. */
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_send_prepare(&TA, port, JN_MAKE_SEND_ONCE, &slot, &temp) == JN_OK);
    __jn_send_done(&TA, port, JN_MAKE_SEND_ONCE, slot, temp, 0);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_OK && ms == 3u);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 6u, &ms) == JN_INVALID_NAME); /* other: none */
    JT_CHECK(__jn_mscount_by_badge(&TA, set + 1u, 5u, &ms) == JN_INVALID_NAME);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 0u, &ms) == JN_INVALID_NAME);
    JT_CHECK(__jn_deallocate(&TA, port) == JN_OK && __jn_deallocate(&TA, port) == JN_OK);
    JT_CHECK(agree());
    /* B's goes: the firing, and the count as it was taken. */
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, got) == JN_OK);
    cur = A;
    joist_badge q = 0;
    JT_CHECK(joist_nosenders_next(&k, A, set, &q) == JOIST_OK && q == 5u);
    JT_CHECK(__jn_mscount_by_badge(&TA, __jn_recv_slot(&TA, port), q, &ms) == JN_OK && ms == 3u);
    /* A right made since counts past it (libports then ignores the firing). */
    JT_CHECK(__jn_send_prepare(&TA, port, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    got = give_to_b(slot);
    JT_REQUIRE(got != 0);
    __jn_send_done(&TA, port, JN_MAKE_SEND, slot, temp, 1);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_OK && ms == 4u);
    /* Gone again, and a right made before the queue is read: the firing
     * is taken back (I4), the count past it. */
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, got) == JN_OK);
    cur = A;
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(joist_nosenders_next(&k, A, set, &q) == JOIST_OK && q == 0);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_OK && ms == 5u);
    /* A refused make-send counts nothing. */
    JT_CHECK(__jn_mod_refs(&TA, port, JN_RIGHT_SEND, (int)JN_MAX_REFS - 1) == JN_OK);
    JT_CHECK(__jn_insert_right(&TA, port, port, JN_MAKE_SEND) == JN_UREFS_OVERFLOW);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_OK && ms == 5u);
    /* Its receive right gone: no count, and a new right there starts at 0. */
    JT_CHECK(__jn_destroy(&TA, port) == JN_OK);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, 5u, &ms) == JN_INVALID_NAME);
    JT_CHECK(agree());
    /* A port with its own endpoint, found by that endpoint. */
    uint32_t lone;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &lone) == JN_OK);
    JT_CHECK(TA.e[lone].mscount == 0u);
    JT_CHECK(__jn_insert_right(&TA, lone, lone, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_mscount_by_badge(&TA, __jn_recv_slot(&TA, lone), __jn_badge(&TA, lone), &ms) == JN_OK &&
             ms == 1u);
    JT_CHECK(__jn_mscount_by_badge(&TA, set, __jn_badge(&TA, lone), &ms) == JN_INVALID_NAME);
    JT_CHECK(agree());
}

JT_TEST(names_standalone_port)
{
    setup();
    uint32_t port, slot;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &port) == JN_OK);
    JT_CHECK(__jn_recv_slot(&TA, port) == 0); /* made at its first send right */
    JT_CHECK(__jn_send_prepare(&TA, port, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    uint32_t ep = __jn_recv_slot(&TA, port);
    JT_CHECK(ep != 0 && TA.e[ep].kind == JN_HIDDEN);
    uint32_t got = give_to_b(slot);
    JT_REQUIRE(got != 0);
    __jn_send_done(&TA, port, JN_MAKE_SEND, slot, temp, 1);
    JT_CHECK(agree());
    /* Its receive right destroyed: its own endpoint dies, B's calls fail. */
    JT_CHECK(__jn_destroy(&TA, port) == JN_OK);
    JT_CHECK(TA.e[ep].kind == JN_FREE);
    struct joist_cap c;
    JT_CHECK(joist_cap_read(&k, B, got, &c) == JOIST_OK);
    JT_CHECK(k.obj[c.obj - 1u].type == JOIST_OBJ_ENDPOINT && k.obj[c.obj - 1u].dead);
    JT_CHECK(agree());
}

JT_TEST(names_refusals)
{
    setup();
    uint32_t r, s, refs, slot;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &r) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &s) == JN_OK);
    JT_CHECK(__jn_allocate(&TA, JN_RIGHT_SEND, &slot) == JN_INVALID_VALUE);
    JT_CHECK(__jn_deallocate(&TA, 0) == JN_INVALID_NAME);
    JT_CHECK(__jn_deallocate(&TA, JN_NAMES) == JN_INVALID_NAME);
    JT_CHECK(__jn_deallocate(&TA, s) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_mod_refs(&TA, r, JN_RIGHT_SEND, 1) == JN_INVALID_RIGHT); /* no send right */
    JT_CHECK(__jn_mod_refs(&TA, r, JN_RIGHT_RECEIVE, 1) == JN_INVALID_VALUE);
    JT_CHECK(__jn_mod_refs(&TA, s, JN_RIGHT_RECEIVE, -1) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_move_member(&TA, s, s) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_move_member(&TA, r, r) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_insert_right(&TA, r + 1u, r, JN_MAKE_SEND) == JN_INVALID_VALUE);
    JT_CHECK(__jn_insert_right(&TA, r + 1u, r, JN_COPY_SEND) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_send_prepare(&TA, s, JN_MAKE_SEND, &slot, &temp) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_set_payload(&TA, r, 1ull << 62) == JN_INVALID_RIGHT); /* the counter's range */
    JT_CHECK(__jn_set_payload(&TA, r, (1ull << 63) - 1u) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_set_payload(&TA, r, 1ull << 63 | 5u) == JN_OK); /* past it: a pager's alias */
    JT_CHECK(__jn_set_payload(&TA, r, 0) == JN_OK);
    /* References at their limit. */
    JT_REQUIRE(__jn_insert_right(&TA, r, r, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_mod_refs(&TA, r, JN_RIGHT_SEND, (int)JN_MAX_REFS) == JN_UREFS_OVERFLOW);
    JT_CHECK(__jn_mod_refs(&TA, r, JN_RIGHT_SEND, (int)JN_MAX_REFS - 1) == JN_OK);
    JT_CHECK(__jn_insert_right(&TA, r, r, JN_MAKE_SEND) == JN_UREFS_OVERFLOW);
    JT_CHECK(__jn_get_refs(&TA, r, JN_RIGHT_SEND, &refs) == JN_OK && refs == JN_MAX_REFS);
    JT_CHECK(agree());
    /* Fixed names: references not counted, never deleted. */
    JT_CHECK(__jn_deallocate(&TA, A_TASK_B) == JN_OK && __jn_destroy(&TA, A_TASK_B) == JN_OK);
    struct joist_cap c;
    JT_CHECK(joist_cap_read(&k, A, A_TASK_B, &c) == JOIST_OK);
    JT_CHECK(agree());
}

JT_TEST(names_fill_the_space)
{
    setup();
    /* Every name taken, the second leaf grown on the way; then none. */
    uint32_t n, count = 0;
    while (__jn_allocate(&TA, JN_RIGHT_DEAD_NAME, &n) == JN_OK) {
        count++;
    }
    JT_CHECK(count == JN_NAMES - A_FIXED);
    JT_CHECK(TA.leaves == (1ull << JN_LEAVES) - 1u);
    JT_CHECK(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &n) == JN_NO_SPACE);
    JT_CHECK(agree());
    JT_CHECK(__jn_deallocate(&TA, 70) == JN_OK);
    JT_CHECK(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &n) == JN_OK && n == 70);
    JT_CHECK(agree());
}

/* The property test: seeded sequences of every operation on A (and
 * transfers to B), the agreement checked after each, a refusal checked to
 * change nothing. */
static uint64_t rng;
static uint64_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

static struct jn_table snap_t;
static struct joist_cap snap_c[JN_NAMES];
static joist_err snap_r[JN_NAMES];
static void snapshot(void)
{
    snap_t = TA;
    for (uint32_t n = 0; n < JN_NAMES; n++) {
        snap_r[n] = joist_cap_read(&k, A, n, &snap_c[n]);
    }
}
static int unchanged(void)
{
    if (memcmp(&snap_t, &TA, sizeof TA) != 0) {
        return 0;
    }
    for (uint32_t n = 0; n < JN_NAMES; n++) {
        struct joist_cap c;
        joist_err r = joist_cap_read(&k, A, n, &c);
        if (r != snap_r[n] || (r == JOIST_OK && memcmp(&c, &snap_c[n], sizeof c) != 0)) {
            return 0;
        }
    }
    return 1;
}

/* Two ports of one set with no payload: each its own badge from the
 * counter (the property test seldom has two minted ports in one set). */
/* mach_reply_port's names: nothing in the space, a receive right to
 * mach_port_type, gone by mod_refs or destroy, refused for anything else. */
JT_TEST(names_reply)
{
    setup();
    uint32_t r1, r2, set, type, refs, slot;
    int temp;
    JT_REQUIRE(__jn_reply_name(&TA, &r1) == JN_OK && __jn_reply_name(&TA, &r2) == JN_OK);
    JT_CHECK(r1 >= A_FIXED && r1 != r2);
    JT_CHECK(__jn_type(&TA, r1, &type) == JN_OK && type == JN_TYPE_RECEIVE);
    JT_CHECK(__jn_get_refs(&TA, r1, JN_RIGHT_RECEIVE, &refs) == JN_OK && refs == 1);
    JT_CHECK(__jn_get_refs(&TA, r1, JN_RIGHT_SEND, &refs) == JN_OK && refs == 0);
    JT_CHECK(agree());
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    snapshot();
    JT_CHECK(__jn_deallocate(&TA, r1) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_insert_right(&TA, r1, r1, JN_MAKE_SEND) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_move_member(&TA, r1, set) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_set_payload(&TA, r1, 0x1000) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_send_prepare(&TA, r1, JN_MAKE_SEND, &slot, &temp) != JN_OK);
    JT_CHECK(__jn_mod_refs(&TA, r1, JN_RIGHT_SEND, 1) == JN_INVALID_RIGHT);
    JT_CHECK(__jn_mod_refs(&TA, r1, JN_RIGHT_RECEIVE, -2) == JN_INVALID_VALUE);
    JT_CHECK(__jn_mod_refs(&TA, r1, JN_RIGHT_RECEIVE, 0) == JN_OK);
    JT_CHECK(__jn_recv_slot(&TA, r1) == 0 && __jn_badge(&TA, r1) == 0);
    JT_CHECK(unchanged());
    JT_CHECK(__jn_mod_refs(&TA, r1, JN_RIGHT_RECEIVE, -1) == JN_OK);
    JT_CHECK(__jn_type(&TA, r1, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_destroy(&TA, r2) == JN_OK);
    JT_CHECK(__jn_type(&TA, r2, &type) == JN_INVALID_NAME);
    JT_CHECK(agree());
}

JT_TEST(names_badges_distinct)
{
    setup();
    uint32_t set, p1, p2, p3;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &p1) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &p2) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &p3) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TA, p1, set) == JN_OK && __jn_move_member(&TA, p2, set) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TA, p3, set) == JN_OK);
    JT_CHECK(__jn_insert_right(&TA, p1, p1, JN_MAKE_SEND) == JN_OK);
    uint32_t slot;
    int temp;
    JT_CHECK(__jn_send_prepare(&TA, p2, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    __jn_send_done(&TA, p2, JN_MAKE_SEND, slot, temp, 0);
    JT_CHECK(__jn_insert_right(&TA, p3, p3, JN_MAKE_SEND) == JN_OK);
    uint64_t b1 = __jn_badge(&TA, p1), b2 = __jn_badge(&TA, p2), b3 = __jn_badge(&TA, p3);
    JT_CHECK(b1 != 0 && b2 != 0 && b3 != 0);
    JT_CHECK(b1 != b2 && b1 != b3 && b2 != b3);
    JT_CHECK(agree());
}

/* A mint the kernel refuses (the model's no-senders accounts all taken,
 * JOIST_MAX_BADGE_ACCTS) after the badge was fixed and, for a port in no
 * set, its endpoint made: make_send and send_prepare put everything back. */
JT_TEST(names_mint_refused_undone)
{
    setup();
    uint32_t set, p, in_set, alone, slot;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    unsigned minted = 0;
    for (;;) {
        JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &p) == JN_OK);
        JT_REQUIRE(__jn_move_member(&TA, p, set) == JN_OK);
        int r = __jn_insert_right(&TA, p, p, JN_MAKE_SEND);
        if (r != JN_OK) {
            JT_CHECK(r == JN_RESOURCE_SHORTAGE);
            break;
        }
        JT_REQUIRE(++minted <= JOIST_MAX_BADGE_ACCTS);
    }
    JT_CHECK(minted > 0);
    in_set = p; /* refused: not minted */
    JT_CHECK(__jn_badge(&TA, in_set) == 0 && TA.e[in_set].minted == 0);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &alone) == JN_OK);
    JT_CHECK(agree());
    uint32_t which[2] = {in_set, alone};
    for (unsigned i = 0; i < 2u; i++) {
        snapshot();
        JT_CHECK(__jn_insert_right(&TA, which[i], which[i], JN_MAKE_SEND) == JN_RESOURCE_SHORTAGE);
        JT_CHECK(unchanged());
        JT_CHECK(__jn_send_prepare(&TA, which[i], JN_MAKE_SEND, &slot, &temp) == JN_RESOURCE_SHORTAGE);
        JT_CHECK(unchanged());
        JT_CHECK(agree());
    }
    /* An account freed: the port in the set mints now, a badge of its own. */
    uint32_t first = 0;
    for (uint32_t n = A_FIXED; n < JN_NAMES && first == 0; n++) {
        if (TA.e[n].kind == JN_RECEIVE && TA.e[n].refs > 0) {
            first = n;
        }
    }
    JT_REQUIRE(first != 0);
    JT_CHECK(__jn_deallocate(&TA, first) == JN_OK); /* the account fires, unbound: freed */
    JT_CHECK(__jn_insert_right(&TA, in_set, in_set, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_badge(&TA, in_set) != __jn_badge(&TA, first));
    JT_CHECK(agree());
}

/* ---- one name per port (Phase 7 step 4, part 2) ---- */

/* A port's key: the identity of the endpoint its receive right is on, and
 * its badge. */
static uint64_t port_ident(const struct jn_table *t, joist_cspace cs, uint32_t port)
{
    return ident_of(cs, __jn_recv_slot(t, port));
}

/* A send right made from A's receive right PORT (DISP, MAKE_SEND or
 * MAKE_SEND_ONCE) given to B with MASK, as a message carries it: the name
 * B's table gives it, or 0. */
static uint32_t send_port_to_b(uint32_t port, int disp, joist_rights mask)
{
    uint32_t slot;
    int temp;
    cur = A;
    if (__jn_send_prepare(&TA, port, disp, &slot, &temp) != JN_OK) {
        return 0;
    }
    uint32_t got = give_to_b_mask(slot, mask);
    __jn_send_done(&TA, port, disp, slot, temp, got != 0);
    return got;
}

/* A port in A's set SET with payload PAYLOAD. */
static uint32_t port_in(uint32_t set, uint64_t payload)
{
    uint32_t p = 0;
    if (__jn_allocate(&TA, JN_RIGHT_RECEIVE, &p) != JN_OK || __jn_move_member(&TA, p, set) != JN_OK ||
        __jn_set_payload(&TA, p, payload) != JN_OK) {
        jt_fail(__FILE__, __LINE__, "a port in a set, as libports makes one", 1);
    }
    return p;
}

/* Item 1, a send right: two that arrive separately, or in one message,
 * are one name with two references; the badge and the identity are each
 * half of the key. */
JT_TEST(names_one_name_per_port)
{
    setup();
    uint32_t set, set2, refs, type;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set2) == JN_OK);
    uint32_t p = port_in(set, 0x5000u), q = port_in(set, 0x6000u), p2 = port_in(set2, 0x5000u);
    uint32_t n1 = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    uint32_t n2 = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(n1 != 0);
    JT_CHECK(n2 == n1);
    JT_CHECK(__jn_get_refs(&TB, n1, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    JT_CHECK(__jn_type(&TB, n1, &type) == JN_OK && type == JN_TYPE_SEND);
    JT_CHECK(__jn_key_name(&TB, port_ident(&TA, A, p), 0x5000u) == n1);
    JT_CHECK(agree()); /* the second landing slot given back, empty */
    /* Another badge on the same endpoint: another port, another name. */
    uint32_t nq = send_port_to_b(q, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(nq != 0 && nq != n1);
    /* The same badge on another endpoint: another port too. */
    uint32_t np2 = send_port_to_b(p2, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(np2 != 0 && np2 != n1 && np2 != nq);
    JT_CHECK(TB.keys == 3u && TB.spares == 0u);
    JT_CHECK(agree());
    /* Two rights to one port in one message: both land, then both arrive. */
    uint32_t s1, s2, l1, l2;
    int t1, t2;
    cur = A;
    JT_REQUIRE(__jn_send_prepare(&TA, q, JN_MAKE_SEND, &s1, &t1) == JN_OK);
    JT_REQUIRE(__jn_send_prepare(&TA, q, JN_MAKE_SEND, &s2, &t2) == JN_OK);
    cur = B;
    JT_REQUIRE(__jn_landing(&TB, &l1) == JN_OK && __jn_landing(&TB, &l2) == JN_OK);
    cur = A;
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, s1, l1, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, s2, l2, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    __jn_send_done(&TA, q, JN_MAKE_SEND, s1, t1, 1);
    __jn_send_done(&TA, q, JN_MAKE_SEND, s2, t2, 1);
    cur = B;
    JT_CHECK(arrived(&TB, B, l1) == nq && arrived(&TB, B, l2) == nq);
    JT_CHECK(__jn_get_refs(&TB, nq, JN_RIGHT_SEND, &refs) == JN_OK && refs == 3);
    cur = A;
    JT_CHECK(agree());
    /* References counted down: the name and its key go at 0. */
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, n1) == JN_OK && __jn_deallocate(&TB, n1) == JN_OK);
    JT_CHECK(__jn_type(&TB, n1, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_key_name(&TB, port_ident(&TA, A, p), 0x5000u) == 0);
    JT_CHECK(TB.keys == 2u);
    /* And it comes back under a name again. */
    uint32_t n3 = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(n3 != 0 && __jn_key_name(&TB, port_ident(&TA, A, p), 0x5000u) == n3);
    JT_CHECK(agree());
}

/* Item 1, a receive right: its own port arriving (sent to itself, or a
 * server given its own port as an argument) gets its name, a send
 * reference more; the capability goes into its slot if it had none. */
JT_TEST(names_own_receive_right)
{
    setup();
    uint32_t set, refs, type, slot;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    uint32_t p = port_in(set, 0x7000u);
    /* A right made into a message to itself (no send right of its own). */
    JT_REQUIRE(__jn_send_prepare(&TA, p, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    uint32_t got = arrive_in_a(slot, JOIST_R_SEND | JOIST_R_GRANT, 0);
    __jn_send_done(&TA, p, JN_MAKE_SEND, slot, temp, 1);
    JT_CHECK(got == p);
    JT_CHECK(__jn_type(&TA, p, &type) == JN_OK && type == (JN_TYPE_SEND | JN_TYPE_RECEIVE));
    JT_CHECK(__jn_get_refs(&TA, p, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(agree()); /* the capability in p's own slot, the landed one gone */
    /* Again: one reference more. */
    JT_CHECK(arrive_in_a(set, JOIST_R_SEND | JOIST_R_GRANT, 0x7000u) == p);
    JT_CHECK(__jn_get_refs(&TA, p, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    /* A send-once right to it (no GRANT): a name of its own, not the
     * receive right's; p's references and its slot's capability as they
     * were. */
    struct joist_cap c0, c1;
    JT_REQUIRE(joist_cap_read(&k, A, p, &c0) == JOIST_OK);
    uint32_t so = arrive_in_a(set, JOIST_R_SEND, 0x7000u);
    JT_CHECK(so != 0 && so != p);
    JT_CHECK(__jn_type(&TA, so, &type) == JN_OK && type == JN_TYPE_SEND);
    JT_CHECK(__jn_get_refs(&TA, so, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(__jn_get_refs(&TA, p, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    JT_CHECK(joist_cap_read(&k, A, p, &c1) == JOIST_OK && memcmp(&c0, &c1, sizeof c0) == 0);
    JT_CHECK(c1.rights == (JOIST_R_SEND | JOIST_R_GRANT));
    JT_CHECK(TA.e[so].ident == 0 && __jn_key_name(&TA, port_ident(&TA, A, p), 0x7000u) == p);
    JT_CHECK(TA.keys == 1u && TA.spares == 0u);
    JT_CHECK(agree());
    /* Its send right given up: the receive right keeps its key, and the
     * send-once right its name. */
    JT_CHECK(__jn_mod_refs(&TA, p, JN_RIGHT_SEND, -2) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, port_ident(&TA, A, p), 0x7000u) == p);
    JT_CHECK(__jn_type(&TA, so, &type) == JN_OK && type == JN_TYPE_SEND);
    /* A send-once right first now, the receive right with no send right:
     * still a name of its own; the receive right's slot stays empty and
     * it gains no send right. */
    uint32_t so2 = arrive_in_a(set, JOIST_R_SEND, 0x7000u);
    JT_CHECK(so2 != 0 && so2 != p && so2 != so);
    JT_CHECK(__jn_type(&TA, p, &type) == JN_OK && type == JN_TYPE_RECEIVE);
    JT_CHECK(joist_cap_read(&k, A, p, &c1) != JOIST_OK);
    JT_CHECK(agree());
    /* A send right then: the receive right's name, as before. */
    JT_CHECK(arrive_in_a(set, JOIST_R_SEND | JOIST_R_GRANT, 0x7000u) == p);
    JT_CHECK(__jn_get_refs(&TA, p, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(joist_cap_read(&k, A, p, &c1) == JOIST_OK && c1.rights == (JOIST_R_SEND | JOIST_R_GRANT));
    /* The send-once rights end on their own. */
    JT_CHECK(__jn_deallocate(&TA, so) == JN_OK && __jn_deallocate(&TA, so2) == JN_OK);
    JT_CHECK(__jn_type(&TA, so, &type) == JN_INVALID_NAME && __jn_type(&TA, so2, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_get_refs(&TA, p, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(__jn_key_name(&TA, port_ident(&TA, A, p), 0x7000u) == p && TA.keys == 1u);
    JT_CHECK(agree());
    /* A port with its own endpoint (in no set). */
    uint32_t lone;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &lone) == JN_OK);
    JT_REQUIRE(__jn_insert_right(&TA, lone, lone, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(arrive_in_a(lone, JOIST_R_SEND | JOIST_R_GRANT, 0) == lone);
    JT_CHECK(__jn_get_refs(&TA, lone, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    JT_CHECK(__jn_key_name(&TA, port_ident(&TA, A, lone), __jn_badge(&TA, lone)) == lone);
    JT_CHECK(agree());
    /* A send right B holds, sent back to A, is A's receive right's name. */
    uint32_t nb = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(nb != 0);
    JT_CHECK(arrive_in_a(set, JOIST_R_SEND | JOIST_R_GRANT, 0x7000u) == p);
    JT_CHECK(__jn_get_refs(&TA, p, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    /* The receive right destroyed: a dead name, its key gone. */
    JT_CHECK(__jn_mod_refs(&TA, p, JN_RIGHT_RECEIVE, -1) == JN_OK);
    JT_CHECK(__jn_type(&TA, p, &type) == JN_OK && type == JN_TYPE_DEAD_NAME);
    JT_CHECK(__jn_key_name(&TA, ident_of(A, set), 0x7000u) == 0);
    JT_CHECK(agree());
    JT_CHECK(__jn_destroy(&TA, lone) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, TA.e[lone].ident, 0) == 0 && TA.keys == 0u);
    JT_CHECK(agree());
}

/* Item 7: a badge used again on one endpoint is the same key. A right to
 * the destroyed port, arriving, has a name of its own; a new port given
 * the old badge takes the key (the old right's name a spare), and what
 * arrives then is the new port's. */
JT_TEST(names_badge_reused)
{
    setup();
    uint32_t set, type, refs;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    uint32_t p = port_in(set, 0x7100u);
    JT_REQUIRE(__jn_insert_right(&TA, p, p, JN_MAKE_SEND) == JN_OK);
    uint32_t nb = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(nb != 0);
    JT_CHECK(__jn_destroy(&TA, p) == JN_OK);
    /* B's right comes back: a send right of its own in A, with the key. */
    uint32_t old = arrive_in_a(set, JOIST_R_SEND | JOIST_R_GRANT, 0x7100u);
    JT_REQUIRE(old != 0);
    JT_CHECK(__jn_type(&TA, old, &type) == JN_OK && type == JN_TYPE_SEND);
    JT_CHECK(__jn_key_name(&TA, ident_of(A, set), 0x7100u) == old);
    JT_CHECK(agree());
    /* A new port, the old payload (libports' pointer reused). */
    uint32_t p2 = port_in(set, 0x7100u);
    JT_CHECK(TA.keys == 1u && TA.spares == 0u);
    JT_CHECK(__jn_insert_right(&TA, p2, p2, JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, ident_of(A, set), 0x7100u) == p2);
    JT_CHECK(TA.keys == 1u && TA.spares == 1u);
    JT_CHECK(agree());
    /* What arrives now is p2's (the kernel can't tell the two apart). */
    JT_CHECK(arrive_in_a(set, JOIST_R_SEND | JOIST_R_GRANT, 0x7100u) == p2);
    JT_CHECK(__jn_get_refs(&TA, p2, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    /* The spare under the key's name: one more reference there; under any
     * other, refused. */
    JT_CHECK(__jn_insert_right(&TA, p2 + 1u == old ? p2 + 2u : p2 + 1u, old, JN_COPY_SEND) == JN_RIGHT_EXISTS);
    JT_CHECK(__jn_insert_right(&TA, p2, old, JN_MOVE_SEND) == JN_OK);
    JT_CHECK(__jn_type(&TA, old, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_get_refs(&TA, p2, JN_RIGHT_SEND, &refs) == JN_OK && refs == 3);
    JT_CHECK(TA.keys == 1u && TA.spares == 0u);
    JT_CHECK(agree());
    /* B's name: one for both, as the kernel delivers both to one place. */
    JT_CHECK(send_port_to_b(p2, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT) == nb);
    JT_CHECK(agree());
}

/* Item 2: only a capability with SEND and GRANT has a key. A send-once
 * right (SEND alone) and a send right to one port are two names, whichever
 * comes first; each has its own references and its own end; no arrival
 * changes the capability a kept name's slot holds. */
JT_TEST(names_send_once_own_name)
{
    setup();
    uint32_t set, refs, type;
    struct joist_cap c, c0;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    /* The send-once right first. */
    uint32_t p = port_in(set, 0x8000u);
    uint64_t id = ident_of(A, set);
    uint32_t o = send_port_to_b(p, JN_MAKE_SEND_ONCE, JOIST_R_SEND);
    JT_REQUIRE(o != 0);
    JT_CHECK(joist_cap_read(&k, B, o, &c0) == JOIST_OK && c0.rights == JOIST_R_SEND);
    JT_CHECK(TB.e[o].ident == 0 && TB.keys == 0u && __jn_key_name(&TB, id, 0x8000u) == 0);
    uint32_t n = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(n != 0);
    JT_CHECK(n != o);
    JT_CHECK(__jn_key_name(&TB, id, 0x8000u) == n && TB.keys == 1u && TB.spares == 0u);
    /* The send-once right's slot: as it landed, SEND alone. */
    JT_CHECK(joist_cap_read(&k, B, o, &c) == JOIST_OK && memcmp(&c, &c0, sizeof c) == 0);
    JT_CHECK(joist_cap_read(&k, B, n, &c0) == JOIST_OK && c0.rights == (JOIST_R_SEND | JOIST_R_GRANT));
    JT_CHECK(agree());
    /* Another send-once right: a third name; another send right: n's. */
    uint32_t o2 = send_port_to_b(p, JN_MAKE_SEND_ONCE, JOIST_R_SEND);
    JT_CHECK(o2 != 0 && o2 != o && o2 != n);
    JT_CHECK(send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT) == n);
    JT_CHECK(joist_cap_read(&k, B, n, &c) == JOIST_OK && memcmp(&c, &c0, sizeof c) == 0);
    JT_CHECK(__jn_get_refs(&TB, n, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    JT_CHECK(__jn_get_refs(&TB, o, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(__jn_get_refs(&TB, o2, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(TB.keys == 1u && TB.spares == 0u);
    JT_CHECK(agree());
    /* Each ends on its own: the send-once right's name goes, the send
     * right's stays with its references and its capability; then the
     * other way. */
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, o) == JN_OK);
    JT_CHECK(__jn_type(&TB, o, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_get_refs(&TB, n, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    JT_CHECK(joist_cap_read(&k, B, n, &c) == JOIST_OK && memcmp(&c, &c0, sizeof c) == 0);
    JT_CHECK(__jn_key_name(&TB, id, 0x8000u) == n);
    JT_CHECK(__jn_mod_refs(&TB, n, JN_RIGHT_SEND, -2) == JN_OK);
    JT_CHECK(__jn_type(&TB, n, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_key_name(&TB, id, 0x8000u) == 0 && TB.keys == 0u);
    JT_CHECK(__jn_type(&TB, o2, &type) == JN_OK && type == JN_TYPE_SEND);
    JT_CHECK(joist_cap_read(&k, B, o2, &c) == JOIST_OK && c.rights == JOIST_R_SEND);
    /* The send-once right left never becomes the key's name (it is no
     * spare): a send right arriving now gets a new one. */
    cur = A;
    uint32_t n2 = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(n2 != 0 && n2 != o2 && __jn_key_name(&TB, id, 0x8000u) == n2);
    JT_CHECK(agree());
    /* The send right first (another port). */
    uint32_t q = port_in(set, 0x8100u);
    uint32_t m = send_port_to_b(q, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(m != 0);
    JT_CHECK(joist_cap_read(&k, B, m, &c0) == JOIST_OK && c0.rights == (JOIST_R_SEND | JOIST_R_GRANT));
    uint32_t mo = send_port_to_b(q, JN_MAKE_SEND_ONCE, JOIST_R_SEND);
    JT_CHECK(mo != 0 && mo != m);
    JT_CHECK(joist_cap_read(&k, B, m, &c) == JOIST_OK && memcmp(&c, &c0, sizeof c) == 0);
    JT_CHECK(joist_cap_read(&k, B, mo, &c) == JOIST_OK && c.rights == JOIST_R_SEND);
    JT_CHECK(__jn_get_refs(&TB, m, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(__jn_get_refs(&TB, mo, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    JT_CHECK(TB.e[mo].ident == 0 && __jn_key_name(&TB, id, 0x8100u) == m);
    JT_CHECK(agree());
    /* The send right ends first here; the send-once right stays, and
     * works under its own name (a copy of it under its own name is a
     * reference more). */
    cur = B;
    JT_CHECK(__jn_destroy(&TB, m) == JN_OK);
    JT_CHECK(__jn_key_name(&TB, id, 0x8100u) == 0);
    JT_CHECK(joist_cap_read(&k, B, mo, &c) == JOIST_OK && c.rights == JOIST_R_SEND);
    JT_CHECK(__jn_insert_right(&TB, mo, mo, JN_COPY_SEND) == JN_OK);
    JT_CHECK(__jn_get_refs(&TB, mo, JN_RIGHT_SEND, &refs) == JN_OK && refs == 2);
    JT_CHECK(__jn_deallocate(&TB, mo) == JN_OK && __jn_deallocate(&TB, mo) == JN_OK);
    JT_CHECK(__jn_type(&TB, mo, &type) == JN_INVALID_NAME);
    cur = A;
    JT_CHECK(agree());
}

/* The fixed names: read once at start-up, their keys entered, by the same
 * rule as a right that arrives: one given without GRANT has no key, two
 * given one port with SEND and GRANT are the key's name (the first) and a
 * spare. A right arriving for the port takes the key's name, no references
 * counted, no slot changed; one without GRANT a name of its own; a
 * capability that is no endpoint (a notification) has no key. */
JT_TEST(names_fixed)
{
    setup();
    uint32_t set, slot, refs, type;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    uint32_t p = port_in(set, 0x9000u);
    JT_REQUIRE(__jn_send_prepare(&TA, p, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 1, JOIST_R_SEND) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 2, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 3, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    __jn_send_done(&TA, p, JN_MAKE_SEND, slot, temp, 1);
    JT_REQUIRE(joist_obj_create(&k, A, JOIST_OBJ_NOTIFICATION, A_NOTE) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, A_NOTE, 4, JOIST_R_SEND) == JOIST_OK);
    cur = B;
    __jn_init(&TB, 5);
    cur = A;
    uint64_t id = port_ident(&TA, A, p);
    /* Name 1 (no GRANT): no key. Names 2 and 3: the key's name, a spare. */
    JT_CHECK(__jn_key_name(&TB, id, 0x9000u) == 2u && TB.keys == 1u && TB.spares == 1u);
    JT_CHECK(TB.e[1].ident == 0 && TB.e[2].ident == id && TB.e[3].ident == id && TB.e[4].ident == 0);
    JT_CHECK(agree());
    /* It arrives with GRANT: name 2, the landed slot gone, no slot of the
     * fixed names changed. */
    struct joist_cap c;
    JT_CHECK(send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT) == 2u);
    JT_CHECK(joist_cap_read(&k, B, 1, &c) == JOIST_OK && c.rights == JOIST_R_SEND);
    JT_CHECK(joist_cap_read(&k, B, 2, &c) == JOIST_OK && c.rights == (JOIST_R_SEND | JOIST_R_GRANT));
    JT_CHECK(__jn_get_refs(&TB, 2, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    /* Without GRANT: a name of its own, neither 1 nor 2. */
    uint32_t o = send_port_to_b(p, JN_MAKE_SEND_ONCE, JOIST_R_SEND);
    JT_CHECK(o >= 5u && TB.e[o].ident == 0 && TB.keys == 1u && TB.spares == 1u);
    JT_CHECK(agree());
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, o) == JN_OK && __jn_type(&TB, o, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_deallocate(&TB, 2) == JN_OK && __jn_destroy(&TB, 2) == JN_OK);
    JT_CHECK(__jn_insert_right(&TB, 2, 3, JN_COPY_SEND) == JN_OK); /* the spare into the key's name */
    JT_CHECK(__jn_insert_right(&TB, 9, 2, JN_COPY_SEND) == JN_RIGHT_EXISTS);
    JT_CHECK(__jn_insert_right(&TB, 9, 3, JN_COPY_SEND) == JN_RIGHT_EXISTS);
    /* The fixed name with no key under another name: a copy, no key. */
    JT_CHECK(__jn_insert_right(&TB, 9, 1, JN_COPY_SEND) == JN_OK);
    JT_CHECK(TB.e[9].kind == JN_SEND && TB.e[9].ident == 0 && TB.keys == 1u && TB.spares == 1u);
    cur = A;
    JT_CHECK(joist_cap_read(&k, B, 2, &c) == JOIST_OK);
    JT_CHECK(agree());
}

/* exec (Phase 7 step 7, the design's item 6): the names the start-up
 * block's arrays give a new program. Below the fixed ones nothing changes;
 * past them each is an ordinary send right with as many references as the
 * arrays name it, deleted with its last one, so that its server sees its
 * last sender go. */
JT_TEST(names_inherited)
{
    setup();
    uint32_t set, slot, refs, type;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(joist_obj_create(&k, A, JOIST_OBJ_NOTIFICATION, A_NOTE) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, A, A_NOTE, A_SIG, JOIST_R_SEND, 1) == JOIST_OK);
    JT_REQUIRE(joist_bind_nosenders(&k, A, set, A_SIG) == JOIST_OK);
    uint32_t p = port_in(set, 0x9000u), q = port_in(set, 0x9100u), r = port_in(set, 0x9200u);
    /* What the starter (A) puts in the new task (B): port p in a start-up
     * slot (3) and in slot 20; q in 21 and, a second slot, 30; r without
     * GRANT in 22; a proof of a task in 23; p again in leaf 1, slot
     * JN_LEAF + 6, which it grew. */
    /* (Before it grew: a name in a leaf the space hasn't is nothing.) */
    cur = B;
    __jn_init(&TB, 5);
    uint32_t early[] = {JN_LEAF + 6u};
    JT_CHECK(__jn_inherit(&TB, early, 1) == JN_OK && early[0] == 0 && TB.e[JN_LEAF + 6u].kind == JN_FREE &&
             TB.leaves == 1u);
    cur = A;
    JT_REQUIRE(joist_cspace_grow(&k, B, 1) == JOIST_OK);
    JT_REQUIRE(__jn_send_prepare(&TA, p, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 3, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 20, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    __jn_send_done(&TA, p, JN_MAKE_SEND, slot, temp, 1);
    JT_REQUIRE(__jn_send_prepare(&TA, q, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 21, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 30, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, JN_LEAF + 6u, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    __jn_send_done(&TA, q, JN_MAKE_SEND, slot, temp, 1);
    JT_REQUIRE(__jn_send_prepare(&TA, r, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 22, JOIST_R_SEND) == JOIST_OK);
    __jn_send_done(&TA, r, JN_MAKE_SEND, slot, temp, 1);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, A_TASK_B, 23, JOIST_R_GRANT) == JOIST_OK);
    cur = B;
    __jn_init(&TB, 5);
    /* The descriptor table: 20 three times (a descriptor dup'ed twice),
     * null and dead entries, 22, the leaf-1 slot. The init ports: the
     * start-up name 3, 21, 20 once more, 23, 30, a slot that holds nothing
     * (40), names past the table. */
    uint32_t dt[] = {20, 0, 20, ~0u, 22, JN_LEAF + 6u, 20};
    uint32_t pa[] = {3, 21, 20, 23, 30, 40, JN_NAMES, JN_NAMES + 7u, 0x7fffffffu};
    JT_CHECK(__jn_inherit(&TB, dt, 7) == JN_OK && __jn_inherit(&TB, pa, 9) == JN_OK);
    static const uint32_t dt_want[] = {20, 0, 20, ~0u, 22, JN_LEAF + 6u, 20};
    static const uint32_t pa_want[] = {3, 21, 20, 23, 30, 0, 0, 0, 0};
    JT_CHECK(memcmp(dt, dt_want, sizeof dt) == 0 && memcmp(pa, pa_want, sizeof pa) == 0);
    JT_CHECK(TB.e[3].kind == JN_FIXED && TB.e[3].refs == 0);
    JT_CHECK(TB.e[20].kind == JN_SEND && TB.e[20].refs == 4u);
    JT_CHECK(TB.e[21].kind == JN_SEND && TB.e[21].refs == 1u && TB.e[30].kind == JN_SEND && TB.e[30].refs == 1u);
    JT_CHECK(TB.e[22].kind == JN_SEND && TB.e[22].refs == 1u && TB.e[22].ident == 0);
    JT_CHECK(TB.e[23].kind == JN_SEND && TB.e[23].refs == 1u && TB.e[23].ident == 0);
    JT_CHECK(TB.e[JN_LEAF + 6u].kind == JN_SEND && TB.e[JN_LEAF + 6u].refs == 1u && TB.leaves == 3u);
    JT_CHECK(TB.e[40].kind == JN_FREE);
    /* Keys: p's name is the start-up one (3), 20 its spare; q's is the
     * first the arrays named (the leaf-1 slot), 21 and 30 its spares. */
    uint64_t id = port_ident(&TA, A, p);
    JT_CHECK(__jn_key_name(&TB, id, 0x9000u) == 3u && TB.e[20].ident == id && TB.e[20].badge == 0x9000u);
    JT_CHECK(__jn_key_name(&TB, id, 0x9100u) == JN_LEAF + 6u && TB.e[30].ident == id && TB.e[21].ident == id &&
             TB.keys == 2u && TB.spares == 3u);
    JT_CHECK(__jn_type(&TB, 20, &type) == JN_OK && type == JN_TYPE_SEND);
    JT_CHECK(__jn_get_refs(&TB, 20, JN_RIGHT_SEND, &refs) == JN_OK && refs == 4u);
    cur = A;
    JT_CHECK(agree());
    /* Names the table gives from now on are none of them. */
    cur = B;
    for (unsigned i = 0; i < 40; i++) {
        uint32_t nm = 0;
        JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_DEAD_NAME, &nm) == JN_OK);
        JT_CHECK(nm >= 5u && nm != 20u && nm != 21u && nm != 22u && nm != 23u && nm != 30u && nm != JN_LEAF + 6u);
    }
    /* A right to q that arrives is its name's, one more reference. */
    cur = A;
    JT_CHECK(send_port_to_b(q, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT) == JN_LEAF + 6u &&
             TB.e[JN_LEAF + 6u].refs == 2u);
    /* Closing: 20's capability stays until its fourth reference goes. */
    struct joist_cap c;
    cur = B;
    for (unsigned i = 0; i < 3; i++) {
        JT_CHECK(__jn_deallocate(&TB, 20) == JN_OK && joist_cap_read(&k, B, 20, &c) == JOIST_OK);
    }
    JT_CHECK(__jn_deallocate(&TB, 20) == JN_OK && joist_cap_read(&k, B, 20, &c) != JOIST_OK);
    JT_CHECK(__jn_type(&TB, 20, &type) == JN_INVALID_NAME);
    /* The start-up name is never deleted, whatever is done to it. */
    JT_CHECK(__jn_deallocate(&TB, 3) == JN_OK && __jn_deallocate(&TB, 3) == JN_OK);
    JT_CHECK(joist_cap_read(&k, B, 3, &c) == JOIST_OK);
    /* q's last sender in B: 21, 30, and both references of the leaf-1
     * slot; only then does A's set hear of it. */
    joist_badge nb = 0;
    JT_CHECK(__jn_deallocate(&TB, 21) == JN_OK && __jn_deallocate(&TB, 30) == JN_OK &&
             __jn_deallocate(&TB, JN_LEAF + 6u) == JN_OK);
    JT_CHECK(joist_cap_read(&k, B, 21, &c) != JOIST_OK && joist_cap_read(&k, B, JN_LEAF + 6u, &c) == JOIST_OK);
    JT_CHECK(joist_nosenders_next(&k, A, set, &nb) == JOIST_OK && nb == 0);
    JT_CHECK(__jn_deallocate(&TB, JN_LEAF + 6u) == JN_OK);
    JT_CHECK(joist_nosenders_next(&k, A, set, &nb) == JOIST_OK && nb == 0x9100u);
    /* r's (no GRANT): one reference, then gone, and A hears. */
    JT_CHECK(__jn_deallocate(&TB, 22) == JN_OK && joist_cap_read(&k, B, 22, &c) != JOIST_OK);
    JT_CHECK(joist_nosenders_next(&k, A, set, &nb) == JOIST_OK && nb == 0x9200u);
    cur = A;
    JT_CHECK(agree());
    /* A name that is something else already (the table was used before
     * the arrays were read): refused, that name as it was and written 0,
     * the rest taken. */
    cur = B;
    __jn_init(&TB, 5);
    uint32_t pin = 0;
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, A_TASK_B, 5, JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(__jn_pinned(&TB, &pin) == JN_OK && pin == 5u);
    uint32_t again[] = {5, 23, 5};
    JT_CHECK(__jn_inherit(&TB, again, 3) == JN_FAILURE && again[0] == 0 && again[1] == 23u && again[2] == 0);
    JT_CHECK(TB.e[5].kind == JN_FIXED && TB.e[5].refs == 0 && TB.e[23].kind == JN_SEND && TB.e[23].refs == 1u);
    /* References at their maximum: no more are counted, the entry is 0. */
    TB.e[23].refs = JN_MAX_REFS;
    uint32_t more[] = {23};
    JT_CHECK(__jn_inherit(&TB, more, 1) == JN_OK && more[0] == 0 && TB.e[23].refs == JN_MAX_REFS);
    /* A name just past the table is no entry of it: what lies after the
     * entries (the index) is neither read as one nor changed, though it
     * be made to look like a send right. */
    uint32_t keep0 = TB.index[0], keep1 = TB.index[1];
    struct jn_entry fake = {.kind = JN_SEND, .refs = 1};
    memcpy(TB.index, &fake, 8);
    uint32_t past[] = {JN_NAMES};
    JT_CHECK(__jn_inherit(&TB, past, 1) == JN_OK && past[0] == 0 && memcmp(TB.index, &fake, 8) == 0);
    TB.index[0] = keep0;
    TB.index[1] = keep1;
    cur = A;
}

/* The fallbacks: a capability with no key (not an endpoint, or more than
 * SEND and GRANT) gets a name of its own each time, as before; a right
 * arriving when its name's references are at their maximum, a name of its
 * own (a spare), which becomes the key's name when the first goes. */
JT_TEST(names_fallbacks)
{
    setup();
    uint32_t set, refs, type;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(joist_obj_create(&k, A, JOIST_OBJ_NOTIFICATION, A_NOTE) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, A, A_NOTE, A_SIG, JOIST_R_SEND | JOIST_R_GRANT, 1) == JOIST_OK);
    uint32_t a1 = give_to_b(A_SIG), a2 = give_to_b(A_SIG);
    JT_CHECK(a1 != 0 && a2 != 0 && a1 != a2);
    JT_CHECK(TB.e[a1].ident == 0 && TB.keys == 0u);
    /* An endpoint with RECV: no key (a merge would delete it). */
    uint32_t r1 = give_to_b_mask(set, JOIST_R_SEND | JOIST_R_RECV);
    uint32_t r2 = give_to_b_mask(set, JOIST_R_SEND | JOIST_R_RECV);
    JT_CHECK(r1 != 0 && r2 != 0 && r1 != r2 && TB.keys == 0u);
    /* Under another name, a capability with no key: as before. */
    cur = B;
    uint32_t other = a2 + 1u;
    while (TB.e[other].kind != JN_FREE) {
        other++;
    }
    JT_CHECK(__jn_insert_right(&TB, other, a1, JN_COPY_SEND) == JN_OK);
    JT_CHECK(__jn_deallocate(&TB, other) == JN_OK);
    cur = A;
    JT_CHECK(agree());
    /* References at their maximum. */
    uint32_t p = port_in(set, 0xa000u);
    uint32_t n = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(n != 0);
    cur = B;
    JT_REQUIRE(__jn_mod_refs(&TB, n, JN_RIGHT_SEND, (int)JN_MAX_REFS - 1) == JN_OK);
    cur = A;
    uint32_t sp = send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(sp != 0 && sp != n);
    JT_CHECK(__jn_get_refs(&TB, n, JN_RIGHT_SEND, &refs) == JN_OK && refs == JN_MAX_REFS);
    JT_CHECK(__jn_get_refs(&TB, sp, JN_RIGHT_SEND, &refs) == JN_OK && refs == 1);
    uint64_t id = port_ident(&TA, A, p);
    JT_CHECK(__jn_key_name(&TB, id, 0xa000u) == n && TB.spares == 1u);
    JT_CHECK(agree());
    /* The first goes: the spare is the key's name. */
    cur = B;
    JT_CHECK(__jn_mod_refs(&TB, n, JN_RIGHT_SEND, -(int)JN_MAX_REFS) == JN_OK);
    JT_CHECK(__jn_type(&TB, n, &type) == JN_INVALID_NAME);
    JT_CHECK(__jn_key_name(&TB, id, 0xa000u) == sp && TB.spares == 0u);
    cur = A;
    JT_CHECK(send_port_to_b(p, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT) == sp);
    JT_CHECK(agree());
    /* Two spares of one key: the first the key's name when it goes, still
     * marked (the second), then the second. */
    uint32_t q = port_in(set, 0xa100u);
    uint32_t m = send_port_to_b(q, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_REQUIRE(m != 0);
    cur = B;
    JT_REQUIRE(__jn_mod_refs(&TB, m, JN_RIGHT_SEND, (int)JN_MAX_REFS - 1) == JN_OK);
    cur = A;
    uint32_t s1 = send_port_to_b(q, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    uint32_t s2 = send_port_to_b(q, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(s1 != 0 && s2 != 0 && s1 != m && s2 != m && s1 != s2 && TB.spares == 2u && TB.e[m].spared);
    JT_CHECK(agree());
    id = port_ident(&TA, A, q);
    cur = B;
    JT_CHECK(__jn_mod_refs(&TB, m, JN_RIGHT_SEND, -(int)JN_MAX_REFS) == JN_OK);
    uint32_t k1 = __jn_key_name(&TB, id, 0xa100u);
    JT_CHECK((k1 == s1 || k1 == s2) && TB.spares == 1u && TB.e[k1].spared);
    JT_CHECK(__jn_deallocate(&TB, k1) == JN_OK);
    uint32_t k2 = __jn_key_name(&TB, id, 0xa100u);
    JT_CHECK((k2 == s1 || k2 == s2) && k2 != k1 && TB.spares == 0u);
    cur = A;
    JT_CHECK(agree());
}

/* The index after every way a name stops being one: its last reference
 * deallocated, mod_refs to 0, destroy, MOVE_SEND out; a receive right's
 * destroyed (or ended by mod_refs) with or without send references. */
JT_TEST(names_index_every_end)
{
    setup();
    uint32_t set, slot, type;
    int temp;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    uint32_t p[4];
    for (unsigned i = 0; i < 4u; i++) {
        p[i] = port_in(set, 0xb000u + i * 16u);
    }
    uint64_t id = ident_of(A, set);
    uint32_t n[4];
    for (unsigned i = 0; i < 4u; i++) {
        n[i] = send_port_to_b(p[i], JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
        JT_REQUIRE(n[i] != 0);
    }
    JT_CHECK(TB.keys == 4u && agree());
    cur = B;
    JT_CHECK(__jn_deallocate(&TB, n[0]) == JN_OK);
    JT_CHECK(__jn_key_name(&TB, id, 0xb000u) == 0 && agree());
    JT_CHECK(__jn_mod_refs(&TB, n[1], JN_RIGHT_SEND, -1) == JN_OK);
    JT_CHECK(__jn_key_name(&TB, id, 0xb010u) == 0 && agree());
    JT_CHECK(__jn_destroy(&TB, n[2]) == JN_OK);
    JT_CHECK(__jn_key_name(&TB, id, 0xb020u) == 0 && agree());
    JT_CHECK(__jn_send_prepare(&TB, n[3], JN_MOVE_SEND, &slot, &temp) == JN_OK);
    __jn_send_done(&TB, n[3], JN_MOVE_SEND, slot, temp, 1);
    JT_CHECK(__jn_key_name(&TB, id, 0xb030u) == 0 && TB.keys == 0u);
    cur = A;
    JT_CHECK(agree());
    /* A's receive rights: two with send references, two without. */
    JT_CHECK(TA.keys == 4u);
    JT_CHECK(__jn_insert_right(&TA, p[0], p[0], JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_insert_right(&TA, p[1], p[1], JN_MAKE_SEND) == JN_OK);
    JT_CHECK(__jn_mod_refs(&TA, p[0], JN_RIGHT_RECEIVE, -1) == JN_OK);
    JT_CHECK(__jn_type(&TA, p[0], &type) == JN_OK && type == JN_TYPE_DEAD_NAME);
    JT_CHECK(__jn_key_name(&TA, id, 0xb000u) == 0 && agree());
    JT_CHECK(__jn_destroy(&TA, p[1]) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, id, 0xb010u) == 0 && agree());
    JT_CHECK(__jn_mod_refs(&TA, p[2], JN_RIGHT_RECEIVE, -1) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, id, 0xb020u) == 0 && agree());
    JT_CHECK(__jn_destroy(&TA, p[3]) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, id, 0xb030u) == 0 && TA.keys == 0u && agree());
    /* The set destroyed while a minted port is in it: the port keeps its
     * key, and a right to it (another task's, delivered) still finds it. */
    uint32_t q = port_in(set, 0xc000u);
    JT_CHECK(__jn_insert_right(&TA, q, q, JN_MAKE_SEND) == JN_OK);
    uint32_t tmp = 0;
    JT_REQUIRE(__jn_landing(&TA, &tmp) == JN_OK);
    JT_REQUIRE(joist_cap_derive(&k, A, q, tmp, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_CHECK(__jn_destroy(&TA, set) == JN_OK);
    JT_CHECK(__jn_key_name(&TA, id, 0xc000u) == q);
    JT_CHECK(arrived(&TA, A, tmp) == q);
    JT_CHECK(agree());
}

#define SEEDS 300u
#define STEPS 400u

JT_TEST(names_property)
{
    unsigned refused = 0, done = 0, shared = 0, merged = 0, alone = 0;
    for (unsigned seed = 1; seed <= SEEDS; seed++) {
        setup();
        uint32_t sets[4] = {0, 0, 0, 0}; /* port sets made, for move_member */
        uint32_t recent[8] = {0};        /* names allocated, to work on */
        if (seed % 2u == 0) {
            /* Half the seeds start with a set of four ports, as a server's
             * bucket, so that two ports of one set get badges. */
            JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &sets[0]) == JN_OK);
            for (unsigned i = 0; i < 4u; i++) {
                JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_RECEIVE, &recent[i]) == JN_OK);
                JT_REQUIRE(__jn_move_member(&TA, recent[i], sets[0]) == JN_OK);
            }
        }
        rng = seed * 0x9e3779b97f4a7c15ull;
        for (unsigned step = 0; step < STEPS; step++) {
            uint32_t name = (uint32_t)(rnd() % (JN_NAMES + 2u));
            uint32_t other = (uint32_t)(rnd() % JN_NAMES);
            int delta = (int)(rnd() % 5u) - 2;
            static const int rights[] = {JN_RIGHT_SEND, JN_RIGHT_RECEIVE, JN_RIGHT_PORT_SET,
                                         JN_RIGHT_DEAD_NAME, 7};
            static const int disps[] = {JN_MAKE_SEND, JN_COPY_SEND, JN_MOVE_SEND, 3};
            int right = rights[rnd() % 5u];
            int disp = disps[rnd() % 4u];
            /* Bias towards names in use: one allocated lately, or found. */
            uint32_t lately = recent[rnd() % 8u];
            if (rnd() % 3u == 0 && lately != 0) {
                name = lately;
            } else if (rnd() % 2u) {
                for (uint32_t i = 0; i < 16u; i++) {
                    uint32_t c = A_FIXED + (uint32_t)(rnd() % (JN_NAMES - A_FIXED));
                    uint8_t kd = TA.e[c].kind;
                    if (kd != JN_FREE && kd != JN_HIDDEN && kd != JN_LANDING) {
                        name = c;
                        break;
                    }
                }
            }
            int r = JN_OK, op = (int)(rnd() % 15u);
            uint32_t out, slot;
            int temp;
            cur = A;
            snapshot();
            switch (op) {
            case 0:
            case 1:
                r = __jn_allocate(&TA, right, &out);
                if (r == JN_OK && right == JN_RIGHT_PORT_SET) {
                    sets[rnd() % 4u] = out;
                }
                if (r == JN_OK) {
                    recent[rnd() % 8u] = out;
                }
                break;
            case 2:
                r = __jn_deallocate(&TA, name);
                break;
            case 3:
                r = __jn_mod_refs(&TA, name, right, delta);
                break;
            case 4:
                r = __jn_destroy(&TA, name);
                break;
            case 5:
                r = __jn_insert_right(&TA, rnd() % 2u ? name : other, name, disp);
                break;
            case 6: {
                /* Mostly into a set made earlier, so that ports share sets. */
                uint32_t pick = sets[rnd() % 4u];
                if (rnd() % 4u != 0 && pick != 0) {
                    other = pick;
                }
                r = __jn_move_member(&TA, name, rnd() % 4u ? other : 0);
                break;
            }
            case 7:
                /* A payload is a port record's address: one per name. */
                r = __jn_set_payload(&TA, name, rnd() % 4u ? 0x1000u + name * 16u : 0);
                break;
            case 8:
            case 9:
                r = __jn_send_prepare(&TA, name, disp, &slot, &temp);
                if (r == JN_OK) {
                    int sent = (int)(rnd() % 4u) != 0;
                    if (sent && give_to_b(slot) == 0) {
                        sent = 0;
                    }
                    __jn_send_done(&TA, name, disp, slot, temp, sent);
                }
                break;
            case 10:
                r = __jn_reply_name(&TA, &out);
                if (r == JN_OK) {
                    recent[rnd() % 8u] = out;
                }
                break;
            case 13: {
                /* A right to one of A's own ports arrives in A (sent to
                 * itself, or brought back): minted from the endpoint its
                 * receive right is on, or copied from a send right. */
                joist_rights mask = rnd() % 3u ? JOIST_R_SEND | JOIST_R_GRANT : JOIST_R_SEND;
                const struct jn_entry *e = &TA.e[name < JN_NAMES ? name : 0];
                uint32_t got = 0;
                if (e->kind == JN_RECEIVE && e->minted && (e->set != 0 || e->ep != 0)) {
                    got = arrive_in_a(e->set != 0 ? e->set : e->ep, mask, e->badge);
                } else if (e->kind == JN_SEND) {
                    got = arrive_in_a(name, mask, 0);
                }
                merged += got != 0 && got == name;
                if (got != 0 && mask == JOIST_R_SEND) {
                    /* Without GRANT: never under a name the task had. */
                    alone++;
                    if (got == name || snap_t.e[got].kind != JN_FREE || TA.e[got].ident != 0) {
                        fprintf(stderr, "  seed %u step %u: a right without GRANT took name %u\n", seed, step, got);
                        jt_fail(__FILE__, __LINE__, "a right without GRANT has a name of its own", 1);
                        return;
                    }
                }
                break;
            }
            case 14: {
                /* B's own right arrives in B again (B sent it to itself). */
                uint32_t bn = B_FIXED + (uint32_t)(rnd() % (JN_NAMES - B_FIXED)), land;
                cur = B;
                if (TB.e[bn].kind == JN_SEND && __jn_landing(&TB, &land) == JN_OK) {
                    joist_rights mask = rnd() % 3u ? JOIST_R_SEND | JOIST_R_GRANT : JOIST_R_SEND;
                    if (joist_cap_derive(&k, B, bn, land, mask) == JOIST_OK) {
                        uint32_t got = arrived(&TB, B, land);
                        merged += got == bn;
                        if (mask == JOIST_R_SEND) {
                            alone++;
                            if (got != land || TB.e[got].ident != 0) {
                                fprintf(stderr, "  seed %u step %u: a right without GRANT took B's name %u\n", seed,
                                        step, got);
                                jt_fail(__FILE__, __LINE__, "a right without GRANT has a name of its own", 1);
                                return;
                            }
                        }
                    } else {
                        __jn_unland(&TB, land);
                    }
                }
                cur = A;
                break;
            }
            default: /* B gives up one of what it got */
                cur = B;
                (void)__jn_deallocate(&TB, B_FIXED + (uint32_t)(rnd() % (JN_NAMES - B_FIXED)));
                cur = A;
                break;
            }
            if (r != JN_OK && op <= 10) {
                refused++;
                if (!unchanged()) {
                    fprintf(stderr, "  seed %u step %u: op %d refused (%d) but changed something\n", seed,
                            step, op, r);
                    jt_fail(__FILE__, __LINE__, "a refusal changed nothing", 1);
                    return;
                }
            } else {
                done++;
            }
            /* Steps with two badged ports in one set (what the agreement's
             * badge check needs to see). */
            unsigned m[4] = {0, 0, 0, 0};
            for (uint32_t n = A_FIXED; n < JN_NAMES; n++) {
                const struct jn_entry *e = &TA.e[n];
                for (unsigned i = 0; e->kind == JN_RECEIVE && e->minted && e->set != 0 && i < 4u; i++) {
                    m[i] += e->set == sets[i];
                }
            }
            shared += m[0] >= 2u || m[1] >= 2u || m[2] >= 2u || m[3] >= 2u;
            if (!agree()) {
                fprintf(stderr, "  seed %u step %u: op %d (result %d)\n", seed, step, op, r);
                jt_fail(__FILE__, __LINE__, "names agree with the space", 1);
                return;
            }
        }
    }
    fprintf(stderr,
            "  names: %u operations done, %u refused; %u steps with two badged ports in a set; %u rights "
            "arrived under a name the task had, %u without GRANT under a name of their own\n",
            done, refused, shared, merged, alone);
    JT_CHECK(done > 1000u && refused > 1000u && shared > 0u && merged > 100u && alone > 50u);
}

/* ---- fork (Phase 7 step 6, the design's items 4 and 7: "fork's
 * name-table copy") ----
 *
 * B is the parent: its own ports (port sets, receive rights in a set and
 * alone, minted or not, with send references or none), send rights to A's
 * ports (with GRANT, and without: a send-once right's), send rights to its
 * own ports that are names of their own (a spare past the maximum
 * references; a port whose receive right left its set), dead names, reply
 * names, pinned names holding objects of B's (its threads'), landing slots
 * (one with a capability not yet taken), start-up's fixed names (its own
 * task, A's port). B forks as _Fork does: C made (its task capability in a
 * pinned name), the table as it is then is C's (the clone), C's leaves
 * grown by C, __jn_fork_plan's names copied run by run with
 * cap_copy_batch, C's own task given at name 1, and a context-like object
 * of C's given at a pinned name (KEEP); then C rewrites its table. Checked
 * against what Mach's fork gives (fork_agree): every name means in C what
 * it meant in B, about C's own ports; nothing in C's space is B's per-thread
 * objects or B's receive rights; C's table agrees with its space and its
 * index with its names; and C's table then works (a port made, sent, its
 * no-senders). */

static struct jn_table TC;
static joist_cspace C;
enum { FK_FIXED = 4 }; /* B's start-up names: 1 its task, 2 A's port, 3 none */

/* The world: A with B (A's task capability in A_TASK_B), B's names 1 and 2
 * fixed as start-up gives them. */
/* The model's small sizes (the Makefile's SAN_small: 32 objects, 4
 * no-senders accounts, 2 leaves) can't hold the parents these tests make
 * (a port of A's, B's sets, receive rights and their send capabilities,
 * C's task): there the kernel refuses some of the tests' own steps
 * (JOIST_E_NOMEM), and C's rewrite may be refused too. Each such refusal
 * is counted, never passed over unseen: a rewrite refused must have
 * failed on the kernel's E_NOMEM (__jn_fork_lost's code), and a
 * rewrite that succeeded must agree, name by name, as with the full
 * sizes. With the full sizes nothing is refused. */
#define FK_SMALL (JOIST_MAX_OBJECTS < 256u || JOIST_MAX_BADGE_ACCTS < 64u)
static int fk_child_r = -1;  /* __jn_fork_child's result in fork_b; -1 before it */
static unsigned fk_short_use; /* C's use refused (FK_SMALL) */

/* Under FK_SMALL, a fork_b that failed: 1 if for want of the kernel's
 * room (a step before the rewrite, or the rewrite on E_NOMEM). */
static int fk_refused_short(void)
{
    if (!FK_SMALL) {
        return 0;
    }
    return fk_child_r == -1 || (fk_child_r != JN_OK && (__jn_fork_lost >> 32 & 0xffffu) == JOIST_E_NOMEM);
}

static void setup_fork(void)
{
    setup();
    uint32_t set, slot;
    int temp;
    cur = A;
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, A_TASK_B, 1, JOIST_R_ALL) == JOIST_OK);
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &set) == JN_OK);
    uint32_t p = port_in(set, 0x4400u);
    JT_REQUIRE(__jn_send_prepare(&TA, p, JN_MAKE_SEND, &slot, &temp) == JN_OK);
    JT_REQUIRE(joist_cap_give(&k, A, A_TASK_B, slot, 2, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    __jn_send_done(&TA, p, JN_MAKE_SEND, slot, temp, 1);
    cur = B;
    __jn_init(&TB, FK_FIXED);
    cur = A;
}

/* B forks into C (above). KEEPN 1: a notification of C's put at a name B
 * pinned before the clone, kept (as _Fork's thread and context). The
 * child's task capability's name in B in *CT. 0, or the line. */
static uint32_t fk_keep;
static int fork_b(int keepn, uint32_t *ct)
{
    fk_child_r = -1;
    cur = B;
    uint32_t t, kn = 0;
    if (__jn_pinned(&TB, &t) != JN_OK || (keepn && __jn_pinned(&TB, &kn) != JN_OK)) {
        return (int)__LINE__;
    }
    if (joist_task_create(&k, B, 60, t) != JOIST_OK) {
        return (int)__LINE__;
    }
    C = k.obj[k.cs[B].slot[t].obj - 1u].target - 1u;
    *ct = t;
    fk_keep = kn;
    uint64_t copy[JN_FORK_COPY_WORDS];
    __jn_fork_plan(&TB, copy);
    TC = TB; /* the clone: C's memory is B's as it is now */
    copy[0] &= ~(1ull << 1); /* B's own task: C's goes there */
    cur = C;
    for (uint32_t leaf = 1; leaf < JN_LEAVES; leaf++) {
        if ((TB.leaves >> leaf & 1) && joist_cspace_grow(&k, C, leaf) != JOIST_OK) {
            return (int)__LINE__;
        }
    }
    cur = B;
    for (uint32_t n = 0; n < JN_NAMES;) {
        if (!(copy[n / 64u] >> (n % 64u) & 1)) {
            n++;
            continue;
        }
        uint32_t first = n;
        while (n < JN_NAMES && n - first < JOIST_COPY_BATCH && (copy[n / 64u] >> (n % 64u) & 1)) {
            n++;
        }
        uint32_t done, skipped;
        if (joist_cap_copy_batch(&k, B, t, first, n - first, JOIST_R_ALL, 0, &done, &skipped) != JOIST_OK ||
            done != n - first) {
            return (int)__LINE__;
        }
    }
    /* The copy itself gives C nothing of B's receive rights' (their send
     * capabilities, or send rights to B's own ports). */
    for (uint32_t n = 1; n < JN_NAMES; n++) {
        struct joist_cap c;
        if (joist_cap_read(&k, C, n, &c) != JOIST_OK || c.type != JOIST_OBJ_ENDPOINT) {
            continue;
        }
        for (uint32_t m = 1; m < JN_NAMES; m++) {
            if ((TB.e[m].kind == JN_PORTSET || TB.e[m].kind == JN_HIDDEN) && TB.e[m].ident == joist_cap_ident(&k, &c)) {
                return (int)__LINE__;
            }
        }
    }
    if (joist_cap_give(&k, B, t, t, 1, JOIST_R_ALL) != JOIST_OK) {
        return (int)__LINE__;
    }
    if (keepn) {
        /* C's own object, made by B and given (as _Fork gives the child's
         * thread and its context), at the pinned name. */
        uint32_t o;
        if (__jn_pinned(&TB, &o) != JN_OK || joist_obj_create(&k, B, JOIST_OBJ_NOTIFICATION, o) != JOIST_OK ||
            joist_cap_give(&k, B, t, o, kn, JOIST_R_ALL) != JOIST_OK) {
            return (int)__LINE__;
        }
        (void)joist_cap_delete(&k, B, o);
        __jn_unpin(&TB, o);
    }
    cur = C;
    __jn_fork_lost = 0;
    int r = __jn_fork_child(&TC, &kn, keepn ? 1u : 0u);
    fk_child_r = r;
    cur = B;
    return r == JN_OK ? 0 : (int)__LINE__;
}

/* Identity of what C's slot n holds (0: empty or a frame). */
static uint64_t cap_ident_c(joist_cspace cs, uint32_t n, struct joist_cap *c)
{
    if (joist_cap_read(&k, cs, n, c) != JOIST_OK || c->type == JOIST_OBJ_FRAME) {
        return 0;
    }
    return joist_cap_ident(&k, c);
}

/* B's endpoint (port set or receive right's own) the send right or
 * receive right N of B's names is on, or 0 (another task's port). */
static uint32_t b_endpoint_of(uint32_t n)
{
    const struct jn_entry *e = &TB.e[n];
    if (e->kind == JN_RECEIVE) {
        return e->set != 0 ? e->set : e->ep;
    }
    if (e->kind != JN_SEND || e->ident == 0) {
        return 0;
    }
    for (uint32_t m = 1; m < JN_NAMES; m++) {
        if ((TB.e[m].kind == JN_PORTSET || TB.e[m].kind == JN_HIDDEN) && TB.e[m].ident == e->ident) {
            return m;
        }
    }
    return 0;
}

/* C after its start against B at the clone (SNAP: B's table then; B's
 * space unchanged since, but for the child's task capability and the
 * object given). 0, or the line. */
static struct jn_table fk_snap;
static int fork_agree(uint32_t ct)
{
    int a = names_agree(&TC, C, TC.fixed), ia = index_agree(&TC), fa = fixed_agree(&TC, C);
    if (a || ia || fa) {
        fprintf(stderr, "  child's names disagree: line %d; its index: line %d; its fixed names: line %d\n", a, ia,
                fa);
        return (int)__LINE__;
    }
    /* B's per-thread objects (its pinned names') and B's endpoints. */
    static uint64_t bad[JN_NAMES];
    uint32_t nbad = 0;
    for (uint32_t n = 1; n < JN_NAMES; n++) {
        const struct jn_entry *e = &fk_snap.e[n];
        struct joist_cap c;
        if ((e->kind == JN_FIXED && n >= fk_snap.fixed) || e->kind == JN_PORTSET || e->kind == JN_HIDDEN) {
            uint64_t id = cap_ident_c(B, n, &c);
            if (id != 0 && n != ct) {
                bad[nbad++] = id;
            }
        }
    }
    for (uint32_t n = 1; n < JN_NAMES; n++) {
        struct joist_cap c;
        uint64_t id = cap_ident_c(C, n, &c);
        for (uint32_t i = 0; id != 0 && i < nbad; i++) {
            if (bad[i] == id) {
                fprintf(stderr, "  child's name %u holds one of the parent's objects\n", n);
                return (int)__LINE__;
            }
        }
    }
    /* Name by name, what Mach's fork leaves. */
    for (uint32_t n = 1; n < JN_NAMES; n++) {
        const struct jn_entry *p = &fk_snap.e[n], *e = &TC.e[n];
        struct joist_cap pc, cc;
        int ph = joist_cap_read(&k, B, n, &pc) == JOIST_OK, ch = joist_cap_read(&k, C, n, &cc) == JOIST_OK;
        switch (p->kind) {
        case JN_FREE:
        case JN_LANDING:
            if (e->kind != JN_FREE) {
                return (int)__LINE__;
            }
            break;
        case JN_DEAD:
        case JN_REPLY:
            if (e->kind != p->kind || e->refs != p->refs) {
                return (int)__LINE__;
            }
            break;
        case JN_FIXED:
            if (n >= fk_snap.fixed) {
                if (n == fk_keep && fk_keep != 0 ? e->kind != JN_FIXED || !ch : e->kind != JN_FREE) {
                    return (int)__LINE__;
                }
            } else if (e->kind != JN_FIXED || (n == 1 ? !ch || cc.type != JOIST_OBJ_TASK ||
                                                            joist_cap_ident(&k, &cc) != cap_ident_c(B, ct, &pc)
                                                      : ph != ch || (ph && joist_cap_ident(&k, &cc) !=
                                                                               joist_cap_ident(&k, &pc)))) {
                return (int)__LINE__;
            }
            break;
        case JN_PORTSET:
        case JN_HIDDEN:
            /* An endpoint of C's own, at the same name. */
            if (e->kind != p->kind || !ch || cc.type != JOIST_OBJ_ENDPOINT || !(cc.rights & JOIST_R_RECV) ||
                e->ident == p->ident) {
                return (int)__LINE__;
            }
            break;
        case JN_RECEIVE:
            if (e->kind != JN_RECEIVE || e->badge != p->badge || e->minted != p->minted || e->refs != p->refs ||
                e->set != p->set || e->ep != p->ep) {
                return (int)__LINE__;
            }
            /* Its send capability: on C's endpoint of that name, its badge. */
            if (p->minted && p->refs > 0 && (p->set != 0 || p->ep != 0) &&
                (!ch || cc.badge != p->badge || joist_cap_ident(&k, &cc) != TC.e[p->set != 0 ? p->set : p->ep].ident)) {
                return (int)__LINE__;
            }
            break;
        case JN_SEND: {
            uint32_t ep = b_endpoint_of(n);
            if (ep != 0) {
                /* To B's own port: C's port of that name. */
                if (e->kind != JN_SEND || e->refs != p->refs || !ch || cc.badge != p->badge ||
                    joist_cap_ident(&k, &cc) != TC.e[ep].ident || TC.e[ep].kind != fk_snap.e[ep].kind) {
                    return (int)__LINE__;
                }
            } else if (ph && (pc.rights & JOIST_R_GRANT)) {
                /* Another task's port: the same capability. */
                if (e->kind != JN_SEND || e->refs != p->refs || !ch || cc.badge != pc.badge ||
                    joist_cap_ident(&k, &cc) != joist_cap_ident(&k, &pc) || cc.rights != pc.rights) {
                    return (int)__LINE__;
                }
            } else if (e->kind != JN_FREE || ch) {
                return (int)__LINE__; /* without GRANT: not inherited, as a send-once right */
            }
            break;
        }
        default:
            return (int)__LINE__;
        }
    }
    /* And C's table works: a port made in a set the parent had, sent to
     * itself, found by its key. */
    cur = C;
    uint32_t set = 0, port = 0, slot = 0, type = 0;
    int temp = 0;
    for (uint32_t n = 1; n < JN_NAMES && set == 0; n++) {
        set = TC.e[n].kind == JN_PORTSET ? n : 0;
    }
    int ok = __jn_allocate(&TC, JN_RIGHT_RECEIVE, &port) == JN_OK &&
             (set == 0 || __jn_move_member(&TC, port, set) == JN_OK) &&
             __jn_insert_right(&TC, port, port, JN_MAKE_SEND) == JN_OK &&
             __jn_send_prepare(&TC, port, JN_COPY_SEND, &slot, &temp) == JN_OK;
    if (slot != 0) {
        __jn_send_done(&TC, port, JN_COPY_SEND, slot, temp, 0);
    }
    ok = ok && __jn_type(&TC, port, &type) == JN_OK && type == (JN_TYPE_SEND | JN_TYPE_RECEIVE) &&
         __jn_key_name(&TC, TC.e[port].ident, TC.e[port].badge) == port && __jn_destroy(&TC, port) == JN_OK;
    cur = B;
    if (!ok && FK_SMALL) {
        /* (The kernel's room: a mint, an endpoint. What was refused must
         * have been put back: the agreement below still holds.) */
        fk_short_use++;
    } else if (!ok) {
        return (int)__LINE__;
    }
    a = names_agree(&TC, C, TC.fixed);
    ia = index_agree(&TC);
    return a || ia ? (int)__LINE__ : 0;
}

/* One of each: the design's item 7's directed case. (Not with the small
 * sizes, whose 32 objects and 4 no-senders accounts can't hold its parent:
 * names_fork_property's refusals are counted there instead.) */
JT_TEST(names_fork_child)
{
    if (FK_SMALL) {
        fprintf(stderr, "  names_fork_child: not run with the small sizes (its parent needs more objects)\n");
        return;
    }
    setup_fork();
    uint32_t set, set2, refs, ct, lone, lone2, inset, unminted, orphan, dead, reply, pin, land, slot;
    int temp;
    cur = B;
    /* B's ports: a set with a minted port (two send references) and one
     * not minted; a port alone, minted, one alone not; one minted with no
     * send right. */
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_PORT_SET, &set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_PORT_SET, &set2) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_RECEIVE, &inset) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TB, inset, set) == JN_OK && __jn_set_payload(&TB, inset, 0x7000u) == JN_OK);
    JT_REQUIRE(__jn_insert_right(&TB, inset, inset, JN_MAKE_SEND) == JN_OK);
    JT_REQUIRE(__jn_mod_refs(&TB, inset, JN_RIGHT_SEND, 1) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_RECEIVE, &unminted) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TB, unminted, set) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_RECEIVE, &lone) == JN_OK);
    JT_REQUIRE(__jn_insert_right(&TB, lone, lone, JN_MAKE_SEND) == JN_OK);
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_RECEIVE, &lone2) == JN_OK);
    uint32_t nosend;
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_RECEIVE, &nosend) == JN_OK);
    JT_REQUIRE(__jn_insert_right(&TB, nosend, nosend, JN_MAKE_SEND) == JN_OK && __jn_deallocate(&TB, nosend) == JN_OK);
    /* A send right to its own port under a name of its own: the port's
     * references at their maximum, one more arriving (a spare). */
    JT_REQUIRE(__jn_mod_refs(&TB, lone, JN_RIGHT_SEND, (int)JN_MAX_REFS - 1) == JN_OK);
    uint32_t l2;
    JT_REQUIRE(__jn_landing(&TB, &l2) == JN_OK);
    JT_REQUIRE(joist_cap_mint(&k, B, TB.e[lone].ep, l2, JOIST_R_SEND | JOIST_R_GRANT, TB.e[lone].badge) == JOIST_OK);
    uint32_t spare = __jn_arrived(&TB, l2);
    JT_CHECK(spare == l2 && TB.e[spare].kind == JN_SEND && TB.e[spare].ident == TB.e[lone].ident);
    /* And one to a port whose receive right left its set (the set's
     * identity, a badge no receive right has). */
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_RECEIVE, &orphan) == JN_OK);
    JT_REQUIRE(__jn_move_member(&TB, orphan, set2) == JN_OK);
    JT_REQUIRE(__jn_insert_right(&TB, orphan, orphan, JN_MAKE_SEND) == JN_OK);
    uint64_t ob = TB.e[orphan].badge;
    JT_REQUIRE(__jn_landing(&TB, &l2) == JN_OK);
    JT_REQUIRE(joist_cap_mint(&k, B, set2, l2, JOIST_R_SEND | JOIST_R_GRANT, ob) == JOIST_OK);
    JT_REQUIRE(__jn_arrived(&TB, l2) == orphan);
    JT_REQUIRE(__jn_mod_refs(&TB, orphan, JN_RIGHT_SEND, 1) == JN_OK);
    JT_REQUIRE(__jn_insert_right(&TB, orphan, orphan, JN_COPY_SEND) == JN_OK);
    JT_REQUIRE(__jn_get_refs(&TB, orphan, JN_RIGHT_SEND, &refs) == JN_OK && refs == 4);
    /* (The receive right destroyed: its name a dead name of 4 references;
     * a send right made from the set with its badge now has a name of its
     * own.) */
    JT_REQUIRE(__jn_mod_refs(&TB, orphan, JN_RIGHT_RECEIVE, -1) == JN_OK);
    JT_REQUIRE(__jn_landing(&TB, &l2) == JN_OK);
    JT_REQUIRE(joist_cap_mint(&k, B, set2, l2, JOIST_R_SEND | JOIST_R_GRANT, ob) == JOIST_OK);
    uint32_t viaset = __jn_arrived(&TB, l2);
    JT_CHECK(viaset == l2 && TB.e[viaset].ident == TB.e[set2].ident);
    /* A's ports: with GRANT (twice: one name), without (a name of its own). */
    cur = A;
    uint32_t aset;
    JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &aset) == JN_OK);
    uint32_t ap = port_in(aset, 0x8800u);
    uint32_t fa = send_port_to_b(ap, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT);
    JT_CHECK(send_port_to_b(ap, JN_MAKE_SEND, JOIST_R_SEND | JOIST_R_GRANT) == fa);
    uint32_t once = send_port_to_b(ap, JN_MAKE_SEND_ONCE, JOIST_R_SEND);
    JT_CHECK(fa != 0 && once != 0 && once != fa);
    cur = B;
    /* A dead name, a reply name, a pinned name with B's notification (a
     * thread's), a landing slot with a capability not taken yet. */
    JT_REQUIRE(__jn_allocate(&TB, JN_RIGHT_DEAD_NAME, &dead) == JN_OK);
    JT_REQUIRE(__jn_reply_name(&TB, &reply) == JN_OK);
    JT_REQUIRE(__jn_pinned(&TB, &pin) == JN_OK);
    JT_REQUIRE(joist_obj_create(&k, B, JOIST_OBJ_NOTIFICATION, pin) == JOIST_OK);
    JT_REQUIRE(__jn_landing(&TB, &land) == JN_OK);
    JT_REQUIRE(joist_cap_mint(&k, B, set, land, JOIST_R_SEND | JOIST_R_GRANT, 0x7000u) == JOIST_OK);
    (void)slot;
    (void)temp;
    fk_snap = TB;
    JT_REQUIRE(fork_b(1, &ct) == 0);
    fk_snap.e[ct] = TB.e[ct];
    fk_snap.e[fk_keep] = TB.e[fk_keep];
    int r = fork_agree(ct);
    if (r != 0) {
        fprintf(stderr, "  fork_agree: line %d\n", r);
    }
    JT_CHECK(r == 0);
    /* What each became, by name. */
    JT_CHECK(TC.e[inset].kind == JN_RECEIVE && TC.e[inset].refs == 2 && TC.e[inset].badge == 0x7000u);
    JT_CHECK(TC.e[spare].kind == JN_SEND && TC.e[spare].ident == TC.e[lone].ident);
    JT_CHECK(TC.e[viaset].kind == JN_SEND && TC.e[viaset].ident == TC.e[set2].ident);
    JT_CHECK(TC.e[orphan].kind == JN_DEAD && TC.e[orphan].refs == 4);
    JT_CHECK(TC.e[fa].kind == JN_SEND && TC.e[fa].refs == 2 && TC.e[once].kind == JN_FREE);
    JT_CHECK(TC.e[pin].kind == JN_FREE && TC.e[land].kind == JN_FREE && TC.e[ct].kind == JN_FREE);
    JT_CHECK(TC.e[dead].kind == JN_DEAD && TC.e[reply].kind == JN_REPLY);
    JT_CHECK(__jn_key_name(&TC, TC.e[inset].ident, 0x7000u) == inset);
    JT_CHECK(__jn_key_name(&TC, TC.e[lone].ident, TC.e[lone].badge) == lone);
    JT_CHECK(TC.spares == 1u); /* the spare, as in B */
    /* B's own table and space are as they were. */
    cur = B;
    (void)__jn_unland(&TB, land);
    (void)joist_cap_delete(&k, B, land);
    (void)refs;
    (void)l2;
}

/* Seeded: B's names made at random, every kind and badge, then a fork. */
JT_TEST(names_fork_property)
{
    unsigned forks = 0, owns = 0, kinds[16] = {0}, fk_short = 0;
    fk_short_use = 0;
    for (unsigned seed = 1; seed <= SEEDS / 3u; seed++) {
        setup_fork();
        rng = seed * 0x2545f4914f6cdd1dull;
        uint32_t recent[8] = {0}, sets[3] = {0, 0, 0}, aset = 0;
        cur = A;
        JT_REQUIRE(__jn_allocate(&TA, JN_RIGHT_PORT_SET, &aset) == JN_OK);
        cur = B;
        unsigned steps = 20u + (unsigned)(rnd() % 60u);
        for (unsigned step = 0; step < steps; step++) {
            uint32_t n = recent[rnd() % 8u], m, l;
            cur = B;
            unsigned op = (unsigned)(rnd() % 14u);
            switch (op >= 12u ? 4u : op) {
            case 0:
                if (__jn_allocate(&TB, JN_RIGHT_PORT_SET, &m) == JN_OK) {
                    sets[rnd() % 3u] = m;
                }
                break;
            case 1:
            case 2:
                if (__jn_allocate(&TB, JN_RIGHT_RECEIVE, &m) == JN_OK) {
                    uint32_t s = sets[rnd() % 3u];
                    if (s != 0 && rnd() % 2u) {
                        (void)__jn_move_member(&TB, m, s);
                    }
                    if (rnd() % 2u) {
                        (void)__jn_set_payload(&TB, m, 0x1000u * (1u + rnd() % 16u));
                    }
                    recent[rnd() % 8u] = m;
                }
                break;
            case 3:
                (void)__jn_insert_right(&TB, n, n, JN_MAKE_SEND);
                (void)__jn_mod_refs(&TB, n, JN_RIGHT_SEND, (int)(rnd() % 3u));
                break;
            case 4:
                /* A right to its own port arriving (merged; or a spare). */
                if (TB.e[n].kind == JN_RECEIVE && TB.e[n].minted && (TB.e[n].set | TB.e[n].ep) != 0) {
                    if (rnd() % 3u == 0) {
                        (void)__jn_mod_refs(&TB, n, JN_RIGHT_SEND, (int)(JN_MAX_REFS - TB.e[n].refs));
                    }
                    if (__jn_landing(&TB, &l) == JN_OK) {
                        if (joist_cap_mint(&k, B, TB.e[n].set != 0 ? TB.e[n].set : TB.e[n].ep, l,
                                           JOIST_R_SEND | JOIST_R_GRANT, TB.e[n].badge) == JOIST_OK) {
                            owns += __jn_arrived(&TB, l) == l;
                        } else {
                            __jn_unland(&TB, l);
                        }
                    }
                }
                break;
            case 5:
            case 6: {
                /* A's port, with GRANT or without. */
                cur = A;
                uint32_t ap = port_in(aset, 0x100u * (1u + step));
                (void)send_port_to_b(ap, rnd() % 3u ? JN_MAKE_SEND : JN_MAKE_SEND_ONCE,
                                     rnd() % 3u ? JOIST_R_SEND | JOIST_R_GRANT : JOIST_R_SEND);
                cur = B;
                break;
            }
            case 7:
                (void)__jn_allocate(&TB, JN_RIGHT_DEAD_NAME, &m);
                break;
            case 8:
                if (rnd() % 2u) {
                    (void)__jn_reply_name(&TB, &m);
                } else if (__jn_pinned(&TB, &m) == JN_OK) {
                    (void)joist_obj_create(&k, B, rnd() % 2u ? JOIST_OBJ_NOTIFICATION : JOIST_OBJ_ENDPOINT, m);
                }
                break;
            case 9:
                (void)__jn_mod_refs(&TB, n, JN_RIGHT_RECEIVE, -1);
                break;
            case 10:
                (void)__jn_deallocate(&TB, n);
                break;
            default:
                (void)__jn_destroy(&TB, (uint32_t)(rnd() % JN_NAMES));
                break;
            }
        }
        cur = B;
        JT_REQUIRE(agree());
        uint32_t l = 0;
        if (rnd() % 2u && __jn_landing(&TB, &l) == JN_OK) {
            (void)joist_cap_mint(&k, B, 2, l, JOIST_R_SEND, 0); /* a capability not yet taken */
        }
        for (uint32_t n = 1; n < JN_NAMES; n++) {
            kinds[TB.e[n].kind & 15u]++;
        }
        fk_snap = TB;
        uint32_t ct;
        int r = fork_b((int)(rnd() % 2u), &ct);
        if (r != 0 && fk_refused_short()) {
            fk_short++;
            continue;
        }
        if (r != 0) {
            fprintf(stderr, "  seed %u: fork_b at line %d\n", seed, r);
            JT_CHECK(r == 0);
            continue;
        }
        fk_snap.e[ct] = TB.e[ct];
        if (fk_keep != 0) {
            fk_snap.e[fk_keep] = TB.e[fk_keep];
        }
        r = fork_agree(ct);
        if (r != 0) {
            fprintf(stderr, "  seed %u: fork_agree at line %d\n", seed, r);
        }
        JT_CHECK(r == 0);
        forks += r == 0;
    }
    fprintf(stderr, "  fork: %u forks agree; %u rights to the parent's own ports under names of their own; kinds "
                    "seen: free %u fixed %u send %u receive %u set %u dead %u hidden %u landing %u reply %u\n",
            forks, owns, kinds[JN_FREE], kinds[JN_FIXED], kinds[JN_SEND], kinds[JN_RECEIVE], kinds[JN_PORTSET],
            kinds[JN_DEAD], kinds[JN_HIDDEN], kinds[JN_LANDING], kinds[JN_REPLY]);
    if (FK_SMALL) {
        fprintf(stderr, "  fork (small sizes): %u refused for the kernel's room (E_NOMEM), %u children's use refused\n",
                fk_short, fk_short_use);
    }
    JT_CHECK(FK_SMALL ? forks + fk_short == SEEDS / 3u && forks > 0u : forks == SEEDS / 3u && owns > 10u);
}

/* Phase 7 step 6, the owner's answer 2: a task capability that arrives is
 * named by its identity (0035). B's own task's, whatever its rights and
 * whoever sent it, lands as B's start-up name for it (mach_task_self (),
 * slot 1), the copy gone and its landing name free again; any other
 * task's gets a name of its own and no key. (Step 5's private SELF_PORT
 * stood in for this while a task capability had no identity.) */
JT_TEST(names_own_task_arrives)
{
    setup_fork();
    for (int i = 0; i < 2; i++) {
        joist_rights mask = i == 0 ? JOIST_R_GRANT : JOIST_R_ALL; /* proof only; and with CONTROL */
        uint32_t used = 0;
        for (uint32_t n = 0; n < JN_NAMES; n++) {
            used += TB.e[n].kind != JN_FREE;
        }
        uint32_t name = give_to_b_mask(A_TASK_B, mask);
        JT_CHECK(name == JN_TASK_NAME);
        uint32_t after = 0;
        for (uint32_t n = 0; n < JN_NAMES; n++) {
            after += TB.e[n].kind != JN_FREE;
        }
        JT_CHECK(after == used); /* nothing new named, the landing name free */
        JT_CHECK(TB.e[JN_TASK_NAME].kind == JN_FIXED);
        /* B's slots: its task capability at 1, and no other copy of it. */
        struct joist_cap own, c;
        JT_REQUIRE(joist_cap_read(&k, B, JN_TASK_NAME, &own) == JOIST_OK);
        for (uint32_t n = JN_TASK_NAME + 1u; n < JN_NAMES; n++) {
            JT_CHECK(joist_cap_read(&k, B, n, &c) != JOIST_OK || c.obj != own.obj);
        }
        JT_CHECK(arrival_touched == 0);
    }
    /* Another task's (one A makes): a name of its own, no key, the
     * capability there. */
    uint32_t other;
    cur = A;
    JT_REQUIRE(__jn_pinned(&TA, &other) == JN_OK);
    JT_REQUIRE(joist_task_create(&k, A, 4, other) == JOIST_OK);
    uint32_t name = give_to_b_mask(other, JOIST_R_GRANT);
    JT_CHECK(name != 0 && name != JN_TASK_NAME);
    JT_CHECK(TB.e[name].kind == JN_SEND && TB.e[name].ident == 0 && TB.e[name].refs == 1);
    struct joist_cap c;
    JT_CHECK(joist_cap_read(&k, B, name, &c) == JOIST_OK && c.type == JOIST_OBJ_TASK);
    JT_CHECK(arrival_touched == 0);
    JT_CHECK(agree());
}
