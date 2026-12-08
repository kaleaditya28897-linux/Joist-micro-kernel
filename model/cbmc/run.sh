#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# CBMC preservation proofs, one per operation (cbmc/harness_cspace.c, mode
# JOIST_CBMC_INDUCTIVE): from any state joist_check_invariants accepts, one
# operation with arbitrary arguments keeps every invariant, at the table sizes
# below. Unwinding assertions make an insufficient loop bound a failure.
# The page tables are their smallest (one top-level entry, nodes of two
# entries, three levels); operations 11-16 (the mapping calls) start from
# states that have them, in simulated memory of JOIST_CBMC_SIM_PAGES pages
# (6). Two loops of the map checker then need more than the default bound of
# 4, and get their own (--unwindset): the walk of a space's free table pages
# (at most the simulated pages) and of its lent frames (at most the objects).
# They are found by their source text, since CBMC numbers loops by position.
# An argument OP:TYPE splits operation OP by the type of the capability in
# its target slot (cbmc/harness_cspace.c, JOIST_CBMC_SLOT_TYPE).
# Regions (0030) are at their smallest: one record, one a task, two extents,
# one table each (two pages at these sizes), so the checks' walks over a
# region's range fit the default unwinding.
# usage: cbmc/run.sh OUTDIR OP[:TYPE]...      (prints one line per run)
# CBMC_EXTRA adds options (--verbosity 9, to see the formula's size).
out=$1; shift
here=$(cd "$(dirname "$0")/.." && pwd)
objects=3
pt_top=1
pt_bits=1
# The mapping calls' states have one space (a call changes only the space it
# maps in, and the root maps in its own through its self capability) and 6
# simulated pages: one path of three tables, built from nothing. Their
# formulas are the largest (the map check walks the tables before and after).
sim_pages=6
SIZES="-DJOIST_MAX_OBJECTS=${objects}u -DJOIST_MAX_CSPACES=@SPACES@u -DJOIST_CNODE_ROOT=2u -DJOIST_CNODE_LEAF=1u -DJOIST_MAX_LEAVES=1u -DJOIST_PT_TOP=${pt_top}u -DJOIST_PT_BITS=${pt_bits}u -DJOIST_MAX_THREADS=1u -DJOIST_MAX_CPUS=1u \
-DJOIST_MAX_BADGE_ACCTS=1u -DJOIST_MAX_DEADNAMES=1u -DJOIST_PRIOS=2u \
-DJOIST_MAX_REGIONS=1u -DJOIST_REGIONS_PER_TASK=1u -DJOIST_REGION_EXTENTS=2u -DJOIST_REGION_TABLES=1u"
# The CBMC loop id of the loop on the line of FILE holding TEXT (in $loops).
loop_id() {
    line=$(grep -n -F "$2" "$1" | cut -d: -f1)
    [ -n "$line" ] && printf '%s\n' "$loops" | awk -v l="$(basename "$1") line $line " \
        '/^Loop / { id = $2; sub(":", "", id) } index($0, l) { print id; exit }'
}
# The split fault proofs (Phase 6; cbmc/contracts.h): OP/f is operation OP
# (31-33) with the functions in $contracts replaced by their contracts:
# by cbmc/stubs.c's stand-ins (goto-instrument --replace-calls F:jc_stub_F,
# which assert the requires, havoc the assigns, assume the ensures), or
# with CBMC_STUBS=dfcc by CBMC's own (--dfcc main
# --replace-call-with-contract; a larger formula); pieces of it,
# whose union is the whole: .rN, 31's fault by route (as OP/rN); .vN, 32
# and 33 by the verdict in r[0] (0 resume, 1 terminate, 2 pass, 3 any
# other); .cN, 32 and 33 by the route of the caller's fault call before
# the reply (0 none, 1 pager, 2 exception handler, 3 passed; 4: no
# caller); .kN, 31 by the fault's kind (0-6; 7, any but a page fault); .qN, by
# whether the endpoint the fault (or 32/33's pass) goes to has receivers
# waiting (1) or not (0); .gN, by the invariant group asserted after the
# call (harness_cspace.c: 1 joist_check_invariants' own part, a copy of it
# whose calls to the other groups' checks find nothing; 2 ipc, 3 notify, 4
# task, 5 sched, 6 map, 7 region; every invariant assumed before). The verdict, the kind and (for 32) the caller's
# route are given as constants, so CBMC builds only their paths; the
# others are assumptions, which split the solver's work but not the
# formula's. C/NAME
# proves contract NAME against the real function (harness_contracts.c,
# --enforce-contract), so it is no longer an assumption. CBMC_DEFS adds
# preprocessor options to the split pieces (experiments only).
# (joist__space_destroy and joist__drain_pending are not contracts: their
# stand-ins assert that the split proofs, with the root's space alone, never
# reach them; cbmc/stubs.c.)
# 33/f...sA.oN: reply_saved's slot is A, holding a reply capability to
# object N bound to thread 0 (harness_cspace.c), as constants: with .c4,
# every case.
# OP/f...z: CaDiCaL instead of MiniSat (experiments).
# OP/f...n: without CBMC's own checks (bounds, pointers, pointer
# primitives, division, overflow, shifts; CBMC 6 runs them by default):
# only the harness's assertions, the stand-ins' (the contracts' requires)
# and the unwinding assertions. For an unheld group-5 piece too large
# whole (33/f.u.n.v2.g5): its path's own checks are the .h pieces', whose
# filing allows everything M's does.
# OP/f...x: the real joist__rq_file, not its stand-in; .X: the real
# joist__sched_flush too; .h: both stand-ins havoc the queue fields and
# check nothing (cbmc/stubs.c; the unheld pieces, OP/f.u..., of every
# group but sched's).
for arg in "$@"; do
    contracts=${CBMC_CONTRACTS-joist__rq_file joist__sched_flush joist__space_destroy joist__drain_pending}
    case $arg in C/*)
        cname=${arg#C/}
        th=""
        case $cname in rqfile) cn=1; cf=joist__rq_file ;; flush) cn=2; cf=joist__sched_flush ;;
            rqfilem) cn=3; cf=joist__rq_file ;;
            rqfilem3) cn=3; cf=joist__rq_file; th=3 ;; # (three threads: rq_insert's walk back runs)
            *) echo "contract-$cname: no such contract (cbmc/run.sh)"; continue ;; esac
        start=$(date +%s)
        sizes=$(printf '%s' "$SIZES" | sed "s/@SPACES@/1/; s/-DJOIST_MAX_THREADS=1u/-DJOIST_MAX_THREADS=${th:-2}u/")
        g="$out/contract-$cname"
        if goto-cc -I"$here/../kernel/include" -I"$here/../kernel/core" $sizes -DJOIST_MSG_CAPS=1u -DJOIST_CBMC -DJOIST_CBMC_SPEC_CHECKS \
               -include "$here/cbmc/contracts.h" -DJOIST_CBMC_CONTRACT=$cn "$here/cbmc/harness_contracts.c" \
               "$here"/../kernel/core/*.c -o "$g.gb" > "$g.log" 2>&1 &&
           goto-instrument --dfcc main --enforce-contract $cf "$g.gb" "$g.e.gb" >> "$g.log" 2>&1; then
            cbmc "$g.e.gb" --unwind 4 --unwinding-assertions --bounds-check --pointer-check \
                --signed-overflow-check --undefined-shift-check --trace ${CBMC_EXTRA:-} > "$g.log" 2>&1
        fi
        echo "contract-$cname: $(( $(date +%s) - start ))s $(grep -E '^VERIFICATION|failed \(|FAILURE|[Oo]ut of memory' "$g.log" | tr '\n' ' ')"
        continue ;;
    esac
    fsplit=""
    piece=""
    checks="--bounds-check --pointer-check --signed-overflow-check --undefined-shift-check"
    solver=""
    case $arg in */f*)
        rest=${arg#*/f}
        arg=${arg%%/f*}
        fsplit="-DJOIST_CBMC_SPLIT"
        while [ -n "$rest" ]; do
            tok=${rest#.}; tok=${tok%%.*}; rest=${rest#.$tok}
            case $tok in r[123]) fsplit="$fsplit -DJOIST_CBMC_ROUTE=${tok#r}" ;;
                v[0-3]) fsplit="$fsplit -DJOIST_CBMC_VERDICT=${tok#v}" ;;
                c[0-4]) fsplit="$fsplit -DJOIST_CBMC_CROUTE=${tok#c}" ;;
                k[0-7]) fsplit="$fsplit -DJOIST_CBMC_KIND=${tok#k}" ;;
                q[01]) fsplit="$fsplit -DJOIST_CBMC_RENDEZVOUS=${tok#q}" ;;
                g[1-7]) fsplit="$fsplit -DJOIST_CBMC_GROUP=${tok#g}" ;;
                u) fsplit="$fsplit -DJOIST_CBMC_UNHELD" ;;
                x) contracts=$(printf '%s' "$contracts" | sed 's/joist__rq_file//') ;;
                h) fsplit="$fsplit -DJOIST_CBMC_FILE_HAVOC" ;;
                z) solver="--sat-solver cadical" ;;
                s[01]) fsplit="$fsplit -DJOIST_CBMC_RSLOT=${tok#s}" ;;
                o[0-2]) fsplit="$fsplit -DJOIST_CBMC_ROBJ=${tok#o}" ;;
                n) checks="--no-bounds-check --no-pointer-check --no-div-by-zero-check --no-signed-overflow-check --no-undefined-shift-check --no-pointer-primitive-check" ;;
                X) contracts=$(printf '%s' "$contracts" | sed 's/joist__rq_file//; s/joist__sched_flush//') ;;
                *) echo "op$arg-split: no such piece .$tok (cbmc/run.sh)"; continue 2 ;; esac
            piece="$piece-$tok"
        done ;;
    esac
    op=${arg%%:*}
    split=""
    name="op$op"
    # OP/s, OP/n: a receive with callers queued on its endpoint, or not.
    # OP/t: any operation from states with page tables (as 11-16 always are):
    # a kill or a delete reaching a mapped frame's sweep (Phase 4's exit).
    withtables=""
    case $arg in */s) op=${op%/s}; split="-DJOIST_CBMC_SENDERS=1"; name="op$op-senders" ;;
                 */n) op=${op%/n}; split="-DJOIST_CBMC_SENDERS=0"; name="op$op-nosenders" ;;
                 */t) op=${op%/t}; withtables=1; name="op$op-tables" ;;
                 */r[123]) r=${op##*/r}; op=${op%/r*}; split="-DJOIST_CBMC_ROUTE=$r"; name="op$op-route$r" ;; esac
    tables=""
    extra=""
    unwind=4
    unwindset=""
    sizes=$(printf '%s' "$SIZES" | sed 's/@SPACES@/2/')
    # 0025's operations (17-21) need two threads, for a loan to stand;
    # thread_set_tls (36, 0010's amendment of 2026-12-02) two, so the
    # thread set may be the caller's own or another.
    case $op in 1[7-9]|2[01]|36)
        sizes=$(printf '%s' "$sizes" | sed 's/-DJOIST_MAX_THREADS=1u/-DJOIST_MAX_THREADS=2u/') ;;
    esac
    # 36 compares the whole state before and after (memcmp of the kernel
    # struct, 2028 bytes at these sizes): CBMC's memcmp loop gets a bound
    # above that (a constant count, so it unrolls only as far as it runs).
    case $op in 36) unwindset="--unwindset memcmp.0:8192" ;; esac
    # Receiving, waiting and the timer's wake-ups (19-21) exhaust 12 GB with
    # two spaces: one space, one capability a message, and no IPC buffers.
    case $op in 19|2[01])
        sizes=$(printf '%s' "$sizes" | sed 's/-DJOIST_MAX_CSPACES=2u/-DJOIST_MAX_CSPACES=1u/')
        sizes="$sizes -DJOIST_MSG_CAPS=1u"
        extra="-DJOIST_CBMC_NO_BUFFERS" ;;
    esac
    # The mapping calls (11-16) and the region calls (22-26, decision 0030).
    case "$op:$withtables" in 1[1-6]:*|2[2-9]:*|*:1)
        tables="-DJOIST_CBMC_TABLES -DJOIST_CBMC_SIM_PAGES=${sim_pages}u"
        sizes=$(printf '%s' "$SIZES" | sed 's/@SPACES@/1/') ;;
    esac
    # Decision 0032's window and copies (27-29): with the tables, two
    # threads (a caller and the server holding its reply, in the one
    # space), and a copy limit of two pages, so the copy's loop is short.
    case $op in 2[7-9])
        sizes=$(printf '%s' "$sizes" | sed 's/-DJOIST_MAX_THREADS=1u/-DJOIST_MAX_THREADS=2u/')
        sizes="$sizes -DJOIST_COPY_MAX=8192u" ;;
    esac
    # OP:TYPE, OP:TYPE/t: slot a holds a capability of that type (9:7/t is a
    # frame's kill with page tables; the Makefile's tally names it the same).
    case $arg in *:*) ty=${arg#*:}; ty=${ty%/t}
        split="-DJOIST_CBMC_SLOT_TYPE=$ty"; name="op$op-type$ty${withtables:+-tables}" ;; esac
    # Decision 0027's fault routes (30-34): two threads (the faulting one
    # and its pager or handler; three exhausted joist-dev2's 11 GB for 31
    # and 32, 2026-11-20), one capability a message and no IPC buffers
    # (19's sizes). A pass in 32/33 therefore queues on the exception
    # handler's endpoint (the replier is running) or ends the root's
    # thread; its delivery to a waiting handler is the unit and property
    # tests'.
    # 31-33 with one space, as 19-21 (none of 31-33 has fitted joist-dev2's
    # 11 GB in any form tried: Makefile): the pager and the handler are endpoints in
    # the faulting task's own space, which the kernel treats no
    # differently; OP/r1, /r2, /r3 split 31 by the route its fault takes
    # (pager, exception handler, the root's with nowhere to go).
    # 37 and 38 (thread_suspend and thread_resume, 0010's amendment of
    # 2026-12-03) are 34's (thread_abort) sizes: two threads, so the one
    # stopped may be blocked in a call to the other.
    case $op in 3[0-4]|3[78])
        sizes=$(printf '%s' "$sizes" | sed "s/-DJOIST_MAX_THREADS=1u/-DJOIST_MAX_THREADS=2u/")
        case $op in 3[1-3]) sizes=$(printf '%s' "$sizes" | sed 's/-DJOIST_MAX_CSPACES=2u/-DJOIST_MAX_CSPACES=1u/') ;; esac
        sizes="$sizes -DJOIST_MSG_CAPS=1u"
        extra="-DJOIST_CBMC_NO_BUFFERS -DJOIST_CBMC_ROUTES"
        case $op in 3[1-3]) extra="$extra -DJOIST_CBMC_FIXED" ;; esac ;;
    esac
    start=$(date +%s)
    if [ -n "$fsplit" ]; then
        name="op$op-split$piece"
        g="$out/$name"
        part=""
        : > "$g.log"
        case "$fsplit" in *GROUP=1*)
            # Group 1: joist_check_invariants' own part, as a second copy of
            # cspace.c's joist_check_invariants (jc_cspace_part) whose calls
            # to the other groups' checks find nothing; every other function
            # of that copy loses its body, so the real ones are linked.
            part="$g.part.o"
            goto-cc -c -I"$here/../kernel/include" -I"$here/../kernel/core" $sizes -DJOIST_CBMC -DJOIST_CBMC_INDUCTIVE \
                $extra $split $fsplit -include "$here/cbmc/contracts.h" -Djoist_check_invariants=jc_cspace_part \
                $(for f in ipc notify task sched map region; do printf -- '-Djoist__check_%s=jc_check_nothing ' $f; done) \
                "$here/../kernel/core/cspace.c" -o "$part" >> "$g.log" 2>&1
            for f in $(sed -n 's/^[a-z][a-z0-9_ ]* \**\(joist[a-z_]*\)(.*/\1/p' "$here/../kernel/core/cspace.c") jc_check_nothing; do
                goto-instrument --remove-function-body $f "$part" "$part" >> "$g.log" 2>&1
            done ;;
        esac
        if goto-cc -I"$here/../kernel/include" -I"$here/../kernel/core" $sizes -DJOIST_CBMC -DJOIST_CBMC_INDUCTIVE \
               -DJOIST_CBMC_STEPS=1 -DJOIST_CBMC_OP="$op" $extra $split $fsplit ${CBMC_DEFS:-} -include "$here/cbmc/contracts.h" \
               "$here/cbmc/harness_cspace.c" "$here/cbmc/stubs.c" "$here"/../kernel/core/*.c $part -o "$g.gb" >> "$g.log" 2>&1 &&
           if [ -z "$contracts" ]; then
               cp "$g.gb" "$g.r.gb"
           elif [ "${CBMC_STUBS:-}" = dfcc ]; then
               goto-instrument --dfcc main $(printf -- '--replace-call-with-contract %s ' $contracts) "$g.gb" "$g.r.gb"
           else
               goto-instrument $(for f in $contracts; do printf -- '--replace-calls %s:jc_stub_%s ' $f ${f#joist__}; done) \
                   "$g.gb" "$g.r.gb"
           fi >> "$g.log" 2>&1; then
            # CBMC_HAVOC (measurement only, never a proof): functions given
            # CBMC's generated body that havocs all of *k.
            for f in ${CBMC_HAVOC:-}; do
                goto-instrument --remove-function-body $f "$g.r.gb" "$g.r.gb" >> "$g.log" 2>&1
                goto-instrument --generate-function-body "^$f\$" --generate-function-body-options "havoc,params:k" \
                    "$g.r.gb" "$g.r.gb" >> "$g.log" 2>&1
            done
            # --slice-formula (CBMC_SLICE=0: without): only what some
            # property depends on goes into the formula; sound, and with a
            # piece asserting one invariant group, much smaller.
            slice="--slice-formula"
            [ "${CBMC_SLICE:-1}" = 0 ] && slice=""
            cbmc "$g.r.gb" --unwind $unwind --unwinding-assertions $checks $solver $slice --trace ${CBMC_EXTRA:-} > "$g.log" 2>&1
        fi
        echo "$name: $(( $(date +%s) - start ))s $(grep -E '^VERIFICATION|failed \(|FAILURE|[Oo]ut of memory' "$g.log" | tr '\n' ' ')"
        continue
    fi
    if [ -n "$tables" ]; then
        loops=$(cbmc -I"$here/../kernel/include" -I"$here/../kernel/core" $sizes -DJOIST_CBMC -DJOIST_CBMC_INDUCTIVE \
            -DJOIST_CBMC_STEPS=1 -DJOIST_CBMC_OP="$op" $tables "$here/cbmc/harness_cspace.c" \
            "$here"/../kernel/core/*.c --show-loops 2>&1)
        map="$here/../kernel/core/map.c"
        harness="$here/cbmc/harness_cspace.c"
        free=$(loop_id "$map" "p = st->pt_free; p != 0")
        lent=$(loop_id "$map" "f = st->lent_first; f != 0")
        hfree=$(loop_id "$harness" "cbmc: free walk")
        if [ -z "$free" ] || [ -z "$lent" ] || [ -z "$hfree" ]; then
            echo "$name: the page tables' loops not found (cbmc/run.sh)"
            continue
        fi
        unwindset="--unwindset $free:$((sim_pages + 2)),$lent:$((objects + 2))"
        unwindset="$unwindset,$hfree:$((sim_pages + 2))"
        # The copy's loop: a piece of a page at a time, at most two pages
        # of JOIST_COPY_MAX each side, so five pieces and the exit.
        copy=$(loop_id "$here/../kernel/core/ipc.c" "cbmc: copy loop")
        [ -n "$copy" ] && unwindset="$unwindset,$copy:7"
    fi
    cbmc -I"$here/../kernel/include" -I"$here/../kernel/core" $sizes -DJOIST_CBMC -DJOIST_CBMC_INDUCTIVE -DJOIST_CBMC_STEPS=1 \
        -DJOIST_CBMC_OP="$op" $tables $extra $split "$here/cbmc/harness_cspace.c" "$here"/../kernel/core/*.c \
        --unwind $unwind $unwindset --unwinding-assertions --bounds-check --pointer-check \
        --signed-overflow-check --undefined-shift-check --trace ${CBMC_EXTRA:-} > "$out/$name.log" 2>&1
    echo "$name: $(( $(date +%s) - start ))s $(grep -E '^VERIFICATION|failed \(' "$out/$name.log" | tr '\n' ' ')"
done
