# Builds the "Career log" cheat mod (career-log-mod.json) from the hook list below: for each hook it
# reads the function's first whole instructions from the eboot (read-only), at least 5 bytes, and
# refuses ones that can't be moved (rip-relative, branches). Run once per game version.
# Usage: python -I gen_log_hooks.py
import json
import os
import re
import sys

sys.path.insert(0, r'<home>\Documents\UFC6-Cheats-source')
import eb   # noqa: E402
import dis  # noqa: E402

EBOOT = r'<game>\eboot.bin'
HERE = os.path.dirname(os.path.abspath(__file__))
LOG_FILE = os.path.normpath(os.path.join(HERE, '..', 'logs', 'career.jsonl')).replace('\\', '/')

# (eboot VA, name, mode, args, log return). See LOGGING-PLAN.md and re-notes.md.
CHAIN = 'pppp'
HOOKS = [
    # Responses and requests
    (0x56A30B0, 'new_resp', 'resp_open', 'pp', False),
    (0x5A3D90, 'set_int', 'resp_set', 'psi', False),
    (0x4684010, 'set_str', 'resp_set', 'psS', False),
    (0x4676D20, 'set_bool', 'resp_set', 'psi', False),
    (0x56A3490, 'send', 'resp_send', 'ppp', False),
    (0x17C59A0, 'req_get', 'once', 'pS', False),
    (0x17C5B50, 'req_get_key', 'once', 'pS', False),
    # Database
    (0x56BD8E0, 'column', 'once', 'ti', False),
    # Living fight cards: ScheduleManager
    (0x5CE5AB0, 'Schedule.CompleteEvent', '', CHAIN, True),
    (0x5CE5B90, 'Schedule.GenerateFightCard', '', CHAIN, True),
    (0x5CF4360, 'Schedule.GenerateFightCard.impl', '', CHAIN, True),
    (0x5CE5C80, 'Schedule.GenerateUserFightOffer', '', CHAIN, True),
    (0x5CEE670, 'Schedule.GenerateUserFightOffer.impl', '', CHAIN, True),
    (0x5CE5D50, 'Schedule.HasUserAcceptedFightOffer', 'once', CHAIN, True),
    (0x5CE5DE0, 'Schedule.InitializeEvent', '', CHAIN, True),
    (0x5CF9B10, 'Schedule.InitializeEvent.a', '', CHAIN, True),
    (0x5CFA1D0, 'Schedule.InitializeEvent.b', 'once', CHAIN, True),
    (0x5CE5E70, 'Schedule.IsCurrentEventComplete', 'once', CHAIN, True),
    (0x5CE5F00, 'Schedule.ScheduleUFCEvents', '', CHAIN, True),
    (0x5CF6990, 'Schedule.ScheduleUFCEvents.impl', '', CHAIN, True),
    # FightManager
    (0x5CBF110, 'Fight.CompleteFight', '', CHAIN, True),
    (0x5CC87D0, 'Fight.CompleteFight.impl', '', CHAIN, True),
    (0x5CBF1B0, 'Fight.CompleteUFCEvent', '', CHAIN, True),
    (0x5CBF310, 'Fight.DetermineFightNightAwards', '', CHAIN, True),
    (0x5CBF510, 'Fight.PostGenerateFightCard', '', CHAIN, True),
    (0x5CC89A0, 'Fight.PostGenerateFightCard.impl', '', CHAIN, True),
    # Result chain
    (0x5CC8C50, 'Result.apply', '', CHAIN, True),
    (0x5CC4360, 'Result.5CC4360', '', CHAIN, True),
    (0x5CC8F90, 'Result.5CC8F90', '', CHAIN, True),
    (0x5CB7ED0, 'Result.5CB7ED0', '', CHAIN, True),
    (0x5BFEDE0, 'Result.5BFEDE0', '', CHAIN, True),
    # SimFightManager
    (0x5CFD390, 'Sim.SimFight', '', CHAIN, True),
    (0x5CC9DB0, 'Sim.FightResult', '', CHAIN, True),
    (0x5CFD800, 'Sim.StatSim', '', CHAIN, True),
    # Fight setup and post-fight
    (0x5C37FF0, 'fight:setup-fight', '', CHAIN, True),
    (0x5C3A300, 'fight:setup-fight.impl', '', CHAIN, True),
    (0x5C3A540, 'gym:setup-fight', '', CHAIN, True),
    (0x5D44420, 'update-global-database-fighters', '', CHAIN, True),
    (0x5DF80A0, 'datacat_publish', 'once', 'pSSS', False),
    # Press conference and PR
    (0x5D4AE00, 'update-by-socialmedia-response', '', CHAIN, True),
    (0x5D4C260, 'store-response', '', CHAIN, True),
    (0x5D4A140, 'get-conversation-info', '', CHAIN, True),
    (0x1E70E90, 'PressConference_NIS_Trigger', '', CHAIN, True),
    (0x5C6EDA0, 'casino-press-conference.a', '', CHAIN, True),
    (0x5C73F90, 'casino-press-conference.b', '', CHAIN, True),
    (0x60B5BC0, 'presentation-register', '', CHAIN, True),
]

RIP = re.compile(r'\[[0-9A-F]+h')  # dis.py prints rip-relative operands as absolute addresses
BRANCH = re.compile(r'^(j\w*|call|ret\w*|loop\w*|int3|ud2)\b')


def moved_bytes(va):
    lines = dis.dis(va, 48)
    addrs = [int(l[:8], 16) for l in lines]
    for k, l in enumerate(lines[:-1]):
        text = l[10:].strip()
        if RIP.search(text) or BRANCH.match(text):
            return None, 'instruction %r at 0x%X can not be moved' % (text, addrs[k])
        if addrs[k + 1] - va >= 5:
            return eb.rd(va, addrs[k + 1] - va), None
    return None, 'no 5 bytes of movable instructions'


def main():
    eb.load(EBOOT)
    log = []
    for va, name, mode, args, ret in HOOKS:
        moved, why = moved_bytes(va)
        if moved is None:
            print('SKIP %-40s 0x%X: %s' % (name, va, why))
            continue
        entry = {'offset': '0x%X' % va, 'off': moved.hex().upper(), 'name': name, 'args': args}
        if mode:
            entry['mode'] = mode
        if ret:
            entry['ret'] = True
        log.append(entry)
        print('ok   %-40s 0x%X  %2d bytes' % (name, va, len(moved)))
    mod = {'name': 'Career log (research, read-only hooks)', 'type': 'checkbox', 'enabled': False,
           'memory': [], 'log_file': LOG_FILE, 'log': log}
    with open(os.path.join(HERE, 'career-log-mod.json'), 'w') as f:
        json.dump(mod, f, indent=1)
    print('%d of %d hooks written to career-log-mod.json' % (len(log), len(HOOKS)))


if __name__ == '__main__':
    main()
