# Dumps the career DB schema: table name -> {column index: name}, from the 56C9680(schema, {idx,name}[], n) registrations.
import sys, re, struct, json
import os; sys.path[:0] = [r'<home>\Documents\UFC6-Cheats-source', os.path.dirname(os.path.abspath(__file__))]; import eb, rel
D = eb.load(r'<game>\eboot.bin'); R = rel.load(); v, s, o = eb.SEGS[0]; seg = D[o:o + s]
def leas(lo, hi):
    out = []
    for j in range(lo, hi):
        if seg[j] in (0x48, 0x4c) and seg[j + 1] == 0x8d and (seg[j + 2] & 0xc7) == 0x05:
            out.append((j, (seg[j + 2] >> 3) & 7 | (8 if seg[j] == 0x4c else 0), v + j + 7 + struct.unpack_from('<i', seg, j + 3)[0]))
    return out
S = {}
for m in re.finditer(rb'\xe8', seg):
    i = m.start(); t = v + i + 5 + struct.unpack_from('<i', seg, i + 1)[0]
    if t != 0x56C9680: continue
    win = seg[i - 40:i]; mm = re.search(rb'\xba(.{4})', win, re.S)
    if not mm: continue
    n = struct.unpack('<I', mm.group(1))[0]
    arr = [a for j, r, a in leas(i - 40, i) if r == 6]
    tab = [a for j, r, a in leas(i - 160, i - 10) if r == 6 and eb.cstr(a, 60)]
    if not arr or n > 2000: continue
    a = arr[-1]; cols = {}
    for k in range(n):
        idx = struct.unpack('<Q', eb.rd(a + 16 * k, 8))[0]; nm = R.get(a + 16 * k + 8)
        cols[idx] = eb.cstr(nm, 80) if nm else None
    name = eb.cstr(tab[-1], 60) if tab else '?%X' % (v + i)
    S.setdefault(name, {}).update(cols)
json.dump(S, open('schema.json', 'w'), indent=0, sort_keys=True)
print(len(S), 'tables')
for k in ['ScheduleManager', 'UFCEvent', 'UFCEventFight', 'FightResult', 'CareerFighter', 'Fighter', 'UserFighter', 'CareerUser', 'FighterHistory', 'FighterFightHistory', 'WeightClassRoster', 'Promotion', 'PromotionState', 'RivalryData', 'PresentationConversation', 'PresentationManager', 'SimFightManager', 'FightOffer', 'PendingUFCEventFight', 'FightSetup', 'GameSetupScenario', 'PopularityManager', 'FightHypeReward']:
    print(k, S.get(k))
