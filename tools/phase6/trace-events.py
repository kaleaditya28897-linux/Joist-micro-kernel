#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-only
"""trace-events.py - the kernel's RUN_TRACE ring with the core's events,
read from a serial log, in time order (after trace.py, which sums a ring;
this one reads it record by record).

A kernel built with -DRUN_TRACE (kernel/arch/x86_64/run.c) records, beside
trace.py's entries, exits, idle sleeps and timer writes: the CPUs it
interrupts (POKE) and, from the core (kernel/core/internal.h's JOIST_TR),
a thread woken, a notification signalled, a badge's last sender gone, each
counted send capability removed, a space beginning to die and gone, each
return of the destruction's drain with what is left, a region beginning to
die. With -DRUN_TRACE_STALL=... it prints the machine's state ("TS" lines)
and the ring when it sees a stall, or at a line of the serial output; this
shows those lines as they are (trace-stacks.py reads the "TS stack" ones).
Phase 7 step 7 used it to find what a parent's wait for a child killed
during its exec waited for (0023's amendment of 2026-12-25).

usage: trace-events.py LOG                what the log holds; the longest gaps
       trace-events.py LOG win FROM TO    records FROM..TO (indexes in time order)
       trace-events.py LOG gap [N]        the records around the N-th longest gap
                                          between two "busy" records (default 1)
       trace-events.py LOG grep WORD...   the records whose text has every WORD
       trace-events.py LOG deaths [N]     the spaces that began to die, in time
                                          order, and the N longest waits between
                                          two of them (default 5)
       hz=RATE anywhere after LOG: the TSC's rate in Hz (hz=2.592e9); without
       it the times are cycles / 1000, not microseconds
"""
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
ENTRY, EXIT, IDLE, WAKE, IRQ, TIMER, POKE = 1, 2, 3, 4, 5, 6, 7
K_WAKE, K_NOTIFY, K_NOSEND, K_SPDYING, K_SPGONE, K_DRAIN, K_REGDYING, K_SENDGONE = range(16, 24)
FOREVER = (1 << 64) - 1
NONE_T = None  # set from the log (JOIST_MAX_THREADS)
STATE = {0: 'free', 1: 'running', 2: 'blocked-send', 3: 'blocked-recv', 4: 'blocked-reply',
         5: 'blocked-wait', 6: 'suspended'}
SLEEPER = (15, 54, 56)


def load(path):
    recs, other = [], []
    for line in open(path, errors='replace'):
        p = line.split()
        if len(p) == 7 and p[0] == 'TR':
            try:
                recs.append(tuple(int(x, 16) for x in p[1:]))
            except ValueError:
                pass
        elif p and p[0] in ('TT', 'TS'):
            other.append(line.rstrip())
    recs.sort(key=lambda r: r[0])
    return recs, other


def left(b):
    return f'{b & 0xffff} spaces, {b >> 16 & 0xffff} regions, {b >> 32} frames to destroy'


def th(t):
    return 'no thread' if t >= 256 and t in (128, 256, 512, 1024) else f't{t}'


def what(r):
    _, k, _, t, a, b = r
    if k == ENTRY:
        if a == 256:
            return f'{th(t)} enters: {SYS.get(b & 0xffff, b & 0xffff)} ({b >> 16:#x})'
        if a < 32:
            return f'{th(t)} faults: vector {a} at pc {b:#x}'
        return f'{th(t)} interrupted: vector {a}'
    if k == EXIT:
        how = 'direct' if a & 1 else 'scheduler'
        nxt = 'never' if b == FOREVER else f'{b / 1000:.0f} us'
        return f'{th(t)} (space {a >> 8}) resumed ({how}{", timer moved" if a & 2 else ""}); next event in {nxt}'
    if k == IDLE:
        nxt = 'never' if b == FOREVER else f'{b / 1000:.0f} us'
        return f'IDLE; next event in {nxt}; {left(a)}'
    if k == WAKE:
        return 'idle CPU woken'
    if k == IRQ:
        return f'interrupt {a} while idle'
    if k == TIMER:
        return f'timer written (for {th(t)})'
    if k == POKE:
        return f'POKE: CPUs interrupted mask {a:#x}; already on their way {b:#x}; (this CPU ran {th(t)})'
    if k == K_WAKE:
        return f'  core: {th(t)} woken, result {a if a < 1 << 31 else a - (1 << 64)}, now {STATE.get(b, b)}'
    if k == K_NOTIFY:
        return f'  core: notification {a} signalled, bits {b:#x}: ' + ('nobody waits' if t >= 128 and th(t) == 'no thread' else f'{th(t)} waits')
    if k == K_NOSEND:
        return f'  core: NO SENDERS: endpoint {a} badge {b:#x}: ' + ('queued for its owner' if t else 'dropped (unbound or dead)')
    if k == K_SPDYING:
        return f'  core: space {a} begins to die ({b} on the work list)'
    if k == K_SPGONE:
        return f'  core: space {a} gone ({b} left on the work list)'
    if k == K_DRAIN:
        return f'  core: drain returns {"PREEMPTED" if a else "done"}; {left(b)}'
    if k == K_REGDYING:
        return f'  core: region {a} begins to die ({b} tables)'
    if k == K_SENDGONE:
        return f'  core: a send capability of endpoint {a} badge {b:#x} removed; ' + ('no account' if th(t) == 'no thread' else f'{t} left')
    return f'kind {k} t {t} a {a:#x} b {b:#x}'


def busy(r):
    """An entry that isn't a sleeper's or an interrupt's."""
    return r[1] == ENTRY and (r[4] < 32 or (r[4] == 256 and (r[5] & 0xffff) not in SLEEPER))


def show(recs, lo, hi, hz):
    lo = max(lo, 0)
    base = recs[lo][0]
    for k in range(lo, min(hi, len(recs))):
        r = recs[k]
        print(f'{k:7d} {(r[0] - base) / hz * 1e6:13.1f} us  cpu {r[2]}  {what(r)}')


def gaps(recs):
    b = [i for i, r in enumerate(recs) if busy(r)]
    g = sorted(((recs[j][0] - recs[i][0], i, j) for i, j in zip(b, b[1:])), reverse=True)
    return g


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    recs, other = load(sys.argv[1])
    if not recs:
        sys.exit('no trace in this log')
    hz = float(dict(a.split('=') for a in sys.argv if a.startswith('hz=')).get('hz', 0)) or None
    args = [a for a in sys.argv[2:] if not a.startswith('hz=')]
    if hz is None:
        # the TSC's rate from the timer: unknown here; cycles shown as if 1 GHz unless hz= given
        hz = 1e9
        print('trace-events.py: no hz= given: the times below are TSC cycles / 1000, NOT microseconds',
              file=sys.stderr)
    if not args:
        span = recs[-1][0] - recs[0][0]
        print(f'{len(recs)} records over {span} cycles')
        for d, i, j in gaps(recs)[:5]:
            print(f'  gap of {d} cycles between busy records {i} and {j}')
        for line in other:
            print(line)
    elif args[0] == 'win':
        show(recs, int(args[1]), int(args[2]), hz)
    elif args[0] == 'gap':
        n = int(args[1]) if len(args) > 1 else 1
        d, i, j = gaps(recs)[n - 1]
        print(f'gap {n}: {d} cycles between busy records {i} and {j}')
        show(recs, i - int(args[2]) if len(args) > 2 else i - 400, j + (int(args[3]) if len(args) > 3 else 200), hz)
    elif args[0] == 'grep':
        base = recs[0][0]
        for k, r in enumerate(recs):
            w = what(r)
            if all(x in w for x in args[1:]):
                print(f'{k:7d} {(r[0] - base) / hz * 1e6:13.1f} us  cpu {r[2]}  {w}')
    elif args[0] == 'deaths':
        n = int(args[1]) if len(args) > 1 else 5
        base = recs[0][0]
        d = [(k, r) for k, r in enumerate(recs) if r[1] == K_SPDYING]
        for k, r in d:
            print(f'{k:7d} {(r[0] - base) / hz * 1e6:13.1f} us  cpu {r[2]}  space {r[4]} begins to die')
        w = sorted(((b[1][0] - a[1][0], a[0], b[0]) for a, b in zip(d, d[1:])), reverse=True)
        for t, i, j in w[:n]:
            print(f'  {t / hz * 1e6:13.1f} us between the deaths at records {i} and {j}')
    else:
        sys.exit(__doc__)


if __name__ == '__main__':
    main()
