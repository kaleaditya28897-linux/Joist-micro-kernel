#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# libports-test.sh - libports' test server on Joist (Phase 5 step 8): its
# interface through joistmig (server and user stubs), tst-libports.c
# compiled against the cross-built glibc and hurd-libs.sh's libraries,
# linked static as glibc's tests are (glibc-tests-link.sh), and laid out
# for glibc-tests-run.sh: a copy for each seed, its argument the seed.
#
# Phase 7 step 4, part 2 (one name per port): the test's client in a task
# of its own (libports-test/lpt-client.c, lptc.defs), which holds the
# rights the destroyed-port and destroyed-alias checks call on. The root
# (user/glibcroot with GT_FS) starts it where it starts stubfs, and the
# test gets its port as its root directory: so it is built as
# OUT/client/stubfs.elf, beside the root's side of stubreg.defs
# (OUT/client/fsroot.o, as tools/phase7/stubs.sh builds it), and the test
# is run with GT_STUBFS=OUT/client GT_SRC=OUT/src (an empty tree: the
# archive glibc-tests-run.sh makes for each test is empty, and unused):
#
#   GT_SPECS=OUT/specs GT_STUBFS=OUT/client GT_SRC=OUT/src \
#       sh tools/phase5/glibc-tests-run.sh OUT/tests CONSOLE RESULTS [JOBS] [CPUS]
#
# Without the client the test stops at its start, saying so.
#
# usage: tools/phase5/libports-test.sh GLIBCWORK HURDLIBS OUT [SEEDS]
#   GLIBCWORK: glibc-cross.sh's (its sysroot installed); HURDLIBS:
#   hurd-libs.sh's OUT; OUT: a directory, given OUT/tests (TESTS for
#   glibc-tests-run.sh: libports/tst-libports-sN and link.txt),
#   OUT/specs (its GT_SPECS: each copy's seed), OUT/client (its GT_STUBFS)
#   and OUT/src (its GT_SRC); SEEDS: default "1 2 3".
set -eu
W=$(cd "$1" && pwd)
H=$(cd "$2" && pwd)
mkdir -p "$3"
OUT=$(cd "$3" && pwd)
SEEDS=${4:-1 2 3}
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
T=$here/libports-test
SR=$W/sysroot
L=$SR/usr/lib
CC=$W/bin/x86_64-gnu-clang
MIGCOM=$W/mig/libexec/x86_64-gnu-migcom
RES=$(clang -print-resource-dir)
RT=$RES/lib/linux
[ -f "$RT/clang_rt.crtbegin-x86_64.o" ] || RT=$RES/lib/x86_64-unknown-linux-gnu
UNW=$(clang -print-file-name=libunwind.a)
[ -f "$UNW" ] || UNW=$(gcc -print-file-name=libgcc_eh.a 2>/dev/null || true)

G=$OUT/gen
rm -rf "$G" "$OUT/tests" "$OUT/specs" "$OUT/client" "$OUT/src"
mkdir -p "$G" "$OUT/tests/libports" "$OUT/specs/libports" "$OUT/client" "$OUT/src/libports"
cp "$T/lpt_types.h" "$G/"
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -I"$T" \
    -D__x86_64__ -DSERVERPREFIX=S_ "$T/lpt.defs" -o "$G/lpt.defsi"
(cd "$G" && "$MIGCOM" -server lptServer.c -sheader lpt_S.h -user lptUser.c \
    -header lpt_U.h < lpt.defsi)
# The client's interface (the test its user, lpt-client.c its server), and
# stubreg.defs' user stub, by which the client hands the root its port.
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -I"$T" \
    -D__x86_64__ -DSERVERPREFIX=S_ "$T/lptc.defs" -o "$G/lptc.defsi"
(cd "$G" && "$MIGCOM" -server lptcServer.c -sheader lptc_S.h -user lptcUser.c \
    -header lptc_U.h < lptc.defsi)
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
    "$repo/user/glibcroot/stubreg.defs" -o "$G/stubreg.udefsi"
(cd "$G" && "$MIGCOM" -user stubregUser.c -header stubreg_U.h -server /dev/null \
    -sheader /dev/null < stubreg.udefsi)

CFLAGS="-O2 -g -std=gnu11 -fno-stack-protector -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 \
    -Wall -Wno-unused-parameter -Wno-sign-compare"
# The Hurd's headers as hurd-libs.sh built them, ahead of the Debian ones.
# glibc's Joist headers for joist-intr.h (Phase 7 step 3: a thread's
# recorded RPC port).
INC="-nostdinc -I$H/include -I$G -isystem $RES/include -isystem $SR/usr/include \
    -isystem $W/headers/include -iquote $here/../../glibc/sysdeps/joist"
for f in "$T/tst-libports.c" "$G/lptServer.c" "$G/lptUser.c" "$G/lptcUser.c" \
    "$T/lpt-client.c" "$G/lptcServer.c" "$G/stubregUser.c"; do
    # shellcheck disable=SC2086
    "$CC" $CFLAGS $INC -c "$f" -o "$G/$(basename "$f" .c).o"
done
ld.lld -static -m elf_x86_64 -e _start --image-base=0x400000 -z max-page-size=0x1000 \
    -z norelro -L "$L" -o "$G/tst-libports.full" \
    "$L/crt0.o" "$L/crti.o" "$RT/clang_rt.crtbegin-x86_64.o" \
    "$G/tst-libports.o" "$G/lptServer.o" "$G/lptUser.o" "$G/lptcUser.o" \
    "$H/lib/libports.a" "$H/lib/libihash.a" "$H/lib/libshouldbeinlibc.a" \
    --start-group "$L/libpthread.a" "$L/libc.a" "$L/libhurduser.a" "$L/libmachuser.a" \
    "$UNW" "$RES/lib/linux/libclang_rt.builtins-x86_64.a" --end-group \
    "$RT/clang_rt.crtend-x86_64.o" "$L/crtn.o"
llvm-objcopy --strip-all "$G/tst-libports.full" "$G/tst-libports"
# The client: linked as the test is; the root's module "stubfs".
ld.lld -static -m elf_x86_64 -e _start --image-base=0x400000 -z max-page-size=0x1000 \
    -z norelro -L "$L" -o "$G/lpt-client.full" \
    "$L/crt0.o" "$L/crti.o" "$RT/clang_rt.crtbegin-x86_64.o" \
    "$G/lpt-client.o" "$G/lptcServer.o" "$G/lptUser.o" "$G/stubregUser.o" \
    "$H/lib/libports.a" "$H/lib/libihash.a" "$H/lib/libshouldbeinlibc.a" \
    --start-group "$L/libpthread.a" "$L/libc.a" "$L/libhurduser.a" "$L/libmachuser.a" \
    "$UNW" "$RES/lib/linux/libclang_rt.builtins-x86_64.a" --end-group \
    "$RT/clang_rt.crtend-x86_64.o" "$L/crtn.o"
llvm-objcopy --strip-all "$G/lpt-client.full" "$OUT/client/stubfs.elf"
# The root's side (GLIBC_FS): stubreg.defs' server, as tools/phase7/stubs.sh
# builds it, and with it, since Phase 7 step 7, fs.defs' user stubs
# (prefixed root_): glibcroot built with GT_FS has the calls by which it
# starts a program through execstub, though this image has no execstub and
# the root's own loader starts the test.
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
    "$repo/user/glibcroot/stubreg.defs" -o "$G/stubreg.defsi"
(cd "$G" && "$MIGCOM" -server stubregServer.c -sheader stubreg_S.h -user /dev/null \
    -header /dev/null < stubreg.defsi)
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
    "$W/headers/include/hurd/fs.defs" -o "$G/fs.defsi"
(cd "$G" && "$MIGCOM" -prefix root_ -user fsUser.c -header fs_U.h -server /dev/null \
    -sheader /dev/null < fs.defsi)
for c in stubregServer fsUser; do
    "$CC" -O2 -g -std=gnu11 -fno-stack-protector -fno-pic -mgeneral-regs-only -ffreestanding \
        -nostdinc -I"$repo/user/lib" -isystem "$RES/include" -isystem "$SR/usr/include" \
        -isystem "$W/headers/include" -c "$G/$c.c" -o "$G/$c.root.o"
done
ld.lld -r -o "$OUT/client/fsroot.o" "$G/stubregServer.root.o" "$G/fsUser.root.o"
: > "$OUT/tests/link.txt"
for s in $SEEDS; do
    cp "$G/tst-libports" "$OUT/tests/libports/tst-libports-s$s"
    echo "libports/tst-libports-s$s linked, its own main" >> "$OUT/tests/link.txt"
    echo "a $s" > "$OUT/specs/libports/tst-libports-s$s.args"
done
echo "tst-libports: seeds $SEEDS in $OUT/tests; its client in $OUT/client"
