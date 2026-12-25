/* SPDX-License-Identifier: GPL-3.0-only */
/* mm_proto.h - how tasks and the root talk to the memory manager
 * (decision 0023). Shared by the server (servers/mm/mm.c), the root task
 * that starts it, and its clients.
 *
 * mm has one endpoint. Every task it serves holds one capability to it,
 * with SEND and a badge naming the task, in MM_SLOT; it is also the task's
 * pager (0027: task_set_pager, JOIST_FAULT_NO_THREAD_CAP), so a page fault
 * arrives as a message from that badge; other faults go to the task's
 * exception handler, never to mm. The root holds one with MM_ROOT_BADGE, for the
 * requests only it may make.
 *
 * A request: r[0] the request (MM_REQ_*), r[1]-r[3] its arguments (pages,
 * not bytes). A fault message's r[0] is the fault kind and access
 * (JOIST_FAULT_KIND, JOIST_FAULT_ACCESS: below 0x10000), so the two can't
 * be confused. The reply: r[0] the result (MM_OK or an MM_E_*: mmlib.h)
 * or, for a fault, JOIST_FAULT_RESUME (0); JOIST_FAULT_PASS with
 * a code in r[1] (0027: the kernel hands it to the task's exception
 * handler, or ends the task if it has none): SIGSEGV's SEGV_MAPERR or
 * SEGV_ACCERR for an access the task's regions don't allow, SIGBUS's
 * BUS_ADRERR for a page fault mm would serve but can't (no page); or 1,
 * the thread ended, for a fault of another kind. (A passed fault's r[0] is above
 * 0x10000, but mm never receives one: the exception handler does.)
 *
 * A task's id (MM_REQ_ID) is its index in mm's records and a generation
 * that mm bumps each time the index is used again: an id names one task,
 * never a later one with its index. It carries no authority; SHARE takes
 * it only with the target's consent (MM_REQ_SHARE_ACCEPT: 0023's
 * amendment of 2026-10-29). */
#ifndef JOIST_MM_PROTO_H
#define JOIST_MM_PROTO_H

#define MM_SLOT 8u /* in every task mm serves: its capability to mm */

#define MM_REQ_BASE 0x10000u
enum {
    MM_REQ_MAP_ANON = MM_REQ_BASE + 1u, /* va page, pages, permissions */
    MM_REQ_UNMAP,                       /* va page, pages */
    MM_REQ_PROTECT,                     /* va page, pages, permissions */
    MM_REQ_CLONE,                       /* -> r[1] the child's id, and a task capability to
                                         * it (CONTROL, GRANT) in the reply's caps; the
                                         * child is pending until MM_REQ_CLONE_DONE */
    MM_REQ_SHARE,                       /* va page, pages, the target's id: only if the
                                         * target accepted exactly that */
    MM_REQ_ID,                          /* -> r[1] the caller's own id */
    MM_REQ_SHARE_ACCEPT,                /* the sharer's id, va page, pages: where this
                                         * task takes its pages (one pending per task, a
                                         * new one replacing it; 0 pages withdraws it) */
    MM_REQ_CLONE_DONE,                  /* the child's id, MM_CLONE_KEEP or _CANCEL: the
                                         * parent's fork finished (its child's thread runs)
                                         * or given up (mm destroys the child) -> for a
                                         * TASK_NEW's child kept, r[1] the entry and r[2]
                                         * the stack pointer its BUILT gave */
    /* Regions (0030), each named by the slot of the caller's space that
     * holds it. A fork's child has its parent's, copied, at the same slots. */
    MM_REQ_REGION_NEW,                  /* first page (on a 512-page table), tables |
                                         * permissions << 8, the slot: an empty region,
                                         * its capability (MAP alone) put in that slot */
    MM_REQ_REGION_GROW,                 /* the slot, pages -> r[1] the new extent's index:
                                         * zeroed pages, mapped by the task itself */
    MM_REQ_REGION_FREE,                 /* the slot: the region killed, its pages back once
                                         * unmapped; the dead capability stays for the
                                         * task to delete */
    /* Files (0033; Phase 6 step 6). */
    MM_REQ_MAP_FILE,                    /* va page, pages | permissions << 32 (MM_W, MM_X,
                                         * MM_SHARED), the file's first page; the file's
                                         * pager capability in the message (an endpoint
                                         * capability: its badge names the file, and
                                         * MM_PAGER_W in it allows MAP_SHARED writes) */
    MM_REQ_SYNC,                        /* va page, pages (msync): the dirty pages of a
                                         * MAP_SHARED region written back; the answer when
                                         * they are */
    /* An empty child, built by somebody else (Phase 7 step 7; the plan's
     * "Step 7: the design", item 3). */
    MM_REQ_TASK_NEW,                    /* -> r[1] the child's id, and two capabilities in
                                         * the reply's caps: the task (CONTROL, GRANT), then
                                         * its builder (SEND, GRANT: MM_BUILDER_BADGE). As
                                         * CLONE with nothing copied: pending until
                                         * MM_REQ_CLONE_DONE, which refuses to keep it
                                         * (MM_E_STATE, still pending) until it is BUILT. A
                                         * caller without two receive slots free loses a
                                         * capability (J_LOST) and can still cancel by id */
    /* On a builder only, beside MM_REQ_MAP_ANON and MM_REQ_MAP_FILE, which
     * act on the child's memory there; any other request, MM_E_RANGE; a
     * builder no longer good, MM_E_STATE. */
    MM_REQ_PAGE,                        /* va page, permissions (not MM_NONE), its 4 KiB in
                                         * the IPC buffer, all 512 words: one page of
                                         * anonymous memory holding them; in an anonymous
                                         * region of the child's with the same permissions
                                         * and no page there yet, or, outside its regions,
                                         * a region of its own. Any other number of words,
                                         * or words lost (the sender's page not readable):
                                         * MM_E_RANGE. (With no buffer registered the
                                         * sender's call itself fails, J_E_RANGE.) */
    MM_REQ_BUILT                        /* the entry, the stack pointer (addresses, not
                                         * pages): in an executable region, and just past a
                                         * byte of a writable one, else MM_E_RANGE;
                                         * MM_E_STATE while a MAP_FILE of the child's still
                                         * waits for its pager. The builder does nothing
                                         * more */
};
/* A pager capability's badge bit that allows writing the file through a
 * MAP_SHARED mapping (0033: "with or without write permission"). mm keys the
 * file by the badge without it, so both capabilities share one file. */
#define MM_PAGER_W (1ull << 63)
#define MM_MAP_FILE_ARG(pages, perms) ((uint64_t)(pages) | (uint64_t)(perms) << 32)
/* A child still pending when its parent goes is destroyed with it: a fork
 * not confirmed never happened (0023's amendment of 2026-10-29, "orphans"). */
enum { MM_CLONE_KEEP = 0, MM_CLONE_CANCEL = 1 };
#define MM_ID(t, gen) ((uint64_t)(gen) << 16 | (t))
#define MM_ID_TASK(id) ((uint32_t)((id) & 0xffffu))
#define MM_ID_GEN(id)  ((id) >> 16)
/* The root's (MM_ROOT_BADGE only). */
enum {
    MM_REQ_INIT = MM_REQ_BASE + 0x100u, /* pool pages, table pages: what it was given.
                                         * MM_E_NOMEM unless MM_S_TABLES holds a run of
                                         * MM_TABLE_PAGES for every task record, plus one
                                         * page (0028); what it holds past those is lent
                                         * on demand (mmlib.h, MM_TABLE_GROW) */
    MM_REQ_ADOPT,                       /* the slot of mm's space the root put a task
                                         * capability (CONTROL) in -> r[1] its badge. It
                                         * starts a tree (0028); MM_E_NOMEM if the tree's
                                         * reservation doesn't fit beside the others' */
    MM_REQ_STATUS,                      /* -> r[1] tasks served, r[2] free pages,
                                         * r[3] faults mm_check finds in its records */
    MM_REQ_SET_LIMIT,                   /* a task's badge; its tree's reservation |
                                         * page ceiling << 32; its task ceiling (0028;
                                         * proc's in Phase 8) */
    MM_REQ_FILE_STATUS,                 /* (Phase 6 step 6) -> r[1] cached pages evicted,
                                         * r[2] dirty pages lost (their server dead),
                                         * r[3] servers seen dead by a dead-name notice |
                                         * write-backs the pager refused << 32 */
    MM_REQ_TIMING,                      /* a build with MM_TIMING or JOIST_FORK_TIMING only: mm
                                         * prints the medians of a helped fault's steps, or
                                         * each clone's (mm.c) */
    MM_REQ_BUILDER,                     /* (Phase 7 step 7) the badge of a task adopted and
                                         * still empty -> a builder for it (SEND, GRANT) in
                                         * the reply's caps. One a task, ever */
    MM_REQ_BUILDER_DONE                 /* the badge, MM_CLONE_KEEP or _CANCEL -> r[1] the
                                         * entry, r[2] the stack pointer. KEEP: MM_E_STATE
                                         * until it is BUILT. CANCEL: the builder ends; the
                                         * task is the root's to destroy */
};

#define MM_ROOT_BADGE 0x7fff0000u /* above any task's (a task's is its index plus one) */

/* A pager's requests to mm (0033), on the capability mm gave it at PG_HELLO,
 * badged for one file (MM_FILE_BADGE: a range apart from tasks', the root's
 * and the helpers'; the generation, mm's count of PG_HELLOs at that file
 * index, keeps a capability from an earlier file there from acting on a
 * later one). Each answered with MM_OK or an MM_E_* in r[0], when done. */
enum {
    MM_REQ_PG_SYNC = MM_REQ_BASE + 0x200u, /* file page, pages: dirty ones written back */
    MM_REQ_PG_FLUSH,                       /* file page, pages, 1 to drop dirty pages unwritten
                                            * (libpager's pager_flush; 0, written back first:
                                            * pager_return): unmapped and dropped */
    MM_REQ_PG_SIZE                         /* the file's size, in bytes: pages past it dropped */
};
#define MM_FILE_BADGE(f, gen) (1ull << 56 | (uint64_t)(gen) << 8 | (uint64_t)(f))
#define MM_IS_FILE_BADGE(b)   ((b) >> 56 == 1u)
#define MM_FILE_BADGE_FILE(b) ((uint32_t)((b) & 0xffu))
#define MM_FILE_BADGE_GEN(b)  (((b) >> 8) & 0xffffffffffffull)

/* A builder (Phase 7 step 7): a capability to mm that fills one empty task's
 * memory, and does nothing else. A range apart from tasks', files', the
 * root's and the helpers'; the generation is the task index's (MM_ID's), so
 * one from an earlier task never acts on a later one at the same index. It
 * is good from TASK_NEW (or MM_REQ_BUILDER) until BUILT, the child's
 * CLONE_DONE, or the child's or its parent's end. */
#define MM_BUILDER_BADGE(t, gen) (2ull << 56 | (uint64_t)(gen) << 8 | (uint64_t)(t))
#define MM_IS_BUILDER_BADGE(b)   ((b) >> 56 == 2u)
#define MM_BUILDER_TASK(b)       ((uint32_t)((b) & 0xffu))
#define MM_BUILDER_GEN(b)        (((b) >> 8) & 0xffffffffffffull)

/* mm's helpers (0033; Phase 6 step 6): threads of mm's own, each with its
 * own context (MM_HELPER_PRIO, the fallback's; MM_HELPER_BUDGET in
 * MM_HELPER_PERIOD; no priority inheritance). A helper never touches mm's
 * records: it calls mm's endpoint with its badge, its last pager call's
 * outcome in (r[1] 1 if there is one, r[2] its status, mmlib's MM_PR_*,
 * r[3] the pager's reply's r[1]: a PG_HELLO's size, a PG_READ's
 * MM_PGR_WRITABLE), and gets its next call out (r[0] the call,
 * MM_PG_*, | mm's slot of the pager capability << 8; r[1] the file page;
 * r[2] the pool page's address for a READ or WRITE, the slot of the
 * capability to give for a HELLO; r[3] the file's size mm knows, for a
 * WRITE). With nothing to do its reply waits (reply_save) until there is. */
#define MM_REQ_HELPER (MM_REQ_BASE + 0x300u)
#define MM_HELPER_BADGE(h) (0x7ffe0000ull + (h))
/* mm's watcher (2026-12-01): a thread of mm's own with its own context,
 * waiting on the dead-name notification (MM_S_DEADN); when it
 * fires, it calls mm's endpoint with its badge, r[0] MM_REQ_DEATHS and
 * r[1] the notification's bits (a bit a server), and waits again. So a
 * server's death reaches mm's records at once, however quiet mm is: the
 * main thread can read the notification only while it holds no reply.
 * Since 0023's amendment of 2026-12-25 the notification's last bit (63) is
 * the no-senders binding of mm's own endpoint, made by mm: a task of mm's
 * gone. The message it brings is what collects the task, and mm's main
 * thread does that on the watcher's context: the whole period
 * (MM_WATCHER_BUDGET) at the helpers' priority, not a helper's 2 ms in 10,
 * which a chain of deaths ran out, mm standing still until the next
 * period with every client waiting. */
#define MM_REQ_DEATHS (MM_REQ_BASE + 0x301u)
#define MM_WATCHER_BADGE (0x7ffe0000ull + 0x80u)
#define MM_IS_HELPER_BADGE(b) ((b) >= 0x7ffe0000ull && (b) < 0x7ffe0000ull + 0x100u)
#define MM_FALLBACK_PRIO 200u /* mm's fallback context's priority (0025), and its helpers' */
#define MM_HELPER_BUDGET 2000000ull  /* ns: 2 ms in 10 (the owner, 2026-11-24) */
#define MM_HELPER_PERIOD 10000000ull
#define MM_WATCHER_PERIOD MM_HELPER_PERIOD
#define MM_WATCHER_BUDGET MM_WATCHER_PERIOD /* 10 ms in 10 (0023's amendment of 2026-12-25) */

/* mm's requests to a pager (0033), made by a helper on the file's pager
 * capability: r[0] the request, r[1] the file page, r[2] (PG_WRITE) the
 * file's size in bytes as mm knew it when it sent the write (libpager drops
 * a write at or past it if the file was truncated since: the owner,
 * 2026-11-23). PG_HELLO brings a capability to mm (MM_FILE_BADGE). A page
 * goes in the IPC buffer, all 512 words: PG_WRITE's request, PG_READ's
 * reply. The reply's r[0]: MM_PGR_*; PG_HELLO's r[1] the file's size in
 * bytes.
 *
 * Only mm may page (0033's amendment of 2026-11-29). A server answers
 * PG_HELLO only if the capability it brings names mm's endpoint (cap_read's
 * identity, against the server's own capability to mm in MM_SLOT) with a
 * file badge (MM_IS_FILE_BADGE: a task's capability to mm has its task's).
 * Its reply then brings, as its capability, a private one of its own: a
 * badge of the pager's port never handed out to anyone else. A reply
 * without one fails the mapping. mm makes PG_READ, PG_WRITE, PG_UNLOCK and
 * PG_EVICTED on that capability alone, and the server refuses them on any
 * other (MM_PGR_ERROR; PG_EVICTED ignored). A later checked PG_HELLO
 * replaces both the capability to mm and the private badge, the old badge
 * destroyed. */
#define MM_PG_REQ(op) (MM_REQ_BASE + 0x400u + (op)) /* op: mmlib's MM_PG_HELLO ... MM_PG_EVICTED */
#define MM_PG_OP(r0)  ((r0) - (MM_REQ_BASE + 0x400u))
enum { MM_PGR_OK = 0, MM_PGR_PAST_END = 1, MM_PGR_ERROR = 2 };
/* PG_READ's reply, r[1] (Phase 6 step 7; libpager's write_lock): set, the
 * page may be written at once through a MAP_SHARED mapping whose capability
 * carries MM_PAGER_W; clear (as every pager before step 7), mm asks
 * PG_UNLOCK before its first write. */
#define MM_PGR_WRITABLE 1ull

/* The slots of mm's own space. The root fills the first four before
 * starting it, and slots from MM_S_ROOT to MM_S_CHILD as it hands mm
 * tasks; the rest are mm's. mm adds the second leaf (MM_S_CHILD on), the
 * third (MM_S_REGION on) and the fourth (MM_S_GROW on) at MM_REQ_INIT: a task it makes itself (MM_REQ_CLONE) is in MM_S_CHILD plus
 * its index. Collection deletes a task's slot, whichever range it is in. */
enum {
    MM_S_EP = 0,      /* its endpoint: RECV, SEND, GRANT */
    MM_S_SELF = 1,    /* a task capability (CONTROL) to mm itself: to map its pool */
    MM_S_POOL = 2,    /* the frame whose pages it manages */
    MM_S_TABLES = 3,  /* a frame of pages to lend its tasks for their page tables */
    MM_S_TMP = 4,     /* mm's own: a badged capability on its way to a task */
    MM_S_RX = 5,      /* where a message's capability lands (MAP_FILE's pager capability) */
    MM_S_DEADN = 6,   /* a notification: dead-name notices of the pagers (0033), a bit a server; bit 63 a task gone */
    MM_S_NTMP = 7,    /* a badged capability to it, on its way to a registration */
    MM_S_BUILD = 8,   /* a builder on its way out in a reply, deleted at the next message */
    MM_S_FREE = 16,   /* mm's own from here (the table runs it lends) ... */
    MM_S_ROOT = 64,   /* ... to here; from here, the root's (task capabilities) ... */
    MM_S_CHILD = 128, /* ... to here; from here, the tasks mm made (MM_MAX_TASKS) */
    MM_S_REGION = 256, /* the third leaf: mm's region capabilities (MM_KREGIONS), each with
                        * every right */
    MM_S_GROW = 384,   /* the fourth leaf: table runs lent on demand (mmlib.h's
                        * MM_TABLE_GROW pages each; Phase 5 step 7) */
    /* Phase 6 step 6 (0033), added at MM_REQ_INIT: */
    MM_S_REPLY = 512,  /* the fifth and sixth leaves: reply objects, one a work entry
                        * (MM_WORK: a waiting fault's or request's, its token the index plus
                        * one), then one a helper */
    MM_S_HELPER = 720, /* helper h's thread (+ h), context (+ 4 + h), capability to mm's
                        * endpoint (+ 8 + h), PG_HELLO's capability for a pager (+ 12 + h)
                        * and where a PG_HELLO reply's capability lands (+ 16 + h); the
                        * watcher's thread (+ 20), context (+ 21) and capability to mm's
                        * endpoint (+ 22) */
    MM_S_FILE = 768,   /* the seventh leaf: pager capabilities, one a file mm has (the one
                        * MAP_FILE brought: PG_HELLO, its identity, its dead-name notice) */
    MM_S_PFILE = 896   /* the eighth leaf: file f's private capability, PG_HELLO's reply's,
                        * at MM_S_PFILE + f, every later call made on it (0033's amendment
                        * of 2026-11-29, "only mm may page"); deleted with the file */
};
/* What these cost mm's quota: reply objects, the helpers' threads and
 * contexts, the watcher's, four leaves and the dead-name notification.
 * The root's donation to mm grows by it (mmhost.h's HOST_MM_DONATION). */
#define MM_REPLIES (MM_WORK + MM_HELPERS)
#define MM_HELPER_QUOTA (MM_REPLIES + 2u * MM_HELPERS + 2u + 4u + 1u)

#define MM_POOL_VA 0x10000000ull  /* where mm maps its pool in its own space (its first
                                   * gigabyte, where the loader lent it tables) */
#ifndef MM_TABLE_PAGES
#define MM_TABLE_PAGES 16u        /* pages lent to each task for its page tables */
#endif
#ifndef MM_CHILD_QUOTA
#define MM_CHILD_QUOTA 128u       /* quota a task mm makes starts with, from mm's own: mm
                                   * pays it and the task object (task_create's donation
                                   * plus one), and gets both back when the task goes. A
                                   * task pays one for each child's thread while that child
                                   * lives, so this bounds its live children too (8 was hit
                                   * by the exit run: 2026-10-30). 32 until Phase 7 step 7:
                                   * a glibc child needs more (its leaves, 16 futex buckets,
                                   * its threads' notifications, its signal and fault
                                   * threads with their contexts, its own children's) */
#endif

#endif
