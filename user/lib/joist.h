/* SPDX-License-Identifier: GPL-3.0-only */
/* joist.h - the Joist system calls from user mode (Phase 3 step 4;
 * docs/abi.md, *Encoding*; the kernel side is kernel/sys/abi.h, and
 * kernel/test/test_abi_user.c checks at compile time that the numbers here
 * are the kernel's).
 *
 * Header only, freestanding. One raw call, j_syscall, loads and returns
 * every register the ABI uses; the wrappers below are that call with the
 * registers named. Results are J_OK (0) or a J_E_* code. */
#ifndef JOIST_USER_JOIST_H
#define JOIST_USER_JOIST_H

#include <stddef.h>
#include <stdint.h>

/* Result codes (docs/abi.md). */
enum {
    J_OK = 0, J_E_RANGE, J_E_EMPTY, J_E_OCCUPIED, J_E_RIGHTS, J_E_NOMEM, J_E_BADGE, J_E_TYPE,
    J_E_DEAD, J_E_TIMEOUT, J_E_GONE, J_E_PEER, J_E_NOREPLY, J_E_STATE, J_E_ABORTED
};

/* Object types, rights, mapping permissions. */
enum { J_ENDPOINT = 1, J_NOTIFICATION, J_TASK, J_THREAD, J_REPLY, J_SCHED, J_FRAME, J_REGION };
#define J_R_SEND    0x1u
#define J_R_RECV    0x2u
#define J_R_KILL    0x4u /* on frames: obj_kill (0022) */
#define J_R_GRANT   0x8u
#define J_R_ALL     0xfu
#define J_R_CONTROL J_R_SEND
#define J_R_WRITE   J_R_RECV
#define J_R_MAP     J_R_RECV /* on regions: map in it (0030) */
#define J_MAP_W     1u
#define J_MAP_X     2u

#define J_FOREVER   UINT64_MAX
#define J_MS        1000000ull /* times are in nanoseconds */
#define J_SLOT_NONE 0xffffffffu
#define J_SLOT_SELF 0xfffffffeu /* no call over pages takes it since 0020: J_ROOT_SELF */
/* The root task's own task capability, and the frame lent to its space for
 * its page tables (kernel/arch/x86_64/run.h, RUN_ROOT_SELF and
 * RUN_ROOT_TABLES). */
#define J_ROOT_SELF   5u
#define J_ROOT_TABLES 6u
#define J_PAGE      4096u
#define J_MAP_SPAN  512u /* pages one mapping may span */
/* map_query's answer per page (0020): 0 absent, else J_QUERY_PRESENT with
 * the permissions (1 W, 2 X), J_QUERY_CEIL_W, and J_QUERY_FRAME with the
 * page offset in bits 32-63 for the frame named. */
#define J_QUERY_MAX     64u
#define J_QUERY_CEIL_W  0x4u
#define J_QUERY_PRESENT 0x8u
#define J_QUERY_FRAME   0x10u

/* Call numbers. */
enum {
    J_SYS_DEBUG_WRITE = 1, J_SYS_EXIT = 2, J_SYS_DEBUG_COUNTERS = 3,
    J_SYS_CALL = 10, J_SYS_RECV, J_SYS_REPLY, J_SYS_REPLY_RECV, J_SYS_SIGNAL, J_SYS_WAIT,
    J_SYS_RECV_SLOTS, J_SYS_REPLY_SAVE, J_SYS_REPLY_SAVED,
    J_SYS_OBJ_CREATE = 20, J_SYS_CAP_DERIVE, J_SYS_CAP_MINT, J_SYS_CAP_DELETE, J_SYS_CAP_READ,
    J_SYS_CAP_GIVE, J_SYS_CSPACE_GROW, J_SYS_CSPACE_SHRINK, J_SYS_CAP_COPY_BATCH, J_SYS_OBJ_KILL,
    J_SYS_TASK_CREATE = 30, J_SYS_TASK_DESTROY, J_SYS_THREAD_SPAWN, J_SYS_THREAD_KILL,
    J_SYS_THREAD_SUSPEND, J_SYS_THREAD_RESUME, J_SYS_THREAD_ABORT, J_SYS_THREAD_SET_FAULT,
    J_SYS_TASK_SET_FAULT,
    J_SYS_FRAME_SPLIT = 40, J_SYS_MAP, J_SYS_UNMAP, J_SYS_MAP_REPLACE, J_SYS_PROTECT,
    J_SYS_SPACE_DONATE, J_SYS_MAP_QUERY,
    J_SYS_SC_CREATE = 50, J_SYS_SC_BIND, J_SYS_SC_UNBIND, J_SYS_TASK_SET_MCP, J_SYS_YIELD,
    J_SYS_SC_BIND_FALLBACK, J_SYS_CLOCK,
    J_SYS_CONTINUE = 60, J_SYS_TASK_REAP, J_SYS_TASK_DESCENDANT, J_SYS_NOSENDERS_NEXT,
    J_SYS_BIND_NOSENDERS, J_SYS_REQUEST_DEADNAME,
    J_SYS_THREAD_READ_REGS = 70, J_SYS_THREAD_WRITE_REGS, J_SYS_IPC_BUFFER,
    J_SYS_REGION_CREATE = 80, J_SYS_REGION_ADD, J_SYS_REGION_MAP, J_SYS_REGION_UNMAP,
    J_SYS_REGION_PROTECT,
    J_SYS_THREAD_WINDOW = 86, J_SYS_REPLY_READ, J_SYS_REPLY_WRITE,
    J_SYS_TASK_SET_PAGER = 89, J_SYS_THREAD_SET_TLS
};

/* Every register a call takes or returns. */
struct j_regs {
    uint64_t rax, rdi, rsi, rdx, r10, r8, r9, r12, r13, r14, r15;
};

static inline void j_syscall(struct j_regs *r)
{
    register uint64_t r10 __asm__("r10") = r->r10;
    register uint64_t r8 __asm__("r8") = r->r8;
    register uint64_t r9 __asm__("r9") = r->r9;
    register uint64_t r12 __asm__("r12") = r->r12;
    register uint64_t r13 __asm__("r13") = r->r13;
    register uint64_t r14 __asm__("r14") = r->r14;
    register uint64_t r15 __asm__("r15") = r->r15;
    __asm__ volatile("syscall"
                     : "+a"(r->rax), "+D"(r->rdi), "+S"(r->rsi), "+d"(r->rdx), "+r"(r10), "+r"(r8),
                       "+r"(r9), "+r"(r12), "+r"(r13), "+r"(r14), "+r"(r15)
                     :
                     : "rcx", "r11", "memory");
    r->r10 = r10;
    r->r8 = r8;
    r->r9 = r9;
    r->r12 = r12;
    r->r13 = r13;
    r->r14 = r14;
    r->r15 = r15;
}

/* A call with up to four arguments and nothing but a result. */
static inline uint64_t j_sys4(uint64_t nr, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3)
{
    struct j_regs r = {.rax = nr, .rdi = a0, .rsi = a1, .rdx = a2, .r10 = a3};
    j_syscall(&r);
    return r.rax;
}

/* A message: four registers, and the capabilities it carries or brought
 * (docs/abi.md: count in bits 0-1, then per position a 16-bit slot and a
 * 4-bit rights mask). badge is set on receipt. */
struct j_msg {
    uint64_t r[4];
    uint64_t caps;  /* the capabilities, and the buffer's word count (J_WORDS) */
    uint64_t badge;
};
/* The IPC buffer (docs/abi.md, *Messages*): up to J_MSG_WORDS words of the
 * thread's buffer go with a message; their number shares R9 with the
 * capabilities. On receipt, J_WORDS(caps) words arrived in the receiver's
 * buffer, and J_LOST(caps) says words were sent that couldn't be placed. */
#define J_MSG_WORDS       512u
#define J_WORDS_SET(n)    ((uint64_t)(n) << 48)
#define J_WORDS(caps)     ((unsigned)(((caps) >> 48) & 0x3ffu))
#define J_LOST(caps)      ((unsigned)((caps) >> 63))
/* Register this thread's IPC buffer: a page-aligned page of its own, or
 * NULL for none. */
static inline uint64_t j_ipc_buffer(void *page);
#define J_CAPS1(slot, mask) (1u | (uint64_t)(slot) << 2 | (uint64_t)(mask) << 18)
#define J_CAPS2(s0, m0, s1, m1) \
    (2u | (uint64_t)(s0) << 2 | (uint64_t)(m0) << 18 | (uint64_t)(s1) << 22 | (uint64_t)(m1) << 38)
#define J_CAPS_COUNT(caps)  ((unsigned)((caps) & 3u))
#define J_CAPS_SLOT(caps, i) ((unsigned)(((caps) >> (2u + 20u * (i))) & 0xffffu))

static inline uint64_t j_ipc(uint64_t nr, uint64_t slot, uint64_t timeout, struct j_msg *m)
{
    struct j_regs r = {.rax = nr, .rdi = slot, .rsi = timeout, .r9 = m->caps,
                       .r12 = m->r[0], .r13 = m->r[1], .r14 = m->r[2], .r15 = m->r[3]};
    j_syscall(&r);
    m->r[0] = r.r12;
    m->r[1] = r.r13;
    m->r[2] = r.r14;
    m->r[3] = r.r15;
    m->caps = r.r9;
    m->badge = r.rdx;
    return r.rax;
}

/* IPC: m goes out and the answer comes back in it. */
static inline uint64_t j_call(uint64_t ep, struct j_msg *m, uint64_t timeout)
{
    return j_ipc(J_SYS_CALL, ep, timeout, m);
}
static inline uint64_t j_recv(uint64_t ep, struct j_msg *m, uint64_t timeout)
{
    return j_ipc(J_SYS_RECV, ep, timeout, m);
}
static inline uint64_t j_reply(struct j_msg *m)
{
    return j_ipc(J_SYS_REPLY, 0, 0, m);
}
static inline uint64_t j_reply_recv(uint64_t ep, struct j_msg *m, uint64_t timeout)
{
    return j_ipc(J_SYS_REPLY_RECV, ep, timeout, m);
}
static inline uint64_t j_recv_slots(uint64_t s0, uint64_t s1, uint64_t n)
{
    return j_sys4(J_SYS_RECV_SLOTS, s0, s1, n, 0);
}

static inline uint64_t j_ipc_buffer(void *page)
{
    return j_sys4(J_SYS_IPC_BUFFER, (uint64_t)(uintptr_t)page, 0, 0, 0);
}

/* Deferred replies: the reply capability into a reply object, and the
 * answer through it later. */
static inline uint64_t j_reply_save(uint64_t robj)
{
    return j_sys4(J_SYS_REPLY_SAVE, robj, 0, 0, 0);
}
static inline uint64_t j_reply_saved(uint64_t robj, struct j_msg *m)
{
    return j_ipc(J_SYS_REPLY_SAVED, robj, 0, m);
}

/* Notifications: *bits is the word a Wait returns. */
static inline uint64_t j_signal(uint64_t n)
{
    return j_sys4(J_SYS_SIGNAL, n, 0, 0, 0);
}
static inline uint64_t j_wait(uint64_t n, uint64_t timeout, uint64_t *bits)
{
    struct j_msg m = {0};
    uint64_t e = j_ipc(J_SYS_WAIT, n, timeout, &m);
    *bits = e == J_OK ? m.badge : 0;
    return e;
}

/* Lifetime notifications (docs/abi.md): no-senders on an endpoint one
 * holds RECV on, the badges it queued one at a time (0 when none is), and
 * a dead-name registration on any endpoint. */
static inline uint64_t j_bind_nosenders(uint64_t ep, uint64_t n)
{
    return j_sys4(J_SYS_BIND_NOSENDERS, ep, n, 0, 0);
}
static inline uint64_t j_nosenders_next(uint64_t ep, uint64_t *badge)
{
    struct j_regs r = {.rax = J_SYS_NOSENDERS_NEXT, .rdi = ep};
    j_syscall(&r);
    *badge = r.rax == J_OK ? r.rdx : 0;
    return r.rax;
}
static inline uint64_t j_request_deadname(uint64_t ep, uint64_t n)
{
    return j_sys4(J_SYS_REQUEST_DEADNAME, ep, n, 0, 0);
}

/* Capabilities and objects. */
static inline uint64_t j_obj_create(uint64_t type, uint64_t dst)
{
    return j_sys4(J_SYS_OBJ_CREATE, type, dst, 0, 0);
}
static inline uint64_t j_cap_derive(uint64_t src, uint64_t dst, uint64_t mask)
{
    return j_sys4(J_SYS_CAP_DERIVE, src, dst, mask, 0);
}
static inline uint64_t j_cap_mint(uint64_t src, uint64_t dst, uint64_t mask, uint64_t badge)
{
    return j_sys4(J_SYS_CAP_MINT, src, dst, mask, badge);
}
static inline uint64_t j_cap_delete(uint64_t slot)
{
    return j_sys4(J_SYS_CAP_DELETE, slot, 0, 0, 0);
}
static inline uint64_t j_cap_give(uint64_t task, uint64_t src, uint64_t dst, uint64_t mask)
{
    return j_sys4(J_SYS_CAP_GIVE, task, src, dst, mask);
}
/* The batched copy for fork (0022): each capability in slots [first,
 * first + count) (count <= J_COPY_BATCH) with GRANT goes to the same slot of
 * the task, rights & mask, badge kept; receive rights only with
 * J_COPY_RECV. *done is how many slots were dealt with (count unless it
 * stopped at an occupied slot, J_E_OCCUPIED, or a leaf the task lacks,
 * J_E_RANGE: go on from first + *done), *skipped a bit per slot skipped. */
#define J_COPY_BATCH 32u
#define J_COPY_RECV  1u
static inline uint64_t j_cap_copy_batch(uint64_t task, uint64_t first, uint64_t count,
                                        uint64_t mask, uint64_t flags, uint64_t *done,
                                        uint64_t *skipped)
{
    struct j_regs r = {.rax = J_SYS_CAP_COPY_BATCH, .rdi = task, .rsi = first, .rdx = count,
                       .r10 = mask, .r8 = flags};
    j_syscall(&r);
    *done = r.rdx;
    *skipped = r.r8;
    return r.rax;
}
/* Kill the object (a frame) in slot: every capability to it, anywhere, then
 * fails J_E_GONE; needs J_R_KILL (0022). */
static inline uint64_t j_obj_kill(uint64_t slot)
{
    return j_sys4(J_SYS_OBJ_KILL, slot, 0, 0, 0);
}
/* Add leaf `leaf` to the caller's capability table: 128 more slots, from
 * slot leaf * 128. */
static inline uint64_t j_cspace_grow(uint64_t leaf)
{
    return j_sys4(J_SYS_CSPACE_GROW, leaf, 0, 0, 0);
}
/* The same for the task in slot `task` (which needs J_R_CONTROL; 0036): its
 * table gets the leaf, its quota pays. On the wire: the slot plus one. */
static inline uint64_t j_cspace_grow_task(uint64_t leaf, uint64_t task)
{
    return j_sys4(J_SYS_CSPACE_GROW, leaf, task + 1u, 0, 0);
}
static inline uint64_t j_cspace_shrink(uint64_t leaf)
{
    return j_sys4(J_SYS_CSPACE_SHRINK, leaf, 0, 0, 0);
}
/* A frame capability's size in pages, or 0 if slot isn't a frame (R10 is
 * then the object's identity: j_cap_ident). */
static inline uint64_t j_frame_pages(uint64_t slot)
{
    struct j_regs r = {.rax = J_SYS_CAP_READ, .rdi = slot};
    j_syscall(&r);
    return r.rax == J_OK && (r.rdx & 0xffu) == J_FRAME ? r.r10 : 0;
}

/* A capability's identity (0035), for any type but a frame: equal for two
 * capabilities exactly when they name one object (alive or dead, while it
 * lasts); 0 if slot is empty or a frame's. Its object's index plus one in
 * bits 0-31, the index's generation in 32-63 (J_IDENT_OBJ, J_IDENT_GEN). */
static inline uint64_t j_cap_ident(uint64_t slot)
{
    struct j_regs r = {.rax = J_SYS_CAP_READ, .rdi = slot};
    j_syscall(&r);
    return r.rax == J_OK && (r.rdx & 0xffu) != J_FRAME ? r.r10 : 0;
}

/* The same of an endpoint capability alone (0033): 0 if slot isn't one. */
static inline uint64_t j_endpoint_ident(uint64_t slot)
{
    struct j_regs r = {.rax = J_SYS_CAP_READ, .rdi = slot};
    j_syscall(&r);
    return r.rax == J_OK && (r.rdx & 0xffu) == J_ENDPOINT ? r.r10 : 0;
}
#define J_IDENT_OBJ(id) ((uint32_t)((id) & 0xffffffffu) - 1u)
#define J_IDENT_GEN(id) ((uint32_t)((id) >> 32))

/* Tasks, threads, memory. */
static inline uint64_t j_task_create(uint64_t donation, uint64_t dst)
{
    return j_sys4(J_SYS_TASK_CREATE, donation, dst, 0, 0);
}
static inline uint64_t j_thread_spawn(uint64_t task, uint64_t dst, uint64_t pc, uint64_t sp)
{
    return j_sys4(J_SYS_THREAD_SPAWN, task, dst, pc, sp);
}
static inline uint64_t j_frame_split(uint64_t frame, uint64_t at, uint64_t dst)
{
    return j_sys4(J_SYS_FRAME_SPLIT, frame, at, dst, 0);
}
/* Pages [off, off + n) of a frame at va_page of a task (0020). */
static inline uint64_t j_map_run(uint64_t frame, uint64_t off, uint64_t n, uint64_t task,
                                 uint64_t va_page, uint64_t perms)
{
    struct j_regs r = {.rax = J_SYS_MAP, .rdi = frame, .rsi = off, .rdx = n, .r10 = task,
                       .r8 = va_page, .r9 = perms};
    j_syscall(&r);
    return r.rax;
}
/* The first page of a frame. */
static inline uint64_t j_map(uint64_t frame, uint64_t task, uint64_t va_page, uint64_t perms)
{
    return j_map_run(frame, 0, 1, task, va_page, perms);
}
/* As j_map_run, replacing pages [old_off, old_off + n) of old_frame there. */
static inline uint64_t j_map_replace(uint64_t frame, uint64_t off, uint64_t n, uint64_t task,
                                     uint64_t va_page, uint64_t perms, uint64_t old_frame,
                                     uint64_t old_off)
{
    struct j_regs r = {.rax = J_SYS_MAP_REPLACE, .rdi = frame, .rsi = off, .rdx = n, .r10 = task,
                       .r8 = va_page, .r9 = perms, .r12 = old_frame, .r13 = old_off};
    j_syscall(&r);
    return r.rax;
}
/* Whatever is mapped in [va_page, va_page + n) of a task. */
static inline uint64_t j_unmap_range(uint64_t task, uint64_t va_page, uint64_t n)
{
    return j_sys4(J_SYS_UNMAP, task, va_page, n, 0);
}
static inline uint64_t j_unmap(uint64_t task, uint64_t va_page)
{
    return j_unmap_range(task, va_page, 1);
}
static inline uint64_t j_protect(uint64_t task, uint64_t va_page, uint64_t n, uint64_t perms)
{
    return j_sys4(J_SYS_PROTECT, task, va_page, n, perms);
}
/* Regions (0030). An empty region of `tables` page tables from lo_page of a
 * task (CONTROL), allowing ceil (J_MAP_W, J_MAP_X), into slot dst. */
static inline uint64_t j_region_create(uint64_t task, uint64_t lo_page, uint64_t tables,
                                       uint64_t ceil, uint64_t dst)
{
    struct j_regs r = {.rax = J_SYS_REGION_CREATE, .rdi = task, .rsi = lo_page, .rdx = tables,
                       .r10 = ceil, .r8 = dst};
    j_syscall(&r);
    return r.rax;
}
/* Pages [off, off + n) of a frame as the region's next extent, its index in *ext. */
static inline uint64_t j_region_add(uint64_t region, uint64_t frame, uint64_t off, uint64_t n,
                                    uint64_t *ext)
{
    struct j_regs r = {.rax = J_SYS_REGION_ADD, .rdi = region, .rsi = frame, .rdx = off, .r10 = n};
    j_syscall(&r);
    if (r.rax == 0 && ext != 0) {
        *ext = r.rdx;
    }
    return r.rax;
}
/* Pages [page, page + n) of extent ext at va_page, inside the region. */
static inline uint64_t j_region_map(uint64_t region, uint64_t ext, uint64_t page, uint64_t n,
                                    uint64_t va_page, uint64_t perms)
{
    struct j_regs r = {.rax = J_SYS_REGION_MAP, .rdi = region, .rsi = ext, .rdx = page, .r10 = n,
                       .r8 = va_page, .r9 = perms};
    j_syscall(&r);
    return r.rax;
}
static inline uint64_t j_region_unmap(uint64_t region, uint64_t va_page, uint64_t n)
{
    return j_sys4(J_SYS_REGION_UNMAP, region, va_page, n, 0);
}
static inline uint64_t j_region_protect(uint64_t region, uint64_t va_page, uint64_t n,
                                        uint64_t perms)
{
    return j_sys4(J_SYS_REGION_PROTECT, region, va_page, n, perms);
}

/* Bulk data through the caller's windows (decision 0032). The calling
 * thread's read (kind J_WIN_READ) or write (J_WIN_WRITE) window: n bytes
 * from va, 0 for none; a write window inside one of its task's regions. */
#define J_WIN_READ  0u
#define J_WIN_WRITE 1u
static inline uint64_t j_thread_window(uint64_t kind, const void *va, uint64_t n)
{
    return j_sys4(J_SYS_THREAD_WINDOW, kind, (uint64_t)(uintptr_t)va, n, 0);
}
/* Through the reply the thread holds (reply: a reply object's slot, or
 * J_SLOT_NONE for its own): n bytes at off in the caller's read window to
 * dst, or from src to off in its write window; *done the bytes copied. */
static inline uint64_t j_reply_read(uint64_t reply, uint64_t off, void *dst, uint64_t n,
                                    uint64_t *done)
{
    struct j_regs r = {.rax = J_SYS_REPLY_READ, .rdi = reply, .rsi = off,
                       .rdx = (uint64_t)(uintptr_t)dst, .r10 = n};
    j_syscall(&r);
    *done = r.rdx;
    return r.rax;
}
static inline uint64_t j_reply_write(uint64_t reply, uint64_t off, const void *src, uint64_t n,
                                     uint64_t *done)
{
    struct j_regs r = {.rax = J_SYS_REPLY_WRITE, .rdi = reply, .rsi = off,
                       .rdx = (uint64_t)(uintptr_t)src, .r10 = n};
    j_syscall(&r);
    *done = r.rdx;
    return r.rax;
}
/* What is mapped at n (at most J_QUERY_MAX) pages from va_page of a task,
 * into buf; frame is the frame to report (J_SLOT_NONE: none). */
static inline uint64_t j_map_query(uint64_t task, uint64_t va_page, uint64_t n, uint64_t frame,
                                   uint64_t *buf)
{
    struct j_regs r = {.rax = J_SYS_MAP_QUERY, .rdi = task, .rsi = va_page, .rdx = n,
                       .r10 = frame, .r8 = (uint64_t)buf};
    j_syscall(&r);
    return r.rax;
}
/* Lend a frame to a task's space for its page tables (0021). */
static inline uint64_t j_space_donate(uint64_t task, uint64_t frame)
{
    return j_sys4(J_SYS_SPACE_DONATE, task, frame, 0, 0);
}

/* Thread control (0010): everything through a thread capability. */
static inline uint64_t j_thread_kill(uint64_t thread)
{
    return j_sys4(J_SYS_THREAD_KILL, thread, 0, 0, 0);
}
static inline uint64_t j_thread_suspend(uint64_t thread)
{
    return j_sys4(J_SYS_THREAD_SUSPEND, thread, 0, 0, 0);
}
static inline uint64_t j_thread_resume(uint64_t thread)
{
    return j_sys4(J_SYS_THREAD_RESUME, thread, 0, 0, 0);
}
static inline uint64_t j_thread_abort(uint64_t thread)
{
    return j_sys4(J_SYS_THREAD_ABORT, thread, 0, 0, 0);
}
/* A thread's registers: one record (the kernel's struct joist_regs). The
 * last word, J_RSTATE, is filled by thread_read_regs with where the thread
 * is (0010's amendment of 2026-12-03; core.h's JOIST_RS_*): its state in
 * bits 0-7 (J_RS_*), J_RS_STOPPED if it is blocked and stopped (suspended
 * while it waits: it stops when the wait ends). thread_write_regs ignores
 * it. A read or write of a thread whose call has ended but which hasn't
 * run since shows (or replaces) the call's outputs. */
enum { J_RAX, J_RBX, J_RCX, J_RDX, J_RSI, J_RDI, J_RBP, J_R8, J_R9, J_R10, J_R11, J_R12, J_R13,
       J_R14, J_R15, J_RSTATE, J_NREGS = 16 };
enum { J_RS_RUNNING = 1, J_RS_BLOCKED_SEND, J_RS_BLOCKED_RECV, J_RS_BLOCKED_REPLY, J_RS_BLOCKED_WAIT,
       J_RS_SUSPENDED };
#define J_RS_STATE(w) ((w) & 0xffu)
#define J_RS_STOPPED  0x100u
struct j_thread_regs {
    uint64_t pc, sp, flags, tls;
    uint64_t r[J_NREGS];
};
static inline uint64_t j_thread_read_regs(uint64_t thread, struct j_thread_regs *out)
{
    return j_sys4(J_SYS_THREAD_READ_REGS, thread, (uint64_t)(uintptr_t)out, 0, 0);
}
static inline uint64_t j_thread_write_regs(uint64_t thread, const struct j_thread_regs *in)
{
    return j_sys4(J_SYS_THREAD_WRITE_REGS, thread, (uint64_t)(uintptr_t)in, 0, 0);
}
/* The thread's TLS base alone (0010's amendment of 2026-12-02): a thread
 * capability with CONTROL and a user address (below 2^47), else J_E_RANGE
 * and nothing set. Its own: in effect when the call returns; another's:
 * the next time it enters user mode. No other register of either changes. */
static inline uint64_t j_thread_set_tls(uint64_t thread, uint64_t base)
{
    return j_sys4(J_SYS_THREAD_SET_TLS, thread, base, 0, 0);
}

/* Faults (0009): the handler is a slot in the thread's (or task's) own
 * space holding a send capability; a fault is a Call on it. The message:
 * r[0] the kind, r[1] the address, r[2] the error code, and a capability to
 * the faulting thread. The reply's r[0]: J_FAULT_RESUME, or anything else
 * to end the thread. */
enum { J_FAULT_PAGE = 1, J_FAULT_GP, J_FAULT_UD, J_FAULT_MATH, J_FAULT_OTHER };
#define J_FAULT_RESUME 0u
/* A fault message's r[0]: the kind, and a page fault's access beside it;
 * r[3] the faulting pc (core.h, Fault messages). */
#define J_FAULT_KIND(r0)   ((r0) & 0xffu)
#define J_FAULT_ACCESS(r0) (((r0) >> 8) & 0xffu)
#define J_ACCESS_READ    0x1u
#define J_ACCESS_WRITE   0x2u
#define J_ACCESS_EXEC    0x4u
#define J_ACCESS_PRESENT 0x8u
#define J_FAULT_NO_THREAD_CAP 0x1u /* set_fault flag: page faults bring no thread capability */
/* Fault routing (0027): a task's pager gets its page faults first, and may
 * answer J_FAULT_PASS with a POSIX code in r[1]; the exception handler (the
 * thread's, else the task's, above) then gets the fault with J_FAULT_PASSED
 * and the code in r[0] (J_FAULT_CODE), r[1]-r[3] as ever. A PASS from the
 * exception handler ends the thread; a pass with no exception handler, the
 * task. A code: glibc's si_code in bits 0-15, the signal in bits 16-23
 * (the owner, 2026-11-21: SEGV_ACCERR and BUS_ADRERR are both 2). */
#define J_FAULT_PASS   2u
#define J_FAULT_PASSED 0x10000u
#define J_FAULT_CODE(r0) ((r0) >> 32)
#define J_PASS_CODE(sig, si_code) (((uint64_t)(sig) << 16) | (uint64_t)(si_code))
#define J_PASS_SIGNAL(code)       (((code) >> 16) & 0xffu)
#define J_PASS_SI_CODE(code)      ((code) & 0xffffu)
#define J_SIGBUS  7u
#define J_SIGSEGV 11u
#define J_SEGV_MAPERR J_PASS_CODE(J_SIGSEGV, 1u)
#define J_SEGV_ACCERR J_PASS_CODE(J_SIGSEGV, 2u)
#define J_BUS_ADRERR  J_PASS_CODE(J_SIGBUS, 2u)
#define J_BUS_OBJERR  J_PASS_CODE(J_SIGBUS, 3u)
static inline uint64_t j_task_set_pager(uint64_t task, uint64_t pager, uint64_t flags)
{
    return j_sys4(J_SYS_TASK_SET_PAGER, task, pager, flags, 0);
}
static inline uint64_t j_thread_set_fault(uint64_t thread, uint64_t handler)
{
    return j_sys4(J_SYS_THREAD_SET_FAULT, thread, handler, 0, 0);
}
static inline uint64_t j_task_set_fault(uint64_t task, uint64_t handler)
{
    return j_sys4(J_SYS_TASK_SET_FAULT, task, handler, 0, 0);
}
static inline uint64_t j_thread_set_fault_flags(uint64_t thread, uint64_t handler, uint64_t flags)
{
    return j_sys4(J_SYS_THREAD_SET_FAULT, thread, handler, flags, 0);
}
static inline uint64_t j_task_set_fault_flags(uint64_t task, uint64_t handler, uint64_t flags)
{
    return j_sys4(J_SYS_TASK_SET_FAULT, task, handler, flags, 0);
}
static inline uint64_t j_task_destroy(uint64_t task)
{
    return j_sys4(J_SYS_TASK_DESTROY, task, 0, 0, 0);
}

/* The first live strict descendant of the caller with an id >= from, in
 * *id; E_EMPTY if there is none. */
static inline uint64_t j_task_descendant(uint64_t from, uint64_t *id)
{
    struct j_regs r = {.rax = J_SYS_TASK_DESCENDANT, .rdi = from};
    j_syscall(&r);
    *id = r.rdx;
    return r.rax;
}

/* Go on with destruction left pending (docs/abi.md, *Task destruction*): at
 * most `budget` slots, and never more than the kernel's own limit. *more is
 * whether any is left. */
static inline uint64_t j_continue(uint64_t budget, int *more)
{
    struct j_regs r = {.rax = J_SYS_CONTINUE, .rdi = budget};
    j_syscall(&r);
    *more = r.rdx != 0;
    return r.rax;
}

/* Scheduling contexts: a priority (0-255) and a budget per period, in
 * nanoseconds. A thread runs only on one: its own, or one lent by a caller. */
static inline uint64_t j_sc_create(uint64_t dst, uint64_t prio, uint64_t budget, uint64_t period)
{
    return j_sys4(J_SYS_SC_CREATE, dst, prio, budget, period);
}
static inline uint64_t j_sc_bind(uint64_t sc, uint64_t thread)
{
    return j_sys4(J_SYS_SC_BIND, sc, thread, 0, 0);
}
static inline uint64_t j_sc_unbind(uint64_t sc)
{
    return j_sys4(J_SYS_SC_UNBIND, sc, 0, 0, 0);
}
/* A passive thread's fallback (0025): it stays passive, and runs on this
 * only while serving with no loan (a caller that died, timed out or was
 * aborted mid-request), until it next receives or waits. */
static inline uint64_t j_sc_bind_fallback(uint64_t sc, uint64_t thread)
{
    return j_sys4(J_SYS_SC_BIND_FALLBACK, sc, thread, 0, 0);
}

/* What the kernel has in use (the root task only; kernel/sys/abi.h,
 * struct abi_counters). J_OK, J_E_RIGHTS or J_E_RANGE. */
struct j_counters {
    uint64_t objects, threads, spaces, leaves, mappings, pending, table_pool, frames_free;
    uint64_t rq_walks;    /* run-queue insert steps past a list's end, so far */
    uint64_t table_pages; /* lent pages the spaces' page tables use (0021) */
};
static inline uint64_t j_debug_counters(struct j_counters *out)
{
    return j_sys4(J_SYS_DEBUG_COUNTERS, (uint64_t)(uintptr_t)out, 0, 0, 0);
}

/* The time in nanoseconds since boot (monotonic), and the CPUs. J_OK. */
static inline uint64_t j_clock(uint64_t *ns, uint64_t *cpus)
{
    struct j_regs r = {.rax = J_SYS_CLOCK};
    j_syscall(&r);
    *ns = r.rdx;
    *cpus = r.r10;
    return r.rax;
}

/* Give up the rest of this turn: behind equals (decision 0014). */
static inline uint64_t j_yield(void)
{
    return j_sys4(J_SYS_YIELD, 0, 0, 0, 0);
}

/* Debug calls (Phase 2's convention: bytes written, or a negative code). */
static inline uint64_t j_debug_write(const void *p, uint64_t n)
{
    return j_sys4(J_SYS_DEBUG_WRITE, (uint64_t)(uintptr_t)p, n, 0, 0);
}
static inline __attribute__((noreturn)) void j_exit(uint64_t code)
{
    (void)j_sys4(J_SYS_EXIT, code, 0, 0, 0);
    for (;;) {
    }
}

/* Print a string, and a number in decimal: enough for test programs. */
static inline void j_puts(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    (void)j_debug_write(s, n);
}
static inline void j_putu(uint64_t v)
{
    char buf[20];
    size_t i = sizeof buf;
    do {
        buf[--i] = (char)('0' + v % 10u);
        v /= 10u;
    } while (v != 0);
    (void)j_debug_write(&buf[i], sizeof buf - i);
}

#endif /* JOIST_USER_JOIST_H */
