/* SPDX-License-Identifier: GPL-3.0-only */
/* pageroot - the stress test of mm's file pages on the real kernel (Phase 6
 * step 6; decision 0033, the plan's choice 9). Module 0 is mm, module 1
 * pagerd (the synthetic pager), module 2 mmclient.
 *
 * It starts mm as mmroot does, then synthetic pagers (pagerd), each a task
 * of its own with its own endpoint (the root keeps a send capability to
 * mint each file's pager capability from: the io_map a file server would
 * answer), and clients (mmclient's file roles) that map the pagers' files
 * through mm, private and shared, with several threads on the same and
 * different pages, write, msync, and check what they read against what the
 * pager and a second mapping see. mm's pool is small enough that the files
 * don't fit it: eviction. The root is every client's exception handler: a
 * fault mm passes on comes here and is resumed past the access with RAX =
 * FW_MARK | its code, so a client counts it and goes on.
 *
 * Then libpager's write_lock (Phase 6 step 7, item 5): a pager whose reads
 * of one file say MM_PGR_WRITABLE, shared writes by several threads with no
 * PG_UNLOCK reaching that file while another file of it still asks, its
 * pages evicted and read again with the flag.
 *
 * Then the faults: a pager's injected error, a file's end, its size
 * changed by the pager (PG_SIZE), its sync and flush; a recursive pager
 * whose page-in faults on another of its own files through its own mapping
 * (ext2fs's shape: it must finish); a pager that hangs while the other's
 * files are served throughout, then killed; a pager killed mid-run (the
 * pages mm has cached still served, the others SIGBUS/BUS_OBJERR); a pager
 * that dies by itself in the middle of a client's reads. After each, mm's
 * records sound, and at the end it serves nothing and has every page. */
#define TEST_NAME "page"
#include "../lib/testroot.h"
#include "../lib/mmhost.h"

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free);

#define MOD_PAGERD 1u
#define MOD_CLIENT 2u
#define PASS_SLOT 14u    /* a client's slot for its exception handler (the root) */
#define CLIENT_PRIO 100u
#define PAGER_PRIO 120u
#define SHORT_NS (5u * J_MS)
#ifndef PAGE_WAIT_ROUNDS
#define PAGE_WAIT_ROUNDS 12000u /* 60 s of SHORT_NS */
#endif
#define FPAGES 64u       /* each file's pages, but the large ones' and file 5 */
#define BIG_PAGES 200u   /* the eviction test's files: two of them don't fit the pool */
#define FILE5_BYTES (6u * J_PAGE + 2048u)

static unsigned nclients;
static uint64_t t_last; /* the kernel's clock at the last test's end */

/* How long the test just ended took, after its line: " (N ms)". */
static void took(void)
{
    uint64_t ns, cpus;
    (void)j_clock(&ns, &cpus);
    j_puts("page: (");
    j_putu((ns - t_last) / J_MS);
    j_puts(" ms)\n");
    t_last = ns;
}
static uint64_t pass_ep, pass_th;
static uint64_t passes, pass_objerr, pass_adrerr, pass_other;

/* ---- pagers ---- */

struct pager {
    uint64_t task, ep; /* the root's capabilities: its task, and SEND | GRANT to its endpoint */
    uint64_t thread[PGD_THREADS + 1u], sc[PGD_THREADS + 1u];
    struct work *w;
    int live;
};

static uint64_t tmp_slot;

/* A pager with id `id`, its files' sizes set (all FPAGES pages, file 5
 * FILE5_BYTES, files 2 and 3 BIG_PAGES), served by mm (adopted, so it may
 * map files itself), its threads running once `cfg` has set its words. */
static struct pager pager_new(uint64_t id, void (*cfg)(struct work *))
{
    struct pager g;
    g.task = slot_new();
    uint64_t ep = slot_new();
    g.ep = slot_new();
    must(j_obj_create(J_ENDPOINT, ep), "obj_create (a pager's endpoint)");
    uint64_t entry = ld_load(MOD_PAGERD, g.task);
    uint64_t f = page_alloc();
    uint64_t va = ROOT_WORK_VA + nworkers++ * J_PAGE;
    must(j_map(f, J_ROOT_SELF, va / J_PAGE, J_MAP_W), "map (a pager's work page, here)");
    g.w = (struct work *)(uintptr_t)va;
    for (unsigned i = 0; i < J_PAGE / 8u; i++) {
        ((volatile uint64_t *)g.w)[i] = 0;
    }
    must(j_map(f, g.task, WORK_VA / J_PAGE, J_MAP_W), "map (a pager's work page)");
    MMC_W(g.w, PGD_ID) = id;
    for (unsigned i = 0; i < PGD_FILES; i++) {
        MMC_W(g.w, PGD_SIZE + i) = (uint64_t)(i == 2u || i == 3u ? BIG_PAGES : FPAGES) * J_PAGE;
    }
    MMC_W(g.w, PGD_SIZE + 5u) = FILE5_BYTES;
    if (cfg != 0) {
        cfg(g.w);
    }
    /* Its endpoint is its alone: when it goes, the endpoint dies (I5). */
    must(j_cap_give(g.task, ep, PGD_EP_SLOT, J_R_ALL), "cap_give (a pager's endpoint)");
    must(j_cap_derive(ep, g.ep, J_R_SEND | J_R_GRANT), "cap_derive (a pager's endpoint)");
    must(j_cap_delete(ep), "cap_delete (a pager's endpoint)");
    must(j_cap_give(g.task, g.task, PGD_SELF_SLOT, J_R_CONTROL), "cap_give (a pager's own task)");
    if (MMC_W(g.w, PGD_REC_FILE) != 0) {
        must(j_cap_mint(g.ep, tmp_slot, J_R_SEND | J_R_GRANT, MMC_W(g.w, PGD_REC_SRC) + 1u),
             "cap_mint (a pager's own file)");
        must(j_cap_give(g.task, tmp_slot, PGD_REC_SLOT, J_R_SEND | J_R_GRANT), "cap_give (a pager's own file)");
        must(j_cap_delete(tmp_slot), "cap_delete (a pager's own file)");
    }
    uint64_t at = MM_S_ROOT + nclients++;
    must(j_cap_give(mm_task, g.task, at, J_R_ALL), "cap_give (a pager, to mm)");
    struct j_msg r = ask(MM_REQ_ADOPT, at);
    check(r.r[0] == MM_OK, "mm's ADOPT of a pager failed");
    tree_unlimited(r.r[1]);
    for (unsigned i = 0; i <= PGD_THREADS; i++) {
        uint64_t top = CHILD_LO - i * FW_STACK_STEP;
        if (i != 0) {
            ld_stack(g.task, top);
        }
        g.thread[i] = slot_new();
        g.sc[i] = slot_new();
        must(j_thread_spawn(g.task, g.thread[i], entry, top), "thread_spawn (a pager)");
        must(j_sc_create(g.sc[i], PAGER_PRIO, 10 * J_MS, 10 * J_MS), "sc_create (a pager)");
        must(j_sc_bind(g.sc[i], g.thread[i]), "sc_bind (a pager)");
    }
    for (unsigned i = 0; i < PAGE_WAIT_ROUNDS && MMC_W(g.w, PGD_READY) < PGD_THREADS; i++) {
        sleep_ns(SHORT_NS);
    }
    check(MMC_W(g.w, PGD_READY) == PGD_THREADS, "a pager's threads didn't start");
    g.live = 1;
    return g;
}

/* Kill it: its task destroyed (E_GONE if it did that itself), and every
 * capability of the root's to it let go. */
static void pager_kill(struct pager *g)
{
    (void)j_task_destroy(g->task);
    for (unsigned i = 0; i <= PGD_THREADS; i++) {
        (void)j_cap_delete(g->thread[i]);
        (void)j_cap_delete(g->sc[i]);
    }
    (void)j_cap_delete(g->task);
    (void)j_cap_delete(g->ep);
    g->live = 0;
}

/* A request of the pager's to mm (MM_REQ_PG_*), on file f's capability:
 * its result. */
static uint64_t pager_cmd(struct pager *g, uint64_t op, uint64_t f, uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t seq = MMC_W(g->w, PGD_CMD_SEQ) + 1u;
    MMC_W(g->w, PGD_CMD_OP) = op;
    MMC_W(g->w, PGD_CMD_F) = f;
    MMC_W(g->w, PGD_CMD_A) = a;
    MMC_W(g->w, PGD_CMD_B) = b;
    MMC_W(g->w, PGD_CMD_C) = c;
    MMC_W(g->w, PGD_CMD_SEQ) = seq;
    for (unsigned i = 0; i < PAGE_WAIT_ROUNDS && MMC_W(g->w, PGD_CMD_ACK) != seq; i++) {
        sleep_ns(SHORT_NS);
    }
    check(MMC_W(g->w, PGD_CMD_ACK) == seq, "a pager's request to mm got no answer");
    return MMC_W(g->w, PGD_CMD_RES);
}

/* ---- the root as exception handler ---- */

/* A fault mm passed on, if one comes within ns: resumed past the access
 * (mmc_load and mmc_store are 3 bytes) with RAX = FW_MARK | the code. */
static int handle_pass(uint64_t ns)
{
    struct j_msg m = {0};
    if (j_recv(pass_ep, &m, ns) != J_OK) {
        return 0;
    }
    uint64_t code = J_FAULT_CODE(m.r[0]);
    passes++;
    pass_objerr += code == J_BUS_OBJERR;
    pass_adrerr += code == J_BUS_ADRERR;
    pass_other += code != J_BUS_OBJERR && code != J_BUS_ADRERR;
    struct j_thread_regs regs;
    struct j_msg out = {.r = {1u}}; /* ended, if it can't be resumed */
    if ((m.r[0] & J_FAULT_PASSED) != 0 && J_CAPS_COUNT(m.caps) == 1 &&
        j_thread_read_regs(pass_th, &regs) == J_OK) {
        regs.pc += MMC_PASS_INSN;
        regs.r[J_RAX] = FW_MARK | code;
        if (j_thread_write_regs(pass_th, &regs) == J_OK) {
            out.r[0] = J_FAULT_RESUME;
        }
    }
    (void)j_reply(&out);
    (void)j_cap_delete(pass_th);
    return 1;
}

/* Sleep about ns, handling the passed faults that come meanwhile. */
static void pump(uint64_t ns)
{
    for (uint64_t left = ns; left > 0;) {
        uint64_t step = left < SHORT_NS ? left : SHORT_NS;
        (void)handle_pass(step);
        left -= step; /* (a pass handled counts as a step: never longer than asked, much) */
    }
}

/* ---- clients ---- */

/* A second pager capability for the next client (FW_CAP_SLOT + 1), its
 * badge; 0: none. */
static uint64_t next_second_file;

struct client {
    struct worker k;
    uint64_t thread[FW_MAX_THREADS], sc[FW_MAX_THREADS];
    unsigned threads;
};

/* A client in role over pager g's file f (the capability writable if w),
 * its words set by cfg, with `threads` threads, running. */
static struct client client_new(uint64_t role, struct pager *g, uint64_t f, int writable, unsigned threads,
                                void (*cfg)(struct work *))
{
    struct client c;
    struct worker *k = &c.k;
    c.threads = threads;
    k->task = slot_new();
    k->thread = slot_new();
    k->sc = slot_new();
    uint64_t entry = ld_load(MOD_CLIENT, k->task);
    uint64_t fr = page_alloc();
    uint64_t va = ROOT_WORK_VA + nworkers++ * J_PAGE;
    must(j_map(fr, J_ROOT_SELF, va / J_PAGE, J_MAP_W), "map (work page, here)");
    k->w = (struct work *)(uintptr_t)va;
    for (unsigned i = 0; i < J_PAGE / 8u; i++) {
        ((volatile uint64_t *)k->w)[i] = 0;
    }
    k->w->role = role;
    MMC_W(k->w, FW_THREADS) = threads;
    MMC_W(k->w, FW_ROUNDS) = 1;
    MMC_W(k->w, FW_SID) = MMC_W(g->w, PGD_ID);
    MMC_W(k->w, FW_FILE) = f;
    MMC_W(k->w, FW_VA) = MMC_VA;
    MMC_W(k->w, FW_VA2) = MMC_VA + 0x1000000ull;
    MMC_W(k->w, FW_VA3) = MMC_VA + 0x2000000ull;
    MMC_W(k->w, FW_PAGES) = FPAGES;
    if (cfg != 0) {
        cfg(k->w);
    }
    must(j_map(fr, k->task, WORK_VA / J_PAGE, J_MAP_W), "map (work page, client)");
    must(j_cap_mint(g->ep, tmp_slot, J_R_SEND | J_R_GRANT, (f + 1u) | (writable ? MM_PAGER_W : 0)),
         "cap_mint (a pager capability)");
    must(j_cap_give(k->task, tmp_slot, FW_CAP_SLOT, J_R_SEND | J_R_GRANT), "cap_give (a pager capability)");
    must(j_cap_delete(tmp_slot), "cap_delete (a pager capability)");
    if (next_second_file != 0) {
        must(j_cap_mint(g->ep, tmp_slot, J_R_SEND | J_R_GRANT, next_second_file), "cap_mint (a second file)");
        must(j_cap_give(k->task, tmp_slot, FW_CAP_SLOT + 1u, J_R_SEND | J_R_GRANT), "cap_give (a second file)");
        must(j_cap_delete(tmp_slot), "cap_delete (a second file)");
        next_second_file = 0;
    }
    uint64_t at = MM_S_ROOT + nclients++;
    check(at < MM_S_CHILD, "more clients than mm's slots for the root's tasks");
    must(j_cap_give(mm_task, k->task, at, J_R_ALL), "cap_give (client, to mm)");
    struct j_msg r = ask(MM_REQ_ADOPT, at);
    check(r.r[0] == MM_OK, "mm's ADOPT of a client failed");
    tree_unlimited(r.r[1]);
    if (MMC_W(k->w, FW_FORGE) != 0) {
        /* A capability to mm with this task's own badge, as its MM_SLOT's but
         * with GRANT, for the PG_HELLO it forges (0033's amendment). */
        must(j_cap_mint(mm_ep, tmp_slot, J_R_SEND | J_R_GRANT, r.r[1]), "cap_mint (a task's capability to mm)");
        must(j_cap_give(k->task, tmp_slot, FW_MMTASK_SLOT, J_R_SEND | J_R_GRANT), "cap_give (a task's capability to mm)");
        must(j_cap_delete(tmp_slot), "cap_delete (a task's capability to mm)");
    }
    must(j_cap_mint(pass_ep, tmp_slot, J_R_SEND | J_R_GRANT, at), "cap_mint (exception handler)");
    must(j_cap_give(k->task, tmp_slot, PASS_SLOT, J_R_SEND), "cap_give (exception handler)");
    must(j_cap_delete(tmp_slot), "cap_delete (exception handler)");
    must(j_task_set_fault(k->task, PASS_SLOT), "task_set_fault (a client)");
    for (unsigned i = 1; i < threads; i++) {
        ld_stack(k->task, CHILD_LO - i * FW_STACK_STEP);
    }
    must(j_thread_spawn(k->task, k->thread, entry, CHILD_LO), "thread_spawn (client)");
    worker_run(k, CLIENT_PRIO, 10 * J_MS, 10 * J_MS);
    for (unsigned i = 1; i < threads; i++) {
        c.thread[i] = slot_new();
        c.sc[i] = slot_new();
        must(j_thread_spawn(k->task, c.thread[i], entry, CHILD_LO - i * FW_STACK_STEP), "thread_spawn (a client's)");
        must(j_sc_create(c.sc[i], CLIENT_PRIO, 10 * J_MS, 10 * J_MS), "sc_create (a client's)");
        must(j_sc_bind(c.sc[i], c.thread[i]), "sc_bind (a client's)");
    }
    return c;
}

/* Wait (handling passed faults) until the client is done, or `rounds` of
 * SHORT_NS: 1 if it is. */
static int client_wait(struct client *c, unsigned rounds)
{
    for (unsigned i = 0; i < rounds && c->k.w->count != 2; i++) {
        pump(SHORT_NS);
    }
    return c->k.w->count == 2;
}

static void client_report(const char *what, struct client *c)
{
    struct work *w = c->k.w;
    j_puts("page: ");
    j_puts(what);
    j_puts(": count ");
    j_putu(w->count);
    j_puts(", step ");
    j_putu(w->arg);
    j_puts(", words ok ");
    j_putu(MMC_W(w, FW_OK));
    j_puts(", wrong ");
    j_putu(MMC_W(w, FW_BAD));
    j_puts(", passed ");
    j_putu(MMC_W(w, FW_PASSED));
    if (MMC_W(w, FW_BAD) != 0) {
        j_puts(" (first: wanted ");
        j_putu(MMC_W(w, FW_FIRST_BAD));
        j_puts(", read ");
        j_putu(MMC_W(w, FW_FIRST_VAL));
        j_puts(")");
    }
    j_puts("\n");
}

static void client_end(struct client *c)
{
    (void)j_task_destroy(c->k.task);
    for (unsigned i = 1; i < c->threads; i++) {
        (void)j_cap_delete(c->thread[i]);
        (void)j_cap_delete(c->sc[i]);
    }
    (void)j_cap_delete(c->k.thread);
    (void)j_cap_delete(c->k.sc);
    (void)j_cap_delete(c->k.task);
}

/* A client run to its end, which must be clean: no word wrong, none passed. */
static void client_done(struct client *c, const char *what)
{
    int done = client_wait(c, PAGE_WAIT_ROUNDS);
    if (!done || c->k.w->arg != 0 || MMC_W(c->k.w, FW_BAD) != 0 || MMC_W(c->k.w, FW_PASSED) != 0) {
        client_report(what, c);
        check(0, what);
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

/* mm's records sound, and serving `tasks`. */
static void mm_sound(uint64_t tasks, const char *what)
{
    sweep();
    struct j_msg r = ask(MM_REQ_STATUS, 0);
    if (r.r[0] != MM_OK || r.r[3] != 0 || r.r[1] != tasks) {
        j_puts("page: mm serves ");
        j_putu(r.r[1]);
        j_puts(" tasks, free ");
        j_putu(r.r[2]);
        j_puts(", faults in its records ");
        j_putu(r.r[3]);
        j_puts("\n");
        check(0, what);
    }
}

static struct j_msg file_status(void)
{
    struct j_msg r = ask(MM_REQ_FILE_STATUS, 0);
    check(r.r[0] == MM_OK, "mm's FILE_STATUS failed");
    return r;
}

/* ---- the tests ---- */

static struct pager A, B;

static void cfg_read4(struct work *w)
{
    MMC_W(w, FW_ROUNDS) = 2;
    MMC_W(w, FW_FORGE) = 1;
}

/* Only mm may page (0033's amendment of 2026-11-29): the client's own
 * PG_READ and PG_WRITE through its pager capability (read-only or
 * writable) refused, the page unchanged at the pager; its PG_HELLO with a
 * capability to mm badged for its task, and with its pager capability,
 * refused too, mm's capabilities kept (the role that follows reads the
 * file through mm). */
static void forge_check(struct client *c, uint64_t refused0, uint64_t hrefused0, const char *what)
{
    struct work *w = c->k.w;
    if (w->arg != 0 || MMC_W(A.w, PGD_N_REFUSED) - refused0 != 2u || MMC_W(A.w, PGD_N_HREFUSED) - hrefused0 != 2u) {
        j_puts("page: ");
        j_puts(what);
        j_puts(": step ");
        j_putu(w->arg);
        j_puts(", read ");
        j_putu(MMC_W(w, FW_FORGE_READ));
        j_puts(", write ");
        j_putu(MMC_W(w, FW_FORGE_WRITE));
        j_puts(", hello (task's) ");
        j_putu(MMC_W(w, FW_FORGE_HELLO_TASK));
        j_puts(", hello (pager's) ");
        j_putu(MMC_W(w, FW_FORGE_HELLO_PAGER));
        j_puts(", refused ");
        j_putu(MMC_W(A.w, PGD_N_REFUSED) - refused0);
        j_puts(" + ");
        j_putu(MMC_W(A.w, PGD_N_HREFUSED) - hrefused0);
        j_puts("\n");
        check(0, what);
    }
}

/* Four threads read one private mapping, each from its own place, twice;
 * first, thread 0's forged requests through the read-only capability. */
static void test_read(void)
{
    uint64_t refused = MMC_W(A.w, PGD_N_REFUSED), hrefused = MMC_W(A.w, PGD_N_HREFUSED);
    struct client c = client_new(MMC_FREAD, &A, 0, 0, 4, cfg_read4);
    int done = client_wait(&c, PAGE_WAIT_ROUNDS);
    check(done, "a private read didn't finish");
    forge_check(&c, refused, hrefused, "a client's own requests to the pager (read-only capability) weren't refused");
    client_done(&c, "a private read failed");
    check(MMC_W(c.k.w, FW_OK) == 4u * 2u * FPAGES * 3u, "a private read didn't read every word");
    client_end(&c);
    mm_sound(2, "mm's records after a private read are wrong");
    j_puts("page: a client's PG_READ, PG_WRITE and PG_HELLO refused (read-only capability) ok\n");
    j_puts("page: private read ok\n");
}

static void cfg_shared(struct work *w)
{
    MMC_W(w, FW_ROUNDS) = 3;
    MMC_W(w, FW_PAGES) = 32;
}

static void cfg_shared_forge(struct work *w)
{
    cfg_shared(w);
    MMC_W(w, FW_FORGE) = 1;
}

/* Four threads write one shared mapping, each its own word of every page
 * and all of them one word; msync; at the pager, through a second mapping;
 * and a private mapping's write reaches neither. */
static void test_shared(void)
{
    uint64_t writes = MMC_W(A.w, PGD_N_WRITE);
    uint64_t refused = MMC_W(A.w, PGD_N_REFUSED), hrefused = MMC_W(A.w, PGD_N_HREFUSED);
    struct client c = client_new(MMC_FSHARED, &A, 1, 1, 4, cfg_shared_forge);
    check(client_wait(&c, PAGE_WAIT_ROUNDS), "a shared mapping's client didn't finish");
    forge_check(&c, refused, hrefused, "a client's own requests to the pager (writable capability) weren't refused");
    j_puts("page: a client's PG_READ, PG_WRITE and PG_HELLO refused (writable capability) ok\n");
    client_done(&c, "a shared mapping's writes didn't reach the pager");
    check(MMC_W(A.w, PGD_N_WRITE) - writes >= 32u, "msync wrote fewer pages than were written");
    check(MMC_W(A.w, PGD_N_UNLOCK) >= 32u, "a shared page was written without PG_UNLOCK");
    client_end(&c);
    mm_sound(2, "mm's records after a shared mapping are wrong");
    j_puts("page: shared write and msync ok\n");
}

static void cfg_probe10(struct work *w)
{
    MMC_W(w, FW_PAGES) = 10;
}

/* Probe file 5 of A: which pages come, which pass, and with what. */
static void probe5(uint64_t ok_below, const char *what)
{
    struct client c = client_new(MMC_FPROBE, &A, 5, 0, 1, cfg_probe10);
    check(client_wait(&c, PAGE_WAIT_ROUNDS) && c.k.w->arg == 0, what);
    for (uint64_t p = 0; p < 10; p++) {
        uint64_t v = MMC_W(c.k.w, FW_RES + p);
        uint64_t want = p >= ok_below                                       ? (FW_MARK | J_BUS_ADRERR)
                        : MMC_W(A.w, PGD_ERR_FILE) == 6u && MMC_W(A.w, PGD_ERR_PAGE) == p ? (FW_MARK | J_BUS_OBJERR)
                                                                            : PGD_VAL(0u, 5u, p, 0u);
        if (v != want) {
            j_puts("page: file 5 page ");
            j_putu(p);
            j_puts(" read ");
            j_putu(v);
            j_puts(", wanted ");
            j_putu(want);
            j_puts("\n");
            check(0, what);
        }
    }
    client_end(&c);
}

/* Injected: an error at a page (BUS_OBJERR), the file's end (BUS_ADRERR
 * past it); the pager's own requests: PG_SIZE shrinking the file, PG_SYNC
 * and PG_FLUSH of file 1 (the shared test's, its writes kept). */
static void test_inject(void)
{
    MMC_W(A.w, PGD_ERR_FILE) = 6u;
    MMC_W(A.w, PGD_ERR_PAGE) = 3u;
    probe5(7, "an injected error or a file's end wasn't passed as it should be");
    MMC_W(A.w, PGD_ERR_FILE) = 0;
    /* (file 5's pages but 3 are cached now; PG_SIZE drops those past 2) */
    MMC_W(A.w, PGD_SIZE + 5u) = 2u * J_PAGE;
    check(pager_cmd(&A, MM_REQ_PG_SIZE, 5, 2u * J_PAGE, 0, 0) == MM_OK, "PG_SIZE was refused");
    probe5(2, "a file shrunk by PG_SIZE was served past its end");
    check(pager_cmd(&A, MM_REQ_PG_SYNC, 1, 0, 32, 0) == MM_OK, "PG_SYNC was refused");
    check(pager_cmd(&A, MM_REQ_PG_FLUSH, 1, 0, 32, 0) == MM_OK, "PG_FLUSH was refused");
    check(pager_cmd(&A, MM_REQ_PG_SIZE, 7, 0, 0, 0) != MM_OK, "a request on a file mm doesn't have was taken");
    mm_sound(2, "mm's records after the injections are wrong");
    j_puts("page: injected errors, a file's end, PG_SIZE, PG_SYNC and PG_FLUSH ok\n");
}

static void cfg_big(struct work *w)
{
    MMC_W(w, FW_PAGES) = BIG_PAGES;
    MMC_W(w, FW_ROUNDS) = 2;
}

static void cfg_shared_small(struct work *w)
{
    MMC_W(w, FW_PAGES) = 24;
    MMC_W(w, FW_ROUNDS) = 2;
}

/* Two readers of files that don't fit the pool together, a slow pager's
 * among them, and a writer of a shared mapping, at once: eviction, clean
 * pages dropped and dirty ones written back first, every word still right. */
static void test_evict(void)
{
    MMC_W(B.w, PGD_DELAY) = 200000u; /* 0.2 ms a page */
    uint64_t ev0 = file_status().r[1];
    struct client r1 = client_new(MMC_FREAD, &A, 2, 0, 3, cfg_big);
    struct client r2 = client_new(MMC_FREAD, &B, 3, 0, 3, cfg_big);
    struct client s1 = client_new(MMC_FSHARED, &B, 1, 1, 2, cfg_shared_small);
    client_done(&r1, "a reader under eviction failed");
    client_done(&r2, "a reader of a slow pager under eviction failed");
    client_done(&s1, "a shared writer under eviction failed");
    struct j_msg st = file_status();
    j_puts("page: eviction: ");
    j_putu(st.r[1] - ev0);
    j_puts(" pages evicted, ");
    j_putu(MMC_W(A.w, PGD_N_READ) + MMC_W(B.w, PGD_N_READ));
    j_puts(" pages read so far\n");
    check(st.r[1] > ev0, "nothing was evicted with files larger than the pool");
    check(MMC_W(A.w, PGD_N_EVICT) + MMC_W(B.w, PGD_N_EVICT) > 0, "no PG_EVICTED notice reached a pager");
    MMC_W(B.w, PGD_DELAY) = 0;
    client_end(&r1);
    client_end(&r2);
    client_end(&s1);
    mm_sound(2, "mm's records after eviction are wrong");
    j_puts("page: eviction under load ok\n");
}

/* File 1's writer beside file 0's: 16 pages, so the two files' 32 + 16
 * written pages fit pagerd's store (STORE, 48) at the msyncs. */
static void cfg_wl_small(struct work *w)
{
    MMC_W(w, FW_PAGES) = 16;
    MMC_W(w, FW_ROUNDS) = 2;
}

static void cfg_wl(struct work *w)
{
    MMC_W(w, PGD_WRITABLE) = 1u; /* file 0's reads say MM_PGR_WRITABLE; file 1's don't */
}

/* libpager's write_lock (Phase 6 step 7, item 5), on a pager of its own (id
 * 4): four threads write a shared mapping of file 0, read writable, and two
 * one of file 1, not, at once; msync, each word checked at the pager and
 * through a second mapping (mmclient's MMC_FSHARED). File 0 gets no
 * PG_UNLOCK, file 1 one a page at least. Then readers of its two large
 * files evict everything (the write-back cleared the flag of every cached
 * page: a page left would ask PG_UNLOCK), and file 0 is written again: each
 * page read again with the flag, still no PG_UNLOCK. */
static void test_write_lock(void)
{
    struct pager W = pager_new(4, cfg_wl);
    struct client s0 = client_new(MMC_FSHARED, &W, 0, 1, 4, cfg_shared);
    struct client s1 = client_new(MMC_FSHARED, &W, 1, 1, 2, cfg_wl_small);
    client_done(&s0, "a shared mapping of a file read writable failed");
    client_done(&s1, "a shared mapping beside one read writable failed");
    uint64_t wr = MMC_W(W.w, PGD_N_WREAD), u1 = MMC_W(W.w, PGD_N_UNLOCK_F + 1u);
    if (MMC_W(W.w, PGD_N_UNLOCK_F + 0u) != 0 || u1 < 16u || wr < 32u || MMC_W(W.w, PGD_N_WRITE) < 32u + 16u) {
        j_puts("page: write_lock: PG_UNLOCKs of file 0 ");
        j_putu(MMC_W(W.w, PGD_N_UNLOCK_F + 0u));
        j_puts(", of file 1 ");
        j_putu(u1);
        j_puts(", reads writable ");
        j_putu(wr);
        j_puts(", writes ");
        j_putu(MMC_W(W.w, PGD_N_WRITE));
        j_puts("\n");
        check(0, "a page read writable asked PG_UNLOCK, or one read without it didn't");
    }
    client_end(&s0);
    client_end(&s1);
    uint64_t ev0 = file_status().r[1];
    struct client r2 = client_new(MMC_FREAD, &W, 2, 0, 2, cfg_big);
    struct client r3 = client_new(MMC_FREAD, &W, 3, 0, 2, cfg_big);
    client_done(&r2, "a reader evicting the written file's pages failed");
    client_done(&r3, "a reader evicting the written file's pages failed");
    client_end(&r2);
    client_end(&r3);
    uint64_t ev = file_status().r[1] - ev0;
    struct client s2 = client_new(MMC_FSHARED, &W, 0, 1, 4, cfg_shared);
    client_done(&s2, "a shared mapping of a file read writable, after eviction, failed");
    uint64_t wr2 = MMC_W(W.w, PGD_N_WREAD) - wr;
    if (MMC_W(W.w, PGD_N_UNLOCK_F + 0u) != 0 || wr2 < 32u || ev < 32u) {
        j_puts("page: write_lock after eviction: PG_UNLOCKs of file 0 ");
        j_putu(MMC_W(W.w, PGD_N_UNLOCK_F + 0u));
        j_puts(", reads writable again ");
        j_putu(wr2);
        j_puts(", evicted ");
        j_putu(ev);
        j_puts("\n");
        check(0, "a page evicted and read again writable asked PG_UNLOCK, or wasn't read again");
    }
    client_end(&s2);
    j_puts("page: write_lock ok: ");
    j_putu(wr);
    j_puts(" pages read writable, no PG_UNLOCK of that file, ");
    j_putu(u1);
    j_puts(" of the other; ");
    j_putu(ev);
    j_puts(" evicted, ");
    j_putu(wr2);
    j_puts(" read writable again\n");
    pager_kill(&W);
    mm_sound(2, "mm's records after the write_lock test are wrong");
}

static void cfg_rec(struct work *w)
{
    MMC_W(w, PGD_REC_FILE) = 1u; /* file 0's reads ... */
    MMC_W(w, PGD_REC_SRC) = 1u;  /* ... read file 1 through its own mapping */
}

static void cfg_rec_client(struct work *w)
{
    MMC_W(w, FW_PAGES) = 32;
}

/* ext2fs's shape: the pager's page-in of file 0 reads file 1, which it
 * serves too, through its own mapping from mm. */
static void test_recursive(void)
{
    struct pager R = pager_new(2, cfg_rec);
    for (unsigned i = 0; i < PAGE_WAIT_ROUNDS && MMC_W(R.w, PGD_REC_MAPPED) == 0; i++) {
        sleep_ns(SHORT_NS);
    }
    check(MMC_W(R.w, PGD_REC_MAPPED) == 1, "the recursive pager couldn't map its own file");
    struct client c = client_new(MMC_FREAD, &R, 0, 0, 2, cfg_rec_client);
    client_done(&c, "a client of the recursive pager failed (a deadlock?)");
    check(MMC_W(R.w, PGD_N_REC) >= 32u && MMC_W(R.w, PGD_N_WRONG) == 0,
          "the recursive pager's own mapping didn't serve its page-ins");
    j_puts("page: recursive pager ok: ");
    j_putu(MMC_W(R.w, PGD_N_REC));
    j_puts(" page-ins read through its own mapping\n");
    client_end(&c);
    pager_kill(&R);
    mm_sound(2, "mm's records after the recursive pager are wrong");
}

static void cfg_one(struct work *w)
{
    MMC_W(w, FW_PAGES) = 1;
}

static void cfg_hung(struct work *w)
{
    MMC_W(w, FW_PAGES) = 16;
}

/* B hangs: its client waits, A's is served throughout; then B is killed,
 * and its client's faults pass SIGBUS/BUS_OBJERR. */
static void test_hung(void)
{
    /* File 4 known to mm first (its PG_HELLO answered, page 0 cached): a
     * MAP_FILE waiting on a hung PG_HELLO would be the hang, not a page-in. */
    struct client p = client_new(MMC_FPROBE, &B, 4, 0, 1, cfg_one);
    check(client_wait(&p, PAGE_WAIT_ROUNDS) && p.k.w->arg == 0 && MMC_W(p.k.w, FW_RES) == PGD_VAL(1u, 4u, 0u, 0u),
          "the hung pager's file couldn't be read before it hung");
    client_end(&p);
    MMC_W(B.w, PGD_HANG) = 1;
    struct client h = client_new(MMC_FREAD, &B, 4, 0, 1, cfg_hung);
    struct client g = client_new(MMC_FREAD, &A, 3, 0, 2, cfg_big);
    client_done(&g, "a client of the other pager wasn't served beside a hung one");
    check(h.k.w->count == 1 && MMC_W(h.k.w, FW_OK) == 0, "a hung pager's client got past its fault");
    check(MMC_W(B.w, PGD_N_READ) > 0, "the hung pager never got the page-in");
    j_puts("page: hung pager ok: the other pager's files served throughout\n");
    client_end(&g);
    uint64_t p0 = pass_objerr;
    pager_kill(&B);
    int done = client_wait(&h, PAGE_WAIT_ROUNDS);
    /* (Its page 0 is cached: 3 words read; the other 15 pages' pass.) */
    if (!done || MMC_W(h.k.w, FW_OK) != 3u || MMC_W(h.k.w, FW_PASSED) != 15u * 3u || MMC_W(h.k.w, FW_BAD) != 0 ||
        pass_objerr - p0 < 1u) {
        client_report("the hung pager's client", &h);
        j_puts("page: BUS_OBJERR passes since the kill ");
        j_putu(pass_objerr - p0);
        j_puts("\n");
        check(0, "a killed pager's faults weren't passed as BUS_OBJERR");
    }
    client_end(&h);
    mm_sound(1, "mm's records after a hung pager was killed are wrong");
    j_puts("page: hung pager killed: its client's faults passed BUS_OBJERR ok\n");
}

static void cfg_kill(struct work *w)
{
    MMC_W(w, FW_PAGES) = 24;
    MMC_W(w, FW_PRE) = 16;
    MMC_W(w, FW_WAIT) = 1;
}

/* A killed mid-run: what mm has cached of its file still served, the rest
 * SIGBUS/BUS_OBJERR. */
static void test_killed(void)
{
    struct client c = client_new(MMC_FPROBE, &A, 4, 0, 1, cfg_kill);
    for (unsigned i = 0; i < PAGE_WAIT_ROUNDS && c.k.w->aux != 1; i++) {
        pump(SHORT_NS);
    }
    check(c.k.w->aux == 1, "the killed pager's client didn't reach its mark");
    uint64_t d0 = file_status().r[3] & 0xffffffffu;
    pager_kill(&A);
    sweep();
    c.k.w->aux = 2;
    check(client_wait(&c, PAGE_WAIT_ROUNDS) && c.k.w->arg == 0, "the killed pager's client failed");
    for (uint64_t p = 0; p < 24; p++) {
        uint64_t v = MMC_W(c.k.w, FW_RES + p);
        uint64_t want = p < 16 ? PGD_VAL(0u, 4u, p, 0u) : (FW_MARK | J_BUS_OBJERR);
        if (v != want) {
            j_puts("page: killed pager's file page ");
            j_putu(p);
            j_puts(" read ");
            j_putu(v);
            j_puts("\n");
            check(0, "a killed pager's cached page wasn't served, or another wasn't BUS_OBJERR");
        }
    }
    uint64_t d1 = file_status().r[3] & 0xffffffffu;
    j_puts("page: killed pager ok: cached pages served, the rest BUS_OBJERR (dead-name notices ");
    j_putu(d1 - d0);
    j_puts(")\n");
    client_end(&c);
    mm_sound(0, "mm's records after a pager was killed are wrong");
}

static void cfg_die(struct work *w)
{
    MMC_W(w, PGD_DIE_AFTER) = 40;
}

static void cfg_die_client(struct work *w)
{
    MMC_W(w, FW_PAGES) = FPAGES;
}

/* A pager that destroys itself at its 40th request, with a request in hand,
 * in the middle of three threads' reads: those faults pass, the rest of
 * the reads finish, nothing is wrong. */
static void test_died(void)
{
    struct pager D = pager_new(3, cfg_die);
    uint64_t a0 = pass_adrerr, o0 = pass_objerr;
    struct client c = client_new(MMC_FREAD, &D, 0, 0, 3, cfg_die_client);
    int done = client_wait(&c, PAGE_WAIT_ROUNDS);
    if (!done || c.k.w->arg != 0 || MMC_W(c.k.w, FW_PASSED) == 0 || MMC_W(c.k.w, FW_OK) == 0 ||
        MMC_W(c.k.w, FW_OK) + MMC_W(c.k.w, FW_PASSED) != 3u * FPAGES * 3u || pass_adrerr != a0 ||
        pass_objerr - o0 != MMC_W(c.k.w, FW_PASSED)) {
        client_report("a pager that died mid-run", &c);
        check(0, "a pager that died mid-run left its client waiting, or wrong");
    }
    j_puts("page: pager died mid-run ok: ");
    j_putu(MMC_W(c.k.w, FW_OK));
    j_puts(" words read, ");
    j_putu(MMC_W(c.k.w, FW_PASSED));
    j_puts(" passed\n");
    client_end(&c);
    pager_kill(&D);
    mm_sound(0, "mm's records after a pager died mid-run are wrong");
}

static void cfg_quiet(struct work *w)
{
    MMC_W(w, FW_ROUNDS) = 1;
}

/* A pager killed while mm has nothing else to do (2026-12-01): its file
 * cached, no client left, then the pager killed, and from then on only
 * STATUS and FILE_STATUS, which mm answers at once. Its watcher brings
 * the dead-name notice in all the same: the death counted and the cached
 * pages freed within QUIET_ROUNDS short waits. (Before the watcher, mm
 * read deaths only while it held no reply, so here never: the translator
 * bench's teardown found it, 128 pages kept.) */
#define QUIET_ROUNDS 200u /* 1 s of SHORT_NS */
static void test_quiet_death(void)
{
    struct pager Q = pager_new(5, 0);
    uint64_t free0 = ask(MM_REQ_STATUS, 0).r[2];
    uint64_t d0 = file_status().r[3] & 0xffffffffu;
    struct client c = client_new(MMC_FREAD, &Q, 0, 0, 1, cfg_quiet);
    client_done(&c, "the quiet pager's client failed");
    client_end(&c);
    sweep();
    uint64_t cached = free0 - ask(MM_REQ_STATUS, 0).r[2];
    check(cached > 0 && cached <= free0, "the quiet pager's file wasn't cached");
    pager_kill(&Q);
    sweep();
    uint64_t fr = 0, d = 0;
    unsigned i = 0;
    for (; i < QUIET_ROUNDS; i++) {
        fr = ask(MM_REQ_STATUS, 0).r[2];
        d = file_status().r[3] & 0xffffffffu;
        if (fr >= free0 && d == d0 + 1u) {
            break;
        }
        sleep_ns(SHORT_NS);
    }
    j_puts("page: quiet death: ");
    j_putu(cached);
    j_puts(" pages cached; after the kill, free ");
    j_putu(fr);
    j_puts(" of ");
    j_putu(free0);
    j_puts(", dead-name notices ");
    j_putu(d - d0);
    j_puts(", in ");
    j_putu(i);
    j_puts(" waits\n");
    check(fr >= free0 && d == d0 + 1u, "a pager killed while mm was quiet left its file and cached pages in mm");
    mm_sound(0, "mm's records after a quiet pager's death are wrong");
    j_puts("page: quiet death ok\n");
}

#ifdef PAGEROOT_BENCH
/* The costs (MMC_FBENCH), in TSC cycles, and the TSC's rate against the
 * kernel's clock. */
static void bench(void)
{
    uint64_t ns0, ns1, cpus;
    (void)j_clock(&ns0, &cpus);
    uint64_t t0 = work_tsc();
    sleep_ns(200u * J_MS);
    uint64_t t1 = work_tsc();
    (void)j_clock(&ns1, &cpus);
    j_puts("pagebench: tsc ");
    j_putu((t1 - t0) * 1000u / ((ns1 - ns0) / 1000u));
    j_puts(" kHz, cpus ");
    j_putu(cpus);
    j_puts("\n");
    next_second_file = 8u; /* file 7's capability beside file 6's */
    struct client c = client_new(MMC_FBENCH, &A, 6, 0, 1, 0);
    client_done(&c, "the bench failed");
    static const char *const kind[FB_KINDS] = {
        "read fault, cached file page", "read fault, page from the pager", "demand-zero write fault",
        "mm request round trip (MM_REQ_ID)", "pager round trip, PG_READ refused",
        "pager round trip, no page (PEEK)"};
    for (unsigned k = 0; k < FB_KINDS; k++) {
        unsigned at = FW_RES + FB_STATS * k;
        j_puts("pagebench: ");
        j_puts(kind[k]);
        j_puts(": median ");
        j_putu(MMC_W(c.k.w, at + FB_MEDIAN));
        j_puts(", min ");
        j_putu(MMC_W(c.k.w, at + FB_MIN));
        j_puts(", p10 ");
        j_putu(MMC_W(c.k.w, at + FB_P10));
        j_puts(", p90 ");
        j_putu(MMC_W(c.k.w, at + FB_P90));
        j_puts(", max ");
        j_putu(MMC_W(c.k.w, at + FB_MAX));
        j_puts(" cycles\n");
    }
    client_end(&c);
#ifdef MM_TIMING
    (void)ask(MM_REQ_TIMING, 0);
#endif
}
#endif

void _start(uint64_t pool_first, uint64_t pool_n, uint64_t mod_first, uint64_t nmods,
            uint64_t first_free)
{
    ld_init(pool_first, pool_n, mod_first, first_free);
    if (nmods < 3) {
        die("needs three modules: mm, pagerd, mmclient");
    }
    test_init();
    tmp_slot = slot_new();
    pass_ep = slot_new();
    pass_th = slot_new();
    must(j_obj_create(J_ENDPOINT, pass_ep), "obj_create (exception handler)");
    must(j_recv_slots(pass_th, J_SLOT_NONE, 1), "recv_slots");
    start_mm();
    A = pager_new(0, 0);
#ifdef PAGEROOT_BENCH
    bench();
    j_puts("pagebench: done\n");
    j_exit(0);
#endif
    B = pager_new(1, 0);
    j_puts("page: pagers started ok\n");
    took();
    test_read();
    took();
    test_shared();
    took();
    test_write_lock();
    took();
    test_inject();
    took();
    test_evict();
    took();
    test_recursive();
    took();
    test_hung();
    took();
    test_killed();
    took();
    test_died();
    took();
    test_quiet_death();
    took();
    struct j_msg st = file_status();
    struct j_msg ms = ask(MM_REQ_STATUS, 0);
    j_puts("page: evicted ");
    j_putu(st.r[1]);
    j_puts(", dirty lost ");
    j_putu(st.r[2]);
    j_puts(", dead-name notices ");
    j_putu(st.r[3] & 0xffffffffu);
    j_puts(", write-back errors ");
    j_putu(st.r[3] >> 32);
    j_puts("; passed faults ");
    j_putu(passes);
    j_puts(" (BUS_OBJERR ");
    j_putu(pass_objerr);
    j_puts(", BUS_ADRERR ");
    j_putu(pass_adrerr);
    j_puts(", other ");
    j_putu(pass_other);
    j_puts("); free pages ");
    j_putu(ms.r[2]);
    j_puts(" of ");
    j_putu(HOST_POOL_PAGES);
    j_puts("\n");
    check(pass_other == 0, "a fault was passed with a code other than SIGBUS's");
    check(ms.r[2] == HOST_POOL_PAGES, "mm didn't get every page back with every pager and client gone");
    j_puts("page: all ok\n");
    j_exit(0);
}
