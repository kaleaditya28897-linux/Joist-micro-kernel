/* SPDX-License-Identifier: GPL-3.0-only */
/* ipc.c - threads, endpoint queues and synchronous IPC (Phase 1 work item 2;
 * invariants I6, I7, I10).
 *
 * Every operation touches a fixed number of threads and objects, except the
 * wake-everyone paths (endpoint destruction, joist_tick, destroying a space's
 * threads), which are bounded by JOIST_MAX_THREADS (I9). */
#include "internal.h"

uint64_t joist__deadline(const struct joist_kernel *k, uint64_t timeout)
{
    if (timeout == JOIST_FOREVER || k->now > JOIST_FOREVER - timeout) {
        return JOIST_FOREVER;
    }
    return k->now + timeout;
}

static joist_err running(const struct joist_kernel *k, joist_thread t)
{
    if (t >= JOIST_MAX_THREADS) {
        return JOIST_E_RANGE;
    }
    return k->th[t].state == JOIST_T_RUNNING ? JOIST_OK : JOIST_E_STATE;
}

void joist__wake(struct joist_kernel *k, uint32_t t, joist_err result)
{
    struct joist_thread_rec *r = &k->th[t];
    r->state = JOIST_T_RUNNING;
    r->deadline = JOIST_FOREVER;
    r->result = result;
    r->ready_seq = ++k->ready_seq; /* ready again: behind its equals */
    k->resched = 1; /* and some CPU may deserve it */
    if (r->sc_to != 0) {
        joist__sc_reclaim(k, t); /* a caller waking, however, takes its time back */
    }
    /* A fault call that ends without the handler's reply (handler gone,
     * aborted) leaves the fault unresolved: the thread stops (0009). */
    if (r->faulting && result != JOIST_OK) {
        r->faulting = 0;
        r->fault_route = 0;
        r->state = JOIST_T_SUSPENDED;
    }
    /* A stopped thread (thread_suspend while it waited; 0010, amended
     * 2026-12-03): its wait is over, its result in its record, and it
     * stops here instead of becoming ready. Every way out of a wait comes
     * through here; a direct hand-over to it then finds it not running
     * (joist_sched_handed) and switches to no one. */
    if (r->stopped) {
        r->stopped = 0;
        r->state = JOIST_T_SUSPENDED;
    }
    /* Woken with no context (a passive thread's Recv timed out or was
     * aborted; a passive caller's loan came back empty): its fallback, if
     * it has one (0025). A Call delivered to it next replaces it. */
    joist__sc_fallback(k, t);
    joist__rq_sync(k, t); /* ready: on its queue (or not, if it stopped) */
    JOIST_TR(JOIST_TR_WAKE, t, (uint64_t)result, r->state);
}

void joist__stop_again(struct joist_kernel *k, uint32_t t)
{
    struct joist_thread_rec *r = &k->th[t];
    if (r->state == JOIST_T_BLOCKED_SEND || r->state == JOIST_T_BLOCKED_RECV ||
        r->state == JOIST_T_BLOCKED_REPLY || r->state == JOIST_T_BLOCKED_WAIT) {
        r->stopped = 1; /* still in a wait: stopped when it ends */
    } else if (r->state == JOIST_T_RUNNING) {
        joist__off_cpu(k, t);
        r->state = JOIST_T_SUSPENDED; /* (a wait that ended at once) */
        joist__rq_sync(k, t);
    }
}

/* ---- endpoint queues: doubly linked through thread records, O(1) ---- */

void joist__q_push(struct joist_kernel *k, uint32_t obj, joist_queue_kind kind, uint32_t t)
{
    struct joist_object *e = &k->obj[obj];
    struct joist_thread_rec *r = &k->th[t];
    r->ep = obj + 1u;
    r->qnext = 0;
    r->qprev = e->qtail;
    if (e->qtail != 0) {
        k->th[e->qtail - 1u].qnext = t + 1u;
    } else {
        e->qhead = t + 1u;
        e->qkind = (uint8_t)kind;
    }
    e->qtail = t + 1u;
}

/* Remove thread t from the queue of object obj (an index), which must be the
 * queue it is on. The caller names the object rather than this function
 * reading it from the thread's ep field, so the index used is always one the
 * caller has checked. */
static void q_remove(struct joist_kernel *k, uint32_t t, uint32_t obj)
{
    struct joist_thread_rec *r = &k->th[t];
    struct joist_object *e = &k->obj[obj];
    if (r->qprev != 0) {
        k->th[r->qprev - 1u].qnext = r->qnext;
    } else {
        e->qhead = r->qnext;
    }
    if (r->qnext != 0) {
        k->th[r->qnext - 1u].qprev = r->qprev;
    } else {
        e->qtail = r->qprev;
    }
    if (e->qhead == 0) {
        e->qkind = JOIST_Q_NONE;
    }
    r->ep = 0;
    r->qprev = 0;
    r->qnext = 0;
}

uint32_t joist__q_pop(struct joist_kernel *k, uint32_t obj)
{
    uint32_t t = k->obj[obj].qhead - 1u;
    q_remove(k, t, obj);
    return t;
}

void joist__cancel(struct joist_kernel *k, uint32_t t, joist_err result)
{
    struct joist_thread_rec *r = &k->th[t];
    if ((r->state == JOIST_T_BLOCKED_SEND || r->state == JOIST_T_BLOCKED_RECV ||
         r->state == JOIST_T_BLOCKED_WAIT) &&
        r->ep != 0) {
        q_remove(k, t, r->ep - 1u);
    }
    /* A caller in BLOCKED_REPLY simply stops waiting: the server's reply
     * capability goes stale, and its Reply gets JOIST_E_PEER. */
    joist__wake(k, t, result);
}

/* Look up an endpoint capability in the thread's space and check a right. */
static joist_err ep_lookup(const struct joist_kernel *k, joist_thread t, joist_slot slot,
                           joist_rights need, uint32_t *obj, joist_badge *badge)
{
    const struct joist_cap *c = joist__slot_c(k, k->th[t].cs, slot);
    if (c == NULL) {
        return JOIST_E_RANGE;
    }
    if (c->obj == 0) {
        return JOIST_E_EMPTY;
    }
    if (c->type != JOIST_OBJ_ENDPOINT) {
        return JOIST_E_TYPE;
    }
    if ((c->rights & need) == 0) {
        return JOIST_E_RIGHTS;
    }
    if (k->obj[c->obj - 1u].dead) {
        return JOIST_E_GONE; /* I5: the server is gone; every use fails */
    }
    *obj = c->obj - 1u;
    *badge = c->badge;
    return JOIST_OK;
}

/* ---- capability transfer (Phase 3 step 3; docs/abi.md) ---- */

/* Check, at send time, the capabilities message m names in space cs: at
 * most JOIST_MSG_CAPS, each slot in range, occupied and holding GRANT. A
 * failure here fails the whole operation before it changes anything. */
static joist_err xfer_check(const struct joist_kernel *k, uint32_t cs, uint64_t buf,
                            const struct joist_msg *m)
{
    if (m->ncaps > JOIST_MSG_CAPS) {
        return JOIST_E_RANGE;
    }
    if (m->len > JOIST_MSG_WORDS || (m->len != 0 && buf == 0)) {
        return JOIST_E_RANGE; /* more than a buffer holds, or words with no buffer */
    }
    for (uint32_t i = 0; i < m->ncaps; i++) {
        const struct joist_cap *c = joist__slot_c(k, cs, m->cap[i]);
        if (c == NULL) {
            return JOIST_E_RANGE;
        }
        if (c->obj == 0) {
            return JOIST_E_EMPTY;
        }
        if ((c->rights & JOIST_R_GRANT) == 0) {
            return JOIST_E_RIGHTS;
        }
    }
    return JOIST_OK;
}

/* Deliver message m, sent from space `from`, to thread `to`: the registers,
 * and each capability copied into the receiver's slot for its position. A
 * capability that can't be placed (no slot offered, slot absent or taken,
 * the sender's copy gone or without GRANT since the send, the receiving
 * space dead) is skipped, never an error: the sender has already been told
 * its message was fine, and the transfer must not block or allocate.
 * Bounded by JOIST_MSG_CAPS. */
static void deliver(struct joist_kernel *k, uint32_t from, uint64_t from_buf, uint32_t to,
                    const struct joist_msg *m)
{
    struct joist_thread_rec *r = &k->th[to];
    struct joist_msg out = *m;
    /* The buffer's words (Phase 3's exit), from the sender's buffer as it
     * is now (a sender that queued may have changed it since: what is
     * there at delivery is what goes) to the receiver's. */
    out.lost = 0;
    out.len = m->len <= JOIST_MSG_WORDS ? m->len : 0;
    if (out.len != 0) {
        int ok = from_buf != 0 && r->ipc_buf != 0 && joist__usable(k, r->cs);
        if (ok && k->hooks.copy_msg != NULL) {
            ok = k->hooks.copy_msg(k->hooks.ctx, from, from_buf, r->cs, r->ipc_buf, out.len);
        }
        if (!ok) {
            out.len = 0;
            out.lost = 1;
        }
    }
    uint32_t n = m->ncaps <= JOIST_MSG_CAPS ? m->ncaps : JOIST_MSG_CAPS;
    out.ncaps = n;
    for (uint32_t i = 0; i < JOIST_MSG_CAPS; i++) {
        JOIST_WORK(k);
        out.mask[i] = 0;
        if (i >= n) {
            out.cap[i] = 0; /* past ncaps: zero, so a message without capabilities arrives as sent */
            continue;
        }
        out.cap[i] = JOIST_SLOT_NONE;
        if (i >= r->nrecv) {
            continue;
        }
        /* joist__cap_grant does every check (live spaces, GRANT, empty
         * destination) and the accounting; its refusal is the skip. */
        if (joist__cap_grant(k, from, m->cap[i], r->cs, r->recv_slot[i], m->mask[i]) == JOIST_OK) {
            out.cap[i] = r->recv_slot[i];
        }
    }
    r->msg = out;
}

joist_err joist_ipc_buffer(struct joist_kernel *k, joist_thread t, uint64_t va)
{
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    if (va % JOIST_PAGE_SIZE != 0 || va / JOIST_PAGE_SIZE >= JOIST_USER_PAGES) {
        return JOIST_E_RANGE;
    }
    k->th[t].ipc_buf = va;
    return JOIST_OK;
}

/* ---- bulk data through the caller's windows (decision 0032) ---- */

static joist_err reply_obj(const struct joist_kernel *k, joist_thread t, joist_slot slot,
                           uint32_t *obj);

/* The bytes of the user half. */
#define USER_BYTES (JOIST_USER_PAGES * (uint64_t)JOIST_PAGE_SIZE)

joist_err joist_thread_window(struct joist_kernel *k, joist_thread t, unsigned kind, uint64_t va,
                              uint64_t len)
{
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    if (kind > JOIST_WIN_WRITE) {
        return JOIST_E_RANGE;
    }
    if (len != 0) {
        if (va >= USER_BYTES || len > USER_BYTES - va) {
            return JOIST_E_RANGE;
        }
        uint64_t first = va / JOIST_PAGE_SIZE;
        uint64_t last = (va + len - 1u) / JOIST_PAGE_SIZE;
        if (kind == JOIST_WIN_WRITE && !joist__region_holds(k, k->th[t].cs, first, last - first + 1u)) {
            return JOIST_E_RANGE; /* written only where no page is COW-shared */
        }
    } else {
        va = 0;
    }
    k->th[t].win[kind].va = va;
    k->th[t].win[kind].len = len;
    return JOIST_OK;
}

/* The caller whose reply t holds (its own: slot JOIST_SLOT_NONE; or the one
 * saved in the reply object in slot), still waiting for it, and the user
 * address of bytes [off, off + len) of its window `kind`. Nothing changes. */
static joist_err window_of(const struct joist_kernel *k, joist_thread t, joist_slot slot,
                           unsigned kind, uint64_t off, uint64_t len, uint32_t *caller,
                           uint64_t *va)
{
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    uint32_t to;
    uint64_t seq;
    if (slot == JOIST_SLOT_NONE) {
        to = k->th[t].reply_to;
        seq = k->th[t].reply_seq;
    } else {
        uint32_t obj;
        e = reply_obj(k, t, slot, &obj);
        if (e != JOIST_OK) {
            return e;
        }
        to = k->obj[obj].target;
        seq = k->obj[obj].rseq;
    }
    if (to == 0) {
        return JOIST_E_NOREPLY;
    }
    const struct joist_thread_rec *c = &k->th[to - 1u];
    if (c->state != JOIST_T_BLOCKED_REPLY || c->call_seq != seq || !joist__usable(k, c->cs)) {
        return JOIST_E_PEER; /* it stopped waiting: no window of its is reachable */
    }
    if (c->win[kind].len == 0) {
        return JOIST_E_STATE;
    }
    if (len > JOIST_COPY_MAX || off > c->win[kind].len || len > c->win[kind].len - off) {
        return JOIST_E_RANGE;
    }
    *caller = to - 1u;
    *va = c->win[kind].va + off;
    return JOIST_OK;
}

/* Where the page a present entry names is, if the core can reach it. */
static uint8_t *page_of(const struct joist_kernel *k, uint64_t pte)
{
    if (k->hooks.page == NULL) {
        return NULL;
    }
    return k->hooks.page(k->hooks.ctx, k->obj[JOIST_PTE_FRAME(pte)].base + JOIST_PTE_OFF(pte));
}

/* Copy len bytes from `from` in space fs to `to` in space ts, a piece of a
 * page at a time, up to the first page that may not be read (not present)
 * or written (not present, not writable, or outside every live region of
 * ts: a page that may be COW-shared is never written). The bytes copied.
 * With no page hook (the host model's plain tests), the checks alone. */
static uint64_t copy_bytes(struct joist_kernel *k, uint32_t fs, uint64_t from, uint32_t ts,
                           uint64_t to, uint64_t len)
{
    uint64_t done = 0;
    while (done < len) { /* cbmc: copy loop */
        JOIST_WORK(k);
        uint64_t f = from + done;
        uint64_t d = to + done;
        uint64_t fp = f / JOIST_PAGE_SIZE;
        uint64_t dp = d / JOIST_PAGE_SIZE;
        if (fp >= JOIST_USER_PAGES || dp >= JOIST_USER_PAGES) {
            break;
        }
        uint64_t fe = joist__pte(k, fs, fp);
        uint64_t de = joist__pte(k, ts, dp);
        if ((fe & JOIST_PTE_P) == 0 || (de & JOIST_PTE_P) == 0 || (de & JOIST_PTE_W) == 0 ||
            !joist__region_holds(k, ts, dp, 1)) {
            break;
        }
        uint64_t n = len - done;
        if (n > JOIST_PAGE_SIZE - f % JOIST_PAGE_SIZE) {
            n = JOIST_PAGE_SIZE - f % JOIST_PAGE_SIZE;
        }
        if (n > JOIST_PAGE_SIZE - d % JOIST_PAGE_SIZE) {
            n = JOIST_PAGE_SIZE - d % JOIST_PAGE_SIZE;
        }
#ifndef JOIST_CBMC
        /* (CBMC's simulated pages are a few words, not JOIST_PAGE_SIZE
         * bytes: its proofs check which bytes may be copied, and the unit
         * and property tests what is copied.) */
        if (k->hooks.page != NULL) {
            const uint8_t *sp = page_of(k, fe);
            uint8_t *dpg = page_of(k, de);
            if (sp == NULL || dpg == NULL) {
                break;
            }
            memmove(dpg + d % JOIST_PAGE_SIZE, sp + f % JOIST_PAGE_SIZE, (size_t)n);
        }
#endif
        done += n;
    }
    return done;
}

joist_err joist_reply_read(struct joist_kernel *k, joist_thread t, joist_slot slot, uint64_t off,
                           uint64_t dst_va, uint64_t len, uint64_t *n)
{
    uint32_t c;
    uint64_t va;
    joist_err e = window_of(k, t, slot, JOIST_WIN_READ, off, len, &c, &va);
    if (e != JOIST_OK) {
        return e;
    }
    if (dst_va > UINT64_MAX - len) {
        return JOIST_E_RANGE;
    }
    *n = copy_bytes(k, k->th[c].cs, va, k->th[t].cs, dst_va, len);
    return JOIST_OK;
}

joist_err joist_reply_write(struct joist_kernel *k, joist_thread t, joist_slot slot, uint64_t off,
                            uint64_t src_va, uint64_t len, uint64_t *n)
{
    uint32_t c;
    uint64_t va;
    joist_err e = window_of(k, t, slot, JOIST_WIN_WRITE, off, len, &c, &va);
    if (e != JOIST_OK) {
        return e;
    }
    if (src_va > UINT64_MAX - len) {
        return JOIST_E_RANGE;
    }
    *n = copy_bytes(k, k->th[t].cs, src_va, k->th[c].cs, va, len);
    return JOIST_OK;
}

joist_err joist_recv_slots(struct joist_kernel *k, joist_thread t, const joist_slot *slots,
                           uint32_t n)
{
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    if (n > JOIST_MSG_CAPS) {
        return JOIST_E_RANGE;
    }
    struct joist_thread_rec *r = &k->th[t];
    for (uint32_t i = 0; i < JOIST_MSG_CAPS; i++) {
        r->recv_slot[i] = i < n ? slots[i] : 0;
    }
    r->nrecv = n;
    return JOIST_OK;
}

/* A fault message delivered from faulting thread f to receiver r carries a
 * thread control capability for f (0009), unless its handler asked for none
 * (then no capability at all), in position 0, placed in r's first
 * receive slot as any transferred capability would be: skipped, never an
 * error, if r offered none or it is taken, or f is a fixture thread with no
 * thread object. */
static void fault_cap(struct joist_kernel *k, uint32_t f, uint32_t r)
{
    struct joist_thread_rec *rr = &k->th[r];
    if (k->th[f].faulting == 2u) {
        return; /* the handler asked for none (JOIST_FAULT_NO_THREAD_CAP) */
    }
    rr->msg.ncaps = 1;
    rr->msg.cap[0] = JOIST_SLOT_NONE;
    uint32_t o = k->th[f].obj;
    if (o == 0 || rr->nrecv == 0 || !joist__usable(k, rr->cs)) {
        return;
    }
    struct joist_cap *d = joist__slot(k, rr->cs, rr->recv_slot[0]);
    if (d == NULL || d->obj != 0) {
        return;
    }
    *d = (struct joist_cap){.obj = o, .type = JOIST_OBJ_THREAD, .rights = JOIST_R_CONTROL, .badge = 0};
    k->obj[o - 1u].refs++;
    joist__cap_added(k, d);
    rr->msg.cap[0] = rr->recv_slot[0];
}

/* Hand the server a reply capability for caller c's delivered Call. */
static void mint_reply(struct joist_kernel *k, uint32_t server, uint32_t c)
{
    k->th[c].call_seq++;
    k->th[c].state = JOIST_T_BLOCKED_REPLY; /* the Call's deadline keeps running */
    joist__rq_sync(k, c);                   /* waiting for the reply: off the queues */
    k->th[server].reply_to = c + 1u;
    k->th[server].reply_seq = k->th[c].call_seq;
}

/* ---- threads ---- */

joist_err joist_thread_create(struct joist_kernel *k, joist_cspace cs, joist_thread *out)
{
    if (cs >= JOIST_MAX_CSPACES) {
        return JOIST_E_RANGE;
    }
    if (!joist__usable(k, cs)) {
        return JOIST_E_DEAD;
    }
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        JOIST_WORK(k);
        struct joist_thread_rec *r = &k->th[i];
        if (r->state == JOIST_T_FREE) {
            /* call_seq survives reuse of the slot, so a stale reply capability
             * held for a previous thread here can never match a new call. */
            uint64_t seq = r->call_seq;
            memset(r, 0, sizeof *r);
            r->call_seq = seq;
            r->state = JOIST_T_RUNNING;
            r->cs = cs;
            r->deadline = JOIST_FOREVER;
            r->ready_seq = ++k->ready_seq;
            k->resched = 1;
            *out = i;
            return JOIST_OK;
        }
    }
    return JOIST_E_NOMEM;
}

joist_err joist_thread_destroy(struct joist_kernel *k, joist_thread t)
{
    if (t >= JOIST_MAX_THREADS) {
        return JOIST_E_RANGE;
    }
    struct joist_thread_rec *r = &k->th[t];
    if (r->state == JOIST_T_FREE) {
        return JOIST_E_STATE;
    }
    joist__off_cpu(k, t);
    if ((r->state == JOIST_T_BLOCKED_SEND || r->state == JOIST_T_BLOCKED_RECV ||
         r->state == JOIST_T_BLOCKED_WAIT) &&
        r->ep != 0) {
        q_remove(k, t, r->ep - 1u);
    }
    /* A server dying with a reply capability wakes its caller (I6, I10). */
    if (r->reply_to != 0) {
        uint32_t c = r->reply_to - 1u;
        if (k->th[c].state == JOIST_T_BLOCKED_REPLY && k->th[c].call_seq == r->reply_seq) {
            joist__wake(k, c, JOIST_E_PEER);
        }
    }
    joist__sc_thread_gone(k, t);
    if (r->obj != 0) {
        k->obj[r->obj - 1u].dead = 1; /* thread capabilities now fail with E_GONE */
    }
    uint64_t seq = r->call_seq + 1u; /* invalidates reply capabilities naming t */
    memset(r, 0, sizeof *r);
    r->call_seq = seq;
    return JOIST_OK;
}

void joist__threads_destroy_owned(struct joist_kernel *k, joist_cspace cs)
{
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        JOIST_WORK(k);
        if (k->th[i].state != JOIST_T_FREE && k->th[i].cs == cs) {
            (void)joist_thread_destroy(k, i);
        }
    }
}

void joist__queue_wake_all(struct joist_kernel *k, uint32_t obj, joist_err r)
{
    while (k->obj[obj].qhead != 0) {
        JOIST_WORK(k);
        uint32_t t = joist__q_pop(k, obj);
        joist__wake(k, t, r);
    }
}

/* ---- IPC ---- */

/* A scheduling context's place in line among its equals goes with it:
 * thread `to` has just begun to run on the context `from` ran on (lent by a
 * call, or returned by the reply), and takes `from`'s place; `from` is left
 * with a new one, so that no two threads ever hold the same (it gets a
 * proper one when it next becomes ready). */
static void take_place(struct joist_kernel *k, uint32_t to, uint32_t from)
{
    k->th[to].ready_seq = k->th[from].ready_seq;
    k->th[from].ready_seq = ++k->ready_seq;
    joist__rq_sync(k, to); /* (an older place than its list's last: a walk, if queued) */
    joist__rq_sync(k, from);
}

/* The body of a Call, once checked: rendezvous with a waiting receiver or
 * queue. Shared by joist_call and fault calls. */
static joist_err call_on(struct joist_kernel *k, uint32_t t, uint32_t obj, joist_badge badge,
                         const struct joist_msg *m)
{
    struct joist_object *ep = &k->obj[obj];
    struct joist_thread_rec *me = &k->th[t];
    if (ep->qkind == JOIST_Q_RECEIVERS) {
        joist_sched_hold(k); /* the server is woken, lent a context, given a place: filed once */
        uint32_t r = joist__q_pop(k, obj);
        deliver(k, me->cs, me->ipc_buf, r, m);
        if (me->faulting) {
            fault_cap(k, t, r);
        }
        k->th[r].badge = badge; /* I7: the badge of the capability used */
        joist__wake(k, r, JOIST_OK);
        mint_reply(k, r, t);
        joist__sc_donate(k, t, r);
        if (me->sc_to == r + 1u) {
            take_place(k, r, t); /* a call to a passive server doesn't give up the turn */
        }
        joist_sched_settle(k);
        return JOIST_BLOCKED;
    }
    me->msg = *m;
    me->badge = badge;
    me->state = JOIST_T_BLOCKED_SEND;
    joist__rq_sync(k, t); /* sending: off the queues */
    joist__q_push(k, obj, JOIST_Q_SENDERS, t);
    return JOIST_BLOCKED;
}

joist_err joist_call(struct joist_kernel *k, joist_thread t, joist_slot slot,
                     const struct joist_msg *m, uint64_t timeout)
{
    uint32_t obj;
    joist_badge badge;
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    /* A Call always waits for its reply, so "do not block" can't be honoured. */
    if (timeout == 0) {
        return JOIST_E_TIMEOUT;
    }
    e = ep_lookup(k, t, slot, JOIST_R_SEND, &obj, &badge);
    if (e == JOIST_OK) {
        e = xfer_check(k, k->th[t].cs, k->th[t].ipc_buf, m);
    }
    if (e != JOIST_OK) {
        return e;
    }
    k->th[t].deadline = joist__deadline(k, timeout);
    return call_on(k, t, obj, badge, m);
}

joist_err joist__fault_call(struct joist_kernel *k, uint32_t t, uint32_t obj, joist_badge badge,
                            int with_cap, const struct joist_msg *m)
{
    k->th[t].faulting = with_cap ? 1u : 2u;
    k->th[t].deadline = JOIST_FOREVER;
    return call_on(k, t, obj, badge, m);
}

joist_err joist_recv(struct joist_kernel *k, joist_thread t, joist_slot slot, uint64_t timeout)
{
    uint32_t obj;
    joist_badge badge;
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    struct joist_thread_rec *me = &k->th[t];
    /* Receiving would overwrite an unused reply capability and strand its
     * caller (I10); the server must Reply first, or use ReplyRecv. */
    if (me->reply_to != 0) {
        return JOIST_E_STATE;
    }
    e = ep_lookup(k, t, slot, JOIST_R_RECV, &obj, &badge);
    if (e != JOIST_OK) {
        return e;
    }
    joist__sc_giveback(k, t); /* receiving again: done with any borrowed time */
    if (k->obj[obj].qkind == JOIST_Q_SENDERS) {
        joist_sched_hold(k);
        uint32_t s = joist__q_pop(k, obj);
        /* The capabilities are taken from the sender's space now, as they
         * are at delivery; any gone since the send are skipped. */
        deliver(k, k->th[s].cs, k->th[s].ipc_buf, t, &k->th[s].msg);
        if (k->th[s].faulting) {
            fault_cap(k, s, t);
        }
        me->badge = k->th[s].badge;
        me->result = JOIST_OK;
        mint_reply(k, t, s);
        joist__sc_donate(k, s, t);
        if (k->th[s].sc_to == t + 1u) {
            take_place(k, t, s); /* serving a caller that waited: on its context, in its place */
        }
        joist__sc_fallback(k, t); /* a caller with no time to lend: its fallback (0025) */
        joist_sched_settle(k);
        return JOIST_OK;
    }
    if (timeout == 0) {
        joist__sc_fallback(k, t); /* not receiving after all: still serving */
        return JOIST_E_TIMEOUT;
    }
    me->state = JOIST_T_BLOCKED_RECV;
    joist__rq_sync(k, t); /* waiting: off the queues */
    me->deadline = joist__deadline(k, timeout);
    joist__q_push(k, obj, JOIST_Q_RECEIVERS, t);
    return JOIST_BLOCKED;
}

/* Deliver a reply to caller c, if it still waits for the call numbered seq. */
static joist_err deliver_reply(struct joist_kernel *k, uint32_t from, uint64_t from_buf, uint32_t c,
                               uint64_t seq,
                               const struct joist_msg *m)
{
    if (k->th[c].state != JOIST_T_BLOCKED_REPLY || k->th[c].call_seq != seq) {
        return JOIST_E_PEER; /* the caller stopped waiting */
    }
    if (k->th[c].fault_route == JOIST_ROUTE_PAGER && m->r[0] == JOIST_FAULT_PASS) {
        /* The pager passes the fault on (0027). Nothing of its reply
         * reaches the thread (no words, no capabilities): the thread wakes
         * (its context back), and its fault goes to the exception handler,
         * with the pager's code. */
        k->th[c].badge = 0;
        k->th[c].faulting = 0;
        k->th[c].fault_route = 0;
        /* A stopped thread's fault isn't over: it goes on to its second
         * call still stopped (0010, amended 2026-12-03), and stops when
         * that ends, as it would have at the end of the first. */
        uint8_t stopped = k->th[c].stopped;
        k->th[c].stopped = 0;
        joist__wake(k, c, JOIST_OK);
        joist__fault_pass(k, c, m->r[1]);
        if (stopped) {
            joist__stop_again(k, c);
        }
        return JOIST_OK;
    }
    deliver(k, from, from_buf, c, m);
    k->th[c].badge = 0;
    joist__wake(k, c, JOIST_OK);
    if (k->th[c].faulting) {
        /* The handler's verdict on a fault (0009): resume, or terminate. A
         * PASS from the exception handler, or after a pass, terminates
         * (0027: at most one pass). */
        k->th[c].faulting = 0;
        k->th[c].fault_route = 0;
        if (m->r[0] != JOIST_FAULT_RESUME) {
            (void)joist_thread_destroy(k, c);
        }
    }
    return JOIST_OK;
}

joist_err joist_reply(struct joist_kernel *k, joist_thread t, const struct joist_msg *m)
{
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    struct joist_thread_rec *me = &k->th[t];
    if (me->reply_to == 0) {
        return JOIST_E_NOREPLY;
    }
    e = xfer_check(k, me->cs, me->ipc_buf, m);
    if (e != JOIST_OK) {
        return e; /* the reply capability is kept: nothing changed */
    }
    uint32_t c = me->reply_to - 1u;
    uint64_t seq = me->reply_seq;
    uint32_t ran_on = me->run_sc;
    me->reply_to = 0; /* consumed, whatever happens next (I6) */
    me->reply_seq = 0;
    joist_sched_hold(k); /* the caller is woken, takes its context back, and its place: filed once */
    e = deliver_reply(k, me->cs, me->ipc_buf, c, seq, m);
    if (e == JOIST_OK && ran_on != 0 && me->run_sc != ran_on &&
        k->th[c].state == JOIST_T_RUNNING && k->th[c].run_sc == ran_on) {
        take_place(k, c, t); /* the context went back with the reply: so does the turn */
    }
    joist_sched_settle(k);
    return e;
}

/* Look up a reply object capability in t's space, needing SEND. */
static joist_err reply_obj(const struct joist_kernel *k, joist_thread t, joist_slot slot,
                           uint32_t *obj)
{
    const struct joist_cap *c = joist__slot_c(k, k->th[t].cs, slot);
    if (c == NULL) {
        return JOIST_E_RANGE;
    }
    if (c->obj == 0) {
        return JOIST_E_EMPTY;
    }
    if (c->type != JOIST_OBJ_REPLY) {
        return JOIST_E_TYPE;
    }
    if ((c->rights & JOIST_R_SEND) == 0) {
        return JOIST_E_RIGHTS;
    }
    *obj = c->obj - 1u;
    return JOIST_OK;
}

joist_err joist_reply_save(struct joist_kernel *k, joist_thread t, joist_slot slot)
{
    uint32_t obj;
    joist_err e = running(k, t);
    if (e == JOIST_OK) {
        e = reply_obj(k, t, slot, &obj);
    }
    if (e != JOIST_OK) {
        return e;
    }
    struct joist_thread_rec *me = &k->th[t];
    if (me->reply_to == 0) {
        return JOIST_E_NOREPLY;
    }
    struct joist_object *o = &k->obj[obj];
    if (o->target != 0) {
        return JOIST_E_OCCUPIED;
    }
    o->target = me->reply_to; /* moved, not copied: still exactly one (I6) */
    o->rseq = me->reply_seq;
    me->reply_to = 0;
    me->reply_seq = 0;
    return JOIST_OK;
}

joist_err joist_reply_saved(struct joist_kernel *k, joist_thread t, joist_slot slot,
                            const struct joist_msg *m)
{
    uint32_t obj;
    joist_err e = running(k, t);
    if (e == JOIST_OK) {
        e = reply_obj(k, t, slot, &obj);
    }
    if (e != JOIST_OK) {
        return e;
    }
    struct joist_object *o = &k->obj[obj];
    if (o->target == 0) {
        return JOIST_E_NOREPLY;
    }
    e = xfer_check(k, k->th[t].cs, k->th[t].ipc_buf, m);
    if (e != JOIST_OK) {
        return e; /* still bound: nothing changed */
    }
    uint32_t c = o->target - 1u;
    uint64_t seq = o->rseq;
    o->target = 0; /* consumed (I6) */
    o->rseq = 0;
    return deliver_reply(k, k->th[t].cs, k->th[t].ipc_buf, c, seq, m);
}

/* A bound reply object's last capability is gone: its caller would wait
 * forever, so it wakes now (I10). */
void joist__reply_obj_freed(struct joist_kernel *k, uint32_t obj)
{
    struct joist_object *o = &k->obj[obj];
    if (o->target != 0) {
        uint32_t c = o->target - 1u;
        if (k->th[c].state == JOIST_T_BLOCKED_REPLY && k->th[c].call_seq == o->rseq) {
            joist__wake(k, c, JOIST_E_PEER);
        }
        o->target = 0;
        o->rseq = 0;
    }
}

joist_err joist_reply_recv(struct joist_kernel *k, joist_thread t, const struct joist_msg *m,
                           joist_slot ep, uint64_t timeout)
{
    joist_err e = running(k, t);
    if (e != JOIST_OK) {
        return e;
    }
    if (k->th[t].reply_to != 0) {
        /* A bad capability in the reply fails the whole call, first, with
         * nothing changed; a caller that stopped waiting is not an error. */
        e = xfer_check(k, k->th[t].cs, k->th[t].ipc_buf, m);
        if (e != JOIST_OK) {
            return e;
        }
        (void)joist_reply(k, t, m);
    }
    return joist_recv(k, t, ep, timeout);
}

void joist_tick(struct joist_kernel *k, uint64_t dt)
{
    k->now = (k->now > JOIST_FOREVER - dt) ? JOIST_FOREVER : k->now + dt;
    k->tick_now = k->now; /* periods that have come due count from here */
    for (uint32_t i = 0; i < JOIST_MAX_THREADS; i++) {
        JOIST_WORK(k);
        struct joist_thread_rec *r = &k->th[i];
        if (r->state == JOIST_T_RUNNING && r->rq_on == 0 && r->cpu == 0) {
            joist__rq_sync(k, i); /* its period came due: on its queue now */
            continue;
        }
        if (r->state == JOIST_T_FREE || r->state == JOIST_T_RUNNING ||
            r->deadline == JOIST_FOREVER || r->deadline > k->now) {
            continue;
        }
        if ((r->state == JOIST_T_BLOCKED_SEND || r->state == JOIST_T_BLOCKED_RECV ||
             r->state == JOIST_T_BLOCKED_WAIT) &&
            r->ep != 0) {
            q_remove(k, i, r->ep - 1u);
        }
        /* A caller timing out in BLOCKED_REPLY leaves the server's reply
         * capability stale; its Reply then returns JOIST_E_PEER. */
        joist__wake(k, i, JOIST_E_TIMEOUT);
    }
}

/* ---- invariants ---- */

unsigned joist__check_ipc(const struct joist_kernel *k, char *msg, unsigned msglen, int msg_free)
{
    unsigned bad = 0;
    uint32_t seen_in_queue[JOIST_MAX_THREADS];
    memset(seen_in_queue, 0, sizeof seen_in_queue);

#define VIOLATION(...)                                                                             \
    do {                                                                                           \
        JOIST_CBMC_NOTE(__LINE__);                                                                 \
        if (bad++ == 0 && msg_free && msg != NULL && msglen > 0) {                                 \
            JOIST_FMT(msg, msglen, __VA_ARGS__);                                              \
        }                                                                                          \
    } while (0)

    for (uint32_t o = 0; o < JOIST_MAX_OBJECTS; o++) {
        const struct joist_object *e = &k->obj[o];
        if (e->type != JOIST_OBJ_ENDPOINT && e->type != JOIST_OBJ_NOTIFICATION) {
            if (e->qkind != JOIST_Q_NONE || e->qhead != 0 || e->qtail != 0) {
                VIOLATION("IPC: object %u has a queue but takes no waiters", o);
            }
            continue;
        }
        /* A kind there is (joist_queue_kind): the kernel stores no other,
         * and the walk below reads every other one as waiters (CBMC,
         * 2026-11-23: a sender queued behind a waiter on a kind-34 queue). */
        if (e->qkind > JOIST_Q_WAITERS ||
            (e->type == JOIST_OBJ_NOTIFICATION && e->qkind != JOIST_Q_NONE &&
             e->qkind != JOIST_Q_WAITERS) ||
            (e->type == JOIST_OBJ_ENDPOINT && e->qkind == JOIST_Q_WAITERS)) {
            VIOLATION("IPC: object %u type %u has queue kind %u", o, e->type, e->qkind);
        }
        if ((e->qhead == 0) != (e->qkind == JOIST_Q_NONE) || (e->qhead == 0) != (e->qtail == 0)) {
            VIOLATION("IPC: endpoint %u queue head/tail/kind inconsistent", o);
            continue;
        }
        uint32_t prev = 0;
        uint32_t cur = e->qhead;
        uint32_t steps = 0;
        uint8_t want = e->qkind == JOIST_Q_SENDERS     ? JOIST_T_BLOCKED_SEND
                       : e->qkind == JOIST_Q_RECEIVERS ? JOIST_T_BLOCKED_RECV
                                                       : JOIST_T_BLOCKED_WAIT;
        while (cur != 0) {
            if (cur > JOIST_MAX_THREADS || ++steps > JOIST_MAX_THREADS) {
                VIOLATION("IPC: endpoint %u queue is corrupt or cyclic", o);
                break;
            }
            const struct joist_thread_rec *r = &k->th[cur - 1u];
            if (r->state != want) {
                VIOLATION("IPC: thread %u in endpoint %u queue has state %u, queue kind %u",
                          cur - 1u, o, r->state, e->qkind);
            }
            if (r->ep != o + 1u || r->qprev != prev) {
                VIOLATION("IPC: thread %u links inconsistent in endpoint %u queue", cur - 1u, o);
            }
            seen_in_queue[cur - 1u]++;
            prev = cur;
            cur = r->qnext;
        }
        if (cur == 0 && prev != e->qtail) {
            VIOLATION("IPC: endpoint %u tail %u, last queued %u", o, e->qtail, prev);
        }
    }
    /* The valid reply capabilities naming each thread's current call, as
     * reply_to links of threads and as reply objects: counted once for all
     * threads, O(threads + objects), not per waiting caller. */
    static uint32_t holders[JOIST_MAX_THREADS];
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        holders[t] = 0;
    }
    for (uint32_t s = 0; s < JOIST_MAX_THREADS; s++) {
        const struct joist_thread_rec *h = &k->th[s];
        if (h->state != JOIST_T_FREE && h->reply_to != 0 && h->reply_to <= JOIST_MAX_THREADS &&
            h->reply_seq == k->th[h->reply_to - 1u].call_seq) {
            holders[h->reply_to - 1u]++;
        }
    }
    for (uint32_t o = 0; o < JOIST_MAX_OBJECTS; o++) {
        const struct joist_object *ro = &k->obj[o];
        if (ro->type == JOIST_OBJ_REPLY && ro->target != 0 && ro->target <= JOIST_MAX_THREADS &&
            ro->rseq == k->th[ro->target - 1u].call_seq) {
            holders[ro->target - 1u]++;
        }
    }
    for (uint32_t t = 0; t < JOIST_MAX_THREADS; t++) {
        const struct joist_thread_rec *r = &k->th[t];
        if (r->state == JOIST_T_FREE) {
            if (r->stopped != 0) {
                VIOLATION("0010: free thread %u is marked stopped", t);
            }
            continue;
        }
        if (r->cs >= JOIST_MAX_CSPACES || !k->cs[r->cs].live) {
            VIOLATION("I1: thread %u is owned by dead space %u", t, r->cs);
        }
        int queued = r->state == JOIST_T_BLOCKED_SEND || r->state == JOIST_T_BLOCKED_RECV ||
                     r->state == JOIST_T_BLOCKED_WAIT;
        if (queued != (seen_in_queue[t] == 1) || seen_in_queue[t] > 1) {
            VIOLATION("IPC: thread %u state %u but found in %u queue(s)", t, r->state,
                      seen_in_queue[t]);
        }
        /* 0010, amended 2026-12-03: the stopped mark is on a blocked thread
         * only (never a running, ready or suspended one). That a stopped or
         * suspended thread is on no run queue is I14's (joist__check_sched:
         * queued exactly when it can run, which needs JOIST_T_RUNNING), not
         * repeated here: the split proofs' .h pieces havoc the queue fields
         * and check IPC's invariants without the scheduler's. */
        if (r->stopped > 1u || (r->stopped && !queued && r->state != JOIST_T_BLOCKED_REPLY)) {
            VIOLATION("0010: thread %u is marked stopped (%u) in state %u, not blocked", t,
                      r->stopped, r->state);
        }
        if ((r->state == JOIST_T_BLOCKED_RECV || r->state == JOIST_T_BLOCKED_WAIT) &&
            r->reply_to != 0) {
            VIOLATION("I10: thread %u waits while holding a reply capability", t);
        }
        if (r->faulting && r->state != JOIST_T_BLOCKED_SEND &&
            r->state != JOIST_T_BLOCKED_REPLY) {
            VIOLATION("0009: thread %u is faulting in state %u, not in its fault call", t,
                      r->state);
        }
        if (r->faulting > 2u || (r->fault_flags & ~(unsigned)JOIST_FAULT_NO_THREAD_CAP) != 0) {
            VIOLATION("0009: thread %u fault state %u, flags 0x%x", t, r->faulting, r->fault_flags);
        }
        /* 0027: a thread is in at most one fault call, and its record says
         * which; the pager's call and a passed one are page faults' only,
         * and a passed fault is marked so, which the pager's never is
         * (the pager never sees a fault it passed). */
        if ((r->faulting != 0) != (r->fault_route != 0) || r->fault_route > JOIST_ROUTE_PASSED) {
            VIOLATION("0027: thread %u faulting %u on route %u", t, r->faulting, r->fault_route);
        } else if ((r->fault_route == JOIST_ROUTE_PAGER || r->fault_route == JOIST_ROUTE_PASSED) &&
                   JOIST_FAULT_KIND(r->fault_msg[0]) != JOIST_FAULT_PAGE) {
            VIOLATION("0027: thread %u on route %u with a fault of kind %u", t, r->fault_route,
                      (unsigned)JOIST_FAULT_KIND(r->fault_msg[0]));
        } else if ((r->fault_route == JOIST_ROUTE_PAGER || r->fault_route == JOIST_ROUTE_PASSED) &&
                   ((r->fault_msg[0] & JOIST_FAULT_PASSED) != 0) !=
                       (r->fault_route == JOIST_ROUTE_PASSED)) {
            VIOLATION("0027: thread %u on route %u, its fault %s passed", t, r->fault_route,
                      (r->fault_msg[0] & JOIST_FAULT_PASSED) != 0 ? "marked" : "not marked");
        }
        /* A caller blocks, so it can never receive its own call (CBMC). */
        if (r->reply_to == t + 1u) {
            VIOLATION("I6: thread %u holds a reply capability naming itself", t);
        }
        if (r->reply_to > JOIST_MAX_THREADS) {
            VIOLATION("I6: thread %u holds a reply capability naming thread %u", t, r->reply_to);
        }
        if (r->state == JOIST_T_BLOCKED_REPLY) {
            /* I6/I10: exactly one valid reply capability names a waiting caller,
             * or it could wait forever with nobody able to answer. */
            if (holders[t] != 1) {
                VIOLATION("I6: caller %u waits for a reply but %u valid reply capabilities "
                          "name it",
                          t, holders[t]);
            }
        }
    }
#undef VIOLATION
    return bad;
}
