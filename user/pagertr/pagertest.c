/* SPDX-License-Identifier: GPL-3.0-only */
/* pagertest - libpager's test translator's client (Phase 6 step 8;
 * docs/phase6-plan.md, step 7's design, item 6): a static glibc program,
 * started by user/glibcroot (GT_PAGER) with the translator's file open
 * read-write as descriptor 3 and read-only as 4 (pagertr.h).
 *
 * It maps the file through glibc's mmap (io_map, then vm_map of the
 * object: mm's MM_REQ_MAP_FILE), MAP_PRIVATE and MAP_SHARED, reads,
 * writes and msyncs, and checks what a second mapping, io_read through
 * the translator (pager_memcpy: mm's pages), and the translator's own copy
 * (io_read of PTR_RAW) see; read-write mappings of the file opened
 * read-write (Joist's own mmap.c: shared through the writable object,
 * private through the read-only one); a shared write through the read-only
 * capability refused (EACCES from mmap; mm's refusal through vm_map); its
 * own PG_READ and PG_WRITE through either pager capability, and a forged
 * PG_HELLO, refused by libpager, the file unchanged (0033's amendment of
 * 2026-11-29: only mm may page); a
 * page past the end (BUS_ADRERR); an injected pager_read_page error
 * (BUS_OBJERR); a truncation (file_set_size: pager_joist_set_size, the
 * pages past it then BUS_ADRERR); the translator's pager_sync,
 * pager_return, pager_flush and pager_offer_page; and the translator
 * killed mid-run by the root at its asking: cached pages still served,
 * the rest BUS_OBJERR, its io_read failing.
 *
 * No signals until Phase 7: its own exception handler (a thread receiving
 * on PTR_SLOT_EXC, the endpoint the root set as the task's fault handler)
 * sees what mm passes on, and resumes a probe (a 3-byte access) past the
 * access with RAX = PASS_MARK | the pass's code.
 *
 * Every check prints "pagertest: <what> ok" (or FAILED) through the
 * kernel's debug write; the last "pagertest: all ok", and it exits with
 * 0, or 1 if one failed. With "bench" as its argument it measures instead
 * (the design's item 7): a fault served from the translator through
 * libpager, one on a page mm has, and mmap plus first touch of a page
 * against io_read of it. */
#include <errno.h>
#include <fcntl.h>
#include <hurd.h>
#include <hurd/io.h>
#include <mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "../lib/joist.h"
#include "pagertr.h"
#include "mm_proto.h" /* (servers/mm: 0033's requests, for the direct calls) */
#include "mmlib.h"
/* glibc's own (sysdeps/joist): a descriptor's recovery record (Phase 7
 * step 8), for the file pointer the translator's replies report. */
#include "joist-recover.h"

#define FD_RW 3
#define FD_RO 4
#define PG PTR_PAGE

static int failed;

static void say(const char *s)
{
    (void)j_debug_write(s, strlen(s));
}

static void check(int ok, const char *what)
{
    char line[200];
    (void)snprintf(line, sizeof line, "pagertest: %s %s\n", what, ok ? "ok" : "FAILED");
    say(line);
    failed |= !ok;
}

static void note(const char *fmt, unsigned long long a, unsigned long long b, unsigned long long c)
{
    char line[200];
    (void)snprintf(line, sizeof line, fmt, a, b, c);
    say(line);
}

/* ---- probes and the exception handler ---- */

/* ptr_load(va): a load from va; ptr_store(va, x): RAX 0, then a store of
 * x; each returns RAX. Each access is 3 bytes, so the handler can resume
 * past it. */
__asm__(".pushsection .text\n"
        ".globl ptr_load\n"
        "ptr_load:\n"
        "ptr_load_at: movq (%rdi), %rax\n"
        "ret\n"
        ".globl ptr_store\n"
        "ptr_store:\n"
        "xorl %eax, %eax\n"
        "ptr_store_at: movq %rsi, (%rdi)\n"
        "ret\n"
        ".popsection\n");
uint64_t ptr_load(volatile const void *va);
uint64_t ptr_store(volatile void *va, uint64_t x);
extern const char ptr_load_at[], ptr_store_at[];

#define PASS_MARK (0xfa11ull << 48)
#define PASSED(v) (((v) & (0xffffull << 48)) == PASS_MARK)
#define PASS_CODE(v) ((v) & 0xffffffffull)

static volatile uint64_t passes, pass_other;

static void *handler(void *arg)
{
    (void)arg;
    for (;;) {
        struct j_msg m = {0};
        (void)j_recv_slots(PTR_SLOT_EXCT, J_SLOT_NONE, 1);
        if (j_recv(PTR_SLOT_EXC, &m, J_FOREVER) != J_OK) {
            continue;
        }
        struct j_thread_regs regs;
        struct j_msg out = {.r = {1u}}; /* the thread ended, if it isn't a probe's */
        int cap = J_CAPS_COUNT(m.caps) == 1;
        if ((m.r[0] & J_FAULT_PASSED) != 0 && cap && j_thread_read_regs(PTR_SLOT_EXCT, &regs) == J_OK &&
            (regs.pc == (uint64_t)(uintptr_t)ptr_load_at || regs.pc == (uint64_t)(uintptr_t)ptr_store_at)) {
            regs.pc += 3u;
            regs.r[J_RAX] = PASS_MARK | J_FAULT_CODE(m.r[0]);
            if (j_thread_write_regs(PTR_SLOT_EXCT, &regs) == J_OK) {
                out.r[0] = J_FAULT_RESUME;
            }
            passes++;
        } else {
            pass_other++;
        }
        (void)j_reply(&out);
        if (cap) {
            (void)j_cap_delete(PTR_SLOT_EXCT);
        }
    }
    return NULL;
}

/* ---- the translator's windows ---- */

static uint64_t raw_word(uint64_t p, unsigned w)
{
    uint64_t v = ~0ull;
    if (pread(FD_RO, &v, 8, (off_t)(PTR_RAW + p * PG + w * 8u)) != 8) {
        return 0xdeadull;
    }
    return v;
}

static uint64_t io_word(uint64_t p, unsigned w)
{
    uint64_t v = ~0ull;
    if (pread(FD_RO, &v, 8, (off_t)(p * PG + w * 8u)) != 8) {
        return 0xdeadull;
    }
    return v;
}

static struct ptr_stats stats(void)
{
    struct ptr_stats s;
    memset(&s, 0xff, sizeof s);
    if (pread(FD_RO, &s, sizeof s, (off_t)PTR_STATS) != (ssize_t)sizeof s) {
        say("pagertest: the translator's counters couldn't be read\n");
    }
    return s;
}

static int ctl(uint64_t op, uint64_t a)
{
    struct ptr_ctl c = {.op = op, .a = a};
    return pwrite(FD_RW, &c, sizeof c, (off_t)PTR_CTL) == (ssize_t)sizeof c ? 0 : errno;
}

static uint64_t word(const volatile void *m, uint64_t p, unsigned w)
{
    return ((const volatile uint64_t *)m)[p * PTR_WORDS + w];
}

static volatile uint64_t *wp(void *m, uint64_t p, unsigned w)
{
    return (volatile uint64_t *)m + p * PTR_WORDS + w;
}

static uint64_t rdtsc_now(void)
{
    uint32_t lo, hi;
    __asm__ volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi) : : "memory");
    return (uint64_t)hi << 32 | lo;
}

/* One raw Call from a thread of its own with its own IPC buffer (glibc's
 * buffer for the thread never registered): the page in raw_page goes
 * with it. */
static uint64_t one_slot, one_e;
static struct j_msg one_msg;
static uint64_t one_page[PTR_WORDS] __attribute__((aligned(PG)));
static void *one_thread(void *arg)
{
    (void)arg;
    (void)j_ipc_buffer(one_page);
    one_e = j_call(one_slot, &one_msg, 10000u * J_MS);
    (void)j_ipc_buffer(NULL);
    return NULL;
}
static int one_call(uint64_t slot, struct j_msg *m)
{
    pthread_t t;
    one_slot = slot;
    one_msg = *m;
    if (pthread_create(&t, NULL, one_thread, NULL) != 0 || pthread_join(t, NULL) != 0) {
        return -1;
    }
    *m = one_msg;
    return (int)one_e;
}

/* ---- the checks ---- */

static void checks(void)
{
    struct stat st;
    check(fstat(FD_RO, &st) == 0 && st.st_size == PTR_SIZE, "the file's size by io_stat");

    /* MAP_PRIVATE, read. */
    size_t len = (size_t)PTR_PAGES * PG;
    char *m = mmap(0, len, PROT_READ, MAP_PRIVATE, FD_RO, 0);
    check(m != MAP_FAILED, "mmap MAP_PRIVATE PROT_READ");
    if (m == MAP_FAILED) {
        return;
    }
    int good = 1;
    static const uint64_t pages[] = {0, 1, 5, 100, 383, PTR_LOCKED_FROM, PTR_LOCKED_FROM + 3, PTR_PAGES - 2};
    for (unsigned i = 0; i < sizeof pages / sizeof pages[0]; i++) {
        for (unsigned w = 0; w < PTR_WORDS; w += 97) {
            good &= word(m, pages[i], w) == PTR_VAL(pages[i], w);
        }
    }
    uint64_t last = PTR_PAGES - 1u, tail = PTR_SIZE - last * PG;
    good &= word(m, last, 0) == PTR_VAL(last, 0);
    for (uint64_t b = tail; b < PG; b++) {
        good &= m[last * PG + b] == 0;
    }
    check(good, "a private mapping reads the file's pages (and zero past its end in the last)");
    struct ptr_stats s0 = stats();
    check(s0.reads >= 9 && s0.alias_ok == 1, "the translator served them through libpager");

    /* MAP_PRIVATE, written: a copy of the task's own. */
    char *mp = mmap(0, 8 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE, FD_RO, 0);
    check(mp != MAP_FAILED, "mmap MAP_PRIVATE PROT_READ|PROT_WRITE of the read-only file");
    if (mp != MAP_FAILED) {
        *wp(mp, 2, 0) = 0x1111;
        check(word(mp, 2, 0) == 0x1111 && word(mp, 2, 1) == PTR_VAL(2, 1) && word(m, 2, 0) == PTR_VAL(2, 0) &&
                  raw_word(2, 0) == PTR_VAL(2, 0) && io_word(2, 0) == PTR_VAL(2, 0),
              "a private write stays the task's (another mapping, io_read and the translator don't see it)");
        check(munmap(mp, 8 * PG) == 0, "munmap of a private file mapping");
    }

    /* Read-write mappings of the file opened read-write (Joist's own
     * mmap.c, the owner's answer to step 7's question 2): MAP_SHARED
     * through the writable object, written, synced, seen by the
     * translator; MAP_PRIVATE through the read-only one, written, never
     * reaching it. */
    char *srw = mmap(0, 4 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, FD_RW, (off_t)(60 * PG));
    check(srw != MAP_FAILED, "mmap MAP_SHARED PROT_READ|PROT_WRITE of the read-write file");
    if (srw != MAP_FAILED) {
        int r_ok = word(srw, 1, 4) == PTR_VAL(61, 4);
        *wp(srw, 1, 4) = 0x6161;
        *wp(srw, 3, 5) = 0x6363;
        check(r_ok && word(srw, 1, 4) == 0x6161 && io_word(61, 4) == 0x6161 && raw_word(61, 4) == PTR_VAL(61, 4),
              "a shared read-write mapping reads, and its writes are seen by io_read at once");
        check(msync(srw, 4 * PG, MS_SYNC) == 0 && raw_word(61, 4) == 0x6161 && raw_word(63, 5) == 0x6363 &&
                  raw_word(62, 4) == PTR_VAL(62, 4),
              "msync: the translator has them");
        check(munmap(srw, 4 * PG) == 0, "munmap of the shared read-write mapping");
    }
    char *prw = mmap(0, 4 * PG, PROT_READ | PROT_WRITE, MAP_PRIVATE, FD_RW, (off_t)(70 * PG));
    check(prw != MAP_FAILED, "mmap MAP_PRIVATE PROT_READ|PROT_WRITE of the read-write file");
    if (prw != MAP_FAILED) {
        *wp(prw, 1, 4) = 0x7171;
        check(word(prw, 1, 4) == 0x7171 && word(prw, 2, 4) == PTR_VAL(72, 4) && io_word(71, 4) == PTR_VAL(71, 4),
              "a private read-write mapping's write stays the task's");
        check(msync(prw, 4 * PG, MS_SYNC) == 0 && raw_word(71, 4) == PTR_VAL(71, 4) && io_word(71, 4) == PTR_VAL(71, 4),
              "msync of it: nothing reaches the translator");
        check(munmap(prw, 4 * PG) == 0 && raw_word(71, 4) == PTR_VAL(71, 4), "munmap of it: still nothing");
    }

    /* A shared write through the read-only capability: refused. */
    errno = 0;
    char *bad = mmap(0, PG, PROT_READ | PROT_WRITE, MAP_SHARED, FD_RO, 0);
    check(bad == MAP_FAILED && errno == EACCES, "mmap MAP_SHARED write of the read-only file: EACCES");
    mach_port_t rd = MACH_PORT_NULL, wr = MACH_PORT_NULL;
    error_t err = io_map(getdport(FD_RO), &rd, &wr);
    check(err == 0 && MACH_PORT_VALID(rd) && wr == MACH_PORT_NULL, "io_map of the read-only open: one object");
    if (err == 0 && MACH_PORT_VALID(rd)) {
        vm_address_t a = 0;
        kern_return_t k = vm_map(mach_task_self(), &a, PG, 0, 1, rd, 0, 0, VM_PROT_READ | VM_PROT_WRITE,
                                 VM_PROT_ALL, VM_INHERIT_SHARE);
        check(k == KERN_PROTECTION_FAILURE, "mm refuses a shared writable vm_map through it (no MM_PAGER_W)");
        a = 0;
        k = vm_map(mach_task_self(), &a, PG, 0, 1, rd, 0, 1, VM_PROT_READ | VM_PROT_WRITE, VM_PROT_ALL,
                   VM_INHERIT_COPY);
        check(k == KERN_SUCCESS && word((void *)a, 0, 3) == PTR_VAL(0, 3), "and maps a private one");
        if (k == KERN_SUCCESS) {
            (void)vm_deallocate(mach_task_self(), a, PG);
        }
        (void)mach_port_deallocate(mach_task_self(), rd);
    }
    rd = wr = MACH_PORT_NULL;
    err = io_map(getdport(FD_RW), &rd, &wr);
    check(err == 0 && MACH_PORT_VALID(rd) && MACH_PORT_VALID(wr) && rd != wr,
          "io_map of the read-write open: both capabilities");
    if (MACH_PORT_VALID(rd)) {
        (void)mach_port_deallocate(mach_task_self(), rd);
    }
    if (MACH_PORT_VALID(wr)) {
        (void)mach_port_deallocate(mach_task_self(), wr);
    }

    /* MAP_SHARED, written: PROT_WRITE alone (it reads too), through the
     * writable capability. Pages in both halves (with and without
     * write_lock). */
    char *ms = mmap(0, len, PROT_WRITE, MAP_SHARED, FD_RW, 0);
    check(ms != MAP_FAILED, "mmap MAP_SHARED PROT_WRITE of the read-write file");
    char *m2 = mmap(0, len, PROT_READ, MAP_SHARED, FD_RO, 0);
    check(m2 != MAP_FAILED, "a second, read-only, shared mapping");
    if (ms == MAP_FAILED || m2 == MAP_FAILED) {
        return;
    }
    static const uint64_t wpages[] = {10, 11, 12, 13, PTR_LOCKED_FROM + 10, PTR_LOCKED_FROM + 11,
                                      PTR_LOCKED_FROM + 12, PTR_LOCKED_FROM + 13};
    for (unsigned i = 0; i < 8; i++) {
        *wp(ms, wpages[i], 1) = 0xabc00000u + i;
        *wp(ms, wpages[i], 500) = 0xdef00000u + i;
    }
    good = 1;
    int io_good = 1, raw_before = 1;
    for (unsigned i = 0; i < 8; i++) {
        good &= word(ms, wpages[i], 1) == 0xabc00000u + i && word(m2, wpages[i], 1) == 0xabc00000u + i &&
                word(m2, wpages[i], 500) == 0xdef00000u + i && word(m2, wpages[i], 2) == PTR_VAL(wpages[i], 2);
        io_good &= io_word(wpages[i], 1) == 0xabc00000u + i;
        raw_before &= raw_word(wpages[i], 1) == PTR_VAL(wpages[i], 1);
    }
    check(good, "shared writes seen by a second mapping at once");
    check(io_good, "and by io_read through the translator (mm's pages)");
    check(raw_before, "and not yet by the translator's own copy");
    check(msync(ms, len, MS_SYNC) == 0, "msync MS_SYNC");
    good = 1;
    for (unsigned i = 0; i < 8; i++) {
        good &= raw_word(wpages[i], 1) == 0xabc00000u + i && raw_word(wpages[i], 500) == 0xdef00000u + i &&
                raw_word(wpages[i], 2) == PTR_VAL(wpages[i], 2);
    }
    struct ptr_stats s1 = stats();
    check(good && s1.writes >= 8, "after msync the translator has them (pager_write_page)");
    check(s1.unlocks >= 4, "pages read with write_lock unlocked before their first shared write (PG_UNLOCK)");
    errno = 0;
    check(msync(ms + 1, PG, MS_SYNC) == -1 && errno == EINVAL, "msync not on a page: EINVAL");
    errno = 0;
    check(msync(ms, PG, 0x100) == -1 && errno == EINVAL, "msync with a flag POSIX hasn't: EINVAL");
    /* (On the Hurd MS_SYNC is 0, so MS_SYNC|MS_ASYNC is MS_ASYNC: no EINVAL
     * for it can be told.) A hole in the range: ENOMEM, nothing written. */
    char *mh = mmap(0, 4 * PG, PROT_WRITE, MAP_SHARED, FD_RW, 0);
    check(mh != MAP_FAILED && munmap(mh + PG, 2 * PG) == 0, "a shared mapping with a hole");
    if (mh != MAP_FAILED) {
        uint64_t w0 = stats().writes;
        *wp(mh, 0, 9) = 0x9999;
        errno = 0;
        check(msync(mh, 4 * PG, MS_SYNC) == -1 && errno == ENOMEM && stats().writes == w0 &&
                  raw_word(0, 9) == PTR_VAL(0, 9),
              "msync over the hole: ENOMEM, nothing written");
        check(msync(mh, PG, MS_SYNC) == 0 && raw_word(0, 9) == 0x9999, "msync of its first page alone");
        (void)munmap(mh, PG);
        (void)munmap(mh + 3 * PG, PG);
    }
    check(msync(ms, PG, MS_ASYNC | MS_INVALIDATE) == 0 && msync(m, PG, MS_SYNC) == 0,
          "msync MS_ASYNC|MS_INVALIDATE, and of a private mapping");

    /* io_write through the translator (pager_memcpy into mm's page). */
    uint64_t z = 0x7777777777ull;
    check(pwrite(FD_RW, &z, 8, (off_t)(20 * PG + 8 * 3)) == 8 && word(m2, 20, 3) == z && word(ms, 20, 3) == z,
          "io_write through the translator reaches the mappings");

    /* Past the end. */
    char *me = mmap(0, (PTR_PAGES + 2u) * (size_t)PG, PROT_READ, MAP_SHARED, FD_RO, 0);
    check(me != MAP_FAILED, "a mapping two pages longer than the file");
    if (me != MAP_FAILED) {
        uint64_t v = ptr_load(me + (size_t)PTR_PAGES * PG);
        uint64_t v2 = ptr_load(me + (size_t)(PTR_PAGES - 1u) * PG);
        check(PASSED(v) && PASS_CODE(v) == J_BUS_ADRERR && !PASSED(v2),
              "past the file's end: BUS_ADRERR (its last page served)");
    }

    /* An injected pager_read_page error, on a page not yet read. */
    uint64_t ep = 300;
    check(ctl(PTR_CTL_ERROR, ep) == 0, "the translator told to fail a page");
    uint64_t v = ptr_load(m2 + ep * PG);
    check(PASSED(v) && PASS_CODE(v) == J_BUS_OBJERR, "pager_read_page's error: BUS_OBJERR");
    check(stats().errors >= 1, "the translator saw the read it failed");
    check(ctl(PTR_CTL_ERROR, ~0ull) == 0, "the error taken back");
    v = ptr_load(m2 + ep * PG + 8);
    {
        char line[160];
        (void)snprintf(line, sizeof line, "pagertest: the failed page read again after: %s (0x%llx)\n",
                       PASSED(v) ? "passed" : "served", (unsigned long long)v);
        say(line);
    }

    /* The translator's own requests to mm. */
    *wp(ms, 30, 0) = 0x3030;
    check(ctl(PTR_CTL_SYNC, 0) == 0 && raw_word(30, 0) == 0x3030, "pager_sync: a dirty page written back");
    *wp(ms, 31, 0) = 0x3131;
    check(ctl(PTR_CTL_RETURN, 0) == 0 && raw_word(31, 0) == 0x3131 && word(m2, 31, 0) == 0x3131 &&
              word(m2, 30, 0) == 0x3030,
          "pager_return: dirty pages written back, then read again from the translator");
    *wp(ms, 32, 0) = 0x3232;
    uint64_t r0 = stats().reads;
    check(ctl(PTR_CTL_FLUSH, 0) == 0 && raw_word(32, 0) == PTR_VAL(32, 0) && word(m2, 32, 0) == PTR_VAL(32, 0) &&
              stats().reads > r0,
          "pager_flush: pages dropped, a dirty one unwritten (upstream's meaning: Question 1)");
    check(ctl(PTR_CTL_OFFER, 0) == 0 && stats().offer_errno == EOPNOTSUPP, "pager_offer_page: EOPNOTSUPP");

    /* Only mm may page (0033's amendment of 2026-11-29; step 7's question
     * 3 found the hole). This client's own PG_READ and PG_WRITE through
     * either pager capability io_map gives it, read-only and writable:
     * refused, the translator's page unchanged. And a PG_HELLO it forges,
     * with a capability to mm badged for its task and with a pager
     * capability: refused, mm's capability kept (a page mm hasn't read is
     * served after, and the tests below need the translator's calls to
     * mm). */
    rd = wr = MACH_PORT_NULL;
    err = io_map(getdport(FD_RW), &rd, &wr);
    check(err == 0 && MACH_PORT_VALID(rd) && MACH_PORT_VALID(wr), "io_map for the client's own requests");
    if (err == 0 && MACH_PORT_VALID(rd) && MACH_PORT_VALID(wr)) {
        const mach_port_t caps[2] = {rd, wr};
        static const char *const which[2] = {"read-only", "writable"};
        uint64_t r50 = raw_word(50, 7);
        for (unsigned c = 0; c < 2; c++) {
            for (unsigned w = 0; w < PTR_WORDS; w++) {
                one_page[w] = 0x4141414141414141ull + c;
            }
            struct j_msg fr = {.r = {MM_PG_REQ(MM_PG_READ), 50, 0}};
            int er = one_call(caps[c], &fr);
            for (unsigned w = 0; w < PTR_WORDS; w++) {
                one_page[w] = 0x4141414141414141ull + c;
            }
            struct j_msg fm = {.r = {MM_PG_REQ(MM_PG_WRITE), 50, PTR_SIZE}, .caps = J_WORDS_SET(PTR_WORDS)};
            int ew = one_call(caps[c], &fm);
            char what[160];
            (void)snprintf(what, sizeof what,
                           "a PG_READ and a PG_WRITE this client sent through the %s capability refused, the "
                           "file unchanged",
                           which[c]);
            check(er == 0 && fr.r[0] == MM_PGR_ERROR && one_page[7] == 0x4141414141414141ull + c && ew == 0 &&
                      fm.r[0] == MM_PGR_ERROR && raw_word(50, 7) == r50 && r50 == PTR_VAL(50, 7) &&
                      io_word(50, 7) == PTR_VAL(50, 7),
                  what);
        }
        uint64_t h0 = stats().reads;
        struct j_msg fh = {.r = {MM_PG_REQ(MM_PG_HELLO)}, .caps = J_CAPS1(PTR_SLOT_MMTASK, J_R_SEND)};
        int eh = one_call(rd, &fh);
        struct j_msg fh2 = {.r = {MM_PG_REQ(MM_PG_HELLO)}, .caps = J_CAPS1(wr, J_R_SEND)};
        int eh2 = one_call(wr, &fh2);
        check(eh == 0 && fh.r[0] == MM_PGR_ERROR && eh2 == 0 && fh2.r[0] == MM_PGR_ERROR,
              "a forged PG_HELLO refused (a capability to mm badged for a task; a pager capability)");
        uint64_t vh = ptr_load(m2 + 90 * PG + 8);
        check(!PASSED(vh) && vh == PTR_VAL(90, 1) && stats().reads > h0,
              "mm's own capability to the translator kept: a page it hadn't read served after");
    }
    if (MACH_PORT_VALID(rd)) {
        (void)mach_port_deallocate(mach_task_self(), rd);
    }
    if (MACH_PORT_VALID(wr)) {
        (void)mach_port_deallocate(mach_task_self(), wr);
    }

    /* A truncation: file_set_size, the translator's pager_joist_set_size. */
    uint64_t cut = 2u * 1024u * 1024u + 100u, cp = cut / PG + 1u;
    check(word(m2, cp, 0) == PTR_VAL(cp, 0) && word(m2, cp + 5, 0) == PTR_VAL(cp + 5, 0),
          "pages past the coming end read first");
    check(ftruncate(FD_RW, (off_t)cut) == 0 && fstat(FD_RO, &st) == 0 && (uint64_t)st.st_size == cut,
          "ftruncate (file_set_size)");
    v = ptr_load(m2 + cp * PG);
    uint64_t v2 = ptr_load(m2 + (cp + 5) * PG);
    uint64_t v3 = ptr_load(m2 + (cp - 2) * PG);
    check(PASSED(v) && PASS_CODE(v) == J_BUS_ADRERR && PASSED(v2) && PASS_CODE(v2) == J_BUS_ADRERR && !PASSED(v3),
          "pages past the new end: BUS_ADRERR, though mm had them");
    char b8[8];
    check(pread(FD_RO, b8, 8, (off_t)(cp * PG)) == 0, "io_read past the new end: nothing");

    /* The file pointer (Phase 7 step 8): what io_read's and io_write's
     * replies report is what lseek says, and what the descriptor's
     * recovery record holds; a read or a write at an offset of its own
     * leaves it. (Both descriptors came with the program: inherited
     * across exec, so unrecoverable, their identity asked once.) */
    static struct joist_recover_info ri;
    uint64_t w8 = 0, at2[2] = {1, 2};
    check(pread(FD_RO, at2, 16, (off_t)(2 * PG)) == 16, "two words of page 2 by pread");
    int fp_ok = __joist_recover_get(FD_RO, &ri) == 0 && ri.class == JR_UNRECOVERABLE && ri.why == JR_WHY_INHERITED &&
                ri.has_ident && ri.offset == 0 && ri.path[0] == '\0' && ri.state == JR_LIVE;
    check(fp_ok, "the descriptors' recovery records: inherited across exec; the file pointer the preads' replies reported, 0");
    fp_ok = lseek(FD_RO, (off_t)(2 * PG), SEEK_SET) == (off_t)(2 * PG) && __joist_recover_get(FD_RO, &ri) == 0 &&
            ri.offset == (int64_t)(2 * PG);
    fp_ok &= read(FD_RO, &w8, 8) == 8 && w8 == at2[0] && __joist_recover_get(FD_RO, &ri) == 0 &&
             ri.offset == (int64_t)(2 * PG + 8) && lseek(FD_RO, 0, SEEK_CUR) == (off_t)(2 * PG + 8);
    fp_ok &= read(FD_RO, &w8, 8) == 8 && w8 == at2[1] && __joist_recover_get(FD_RO, &ri) == 0 &&
             ri.offset == (int64_t)(2 * PG + 16) && lseek(FD_RO, 0, SEEK_CUR) == (off_t)(2 * PG + 16);
    fp_ok &= pread(FD_RO, &w8, 8, (off_t)(5 * PG)) == 8 && __joist_recover_get(FD_RO, &ri) == 0 &&
             ri.offset == (int64_t)(2 * PG + 16) && lseek(FD_RO, 0, SEEK_CUR) == (off_t)(2 * PG + 16);
    check(fp_ok, "io_read's replies report the file pointer (as lseek, and in the record); a pread leaves it");
    w8 = 0x7061676572747221ull;
    fp_ok = lseek(FD_RW, (off_t)(30 * PG + 64), SEEK_SET) == (off_t)(30 * PG + 64) && write(FD_RW, &w8, 8) == 8 &&
            __joist_recover_get(FD_RW, &ri) == 0 && ri.offset == (int64_t)(30 * PG + 72) &&
            lseek(FD_RW, 0, SEEK_CUR) == (off_t)(30 * PG + 72);
    fp_ok &= pwrite(FD_RW, &w8, 8, (off_t)(31 * PG)) == 8 && __joist_recover_get(FD_RW, &ri) == 0 &&
             ri.offset == (int64_t)(30 * PG + 72) && lseek(FD_RW, -8, SEEK_CUR) == (off_t)(30 * PG + 64);
    uint64_t back = 0;
    fp_ok &= read(FD_RW, &back, 8) == 8 && back == w8 && __joist_recover_get(FD_RW, &ri) == 0 &&
             ri.offset == (int64_t)(30 * PG + 72);
    fp_ok &= lseek(FD_RW, 0, SEEK_END) == (off_t)cut && __joist_recover_get(FD_RW, &ri) == 0 &&
             ri.offset == (int64_t)cut;
    /* (the other descriptor's pointer is its own) */
    fp_ok &= lseek(FD_RO, 0, SEEK_CUR) == (off_t)(2 * PG + 16);
    check(fp_ok, "io_write's replies report the file pointer (as lseek, and in the record); a pwrite leaves it");

    /* The translator killed mid-run: mappings made before, some pages read. */
    uint64_t k0 = 400;
    char *k1 = mmap(0, 40 * PG, PROT_READ, MAP_SHARED, FD_RO, (off_t)(k0 * PG));
    char *k2 = mmap(0, 40 * PG, PROT_READ, MAP_SHARED, FD_RO, (off_t)(k0 * PG));
    check(k1 != MAP_FAILED && k2 != MAP_FAILED, "two mappings for the kill");
    if (k1 == MAP_FAILED || k2 == MAP_FAILED) {
        return;
    }
    good = 1;
    for (unsigned i = 0; i < 10; i++) {
        good &= word(k1, i, 7) == PTR_VAL(k0 + i, 7);
    }
    check(good, "ten pages read before the kill");
    struct j_msg km = {.r = {PTR_BOOT_KILL}};
    check(j_call(3, &km, 10000u * J_MS) == J_OK && km.r[0] == 0, "the root killed the translator");
    good = 1;
    for (unsigned i = 0; i < 10; i++) {
        v = ptr_load(k2 + (size_t)i * PG + 7 * 8);
        good &= !PASSED(v) && v == PTR_VAL(k0 + i, 7);
    }
    check(good, "pages mm has still served after the kill (a second mapping)");
    good = 1;
    for (unsigned i = 20; i < 30; i++) {
        v = ptr_load(k2 + (size_t)i * PG);
        good &= PASSED(v) && PASS_CODE(v) == J_BUS_OBJERR;
    }
    check(good, "pages it hadn't: BUS_OBJERR");
    errno = 0;
    check(pread(FD_RO, b8, 8, 0) == -1 && errno == EIO, "io_read of the dead translator fails: EIO");
    check(__joist_recover_get(FD_RO, &ri) == 0 && ri.state == JR_GONE && ri.class == JR_UNRECOVERABLE &&
              ri.offset == (int64_t)(2 * PG + 16),
          "its record: gone, with the last offset reported");
    errno = 0;
    check(mmap(0, PG, PROT_READ, MAP_SHARED, FD_RO, 0) == MAP_FAILED, "mmap of the dead translator's file fails");
    check(pass_other == 0, "no fault but the probes' reached the handler");
    note("pagertest: %llu passes handled\n", (unsigned long long)passes, 0, 0);
}

/* ---- the measurements (the design's item 7) ---- */

#define ROUNDS 8u
#define PER 64u
#define N (ROUNDS * PER)

static int cmp(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void report(const char *what, uint64_t *t, unsigned n)
{
    qsort(t, n, sizeof t[0], cmp);
    char line[200];
    (void)snprintf(line, sizeof line, "pagertest: bench %s: median %llu, p10 %llu, p90 %llu, least %llu, most %llu (n %u)\n",
                   what, (unsigned long long)t[n / 2], (unsigned long long)t[n / 10],
                   (unsigned long long)t[n * 9 / 10], (unsigned long long)t[0], (unsigned long long)t[n - 1], n);
    say(line);
}

/* After a flush: until the translator's count of PG_EVICTED notices has
 * stood still for 60 ms (mm sends one for each page it dropped, and has
 * one helper busy a file, so a fault waits behind those queued). The
 * notices that came. */
static uint64_t drain(void)
{
    uint64_t e0 = stats().evicts, last = e0;
    for (unsigned still = 0; still < 3;) {
        usleep(20000);
        uint64_t e = stats().evicts;
        still = e == last ? still + 1 : 0;
        last = e;
    }
    return last - e0;
}

static void bench(void)
{
    static uint64_t from[N], cached[N], mt[N], io[N], mtc[N], ioc[N];
    size_t len = (size_t)PTR_PAGES * PG;
    char *a = mmap(0, len, PROT_READ, MAP_SHARED, FD_RO, 0);
    char *b = mmap(0, len, PROT_READ, MAP_SHARED, FD_RO, 0);
    check(a != MAP_FAILED && b != MAP_FAILED, "bench: two shared mappings");
    if (a == MAP_FAILED || b == MAP_FAILED) {
        return;
    }
    char buf[PG] __attribute__((aligned(16)));
    static uint64_t anon[N];
    struct ptr_stats s0 = stats(), s1 = s0;
    uint64_t rd = 0, rd_mmap = 0, rd_fill = 0, rd_n = 0, notices = 0;
    for (unsigned r = 0; r < ROUNDS; r++) {
        /* Every page dropped from mm first (pager_flush): each touch is a
         * page-in from the translator, through libpager. */
        check(ctl(PTR_CTL_FLUSH, 0) == 0, "bench: flushed");
        notices += drain();
        s0 = stats();
        for (unsigned i = 0; i < PER; i++) {
            uint64_t p = 1 + r * 3u + i * 5u;
            uint64_t t0 = rdtsc_now();
            (void)word(a, p, 0);
            from[r * PER + i] = rdtsc_now() - t0;
            t0 = rdtsc_now();
            (void)word(b, p, 0);
            cached[r * PER + i] = rdtsc_now() - t0;
        }
        s1 = stats();
        rd += s1.rd_cycles - s0.rd_cycles;
        rd_mmap += s1.rd_mmap_cycles - s0.rd_mmap_cycles;
        rd_fill += s1.rd_fill_cycles - s0.rd_fill_cycles;
        rd_n += s1.rd_timed - s0.rd_timed;
        /* For scale: what the buffer pager_read_page allocates costs the
         * client (anonymous memory: mmap, a first touch, munmap). */
        for (unsigned i = 0; i < PER; i++) {
            uint64_t t0 = rdtsc_now();
            char *z = mmap(0, PG, PROT_READ | PROT_WRITE, MAP_ANON, 0, 0);
            *(volatile char *)z = 1;
            (void)munmap(z, PG);
            anon[r * PER + i] = rdtsc_now() - t0;
        }
        /* mmap and first touch of a page against io_read of it, from the
         * translator (dropped first) and from mm's cache. */
        check(ctl(PTR_CTL_FLUSH, 0) == 0, "bench: flushed");
        notices += drain();
        for (unsigned i = 0; i < PER; i++) {
            uint64_t p = 400 + i * 4u, q = p + 1;
            uint64_t t0 = rdtsc_now();
            char *w = mmap(0, PG, PROT_READ, MAP_SHARED, FD_RO, (off_t)(p * PG));
            (void)*(volatile char *)w;
            (void)munmap(w, PG);
            mt[r * PER + i] = rdtsc_now() - t0;
            t0 = rdtsc_now();
            (void)pread(FD_RO, buf, PG, (off_t)(q * PG));
            io[r * PER + i] = rdtsc_now() - t0;
            t0 = rdtsc_now();
            w = mmap(0, PG, PROT_READ, MAP_SHARED, FD_RO, (off_t)(q * PG));
            (void)*(volatile char *)w;
            (void)munmap(w, PG);
            mtc[r * PER + i] = rdtsc_now() - t0;
            t0 = rdtsc_now();
            (void)pread(FD_RO, buf, PG, (off_t)(p * PG));
            ioc[r * PER + i] = rdtsc_now() - t0;
        }
    }
    report("a fault from the translator through libpager", from, N);
    report("a fault on a page mm has (second mapping)", cached, N);
    report("mmap + first touch + munmap, page from the translator", mt, N);
    report("io_read of 4 KiB, page from the translator", io, N);
    report("mmap + first touch + munmap, page mm has", mtc, N);
    report("io_read of 4 KiB, page mm has", ioc, N);
    report("anonymous page: mmap + first touch + munmap", anon, N);
    char line[200];
    (void)snprintf(line, sizeof line,
                   "pagertest: bench inside pager_read_page, mean of %llu reads: all %llu, its buffer's mmap %llu, "
                   "filling it (a first touch) %llu\n",
                   (unsigned long long)rd_n, (unsigned long long)(rd_n ? rd / rd_n : 0),
                   (unsigned long long)(rd_n ? rd_mmap / rd_n : 0), (unsigned long long)(rd_n ? rd_fill / rd_n : 0));
    say(line);
    (void)snprintf(line, sizeof line, "pagertest: bench PG_EVICTED notices after the %u flushes: %llu\n", 2u * ROUNDS,
                   (unsigned long long)notices);
    say(line);
}

/* libpager's own round trip, without mm, as far as a client can make one
 * since only mm may page (0033's amendment of 2026-11-29): this client
 * calling the pager capability (the read-only one io_map gave) with
 * PG_UNLOCK, registers only, from a thread of its own with its own IPC
 * buffer (no glibc call on it: glibc's buffer for the thread is never
 * registered), every one refused (MM_PGR_ERROR: not mm's badge). That is
 * glibc's server loop, libports and libpager's demuxer up to its badge
 * check, and back. (Until 2026-12-01 a PG_READ with a page and a
 * PG_UNLOCK answered; step 6's pagerd figures are its own calls.) */
static uint64_t raw_obj, raw_un[N];
static volatile int raw_done;
static uint64_t raw_buf[PTR_WORDS] __attribute__((aligned(PG)));
static void *raw_thread(void *arg)
{
    (void)arg;
    (void)j_ipc_buffer(raw_buf);
    for (unsigned i = 0; i < N; i++) {
        struct j_msg m = {.r = {MM_PG_REQ(MM_PG_UNLOCK), 1u + i % 200u}};
        uint64_t t0 = rdtsc_now();
        uint64_t e = j_call(raw_obj, &m, 10000u * J_MS);
        raw_un[i] = rdtsc_now() - t0;
        if (e != J_OK || m.r[0] != MM_PGR_ERROR) {
            raw_un[i] = ~0ull;
        }
    }
    (void)j_ipc_buffer(NULL);
    raw_done = 1;
    return NULL;
}

static void bench_raw(void)
{
    mach_port_t rd = MACH_PORT_NULL, wr = MACH_PORT_NULL;
    if (io_map(getdport(FD_RO), &rd, &wr) != 0 || !MACH_PORT_VALID(rd)) {
        check(0, "bench: io_map for the direct calls");
        return;
    }
    raw_obj = rd;
    pthread_t t;
    check(pthread_create(&t, NULL, raw_thread, NULL) == 0, "bench: the direct calls' thread");
    while (!raw_done) {
        usleep(10000);
    }
    unsigned bad = 0;
    for (unsigned i = 0; i < N; i++) {
        bad += raw_un[i] == ~0ull;
    }
    check(bad == 0, "bench: every direct PG_UNLOCK refused");
    report("libpager's round trip, PG_UNLOCK refused (registers only)", raw_un, N);
    (void)mach_port_deallocate(mach_task_self(), rd);
    if (MACH_PORT_VALID(wr)) {
        (void)mach_port_deallocate(mach_task_self(), wr);
    }
}

/* Faults right after a flush, its PG_EVICTED notices still queued: the
 * first PER, against a drained round's (the design's item 7 found it). */
static void bench_queued(void)
{
    static uint64_t q[PER], d[PER];
    size_t len = (size_t)PTR_PAGES * PG;
    char *a = mmap(0, len, PROT_READ, MAP_SHARED, FD_RO, 0);
    if (a == MAP_FAILED) {
        return;
    }
    for (unsigned i = 0; i < PER; i++) {
        (void)word(a, 600 + i, 0);
    }
    check(ctl(PTR_CTL_FLUSH, 0) == 0, "bench: flushed");
    for (unsigned i = 0; i < PER; i++) {
        uint64_t t0 = rdtsc_now();
        (void)word(a, 600 + i, 1);
        q[i] = rdtsc_now() - t0;
    }
    check(ctl(PTR_CTL_FLUSH, 0) == 0, "bench: flushed");
    (void)drain();
    for (unsigned i = 0; i < PER; i++) {
        uint64_t t0 = rdtsc_now();
        (void)word(a, 600 + i, 2);
        d[i] = rdtsc_now() - t0;
    }
    /* The same, 2 ms apart (whatever budget a context has is replenished
     * between). */
    static uint64_t sp[PER];
    check(ctl(PTR_CTL_FLUSH, 0) == 0, "bench: flushed");
    for (unsigned i = 0; i < PER; i++) {
        usleep(2000);
        uint64_t t0 = rdtsc_now();
        (void)word(a, 600 + i, 3);
        sp[i] = rdtsc_now() - t0;
    }
    /* Where the time goes: 64 faults on pages mm hasn't, each against the
     * translator's times for its pager_read_page (one CPU: one TSC). */
    static uint64_t f0[PER], f1[PER], in_[PER], mid[PER], out_[PER];
    check(ctl(PTR_CTL_FLUSH, 0) == 0, "bench: flushed");
    for (unsigned i = 0; i < PER; i++) {
        f0[i] = rdtsc_now();
        (void)word(a, 600 + i, 4);
        f1[i] = rdtsc_now();
    }
    static struct ptr_ring rg;
    if (pread(FD_RO, &rg, sizeof rg, (off_t)PTR_RING) == (ssize_t)sizeof rg && rg.n >= PER) {
        unsigned k = 0;
        for (uint64_t j = rg.n - PER; j < rg.n; j++, k++) {
            unsigned r = (unsigned)(j % PTR_RING_N);
            in_[k] = rg.enter[r] - f0[k];
            mid[k] = rg.leave[r] - rg.enter[r];
            out_[k] = f1[k] - rg.leave[r];
            if (rg.page[r] != 600 + k) {
                in_[k] = mid[k] = out_[k] = 0;
            }
        }
        report("a fault's start to pager_read_page's (mm, its helper, libports, libpager)", in_, PER);
        report("inside pager_read_page", mid, PER);
        report("pager_read_page's end to the fault's (libpager's copy and free, the reply, the helper, mm)", out_,
               PER);
    }
    /* A helper's round trip to the translator in which the translator asks
     * mm nothing: the first shared write to a cached page read with
     * write_lock (PG_UNLOCK). */
    static uint64_t ul[PER];
    char *w = mmap(0, len, PROT_WRITE, MAP_SHARED, FD_RW, 0);
    if (w != MAP_FAILED) {
        for (unsigned i = 0; i < PER; i++) {
            (void)word(w, PTR_LOCKED_FROM + 100 + i, 0);
        }
        uint64_t u0 = stats().unlocks;
        for (unsigned i = 0; i < PER; i++) {
            uint64_t t0 = rdtsc_now();
            *wp(w, PTR_LOCKED_FROM + 100 + i, 5) = i;
            ul[i] = rdtsc_now() - t0;
        }
        check(stats().unlocks - u0 == PER, "bench: a PG_UNLOCK for each first write");
        report("a write fault on a cached page, its PG_UNLOCK from the translator", ul, PER);
        (void)msync(w, len, MS_SYNC);
        (void)munmap(w, len);
    }
    report("a fault from the translator right after a flush (notices queued)", q, PER);
    report("the same, the notices drained first", d, PER);
    report("the same, 2 ms apart", sp, PER);
    (void)munmap(a, len);
}

int main(int argc, char **argv)
{
    pthread_t h;
    check(pthread_create(&h, NULL, handler, NULL) == 0, "the exception handler's thread");
    if (argc > 1 && strcmp(argv[1], "bench") == 0) {
        bench_raw();
        bench_queued();
        bench();
    } else {
        checks();
    }
    say(failed ? "pagertest: FAILED\n" : "pagertest: all ok\n");
    return failed;
}
