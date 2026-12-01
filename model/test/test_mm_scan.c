/* SPDX-License-Identifier: GPL-3.0-only */
/* test_mm_scan.c - the cost of eviction's scan of the tasks' maps (decision
 * 0033; the plan's choice 5, the owner's: a scan, not a reverse map,
 * measured). mm alone, its kernel calls stubbed (they return at once), so
 * what is timed is mm's own work: T tasks each mapping the same P pages of
 * one MAP_SHARED file; one page evicted, from every mapper, by one scan of
 * every task's map (T * P mappings). Reported, not checked against a
 * bound: the numbers go to the hand-off's findings. */
#include "harness.h"
#include "mmlib.h"

#include <string.h>
#include <time.h>

#define SCAN_POOL 1200u
static struct mm sm;
static uint8_t spool[SCAN_POOL][4096];

static int s_ok(void *ctx, uint32_t a, uint64_t b, uint64_t c, uint32_t d, uint64_t e, unsigned f)
{
    (void)ctx, (void)a, (void)b, (void)c, (void)d, (void)e, (void)f;
    return 0;
}
static int s_unmap(void *ctx, uint32_t a, uint64_t b, uint64_t c)
{
    (void)ctx, (void)a, (void)b, (void)c;
    return 0;
}
static int s_protect(void *ctx, uint32_t a, uint64_t b, uint64_t c, unsigned d)
{
    (void)ctx, (void)a, (void)b, (void)c, (void)d;
    return 0;
}
static uint8_t *s_page(void *ctx, uint32_t frame, uint64_t off)
{
    (void)ctx, (void)frame;
    return off < SCAN_POOL ? spool[off] : NULL;
}
static int s_del(void *ctx, uint32_t slot)
{
    (void)ctx, (void)slot;
    return 0;
}

static double now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* A helper's calls answered at once: every page of the file holds its number. */
static void s_drain(void)
{
    struct mm_job j;
    while (mm_helper_take(&sm, 0, &j)) {
        struct mm_jobres r = {0};
        if (j.op == MM_PG_HELLO) {
            r.size = 1024u * 4096u;
            r.pcap = 9999u; /* its private capability (s_del deletes nothing) */
        } else if (j.op == MM_PG_READ) {
            memset(j.buf, (int)(j.page & 0xffu), 4096);
        }
        mm_helper_done(&sm, 0, &r);
    }
}

/* T tasks mapping P pages: the time of one eviction (one page from every
 * mapper), averaged over `reps`, in microseconds; the mappings scanned. */
static double scan_once(unsigned T, unsigned P, uint64_t *scanned)
{
    static const struct mm_kops k = {.map = s_ok, .unmap = s_unmap, .protect = s_protect, .page = s_page,
                                     .del = s_del};
    mm_init(&sm, &k);
    sm.low = 0;
    if (mm_add_frame(&sm, 1, SCAN_POOL) != MM_OK) {
        return -1;
    }
    for (unsigned i = 0; i < T; i++) {
        uint32_t t;
        if (mm_task_add(&sm, 100u + i, &t) != MM_OK || mm_set_limit(&sm, t, 0, SCAN_POOL, MM_MAX_TASKS) != MM_OK) {
            return -1;
        }
        if (mm_map_file(&sm, t, 0x1000, P, 0, MM_SHARED, 0, 7, 0x100000001ull, 1, 1) == MM_PENDING) {
            s_drain();
        }
        for (uint64_t va = 0x1000; va < 0x1000u + P; va++) {
            uint64_t code;
            if (mm_fault_at(&sm, t, va, MM_ACCESS_READ, 2, &code) == MM_FAULT_WAIT) {
                s_drain();
            }
        }
    }
    unsigned reps = 8;
    uint64_t s0 = sm.scan_maps;
    double t0 = now_ns();
    for (unsigned r = 0; r < reps; r++) {
        sm.low = sm.nfree + 1u;
        mm_evict(&sm);
    }
    double us = (now_ns() - t0) / reps / 1000.0;
    *scanned = (sm.scan_maps - s0) / reps;
    return sm.evicted == reps ? us : -1;
}

JT_TEST(mm_file_eviction_scan_cost)
{
    static const unsigned tasks[] = {1, 8, 32, 64};
    static const unsigned pages[] = {16, 128, 512, 1000};
    fprintf(stderr, "  eviction's scan (one page from every mapper; mm alone, the kernel stubbed):\n");
    fprintf(stderr, "    tasks  pages/task  mappings scanned  time (us)\n");
    for (unsigned a = 0; a < 4; a++) {
        for (unsigned b = 0; b < 4; b++) {
            uint64_t n = 0;
            double us = scan_once(tasks[a], pages[b], &n);
            JT_CHECK(us >= 0 && n >= (uint64_t)tasks[a] * (pages[b] - 8u));
            fprintf(stderr, "    %5u  %10u  %16llu  %9.1f\n", tasks[a], pages[b], (unsigned long long)n, us);
        }
    }
    JT_CHECK(mm_check(&sm, NULL, 0) == 0);
}
