/* SPDX-License-Identifier: GPL-3.0-only */
/* pagerd - a synthetic pager (Phase 6 step 6; decision 0033, the plan's
 * choice 9), run by pageroot: a backing server of Joist's own, no libpager.
 *
 * It serves 0033's requests from mm's helpers on its endpoint
 * (PGD_EP_SLOT) for PGD_FILES files, each named by the badge of the
 * capability the call came through (the file's index plus one, MM_PAGER_W
 * aside): PG_HELLO (the file's size; the capability to mm it brings kept, for
 * its own requests to mm), PG_READ (the page in the IPC buffer: what was
 * written to it, else PGD_VAL of (id, file, page, word)), PG_WRITE (the page
 * kept), PG_UNLOCK and PG_EVICTED (counted; PG_UNLOCK each file's too).
 * Only mm may page (0033's amendment of 2026-11-29): a PG_HELLO is answered
 * only if the capability it brings is mm's for a file (its endpoint
 * identity that of this task's capability to mm, a file badge), and its
 * reply gives mm a private badge of the file's (PGD_PRIV, a new one each
 * time, the earlier one forgotten); the page requests are served on that
 * badge alone, refused on the public ones (PGD_N_REFUSED, PGD_N_HREFUSED).
 * A file whose bit is set in PGD_WRITABLE has its reads answered with
 * MM_PGR_WRITABLE (libpager's write_lock false: Phase 6 step 7), so mm
 * asks it no PG_UNLOCK before a MAP_SHARED write. Anyone holding a file's
 * capability may also ask what a word of it holds now (PGD_REQ_PEEK): how
 * a client checks what reached the pager.
 *
 * Fault injection, from its work page (work.h, PGD_*), which the root may
 * change while it runs: a delay on each read, an error at one page, each
 * file's size, its own death at the Nth request (the task destroyed from
 * inside, a request in hand), a hang (every request taken from then on held
 * for ever). And a recursive mode, ext2fs's shape (0033's amendment): a
 * read of one file first reads the same page of another file it serves,
 * through its own mapping of it from mm, so the page-in faults back into the
 * same server.
 *
 * Its threads are the root's: thread 0 (the first stack) makes the
 * recursive mapping and runs the root's commands (a request to mm on a
 * file's capability: PG_SYNC, PG_FLUSH, PG_SIZE); threads 1 to PGD_THREADS
 * serve the endpoint. A thread knows which it is by its stack (FW_STACK_STEP
 * apart below CHILD_LO). */
#include "../lib/joist.h"
#include "mm_proto.h"
#include "mmlib.h"
#include "../lib/work.h"

void _start(void);

#define CHILD_LO 0x400000ull
#define WORDS (J_PAGE / 8u)
#define STORE 48u /* pages written to it it can keep */

static struct work *const W = (struct work *)(uintptr_t)WORK_VA;
#define CFG(i) MMC_W(W, i)

static uint64_t ibuf[PGD_THREADS + 1u][WORDS] __attribute__((aligned(4096)));
static struct {
    uint32_t used, file;
    uint64_t page;
    uint64_t w[WORDS];
} store[STORE] __attribute__((aligned(4096)));
static volatile uint32_t lock;
static uint64_t pbadge[PGD_FILES]; /* each file's private badge now (0: none yet); locked */
static uint64_t pgen[PGD_FILES];   /* its PG_HELLOs so far; locked */
static uint8_t ptmp_held[PGD_THREADS + 1u]; /* thread i's PGD_PTMP holds one, sent in its reply */

static void take(void)
{
    while (__atomic_exchange_n(&lock, 1u, __ATOMIC_ACQUIRE) != 0) {
        (void)j_sys4(J_SYS_YIELD, 0, 0, 0, 0);
    }
}

static void give(void)
{
    __atomic_store_n(&lock, 0u, __ATOMIC_RELEASE);
}

static void count(unsigned i)
{
    __atomic_fetch_add(&MMC_W(W, i), 1u, __ATOMIC_RELAXED);
}

/* The record of what was written to file f's page p, or -1. (Locked.) */
static int stored(unsigned f, uint64_t p)
{
    for (unsigned i = 0; i < STORE; i++) {
        if (store[i].used && store[i].file == f && store[i].page == p) {
            return (int)i;
        }
    }
    return -1;
}

/* Word w of file f's page p, as the pager has it now. */
static uint64_t word_of(unsigned f, uint64_t p, unsigned w)
{
    take();
    int i = stored(f, p);
    uint64_t v = i >= 0 ? store[i].w[w] : PGD_VAL(CFG(PGD_ID), f, p, w);
    give();
    return v;
}

/* Sleep ns on an endpoint nobody calls (holding no reply). */
static void nap(uint64_t ns)
{
    struct j_msg m = {0};
    (void)j_recv(PGD_NOBODY, &m, ns);
}

/* The reply in hand kept in thread i's reply object, for a delay or a hang
 * (the kernel's Recv refuses while a reply is held). */
static void hold_reply(unsigned i)
{
    (void)j_reply_save(PGD_ROBJ + i);
}

/* Whether the capability in slot is one a PG_HELLO may bring: mm's for a
 * file (0033's amendment): a send capability to the endpoint this task's
 * own capability to mm names, with a file badge (a task's has its task's). */
static int mm_file_cap(uint64_t slot)
{
    struct j_regs c = {.rax = J_SYS_CAP_READ, .rdi = slot};
    j_syscall(&c);
    uint64_t mine = j_endpoint_ident(MM_SLOT);
    return c.rax == J_OK && (c.rdx & 0xffu) == J_ENDPOINT && (c.rdx >> 8 & J_R_SEND) != 0 && mine != 0 &&
           c.r10 == mine && MM_IS_FILE_BADGE(c.r8);
}

/* Whether a request with badge b came by file f's private badge, mm's. */
static int by_mm(unsigned f, uint64_t b)
{
    take();
    int ok = pbadge[f] != 0 && b == pbadge[f];
    give();
    return ok;
}

/* One request, served by thread i: 1 to reply with *m now, 0 if it was
 * answered already (through the reply object). */
static int serve(unsigned i, struct j_msg *m)
{
    uint64_t b = PGD_IS_PRIV(m->badge) ? m->badge & 0xffu : m->badge & ~MM_PAGER_W;
    unsigned f = (unsigned)b - 1u;
    uint64_t n = __atomic_add_fetch(&MMC_W(W, PGD_N_REQ), 1u, __ATOMIC_RELAXED);
    if (CFG(PGD_DIE_AFTER) != 0 && n >= CFG(PGD_DIE_AFTER)) {
        (void)j_task_destroy(PGD_SELF_SLOT); /* dies with this request in hand */
    }
    if (CFG(PGD_HANG) != 0) {
        hold_reply(i);
        for (;;) {
            nap(J_FOREVER);
        }
    }
    if (b == 0 || b > PGD_FILES) {
        *m = (struct j_msg){.r = {MM_PGR_ERROR}};
        return 1;
    }
    uint64_t size = CFG(PGD_SIZE + f);
    uint64_t pages = size / J_PAGE + (size % J_PAGE != 0);
    uint64_t p = m->r[1];
    uint64_t r0 = m->r[0];
    if (r0 == PGD_REQ_PEEK) {
        count(PGD_N_PEEK);
        uint64_t v = m->r[2] < WORDS ? word_of(f, p, (unsigned)m->r[2]) : 0;
        *m = (struct j_msg){.r = {MM_PGR_OK, v}};
        return 1;
    }
    if (r0 != MM_PG_REQ(MM_PG_HELLO) && !by_mm(f, m->badge)) {
        /* Only mm may page: not on a public badge, nor an earlier private one. */
        count(PGD_N_REFUSED);
        *m = (struct j_msg){.r = {MM_PGR_ERROR}};
        return 1;
    }
    switch (MM_PG_OP(r0)) {
    case MM_PG_HELLO: {
        count(PGD_N_HELLO);
        uint64_t rx = PGD_RX + i;
        int got = J_CAPS_COUNT(m->caps) == 1 && J_CAPS_SLOT(m->caps, 0) == rx;
        if (!got || !mm_file_cap(rx)) {
            count(PGD_N_HREFUSED); /* refused: the capability mm gave earlier kept */
            (void)j_cap_delete(rx);
            *m = (struct j_msg){.r = {MM_PGR_ERROR}};
            return 1;
        }
        take();
        uint64_t nb = PGD_PRIV(f, pgen[f] + 1u);
        give();
        (void)j_cap_delete(PGD_PTMP + i);
        if (j_cap_mint(PGD_EP_SLOT, PGD_PTMP + i, J_R_SEND | J_R_GRANT, nb) != J_OK) {
            (void)j_cap_delete(rx);
            *m = (struct j_msg){.r = {MM_PGR_ERROR}};
            return 1;
        }
        (void)j_cap_delete(PGD_MMCAP + f);
        (void)j_cap_derive(rx, PGD_MMCAP + f, J_R_SEND);
        (void)j_cap_delete(rx);
        take();
        pgen[f]++;
        pbadge[f] = nb; /* the earlier private badge forgotten from now */
        give();
        ptmp_held[i] = 1;
        *m = (struct j_msg){.r = {MM_PGR_OK, size}, .caps = J_CAPS1(PGD_PTMP + i, J_R_SEND)};
        return 1;
    }
    case MM_PG_READ: {
        count(PGD_N_READ);
        if (CFG(PGD_DELAY) != 0) {
            hold_reply(i);
            nap(CFG(PGD_DELAY));
        }
        uint64_t st = MM_PGR_OK;
        if (p >= pages) {
            st = MM_PGR_PAST_END;
        } else if (CFG(PGD_ERR_FILE) == f + 1u && CFG(PGD_ERR_PAGE) == p) {
            count(PGD_N_ERR);
            st = MM_PGR_ERROR;
        } else if (CFG(PGD_REC_FILE) == f + 1u && CFG(PGD_REC_MAPPED) == 1) {
            /* ext2fs's shape: the page-in reads another of this server's
             * files through its own mapping, which faults into mm, whose
             * helper calls back here (another thread serves it). */
            volatile uint64_t *q = (volatile uint64_t *)(uintptr_t)(PGD_REC_VA + p * J_PAGE);
            uint64_t v = q[1];
            count(PGD_N_REC);
            if (v != PGD_VAL(CFG(PGD_ID), CFG(PGD_REC_SRC), p, 1u)) {
                count(PGD_N_WRONG);
                st = MM_PGR_ERROR;
            }
        }
        if (st == MM_PGR_OK) {
            take();
            int k = stored(f, p);
            for (unsigned w = 0; w < WORDS; w++) {
                ibuf[i][w] = k >= 0 ? store[k].w[w] : PGD_VAL(CFG(PGD_ID), f, p, w);
            }
            give();
        }
        uint64_t wl = st == MM_PGR_OK && (CFG(PGD_WRITABLE) >> f & 1u) != 0 ? MM_PGR_WRITABLE : 0;
        if (wl != 0) {
            count(PGD_N_WREAD);
        }
        *m = (struct j_msg){.r = {st, wl}, .caps = st == MM_PGR_OK ? J_WORDS_SET(J_MSG_WORDS) : 0};
        if (CFG(PGD_DELAY) != 0) {
            (void)j_reply_saved(PGD_ROBJ + i, m);
            return 0;
        }
        return 1;
    }
    case MM_PG_WRITE: {
        count(PGD_N_WRITE);
        uint64_t st = MM_PGR_OK;
        if (J_WORDS(m->caps) != J_MSG_WORDS || p >= pages) {
            st = MM_PGR_ERROR; /* (a write past the end: libpager's rule, the owner's of 2026-11-23) */
        } else {
            take();
            int k = stored(f, p);
            for (unsigned s = 0; k < 0 && s < STORE; s++) {
                k = store[s].used ? -1 : (int)s;
            }
            if (k < 0) {
                st = MM_PGR_ERROR;
                count(PGD_N_FULL);
            } else {
                store[k].used = 1;
                store[k].file = f;
                store[k].page = p;
                for (unsigned w = 0; w < WORDS; w++) {
                    store[k].w[w] = ibuf[i][w];
                }
            }
            give();
        }
        *m = (struct j_msg){.r = {st}};
        return 1;
    }
    case MM_PG_UNLOCK:
        count(PGD_N_UNLOCK);
        count(PGD_N_UNLOCK_F + f);
        *m = (struct j_msg){.r = {MM_PGR_OK}};
        return 1;
    case MM_PG_EVICTED:
        count(PGD_N_EVICT);
        *m = (struct j_msg){.r = {MM_PGR_OK}};
        return 1;
    default:
        *m = (struct j_msg){.r = {MM_PGR_ERROR}};
        return 1;
    }
}

static void server(unsigned i)
{
    (void)j_ipc_buffer(ibuf[i]);
    (void)j_recv_slots(PGD_RX + i, J_SLOT_NONE, 1);
    count(PGD_READY);
    struct j_msg m = {0};
    uint64_t e = j_recv(PGD_EP_SLOT, &m, J_FOREVER);
    for (;;) {
        if (e == J_OK && serve(i, &m)) {
            e = j_reply_recv(PGD_EP_SLOT, &m, J_FOREVER);
            if (ptmp_held[i]) {
                (void)j_cap_delete(PGD_PTMP + i); /* sent: mm's copy is the one that counts */
                ptmp_held[i] = 0;
            }
        } else {
            m = (struct j_msg){0};
            e = j_recv(PGD_EP_SLOT, &m, J_FOREVER);
        }
    }
}

/* Thread 0: the recursive mapping, then the root's commands. */
static void control(void)
{
    if (CFG(PGD_REC_FILE) != 0) {
        uint64_t src = CFG(PGD_REC_SRC);
        uint64_t size = CFG(PGD_SIZE + src);
        uint64_t pages = size / J_PAGE + (size % J_PAGE != 0);
        struct j_msg m = {.r = {MM_REQ_MAP_FILE, PGD_REC_VA / J_PAGE, MM_MAP_FILE_ARG(pages, 0u), 0},
                          .caps = J_CAPS1(PGD_REC_SLOT, J_R_SEND)};
        uint64_t e = j_call(MM_SLOT, &m, J_FOREVER);
        CFG(PGD_REC_MAPPED) = e == J_OK && m.r[0] == MM_OK ? 1u : 2u + (e != J_OK ? 100u + e : m.r[0]);
    }
    uint64_t seen = CFG(PGD_CMD_SEQ);
    for (;;) {
        while (CFG(PGD_CMD_SEQ) == seen) {
            nap(J_MS);
        }
        seen = CFG(PGD_CMD_SEQ);
        uint64_t f = CFG(PGD_CMD_F);
        struct j_msg m = {.r = {CFG(PGD_CMD_OP), CFG(PGD_CMD_A), CFG(PGD_CMD_B), CFG(PGD_CMD_C)}};
        uint64_t e = f < PGD_FILES ? j_call(PGD_MMCAP + f, &m, J_FOREVER) : J_E_RANGE;
        CFG(PGD_CMD_RES) = e == J_OK ? m.r[0] : 0x100u + e;
        CFG(PGD_CMD_ACK) = seen;
    }
}

void _start(void)
{
    uint64_t here = 0;
    unsigned i = (unsigned)((CHILD_LO - (uint64_t)(uintptr_t)&here) / FW_STACK_STEP);
    if (i == 0) {
        (void)j_obj_create(J_ENDPOINT, PGD_NOBODY);
        for (unsigned k = 0; k <= PGD_THREADS; k++) {
            (void)j_obj_create(J_REPLY, PGD_ROBJ + k);
        }
        W->count = 1;
        control();
    }
    while (W->count == 0) {
        (void)j_sys4(J_SYS_YIELD, 0, 0, 0, 0); /* thread 0 makes what they share first */
    }
    server(i);
}
