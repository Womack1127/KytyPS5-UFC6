# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""The launcher's languages: one tool for translators and for the code (see README.md).

  python3 -I lang.py ko.txt      check a language file: missing, extra, placeholders, same as English, too long
  python3 -I lang.py --update    after a text in the launcher or in a language file changed: collects the English texts
                                 from the source into texts.txt, gives every language file the new ones, makes the tables
  python3 -I lang.py --verify    changes nothing; fails when --update was forgotten or a translation is broken
  python3 -I lang.py --sources   lists texts in the source that are neither translatable nor known to stay English
                                 (--sources --warn: a warning on GitHub, never a failure)
  python3 -I lang.py --count     how many texts and words there are, and how far each language is

Exit code: 0 = fine, 1 = something is wrong, 2 = nothing is wrong, but texts are missing (or left over)."""
import os, re, sys, unicodedata
from collections import OrderedDict

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.dirname(HERE)
NOTICE = ('KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6',
          'Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.')

# ---------------------------------------------------------------- reading the source
TOKEN = re.compile(r'/\*.*?\*/|//[^\n]*|^[ \t]*\#(?:\\\n|[^\n])*|L?"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\])*\'|[A-Za-z_]\w*|\d[\w.]*|\s+|.', re.S | re.M)
NAME = re.compile(r'[A-Za-z_]\w*$')

def unescape(body):
    """the text a C wide literal stands for (its body, without quotes)"""
    out = []; i = 0
    while i < len(body):
        c = body[i]
        if c != '\\': out.append(c); i += 1; continue
        d = body[i + 1]
        if d == 'x':
            m = re.compile(r'[0-9A-Fa-f]+').match(body, i + 2)
            out.append(chr(int(m.group(0), 16))); i = m.end()
        elif d == 'u': out.append(chr(int(body[i + 2:i + 6], 16))); i += 6
        else: out.append({'n': '\n', 'r': '\r', 't': '\t', '0': '\0'}.get(d, d)); i += 2
    return ''.join(out)

def read(name, folder=SRC):
    with open(os.path.join(folder, name), encoding='utf-8') as f: return f.read()

def macros():
    out = {}
    for name in ('brand.h', 'launch.h', 'core.h', 'lang.h', 'core.c', 'launch.c', 'ui.cpp'):
        for m in re.finditer(r'^[ \t]*#[ \t]*define[ \t]+(\w+)((?:\\\n|[^\n])*)', read(name), re.M):   # also with arguments, several pieces, several lines
            text = re.findall(r'L"((?:\\.|[^"\\])*)"', re.sub(r'/\*.*?\*/', '', m.group(2)))
            if text: out[m.group(1)] = unescape(''.join(text))
    return out

# functions that put a text on the screen or together for it, and Windows' functions for narrow (8-bit) texts of the same kind
SHOWS = set('Text Para Button PlayButton Pill BadgeL Segmented CenterNote Say Toast MenuAdd Tr _snwprintf swprintf wsprintfW lstrcpynW WEAK'.split())
NARROW = re.compile(r'(MessageBox(Ex|Indirect)?|SetWindowText|SetDlgItemText|DrawText(Ex)?|(Ext|Tabbed|Poly)?TextOut|AppendMenu|InsertMenu(Item)?|ModifyMenu|CreateWindow(Ex)?|CreateDialog\w*|wsprintf)A$')

class Lit:   # one wide text in the source, literals that follow each other joined
    def __init__(s, file, line, func, var, table, calls, path, text): s.file, s.line, s.func, s.var, s.table, s.calls, s.path, s.text = file, line, func, var, table, calls, path, text

def literals(name, macro):
    """every wide literal of a source file, with the function or table it stands in and the calls around it"""
    src = read(name); out = []; stack = []; func = table = ''; marked = False; head = ''; prev = ''; line = 1; last = None; depth = 0
    for m in TOKEN.finditer(src):
        t = m.group(0); at = line; line += t.count('\n')
        if t.isspace() or t.startswith('//') or t.lstrip(' \t').startswith('#'): continue
        if t.startswith('/*'):
            if t[2:].strip().startswith('tr') and prev == '{' and stack: stack[-1][2] = True; marked = True
            continue
        if t.startswith('L"') or (t in macro and any(e[0] == '(' and e[1] == 'Tr' for e in stack)):
            text = unescape(t[2:-1]) if t.startswith('L"') else macro[t]
            if last is not None and prev == 'literal': last.text += text
            else:
                last = Lit(name, at, func, table if any(e[0] == '{' for e in stack[1 if func else 0:]) else '', table if any(e[2] for e in stack) else '', [e[1] for e in stack if e[0] == '(' and e[1]],
                           [e[3] for e in stack if e[0] == '{'], text)
                out.append(last)
            prev = 'literal'; continue
        calls = [e[1] for e in stack if e[0] == '(' and e[1]]
        # a text behind a name (#define) counts where the name is used; a narrow text or function cannot show another language
        shown = macro[t] if t in macro else 'narrow text: ' + unescape(t[1:-1]) if t[0] == '"' and calls and calls[-1] in SHOWS else \
                'narrow function: ' + t if NARROW.match(t) else None
        if shown: out.append(Lit(name, at, func, '', '', calls, [], shown))
        if t in '({':
            call = prev if t == '(' and NAME.match(prev) and prev not in ('if', 'while', 'for', 'return', 'switch', 'sizeof') else ''
            if t == '{':
                if depth == 0:
                    if prev == ')': func = head
                    table = ''
                if prev == '=': table = left
                depth += 1
            elif depth == 0 and call and not any(e[0] == '(' for e in stack): head = call
            stack.append([t, call, False, 0])
        elif t in ')}':
            if stack: stack.pop()
            if t == '}':
                depth -= 1
                if depth == 0: func = ''
        elif t == ',' and stack: stack[-1][3] += 1
        elif t in (';',): left = ''
        if NAME.match(t) and prev != '[' and t not in ('const', 'static'): left = t if prev not in ('[',) else left
        prev = t
    return out

# where a function's texts appear
PLACES = {
    'PagePlay': 'Home page', 'DrawSettingRow': 'Settings, a row', 'PageSettings': 'Settings page', 'LangRow': 'Settings > Display, first row',
    'StateText': 'Cheats pages, state of a cheat', 'CtlRow': 'Controls page, a row', 'CtlCard': 'Controls page', 'PageControls': 'Controls page',
    'CtlKeyDown': 'Controls page, message after a wrong key', 'ShowPadMenu': 'Controls page, list of controller buttons', 'PageCheats': 'Cheats pages',
    'PageMoves': 'Cheats > Moves page', 'MoveName': 'Cheats > Moves page, name of a move', 'Chrome': 'Frame of the window (sidebar, top, bottom line)', 'PickZarFile': 'Windows file window',
    'NvBusyText': 'Button while NVIDIA files are fetched', 'RefreshPaths': 'Demo only', 'OptText': 'Values in the "Auto for my PC" message',
    'StartUpdate': 'Message box: update', 'OfferUpdate': 'Title of the message box: a new version is there', 'OfferNvFiles': "Message box: NVIDIA's files are still coming",
    'WeakPcText': 'Message box at PLAY: the PC is too weak', 'Click': 'Message box', 'AutoText': 'Message box: Auto for my PC', 'AutoForPc': 'Title of the message box Auto for my PC',
    'UpdateText': 'Message box: a new version is there', 'NvFilesText': "Message box: NVIDIA's files are missing", 'AfterCrashText': 'Message box at PLAY after a crash',
    'MakeReport': 'Message box: Report a problem', 'ReportAskText': 'Message box: Report a problem', 'Proc': 'Message box', 'CrashText': 'Message box after a crash',
    'TryRow': 'Settings > Advanced, the row about speed-ups in testing (test versions)',
    'ShowGpuMenu': 'Settings > Display > GPU adapter', 'AutoReportRow': 'Settings > Advanced, the row about reports (test versions)',
    'AskText': 'Question of a test version (first start, the row in Settings, or PLAY without a yes): may it send reports? The text', 'AskCard': 'Question of a test version: may it send reports? The headline',
    'AskButtons': 'Question of a test version: may it send reports? A button under it', 'LaunchWeakPc': 'Message box at PLAY, one line of the list of weak parts',
    'LaunchValidatePaths': 'Settings > Advanced (badge beside a folder) and Home page (red box)', 'LaunchFormatSummaryRan': 'Home page, the line under UFC 6',
    'LaunchFpsLabel': 'Home page, the line under UFC 6', 'LaunchUpscalerName': 'Settings > Graphics > Upscaling, when PS5 Pro mode is not used',
    'LaunchKeyLabel': 'Controls page, name of a key', 'LaunchLastStartText': 'Home page, small line in the big picture', 'LaunchStart': 'Home page, message after PLAY',
    'LaunchExitReason': 'After a crash: why the game closed', 'CrashReason': 'After a crash: why the game closed', 'LaunchCrashAdvice': 'After a crash: what to try next',
    'LaunchSelfExitText': 'Home page: why the game closed', 'LaunchMakeReport': 'Home page, message after Report a problem',
    'Toast': 'Short message at the bottom right', 'LTAB_NAME': 'Name of a settings tab', 'LPRESET_NAME': 'Name of a graphics preset (button)',
    'LLANG_NAME': "Settings > Game > Console language, a language of the game. Keep the number", 'RISK_STEPS': 'After a crash: what to try next',
    'LCGROUP_NAME': 'Controls page, title of a group', 'LCTLS': 'Controls page, a button of the PS5 controller', 'LPADIN': "Controls page, a button of the player's controller",
    'LMOUSESPEED_NAME': 'Controls page, mouse speed (button)', 'WHO': 'Cheats pages, who a cheat is for (button)', 'TITLES': 'Title of a Windows folder window',
    'PLAB': 'Settings > Advanced, name of a folder', 'WHY': "Message box: NVIDIA's files could not be fetched, the reason", 'tabs': 'Controls page (button)',
    'CGROUP_NAME': 'Sidebar and page title, a group of cheats', 'MGROUP_NAME': 'Cheats > Moves page, a group of moves' }
TABS = {'LTAB_DISPLAY': 'Display', 'LTAB_GRAPHICS': 'Graphics', 'LTAB_AUDIO': 'Audio', 'LTAB_CONTROLS': 'Controls', 'LTAB_GAME': 'Game', 'LTAB_ADVANCED': 'Advanced'}
KINDS = {'Button': 'button', 'PlayButton': 'big button', 'BadgeL': 'badge', 'Pill': 'badge', 'CenterNote': 'message on the page'}
# texts of the developer build alone (the public build never shows them): they stay English
DEVELOPER = {'engine', 'x20'}
# a move whose name is made of parts (ui.cpp, MoveName): only the parts are translated
MOVE_PARTS = re.compile(r'(Strike|Takedown|Clinch entry|Strike RT input slot|Submission RT input slot) ([XYABLRT+]+|\d+)( \(hold\))?( #\d)?$')

def options():
    """LOPTS: [(id, tab, name, help, cost, [choices])]"""
    src = read('launch.c'); a = src.index('LOPTS[NLOPTS] = {'); body = src[a:src.index('\n};', a)]; out = []
    for m in re.finditer(r'\{ "(\w+)", L"((?:\\.|[^"\\])*)",(.*?)(?=\n    \{ "|\Z)', re.sub(r'/\*.*?\*/', '', body), re.S):
        rest = m.group(3); tab = re.search(r'LTAB_\w+', rest); head = rest[:tab.start()]; tail = rest[tab.end():]
        lit = [unescape(x) for x in re.findall(r'L"((?:\\.|[^"\\])*)"', head)]
        out.append((m.group(1), TABS[tab.group(0)], unescape(m.group(2)), lit[0], lit[1] if len(lit) > 1 else '',
                    [unescape(x) for x in re.findall(r'L"((?:\\.|[^"\\])*)"', tail)]))
    return out

def cheats():
    src = read('table.inc'); out = [[], [], [], []]
    a = src.index('CGROUP_NAME[NGROUPS]'); out[0] = [unescape(x) for x in re.findall(r'L"((?:\\.|[^"\\])*)"', src[a:src.index(';', a)])]
    a = src.index('CHEATS[] = {'); body = src[a:src.index('\n};', a)]
    out[1] = [(unescape(x), unescape(y), int(g)) for x, y, g in re.findall(r'^    \{ "\w+", L"((?:\\.|[^"\\])*)", L"((?:\\.|[^"\\])*)", (\d)', body, re.M)]
    a = src.index('MGROUP_NAME[NMGROUPS]'); out[2] = [unescape(x) for x in re.findall(r'L"((?:\\.|[^"\\])*)"', src[a:src.index(';', a)])]
    a = src.index('MOVES[NMOVES] = {'); body = src[a:src.index('\n};', a)]
    out[3] = [(unescape(x), unescape(y), int(g)) for x, y, g in re.findall(r'^    \{ L"((?:\\.|[^"\\])*)", L"((?:\\.|[^"\\])*)", (-?\d+)', body, re.M)]
    return out

def kept():
    """kept.txt: (texts that stay English on screen, patterns of texts that never reach it)"""
    screen, inside, where = [], [], None
    for n, l in enumerate(read('kept.txt', HERE).split('\n'), 1):
        if not l.strip() or l.startswith('#'): continue
        if l.strip() in ('[screen]', '[inside]'): where = screen if l.strip() == '[screen]' else inside; continue
        text, sep, why = l.partition('  ==  ')
        if not sep or not why.strip(): sys.exit('kept.txt:%d: "text  ==  reason" expected' % n)
        where.append((value(text.strip()) if where is screen else text, why.strip()))   # a pattern can begin with a space
    return screen, inside

def wordless(text): return not re.search('[A-Za-z]{2}', re.sub(HOLE, '', text))

def collect():
    """(translatable texts in the order of the screens: text -> list of places, texts nobody sorted)"""
    texts = OrderedDict(); loose = []; macro = macros()
    screen, inside = kept(); keep = {t for t, _ in screen}; hidden = [(f, re.compile(p + r'\Z', re.S)) for f, p in ((x[0].split(': ', 1) if ': ' in x[0] else ('', x[0])) for x in inside)]
    def add(text, place):
        if wordless(text) or text in keep: return
        at = texts.setdefault(text, [])
        if place not in at: at.append(place)
    lits = [l for f in ('ui.cpp', 'launch.c', 'core.c') for l in literals(f, macro)]
    lits = [l for l in lits if not l.func.startswith('Tour')]          # tests
    for l in lits:
        if l.table == 'LTAB_NAME': add(l.text, PLACES['LTAB_NAME'])
    for id_, tab, name, note, cost, vals in options():
        if id_ in DEVELOPER: continue
        at = 'Settings > %s > %s' % (tab, name)
        add(name, 'Settings > %s, name of a setting' % tab); add(note, at + ', help text'); add(cost, at + ', badge')
        for v in vals: add(v, at + ', a choice (button; %d share the row)' % len(vals))
    done = {'LTAB_NAME', 'LOPTS'}
    for l in lits:
        if l.table in done and l.table: continue
        if l.table: 
            if l.table in ('NICE', 'PART') and l.path[-1] % 2 == 0: continue     # pairs: what the code looks for, then what the page shows
            if l.table in ('LCTLS', 'LPADIN') and l.path[-1] > (1 if l.table == 'LCTLS' else 2): continue   # the default key
            place = PLACES['LaunchKeyLabel'] if l.table == 'NICE' else PLACES.get(l.table) or PLACES.get(l.func) or l.table
            add(l.text, place); continue
        if l.calls and l.calls[-1] == 'Tr':
            outer = l.calls[-2] if len(l.calls) > 1 else ''
            place = PLACES['Toast'] if outer == 'Toast' else PLACES.get(l.func, l.func)
            add(l.text, place + (', ' + KINDS[outer] if outer in KINDS else '')); continue
        if wordless(l.text) or l.text in keep: continue
        if l.var in INSIDE_TABLE or any(p.match(l.text) and (not f or re.match(f + r'\Z', l.func) or re.match(f + r'\Z', l.var)) for f, p in hidden) or (l.calls and l.calls[-1] in INSIDE) or l.func in INSIDE_FUNC: continue
        loose.append(l)
    groups, cheat, mgroups, moves = cheats()
    for g in groups: add(g, PLACES['CGROUP_NAME'])
    for name, note, g in cheat: add(name, 'Cheats > %s, name of a cheat' % groups[g]); add(note, 'Cheats > %s > %s, help text' % (groups[g], name))
    for g in mgroups: add(g, PLACES['MGROUP_NAME'])
    for label, sub, g in moves:
        if g < 0: continue
        if not MOVE_PARTS.match(label): add(label, PLACES['MoveName'])
        add(sub, 'Cheats > Moves page, kind of a move (small, beside its name)')
    return texts, loose

# calls and functions whose texts are never shown: file names, settings, the report, the game's command line, tests
INSIDE = set('''Env RegReadDword RegReadStr RegWriteDword RegWriteStr RegGetValueW RegSetKeyValueW RegPut RegGet KeyName JoinPath GetProcAddress wcsstr wcscmp
    wcsncmp _wcsicmp _wcsnicmp _wfopen ShellExecuteW BufF MkFont GetModuleHandleW GetEnvironmentVariableW DirExists ControlsArg LaunchKeyAssign CtlBind
    CreateMutexW FindWindowW SiblingOfDlss SetEnvironmentVariableW'''.split())
# Whole functions: only the tests, and what the developer build alone shows. Everything else is sorted text by text (kept.txt), so that a
# message for the player is found in any function, also in one that otherwise has file names or report lines.
INSIDE_FUNC = set('''LaunchSelfTest CoreSelfTest UiLangScreenTest AskScreenTest GateRun GateScreenTest TryScreenTest UiLangSelfTest KoreanLinesTest ReportScreenTest OneReport ReadAll Unmarked MakePages FakeTar SelfTestHitches SelfTestMeasure SelfTestFrames SelfTestWipe
    BaseUpscaleStarts NameScreenTest SelfTestName NamePassed WinPowerStarts SelfTestWinPower TwoPlayersStarts SelfTestTwoPlayers TwoPlayersScreenTest SwitchRow SelfTestBaseUpscale DemoData
    BleTestWorker StartBleTestDialog BuildX20CommandLine X20Start X20RunBleTest X20GetStatus'''.split())
INSIDE_TABLE = set('g_type PATH_REG_KEYS SL_FILES PRESENT_NAMES ON SET EXTRA_LOG TOUR_DATA'.split())

# ---------------------------------------------------------------- the text files
def quote(text):
    text = text.replace('\\', '\\\\').replace('\n', '\\n')
    return '"%s"' % text if text != text.strip() or (text[:1] == '"' and text[-1:] == '"') else text

def value(s):
    if len(s) > 1 and s[0] == '"' and s[-1] == '"': s = s[1:-1]
    return re.sub(r'\\(.)', lambda m: '\n' if m.group(1) == 'n' else m.group(1), s)

def parse(path):
    """a text file: (head fields, OrderedDict text -> [translation, notes, 1 = "to: =", English on purpose], problems)"""
    head = {}; out = OrderedDict(); bad = []; en = None; notes = []
    with open(path, encoding='utf-8-sig') as f: lines = f.read().split('\n')
    for n, l in enumerate(lines, 1):
        l = l.rstrip()
        m = re.match(r'(language|name|windows|font|sample):\s*(.*)$', l)
        if m and not out and en is None: head[m.group(1)] = m.group(2); continue
        if l.startswith('note:'): notes.append(l[5:].strip()); continue
        if not l or l.startswith('#') or l.startswith('at:') or l.startswith('['): continue
        if l.startswith('en:'):
            en = value(l[3:].strip())
            if en in out: bad.append('line %d: this English text was there before: %s' % (n, quote(en)))
            out[en] = ['', notes, 0]; notes = []
        elif l.startswith('to:') and en is not None: out[en][0] = l[3:].strip()
        else: bad.append('line %d: neither "en:" nor "to:": %s' % (n, l[:60]))
    for e, v in out.items(): v[2] = v[0] == '='; v[0] = e if v[2] else value(v[0])
    return head, out, bad

HOLE = r'%(?:%|[-+ #0]*[\d.*]*(?:hh|h|ll|l|L|q|j|z|t)?[diouxXeEfgGcCsSp])'
def holes(s): return re.findall(HOLE, s)

BLANK = set('\u00ad\u115f\u1160\u200b\u200c\u200d\u200e\u200f\u2060\u2800\u3164\ufeff\uffa0')   # letters that show nothing
def visible(s): return any(not c.isspace() and c not in BLANK and unicodedata.category(c)[0] in 'LNPS' for c in s)

def broken(en, to):
    """why this translation cannot be used (the launcher then shows the English), or None"""
    if not visible(to): return 'only spaces or invisible letters'
    if any(c < ' ' and c != '\n' for c in to): return 'a tab or another control letter'
    if edges(en) != edges(to): return 'the spaces or new lines at the ends are not the same as in English'
    if '%' not in en: return 'has a % sign, and the English text has none' if '%' in to else None
    a = holes(en)
    if a:
        if a != holes(to): return 'placeholders: English %s, here %s' % (' '.join(a), ' '.join(holes(to)) or 'none')
        if '%' in re.sub(HOLE, '', to): return 'a single % sign: write %%'
    if len(to) > 2 * len(en) + 40: return 'far too long for the launcher (%d characters, English %d)' % (len(to), len(en))
    return None

def edges(s): return re.match(r'\s*', s).group(0), re.search(r'\s*$', s).group(0)
def cells(s): return sum(2 if unicodedata.east_asian_width(c) in 'WF' else 1 for c in s)
def units(s): b = s.encode('utf-16-le', 'surrogatepass'); return [b[i] | b[i + 1] << 8 for i in range(0, len(b), 2)]

def write(path, text, check, notes=False):
    """notes = the notes and places in this file are copies: when only they are old, --verify has nothing to complain about"""
    old = None
    if os.path.exists(path):
        with open(path, encoding='utf-8') as f: old = f.read()
    if old == text: return False
    if check and notes and old and [re.sub(r'^# (at|note):.*\n', '', x, flags=re.M) for x in (old, text)] == [re.sub(r'^# (at|note):.*\n', '', text, flags=re.M)] * 2: return False
    if not check:
        with open(path, 'w', encoding='utf-8', newline='\n') as f: f.write(text)
    return True

def literal(s):
    """a C wide literal in plain ASCII. A letter that could belong to the \\x escape before it starts a new literal."""
    out = ['L"']; esc = False; n = 0
    for u in units(s):
        c = chr(u)
        if n > 400: out.append('" L"'); n = 0; esc = False
        if 32 <= u < 127:
            if esc and c in '0123456789abcdefABCDEF': out.append('" L"')
            out.append({'"': '\\"', '\\': '\\\\', '?': '\\?'}.get(c, c)); esc = False
        elif c == '\n': out.append('\\n'); esc = False
        else: out.append('\\x%04X' % u); esc = True
        n += 1
    return ''.join(out) + '"'

def languages():
    return re.findall(r'^#include "([\w-]+)\.inc"', read('languages.inc', HERE), re.M)

LANG_HEAD = '''# %s
# %s
#
# The launcher in: %s. How to translate: README.md and GLOSSARY.md in this folder. Check: python3 -I lang.py %s
# "en:" is the English text and stays as it is. Write the translation behind "to:"; an empty one shows the English text,
# "to: =" keeps the English on purpose. \\n is a new line, \\\\ is one backslash. Spaces at the ends count: such a text is in quotes.
# The lines "# at:" (where it appears) and "# note:" are filled in from texts.txt.

language: %s
name: %s
windows: %s
font: %s
'''

GONE = '# ---- No longer in the launcher. Perhaps a text above is one of these, slightly changed. Delete them when done.'

def lang_text(code, head, have, texts, notes, old=''):
    out = [LANG_HEAD % (NOTICE + (head['name'], code + '.txt', code, head['name'], head['windows'], head.get('font', '')))]
    for en, at in texts.items():
        out.append('')
        out += ['# at: ' + a for a in at[:4]] + ['# note: ' + x for x in notes.get(en, [])]
        to, keep = (have[en][0], have[en][2]) if en in have else ('', 0)
        out += ['en: ' + quote(en), 'to: ' + ('=' if keep else quote(to))]
        out[-1] = out[-1].rstrip()
    gone = [(en, v[0]) for en, v in have.items() if en not in texts and v[0]]
    was = old[old.index(GONE) + len(GONE):].rstrip() if GONE in old else ''    # what earlier updates put there stays
    if gone or was: out += ['', GONE + was]
    for en, to in gone: out += ['#', '#   was en: ' + quote(en), '#   was to: ' + quote(to)]
    return '\n'.join(out) + '\n'

TEXTS_HEAD = '''# %s
# %s
#
# Every English text of the launcher that is translated, in the order of its pages. Made by: python3 -I lang.py --update
# Only the "note:" lines are written by hand; they stay. "at:" says where the text appears.

''' % NOTICE

def texts_text(texts, notes):
    out = [TEXTS_HEAD]
    for en, at in texts.items():
        out += ['at: ' + a for a in at] + ['note: ' + x for x in notes.get(en, [])] + ['en: ' + quote(en), '']
    return '\n'.join(out)

INC_HEAD = '// %s\n// %s\n\n/* made by lang.py from %s: do not edit by hand */\n'

def texts_table(texts, screen):
    out = [INC_HEAD % (NOTICE + ('the source code and kept.txt',)), 'static const wchar_t *const LANG_TEXTS[] = {   /* every translatable text, sorted */\n']
    out += ['    %s,\n' % literal(t) for t in sorted(texts, key=units)]
    out += ['};\nstatic const wchar_t *const LANG_KEPT[] = {   /* on screen, and English in every language (kept.txt says why); longest first */\n']
    out += ['    %s,\n' % literal(t) for t, _ in sorted(screen, key=lambda x: -len(x[0]))]
    return ''.join(out) + '};\n'

def lang_table(code, head, have, texts):
    use = {en: v[0] for en, v in have.items() if v[0] and en in texts and not broken(en, v[0])}
    c = code.replace('-', '_'); order = sorted(use, key=units)
    best = max(use, key=lambda e: (len({x for x in units(use[e]) if x > 126}), e)) if use else None
    out = [INC_HEAD % (NOTICE + (code + '.txt',)), '#ifdef LANG_LIST\n']
    out += ['    { L"%s", %s, %s, %s, LANG_TEXT_%s, %s, %s, LANG_CODES_%s, LANG_SETTINGS_%s },\n' % (code, literal(head['name']), literal(head.get('font', '')), head['windows'], c,
            '(int)(sizeof LANG_TEXT_%s / sizeof LANG_TEXT_%s[0])' % (c, c) if use else '0', literal(best) if best else 'NULL', c, c)]
    out += ['#else\nstatic const LangText LANG_TEXT_%s[] = {\n' % c]
    out += ['    { %s, %s },\n' % (literal(en), literal(use[en])) for en in order] or ['    { L"", L"" },\n']
    out += ['};\nstatic const unsigned short LANG_CODES_%s[] = {   /* the longest row of letters of its own, as numbers: the self-test compares */\n    ' % c]
    nums = lambda t: ''.join('0x%04X, ' % u for u in units(t)) + '0'
    out += [nums(use[best] if best else '') + '\n};\nstatic const unsigned short LANG_SETTINGS_%s[] = { %s };   /* "Settings" */\n#endif\n' % (c, nums(use.get('Settings', '')))]
    return ''.join(out)

def update(check):
    texts, loose = collect(); screen, _ = kept(); changed = []; bad = []
    path = os.path.join(HERE, 'texts.txt'); notes = {}
    if os.path.exists(path): notes = {en: v[1] for en, v in parse(path)[1].items() if v[1]}
    if write(path, texts_text(texts, notes), check): changed.append('texts.txt')
    if write(os.path.join(HERE, 'texts.inc'), texts_table(texts, screen), check): changed.append('texts.inc')
    for code in languages():
        path = os.path.join(HERE, code + '.txt')
        head, have, wrong = parse(path)
        for k in ('language', 'name', 'windows'):
            if not head.get(k): sys.exit('%s.txt: no "%s:" line at the top' % (code, k))
        bad += ['%s.txt: %s' % (code, w) for w in wrong]
        bad += ['%s.txt: %s\n    en: %s\n    to: %s' % (code, why, quote(en), quote(v[0])) for en, v in have.items() if v[0] for why in [broken(en, v[0])] if why]
        if write(path, lang_text(code, head, have, texts, notes, read(code + '.txt', HERE)), check, True): changed.append(code + '.txt')
        if write(os.path.join(HERE, code + '.inc'), lang_table(code, head, have, texts), check): changed.append(code + '.inc')
    for b in bad: print(b)
    if check and changed: print('Not up to date: %s. Run: python3 -I lang.py --update' % ', '.join(changed))
    elif not check: print('Changed: %s' % (', '.join(changed) or 'nothing'))
    if loose: print('%d texts in the source are neither translatable nor known to stay English: python3 -I lang.py --sources' % len(loose))
    return 1 if bad or (check and changed) else 0

# ---------------------------------------------------------------- the check for a translator
NAMES = re.compile(r'\b[\w.*-]+\.(?:bin|dll|json|zip|txt|exe|zar|com)\b|\bPS5 Pro\b|\bDLSS\b|\bFSR\b|\bDLAA\b|\bNVIDIA\b|\bAMD\b|\bUFC [56]\b|\bGitHub\b|\bRTX [\d/]+|\bMFG Unlocker\b'
                   r'|\bDualSense\b|\bVulkan\b|\bParsectagon\b|\bDiscord\b|\bReflex\b|\bStreamline\b|\bHDR10\b|\bFXAA\b|\bVSync\b|\bKYTY_\w+|\b\d{3,}p\b|\bF\d{1,2}\b|--[\w-]+|\b_\w+')

def check(path):
    code = os.path.splitext(os.path.basename(path))[0]
    texts = collect()[0]; head, have, wrong = parse(path)
    err = list(wrong); missing = [e for e in texts if not have.get(e, [''])[0]]; extra = [e for e in have if e not in texts]
    same, keep, long, lost, names = [], [], [], [], []
    titles = [o[2] for o in options() if o[0] not in DEVELOPER and len(o[2]) > 8]
    alike = []
    for id_, tab, name, note, cost, vals in options():
        if id_ in DEVELOPER: continue
        said = {}
        for x in vals: said.setdefault(have[x][0].strip() if x in have and have[x][0] else x, []).append(x)
        alike += ['%s > %s: %s are all "%s"' % (tab, name, ', '.join(quote(x) for x in xs), to) for to, xs in said.items() if len(xs) > 1]
    for en, v in have.items():
        to = v[0]
        if not to or en not in texts: continue
        why = broken(en, to)
        if why: err.append('%s\n    en: %s\n    to: %s' % (why, quote(en), quote(to)))
        if v[2]: keep.append(en)
        elif to == en: same.append(en)
        a, b = cells(en), cells(to)
        if b > a * 1.6: long.append((b / a, en, to))
        gone = [n for n in dict.fromkeys(NAMES.findall(en)) if n not in to]
        if gone: lost.append((', '.join(gone), en, to))
        for t in titles:
            tt = have.get(t, [''])[0]
            if t != en and t in en and tt and tt.lower() not in to.lower(): names.append((t, tt, en, to))
    def show(title, rows):
        if rows: print('\n%s (%d)' % (title, len(rows))); [print('  ' + r) for r in rows]
    show('ERRORS: these translations are not used', err)
    show('Choices of one setting that say the same: the player cannot tell them apart', alike)
    show('Missing: the launcher shows the English text', [quote(e) for e in missing])
    show('Extra: not a text of the launcher (any more)', [quote(e) for e in extra])
    show('The same as English: translate it, or write "to: =" when it is right', [quote(e) for e in same])
    show('English on purpose ("to: =")', [quote(e) for e in keep])
    show('More than 60 % longer than English (Hangul counts double): look at the page, shorten when you can',
         ['%+d %%  %s\n         %s\n         [%s]' % (round((r - 1) * 100), quote(e), quote(t), '; '.join(texts[e][:2])) for r, e, t in sorted(long, reverse=True)])
    show('A name or file name of the English text is not in the translation', ['%s\n         %s\n         %s' % (n, quote(e), quote(t)) for n, e, t in lost])
    show('A setting is called something else here than on its own row', ['%s = %s\n         %s\n         %s' % (n, m, quote(e), quote(t)) for n, m, e, t in names])
    print('\n%s: %d of %d texts translated, %d errors, %d missing, %d extra, %d the same as English (%d more on purpose), %d more than 60 %% longer, %d lost names, %d other setting names, %d choices alike'
          % (code, len(texts) - len(missing), len(texts), len(err), len(missing), len(extra), len(same), len(keep), len(long), len(lost), len(names), len(alike)))
    return 1 if err else 2 if missing or extra else 0

def main(a):
    if hasattr(sys.stdout, 'reconfigure'): sys.stdout.reconfigure(encoding='utf-8')
    if a == ['--update']: return update(False)
    if a == ['--verify']:
        r = update(True)
        for folder in (SRC, HERE):                             # GitHub's compiler does not read these files as UTF-8
            for f in sorted(os.listdir(folder)):
                if f.endswith(('.c', '.cpp', '.h', '.inc', '.rc')) and any(b > 126 for b in open(os.path.join(folder, f), 'rb').read()):
                    print('%s has a letter that is not plain ASCII: write it as \\x....' % f); r = 1
        print('Languages: ' + ('something is wrong' if r else 'fine'))
        return r
    if a in (['--sources'], ['--sources', '--warn']):
        loose = collect()[1]; warn = len(a) == 2                  # --warn: for GitHub, a note on the page of the build and exit code 0
        for l in loose: print('%s:%d: %s: %s' % (l.file, l.line, l.func or l.table or '-', quote(l.text)[:150]))
        print('%d texts to sort: put Tr() around a text a player reads, or add it to kept.txt with the reason' % len(loose))
        if loose and warn: print('::warning::%d texts in the launcher do not go through Tr() and are not in lang/kept.txt, first %s:%d' % (len(loose), loose[0].file, loose[0].line))
        return 1 if loose and not warn else 0
    if a == ['--count']:
        texts = collect()[0]; words = sum(len(re.findall(r"[A-Za-z][\w'.-]*", re.sub(HOLE, ' ', t))) for t in texts)
        print('%d texts, %d words, %d characters' % (len(texts), words, sum(map(len, texts))))
        for code in languages(): have = parse(os.path.join(HERE, code + '.txt'))[1]; print('%-6s %d translated' % (code, sum(1 for t in texts if have.get(t, [''])[0])))
        return 0
    if len(a) == 1 and a[0].endswith('.txt'): return check(a[0] if os.path.exists(a[0]) else os.path.join(HERE, a[0]))
    print(__doc__)
    return 1

if __name__ == '__main__': sys.exit(main(sys.argv[1:]))
