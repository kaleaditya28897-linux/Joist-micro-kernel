/* SPDX-License-Identifier: GPL-3.0-only */
/* execstub.c - the exec server's stub (Phase 7 step 7, docs/phase7-plan.md,
 * "Step 7: the design of exec and posix_spawn", item 4; decision 0034 as
 * amended 2026-12-19): one routine of exec.defs, exec_exec_paths, on the
 * Hurd's libports.
 *
 * A request brings two capabilities exactly: the program's file, open for
 * reading, and a builder, mm's capability for the memory of one empty task
 * (servers/mm/mm_proto.h, MM_REQ_TASK_NEW; it comes where the Hurd passes
 * the task). execstub never sees the task, its ports or its descriptors:
 * the two port arrays are numbers, the task's own slots, which the caller
 * filled itself (item 1); they are copied into the start-up block's arrays
 * and nothing else is done with them. What it does:
 *
 *   - reads the file's first bytes (io_read) and checks them by the
 *     kernel's validator's rules (execlay.c, kernel/elf/elf.c): ENOEXEC for
 *     anything but a static program, a "#!" script and a program with an
 *     interpreter among them;
 *   - maps each segment's whole pages from the file, through the pager
 *     io_map gives (MM_REQ_MAP_FILE, private: programs share their text
 *     through mm's cache); sends the page where a segment's file bytes end
 *     with its rest zero (MM_REQ_PAGE); asks for anonymous memory after;
 *   - the stack, 8 MiB of anonymous memory with nothing mapped below, the
 *     start-up block at its top, laid out as glibcroot lays out the
 *     programs it starts; the arrays in pages of their own;
 *   - MM_REQ_BUILT with the entry and the stack pointer, after which the
 *     builder is dead: for execstub too.
 *
 * It keeps nothing between requests: the file, the builder and the pager
 * are deallocated and every buffer freed before the answer, whatever it
 * is. A request that fails half way leaves a half-built task, which its
 * caller cancels (it holds the task; execstub can't). One request at a
 * time (one thread): a file server that never answers stops execstub, and
 * its callers are bounded by their own waits (stubfs: 10 s).
 *
 * deallocnames and destroynames are not used: on the Hurd they name rights
 * of the old task for the exec server to remove from it; here the old task
 * is destroyed whole, by itself (item 6). flags, path and abspath neither
 * (no set-user-ID programs, no "#!" scripts, no /proc). */
#include <errno.h>
#include <error.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/ports.h>
#include <joist_mig.h>
#include <mach.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>

#include "elf.h"
#include "execlay.h"
#include "execstub.h"
#include "mmlib.h"
#include "mm_proto.h"

#include "exec_S.h"
#ifdef EXECSTUB_TEST_DELAYS
#include <unistd.h>
extern int __joist_mig_reply_hold(mach_port_t *held);
#endif
#include "stubreg_U.h"

_Static_assert(EXL_W == MM_W && EXL_X == MM_X, "execlay.h's permissions are mm's");
_Static_assert(EXL_PAGE == 8u * JOIST_MIG_BUF_WORDS, "a page is the IPC buffer's words");

struct execstub_port {
    struct port_info pi;
};

static struct port_class *exec_class;
static struct port_bucket *bucket;

execstub_port_t execstub_begin(mach_port_t name)
{
    return ports_lookup_port(bucket, name, exec_class);
}

execstub_port_t execstub_begin_payload(unsigned long payload)
{
    return ports_lookup_payload(bucket, payload, exec_class);
}

void execstub_end(execstub_port_t p)
{
    if (p != NULL) {
        ports_port_deref(p);
    }
}

/* ---- the builder ---- */

/* One page's words: what MM_REQ_PAGE sends, and where a reply's words (mm
 * sends none) would land. One request at a time. */
static uint64_t page[JOIST_MIG_BUF_WORDS];

/* A request on builder B (a raw Joist message: joist_mig_call sends the
 * registers as they are), with the pager's capability if PAGER, and
 * `page` if WORDS. mm's refusals as errors: no memory or no room in the
 * tree is ENOMEM; a builder no longer good (its task kept, cancelled or
 * dead: the caller gave up) and anything mm calls out of range are EINVAL,
 * which nobody may be there to hear. */
static error_t mm_req(mach_port_t b, uint64_t req, uint64_t a1, uint64_t a2, uint64_t a3, mach_port_t pager,
                      int words)
{
    struct joist_mig_msg m = {.r = {req, a1, a2, a3}, .buf = page, .len = words ? JOIST_MIG_BUF_WORDS : 0};
    if (MACH_PORT_VALID(pager)) {
        m.ncaps = 1;
        m.cap[0] = pager;
        m.disp[0] = MACH_MSG_TYPE_COPY_SEND;
    }
    if (joist_mig_call(b, &m) != 0) {
        return EINVAL; /* not a builder, or mm gone */
    }
    switch (m.r[0]) {
    case MM_OK:
        return 0;
    case MM_E_NOMEM:
        return ENOMEM;
    case MM_E_PAGER:
        return EIO;
    default:
        return EINVAL;
    }
}

/* ---- the file ---- */

/* N bytes of FILE at OFF into BUF: 0, the file's error, or EIO if it ends
 * before them (it was that long when asked: changed since). */
static error_t read_at(mach_port_t file, uint64_t off, uint8_t *buf, size_t n)
{
    size_t have = 0;
    while (have < n) {
        char *data = (char *)buf + have;
        mach_msg_type_number_t got = (mach_msg_type_number_t)(n - have);
        loff_t fp; /* (io.defs' new_offset, Phase 7 step 8: not used, the reads are at offsets) */
        error_t err = io_read(file, &data, &got, (loff_t)(off + have), n - have, &fp);
        if (err) {
            return err;
        }
        if (data != (char *)buf + have) {
            /* Sent in memory of its own (more than a message holds). */
            if (got <= n - have) {
                memcpy(buf + have, data, got);
            }
            (void)munmap(data, got);
        }
        if (got == 0 || got > n - have) {
            return EIO;
        }
        have += got;
    }
    return 0;
}

/* ---- a request ---- */

static error_t of_exl(int e)
{
    return e == EXL_OK ? 0 : e == EXL_ENOEXEC ? ENOEXEC : e == EXL_E2BIG ? E2BIG : EINVAL;
}

/* An array's pages sent: N 4-byte elements at VA. */
static error_t send_array(mach_port_t b, uint64_t va, const void *elems, uint32_t n)
{
    const uint8_t *p = elems;
    size_t left = (size_t)n * 4u;
    for (; left != 0; va += EXL_PAGE) {
        size_t k = left < EXL_PAGE ? left : EXL_PAGE;
        memset(page, 0, sizeof page);
        memcpy(page, p, k);
        error_t err = mm_req(b, MM_REQ_PAGE, va / EXL_PAGE, MM_W, 0, MACH_PORT_NULL, 1);
        if (err) {
            return err;
        }
        p += k;
        left -= k;
    }
    return 0;
}

static error_t build(mach_port_t file, mach_port_t b, const struct exl_start *args, const void *dtable,
                     const void *ports, const void *ints, mach_port_t *pager, uint8_t **block)
{
    /* The file's size and its first bytes. */
    io_statbuf_t st;
    error_t err = io_stat(file, &st);
    if (err) {
        return err;
    }
    if (!S_ISREG(st.st_mode) || st.st_size < 0) {
        return EACCES;
    }
    static uint8_t head[EXL_HEAD];
    uint64_t size = (uint64_t)st.st_size;
    size_t have = size < EXL_HEAD ? (size_t)size : EXL_HEAD;
    err = read_at(file, 0, head, have);
    if (err) {
        return err == EIO ? ENOEXEC : err;
    }
    struct elf_image img;
    struct exl_start s = *args;
    err = of_exl(exl_head(head, have, size, &img, &s.phdr, &s.phdrsz));
    if (err) {
        return err;
    }
    s.entry = img.entry;

    /* What the request asks for, checked before anything is built. */
    err = of_exl(exl_arrays(s.nports, s.nints, s.ndtable, &s.arrays));
    if (err) {
        return err;
    }
    size_t bytes = 0;
    uint64_t sp = 0;
    err = of_exl(exl_block_size(&s, &bytes, &sp));
    if (err) {
        return err;
    }

    /* The segments. */
    for (uint32_t i = 0; i < img.nsegments; i++) {
        struct exl_seg g;
        exl_segment(&img.seg[i], &g);
        if (g.file_pages != 0) {
            if (!MACH_PORT_VALID(*pager)) {
                mach_port_t wr = MACH_PORT_NULL;
                err = io_map(file, pager, &wr);
                if (!err && MACH_PORT_VALID(wr)) {
                    (void)mach_port_deallocate(mach_task_self(), wr);
                }
                if (err || !MACH_PORT_VALID(*pager)) {
                    return err ? err : EACCES;
                }
            }
            err = mm_req(b, MM_REQ_MAP_FILE, g.file_va, MM_MAP_FILE_ARG(g.file_pages, g.perms), g.file_first, *pager, 0);
            if (err) {
                return err;
            }
        }
        if (g.part_len != 0) {
            memset(page, 0, sizeof page);
            err = read_at(file, g.part_off, (uint8_t *)page, g.part_len);
            if (!err) {
                err = mm_req(b, MM_REQ_PAGE, g.part_va, g.perms, 0, MACH_PORT_NULL, 1);
            }
            if (err) {
                return err;
            }
        }
        if (g.anon_pages != 0) {
            err = mm_req(b, MM_REQ_MAP_ANON, g.anon_va, g.anon_pages, g.perms, MACH_PORT_NULL, 0);
            if (err) {
                return err;
            }
        }
    }

    /* The stack, and the start-up block at its top. */
    err = mm_req(b, MM_REQ_MAP_ANON, EXL_STACK_LO / EXL_PAGE, EXL_STACK_SIZE / EXL_PAGE, MM_W, MACH_PORT_NULL, 0);
    if (err) {
        return err;
    }
    *block = malloc(bytes);
    if (*block == NULL) {
        return ENOMEM;
    }
    exl_block(&s, *block, bytes, sp);
    for (size_t at = 0; at < bytes; at += EXL_PAGE) {
        memcpy(page, *block + at, EXL_PAGE);
        err = mm_req(b, MM_REQ_PAGE, (EXL_STACK_HI - bytes + at) / EXL_PAGE, MM_W, 0, MACH_PORT_NULL, 1);
        if (err) {
            return err;
        }
    }

    /* The arrays, each in pages of its own. */
    err = send_array(b, s.arrays.ports, ports, s.nports);
    if (!err) {
        err = send_array(b, s.arrays.ints, ints, s.nints);
    }
    if (!err) {
        err = send_array(b, s.arrays.dtable, dtable, s.ndtable);
    }
    if (err) {
        return err;
    }
    return mm_req(b, MM_REQ_BUILT, img.entry, sp, 0, MACH_PORT_NULL, 0);
}

kern_return_t S_exec_exec_paths(execstub_port_t e, mach_port_t file, mach_port_t oldtask, int flags,
                                const_string_t path, const_string_t abspath, const_data_t argv,
                                mach_msg_type_number_t argvCnt, const_data_t envp, mach_msg_type_number_t envpCnt,
                                const_portarray_t dtable, mach_msg_type_number_t dtableCnt,
                                const_portarray_t portarray, mach_msg_type_number_t portarrayCnt,
                                const_intarray_t intarray, mach_msg_type_number_t intarrayCnt,
                                const_mach_port_name_array_t deallocnames, mach_msg_type_number_t deallocnamesCnt,
                                const_mach_port_name_array_t destroynames, mach_msg_type_number_t destroynamesCnt)
{
    error_t err = EOPNOTSUPP;
    mach_port_t pager = MACH_PORT_NULL;
    uint8_t *block = NULL;
#ifdef EXECSTUB_TEST_DELAYS
    /* A test's build only (execstub-slow.elf, the execlimits selftest): an
     * exec server that is slow or stuck, which is what stubfs's limits for
     * file_exec_paths are for. A request whose first argument string is
     * "@sleep N" is served N ms late; one whose is "@never" is never
     * answered: its reply is held for good with all it brought, as a
     * server stuck in it would hold them, and the next request is served. */
    if (e != NULL && argvCnt >= 7u && memcmp(argv, "@never", 7) == 0) {
        mach_port_t held;
        if (__joist_mig_reply_hold(&held) == 0) {
            return MIG_NO_REPLY;
        }
    }
    if (e != NULL && argvCnt > 7u && memcmp(argv, "@sleep ", 7) == 0 && memchr(argv, 0, argvCnt) != NULL) {
        (void)usleep((useconds_t)atoi(argv + 7) * 1000u);
    }
#endif
    if (e != NULL) {
        struct exl_start s = {.argv = argv,
                              .argv_len = argvCnt,
                              .envp = envp,
                              .envp_len = envpCnt,
                              .nports = portarrayCnt,
                              .nints = intarrayCnt,
                              .ndtable = dtableCnt};
        err = !MACH_PORT_VALID(file) || !MACH_PORT_VALID(oldtask)
                  ? EINVAL
                  : build(file, oldtask, &s, dtable, portarray, intarray, &pager, &block);
    }
#ifdef EXECSTUB_TRACE
    /* (A diagnosis, off by default: execstub says nothing of a request.) */
    printf("execstub: exec_exec_paths: file %u builder %u argv %u envp %u fds %u ports %u ints %u: error %#x\n",
           (unsigned)file, (unsigned)oldtask, (unsigned)argvCnt, (unsigned)envpCnt, (unsigned)dtableCnt,
           (unsigned)portarrayCnt, (unsigned)intarrayCnt, (unsigned)err);
#endif
    /* Nothing kept, whatever the answer. */
    free(block);
    if (MACH_PORT_VALID(pager)) {
        (void)mach_port_deallocate(mach_task_self(), pager);
    }
    if (MACH_PORT_VALID(file)) {
        (void)mach_port_deallocate(mach_task_self(), file);
    }
    if (MACH_PORT_VALID(oldtask)) {
        (void)mach_port_deallocate(mach_task_self(), oldtask);
    }
    memset(page, 0, sizeof page);
    return err;
}

int exec_server(struct joist_mig_msg *in, struct joist_mig_msg *out);

static int demux(struct joist_mig_msg *in, struct joist_mig_msg *out)
{
    return exec_server(in, out) || ports_notify_server(in, out);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    exec_class = ports_create_class(NULL, NULL);
    bucket = ports_create_bucket();
    struct execstub_port *p = NULL;
    mach_port_t boot = MACH_PORT_NULL;
    if (exec_class == NULL || bucket == NULL || ports_create_port(exec_class, bucket, sizeof *p, &p) != 0 ||
        task_get_bootstrap_port(mach_task_self(), &boot) != 0 || !MACH_PORT_VALID(boot)) {
        printf("execstub: no port class, bucket, port or bootstrap port\n");
        return 1;
    }
    printf("execstub: serving\n");
    error_t err = stub_register(boot, STUBREG_EXEC, ports_get_right(p));
    ports_port_deref(p);
    if (err) {
        printf("execstub: stub_register: %s\n", strerror(err));
        return 1;
    }
    ports_manage_port_operations_one_thread(bucket, demux, 0);
    return 0;
}
