/* SPDX-License-Identifier: GPL-3.0-only */
/* test_ident.c - an endpoint capability's identity (decision 0033; Phase 6
 * step 5): cap_read's index and generation, so mm can tell two
 * capabilities to one file server (one endpoint) from two servers. */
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
    /* Only an endpoint has one: any other type, an empty slot, a bad slot. */
    JT_CHECK(ident(a, 2) == 0 && ident(a, 3) == 0 && ident(a, 4) == 0);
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
