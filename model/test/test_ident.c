/* SPDX-License-Identifier: GPL-3.0-only */
/* test_ident.c - a capability's identity (decision 0033, Phase 6 step 5,
 * for endpoints; 0035, Phase 7 step 6, for every type but frames):
 * cap_read's index and generation, so mm can tell two capabilities to one
 * file server (one endpoint) from two servers, and procstub or a program
 * which task a capability names. */
#include "harness.h"
#include "joist/core.h"

static struct joist_kernel k;

static int clean(void)
{
    char msg[200];
    unsigned n = joist_check_invariants(&k, msg, sizeof msg);
    if (n != 0) {
        fprintf(stderr, "  invariants: %u violation(s), first: %s\n", n, msg);
    }
    return n == 0;
}

/* The identity of the capability in slot s of space cs (0 if none). */
static uint64_t ident(joist_cspace cs, joist_slot s)
{
    struct joist_cap c = {0};
    (void)joist_cap_read(&k, cs, s, &c);
    return joist_cap_ident(&k, &c);
}

JT_TEST(ident_same_endpoint_same_identity)
{
    joist_init(&k);
    joist_cspace a;
    JT_REQUIRE(joist_cspace_create(&k, 8, &a) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, a, 0, 1, JOIST_R_SEND) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, a, 0, 2, JOIST_R_SEND, 77) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, a, 0, 3, JOIST_R_SEND | JOIST_R_GRANT, 78) == JOIST_OK);
    uint64_t id = ident(a, 0);
    /* Rights and badge differ; the endpoint doesn't. */
    JT_CHECK(id != 0 && ident(a, 1) == id && ident(a, 2) == id && ident(a, 3) == id);
    JT_CHECK(JOIST_IDENT_OBJ(id) == k.cs[a].slot[0].obj - 1u && JOIST_IDENT_GEN(id) == 0);
    JT_CHECK(clean());
}

JT_TEST(ident_different_endpoints_differ)
{
    joist_init(&k);
    joist_cspace a;
    JT_REQUIRE(joist_cspace_create(&k, 8, &a) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 1) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_NOTIFICATION, 2) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_REPLY, 3) == JOIST_OK);
    JT_CHECK(ident(a, 0) != 0 && ident(a, 1) != 0 && ident(a, 0) != ident(a, 1));
    /* Another type's is its own too (0035); an empty slot, a bad slot: none. */
    JT_CHECK(ident(a, 2) != 0 && ident(a, 3) != 0 && ident(a, 2) != ident(a, 3) &&
             ident(a, 2) != ident(a, 0) && ident(a, 2) != ident(a, 1) && ident(a, 4) == 0);
    JT_CHECK(ident(a, JOIST_CSPACE_SLOTS) == 0 && ident(JOIST_MAX_CSPACES, 0) == 0);
    JT_CHECK(clean());
}

JT_TEST(ident_across_spaces)
{
    /* A capability given to another task names the same endpoint. */
    joist_init(&k);
    joist_cspace root;
    JT_REQUIRE(joist_boot(&k, 16, &root) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_REQUIRE(joist_task_create(&k, root, 4, 1) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, root, 1, 0, 5, JOIST_R_SEND) == JOIST_OK);
    joist_cspace child = k.obj[k.cs[root].slot[1].obj - 1u].target - 1u;
    JT_CHECK(ident(child, 5) != 0 && ident(child, 5) == ident(root, 0));
    JT_CHECK(clean());
}

JT_TEST(ident_kept_by_a_dead_endpoint)
{
    /* The server gone (its last RECV capability deleted): the object lasts
     * while send capabilities do, and so does its identity. */
    joist_init(&k);
    joist_cspace a;
    JT_REQUIRE(joist_cspace_create(&k, 8, &a) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, a, 0, 1, JOIST_R_SEND) == JOIST_OK);
    uint64_t id = ident(a, 1);
    JT_REQUIRE(joist_cap_delete(&k, a, 0) == JOIST_OK);
    JT_CHECK(k.obj[k.cs[a].slot[1].obj - 1u].dead && ident(a, 1) == id);
    JT_CHECK(clean());
}

JT_TEST(ident_reused_index_new_generation)
{
    /* An endpoint freed and its index taken again (choice 10: the last
     * freed first): the same index, a new generation; again through an
     * object of another type in between. */
    joist_init(&k);
    joist_cspace a;
    JT_REQUIRE(joist_cspace_create(&k, 8, &a) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    uint64_t first = ident(a, 0);
    JT_REQUIRE(joist_cap_delete(&k, a, 0) == JOIST_OK);
    JT_CHECK(k.obj_gen[JOIST_IDENT_OBJ(first)] == 1u && clean());
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 1) == JOIST_OK);
    uint64_t second = ident(a, 1);
    JT_CHECK(JOIST_IDENT_OBJ(second) == JOIST_IDENT_OBJ(first) && second != first);
    JT_REQUIRE(joist_cap_delete(&k, a, 1) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_NOTIFICATION, 2) == JOIST_OK);
    JT_CHECK(k.cs[a].slot[2].obj - 1u == JOIST_IDENT_OBJ(first));
    JT_REQUIRE(joist_cap_delete(&k, a, 2) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 3) == JOIST_OK);
    uint64_t third = ident(a, 3);
    JT_CHECK(JOIST_IDENT_OBJ(third) == JOIST_IDENT_OBJ(first) && third != first &&
             third != second && JOIST_IDENT_GEN(third) == 3u);
    JT_CHECK(clean());
}

JT_TEST(ident_generation_wraps_past_zero)
{
    /* 2^32 - 1 frees of one index: the generation goes round to 1, never
     * 0 (0 is an index never used: the invariant). */
    joist_init(&k);
    joist_cspace a;
    JT_REQUIRE(joist_cspace_create(&k, 8, &a) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    uint32_t o = k.cs[a].slot[0].obj - 1u;
    k.obj_gen[o] = UINT32_MAX;
    JT_CHECK(JOIST_IDENT_GEN(ident(a, 0)) == UINT32_MAX);
    JT_REQUIRE(joist_cap_delete(&k, a, 0) == JOIST_OK);
    JT_CHECK(k.obj_gen[o] == 1u && clean());
}

JT_TEST(ident_invariant_catches_generations)
{
    /* The invariant: an index never used has generation 0; a free one
     * below the high-water mark doesn't. */
    joist_init(&k);
    joist_cspace a;
    JT_REQUIRE(joist_cspace_create(&k, 8, &a) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, a, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_REQUIRE(joist_cap_delete(&k, a, 0) == JOIST_OK);
    JT_REQUIRE(clean());
    uint32_t o = k.obj_free - 1u;
    k.obj_gen[o] = 0;
    JT_CHECK(joist_check_invariants(&k, NULL, 0) != 0);
    k.obj_gen[o] = 1;
    k.obj_gen[k.obj_high] = 5;
    JT_CHECK(joist_check_invariants(&k, NULL, 0) != 0);
    k.obj_gen[k.obj_high] = 0;
    JT_CHECK(clean());
}

/* ---- every type but frames (decision 0035) ---- */

/* The root's slots here: its own task (SELF), a frame, and per type a first
 * object, a second capability to it, and a second object. */
enum { SELF = 1, FR = 2, TH_TASK = 3, ONE = 10, SAME = 11, TWO = 12, AGAIN = 13 };
/* A region's first page, whole tables. */
#define RLO ((uint64_t)8 * JOIST_PT_ENTRIES)

static joist_cspace root;

static int world(void)
{
    joist_init(&k);
    return joist_boot(&k, 64, &root) == JOIST_OK && joist_boot_self(&k, root, SELF) == JOIST_OK &&
           joist_boot_frame(&k, root, FR, 0x100, 16) == JOIST_OK &&
           joist_task_create(&k, root, 12, TH_TASK) == JOIST_OK;
}

/* An object of the type made, the nth, its capability in slot s. */
static joist_err make(joist_obj_type type, joist_slot s, unsigned n)
{
    joist_thread th;
    switch (type) {
    case JOIST_OBJ_TASK:
        return joist_task_create(&k, root, 4, s);
    case JOIST_OBJ_THREAD:
        return joist_thread_spawn(&k, root, TH_TASK, s, &th);
    case JOIST_OBJ_SCHED:
        return joist_sc_create(&k, root, s, 5, 10, 100);
    case JOIST_OBJ_REGION:
        return joist_region_create(&k, root, TH_TASK, RLO + n * JOIST_PT_ENTRIES, 1, 0, s);
    default:
        return joist_obj_create(&k, root, type, s);
    }
}

/* The object in slot s ended and its index freed. */
static int end(joist_obj_type type, joist_slot s)
{
    joist_err e = type == JOIST_OBJ_TASK ? joist_task_destroy(&k, root, s)
                  : type == JOIST_OBJ_THREAD ? joist_thread_kill(&k, root, s)
                  : type == JOIST_OBJ_REGION ? joist_obj_kill(&k, root, s)
                                             : JOIST_OK;
    for (unsigned i = 0; i < 1000u && joist_continue(&k, 64) == JOIST_BLOCKED; i++) {
    }
    return e == JOIST_OK && joist_cap_delete(&k, root, s) == JOIST_OK;
}

static void one_type(joist_obj_type type)
{
    JT_REQUIRE(world());
    JT_REQUIRE(make(type, ONE, 0) == JOIST_OK && make(type, TWO, 1) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, root, ONE, SAME, 0) == JOIST_OK); /* no right at all */
    uint64_t id = ident(root, ONE);
    uint32_t o = k.cs[root].slot[ONE].obj - 1u;
    JT_CHECK(k.obj[o].type == type);
    /* The index and its generation; the same through both capabilities. */
    JT_CHECK(id == JOIST_IDENT(o, k.obj_gen[o]) && id != 0 && ident(root, SAME) == id);
    /* Another of the type, and objects of others, differ. */
    JT_CHECK(ident(root, TWO) != 0 && ident(root, TWO) != id);
    JT_CHECK(ident(root, TH_TASK) != id && ident(root, SELF) != id);
    JT_CHECK(clean());
    /* Dead while a capability is left: its identity as it was; then the
     * slot empty, none. */
    JT_REQUIRE(end(type, ONE));
    JT_CHECK(ident(root, ONE) == 0 && ident(root, SAME) == id);
    JT_REQUIRE(joist_cap_delete(&k, root, SAME) == JOIST_OK);
    JT_CHECK(ident(root, SAME) == 0 && k.obj[o].type == JOIST_OBJ_NONE);
    /* The index used again (the last freed first): the same index, a new
     * generation. */
    JT_REQUIRE(make(type, AGAIN, 2) == JOIST_OK);
    uint64_t again = ident(root, AGAIN);
    JT_CHECK(JOIST_IDENT_OBJ(again) == o && again != id &&
             JOIST_IDENT_GEN(again) == JOIST_IDENT_GEN(id) + 1u);
    JT_CHECK(clean());
}

JT_TEST(ident_of_a_task)
{
    one_type(JOIST_OBJ_TASK);
    /* A task's own capability to itself and its maker's: one identity (how
     * a program knows its own task in the proof `kill` sends). */
    JT_REQUIRE(joist_cap_give(&k, root, TWO, TWO, 5, JOIST_R_CONTROL) == JOIST_OK);
    joist_cspace child = k.obj[k.cs[root].slot[TWO].obj - 1u].target - 1u;
    JT_CHECK(ident(child, 5) != 0 && ident(child, 5) == ident(root, TWO));
}

JT_TEST(ident_of_a_thread)
{
    one_type(JOIST_OBJ_THREAD);
}

JT_TEST(ident_of_a_notification)
{
    one_type(JOIST_OBJ_NOTIFICATION);
    /* The badge is the capability's, not the object's. */
    JT_REQUIRE(joist_cap_mint(&k, root, TWO, ONE, JOIST_R_SEND, 4) == JOIST_OK);
    JT_CHECK(ident(root, ONE) == ident(root, TWO));
}

JT_TEST(ident_of_a_reply_object)
{
    one_type(JOIST_OBJ_REPLY);
}

JT_TEST(ident_of_a_scheduling_context)
{
    one_type(JOIST_OBJ_SCHED);
}

JT_TEST(ident_of_a_region)
{
    one_type(JOIST_OBJ_REGION);
}

JT_TEST(ident_of_an_endpoint)
{
    one_type(JOIST_OBJ_ENDPOINT);
}

JT_TEST(ident_none_for_a_frame)
{
    JT_REQUIRE(world());
    struct joist_cap c = {0};
    JT_REQUIRE(joist_cap_read(&k, root, FR, &c) == JOIST_OK && c.type == JOIST_OBJ_FRAME);
    JT_CHECK(ident(root, FR) == 0);
    /* Nor at an index another object had, whose generation isn't 0. */
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, ONE) == JOIST_OK);
    JT_REQUIRE(joist_cap_delete(&k, root, ONE) == JOIST_OK);
    JT_REQUIRE(joist_frame_split(&k, root, FR, 8, TWO) == JOIST_OK);
    JT_CHECK(k.obj_gen[k.cs[root].slot[TWO].obj - 1u] != 0 && ident(root, TWO) == 0);
    JT_CHECK(clean());
}

JT_TEST(ident_none_from_a_dead_space)
{
    /* A task destroyed: nothing is read from its space (E_DEAD), whatever
     * its slots held. */
    JT_REQUIRE(world());
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_NOTIFICATION, ONE) == JOIST_OK);
    JT_REQUIRE(joist_cap_give(&k, root, TH_TASK, ONE, 5, JOIST_R_SEND) == JOIST_OK);
    joist_cspace child = k.obj[k.cs[root].slot[TH_TASK].obj - 1u].target - 1u;
    JT_REQUIRE(ident(child, 5) == ident(root, ONE));
    JT_REQUIRE(joist_task_destroy(&k, root, TH_TASK) == JOIST_OK);
    JT_CHECK(ident(child, 5) == 0);
}
