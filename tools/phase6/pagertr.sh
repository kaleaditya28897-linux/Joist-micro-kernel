#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# pagertr.sh - libpager's test translator and its client for Joist (Phase 6
# step 8; docs/phase6-plan.md, step 7's design, item 6): user/pagertr's
# pagertr.c, compiled with the cross-built glibc and linked static against
# hurd-libs.sh's libraries (libpager, libtrivfs, libfshelp, libiohelp,
# libports, libihash, libshouldbeinlibc) as tools/phase5/hello.sh links
# trans/hello; and pagertest.c, a static glibc program as glibc's tests
# are. glibcroot (GT_PAGER) starts both; its side of the Hurd's protocols
# is hello.sh's (HELLO.helloroot.o).
#
# usage: tools/phase6/pagertr.sh GLIBCWORK HURDLIBS OUTDIR
#   GLIBCWORK: glibc-cross.sh's (its sysroot installed); HURDLIBS:
#   hurd-libs.sh's OUT; OUTDIR: pagertr.elf and pagertest.elf (stripped:
#   a boot module is at most 2 MiB), each with its .debug beside it.
set -eu
W=$(cd "$1" && pwd)
H=$(cd "$2" && pwd)
mkdir -p "$3"
OUT=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
S=$H/src
SR=$W/sysroot
L=$SR/usr/lib
CC=$W/bin/x86_64-gnu-clang
RES=$(clang -print-resource-dir)
RT=$RES/lib/linux
[ -f "$RT/clang_rt.crtbegin-x86_64.o" ] || RT=$RES/lib/x86_64-unknown-linux-gnu
UNW=$(clang -print-file-name=libunwind.a)
[ -f "$UNW" ] || UNW=$(gcc -print-file-name=libgcc_eh.a 2>/dev/null || true)
CFLAGS="-O2 -g -std=gnu11 -fno-stack-protector -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 \
    -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare"
INC="-nostdinc -I$H/include -I$S -isystem $RES/include -isystem $SR/usr/include \
    -isystem $W/headers/include"
P=$repo/user/pagertr
link() { # NAME OBJ LIBS...
    name=$1; obj=$2; shift 2
    ld.lld -static -m elf_x86_64 -e _start --image-base=0x400000 -z max-page-size=0x1000 \
        -z norelro -L "$L" -o "$OUT/$name.elf.debug" \
        "$L/crt0.o" "$L/crti.o" "$RT/clang_rt.crtbegin-x86_64.o" "$obj" \
        --start-group "$@" \
        "$L/libpthread.a" "$L/libc.a" "$L/libhurduser.a" "$L/libmachuser.a" \
        "$UNW" "$RES/lib/linux/libclang_rt.builtins-x86_64.a" --end-group \
        "$RT/clang_rt.crtend-x86_64.o" "$L/crtn.o"
    llvm-objcopy --strip-all "$OUT/$name.elf.debug" "$OUT/$name.elf"
    ls -l "$OUT/$name.elf"
}
# shellcheck disable=SC2086
"$CC" $CFLAGS $INC -I"$P" -c "$P/pagertr.c" -o "$OUT/pagertr.o"
HL=$H/lib
link pagertr "$OUT/pagertr.o" "$HL/libpager.a" "$HL/libtrivfs.a" "$HL/libfshelp.a" "$HL/libiohelp.a" \
    "$HL/libports.a" "$HL/libihash.a" "$HL/libshouldbeinlibc.a"
# shellcheck disable=SC2086
# (glibc/sysdeps/joist: joist-recover.h, a descriptor's recovery record.)
"$CC" $CFLAGS $INC -I"$P" -I"$repo/servers/mm" -iquote "$repo/glibc/sysdeps/joist" -c "$P/pagertest.c" -o "$OUT/pagertest.o"
link pagertest "$OUT/pagertest.o"
