#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# exit-stress.sh - Phase 6's exit run, its stress part (docs/phase6-exit.md;
# the exit criterion: a synthetic pager serving faults correctly under
# stress, concurrent faults, eviction and its death; libpager's test
# translator running), after Phase 4's tools/exit-run.sh:
#   - pageroot (mm, the synthetic pager pagerd, its clients) and pagertr
#     (libpager's test translator and its glibc client), each booted again
#     and again as kernel/test/selftest.sh defines them, under KVM on 1, 2
#     and 4 CPUs, N times each, and N_CHK times on the checking kernel
#     (2 CPUs); every boot must pass the selftest's own checks;
#   - mm's refinement test (file pages since Phase 6 step 5) with M seeds
#     under plain, asan and ubsan, and M_SLOW under msan and tsan.
# Each part writes its own logs in LOGDIR, and a line to LOGDIR/summary.
# It stops at nothing: every part runs, and the status says whether all
# passed.
#
# usage: tools/phase6/exit-stress.sh LOGDIR   (needs /dev/kvm; pagertr
#        needs PAGERTR, HELLO and GLIBCTEST, as selftest.sh's)
# Environment:
#   EXIT_N (default 50), EXIT_N_CHK (20), EXIT_M (10000), EXIT_M_SLOW (1000)
#   CC   the model's compiler (default clang, as model/Makefile's)
set -u
[ $# -eq 1 ] || { echo "usage: $0 LOGDIR" >&2; exit 2; }
mkdir -p "$1" || exit 2
out=$(cd "$1" && pwd)
top=$(cd "$(dirname "$0")/../.." && pwd)
n=${EXIT_N:-50}
nchk=${EXIT_N_CHK:-20}
m=${EXIT_M:-10000}
mslow=${EXIT_M_SLOW:-1000}
cc=${CC:-clang}
sum=$out/summary
fail=0
note() { # a line in the summary, and on the terminal
    echo "$*" | tee -a "$sum"
}
: > "$sum"
note "exit stress: $(date -u '+%Y-%m-%d %H:%M:%S') UTC, $(uname -n), $(git -C "$top" describe --always --dirty 2>/dev/null || echo "no git here")"
note "boots N = $n (checking kernel $nchk), refinement M = $m (msan, tsan $mslow)"

# selftest.sh's own definitions, without its list of runs: its `run NAME 1
# PATTERNS...` builds once and boots, and says "selftest NAME: ok".
defs=$out/selftest-defs.sh
sed -n '1,/^run 1 5 /p' "$top/kernel/test/selftest.sh" | sed '$d' > "$defs"
patterns() { # the PATTERNS selftest.sh gives NAME's run
    case $1 in
    *pageroot) echo '"page: quiet death ok" "page: all ok" "root task exited with code 0"' ;;
    *pagertr) echo '"pagertest: all ok" "glibcroot: all ok" "root task exited with code 0"' ;;
    esac
}
boots() { # NAME TIMES
    name=$1 times=$2 ok=0 t0=$(date +%s)
    for i in $(seq 1 "$times"); do
        if (cd "$top/kernel" && eval "set -- $(patterns "$name")" && . "$defs" && run "$name" 1 "$@" &&
            exit $fail) > "$out/$name-$i.out" 2>&1; then
            ok=$((ok + 1))
            rm -f "$out/$name-$i.out"
        else
            cp "$top/kernel/build"/selftest-*/serial-"$name".log "$out/$name-$i.serial.log" 2>/dev/null
        fi
    done
    secs=$(($(date +%s) - t0))
    if [ "$ok" -eq "$times" ]; then
        note "$name: ok, $ok of $times boots, ${secs} s"
    else
        note "$name: FAILED, $ok of $times boots ok, ${secs} s (failures' output in $out)"
        fail=1
    fi
}
for c in 1 2 4; do boots kvm-smp$c-pageroot "$n"; done
boots chk-kvm-smp2-pageroot "$nchk"
for c in 1 2 4; do boots kvm-smp$c-pagertr "$n"; done
boots chk-kvm-smp2-pagertr "$nchk"

refine() { # VARIANT SEEDS
    log=$out/refine-$1.log
    if ! make -s -C "$top/model" CC="$cc" "build/$1/run-tests" > "$log" 2>&1; then
        note "refinement, $1: BUILD FAILED ($log)"
        fail=1
        return
    fi
    t0=$(date +%s)
    JOIST_MM_SEEDS=$2 "$top/model/build/$1/run-tests" mm_refines_the_abstract_machine >> "$log" 2>&1
    st=$?
    secs=$(($(date +%s) - t0))
    if [ "$st" -eq 0 ] && grep -q "^1 tests, 0 failed" "$log"; then
        note "refinement, $1: ok, $2 seeds, ${secs} s"
    else
        note "refinement, $1: FAILED (status $st, $2 seeds, ${secs} s; $log)"
        fail=1
    fi
}
for v in plain asan ubsan; do refine $v "$m"; done
for v in msan tsan; do refine $v "$mslow"; done

[ $fail -eq 0 ] && note "exit stress: all passed" || note "exit stress: FAILED (see above)"
exit $fail
