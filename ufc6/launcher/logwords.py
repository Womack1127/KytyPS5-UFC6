# KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
# Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.
"""The words that a log in a report sent by itself may have (autoreport.inc): every word that stands in a text of the engine's
own source code or in a condition that it prints as text (EXIT_IF and the like), spelled as there, and the short lists below. Any other word in a log came from outside the engine (a device,
a folder, the game, another program) and is not sent.

  python3 -I logwords.py            writes logwords.inc. Run it when the engine prints something new, else the new words are
                                    sent as <...>
  python3 -I logwords.py --check    changes nothing; lists the words that logwords.inc does not have. Exit code 1 = there are some"""
import os, re, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ENGINE = os.path.join(HERE, '..', '..', 'src')
NOTICE = ('// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6\n'
          '// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.\n')

# What the engine prints and its own source does not have as a text: names from Vulkan's headers, makers and their products,
# the build's name, the game's own threads (the same on every PC).
VULKAN = '''ErrorDeviceLost ErrorOutOfDeviceMemory ErrorOutOfHostMemory ErrorInitializationFailed ErrorMemoryMapFailed ErrorLayerNotPresent
    ErrorExtensionNotPresent ErrorFeatureNotPresent ErrorIncompatibleDriver ErrorTooManyObjects ErrorFormatNotSupported ErrorFragmentedPool
    ErrorUnknown ErrorOutOfPoolMemory ErrorInvalidExternalHandle ErrorFragmentation ErrorInvalidOpaqueCaptureAddress ErrorSurfaceLostKHR
    ErrorNativeWindowInUseKHR ErrorOutOfDateKHR ErrorValidationFailedEXT ErrorInvalidShaderNV ErrorFullScreenExclusiveModeLostEXT
    ErrorCompressionExhaustedEXT SuboptimalKHR PipelineCompileRequired NotReady Timeout Success Incomplete EventSet EventReset
    eErrorDeviceLost eErrorOutOfDeviceMemory eErrorOutOfHostMemory eErrorInitializationFailed eErrorOutOfDateKHR eErrorSurfaceLostKHR eSuccess eTimeout
    Immediate Mailbox Fifo FifoRelaxed FifoLatestReady Graphics Compute Transfer SparseBinding Protected VideoDecodeKHR VideoEncodeKHR OpticalFlowNV
    TopOfPipe BottomOfPipe DrawIndirect VertexShader FragmentShader ComputeShader ColorAttachmentOutput EarlyFragmentTests LateFragmentTests AllCommands
    Result vk None ReadInvalid WriteInvalid ExecuteInvalid InstructionPointerUnknown InstructionPointerInvalid InstructionPointerFault
    A2B10G10R10UnormPack32 A2R10G10B10UnormPack32 B10G11R11UfloatPack32 E5B9G9R9UfloatPack32 B8G8R8A8Unorm B8G8R8A8Srgb Bc1RgbaSrgbBlock Bc1RgbaUnormBlock
    Bc2SrgbBlock Bc2UnormBlock Bc3SrgbBlock Bc3UnormBlock Bc4SnormBlock Bc4UnormBlock Bc5SnormBlock Bc5UnormBlock Bc6HSfloatBlock Bc6HUfloatBlock
    Bc7SrgbBlock Bc7UnormBlock D16Unorm D16UnormS8Uint D24UnormS8Uint D32Sfloat D32SfloatS8Uint S8Uint Undefined R4G4B4A4UnormPack16 R5G6B5UnormPack16
    R16G16B16A16Sfloat R16G16B16A16Snorm R16G16B16A16Uint R16G16B16A16Unorm R16G16Sfloat R16G16Snorm R16G16Uint R16G16Unorm R16Sfloat R16Snorm R16Uint
    R16Unorm R32G32B32A32Sfloat R32G32B32A32Uint R32G32B32Sfloat R32G32Sfloat R32G32Uint R32Sfloat R32Sint R32Uint R8G8B8A8Snorm R8G8B8A8Srgb
    R8G8B8A8Uint R8G8B8A8Unorm R8G8Snorm R8G8Uint R8G8Unorm R8Snorm R8Srgb R8Uint R8Unorm'''
NAMES = '''NVIDIA GeForce RTX GTX Ti SUPER Super Laptop AMD Radeon RX XT XTX GRE Vega Navi Ryzen Threadripper EPYC Athlon Intel Core Ultra Xeon Pentium
    Celeron Arc Iris Xe UHD HD Graphics Microsoft Windows Pro proprietary compiler driver Mesa RADV NVK'''
GAME = '''Fork Womack1127 KytyPS5 UFC6 Func Job Job1 Job2 Job3 Job4 Job5 Job6 Job7 Job8 eboot
    Output native temporal upsample upscaler available quality mode DLSS'''             # and the patches that launch.c adds to the file below
# The names in the measuring lines (MEASURES in launch.c) of the engine of test versions 7 and 8. They are here so that a list that was not
# made again never costs a measurement.
MEASURING = '''gt where cache buffers draw stops first wait cpu regs tests find start record events fork idle card upload join cap other draws disp fps
    looks targets textures views bda pipeline rest buf vtx tex rt pso all range miss make slow written vi map dead back both new void maps slows vis
    made gone newKiB bind cmds refused none slots images tick gc clear off color missed last8 stale memroutes sparse spq spspace memory freed since the
    pieces kept emptied retry ok so far looked queue vertex shader writes by address latency out fg pad game show windows sched power saving asked
    speed timers said yes now priority above normal Windows on line every seconds KYTY GT WHERE
    fork fork2 frames workers given third quarter fifth short label flush compute buffer state sync handed kept dropped stopped not started waits early
    unguarded search view create upload prune pass program submit texel table kind held other again redone second ready began cost ns work ms replay
    ahead replayed copyKiB prepared command runs middle long late times join guard last off never held core reserve physical fast gpu spec worker
    frame passes shaders steps shadow depth scene screen flat ui none kinds groups crowd instanced pipes
    time avg p50 p95 p99 shown fights threads cores speed gpu worker worker2 ahead submit present record readback upload pipeline shader main game other unnamed rest
    whole windows seconds are fight FPS median lowest highest low ms thread'''
# The texts of C++ errors (what() of an exception), from Microsoft's library and the ones of the language: they stand in the last words of a crash.
# Windows' own files whose names look like a serial number, and the functions of Windows in which a thread waits, starts or talks to the card ("thread-stacks:"):
# the names of other functions stay, too (SweepPlaceGood), but not on a PC whose player is called User, Thread or Win.
WINDOWS = '''VCRUNTIME140 MSVCP140 kernel32 KERNEL32 KERNELBASE kernelbase ntdll win32u user32 USER32 gdi32full ucrtbase
    RtlUserThreadStart BaseThreadInitThunk NtUserGetMessage NtUserPeekMessage NtUserMsgWaitForMultipleObjectsEx NtUserWaitMessage NtUserDispatchMessage
    NtWaitForSingleObject NtWaitForMultipleObjects NtWaitForAlertByThreadId NtWaitForKeyedEvent NtDelayExecution NtYieldExecution NtSignalAndWaitForSingleObject
    WaitForSingleObject WaitForSingleObjectEx WaitForMultipleObjects WaitForMultipleObjectsEx SleepEx Sleep SwitchToThread WaitOnAddress RtlWaitOnAddress
    SleepConditionVariableSRW SleepConditionVariableCS RtlSleepConditionVariableSRW RtlSleepConditionVariableCS RtlAcquireSRWLockExclusive RtlAcquireSRWLockShared
    AcquireSRWLockExclusive AcquireSRWLockShared RtlEnterCriticalSection EnterCriticalSection RtlpWaitOnCriticalSection NtReadFile NtWriteFile NtAllocateVirtualMemory
    NtFreeVirtualMemory NtProtectVirtualMemory NtGdiDdDDISubmitCommand NtGdiDdDDISubmitCommandToHwQueue NtGdiDdDDISubmitPresentToHwQueue NtGdiDdDDIPresent
    NtGdiDdDDIWaitForSynchronizationObjectFromCpu NtGdiDdDDIWaitForSynchronizationObjectFromGpu NtGdiDdDDISignalSynchronizationObjectFromCpu
    NtGdiDdDDICreateAllocation NtGdiDdDDIMakeResident NtGdiDdDDILock2 NtGdiDdDDIUnlock2 NtGdiDdDDIEscape NtGdiDdDDIWaitForVerticalBlankEvent'''
STL = """bad allocation bad cast bad typeid bad function call bad exception unknown exception bad array new length bad optional access bad variant access bad any cast
    bad weak ptr bad expected access access violation no RTTI data
    vector subscript out of range invalid vector subscript invalid vector bool too long deque list map set array string span view position iterator iterators
    invalid string position string too long string subscript out of range invalid map set key invalid unordered_map unordered set hash bucket count
    vector too long deque too long list too long map set too long unordered map invalid key array subscript front back called on empty cannot
    increment decrement dereference seek value initialized end begin before after past incompatible transposed pointer range
    resource deadlock would occur resource unavailable try again operation not permitted permission denied device or resource busy mutex destroyed while busy
    condition variable wait failed thread join detach invalid argument no such process no such file or directory not enough memory no space left on device timed out
    broken promise future already retrieved promise already satisfied no state iostream stream error generic system category file exists function not supported
    ios_base failbit badbit eofbit set invalid stoi stol stoul stoull stof stod argument out of range regex_error regular expression
    format error invalid format string argument not found missing specifier width precision presentation type mismatch unmatched brace
    invalid bitset position bitset string character overflow underflow conversion error bad locale name bad conversion filesystem error cannot open read write rename remove create
    std exception runtime_error logic_error length_error out_of_range invalid_argument domain_error range_error overflow_error bad_alloc bad_cast bad_function_call
    bad_array_new_length bad_optional_access bad_variant_access bad_weak_ptr system_error future_error format_error filesystem_error what"""
# the launcher's own: what stands in place of what was taken out, and the lines it writes into the log's fields
LAUNCHER = '''user pc player path link mail id address env coded launcher lines line left out not the engine own words Long frames in play while loading
    none so these are probably no seconds of this run count as evidence whole few draws core limit marks addr value contradict each other heaviest here for more see
    report txt room tight failed mt lost workers threads undrawn'''

MACROS = r'EXIT_IF|EXIT_NOT_IMPLEMENTED|ASSERT\w*|KYTY_CFG_[SG]ET'                 # macros with "#x": what they are given is printed as it stands in the source

def macros(s):
    """what stands in the brackets of these macros"""
    for m in re.finditer(r'\b(?:%s)\s*\(' % MACROS, s):
        i, k, quote = m.end(), 1, ''
        while i < len(s) and k:
            c = s[i]
            if quote: i += c == '\\'; quote = '' if c == quote else quote
            elif c == '"' or (c == "'" and not s[i - 1].isalnum()): quote = c         # 1'000 is a number
            else: k += (c == '(') - (c == ')')
            i += 1
        yield s[m.end():i - 1]

def words(text):
    text = re.sub(r'\\(x[0-9A-Fa-f]{1,2}|.)', ' ', text)                              # \n, \t, colours
    text = re.sub(r'%[-+ #0]*[\d.*]*(?:hh|h|ll|l|z|j|t)?[a-zA-Z]', ' ', text)        # %s, %016llx
    text = re.sub(r'\{[^{}]*\}', ' ', text)                                          # {:08x}
    return {w for w in re.findall(r'[A-Za-z][A-Za-z0-9]*', text) if 1 < len(w) <= 60}

def collect():
    out = set()
    for folder, dirs, files in os.walk(ENGINE):
        dirs[:] = sorted(d for d in dirs if not (folder == ENGINE and d in ('launcher', 'updater', 'consoleHelper')))
        for f in sorted(files):
            if not f.endswith(('.cpp', '.h', '.inc')): continue
            with open(os.path.join(folder, f), encoding='utf-8', errors='replace') as h: s = h.read()
            s = re.sub(r'/\*.*?\*/', ' ', s, flags=re.S)
            s = re.sub(r'(?m)^\s*(//|#\s*include).*$', '', s)
            s = re.sub(r'\bLIB_(FUNC|OBJECT)\s*\(\s*"[^"]*"', ' ', s)                 # the console's coded names of functions
            for m in re.finditer(r'(?:"(?:[^"\\\n]|\\.)*"\s*(?:PRI\w+\s*)?)+', s):     # "%08" PRIx64 " x": one text
                out |= words(''.join(re.findall(r'"((?:[^"\\\n]|\\.)*)"', re.sub(r'"\s*PRI(\w)\w*\s*(?="|$)', r'\1"', m.group(0)))))
            for t in macros(s): out |= {w for w in re.findall(r'(?<![A-Za-z0-9])[A-Za-z][A-Za-z0-9]*', t) if 1 < len(w) <= 60}
            for m in re.finditer(r'(?m)^\s*(?:X|OP|KYTY_\w+|VALUE_OPCODE)\((\w+)', s): out |= words(m.group(1))   # lists of names made into texts by #
    with open(os.path.join(HERE, 'launch.c'), encoding='utf-8') as h: s = h.read()
    a = s.index('MEASURES[] = {'); out |= {w for t in re.findall(r'"([^"]*)"', s[a:s.index('};', a)]) for w in words(t)}
    a = s.index('LOPTS[NLOPTS] = {'); options = s[a:s.index('\n};', a)]
    for table in ('LTAB_NAME', 'LPRESET_NAME', 'LLANG_NAME'): b = s.index('*%s[' % table); options += s[b:s.index('};', b)]
    with open(os.path.join(HERE, '..', 'run', 'portheon-patch.json'), encoding='utf-8') as h:
        for t in re.findall(r'"name"\s*:\s*"([^"]*)"', h.read()): out |= words(t)     # the engine prints the names of the patches
    with open(os.path.join(HERE, 'table.inc'), encoding='utf-8') as h: options += h.read()
    out |= {w for t in re.findall(r'L"((?:[^"\\\n]|\\.)*)"', options) for w in words(t)}
    out -= {'April', 'August', 'June', 'May', 'Max', 'Page', 'Ray', 'Will', 'Mark', 'Art'}       # people are called so, too; the engine hardly needs them
    for t in (VULKAN, NAMES, GAME, MEASURING, WINDOWS, STL, LAUNCHER): out |= set(re.findall(r'[A-Za-z][A-Za-z0-9]+', t))
    return sorted(out)                                                               # plain ASCII: as strcmp sorts

def main(a):
    path = os.path.join(HERE, 'logwords.inc'); now = collect()
    if a == ['--check']:
        with open(path, encoding='ascii') as h: have = set(re.findall(r'"(\w+)"', h.read()))
        new = [w for w in now if w not in have]
        print('%d words of the engine are not in logwords.inc%s' % (len(new), ': ' + ' '.join(new[:60]) if new else ''))
        return 1 if new else 0
    if a: print(__doc__); return 1
    rows, row = [], '   '
    for w in now:
        if len(row) + len(w) > 150: rows.append(row); row = '   '
        row += ' "%s",' % w
    with open(path, 'w', encoding='ascii', newline='\n') as h:
        h.write(NOTICE + '\n/* made by logwords.py from the engine\'s source: do not edit by hand. The words a log in a report may have, sorted. */\n'
                'static const char *const LOG_WORDS[] = {\n' + '\n'.join(rows + [row]) + '\n};\n')
    print('%d words' % len(now))
    return 0

if __name__ == '__main__': sys.exit(main(sys.argv[1:]))
