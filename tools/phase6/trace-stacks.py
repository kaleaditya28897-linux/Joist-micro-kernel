#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""trace-stacks.py - the "TS stack" lines of a state printed by the kernel's
trace (-DRUN_TRACE, kernel/arch/x86_64/run.c), read with a program's
symbols: for each waiting thread, the stack words that lie in the program's
text, as function+offset (most are return addresses; a stale word of an
older frame can be among them: read with the source). It named the lock
two threads of glibc's waited for, for ever (Phase 7 step 7).

usage: trace-stacks.py LOG SYMS [THREAD...]   SYMS: `nm PROGRAM | sort`, text symbols
"""
import bisect
import sys

syms = []
for line in open(sys.argv[2]):
    p = line.split()
    if len(p) == 3 and p[1] in 'tT':
        syms.append((int(p[0], 16), p[2]))
syms.sort()
addrs = [a for a, _ in syms]
lo, hi = addrs[0], addrs[-1] + 0x1000
want = set(sys.argv[3:])
for line in open(sys.argv[1], errors='replace'):
    line = line.replace('\r', '')
    if not line.startswith('TS stack '):
        continue
    head, _, words = line.partition(':')
    t = head.split()[2]
    if want and t not in want:
        continue
    print(f'thread {t}:')
    for i, w in enumerate(words.split()):
        v = int(w, 16)
        if lo <= v < hi:
            k = bisect.bisect_right(addrs, v) - 1
            print(f'  sp+{8 * i:#05x}  {v:#x}  {syms[k][1]}+{v - syms[k][0]:#x}')
