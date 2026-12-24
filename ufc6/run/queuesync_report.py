# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

"""Summarise KYTY_DEBUG_QUEUE_SYNC timeline lines (Play-perf word "queuesync").

Usage: python queuesync_report.py <log>

Answers the async compute design's phase 0 questions (_Logs\\async_compute_design_20261205.md):
how much work each guest queue (q0 = graphics, q1.. = compute rings) does, how often a queue waits
on a label (WAIT_REG_MEM) and which queue wrote that label, and how many of those cross-queue
syncs happen per frame.

Line formats (drainStats.cpp QueueSyncLine): "tl qs <what> <ns> <queue> <draws> <dispatches> <text>"
  sub: seq enqueue_ns first_slice type | end/blk: seq | acq: 0/1
  r:   addr size func ref mask value passed gpu_written
  w:   addr size value kind (wd, dfill, dcopy, eop, eopi, gds, irq)
and "tl qs cw <begin> <end> <queue> kind reason op" (command-processor waits), "tl frame <ns>".
"""
import collections
import sys


def parse(lines):
    events, frames = [], []
    for line in lines:
        if not line.startswith('tl '):
            continue
        t = line.split()
        if t[1] == 'frame' and len(t) >= 3:
            frames.append(int(t[2]))
        elif t[1] == 'qs' and len(t) >= 4:
            if t[2] == 'cw':
                events.append({'what': 'cw', 'ns': int(t[3]), 'end': int(t[4]), 'queue': int(t[5]),
                               'text': t[6:]})
            elif len(t) >= 7:
                events.append({'what': t[2], 'ns': int(t[3]), 'queue': int(t[4]),
                               'draws': int(t[5]), 'dispatches': int(t[6]), 'text': t[7:]})
    return events, frames


def report(events, frames):
    out = []
    if not events:
        return ['no "tl qs" lines: was the queuesync word on and the fight running at 2:00-2:10?']
    begin, end = events[0]['ns'], max(e.get('end', e['ns']) for e in events)
    window_frames = [f for f in frames if begin <= f <= end]
    nframes = max(len(window_frames) - 1, 1)
    out.append(f'window {(end - begin) / 1e9:.2f} s, {len(window_frames)} frames, {len(events)} events')

    # Work per queue: slices, blocked slices, draws/dispatches (counters are cumulative).
    per = collections.defaultdict(lambda: collections.Counter())
    calls = {}
    for e in events:
        q = e['queue']
        per[q][e['what']] += 1
        if 'draws' in e:
            first = calls.setdefault(q, [e['draws'], e['dispatches'], e['draws'], e['dispatches']])
            first[2], first[3] = e['draws'], e['dispatches']
    out.append('')
    out.append('queue  slices  blocked  waits(r)  failed  writes  draws/f  dispatches/f  cp-wait ms/f')
    cw_ms = collections.Counter()
    for e in events:
        if e['what'] == 'cw':
            cw_ms[e['queue']] += (e['end'] - e['ns']) / 1e6
    failed = collections.Counter(e['queue'] for e in events
                                 if e['what'] == 'r' and len(e['text']) >= 7 and e['text'][6] == '0')
    for q in sorted(per):
        c = per[q]
        d = calls.get(q, [0, 0, 0, 0])
        out.append(f'q{q:<5} {c["sub"]:6d} {c["blk"]:8d} {c["r"]:9d} {failed[q]:7d} {c["w"]:7d} '
                   f'{(d[2] - d[0]) / nframes:8.1f} {(d[3] - d[1]) / nframes:13.1f} '
                   f'{cw_ms[q] / nframes:13.3f}')

    # Cross-queue edges: each wait's address -> the queue that last wrote it before the wait.
    last_writer = {}
    edges = collections.Counter()
    blocked_edges = collections.Counter()
    unknown = collections.Counter()
    for e in events:
        if e['what'] == 'w' and e['text']:
            last_writer[int(e['text'][0], 16)] = (e['queue'], e['text'][3] if len(e['text']) > 3 else '?')
        elif e['what'] == 'r' and e['text']:
            addr = int(e['text'][0], 16)
            writer = last_writer.get(addr)
            if writer is None:
                unknown[e['queue']] += 1
                continue
            key = (writer[0], e['queue'], writer[1])
            edges[key] += 1
            if len(e['text']) >= 7 and e['text'][6] == '0':
                blocked_edges[key] += 1
    out.append('')
    out.append('waits by label writer (writer queue -> waiting queue, write kind): per frame, of them blocked')
    for (w, r, kind), n in edges.most_common():
        tag = 'same queue' if w == r else ('CPU' if w == 0xff else 'CROSS-QUEUE')
        out.append(f'  q{w} -> q{r} {kind:6s} {n / nframes:7.2f}/f  blocked {blocked_edges[(w, r, kind)] / nframes:6.2f}/f  {tag}')
    for q, n in unknown.items():
        out.append(f'  ?  -> q{q} (label not written in the window: CPU or earlier) {n / nframes:7.2f}/f')
    cross = sum(n for (w, r, _), n in edges.items() if w != r and w != 0xff)
    out.append('')
    out.append(f'cross-queue syncs per frame: {cross / nframes:.2f} '
               '(each one becomes a semaphore wait with a second host queue)')
    return out


if __name__ == '__main__':
    if len(sys.argv) == 2 and sys.argv[1] == '--selftest':
        demo = [
            'tl frame 1000', 'tl qs sub 1100 0 0 0 1 0 1 0', 'tl qs w 1200 0 5 0 0x10 4 0x1 eop',
            'tl qs end 1300 0 5 0 1', 'tl qs sub 1400 1 0 0 2 0 1 1',
            'tl qs r 1500 1 0 3 0x10 4 3 0x1 0xffffffff 0x1 1 0',
            'tl qs w 1600 1 0 9 0x20 4 0x2 eop', 'tl qs end 1700 1 0 9 2',
            'tl qs r 1800 0 5 0 0x20 4 3 0x2 0xffffffff 0x0 0 0', 'tl qs blk 1850 0 5 0 3',
            'tl qs cw 1850 1950 0 wait reason op', 'tl frame 2000',
        ]
        text = '\n'.join(report(*parse(demo)))
        assert 'q0 -> q1 eop       1.00/f  blocked   0.00/f  CROSS-QUEUE' in text, text
        assert 'q1 -> q0 eop       1.00/f  blocked   1.00/f  CROSS-QUEUE' in text, text
        assert 'cross-queue syncs per frame: 2.00' in text, text
        print('selftest ok')
    else:
        with open(sys.argv[1], errors='replace') as f:
            print('\n'.join(report(*parse(f))))
