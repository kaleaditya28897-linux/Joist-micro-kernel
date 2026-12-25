/* SPDX-License-Identifier: GPL-3.0-only */
/* internal.h - hooks between the core's source files. Not part of the API. */
#ifndef JOIST_CORE_INTERNAL_H
#define JOIST_CORE_INTERNAL_H

#include "joist/core.h"

#ifdef RUN_TRACE
/* The kernel's trace (kernel/arch/x86_64/run.c, built with -DRUN_TRACE
 * only; hand-off p7-trace): the core's own events, into the same ring.
 * Nothing here exists in any other build. */
enum {
    JOIST_TR_WAKE = 16,     /* t woken: a its result, b its state after */
    JOIST_TR_NOTIFY,        /* a notification signalled: a the object, b the bits; t the waiter woken, or none */
    JOIST_TR_NOSENDERS,     /* a badge's last sender gone: a the endpoint, b the badge; t 1 queued for its owner, 0 dropped */
    JOIST_TR_SPACE_DYING,   /* a space's destruction begins: a the space */
    JOIST_TR_SPACE_GONE,    /* and ends: a the space */
    JOIST_TR_DRAIN,         /* joist__drain_pending returns: a 1 preempted, b spaces | regions << 16 | frames << 32 still to do */
    JOIST_TR_REGION_DYING,  /* a region's range begins to be swept: a its record, b its tables */
    JOIST_TR_SEND_GONE      /* a counted send capability removed: a the endpoint, b the badge; t the senders left */
};
void joist__trace(uint32_t kind, uint32_t t, uint64_t a, uint64_t b);
#define JOIST_TR(kind, t, a, b) joist__trace((kind), (t), (a), (b))
#else
#define JOIST_TR(kind, t, a, b) ((void)0)
#endif

/* A space operations may act on: live, and not being destroyed (0016: a
 * dying space acts as dead and accepts no capability). */
static inline int joist__usable(const struct joist_kernel *k, uint32_t cs)
{
    return k->cs[cs].live && !k->cs[cs].dying;
}

#include <stddef.h>

/* The core builds both on the host (model/'s tests) and freestanding in the
 * kernel, which has no C library: kernel/lib/string.c provides memset. The
 * invariant checkers' messages are formatted with snprintf on the host; in
 * the kernel they keep the bare format text, which still names the
 * invariant and is enough for a debug build that runs the checks. */
#if __STDC_HOSTED__
#include <stdio.h>
#include <string.h>
#define JOIST_FMT(msg, msglen, ...) ((void)snprintf((msg), (msglen), __VA_ARGS__))
#else
void *memset(void *dst, int c, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void joist__fmt_bare(char *msg, unsigned msglen, const char *fmt);
#define JOIST_FMT(msg, msglen, ...) joist__fmt_bare((msg), (msglen), JOIST_FMT_FIRST(__VA_ARGS__, 0))
#define JOIST_FMT_FIRST(first, ...) (first)
#endif

/* I9's host stand-in for WCET: every loop an operation runs counts one unit
 * of work per iteration, so a test can bound each operation's work. The
 * invariant checks don't count; they aren't operations. */
#define JOIST_WORK(k) ((k)->work++)

/* The capability in slot of space cs, or NULL if the slot is out of range
 * or its leaf is absent (both are JOIST_E_RANGE to callers). cs must be a
 * valid space index. O(1). */
struct joist_cap *joist__slot(struct joist_kernel *k, uint32_t cs, joist_slot slot);
const struct joist_cap *joist__slot_c(const struct joist_kernel *k, uint32_t cs, joist_slot slot);
/* The JOIST_CNODE_LEAF slots of leaf l of space cs, or NULL if absent: how
 * every walk over a space's capabilities goes (leaf by leaf, skipping absent
 * ones). l < JOIST_CNODE_ROOT. */
struct joist_cap *joist__leaf_slots(struct joist_kernel *k, uint32_t cs, uint32_t l);
const struct joist_cap *joist__leaf_slots_c(const struct joist_kernel *k, uint32_t cs, uint32_t l);

/* Free present, empty leaf `index` (not 0) of space cs, refunding its unit
 * to the space's quota (cspace.c). */
void joist__leaf_free(struct joist_kernel *k, uint32_t cs, uint32_t index);

/* Every capability creation and deletion goes through these two hooks, so
 * the per-endpoint RECV count (endpoint death, I5) and the per-badge send
 * accounting (no-senders, I4) can't drift from the capability tables. A
 * capability added with SEND and a badge on an endpoint needs its accounting
 * entry to exist already (joist__acct_reserve, called by mint). */
void joist__cap_added(struct joist_kernel *k, const struct joist_cap *c);
void joist__cap_removed(struct joist_kernel *k, const struct joist_cap *c);

/* Make sure an accounting entry exists for (obj, badge); allocates one if
 * needed. Only mint calls it, so derive and delete never allocate. */
joist_err joist__acct_reserve(struct joist_kernel *k, uint32_t obj, joist_badge badge);

/* An object's last capability is gone (called just before it is freed). */
void joist__object_freed(struct joist_kernel *k, uint32_t obj);

/* Wake every thread queued on obj with result r, emptying the queue.
 * Bounded by JOIST_MAX_THREADS. */
void joist__queue_wake_all(struct joist_kernel *k, uint32_t obj, joist_err r);

/* Kernel-side signal of a notification (no-senders, dead-name, Signal). */
void joist__notify_signal(struct joist_kernel *k, uint32_t obj, uint64_t bits);

/* Destroy every thread owned by cs (before its capabilities are deleted). */
void joist__threads_destroy_owned(struct joist_kernel *k, joist_cspace cs);

/* Queue helpers shared by IPC and notifications. */
void joist__wake(struct joist_kernel *k, uint32_t t, joist_err result);
void joist__q_push(struct joist_kernel *k, uint32_t obj, joist_queue_kind kind, uint32_t t);
uint32_t joist__q_pop(struct joist_kernel *k, uint32_t obj);
uint64_t joist__deadline(const struct joist_kernel *k, uint64_t timeout);

/* A capability in cs's slot naming a live object of `type`, with CONTROL:
 * JOIST_E_RANGE/JOIST_E_DEAD (space), JOIST_E_RANGE, JOIST_E_EMPTY,
 * JOIST_E_TYPE, JOIST_E_RIGHTS, JOIST_E_GONE (sched.c). */
joist_err joist__control_cap(const struct joist_kernel *k, joist_cspace cs, joist_slot slot,
                             joist_obj_type type, uint32_t *obj);
/* Cancel t's blocking operation: dequeue it and wake it with result (ipc.c). */
void joist__cancel(struct joist_kernel *k, uint32_t t, joist_err result);
/* A fault in t, as a Call on endpoint obj with that badge (ipc.c). */
joist_err joist__fault_call(struct joist_kernel *k, uint32_t t, uint32_t obj, joist_badge badge,
                            int with_cap, const struct joist_msg *m);
/* Running thread t's pager passed its fault on with code (0027): the fault
 * Call to its exception handler, or, with none usable, its task ends (the
 * root's thread alone), as joist_fault's would (fault.c). */
void joist__fault_pass(struct joist_kernel *k, uint32_t t, uint64_t code);

/* Frames and page tables (map.c). */
/* The last capability to obj is gone: 1 if it is a frame still mapped or
 * lent, now dying and kept; 0 if it is to be freed now. */
int joist__frame_last_ref(struct joist_kernel *k, uint32_t obj);
/* Frame obj was just killed (0022): the sweep unmaps it everywhere. */
void joist__frame_killed(struct joist_kernel *k, uint32_t obj);
/* A dying space's tables, one last-level table per unit of *done (while
 * under k->preempt): 1 if preempted, 0 when swept. */
int joist__space_tables_sweep(struct joist_kernel *k, uint32_t s, uint32_t *done);
/* A swept space's tables are gone: the frames lent for them are their
 * owners' again (freed if dying). */
void joist__space_tables_gone(struct joist_kernel *k, uint32_t s);
/* Unmap the dying frames everywhere, as joist__space_tables_sweep. */
int joist__frames_sweep(struct joist_kernel *k, uint32_t *done);
unsigned joist__check_map(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free);
/* The page-table work of map, unmap_range and protect, once the caller has
 * checked capabilities, rights and the run (map.c): shared with the region
 * calls (0030). */
joist_err joist__map_pages(struct joist_kernel *k, uint32_t space, uint32_t fo, uint64_t off,
                           uint64_t npages, uint64_t va, unsigned perms, int ceil_w);
void joist__unmap_pages(struct joist_kernel *k, uint32_t space, uint64_t va, uint64_t npages);
joist_err joist__protect_pages(struct joist_kernel *k, uint32_t space, uint64_t va,
                               uint64_t npages, unsigned perms);
int joist__bad_perms(unsigned perms);
int joist__bad_run(uint64_t va, uint64_t npages);
/* Whether space has a last-level table covering va; its entry for va, or 0. */
int joist__has_table(const struct joist_kernel *k, uint32_t space, uint64_t va);
uint64_t joist__pte(const struct joist_kernel *k, uint32_t space, uint64_t va);
/* A region's extent naming frame f is gone: f is freed if nothing else keeps
 * it (map.c). */
void joist__frame_extent_gone(struct joist_kernel *k, uint32_t f);
/* Regions (region.c, 0030). Whether [va, va + npages) of space meets one of
 * its regions; O(JOIST_REGIONS_PER_TASK). */
int joist__region_meets(const struct joist_kernel *k, uint32_t space, uint64_t va, uint64_t npages);
/* Whether pages [va, va + npages) of the space lie inside one live region
 * of it (not killed, not dying): pages never COW-shared (0030, 0032).
 * O(JOIST_REGIONS_PER_TASK). */
int joist__region_holds(const struct joist_kernel *k, uint32_t space, uint64_t va, uint64_t npages);
/* Region object obj was killed, or its last capability went: its range is
 * unmapped on the work list. */
void joist__region_ends(struct joist_kernel *k, uint32_t obj);
/* The dying regions' ranges, a table per unit of *done, as
 * joist__frames_sweep: 1 if preempted, 0 when done. */
int joist__regions_sweep(struct joist_kernel *k, uint32_t *done);
/* Space s is finishing: its regions lose their task (and their extents). */
void joist__regions_space_gone(struct joist_kernel *k, uint32_t s);
unsigned joist__check_region(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free);

/* Free object obj, whose last capability is gone (cspace.c). */
void joist__obj_free(struct joist_kernel *k, uint32_t obj);
/* Its quota unit back to its donor and every field cleared: the end of
 * joist__obj_free, alone for an object nothing waits on and nothing
 * notifies of, with no lifecycle (a frame, map.c). */
void joist__obj_clear(struct joist_kernel *k, uint32_t obj);
/* The object the next one made will be (the last freed, or the first never
 * used), without taking it: 0 if none is free. O(1). */
int joist__obj_peek(const struct joist_kernel *k, uint32_t *obj);
/* Take obj, which joist__obj_peek just gave, off the free objects. O(1). */
void joist__obj_take(struct joist_kernel *k, uint32_t obj);
/* A task capability with CONTROL to `space` in cs's slot dst, paid by cs,
 * and space's task object (task.c). */
joist_err joist__task_cap_new(struct joist_kernel *k, joist_cspace cs, joist_slot dst,
                              uint32_t space);

/* Under CBMC, which invariant check fired: the line of its VIOLATION, in
 * a global the trace shows (the checker runs there with no message). */
#ifdef JOIST_CBMC
extern unsigned joist__cbmc_line;
#define JOIST_CBMC_NOTE(l) (joist__cbmc_line = (l))
#else
#define JOIST_CBMC_NOTE(l) ((void)0)
#endif

/* Scheduling-context donation (sched.c). */
/* A Call from `from` was delivered to `to`: lend from's context if `to` is
 * passive. */
void joist__sc_donate(struct joist_kernel *k, uint32_t from, uint32_t to);
/* Thread x wakes or dies: take back the context it lent, along the chain. */
void joist__sc_reclaim(struct joist_kernel *k, uint32_t x);
/* Thread h stops serving (receives again, waits, dies): give a borrowed
 * context back to its lender. */
void joist__sc_giveback(struct joist_kernel *k, uint32_t h);
/* A thread serving with no loan and on nothing goes on its fallback, if it
 * has one (0025): from a wake-up, or the fallback just bound. */
void joist__sc_fallback(struct joist_kernel *k, uint32_t t);
/* Thread t is being destroyed: unwind its donation links, unbind its own
 * context. */
/* Thread t is about to be stopped, destroyed or have its registers touched
 * from outside: off whatever CPU it is on (the kernel's hook first). */
void joist__off_cpu(struct joist_kernel *k, uint32_t t);

/* The run queues (sched.c): put thread t where it belongs now, after
 * anything that may have changed whether it can run, whether it is on a
 * CPU, its context or its place in line. On a queue if and only if it can
 * run and is on no CPU (I14). */
void joist__rq_file(struct joist_kernel *k, uint32_t t);
static inline void joist__rq_sync(struct joist_kernel *k, uint32_t t)
{
    /* Held (the kernel holds them for every system call): note it, once.
     * Inline, since most calls are this, and most of those find it noted. */
    if (k->rq_hold != 0 && t < JOIST_MAX_THREADS) {
        if (k->th[t].rq_dirty != 0) {
            return; /* noted already */
        }
        if (k->rq_npend < JOIST_MAX_THREADS) {
            k->th[t].rq_dirty = 1;
            k->rq_pend[k->rq_npend++] = t;
            return;
        }
        /* (No room to note it, which a record cleared for reuse while noted
         * could cause: filed now, which is never wrong.) */
    }
    joist__rq_file(k, t);
}
/* (joist_sched_hold and joist_sched_settle, core.h, hold the queues: the
 * rendezvous paths in ipc.c use them too.) */
void joist__sc_thread_gone(struct joist_kernel *k, uint32_t t);
/* Bind context object so to thread t (both valid and live): sc_bind's
 * effect once its capabilities are checked; tests use it for fixture
 * threads, which have no thread capability. JOIST_E_OCCUPIED as sc_bind. */
joist_err joist__sc_bind_thread(struct joist_kernel *k, uint32_t so, uint32_t t);
/* A scheduling context's last capability is gone. */
void joist__sc_freed(struct joist_kernel *k, uint32_t obj);
unsigned joist__check_sched(const struct joist_kernel *k, char *msg, unsigned msglen,
                            int msg_free);

/* A reply object's last capability is gone (ipc.c). */
void joist__reply_obj_freed(struct joist_kernel *k, uint32_t obj);

/* Task lifecycle (task.c). */
void joist__space_destroy(struct joist_kernel *k, uint32_t s);
/* Sweep the work list; 1 if k->preempt stopped it with work left. */
int joist__drain_pending(struct joist_kernel *k);
void joist__lifecycle_freed(struct joist_kernel *k, uint32_t obj);
/* Delete one capability with no argument checks and no draining. */
void joist__cap_delete_slot(struct joist_kernel *k, uint32_t s, joist_slot slot);
/* Copy a capability from one space to another (needs GRANT on the source;
 * rights masked, never grown). A stand-in for capability transfer in
 * messages, which is still open; used only by tests until then. */
joist_err joist__cap_grant(struct joist_kernel *k, joist_cspace from, joist_slot src,
                           joist_cspace to, joist_slot dst, joist_rights mask);
unsigned joist__check_task(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free);

/* Structural invariants of IPC and of notifications/lifetime events.
 * Each returns the number of violations and writes the first into msg if
 * msg_free. */
/* Thread t was stopped (thread_suspend) before an operation that woke it
 * and went on at once with another wait (a pager's PASS, 0027): stopped
 * again, blocked or suspended as it now is (0010, amended 2026-12-03). */
void joist__stop_again(struct joist_kernel *k, uint32_t t);
unsigned joist__check_ipc(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free);
unsigned joist__check_notify(const struct joist_kernel *k, char *msg, unsigned msglen,
                             int msg_free);

#endif /* JOIST_CORE_INTERNAL_H */
