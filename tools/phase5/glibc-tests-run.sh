#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# glibc-tests-run.sh - glibc's own tests on Joist (Phase 5 step 7, the
# design's item 11 d): each test glibc-tests-link.sh linked, booted under
# QEMU with KVM as user/glibcroot's program, with --direct (no fork; the
# driver's own timeout needs signals, so the root's 60 s is the limit)
# unless TESTS/link.txt says it has its own main (no test driver, no
# --direct: the libm tests reject it).
# glibcroot passes its stdout through and prints its exit status.
#
# usage: tools/phase5/glibc-tests-run.sh TESTS CONSOLE OUT [JOBS] [CPUS]
#   TESTS: glibc-tests-link.sh's OUT; CONSOLE: glibc-test.sh's
#   OUT.console.o; OUT: a directory, given OUT/results.txt (a line a
#   test: "SUBDIR/TEST RESULT", RESULT one of PASS, FAIL (its exit code, or
#   "signal N" if a signal ended it),
#   UNSUPPORTED (77), TIMEOUT, NO-STATUS (it ended, or the run did, with no
#   status), and OUT/logs/SUBDIR/TEST.log, each run's serial output.
#   JOBS: runs at once (default 4); CPUS: each machine's (default 1).
#   GT_UEXTRA: more flags for the user programs (-DMM_REPORT_REFUSED);
#   GT_MMFLAGS: mm's sizes in place of the ones below.
#   GT_KSIZES: the kernel's sizes (KSIZES) in place of the ones below.
#   GT_KEXTRA: more flags for the kernel (-DAPIC_CLOCK_STOP_NS=...: its
#   TSC clock stops there, as under KVM in KVM).
#   GT_SPECS: glibc-tests-spec.py's OUT: a test with SPECS/SUBDIR/TEST.args
#   gets those arguments and environment, its .stdin as its stdin, and its
#   .expect compared with its output (FAIL output if they differ).
#   GT_STUBFS: with the stub filesystem under each test (Phase 7 step 4):
#   the directory tools/phase7/stubs.sh built (stubfs.elf, fsroot.o).
#   glibcroot is built with GT_FS and starts stubfs, whose root directory
#   is the test's root and working directory. Each test gets an archive of
#   its own as stubfs's read-only part, standing for the directory glibc's
#   Makefile runs it in (its source subdirectory): from GT_SRC/SUBDIR, the
#   files named for the test ("TEST.*": its source, its inputs) and those
#   its arguments name; /tmp is stubfs's own, writable. An argument naming a file of glibc's build directory
#   (".../build/SUBDIR/x": where the Makefile has a test write) names
#   /tmp/x. GT_SRC: glibc's source tree (needed with GT_STUBFS).
#   Without GT_STUBFS: as before, no filesystem.
#   GT_PROC (with GT_STUBFS; Phase 7 step 5): not empty, the stub process
#   server under each test too (GT_STUBFS's procstub.elf): glibcroot is
#   built with GT_PROC and gives the test a process port, so glibc starts
#   its signal thread and signals work. Without it: no process port, as
#   before.
#   GT_FORK (with GT_PROC; Phase 7 step 6): not empty, the image of
#   kernel/test/selftest.sh's fork runs, so that a test's fork works: the
#   program's pages mm's from its start (execstub builds it: Phase 7 step
#   7), mm's 48 task records and a child's quota of 128, the kernel's
#   threads, leaves and badge accounts as there, mm's pool 32768 pages
#   (GT_MMFLAGS, if set, still wins).
#   With execstub.elf in GT_STUBFS the test is started through execstub
#   from its archive's /bin/program; its stack is then execstub's (8 MiB
#   of anonymous memory), whatever GT_STACK_PAGES says.
# Run from anywhere; it builds the kernel and glibcroot here first.
set -eu
TESTS=$(cd "$1" && pwd)
CONSOLE=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
mkdir -p "$3"
OUT=$(cd "$3" && pwd)
JOBS=${4:-4}
CPUS=${5:-1}
here=$(cd "$(dirname "$0")" && pwd)
K=$(cd "$here/../../kernel" && pwd)
[ -w /dev/kvm ] || { echo "needs /dev/kvm"; exit 1; }

# The kernel, mm and glibcroot with its console, once (mm with 64 regions
# a task, as the selftest's glibc runs); any test stands in for the
# program while the ISO's tree is made.
first=$(find "$TESTS" -mindepth 2 -type f ! -name '*.log' | head -1)
# More memory than the selftest's (glibc's string tests use buffers of
# megabytes), as mm's large benchmark build (docs/phase4-data/step7-exit):
# the root's memory two frames of 80 MiB; mm's pool 64 MiB, of which the
# program's tree may have 32; each task's page tables lent as it needs them,
# mm's default first run and then runs of 16 from 1024 pages (mmlib.h's
# MM_TABLE_GROW: a program with scores of threads has each stack in 2 MiB
# spans of its own; a fixed 96 a task ran out), and 80 pages more for mm's
# own tables over its pool.
# The program's stack 3 MiB (glibcroot's default is 128 KiB): some of
# glibc's tests have megabytes on it (test-memset, tst-widetext).
# The kernel's objects 2 560, not the build's 2 048 (the owner, 2026-12-02):
# Phase 6's mm takes about 210 more (its helpers' reply objects, threads and
# contexts, the watcher), and 14 of glibc's tests then stopped for want of
# objects (the root's frame_split, a region's page, pthread_create) where
# Phase 5's passed or failed on their own (docs/phase6-data/exit-glibc-tests/;
# 2 304 put all 14 back). GT_KSIZES: other sizes.
b=build/glibc-tests
mods="mm glibctest"
fsmake=""
if [ -n "${GT_STUBFS:-}" ]; then
    GT_STUBFS=$(cd "$GT_STUBFS" && pwd)
    GT_SRC=$(cd "${GT_SRC:?GT_STUBFS needs GT_SRC, glibc's source tree}" && pwd)
    [ -f "$GT_STUBFS/stubfs.elf" ] && [ -f "$GT_STUBFS/fsroot.o" ] || { echo "no stubfs.elf or fsroot.o in $GT_STUBFS"; exit 1; }
    # glibcroot's modules with GT_FS, in its order: the arguments and the
    # stdin always there (2 and 3), then stubfs and its archive (4 and 5).
    b=build/glibc-tests-fs
    mods="mm glibctest glibcargs glibcstdin stubfs fsarchive"
    # execstub, where GT_STUBFS has one (Phase 7 step 7, the design's item
    # 8): glibcroot then starts the test through it, from /bin/program of
    # the test's archive (archive, below), and not with its loader.
    byexec=""
    [ -f "$GT_STUBFS/execstub.elf" ] && { byexec=1; mods="$mods execstub"; }
    fsmake="STUBS=$GT_STUBFS"
    GT_UEXTRA="-DGT_FS ${GT_UEXTRA:-}"
    if [ -n "${GT_PROC:-}" ]; then
        [ -f "$GT_STUBFS/procstub.elf" ] || { echo "no procstub.elf in $GT_STUBFS"; exit 1; }
        # procstub after execstub (glibcroot's eighth module).
        [ -n "$byexec" ] || { echo "GT_PROC needs execstub.elf in $GT_STUBFS"; exit 1; }
        b=build/glibc-tests-proc
        mods="$mods procstub"
        GT_UEXTRA="-DGT_PROC $GT_UEXTRA"
        # A fourth task: the sizes of the selftest's signals image (with
        # the ones below the root's task_create is refused, JOIST_E_NOMEM).
        GT_KSIZES=${GT_KSIZES:--DJOIST_MAX_OBJECTS=8192u -DJOIST_MAX_CSPACES=64u -DJOIST_MAX_THREADS=128u -DJOIST_MAX_LEAVES=256u -DJOIST_MAX_REGIONS=128u -DJOIST_MAX_BADGE_ACCTS=1024u -DROOT_BUDGET=16384u}
        if [ -n "${GT_FORK:-}" ]; then
            b=build/glibc-tests-fork
            pool="-DGT_POOL_PAGES=32768u -DGT_MM_TABLES=160u"
            GT_UEXTRA="-DGT_TREE_TASKS=36u -DLD_LOG=8192u $GT_UEXTRA"
            GT_MMFLAGS=${GT_MMFLAGS:--DMM_MAX_TASKS=48u -DMM_TASK_PAGES=16384u -DMM_PAGES=32768u -DMM_CHILD_QUOTA=128u}
            GT_KSIZES=-DJOIST_MAX_OBJECTS=8192u\ -DJOIST_MAX_CSPACES=64u\ -DJOIST_MAX_THREADS=256u\ -DJOIST_MAX_LEAVES=512u\ -DJOIST_MAX_REGIONS=128u\ -DJOIST_MAX_BADGE_ACCTS=1024u\ -DROOT_BUDGET=16384u
            GT_KEXTRA="-DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=40960u ${GT_KEXTRA:-}"
            runpool=""
        fi
    fi
fi
# Afresh: make doesn't see flags change.
rm -rf "$K/$b" "$K/../user/$b"
# shellcheck disable=SC2086
(cd "$K" && make -s BUILD=$b ROOT_TASK=glibcroot MODULES="$mods" $fsmake \
    UEXTRA="${pool:--DGT_POOL_PAGES=16384u -DGT_MM_TABLES=80u -DGT_STACK_PAGES=768u} ${GT_UEXTRA:-}" \
    MMFLAGS="${GT_MMFLAGS:--DMM_MAX_TASKS=4u -DMM_TASK_PAGES=16384u -DMM_PAGES=16384u}" \
    KEXTRA="${runpool--DRUN_POOL_FRAMES=2u -DRUN_POOL_PAGES=20480u} ${GT_KEXTRA:-}" \
    KSIZES="${GT_KSIZES:--DJOIST_MAX_OBJECTS=2560u -DJOIST_MAX_CSPACES=64u -DJOIST_MAX_THREADS=128u -DJOIST_MAX_LEAVES=256u -DJOIST_MAX_REGIONS=128u -DJOIST_MAX_BADGE_ACCTS=1024u}" \
    USER_BUILD=$b GLIBCTEST="$first" GLIBC_CONSOLE="$CONSOLE" $b/joist.iso > "$OUT/build.log" 2>&1) ||
    { echo "build failed: $OUT/build.log"; exit 1; }
LIMINE_DIR=${LIMINE_DIR:-/usr/share/limine}
LIMINE=limine
[ -x "$LIMINE_DIR/limine" ] && LIMINE=$LIMINE_DIR/limine

# With GT_STUBFS: the test's archive (stubfs's read-only part), W/ar.tar.
archive() { # W SUBDIR/TEST ARGSFILE
    d=$(dirname "$2"); t=$(basename "$2")
    rm -rf "$1/ar" && mkdir -p "$1/ar"
    for f in "$GT_SRC/$d/$t".*; do
        [ -f "$f" ] && cp "$f" "$1/ar/"
    done
    # Its arguments' files, where they are that directory's.
    sed -n 's/^a //p' "$3" | while IFS= read -r arg; do
        case $arg in */* | -* | . | .. | "") continue ;; esac
        [ -f "$GT_SRC/$d/$arg" ] && cp "$GT_SRC/$d/$arg" "$1/ar/"
    done
    find "$1/ar" -type f -exec chmod 644 {} +
    # The test itself, which execstub loads (glibcroot's GT_PROGRAM).
    if [ -n "$byexec" ]; then
        mkdir -p "$1/ar/bin" && cp "$1/iso/boot/glibctest.elf" "$1/ar/bin/program" && chmod 755 "$1/ar/bin/program"
    fi
    # (No more than stubfs's table: 128 nodes, /tmp and the root among them.)
    [ "$(find "$1/ar" -type f | wc -l)" -le 100 ] || return 1
    (cd "$1/ar" && find . -mindepth 1 -maxdepth 1 | sed 's#^\./##' | sort > ../ar.list)
    # shellcheck disable=SC2046
    tar --format=ustar --mtime=@0 --owner=0 --group=0 --numeric-owner -C "$1/ar" -cf "$1/ar.tar" \
        $([ -s "$1/ar.list" ] && cat "$1/ar.list" || echo --files-from=/dev/null)
}

one() { # SLOT SUBDIR/TEST: its result line
    w=$OUT/work/$1
    rm -rf "$w" && mkdir -p "$w"
    cp -r "$K/$b/iso" "$w/iso"
    cp "$TESTS/$2" "$w/iso/boot/glibctest.elf"
    a=$w/iso/boot/glibcargs.txt
    # (With GT_STUBFS the ISO lists the modules already, by these names.)
    [ -z "${GT_STUBFS:-}" ] || a=$w/iso/boot/glibcargs.elf
    printf 'a %s\n' "$(basename "$2")" > "$a"
    grep -q "^$2 linked, its own main\$" "$TESTS/link.txt" 2>/dev/null || echo "a --direct" >> "$a"
    spec=${GT_SPECS:+$GT_SPECS/$2}
    [ -n "$spec" ] && [ -f "$spec.args" ] && cat "$spec.args" >> "$a"
    if [ -n "${GT_STUBFS:-}" ]; then
        sed -i "s#^a /[^ ]*/build/$(dirname "$2")/#a /tmp/#" "$a"
        printf 'none\n' > "$w/iso/boot/glibcstdin.elf"
        if [ -n "$spec" ] && [ -f "$spec.stdin" ]; then
            echo "i $(wc -c < "$spec.stdin")" >> "$a"
            cp "$spec.stdin" "$w/iso/boot/glibcstdin.elf"
        fi
        archive "$w" "$2" "$a" || { echo "$2 ARCHIVE-TOO-LARGE"; return; }
        cp "$w/ar.tar" "$w/iso/boot/fsarchive.elf"
    else
        echo "    module_path: boot():/boot/glibcargs.txt" >> "$w/iso/boot/limine/limine.conf"
        if [ -n "$spec" ] && [ -f "$spec.stdin" ]; then
            echo "i $(wc -c < "$spec.stdin")" >> "$a"
            cp "$spec.stdin" "$w/iso/boot/glibcstdin.txt"
            echo "    module_path: boot():/boot/glibcstdin.txt" >> "$w/iso/boot/limine/limine.conf"
        fi
    fi
    [ "$(wc -c < "$a")" -le 4096 ] || { echo "$2 ARGS-TOO-LONG"; return; }
    # As kernel/Makefile's joist.iso.
    xorriso -as mkisofs -R -r -J -b boot/limine/limine-bios-cd.bin -no-emul-boot \
        -boot-load-size 4 -boot-info-table -hfsplus -apm-block-size 2048 \
        --efi-boot boot/limine/limine-uefi-cd.bin -efi-boot-part --efi-boot-image \
        --protective-msdos-label "$w/iso" -o "$w/t.iso" 2>/dev/null
    "$LIMINE" bios-install "$w/t.iso" 2>/dev/null || { echo "$2 NO-ISO"; return; }
    log=$OUT/logs/$2.log
    mkdir -p "$(dirname "$log")"
    timeout 100 qemu-system-x86_64 -M q35 -m 512M -cpu host -enable-kvm -smp "$CPUS" -cdrom "$w/t.iso" \
        -display none -no-reboot -serial file:"$log" -device isa-debug-exit,iobase=0xf4,iosize=0x04 \
        > /dev/null 2>&1 || true
    code=$(sed -n 's/^glibcroot: exit status [0-9]*, code \([0-9]*\).*/\1/p' "$log" | tr -d '\r' | head -1)
    # The wait status itself: a program with a process port (GT_PROC) can
    # end by a signal (Phase 7 step 5), whose "code" is 0.
    status=$(sed -n 's/^glibcroot: exit status \([0-9]*\), code [0-9]*.*/\1/p' "$log" | tr -d '\r' | head -1)
    if [ -n "$code" ] && [ $((${status:-0} & 127)) -ne 0 ]; then
        r="FAIL signal $((status & 127))"
    elif [ -n "$code" ]; then
        case $code in 0) r=PASS ;; 77) r=UNSUPPORTED ;; *) r="FAIL $code" ;; esac
        # Its output (what the console wrote between the root's lines) against
        # what its Makefile's -cmp test expects. (With GT_PROC procstub's
        # line of the program's exit comes between them too: not the test's.)
        if [ "$r" = PASS ] && [ -n "$spec" ] && [ -f "$spec.expect" ]; then
            tr -d '\r' < "$log" | sed -n '/^glibcroot: started$/,/^glibcroot: the program ended$/p' |
                sed '1d;$d' | sed '/^procstub: pid [0-9]* marked its exit, status [0-9]*$/d' > "$log.out"
            cmp -s "$log.out" "$spec.expect" || r="FAIL output"
        fi
    elif grep -a -q 'glibcroot: TIMEOUT' "$log"; then
        r=TIMEOUT
    else
        r=NO-STATUS
    fi
    echo "$2 $r"
    rm -rf "$w"
}

list=$(cd "$TESTS" && find . -mindepth 2 -type f ! -name '*.log' | sed 's#^\./##' | sort)
[ -z "${GT_SPECS:-}" ] || GT_SPECS=$(cd "$GT_SPECS" && pwd)
: > "$OUT/results.txt"
i=0
for t in $list; do
    one $((i % JOBS)) "$t" >> "$OUT/results.txt" &
    i=$((i + 1))
    [ $((i % JOBS)) -eq 0 ] && wait
done
wait
sort -o "$OUT/results.txt" "$OUT/results.txt"
echo "$(wc -l < "$OUT/results.txt") tests: $(awk '{print $2}' "$OUT/results.txt" | sort | uniq -c | tr '\n' ' ')"
