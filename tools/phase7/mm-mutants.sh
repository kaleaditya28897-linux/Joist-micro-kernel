#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# mm-mutants.sh - Phase 7 step 7 (decision 0023's amendment of 2026-12-25:
# mm collects when a task dies): the three injected bugs the amendment
# names, each in a copy of the repository's sources with one text of
# servers/mm changed, and the check that must catch each, run here:
#
#   mm-gone-not-bound       servers/mm/mm.c: mm doesn't bind its endpoint's
#                           no-senders (the kernel then queues nothing and
#                           signals nothing: a task gone is never
#                           collected). The `mmroot-gone` selftest must
#                           fail (the root's wait reaches its limit).
#   mm-gone-not-brought     servers/mm/mm.c: the watcher doesn't bring the
#                           notification's bit 63 to the main thread (no
#                           MM_REQ_DEATHS message for a task gone, so
#                           nothing collects until some other message).
#                           `mmroot-gone` must fail the same way.
#   mm-watcher-helpers-budget  servers/mm/mm_proto.h: the watcher's context
#                           with a helper's budget, 2 ms in every 10, not
#                           its whole period. Nothing fails: boots are
#                           longer. The boot-length check (bootlen.sh: the
#                           `exec` selftest emulated on 4 CPUs) must show
#                           it: BOOTS boots of the mutant and of an
#                           unmutated copy, turn about, and the mutant's
#                           median at least SLOWER percent over the
#                           other's (measured 2026-12-25: 20 to 25).
#
# and one that is no bug of mm's but the kernel refusing the binding, to
# show what mm then does (servers/mm/mm.c's head: it does not run without
# it):
#
#   mm-gone-bind-refused    servers/mm/mm.c: bind_nosenders fails at
#                           MM_REQ_INIT. INIT must fail (MM_E_KERNEL), mm
#                           never be ready: `mmroot-gone` stops at "mm's
#                           INIT failed" and never says "started"; and mm
#                           itself must say on the console why it refused
#                           (Phase 7 step 8: "mm: MM_REQ_INIT refused
#                           (N): ..."; the root sees only the number).
#
# Phase 7 step 9 (the exit program's find, the mend's mutant):
#
#   mm-new-program-no-run   servers/mm/mmlib.c: a new program's task
#                           (MM_REQ_TASK_NEW: exec's) starts with its
#                           first run of page tables alone, as before the
#                           mend. glibc's start in the new program then
#                           finds no table for a region it maps itself:
#                           first seen as the exit program's copies dying
#                           before main (the break's first extent); with
#                           the names entered before the first RPC (the
#                           same step) it is the IPC buffers' region that
#                           can't be made, and a new program that forks
#                           and waits at once loses the wait's reply. In
#                           the `exec` selftest on 2 CPUs under KVM the
#                           line "a new program ... forks and waits at
#                           once" must not say ok, where the unmutated
#                           copy's does. GLIBCTEST and STUBFS as the
#                           selftest has them.
#
# Phase 7 step 9's second follow-up (a fork refused for want of one long
# run of mm's pool):
#
#   mm-clone-no-shorter-runs  servers/mm/mmlib.c: a clone asks for each
#                           extent of a region capability in one run, as
#                           before the mend. The `mmroot` selftest's
#                           region client forks with the pool cut up so
#                           that no run holds its 80-page extent
#                           (mmclient.c's region_cut): the fork is
#                           refused, and "mm: region ok" must not come.
#                           Needs QEMU alone; MM_MUTANTS_CPUS as for
#                           `mmroot-gone`.
#
# usage: tools/phase7/mm-mutants.sh OUT [NAME...]
#   OUT   OUT/NAME/ gets each mutant's copy of the sources, OUT/unmutated/
#         the copy the third is compared with. The working tree is never
#         touched, and no selftest runs in it.
#   The first two need QEMU; the third and step 9's QEMU and GLIBCTEST
#   and STUBFS, as kernel/test/selftest.sh has them (without them each is
#   made and says that it was not run). BOOTS (default 5), SLOWER (default 10).
#   MM_MUTANTS_CPUS: the machine of `mmroot-gone` (default none: emulated,
#   1 CPU; "kvm-smp2-" and the like as selftest.sh names them).
# Each line says "caught" or "SURVIVED"; exit 1 if any survived, did not
# build or could not be run.
set -u
[ $# -ge 1 ] || { echo "usage: $0 OUT [NAME...]" >&2; exit 2; }
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
mkdir -p "$1"
OUT=$(cd "$1" && pwd)
shift
ONLY=" $* "
wanted() { [ "$ONLY" = "  " ] || case $ONLY in *" $1 "*) true ;; *) false ;; esac; }
r=0

# FILE's text FIND (exactly once) replaced by REPLACE.
swap() {
    python3 - "$1" "$2" "$3" <<'PY'
import sys
p, a, b = sys.argv[1:]
s = open(p).read()
if s.count(a) != 1:
    sys.exit("mm-mutants.sh: %s: the text to change isn't there once (stale)" % p)
open(p, 'w').write(s.replace(a, b))
PY
}

# A copy of the sources a kernel image with mm is built from, no build
# output: OUT/NAME.
copy() {
    rm -rf "$OUT/$1"
    mkdir -p "$OUT/$1"
    (cd "$repo" && tar -cf - --exclude=build --exclude='*.o' kernel user servers boot glibc/sysdeps/joist third_party 2>/dev/null) |
        (cd "$OUT/$1" && tar -xf -)
}

# The mmroot-gone selftest in OUT/NAME must fail.
gone_mutant() { # NAME FILE FIND REPLACE
    copy "$1"
    swap "$OUT/$1/$2" "$3" "$4" || { echo "$1: NOT MADE"; return 1; }
    t=${MM_MUTANTS_CPUS:-}mmroot-gone
    (cd "$OUT/$1/kernel" && sed -n '1,/^run 1 5 /p' test/selftest.sh | sed '$d' > build-fn.sh &&
        fail=0 && . ./build-fn.sh &&
        run "$t" 1 "mm: started, passive ok" "mm: a pending task goes with its maker at once ok" "mm: all ok" \
            "root task exited with code 0") > "$OUT/$1/selftest.out" 2>&1
    first=$(head -1 "$OUT/$1/selftest.out")
    case $first in
    *"BUILD FAILED"*) echo "$1: DID NOT BUILD ($OUT/$1/selftest.out)"; return 1 ;;
    *": FAILED"*) echo "caught   $1: $first; $(grep -a -m1 'mm: FAILED' "$OUT/$1/selftest.out" | tr -d '\r')" ;;
    *) echo "SURVIVED $1: $first"; return 1 ;;
    esac
}

! wanted mm-gone-not-bound || gone_mutant mm-gone-not-bound servers/mm/mm.c \
    '    uint64_t be = j_bind_nosenders(MM_S_EP, MM_S_NTMP);' '    uint64_t be = J_OK;' || r=1
! wanted mm-gone-not-brought || gone_mutant mm-gone-not-brought servers/mm/mm.c \
    '        if (j_wait(MM_S_DEADN, J_FOREVER, &bits) != J_OK || bits == 0) {' \
    '        if (j_wait(MM_S_DEADN, J_FOREVER, &bits) != J_OK || (bits &= ~MM_GONE_BIT) == 0) {' || r=1

# The binding refused: mm's INIT fails and mm is never ready.
refused() {
    name=mm-gone-bind-refused
    copy $name
    swap "$OUT/$name/servers/mm/mm.c" '    uint64_t be = j_bind_nosenders(MM_S_EP, MM_S_NTMP);' \
        '    uint64_t be = J_E_STATE;' || { echo "$name: NOT MADE"; return 1; }
    t=${MM_MUTANTS_CPUS:-}mmroot-gone
    (cd "$OUT/$name/kernel" && sed -n '1,/^run 1 5 /p' test/selftest.sh | sed '$d' > build-fn.sh &&
        fail=0 && . ./build-fn.sh &&
        run "$t" 1 "mm: started, passive ok" "mm: all ok" "root task exited with code 0") > "$OUT/$name/selftest.out" 2>&1
    first=$(head -1 "$OUT/$name/selftest.out")
    case $first in *"BUILD FAILED"*) echo "$name: DID NOT BUILD ($OUT/$name/selftest.out)"; return 1 ;; esac
    if grep -a -q "mm: mm's INIT gave $MM_E_KERNEL_N" "$OUT/$name/selftest.out" &&
        grep -a -q "mm: FAILED: mm's INIT failed" "$OUT/$name/selftest.out" &&
        grep -a -q "^mm: MM_REQ_INIT refused ($MM_E_KERNEL_N): its endpoint's no-senders could not be bound" "$OUT/$name/selftest.out" &&
        ! grep -a -q "mm: started, passive ok" "$OUT/$name/selftest.out"; then
        echo "caught   $name: mm's INIT gave MM_E_KERNEL ($MM_E_KERNEL_N) and mm never started; $first"
        echo "         mm said: $(grep -a -m1 '^mm: MM_REQ_INIT refused' "$OUT/$name/selftest.out" | tr -d '\r')"
    else
        echo "SURVIVED $name: $first"; return 1
    fi
}
# (MM_E_KERNEL's number, from mmlib.h's enum.)
MM_E_KERNEL_N=$(sed -n 's/.*MM_E_KERNEL = \([0-9][0-9]*\),.*/\1/p' "$repo/servers/mm/mmlib.h" | head -1)
[ -n "$MM_E_KERNEL_N" ] || { echo "mm-mutants.sh: MM_E_KERNEL not found in servers/mm/mmlib.h" >&2; exit 2; }
! wanted mm-gone-bind-refused || refused || r=1

budget_mutant() {
    name=mm-watcher-helpers-budget
    copy $name
    swap "$OUT/$name/servers/mm/mm_proto.h" '#define MM_WATCHER_BUDGET MM_WATCHER_PERIOD' \
        '#define MM_WATCHER_BUDGET MM_HELPER_BUDGET' || { echo "$name: NOT MADE"; return 1; }
    [ -n "${GLIBCTEST:-}" ] && [ -n "${STUBFS:-}" ] ||
        { echo "$name: made in $OUT/$name; NOT RUN (GLIBCTEST and STUBFS are not set)"; return 1; }
    copy unmutated
    n=${BOOTS:-5}
    : > "$OUT/$name/bootlen.out"; : > "$OUT/unmutated/bootlen.out"
    i=1
    while [ "$i" -le "$n" ]; do
        for c in unmutated $name; do
            (cd "$OUT/$c/kernel" && sh "$here/bootlen.sh" 1) >> "$OUT/$c/bootlen.out" 2>&1
        done
        i=$((i + 1))
    done
    med() { grep '^boot 1: ok' "$1" | sed 's/.*ok, //; s/ ticks//' | sort -n | awk '{ a[NR] = $1 } END { if (NR) print a[int((NR + 1) / 2)]; else print 0 }'; }
    okn() { grep -c '^boot 1: ok' "$1"; }
    a=$(med "$OUT/unmutated/bootlen.out"); b=$(med "$OUT/$name/bootlen.out")
    if [ "$(okn "$OUT/unmutated/bootlen.out")" -ne "$n" ] || [ "$(okn "$OUT/$name/bootlen.out")" -ne "$n" ]; then
        echo "$name: NOT COMPARED: a boot failed ($OUT/unmutated/bootlen.out, $OUT/$name/bootlen.out)"; return 1
    fi
    pc=$(( (b - a) * 100 / a ))
    if [ "$pc" -ge "${SLOWER:-10}" ]; then
        echo "caught   $name: median $b ticks against $a unmutated ($n boots each, turn about): $pc percent longer"
    else
        echo "SURVIVED $name: median $b ticks against $a unmutated ($n boots each, turn about): $pc percent"; return 1
    fi
}
! wanted mm-watcher-helpers-budget || budget_mutant || r=1

# Step 9: the exitprog selftest (2 CPUs, KVM) in the mutant's copy and in
# an unmutated one: the new program's line ok there, not ok here.
newprog_mutant() {
    name=mm-new-program-no-run
    copy $name
    swap "$OUT/$name/servers/mm/mmlib.c" '        (void)grow_tables(m, c); /* (tables_short: set anew by each fault that reads it) */' \
        '        (void)c;' || { echo "$name: NOT MADE"; return 1; }
    [ -n "${GLIBCTEST:-}" ] && [ -n "${STUBFS:-}" ] ||
        { echo "$name: made in $OUT/$name; NOT RUN (GLIBCTEST and STUBFS are not set)"; return 1; }
    copy unmutated
    line='exec: a new program (by execve, by posix_spawn) forks and waits at once: waitpid has the child and its status, three times '
    for c in unmutated $name; do
        (cd "$OUT/$c/kernel" && sed -n '1,/^run 1 5 /p' test/selftest.sh | sed '$d' > build-fn.sh &&
            fail=0 && . ./build-fn.sh &&
            { run kvm-smp2-exec 1 "exec: all ok" "root task exited with code 0"
              tr -d '\r' < "$log" | grep -a -F "$line" > exec-line.out; }) > "$OUT/$c/selftest.out" 2>&1
        case $(head -1 "$OUT/$c/selftest.out") in
        *"BUILD FAILED"*) echo "$name: DID NOT BUILD ($OUT/$c/selftest.out)"; return 1 ;;
        *SKIPPED*) echo "$name: NOT RUN: $(head -1 "$OUT/$c/selftest.out")"; return 1 ;;
        esac
    done
    u=$(cat "$OUT/unmutated/kernel/exec-line.out" 2>/dev/null); m=$(cat "$OUT/$name/kernel/exec-line.out" 2>/dev/null)
    if [ "$u" != "${line}ok" ]; then
        echo "$name: NOT COMPARED: the unmutated copy's line is not ok: '$u' ($OUT/unmutated/selftest.out)"; return 1
    fi
    if [ "$m" = "${line}ok" ]; then
        echo "SURVIVED $name: the new program's line is ok with it too"; return 1
    fi
    echo "caught   $name: unmutated '${u#"$line"}'; with it: '$(printf '%s' "${m#"$line"}" | cut -c1-150)'"
}
! wanted mm-new-program-no-run || newprog_mutant || r=1

# The second follow-up: the mmroot selftest in the mutant's copy must fail
# at its region client, whose fork is refused.
shorter_mutant() {
    name=mm-clone-no-shorter-runs
    copy $name
    swap "$OUT/$name/servers/mm/mmlib.c" '        n = run_longest(m, want);' \
        '        n = want; (void)run_longest;' || { echo "$name: NOT MADE"; return 1; }
    t=${MM_MUTANTS_CPUS:-}mmroot
    (cd "$OUT/$name/kernel" && sed -n '1,/^run 1 5 /p' test/selftest.sh | sed '$d' > build-fn.sh &&
        fail=0 && . ./build-fn.sh &&
        run "$t" 1 "mm: quota ok" "mm: region ok" "mm: all ok" "root task exited with code 0") > "$OUT/$name/selftest.out" 2>&1
    first=$(head -1 "$OUT/$name/selftest.out")
    case $first in
    *"BUILD FAILED"*) echo "$name: DID NOT BUILD ($OUT/$name/selftest.out)"; return 1 ;;
    *SKIPPED*) echo "$name: NOT RUN: $first"; return 1 ;;
    esac
    if grep -a -q "mm: quota ok" "$OUT/$name/selftest.out" && ! grep -a -q "mm: region ok" "$OUT/$name/selftest.out" &&
        grep -a -q "mm: FAILED: the region client failed at the end" "$OUT/$name/selftest.out"; then
        echo "caught   $name: $first; $(grep -a -m1 'mm: FAILED' "$OUT/$name/selftest.out" | tr -d '\r')"
    else
        echo "SURVIVED $name: $first"; return 1
    fi
}
! wanted mm-clone-no-shorter-runs || shorter_mutant || r=1
exit $r
