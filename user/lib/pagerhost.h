/* SPDX-License-Identifier: GPL-3.0-only */
/* pagerhost.h - a root task's synthetic pagers (pagerd, Phase 6 step 6):
 * started, asked for a request of theirs to mm, killed. From pageroot,
 * shared with mmroot's test of a fork's file mappings (Phase 7 step 6).
 * Header only; the includer includes testroot.h and mmhost.h first, and
 * defines MOD_PAGERD (pagerd's boot module), SHORT_NS (a short sleep) and
 * nclients (the slots from MM_S_ROOT it has used in mm), and sets tmp_slot
 * before the first pager. */
#ifndef JOIST_USER_PAGERHOST_H
#define JOIST_USER_PAGERHOST_H

#define PAGER_PRIO 120u
#ifndef PAGE_WAIT_ROUNDS
#define PAGE_WAIT_ROUNDS 12000u /* 60 s of SHORT_NS */
#endif
#define FPAGES 64u       /* each file's pages, but the large ones' and file 5 */
#define BIG_PAGES 200u   /* files 2 and 3 (eviction): two of them don't fit the pool */
#define FILE5_BYTES (6u * J_PAGE + 2048u)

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

#endif /* JOIST_USER_PAGERHOST_H */
