/* SPDX-License-Identifier: GPL-3.0-only */
/* test_cnode.c - unit tests for the two-level capability table (Phase 3 step
 * 3; 0001 amendment, item 4): leaf 0 built into every space, further leaves
 * added and removed explicitly, charged to quota (I3), and absent leaves
 * out of range. The host build uses JOIST_CNODE_ROOT 2 (model/Makefile), so
 * leaf 1 is the only extra leaf; L is its first slot. */
#include "harness.h"
#include "internal.h"
#include "joist/core.h"

#include <string.h>

static struct joist_kernel k;
static joist_cspace root;

#define L JOIST_CNODE_LEAF /* first slot of leaf 1 */

static void boot(void)
{
    joist_init(&k);
    (void)joist_boot(&k, 64, &root);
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

JT_TEST(cnode_absent_leaf_is_out_of_range)
{
    boot();
    struct joist_cap c;
    JT_CHECK(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, L) == JOIST_E_RANGE);
    JT_CHECK(joist_cap_read(&k, root, L, &c) == JOIST_E_RANGE);
    JT_CHECK(joist_cap_delete(&k, root, L) == JOIST_E_RANGE);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_CHECK(joist_cap_derive(&k, root, 0, L, JOIST_R_ALL) == JOIST_E_RANGE);
    JT_CHECK(joist_cap_derive(&k, root, L, 1, JOIST_R_ALL) == JOIST_E_RANGE);
    JT_CHECK(k.cs[root].quota == 63); /* nothing was charged for the refusals */
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_then_use_then_shrink)
{
    boot();
    struct joist_cap c;
    JT_REQUIRE(joist_cspace_grow(&k, root, 1) == JOIST_OK);
    JT_CHECK(k.cs[root].quota == 63 && k.cs[root].charged == 1); /* one unit, like an object */
    JT_CHECK(joist_cap_read(&k, root, L, &c) == JOIST_E_EMPTY);  /* now it exists, empty */
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, L + 5u) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, root, L + 5u, 3, JOIST_R_SEND) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, root, 3, 2u * L - 1u, JOIST_R_SEND) == JOIST_OK);
    JT_CHECK(joist_cap_read(&k, root, 2u * L - 1u, &c) == JOIST_OK && c.rights == JOIST_R_SEND);
    JT_CHECK(k.obj[c.obj - 1u].refs == 3);
    /* A leaf holding capabilities is never removed. */
    JT_CHECK(joist_cspace_shrink(&k, root, 1) == JOIST_E_STATE);
    JT_CHECK(clean());
    JT_REQUIRE(joist_cap_delete(&k, root, L + 5u) == JOIST_OK);
    JT_CHECK(joist_cspace_shrink(&k, root, 1) == JOIST_E_STATE);
    JT_REQUIRE(joist_cap_delete(&k, root, 2u * L - 1u) == JOIST_OK);
    JT_CHECK(joist_cspace_shrink(&k, root, 1) == JOIST_OK);
    JT_CHECK(k.cs[root].quota == 63 && k.cs[root].charged == 1); /* the endpoint in slot 3 */
    JT_CHECK(joist_cap_read(&k, root, L, &c) == JOIST_E_RANGE);
    JT_CHECK(k.leaf[0].owner == 0);
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_and_shrink_errors)
{
    boot();
    JT_CHECK(joist_cspace_grow(&k, root, 0) == JOIST_E_RANGE); /* leaf 0 is built in */
    JT_CHECK(joist_cspace_grow(&k, root, JOIST_CNODE_ROOT) == JOIST_E_RANGE);
    JT_CHECK(joist_cspace_grow(&k, JOIST_MAX_CSPACES, 1) == JOIST_E_RANGE);
    JT_CHECK(joist_cspace_shrink(&k, root, 0) == JOIST_E_RANGE);
    JT_CHECK(joist_cspace_shrink(&k, root, 1) == JOIST_E_RANGE); /* not there */
    JT_REQUIRE(joist_cspace_grow(&k, root, 1) == JOIST_OK);
    JT_CHECK(joist_cspace_grow(&k, root, 1) == JOIST_E_OCCUPIED);
    JT_CHECK(k.cs[root].charged == 1); /* the refused second grow charged nothing */
    joist_cspace dead;
    JT_REQUIRE(joist_cspace_create(&k, 2, &dead) == JOIST_OK);
    JT_REQUIRE(joist_cspace_destroy(&k, dead) == JOIST_OK);
    JT_CHECK(joist_cspace_grow(&k, dead, 1) == JOIST_E_DEAD);
    JT_CHECK(joist_cspace_shrink(&k, dead, 1) == JOIST_E_DEAD);
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_needs_quota_and_pool)
{
    boot();
    joist_cspace s;
    JT_REQUIRE(joist_cspace_create(&k, 0, &s) == JOIST_OK);
    JT_CHECK(joist_cspace_grow(&k, s, 1) == JOIST_E_NOMEM); /* no quota */
    /* Exhaust the pool: one leaf per space, as many spaces as leaves. The
     * host builds have more spaces than leaves (16 against 8, or 2 in the
     * small build), so the pool runs out first. */
    JT_REQUIRE(JOIST_MAX_CSPACES >= JOIST_MAX_LEAVES + 3u);
    for (unsigned n = 0; n < JOIST_MAX_LEAVES; n++) {
        joist_cspace sp;
        JT_REQUIRE(joist_cspace_create(&k, 1, &sp) == JOIST_OK);
        JT_REQUIRE(joist_cspace_grow(&k, sp, 1) == JOIST_OK);
    }
    joist_cspace last;
    JT_REQUIRE(joist_cspace_create(&k, 1, &last) == JOIST_OK);
    JT_CHECK(joist_cspace_grow(&k, last, 1) == JOIST_E_NOMEM); /* pool empty */
    JT_CHECK(k.cs[last].quota == 1);                          /* nothing charged */
    JT_CHECK(clean());
}

JT_TEST(cnode_space_destroy_empties_and_returns_leaves)
{
    boot();
    JT_REQUIRE(joist_task_create(&k, root, 10, 0) == JOIST_OK);
    joist_cspace t = k.obj[k.cs[root].slot[0].obj - 1u].target - 1u;
    JT_REQUIRE(joist_cspace_grow(&k, t, 1) == JOIST_OK);
    /* An endpoint whose only capabilities live in the leaf: it must be freed
     * when the task goes, and the leaf's unit must reach the parent. */
    JT_REQUIRE(joist_obj_create(&k, t, JOIST_OBJ_ENDPOINT, L + 1u) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, t, L + 1u, L + 2u, JOIST_R_SEND) == JOIST_OK);
    JT_CHECK(k.cs[t].quota == 8 && k.cs[t].charged == 2);
    JT_REQUIRE(joist_task_destroy(&k, root, 0) == JOIST_OK);
    JT_CHECK(k.objects_live == 1); /* only the dead task object, still named by the root */
    JT_CHECK(k.cs[t].leaf[1] == 0 && k.leaf[0].owner == 0);
    JT_CHECK(k.cs[root].quota == 63 && k.cs[root].charged == 1);
    JT_REQUIRE(joist_cap_delete(&k, root, 0) == JOIST_OK);
    JT_CHECK(k.cs[root].quota == 64 && k.cs[root].charged == 0);
    JT_CHECK(clean());
}

/* ---- decision 0036: a leaf for another task ---- */

/* The caller (the root), and a task with quota units, its capability in
 * slot 0. */
static joist_cspace grow_world(uint32_t quota)
{
    boot();
    if (joist_task_create(&k, root, quota, 0) != JOIST_OK) {
        return JOIST_MAX_CSPACES;
    }
    return k.obj[k.cs[root].slot[0].obj - 1u].target - 1u;
}

/* The call refused with want, and nothing at all changed. */
static int refused(joist_cspace cs, uint32_t leaf, joist_slot task_slot, joist_err want)
{
    static struct joist_kernel before;
    memcpy(&before, &k, sizeof k);
    joist_err e = joist_cspace_grow_task(&k, cs, leaf, task_slot);
    before.work = k.work; /* (the steps counted, not state: I9) */
    if (e != want) {
        fprintf(stderr, "  cspace_grow_task: %s, not %s\n", joist_err_name(e), joist_err_name(want));
    }
    return e == want && memcmp(&before, &k, sizeof k) == 0;
}

JT_TEST(cnode_grow_another_task)
{
    joist_cspace t = grow_world(3);
    JT_REQUIRE(t < JOIST_MAX_CSPACES && t != root);
    struct joist_cap c;
    uint32_t mine = k.cs[root].quota;
    uint32_t charged = k.cs[root].charged;
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 1) == JOIST_OK);
    JT_CHECK(joist_cap_give(&k, root, 0, 1, L + 9u, JOIST_R_SEND) == JOIST_E_RANGE); /* no leaf */
    JT_REQUIRE(joist_cap_delete(&k, root, 1) == JOIST_OK);
    JT_REQUIRE(joist_cspace_grow_task(&k, root, 1, 0) == JOIST_OK);
    /* The task has the leaf and has paid; the caller has neither. */
    JT_CHECK(k.cs[t].leaf[1] != 0 && k.cs[t].quota == 2 && k.cs[t].charged == 1);
    JT_CHECK(k.cs[root].leaf[1] == 0 && k.cs[root].quota == mine && k.cs[root].charged == charged);
    JT_CHECK(joist_cap_read(&k, root, L, &c) == JOIST_E_RANGE);
    JT_CHECK(clean());
    /* What it is for: a capability given there. */
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 1) == JOIST_OK);
    JT_CHECK(joist_cap_give(&k, root, 0, 1, L + 9u, JOIST_R_SEND) == JOIST_OK);
    JT_CHECK(joist_cap_read(&k, t, L + 9u, &c) == JOIST_OK && c.rights == JOIST_R_SEND);
    JT_REQUIRE(joist_cap_delete(&k, root, 1) == JOIST_OK);
    /* The leaf goes with the task, and its unit comes to the parent. */
    JT_REQUIRE(joist_task_destroy(&k, root, 0) == JOIST_OK);
    JT_REQUIRE(joist_cap_delete(&k, root, 0) == JOIST_OK);
    JT_CHECK(k.cs[root].quota == 64 && k.cs[root].charged == 0 && k.leaf[0].owner == 0);
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_naming_itself_or_nobody)
{
    joist_cspace t = grow_world(3);
    JT_REQUIRE(t < JOIST_MAX_CSPACES);
    /* The task holds its own capability (as glibc's do, in slot 1): the
     * call naming it is the call naming nobody. */
    JT_REQUIRE(joist_cap_give(&k, root, 0, 0, 1, JOIST_R_ALL) == JOIST_OK);
    JT_REQUIRE(joist_cspace_grow_task(&k, t, 1, 1) == JOIST_OK);
    JT_CHECK(k.cs[t].leaf[1] != 0 && k.cs[t].quota == 2 && k.cs[t].charged == 1);
    JT_CHECK(refused(t, 1, 1, JOIST_E_OCCUPIED) && refused(t, 1, JOIST_SLOT_NONE, JOIST_E_OCCUPIED));
    JT_REQUIRE(joist_cspace_shrink(&k, t, 1) == JOIST_OK);
    JT_REQUIRE(joist_cspace_grow_task(&k, t, 1, JOIST_SLOT_NONE) == JOIST_OK);
    JT_CHECK(k.cs[t].leaf[1] != 0 && k.cs[t].quota == 2 && k.cs[t].charged == 1);
    JT_CHECK(k.cs[root].leaf[1] == 0);
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_another_task_refusals)
{
    joist_cspace t = grow_world(1);
    JT_REQUIRE(t < JOIST_MAX_CSPACES);
    /* The capability: out of range, empty, another type, no CONTROL. */
    JT_CHECK(refused(root, 1, JOIST_CSPACE_SLOTS, JOIST_E_RANGE));
    JT_CHECK(refused(root, 1, L, JOIST_E_RANGE)); /* a slot in an absent leaf of the caller's */
    JT_CHECK(refused(root, 1, 5, JOIST_E_EMPTY));
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 2) == JOIST_OK);
    JT_CHECK(refused(root, 1, 2, JOIST_E_TYPE));
    JT_REQUIRE(joist_cap_derive(&k, root, 0, 3, JOIST_R_GRANT) == JOIST_OK); /* proof, not control */
    JT_CHECK(refused(root, 1, 3, JOIST_E_RIGHTS));
    JT_CHECK(refused(JOIST_MAX_CSPACES, 1, 0, JOIST_E_RANGE)); /* no such caller */
    /* The capability first, then the index. */
    JT_CHECK(refused(root, 0, 5, JOIST_E_EMPTY));
    JT_CHECK(refused(root, 0, 0, JOIST_E_RANGE)); /* leaf 0 is built in */
    JT_CHECK(refused(root, JOIST_CNODE_ROOT, 0, JOIST_E_RANGE));
    JT_CHECK(refused(root, UINT32_MAX, 0, JOIST_E_RANGE));
    /* There already, whatever the caller's own table has. */
    JT_REQUIRE(joist_cspace_grow_task(&k, root, 1, 0) == JOIST_OK);
    JT_CHECK(k.cs[t].quota == 0 && k.cs[root].leaf[1] == 0);
    JT_CHECK(refused(root, 1, 0, JOIST_E_OCCUPIED));
    /* Its quota spent: refused, though the caller has plenty. */
    JT_REQUIRE(joist_task_create(&k, root, 0, 4) == JOIST_OK);
    JT_CHECK(k.cs[root].quota != 0);
    JT_CHECK(refused(root, 1, 4, JOIST_E_NOMEM));
    /* A caller with no quota left grows a task that has some. */
    joist_cspace poor;
    JT_REQUIRE(joist_cspace_create(&k, 0, &poor) == JOIST_OK);
    JT_REQUIRE(joist_task_create(&k, root, 1, 6) == JOIST_OK);
    JT_REQUIRE(joist__cap_grant(&k, root, 6, poor, 0, JOIST_R_ALL) == JOIST_OK);
    JT_CHECK(joist_cspace_grow_task(&k, poor, 1, 0) == JOIST_OK);
    JT_CHECK(k.cs[poor].quota == 0 && k.cs[poor].charged == 0 && k.cs[poor].leaf[1] == 0);
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_a_dying_or_destroyed_task)
{
    joist_cspace t = grow_world(3);
    JT_REQUIRE(t < JOIST_MAX_CSPACES);
    /* Dying: its destruction begun and not finished. */
    for (uint32_t i = 0; i < 3u; i++) {
        JT_REQUIRE(joist_cap_give(&k, root, 0, 0, i, JOIST_R_GRANT) == JOIST_OK);
    }
    k.preempt = 1;
    JT_REQUIRE(joist_task_destroy(&k, root, 0) == JOIST_OK);
    JT_CHECK(joist_destruction_pending(&k) != 0);
    JT_CHECK(refused(root, 1, 0, JOIST_E_GONE));
    JT_CHECK(refused(t, 1, JOIST_SLOT_NONE, JOIST_E_DEAD)); /* and the dying one's own call */
    k.preempt = 0;
    JT_REQUIRE(joist_continue(&k, 0) == JOIST_OK);
    JT_CHECK(!k.cs[t].live);
    JT_CHECK(refused(root, 1, 0, JOIST_E_GONE));
    JT_CHECK(clean());
}

JT_TEST(cnode_grow_another_task_pool_empty)
{
    joist_cspace t = grow_world(2);
    JT_REQUIRE(t < JOIST_MAX_CSPACES);
    JT_REQUIRE(JOIST_MAX_CSPACES >= JOIST_MAX_LEAVES + 2u);
    for (unsigned n = 0; n < JOIST_MAX_LEAVES; n++) {
        joist_cspace sp;
        JT_REQUIRE(joist_cspace_create(&k, 1, &sp) == JOIST_OK);
        JT_REQUIRE(joist_cspace_grow(&k, sp, 1) == JOIST_OK);
    }
    JT_CHECK(refused(root, 1, 0, JOIST_E_NOMEM));
    JT_CHECK(k.cs[t].quota == 2 && k.cs[t].charged == 0);
    JT_CHECK(clean());
}

JT_TEST(cnode_leaf_capability_keeps_task_alive)
{
    /* Reachability and cascades see capabilities in every leaf: a task
     * capability held only in leaf 1 keeps the task alive, and deleting it
     * destroys the task. */
    boot();
    JT_REQUIRE(joist_cspace_grow(&k, root, 1) == JOIST_OK);
    JT_REQUIRE(joist_task_create(&k, root, 4, 0) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, root, 0, L + 7u, JOIST_R_ALL) == JOIST_OK);
    joist_cspace t = k.obj[k.cs[root].slot[0].obj - 1u].target - 1u;
    JT_REQUIRE(joist_cap_delete(&k, root, 0) == JOIST_OK);
    JT_CHECK(k.cs[t].live);
    JT_REQUIRE(joist_cap_delete(&k, root, L + 7u) == JOIST_OK);
    JT_CHECK(!k.cs[t].live);
    JT_CHECK(joist_cspace_shrink(&k, root, 1) == JOIST_OK);
    JT_CHECK(k.cs[root].quota == 64 && k.cs[root].charged == 0);
    JT_CHECK(clean());
}

JT_TEST(cnode_invariants_catch_bad_leaves)
{
    /* The checker itself: a leaf pointing at the wrong space, or a charge
     * missing for a leaf, must be reported (so the property tests mean
     * something for the table). */
    boot();
    char msg[200];
    JT_REQUIRE(joist_cspace_grow(&k, root, 1) == JOIST_OK);
    k.leaf[0].index = 0;
    JT_CHECK(joist_check_invariants(&k, msg, sizeof msg) != 0);
    k.leaf[0].index = 1;
    k.cs[root].charged = 0;
    JT_CHECK(joist_check_invariants(&k, msg, sizeof msg) != 0);
    k.cs[root].charged = 1;
    JT_CHECK(clean());
}

JT_TEST(cnode_budget_fits_quota_counters)
{
    /* CBMC (shrink, Phase 3 step 3): a fixture fed past UINT32_MAX made a
     * refund wrap a space's quota. The budget is now capped at UINT32_MAX,
     * so every quota, a share of it, fits. */
    boot();
    joist_cspace s;
    JT_CHECK(joist_cspace_create(&k, UINT32_MAX, &s) == JOIST_E_NOMEM); /* 64 already booted */
    JT_CHECK(k.budget == 64);
    JT_REQUIRE(joist_cspace_create(&k, UINT32_MAX - 64u, &s) == JOIST_OK);
    JT_CHECK(joist_cspace_create(&k, 1, &s) == JOIST_E_NOMEM);
    JT_REQUIRE(joist_cspace_grow(&k, s, 1) == JOIST_OK);
    JT_REQUIRE(joist_cspace_shrink(&k, s, 1) == JOIST_OK);
    JT_CHECK(k.cs[s].quota == UINT32_MAX - 64u);
    JT_CHECK(clean());
}

