/* SPDX-License-Identifier: GPL-3.0-only */
/* mmroot - the memory manager's test on the real kernel (Phase 4 step 6,
 * part D; decision 0023). Module 0 is mm, module 1 mmclient.
 *
 * It starts mm as decision 0023 says: its slots filled (mm_proto.h), a
 * thread with a context of its own for the first call (MM_REQ_INIT), then
 * the context taken away, so that from there on mm runs only on its
 * callers' time. Then, per client: a task loaded from module 1, handed to
 * mm (MM_REQ_ADOPT), run in one of mmclient's roles, and destroyed; after
 * each, mm must have forgotten it (no-senders, collected at the latest at
 * its next message), have every page back, and find its records sound, and the
 * kernel must have as many spaces and threads as before.
 *
 * Part D2: clients that clone (MM_REQ_CLONE) and share (MM_REQ_SHARE, with
 * the target's consent). A client's child is made by mm; the root learns of
 * it only when the parent sends it the child's task and thread capabilities
 * (MMC_RQ_START, work.h), and then loads the program's image into it, gives
 * it a work page (mapped in the parent too) and a context. The parent then
 * confirms the fork (MM_REQ_CLONE_DONE); a child still pending when its
 * parent goes is destroyed with it (the orphans test).
 *
 * With a third module, pagerd, and mmclient built with MMC_FILES (the
 * selftest mmroot-files; Phase 7 step 6), it runs the fork of file mappings
 * and a child built from files alone: MMC_FFORK and MMC_FBUILD over a
 * synthetic pager's files.
 *
 * Built with MMROOT_GONE (the selftest mmroot-gone; 0023's amendment of
 * 2026-12-25) it runs test_gone alone, with nothing else in the machine:
 * mm collects a task when it dies, not at its next message. Built with
 * MMROOT_KILLLOOP (mmroot-killloop), test_killloop alone: what that costs
 * falls on mm's watcher, within a bound. */
#define TEST_NAME "mm"
#include "../lib/testroot.h"
#include "../lib/mmhost.h"
#include "../lib/build.h"

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free);

#define POOL_PAGES   HOST_POOL_PAGES
#define TABLE_RUNS   HOST_TABLE_RUNS
#ifdef MMC_FILES
#define WAIT_ROUNDS  12000u /* (page-ins through the pager, on the checking kernel too) */
#else
#define WAIT_ROUNDS  2000u
#endif
#define SHORT_NS     (5u * J_MS)

static unsigned nclients;
#ifdef MMC_FILES
#define MOD_PAGERD 2u
#include "../lib/pagerhost.h"
#endif
static uint64_t last_badge; /* the last client's, from ADOPT */
static struct j_counters base; /* the kernel's, with mm started */

static void expect_status(uint64_t tasks, const char *what)
{
    expect_mm(tasks, tasks == 0 ? POOL_PAGES : ANY_FREE, what);
}

/* The kernel's spaces: mm's, and `more`. */
static void expect_spaces(uint64_t more, const char *what)
{
    struct j_counters c;
    must(j_debug_counters(&c), "debug_counters");
    if (c.spaces != base.spaces + more) {
        j_puts("mm: spaces ");
        j_putu(c.spaces);
        j_puts(", wanted ");
        j_putu(base.spaces + more);
        j_puts("\n");
        check(0, what);
    }
}

/* Answer requests until the client's count reaches 2, or its aux `mark`
 * (it waits for the root to look), or time runs out. */
static void serve(struct worker *k, uint64_t mark)
{
    for (unsigned i = 0; i < WAIT_ROUNDS && k->w->count < 2 && k->w->aux != mark; i++) {
        unsigned kid;
        (void)host_serve(SHORT_NS, &kid);
    }
}

/* The client paused at `mark` (or failed): see why, if it failed. */
static void at_mark(struct worker *k, uint64_t mark, const char *what)
{
    serve(k, mark);
    if (k->w->aux != mark) {
        j_puts("mm: count ");
        j_putu(k->w->count);
        j_puts(", failed at step ");
        j_putu(k->w->arg);
        j_puts("\n");
        check(0, what);
    }
}

static void go_on(struct worker *k, uint64_t mark)
{
    k->w->aux = mark + 1u;
}

/* A client in `role`, served by mm, running. */
/* A client in `role`, served by mm, running; its tree unlimited (0028) if
 * `unlimited` (for a test of mm being full, not of a tree's limits). */
/* An exception handler for the next client, named before its thread
 * starts: an endpoint (0 none) and the badge its capability carries. */
static uint64_t next_handler_ep, next_handler_badge;
#define PASS_SLOT 14u /* the client's slot for it (not one mmclient uses) */

#ifdef MMC_FILES
/* Files for the next client: pager capabilities minted from next_pager_ep (0
 * none) with these badges, in these slots of its own. */
static uint64_t next_pager_ep;
static const struct {
    uint64_t slot, badge;
} ff_caps[3] = {{FW_CAP_SLOT, (1u + 1u) | MM_PAGER_W}, {FW_CAP_SLOT + 1u, 0u + 1u}, {FF_BIG_SLOT, 2u + 1u}};
#endif

/* The next client's context: its priority and budget (in a period of 10 ms). */
static uint64_t next_prio = 100u, next_budget = 10 * J_MS;

static struct worker client_tree(uint64_t role, int unlimited)
{
    struct worker k;
    k.task = slot_new();
    k.thread = slot_new();
    k.sc = slot_new();
    uint64_t entry = ld_load(1, k.task);
    uint64_t f = page_alloc();
    uint64_t va = ROOT_WORK_VA + nworkers++ * J_PAGE;
    must(j_map(f, J_ROOT_SELF, va / J_PAGE, J_MAP_W), "map (work page, here)");
    k.w = (struct work *)(uintptr_t)va;
    k.w->role = role;
    k.w->arg = 0;
    k.w->count = 0;
    k.w->aux = 0;
    must(j_map(f, k.task, WORK_VA / J_PAGE, J_MAP_W), "map (work page, client)");

    uint64_t at = MM_S_ROOT + nclients++;
    must(j_cap_give(mm_task, k.task, at, J_R_ALL), "cap_give (client, to mm)");
    struct j_msg r = ask(MM_REQ_ADOPT, at);
    check(r.r[0] == MM_OK && r.r[1] >= 1 && r.r[1] <= MM_MAX_TASKS, "mm's ADOPT failed");
    last_badge = r.r[1];
    if (unlimited) {
        tree_unlimited(r.r[1]);
    }
    unsigned ri = rec_new();
    must(j_cap_derive(k.task, recs[ri].task, J_R_ALL), "cap_derive (client)");
    give_root_cap(ri);
    if (next_handler_ep != 0) {
        uint64_t c = slot_new();
        must(j_cap_mint(next_handler_ep, c, J_R_SEND | J_R_GRANT, next_handler_badge),
             "cap_mint (a client's exception handler)");
        must(j_cap_give(k.task, c, PASS_SLOT, J_R_SEND), "cap_give (a client's exception handler)");
        must(j_cap_delete(c), "cap_delete (a client's exception handler)");
        must(j_task_set_fault(k.task, PASS_SLOT), "task_set_fault (a client's exception handler)");
        next_handler_ep = 0;
    }
#ifdef MMC_FILES
    for (unsigned i = 0; next_pager_ep != 0 && i < 3u; i++) {
        must(j_cap_mint(next_pager_ep, tmp_slot, J_R_SEND | J_R_GRANT, ff_caps[i].badge), "cap_mint (a file)");
        must(j_cap_give(k.task, tmp_slot, ff_caps[i].slot, J_R_SEND | J_R_GRANT), "cap_give (a file)");
        must(j_cap_delete(tmp_slot), "cap_delete (a file)");
    }
    next_pager_ep = 0;
#endif
    must(j_thread_spawn(k.task, k.thread, entry, CHILD_LO), "thread_spawn (client)");
    worker_run(&k, next_prio, next_budget, 10 * J_MS);
    next_prio = 100u;
    next_budget = 10 * J_MS;
    return k;
}

static struct worker client(uint64_t role)
{
    return client_tree(role, 0);
}

/* Wait until the client's count reaches `until`, or stays below it. */
static void wait_for(struct worker *k, uint64_t until)
{
    for (unsigned i = 0; i < WAIT_ROUNDS && k->w->count < until; i++) {
        sleep_ns(SHORT_NS);
    }
}

static void sweep(void)
{
    int more = 1;
    for (unsigned i = 0; more && i < 1000u; i++) {
        must(j_continue(1000, &more), "continue");
    }
    check(!more, "a destruction didn't finish");
}

/* Every record's task let go (a child destroyed), and mm must let them go. */
static void finish_all(void)
{
    for (unsigned i = 0; i < NRECS; i++) {
        rec_free(i);
    }
    sweep();
    expect_status(0, "mm didn't forget a destroyed client, or lost pages");
    expect_spaces(0, "a destroyed client's space, or its child's, is left");
}

/* Destroy it, and any child of it left, finish the sweep, and see mm let
 * them go. */
static void finish(struct worker *k)
{
    must(j_task_destroy(k->task), "task_destroy (client)");
    finish_all();
}

static void test_basic(void)
{
    struct worker k = client(MMC_BASIC);
    wait_for(&k, 2);
    if (k.w->count != 2 || k.w->arg != 0) {
        j_puts("mm: basic: count ");
        j_putu(k.w->count);
        j_puts(", failed at step ");
        j_putu(k.w->arg);
        j_puts("\n");
        check(0, "the basic client failed");
    }
    expect_status(1, "mm doesn't serve the basic client");
    finish(&k);
    j_puts("mm: basic ok\n");
}

/* A fault mm refuses is passed on (0027); with no exception handler the
 * kernel ends the task: the client never gets past it, and mm forgets it. */
static void test_ended(uint64_t role, const char *name)
{
    struct worker k = client(role);
    wait_for(&k, 2);
    check(k.w->count == 1 && k.w->aux == 1 && k.w->arg == 0,
          "a fault mm refuses let the thread past it");
    /* Ended, not resumed to fault again for ever: the task, not the thread. */
    check(j_thread_suspend(k.thread) == J_E_GONE, "a fault mm refuses didn't end the thread");
    check(j_task_destroy(k.task) == J_E_GONE, "a fault mm passed on with no handler didn't end the task");
    finish_all();
    j_puts("mm: ");
    j_puts(name);
    j_puts(" ok\n");
}

/* Phase 6 step 3 (0027): an exception handler of the test's own, an
 * endpoint here that the client's task names (task_set_fault, with a thread
 * capability: glibc's signal thread will be named so). */
static uint64_t pass_ep, pass_thread;

static uint64_t name_handler(struct worker *k, uint64_t badge)
{
    uint64_t c = slot_new();
    must(j_cap_mint(pass_ep, c, J_R_SEND | J_R_GRANT, badge), "cap_mint (exception handler)");
    must(j_cap_give(k->task, c, PASS_SLOT, J_R_SEND), "cap_give (exception handler)");
    must(j_cap_delete(c), "cap_delete (exception handler)");
    return j_task_set_fault(k->task, PASS_SLOT);
}

/* Bad accesses mm passes on reach the handler (here) with the code, the
 * address, the access and the pc; it writes the thread's registers (past
 * the access, RAX set) and resumes it. Faults mm serves never come here. */
static void test_passed(void)
{
    struct worker k = client(MMC_PASSED);
    at_mark(&k, 1, "the passed-faults client failed");
    must(name_handler(&k, 0x9a55u), "task_set_fault (the client's exception handler)");
    pass_thread = slot_new();
    go_on(&k, 1);
    static const struct {
        uint64_t va, access, code, at;
    } want[3] = {
        {MMC_VA + 16u * J_PAGE, J_ACCESS_READ, J_SEGV_MAPERR, MMC_P_LOAD_AT},
        {MMC_VA, J_ACCESS_WRITE | J_ACCESS_PRESENT, J_SEGV_ACCERR, MMC_P_STORE_AT},
        {MMC_VA + 4u * J_PAGE, J_ACCESS_READ, J_SEGV_ACCERR, MMC_P_LOAD_AT},
    };
    for (unsigned i = 0; i < 3u; i++) {
        struct j_msg m = {0};
        must(j_recv_slots(pass_thread, J_SLOT_NONE, 1), "recv_slots");
        check(j_recv(pass_ep, &m, 2000u * J_MS) == J_OK, "a fault mm passed on didn't arrive");
        if (m.badge != 0x9a55u || J_FAULT_KIND(m.r[0]) != J_FAULT_PAGE || (m.r[0] & J_FAULT_PASSED) == 0 ||
            J_FAULT_CODE(m.r[0]) != want[i].code || m.r[1] != want[i].va ||
            J_FAULT_ACCESS(m.r[0]) != want[i].access || m.r[3] != MMC_W(k.w, want[i].at)) {
            j_puts("mm: passed fault ");
            j_putu(i + 1u);
            j_puts(": r0 ");
            j_putu(m.r[0]);
            j_puts(", address ");
            j_putu(m.r[1]);
            j_puts(", pc ");
            j_putu(m.r[3]);
            j_puts("\n");
            check(0, "a passed fault's kind, mark, code, address, access or pc is wrong");
        }
        check(J_CAPS_COUNT(m.caps) == 1 && J_CAPS_SLOT(m.caps, 0) == pass_thread,
              "a passed fault came without its thread capability");
        struct j_thread_regs regs;
        must(j_thread_read_regs(pass_thread, &regs), "thread_read_regs");
        check(regs.pc == m.r[3], "a passed fault's pc isn't the thread's");
        regs.pc += MMC_PASS_INSN;
        regs.r[J_RAX] = MMC_PASS_RAX(i + 1u);
        must(j_thread_write_regs(pass_thread, &regs), "thread_write_regs");
        m = (struct j_msg){.r = {J_FAULT_RESUME}};
        must(j_reply(&m), "reply (passed fault)");
        must(j_cap_delete(pass_thread), "cap_delete (thread)");
    }
    wait_for(&k, 2);
    check(k.w->count == 2 && k.w->arg == 0 && MMC_W(k.w, MMC_P_N) == 3,
          "the client didn't go on past its passed faults as its handler said");
    struct j_msg none = {0};
    check(j_recv(pass_ep, &none, 0) == J_E_TIMEOUT, "a fault mm serves reached the exception handler");
    must(j_recv_slots(rx0, rx1, 2), "recv_slots"); /* back where a child's capabilities come (mmhost.h) */
    finish(&k);
    j_puts("mm: passed ok\n");
}

/* A handler that takes the fault and never answers: it keeps the reply
 * (reply_save) and waits on an endpoint nobody calls. */
static uint64_t hung_robj, hung_park;
static volatile uint64_t hung_got;
static uint8_t hung_stack[8192] __attribute__((aligned(16)));

static void hung_handler(void)
{
    struct j_msg m = {0};
    if (j_recv(pass_ep, &m, J_FOREVER) == J_OK && j_reply_save(hung_robj) == J_OK) {
        hung_got = m.r[0];
    }
    for (;;) {
        (void)j_recv(hung_park, &m, J_FOREVER);
    }
}

/* The client's thread waits in its fault call for ever, and mm, which
 * passed the fault on and went back to its loop, serves other tasks'
 * faults all the while: a fork's demand-zero and copy-on-write faults (in
 * the parent and its child), a basic client's map, protect and unmap.
 * Then the client goes, and mm forgets it. */
static void test_hung(void)
{
    hung_robj = slot_new();
    hung_park = slot_new();
    must(j_obj_create(J_REPLY, hung_robj), "obj_create (reply)");
    must(j_obj_create(J_ENDPOINT, hung_park), "obj_create (park)");
    uint64_t th = slot_new();
    uint64_t sc = slot_new();
    must(j_thread_spawn(J_ROOT_SELF, th, (uint64_t)(uintptr_t)hung_handler,
                        (uint64_t)(uintptr_t)(hung_stack + sizeof hung_stack - 8u)),
         "thread_spawn (hung handler)");
    must(j_sc_create(sc, 150, 2 * J_MS, 10 * J_MS), "sc_create (hung handler)");
    must(j_sc_bind(sc, th), "sc_bind (hung handler)");
    struct worker k = client(MMC_PASSED);
    at_mark(&k, 1, "the hung handler's client failed");
    must(name_handler(&k, 0x4a46u), "task_set_fault (the hung handler)");
    go_on(&k, 1);
    for (unsigned i = 0; i < WAIT_ROUNDS && hung_got == 0; i++) {
        sleep_ns(SHORT_NS);
    }
    check(hung_got != 0 && (hung_got & J_FAULT_PASSED) != 0 && J_FAULT_CODE(hung_got) == J_SEGV_MAPERR,
          "the hung handler didn't get the passed fault");
    /* mm serves on: a fork (demand-zero, then copy-on-write in both),
     * then a basic client, each fault through mm. */
    struct worker f = client(MMC_FORK);
    at_mark(&f, 1, "a fork beside a hung handler failed");
    go_on(&f, 1);
    at_mark(&f, 3, "a fork beside a hung handler failed after its child went");
    go_on(&f, 3);
    serve(&f, 99);
    check(f.w->count == 2 && f.w->arg == 0, "a fork beside a hung handler failed at the end");
    must(j_task_destroy(f.task), "task_destroy (fork)");
    /* (A basic client, not a steady one: each client costs the root its
     * image's pages for good, and the trees test after needs them.) */
    struct worker s = client(MMC_BASIC);
    wait_for(&s, 2);
    check(s.w->count == 2 && s.w->arg == 0, "a basic client beside a hung handler failed");
    must(j_task_destroy(s.task), "task_destroy (basic)");
    /* The hung one is still where it was, in its fault call, and mm,
     * once the others are swept, serves it alone. */
    check(k.w->count == 1 && k.w->arg == 0 && MMC_W(k.w, MMC_P_N) == 0,
          "the client of a hung handler got past its fault");
    sweep();
    expect_status(1, "mm didn't forget the clients beside a hung handler, or lost the hung one");
    finish(&k); /* the saved reply is stale now; mm forgets the task */
    struct j_msg late = {.r = {J_FAULT_RESUME}};
    check(j_reply_saved(hung_robj, &late) == J_E_PEER, "a hung handler's late answer reached someone");
    must(j_thread_kill(th), "thread_kill (hung handler)");
    j_puts("mm: hung handler ok: mm served a fork and a basic client while a handler held a passed fault\n");
}

/* D2: a fork. Parent and child write the same pages and each sees its
 * own; the child destroyed by its parent is forgotten and its pages come
 * back. */
static void test_fork(void)
{
    struct worker k = client(MMC_FORK);
    at_mark(&k, 1, "the fork client failed");
    /* 16 pages, 8 of them copied when written: the first writer copies,
     * the second has the last reference and keeps it. */
    expect_mm(2, POOL_PAGES - 24u, "mm's records after a fork are wrong");
    expect_spaces(2, "a clone's space isn't there");
    go_on(&k, 1);
    at_mark(&k, 3, "the fork client failed after its child went");
    expect_mm(1, POOL_PAGES - 16u, "mm didn't forget a destroyed child, or lost its pages");
    expect_spaces(1, "a destroyed child's space is left");
    go_on(&k, 3);
    serve(&k, 99);
    check(k.w->count == 2 && k.w->arg == 0, "the fork client failed at the end");
    finish(&k);
    j_puts("mm: fork ok\n");
}

/* D2: clones refused, each undone: mm's table pages spent; and the child's
 * lent pages too few for its parent's tables, mm_clone failing part way
 * (the child already has its badge). */
static void test_clone_full(void)
{
    struct worker k = client_tree(MMC_CLONE_FULL, 1); /* mm's table pages, not a tree's ceiling */
    at_mark(&k, 1, "the clone-full client failed");
    /* Each index has its table run; the client's is one. */
    uint64_t n = MMC_W(k.w, MMC_RES);
    if (n != TABLE_RUNS - 1u) {
        j_puts("mm: clones before the refusal ");
        j_putu(n);
        j_puts("\n");
        check(0, "CLONE wasn't refused when mm's table pages were spent");
    }
    expect_mm(1 + n, POOL_PAGES - 4u, "a refused CLONE left a task in mm's records");
    expect_spaces(1 + n, "a refused CLONE left a space");
    go_on(&k, 1);
    at_mark(&k, 3, "the clone-full client failed");
    expect_mm(1, POOL_PAGES - 4u - MMC_FULL_REGIONS, "a CLONE refused part way left a task");
    expect_spaces(1, "a CLONE refused part way left a space");
    go_on(&k, 3);
    serve(&k, 99);
    check(k.w->count == 2 && k.w->arg == 0, "the clone-full client failed at the end");
    finish(&k);
    j_puts("mm: clones undone ok\n");
}

/* D2: SHARE needs the target's consent: refused without it, with another
 * count, or to a stale id; shared pages stay shared across a clone. */
static void test_share(void)
{
    struct worker k = client(MMC_SHARE);
    at_mark(&k, 1, "the share client failed");
    /* 8 private pages and 4 shared; one private page copied by the second
     * child's write. */
    expect_mm(3, POOL_PAGES - 13u, "mm's records with shared pages are wrong");
    expect_spaces(3, "a clone's space isn't there");
    go_on(&k, 1);
    at_mark(&k, 3, "the share client failed");
    expect_mm(1, POOL_PAGES - 16u, "mm didn't forget the children, or lost their pages");
    expect_spaces(1, "a destroyed child's space is left");
    go_on(&k, 3);
    serve(&k, 99);
    check(k.w->count == 2 && k.w->arg == 0, "the share client failed at the end");
    finish(&k);
    j_puts("mm: share ok\n");
}

/* A command to a child through the root's view of its work page (as its
 * parent would post it): its result. */
static uint64_t kid_cmd(struct work *w, uint64_t c, uint64_t a0, uint64_t a1, uint64_t a2)
{
    uint64_t seq = MMC_W(w, MMC_SEQ) + 1u;
    MMC_W(w, MMC_A0) = a0;
    MMC_W(w, MMC_A1) = a1;
    MMC_W(w, MMC_A2) = a2;
    MMC_W(w, MMC_CMD) = c;
    MMC_W(w, MMC_SEQ) = seq;
    for (unsigned i = 0; i < WAIT_ROUNDS && MMC_W(w, MMC_ACK) != seq; i++) {
        sleep_ns(SHORT_NS);
    }
    check(MMC_W(w, MMC_ACK) == seq, "a child didn't answer the root");
    return MMC_W(w, MMC_RES);
}

/* Orphans (0023's amendment of 2026-10-29): a fork cancelled, and a
 * pending child destroyed by its parent, whose index another client then
 * takes; then the parent exits with one child confirmed and one still
 * pending, and is destroyed. mm must destroy the pending child with it,
 * and nothing else: the other client stays, and the confirmed child is
 * still served, its pages now its alone. */
static void test_orphan(void)
{
    struct worker k = client(MMC_ORPHAN);
    at_mark(&k, 1, "the orphan client failed");
    expect_mm(1, POOL_PAGES - 8u, "a cancelled fork left a task in mm's records");
    expect_spaces(1, "a cancelled fork left a space");
    struct worker x = client(MMC_BASIC); /* in the destroyed child's index */
    wait_for(&x, 2);
    check(x.w->count == 2 && x.w->arg == 0, "the basic client failed");
    go_on(&k, 1);
    at_mark(&k, 3, "the orphan client failed");
    expect_mm(4, ANY_FREE, "mm's records after two forks are wrong");
    expect_spaces(4, "a clone's space isn't there");
    unsigned b = NRECS;
    for (unsigned i = 0; i < NRECS; i++) {
        if (recs[i].live && recs[i].kid) {
            check(b == NRECS, "the root started more than one child");
            b = i;
        }
    }
    check(b != NRECS, "the root didn't start the confirmed child");
    go_on(&k, 3);
    serve(&k, 99);
    check(k.w->count == 2 && k.w->arg == 0, "the orphan client failed at the end");

    must(j_task_destroy(k.task), "task_destroy (client)");
    sweep();
    expect_mm(2, ANY_FREE, "the child pending when its parent went wasn't destroyed, or more went");
    expect_spaces(2, "a child pending when its parent went is left, or more went");
    must(j_task_destroy(x.task), "task_destroy (the basic client)");
    sweep();
    expect_mm(1, POOL_PAGES - 8u, "mm's records with the confirmed child alone are wrong");
    struct work *bw = recs[b].w;
    check(kid_cmd(bw, MMC_C_CHECK, 0, 8, 1) == 0, "the confirmed child lost its pages");
    (void)kid_cmd(bw, MMC_C_FILL, 0, 8, 5);
    check(kid_cmd(bw, MMC_C_CHECK, 0, 8, 5) == 0, "the confirmed child's writes are lost");
    /* Its parent's and the other child's references went: no copies. */
    expect_mm(1, POOL_PAGES - 8u, "the parent's references outlived it");
    (void)kid_cmd(bw, MMC_C_EXIT, 0, 0, 0);
    finish_all();
    j_puts("mm: orphans ok\n");
}

/* Quota: a child made by mm spends its quota (MM_CHILD_QUOTA) and then
 * forks; the fork's thread is refused, the clone cancelled, and mm must
 * have destroyed that child. */
static void test_quota(void)
{
    struct worker k = client(MMC_QUOTA);
    at_mark(&k, 1, "the quota client failed");
    uint64_t n = MMC_W(k.w, MMC_RES);
    if (n != MM_CHILD_QUOTA) {
        j_puts("mm: the child's objects before its quota ran out ");
        j_putu(n);
        j_puts("\n");
        check(0, "a child's quota isn't MM_CHILD_QUOTA, or its cancelled fork failed");
    }
    expect_mm(2, POOL_PAGES - 4u, "a fork cancelled for want of quota left a task");
    expect_spaces(2, "a fork cancelled for want of quota left a space");
    go_on(&k, 1);
    serve(&k, 99);
    check(k.w->count == 2 && k.w->arg == 0, "the quota client failed at the end");
    finish(&k);
    j_puts("mm: quota ok\n");
}

/* Phase 5 step 3: a region capability (0030) asked for, grown and mapped
 * by the client itself; copied by a fork; freed. mm counts its pages. */
static void test_region(void)
{
    struct worker k = client(MMC_REGION);
    /* Its tree's ceiling past the pool: the client's last fork is with the
     * pool cut up (mmclient.c's region_cut), which takes more of it than a
     * ceiling leaves for anonymous pages (its last 64 are cached pages'). */
    struct j_msg l = {.r = {MM_REQ_SET_LIMIT, last_badge, (uint64_t)(2u * POOL_PAGES) << 32, MM_MAX_TASKS}};
    must(j_call(mm_root, &l, J_FOREVER), "call (mm)");
    check(l.r[0] == MM_OK, "SET_LIMIT refused the region client's ceiling");
    at_mark(&k, 1, "the region client failed");
    expect_mm(1, POOL_PAGES - 8u, "mm's records after REGION_GROW are wrong");
    go_on(&k, 1);
    at_mark(&k, 3, "the region client failed after its fork");
    expect_mm(2, POOL_PAGES - 16u, "a fork's child doesn't have its own region pages");
    expect_spaces(2, "a clone's space isn't there");
    go_on(&k, 3);
    at_mark(&k, 5, "the region client failed after REGION_FREE");
    expect_mm(1, POOL_PAGES, "a freed region's pages, or its child's, didn't come back");
    go_on(&k, 5);
    serve(&k, 99);
    if (k.w->count != 2 || k.w->arg != 0) {
        j_puts("mm: region: count ");
        j_putu(k.w->count);
        j_puts(", failed at step ");
        j_putu(k.w->arg);
        j_puts("\n");
    }
    check(k.w->count == 2 && k.w->arg == 0, "the region client failed at the end");
    finish(&k); /* its last region's page comes back with it */
    j_puts("mm: region ok\n");
}

/* A hog's pages when mm stops it: it touches one page after another, each
 * index in aux first, until mm can't serve a fault and passes it on as
 * SIGBUS (BUS_ADRERR, the owner's choice of 2026-11-21). Its exception
 * handler is the endpoint park, served here: the fault is checked (at the
 * page after the last it touched) and answered with an end, which ends the
 * hog's thread alone (any verdict but RESUME), so its task keeps its pages
 * (with no handler the whole task would end and give them back). */
static uint64_t hog_parked(struct worker *k, uint64_t park, uint64_t want)
{
    for (unsigned i = 0; i < WAIT_ROUNDS && k->w->aux < want; i++) {
        sleep_ns(SHORT_NS);
    }
    /* The fault brings the hog's thread capability: a slot of its own for
     * it, then the root's receive slots back where a child's capabilities
     * come (mmhost.h's start_kid), as test_passed does. */
    uint64_t th = slot_new();
    must(j_recv_slots(th, J_SLOT_NONE, 1), "recv_slots");
    struct j_msg m = {0};
    check(j_recv(park, &m, 2000u * J_MS) == J_OK, "a hog's fault wasn't passed on at its tree's limits");
    check((m.r[0] & J_FAULT_PASSED) != 0 && J_FAULT_CODE(m.r[0]) == J_BUS_ADRERR &&
              J_PASS_SIGNAL(J_FAULT_CODE(m.r[0])) == J_SIGBUS &&
              m.r[1] / J_PAGE == MMC_VA / J_PAGE + k->w->aux,
          "a hog's passed fault isn't SIGBUS/BUS_ADRERR at its next page");
    struct j_msg end = {.r = {1u}};
    must(j_reply(&end), "reply (a hog's fault: end its thread)");
    (void)j_cap_delete(th); /* E_EMPTY if none came */
    must(j_recv_slots(rx0, rx1, 2), "recv_slots");
    check(j_thread_suspend(k->thread) == J_E_GONE, "a hog's thread lived on after its handler ended it");
    return k->w->aux;
}

/* Phase 5 step 4 (0028), the phase's exit line: a fork bomb and two memory
 * hogs, each its own tree with the default limits, beside a fourth tree
 * that keeps faulting and forking, and is never refused. The bomb stops at
 * its task ceiling (its children pending, counted from CLONE); the first
 * hog where its page ceiling (half the pool) leaves the last pages to cached
 * file pages (0028's amendment of 2026-12-23: a hog's pages are anonymous,
 * so it stops MM_FILE_RESERVE below, or a quarter of the ceiling if that is
 * less); the second where the pool, less the other trees' reservations,
 * runs out. The steady tree's reservation is raised by TREES_MORE first, so
 * the pool runs out for the second hog before its own ceiling's last pages
 * do, and the two limits stay two. */
#define TREES_MORE 16u
#define TREES_CEIL (POOL_PAGES / 2u)
#define TREES_ANON (TREES_CEIL - (MM_FILE_RESERVE < TREES_CEIL / 4u ? MM_FILE_RESERVE : TREES_CEIL / 4u))
#define TREES_LEFT (POOL_PAGES - TREES_ANON - 2u * MM_TREE_RESERVE - TREES_MORE)
_Static_assert(TREES_LEFT < TREES_ANON, "the second hog must meet the pool's end before its ceiling's last pages");
static void test_trees(void)
{
    struct worker s = client(MMC_STEADY);
    uint64_t sb = last_badge;
    at_mark(&s, 1, "the steady client failed");
    struct j_msg l = {.r = {MM_REQ_SET_LIMIT, sb, (MM_TREE_RESERVE + TREES_MORE) | (uint64_t)TREES_CEIL << 32,
                            MM_MAX_TASKS / 2u}};
    must(j_call(mm_root, &l, J_FOREVER), "call (mm)");
    check(l.r[0] == MM_OK, "SET_LIMIT refused a larger reservation that fits");
    struct worker b = client(MMC_BOMB);
    at_mark(&b, 1, "the fork bomb failed");
    check(MMC_W(b.w, MMC_RES) == MM_MAX_TASKS / 2u - 1u, "the fork bomb wasn't stopped at its tree's task ceiling");
    /* Each hog's fault reaches an exception handler of the root's, which
     * ends its thread alone, so the hogs keep their pages: the second meets
     * the pool's end, and then every free page is reserved. */
    /* (pass_ep, the earlier tests' handler endpoint: a new object here
     * would leave the root's quota short of the steady client's forks.) */
    uint64_t park = pass_ep;
    next_handler_ep = park;
    next_handler_badge = 0x4061u;
    struct worker h1 = client(MMC_HOG);
    uint64_t p1 = hog_parked(&h1, park, TREES_ANON);
    next_handler_ep = park;
    next_handler_badge = 0x4062u;
    struct worker h2 = client(MMC_HOG);
    uint64_t p2 = hog_parked(&h2, park, TREES_LEFT);
    j_puts("mm: trees: bomb ");
    j_putu(MMC_W(b.w, MMC_RES));
    j_puts(" children, hogs ");
    j_putu(p1);
    j_puts(" and ");
    j_putu(p2);
    j_puts(" pages\n");
    check(p1 == TREES_ANON && p2 == TREES_LEFT,
          "a hog wasn't stopped where its tree's limits say");
    /* Every free page is reserved now: a fifth tree isn't admitted, and the
     * steady tree's reservation can't grow (MM_SET_LIMIT, the root's). */
    uint64_t x = slot_new();
    (void)ld_load(1, x);
    uint64_t at = MM_S_ROOT + nclients++;
    must(j_cap_give(mm_task, x, at, J_R_ALL), "cap_give (a fifth tree, to mm)");
    check(ask(MM_REQ_ADOPT, at).r[0] == MM_E_NOMEM, "a tree was admitted whose reservation doesn't fit");
    must(j_task_destroy(x), "task_destroy (a fifth tree)");
    l = (struct j_msg){.r = {MM_REQ_SET_LIMIT, sb, (MM_TREE_RESERVE + TREES_MORE + 1u) | (uint64_t)POOL_PAGES << 32,
                             MM_MAX_TASKS}};
    must(j_call(mm_root, &l, J_FOREVER), "call (mm)");
    check(l.r[0] == MM_E_NOMEM, "a reservation was raised past what is free");
    l = (struct j_msg){.r = {MM_REQ_SET_LIMIT, sb, (MM_TREE_RESERVE + TREES_MORE) | (uint64_t)TREES_CEIL << 32,
                             MM_MAX_TASKS / 2u}};
    must(j_call(mm_root, &l, J_FOREVER), "call (mm)");
    check(l.r[0] == MM_OK, "SET_LIMIT refused limits that fit");
    go_on(&s, 1);
    serve(&s, 99);
    if (s.w->count != 2 || s.w->arg != 0) {
        j_puts("mm: trees: the steady client stopped at count ");
        j_putu(s.w->count);
        j_puts(", step ");
        j_putu(s.w->arg);
        j_puts("\n");
    }
    check(s.w->count == 2 && s.w->arg == 0, "the steady client was refused beside the bomb and the hogs");
    must(j_task_destroy(b.task), "task_destroy (bomb)");
    must(j_task_destroy(h1.task), "task_destroy (hog)");
    must(j_task_destroy(h2.task), "task_destroy (hog)");
    finish(&s); /* and the bomb's pending children with it, the pages back */
    j_puts("mm: trees ok\n");
}

/* The record of the one child the root has started. */
static unsigned the_kid(void)
{
    unsigned b = NRECS;
    for (unsigned i = 0; i < NRECS; i++) {
        if (recs[i].live && recs[i].kid) {
            check(b == NRECS, "the root started more than one child");
            b = i;
        }
    }
    check(b != NRECS, "the root didn't start the child");
    return b;
}

/* The root's own builder (Phase 7 step 7), for a task it made and handed to
 * mm with nothing in it: once a task, only an empty one; built, refusing
 * what a builder refuses, kept, run. cancel: cancelled part built instead,
 * the task then the root's to destroy. */
static void root_build(int cancel)
{
    uint64_t task = slot_new(), s = slot_new();
    for (unsigned i = 1; i < 6u; i++) {
        (void)slot_new(); /* s + 1 ... s + 5 (bt_run's) */
    }
    must(j_task_create(DONATION, task), "task_create (empty)");
    uint64_t at = MM_S_ROOT + nclients++;
    must(j_cap_give(mm_task, task, at, J_R_ALL), "cap_give (an empty task, to mm)");
    struct j_msg m = ask(MM_REQ_ADOPT, at);
    check(m.r[0] == MM_OK, "mm's ADOPT of an empty task failed");
    uint64_t badge = m.r[1];
    check(bt_req(mm_root, MM_REQ_BUILDER_DONE, badge, MM_CLONE_KEEP, 0, 0) == MM_E_STATE, "kept, with no builder");
    m = ask(MM_REQ_BUILDER, badge);
    check(m.r[0] == MM_OK && J_CAPS_COUNT(m.caps) == 1 && J_CAPS_SLOT(m.caps, 0) == rx0, "mm's BUILDER failed");
    uint64_t b = slot_new();
    must(j_cap_derive(rx0, b, J_R_SEND), "cap_derive (a builder)");
    must(j_cap_delete(rx0), "cap_delete (a builder, received)");
    m = ask(MM_REQ_BUILDER, badge);
    check(m.r[0] == MM_E_STATE && J_CAPS_COUNT(m.caps) == 0, "a second builder for one task");
    check(bt_req(mm_root, MM_REQ_BUILDER, 0, 0, 0, 0) == MM_E_RANGE &&
              bt_req(mm_root, MM_REQ_BUILDER, MM_MAX_TASKS + 1u, 0, 0, 0) == MM_E_RANGE &&
              bt_req(mm_root, MM_REQ_BUILDER, MM_MAX_TASKS, 0, 0, 0) == MM_E_STATE,
          "a builder for no task");
    uint64_t r = bt_build(b, 0x726f6f74u, 0);
    if (r == 0) {
        r = bt_refusals(b, (void *)(uintptr_t)(HOST_VIEW_VA - J_PAGE)); /* (nothing mapped there) */
    }
    if (r != 0) {
        j_puts("mm: the root's builder failed at step ");
        j_putu(r);
        j_puts("\n");
    }
    check(r == 0, "the root's builder failed");
    m = (struct j_msg){.r = {MM_REQ_BUILDER_DONE, badge, MM_CLONE_KEEP, 0}};
    must(j_call(mm_root, &m, J_FOREVER), "call (mm)");
    check(m.r[0] == MM_E_STATE, "a task not built was kept");
    if (!cancel) {
        check(bt_req(b, MM_REQ_BUILT, BT_ENTRY, BT_SP, 0, 0) == MM_OK && bt_dead(b), "BUILT failed");
    }
    m = (struct j_msg){.r = {MM_REQ_BUILDER_DONE, badge, cancel ? MM_CLONE_CANCEL : MM_CLONE_KEEP, 0}};
    must(j_call(mm_root, &m, J_FOREVER), "call (mm)");
    check(m.r[0] == MM_OK && bt_dead(b) && m.r[1] == (cancel ? 0 : BT_ENTRY) && m.r[2] == (cancel ? 0 : BT_SP),
          "mm's BUILDER_DONE failed");
    expect_mm(1, ANY_FREE, "mm's records with the root's built task are wrong");
    if (!cancel) {
        r = bt_run(task, s, BT_ENTRY, BT_SP, 0x726f6f74u);
        if (r != 0) {
            j_puts("mm: the built task failed at step ");
            j_putu(r);
            j_puts("\n");
        }
        check(r == 0, "the root's built task didn't run as it should");
    }
    must(j_ipc_buffer(0), "ipc_buffer (none)");
    must(j_task_destroy(task), "task_destroy (built)");
    must(j_cap_delete(task), "cap_delete (built)");
    must(j_cap_delete(b), "cap_delete (a builder)");
    finish_all();
}

/* Phase 7 step 7: a child made empty and built through its builder
 * (mmclient's MMC_BUILD says what is checked). At its mark the client has a
 * child it forked and one pending, part built, whose builder the first
 * holds too. The client goes: mm destroys the pending one and its builder
 * with it, and keeps the other, which can't build any more. */
static void test_build(void)
{
    struct worker k = client(MMC_BUILD);
    at_mark(&k, 1, "the building client failed");
    expect_mm(3, ANY_FREE, "mm's records with a child being built are wrong");
    expect_spaces(3, "a child being built has no space, or an earlier one's is left");
    unsigned b = the_kid();
    must(j_task_destroy(k.task), "task_destroy (the building client)");
    sweep();
    expect_mm(1, ANY_FREE, "the child being built wasn't destroyed with its parent, or more went");
    expect_spaces(1, "the child being built is left, or more went");
    struct work *bw = recs[b].w;
    check(kid_cmd(bw, MMC_C_BREQ, MM_REQ_PAGE, BT_DATA + 2u, MM_W) == MM_E_STATE &&
              kid_cmd(bw, MMC_C_BREQ, MM_REQ_BUILT, BT_ENTRY, BT_SP) == MM_E_STATE,
          "a builder outlived its child");
    (void)kid_cmd(bw, MMC_C_EXIT, 0, 0, 0);
    finish_all();
    root_build(0);
    root_build(1);
    root_build(0);
    j_puts("mm: build ok\n");
}

#ifdef MMC_FILES
/* Phase 7 step 7: a child built with its text and data from pagerd's files,
 * and one cancelled while a request on its builder waits for the pager
 * (mmclient's MMC_FBUILD), which the root hangs at the client's mark. */
static void test_build_files(void)
{
    struct pager g = pager_new(0, 0);
    next_pager_ep = g.ep;
    struct worker k = client(MMC_FBUILD);
    at_mark(&k, 1, "a child built from files failed");
    expect_mm(4, ANY_FREE, "mm's records with a child being built are wrong"); /* (the pager's too) */
    MMC_W(g.w, PGD_HANG) = 1;
    go_on(&k, 1);
    serve(&k, 99);
    if (k.w->count != 2 || k.w->arg != 0) {
        j_puts("mm: failed at step ");
        j_putu(k.w->arg);
        j_puts("\n");
    }
    check(k.w->count == 2 && k.w->arg == 0, "a child cancelled while its builder waited for a pager failed");
    must(j_task_destroy(k.task), "task_destroy (the building client)");
    for (unsigned i = 0; i < NRECS; i++) {
        rec_free(i);
    }
    sweep();
    pager_kill(&g);
    sweep();
    expect_mm_soon(0, POOL_PAGES, "a page wasn't given back with every task and the pager gone", WAIT_ROUNDS, SHORT_NS);
    expect_spaces(0, "a space is left");
    j_puts("mm: build from files ok\n");
}

/* Phase 7 step 6, item 2: a fork of file mappings, MAP_SHARED and
 * MAP_PRIVATE, of pagerd's files (mmclient's MMC_FFORK says what the two
 * tasks write and read). The root plays the pager's part between its marks:
 * a flush, and a truncation, while both map the file. Then the parent goes,
 * its second child still mapping the file, and the child goes on. */
static void test_fork_files(void)
{
    tmp_slot = slot_new();
    /* mm's counts of dirty pages lost, servers dead and write-backs refused
     * since it started: a second run starts after the first's pager died. */
    struct j_msg fs0 = ask(MM_REQ_FILE_STATUS, 0);
    struct pager g = pager_new(0, 0);
    next_pager_ep = g.ep;
    struct worker k = client(MMC_FFORK);
    at_mark(&k, 1, "a fork of file mappings failed");
    expect_mm(3, ANY_FREE, "mm's records after a fork of file mappings are wrong");
    uint64_t writes = MMC_W(g.w, PGD_N_WRITE);
    check(pager_cmd(&g, MM_REQ_PG_FLUSH, 1, 0, FF_N, 0) == MM_OK, "a flush of a file two tasks map was refused");
    check(MMC_W(g.w, PGD_N_WRITE) >= writes + 3u, "a flush didn't write back what parent and child wrote");
    uint64_t ev0 = ask(MM_REQ_FILE_STATUS, 0).r[1];
    go_on(&k, 1);
    at_mark(&k, 3, "parent or child lost what was flushed or evicted");
    uint64_t ev = ask(MM_REQ_FILE_STATUS, 0).r[1] - ev0;
    check(ev > 0, "nothing was evicted with more read than the tree may hold");
    uint64_t size = MMC_W(g.w, PGD_SIZE + 1u);
    MMC_W(g.w, PGD_SIZE + 1u) = FF_CUT * J_PAGE;
    check(pager_cmd(&g, MM_REQ_PG_SIZE, 1, FF_CUT * J_PAGE, 0, 0) == MM_OK, "PG_SIZE was refused");
    MMC_W(g.w, PGD_SIZE + 1u) = size;
    check(pager_cmd(&g, MM_REQ_PG_SIZE, 1, size, 0, 0) == MM_OK, "PG_SIZE was refused");
    expect_mm(3, ANY_FREE, "mm's records after a truncation under parent and child are wrong");
    go_on(&k, 3);
    at_mark(&k, 5, "the parent failed after the truncation, or its first child's end");
    expect_mm(3, ANY_FREE, "mm's records after a second fork of file mappings are wrong");
    unsigned b = NRECS, a = NRECS;
    for (unsigned i = 0; i < NRECS; i++) {
        if (recs[i].live && !recs[i].kid) {
            a = i;
        } else if (recs[i].live && j_task_set_fault(recs[i].task, J_SLOT_NONE) != J_E_GONE) {
            b = i; /* the second child (the first one's task is gone) */
        }
    }
    check(a != NRECS && b != NRECS, "the root has no record of the parent or its child");
    /* (0035) Two capabilities to one task the same identity, its child another. */
    uint64_t ia = j_cap_ident(recs[a].task), ib = j_cap_ident(recs[b].task);
    check(ia != 0 && ib != 0 && ia != ib && ia == j_cap_ident(k.task), "cap_read's identity of a task is wrong");

    must(j_task_destroy(k.task), "task_destroy (the parent)");
    sweep();
    expect_mm(2, ANY_FREE, "mm didn't forget the parent, or lost its child");
    struct work *bw = recs[b].w;
#define FF_AT(va, p, wd) ((va) + (p) * J_PAGE + (wd) * 8u)
    check(kid_cmd(bw, MMC_C_PEEK, FF_AT(FF_SVA, 2u, 8u), 0, 0) == FF_TAG(1, 0x22),
          "a child lost what its parent wrote to a shared mapping");
    check(kid_cmd(bw, MMC_C_PEEK, FF_AT(FF_PVA, 2u, 8u), 0, 0) == FF_TAG(1, 2),
          "a child lost a private copy when its parent went");
    check(kid_cmd(bw, MMC_C_PEEK, FF_AT(FF_SVA, 14u, 300u), 0, 0) == PGD_VAL(0u, 1u, 14u, 300u),
          "a child can't read its file when its parent has gone");
    (void)kid_cmd(bw, MMC_C_STORE, FF_AT(FF_SVA, 14u, 10u), FF_TAG(3, 14), 0);
    check(kid_cmd(bw, MMC_C_SYNC, FF_SVA / J_PAGE, FF_N, 0) == MM_OK, "a child's msync failed when its parent has gone");
    must(j_cap_mint(g.ep, tmp_slot, J_R_SEND, 2u), "cap_mint (file 1, to look)");
    static const struct {
        uint64_t page, word, want;
    } at[2] = {{2, 8, FF_TAG(1, 0x22)}, {14, 10, FF_TAG(3, 14)}};
    for (unsigned i = 0; i < 2; i++) {
        struct j_msg m = {.r = {PGD_REQ_PEEK, at[i].page, at[i].word, 0}};
        must(j_call(tmp_slot, &m, J_FOREVER), "call (the pager)");
        check(m.r[0] == MM_PGR_OK && m.r[1] == at[i].want, "a child's msync didn't reach the pager");
    }
    must(j_cap_delete(tmp_slot), "cap_delete (file 1)");
    (void)kid_cmd(bw, MMC_C_EXIT, 0, 0, 0);
    for (unsigned i = 0; i < NRECS; i++) {
        rec_free(i);
    }
    sweep();
    expect_mm(1, ANY_FREE, "mm didn't forget the child"); /* the pager's task */
    struct j_msg fs = ask(MM_REQ_FILE_STATUS, 0);
    check(fs.r[2] == fs0.r[2] && fs.r[3] == fs0.r[3], "a dirty page was lost, or a write-back failed");
    pager_kill(&g);
    sweep();
    expect_mm_soon(0, POOL_PAGES, "a page wasn't given back with every task and the pager gone", WAIT_ROUNDS, SHORT_NS);
    expect_spaces(0, "a space is left");
    j_puts("mm: fork of file mappings ok: ");
    j_putu(MMC_W(g.w, PGD_N_WRITE));
    j_puts(" pages written back, ");
    j_putu(ev);
    j_puts(" evicted\n");
}
#endif

/* 0023's amendment of 2026-12-25: mm collects a task when it dies. A
 * client makes an empty child (pending: MM_REQ_TASK_NEW, as an exec's new
 * task is until it is started) and gives it its capability to an endpoint
 * of the root's that has a no-senders binding; the client is killed. The
 * pending child, which only mm can destroy, now holds the badge's last
 * sender, as an exec's new task holds its process's port and descriptors.
 * The root sends mm nothing and waits on the binding: it must come, and
 * well within GONE_LIMIT. (When mm collected only at its next message it
 * never came: nothing here sends one.) */
#define GONE_LIMIT (2000u * J_MS)
#define GONE_BADGE 0x90eull
static void test_gone(void)
{
    uint64_t ep = slot_new();
    uint64_t n = slot_new();
    uint64_t nb = slot_new();
    uint64_t c = slot_new();
    must(j_obj_create(J_ENDPOINT, ep), "obj_create (gone: an endpoint)");
    must(j_obj_create(J_NOTIFICATION, n), "obj_create (gone: its no-senders)");
    must(j_cap_mint(n, nb, J_R_SEND, 1), "cap_mint (gone: no-senders)");
    must(j_bind_nosenders(ep, nb), "bind_nosenders (gone)");
    for (unsigned round = 0; round < 3u; round++) {
        struct worker k = client(MMC_HOLDER);
        must(j_cap_mint(ep, c, J_R_SEND | J_R_GRANT, GONE_BADGE + round), "cap_mint (gone: the client's)");
        must(j_cap_give(k.task, c, MMC_HOLD_SLOT, J_R_SEND | J_R_GRANT), "cap_give (gone: the client's)");
        must(j_cap_delete(c), "cap_delete (gone: the client's)");
        go_on(&k, 0); /* (it waits for the capability: aux 1) */
        /* The client and its pending child are mm's; from here to the
         * notification the root asks mm nothing. */
        for (unsigned i = 0; i < WAIT_ROUNDS && k.w->aux != 2; i++) {
            sleep_ns(SHORT_NS);
        }
        check(k.w->aux == 2 && k.w->arg == 0, "the holder client failed");
        uint64_t bits = 0;
        check(j_wait(n, 0, &bits) == J_E_TIMEOUT, "the badge's senders went while both tasks live");
        uint64_t t0, t1, cpus;
        must(j_clock(&t0, &cpus), "clock");
        must(j_task_destroy(k.task), "task_destroy (gone: the client)");
        uint64_t e = j_wait(n, GONE_LIMIT, &bits);
        must(j_clock(&t1, &cpus), "clock");
        if (e != J_OK) {
            j_puts("mm: gone: wait gave ");
            j_putu(e);
            j_puts(" after ");
            j_putu((t1 - t0) / 1000u);
            j_puts(" us\n");
        }
        check(e == J_OK && bits == 1, "a pending task outlived its maker: mm didn't collect at the death");
        uint64_t b = 0;
        check(j_nosenders_next(ep, &b) == J_OK && b == GONE_BADGE + round, "the no-senders badge is wrong");
        j_puts("mm: gone: a pending task destroyed ");
        j_putu((t1 - t0) / 1000u);
        j_puts(" us after its maker's death\n");
        finish_all();
    }
    j_puts("mm: a pending task goes with its maker at once ok\n");
}

#ifdef MMROOT_KILLLOOP
/* 0023's amendment of 2026-12-25, its bound: collection is paid by mm's
 * watcher, on its whole period at priority 200, not by whoever made the
 * task. A tree that clones and kills as fast as it can must leave tasks of
 * other trees, at a lower priority, making progress: deaths come no faster
 * than tasks are made, which the maker pays for. Two other tasks at
 * priority 50, each its own tree: one that only computes (MMC_SPINNER) and
 * one that also asks mm and faults (MMC_PROGRESS). They are measured with
 * no loop, then beside the loop at priority 100 with 2 ms in every 10 (on
 * any number of CPUs), then, where each of the three can have a CPU (4),
 * beside the loop with its whole period. The bounds are from the measured
 * ratios (docs/phase7-plan.md, step 7's Progress, 2026-12-25). */
#define KL_MS 400u
/* Percent of its progress with no loop that each task must keep: about
 * half the lowest of 30 boots each way (2026-12-25; 1, 2 and 4 CPUs, KVM
 * and emulated). Measured: computing 72 to 114 percent whatever the loop's
 * budget; asking mm 20 to 69 beside the loop at 2 ms in 10 (before the
 * amendment 0 to 55: the loop's budget ran out inside mm's collection, and
 * mm stood until its next period); beside the loop with its whole period,
 * 4 CPUs, 18 to 20 emulated and 4 to 5 under KVM (before: 20 to 22 and 7).
 * That last one is not collection's cost but mm's one thread, which a
 * caller at priority 100 that never pauses keeps from one at 50: the
 * bound there says only that it is not starved. */
#define KL_BUDGET_SPIN 50u
#define KL_BUDGET_MM 10u
#define KL_WHOLE_SPIN 50u
#define KL_WHOLE_MM 2u
struct kl {
    uint64_t spin, mm, kills;
};

static struct kl kl_measure(struct worker *sp, struct worker *pr, struct worker *loop)
{
    struct kl a = {MMC_W(sp->w, MMC_RES), MMC_W(pr->w, MMC_RES), loop != 0 ? MMC_W(loop->w, MMC_RES) : 0};
    sleep_ns(KL_MS * J_MS);
    struct kl b = {MMC_W(sp->w, MMC_RES), MMC_W(pr->w, MMC_RES), loop != 0 ? MMC_W(loop->w, MMC_RES) : 0};
    return (struct kl){b.spin - a.spin, b.mm - a.mm, b.kills - a.kills};
}

static void kl_say(const char *what, const char *who, uint64_t alone, uint64_t beside, uint64_t kills)
{
    j_puts("mm: kill loop: ");
    j_puts(what);
    j_puts(": ");
    j_puts(who);
    j_puts(" ");
    j_putu(beside);
    j_puts(" rounds beside ");
    j_putu(kills);
    j_puts(" kills, ");
    j_putu(alone);
    j_puts(" without: ");
    j_putu(alone != 0 ? beside * 100u / alone : 0);
    j_puts(" percent\n");
}

/* One loop with this budget beside the two: each must keep `spin_pc` and
 * `mm_pc` percent of what it did without. */
static void kl_beside(const char *what, uint64_t budget, struct worker *sp, struct worker *pr, struct kl alone,
                      uint64_t spin_pc, uint64_t mm_pc)
{
    next_budget = budget;
    struct worker l = client(MMC_KILLLOOP);
    sleep_ns(50u * J_MS);
    struct kl b = kl_measure(sp, pr, &l);
    kl_say(what, "computing", alone.spin, b.spin, b.kills);
    kl_say(what, "asking mm", alone.mm, b.mm, b.kills);
    check(l.w->count == 1 && l.w->arg == 0 && sp->w->count == 1 && sp->w->arg == 0 && pr->w->count == 1 &&
              pr->w->arg == 0,
          "the loop or another task ended");
    check(b.kills > 10u, "the loop killed nothing");
    check(b.spin * 100u >= alone.spin * spin_pc, "a tree's kill loop took the time of another tree's task");
    check(b.mm * 100u >= alone.mm * mm_pc, "a tree's kill loop kept another tree's task from mm");
    must(j_task_destroy(l.task), "task_destroy (the loop)");
    sweep();
    expect_mm_soon(2, ANY_FREE, "the loop's tasks are left", 200, SHORT_NS);
}

static void test_killloop(void)
{
    uint64_t ns, cpus;
    must(j_clock(&ns, &cpus), "clock");
    next_prio = 50u;
    struct worker sp = client(MMC_SPINNER);
    next_prio = 50u;
    struct worker pr = client(MMC_PROGRESS);
    sleep_ns(50u * J_MS);
    struct kl alone = kl_measure(&sp, &pr, 0);
    check(alone.spin > 100u && alone.mm > 100u && sp.w->arg == 0 && pr.w->arg == 0,
          "the tasks with no loop made no progress");
    kl_beside("2 ms in 10", 2 * J_MS, &sp, &pr, alone, KL_BUDGET_SPIN, KL_BUDGET_MM);
    if (cpus >= 4) {
        kl_beside("whole period", 10 * J_MS, &sp, &pr, alone, KL_WHOLE_SPIN, KL_WHOLE_MM);
    }
    must(j_task_destroy(sp.task), "task_destroy (the computing task)");
    must(j_task_destroy(pr.task), "task_destroy (the task asking mm)");
    finish_all();
    j_puts("mm: kill loop ok\n");
}
#endif /* MMROOT_KILLLOOP */

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free)
{
    ld_init(pool_first, pool_n, mod_first, first_free);
    if (nmods < 2) {
        die("needs two modules: mm, mmclient");
    }
    test_init();
    host_init();
    start_mm();
    must(j_debug_counters(&base), "debug_counters");
    expect_status(0, "a fresh mm isn't empty");
#ifdef MMROOT_GONE
    test_gone();
    j_puts("mm: all ok\n");
    j_exit(0);
#endif
#ifdef MMROOT_KILLLOOP
    test_killloop();
    j_puts("mm: all ok\n");
    j_exit(0);
#endif
#ifdef MMC_FILES
    if (nmods < 3) {
        die("needs three modules: mm, mmclient, pagerd");
    }
    test_fork_files();
    test_fork_files(); /* again: every index, slot and page used a second time */
    test_build_files();
    test_build_files();
    test_basic();
    j_puts("mm: all ok\n");
    j_exit(0);
#endif
    test_basic();
    test_ended(MMC_RO_WRITE, "read-only write");
    test_ended(MMC_OUTSIDE, "outside");
    test_ended(MMC_GUARD, "guard page");
    pass_ep = slot_new();
    must(j_obj_create(J_ENDPOINT, pass_ep), "obj_create (exception handler)");
    test_passed();
    test_hung();
    test_fork();
    test_share();
    test_clone_full();
    test_orphan();
    test_quota();
    test_region();
    test_build();
    test_trees();
    test_gone();
    /* Again, so that badges and table runs are used a second time. */
    test_basic();
    j_puts("mm: all ok\n");
    j_exit(0);
}
