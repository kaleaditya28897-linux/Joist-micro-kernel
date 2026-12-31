#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# exitprog-linux.sh - Phase 7 step 9 (docs/phase7-plan.md, step 9's design,
# point 1: "correctly means: what Linux says"): the exit program,
# user/exitprog/exitprog.c, built natively on Linux with the system's own
# compiler and C library, run, and its transcript held against, or written
# to, the ones kept in the tree, which the "exitprog" selftests compare a
# boot's transcript with (kernel/test/selftest.sh):
#
#   user/exitprog/exitprog.linux.txt      "exitprog"
#   user/exitprog/exitprog-j4.linux.txt   "exitprog -j 4"
#
# usage: tools/phase7/exitprog-linux.sh check [N]   build, run N times
#            (default 1) each way; exit 0 if every run exited 0 with the
#            transcript kept in the tree
#        tools/phase7/exitprog-linux.sh update      build, run, and write
#            the two transcripts (after a change to the program; never to
#            make a run on Joist pass: step 9's design, point 3)
#        tools/phase7/exitprog-linux.sh time [N]    N runs (default 20) of
#            "exitprog -t": each run's time line
# CC (default cc) and CFLAGS (default -O2) as usual. The program runs in a
# new directory under TMPDIR (default /tmp), removed after.
set -eu
what=${1:-check}
n=${2:-}
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
src=$repo/user/exitprog
[ "$(uname -s)" = Linux ] || { echo "$0: this is not Linux" >&2; exit 2; }
d=$(mktemp -d "${TMPDIR:-/tmp}/exitprog-linux.XXXXXX")
trap 'rm -rf "$d"' EXIT
# shellcheck disable=SC2086
${CC:-cc} -std=c11 ${CFLAGS:--O2} -Wall -Wextra -Werror -pthread -o "$d/exitprog" "$src/exitprog.c"
# One run: the transcript in $d/NAME.txt; fails if the program did not
# exit 0, left something behind, or printed a line that begins with none
# of its topics (the selftests take the transcript from a serial log by
# them).
one() { # NAME ARGS...
    name=$1; shift
    mkdir "$d/run"
    st=0
    (cd "$d/run" && "$d/exitprog" "$@" > "$d/$name.txt" 2> "$d/$name.err") || st=$?
    [ "$st" -eq 0 ] || { echo "exitprog $*: exit status $st"; cat "$d/$name.txt" "$d/$name.err"; exit 1; }
    [ ! -s "$d/$name.err" ] || { echo "exitprog $*: wrote to its standard error:"; cat "$d/$name.err"; exit 1; }
    rmdir "$d/run" || { echo "exitprog $*: left files behind"; exit 1; }
    if grep -v -E '^(exitprog|files|fork|exec|signals|threads): ' "$d/$name.txt"; then
        echo "exitprog $*: the lines above begin with none of its topics"; exit 1
    fi
}
case $what in
check)
    for i in $(seq 1 "${n:-1}"); do
        one exitprog
        one exitprog-j4 -j 4
        for t in exitprog exitprog-j4; do
            cmp -s "$d/$t.txt" "$src/$t.linux.txt" ||
                { echo "run $i: $t's transcript is not $src/$t.linux.txt (<):"; diff "$src/$t.linux.txt" "$d/$t.txt" || true; exit 1; }
        done
    done
    echo "exitprog-linux: ${n:-1} run(s) each of exitprog and exitprog -j 4: exit 0, the transcripts as kept ($(wc -l < "$src/exitprog.linux.txt") and $(wc -l < "$src/exitprog-j4.linux.txt") lines)"
    ;;
update)
    one exitprog
    one exitprog-j4 -j 4
    cp "$d/exitprog.txt" "$src/exitprog.linux.txt"
    cp "$d/exitprog-j4.txt" "$src/exitprog-j4.linux.txt"
    echo "exitprog-linux: written: $(wc -l < "$src/exitprog.linux.txt") and $(wc -l < "$src/exitprog-j4.linux.txt") lines"
    ;;
time)
    for i in $(seq 1 "${n:-20}"); do
        one exitprog -t
        tail -1 "$d/exitprog.txt"
    done
    ;;
*) echo "usage: $0 check [N] | update | time [N]" >&2; exit 2 ;;
esac
