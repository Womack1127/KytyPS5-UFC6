# Reads a career log (lab\mods\logs\career-*.jsonl) and prints it by marker section:
#   responses grouped by handler with their keys and values, the call tree of the hooked career
#   functions (indented by depth), "once" hooks (who reads which request keys and columns), tables.
# Callers are named by the nearest known function at or below them (handlers.json, the hook list).
# Usage: python -I logread.py <log.jsonl> [section number] [--test]
import bisect
import collections
import json
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
HANDLERS = r'<home>\Documents\UFC6-Cheats-source\handlers.json'


def load_names():
    names = {}
    if os.path.exists(HANDLERS):
        names.update({va: name for name, va in json.load(open(HANDLERS)).items()})
    mod = os.path.join(HERE, 'career-log-mod.json')
    if os.path.exists(mod):
        names.update({int(e['offset'], 16): e['name'] for e in json.load(open(mod))['log']})
    starts = sorted(names)
    return lambda va: _name(names, starts, va)


def _name(names, starts, text):
    if not isinstance(text, str) or not text.startswith('0x'):
        return str(text)
    va = int(text, 16)
    i = bisect.bisect_right(starts, va) - 1
    if i < 0 or va - starts[i] > 0x4000:  # ponytail: no function sizes; 16 KB guess, add sizes if names look wrong
        return text
    return '%s+0x%X' % (names[starts[i]], va - starts[i])


def sections(lines):
    out, cur = [], ('start', [])
    for rec in lines:
        if 'marker' in rec:
            out.append(cur)
            cur = ('marker %d' % rec['marker'], [])
        else:
            cur[1].append(rec)
    out.append(cur)
    return out


def show(title, recs, name, out):
    out.append('=' * 20 + ' %s (%d lines)' % (title, len(recs)))
    by_hook = collections.Counter(r.get('h') for r in recs if 'h' in r)
    out.append('hooks: ' + ', '.join('%s %d' % kv for kv in by_hook.most_common()))
    out.append('-- responses')
    for r in recs:
        if r.get('h') == 'response':
            kv = ', '.join('%s=%s' % (a[1], json.dumps(a[2])) for a in r['kv'] if len(a) >= 3)
            out.append('  %s -> %s' % (name(r['handler']), kv))
    out.append('-- calls')
    for r in recs:
        if r.get('h') not in (None, 'response') and 'r' not in r and r.get('n') is None and 'c' in r:
            out.append('  %s%s  from %s' % ('  ' * r.get('d', 0), r['h'], name(r['c'])))
        elif 'r' in r:
            out.append('  %s%s returned %s' % ('  ' * r.get('d', 0), r['h'], r['r']))
    out.append('-- once (first, 10th, 100th... call)')
    for r in recs:
        if r.get('n') is not None:
            out.append('  %-14s n=%-6d %s  %s' % (r['h'], r['n'], name(r['c']), json.dumps(r.get('a'))[:160]))
    tables = [r['table'] for r in recs if 'table' in r]
    if tables:
        out.append('-- tables first seen: %d (bytes in the log)' % len(tables))


def main(argv):
    lines = [json.loads(l) for l in open(argv[0], encoding='utf-8') if l.strip()]
    name = load_names()
    want = int(argv[1]) if len(argv) > 1 else None
    out = []
    for i, (title, recs) in enumerate(sections(lines)):
        if want is None or want == i:
            show(title, recs, name, out)
    print('\n'.join(out))


def test():
    log = [
        {'t': 1, 'th': 5, 'd': 0, 'h': 'Sim.SimFight', 'c': '0x5CE5AB5', 'a': []},
        {'t': 2, 'th': 5, 'd': 1, 'h': 'response', 'handler': '0x5D4A170', 'send': None,
         'kv': [['0x1', 'FIGHTER_ID', 42]]},
        {'t': 3, 'th': 5, 'd': 0, 'h': 'Sim.SimFight', 'r': '0x1', 'ri': 1},
        {'t': 4, 'marker': 1},
        {'t': 5, 'th': 5, 'd': 0, 'h': 'req_get', 'c': '0x5D4AE4F', 'n': 1, 'a': [{'x': '0x1'}, 'SKIP_FIGHT']},
    ]
    secs = sections(log)
    assert [t for t, _ in secs] == ['start', 'marker 1'] and len(secs[0][1]) == 3
    name = lambda va: _name({0x5D4A140: 'get-conversation-info', 0x5CE5AB0: 'CompleteEvent'},
                            [0x5CE5AB0, 0x5D4A140], va)
    out = []
    show('start', secs[0][1], name, out)
    text = '\n'.join(out)
    assert 'get-conversation-info+0x30 -> FIGHTER_ID=42' in text, text
    assert 'Sim.SimFight  from CompleteEvent+0x5' in text and 'returned 0x1' in text, text
    out = []
    show('m', secs[1][1], name, out)
    assert 'SKIP_FIGHT' in '\n'.join(out)
    print('ok')


if __name__ == '__main__':
    test() if sys.argv[1:] == ['--test'] else main(sys.argv[1:])
