# SPDX-License-Identifier: GPL-3.0-only
# Makefile for the user programs: Phase 2's single-task tests
# (docs/phase2-plan.md) and Phase 3's (the root task, ping, pong: step 4;
# schedroot and worker, the scheduler test: step 5; faultroot and faulter,
# the fault test: step 6; cascaderoot, the destruction test: step 7;
# benchroot and ipcbench, the IPC benchmark: step 8; smproot, the
# multiprocessor test: step 9; faultinj and fiworker, the fault-injection
# test: the exit; docs/phase3-plan.md; scaleroot, the lock study's scaling
# test; revokeroot, decision 0022's calls; mm, the memory manager, with
# mmroot and mmclient, its test: Phase 4 step 6; cowstress and cowworker,
# Phase 4's exit test; mmbench, mm's costs measured; glibcroot, which
# starts the first glibc program: Phase 5 step 7; pagerd, the synthetic
# pager, and pageroot, the stress test of mm's file pages: Phase 6 step 6),
# which use lib/joist.h. Plain Make.
#   make        every program, into build/*.elf
# LLVM_BIN: the verified LLVM's bin directory, or unset for clang and
# ld.lld from PATH (decision 0026; ../kernel/Makefile).
LLVM_BIN ?=
ifeq ($(origin CC),default)
CC := $(if $(LLVM_BIN),$(LLVM_BIN)/clang,clang)
endif
ifeq ($(origin LD),default)
LD := $(if $(LLVM_BIN),$(LLVM_BIN)/ld.lld,ld.lld)
endif
UFLAGS := --target=x86_64-unknown-none-elf -std=c17 -ffreestanding -nostdlib -fno-builtin \
          -fno-pic -fno-stack-protector -mgeneral-regs-only -O2 -g \
          -Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow -Wstrict-prototypes \
          -Wmissing-prototypes -Wvla
BUILD := build
# Extra flags, e.g. UEXTRA="-DSYSFUZZ_SEED=7 -DSYSFUZZ_CALLS=10000000".
UEXTRA ?=
UFLAGS += $(UEXTRA)
# Reproducible builds (decision 0026): no absolute path in any object.
UFLAGS += '-ffile-prefix-map=$(abspath ..)=joist'
# The memory manager's table sizes (servers/mm/mmlib.h), for it and for the
# programs that talk to it.
# (A build may set them on the command line: mmbench's large clones.)
MMFLAGS := -DMM_MAX_TASKS=16u -DMM_TASK_PAGES=512u -DMM_PAGES=1024u
UFLAGS += $(MMFLAGS)
MM := ../servers/mm
PROGS := hello badptr ud rowrite spin
# Programs with an assembly part: prog/prog.c plus prog/*.S.
ASMPROGS := sysfuzz sysrethole

.PHONY: all clean
# Phase 3 programs: lib/joist.h, plus the kernel's string functions (a
# freestanding build may call memset and memcpy) and, for the root task, its
# ELF validator.
LIBPROGS := ping pong root worker schedroot faulter faultroot cascaderoot ipcbench benchroot smproot scaleroot growroot fuzzchild \
            fiworker faultinj revokeroot mmroot mmclient mm cowstress cowworker mmbench glibcroot \
            pagerd pageroot

all: $(patsubst %,$(BUILD)/%.elf,$(PROGS) $(ASMPROGS) $(LIBPROGS))

$(BUILD)/string.o: ../kernel/lib/string.c
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -c $< -o $@

$(BUILD)/elf.o: ../kernel/elf/elf.c ../kernel/elf/elf.h
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -I../kernel/include -I../kernel/elf -c $< -o $@

define libprog
$(BUILD)/$(1).o: $(1)/$(1).c lib/joist.h lib/loader.h lib/work.h lib/testroot.h lib/fi.h ../kernel/elf/elf.h \
                 lib/mmhost.h lib/build.h lib/pagerhost.h lib/cow.h $(MM)/mm_proto.h $(MM)/mmlib.h pagertr/pagertr.h
	@mkdir -p $$(@D)
	$$(CC) $$(UFLAGS) -I../kernel/include -I../kernel/elf -I$(MM) -c $$< -o $$@
$(BUILD)/$(1).elf: $(BUILD)/$(1).o $(BUILD)/string.o $(2) user.ld
	$$(LD) -static -nostdlib -z max-page-size=0x1000 -z noexecstack -T user.ld \
	    $(BUILD)/$(1).o $(BUILD)/string.o $(2) -o $$@
endef
$(eval $(call libprog,ping,))
$(eval $(call libprog,pong,))
$(eval $(call libprog,root,$(BUILD)/elf.o))
$(eval $(call libprog,worker,))
$(eval $(call libprog,schedroot,$(BUILD)/elf.o))
$(eval $(call libprog,faulter,))
$(eval $(call libprog,faultroot,$(BUILD)/elf.o))
$(eval $(call libprog,cascaderoot,$(BUILD)/elf.o))
$(eval $(call libprog,ipcbench,))
$(eval $(call libprog,benchroot,$(BUILD)/elf.o))
$(eval $(call libprog,smproot,$(BUILD)/elf.o))
$(eval $(call libprog,scaleroot,$(BUILD)/elf.o))
$(eval $(call libprog,growroot,$(BUILD)/elf.o))
$(eval $(call libprog,fuzzchild,))
$(eval $(call libprog,fiworker,))
$(eval $(call libprog,faultinj,$(BUILD)/elf.o))
$(eval $(call libprog,revokeroot,$(BUILD)/elf.o))
$(eval $(call libprog,mmroot,$(BUILD)/elf.o))
$(eval $(call libprog,mmclient,))
$(eval $(call libprog,cowstress,$(BUILD)/elf.o))
$(eval $(call libprog,cowworker,))
$(eval $(call libprog,mmbench,$(BUILD)/elf.o))
# Phase 6 step 6: the synthetic pager and the stress test of mm's file pages.
$(eval $(call libprog,pagerd,))
$(eval $(call libprog,pageroot,$(BUILD)/elf.o))
# glibcroot's console (glibcroot.c): joistmig's server for console.defs,
# built with glibc's headers by ../tools/phase5/glibc-test.sh beside the
# test program; without it the root answers every message MIG_BAD_ID.
GLIBC_CONSOLE ?= $(if $(GLIBCTEST),$(wildcard $(GLIBCTEST).console.o))
# With GT_HELLO (Phase 5 step 10), the root's side of trans/hello:
# rootfs.defs' server and the fsys and io user stubs, built with glibc's
# headers by ../tools/phase5/hello.sh beside hello's ELF.
GLIBC_HELLO ?= $(if $(GLIBCTEST),$(wildcard $(GLIBCTEST).helloroot.o))
# With GT_FS (Phase 7 step 4), the root's side of the stub servers:
# stubreg.defs' server, built with glibc's headers by
# ../tools/phase7/stubs.sh into STUBS, the directory with the stubs' ELFs.
STUBS ?=
GLIBC_FS ?= $(if $(STUBS),$(wildcard $(STUBS)/fsroot.o))
$(eval $(call libprog,glibcroot,$(BUILD)/elf.o $(GLIBC_CONSOLE) $(GLIBC_HELLO) $(GLIBC_FS)))

# Phase 7 step 4: the stub servers (user/stubfs, user/procstub; decision
# 0034), glibc programs built outside by ../tools/phase7/stubs.sh into the
# directory STUBS names, copied here as modules; and stubfs's archive, its
# read-only files (fsarchive.elf: a ustar archive, not an ELF, named so for
# the ISO's rule), the same bytes at every build: what glibctest's "files"
# mode expects to find (user/glibctest/files.c).
# STUBFS_ELF: which stubfs (stubfs: its 23 routines, item 4's list with
# the six the owner added; stubfs-extra: with the first stubfs's 8 others,
# STUBFS_EXTRA).
STUBFS_ELF ?= stubfs
$(BUILD)/stubfs.elf: $(STUBS)/$(STUBFS_ELF).elf
	@[ -n "$(STUBS)" ] || { echo "STUBS: the directory tools/phase7/stubs.sh built"; exit 1; }
	@mkdir -p $(@D)
	cp $< $@
$(BUILD)/procstub.elf: $(STUBS)/procstub.elf
	@mkdir -p $(@D)
	cp $< $@
# Phase 7 step 7: execstub, through which glibcroot starts the program in
# images that have it (the design's item 8), from the archive's
# /bin/program: GLIBCTEST's ELF again, with its execute bit (what
# glibctest's "exec" mode runs as its second program too).
# EXECSTUB_ELF: which execstub (execstub-slow: built with
# EXECSTUB_TEST_DELAYS, the execlimits selftest's).
EXECSTUB_ELF ?= execstub
$(BUILD)/execstub.elf: $(STUBS)/$(EXECSTUB_ELF).elf
	@mkdir -p $(@D)
	cp $< $@
# Phase 7 step 9: EXITPROG names the exit program's ELF (user/exitprog,
# built outside by ../tools/phase7/exitprog.sh): the archive's
# /bin/exitprog, in the images that name it (the "exitprog" selftests;
# the others' archives are as they were).
EXITPROG ?=
# /big.bin: more than a window carries (JOIST_MIG_WINDOW_MAX, 8 MiB), for
# the read in one call that fd-read.c must loop for. FSARCHIVE names
# another archive to use instead (tools/phase5/glibc-tests-run.sh: a
# test's files).
FSARCHIVE_BIG_BYTES ?= 8400953
FSARCHIVE ?=
ifneq ($(FSARCHIVE),)
$(BUILD)/fsarchive.elf: $(FSARCHIVE)
	@mkdir -p $(@D)
	cp $< $@
else
$(BUILD)/fsarchive.elf: $(GLIBCTEST) $(EXITPROG)
	@mkdir -p $(@D)
	rm -rf $(BUILD)/fsarchive && mkdir -p $(BUILD)/fsarchive/etc $(BUILD)/fsarchive/data/sub $(BUILD)/fsarchive/bin
	[ -z "$(GLIBCTEST)" ] || { cp $(GLIBCTEST) $(BUILD)/fsarchive/bin/program && chmod 755 $(BUILD)/fsarchive/bin/program; }
	[ -z "$(EXITPROG)" ] || { cp $(EXITPROG) $(BUILD)/fsarchive/bin/exitprog && chmod 755 $(BUILD)/fsarchive/bin/exitprog; }
	printf 'Hello from the archive.\n' > $(BUILD)/fsarchive/hello.txt
	printf 'joist\n' > $(BUILD)/fsarchive/etc/hostname
	printf 'one\ntwo\nthree\n' > $(BUILD)/fsarchive/data/sub/lines.txt
	python3 -c 'import sys; n = int(sys.argv[1]); sys.stdout.buffer.write(bytes((i * 2654435761 & 0xffffffff) >> 24 for i in range(n)))' \
	    300000 > $(BUILD)/fsarchive/data/pattern.bin
	python3 -c 'import sys; n = int(sys.argv[1]); sys.stdout.buffer.write(bytes((i * 2654435761 & 0xffffffff) >> 24 for i in range(n)))' \
	    $(FSARCHIVE_BIG_BYTES) > $(BUILD)/fsarchive/big.bin
	chmod 644 $(BUILD)/fsarchive/hello.txt $(BUILD)/fsarchive/etc/hostname $(BUILD)/fsarchive/big.bin \
	    $(BUILD)/fsarchive/data/sub/lines.txt $(BUILD)/fsarchive/data/pattern.bin
	chmod 755 $(BUILD)/fsarchive/etc $(BUILD)/fsarchive/data $(BUILD)/fsarchive/data/sub $(BUILD)/fsarchive/bin
	tar --format=ustar --sort=name --mtime=@0 --owner=0 --group=0 --numeric-owner \
	    -C $(BUILD)/fsarchive -cf $@ big.bin bin data etc hello.txt
endif

# glibctest, the first glibc program (Phase 5 step 7): built outside, with
# the cross-built glibc (../tools/phase5/glibc-test.sh); GLIBCTEST names
# that ELF, and it is copied here as a module.
GLIBCTEST ?=
$(BUILD)/glibctest.elf: $(GLIBCTEST)
	@[ -n "$(GLIBCTEST)" ] || { echo "GLIBCTEST: the ELF tools/phase5/glibc-test.sh built"; exit 1; }
	@mkdir -p $(@D)
	cp $< $@

# Phase 6 step 8: libpager's test translator's client, a second glibc
# program (user/pagertr, built outside by ../tools/phase6/pagertr.sh):
# PAGERTEST names its ELF. The translator itself is GLIBCTEST's module, as
# trans/hello is; glibcroot built with GT_PAGER starts both.
PAGERTEST ?=
$(BUILD)/pagertest.elf: $(PAGERTEST)
	@[ -n "$(PAGERTEST)" ] || { echo "PAGERTEST: the ELF tools/phase6/pagertr.sh built"; exit 1; }
	@mkdir -p $(@D)
	cp $< $@

# The glibc selftests' modules 2 and 3 for glibcroot (kernel/test/
# selftest.sh's glibc runs): the program's arguments and environment, as
# glibcroot reads them, and its stdin, GLIBC_STDIN_BYTES bytes, byte i the
# top byte of i times 2654435761 (glibctest's stdin_byte), which glibctest
# reads at once, through its write window (decision 0032). Named .elf only
# because the kernel's ISO takes a module as user/BUILD/NAME.elf: neither
# is an ELF.
GLIBC_STDIN_BYTES ?= 204800
# glibctest's mode: "joist" its checks, "iobench" the io_read measurement
# (Phase 5 step 10; docs/phase5-data/step10-ioread/), "tlsbench" the cost
# of setting the TLS base and of htl's thread creation (Phase 7 step 2).
GLIBC_MODE ?= joist
# Phase 7 step 9: with GLIBC_MODE=exitprog the program is the exit program,
# started as "/bin/exitprog" with no environment, or with EXITPROG_JOBS=N
# as "/bin/exitprog -j N" (N copies at once); with EXITPROG_TIMED set, as
# "/bin/exitprog -t" (its last line then its time: a measurement, not the
# selftest, whose transcript has no such line).
EXITPROG_JOBS ?=
EXITPROG_TIMED ?=
$(BUILD)/glibcargs.elf:
	@mkdir -p $(@D)
ifeq ($(GLIBC_MODE),exitprog)
	{ printf 'a /bin/exitprog\n'; [ -z "$(EXITPROG_JOBS)" ] || printf 'a -j\na %s\n' $(EXITPROG_JOBS); \
	  [ -z "$(EXITPROG_TIMED)" ] || printf 'a -t\n'; \
	  printf 'i %s\n' $(GLIBC_STDIN_BYTES); } > $@
else
	printf 'a glibctest\na %s\ne JOIST=phase5\ne JOIST_STDIN=%s\ni %s\n' \
	    $(GLIBC_MODE) $(GLIBC_STDIN_BYTES) $(GLIBC_STDIN_BYTES) > $@
endif
$(BUILD)/glibcstdin.elf:
	@mkdir -p $(@D)
	python3 -c 'import sys; n = int(sys.argv[1]); sys.stdout.buffer.write(bytes((i * 2654435761 & 0xffffffff) >> 24 for i in range(n)))' \
	    $(GLIBC_STDIN_BYTES) > $@

# Phase 7 step 9 (the owner's answer 15 to step 8): the programs built
# outside are keyed by where they come from, not by their time alone. A
# copy here was made again only if the file named was newer than it: name a
# second directory whose programs are older, and the image kept the first
# one's and said nothing. programs.key holds the paths, written only when
# they change; every copy, the archive and the root that links their
# objects depend on it.
programs-key = GLIBCTEST=$(abspath $(GLIBCTEST)) GLIBC_CONSOLE=$(abspath $(GLIBC_CONSOLE)) \
	GLIBC_HELLO=$(abspath $(GLIBC_HELLO)) GLIBC_FS=$(abspath $(GLIBC_FS)) STUBS=$(abspath $(STUBS)) \
	STUBFS_ELF=$(STUBFS_ELF) EXECSTUB_ELF=$(EXECSTUB_ELF) EXITPROG=$(abspath $(EXITPROG)) \
	PAGERTEST=$(abspath $(PAGERTEST)) FSARCHIVE=$(abspath $(FSARCHIVE))
.PHONY: programs-key-check
$(BUILD)/programs.key: programs-key-check
	@mkdir -p $(@D)
	@printf '%s\n' '$(programs-key)' | cmp -s - $@ || printf '%s\n' '$(programs-key)' > $@
$(BUILD)/stubfs.elf $(BUILD)/procstub.elf $(BUILD)/execstub.elf $(BUILD)/fsarchive.elf $(BUILD)/glibctest.elf \
    $(BUILD)/pagertest.elf $(BUILD)/glibcroot.elf: $(BUILD)/programs.key

# The memory manager: its loop and its library, from servers/mm.
$(BUILD)/mmlib.o: $(MM)/mmlib.c $(MM)/mmlib.h
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -c $< -o $@
$(BUILD)/mm.o: $(MM)/mm.c $(MM)/mm_proto.h $(MM)/mmlib.h lib/joist.h
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -c $< -o $@
$(BUILD)/mm.elf: $(BUILD)/mm.o $(BUILD)/mmlib.o $(BUILD)/string.o user.ld
	$(LD) -static -nostdlib -z max-page-size=0x1000 -z noexecstack -T user.ld \
	    $(BUILD)/mm.o $(BUILD)/mmlib.o $(BUILD)/string.o -o $@

# One rule per program: a pattern can't use % twice (prog/prog.c).
define prog
$(BUILD)/$(1).o: $(1)/$(1).c sys.h
	@mkdir -p $$(@D)
	$$(CC) $$(UFLAGS) -c $$< -o $$@
endef
$(foreach p,$(PROGS),$(eval $(call prog,$(p))))

$(BUILD)/sysfuzz.elf: sysfuzz/sysfuzz.c sysfuzz/fuzz_call.S sys.h user.ld
	@mkdir -p $(@D)
	$(CC) $(UFLAGS) -c sysfuzz/sysfuzz.c -o $(BUILD)/sysfuzz.o
	$(CC) --target=x86_64-unknown-none-elf -c sysfuzz/fuzz_call.S -o $(BUILD)/fuzz_call.o
	$(LD) -static -nostdlib -z max-page-size=0x1000 -z noexecstack -T user.ld \
	    $(BUILD)/sysfuzz.o $(BUILD)/fuzz_call.o -o $@

$(BUILD)/%.elf: $(BUILD)/%.o user.ld
	$(LD) -static -nostdlib -z max-page-size=0x1000 -z noexecstack -T user.ld $< -o $@

clean:
	rm -rf $(BUILD)

$(BUILD)/sysrethole.elf: sysrethole/sysrethole.S sysrethole/sysrethole.ld
	@mkdir -p $(@D)
	$(CC) --target=x86_64-unknown-none-elf -c sysrethole/sysrethole.S -o $(BUILD)/sysrethole.o
	$(LD) -static -nostdlib -z max-page-size=0x1000 -z noexecstack -T sysrethole/sysrethole.ld \
	    $(BUILD)/sysrethole.o -o $@
