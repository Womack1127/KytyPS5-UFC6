# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
# Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

# Builds table.inc for the UFC 6 Cheats tool from the game's own eboot.bin, so no patch byte is typed by hand.
# Usage: python -I gen_table.py "<game folder>\eboot.bin"
# Every window's original bytes are read from the eboot; every edit states the bytes it expects to replace and the
# script stops if the eboot holds something else (another game version).
#
# Sources of the patches: static analysis of eboot.bin 01.006 (2026-11-15), the multi-agent audit of 2026-11-16
# (each patch re-derived and then re-checked by a second reader), and PORTHEON's own launcher source (GPL-2.0) for the
# two fight cheats (fight.json holds its rows, compared with the eboot here).
import sys, json, os, struct
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import eb
eb.load(sys.argv[1])
WMAX = 128

def edit(off, edits):
    on = off
    for o, exp, new in edits:
        assert len(exp) == len(new), o
        assert off[2*o:2*o+len(exp)] == exp, 'eboot differs at +%d: %s, expected %s' % (o, off[2*o:2*o+len(exp)], exp)
        on = on[:2*o] + new + on[2*o+len(new):]
    return on

def win(va, n, edits, imms=(), old=None, keep=0):
    """edits: (offset, expected hex, new hex). imms: offsets of 4-byte values the tool fills in at run time.
    old: the edits an earlier version of the tool used here (its "on" bytes are recognised and replaced).
    keep: 1 = written when switching on, left in place when switching off (a code cave nothing reaches without its hook)."""
    assert n <= WMAX
    off = eb.rd(va, n).hex(); on = edit(off, edits)
    alt = edit(off, old) if old else ''
    assert alt != on
    im = list(imms) + [-1, -1]
    return dict(va=va, off=off, on=on, alt=alt, imm1=im[0], imm2=im[1], keep=keep)

def raw(va, off, on, imms=(), keep=0):
    """a window given as full off/on bytes (from PORTHEON's table): the eboot must hold exactly the off bytes"""
    assert eb.rd(va, len(off)//2).hex() == off and len(off) == len(on) and len(off)//2 <= WMAX, hex(va)
    im = list(imms) + [-1, -1]
    return dict(va=va, off=off, on=on, alt='', imm1=im[0], imm2=im[1], keep=keep)

fight = {n: (va, off, on) for n, va, off, on in json.load(open(os.path.join(HERE, 'fight.json')))}
def hooked(prefix, store2):
    """PORTHEON's getter hook + code cave. The cave holds a practice flag at 1 for fighter slot 0 (store at store2-4 or
    earlier) and slot 1 (the 4-byte store at offset store2). Returns (windows, both, flag global VA)."""
    cva, coff, con = fight[prefix + ': code']; hva, hoff, hon = fight[prefix + ': getter hook']
    both = con[2*store2:2*store2+8]
    assert both in ('89540808', '89540e08'), both                     # mov [rax|rsi + rcx + 8], edx
    # the cave starts by loading the flag object through a rip-relative mov: 48 8B 05|35 disp32
    i = con.index('488b05') if '488b05' in con[:24] else con.index('488b35'); i //= 2
    assert coff[2*i:2*i+2] == 'cc'
    flag = cva + i + 7 + struct.unpack('<i', bytes.fromhex(con[2*i+6:2*i+14]))[0]
    return [raw(cva, coff, con, imms=(store2,), keep=1), raw(hva, hoff, hon)], struct.unpack('<I', bytes.fromhex(both))[0], flag

stam_w, stam_both, stam_flag = hooked('Infinite stamina', 72)
dmg_w, dmg_both, dmg_flag = hooked('No damage', 89)
assert stam_flag == 0xB452958 and dmg_flag == 0xB44E1F0, (hex(stam_flag), hex(dmg_flag))
NOP4 = struct.unpack('<I', bytes.fromhex('0f1f4000'))[0]                # the 4-byte nop that replaces the slot-1 store

T, C, E, F = 0, 1, 2, 3   # groups: Training, Career, Economy, Fight
# (id, name, note, group, param 0 none / 1 money / 2 who, confirmed in the game by the user, windows, both, flag)
CHEATS = [
 ('weekly_points', 'Infinite weekly points', 'Camp points are not used up, also for simulated training.', T, 0, 1, [
    # setter 0x5C55600 writes max(new, 0); the patch writes the old value when the new one is lower
    win(0x5C55735, 24, [(13, '4489e8c1f81fc44278f2f5', '4589ee4585e47e034501e6')]),
    # the simulated training session charges its cost by a direct write (0x5D0F890): sub eax,[cost] -> 6-byte nop
    win(0x5D0FBDF, 30, [(6, '2b8568feffff', '660f1f440000')])]),
 ('peak_fitness', 'Always peak fitness', 'Fitness goes to the top at the next week advance, training or sparring.', T, 0, 1, [
    # the clamp minimum 0x5E74970 jumps to the maximum function 0x5E74950 (2 bytes; safe at any thread position)
    win(0x5E74970, 32, [(0, '488b', 'ebde')], old=[(22, '6b048864c3cc', '6b44882464c3')])]),
 ('top_rating', 'Training always gets rating A', 'Every played drill is stored as the best result, however it went.', T, 0, 1, [
    win(0x5C6079F, 32, [(15, 'e8bd33b6fb', 'b804000000')])]),
 ('sim_sparring', 'Sparring can always be simulated', 'Simulate is offered for every session and pays the grade A reward.', T, 0, 0, [
    # SparringChallengePack::GetGrade 0x5D33CE0 returns 4 (A): CAN_SIMULATE = grade > 0
    win(0x5D33CE0, 32, [(0, '554889e54156', 'b804000000c3')])]),
 ('move_xp', 'Moves level up instantly', 'A move jumps to level 5 the first time you land it in training, sparring or a fight.', T, 0, 1, [
    win(0x5C3BF40, 32, [(0, '554889e54157', 'b801000000c3')]),
    win(0x5D36430, 32, [(0, '554889e54157', 'b801000000c3')])]),
 ('free_attributes', 'Free attribute upgrades', 'Upgrading an attribute does not use evolution points.', C, 0, 1, [
    win(0x5D4CC3E, 32, [(8, '7e', 'eb')]),
    win(0x5D4CD65, 32, [(8, '4129c5', '0f1f00')])]),
 ('free_skills', 'Free skill purchases', 'Buying a skill does not use evolution points.', C, 0, 1, [
    win(0x5D4D20C, 32, [(8, '0f8f8b000000', '660f1f440000')], old=[(8, '0f8f8b000000', '0f1f44000090')]),
    win(0x5D4D262, 32, [(8, '4129c4', '0f1f00')])]),
 ('no_injuries', 'No injuries', 'Fights, sparring, training and social media can no longer injure your fighter.', C, 0, 0, [
    win(0x5CD47A0, 16, [(0, '55', 'c3')]),          # fight / sparring injury events never reach the career
    win(0x5CD3A61, 16, [(5, '84c0', '30c0')]),      # the random injury roll always fails
    win(0x5CD8770, 16, [(0, '55', 'c3')])]),        # a social-media response cannot injure
 ('longevity', 'Longevity never wears', 'Fights and injuries no longer take longevity away.', C, 0, 0, [
    win(0x5CB0230, 24, [(7, '29c1', '6690')]),
    win(0x5C513A0, 24, [(7, '4129c6', '4585f6')])]),
 ('money', 'Money held at an amount', 'Buy or earn anything once: your cash becomes this amount and stays there.', E, 1, 0, [
    win(0x5C569C6, 56, [(5, 'e8a0f4a6ff', 'b800000000'), (46, 'e887f4a6ff', 'b800000000')], imms=(6, 47))]),
 ('hype100', 'Fight hype always 100', 'Hype jumps to 100 the next time anything changes it.', E, 0, 0, [
    win(0x5C4211B, 32, [(19, '0f42c8', '0f1f00'), (25, '85c0', '39c0')], old=[(19, '0f42c8', '0f1f00'), (27, '440f49f1', '4189ce90')])]),
 ('fans_x10', 'Fan gains x10', 'Every gain of fans is ten times bigger. Losses stay as they are.', E, 0, 0, None),
 ('camp_hype_x5', 'Training camp hype x5', 'Hype earned in a training camp counts five times.', E, 0, 0, None),
 ('stamina', 'Infinite stamina', 'Stamina does not drain in fights.', F, 2, 0, stam_w),
 ('no_damage', 'No damage', 'Health does not drop in fights (no knockouts from strikes).', F, 2, 0, dmg_w),
]
# Rows added after v1.3.1 (gear, embargoed fighters, PRIDE match types): public since v1.3.2 (the user). Kept last so the
# older rows keep their registry slots.
LOCAL = [
 ('gpp_unlock', 'Unlock all gear, emotes and taunts', 'Every lockable customization item, emote and taunt counts as owned.', E, 0, 0, [
    # GPP catalog lookup 0x5ED4E80 returns null = "not lockable", so no item is locked or hidden; all 22 callers
    # null-check it (lab\shop-unlock\REPORT.md). mov qword [rdi],0 ; mov rax,rdi ; ret
    win(0x5ED4E80, 32, [(0, '554889e541574156415541', '48c707000000004889f8c3')])]),
 ('embargo', 'Show embargoed fighters', 'Fighters held back for later release appear in fighter select. Switch on before starting the game.', E, 0, 0, [
    # Two filters hide Fury, Joshua, Lesnar, Rutten and Sakuraba: Fighter field 0x38 IsEmbargoed (behind a gate, vcall
    # +0x20) and field 0x51 PatchExpansionInt1, 9999 or 9997 for them against the game's content patch number. About 390
    # other fighters (duplicates, test dummies) share those numbers, so each patch check below lets only IsEmbargoed by.
    # 0x5F93D60 GenerateWeightClasses fills the division lists once and keeps them: switch this on before that happens.
    win(0x5F0F535, 32, [(2, '74', 'eb')]),           # combined lists: test al,al ; je keep -> jmp keep
    # division lists 0x5F0F9B0: read IsEmbargoed whatever the gate says (old: what the first version wrote here)
    win(0x5F0FBFE, 64, [(0, '4885ff', 'eb0d90')], old=[(52, '89c3', '31db')]),
    # skip = other class | id range | embargoed | patch too new  ->  other class | id range | (patch too new & not embargoed)
    win(0x5F0FCB5, 50, [(0, '4139c40f95c04539f57e1be9eb02000066662e0f1f84000000000031c04539f50f8fd50200004108c74408fb0f85c9020000',
                            '4139c40f95c04539f50f9fc180f30120d908c84408f8eb070f1f0031c0ebe70f85d6020000eb0b9090909090909090909090')]),
    # GenerateWeightClasses, fighters that are not DLC: an allow flag from two stubs that return 0 -> r12 = IsEmbargoed
    win(0x5F9449B, 72, [(0, '4c8ba528feffff4189c6498b7c2410488b07ff90a00000004889c74489f6e872b5f8ff85c0741e498b7c2410488b07ff90a00000004889c74489f6e845b5f8ff4189c4eb034531e4',
                            '4189c6488bbd18ffffff4c8bad10ffffffbe38000000e82a9472ff498b7d10418b75184889c2488b0fff9100010000440fb6e0eb1390909090909090909090909090909090909090')]),
    # the same for DLC fighters: an unused read of the id -> r12 = IsEmbargoed - 1 (0 = embargoed, else all ones) ...
    win(0x5F9468D, 44, [(0, 'be31000000', 'be38000000'), (24, 'ff9108010000', 'ff9100010000'),
                        (30, '488bbd18ffffff4c8bb510ffffff', '440fb6e041ffcc488bbd18ffffff')]),
    # ... and the patch number is masked with it: an embargoed fighter counts as patch 0
    win(0x5F94722, 30, [(0, '398510feffff7c16488bbd70feffff488db530feffffe8236872ff0f1f00',
                            '4421e0398510feffff7c13488bbd70feffff488db530feffffe8206872ff')])]),
 ('pride_modes', 'PRIDE match types', 'Adds PRIDE, Vale Tudo and Kickboxing to the match type setting.', E, 0, 0, [
    # the match type list (0x5EBACF0 -> 0x5EBAF60) adds FightTypePride/ValeTudo/Kickboxing only when 0x5E72190(type 0..2)
    # finds its switch on; 0x5E72190 has that one caller. mov al,1 ; ret
    win(0x5E72190, 32, [(0, '488b47', 'b001c3')])]),
]
# the two windows kept byte for byte from the first version (rewritten blocks; cheats.json holds them)
kept = {c['name']: c['windows'] for c in json.load(open(os.path.join(HERE, 'cheats.json')))}
def keep_old(prefix):
    ws = [w for n, w in kept.items() if n.startswith(prefix)]; assert len(ws) == 1
    return [raw(va, off, on) for va, off, on in ws[0]]
extra = {'fans_x10': keep_old('Fan gains'), 'camp_hype_x5': keep_old('Training camp hype')}
# the rows above that restate an old window must give exactly the old bytes
for cid, pre in (('weekly_points', 'Infinite weekly points'), ('top_rating', 'Training sessions always'), ('free_attributes', 'Free attribute upgrades'), ('move_xp', 'Moves level up instantly')):
    new = [c for c in CHEATS if c[0] == cid][0][6]; old = keep_old(pre)
    for o in old:
        m = [w for w in new if w['va'] == o['va']]; assert m and m[0]['off'] == o['off'] and m[0]['on'] == o['on'], (cid, hex(o['va']))

GROUPS = ['Training', 'Career', 'Economy', 'Fight']
out = ['// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6',
       '// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.',
       '// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).', '',
       '/* generated by gen_table.py from eboot.bin 01.006: do not edit by hand */',
       '#define WMAX %d' % WMAX, '#define NGROUPS %d' % len(GROUPS),
       'static const wchar_t *const CGROUP_NAME[NGROUPS] = { %s };' % ', '.join('L"%s"' % g for g in GROUPS),
       'static const Cheat CHEATS[] = {']
spans = []
for cid, name, note, grp, param, sure, ws in CHEATS + LOCAL:
    ws = ws if ws is not None else extra[cid]
    assert 1 <= len(ws) <= 6                         # NWMAX in core.h
    both, flag = (stam_both, stam_flag) if cid == 'stamina' else (dmg_both, dmg_flag) if cid == 'no_damage' else (0, 0)
    for w in ws:
        n = len(w['off']) // 2
        for a, b, other in spans: assert w['va'] + n <= a or b <= w['va'], 'windows overlap: %s and %s' % (cid, other)
        spans.append((w['va'], w['va'] + n, cid))
    out.append('    { "%s", L"%s", L"%s", %d, %d, %d, %d, 0x%08XU, 0x%08XU, 0x%XULL, {' % (cid, name, note, grp, param, sure, len(ws), both, NOP4 if both else 0, flag))
    for w in ws:
        out.append('        { 0x%XULL, "%s", "%s", "%s", %d, %d, %d },' % (w['va'], w['off'], w['on'], w['alt'], w['imm1'], w['imm2'], w['keep']))
    out.append('    } },')
out.append('};')
# the first version stored its ticks as a bit mask in this order
out.append('static const char *const LEGACY_BITS[] = { %s };' % ', '.join('"%s"' % s for s in
           ['weekly_points', 'peak_fitness', 'top_rating', 'free_attributes', 'free_skills', 'fans_x10', 'camp_hype_x5', 'move_xp', 'hype100', 'money', 'stamina']))

# ---- the growth manager and its 195 move slots
ms = json.load(open(os.path.join(HERE, 'move_slots.json'), encoding='utf-8'))
def pairs(va, n):
    r = []
    for i in range(n):
        a, b = struct.unpack('<ii', eb.rd(va + 8 * i, 8)); assert a == i, (hex(va), i, a)
        r.append(b)
    return r
NM = 195
cats = pairs(0x9621EB0, NM); slots = pairs(0x9621790, NM)
assert cats == ms['move_category'] and slots == ms['move_slot_id']
assert eb.rd(0x5C8F213, 7).hex() == '488d05' + struct.pack('<i', 0x9C3FE70 - 0x5C8F21A).hex()      # the constructor stores this vtable
SHOWN = {2: 0, 3: 1, 4: 2, 1: 3, 9: 3, 6: 4, 7: 4, 8: 4, 10: 4, 11: 4, 12: 5}                       # category -> page group
MGROUPS = ['Strikes', 'Takedowns', 'Submissions', 'Clinch', 'Ground', 'Combos']
SUB = {1: 'Clinch', 9: 'Clinch strike', 6: 'Get-up', 7: 'Transition', 8: 'Sweep', 10: 'Ground strike', 11: 'Reversal'}
rows = []
for m in ms['moves']:
    i = m['id']; lab = m['label']
    assert all(32 <= ord(ch) < 127 and ch not in '"\\' for ch in lab), lab
    grp = SHOWN.get(cats[i], -1) if slots[i] >= 0 else -1                # no slot or no category: never shown, never written
    rows.append('    { L"%s", L"%s", %d, %d, %d },' % (lab, SUB.get(cats[i], ''), grp, slots[i], 1 if m['confidence'] >= 0.85 else 0))
anch = ms['runtime']['check']
out += ['#define NMOVES %d' % NM, '#define NSLOTTYPES %d' % len(ms['slot_type_names']), '#define GROWTH_VTABLE 0x9C3FE70ULL',
        '#define GROWTH_CTOR_VA 0x5C8F213ULL', '#define GROWTH_CTOR_BYTES "%s"' % eb.rd(0x5C8F213, 7).hex(),
        '#define NMGROUPS %d' % len(MGROUPS),
        'static const wchar_t *const MGROUP_NAME[NMGROUPS] = { %s };' % ', '.join('L"%s"' % g for g in MGROUPS),
        '/* label, sub-group, page group (-1 = hidden), VisualSlot id, 1 = name is solid */',
        'static const Move MOVES[NMOVES] = {'] + rows + ['};',
        '/* mPropIdxBySlotIds[slot id] must hold these values in a loaded career (proves the object and the name table) */',
        'static const short SLOT_ANCHOR[][2] = { %s };' % ', '.join('{ %s, %d }' % (k, v) for k, v in sorted(anch.items(), key=lambda kv: int(kv[0]))),
        '#define NANCHORS %d' % len(anch)]
open(os.path.join(HERE, 'table.inc'), 'w').write('\n'.join(out) + '\n')
print('table.inc: %d cheats (+%d local only), %d windows, %d moves (%d shown)' % (len(CHEATS), len(LOCAL), len(spans), NM, sum(1 for r in rows if ', -1, ' not in r)))
