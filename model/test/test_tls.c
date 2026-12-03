/* SPDX-License-Identifier: GPL-3.0-only */
/* test_tls.c - unit tests for joist_thread_set_tls (0010's amendment of
 * 2026-12-02; Phase 7 step 2). The root makes a task T with a worker w and
 * a handler thread h, as test_fault.c does; T holds an endpoint FEP and a
 * capability to w itself (W_SELF), so w can set its own base.
 *
 * What is checked: the capability's errors in write_regs's order, then a
 * base that isn't a user address (JOIST_USER_ADDR), each with the whole
 * model unchanged; on success, the whole model unchanged but the one
 * thread's regs.tls: the caller's own thread, another, a suspended one (it
 * stays suspended), a blocked one (it stays blocked, and gets its call's
 * outputs when it wakes, exactly as without the set), and one running on
 * another CPU (it stays there: no state, queue or CPU changes). */
#include "harness.h"
#include "internal.h"
#include "joist/core.h"

#include <string.h>

static struct joist_kernel k;
static struct joist_kernel snap;
static joist_cspace root, T;
static joist_thread w, h;

enum { R_TASK = 0, R_W = 1, R_H = 2, R_WEAK = 6, R_EMPTY = 20 }; /* root's slots */
enum { FEP = 0, HCAP = 5, W_SELF = 7 };                          /* T's slots */

static int clean(void)
{
    char msg[200];
    unsigned n = joist_check_invariants(&k, msg, sizeof msg);
    if (n != 0) {
        fprintf(stderr, "  invariants: %u violation(s), first: %s\n", n, msg);
    }
    return n == 0;
}

static void setup(void)
{
    joist_init(&k);
    const joist_slot rs[] = {HCAP};
    if (joist_boot(&k, 64, &root) != JOIST_OK || joist_task_create(&k, root, 30, R_TASK) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
        return;
    }
    T = k.obj[k.cs[root].slot[R_TASK].obj - 1u].target - 1u;
    if (joist_thread_spawn(&k, root, R_TASK, R_W, &w) != JOIST_OK ||
        joist_thread_spawn(&k, root, R_TASK, R_H, &h) != JOIST_OK ||
        joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, FEP) != JOIST_OK ||
        joist_recv_slots(&k, h, rs, 1) != JOIST_OK ||
        joist_cap_give(&k, root, R_TASK, R_W, W_SELF, JOIST_R_ALL) != JOIST_OK ||
        joist_cap_derive(&k, root, R_W, R_WEAK, JOIST_R_GRANT) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
    }
}

/* The model is as it was in snap, but for thread t's TLS base, now base. */
static int only_tls(joist_thread t, uint64_t base)
{
    snap.th[t].regs.tls = base;
    return memcmp(&snap, &k, sizeof k) == 0;
}

/* A set refused with want, and nothing changed at all. */
static int refused(joist_cspace cs, joist_slot s, uint64_t base, joist_err want)
{
    memcpy(&snap, &k, sizeof k);
    joist_err e = joist_thread_set_tls(&k, cs, s, base);
    if (e != want) {
        fprintf(stderr, "  set_tls(%u, %u, 0x%llx): %s, not %s\n", cs, s, (unsigned long long)base,
                joist_err_name(e), joist_err_name(want));
        return 0;
    }
    return memcmp(&snap, &k, sizeof k) == 0;
}

/* A set done, and nothing changed but t's base. */
static int set(joist_cspace cs, joist_slot s, joist_thread t, uint64_t base)
{
    memcpy(&snap, &k, sizeof k);
    return joist_thread_set_tls(&k, cs, s, base) == JOIST_OK && only_tls(t, base);
}

JT_TEST(tls_capability_errors_in_order_change_nothing)
{
    setup();
    joist_cspace dead = 0;
    while (dead < JOIST_MAX_CSPACES && k.cs[dead].live) {
        dead++;
    }
    JT_REQUIRE(dead < JOIST_MAX_CSPACES);
    JT_CHECK(refused(JOIST_MAX_CSPACES, R_W, 0x5000, JOIST_E_RANGE)); /* the space */
    JT_CHECK(refused(dead, R_W, 0x5000, JOIST_E_DEAD));
    JT_CHECK(refused(root, JOIST_CSPACE_SLOTS, 0x5000, JOIST_E_RANGE)); /* the slot */
    JT_CHECK(refused(root, JOIST_SLOT_NONE, 0x5000, JOIST_E_RANGE));
    JT_CHECK(refused(root, R_EMPTY, 0x5000, JOIST_E_EMPTY));
    JT_CHECK(refused(root, R_TASK, 0x5000, JOIST_E_TYPE));  /* a task, not a thread */
    JT_CHECK(refused(T, FEP, 0x5000, JOIST_E_TYPE));        /* an endpoint */
    JT_CHECK(refused(root, R_WEAK, 0x5000, JOIST_E_RIGHTS)); /* no CONTROL */
    /* The capability's errors come before the base's. */
    JT_CHECK(refused(root, R_EMPTY, UINT64_MAX, JOIST_E_EMPTY));
    JT_CHECK(refused(root, R_WEAK, UINT64_MAX, JOIST_E_RIGHTS));
    JT_CHECK(refused(root, R_TASK, JOIST_USER_TOP, JOIST_E_TYPE));
    /* A dead thread: its capability stays, the thread is gone. */
    JT_REQUIRE(joist_thread_kill(&k, root, R_H) == JOIST_OK);
    JT_CHECK(refused(root, R_H, 0x5000, JOIST_E_GONE));
    JT_CHECK(refused(root, R_H, UINT64_MAX, JOIST_E_GONE));
    JT_CHECK(clean());
}

JT_TEST(tls_base_not_a_user_address_is_range_and_changes_nothing)
{
    setup();
    JT_REQUIRE(set(root, R_W, w, 0x7000));
    JT_CHECK(refused(root, R_W, JOIST_USER_TOP, JOIST_E_RANGE)); /* the first that isn't */
    JT_CHECK(refused(root, R_W, JOIST_USER_TOP + 0x1000u, JOIST_E_RANGE));
    JT_CHECK(refused(root, R_W, 0xffff800000000000ull, JOIST_E_RANGE)); /* the kernel half */
    JT_CHECK(refused(root, R_W, UINT64_MAX, JOIST_E_RANGE));
    JT_CHECK(refused(T, W_SELF, UINT64_MAX, JOIST_E_RANGE)); /* its own, too */
    JT_CHECK(k.th[w].regs.tls == 0x7000);
    /* The rule is the way out's (core.h): every address below the top is
     * one, 0 and the last byte included. */
    JT_CHECK(set(root, R_W, w, JOIST_USER_TOP - 1u));
    JT_CHECK(set(root, R_W, w, 0));
    JT_CHECK(JOIST_USER_ADDR(JOIST_USER_TOP - 1u) && !JOIST_USER_ADDR(JOIST_USER_TOP));
    JT_CHECK(clean());
}

JT_TEST(tls_own_thread_and_another)
{
    setup();
    /* w sets its own base, through its capability to itself. */
    JT_CHECK(set(T, W_SELF, w, 0x601000));
    JT_CHECK(k.th[w].regs.tls == 0x601000 && k.th[w].state == JOIST_T_RUNNING);
    /* The root sets w's and h's: each changes only its own thread. */
    JT_CHECK(set(root, R_W, w, 0x602000));
    JT_CHECK(set(root, R_H, h, 0x603000));
    JT_CHECK(k.th[w].regs.tls == 0x602000 && k.th[h].regs.tls == 0x603000);
    /* What the record shows: read_regs sees it, and a write_regs of the
     * record read keeps it (one base, the record's). */
    struct joist_regs r;
    JT_REQUIRE(joist_thread_read_regs(&k, root, R_W, &r) == JOIST_OK);
    JT_CHECK(r.tls == 0x602000);
    r.pc = 0x401000;
    JT_REQUIRE(joist_thread_write_regs(&k, root, R_W, &r) == JOIST_OK);
    JT_CHECK(k.th[w].regs.tls == 0x602000 && k.th[w].regs.pc == 0x401000);
    /* Every other register as it was, whatever was there. */
    for (uint32_t i = 0; i < JOIST_REGS; i++) {
        r.r[i] = 0x1111u * (i + 1u);
    }
    r.sp = 0x7ff000;
    r.flags = 0x246;
    JT_REQUIRE(joist_thread_write_regs(&k, root, R_W, &r) == JOIST_OK);
    JT_CHECK(set(T, W_SELF, w, 0x604000));
    struct joist_regs back;
    JT_REQUIRE(joist_thread_read_regs(&k, root, R_W, &back) == JOIST_OK);
    r.tls = 0x604000;
    JT_CHECK(memcmp(&back, &r, sizeof r) == 0);
    JT_CHECK(clean());
}

JT_TEST(tls_suspended_thread_stays_suspended)
{
    setup();
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_CHECK(set(root, R_W, w, 0x605000));
    JT_CHECK(k.th[w].state == JOIST_T_SUSPENDED);
    JT_CHECK(joist_thread_resume(&k, root, R_W) == JOIST_OK);
    JT_CHECK(k.th[w].state == JOIST_T_RUNNING && k.th[w].regs.tls == 0x605000);
    JT_CHECK(clean());
}

/* w calls h through FEP; with set_it, the root sets w's base while it is
 * blocked (waiting to be received, or, with at_reply, for the reply).
 * *out: w's record after h replies. */
static void blocked_call(int set_it, int at_reply, struct joist_thread_rec *out)
{
    setup();
    struct joist_msg m = {.r = {11, 22, 33, 44}};
    JT_REQUIRE(joist_call(&k, w, FEP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    if (at_reply) {
        JT_REQUIRE(joist_recv(&k, h, FEP, JOIST_FOREVER) == JOIST_OK);
    }
    if (set_it) {
        uint8_t st = k.th[w].state;
        JT_CHECK(set(root, R_W, w, 0x606000));
        JT_CHECK(k.th[w].state == st); /* still blocked, still queued (the whole model) */
    }
    if (!at_reply) {
        JT_REQUIRE(joist_recv(&k, h, FEP, JOIST_FOREVER) == JOIST_OK);
    }
    struct joist_msg rep = {.r = {55, 66, 77, 88}};
    JT_REQUIRE(joist_reply(&k, h, &rep) == JOIST_OK);
    JT_CHECK(k.th[w].state == JOIST_T_RUNNING && k.th[w].result == JOIST_OK &&
             k.th[w].msg.r[0] == 55 && k.th[w].msg.r[3] == 88);
    JT_CHECK(clean());
    *out = k.th[w];
}

JT_TEST(tls_blocked_thread_gets_its_calls_outputs)
{
    for (int at_reply = 0; at_reply < 2; at_reply++) {
        struct joist_thread_rec without, with;
        memset(&without, 0, sizeof without);
        memset(&with, 0xa5, sizeof with);
        blocked_call(0, at_reply, &without);
        blocked_call(1, at_reply, &with);
        JT_CHECK(with.regs.tls == 0x606000);
        with.regs.tls = without.regs.tls;
        JT_CHECK(memcmp(&with, &without, sizeof with) == 0); /* all else as without the set */
    }
}

static void off_cpu_hook(void *ctx, uint32_t t, uint32_t cpu)
{
    (void)t;
    (void)cpu;
    ++*(unsigned *)ctx;
}

JT_TEST(tls_thread_on_another_cpu_stays_there)
{
    setup();
    unsigned told = 0;
    joist_thread t;
    JT_REQUIRE(joist_sc_create(&k, root, 3, 5, 10, 10) == JOIST_OK &&
               joist_sc_bind(&k, root, 3, R_W) == JOIST_OK);
    JT_REQUIRE(joist_sched_pick_on(&k, 2, &t) == JOIST_OK && t == w && k.th[w].cpu == 3);
    k.hooks.off_cpu = off_cpu_hook;
    k.hooks.ctx = &told;
    k.resched = 0;
    /* Unlike write_regs (test_smp.c), nothing of the scheduler's moves:
     * the base is no register the way in saves, so the record keeps it
     * and the way out loads it, on that CPU, the next time. */
    JT_CHECK(set(root, R_W, w, 0x607000));
    JT_CHECK(told == 0 && k.th[w].cpu == 3 && k.on_cpu[2] == w + 1u && k.resched == 0);
    JT_CHECK(set(T, W_SELF, w, 0x608000)); /* its own, as from that CPU */
    JT_CHECK(told == 0 && k.th[w].cpu == 3);
    k.hooks = (struct joist_hooks){0};
    JT_CHECK(clean());
}
