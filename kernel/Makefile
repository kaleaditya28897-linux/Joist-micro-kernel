# SPDX-License-Identifier: GPL-3.0-only
# Makefile for the Joist kernel (Phase 2, docs/phase2-plan.md). Plain Make (§13).
#
#   make            the host tests (kernel data structures built for the host, §8.1)
#   make check      the host tests under plain, ASan, UBSan, MSan, TSan, and the
#                   freestanding compile of every kernel source
#   make freestanding  compile every kernel source for x86_64-unknown-none-elf
#                   with the §13 flags (objects only: linking needs ld.lld)
#   make kernel     link the kernel image, build/joist.elf (LD, default ld.lld)
#   make iso        a bootable ISO with Limine, build/joist.iso (BIOS and UEFI)
#   make qemu-test  boot it headless in QEMU and check the serial log
#                   (FIRMWARE=bios, the default, or uefi)
#   make boot-test  qemu-test under both
#   make selftest   boot builds that fault on purpose (#UD, #PF, int3)
#   make fuzz-kernel  the system-call fuzzer as root task (SEEDS, CALLS)
#   P53=1 make selftest | fuzz-kernel | p53-test   the same on the P53's own CPU
#                   through KVM (../tools/p53/boot.sh, docs/testbed.md)
#   make tidy       clang-tidy (../.clang-tidy: CERT, bugprone, analyzer) on the kernel
#   make scan       scan-build (the Clang static analyzer) over the kernel build
#   make mutate     injected bugs in test/mutations.txt must fail the host tests
#   make repro-check  two builds, in different places and times, are the same bytes
#   make fuzz-elf   libFuzzer on the ELF validator (FUZZ_TIME seconds, default 60)
#   make fuzz-syscall  libFuzzer on the system-call dispatcher
#   make fuzz-abi   libFuzzer over the whole system-call ABI (Phase 3)
#   make format     clang-format in place
#   make clean
#   LLVM_BIN=DIR make ...  the image and the user programs with the verified
#                   LLVM in DIR (decision 0026, docs/toolchain/record.md)

ifeq ($(origin CC),default)
CC := clang
endif
# The toolchain (decision 0026): LLVM_BIN, if set, is the bin directory of
# the verified LLVM (docs/toolchain/record.md; tools/ddc/check-toolchain.sh
# checks one), and everything that goes into the image is compiled and
# linked with it: KCC and LD. Unset, they are clang and ld.lld from PATH, as
# before. The host builds (the tests, the sanitizers, the fuzzers,
# clang-tidy, scan-build) need the host's C library and runtimes and use CC
# either way. The user programs follow it too (../user/Makefile).
LLVM_BIN ?=
export LLVM_BIN
KCC := $(if $(LLVM_BIN),$(LLVM_BIN)/clang,$(CC))

WARN := -Wall -Wextra -Wpedantic -Werror -Wconversion -Wshadow -Wstrict-prototypes \
        -Wmissing-prototypes -Wvla
INC  := -Iinclude -Imem -Ielf -Isys -Icore

# Kernel sources that also build for the host. Grows as Phase 2 adds them.
KSRC  := mem/frame.c mem/vm.c elf/elf.c sys/usercopy.c sys/syscall.c sys/abi.c
TESTS := $(wildcard test/test_*.c)
# The object layer (Phase 3 step 2: the Phase 1 model, moved here). Its tests,
# fuzzer, mutations and CBMC proofs live in ../model and build against it.
CORE_SRC := $(wildcard core/*.c)
RUNNER := test/harness.c
BUILD := build

# The core's table sizes in the kernel (the host tests and model/ use their
# own): Phase 4's capacities, for fork trees (docs/phase4-plan.md, choice
# 10): 64 address spaces, 128 threads, 2 048 objects, and capability leaves
# to match (4 a space, as the model's defaults have). Compile-time
# constants, not sized from boot memory. Regions (0030; Phase 5 step 3):
# 128, two a space on average (mm's MM_KREGIONS). Badge accounts (Phase 7
# step 7): 1024, for the whole system; a glibc task holds some twenty, and
# each port of another task's with senders is one (the model's default, 64,
# was full at a program's seventh child).
KSIZES := -DJOIST_MAX_OBJECTS=2048u -DJOIST_MAX_CSPACES=64u -DJOIST_MAX_THREADS=128u \
          -DJOIST_MAX_LEAVES=256u -DJOIST_MAX_REGIONS=128u -DJOIST_MAX_BADGE_ACCTS=1024u

# Reproducible builds (decision 0026): the tree's absolute path never goes
# into an object (its debug information names the tree as "joist"), and
# every date the ISO records is the last commit's (without git, a fixed one).
REPRO := '-ffile-prefix-map=$(abspath ..)=joist'
SOURCE_DATE_EPOCH ?= $(shell git log -1 --format=%ct 2>/dev/null || echo 1700000000)
export SOURCE_DATE_EPOCH

# §13's kernel flags.
KFLAGS := --target=x86_64-unknown-none-elf -std=c17 -ffreestanding -nostdlib -fno-builtin \
          -fstack-protector-strong -fno-pic -mcmodel=kernel -mno-red-zone -mgeneral-regs-only \
          -O2 -g $(REPRO) $(WARN) $(KSIZES)

SANITIZERS := asan ubsan msan tsan
SAN_asan  := -fsanitize=address
SAN_ubsan := -fsanitize=undefined -fsanitize-trap=undefined
SAN_msan  := -fsanitize=memory -fsanitize-memory-track-origins
SAN_tsan  := -fsanitize=thread

STAMP := $(BUILD)/sources.list
$(shell mkdir -p $(BUILD); echo '$(KSRC) $(CORE_SRC) $(TESTS)' | cmp -s - $(STAMP) || echo '$(KSRC) $(CORE_SRC) $(TESTS)' > $(STAMP))

.PHONY: all test check freestanding kernel iso qemu-test boot-test p53-test selftest fuzz-kernel tidy scan mutate fuzz-elf fuzz-syscall fuzz-abi format clean $(SANITIZERS)
all: test

define variant
$(BUILD)/$(1)/run-tests: $(KSRC) $(CORE_SRC) $(TESTS) $(RUNNER) $(STAMP) $(wildcard include/joist/*.h mem/*.h elf/*.h sys/*.h core/*.h test/*.h)
	@mkdir -p $$(@D)
	$$(CC) -std=c17 -O1 -g -fno-omit-frame-pointer $$(WARN) $$(INC) -Itest $(2) \
	    $$(KSRC) $$(CORE_SRC) $$(TESTS) $$(RUNNER) -o $$@
endef
$(eval $(call variant,plain,))
$(foreach s,$(SANITIZERS),$(eval $(call variant,$(s),$(SAN_$(s)))))

test: $(BUILD)/plain/run-tests
	./$<

$(SANITIZERS): %: $(BUILD)/%/run-tests
	./$<

freestanding:
	@mkdir -p $(BUILD)/freestanding
	@for f in $(KSRC) $(CORE_SRC); do \
	    $(KCC) $(KFLAGS) $(INC) -c $$f -o $(BUILD)/freestanding/$$(basename $$f .c).o || exit 1; \
	done
	@echo "freestanding: $(words $(KSRC) $(CORE_SRC)) kernel source(s) compile for x86_64-unknown-none-elf"

# ---- the kernel image (Phase 2 step 1) ----
# Everything that goes into the image. KSRC (host-testable) is a subset.
IMG_SRC := arch/x86_64/boot.c arch/x86_64/serial.c arch/x86_64/gdt.c arch/x86_64/idt.c \
           arch/x86_64/paging.c arch/x86_64/apic.c arch/x86_64/run.c \
           lib/kprint.c lib/string.c $(KSRC) $(CORE_SRC)
IMG_ASM := arch/x86_64/isr.S arch/x86_64/syscall.S
IMG_INC := $(INC) -Iarch/x86_64
ifeq ($(origin LD),default)
LD := $(if $(LLVM_BIN),$(LLVM_BIN)/ld.lld,ld.lld)
endif
IMG_OBJ := $(patsubst %.c,$(BUILD)/kernel/%.o,$(IMG_SRC)) $(patsubst %.S,$(BUILD)/kernel/%.o,$(IMG_ASM))
# Extra flags for a test build of the image (selftests), e.g. -DJOIST_SELFTEST=1.
KEXTRA ?=

# The image's compiler and compile flags, stamped like the sources: a change
# of KSIZES, KEXTRA or LLVM_BIN rebuilds every object, so no image mixes
# objects built for two table sizes (2026-10-26: one did, and its
# self-tests tested the old size) or by two toolchains.
FSTAMP := $(BUILD)/kflags.list
$(shell mkdir -p $(BUILD); echo '$(KCC) $(KFLAGS) $(KEXTRA)' | cmp -s - $(FSTAMP) || echo '$(KCC) $(KFLAGS) $(KEXTRA)' > $(FSTAMP))

$(BUILD)/kernel/%.o: %.c $(FSTAMP) $(wildcard include/joist/*.h include/limine/*.h arch/x86_64/*.h mem/*.h elf/*.h core/*.h)
	@mkdir -p $(@D)
	$(KCC) $(KFLAGS) $(KEXTRA) $(IMG_INC) -c $< -o $@

$(BUILD)/kernel/%.o: %.S
	@mkdir -p $(@D)
	$(KCC) --target=x86_64-unknown-none-elf -c $< -o $@

$(BUILD)/joist.elf: $(IMG_OBJ) arch/x86_64/linker.ld
	$(LD) -nostdlib -static -z max-page-size=0x1000 -z noexecstack -T arch/x86_64/linker.ld \
	    $(IMG_OBJ) -o $@

kernel: $(BUILD)/joist.elf

# Limine's files: the distribution package's, or the release binaries installed
# there (joist-dev, docs/testbed.md), or Limine built from source with the
# verified LLVM (tools/ddc/build-limine.sh; decision 0026). The limine tool
# that writes the BIOS stage into the ISO is the one in LIMINE_DIR if it has
# one (its bytes are Limine's too), else the one in PATH.
LIMINE_DIR ?= /usr/share/limine
LIMINE ?= $(if $(wildcard $(LIMINE_DIR)/limine),$(LIMINE_DIR)/limine,limine)
# The root task: Phase 2's user programs (../user). ROOT_TASK picks which.
ROOT_TASK ?= hello
# USER_BUILD and UEXTRA pass through to ../user (a seeded fuzzer build).
USER_BUILD ?= build
UEXTRA ?=
ROOT_ELF := ../user/$(USER_BUILD)/$(ROOT_TASK).elf
.PHONY: $(ROOT_ELF)
$(ROOT_ELF):
	$(MAKE) -s -C ../user BUILD=$(USER_BUILD) UEXTRA="$(UEXTRA)" $(USER_BUILD)/$(ROOT_TASK).elf
# Further boot modules, in order (the root task gets a frame for each):
# MODULES="pong ping" with ROOT_TASK=root is Phase 3 step 4's ping-pong.
MODULES ?=
MODULE_ELFS := $(patsubst %,../user/$(USER_BUILD)/%.elf,$(MODULES))
.PHONY: $(MODULE_ELFS)
$(MODULE_ELFS):
	$(MAKE) -s -C ../user BUILD=$(USER_BUILD) UEXTRA="$(UEXTRA)" $(USER_BUILD)/$(notdir $@)

$(BUILD)/joist.iso: $(BUILD)/joist.elf ../boot/limine.conf $(ROOT_ELF) $(MODULE_ELFS)
	rm -rf $(BUILD)/iso && mkdir -p $(BUILD)/iso/boot/limine $(BUILD)/iso/EFI/BOOT
	cp $(BUILD)/joist.elf $(BUILD)/iso/boot/joist.elf
	cp $(ROOT_ELF) $(BUILD)/iso/boot/hello.elf
	cp ../boot/limine.conf $(LIMINE_DIR)/limine-bios.sys $(LIMINE_DIR)/limine-bios-cd.bin \
	    $(LIMINE_DIR)/limine-uefi-cd.bin $(BUILD)/iso/boot/limine/
	@for m in $(MODULES); do \
	    cp ../user/$(USER_BUILD)/$$m.elf $(BUILD)/iso/boot/$$m.elf && \
	    echo "    module_path: boot():/boot/$$m.elf" >> $(BUILD)/iso/boot/limine/limine.conf || exit 1; \
	done
	cp $(LIMINE_DIR)/BOOTX64.EFI $(BUILD)/iso/EFI/BOOT/
	@# Every file's date in the ISO is SOURCE_DATE_EPOCH, not when it was copied (0026).
	find $(BUILD)/iso -exec touch -h -d @$(SOURCE_DATE_EPOCH) {} +
	xorriso -as mkisofs -R -r -J -b boot/limine/limine-bios-cd.bin -no-emul-boot \
	    -boot-load-size 4 -boot-info-table -hfsplus -apm-block-size 2048 \
	    --efi-boot boot/limine/limine-uefi-cd.bin -efi-boot-part --efi-boot-image \
	    --protective-msdos-label $(BUILD)/iso -o $@ 2>/dev/null
	$(LIMINE) bios-install $@ 2>/dev/null

iso: $(BUILD)/joist.iso

# Headless boot: serial to a file, QEMU's debug-exit device turns the
# kernel's verdict into QEMU's exit status ((code << 1) | 1, so 1 = success).
QEMU ?= qemu-system-x86_64
QEMU_TIMEOUT ?= 30
# FIRMWARE=bios (default) or uefi (QEMU's EDK2 build).
FIRMWARE ?= bios
# OVMF's code image: the first that exists (Void's edk2 package, Debian's ovmf).
UEFI_CODE ?= $(firstword $(wildcard /usr/share/qemu/edk2-x86_64-code.fd \
                                    /usr/share/OVMF/OVMF_CODE_4M.fd) /usr/share/OVMF/OVMF_CODE_4M.fd)
FW_bios :=
FW_uefi := -drive if=pflash,format=raw,readonly=on,file=$(UEFI_CODE)
qemu-test: $(BUILD)/joist.iso
	@rm -f $(BUILD)/serial.log
	@timeout $(QEMU_TIMEOUT) $(QEMU) -M q35 -m 256M $(FW_$(FIRMWARE)) -cdrom $< -display none -no-reboot \
	    -serial file:$(BUILD)/serial.log -device isa-debug-exit,iobase=0xf4,iosize=0x04; \
	    st=$$?; cat $(BUILD)/serial.log; \
	    if [ $$st -eq 1 ] && grep -q "joist: root task exited with code 0" $(BUILD)/serial.log; then \
	        echo "qemu-test: booted ($(FIRMWARE)), the root task ran and exited 0"; \
	    else echo "qemu-test: FAILED ($(FIRMWARE), QEMU status $$st)"; exit 1; fi

# Boot the normal kernel on the Proxmox test VM (VM 112), both firmwares.
p53-test: $(BUILD)/joist.iso
	@for fw in bios uefi; do \
	    ../tools/p53/boot.sh $< $$fw 120 $(BUILD)/p53-$$fw.log; st=$$?; \
	    if [ $$st -eq 1 ] && grep -a -q "root task exited with code 0" $(BUILD)/p53-$$fw.log; then \
	        echo "p53-test: booted ($$fw) on the P53, the root task ran and exited 0"; \
	    else echo "p53-test: FAILED ($$fw, status $$st)"; cat $(BUILD)/p53-$$fw.log; exit 1; fi; \
	done

# Boot under both firmwares.
boot-test: $(BUILD)/joist.iso
	@$(MAKE) -s qemu-test FIRMWARE=bios
	@$(MAKE) -s qemu-test FIRMWARE=uefi

# The system-call fuzzer (step 7) as the root task, once per seed: CALLS
# calls each; the kernel must survive and the task must exit 0.
SEEDS ?= 1 2 3
CALLS ?= 10000000
fuzz-kernel:
	@for seed in $(SEEDS); do \
	    b=$(BUILD)/fuzz-kernel-$$seed; \
	    $(MAKE) -s BUILD=$$b ROOT_TASK=sysfuzz USER_BUILD=build/fuzz-$$seed \
	        UEXTRA="-DSYSFUZZ_SEED=$$seed -DSYSFUZZ_CALLS=$(CALLS)" $$b/joist.iso >/dev/null || exit 1; \
	    if [ -n "$(P53)" ]; then ../tools/p53/boot.sh $$b/joist.iso bios 3600 $$b/serial.log; st=$$?; \
	    else timeout 3600 $(QEMU) -M q35 -m 256M -cdrom $$b/joist.iso -display none -no-reboot \
	        -serial file:$$b/serial.log -device isa-debug-exit,iobase=0xf4,iosize=0x04; st=$$?; fi; \
	    line=$$(tr -d '.' < $$b/serial.log | grep -a -m1 "sysfuzz: done\|FAILED\|EXCEPTION\|PANIC"); \
	    echo "fuzz-kernel seed $$seed: QEMU status $$st: $$line"; \
	    [ $$st -eq 1 ] || exit 1; \
	done

# Test builds that fault on purpose: each must be reported correctly.
selftest:
	@sh test/selftest.sh

# §8.1 static analysis, warnings as errors, with the kernel's own flags.
tidy:
	@for f in $(IMG_SRC); do \
	    clang-tidy --quiet $$f -- $(KFLAGS) $(IMG_INC) || exit 1; \
	done
	@echo "tidy: $(words $(IMG_SRC)) kernel sources clean"

scan:
	@rm -rf $(BUILD)/scan $(BUILD)/scan-kernel
	@scan-build --status-bugs -o $(BUILD)/scan --use-cc=$(CC) $(MAKE) -s BUILD=$(BUILD)/scan-kernel \
	    $(BUILD)/scan-kernel/joist.elf | tail -1

check: test $(SANITIZERS) freestanding tidy scan boot-test selftest repro-check
	@echo "check: host tests pass under plain, $(SANITIZERS); kernel sources compile freestanding; clang-tidy and scan-build clean; the kernel boots under BIOS and UEFI; selftests pass; builds reproducible"

# Two builds of everything, in different places, times and locales, must be
# the same bytes (decision 0026, layer 1).
.PHONY: repro-check
repro-check:
	@sh ../tools/repro-check.sh

mutate:
	@sh test/mutate.sh "$(CC)"

FUZZ_TIME ?= 60
$(BUILD)/fuzz/fuzz-elf: elf/elf.c fuzz/fuzz_elf.c $(wildcard include/joist/*.h elf/*.h test/elf_promises.h)
	@mkdir -p $(@D) $(BUILD)/fuzz-elf-corpus
	$(CC) -std=c17 -O1 -g $(WARN) $(INC) -Itest -fsanitize=fuzzer,address,undefined \
	    -fsanitize-trap=undefined elf/elf.c fuzz/fuzz_elf.c -o $@

$(BUILD)/fuzz/fuzz-syscall: mem/vm.c sys/usercopy.c sys/syscall.c fuzz/fuzz_syscall.c $(wildcard include/joist/*.h mem/*.h sys/*.h test/sys_world.h)
	@mkdir -p $(@D) $(BUILD)/fuzz-syscall-corpus
	$(CC) -std=c17 -O1 -g $(WARN) $(INC) -Itest -fsanitize=fuzzer,address,undefined \
	    -fsanitize-trap=undefined mem/vm.c sys/usercopy.c sys/syscall.c fuzz/fuzz_syscall.c -o $@

$(BUILD)/fuzz/fuzz-abi: $(KSRC) $(CORE_SRC) fuzz/fuzz_abi.c $(wildcard include/joist/*.h mem/*.h sys/*.h core/*.h)
	@mkdir -p $(@D) $(BUILD)/fuzz-abi-corpus
	$(CC) -std=c17 -O1 -g $(WARN) $(INC) -Itest -fsanitize=fuzzer,address,undefined \
	    -fsanitize-trap=undefined $(KSRC) $(CORE_SRC) fuzz/fuzz_abi.c -o $@

# libFuzzer over the whole system-call ABI (Phase 3 step 4).
fuzz-abi: $(BUILD)/fuzz/fuzz-abi
	./$< -max_total_time=$(FUZZ_TIME) -max_len=4096 -artifact_prefix=$(BUILD)/ \
	    -print_final_stats=1 $(BUILD)/fuzz-abi-corpus

fuzz-syscall: $(BUILD)/fuzz/fuzz-syscall
	./$< -max_total_time=$(FUZZ_TIME) -max_len=24 -artifact_prefix=$(BUILD)/ \
	    -print_final_stats=1 $(BUILD)/fuzz-syscall-corpus

fuzz-elf: $(BUILD)/fuzz/fuzz-elf
	./$< -max_total_time=$(FUZZ_TIME) -max_len=8192 -artifact_prefix=$(BUILD)/ \
	    -print_final_stats=1 $(BUILD)/fuzz-elf-corpus fuzz/elf-seeds

format:
	clang-format --style=file:../.clang-format -i $(IMG_SRC) $(TESTS) $(RUNNER) fuzz/*.c \
	    $(wildcard include/joist/*.h arch/x86_64/*.h mem/*.h elf/*.h test/*.h)

clean:
	rm -rf $(BUILD)
