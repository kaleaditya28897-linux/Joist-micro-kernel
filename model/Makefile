# SPDX-License-Identifier: GPL-3.0-only
# Makefile for the Phase 1 host-side semantic model (plan §11 Phase 1, §8.1).
# Plain Make, KISS (§13). The model's code is the kernel's object layer,
# ../kernel/core (moved there in Phase 3, step 2); this directory holds its
# host test runner, fuzzer, CBMC harness and TLA+ model.
#
#   make            build and run the tests (plain build)
#   make asan       ... under AddressSanitizer
#   make ubsan      ... under UndefinedBehaviorSanitizer (traps, no recovery)
#   make msan       ... under MemorySanitizer
#   make tsan       ... under ThreadSanitizer
#   make small      ... with tiny capacities (exhaustion paths), under ASan + UBSan
#   make check      all of the above: the Phase 1 bar is "every test, every sanitizer"
#   make sanity     prove each sanitizer is live: a known-bad program must be caught
#   make mutate     prove the property tests catch each bug in test/mutations.txt
#   make refine     mm's refinement test with REFINE_SEEDS seeds (default 10 000)
#                   under plain, asan and ubsan, and REFINE_SEEDS_SLOW (1 000)
#                   under msan and tsan: every step's full runs (the owner,
#                   2026-12-02; `make check` runs 48, which missed three faults)
#   make fuzz       libFuzzer over the whole model (FUZZ_TIME seconds, default 60)
#   make fuzz-sanity prove the fuzzer finds injected bugs (FUZZ_SANITY list)
#   make tla        TLC on tla/IpcDelete.tla: IPC racing preemptible destruction
#   make tla-mutate prove the TLA+ properties catch each bug in tla/mutate_tla.py
#   make cbmc       CBMC preservation proofs for the capability, task and mapping operations
#   make cbmc-split CBMC proofs of 31-33 (fault routing), split by function and into pieces
#   make format     clang-format the model's sources in place
#   make clean

# CC is a built-in Make variable (origin 'default', value 'cc'); `?=` would
# never fire and the build would silently use cc (GCC on most distros). Guard
# on origin, as mcp-server/Makefile does and decision 0002 requires.
ifeq ($(origin CC),default)
CC := clang
endif

CSTD     := -std=c17
WARN     := -Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow \
            -Wstrict-prototypes -Wmissing-prototypes -Wvla
CORE     := ../kernel/core
# Table sizes for the host tests: two leaves of 64 slots, so leaf 0 (built
# into each space) holds every slot the older tests use, and growing,
# shrinking and absent leaves are exercised too. The kernel's are in core.h.
CNODE    := -DJOIST_CNODE_ROOT=2u -DJOIST_CNODE_LEAF=64u -DJOIST_MAX_LEAVES=8u
# mm's library (servers/mm, decision 0023) is tested against the model too.
MM       := ../servers/mm
CPPFLAGS := -I../kernel/include -I$(CORE) -I$(MM) -I../glibc/sysdeps/joist $(CNODE) -DJN_LEAF=64u -DJN_LEAVES=2u -D_POSIX_C_SOURCE=200809L \
            -DMM_TABLE_GROWS=4u
# The kernel's preemption point (run.c's RUN_PREEMPT_SLOTS: the budget of
# every piece of destruction it does by itself), for the tests that hold
# the core's bounds against it (test_region.c: a region's sweep).
KPREEMPT := $(shell sed -n 's/^\#define RUN_PREEMPT_SLOTS \([0-9][0-9]*\)u$$/\1/p' ../kernel/arch/x86_64/run.c)
ifeq ($(KPREEMPT),)
$(error RUN_PREEMPT_SLOTS not found in ../kernel/arch/x86_64/run.c)
endif
CPPFLAGS += -DKERNEL_PREEMPT_SLOTS=$(KPREEMPT)u
OPT      ?= -O1 -g -fno-omit-frame-pointer

# glibc's port names on Joist (Phase 5 step 7) are tested against the model
# too, at the model's table size; and the pages of its write-window region
# (Phase 5 step 9), against a page-by-page reference (test/test_winmem.c).
JNAMES   := ../glibc/sysdeps/joist
SRC      := $(wildcard $(CORE)/*.c) $(MM)/mmlib.c $(JNAMES)/joist-names.c $(JNAMES)/joist-winmem.c
TESTS    := $(wildcard test/test_*.c)
RUNNER   := test/harness.c
EXEC     := test/exec.c

BUILD    := build
# Make only rebuilds when a prerequisite is newer, and a deleted file never
# is, so a removed test would linger in a stale binary. The stamp holds the
# current source list and is rewritten only when that list changes.
STAMP    := $(BUILD)/sources.list
$(shell mkdir -p $(BUILD); echo '$(SRC) $(TESTS)' | cmp -s - $(STAMP) || echo '$(SRC) $(TESTS)' > $(STAMP))

SANITIZERS := asan ubsan msan tsan small
SAN_asan  := -fsanitize=address
SAN_ubsan := -fsanitize=undefined -fsanitize-trap=undefined
SAN_msan  := -fsanitize=memory -fsanitize-memory-track-origins
SAN_tsan  := -fsanitize=thread
# Tiny capacities, so every table-exhaustion path (objects, threads, no-senders
# accounts, dead-name registrations; the write-window region's runs and pages)
# is hit constantly; with ASan and UBSan.
SAN_small := -DJW_FIRST=4u -DJW_RUNS=5u -DJOIST_MAX_OBJECTS=32u -DJOIST_MAX_THREADS=8u -DJOIST_MAX_BADGE_ACCTS=4u \
             -DJOIST_MAX_DEADNAMES=4u -UJOIST_MAX_LEAVES -DJOIST_MAX_LEAVES=2u -fsanitize=address,undefined -fsanitize-trap=undefined

.PHONY: all test check sanity mutate refine fuzz fuzz-sanity tla tla-mutate cbmc cbmc-split format clean $(SANITIZERS)

all: test

# test/mutate.sh's alone: a mutant's tests are linked with
# tools/mutate/memlimit.c, which says when an allocation is refused under
# the run's memory limit.
MEMLIMIT ?=

# $(1): variant name, $(2): extra flags
define variant
$(BUILD)/$(1)/run-tests: $(SRC) $(TESTS) $(RUNNER) $(EXEC) $(STAMP) $(wildcard ../kernel/include/joist/core.h $(CORE)/*.h test/*.h $(MM)/*.h $(JNAMES)/*.h)
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(2) $$(SRC) $$(TESTS) $$(RUNNER) $$(EXEC) $$(MEMLIMIT) -o $$@ -lpthread
endef

$(eval $(call variant,plain,))
$(foreach s,$(SANITIZERS),$(eval $(call variant,$(s),$(SAN_$(s)))))

test: $(BUILD)/plain/run-tests
	./$<

$(SANITIZERS): %: $(BUILD)/%/run-tests
	./$<

check: test $(SANITIZERS)
	@echo "check: all tests passed under plain, $(SANITIZERS)"

# Each sanitizer must actually catch a seeded bug, so a silently disabled
# sanitizer can never make `make check` pass vacuously.
sanity:
	@sh test/sanitizer-sanity.sh "$(CC)"

# mm's refinement test with many seeds (Phase 6's exit found two faults at
# seeds 267 and 313 of 10 000, and the msync one before it at 241, that 48
# never reached). Each build is its own line; any failure fails the target.
REFINE_SEEDS ?= 10000
REFINE_SEEDS_SLOW ?= 1000
refine: $(BUILD)/plain/run-tests $(BUILD)/asan/run-tests $(BUILD)/ubsan/run-tests $(BUILD)/msan/run-tests $(BUILD)/tsan/run-tests
	@fail=0; for v in plain asan ubsan msan tsan; do \
	    n=$(REFINE_SEEDS); case $$v in msan|tsan) n=$(REFINE_SEEDS_SLOW) ;; esac; \
	    if JOIST_MM_SEEDS=$$n ./$(BUILD)/$$v/run-tests mm_refines_the_abstract_machine > $(BUILD)/refine-$$v.log 2>&1 && \
	        grep -q "^1 tests, 0 failed" $(BUILD)/refine-$$v.log; then echo "refine: $$v ok, $$n seeds"; \
	    else echo "refine: $$v FAILED ($$n seeds; $(BUILD)/refine-$$v.log)"; fail=1; fi; \
	done; exit $$fail

# Each listed bug, injected into a scratch copy, must fail the property tests.
mutate:
	@sh test/mutate.sh "$(CC)"

# The fuzzer drives the same executor as test_props_all.c from fuzz input,
# under ASan and UBSan. A crash leaves its input in build/ as crash-*; replay
# it with ./build/fuzz/fuzz-model build/crash-<hash>.
FUZZ_TIME ?= 60
$(BUILD)/fuzz/fuzz-model: $(SRC) $(EXEC) fuzz/fuzz_model.c $(wildcard ../kernel/include/joist/core.h $(CORE)/*.h test/*.h)
	@mkdir -p $(@D) $(BUILD)/fuzz-corpus
	$(CC) $(CSTD) $(OPT) $(WARN) $(CPPFLAGS) -Itest \
	    -fsanitize=fuzzer,address,undefined -fsanitize-trap=undefined \
	    $(SRC) $(EXEC) fuzz/fuzz_model.c -o $@

# Seed corpus: the property test's first FUZZ_SEEDS sequences, recorded in the
# fuzz input encoding (fuzz/make_seeds.c), FUZZ_SEED_STEPS steps each.
FUZZ_SEEDS      ?= 32
FUZZ_SEED_STEPS ?= 1000
$(BUILD)/fuzz/make-seeds: $(SRC) $(EXEC) fuzz/make_seeds.c $(wildcard ../kernel/include/joist/core.h $(CORE)/*.h test/*.h)
	@mkdir -p $(@D)
	$(CC) $(CSTD) $(OPT) $(WARN) $(CPPFLAGS) -Itest $(SRC) $(EXEC) fuzz/make_seeds.c -o $@

$(BUILD)/fuzz-seeds/stamp: $(BUILD)/fuzz/make-seeds
	@rm -rf $(@D); mkdir -p $(@D)
	./$< $(@D) $(FUZZ_SEEDS) $(FUZZ_SEED_STEPS)
	@touch $@

fuzz: $(BUILD)/fuzz/fuzz-model $(BUILD)/fuzz-seeds/stamp
	@mkdir -p $(BUILD)/fuzz-corpus
	./$< -max_total_time=$(FUZZ_TIME) -max_len=8192 -len_control=0 -artifact_prefix=$(BUILD)/ \
	    -print_final_stats=1 $(BUILD)/fuzz-corpus $(BUILD)/fuzz-seeds

# A few mutations from test/mutations.txt, one per area; each must crash the
# fuzzer started from the seed corpus within FUZZ_SANITY_TIME seconds. Each is
# also tried from an empty corpus for FUZZ_BLIND_TIME seconds, reported only.
FUZZ_SANITY      ?= I1 refcount|I3 refund|I6 reply reusable|I2 bits lost|I5 never dies|task-quota-lost|task-no-cascade
FUZZ_SANITY_TIME ?= 300
FUZZ_BLIND_TIME  ?= 120
fuzz-sanity: $(BUILD)/fuzz-seeds/stamp
	@sh test/fuzz-sanity.sh "$(CC)" $(FUZZ_SANITY_TIME) '$(FUZZ_SANITY)' $(FUZZ_BLIND_TIME)

# Work item 8: the TLA+ model of IPC racing a preemptible task destruction.
# The two safe configurations must pass; the unsafe one (capabilities may be
# passed into a dying space) must fail on SpaceEmptied, the leak it shows.
# TLC is tla2tools.jar's tlc2.TLC; TLC names the command that runs it.
TLC ?= tlc
TLA_META = $(BUILD)/tla
tla:
	@mkdir -p $(TLA_META)
	cd tla && $(TLC) -workers auto -metadir ../$(TLA_META)/safe -config IpcDelete.cfg IpcDelete.tla \
	    > ../$(TLA_META)/safe.log 2>&1 && grep -q "No error has been found" ../$(TLA_META)/safe.log
	cd tla && $(TLC) -workers auto -metadir ../$(TLA_META)/large -config IpcDelete_large.cfg IpcDelete.tla \
	    > ../$(TLA_META)/large.log 2>&1 && grep -q "No error has been found" ../$(TLA_META)/large.log
	cd tla && ! $(TLC) -workers auto -metadir ../$(TLA_META)/unsafe -config IpcDelete_unsafe.cfg IpcDelete.tla \
	    > ../$(TLA_META)/unsafe.log 2>&1; grep -qE "Invariant (SpaceEmptied|TablesEmptied) is violated" ../$(TLA_META)/unsafe.log
	@for c in safe large; do printf "tla: %-5s " $$c; grep "distinct states found" $(TLA_META)/$$c.log | tail -1; done
	@echo "tla: safe and large configurations hold; the unsafe one leaks, as expected"

tla-mutate:
	python3 tla/mutate_tla.py "$(TLC)"

# CBMC (§8.1): for each capability and task operation, from any state the
# invariant check accepts, the operation keeps every invariant (and every
# array access, pointer and shift is checked on the way). Operation numbers
# are those of cbmc/harness_cspace.c (7, 8: grow, shrink; 9, 10: obj_kill,
# cap_copy_batch, 0022); CBMC_JOBS run at once (each needs 3.5 to 6.5 GB, so
# one at a time on the 8 GB build VM, with nothing else on it; all fifteen
# take about 6 hours). Operations 3 (delete) and 6 (task destroy) can cascade; their
# formulas exhaust 15 GB even at smaller sizes, split by slot type, with
# CaDiCaL, or path by path, so they are left to the property tests, the
# fuzzer and the TLA+ model (docs/phase1-plan.md, work item 8). The page
# tables are their smallest (nodes of 2 entries, one top-level entry;
# cbmc/run.sh). Operations 11-16 are the mapping calls (map, map_replace,
# unmap_range, protect, space_donate, map_query; 0020, 0021), from states with page
# tables in simulated memory; the others from states without (a condemned
# frame's sweep, which kill and delete may start, is left to the property
# tests and the mutations: 9/t and 3/t, even split by type, exceed 18 GB,
# 2026-11-03). Operations 17, 18, 20 and 21 are decision 0025's
# fallback context (sc_bind_fallback, sc_unbind, wait, tick), with two
# threads; 19 (recv) exhausts 12 GB however it is split (cbmc/run.sh: 19/s,
# 19/n), so it is left to the unit and property tests, as 3 and 6 are.
# Operations 22-26 are decision 0030's region calls (create, add, map, unmap,
# protect), with the page tables; a region's kill is operation 9's.
# Operations 27-29 are decision 0032's window and copies (thread_window,
# reply_read, reply_write), with the page tables and two threads.
# Operations 30 and 34 are decision 0027's task_set_pager and
# thread_abort, with two threads and no IPC buffers. 31-33 (a fault, and
# reply and reply_saved with any verdict, PASS among them) are written in
# the harness but left out: none fitted joist-dev2's 11 GB (2026-11-20/21;
# every run "Killed" while CBMC built the formula): with 3 threads, with
# 2, with one space, with the threads fixed (JOIST_CBMC_FIXED), split by
# route (31/r1-r3), with one thread, and with the root's space fixed so
# no task can be destroyed. They are left to the unit and property tests
# and the mutations, as 3, 6 and 19 are; a larger machine may run them.
# On the laptop (23 GB, capped at 20) 31 ran out of memory in 209 s and 32
# passed 16 GB in half an hour: a known limit (the owner, 2026-11-21). On
# pve1's joist-cbmc (26 GB) all three were killed at 25.9 GiB (31 after
# 610 s, 32 and 33 after 37 minutes), none with a verdict. They are proved
# instead split by function and into pieces, `make cbmc-split` (below,
# 2026-11-23); the whole ones stay in the harness as they were.
# Operation 35 is cap_read with decision 0033's identity, for every type
# but a frame's since 0035 (two reads, any slots); every operation also checks that an index's generation
# moves only when its object is freed, and always then (Phase 6 step 5).
# Operation 36 is thread_set_tls (0010's amendment of 2026-12-02; Phase 7
# step 2), with two threads: only through CONTROL on a live thread and to
# a user address, and then only that thread's TLS base changes in the
# whole state; on an error nothing does.
# Operations 37 and 38 are thread_suspend and thread_resume (0010's
# amendment of 2026-12-03, Phase 7 step 3 part 2: a suspend that doesn't
# abort), with 34's sizes; 34 asserts too that an abort leaves a stopped
# thread suspended. Every operation's state now has the stopped mark, and
# its invariants (ipc.c).
CBMC_OPS  ?= 0 1 2 4 5 7 8 9 10 11 12 13 14 15 16 17 18 20 21 22 23 24 25 26 27 28 29 30 34 35 36 37 38
CBMC_JOBS ?= 1
cbmc:
	@mkdir -p $(BUILD)/cbmc
	@rm -f $(BUILD)/cbmc/summary.txt
	@printf "%s\n" $(CBMC_OPS) | xargs -P$(CBMC_JOBS) -I{} sh cbmc/run.sh $(BUILD)/cbmc {} \
	    | sort | tee $(BUILD)/cbmc/summary.txt
	@# Each operation by its own line: a run killed (out of memory: it says
	@# nothing) is not verified, whatever else the file holds (2026-10-19, a
	@# count of the file's lines passed one with op0 killed).
	@# A split's line and log are named as cbmc/run.sh names them (9/t is
	@# op9-tables); before 2026-11-02 a split could never count as verified.
	@n=0; for arg in $(CBMC_OPS); do \
	    op=$$(printf '%s' "$$arg" | sed 's#/s$$#-senders#; s#/n$$#-nosenders#; s#/t$$#-tables#; s#/r\([123]\)$$#-route\1#; s#:\(.*\)$$#-type\1#'); \
	    grep -q "^op$$op: .*VERIFICATION SUCCESSFUL" $(BUILD)/cbmc/summary.txt && n=$$((n + 1)) || \
	        echo "cbmc: op$$op not verified ($(BUILD)/cbmc/op$$op.log)"; \
	done; \
	    test $$n -eq $(words $(CBMC_OPS)) && echo "cbmc: all $$n operations verified" || \
	    { echo "cbmc: $$n of $(words $(CBMC_OPS)) verified"; exit 1; }

# The split proofs of 31-33 (Phase 6, 2026-11-23; cbmc/run.sh, OP/f;
# docs/phase6-plan.md step 2): each operation's routing code with the run
# queues' filing and flush replaced by their contracts (cbmc/contracts.h,
# cbmc/stubs.c; both contracts proved against the real functions here, C/
# rqfile and C/flush), task destruction by stand-ins asserting it is never
# reached (the root's space alone), the call under the run queues' hold as
# the kernel makes it, and the formula cut into pieces small enough to
# fit: by verdict (.vN), the caller's route (.cN), the fault's kind (.kN)
# and the invariant group asserted after (.g1-.g7; together, every
# invariant). Every piece also asserts 0027's routes and 0033's generations.
# Each needs up to about 9 GB (31's and the pass's, joist-cbmc's 26 GB;
# the rest fit joist-dev2's 11 GB): CBMC_JOBS by the memory there is.
CBMC_GROUPS := 1 2 3 4 5 6 7
CBMC_SPLIT_OPS ?= C/rqfile C/flush 32/f.c4 \
    $(foreach v,0 1 3,$(foreach g,$(CBMC_GROUPS),32/f.v$(v).g$(g) 33/f.v$(v).g$(g))) \
    $(foreach c,0 1 2 3,$(foreach g,$(CBMC_GROUPS),32/f.v2.c$(c).g$(g))) \
    $(foreach g,$(CBMC_GROUPS),33/f.v2.g$(g)) \
    $(foreach kk,1 7,$(foreach g,$(CBMC_GROUPS),31/f.k$(kk).g$(g)))
# The unheld pieces (the owner, 2026-11-24; run.sh's OP/f.u...): 31-33
# called without the hold, as the host tests call them, so every rq_sync
# outside call_on's and joist_reply's own holds files at once. There the
# filing is rq_file's mid-operation contract (contracts.h, proved by
# C/rqfilem, and C/rqfilem3 at three threads): in group 5 (sched), the one
# check that reads the queues, and in the unsplit 32/f.u.c4; the other
# groups' pieces (.h) let the filing set the queue fields to anything
# (still well linked), which no other group reads. Up to 16 GB a piece
# (31's group 5, alone on joist-cbmc), most under 12. 33/f.u.v2.g5 has
# not fitted in 22 GB in any form tried, so this list can't all verify
# yet (2026-11-24; docs/phase6-plan.md, step 2).
CBMC_UNHELD_SPLITS := 31/f.u.k1 31/f.u.k7 \
    $(foreach v,0 1 3,32/f.u.v$(v)) $(foreach c,0 1 2 3,32/f.u.v2.c$(c)) \
    $(foreach v,0 1 2 3,33/f.u.v$(v))
CBMC_UNHELD_OPS ?= C/rqfilem C/rqfilem3 32/f.u.c4 \
    $(foreach p,$(CBMC_UNHELD_SPLITS),$(p).g5 \
        $(foreach g,1 2 3 4 6 7,$(subst /f.u.,/f.u.h.,$(p)).g$(g)))
cbmc-split: CBMC_SPLIT_OPS += $(CBMC_UNHELD_OPS)
cbmc-split:
	@mkdir -p $(BUILD)/cbmc
	@rm -f $(BUILD)/cbmc/split-summary.txt
	@printf "%s\n" $(CBMC_SPLIT_OPS) | xargs -P$(CBMC_JOBS) -I{} sh cbmc/run.sh $(BUILD)/cbmc {} \
	    | sort | tee $(BUILD)/cbmc/split-summary.txt
	@# Each piece by its own line, named as cbmc/run.sh names it (32/f.v0.g5
	@# is op32-split-v0-g5, C/flush contract-flush).
	@n=0; for arg in $(CBMC_SPLIT_OPS); do \
	    p=$$(printf '%s' "$$arg" | sed 's#^C/#contract-#; t; s#/f#-split#; s#\.#-#g; s#^#op#'); \
	    grep -q "^$$p: .*VERIFICATION SUCCESSFUL" $(BUILD)/cbmc/split-summary.txt && n=$$((n + 1)) || \
	        echo "cbmc: $$p not verified ($(BUILD)/cbmc/$$p.log)"; \
	done; \
	    test $$n -eq $(words $(CBMC_SPLIT_OPS)) && echo "cbmc: all $$n split pieces verified" || \
	    { echo "cbmc: $$n of $(words $(CBMC_SPLIT_OPS)) split pieces verified"; exit 1; }

format:
	clang-format --style=file:../.clang-format -i $(SRC) $(TESTS) $(RUNNER) $(EXEC) \
	    fuzz/*.c cbmc/*.c $(wildcard ../kernel/include/joist/core.h $(CORE)/*.h test/*.h)

clean:
	rm -rf $(BUILD)
