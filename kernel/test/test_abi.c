/* SPDX-License-Identifier: GPL-3.0-only */
/* test_abi.c - the system-call ABI (Phase 3 step 4; sys/abi.h): threads
 * driven through their saved registers only, as the kernel drives them. */
#include "abi.h"
#include "harness.h"
#include "internal.h"

#include <stdlib.h>
#include <string.h>

static struct joist_kernel k;
static struct abi_env env;
static joist_cspace root;
static struct vm_space nowhere; /* debug_write's space: nothing mapped */

static const struct vm_space *user = &nowhere; /* what space_of answers */

static const struct vm_space *space_of(void *ctx, uint32_t s)
{
    (void)ctx;
    (void)s;
    return user;
}

/* A little simulated memory, for the calls that read or write the caller's:
 * one writable user page at UPAGE, a read-only one after it. */
#define UPAGE 0x400000ull
#define UMEM_BASE 0x100000ull
static uint8_t umem[8 * 4096u] __attribute__((aligned(4096)));
static uint32_t unext;
static struct vm_space uspace;

static kerr uget(void *ctx, uint64_t *pa)
{
    (void)ctx;
    if (unext == sizeof umem / 4096u) {
        return KERR_NOMEM;
    }
    memset(&umem[unext * 4096u], 0, 4096u);
    *pa = UMEM_BASE + (uint64_t)unext++ * 4096u;
    return KERR_OK;
}

static void *uptr(void *ctx, uint64_t pa)
{
    (void)ctx;
    return &umem[pa - UMEM_BASE];
}

static uint8_t *with_user_memory(void)
{
    uint64_t pa;
    uint64_t ro;
    unext = 0;
    if (vm_create(&uspace, uget, uptr, NULL) != KERR_OK || uget(NULL, &pa) != KERR_OK ||
        uget(NULL, &ro) != KERR_OK ||
        vm_map(&uspace, UPAGE, pa, 4096u, VM_PAGE, VM_USER | VM_W) != KERR_OK ||
        vm_map(&uspace, UPAGE + 4096u, ro, 4096u, VM_PAGE, VM_USER) != KERR_OK) {
        abort();
    }
    user = &uspace;
    return uptr(NULL, pa);
}

static void out(void *ctx, const uint8_t *buf, size_t n)
{
    (void)ctx;
    (void)buf;
    (void)n;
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

static void setup(void)
{
    joist_init(&k);
    (void)joist_boot(&k, 64, &root);
    memset(&env, 0, sizeof env);
    user = &nowhere;
    env.k = &k;
    env.space_of = space_of;
    env.out = out;
}

/* Make a call from thread t: number and arguments into its registers. */
static int sys(uint32_t t, uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    struct joist_regs *r = &k.th[t].regs;
    r->r[ABI_RAX] = nr;
    r->r[ABI_RDI] = a0;
    r->r[ABI_RSI] = a1;
    r->r[ABI_RDX] = a2;
    r->r[ABI_R10] = a3;
    return abi_syscall(&env, t);
}

JT_TEST(abi_unknown_call_changes_nothing_else)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    for (unsigned i = 0; i < 16u; i++) {
        k.th[t].regs.r[i] = 0x1111u * (i + 1u);
    }
    struct joist_regs before = k.th[t].regs;
    before.r[ABI_RAX] = (uint64_t)0 - SYS_E_NOSYS;
    k.th[t].regs.r[ABI_RAX] = 7; /* unused */
    JT_CHECK(abi_syscall(&env, t) == ABI_DONE);
    JT_CHECK(memcmp(&k.th[t].regs, &before, sizeof before) == 0);
    k.th[t].regs.r[ABI_RAX] = 0x1234567890ull;
    JT_CHECK(abi_syscall(&env, t) == ABI_DONE &&
             k.th[t].regs.r[ABI_RAX] == (uint64_t)0 - SYS_E_NOSYS);
}

JT_TEST(abi_call_recv_reply_through_registers)
{
    setup();
    joist_thread c;
    joist_thread s;
    JT_REQUIRE(joist_thread_create(&k, root, &c) == JOIST_OK);
    JT_REQUIRE(joist_thread_create(&k, root, &s) == JOIST_OK);
    JT_REQUIRE(sys(s, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 0, 0, 0) == ABI_DONE &&
               k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(s, ABI_CAP_MINT, 0, 1, JOIST_R_SEND, 42) == ABI_DONE &&
               k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    for (unsigned i = 0; i < 4u; i++) {
        k.th[c].regs.r[ABI_R12 + i] = 100u + i;
    }
    k.th[c].regs.r[ABI_R9] = 0;
    JT_CHECK(sys(c, ABI_CALL, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(sys(s, ABI_RECV, 0, JOIST_FOREVER, 0, 0) == ABI_DONE);
    JT_CHECK(k.th[s].regs.r[ABI_RAX] == JOIST_OK && k.th[s].regs.r[ABI_RDX] == 42);
    JT_CHECK(k.th[s].regs.r[ABI_R12] == 100 && k.th[s].regs.r[ABI_R15] == 103);
    k.th[s].regs.r[ABI_R12] = 7;
    k.th[s].regs.r[ABI_R9] = 0;
    JT_CHECK(sys(s, ABI_REPLY, 0, 0, 0, 0) == ABI_DONE && k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    /* The caller's outputs are written when it is about to run again. */
    JT_CHECK(env.pending[c]);
    abi_complete(&env, c);
    JT_CHECK(!env.pending[c] && k.th[c].regs.r[ABI_RAX] == JOIST_OK &&
             k.th[c].regs.r[ABI_R12] == 7);
    JT_CHECK(clean());
}

/* Decision 0032's calls through registers: the window set by the thread
 * itself, the copies through the reply the server holds (0xffffffff: its
 * own), the bytes copied in RDX. Nothing is mapped here, so a copy the
 * kernel allows stops at once (0 bytes); which bytes move is the model's
 * test (model/test/test_window.c). */
JT_TEST(abi_window_calls_take_their_registers)
{
    setup();
    joist_thread c;
    joist_thread s;
    JT_REQUIRE(joist_thread_create(&k, root, &c) == JOIST_OK);
    JT_REQUIRE(joist_thread_create(&k, root, &s) == JOIST_OK);
    JT_REQUIRE(sys(s, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 0, 0, 0) == ABI_DONE &&
               k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(sys(c, ABI_THREAD_WINDOW, 2, 0x10000, 100, 0) == ABI_DONE &&
             k.th[c].regs.r[ABI_RAX] == JOIST_E_RANGE); /* no such kind */
    JT_CHECK(sys(c, ABI_THREAD_WINDOW, 0, 0x10000, 100, 0) == ABI_DONE &&
             k.th[c].regs.r[ABI_RAX] == JOIST_OK && k.th[c].win[0].va == 0x10000 &&
             k.th[c].win[0].len == 100);
    JT_CHECK(sys(s, ABI_REPLY_READ, 0xffffffffu, 0, 0x20000, 10) == ABI_DONE &&
             k.th[s].regs.r[ABI_RAX] == JOIST_E_NOREPLY); /* no call held */
    k.th[c].regs.r[ABI_R9] = 0;
    JT_REQUIRE(sys(c, ABI_CALL, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(s, ABI_RECV, 0, JOIST_FOREVER, 0, 0) == ABI_DONE);
    JT_CHECK(sys(s, ABI_REPLY_WRITE, 0xffffffffu, 0, 0x20000, 10) == ABI_DONE &&
             k.th[s].regs.r[ABI_RAX] == JOIST_E_STATE); /* no write window */
    JT_CHECK(sys(s, ABI_REPLY_READ, 0xffffffffu, 95, 0x20000, 10) == ABI_DONE &&
             k.th[s].regs.r[ABI_RAX] == JOIST_E_RANGE); /* past the window */
    k.th[s].regs.r[ABI_RDX] = 77;
    JT_CHECK(sys(s, ABI_REPLY_READ, 0xffffffffu, 90, 0x20000, 10) == ABI_DONE &&
             k.th[s].regs.r[ABI_RAX] == JOIST_OK && k.th[s].regs.r[ABI_RDX] == 0);
    JT_CHECK(sys(s, ABI_REPLY_READ, 5, 0, 0x20000, 10) == ABI_DONE &&
             k.th[s].regs.r[ABI_RAX] == JOIST_E_EMPTY); /* slot 5: no reply object */
    JT_CHECK(clean());
}

JT_TEST(abi_capabilities_in_r9)
{
    setup();
    struct joist_msg m = {0};
    m.ncaps = 2;
    m.cap[0] = 5;
    m.mask[0] = JOIST_R_SEND;
    m.cap[1] = JOIST_SLOT_NONE;
    struct joist_msg back;
    abi_caps_unpack(abi_caps_pack(&m), &back);
    JT_CHECK(back.ncaps == 2 && back.cap[0] == 5 && back.mask[0] == JOIST_R_SEND);
    JT_CHECK(back.cap[1] == JOIST_CSPACE_SLOTS); /* "none" sent is out of range */
    /* Through a call: the server names a receive slot, the client sends a
     * notification capability, and the server's R9 says where it landed. */
    joist_thread c;
    joist_thread s;
    JT_REQUIRE(joist_thread_create(&k, root, &c) == JOIST_OK);
    JT_REQUIRE(joist_thread_create(&k, root, &s) == JOIST_OK);
    JT_REQUIRE(sys(s, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 0, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(c, ABI_OBJ_CREATE, JOIST_OBJ_NOTIFICATION, 3, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(s, ABI_RECV_SLOTS, 9, 10, 1, 0) == ABI_DONE && k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(s, ABI_RECV, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    struct joist_msg send = {0};
    send.ncaps = 1;
    send.cap[0] = 3;
    send.mask[0] = JOIST_R_SEND;
    k.th[c].regs.r[ABI_R9] = abi_caps_pack(&send);
    JT_REQUIRE(sys(c, ABI_CALL, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    abi_complete(&env, s);
    struct joist_msg got;
    abi_caps_unpack(k.th[s].regs.r[ABI_R9], &got);
    JT_CHECK(got.ncaps == 1 && got.cap[0] == 9);
    struct joist_cap cap;
    JT_CHECK(joist_cap_read(&k, root, 9, &cap) == JOIST_OK && cap.rights == JOIST_R_SEND);
    JT_CHECK(clean());
}

JT_TEST(abi_wide_slot_arguments_are_out_of_range)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 0, 0, 0) == ABI_DONE);
    /* 2^32 + 0 must not become slot 0. */
    JT_CHECK(sys(t, ABI_CAP_DELETE, (1ull << 32), 0, 0, 0) == ABI_DONE &&
             k.th[t].regs.r[ABI_RAX] == JOIST_E_RANGE);
    struct joist_cap c;
    JT_CHECK(joist_cap_read(&k, root, 0, &c) == JOIST_OK);
    JT_CHECK(sys(t, ABI_SC_CREATE, 5, 256, 1, 1) == ABI_DONE &&
             k.th[t].regs.r[ABI_RAX] == JOIST_E_RIGHTS); /* a priority past 255 */
    JT_CHECK(clean());
}

JT_TEST(abi_spawn_starts_at_pc_and_sp)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_TASK_CREATE, 10, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_THREAD_SPAWN, 0, 1, 0x401000, 0x7ff000) == ABI_DONE &&
               k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    uint32_t nt = k.obj[k.cs[root].slot[1].obj - 1u].target - 1u;
    JT_CHECK(k.th[nt].state == JOIST_T_RUNNING && k.th[nt].regs.pc == 0x401000 &&
             k.th[nt].regs.sp == 0x7ff000 && k.th[nt].regs.r[ABI_RAX] == 0);
    JT_CHECK(clean());
}

/* A thread killed while its call waits, and a new thread spawned into its
 * slot: the dead call's outputs must not land in the new thread's
 * registers (found by libports' test, Phase 5 step 8: a spawned thread's
 * start argument in RDX became 0). */
JT_TEST(abi_spawn_into_a_killed_callers_slot)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_TASK_CREATE, 10, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_THREAD_SPAWN, 0, 1, 0x401000, 0x7ff000) == ABI_DONE &&
               k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    uint32_t nt = k.obj[k.cs[root].slot[1].obj - 1u].target - 1u;
    /* It calls an endpoint nobody receives on, and waits. */
    JT_REQUIRE(sys(nt, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 0, 0, 0) == ABI_DONE &&
               k.th[nt].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(nt, ABI_CAP_MINT, 0, 1, JOIST_R_SEND, 9) == ABI_DONE &&
               k.th[nt].regs.r[ABI_RAX] == JOIST_OK);
    k.th[nt].regs.r[ABI_R9] = 0;
    JT_REQUIRE(sys(nt, ABI_CALL, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING && env.pending[nt]);
    /* Killed there; a new thread in the same task, in the same slot. */
    JT_REQUIRE(sys(t, ABI_THREAD_KILL, 1, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(k.th[nt].state == JOIST_T_FREE);
    JT_REQUIRE(sys(t, ABI_THREAD_SPAWN, 0, 2, 0x402000, 0x7fe000) == ABI_DONE &&
               k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    uint32_t nt2 = k.obj[k.cs[root].slot[2].obj - 1u].target - 1u;
    JT_REQUIRE(nt2 == nt); /* (the case: the slot reused) */
    /* Its registers set before it first runs (glibc's start argument). */
    k.th[nt2].regs.r[ABI_RDX] = 0x1234;
    abi_complete(&env, nt2);
    JT_CHECK(!env.pending[nt2]);
    JT_CHECK(k.th[nt2].regs.pc == 0x402000 && k.th[nt2].regs.sp == 0x7fe000 &&
             k.th[nt2].regs.r[ABI_RAX] == 0 && k.th[nt2].regs.r[ABI_RDX] == 0x1234);
    JT_CHECK(clean());
}

JT_TEST(abi_exit)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    /* From another task: only that thread ends. */
    JT_REQUIRE(sys(t, ABI_TASK_CREATE, 10, 0, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(t, ABI_THREAD_SPAWN, 0, 1, 0x401000, 0x7ff000) == ABI_DONE);
    uint32_t nt = k.obj[k.cs[root].slot[1].obj - 1u].target - 1u;
    JT_CHECK(sys(nt, ABI_EXIT, 3, 0, 0, 0) == ABI_GONE);
    JT_CHECK(k.th[nt].state == JOIST_T_FREE && !env.finished);
    /* From the root task: the run is over. */
    JT_CHECK(sys(t, ABI_EXIT, 5, 0, 0, 0) == ABI_GONE);
    JT_CHECK(env.finished && env.exit_code == 5);
    JT_CHECK(clean());
}

JT_TEST(abi_cap_read_reports_frames)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(joist_boot_frame(&k, root, 4, 0x100, 37) == JOIST_OK);
    JT_CHECK(sys(t, ABI_CAP_READ, 4, 0, 0, 0) == ABI_DONE);
    JT_CHECK(k.th[t].regs.r[ABI_RAX] == JOIST_OK && (k.th[t].regs.r[ABI_RDX] & 0xffu) == JOIST_OBJ_FRAME);
    JT_CHECK(k.th[t].regs.r[ABI_R10] == 37);
    JT_CHECK(clean());
}

JT_TEST(abi_cap_read_reports_endpoint_identity)
{
    /* 0033: R10 holds an endpoint's identity, the same through every
     * capability to it, another for another endpoint (or an object of
     * another type: 0035), new when its index is used again. */
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 2) == JOIST_OK);
    JT_REQUIRE(joist_cap_mint(&k, root, 2, 3, JOIST_R_SEND, 9) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 4) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_NOTIFICATION, 5) == JOIST_OK);
    uint64_t id[4];
    for (int i = 0; i < 4; i++) {
        JT_REQUIRE(sys(t, ABI_CAP_READ, 2u + (unsigned)i, 0, 0, 0) == ABI_DONE &&
                   k.th[t].regs.r[ABI_RAX] == JOIST_OK);
        id[i] = k.th[t].regs.r[ABI_R10];
    }
    JT_CHECK(id[0] != 0 && id[1] == id[0] && id[2] != 0 && id[2] != id[0] &&
             id[3] != 0 && id[3] != id[0] && id[3] != id[2]);
    JT_CHECK(id[0] == JOIST_IDENT(k.cs[root].slot[2].obj - 1u, 0u));
    JT_REQUIRE(joist_cap_delete(&k, root, 4) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 6) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_CAP_READ, 6, 0, 0, 0) == ABI_DONE);
    uint64_t again = k.th[t].regs.r[ABI_R10];
    JT_CHECK(JOIST_IDENT_OBJ(again) == JOIST_IDENT_OBJ(id[2]) && again != id[2] &&
             JOIST_IDENT_GEN(again) == 1u);
    JT_REQUIRE(sys(t, ABI_CAP_READ, 7, 0, 0, 0) == ABI_DONE); /* empty */
    JT_CHECK(k.th[t].regs.r[ABI_RAX] == JOIST_E_EMPTY && k.th[t].regs.r[ABI_R10] == 0);
    JT_CHECK(clean());
}

JT_TEST(abi_cap_read_reports_every_types_identity)
{
    /* 0035: every type but a frame's gives its object's identity in R10,
     * the same through a second capability with other rights; a frame's
     * still its size, though its object has an index and generation too. */
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(joist_task_create(&k, root, 12, 2) == JOIST_OK);
    joist_thread th;
    JT_REQUIRE(joist_thread_spawn(&k, root, 2, 3, &th) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_NOTIFICATION, 4) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_REPLY, 5) == JOIST_OK);
    JT_REQUIRE(joist_sc_create(&k, root, 6, 5, 10, 100) == JOIST_OK);
    JT_REQUIRE(joist_region_create(&k, root, 2, 8u * JOIST_PT_ENTRIES, 1, 0, 7) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 8) == JOIST_OK);
    static const uint8_t type[7] = {JOIST_OBJ_TASK,  JOIST_OBJ_THREAD, JOIST_OBJ_NOTIFICATION, JOIST_OBJ_REPLY,
                                    JOIST_OBJ_SCHED, JOIST_OBJ_REGION, JOIST_OBJ_ENDPOINT};
    uint64_t id[7];
    for (unsigned i = 0; i < 7u; i++) {
        JT_REQUIRE(joist_cap_derive(&k, root, 2u + i, 20u + i, 0) == JOIST_OK);
        JT_REQUIRE(sys(t, ABI_CAP_READ, 2u + i, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
        JT_CHECK((k.th[t].regs.r[ABI_RDX] & 0xffu) == type[i]);
        id[i] = k.th[t].regs.r[ABI_R10];
        JT_CHECK(id[i] == JOIST_IDENT(k.cs[root].slot[2u + i].obj - 1u, 0u));
        JT_REQUIRE(sys(t, ABI_CAP_READ, 20u + i, 0, 0, 0) == ABI_DONE);
        JT_CHECK(k.th[t].regs.r[ABI_R10] == id[i]);
        for (unsigned j = 0; j < i; j++) {
            JT_CHECK(id[j] != id[i]);
        }
    }
    JT_REQUIRE(joist_boot_frame(&k, root, 30, 0x100, 37) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_CAP_READ, 30, 0, 0, 0) == ABI_DONE);
    JT_CHECK(k.th[t].regs.r[ABI_R10] == 37);
    JT_CHECK(clean());
}

/* ---- decision 0022: the batched copy and revoke by kill ---- */

JT_TEST(abi_cap_copy_batch_and_obj_kill)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_TASK_CREATE, 4, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 2) == JOIST_OK);
    JT_REQUIRE(joist_cap_derive(&k, root, 2, 3, JOIST_R_SEND) == JOIST_OK);              /* no GRANT */
    JT_REQUIRE(joist_cap_derive(&k, root, 2, 4, JOIST_R_SEND | JOIST_R_GRANT) == JOIST_OK);
    JT_REQUIRE(joist_boot_frame(&k, root, 5, 0x100, 4) == JOIST_OK);
    /* Slots 2-5 into the task: RECV skipped (no flag), 3 skipped (no
     * GRANT), 4 and 5 copied with the mask, in R10; flags in R8. */
    k.th[t].regs.r[ABI_R8] = 0;
    JT_CHECK(sys(t, ABI_CAP_COPY_BATCH, 0, 2, 4, JOIST_R_ALL) == ABI_DONE);
    JT_CHECK(k.th[t].regs.r[ABI_RAX] == JOIST_OK && k.th[t].regs.r[ABI_RDX] == 4 &&
             k.th[t].regs.r[ABI_R8] == 0x3);
    uint32_t child = k.obj[k.cs[root].slot[0].obj - 1u].target - 1u;
    JT_CHECK(k.cs[child].slot[2].obj == 0 && k.cs[child].slot[3].obj == 0);
    JT_CHECK(k.cs[child].slot[4].obj == k.cs[root].slot[4].obj && k.cs[child].slot[5].rights ==
                                                                      (JOIST_R_SEND | JOIST_R_RECV |
                                                                       JOIST_R_KILL | JOIST_R_GRANT));
    /* Again: stops at once on slot 4, now occupied; an unknown flag, or 33. */
    k.th[t].regs.r[ABI_R8] = JOIST_COPY_RECV;
    JT_CHECK(sys(t, ABI_CAP_COPY_BATCH, 0, 2, 4, JOIST_R_ALL) == ABI_DONE);
    JT_CHECK(k.th[t].regs.r[ABI_RAX] == JOIST_E_OCCUPIED && k.th[t].regs.r[ABI_RDX] == 2 &&
             k.th[t].regs.r[ABI_R8] == 0x2 && k.cs[child].slot[2].obj != 0);
    k.th[t].regs.r[ABI_R8] = 1ull << 40;
    JT_CHECK(sys(t, ABI_CAP_COPY_BATCH, 0, 6, 1, JOIST_R_ALL) == ABI_DONE &&
             k.th[t].regs.r[ABI_RAX] == JOIST_E_RANGE);
    k.th[t].regs.r[ABI_R8] = 0;
    JT_CHECK(sys(t, ABI_CAP_COPY_BATCH, 0, 6, JOIST_COPY_BATCH + 1u, JOIST_R_ALL) == ABI_DONE &&
             k.th[t].regs.r[ABI_RAX] == JOIST_E_RANGE && k.th[t].regs.r[ABI_RDX] == 0);
    /* Kill the frame from the root: the child's copy is dead too. */
    JT_CHECK(sys(t, ABI_OBJ_KILL, 2, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_E_TYPE);
    JT_CHECK(sys(t, ABI_OBJ_KILL, 5, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(sys(t, ABI_OBJ_KILL, 5, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_E_GONE);
    JT_CHECK(joist_map(&k, child, 5, 0, 1, JOIST_SLOT_SELF, 0x400, 0) == JOIST_E_GONE);
    JT_CHECK(clean());
}

JT_TEST(abi_wait_completes_on_signal)
{
    setup();
    joist_thread w;
    joist_thread s;
    JT_REQUIRE(joist_thread_create(&k, root, &w) == JOIST_OK);
    JT_REQUIRE(joist_thread_create(&k, root, &s) == JOIST_OK);
    JT_REQUIRE(sys(w, ABI_OBJ_CREATE, JOIST_OBJ_NOTIFICATION, 0, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(w, ABI_CAP_MINT, 0, 1, JOIST_R_SEND, 0x8) == ABI_DONE);
    JT_CHECK(sys(w, ABI_WAIT, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(sys(s, ABI_SIGNAL, 1, 0, 0, 0) == ABI_DONE && k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    abi_complete(&env, w);
    JT_CHECK(k.th[w].regs.r[ABI_RAX] == JOIST_OK && k.th[w].regs.r[ABI_RDX] == 0x8);
    JT_CHECK(clean());
}

/* ---- Phase 3 step 6: a thread's registers through the caller's memory ---- */

JT_TEST(abi_thread_regs_read_and_write)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    joist_thread b;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_THREAD_SPAWN, 2, 3, 0x401000, 0x7000) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    b = k.obj[k.cs[root].slot[3].obj - 1u].target - 1u;
    for (unsigned i = 0; i < JOIST_REGS; i++) {
        k.th[b].regs.r[i] = 0x100u + i;
    }
    k.th[b].regs.pc = 0x401000;
    k.th[b].regs.sp = 0x7000;
    k.th[b].regs.tls = 0x5000;
    struct joist_regs want = k.th[b].regs;
    want.r[JOIST_RS_WORD] = JOIST_RS_RUNNING; /* the spare word: where it is (0010) */
    JT_CHECK(sys(a, ABI_THREAD_READ_REGS, 3, UPAGE + 8, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(memcmp(mem + 8, &want, sizeof want) == 0);
    JT_CHECK(k.th[b].regs.r[JOIST_RS_WORD] == 0x100u + JOIST_RS_WORD); /* the record's own */
    /* Write: what the caller's memory holds becomes the record, whole, but
     * the spare word, which the record keeps. */
    struct joist_regs in = want;
    in.pc = 0x402000;
    in.tls = 0xffff800000000000ull; /* anything is accepted here; the exit checks */
    in.r[ABI_R15] = 77;
    in.r[JOIST_RS_WORD] = 0xdead;
    memcpy(mem + 100, &in, sizeof in);
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 3, UPAGE + 100, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    in.r[JOIST_RS_WORD] = 0x100u + JOIST_RS_WORD;
    JT_CHECK(memcmp(&k.th[b].regs, &in, sizeof in) == 0);
    JT_CHECK(clean());
}

/* ---- Phase 7 step 3, part 2 (0010, amended 2026-12-03): items 2 and 3 ---- */

/* A world for them: tls_world's (below) thread b in a task (root's slot 3),
 * a notification in the task's slot 1 that b waits on, its sending
 * capability in slot 4, an endpoint in slot 5 (with a sending capability
 * in 6) and a thread c of the task to signal and serve. */
static void tls_world(joist_thread *a, uint32_t *bp);
static joist_cspace stop_world(joist_thread *a, uint32_t *b, uint32_t *c)
{
    tls_world(a, b);
    joist_cspace child = k.obj[k.cs[root].slot[2].obj - 1u].target - 1u;
    if (joist_obj_create(&k, child, JOIST_OBJ_NOTIFICATION, 1) != JOIST_OK ||
        joist_cap_mint(&k, child, 1, 4, JOIST_R_SEND, 0x8) != JOIST_OK ||
        joist_obj_create(&k, child, JOIST_OBJ_ENDPOINT, 5) != JOIST_OK ||
        joist_cap_derive(&k, child, 5, 6, JOIST_R_SEND) != JOIST_OK ||
        joist_thread_create(&k, child, c) != JOIST_OK) {
        abort();
    }
    return child;
}

static struct joist_regs read_b(uint8_t *mem, joist_thread a)
{
    struct joist_regs r;
    memset(mem + 8, 0xee, sizeof r);
    if (sys(a, ABI_THREAD_READ_REGS, 3, UPAGE + 8, 0, 0) != ABI_DONE ||
        k.th[a].regs.r[ABI_RAX] != JOIST_OK) {
        memset(&r, 0xff, sizeof r);
        return r;
    }
    memcpy(&r, mem + 8, sizeof r);
    return r;
}

/* Item 3: the spare word in each state: running, blocked in each way,
 * stopped in each, suspended. The record itself is never changed by it. */
JT_TEST(abi_thread_read_regs_shows_the_state)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    uint32_t b;
    uint32_t c;
    joist_cspace child = stop_world(&a, &b, &c);
    (void)child;
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == JOIST_RS_RUNNING);
    /* A Wait; stopped in it; resumed (the mark cleared, still waiting). */
    JT_REQUIRE(sys(b, ABI_WAIT, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == JOIST_RS_BLOCKED_WAIT);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == (JOIST_RS_BLOCKED_WAIT | JOIST_RS_STOPPED));
    JT_REQUIRE(sys(a, ABI_THREAD_RESUME, 3, 0, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == JOIST_RS_BLOCKED_WAIT);
    JT_CHECK(env.pending[b] == 1); /* still in its call: nothing settled */
    JT_REQUIRE(sys(a, ABI_THREAD_ABORT, 3, 0, 0, 0) == ABI_DONE);
    abi_complete(&env, b);
    /* A Recv, stopped. */
    JT_REQUIRE(sys(b, ABI_RECV, 5, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == (JOIST_RS_BLOCKED_RECV | JOIST_RS_STOPPED));
    JT_REQUIRE(sys(a, ABI_THREAD_ABORT, 3, 0, 0, 0) == ABI_DONE);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == JOIST_RS_SUSPENDED);
    JT_REQUIRE(sys(a, ABI_THREAD_RESUME, 3, 0, 0, 0) == ABI_DONE);
    abi_complete(&env, b);
    /* A Call queued (nobody receives), stopped; received: waiting for the
     * reply, still stopped. */
    k.th[b].regs.r[ABI_R9] = 0;
    JT_REQUIRE(sys(b, ABI_CALL, 6, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == JOIST_RS_BLOCKED_SEND);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == (JOIST_RS_BLOCKED_SEND | JOIST_RS_STOPPED));
    JT_REQUIRE(sys(c, ABI_RECV, 5, JOIST_FOREVER, 0, 0) == ABI_DONE);
    JT_CHECK(read_b(mem, a).r[JOIST_RS_WORD] == (JOIST_RS_BLOCKED_REPLY | JOIST_RS_STOPPED));
    JT_CHECK(k.th[b].regs.r[JOIST_RS_WORD] == 0x100u + JOIST_RS_WORD); /* the record's own */
    JT_CHECK(clean());
}

/* Item 2: a call that ended while its thread was stopped is in the record
 * when read (RAX the result, RDX and R12-R15 the answer, R9 its counts),
 * not the call's number; the pending outputs are gone, so the thread, when
 * resumed, runs with what the record holds. */
JT_TEST(abi_thread_read_regs_settles_an_ended_call)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    uint32_t b;
    uint32_t c;
    (void)stop_world(&a, &b, &c);
    k.th[b].regs.r[ABI_R9] = 0;
    JT_REQUIRE(sys(c, ABI_RECV, 5, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(b, ABI_CALL, 6, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    abi_complete(&env, c);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    struct joist_regs r = read_b(mem, a);
    JT_CHECK(r.r[ABI_RAX] == ABI_CALL && env.pending[b] == 1); /* still in its call */
    /* The server answers; b is suspended with the answer pending. */
    k.th[c].regs.r[ABI_R12] = 0x1212;
    k.th[c].regs.r[ABI_R15] = 0x1515;
    k.th[c].regs.r[ABI_R9] = 0;
    JT_REQUIRE(sys(c, ABI_REPLY, 0, 0, 0, 0) == ABI_DONE && k.th[c].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[b].state == JOIST_T_SUSPENDED && env.pending[b] == 1);
    r = read_b(mem, a);
    JT_CHECK(r.r[ABI_RAX] == JOIST_OK && r.r[ABI_R12] == 0x1212 && r.r[ABI_R15] == 0x1515 &&
             r.r[ABI_RDX] == 0 && r.r[ABI_R9] == 0);
    JT_CHECK(r.r[JOIST_RS_WORD] == JOIST_RS_SUSPENDED);
    JT_CHECK(env.pending[b] == 0 && k.th[b].regs.r[ABI_RAX] == JOIST_OK);
    /* Resumed and run: what the record holds, nothing written over it. */
    struct joist_regs rec = k.th[b].regs;
    JT_REQUIRE(sys(a, ABI_THREAD_RESUME, 3, 0, 0, 0) == ABI_DONE);
    abi_complete(&env, b);
    JT_CHECK(memcmp(&k.th[b].regs, &rec, sizeof rec) == 0);
    /* An aborted wait reads as E_ABORTED. */
    JT_REQUIRE(sys(b, ABI_WAIT, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(a, ABI_THREAD_ABORT, 3, 0, 0, 0) == ABI_DONE);
    JT_CHECK(read_b(mem, a).r[ABI_RAX] == JOIST_E_ABORTED);
    JT_CHECK(clean());
}

/* Item 2: a register write to a thread whose call ended replaces the
 * call's outputs (the handler's registers survive the resume); to a thread
 * still in its call, they come over what was written, as before. */
JT_TEST(abi_thread_write_regs_settles_an_ended_call)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    uint32_t b;
    uint32_t c;
    (void)stop_world(&a, &b, &c);
    JT_REQUIRE(sys(b, ABI_WAIT, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(c, ABI_SIGNAL, 4, 0, 0, 0) == ABI_DONE && k.th[c].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[b].state == JOIST_T_SUSPENDED && env.pending[b] == 1);
    struct joist_regs in = k.th[b].regs;
    in.pc = 0x403000;
    for (unsigned i = 0; i < JOIST_REGS - 1u; i++) {
        in.r[i] = 0x7700u + i;
    }
    memcpy(mem + 300, &in, sizeof in);
    JT_REQUIRE(sys(a, ABI_THREAD_WRITE_REGS, 3, UPAGE + 300, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(env.pending[b] == 0);
    JT_REQUIRE(sys(a, ABI_THREAD_RESUME, 3, 0, 0, 0) == ABI_DONE);
    abi_complete(&env, b);
    JT_CHECK(memcmp(&k.th[b].regs, &in, sizeof in) == 0); /* as written, RAX and R12-R15 too */
    /* Still in its call: written, then the call's outputs over it. */
    JT_REQUIRE(sys(b, ABI_WAIT, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    memcpy(mem + 300, &in, sizeof in);
    JT_REQUIRE(sys(a, ABI_THREAD_WRITE_REGS, 3, UPAGE + 300, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(env.pending[b] == 1);
    JT_REQUIRE(sys(c, ABI_SIGNAL, 4, 0, 0, 0) == ABI_DONE);
    JT_REQUIRE(sys(a, ABI_THREAD_RESUME, 3, 0, 0, 0) == ABI_DONE);
    abi_complete(&env, b);
    JT_CHECK(k.th[b].regs.r[ABI_RAX] == JOIST_OK && k.th[b].regs.r[ABI_RDX] == 0x8 &&
             k.th[b].regs.pc == 0x403000 && k.th[b].regs.r[ABI_RBX] == 0x7700u + ABI_RBX);
    JT_CHECK(clean());
}

/* Item 2: a thread woken and ready but not yet run (not suspended) is
 * settled too; one that has run has nothing pending. */
JT_TEST(abi_thread_regs_settle_a_ready_thread)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    uint32_t b;
    uint32_t c;
    (void)stop_world(&a, &b, &c);
    JT_REQUIRE(sys(b, ABI_WAIT, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_REQUIRE(sys(c, ABI_SIGNAL, 4, 0, 0, 0) == ABI_DONE);
    JT_CHECK(k.th[b].state == JOIST_T_RUNNING && env.pending[b] == 1);
    struct joist_regs r = read_b(mem, a);
    JT_CHECK(r.r[ABI_RAX] == JOIST_OK && r.r[ABI_RDX] == 0x8 && env.pending[b] == 0);
    JT_CHECK(r.r[JOIST_RS_WORD] == JOIST_RS_RUNNING);
    JT_CHECK(clean());
}

/* A thread writing its own record (how glibc sets its TLS base, 0010):
 * read it, change the TLS base, write it back. It resumes at the record's
 * pc (the read's return, on a real CPU: user/schedroot's "own tls" test),
 * every register as written but the call's outputs, which come after: RAX
 * the result, RDX unchanged (no value returned). */
JT_TEST(abi_thread_regs_own)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    joist_thread b;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_THREAD_SPAWN, 2, 3, 0x401000, 0x7000) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    b = k.obj[k.cs[root].slot[3].obj - 1u].target - 1u;
    /* b's own capability, in its task's slot 0. */
    JT_REQUIRE(sys(a, ABI_CAP_GIVE, 2, 3, 0, JOIST_R_SEND | JOIST_R_GRANT) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    k.th[b].regs.r[ABI_R15] = 1234;
    JT_REQUIRE(sys(b, ABI_THREAD_READ_REGS, 0, UPAGE + 8, 0, 0) == ABI_DONE &&
               k.th[b].regs.r[ABI_RAX] == JOIST_OK);
    struct joist_regs rec;
    memcpy(&rec, mem + 8, sizeof rec);
    JT_CHECK(rec.pc == 0x401000 && rec.r[ABI_R15] == 1234);
    rec.tls = 0x6000;
    memcpy(mem + 8, &rec, sizeof rec);
    JT_CHECK(sys(b, ABI_THREAD_WRITE_REGS, 0, UPAGE + 8, 0, 0) == ABI_DONE &&
             k.th[b].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[b].regs.tls == 0x6000 && k.th[b].regs.pc == 0x401000 && k.th[b].regs.sp == 0x7000);
    JT_CHECK(k.th[b].regs.r[ABI_R15] == 1234 && k.th[b].regs.r[ABI_RDI] == 0);
    JT_CHECK(clean());
}

/* ---- Phase 7 step 2: thread_set_tls (0010's amendment of 2026-12-02) ---- */

/* A task (root's slot 2) with a thread *bp (root's slot 3) whose registers
 * are all set to something; *a is the root's acting thread. */
static void tls_world(joist_thread *a, uint32_t *bp)
{
    *bp = 0;
    JT_REQUIRE(joist_thread_create(&k, root, a) == JOIST_OK);
    JT_REQUIRE(sys(*a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[*a].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(*a, ABI_THREAD_SPAWN, 2, 3, 0x401000, 0x7000) == ABI_DONE &&
               k.th[*a].regs.r[ABI_RAX] == JOIST_OK);
    uint32_t b = k.obj[k.cs[root].slot[3].obj - 1u].target - 1u;
    *bp = b;
    for (unsigned i = 0; i < JOIST_REGS; i++) {
        k.th[b].regs.r[i] = 0x100u + i;
    }
    k.th[b].regs.tls = 0x5000;
    k.th[b].regs.flags = 0x246;
    memset(env.exact, 0, sizeof env.exact);
}

/* RDI the thread slot, RSI the base; out, RAX the result and nothing else:
 * RDX and every other register as the caller had them. The thread set has
 * its TLS base changed, and nothing else; it isn't marked to be resumed
 * exactly (no register of its is written that the way out could clobber). */
JT_TEST(abi_thread_set_tls)
{
    setup();
    joist_thread a;
    uint32_t b;
    tls_world(&a, &b);
    struct joist_regs bw = k.th[b].regs;
    k.th[a].regs.r[ABI_R8] = 0x88;
    k.th[a].regs.r[ABI_R12] = 0x1212;
    JT_CHECK(sys(a, ABI_THREAD_SET_TLS, 3, 0x7f0000001000ull, 0xdd, 0x10) == ABI_DONE);
    JT_CHECK(k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.th[a].regs.r[ABI_RDX] == 0xdd &&
             k.th[a].regs.r[ABI_RDI] == 3 && k.th[a].regs.r[ABI_RSI] == 0x7f0000001000ull &&
             k.th[a].regs.r[ABI_R10] == 0x10 && k.th[a].regs.r[ABI_R8] == 0x88 &&
             k.th[a].regs.r[ABI_R12] == 0x1212);
    bw.tls = 0x7f0000001000ull;
    JT_CHECK(memcmp(&k.th[b].regs, &bw, sizeof bw) == 0);
    JT_CHECK(env.exact[b] == 0 && env.exact[a] == 0);
    /* Its own: b, through its capability to itself (slot 0 of its task). */
    JT_REQUIRE(sys(a, ABI_CAP_GIVE, 2, 3, 0, JOIST_R_CONTROL | JOIST_R_GRANT) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    bw = k.th[b].regs;
    JT_CHECK(sys(b, ABI_THREAD_SET_TLS, 0, 0x602000, 0, 0) == ABI_DONE);
    JT_CHECK(k.th[b].regs.r[ABI_RAX] == JOIST_OK && k.th[b].regs.tls == 0x602000);
    bw.tls = 0x602000;
    bw.r[ABI_RAX] = JOIST_OK;
    bw.r[ABI_RDI] = 0;
    bw.r[ABI_RSI] = 0x602000;
    bw.r[ABI_RDX] = 0;
    bw.r[ABI_R10] = 0;
    JT_CHECK(memcmp(&k.th[b].regs, &bw, sizeof bw) == 0); /* pc, sp, flags: as they were */
    /* The last user address, and 0, are bases. */
    JT_CHECK(sys(a, ABI_THREAD_SET_TLS, 3, 0x00007fffffffffffull, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.th[b].regs.tls == 0x00007fffffffffffull);
    JT_CHECK(sys(a, ABI_THREAD_SET_TLS, 3, 0, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.th[b].regs.tls == 0);
    JT_CHECK(clean());
}

JT_TEST(abi_thread_set_tls_refusals)
{
    setup();
    joist_thread a;
    uint32_t b;
    tls_world(&a, &b);
    JT_REQUIRE(sys(a, ABI_CAP_DERIVE, 3, 5, JOIST_R_GRANT, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    struct joist_regs bw = k.th[b].regs;
    /* The capability's errors first, whatever the base; then the base:
     * not a user address (the way out's rule, JOIST_USER_ADDR). */
    struct {
        uint64_t slot, base;
        joist_err want;
    } c[] = {
        {4, 0x6000, JOIST_E_EMPTY},
        {4, UINT64_MAX, JOIST_E_EMPTY},
        {1ull << 32 | 3u, 0x6000, JOIST_E_RANGE}, /* a slot wider than 32 bits */
        {JOIST_CSPACE_SLOTS, 0x6000, JOIST_E_RANGE},
        {2, 0x6000, JOIST_E_TYPE},                /* the task */
        {5, 0x6000, JOIST_E_RIGHTS},              /* no CONTROL */
        {5, UINT64_MAX, JOIST_E_RIGHTS},
        {3, 0x0000800000000000ull, JOIST_E_RANGE}, /* the first that isn't */
        {3, 0xffff800000000000ull, JOIST_E_RANGE}, /* the kernel half */
        {3, 0x0000800000001000ull, JOIST_E_RANGE},
        {3, UINT64_MAX, JOIST_E_RANGE},
    };
    for (unsigned i = 0; i < sizeof c / sizeof c[0]; i++) {
        JT_CHECK(sys(a, ABI_THREAD_SET_TLS, c[i].slot, c[i].base, 0, 0) == ABI_DONE &&
                 k.th[a].regs.r[ABI_RAX] == c[i].want);
        JT_CHECK(memcmp(&k.th[b].regs, &bw, sizeof bw) == 0);
    }
    JT_CHECK(JOIST_USER_TOP == 0x0000800000000000ull); /* run.c's USER_TOP */
    /* A dead thread. */
    JT_REQUIRE(sys(a, ABI_THREAD_KILL, 3, 0, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(sys(a, ABI_THREAD_SET_TLS, 3, 0x6000, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_GONE);
    JT_CHECK(clean());
}

/* A thread blocked in Wait, its base set meanwhile: it stays blocked, and
 * when it wakes its call's outputs are written as ever (RAX, RDX the bits),
 * with the new base; suspended, it stays suspended. */
JT_TEST(abi_thread_set_tls_blocked_and_suspended)
{
    setup();
    joist_thread a;
    uint32_t b;
    tls_world(&a, &b);
    joist_cspace child = k.obj[k.cs[root].slot[2].obj - 1u].target - 1u;
    JT_REQUIRE(joist_obj_create(&k, child, JOIST_OBJ_NOTIFICATION, 1) == JOIST_OK &&
               joist_cap_mint(&k, child, 1, 4, JOIST_R_SEND, 0x8) == JOIST_OK);
    JT_REQUIRE(sys(b, ABI_WAIT, 1, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(sys(a, ABI_THREAD_SET_TLS, 3, 0x603000, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[b].state == JOIST_T_BLOCKED_WAIT && env.pending[b] == 1);
    uint32_t c;
    JT_REQUIRE(joist_thread_create(&k, child, &c) == JOIST_OK);
    JT_REQUIRE(joist_signal(&k, c, 4) == JOIST_OK);
    abi_complete(&env, b);
    JT_CHECK(k.th[b].regs.r[ABI_RAX] == JOIST_OK && k.th[b].regs.r[ABI_RDX] == 0x8 &&
             k.th[b].regs.tls == 0x603000 && k.th[b].regs.pc == 0x401000);
    JT_REQUIRE(sys(a, ABI_THREAD_SUSPEND, 3, 0, 0, 0) == ABI_DONE);
    JT_CHECK(sys(a, ABI_THREAD_SET_TLS, 3, 0x604000, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[b].state == JOIST_T_SUSPENDED && k.th[b].regs.tls == 0x604000);
    JT_CHECK(sys(a, ABI_THREAD_RESUME, 3, 0, 0, 0) == ABI_DONE && k.th[b].state == JOIST_T_RUNNING);
    JT_CHECK(clean());
}

JT_TEST(abi_thread_regs_refusals)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    joist_thread b;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_THREAD_SPAWN, 2, 3, 0x401000, 0x7000) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    b = k.obj[k.cs[root].slot[3].obj - 1u].target - 1u;
    k.th[b].regs.pc = 0x401000;
    struct joist_regs before = k.th[b].regs;
    memset(mem, 0x5a, 4096u);
    /* The capability's errors come first, whatever the pointer. */
    JT_CHECK(sys(a, ABI_THREAD_READ_REGS, 4, 0, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_EMPTY);
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 4, 0, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_EMPTY);
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 1ull << 32 | 3u, UPAGE, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    /* A record that doesn't fit the caller's memory: E_RANGE, nothing done.
     * Unmapped; the kernel half; running off the writable page into the
     * read-only one (for a read: nothing written, not even the first part). */
    uint64_t bad[] = {0x1000, 0xffff800000000000ull, UPAGE + 4096u - 8u, UINT64_MAX};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        JT_CHECK(sys(a, ABI_THREAD_READ_REGS, 3, bad[i], 0, 0) == ABI_DONE &&
                 k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    }
    for (unsigned i = 0; i < 4096u; i++) {
        JT_CHECK(mem[i] == 0x5a);
    }
    /* A write whose record lies partly on an unmapped page. */
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 3, UPAGE + 2 * 4096u - 8u, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 3, 0x1000, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    JT_CHECK(memcmp(&k.th[b].regs, &before, sizeof before) == 0);
    /* A record read from a read-only page is fine. */
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 3, UPAGE + 4096u, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[b].regs.pc == 0);
    /* Without CONTROL on the thread: refused, both ways. */
    JT_REQUIRE(joist_cap_derive(&k, root, 3, 5, JOIST_R_GRANT) == JOIST_OK);
    JT_CHECK(sys(a, ABI_THREAD_READ_REGS, 5, UPAGE, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RIGHTS);
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 5, UPAGE, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RIGHTS);
    JT_CHECK(clean());
}

/* ---- Phase 4 step 2: map_query through the caller's memory (0020) ---- */

JT_TEST(abi_map_query_into_the_callers_memory)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    memset(mem, 0x5a, 4096u);
    /* Nothing mapped: four zeros, written at the caller's pointer. */
    k.th[a].regs.r[ABI_R8] = UPAGE + 16u;
    JT_CHECK(sys(a, ABI_MAP_QUERY, 2, 0x400, 4, JOIST_SLOT_NONE) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    for (unsigned i = 0; i < 4096u; i++) {
        JT_CHECK(mem[i] == (i >= 16u && i < 16u + 4u * 8u ? 0 : 0x5a));
    }
    /* Refusals write nothing: too many pages, memory that can't take it
     * whole (unmapped; running into the read-only page), an empty slot. */
    memset(mem, 0x5a, 4096u);
    JT_CHECK(sys(a, ABI_MAP_QUERY, 2, 0x400, JOIST_QUERY_MAX + 1u, JOIST_SLOT_NONE) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    uint64_t bad[] = {0x1000, UPAGE + 4096u - 8u};
    for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        k.th[a].regs.r[ABI_R8] = bad[i];
        JT_CHECK(sys(a, ABI_MAP_QUERY, 2, 0x400, 4, JOIST_SLOT_NONE) == ABI_DONE &&
                 k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    }
    k.th[a].regs.r[ABI_R8] = UPAGE;
    JT_CHECK(sys(a, ABI_MAP_QUERY, 7, 0x400, 4, JOIST_SLOT_NONE) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_EMPTY);
    for (unsigned i = 0; i < 4096u; i++) {
        JT_CHECK(mem[i] == 0x5a);
    }
    JT_CHECK(clean());
}

/* ---- Phase 3 step 7: continue never sweeps more than the kernel's limit ---- */

/* ---- Phase 5 step 3: the region calls (0030) ---- */

/* Each argument reaches its parameter: the model's tests cover what the
 * calls do; these, that a register mix-up would show. */
/* Decision 0027's call: the task, the pager's slot, the flags; a thread
 * capability is the wrong type, a wide slot and an unknown flag out of
 * range. Where its faults go is the model's test (test_fault.c). */
JT_TEST(abi_task_set_pager_takes_its_registers)
{
    setup();
    joist_thread a;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    uint32_t t = k.obj[k.cs[root].slot[2].obj - 1u].target - 1u;
    JT_CHECK(sys(a, ABI_TASK_SET_PAGER, 2, 7, 2, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* an unknown flag */
    JT_CHECK(sys(a, ABI_TASK_SET_PAGER, 2, 1ull << 40, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* a wide slot */
    JT_CHECK(sys(a, ABI_TASK_SET_PAGER, 9, 7, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_EMPTY);
    JT_CHECK(k.cs[t].pager_slot == 0);
    JT_CHECK(sys(a, ABI_TASK_SET_PAGER, 2, 7, JOIST_FAULT_NO_THREAD_CAP, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.cs[t].pager_slot == 8u &&
             k.cs[t].pager_flags == JOIST_FAULT_NO_THREAD_CAP);
    JT_CHECK(k.cs[t].fault_slot == 0); /* the exception handler's is another */
    JT_CHECK(sys(a, ABI_TASK_SET_PAGER, 2, JOIST_SLOT_NONE, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.cs[t].pager_slot == 0);
    joist_thread b;
    JT_REQUIRE(joist_thread_spawn(&k, root, 2, 3, &b) == JOIST_OK);
    JT_CHECK(sys(a, ABI_TASK_SET_PAGER, 3, 7, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_TYPE); /* task level only */
    JT_CHECK(clean());
}

JT_TEST(abi_region_calls_take_their_registers)
{
    setup();
    joist_thread a;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(joist_boot_frame(&k, root, 4, 0x100, 8) == JOIST_OK);
    const uint64_t lo = 2u * JOIST_PT_ENTRIES;
    /* create: the task, lo, tables, the ceiling; the slot in R8. */
    k.th[a].regs.r[ABI_R8] = 5;
    JT_CHECK(sys(a, ABI_REGION_CREATE, 2, lo + 1u, 1, JOIST_MAP_W) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* lo not on a table */
    JT_CHECK(sys(a, ABI_REGION_CREATE, 2, lo, 0, JOIST_MAP_W) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* no tables */
    JT_CHECK(sys(a, ABI_REGION_CREATE, 2, lo, 1, 0x80) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* an unknown ceiling bit */
    k.th[a].regs.r[ABI_R8] = 1ull << 40;
    JT_CHECK(sys(a, ABI_REGION_CREATE, 2, lo, 1, JOIST_MAP_W) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* a wide slot */
    k.th[a].regs.r[ABI_R8] = 5;
    JT_CHECK(sys(a, ABI_REGION_CREATE, 2, lo, 1, JOIST_MAP_W) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.cs[root].slot[5].type == JOIST_OBJ_REGION);
    /* add: the region, the frame, an offset, pages; the extent in RDX. */
    JT_CHECK(sys(a, ABI_REGION_ADD, 5, 4, 6, 3) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* past the frame */
    JT_CHECK(sys(a, ABI_REGION_ADD, 5, 4, 2, 3) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.th[a].regs.r[ABI_RDX] == 0);
    JT_CHECK(sys(a, ABI_REGION_ADD, 5, 4, 0, 1) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && k.th[a].regs.r[ABI_RDX] == 1);
    /* map: the region, the extent, a page in it, pages; va in R8, perms in
     * R9. No table pages are lent to the task, so a call that passes every
     * check is E_NOMEM. */
    k.th[a].regs.r[ABI_R8] = lo;
    k.th[a].regs.r[ABI_R9] = JOIST_MAP_X;
    JT_CHECK(sys(a, ABI_REGION_MAP, 5, 0, 0, 1) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RIGHTS); /* X beyond the ceiling */
    k.th[a].regs.r[ABI_R9] = JOIST_MAP_W;
    JT_CHECK(sys(a, ABI_REGION_MAP, 5, 2, 0, 1) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* no extent 2 */
    JT_CHECK(sys(a, ABI_REGION_MAP, 5, 0, 1, 3) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* past the extent */
    k.th[a].regs.r[ABI_R8] = lo + JOIST_PT_ENTRIES;
    JT_CHECK(sys(a, ABI_REGION_MAP, 5, 0, 0, 1) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE); /* outside the region */
    k.th[a].regs.r[ABI_R8] = lo + 7u;
    JT_CHECK(sys(a, ABI_REGION_MAP, 5, 0, 0, 3) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_NOMEM);
    /* unmap and protect: the region, va, pages (and perms). */
    JT_CHECK(sys(a, ABI_REGION_UNMAP, 5, lo - 1u, 2, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    JT_CHECK(sys(a, ABI_REGION_UNMAP, 5, lo, 2, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(sys(a, ABI_REGION_PROTECT, 5, lo, 2, JOIST_MAP_X) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RIGHTS);
    JT_CHECK(sys(a, ABI_REGION_PROTECT, 5, lo, 2, JOIST_MAP_W) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    /* Through a capability with MAP alone, as a task holds one. */
    JT_REQUIRE(joist_cap_derive(&k, root, 5, 6, JOIST_R_MAP) == JOIST_OK);
    JT_CHECK(sys(a, ABI_REGION_ADD, 6, 4, 0, 1) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RIGHTS);
    JT_CHECK(sys(a, ABI_REGION_UNMAP, 6, lo, 1, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    /* Killed: every capability to it is dead. */
    JT_CHECK(sys(a, ABI_OBJ_KILL, 5, 0, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(sys(a, ABI_REGION_UNMAP, 6, lo, 1, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_GONE);
    JT_CHECK(clean());
}

JT_TEST(abi_continue_is_bounded_by_the_preemption_limit)
{
    setup();
    joist_thread t;
    JT_REQUIRE(joist_thread_create(&k, root, &t) == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_TASK_CREATE, 10, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(t, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 1, 0, 0) == ABI_DONE &&
               k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    for (uint64_t i = 0; i < 20u; i++) {
        JT_REQUIRE(sys(t, ABI_CAP_GIVE, 0, 1, i, JOIST_R_SEND) == ABI_DONE &&
                   k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    }
    uint32_t victim = k.obj[k.cs[root].slot[0].obj - 1u].target - 1u;
    k.preempt = 2;
    JT_CHECK(sys(t, ABI_TASK_DESTROY, 0, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(k.npending == 1 && k.cs[victim].dying);
    /* Whatever the caller asks for (0 would mean "all of it", and so would
     * a large number), a call sweeps at most the limit; smaller is honoured. */
    uint64_t asks[] = {0, 1000, UINT64_MAX, 1, 2, 3};
    unsigned calls = 0;
    while (k.npending != 0 && calls < 1000u) {
        uint64_t ask = asks[calls % 6u];
        uint32_t before = k.cs[victim].sweep;
        JT_CHECK(sys(t, ABI_CONTINUE, ask, 0, 0, 0) == ABI_DONE && k.th[t].regs.r[ABI_RAX] == JOIST_OK);
        /* (Within the first leaf the cursor counts slots; past it, an absent
         * leaf is one unit of work and moves it by a whole leaf.) */
        uint32_t swept = k.npending != 0 && k.cs[victim].sweep <= JOIST_CNODE_LEAF
                             ? k.cs[victim].sweep - before : 0;
        JT_CHECK(swept <= (ask == 1 ? 1u : 2u));
        JT_CHECK(k.th[t].regs.r[ABI_RDX] == (k.npending != 0 ? 1u : 0u));
        JT_CHECK(clean());
        calls++;
    }
    JT_CHECK(k.npending == 0 && calls >= JOIST_CNODE_LEAF / 2u);
    JT_CHECK(k.preempt == 2);
}

/* ---- Phase 3 step 8: the direct switch is reported, and only when sure ---- */

JT_TEST(abi_reports_the_direct_switch)
{
    setup();
    joist_thread c;
    joist_thread s;
    JT_REQUIRE(joist_thread_create(&k, root, &c) == JOIST_OK);
    JT_REQUIRE(joist_thread_create(&k, root, &s) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_REQUIRE(joist_sc_create(&k, root, 1, 5, 100, 100) == JOIST_OK &&
               joist__sc_bind_thread(&k, k.cs[root].slot[1].obj - 1u, c) == JOIST_OK);
    /* A call that finds nobody waiting: nobody to switch to. */
    k.th[c].regs.r[ABI_R9] = 0;
    env.handover = 7;
    JT_CHECK(sys(c, ABI_CALL, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(env.handover == JOIST_MAX_THREADS);
    /* The passive server takes it: it goes on (no switch), on c's context. */
    JT_CHECK(sys(s, ABI_RECV, 0, JOIST_FOREVER, 0, 0) == ABI_DONE);
    JT_CHECK(env.handover == JOIST_MAX_THREADS);
    /* Its ReplyRecv hands the context back: straight to c. */
    k.th[s].regs.r[ABI_R9] = 0;
    JT_CHECK(sys(s, ABI_REPLY_RECV, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(env.handover == c);
    abi_complete(&env, c);
    /* And c's next call, with s waiting: straight to s. */
    JT_CHECK(sys(c, ABI_CALL, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    JT_CHECK(env.handover == s);
    abi_complete(&env, s);
    /* With a timeout on the wait, the scheduler is asked. */
    JT_CHECK(sys(s, ABI_REPLY_RECV, 0, 1000, 0, 0) == ABI_WAITING);
    JT_CHECK(env.handover == JOIST_MAX_THREADS);
    /* Any other call clears it. */
    env.handover = 7;
    JT_CHECK(sys(c, ABI_CAP_DELETE, 9, 0, 0, 0) == ABI_DONE);
    JT_CHECK(env.handover == JOIST_MAX_THREADS);
    JT_CHECK(clean());
}

JT_TEST(abi_marks_threads_whose_registers_all_count)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread a;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE);
    memset(env.exact, 0, sizeof env.exact);
    memset(env.fresh, 0, sizeof env.fresh);
    JT_REQUIRE(sys(a, ABI_THREAD_SPAWN, 2, 3, 0x401000, 0x7000) == ABI_DONE &&
               k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    uint32_t b = k.obj[k.cs[root].slot[3].obj - 1u].target - 1u;
    JT_CHECK(env.exact[b] == 1 && env.exact[a] == 0); /* a new thread starts exactly as set */
    /* and from the machine's initial state of what its record doesn't hold */
    JT_CHECK(env.fresh[b] == 1 && env.fresh[a] == 0);
    env.fresh[b] = 0; /* as the kernel clears it, on its first way out */
    env.exact[b] = 0; /* as if it had made a system call since */
    memcpy(mem, &k.th[b].regs, sizeof k.th[b].regs);
    /* A refused write changes nothing; a write that happens marks it. */
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 3, 0x1000, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE && env.exact[b] == 0);
    JT_CHECK(sys(a, ABI_THREAD_READ_REGS, 3, UPAGE + 512, 0, 0) == ABI_DONE && env.exact[b] == 0);
    JT_CHECK(sys(a, ABI_THREAD_WRITE_REGS, 3, UPAGE, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_OK && env.exact[b] == 1 && env.exact[a] == 0);
    JT_CHECK(env.fresh[b] == 0); /* written registers aren't a new thread: its FPU state stays */
    JT_CHECK(clean());
}

/* ---- Phase 3's exit: the counters, for the memory-growth test ---- */

JT_TEST(abi_debug_counters)
{
    setup();
    uint8_t *mem = with_user_memory();
    joist_thread r;
    joist_thread x;
    JT_REQUIRE(joist_thread_create(&k, root, &r) == JOIST_OK);
    JT_REQUIRE(sys(r, ABI_TASK_CREATE, 10, 2, 0, 0) == ABI_DONE && k.th[r].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(r, ABI_THREAD_SPAWN, 2, 3, 0x401000, 0x7000) == ABI_DONE);
    JT_REQUIRE(sys(r, ABI_OBJ_CREATE, JOIST_OBJ_ENDPOINT, 4, 0, 0) == ABI_DONE);
    joist_thread y; /* one waiting, so that a thread in use isn't only a running one */
    JT_REQUIRE(joist_thread_create(&k, root, &y) == JOIST_OK);
    JT_REQUIRE(joist_recv(&k, y, 4, JOIST_FOREVER) == JOIST_BLOCKED);
    struct abi_counters c;
    /* Only the root task may ask (joist_boot made `root` the root). */
    JT_CHECK(sys(r, ABI_DEBUG_COUNTERS, UPAGE, 0, 0, 0) == ABI_DONE && k.th[r].regs.r[ABI_RAX] == JOIST_OK);
    memcpy(&c, mem, sizeof c);
    JT_CHECK(c.objects == k.objects_live && c.threads == 3 && c.spaces == 2 && c.pending == 0);
    JT_CHECK(c.table_pool == 0 && c.frames_free == 0); /* no machine here */
    x = k.obj[k.cs[root].slot[3].obj - 1u].target - 1u;
    memset(mem, 0x5a, 64);
    JT_CHECK(sys(x, ABI_DEBUG_COUNTERS, UPAGE, 0, 0, 0) == ABI_DONE &&
             k.th[x].regs.r[ABI_RAX] == JOIST_E_RIGHTS && mem[0] == 0x5a);
    /* Where the record can't be written whole: E_RANGE, nothing written. */
    JT_CHECK(sys(r, ABI_DEBUG_COUNTERS, UPAGE + 4096u - 8u, 0, 0, 0) == ABI_DONE &&
             k.th[r].regs.r[ABI_RAX] == JOIST_E_RANGE);
    /* The counts follow: the task destroyed, everything it held goes. */
    JT_REQUIRE(sys(r, ABI_TASK_DESTROY, 2, 0, 0, 0) == ABI_DONE);
    JT_CHECK(sys(r, ABI_DEBUG_COUNTERS, UPAGE, 0, 0, 0) == ABI_DONE);
    memcpy(&c, mem, sizeof c);
    JT_CHECK(c.threads == 2 && c.spaces == 1 && c.objects == k.objects_live);
    JT_CHECK(clean());
}

/* ---- Phase 3's exit: the IPC buffer's words, through the registers ---- */

static int copy_calls;
static int copy_ok(void *ctx, uint32_t fs, uint64_t fva, uint32_t ts, uint64_t tva, uint32_t words)
{
    (void)ctx;
    (void)fs;
    (void)fva;
    (void)ts;
    (void)tva;
    (void)words;
    copy_calls++;
    return 1;
}

JT_TEST(abi_ipc_buffer_words_in_r9)
{
    setup();
    k.hooks.copy_msg = copy_ok;
    copy_calls = 0;
    joist_thread c;
    joist_thread s;
    JT_REQUIRE(joist_thread_create(&k, root, &c) == JOIST_OK);
    JT_REQUIRE(joist_thread_create(&k, root, &s) == JOIST_OK);
    JT_REQUIRE(joist_obj_create(&k, root, JOIST_OBJ_ENDPOINT, 0) == JOIST_OK);
    JT_CHECK(sys(c, ABI_IPC_BUFFER, 0x20001, 0, 0, 0) == ABI_DONE && k.th[c].regs.r[ABI_RAX] == JOIST_E_RANGE);
    JT_CHECK(sys(c, ABI_IPC_BUFFER, 0x20000, 0, 0, 0) == ABI_DONE && k.th[c].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(sys(s, ABI_IPC_BUFFER, 0x30000, 0, 0, 0) == ABI_DONE && k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    JT_REQUIRE(sys(s, ABI_RECV, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING);
    /* 513 words: more than a buffer holds; refused at the send. */
    k.th[c].regs.r[ABI_R9] = 513ull << ABI_LEN_SHIFT;
    JT_CHECK(sys(c, ABI_CALL, 0, JOIST_FOREVER, 0, 0) == ABI_DONE && k.th[c].regs.r[ABI_RAX] == JOIST_E_RANGE);
    /* 300 words: they go, and the receiver's R9 says how many. */
    k.th[c].regs.r[ABI_R9] = 300ull << ABI_LEN_SHIFT;
    JT_CHECK(sys(c, ABI_CALL, 0, JOIST_FOREVER, 0, 0) == ABI_WAITING && copy_calls == 1);
    abi_complete(&env, s);
    JT_CHECK(((k.th[s].regs.r[ABI_R9] >> ABI_LEN_SHIFT) & ABI_LEN_MASK) == 300 &&
             (k.th[s].regs.r[ABI_R9] & ABI_LOST_BIT) == 0);
    /* The reply's words lost (the caller dropped its buffer): bit 63. */
    k.th[c].ipc_buf = 0;
    k.th[s].regs.r[ABI_R9] = 5ull << ABI_LEN_SHIFT;
    JT_CHECK(sys(s, ABI_REPLY, 0, 0, 0, 0) == ABI_DONE && k.th[s].regs.r[ABI_RAX] == JOIST_OK);
    abi_complete(&env, c);
    JT_CHECK((k.th[c].regs.r[ABI_R9] & ABI_LOST_BIT) != 0 &&
             ((k.th[c].regs.r[ABI_R9] >> ABI_LEN_SHIFT) & ABI_LEN_MASK) == 0);
    JT_CHECK(clean());
}

JT_TEST(abi_clock)
{
    setup();
    joist_thread a;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    k.now = 123456789u;
    JT_CHECK(sys(a, ABI_CLOCK, 0, 0, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[a].regs.r[ABI_RDX] == 123456789u && k.th[a].regs.r[ABI_R10] == 1u);
    env.ncpus = 4;
    joist_tick(&k, 1000u);
    JT_CHECK(sys(a, ABI_CLOCK, 0, 0, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[a].regs.r[ABI_RDX] == 123457789u && k.th[a].regs.r[ABI_R10] == 4u);
    env.ncpus = 0;
    JT_CHECK(clean());
}

JT_TEST(abi_yield)
{
    setup();
    joist_thread a;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    uint64_t before = k.th[a].ready_seq;
    JT_CHECK(sys(a, ABI_YIELD, 0, 0, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(k.th[a].ready_seq > before);
    JT_CHECK(clean());
}


/* cspace_grow's second argument (decision 0036): the task's slot plus one;
 * 0 the caller's own table, as before there was one. */
JT_TEST(abi_cspace_grow_task)
{
    setup();
    joist_thread a;
    joist_cspace kid;
    JT_REQUIRE(joist_thread_create(&k, root, &a) == JOIST_OK);
    JT_REQUIRE(sys(a, ABI_TASK_CREATE, 8, 5, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    kid = k.obj[joist__slot_c(&k, root, 5)->obj - 1u].target - 1u;
    JT_REQUIRE(kid < JOIST_MAX_CSPACES && kid != root);
#define GROWS(s) (k.cs[s].leaf[1] != 0)
    /* Refused, nobody's table grown: a slot past the table (one past it, and
     * every high half cut off), which must not be read as "none"; an empty
     * slot; a leaf index of 64 bits. */
    static const uint64_t bad[] = {(uint64_t)JOIST_CSPACE_SLOTS + 1u, 1ull << 32, (1ull << 32) + 6u, UINT32_MAX,
                                   UINT64_MAX};
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        JT_CHECK(sys(a, ABI_CSPACE_GROW, 1, bad[i], 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    }
    JT_CHECK(sys(a, ABI_CSPACE_GROW, 1, 5, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_E_EMPTY);
    JT_CHECK(sys(a, ABI_CSPACE_GROW, (1ull << 32) + 1u, 6, 0, 0) == ABI_DONE &&
             k.th[a].regs.r[ABI_RAX] == JOIST_E_RANGE);
    JT_CHECK(!GROWS(root) && !GROWS(kid));
    /* Slot 5's task: its table, at its cost. */
    uint32_t mine = k.cs[root].quota, its = k.cs[kid].quota;
    JT_CHECK(sys(a, ABI_CSPACE_GROW, 1, 6, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(!GROWS(root) && GROWS(kid) && k.cs[root].quota == mine && k.cs[kid].quota < its);
    /* 0: the caller's own. */
    JT_CHECK(sys(a, ABI_CSPACE_GROW, 1, 0, 0, 0) == ABI_DONE && k.th[a].regs.r[ABI_RAX] == JOIST_OK);
    JT_CHECK(GROWS(root) && k.cs[root].quota < mine);
#undef GROWS
    JT_CHECK(clean());
}
