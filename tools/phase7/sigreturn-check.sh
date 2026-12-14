#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-only
# sigreturn-check.sh - Phase 7 step 5 (faults found in review): in a linked
# program, no instruction that uses an x87, MMX, SSE or AVX register runs
# between sigreturn's restore of the interrupted code's FPU state and the
# return into that code (glibc's sysdeps/joist/sigreturn.c says why).
#
# Followed, in the program's disassembly: sigreturn_finish (the function
# that restores, then goes back) and every function reached from it by a
# direct call or jump. Allowed there: the restoring instructions
# themselves, in sigreturn_finish alone. An indirect call can't be
# followed, so each function that makes one must be listed below with
# where it goes, and those are followed too; any other indirect call or
# jump stops the check.
#
# usage: tools/phase7/sigreturn-check.sh ELF   (not stripped)
# exit 0 and a line saying what was followed; 1 and the instructions.
set -eu
[ $# -eq 1 ] || { echo "usage: $0 ELF" >&2; exit 2; }
OBJDUMP=${OBJDUMP:-llvm-objdump}
command -v "$OBJDUMP" > /dev/null || OBJDUMP=objdump
"$OBJDUMP" -d --no-show-raw-insn "$1" | python3 -c '
import re, sys

# The indirect calls known, by the function that makes them: the functions
# they can reach.  __jg_wake ends a Joist critical section, whose end calls
# the hook __joist_crit_pending when a signal is marked: __joist_sig_poll.
INDIRECT = {"__jg_wake": ["__joist_sig_poll"]}
ROOT = "sigreturn_finish"
RESTORES = ("frstor", "fxrstor", "fxrstor64", "xrstor", "xrstor64")
FP = re.compile(r"%[xyz]mm\d|%st\b|%st\(|%mm\d|%k[0-7]\b")
FPOPS = re.compile(r"^(f[a-z0-9]+|v?zero(upper|all)|emms|x(save|rstor)[a-z0-9]*|(ld|st)mxcsr|v(ld|st)mxcsr)$")

fn, cur = {}, None
for l in sys.stdin:
    m = re.match(r"^[0-9a-f]+ <(.+)>:$", l)
    if m:
        cur = m.group(1)
        fn.setdefault(cur, [])
        continue
    if cur is not None and "\t" in l:
        fn[cur].append(l.split("\t", 1)[1].strip())
if ROOT not in fn:
    sys.exit("sigreturn-check: no %s in the program (stripped, or renamed)" % ROOT)
bad, seen, todo = [], set(), [ROOT]
while todo:
    f = todo.pop()
    if f in seen:
        continue
    seen.add(f)
    if f not in fn:
        bad.append("%s: called, and not in the disassembly" % f)
        continue
    for ins in fn[f]:
        op = ins.split()[0] if ins.split() else ""
        m = re.search(r"<([^+>]+)(\+0x[0-9a-f]+)?>", ins)
        if (op.startswith("j") or op.startswith("call")) and m and m.group(1) != f:
            todo.append(m.group(1))
        if op in ("call", "callq", "jmp", "jmpq") and re.search(r"\*", ins):
            if f in INDIRECT:
                todo.extend(INDIRECT[f])
            else:
                bad.append("%s: an indirect call or jump nobody listed: %s" % (f, ins))
        if FP.search(ins) or FPOPS.match(op):
            if not (f == ROOT and op in RESTORES):
                bad.append("%s: %s" % (f, ins))
if bad:
    print("sigreturn-check: FAILED: after the FPU state is restored these may run:")
    for b in bad:
        print("  " + b)
    sys.exit(1)
print("sigreturn-check: ok: %d functions follow the restore, none uses an x87, MMX, SSE or AVX register: %s"
      % (len(seen), " ".join(sorted(seen))))
'
