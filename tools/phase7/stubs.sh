#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# stubs.sh - Phase 7 step 4 (docs/phase7-plan.md, choices 2 and 8, step 4's
# design; decision 0034): the stub servers, built as tools/phase6/pagertr.sh
# builds libpager's test translator: static glibc programs on the Hurd's
# libports (stubfs on libpager too), their MIG servers joistmig's from the
# Hurd's own .defs.
#
#   OUT/stubfs.elf        user/stubfs: fs.defs and io.defs on a directory
#                         tree in memory; 23 routines: the design's item 4
#                         and the six the owner added to it
#   OUT/stubfs-extra.elf  the same built with -DSTUBFS_EXTRA: the first
#                         stubfs.c's 8 other routines served too (not in
#                         item 4's list)
#   OUT/procstub.elf      user/procstub: process.defs (step 5's: built here
#                         so that it stays building; no step 4 test uses it)
#   OUT/execstub.elf      user/execstub: exec.defs' exec_exec_paths (step 7)
#   OUT/execstub-slow.elf the same built with -DEXECSTUB_TEST_DELAYS: late
#                         or silent when a request's first argument asks
#                         (the execlimits selftest's exec server)
#   OUT/fsroot.o          glibcroot's side (GLIBC_FS): stubreg.defs' server, by
#                         which a stub hands the root its first port, and
#                         fs.defs' user stubs (its file_exec_paths)
#   OUT/exitprog.elf      user/exitprog, Phase 7's exit program (step 9),
#                         by tools/phase7/exitprog.sh, run here last: the
#                         archive's /bin/exitprog in the "exitprog"
#                         selftests, which find it in this directory
#
# A routine a stub doesn't define is answered MIG_BAD_ID (EOPNOTSUPP to
# glibc; 0034: "a missing piece shows as an error, never as a wrong
# answer"): every S_ routine of the generated servers that the stub's own
# objects leave undefined is given one weak definition that returns it
# (unserved.S, written here from the link's own list, so it can't go stale).
# OUT/NAME.served.txt lists what each serves.
#
# usage: tools/phase7/stubs.sh GLIBCWORK HURDLIBS OUT
#   GLIBCWORK  tools/phase5/glibc-cross.sh's work directory (JOIST=1), installed
#   HURDLIBS   tools/phase5/hurd-libs.sh's output
#   STUBFS_CFLAGS (environment): more flags for stubfs
#   STUBFS_SRC (environment): stubfs's sources from there, not user/stubfs
#   PROCSTUB_CFLAGS (environment): more flags for procstub
#              (-DJOIST_FORK_TIMING: glibc/sysdeps/joist/joist-forktime.h)
#   EXECSTUB_CFLAGS, EXECSTUB_SRC (environment): execstub's the same way
#   PROCSTUB_SRC (environment): procstub's the same way
#              (tools/phase7/mutants.sh: a mutant's copy)
set -eu
[ $# -eq 3 ] || { echo "usage: $0 GLIBCWORK HURDLIBS OUT" >&2; exit 2; }
W=$(cd "$1" && pwd)
H=$(cd "$2" && pwd)
mkdir -p "$3"
OUT=$(cd "$3" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
SR=$W/sysroot
L=$SR/usr/lib
CC=$W/bin/x86_64-gnu-clang
MIGCOM=$W/mig/libexec/x86_64-gnu-migcom
RES=$(clang -print-resource-dir)
RT=$RES/lib/linux
[ -f "$RT/clang_rt.crtbegin-x86_64.o" ] || RT=$RES/lib/x86_64-unknown-linux-gnu
UNW=$(clang -print-file-name=libunwind.a)
[ -f "$UNW" ] || UNW=$(gcc -print-file-name=libgcc_eh.a 2>/dev/null || true)
[ -f "$L/libc.a" ] || { echo "$0: $L/libc.a missing (glibc-test.sh installs the sysroot)" >&2; exit 1; }
CFLAGS="-O2 -g -std=gnu11 -fno-stack-protector -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 \
    -Wall -Wextra -Werror -Wno-unused-parameter -Wno-sign-compare"
HL=$H/lib
D=$W/headers/include/hurd

# One stub: its servers from the Hurd's .defs (with the stub's mig-mutate.h),
# stubreg's user stub, its own sources, the unserved routines, the link.
stub() { # NAME "DEFS..." [OUTNAME "SOURCES..." "FLAGS..." "LIBS..."]
    name=$1
    out=${3:-$1}
    srcs=${4:-$1.c}
    flags=${5:-}
    libs=${6:-}
    P=$repo/user/$name
    [ "$name" = stubfs ] && P=${STUBFS_SRC:-$P}
    [ "$name" = procstub ] && P=${PROCSTUB_SRC:-$P}
    [ "$name" = execstub ] && P=${EXECSTUB_SRC:-$P}
    G=$OUT/gen-$out
    rm -rf "$G"
    mkdir -p "$G"
    INC="-nostdinc -I$H/include -I$G -I$P -isystem $RES/include -isystem $SR/usr/include \
        -isystem $W/headers/include"
    objs=""
    for d in $2; do
        clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -I"$P" \
            -imacros "$P/mig-mutate.h" -D__x86_64__ -DSERVERPREFIX=S_ "$D/$d.defs" -o "$G/$d.defsi"
        (cd "$G" && "$MIGCOM" -server "${d}Server.c" -sheader "${d}_S.h" -user /dev/null \
            -header /dev/null < "$d.defsi")
        # shellcheck disable=SC2086
        "$CC" $CFLAGS $INC -c "$G/${d}Server.c" -o "$G/${d}Server.o"
        objs="$objs $G/${d}Server.o"
    done
    clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
        "$repo/user/glibcroot/stubreg.defs" -o "$G/stubreg.udefsi"
    (cd "$G" && "$MIGCOM" -user stubregUser.c -header stubreg_U.h -server /dev/null \
        -sheader /dev/null < stubreg.udefsi)
    # shellcheck disable=SC2086
    "$CC" $CFLAGS $INC -c "$G/stubregUser.c" -o "$G/stubregUser.o"
    if [ "$name" = stubfs ]; then
        # stubfs's call to execstub (Phase 7 step 7, the design's item 5):
        # exec.defs' user stubs under a prefix of its own, each Call
        # bounded by a waittime of 10 s (STUBFS_EXEC_WAIT_MS: another, for
        # tools/phase7/mutants.sh's mutants of it alone).
        wms=${STUBFS_EXEC_WAIT_MS:-10000}
        clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
            "$D/exec.defs" | sed -e 's/^subsystem exec 30000;/&\nuserprefix stubfs_;\nwaittime '"$wms"';/' \
            > "$G/exec.udefsi"
        grep -q "^waittime $wms;" "$G/exec.udefsi" || { echo "$0: exec.defs' subsystem line not found" >&2; exit 1; }
        (cd "$G" && "$MIGCOM" -user execUser.c -header exec_U.h -server /dev/null \
            -sheader /dev/null < exec.udefsi)
        # shellcheck disable=SC2086
        "$CC" $CFLAGS $INC -c "$G/execUser.c" -o "$G/execUser.o"
        objs="$objs $G/execUser.o"
    fi
    own=""
    for c in $srcs; do
        # shellcheck disable=SC2086
        o=$G/$(basename "${c%.c}").o
        "$CC" $CFLAGS $flags $INC -c "$P/$c" -o "$o"
        own="$own $o"
    done
    # The servers' routines nothing defines: MIG_BAD_ID (-303), each.
    # shellcheck disable=SC2086
    und=$(llvm-nm -u $objs | awk '$1 == "U" && $2 ~ /^S_/ { print $2 }' | sort -u)
    def=$(llvm-nm --defined-only $own | awk '$3 ~ /^S_/ { print $3 }' | sort -u)
    {
        echo "/* Written by tools/phase7/stubs.sh: $out's unserved routines. */"
        echo "	.text"
        echo "	.globl	stub_unserved"
        echo "	.type	stub_unserved,@function"
        echo "stub_unserved:"
        echo "	movl	\$-303, %eax"
        echo "	ret"
        echo "	.size	stub_unserved, .-stub_unserved"
        for s in $und; do
            case " $(echo $def) " in
            *" $s "*) ;;
            *) echo "	.weak	$s"; echo "	.set	$s, stub_unserved" ;;
            esac
        done
        echo '	.section	.note.GNU-stack,"",@progbits'
    } > "$G/unserved.S"
    "$CC" -c "$G/unserved.S" -o "$G/unserved.o"
    echo "$out: serves $(echo "$def" | wc -w) routines, $(grep -c '\.weak' "$G/unserved.S") unserved (MIG_BAD_ID)"
    echo "$def" > "$OUT/$out.served.txt"
    # shellcheck disable=SC2086
    ld.lld -static -m elf_x86_64 -e _start --image-base=0x400000 -z max-page-size=0x1000 \
        -z norelro -L "$L" -o "$OUT/$out.elf.debug" \
        "$L/crt0.o" "$L/crti.o" "$RT/clang_rt.crtbegin-x86_64.o" $own $objs \
        "$G/stubregUser.o" "$G/unserved.o" \
        --start-group $libs "$HL/libports.a" "$HL/libihash.a" "$HL/libshouldbeinlibc.a" \
        "$L/libpthread.a" "$L/libc.a" "$L/libhurduser.a" "$L/libmachuser.a" \
        "$UNW" "$RES/lib/linux/libclang_rt.builtins-x86_64.a" --end-group \
        "$RT/clang_rt.crtend-x86_64.o" "$L/crtn.o"
    llvm-objcopy --strip-all "$OUT/$out.elf.debug" "$OUT/$out.elf"
    ls -l "$OUT/$out.elf"
}

stub stubfs "fs io" stubfs "stubfs.c fstree.c" "${STUBFS_CFLAGS:-}" "$HL/libpager.a"
stub stubfs "fs io" stubfs-extra "stubfs.c fstree.c" "-DSTUBFS_EXTRA ${STUBFS_CFLAGS:-}" "$HL/libpager.a"
# procstub (Phase 7 step 5: its table is proctab.c, which the host tests).
stub procstub "process" procstub "procstub.c proctab.c" "${PROCSTUB_CFLAGS:-}"
# execstub (Phase 7 step 7: its layout is execlay.c, which the host tests,
# with the kernel's ELF validator; the builder's requests are mm's).
stub execstub "exec" execstub "execstub.c execlay.c ../../kernel/elf/elf.c" \
    "-I$repo/kernel/elf -I$repo/kernel/include -I$repo/servers/mm ${EXECSTUB_CFLAGS:-}"
# execstub-slow: the same built with -DEXECSTUB_TEST_DELAYS, for the
# execlimits selftest alone (stubfs's limits for file_exec_paths): it
# serves a request late, or never, when the request's first argument says
# so.
stub execstub "exec" execstub-slow "execstub.c execlay.c ../../kernel/elf/elf.c" \
    "-DEXECSTUB_TEST_DELAYS -I$repo/kernel/elf -I$repo/kernel/include -I$repo/servers/mm ${EXECSTUB_CFLAGS:-}"

# The root's side: stubreg's server, with glibc's types, as console.defs'
# (tools/phase5/glibc-test.sh), freestanding.
G=$OUT/gen-fsroot
rm -rf "$G"
mkdir -p "$G"
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
    "$repo/user/glibcroot/stubreg.defs" -o "$G/stubreg.defsi"
(cd "$G" && "$MIGCOM" -server stubregServer.c -sheader stubreg_S.h -user /dev/null \
    -header /dev/null < stubreg.defsi)
# ... and fs.defs' user stubs (prefixed root_): the root's dir_lookup and
# file_exec_paths, by which it starts the program through execstub (Phase
# 7 step 7, the design's item 8).
clang -E -x c -nostdinc -I"$W/headers/include" -I"$SR/usr/include" -D__x86_64__ \
    "$D/fs.defs" -o "$G/fs.defsi"
(cd "$G" && "$MIGCOM" -prefix root_ -user fsUser.c -header fs_U.h -server /dev/null \
    -sheader /dev/null < fs.defsi)
for c in stubregServer fsUser; do
    "$CC" -O2 -g -std=gnu11 -fno-stack-protector -fno-pic -mgeneral-regs-only -ffreestanding \
        -nostdinc -I"$repo/user/lib" -isystem "$RES/include" -isystem "$SR/usr/include" \
        -isystem "$W/headers/include" -c "$G/$c.c" -o "$G/$c.o"
done
ld.lld -r -o "$OUT/fsroot.o" "$G/stubregServer.o" "$G/fsUser.o"
ls -l "$OUT/fsroot.o"
# Phase 7 step 9: the exit program, which runs on these stubs.
sh "$here/exitprog.sh" "$W" "$OUT"
