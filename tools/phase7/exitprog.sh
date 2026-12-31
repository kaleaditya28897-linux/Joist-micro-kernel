#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# exitprog.sh - Phase 7 step 9 (docs/phase7-plan.md, the exit criterion and
# step 9's design): the exit program, user/exitprog/exitprog.c, built for
# Joist: a static x86_64-gnu ELF linked with the cross-built glibc, as
# tools/phase5/glibc-test.sh links glibctest. The source is plain POSIX and
# pthreads: nothing of Joist's or the Hurd's is on its include path but
# what glibc's own installed headers include (Mach's and the Hurd's).
#
#   OUT/exitprog.elf        stripped: the stub filesystem's /bin/exitprog
#                           (user/Makefile's EXITPROG), run by the
#                           "exitprog" selftests (kernel/test/selftest.sh)
#   OUT/exitprog.elf.debug  unstripped, for symbols
#
# The same source built natively on Linux, and Linux's transcript, which
# is what the selftests compare with: tools/phase7/exitprog-linux.sh.
#
# usage: tools/phase7/exitprog.sh GLIBCWORK OUT
#   GLIBCWORK  tools/phase5/glibc-cross.sh's work directory (JOIST=1), installed
#   EXITPROG_SRC (environment): the source from there, not user/exitprog
set -eu
[ $# -eq 2 ] || { echo "usage: $0 GLIBCWORK OUT" >&2; exit 2; }
W=$(cd "$1" && pwd)
mkdir -p "$2"
OUT=$(cd "$2" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
SR=$W/sysroot
L=$SR/usr/lib
P=${EXITPROG_SRC:-$repo/user/exitprog}
RES=$(clang -print-resource-dir)
RT=$RES/lib/linux
[ -f "$RT/clang_rt.crtbegin-x86_64.o" ] || RT=$RES/lib/x86_64-unknown-linux-gnu
UNW=$(clang -print-file-name=libunwind.a)
[ -f "$UNW" ] || UNW=$(gcc -print-file-name=libgcc_eh.a 2>/dev/null || true)
[ -f "$UNW" ] || { echo "no unwinder: libunwind.a or libgcc_eh.a"; exit 1; }
[ -f "$L/libc.a" ] || { echo "$0: $L/libc.a missing (glibc-test.sh installs the sysroot)" >&2; exit 1; }
G=$OUT/gen-exitprog
rm -rf "$G"
mkdir -p "$G"
"$W/bin/x86_64-gnu-clang" -O2 -g -std=c11 -Wall -Wextra -Werror -fno-stack-protector \
    -nostdinc -isystem "$RES/include" -isystem "$SR/usr/include" -isystem "$W/headers/include" \
    -c "$P/exitprog.c" -o "$G/exitprog.o"
# (No RELRO, crt0.o: as glibc-test.sh, which says why.)
ld.lld -static -m elf_x86_64 -e _start --image-base=0x400000 -z max-page-size=0x1000 -z norelro \
    -L "$L" -o "$OUT/exitprog.elf.debug" \
    "$L/crt0.o" "$L/crti.o" "$RT/clang_rt.crtbegin-x86_64.o" "$G/exitprog.o" \
    --start-group "$L/libpthread.a" "$L/libc.a" "$L/libhurduser.a" "$L/libmachuser.a" \
    "$UNW" "$RES/lib/linux/libclang_rt.builtins-x86_64.a" --end-group \
    "$RT/clang_rt.crtend-x86_64.o" "$L/crtn.o"
# Phase 7 step 5's check of every glibc program: nothing uses an FPU or
# SSE register after sigreturn has restored them.
sh "$here/sigreturn-check.sh" "$OUT/exitprog.elf.debug"
llvm-objcopy --strip-all "$OUT/exitprog.elf.debug" "$OUT/exitprog.elf"
ls -l "$OUT/exitprog.elf"
