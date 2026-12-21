/* SPDX-License-Identifier: GPL-3.0-only */
/* build.h - a task built from nothing through its builder (Phase 7 step 7;
 * servers/mm/mm_proto.h, MM_REQ_TASK_NEW), for mmclient (its own child, of
 * pages and of a pager's files) and mmroot (the root's builder for a task it
 * adopted): the program put into it, a few instructions that touch every
 * kind of memory it was given and say what they found; the requests; and
 * every refusal a builder's holder can meet. Header only; the includer
 * includes joist.h, mm_proto.h and mmlib.h first. */
#ifndef JOIST_USER_BUILD_H
#define JOIST_USER_BUILD_H

/* The built task's pages: its text, a page of data, four pages of anonymous
 * memory, and its stack, whose last page comes with a word on it. */
#define BT_TEXT  0x400u
#define BT_DATA  0x500u
#define BT_ZERO  0x600u
#define BT_STACK 0x7f0u
#define BT_STACK_N 16u
#define BT_SP    ((uint64_t)(BT_STACK + BT_STACK_N) * J_PAGE - 16u)
#define BT_ENTRY ((uint64_t)BT_TEXT * J_PAGE + 64u) /* not a page's start */
#define BT_EP_IN 200u /* its slot for the endpoint it calls: in a leaf grown for it (0036) */

/* Copied to BT_ENTRY, so it names only the addresses above. It calls
 * BT_EP_IN with the data page's word; with the sum of a word of anonymous
 * memory before and after that was written there (the same, if it was 0);
 * with it again by way of the stack; and the word the stack came with. Then
 * it ends. */
__asm__(".pushsection .rodata\n"
        ".globl bt_code\n"
        "bt_code:\n"
        "movl $0x500000, %ebx\n"
        "movl $0x601008, %ebp\n"
        "movq (%rbx), %r12\n"
        "movq (%rbp), %r13\n"
        "movq %r12, (%rbp)\n"
        "addq (%rbp), %r13\n"
        "movq (%rsp), %r15\n"
        "pushq %r12\n"
        "movq -0x3000(%rsp), %r14\n" /* a page of the stack never touched: 0 */
        "addq (%rsp), %r14\n"
        "incq (%rbx)\n"              /* the data page is writable, and its own */
        "movl $10, %eax\n"           /* J_SYS_CALL */
        "movl $200, %edi\n"
        "movq $-1, %rsi\n"
        "xorl %r9d, %r9d\n"
        "syscall\n"
        "movl $2, %eax\n"            /* J_SYS_EXIT */
        "xorl %edi, %edi\n"
        "syscall\n"
        "ud2\n"
        ".globl bt_code_end\n"
        "bt_code_end:\n"
        ".popsection\n");
extern const uint8_t bt_code[], bt_code_end[];
_Static_assert(BT_DATA * J_PAGE == 0x500000u && BT_ZERO * J_PAGE + J_PAGE + 8u == 0x601008u && BT_EP_IN == 200u &&
                   J_SYS_CALL == 10 && J_SYS_EXIT == 2,
               "bt_code's constants");

static uint64_t bt_buf[J_PAGE / 8u] __attribute__((aligned(4096))); /* the caller's IPC buffer */

/* A request on capability `slot`: its r[0], or 0x100 + the kernel's error. */
static uint64_t bt_req(uint64_t slot, uint64_t r0, uint64_t a, uint64_t b, uint64_t c, uint64_t caps)
{
    struct j_msg m = {.r = {r0, a, b, c}, .caps = caps};
    uint64_t e = j_call(slot, &m, J_FOREVER);
    return e != J_OK ? 0x100u + e : m.r[0];
}

/* MM_REQ_PAGE with bt_buf's bytes. */
static uint64_t bt_page(uint64_t b, uint64_t va, uint64_t perms)
{
    return bt_req(b, MM_REQ_PAGE, va, perms, 0, J_WORDS_SET(J_MSG_WORDS));
}

static void bt_clear(void)
{
    for (unsigned i = 0; i < J_PAGE / 8u; i++) {
        bt_buf[i] = 0;
    }
}

/* bt_buf holding the text's page. */
static void bt_text(void)
{
    bt_clear();
    volatile uint8_t *to = (volatile uint8_t *)bt_buf + BT_ENTRY % J_PAGE;
    for (const uint8_t *p = bt_code; p < bt_code_end; p++) {
        *to++ = *p;
    }
}

/* The program built through builder b, its text and data from pages (files
 * already mapped there instead: `mapped`), tag the data page's word: 0, or
 * the step that failed. bt_buf is the thread's IPC buffer from here on. */
static uint64_t bt_build(uint64_t b, uint64_t tag, int mapped)
{
    if (j_ipc_buffer(bt_buf) != J_OK) {
        return 1;
    }
    if (!mapped) {
        bt_text();
        if (bt_page(b, BT_TEXT, MM_X) != MM_OK) {
            return 2;
        }
        bt_clear();
        bt_buf[0] = tag;
        if (bt_page(b, BT_DATA, MM_W) != MM_OK) {
            return 3;
        }
    }
    if (bt_req(b, MM_REQ_MAP_ANON, BT_ZERO, 4, MM_W, 0) != MM_OK ||
        bt_req(b, MM_REQ_MAP_ANON, BT_STACK, BT_STACK_N, MM_W, 0) != MM_OK) {
        return 4;
    }
    bt_clear();
    bt_buf[BT_SP % J_PAGE / 8u] = ~tag;
    if (bt_page(b, BT_STACK + BT_STACK_N - 1u, MM_W) != MM_OK) {
        return 5; /* in the stack's region, its other pages not there yet */
    }
    return 0;
}

/* The built task run: its table grown by this one (0036), an endpoint in the
 * new leaf, a thread at entry and sp with a context of its own, its call
 * heard and answered. s: six free slots of the caller's. 0, or the step. */
static uint64_t bt_run(uint64_t task, uint64_t s, uint64_t entry, uint64_t sp, uint64_t tag)
{
    uint64_t ep = s, cap = s + 1u, th = s + 2u, sc = s + 3u;
    if (j_cspace_grow_task(BT_EP_IN / 128u, task) != J_OK ||
        j_cspace_grow_task(BT_EP_IN / 128u, task) != J_E_OCCUPIED ||
        j_cspace_grow_task(0, task) != J_E_RANGE) {
        return 1;
    }
    if (j_obj_create(J_ENDPOINT, ep) != J_OK || j_cap_mint(ep, cap, J_R_SEND | J_R_GRANT, 0xb17du) != J_OK ||
        j_cspace_grow_task(1, ep) != J_E_TYPE || j_cap_give(task, cap, BT_EP_IN, J_R_SEND) != J_OK) {
        return 2;
    }
    if (j_thread_spawn(task, th, entry, sp) != J_OK || j_sc_create(sc, 90, 10 * J_MS, 10 * J_MS) != J_OK ||
        j_sc_bind(sc, th) != J_OK) {
        return 3;
    }
    struct j_msg m = {0};
    if (j_recv(ep, &m, 20000u * J_MS) != J_OK) {
        return 4;
    }
    uint64_t r = m.badge != 0xb17du ? 5 : m.r[0] != tag ? 6 : m.r[1] != tag ? 7 : m.r[2] != tag ? 8 : m.r[3] != ~tag ? 9 : 0;
    m = (struct j_msg){0};
    (void)j_reply(&m);
    for (unsigned i = 0; i < 4; i++) {
        (void)j_cap_delete(s + i);
    }
    return r;
}

/* Builder b, no longer good: every request on it refused. */
static uint64_t bt_dead(uint64_t b)
{
    return bt_page(b, BT_DATA + 8u, MM_W) == MM_E_STATE &&
           bt_req(b, MM_REQ_MAP_ANON, BT_DATA + 16u, 1, MM_W, 0) == MM_E_STATE &&
           bt_req(b, MM_REQ_BUILT, BT_ENTRY, BT_SP, 0, 0) == MM_E_STATE &&
           bt_req(b, MM_REQ_ID, 0, 0, 0, 0) == MM_E_STATE;
}

/* What a good builder b refuses, its task holding bt_build's memory (and
 * still holding just that after). hole: an anonymous page of the caller's
 * never touched, which the kernel doesn't map. 0, or the step. */
static uint64_t bt_refusals(uint64_t b, void *hole)
{
    /* Only the four requests: none of a task's own others, the root's, a
     * pager's, a helper's, nor a fault's message. */
    static const uint64_t no[] = {MM_REQ_UNMAP,  MM_REQ_PROTECT,  MM_REQ_CLONE,      MM_REQ_SHARE, MM_REQ_ID,
                                  MM_REQ_SHARE_ACCEPT, MM_REQ_CLONE_DONE, MM_REQ_REGION_NEW, MM_REQ_REGION_GROW,
                                  MM_REQ_REGION_FREE, MM_REQ_SYNC, MM_REQ_TASK_NEW, MM_REQ_INIT, MM_REQ_ADOPT,
                                  MM_REQ_STATUS, MM_REQ_SET_LIMIT, MM_REQ_BUILDER, MM_REQ_BUILDER_DONE,
                                  MM_REQ_PG_SYNC, MM_REQ_PG_FLUSH, MM_REQ_PG_SIZE, MM_REQ_HELPER, MM_REQ_DEATHS,
                                  J_FAULT_PAGE, 0};
    for (unsigned i = 0; i < sizeof no / sizeof no[0]; i++) {
        if (bt_req(b, no[i], BT_ZERO, 1, 1, 0) != MM_E_RANGE) {
            return 100u + i;
        }
    }
    /* A page without its bytes: 511 words, none; no buffer registered; a
     * buffer the kernel can't read. */
    if (bt_req(b, MM_REQ_PAGE, BT_DATA + 8u, MM_W, 0, J_WORDS_SET(J_MSG_WORDS - 1u)) != MM_E_RANGE ||
        bt_req(b, MM_REQ_PAGE, BT_DATA + 8u, MM_W, 0, 0) != MM_E_RANGE) {
        return 1;
    }
    (void)j_ipc_buffer(0);
    uint64_t none = bt_page(b, BT_DATA + 8u, MM_W);
    (void)j_ipc_buffer(hole);
    uint64_t unread = bt_page(b, BT_DATA + 8u, MM_W);
    if (j_ipc_buffer(bt_buf) != J_OK || none != 0x100u + J_E_RANGE) {
        return 2;
    }
    if (unread != MM_E_RANGE) {
        return 3;
    }
    /* Writable and executable, no access, unknown permissions, past the end. */
    if (bt_page(b, BT_DATA + 8u, MM_W | MM_X) != MM_E_RANGE || bt_page(b, BT_DATA + 8u, MM_NONE) != MM_E_RANGE ||
        bt_page(b, BT_DATA + 8u, 1ull << 32) != MM_E_RANGE || bt_page(b, 1ull << 40, MM_W) != MM_E_RANGE ||
        bt_page(b, ~0ull, MM_W) != MM_E_RANGE ||
        bt_req(b, MM_REQ_MAP_ANON, BT_DATA + 8u, 1, MM_W | MM_X, 0) != MM_E_RANGE ||
        bt_req(b, MM_REQ_MAP_ANON, BT_DATA + 8u, 1, 1ull << 32, 0) != MM_E_RANGE) {
        return 4;
    }
    /* A page there, other permissions, memory there. */
    if (bt_page(b, BT_STACK + BT_STACK_N - 1u, MM_W) != MM_E_STATE || bt_page(b, BT_ZERO, MM_X) != MM_E_STATE ||
        bt_req(b, MM_REQ_MAP_ANON, BT_ZERO + 3u, 4, MM_W, 0) != MM_E_STATE) {
        return 5;
    }
    /* A file without its capability. */
    if (bt_req(b, MM_REQ_MAP_FILE, BT_DATA + 8u, MM_MAP_FILE_ARG(1, 0), 0, 0) != MM_E_RANGE) {
        return 6;
    }
    /* An entry that can't run, a stack that can't be written, nothing there. */
    if (bt_req(b, MM_REQ_BUILT, (uint64_t)BT_DATA * J_PAGE, BT_SP, 0, 0) != MM_E_RANGE ||
        bt_req(b, MM_REQ_BUILT, 0, BT_SP, 0, 0) != MM_E_RANGE ||
        bt_req(b, MM_REQ_BUILT, BT_ENTRY, (uint64_t)(BT_TEXT + 1u) * J_PAGE, 0, 0) != MM_E_RANGE ||
        bt_req(b, MM_REQ_BUILT, BT_ENTRY, 0, 0, 0) != MM_E_RANGE) {
        return 7;
    }
    return 0;
}

#endif /* JOIST_USER_BUILD_H */
