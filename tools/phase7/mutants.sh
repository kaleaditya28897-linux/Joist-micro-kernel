#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# mutants.sh - Phase 7 step 4 (docs/phase7-plan.md, step 4's design, item
# 7): the three injected bugs the design names, built as programs for the
# `stubfs` selftest (kernel/test/selftest.sh), which must fail with each:
#
#   read-not-looping        glibc's sysdeps/joist/fd-read.c doing one
#                           io_read a read (a copy of GLIBCWORK, the one
#                           file changed, glibc's make again, glibctest
#                           linked with it)
#   ro-open-for-writing     stubfs letting a file of the read-only part be
#                           opened for writing
#   ro-write-served         stubfs serving a write on the read-only part
#                           (both of fstree.c's checks gone: the open's and
#                           the write's; either alone still refuses)
#   dotdot-out-of-the-root  dir_lookup's ".." going above the root
#
# The two of stubfs are user/stubfs/test/mutations.txt's (which the host
# test catches: make -C user/stubfs/test mutate); fd-read.c has no host
# test, so its mutant is caught here alone.
#
# usage: tools/phase7/mutants.sh GLIBCWORK HURDLIBS BINS OUT
#   GLIBCWORK, HURDLIBS  as tools/phase7/stubs.sh's
#   BINS  the directory with the unmutated glibctest.elf (and its
#         .console.o), stubfs.elf and fsroot.o
#   OUT   OUT/NAME/ gets each mutant's set (glibctest.elf, its .console.o,
#         stubfs.elf, stubfs-extra.elf, fsroot.o): the selftest's GLIBCTEST
#         and STUBFS. OUT/read-not-looping-wg is the copy of GLIBCWORK.
# The working tree is never touched. Then, where QEMU is, from kernel/, for
# each NAME (a build directory of its own, or make keeps the last ELFs):
#   GLIBCTEST=OUT/NAME/glibctest.elf STUBFS=OUT/NAME test/selftest.sh
# or the hand-off's scripts/mutrun.sh, which runs the one selftest.
set -eu
[ $# -eq 4 ] || { echo "usage: $0 GLIBCWORK HURDLIBS BINS OUT" >&2; exit 2; }
W=$(cd "$1" && pwd)
H=$(cd "$2" && pwd)
BINS=$(cd "$3" && pwd)
mkdir -p "$4"
OUT=$(cd "$4" && pwd)
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)

# FILE's text FIND (exactly once) replaced by REPLACE.
swap() {
    python3 - "$1" "$2" "$3" <<'PY'
import sys
p, a, b = sys.argv[1:]
s = open(p).read()
if s.count(a) != 1:
    sys.exit("mutants.sh: %s: the text to change isn't there once (stale)" % p)
open(p, 'w').write(s.replace(a, b))
PY
}

# A stubfs mutant: a copy of user/stubfs, changed, built by stubs.sh.
stubfs_mutant() { # NAME
    name=$1
    rm -rf "$OUT/$name" "$OUT/$name-src"
    mkdir -p "$OUT/$name"
    cp -r "$repo/user/stubfs" "$OUT/$name-src"
    case $name in
    ro-open-for-writing | ro-write-served)
        swap "$OUT/$name-src/fstree.c" '    if (n->ro && (flags & (FS_WRITE | FS_TRUNC))) {' '    if (0) {'
        [ "$name" = ro-open-for-writing ] ||
            swap "$OUT/$name-src/fstree.c" '    if (n->ro) {
        return EACCES; /* the read-only part (the design'"'"'s item 4) */
    }
    if (cnt == 0) {' '    if (cnt == 0) {' ;;
    dotdot-out-of-the-root)
        swap "$OUT/$name-src/fstree.c" '            at = at == FS_ROOT ? FS_ROOT : nodes[at].parent;' \
            '            at = nodes[at].parent;' ;;
    esac
    STUBFS_SRC="$OUT/$name-src" sh "$here/stubs.sh" "$W" "$H" "$OUT/$name" > "$OUT/$name/stubs.log" 2>&1 ||
        { echo "$name: DID NOT BUILD ($OUT/$name/stubs.log)"; return 1; }
    cp "$BINS/glibctest.elf" "$BINS/glibctest.elf.console.o" "$OUT/$name/"
    echo "$name: built in $OUT/$name"
}

# glibc's mutant: GLIBCWORK copied, fd-read.c changed there, glibc made
# again and installed, glibctest linked with it.
read_mutant() {
    name=read-not-looping
    M=$OUT/$name-wg
    rm -rf "$OUT/$name" "$M"
    mkdir -p "$OUT/$name"
    cp -a "$W" "$M"
    # (The copy's own paths: its build was configured in $W.)
    grep -rIl --null -F "$W" "$M/build" "$M/bin" 2>/dev/null | xargs -0 -r sed -i "s|$W|$M|g"
    cp -r "$repo/glibc/sysdeps/joist/." "$M/src/glibc-2.43/sysdeps/joist/"
    swap "$M/src/glibc-2.43/sysdeps/joist/fd-read.c" '  while (done < *nbytes);' '  while (0);'
    (cd "$M/build" && make -k -j"${MUTATE_JOBS:-4}" > "$OUT/$name/make.log" 2>&1) ||
        { echo "$name: glibc DID NOT BUILD ($OUT/$name/make.log)"; return 1; }
    (cd "$M/build" && make -k install DESTDIR="$M/sysroot" > "$OUT/$name/install.log" 2>&1) ||
        { echo "$name: glibc's install failed ($OUT/$name/install.log)"; return 1; }
    sh "$repo/tools/phase5/glibc-test.sh" "$M" "$OUT/$name/glibctest.elf" > "$OUT/$name/glibctest.log" 2>&1 ||
        { echo "$name: glibctest DID NOT BUILD ($OUT/$name/glibctest.log)"; return 1; }
    cp "$BINS/stubfs.elf" "$BINS/stubfs-extra.elf" "$BINS/fsroot.o" "$OUT/$name/"
    echo "$name: built in $OUT/$name"
}

r=0
stubfs_mutant ro-open-for-writing || r=1
stubfs_mutant ro-write-served || r=1
stubfs_mutant dotdot-out-of-the-root || r=1
read_mutant || r=1
exit $r
