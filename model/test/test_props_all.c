/* SPDX-License-Identifier: GPL-3.0-only */
/* test_props_all.c - the whole-model property test (Phase 1 work item 5).
 *
 * Every operation of every area, interleaved, from a seeded RNG, through the
 * executor shared with the fuzzer (exec.c). After every step: every structural
 * invariant (joist_check_invariants), I8 directly, and I9 as a work bound. At
 * the end of each sequence: teardown must leave nothing (I1, I3, I10).
 *
 * The per-area property tests compare against shadow models and so check
 * results; this one has no shadow and checks invariants only, but reaches
 * interleavings the per-area tests can't (IPC across tasks being destroyed,
 * no-senders firing during a cascade, thread objects killed mid-call).
 *
 *   JOIST_PROP_SEEDS=N   number of seeds to run (default 320)
 *   JOIST_PROP_STEPS=N   steps per seed (default 2000)
 *   JOIST_PROP_SEED=S    run only seed S (replay a reported failure) */
#include "exec.h"
#include "harness.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

static uint64_t rng_state;

static uint32_t rng_next(void *ctx, uint32_t n)
{
    (void)ctx;
    rng_state ^= rng_state >> 12;
    rng_state ^= rng_state << 25;
    rng_state ^= rng_state >> 27;
    return (uint32_t)((rng_state * 0x2545F4914F6CDD1DULL) % n);
}

static unsigned long env_ulong(const char *name, unsigned long def)
{
    const char *v = getenv(name);
    return (v != NULL && *v != '\0') ? strtoul(v, NULL, 0) : def;
}

static struct joist_kernel k;
static struct jx_stats st;

static int run_seed(uint64_t seed, unsigned long steps)
{
    char why[256];
    struct jx_source src = {rng_next, NULL};
    rng_state = seed * 0x9E3779B97F4A7C15ULL + 1u;
    jx_begin(&k, &src);
    for (unsigned long step = 0; step < steps; step++) {
        if (!jx_step(&k, &src, &st, why, sizeof why)) {
            fprintf(stderr, "  seed %" PRIu64 " step %lu: %s\n", seed, step, why);
            return 0;
        }
    }
    if (!jx_teardown(&k, &st, why, sizeof why)) {
        fprintf(stderr, "  seed %" PRIu64 " teardown: %s\n", seed, why);
        return 0;
    }
    st.sequences++;
    return 1;
}

JT_TEST(props_all_invariants_hold)
{
    unsigned long steps = env_ulong("JOIST_PROP_STEPS", 2000);
    const char *one = getenv("JOIST_PROP_SEED");
    memset(&st, 0, sizeof st);

    if (one != NULL && *one != '\0') {
        JT_CHECK(run_seed(strtoull(one, NULL, 0), steps));
    } else {
        /* (200 until 2026-12-19: cspace_grow for another task (0036) made the
         * sequences others, and 200 ended two stopped threads' waits with
         * E_GONE where the floor below wants three; 320 ends four, and 9 in
         * the small build.) */
        unsigned long seeds = env_ulong("JOIST_PROP_SEEDS", 320);
        for (unsigned long s = 1; s <= seeds; s++) {
            if (!run_seed(s, steps)) {
                JT_CHECK(0 && "property failed; replay with JOIST_PROP_SEED");
                break;
            }
        }
    }
    for (unsigned op = 0; op < JX_OPS; op++) {
        fprintf(stderr, "  coverage %-13s", jx_op_name[op]);
        for (unsigned e = 0; e < JX_RESULTS; e++) {
            if (st.result[op][e] != 0) {
                fprintf(stderr, " %s=%lu", joist_err_name((joist_err)e), st.result[op][e]);
            }
        }
        fprintf(stderr, "  [max work %" PRIu64 " of %" PRIu64 "]\n", st.max_work[op],
                jx_op_cascades(op) ? JX_WORK_CASCADE : JX_WORK_SIMPLE);
    }
    fprintf(stderr, "  coverage wake-ups     ");
    for (unsigned e = 0; e < JX_RESULTS; e++) {
        if (st.wakeups[e] != 0) {
            fprintf(stderr, " %s=%lu", joist_err_name((joist_err)e), st.wakeups[e]);
        }
    }
    fprintf(stderr,
            "\n  %lu sequences, %lu steps, every teardown clean; %lu tasks in cycles reaped "
            "by the root\n",
            st.sequences, st.steps, st.cycles);
    fprintf(stderr, "  coverage transfer      %lu capabilities arrived, %lu skipped\n",
            st.caps_moved, st.caps_skipped);
    fprintf(stderr, "  coverage donation      %lu steps with a context lent, %lu with a chain\n",
            st.lent, st.chains);
    fprintf(stderr, "  coverage faults        %lu to a handler, %lu with none (task or thread ended)\n",
            st.faults_taken, st.faults_fatal);
    fprintf(stderr, "  coverage pager         %lu faults to a pager, %lu passed on, %lu passes that "
                    "ended the task, %lu PASS from an exception handler\n",
            st.faults_paged, st.passes, st.passes_fatal, st.pass_refused);
    fprintf(stderr, "  coverage identities    %lu identities read, %lu pairs of one object, %lu at an "
                    "index reused; by type",
            st.idents, st.ident_pairs, st.ident_reused);
    for (unsigned ty = 1; ty <= JOIST_OBJ_REGION; ty++) {
        fprintf(stderr, " %lu", st.ident_type[ty]);
    }
    fprintf(stderr, "\n");
    fprintf(stderr, "  coverage tls           %lu bases set on a running thread, %lu on a blocked one, "
                    "%lu on a suspended one\n",
            st.tls_set[0], st.tls_set[1], st.tls_set[2]);
    fprintf(stderr, "  coverage control       (running/ready, suspended, blocked, stopped)");
    for (unsigned o = 0; o < 3; o++) {
        fprintf(stderr, " %s %lu/%lu/%lu/%lu;", o == 0 ? "suspend" : o == 1 ? "resume" : "abort",
                st.control[o][0], st.control[o][1], st.control[o][2], st.control[o][3]);
    }
    fprintf(stderr, "\n  coverage stopped ends  ");
    for (unsigned e = 0; e < JX_RESULTS; e++) {
        if (st.stop_ends[e] != 0) {
            fprintf(stderr, " %s=%lu", joist_err_name((joist_err)e), st.stop_ends[e]);
        }
    }
    fprintf(stderr, "\n");
    fprintf(stderr, "  coverage memory        %lu steps with a mapping standing, %lu with page tables, "
                    "%lu with a frame dying while mapped\n",
            st.mapped, st.tables, st.frames_dying);
    fprintf(stderr, "  coverage preemption    %lu steps with a destruction half done, %lu with two or more\n",
            st.dying, st.dying_deep);
    if (one == NULL || *one == '\0') {
        /* The full run must actually move capabilities and skip some. */
        JT_CHECK(st.caps_moved > 100 && st.caps_skipped > 100);
        JT_CHECK(st.lent > 100 && st.chains > 10);
        JT_CHECK(st.faults_taken > 100 && st.faults_fatal > 100);
        JT_CHECK(st.faults_paged > 50 && st.passes > 10 && st.passes_fatal > 2 &&
                 st.pass_refused > 10); /* 0027's routes */
        JT_CHECK(st.mapped > 1000 && st.tables > 1000 && st.frames_dying > 100);
        /* 0010, amended 2026-12-03: suspends of blocked and stopped threads,
         * resumes and aborts of stopped ones, and stopped threads' waits
         * ended each way (answered or received, timed out, the object gone,
         * the peer gone, aborted). */
        /* (Floors that hold with room in all six builds: the small one,
         * with its tiny tables, had 113/36 suspends of blocked/stopped
         * threads, 13 resumes and 10 aborts of stopped ones, and stopped
         * ends OK 17, E_TIMEOUT 27, E_GONE 6, E_PEER 3, E_ABORTED 10.) */
        JT_CHECK(st.control[0][2] > 80 && st.control[0][3] > 20 && st.control[1][3] > 6 &&
                 st.control[2][3] > 5 && st.control[0][0] > 30 && st.control[1][1] > 30);
        JT_CHECK(st.stop_ends[JOIST_OK] > 8 && st.stop_ends[JOIST_E_TIMEOUT] > 8 &&
                 st.stop_ends[JOIST_E_GONE] > 2 && st.stop_ends[JOIST_E_PEER] > 0 &&
                 st.stop_ends[JOIST_E_ABORTED] > 5);
        JT_CHECK(st.result[JX_MAP][0] > 200 && st.result[JX_UNMAP][0] > 200 &&
                 st.result[JX_PROTECT][0] > 200 && st.result[JX_DONATE][0] > 50 &&
                 st.result[JX_MAP_QUERY][0] > 200);
        JT_CHECK(st.result[JX_REGION][0] > 500); /* regions made and used (0030) */
        JT_CHECK(st.dying > 1000 && st.dying_deep > 10);
        JT_CHECK(st.idents > 1000 && st.ident_pairs > 200 && st.ident_reused > 30); /* 0033, 0035 */
        /* 0010's amendment: sets on threads in each state, and refusals of
         * the capability and of the base. */
        JT_CHECK(st.tls_set[0] > 60 && st.tls_set[1] > 60 && st.tls_set[2] > 15);
        JT_CHECK(st.result[JX_SET_TLS][JOIST_E_RANGE] > 200 && st.result[JX_SET_TLS][JOIST_E_RIGHTS] > 20 &&
                 st.result[JX_SET_TLS][JOIST_E_TYPE] > 100 && st.result[JX_SET_TLS][JOIST_E_GONE] > 5);
    }
}
