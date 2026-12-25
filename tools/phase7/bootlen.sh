#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# bootlen.sh - how long the `exec` selftest's boot is, in the kernel's timer
# ticks (the count it prints when the root task exits), emulated on 4 CPUs:
# Phase 7 step 7's boot-length check (decision 0023's amendment of
# 2026-12-25). With mm's watcher on a helper's budget (2 ms in every 10) mm
# collected a chain of dead tasks until the budget ran out and then stood
# until the next period, every client waiting: these boots were a quarter
# longer. An emulated boot's ticks follow the host's clock, so two trees are
# compared by boots made one after the other on an idle machine
# (tools/phase7/mm-mutants.sh does it), not against a number written here.
#
# usage, from kernel/ (GLIBCTEST and STUBFS as test/selftest.sh has them):
#   ../tools/phase7/bootlen.sh [N [SELFTEST]]
# N boots (default 5) of SELFTEST (default smp4-exec), built as
# test/selftest.sh builds it; a line a boot, then the median. Exit 1 if a
# boot did not say "exec: all ok" and end with status 1.
n=${1:-5} name=${2:-smp4-exec}
[ -f test/selftest.sh ] || { echo "bootlen.sh: run it from kernel/" >&2; exit 2; }
tmp=build/bootlen-fn.sh
mkdir -p build
# selftest.sh's boot() and run(), the list of runs at its end left out.
sed -n '1,/^run 1 5 /p' test/selftest.sh | sed '$d' > $tmp
fail=0
. ./$tmp
bad=0; all=""
i=1
while [ "$i" -le "$n" ]; do
    out=$(run "$name" 1 "exec: all ok" "root task exited with code 0" 2>&1 | head -1)
    log=build/selftest-exec/serial-$name.log
    ticks=$(tr -d '\r' < $log | grep -a 'timer ticks so far' | tail -1 | sed 's/.*so far: //; s/).*//')
    case $out in
    *": ok"*) echo "boot $i: ok, ${ticks:-?} ticks"; all="$all ${ticks:-0}" ;;
    *) echo "boot $i: FAILED ($out), ${ticks:-no} ticks"; bad=1 ;;
    esac
    i=$((i + 1))
done
# shellcheck disable=SC2086
med=$(printf '%s\n' $all | sort -n | awk '{ a[NR] = $1 } END { if (NR) print a[int((NR + 1) / 2)] }')
echo "median ${med:-none} ticks of $(echo $all | wc -w) boots ($name)"
exit $bad
