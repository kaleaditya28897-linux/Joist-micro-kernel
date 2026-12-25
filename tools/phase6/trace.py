#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""trace.py - the kernel's RUN_TRACE ring, read from a serial log.

A kernel built with -DRUN_TRACE (kernel/arch/x86_64/run.c) keeps a ring of
its entries, exits, idle sleeps and timer writes, stamped with the TSC, and
prints it when the root task exits ("TR tsc kind cpu thread a b", hex),
then each live thread ("TT ..."). Phase 6 used it to find the stall
between mm's helper and a glibc server (0017's amendment of 2026-12-01).

usage: trace.py LOG                 summary: threads, where time went,
                                     timer writes and what led to them
       trace.py LOG faults T        thread T's page faults: how long each
                                     took to resume, and its timer writes
       trace.py LOG window FROM TO  the records FROM..TO, decoded

The records Phase 7 step 7 added (POKE, and the core's events: wake-ups,
notifications, no-senders, spaces and regions dying, the drain) and the
"TS" state lines are read by trace-events.py and trace-stacks.py, beside
this file; this one skips them.
"""
import collections
import sys

SYS = {1: 'debug_write', 2: 'exit', 3: 'debug_counters', 10: 'call', 11: 'recv', 12: 'reply',
       13: 'reply_recv', 14: 'signal', 15: 'wait', 16: 'recv_slots', 17: 'reply_save',
       18: 'reply_saved', 20: 'obj_create', 21: 'cap_derive', 22: 'cap_mint', 23: 'cap_delete',
       24: 'cap_read', 25: 'cap_give', 26: 'cspace_grow', 27: 'cspace_shrink',
       28: 'cap_copy_batch', 29: 'obj_kill', 30: 'task_create', 31: 'task_destroy',
       32: 'thread_spawn', 33: 'thread_kill', 34: 'thread_suspend', 35: 'thread_resume',
       36: 'thread_abort', 37: 'thread_set_fault', 38: 'task_set_fault', 40: 'frame_split',
       41: 'map', 42: 'unmap', 43: 'map_replace', 44: 'protect', 45: 'space_donate',
       46: 'map_query', 50: 'sc_create', 51: 'sc_bind', 52: 'sc_unbind', 53: 'task_set_mcp',
       54: 'yield', 55: 'sc_bind_fallback', 56: 'clock', 60: 'continue', 61: 'task_reap',
       62: 'task_descendant', 63: 'nosenders_next', 64: 'bind_nosenders',
       65: 'request_deadname', 70: 'thread_read_regs', 71: 'thread_write_regs',
       72: 'ipc_buffer', 80: 'region_create', 81: 'region_add', 82: 'region_map',
       83: 'region_unmap', 84: 'region_protect', 86: 'thread_window', 87: 'reply_read',
       88: 'reply_write', 89: 'task_set_pager', 90: 'thread_set_tls'}
ENTRY, EXIT, IDLE, WAKE, IRQ, TIMER = 1, 2, 3, 4, 5, 6
FOREVER = (1 << 64) - 1
SYSCALL, TIMER_VECTOR = 256, 32


def load(path):
    recs, threads = [], {}
    for line in open(path, errors='replace'):
        p = line.split()
        if len(p) == 7 and p[0] == 'TR':
            try:
                r = tuple(int(x, 16) for x in p[1:])
            except ValueError:
                continue
            if r[1] <= TIMER:  # (the later kinds: trace-events.py)
                recs.append(r)
        elif len(p) >= 10 and p[0] == 'TT':
            threads[int(p[1])] = ' '.join(p[2:])
    return recs, threads


def until(ns):
    return 'never' if ns == FOREVER else f'{ns / 1000:.0f} us'


def what(r):
    _, k, _, t, a, b = r
    if k == ENTRY:
        if a == SYSCALL:
            return f't{t} enters: {SYS.get(b & 0xffff, b & 0xffff)} ({b >> 16:#x})'
        if a < 32:
            return f't{t} faults: vector {a} at pc {b:#x}'
        return f't{t} interrupted: vector {a}'
    if k == EXIT:
        how = 'by the direct switch' if a & 1 else 'by the scheduler'
        return f't{t} (space {a >> 8}) resumed {how}{", timer moved" if a & 2 else ""}; next event in {until(b)}'
    if k == IDLE:
        return f'idle; next event in {until(b)}'
    if k == WAKE:
        return 'woken'
    if k == IRQ:
        return f'interrupt {a} while idle'
    return f'timer written (for t{t})'


def last_entry(recs, lo, k):
    return max(m for m in range(lo, k) if recs[m][1] == ENTRY)


def summary(recs, threads):
    print(f'{len(recs)} records; threads at the end:')
    for t, d in sorted(threads.items()):
        print(f'  t{t}: {d}')
    span = recs[-1][0] - recs[0][0]
    user, idle, kern = collections.Counter(), 0, 0
    for r, n in zip(recs, recs[1:]):
        d = n[0] - r[0]
        if r[1] == EXIT:
            user[r[3]] += d
        elif r[1] == IDLE:
            idle += d
        else:
            kern += d
    print(f'span {span} cycles: idle {100 * idle / span:.1f} %, in the kernel {100 * kern / span:.1f} %, '
          f'in user mode {100 * sum(user.values()) / span:.1f} %')
    w = sorted(recs[i + 1][0] - r[0] for i, r in enumerate(recs[:-1]) if r[1] == TIMER)
    if w:
        n = len(w)
        print(f'timer writes: {n}, each p10 {w[n // 10]} median {w[n // 2]} p90 {w[9 * n // 10]} cycles, '
              f'all {sum(w)} ({100 * sum(w) / span:.1f} % of the span)')
    ticks = sum(1 for r in recs if r[1] == ENTRY and r[4] == TIMER_VECTOR)
    print(f'timer interrupts while a thread ran: {ticks}; while idle: {sum(1 for r in recs if r[1] == IRQ)}')
    cause = collections.Counter()
    for k, r in enumerate(recs):
        if r[1] == TIMER and k > 0:
            e = last_entry(recs, max(0, k - 50), k) if any(recs[m][1] == ENTRY for m in range(max(0, k - 50), k)) else None
            if e is not None:
                cause[(what(recs[e]).split(' (')[0], f't{r[3]}')] += 1
    print('timer writes by the entry before them and the thread resumed:')
    for (e, t), v in cause.most_common(12):
        print(f'  {v:7d}  {e}  ->  {t}')


def faults(recs, t):
    rows = []
    for i, r in enumerate(recs):
        if r[1] == ENTRY and r[3] == t and r[4] == 14:
            j = next((j for j in range(i + 1, len(recs)) if recs[j][1] == EXIT and recs[j][3] == t), None)
            if j is None:
                continue
            tw = [recs[k + 1][0] - recs[k][0] for k in range(i, j) if recs[k][1] == TIMER]
            rows.append((recs[j][0] - r[0], len(tw), sum(tw), i, j))
    if not rows:
        print(f'no page faults of t{t}')
        return
    rows.sort()
    n = len(rows)
    print(f't{t}: {n} page faults; to resume: p10 {rows[n // 10][0]} median {rows[n // 2][0]} p90 {rows[9 * n // 10][0]}')
    for lo, label in ((200000, 'over 200 000'), (0, 'all')):
        s = [x for x in rows if x[0] > lo]
        if s:
            print(f'  {label}: {len(s)}, timer writes each {sum(x[1] for x in s) / len(s):.2f} on average, '
                  f'costing {sum(x[2] for x in s) // len(s)} of {sum(x[0] for x in s) // len(s)} cycles')
    m = rows[9 * n // 10]
    print(f'  one at the 90th percentile: records {m[3]}..{m[4]} (trace.py LOG window {m[3]} {m[4] + 1})')


def window(recs, lo, hi):
    base = recs[lo][0]
    for k in range(lo, min(hi, len(recs))):
        r = recs[k]
        d = recs[k + 1][0] - r[0] if k + 1 < len(recs) else 0
        print(f'{k:7d} {r[0] - base:9d} +{d:<7d} cpu {r[2]}  {what(r)}')


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    recs, threads = load(sys.argv[1])
    if not recs:
        sys.exit('no trace in this log (a kernel built with -DRUN_TRACE prints one when the root exits)')
    if len(sys.argv) == 2:
        summary(recs, threads)
    elif sys.argv[2] == 'faults':
        faults(recs, int(sys.argv[3]))
    elif sys.argv[2] == 'window':
        window(recs, int(sys.argv[3]), int(sys.argv[4]))
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
