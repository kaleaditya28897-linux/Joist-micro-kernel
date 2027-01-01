# SPDX-License-Identifier: GPL-3.0-only
# Host tests of Joist's files for glibc (../sysdeps/joist), Phase 5 step 7:
# the futex queues (test_gsync.c) and the address reservations (test_vm.c);
# Phase 7 step 3: the critical-section count (test_crit.c), and the
# buckets' locks as critical sections (test_gsync.c, crit_host.h); Phase 7
# step 8: the client-recovery skeleton (test_recover.c) and the RPCs'
# classification against the document (rpc-class-check.sh); Phase 7 step
# 9's follow-up: a signal's code between processes (test_sigcode.c).
#
#   make           the tests, plain build
#   make check     ... and under ASan, UBSan, MSan and TSan
#   make mutate    every mutation in mutations.txt must be caught
#   make cbmc      CBMC on the queue operations (cbmc_gsync.c)
#   make clean
ifeq ($(origin CC),default)
CC := clang
endif
SRC_DIR  := ../sysdeps/joist
# mm's protocol (test_vm.c checks glibc's request numbers against it).
MM_DIR   ?= ../../servers/mm
CSTD     := -std=c17
WARN     := -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla
CPPFLAGS := -I$(SRC_DIR) -I. -I$(MM_DIR) -D_GNU_SOURCE
OPT      ?= -O1 -g -fno-omit-frame-pointer
BUILD    := build
SEEDS    ?= 20
THREADS  ?= 8

GSYNC    := $(SRC_DIR)/joist-gsync.c test_gsync.c notif_host.c
CRIT     := test_crit.c
SIGNALS  ?= 200000
VM       := $(SRC_DIR)/joist-vm.c test_vm.c
VM_SMALL := -DJV_MAX=6u -DJV_USER_PAGES=64ull -DJV_LO=8ull -DJV_HI=48ull
RECOVER  := $(SRC_DIR)/joist-recover.c test_recover.c
SIGCODE  := test_sigcode.c
# The document the RPCs' table is checked against.
RPC_DOC  ?= ../../docs/rpc-idempotency.md

# mutate.sh's alone: a mutant's test is linked with tools/mutate/memlimit.c,
# which says when an allocation is refused under the run's memory limit.
MEMLIMIT ?=

VARIANTS := plain asan ubsan msan tsan
SAN_plain :=
SAN_asan  := -fsanitize=address
SAN_ubsan := -fsanitize=undefined -fsanitize-trap=undefined
SAN_msan  := -fsanitize=memory -fsanitize-memory-track-origins
SAN_tsan  := -fsanitize=thread

.PHONY: all test check mutate cbmc clean rpc-class $(VARIANTS)

all: test

define variant
$(BUILD)/$(1)/test-gsync: $(GSYNC) $(SRC_DIR)/joist-gsync.h notif_host.h crit_host.h
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) -include crit_host.h $(SAN_$(1)) $(GSYNC) $$(MEMLIMIT) -o $$@ -lpthread
$(BUILD)/$(1)/test-crit: $(CRIT) $(SRC_DIR)/joist-thread.h $(SRC_DIR)/joist-gsync.h
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(SAN_$(1)) $(CRIT) $$(MEMLIMIT) -o $$@ -lpthread
$(BUILD)/$(1)/test-vm: $(VM) $(SRC_DIR)/joist-vm.h $(SRC_DIR)/joist-sys.h
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(VM_SMALL) $(SAN_$(1)) $(VM) $$(MEMLIMIT) -o $$@
$(BUILD)/$(1)/test-recover: $(RECOVER) $(SRC_DIR)/joist-recover.h $(SRC_DIR)/rpc-class.def
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(SAN_$(1)) $(RECOVER) $$(MEMLIMIT) -o $$@
$(BUILD)/$(1)/test-sigcode: $(SIGCODE) $(SRC_DIR)/joist-sigcode.h
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(SAN_$(1)) $(SIGCODE) $$(MEMLIMIT) -o $$@
$(1): $(BUILD)/$(1)/test-gsync $(BUILD)/$(1)/test-vm $(BUILD)/$(1)/test-crit $(BUILD)/$(1)/test-recover $(BUILD)/$(1)/test-sigcode
	./$(BUILD)/$(1)/test-gsync $$(SEEDS) $$(THREADS)
	./$(BUILD)/$(1)/test-vm
	./$(BUILD)/$(1)/test-crit $$(SIGNALS)
	./$(BUILD)/$(1)/test-recover
	./$(BUILD)/$(1)/test-sigcode
endef
$(foreach v,$(VARIANTS),$(eval $(call variant,$(v))))

# The table's own rules, and its classes against the document's (the
# stubs MIG generates are glibc's build's to compare: sysdeps/joist/Makefile).
rpc-class:
	JOIST_RPC_DOC=$(RPC_DOC) sh $(SRC_DIR)/rpc-class-check.sh $(SRC_DIR)/rpc-class.def

test: plain rpc-class
check: $(VARIANTS) rpc-class

mutate:
	@sh mutate.sh "$(CC)"

cbmc:
	@sh cbmc.sh

clean:
	rm -rf $(BUILD)
