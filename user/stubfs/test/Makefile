# SPDX-License-Identifier: GPL-3.0-only
# Host tests of stubfs's tree (../fstree.c), Phase 7 step 4: the archive's
# parser, the node table, paths, names, the pool, the read-only part
# (test_fstree.c), built with small tables so that every bound is reached.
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
SMALL    := -DSTUBFS_NODES=24u -DSTUBFS_NAMES=40u -DSTUBFS_POOL_PAGES=16u
CPPFLAGS := -D_GNU_SOURCE $(SMALL)
OPT      ?= -O1 -g -fno-omit-frame-pointer
BUILD    := build
SEEDS    ?= 200
SRC      := ../fstree.c test_fstree.c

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

# tar's own archive, as user/Makefile's fsarchive makes stubfs's (a smaller
# pattern): the parser must take what tar writes.
$(BUILD)/tar.ustar:
	@mkdir -p $(BUILD)
	rm -rf $(BUILD)/tar && mkdir -p $(BUILD)/tar/etc $(BUILD)/tar/data/sub
	printf 'Hello from the archive.\n' > $(BUILD)/tar/hello.txt
	printf 'joist\n' > $(BUILD)/tar/etc/hostname
	printf 'one\ntwo\nthree\n' > $(BUILD)/tar/data/sub/lines.txt
	python3 -c 'import sys; sys.stdout.buffer.write(bytes((i * 2654435761 & 0xffffffff) >> 24 for i in range(30000)))' \
	    > $(BUILD)/tar/data/pattern.bin
	chmod 644 $(BUILD)/tar/hello.txt $(BUILD)/tar/etc/hostname $(BUILD)/tar/data/sub/lines.txt $(BUILD)/tar/data/pattern.bin
	chmod 755 $(BUILD)/tar/etc $(BUILD)/tar/data $(BUILD)/tar/data/sub
	tar --format=ustar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
	    -C $(BUILD)/tar -cf $@ data etc hello.txt

define variant
$(BUILD)/$(1)/test-fstree: $(SRC) ../fstree.h
	@mkdir -p $$(@D)
	$$(CC) $$(CSTD) $$(OPT) $$(WARN) $$(CPPFLAGS) $(SAN_$(1)) $(SRC) $$(MEMLIMIT) -o $$@
$(1): $(BUILD)/$(1)/test-fstree $(BUILD)/tar.ustar
	./$(BUILD)/$(1)/test-fstree $(BUILD)/tar.ustar $$(SEEDS)
endef
$(foreach v,$(VARIANTS),$(eval $(call variant,$(v))))

test: plain
check: $(VARIANTS)

mutate:
	@sh mutate.sh "$(CC)"

clean:
	rm -rf $(BUILD)
