# Writes a .cmd that syntax-checks (clang-cl /Zs, no output files) the staged engine files with the
# flags build.ninja uses for the loader. Usage: python -I syntax_check.py <out.cmd>
import re
import sys

ROOT = r'<repo>'
b = open(ROOT + r'\build\build.ninja', encoding='utf-8', errors='replace').read()
i = b.index('build CMakeFiles/kyty_emulator.dir/src/loader/gamePatch.cpp.obj:')
blk = b[i:i + 20000]


def get(key):
    return re.search(r'\n  ' + key + r' = (.*)', blk).group(1)


staged = ROOT + r'\lab\mods\logger\staged\src'
flags = ' '.join([get('DEFINES'), get('FLAGS').replace('-flto=thin', ''), '-I' + staged, get('INCLUDES')])
vcvars = r'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat'
lines = ['@call "%s" >nul 2>nul' % vcvars]
for f in ['modLog.cpp', 'gamePatch.cpp']:
    lines.append('@"%s\\llvm\\bin\\clang-cl.exe" /nologo /Zs %s "%s\\loader\\%s" && echo SYNTAX-OK %s'
                 % (ROOT, flags, staged, f, f))
open(sys.argv[1], 'w').write('\n'.join(lines) + '\n')
