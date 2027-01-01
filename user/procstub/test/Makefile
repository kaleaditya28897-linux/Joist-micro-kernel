# SPDX-License-Identifier: GPL-3.0-only
# Host tests of procstub's table (../proctab.c), Phase 7 step 5: pids,
# parents, groups and sessions, the stop and exit marks, and every check of
# an argument a client sends (test_proctab.c), built with a small table so
# that its bound is reached.
#
#   make           the test, plain build
#   make check     ... and under ASan, UBSan and MSan
#   make mutate    every mutation in mutations.txt must be caught
#   make clean
ifeq ($(origin CC),default)
CC := clang
endif
CSTD     := -std=c17
WARN     := -Wall -Wextra -Werror -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wvla
SMALL    := -DPROCSTUB_PROCS=6u
CPPFLAGS := -D_GNU_SOURCE $(SMALL)
OPT      ?= -O1 -g -fno-omit-frame-pointer
BUILD    := build
SEEDS    ?= 200
SRC      := ../proctab.c test_proctab.c

# mutate.sh's alone: a mutant's test is linked with tools/mutate/memlimit.c,
# which says when an allocation is refused under the run's memory limit.
MEMLIMIT ?=

VARIANTS := plain asan ubsan msan
SAN_plain :=
SAN_asan  := -fsanitize=address
SAN_ubsan := -fsanitize=undefined -fsanitize-trap=undefined
SAN_msan  := -fsanitize=memory -fsanitize-memory-track-origins

.PHONY: all test check mutate clean $(VARIANTS)

all: test

define variant
$(BUILD)/$(1)/test-proctab: $(SRC) ../proctab.h
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(SAN_$(1)) $(SRC) $$(MEMLIMIT) -o $$@
$(1): $(BUILD)/$(1)/test-proctab
	./$(BUILD)/$(1)/test-proctab $$(SEEDS)
endef
$(foreach v,$(VARIANTS),$(eval $(call variant,$(v))))

test: plain
check: $(VARIANTS)

mutate:
	@sh mutate.sh "$(CC)"

clean:
	rm -rf $(BUILD)
