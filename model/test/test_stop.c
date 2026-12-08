/* SPDX-License-Identifier: GPL-3.0-only */
/* test_stop.c - a suspend that doesn't abort (0010, amended 2026-12-03).
 *
 * thread_suspend of a blocked thread marks it stopped and leaves it in its
 * wait: each way that wait can end is tested here with the thread stopped
 * (a Call received and answered, a reply, a Recv, a notification, a
 * deadline, the peer's death, the object's death, an abort, the thread's
 * kill and its task's, a fault's verdict and a pager's pass, the direct
 * hand-over), and in each it ends as it would have, its result in its
 * record, and the thread is SUSPENDED, never ready, until it is resumed.
 * Resume of a stopped thread clears the mark and leaves it in its wait.
 *
 * The root makes a task T with threads c (a client), s (a server) and w (a
 * waiter), and an extra thread x; T holds an endpoint EP, a notification
 * N, and a reply object RO. Each thread's control capability is in the
 * root's slot of the same name. */
#include "harness.h"
#include "internal.h"
#include "joist/core.h"

static struct joist_kernel k;
static joist_cspace root, T;
static joist_thread c, s, w, x;

enum { R_TASK = 0, R_C = 1, R_S = 2, R_W = 3, R_X = 4, R_SC = 5, R_SC2 = 6, R_SELF = 7 };
enum { EP = 0, N = 1, RO = 2, FEP = 3, PEP = 4, HCAP = 5 }; /* T's slots */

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
    if (joist_boot(&k, 64, &root) != JOIST_OK || joist_task_create(&k, root, 30, R_TASK) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
        return;
    }
    T = k.obj[k.cs[root].slot[R_TASK].obj - 1u].target - 1u;
    if (joist_thread_spawn(&k, root, R_TASK, R_C, &c) != JOIST_OK ||
        joist_thread_spawn(&k, root, R_TASK, R_S, &s) != JOIST_OK ||
        joist_thread_spawn(&k, root, R_TASK, R_W, &w) != JOIST_OK ||
        joist_thread_spawn(&k, root, R_TASK, R_X, &x) != JOIST_OK ||
        joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, EP) != JOIST_OK ||
        joist_obj_create(&k, T, JOIST_OBJ_NOTIFICATION, N) != JOIST_OK ||
        joist_obj_create(&k, T, JOIST_OBJ_REPLY, RO) != JOIST_OK) {
        jt_fail(__FILE__, __LINE__, "the test's world could not be set up as written", 0);
    }
}

static uint32_t ep_obj(void)
{
    return k.cs[T].slot[EP].obj - 1u;
}

/* Stopped in its wait: still blocked in `state`, marked, on no run queue. */
static int stopped_in(joist_thread t, uint8_t state)
{
    return k.th[t].state == state && k.th[t].stopped && k.th[t].rq_on == 0 && k.th[t].cpu == 0;
}

/* Its wait over: suspended with `result`, unmarked, on no run queue. */
static int stopped_with(joist_thread t, joist_err result)
{
    return k.th[t].state == JOIST_T_SUSPENDED && !k.th[t].stopped && k.th[t].result == result &&
           k.th[t].rq_on == 0;
}

JT_TEST(stop_running_thread_suspends_and_resumes)
{
    setup();
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_CHECK(k.th[c].state == JOIST_T_SUSPENDED && !k.th[c].stopped);
    JT_CHECK(joist_thread_suspend(&k, root, R_C) == JOIST_OK && k.th[c].state == JOIST_T_SUSPENDED);
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_C) == JOIST_OK);
    JT_CHECK(k.th[c].state == JOIST_T_RUNNING);
    JT_CHECK(joist_thread_resume(&k, root, R_C) == JOIST_E_STATE); /* neither: refused */
    JT_CHECK(clean());
}

JT_TEST(stop_blocked_thread_stays_in_its_wait)
{
    setup();
    JT_REQUIRE(joist_recv(&k, s, EP, 50) == JOIST_BLOCKED);
    uint64_t deadline = k.th[s].deadline;
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    JT_CHECK(stopped_in(s, JOIST_T_BLOCKED_RECV));
    JT_CHECK(k.obj[ep_obj()].qhead == s + 1u && k.th[s].deadline == deadline);
    /* A second suspend changes nothing; a blocked thread unmarked is
     * neither suspended nor stopped, and resume refuses it. */
    JT_CHECK(joist_thread_suspend(&k, root, R_S) == JOIST_OK && stopped_in(s, JOIST_T_BLOCKED_RECV));
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_S) == JOIST_OK);
    JT_CHECK(k.th[s].state == JOIST_T_BLOCKED_RECV && !k.th[s].stopped &&
             k.obj[ep_obj()].qhead == s + 1u);
    JT_CHECK(joist_thread_resume(&k, root, R_S) == JOIST_E_STATE);
    JT_CHECK(clean());
    /* Unmarked, its wait ends as any: ready. */
    struct joist_msg m = {.r = {5}};
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_CHECK(k.th[s].state == JOIST_T_RUNNING && k.th[s].msg.r[0] == 5);
    JT_CHECK(clean());
}

/* A Call not yet received: stopped while queued, then received, then
 * answered. The answer is delivered, not refused. */
JT_TEST(stop_call_received_and_answered)
{
    setup();
    struct joist_msg m = {.r = {11, 12}};
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_CHECK(stopped_in(c, JOIST_T_BLOCKED_SEND) && k.obj[ep_obj()].qhead == c + 1u);
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_OK);
    JT_CHECK(k.th[s].msg.r[0] == 11 && k.th[s].reply_to == c + 1u);
    JT_CHECK(stopped_in(c, JOIST_T_BLOCKED_REPLY)); /* received: still stopped */
    JT_CHECK(clean());
    struct joist_msg ans = {.r = {99}};
    JT_CHECK(joist_reply(&k, s, &ans) == JOIST_OK);
    JT_CHECK(stopped_with(c, JOIST_OK) && k.th[c].msg.r[0] == 99);
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_C) == JOIST_OK);
    JT_CHECK(k.th[c].state == JOIST_T_RUNNING && k.th[c].msg.r[0] == 99);
    JT_CHECK(clean());
}

/* A Call already received: the server's windows on it still work (the
 * caller is still waiting), and the reply, saved and sent later, reaches it. */
JT_TEST(stop_waiting_for_reply_then_saved_reply)
{
    setup();
    struct joist_msg m = {.r = {1}};
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_CHECK(stopped_in(c, JOIST_T_BLOCKED_REPLY));
    JT_REQUIRE(joist_reply_save(&k, s, RO) == JOIST_OK);
    JT_CHECK(clean());
    struct joist_msg ans = {.r = {42}};
    JT_CHECK(joist_reply_saved(&k, s, RO, &ans) == JOIST_OK);
    JT_CHECK(stopped_with(c, JOIST_OK) && k.th[c].msg.r[0] == 42);
    JT_CHECK(clean());
}

/* A Recv: stopped while waiting, then a Call arrives. The server gets the
 * message and the reply capability, and stops; resumed, it answers. */
JT_TEST(stop_recv_gets_a_call)
{
    setup();
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    struct joist_msg m = {.r = {7}};
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_CHECK(stopped_with(s, JOIST_OK) && k.th[s].msg.r[0] == 7 && k.th[s].reply_to == c + 1u);
    JT_CHECK(k.th[c].state == JOIST_T_BLOCKED_REPLY && !k.th[c].stopped);
    JT_CHECK(joist_reply(&k, s, &m) == JOIST_E_STATE); /* it can't act */
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_S) == JOIST_OK);
    JT_CHECK(joist_reply(&k, s, &m) == JOIST_OK && k.th[c].state == JOIST_T_RUNNING);
    JT_CHECK(clean());
}

/* A ReplyRecv: the reply goes, and the receive is stopped like a Recv. */
JT_TEST(stop_reply_recv_receive_part)
{
    setup();
    struct joist_msg m = {.r = {3}};
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_reply_recv(&k, s, &m, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_CHECK(k.th[c].state == JOIST_T_RUNNING);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_call(&k, w, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_CHECK(stopped_with(s, JOIST_OK) && k.th[s].reply_to == w + 1u);
    JT_CHECK(clean());
}

/* A notification's bit: the waiter gets the bits (none lost, I2). */
JT_TEST(stop_wait_gets_a_signal)
{
    setup();
    JT_REQUIRE(joist_cap_mint(&k, T, N, 8, JOIST_R_SEND, 0x4) == JOIST_OK);
    JT_REQUIRE(joist_wait(&k, w, N, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_CHECK(stopped_in(w, JOIST_T_BLOCKED_WAIT));
    JT_REQUIRE(joist_signal(&k, c, 8) == JOIST_OK);
    JT_CHECK(stopped_with(w, JOIST_OK) && k.th[w].badge == 0x4);
    JT_CHECK(k.obj[k.cs[T].slot[N].obj - 1u].word == 0); /* delivered, not left pending */
    JT_CHECK(clean());
}

/* A deadline passes: the Recv's, a queued Call's, a Call waiting for its
 * reply (whose server's reply then finds nobody). */
JT_TEST(stop_deadline_passes)
{
    setup();
    struct joist_msg m = {0};
    JT_REQUIRE(joist_recv(&k, s, EP, 5) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_wait(&k, w, N, 5) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_CHECK(joist_sched_next_event(&k, JOIST_MAX_THREADS) == k.now + 5u); /* still timed */
    joist_tick(&k, 10);
    JT_CHECK(stopped_with(s, JOIST_E_TIMEOUT) && k.obj[ep_obj()].qhead == 0);
    JT_CHECK(stopped_with(w, JOIST_E_TIMEOUT));
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_call(&k, c, EP, &m, 5) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_CHECK(stopped_in(c, JOIST_T_BLOCKED_REPLY));
    joist_tick(&k, 10);
    JT_CHECK(stopped_with(c, JOIST_E_TIMEOUT));
    JT_CHECK(joist_reply(&k, s, &m) == JOIST_E_PEER);
    JT_CHECK(clean());
}

/* The peer dies: the server killed under a stopped caller; the endpoint
 * gone under a stopped receiver and a stopped sender. */
JT_TEST(stop_peer_dies)
{
    setup();
    struct joist_msg m = {0};
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_REQUIRE(joist_thread_kill(&k, root, R_S) == JOIST_OK);
    JT_CHECK(stopped_with(c, JOIST_E_PEER));
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_C) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, w, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_REQUIRE(joist_cap_delete(&k, T, EP) == JOIST_OK); /* the last receive right */
    JT_CHECK(stopped_with(w, JOIST_E_GONE));
    JT_CHECK(clean());
}

/* An abort ends a stopped thread's wait, and it is suspended (0010): in
 * each blocked state; the late reply to an aborted Call finds nobody. */
JT_TEST(stop_abort_ends_the_wait_suspended)
{
    setup();
    struct joist_msg m = {0};
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_thread_abort(&k, root, R_S) == JOIST_OK);
    JT_CHECK(stopped_with(s, JOIST_E_ABORTED) && k.obj[ep_obj()].qhead == 0);
    JT_CHECK(clean());
    /* An abort of a suspended thread changes nothing. */
    JT_REQUIRE(joist_thread_abort(&k, root, R_S) == JOIST_OK);
    JT_CHECK(stopped_with(s, JOIST_E_ABORTED));
    JT_REQUIRE(joist_thread_resume(&k, root, R_S) == JOIST_OK);
    JT_CHECK(k.th[s].state == JOIST_T_RUNNING);
    /* Waiting for the reply. */
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_REQUIRE(joist_thread_abort(&k, root, R_C) == JOIST_OK);
    JT_CHECK(stopped_with(c, JOIST_E_ABORTED));
    JT_CHECK(joist_reply(&k, s, &m) == JOIST_E_PEER);
    /* A queued Call; a wait. */
    JT_REQUIRE(joist_thread_resume(&k, root, R_C) == JOIST_OK);
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_REQUIRE(joist_thread_abort(&k, root, R_C) == JOIST_OK);
    JT_CHECK(stopped_with(c, JOIST_E_ABORTED) && k.obj[ep_obj()].qhead == 0);
    JT_REQUIRE(joist_wait(&k, w, N, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_REQUIRE(joist_thread_abort(&k, root, R_W) == JOIST_OK);
    JT_CHECK(stopped_with(w, JOIST_E_ABORTED));
    JT_CHECK(clean());
    /* Not stopped, an abort makes it ready, as before. */
    JT_REQUIRE(joist_thread_resume(&k, root, R_W) == JOIST_OK);
    JT_REQUIRE(joist_wait(&k, w, N, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_abort(&k, root, R_W) == JOIST_OK);
    JT_CHECK(k.th[w].state == JOIST_T_RUNNING && k.th[w].result == JOIST_E_ABORTED);
    JT_CHECK(clean());
}

/* A stopped thread killed, and a stopped thread's task destroyed: gone,
 * off its queue, its mark with it; the queues and the reply links sound. */
JT_TEST(stop_killed_and_task_destroyed)
{
    setup();
    struct joist_msg m = {0};
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_thread_kill(&k, root, R_S) == JOIST_OK);
    JT_CHECK(k.th[s].state == JOIST_T_FREE && !k.th[s].stopped && k.obj[ep_obj()].qhead == 0);
    JT_CHECK(clean());
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_REQUIRE(joist_wait(&k, w, N, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_REQUIRE(joist_task_destroy(&k, root, R_TASK) == JOIST_OK);
    JT_REQUIRE(joist_continue(&k, 0) == JOIST_OK);
    JT_CHECK(k.th[c].state == JOIST_T_FREE && !k.th[c].stopped);
    JT_CHECK(k.th[w].state == JOIST_T_FREE && !k.th[w].stopped);
    JT_CHECK(clean());
}

/* The direct switch (Phase 3 step 8): a Call to a passive server stopped in
 * its Recv lends it the caller's context, but it is suspended, and the
 * hand-over is to no one; the reply to a stopped caller likewise. */
JT_TEST(stop_direct_switch_to_no_one)
{
    setup();
    struct joist_msg m = {0};
    joist_thread t;
    JT_REQUIRE(joist_sc_create(&k, root, R_SC, 5, 100, 100) == JOIST_OK);
    JT_REQUIRE(joist_sc_bind(&k, root, R_SC, R_C) == JOIST_OK);
    uint32_t sc = k.cs[root].slot[R_SC].obj;
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_sched_pick(&k, &t) == JOIST_OK && t == c);
    uint64_t place = k.th[c].ready_seq;
    joist_sched_hold(&k);
    JT_REQUIRE(joist_call(&k, c, EP, &m, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_CHECK(k.th[s].run_sc == sc && k.th[c].sc_to == s + 1u); /* lent, as to any server */
    JT_CHECK(stopped_with(s, JOIST_OK));
    JT_CHECK(joist_sched_handed(&k, c, place, s) == JOIST_MAX_THREADS);
    joist_sched_settle(&k);
    JT_CHECK(joist_sched_pick(&k, &t) == JOIST_E_EMPTY); /* nobody runs */
    JT_CHECK(clean());
    /* Resumed, it runs on the loan; then the caller is stopped, and the
     * reply's hand-over back is to no one, the context with the caller. */
    JT_REQUIRE(joist_thread_resume(&k, root, R_S) == JOIST_OK);
    JT_REQUIRE(joist_sched_pick(&k, &t) == JOIST_OK && t == s);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    JT_CHECK(stopped_in(c, JOIST_T_BLOCKED_REPLY));
    place = k.th[s].ready_seq;
    joist_sched_hold(&k);
    JT_REQUIRE(joist_reply_recv(&k, s, &m, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_CHECK(stopped_with(c, JOIST_OK) && k.th[c].run_sc == sc && k.th[s].run_sc == 0);
    JT_CHECK(joist_sched_handed(&k, s, place, c) == JOIST_MAX_THREADS);
    joist_sched_settle(&k);
    JT_CHECK(joist_sched_pick(&k, &t) == JOIST_E_EMPTY);
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_C) == JOIST_OK);
    JT_CHECK(joist_sched_pick(&k, &t) == JOIST_OK && t == c);
    JT_CHECK(clean());
}

/* A fault call: the handler's verdict on a stopped faulting thread. Resume:
 * the fault is resolved and the thread suspended; terminate: gone. */
JT_TEST(stop_fault_verdict)
{
    setup();
    const joist_slot rs[] = {HCAP};
    JT_REQUIRE(joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, FEP) == JOIST_OK);
    JT_REQUIRE(joist_recv_slots(&k, s, rs, 1) == JOIST_OK);
    JT_REQUIRE(joist_thread_set_fault(&k, root, R_W, FEP, 0) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, s, FEP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_fault(&k, w, JOIST_FAULT_GP, 0, 0, 0) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_CHECK(stopped_in(w, JOIST_T_BLOCKED_REPLY) && k.th[w].faulting);
    struct joist_msg v = {.r = {JOIST_FAULT_RESUME}};
    JT_CHECK(joist_reply(&k, s, &v) == JOIST_OK);
    JT_CHECK(stopped_with(w, JOIST_OK) && !k.th[w].faulting && k.th[w].fault_route == 0);
    JT_CHECK(clean());
    JT_REQUIRE(joist_thread_resume(&k, root, R_W) == JOIST_OK);
    JT_CHECK(k.th[w].state == JOIST_T_RUNNING);
    JT_REQUIRE(joist_cap_delete(&k, T, HCAP) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, s, FEP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_fault(&k, w, JOIST_FAULT_GP, 0, 0, 0) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    v.r[0] = 1; /* anything else: terminate */
    JT_CHECK(joist_reply(&k, s, &v) == JOIST_OK);
    JT_CHECK(k.th[w].state == JOIST_T_FREE && !k.th[w].stopped);
    JT_CHECK(clean());
}

/* A pager's PASS (0027): a stopped thread's fault isn't over at the pass;
 * it goes to the exception handler still stopped, and stops when that
 * handler's verdict comes. */
JT_TEST(stop_fault_passed_on_stays_stopped)
{
    setup();
    const joist_slot rs[] = {HCAP};
    JT_REQUIRE(joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, FEP) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, PEP) == JOIST_OK);
    JT_REQUIRE(joist_task_set_pager(&k, root, R_TASK, PEP, JOIST_FAULT_NO_THREAD_CAP) == JOIST_OK);
    JT_REQUIRE(joist_thread_set_fault(&k, root, R_W, FEP, 0) == JOIST_OK);
    JT_REQUIRE(joist_recv_slots(&k, s, rs, 1) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, x, PEP, JOIST_FOREVER) == JOIST_BLOCKED); /* the pager */
    JT_REQUIRE(joist_fault(&k, w, JOIST_FAULT_PAGE, 0x1000, 0, JOIST_ACCESS_READ) == JOIST_BLOCKED);
    JT_CHECK(k.th[w].fault_route == JOIST_ROUTE_PAGER);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    /* The handler isn't receiving yet: the pass queues the second call. */
    struct joist_msg pass = {.r = {JOIST_FAULT_PASS, JOIST_SEGV_MAPERR}};
    JT_CHECK(joist_reply(&k, x, &pass) == JOIST_OK);
    JT_CHECK(stopped_in(w, JOIST_T_BLOCKED_SEND) && k.th[w].fault_route == JOIST_ROUTE_PASSED);
    JT_CHECK(clean());
    JT_REQUIRE(joist_recv(&k, s, FEP, JOIST_FOREVER) == JOIST_OK);
    JT_CHECK(stopped_in(w, JOIST_T_BLOCKED_REPLY));
    struct joist_msg v = {.r = {JOIST_FAULT_RESUME}};
    JT_CHECK(joist_reply(&k, s, &v) == JOIST_OK);
    JT_CHECK(stopped_with(w, JOIST_OK) && !k.th[w].faulting);
    JT_CHECK(clean());
    /* And with the handler already receiving: the pass is delivered at once. */
    JT_REQUIRE(joist_thread_resume(&k, root, R_W) == JOIST_OK);
    JT_REQUIRE(joist_cap_delete(&k, T, HCAP) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, x, PEP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_recv(&k, s, FEP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_fault(&k, w, JOIST_FAULT_PAGE, 0x1000, 0, JOIST_ACCESS_READ) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_CHECK(joist_reply(&k, x, &pass) == JOIST_OK);
    JT_CHECK(stopped_in(w, JOIST_T_BLOCKED_REPLY) && k.th[w].fault_route == JOIST_ROUTE_PASSED);
    JT_CHECK(clean());
    /* The handler's verdict: suspended, the fault resolved. */
    JT_CHECK(joist_reply(&k, s, &v) == JOIST_OK && stopped_with(w, JOIST_OK));
    JT_CHECK(clean());
}

/* An unresolved fault (its handler gone) on a stopped thread: suspended,
 * as without the mark (0009). */
JT_TEST(stop_fault_unresolved)
{
    setup();
    JT_REQUIRE(joist_obj_create(&k, T, JOIST_OBJ_ENDPOINT, FEP) == JOIST_OK);
    JT_REQUIRE(joist_thread_set_fault(&k, root, R_W, FEP, 0) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, s, FEP, JOIST_FOREVER) == JOIST_BLOCKED);
    JT_REQUIRE(joist_fault(&k, w, JOIST_FAULT_GP, 0, 0, 0) == JOIST_BLOCKED);
    JT_REQUIRE(joist_thread_suspend(&k, root, R_W) == JOIST_OK);
    JT_REQUIRE(joist_thread_kill(&k, root, R_S) == JOIST_OK);
    JT_CHECK(stopped_with(w, JOIST_E_PEER) && !k.th[w].faulting);
    JT_CHECK(clean());
}

/* The invariants reject the mark where it can't be: on a running, a
 * suspended or a free thread; and a stopped thread on a run queue. */
JT_TEST(stop_invariants_reject_a_misplaced_mark)
{
    char msg[200];
    setup();
    JT_REQUIRE(clean());
    k.th[c].stopped = 1; /* running */
    JT_CHECK(joist_check_invariants(&k, msg, sizeof msg) != 0);
    k.th[c].stopped = 0;
    JT_REQUIRE(joist_thread_suspend(&k, root, R_C) == JOIST_OK);
    k.th[c].stopped = 1; /* suspended */
    JT_CHECK(joist_check_invariants(&k, msg, sizeof msg) != 0);
    k.th[c].stopped = 0;
    k.th[JOIST_MAX_THREADS - 1u].stopped = 1; /* free */
    JT_CHECK(joist_check_invariants(&k, msg, sizeof msg) != 0);
    k.th[JOIST_MAX_THREADS - 1u].stopped = 0;
    JT_REQUIRE(joist_recv(&k, s, EP, JOIST_FOREVER) == JOIST_BLOCKED);
    k.th[s].stopped = 2; /* not a mark */
    JT_CHECK(joist_check_invariants(&k, msg, sizeof msg) != 0);
    k.th[s].stopped = 1;
    JT_CHECK(clean());
}
