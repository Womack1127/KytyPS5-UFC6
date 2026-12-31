// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

/* The self-test of the reports that a test version sends by itself (autoreport.inc). Nothing leaves the PC here: AutoPost is replaced,
   the settings are of its own. Every name, address and folder below is made up.
   9250 the form's ids, the answer, the random number    9251 a real line of the engine does not come through as it is
   9252 something planted is in what would be sent       9253 the sweep does more when it runs again, or the check finds something behind it
   9254 the check behind the sweep misses something      9255 the sizes of the fields
   9256 the body's letters                               9257 sending: consent, one try, how many a day, the copy, a release, no form
   9258 not the same in another language                 9259 --send-test                          9260 names that are ordinary words, and short ones
   9261 the whole way with this PC's real names: something is in what reaches the sending step, or the check behind the sweep does not stop it
   9310 the lines about lost draw workers and about a freeze are not in field 4 as they should be, or not where they survive a smaller report
   9311 the sweep: a place in "thread-stacks:" does not come through, or something of this PC does
   9312 the first field's "mt-lost=1"        9315 the size of such a report
   9292 a post after the player said no                  9293 an answer that was stored halfway reads as a yes
   9294 an answer that Windows did not store does not count in this run
   9262 the call to Google is not what it has to be: HTTPS, certificates checked, no redirect, time limits, handles closed */
static const char *const AT_ENGINE[] = {      /* the engine's own lines, from real logs: not a letter of them may go */
    "core reserve: 6 physical cores, 6 fast: gpu=1 spec=1 worker=0",
    "Title profile PPSA23566: red zone protection, present when ready, compute chain, LDS wait barrier, labels without drains, content chains, native SRT reads, interrupt at CP, gpu-timestamp-scale 100",
    "Initialized: Graphics",
    "Kyty audio mix: master 100%, main 100%, music (BGM ports) 100%, pad speaker on main output 30%",
    "texture cache: new limits, budget 6446 MiB, collects from 4154, pressure 5044, critical 5934 MiB",
    "gpu-core: core 1 reserved (cpu set 258 of 2, others 10, class 0) process=1 thread=1",
    "Presentation: frame shown at 1920x1080 offset (0,0) in the 1920x1080 window",
    "Shader precompile: replayed 1628 permutations on 7 threads; skipped 0; compute modules 6758 ms, all 9931 ms; queued 793 compute pipelines on 10 threads",
    "Game cheat: made for 01.006.000 eboot.bin, this game is 01.005.000 eboot.bin; applying only the edits whose bytes match",
    "Successfully applied cheat: No film effects: filmic pass",
    "Unresolved import stub called: 7CxI50-xlCk[libkernel_v1][libkernel_v1.1][Func]",
    "DLSSG: 43.4 real/s, 43.4 gen/s, 86.7 presented/s | state=eOk presented=2 maxGen=5 vram=0.0 MiB",
    "TextureCache: extent differs #1 addr=0x1181ef0000 req=32x32 cached=64x32 binding=2 fmt=37/37 tile=27/27 size=0x10000/0x10000 -> shrink",
    "fill-write-exact: cs=7e80065d6f78525b groups=16x1x1 mode=0x41 0x0000001132ba9f70 bound 0x400 -> written 0x4",
    "slow-wait: submit/unattributed/- 43.6ms t=1047.693 thread=GpuQueueSubmit stack: +92a084 +9285c7 +942d24 ? ? ?",
    "hitch: frame 8957 took 92 ms: draws=1846 other 91.0ms card-busy 17.5ms write-faults 1.2ms n=56 upload-wait 0.7ms n=2 no-work 0.1ms n=2 upload=5MiB fork-drops=2 mostly: drawing and other work",
    "card-memory: now at 150s, 4916 of 7321 MiB, limit 5909: cached buffers 659 textures 1340 targets 350 engine copies 174 table 780 idle 732 kept 6 screen 35 framegen 23 gaps 337 driver 480; PC 1220",
    "latency: n 222, out 0, fg 227, draws 1860, all 49/57/119, pad 4.4/7.4/8.1, game 22/26/85, wait 0.0/0.0/0.0, card 22/26/86, show 0.6/1.0/7.6~",
    "pad-player 1: ps5, reads 3750 (list 0), longest pause 17 ms, presses 212, lost 0, full 0, unplugs 0 | run: presses 1212, lost 0, unplugs 1",
    "pad-player 2: xbox360, reads 3750 (list 3750), longest pause 1501 ms, presses 212, lost 2, full 1, unplugs 3 | run: presses 1212, lost 2, unplugs 3 | waiting 1, their presses 12",
    "gt-where: first=21.9 wait=18.8 cpu=89 | regs=8.1 tests=1.1 find=8.6 start=1.3 cache=38 record=9.4 events=13 fork=1.3 | idle=9.0 card=0.7 upload=2.6 join=4.6 cap=0.0 other=1.8 | draws=1416 disp=322 fps=54 looks=2670",
    "gt-cache: cache=33.3 targets=2.0 textures=5.0 views=1.0 buffers=15.0 bda=4.0 pipeline=3.3 rest=3.0 | buf=9412/8105 vtx=3120 tex=5210/4822 rt=310/290 pso=1392/1240",
    "gt-buffers: all=15.3 range=0.4 miss=0.8 make=0.1 slow=3.4 written=2.0 vi=0.6 | map=610 dead=2.0 back=40 both=3.0 new=178 void=0.3 maps=1 slows=790 vis=75 made=12/3 gone=1.0 newKiB=120",
    "gt-draw: record=9.4 bind=6.1 cmds=3.3 | refused none=12 regs=130 slots=4.0 images=10 tick=8.0 gc=0.1 clear=2.0 off=0.0 | color missed=166 last8=120 stale=3.0",
    "gt-stops: stops=9.1 | regs=3751 stops=0.0 queue=0.0/108 card=0.0/24 | vertex=395 stops=0.0 queue=0.0/6.0 card=0.0/0.0 | shader=12k stops=9.1 queue=9.1/304 card=0.0/0.0 | writes=233 by-address=0.0 looked=0.26",
    "gt-fork: s=30.0 frames=1620 draws=6292080 workers=2 off=0 given=981200 | now=1210400/1236800 third=1613800/1649000 quarter=1815600/1855100 fifth=1936600/1978800 | short=1402233/310876 label=294612/338916 flush=88123/40210 compute=0/0 other-draws=150342/9120 wait=12/0 write=310/88 buffer=1866/240 state=0/0 rest=1866 | sync=402310 sync-compute=402310 all=431200",
    "gt-fork2: handed=19236/981200 kept=15300/741100 | dropped=3711/190000 drop-not-started=2473/126700 drop-waits=1/50 drop-early=1/50 drop-unguarded=1/50 drop-look-up=324/16500 drop-search=9/400 drop-view=9/400 drop-create=9/400 drop-upload=9/400 drop-clear=9/400 drop-write=9/400 drop-prune=360/18000 drop-pass=9/400 drop-program=9/400 drop-submit=14/800 drop-command=540/28000 | runs-short=3100/900 late-short=700/14000 runs-middle=6200/1300 late-middle=880/42000 runs-long=9936/1511 late-long=893/70700 | again=94000/83600 again-times=3300/3100 again-held=12/240 redone=91000/88000 no-first=310 no-second=1903 no-both=260 ready=47000 | stopped=1301/50100 stop-texel=1220/48000 stop-texel-start=9/400 stop-table=9/400 stop-kind=9/400 stop-held=9/400 stop-other=9/400 | never-began=570/2163 began=4.1/61 began-second=9.0/88 first=38/112 first-second=71/160 cost-ns=6120/3410 | join-ms=2560/540 guard-ms=33 last=2900/9100 | work-ms=4535 replay-ms=512/804 ahead-ms=390 replayed=12100400/16000000 copyKiB=640000 both-prepared=88000",
    "launcher: whole game: 6 of 9 windows of 30 seconds are fights | FPS median 54, lowest 47, highest 60 | 1% low 33.2 ms median, 35.0 ms all fights | main graphics thread 89% | 1416 draws a frame",
    "launcher: whole game: no fight in 3 windows of 30 seconds | FPS median 60, lowest 60, highest 60 | main graphics thread 31% | 520 draws a frame",
    "gt-time: n=1620 fps=54.0 avg=18.5 p50=17.9 p95=24.1 p99=33.2 p99.9=48.0 max=61.4 shown=108 | fights=6 n=9720 fps=53.1 avg=18.8 p50=18.1 p95=25.0 p99=35.0 p99.9=52.3 max=92.0",
    "gt-threads: threads=143 cores=5.2/12 speed=112 | gpu=89 game-482133=71 worker=44 worker2=41 ahead=33 Job1=28 Job2=27 submit=14 present=12 rest=63",
    "gt-threads: threads=143 cores=5.2/12 | gpu=89 main=71 record=44 readback=41 upload=33 pipeline=28 shader=27 window=14 other-100000=12 unnamed=9 game=8 rest=63",
    "gt-frame: draws=1416/1416 steps=322/322 passes=79 indices=5448k indirect=0 instanced=212/4120 vertex=688 pipes=203 targets=67 | shadow=14/16/604/1893k depth=1/1/88/402k scene=6/9/523/3121k screen=41/44/71/231 flat=5/6/18/9120 ui=1/2/109/22k none=1/1/3/9 | crowd=236/3980/118",
    "gt-frame-passes: shadow 8192x8192:2048x2048=4/4/402 8192x8192:1024x1024=6/6/131 8192x8192:512x512=3/5/60 1024x1024=1/1/11 | depth 2560x1440=1/1/88 | scene 2560x1440x5=1/2/410 2560x1440x1=2/4/63 512x512x1=2/2/40 rest=1/10 | screen 1280x720x1=12/12/20 640x360x1=9/9/14 rest=8/37 | flat 1280x720x1=2/2/9 rest=2/9 | ui 2560x1440x1=1/2/109 | none rest=1/3",
    "gt-frame-shaders: kinds=219 | shadow-52b4cf2=118/2006 scene-52b4cf2-9a6656c=92/1564 shadow-90a29b9=88 ui-bc0dbc0-8e3b91d=81 scene-a95249f-d411fa6=64 scene-d94e5ef-5fa52f8=58 depth-9a50f8a=52 shadow-5eba456=49 scene-065e575-f61debc=41 shadow-3b1939a=40 scene-cf642b0-f9fcc58=33 ui-4f03e79-7f8499f=28 rest=207/672",
    "gt-frame-steps: kinds=74 groups=664k | 0df4001=36/0/2304 4d732f6=24/0/24 4b9db16=24/0/24 1ffb0df=18/18/0 2bcf483=16/0/16 a10ef43=12/2/640 2cb95eb=12/0/173k 80e1ed5=10/0/144k 171fc11=9/9/0 672a325=8/0/259k 09e7349=8/0/512 72d781f=8/0/8 c0940e4=6/0/384 9548fa9=6/0/48 rest=60/125",
    "fork-draws: forks=3206 worker-draws=123516 gpu-thread-draws=290000 whole-runs=2100 wait=41.3 ms stamps-moved=0 dropped-forks=610 dropped-draws=15551 fed=120000 left=0 taken-back=400 forks2=2900 worker2-draws=60000 dropped2=210 | stops: end=2100 worker not started=410 image lookup=54 texel buffer=203 8-bit indices=1 | not forked (draws in such runs 81234): short run=9000 instances in memory=3 image upload=12",
    "memroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB",
    "windows-sched: power saving off: asked speed+timers, Windows said yes, now: speed+timers; priority: asked above normal, Windows said yes, now: above normal",
    "fork-runs: s=5.0 frames=222 draws=418875 gpu-thread=291787 workers-kept=127088 thrown-away=5551 | min-run=25 long-enough=334961 | runs(count/draws): 1=44508/44508 64+=2516/303240 | ended-by(runs/draws-in-short-runs): release-mem=49102/56486 end-of-submission=311/1119 | end",
    "--- Error ---", "vkQueueSubmit returned vk::Result::eErrorDeviceLost", "vkAllocateMemory returned vk::Result::eErrorOutOfDeviceMemory",
    "stack: 0x140923f41 0x1409285c7 0x7ffb1a2b3c4d",
    "  #3  0x00007ffb1a2b3c4d nvoglv64.dll+0x12ab3f",
    "rax=0000000000000001 rbx=ffffffffffffffea rcx=0000000000000246 rdx=000000000000ffff", "r8 =0000000000000000 r9 =ffffffffffffffff r10=0000000000000000 r11=0000000000000012",
    "what(): vector subscript out of range", "what(): resource deadlock would occur: resource deadlock would occur", "what(): bad allocation", "what(): string too long", "what(): bad function call",
    "  Thread_ForkWorker: win32u!NtUserGetMessage < kyty_emulator < nvoglv64.dll+0x12ab3f < ?+0x907ee52e9 < Libs::Graphics::DrawForker::GiveUp", "  UploadHelper: std::pair<int, int>::swap < ntdll!RtlUserThreadStart",
    "Closed by the player" };
enum { ATENGINE = sizeof AT_ENGINE / sizeof AT_ENGINE[0] };

static int g_atDump;                          /* a test program outside sets it: what went wrong is written into files */
/* The stand-in for a form that finds a report too large: 413 while the body has more than g_atLarge.most bytes, then `then` gets it (NULL: 200). */
static struct { size_t most, last; int calls, refused, noAt; int (*then)(const Buf *body, const AutoForm *form); } g_atLarge;
static int AtPostLarge(const Buf *body, const AutoForm *form)
{
    g_atLarge.calls++; g_atLarge.last = body->n;
    if (g_atLarge.calls == g_atLarge.noAt) LaunchAutoReportSet(0); else if (g_atLarge.calls == -g_atLarge.noAt) LaunchAutoReportStored(-1, 0);      /* while this one is on its way he says no; or the answer is gone */
    if (body->n > g_atLarge.most) { g_atLarge.refused++; return 413; }
    return g_atLarge.then ? g_atLarge.then(body, form) : 200;
}
/* The stand-in for --send-test: g_atTest = 7 answers 400, else it counts and takes it. */
static int g_atTest;
static int AtPostTest(const Buf *body, const AutoForm *form)
{
    int bad = 0;
    for (int i = 0; i < NAUTO; i++) {                                    /* each field says that it is a test, and the last three are as long as they may be */
        Buf t = { 0 };
        if (!AutoDecode(body->p, form, i, &t) || t.n > AUTOMAX || !strstr(t.p, "TEST") || (i > 2 && t.n < AUTOMAX - 100) || (i == 0 && strncmp(t.p, "TEST", 4))) bad = 1;
        free(t.p);
    }
    if (g_atTest == 7) return 400;
    g_atTest = bad ? 99 : g_atTest + 1;
    return bad ? 0 : 200;
}

static wchar_t *AtWide(const char *s, int n) { wchar_t *w = (wchar_t *)calloc((size_t)n + 1, sizeof *w); if (w && n) MultiByteToWideChar(CP_UTF8, 0, s, n, w, n); return w; }
/* Whether `what` is in this text, in any case (its own search: it shares nothing with the sweep). */
static int AtHas1(const char *s, size_t n, const wchar_t *what)
{
    wchar_t *w = AtWide(s, (int)n), *k = _wcsdup(what); int has = 1;
    if (w && k) { CharLowerBuffW(w, (DWORD)n); CharLowerW(k); has = 0; for (const wchar_t *p = w, *end = w + n; p < end && !has; p += wcslen(p) + 1) has = wcsstr(p, k) != NULL; }
    free(w); free(k);
    return has;
}
static int AtHas(const char *s, size_t n, const wchar_t *what)
{
    const int has = AtHas1(s, n, what);
    if (has && g_atDump) { printf("found %ls\n", what); for (const char *l = s, *e; l && *l; l = e ? e + 1 : NULL) { e = strchr(l, '\n'); if (AtHas1(l, e ? (size_t)(e - l) : strlen(l), what)) { printf("  in: %.*s\n", (int)(e ? e - l : 300), l); break; } } }
    return has;
}
/* In the body as it is, and in each field when it is decoded, also twice. */
static int AtBodyHas(const Buf *body, const wchar_t *what)
{
    if (AtHas(body->p, body->n, what)) return 1;
    for (int i = 0; i < NAUTO; i++) {
        Buf t = { 0 }, u = { 0 }; int has;
        if (!AutoDecode(body->p, &AUTO_MADE, i, &t)) return 1;
        for (size_t k = 0; k < t.n; k++) {
            char c = t.p[k];
            if (c == '%' && k + 2 < t.n && isxdigit((unsigned char)t.p[k + 1]) && isxdigit((unsigned char)t.p[k + 2])) { char h[3] = { t.p[k + 1], t.p[k + 2], 0 }; c = (char)strtol(h, NULL, 16); k += 2; }
            BufAdd(&u, &c, 1);
        }
        has = AtHas(t.p, t.n, what) || AtHas(u.p ? u.p : "", u.n, what);
        free(t.p); free(u.p);
        if (has) return 1;
    }
    return 0;
}
static void AtPercent(Buf *b, const wchar_t *w)                          /* every letter in percent code */
{
    char u[400], x[4]; ToUtf8(w, u, 400);
    for (const char *p = u; *p; p++) { sprintf(x, "%%%02X", (unsigned char)*p); BufAdd(b, x, 3); }
}

/* Who it is, and what a search of the body must not find of them. */
typedef struct { const wchar_t *user, *pc, *player, *also; const wchar_t *secret[7]; } AtWho;
static const AtWho AT_WHO[] = {
    { L"Zoltan Qvistgaard", L"DESKTOP-4F2A9B1", L"xXKillerqXx", L"zoltanq", { L"zoltan", L"qvist", L"4f2a9b1", L"killerq", L"zoltanq" } },
    { L"\x418\x432\x430\x43D \x41F\x435\x442\x440\x43E\x432", L"\x418\x412\x410\x41D-\x41F\x41A", L"\x41A\x43D\x443\x442", L"\x418\x412\x410\x41D", { L"\x438\x432\x430\x43D", L"\x43F\x435\x442\x440\x43E\x432", L"\x43A\x43D\x443\x442" } },
    { L"\xD64D\xAE38\xB3D9", L"\xAE38\xB3D9-PC", L"\xCCA0\xC218", L"\xD64D\xAE38\xB3D9\xC758", { L"\xD64D\xAE38\xB3D9", L"\xAE38\xB3D9", L"\xCCA0\xC218" } },
    { L"Jos\xE9 M\xFCller", L"M\xDCLLER-LAPTOP7", L"\x15E\x61kir\x131", L"Jose\x301 Mu\x308ller", { L"jos\xE9", L"m\xFCller", L"jose", L"muller", L"\x15F\x61kir", L"sakir" } },
    { L"Kim", L"WIN-Q7ZK3V9T2XW", L"kimchi_lord", L"KIM", { L"kim", L"q7zk3v9t2xw", L"kimchi", L"lord" } } };

/* Things that are nobody's name here and must go, too. "~" stands for a word that no text may have in the end. */
static const char *const AT_PLANTS[] = {
    "pad: gamepad 1 (Borislav's DualSense) is player 1", "AudioDiag: default playback device 'Headphones (Borislav's AirPods)': 48000 Hz, 2 ch, format 0x8120, 1024-frame period",
    "MsgDialog user message (button type 0): Welcome back, Borislav!", "Borislav has joined the lobby", "chat: borislav@example.com wrote hello", "mail=Boris.Lav+x@mail.example.co.uk;",
    "connect 203.0.113.77:3074", "peer 203.0.113.77", "lobby host=203.0.113.77 port=7777", "address fe80::1ff:fe23:4567:890a%12", "2001:db8:85a3::8a2e:370:7334 joined", "nic 00:9A:2B:3C:4D:5E up", "nic 00-9A-2B-3C-4D-5E", "nic 009A2B3C4D5E", "009a.2b3c.4d5e",
    "disk S6Z2NF0W512345X", "drive WD-WXA1A32E0K5F", "board 210789654321098", "Serial Number: 77123", "serial=77123", "machine id 77123", "device {9F3C2B1A-77AA-4bbb-8ccc-1234567890AB}", "id 9f3c2b1a77aa4bbb8ccc1234567890ab",
    "account S-1-5-21-1004336348-1177238915-682003330-1001", " rax 0000000140923f40: 42 6f 72 69 73 6c 61 76 00 00 00 00 4d 61 72 69", "rax=766c617369726f42 rbx=0000000000000001", "rcx=6e686f6a5c737265 rdx=bdd0b0d0b2d098d0", "r8 =72656c6cbcc34d00 r9 =00000031236d694b", "rax=0000000000626f42", "fill-write-exact: cs=6e686f6a5c737265 groups=16x1x1", " 766c617369726f42 0000000000000001 0000000000000002 0000000000000003",
    "https://example.com/u/Borislav?token=qwertz", "see http://203.0.113.77/x", "  Thread_Gpu: C:\\Games of Borislav\\Sperling\\a b.dll+0x12 < D:\\Borislav\\Sperling < main", "  Thread_Gpu: ntdll!a < player Borislav < Borislav Kovac < main < 203.0.113.77", "KYTY_SECRET=hunterqq22", "token hunterqq22", "SL: loaded C:\\ProgramData\\NVIDIA\\Borislav\\sl.dll",
    "[Vulkan][Error] #1 loader: Borislav's layer", "cost map: Borislavs Karte.csv", "\x1b[91mBoris\x1b[0mlav went", "Boris\xE2\x80\x8Blav went" };
static const wchar_t *const AT_GONE[] = { L"borislav", L"boris", L"example.co", L"203.0.113", L"fe80", L"2001:db8", L"9a:2b", L"9a-2b", L"9a2b3c", L"9a.2b", L"s6z2", L"wxa1", L"210789654321098", L"77123", L"9f3c2b1a", L"1004336348",
    L"42 6f 72", L"766c6173", L"6e686f6a", L"bdd0b0d0", L"72656c6c", L"236d694b", L"626f42", L"hunterqq", L"programdata", L"qwertz", L"karte", L"\\", L"://", L"@example", L"sperling" };

/* One line of a log that has `name` in it, in one of many ways. */
static void AtLine(Buf *b, int how, const wchar_t *name)
{
    wchar_t up[80], low[80], under[80];
    lstrcpynW(up, name, 80); CharUpperW(up); lstrcpynW(low, name, 80); CharLowerW(low); lstrcpynW(under, name, 80); for (wchar_t *p = under; *p; p++) if (*p == L' ') *p = L'_';
    switch (how) {
    case 0:  BufF(b, L"Settings: C:\\Users\\%s\\Sperling Games\\UFC 6\\run\n", name); break;
    case 1:  BufF(b, L"pc module: 0x00007ffb1a2b3c4d = D:\\Sperling (%s)\\x64\\nvoglv64.dll+0x12ab3f\n", up); break;
    case 2:  BufF(b, L"image-dump: E:/Games of %s/Sperling/a b/dump.png gpu_mod=1\n", low); break;
    case 3:  BufF(b, L"Can't open \\\\%s\\Sperling share\\UFC 6\\eboot.bin\n", name); break;
    case 4:  BufF(b, L"load \\\\?\\C:\\Users\\%s\\Sperling\\a.dll and \\\\.\\PhysicalDrive0\n", name); break;
    case 5:  BufF(b, L"mapped \\Device\\HarddiskVolume3\\Users\\%s\\Sperling\\x\n", low); break;
    case 6:  BufF(b, L"open file:///C:/Users/%s/Sperling Dir/a.txt\n", name); break;
    case 7:  BufF(b, L"open C%%3A%%5CUsers%%5C"); AtPercent(b, name); BufF(b, L"%%5CSperling Dir%%5Ca.txt and more of it\n"); break;
    case 8:  BufF(b, L"Mounted /app0 -> /home/%s/Sperling/.wine/drive_c\n", low); break;
    case 9:  BufF(b, L"start \"C:\\Program Files\\Sperling %s\\a b.exe\" --user-name \"%s\"\n", name, name); break;
    case 10: BufF(b, L"player %s is ready\n", name); break;
    case 11: BufF(b, L"PLAYER %s2 IS READY, %s_7 not\n", up, under); break;
    case 12: BufF(b, L"value abc%sdef and x%s\n", under, low); break;
    case 13: BufF(b, L"latency: n 2, out 0 %s 5\n", name); break;
    case 14: BufF(b, L"file-open My %s Folder\\Sperling\\sub\\a.bin flags=00000000 -> ok\n", name); break;
    case 15: BufF(b, L"hitch: frame 5 took 92 ms: draws=1846 %s=1 mostly: %s\n", under, low); break;
    case 16: BufF(b, L"token "); AtPercent(b, up); BufF(b, L" end\n"); break;
    case 17: BufF(b, L"[%s]:(%s)<%s>\"%s\"'%s'\n", name, up, low, under, name); break;
    case 18: BufF(b, L"_Logs\\%s Sperling\\20261230_play.log\n", name); break;
    default: BufF(b, L"unlocker C:\\Users\\%s\\MFGUnlocker.dll loaded\r\n", name); break;
    }
}
enum { ATWAYS = 20 };

static void AtNames(SweepNames *s, const AtWho *w)
{
    SweepAdd(s, w->user, SW_USER); SweepAdd(s, w->pc, SW_PC); SweepAdd(s, w->player, SW_PLAYER); SweepAdd(s, L"hunterqq22", SW_ENV); SweepAdd(s, L"C:\\ProgramData;D:\\Sperling", SW_ENV);
}
static void AtJob(AutoJob *j, const wchar_t *run, const wchar_t *log, const wchar_t *player)
{
    ZeroMemory(j, sizeof *j);
    for (int i = 0; i < NLOPTS; i++) j->v[i] = LOPTS[i].def;
    j->v[LO_CTRL_COLOR] = 0x01000000 | 0x123456;
    lstrcpynW(j->cfg.runDir, run, MAX_PATH); lstrcpynW(j->cfg.userName, player, 32); lstrcpynW(j->s.logFile, log, MAX_PATH);
    lstrcpynW(j->extra, L"Launcher: v1.4-test1 (public)\r\nCheats on: Infinite stamina, No damage\r\n", 2048);
    lstrcpynW(j->lang, L"en", 16); lstrcpynW(j->id, L"0123456789abcdef", 17); j->ran = 1234; j->s.exitKnown = 1; j->s.exitCode = 0xC0000005u;
}
/* The whole way: from a log to the body. */
static void AtMake(AutoReport *r, const AutoJob *j, const Buf *log, const SweepNames *s, Buf *body, int crash)
{
    ZeroMemory(r, sizeof *r); ZeroMemory(body, sizeof *body);
    AutoFill(r, j, log);
    AutoSweep(r, s, crash); AutoBody(r, &AUTO_MADE, body);
}
static int AtSwept(const char *text, const SweepNames *s, int log, const char *want)   /* the sweep gives exactly this */
{
    Buf b = { 0 }; BufAdd(&b, text, strlen(text)); SweepText(&b, s, log);
    const int same = !strcmp(b.p ? b.p : "", want);
    if (!same && g_atDump) printf("in:   %s\ngot:  %s\nwant: %s\n", text, b.p ? b.p : "", want);
    free(b.p);
    return same;
}

/* The sweep once more, on what it gave: nothing changes. */
static int AtSame(const Buf *b, const SweepNames *s, int log)
{
    Buf again = { 0 }; size_t k = 0;
    if (b->n) BufAdd(&again, b->p, b->n);
    SweepText(&again, s, log);
    const int same = again.n == b->n && (!again.n || !memcmp(again.p, b->p, again.n));
    if (!same && g_atDump) { while (k < again.n && k < b->n && again.p[k] == b->p[k]) k++; k = k > 150 ? k - 150 : 0; printf("once:  %.300s\ntwice: %.300s\n", b->p + k, again.p ? again.p + k : ""); }
    free(again.p);
    return same;
}

static int AtSweep(void)
{
    SweepNames none = { 0 }; Buf all = { 0 };
    /* a clean log: every line comes through, letter by letter */
    for (int i = 0; i < ATENGINE; i++) { if (!AtSwept(AT_ENGINE[i], &none, 1, AT_ENGINE[i])) return 9251; BufAdd(&all, AT_ENGINE[i], strlen(AT_ENGINE[i])); BufAdd(&all, "\n", 1); }
    for (int i = 0; i < NML; i++) {                                      /* and the names in MEASURES are all known words: a word list that is out of date is noticed here */
        char t[80]; sprintf(t, "%s", MEASURES[i].start); int n = (int)strlen(t); while (n && t[n - 1] == ' ') t[--n] = 0;
        if (!AtSwept(t, &none, 0, t)) return 9251;
        for (const char *p = t; *p; ) { char w[80]; int k = 0; while (*p && !isalnum((unsigned char)*p)) p++; while (isalnum((unsigned char)*p)) w[k++] = *p++; w[k] = 0; wchar_t x[80]; for (int c = 0; c <= k; c++) x[c] = (wchar_t)w[c]; if (k && !SweepWordGood(x, k)) return 9251; }
    }
    static const char *const PCS[] = { "CPU:      13th Gen Intel(R) Core(TM) i9-13900KF (32 threads)", "CPU:      AMD Ryzen 7 7800X3D 8-Core Processor (16 threads)", "CPU:      Intel(R) Xeon(R) CPU E5-2699 v4 @ 2.20GHz (44 threads)",
        "GPU 1:    NVIDIA GeForce RTX 5060 Ti, 8 GB, driver 581.80 (32.0.15.8180)", "GPU 2:    AMD Radeon RX 7900 XTX, 24 GB, driver 32.0.21025.1024", "Windows:  Windows 11 24H2 (build 26100)", "Screen:   2560x1440 @ 165 Hz",
        "format=1 | launcher=v1.3.5.1-test12 | game=PPSA23566 01.006.000 | ran=1234 s | exit=0xC0000005 | install=0123456789abcdef | language=pt-BR | skipped=12", "  Lightbar color               #123456", "  Console language             English - UK (18)" };
    for (int i = 0; i < (int)(sizeof PCS / sizeof PCS[0]); i++) if (!AtSwept(PCS[i], &none, 0, PCS[i])) return 9251;
    /* what stays of a path, and the other marks */
    static const char *const WANT[][2] = {
        { "pc module: 0x00007ffb1a2b3c4d = C:\\Windows\\System32\\DriverStore\\nv a\\nvoglv64.dll+0x12ab3f", "pc module: <addr> = <path>nvoglv64.dll+0x12ab3f" },
        { "pc module: 0x00007ff7a1b2c3d4 = D:\\Games\\UFC 6\\kyty_emulator.exe+0x345678", "pc module: <addr> = <path>kyty_emulator.exe+0x345678" },
        { "stack module: 0x00007ff7a1b2c3d4 = D:\\Games\\UFC 6\\kyty_emulator.exe+0x1", "stack module: <addr> = <path>kyty_emulator.exe+0x1" },
        { "rax=6e686f6a5c737265 rbx=0000000000010000 rcx=00007ff7a1b2c3d4 rdx=0001000000000000", "rax=<value> rbx=<addr> rcx=<addr> rdx=<value>" },
        { "rsi=fffffffffffeffff rdi=ffffffffffff0000 rbp=0000000000000000 rsp=000000d8f5f3f8a0", "rsi=<value> rdi=ffffffffffff0000 rbp=0000000000000000 rsp=<addr>" },
        { "LoadLibraryExW failed for C:\\Users\\Bob Q\\my games\\sl.interposer.dll (error 1114)", "LoadLibraryExW failed for <path>sl.interposer.dll (error 1114)" },
        { "Can't open D:\\a b.c\\d e\\f g.bin: error 5", "Can't open <path>: error 5" },
        { "file D:\\a b\\c d.png and E:\\x y\\z.dll+0x12 failed", "file <path> and <path>z.dll+0x12 failed" },
        { "file D:\\a b\\c d and E:\\x y\\z.dll+0x12 failed", "file <path> <path>z.dll+0x12 failed" },
        { "file C:\\my.bin folder\\Boris error 5", "file <path>" }, { "file C:\\Users\\Boris error 5", "file <path>" },
        { "file C:\\x\\a.binary error 5", "file <path>" },                /* .bin in the middle of a word is no extension */
        { "file C:\\x\\a.txt copy.txt failed", "file <path> failed" },
        { "fill-write-exact: cs=72656c6cbcc34d00 d098d0b2d0b0d0bd bound", "fill-write-exact: cs=<id> <id> bound" }, { "fill-write-exact: cs=0442044304430435 0x4304420444043504 bound", "fill-write-exact: cs=<id> <id> bound" },      /* a stranger's name, from both ends */
        { "file C:\\x\\a.txt Boris failed", "file <path> <...> failed" },
        { "Error: condition (copy.srcSubresource.layerCount != copy.dstSubresource.layerCount) is true in D:\\a\\K U\\src\\swapchain.cpp:292", "Error: condition (copy.srcSubresource.layerCount != copy.dstSubresource.layerCount) is true in <path>swapchain.cpp:292" },
        { "Boris Lav Qvist Zorb Mumu said it in D:\\a\\src\\swapchain.cpp:292", "<...> said it in <path>swapchain.cpp:292" },
        { "Error: condition (serial == 77123) is true in src\\swapchain.cpp:292", "Error: condition (<...> == <id>) is true in <path>swapchain.cpp:292" },
        { "player J o h n is ready", "player <...> is ready" }, { "player J.o.h.n is ready", "player <...> is ready" },
        { "unknown option: Shadow", "unknown option: <...>" }, { "missing value for --Master", "missing value for <...>" }, { "invalid boolean for J: Al", "invalid boolean for <...>" },
        { "fill-write-exact: cs=7265737568617368 0x0000004a6f686e bound", "fill-write-exact: cs=<id> <id> bound" }, { "saved 79267955 bytes, 33554432 more", "saved 79267955 bytes, 33554432 more" },
        { "in D:\\a\\KytyPS5-UFC6\\KytyPS5-UFC6\\src\\graphics\\x y\\vulkanCommon.cpp:182", "in <path>vulkanCommon.cpp:182" },
        { "Vulkan pipeline cache: saved 79267955 bytes to _PipelineCache\\PPSA23566.bin", "Vulkan pipeline cache: saved 79267955 bytes to <path>" },
        { "DLSS: on, model folder C:\\Games\\UFC 6\\dlss", "DLSS: on, model folder <path>" },
        { "open \"C:\\x y\\z.txt\" again", "open \"<path>\" again" },
        { "driver v1.3.5.1 at 10.0.0.1:80", "driver v1.3.5.1 at <address>:80" },
        { "mods:   JohnSmith.dll (new)", "mods:   <...>" }, { "mods:   Dave.Petersen-photo.sys (new)", "mods:   <...>" }, { "mods:   0171555123.bin (new)", "mods:   <...>" },
        { "mods:   Data/Win32/glove_red.bin", "mods:   <...>" }, { "mods:   Anna_Kowalska.h", "mods:   <...>" },
        { "mods: left out: assets/JohnSmith.dll: a link out of the mods folder is not followed", "mods: left out: <...>" },
        { "mods: left out: Dave.Petersen-photo.sys: program code is not used from a mod", "mods: left out: <...>" },
        { "game-folder: read-only for the game, refused to create 0171555123.bin", "game-folder: read-only for the game, refused to <...>" },
        { "file-path: refused, it goes out of its folder: /download0/../JohnSmith.dll", "file-path: refused, it goes out of its folder: <...>" },
        { "file-path: 12 paths of the game were refused, they go out of their folder", "file-path: 12 paths of the game were refused, they go out of their folder" },
        { "mods: 4 files from the mods folder: 2 in place of the game's own, 2 new to the game", "mods: 4 files from the mods folder: 2 in place of the game's own, 2 new to the game" },
        { "game-folder: the game used 2 of 26 mod files (looked for 3 times), 1 writes refused", "game-folder: the game used 2 of 26 mod files (looked for 3 times), 1 writes refused" },
        { "pad: gamepad 1 (Max's pad) is player 1", "pad: gamepad 1 (<...>) is player 1" } };
    for (int i = 0; i < (int)(sizeof WANT / sizeof WANT[0]); i++) if (!AtSwept(WANT[i][0], &none, 1, WANT[i][1])) return 9251;

    if (!AtSwept("file C:\\x\\a.txt Borislav failed", &none, 0, "file <path>")) return 9251;      /* fields 1 to 3 have no word list for what stands behind a path */
    static const struct { const char *t; int found; } IP6[] = { { "call fe80::1ff:fe23:4567:890a", 2 }, { "call fe80::<...>:fe23:4567:890a now", 2 }, { "call 2001:db8::1", 2 }, { "[2001:db8:85a3:0:0:8a2e:370:7334]:80", 2 }, { "call ::ffff:c000:280", 2 },
        { "vk::Result a::b ab::<...>::Cache 12:30:45 x.cpp:12: 0x12:0x34 <...>:<...>::<...> gt: 1:2 std::dec", 0 } };
    for (int i = 0; i < (int)(sizeof IP6 / sizeof IP6[0]); i++) if (AutoShapes(IP6[i].t, strlen(IP6[i].t), &none) != IP6[i].found) { if (g_atDump) printf("ip6 %s\n", IP6[i].t); return 9254; }

    for (int p = 0; p < (int)(sizeof AT_WHO / sizeof AT_WHO[0]); p++) {
        const AtWho *who = &AT_WHO[p]; SweepNames s = { 0 }; AutoJob *j = (AutoJob *)malloc(sizeof *j); AutoReport r; Buf log = { 0 }, body; int bad = 0;
        const wchar_t *const names[4] = { who->user, who->pc, who->player, who->also };
        if (!j) return 9252;
        AtNames(&s, who);
        if (!p && !AtSwept("open \x1b[Zoltan \x1b[91mfile\x1b[0m", &s, 0, "open <user> file")) bad = 9252;      /* only a colour is a colour */
        AtJob(j, L"C:\\nowhere", L"", who->player);
        for (int k = 0; k < ATWAYS; k++) for (int n = 0; n < 4; n++) { AtLine(&log, k, names[n]); BufAdd(&log, AT_ENGINE[(k * 4 + n) % ATENGINE], strlen(AT_ENGINE[(k * 4 + n) % ATENGINE])); BufAdd(&log, "\n", 1); }
        for (int k = 0; k < (int)(sizeof AT_PLANTS / sizeof AT_PLANTS[0]); k++) { BufAdd(&log, AT_PLANTS[k], strlen(AT_PLANTS[k])); BufAdd(&log, k & 1 ? "\r\n" : "\n", k & 1 ? 2 : 1); }
        {   char acp[200]; int n = WideCharToMultiByte(CP_ACP, 0, who->user, -1, acp, 200, NULL, NULL); if (n > 1) { BufAdd(&log, "user ", 5); BufAdd(&log, acp, (size_t)n - 1); BufAdd(&log, "\n", 1); } }   /* in Windows' own code page */
        AtLine(&log, 10, who->user); log.n--; log.p[log.n] = 0;          /* a last line that is not finished */
        lstrcpynW(j->s.logName, who->user, 96);
        _snwprintf(j->extra, 2048, L"Launcher: v1.4-test1 (public)\r\nCheats on: Infinite stamina, %s, C:\\Users\\%s\\Sperling\r\n", who->player, who->user);
        AtMake(&r, j, &log, &s, &body, 1);
        for (int k = 0; k < 7 && who->secret[k] && !bad; k++) if (AtBodyHas(&body, who->secret[k])) bad = 9252;
        for (int k = 0; k < (int)(sizeof AT_GONE / sizeof AT_GONE[0]) && !bad; k++) if (AtBodyHas(&body, AT_GONE[k])) bad = 9252;
        if (!bad && AutoLeaks(&body, &AUTO_MADE, &s)) bad = 9253;
        for (int i = 0; i < ATENGINE && !bad; i++) if (!r.f[4].p || !strstr(r.f[4].p, AT_ENGINE[i])) bad = 9251;      /* and the log around it is still there */
        for (int i = 0; i < NAUTO && !bad; i++) {                        /* a second time changes nothing */
            if (!AtSame(&r.f[i], &s, i < 3 ? 0 : 1)) bad = 9253;
        }
        /* the check finds each kind of thing when the sweep did not run */
        static const struct { const wchar_t *what; int found; } RAW[] = { { L"C:\\x", 1 }, { L"D:/x", 1 }, { L"\\\\s\\x", 1 }, { L"a@b.de", 2 }, { L"x%5Cy", 1 }, { L"ftp://x", 1 }, { L"203.0.113.77", 2 }, { L"00-9A-2B-3C-4D-5E", 2 },
            { L"00:9a:2b:3c:4d:5e", 2 }, { L"S6Z2NF0W512345X", 3 }, { L"rax=6e686f6a5c737265", 5 }, { L"r9 =0000000000626f42", 5 }, { L"cs=6e686f6a5c737265", 6 }, { L"v32.0.15.8180 5.5.5 1.2.3.4.5 ran=123456 rax=ffffffffffffffea", 0 }, { NULL, 6 } };
        for (int k = 0; k < (int)(sizeof RAW / sizeof RAW[0]) && !bad; k++) {
            AutoReport q; Buf qb = { 0 }; ZeroMemory(&q, sizeof q);
            BufF(&q.f[k % NAUTO], L"line %s now", RAW[k].what ? RAW[k].what : who->user); AutoBody(&q, &AUTO_MADE, &qb);
            const int found = AutoLeaks(&qb, &AUTO_MADE, &s);
            if (found != RAW[k].found) { bad = 9254; if (g_atDump) printf("check %d gives %d\n", k, found); }
            free(qb.p); AutoFree(&q);
        }
        AutoFree(&r); free(body.p); free(log.p); free(j); SweepFree(&s);
        if (bad) return bad;
    }

    /* a piece of a name as a number of 16 hex digits: as UTF-8 and with two bytes a letter, in both directions, from every place on */
    for (int p = 0; p < (int)(sizeof AT_WHO / sizeof AT_WHO[0]); p++) {
        SweepNames s = { 0 }; const wchar_t *const names[3] = { AT_WHO[p].user, AT_WHO[p].pc, AT_WHO[p].player }; int bad = 0;
        AtNames(&s, &AT_WHO[p]);
        for (int k = 0; k < 6 && !bad; k++) {
            unsigned char b[200]; int n; const wchar_t *name = names[k % 3];
            if (k < 3) n = WideCharToMultiByte(CP_UTF8, 0, name, -1, (char *)b, 200, NULL, NULL) - 1; else { n = (int)wcslen(name) * 2; memcpy(b, name, (size_t)n); }
            for (int at = -4; at + 4 <= n && !bad; at += 1 + (k > 2)) for (int back = 0; back < 2 && !bad; back++) {
                char hex[17], line[100]; Buf x = { 0 }, body = { 0 }; AutoReport q;
                for (int i = 0; i < 8; i++) { const int c = at + (back ? 7 - i : i); sprintf(hex + 2 * i, "%02x", c < 0 ? 1 : c < n ? b[c] : 0); }      /* (a byte 1 in front: it does not read as text as a whole) */
                sprintf(line, "fill-write-exact: cs=%s groups=16x1x1", hex); BufAdd(&x, line, strlen(line)); ZeroMemory(&q, sizeof q); BufAdd(&q.f[4], line, strlen(line)); AutoBody(&q, &AUTO_MADE, &body);
                SweepText(&x, &s, 1);
                if (!x.p || strstr(x.p, hex) || AutoShapes(line, strlen(line), &s) != 7 || AutoLeaks(&body, &AUTO_MADE, &s) != 7) { bad = 9252; if (g_atDump) printf("hex %d %d %s\n", p, k, hex); }
                free(x.p); free(body.p); AutoFree(&q);
            }
        }
        SweepFree(&s);
        if (bad) return bad;
    }

    {   /* names that are the engine's words, or one or two letters: out where a name stands, and nowhere else */
        static const wchar_t *const SHORT[] = { L"Shadow", L"Master", L"J", L"Al" };
        for (int i = 0; i < 4; i++) {
            SweepNames s = { 0 }; Buf log = { 0 }; int bad = 0; char n[20], in[200]; sprintf(n, "%ls", SHORT[i]);
            SweepAdd(&s, SHORT[i], SW_PLAYER);
            BufAdd(&log, all.p, all.n); SweepText(&log, &s, 1); if (!log.p || log.n + 1 != all.n || memcmp(log.p, all.p, log.n)) bad = 9260;      /* a real log stays whole */
            static const char *const SHOWN[][2] = { { "player %s is ready", "player <player> is ready" }, { "user name=\"%s\"", NULL }, { "Welcome, %s!", "Welcome, <player>!" }, { "%s has joined", "<player> has joined" }, { "it is %s's turn", "it is <player>'s turn" },
                { "unknown option: --user-name %s", "unknown option: <...>" }, { "missing value for %s", "missing value for <...>" }, { "invalid user name: %s", NULL }, { "MsgDialog user message (button type 0): %s", NULL }, { "text keyboard: %s", NULL } };
            for (int k = 0; k < (int)(sizeof SHOWN / sizeof SHOWN[0]) && !bad; k++) {
                sprintf(in, SHOWN[k][0], n); if (SHOWN[k][1] && k < 5 && !AtSwept(in, &s, 0, SHOWN[k][1])) bad = 9260;
                Buf x = { 0 }; BufAdd(&x, in, strlen(in)); SweepText(&x, &s, 1); if (x.p && strstr(x.p, k == 5 ? "--" : n)) bad = 9260;
                if (bad && g_atDump) printf("name %s: %s -> %s\n", n, in, x.p ? x.p : ""); free(x.p);
            }
            free(log.p); SweepFree(&s);
            if (bad) return bad;
        }
    }

    {   /* names that are ordinary words, and very short ones: the log stays whole, what they stand in as names goes */
        SweepNames s = { 0 }; Buf log = { 0 }; int bad = 0;
        static const wchar_t *const WORDS[] = { L"User", L"Admin", L"Player", L"frame", L"x", L"Al", L"60", L"n", L"ms", L"PC" };
        for (int i = 0; i < 10; i++) SweepAdd(&s, WORDS[i], i % 3 == 0 ? SW_USER : i % 3 == 1 ? SW_PC : SW_PLAYER);
        BufAdd(&log, all.p, all.n); SweepText(&log, &s, 1);
        if (!log.p || log.n + 1 != all.n || memcmp(log.p, all.p, log.n)) bad = 9260;
        if (!AtSwept("Settings: C:\\Users\\User\\x of Admin", &s, 1, "Settings: <path>") || !AtSwept("the player Al is ready, not Alan", &s, 0, "the player <player> is ready, not Alan") ||
            !AtSwept("started by Administrator", &s, 0, "started by <pc>")) bad = 9260;
        free(log.p); SweepFree(&s);
        if (bad) return bad;
    }
    free(all.p);
    return 0;
}

/* Many made-up logs: lines, names and dirt in any order, cut anywhere. */
static int AtRandom(int rounds)
{
    static const char *const DIRT[] = { "\\", "/", ":/", "://", "%", "%4", "%41", "@", "\"", " ", "\t", "\r", "::", "..", "0x", "\xC3", "\xED\xA0\x80", "\x01", "a:", "users/", "S-1-", "\x1b[", "-", "_", "1234567890123456", "ab-cd-ef-01-23-45" };
    for (int i = 0; i < rounds; i++) {
        const AtWho *who = &AT_WHO[SelfTestNext(5)]; const wchar_t *const names[4] = { who->user, who->pc, who->player, who->also };
        SweepNames s = { 0 }; Buf log = { 0 }, body = { 0 }; AutoReport r; int bad = 0;
        AtNames(&s, who); ZeroMemory(&r, sizeof r);
        for (int l = 0, n = 5 + SelfTestNext(40); l < n; l++) {
            const size_t from = log.n; const int what = SelfTestNext(10);
            if (what < 4) AtLine(&log, SelfTestNext(ATWAYS), names[SelfTestNext(4)]);
            else { const char *t = what < 7 ? AT_ENGINE[SelfTestNext(ATENGINE)] : AT_PLANTS[SelfTestNext((int)(sizeof AT_PLANTS / sizeof AT_PLANTS[0]))]; BufAdd(&log, t, strlen(t)); BufAdd(&log, "\n", 1); }
            if (!SelfTestNext(4)) {                                      /* dirt behind a word of it: never in the middle of a name, which would be another name */
                size_t at = from + (size_t)SelfTestNext((int)(log.n - from)); const char *d = DIRT[SelfTestNext((int)(sizeof DIRT / sizeof DIRT[0]))];
                while (at < log.n && log.p[at] != ' ' && log.p[at] != '\n') at++;
                Buf rest = { 0 }; if (at < log.n) BufAdd(&rest, log.p + at, log.n - at);
                log.n = at; if (isalnum((unsigned char)*d)) BufAdd(&log, " ", 1);     /* 203.0.113.770 would be no address any more */
                BufAdd(&log, d, strlen(d)); if (rest.n) BufAdd(&log, rest.p, rest.n); free(rest.p);
            }
        }
        for (int k = 0; k < NAUTO; k++) BufAdd(&r.f[k], log.p, log.n);   /* every field gets all of it */
        AutoSweep(&r, &s, 1); AutoBody(&r, &AUTO_MADE, &body);
        for (int k = 0; k < 7 && who->secret[k] && !bad; k++) if (AtBodyHas(&body, who->secret[k])) bad = 9252;
        for (int k = 0; k < 3 && !bad; k++) if (AtBodyHas(&body, k == 0 ? L"sperling" : k == 1 ? L"\\" : L"203.0.113")) bad = 9252;
        for (int k = 3; k < NAUTO && !bad; k++) if (!r.f[k].p || AtHas(r.f[k].p, r.f[k].n, L"boris")) bad = 9252;      /* a stranger's name: in the log's fields */
        if (!bad && AutoLeaks(&body, &AUTO_MADE, &s)) bad = 9253;
        if (bad && g_atDump) { WriteBuf(L"at-log.txt", &log); WriteBuf(L"at-body.txt", &body); for (int k = 0; k < NAUTO; k++) { wchar_t p[40]; _snwprintf(p, 40, L"at-field%d.txt", k); WriteBuf(p, &r.f[k]); } }
        AutoFree(&r); free(body.p); free(log.p); SweepFree(&s);
        if (bad) return bad;
    }
    return 0;
}

static int AtUnits(const Buf *b) { return b->n ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, b->p, (int)b->n, NULL, 0) : 0; }   /* 0 = also when a letter is cut in half */
/* The window of 3,900 draws whole, and behind it two short ones, the heavier in front: each "gt-where:" with "gt-fork:" and "gt-fork2:" directly behind it. */
static int AtInOrder(const char *p, const char *const two[2])
{
    static const char *const DRAWS[3] = { "| draws=3900 ", "| draws=1700 ", "| draws=1600 " };
    for (int w = 0; w < 3; w++) {
        p = strstr(p, DRAWS[w]); if (!p) return 0;
        const char *l = strchr(p, '\n');
        for (int x = 0; w && x < 2; x++) { if (!l || strncmp(l + 1, two[x], strlen(two[x]))) return 0; l = strchr(l + 1, '\n'); }
    }
    return !strstr(p + 1, "| draws=");
}
static int AtSizes(const wchar_t *root)
{
    AutoJob *j = (AutoJob *)malloc(sizeof *j); AutoReport r; SweepNames none = { 0 }; Buf log = { 0 }, body; int bad = 0; char t[200];
    if (!j) return 9255;
    AtJob(j, root, L"", L"Player");
    for (int i = 0; i < 30000; i++) { sprintf(t, "core reserve: %d physical cores\n%s", i, i % 100 ? "" : "latency: n 5, out 0\n"); BufAdd(&log, t, strlen(t)); }
    AtMake(&r, j, &log, &none, &body, 0);                                /* nothing went wrong: small */
    for (int i = 0; i < NAUTO; i++) if (AtUnits(&r.f[i]) > AUTO_MOST[0][i] || !r.f[i].n) bad = 9255;
    if (AtUnits(&r.f[4]) < AUTO_MOST[0][4] - 60 || AtUnits(&r.f[5]) < AUTO_MOST[0][5] - 60 || AUTO_MOST[0][3] != 11000 || AUTO_MOST[0][4] != 6000 || AUTO_MOST[0][5] != 8000 || strncmp(r.f[4].p, "core reserve: 0 physical cores\n", 31) || strcmp(r.f[5].p + r.f[5].n - 34, "core reserve: 29999 physical cores")) bad = 9255;
    AutoFree(&r); free(body.p);
    AtMake(&r, j, &log, &none, &body, 1);
    for (int i = 0; i < NAUTO; i++) if (AtUnits(&r.f[i]) > AUTOMAX || !r.f[i].n) bad = 9255;
    if (AtUnits(&r.f[4]) < AUTOMAX - 60 || AtUnits(&r.f[5]) < AUTOMAX - 60) bad = 9255;                                       /* full, in whole lines */
    if (strncmp(r.f[4].p, "core reserve: 0 physical cores\nlatency: n 5, out 0\ncore reserve: 1 ", 60) || strcmp(r.f[4].p + r.f[4].n - 6, " cores")) bad = 9255;
    if (strcmp(r.f[5].p + r.f[5].n - 34, "core reserve: 29999 physical cores")) bad = 9255;
    if (strncmp(r.f[5].p, "core reserve: ", 14) || strstr(r.f[5].p, "latency:")) bad = 9255;                               /* the periodic lines are not in the end */
    AutoFree(&r); free(body.p); free(log.p);
    /* the draw workers' lines and those of one whole frame are whole in field 4, however long the lines in front of them are: two with 1,990 letters, and the longest of each that there is.
       The two more windows of the workers are all there where the lines are as long as in a real game; where they are not, the lightest gives way */
    for (int run = 0; run < 4 && !bad; run++) {
        static char lg[60000], pad[2000]; Buf l = { 0 }; const char *two[2] = { NULL, NULL }, *six[6] = { NULL }; int k = 0;
        static const char *const FRAME[6] = { "gt-time: ", "gt-threads: ", "gt-frame: ", "gt-frame-passes: ", "gt-frame-shaders: ", "gt-frame-steps: " };
        const int crash = run & 1, real = run >> 1;
        for (int i = 0; i < ATENGINE; i++) for (int w = 0; w < 2; w++) if (!strncmp(AT_ENGINE[i], w ? "gt-fork2: " : "gt-fork: ", w ? 10 : 9)) two[w] = AT_ENGINE[i];
        for (int i = 0; i < ATENGINE; i++) for (int w = 0; w < 6; w++) if (!six[w] && !strncmp(AT_ENGINE[i], FRAME[w], strlen(FRAME[w]))) six[w] = AT_ENGINE[i];
        if (!two[0] || !two[1] || !six[0] || !six[1] || !six[2] || !six[3] || !six[4] || !six[5]) { bad = 9255; break; }
        pad[0] = 0; for (int i = 0; i < (real ? 25 : 90); i++) strcpy(pad + 20 * i, " release-mem=491/564");
        k += sprintf(lg + k, "core reserve: 6 physical cores\nmemroutes: v=1 sparse=1/1 spq=1 spspace=1048576MiB\n");
        for (int w = 0; w < 3; w++) {                                    /* the second one is the heaviest fight */
            k += sprintf(lg + k, "fork-draws: forks=%d | stops:%s\nfork-runs: s=5.0 frames=%d%s | end\n", w, pad, w, pad);
            k += SelfTestWindow(lg + k, w == 1 ? 3900 : w ? 1700 : 1600, 89, "15.3", 15); k += sprintf(lg + k, "%s\n%s\n", two[0], two[1]);
            for (int x = 0; x < 6; x++) k += sprintf(lg + k, "%s\n", w == 1 ? six[x] : x == 0 ? "gt-time: n=7 fps=50.0 p99=30.0 | fights=1" : x == 2 ? "gt-frame: draws=7/7" : "gt-frame-steps: kinds=1");
            k += sprintf(lg + k, "latency: n 5, out 0\n");
        }
        BufAdd(&l, lg, (size_t)k); AtMake(&r, j, &l, &none, &body, crash);
        if (!r.f[3].p || !strstr(r.f[3].p, two[0]) || !strstr(r.f[3].p, two[1]) || !strstr(r.f[3].p, "\nfork-draws: forks=1 |") || !strstr(r.f[3].p, "\nfork-runs: s=5.0 frames=1 ") ||
            !strstr(r.f[3].p, "\ncore reserve: 6 ") || (real && !AtInOrder(r.f[3].p, two)) || strstr(r.f[3].p, "\ngt-frame: draws=7/7") || !strstr(r.f[3].p, "| draws=3900 ") || AtUnits(&r.f[3]) > (crash ? AUTOMAX : 12000)) bad = 9255;
        if (!bad && strncmp(r.f[3].p, "launcher: whole game: 3 of 3 windows of 30 seconds are fights | FPS median 50, lowest 50, highest 54 | ", 97)) bad = 9255;
        for (int x = 0; x < 6 && !bad; x++) {                            /* whole lines, one behind the other, of the heaviest 30 seconds and of no other */
            const char *at = strstr(r.f[3].p, six[x]);
            if (!at || at[-1] != '\n' || (at[strlen(six[x])] != '\n' && at[strlen(six[x])]) || (x != 1 && x < 5 && strncmp(at + strlen(six[x]) + 1, six[x + 1], strlen(six[x + 1])))) bad = 9255;
        }
        for (int least = 4000; least >= 1500 && !bad; least -= 2500) {   /* when the form takes only so much of the field: the speed and the limit are there, and with 4,000 the workers' two */
            Buf cut = { 0 }; BufAdd(&cut, r.f[3].p, r.f[3].n); AutoCap(&cut, least, 0);
            const char *const HAS[] = { "launcher: whole game: ", "\ngt-where: ", six[0], six[1], "\ngt-cache: ", "\ngt-buffers: ", two[0], two[1], "\nmemroutes: " };
            for (int x = 0; x < (least == 4000 ? 9 : 6); x++) if (!strstr(cut.p, HAS[x])) bad = 9255;
            if (g_atDump && real) { printf("field 4 has %d letters; cut at %d it has:", AtUnits(&r.f[3]), least); for (const char *c = cut.p; c; c = (c = strchr(c, '\n')) ? c + 1 : NULL) printf(" %.*s", (int)strcspn(c, ":\n"), c); printf("\n"); }
            free(cut.p);
        }
        if (bad && g_atDump) printf("run %d, field 4 has %d letters:\n%s\n", run, AtUnits(&r.f[3]), r.f[3].p);
        AutoFree(&r); free(body.p); free(l.p);
    }
    for (int k = 0; k < 4 && !bad; k++) {                                /* one line that is too long, of letters with 2, 3 and 4 bytes */
        static const char *const LETTER[4] = { "a", "\xC3\xA9", "\xED\x95\x9C", "\xF0\x9F\x98\x80" };
        for (int end = 0; end < 2; end++) {
            Buf b = { 0 }; for (int i = 0; i < 31000; i++) BufAdd(&b, LETTER[k], strlen(LETTER[k]));
            AutoCap(&b, AUTOMAX, end); if (AtUnits(&b) != AUTOMAX) bad = 9255;
            free(b.p);
        }
    }
    free(j);
    return bad;
}

static int AtBody(void)
{
    AutoReport r; Buf b = { 0 }; int bad = 0; char all[256]; int n = 0;
    ZeroMemory(&r, sizeof r);
    BufAdd(&r.f[0], "a b&c=\xC3\xA4\xE2\x82\xAC\n+%*-._~", 19); BufAdd(&r.f[5], "end", 3);
    AutoBody(&r, &AUTO_MADE, &b);
    if (!b.p || strcmp(b.p, "entry.1000001=a+b%26c%3D%C3%A4%E2%82%AC%0A%2B%25*-._%7E&entry.1000002=&entry.1000003=&entry.1000004=&entry.1000005=&entry.1000006=end")) bad = 9256;
    AutoFree(&r); free(b.p); ZeroMemory(&b, sizeof b);
    for (int c = 1; c < 256; c++) all[n++] = (char)c;
    BufAdd(&r.f[3], all, (size_t)n); AutoBody(&r, &AUTO_MADE, &b);
    for (const char *p = b.p; p && *p; p++) if (!isalnum((unsigned char)*p) && !strchr("%+&=-._*", *p)) bad = 9256;
    Buf d = { 0 }; if (!b.p || !AutoDecode(b.p, &AUTO_MADE, 3, &d) || d.n != (size_t)n || memcmp(d.p, all, d.n)) bad = 9256;
    free(d.p); AutoFree(&r); free(b.p);
    return bad;
}

/* The stand-in for Google: looks at the player's copy at the moment of sending, and gives the answer it is told to. */
static struct { int calls, answer, bad; LaunchConfig cfg; Buf last; } g_atPost;
static int AtPost(const Buf *body, const AutoForm *form)
{
    wchar_t path[MAX_PATH]; Buf copy = { 0 }; const char *p;
    g_atPost.calls++; free(g_atPost.last.p); ZeroMemory(&g_atPost.last, sizeof g_atPost.last); BufAdd(&g_atPost.last, body->p, body->n);
    AutoCopyPath(&g_atPost.cfg, 1, path);
    if (!ReadTrimmed(path, &copy, 4u << 20, 0) || !copy.p || strncmp(copy.p, AUTO_HEAD, sizeof AUTO_HEAD - 1)) { free(copy.p); g_atPost.bad = 1; return 0; }
    p = copy.p + sizeof AUTO_HEAD - 1;
    for (int i = 0; i < NAUTO; i++) {                                    /* the copy is the six headlines and exactly what the body holds */
        char head[120]; Buf t = { 0 };
        sprintf(head, "\r\n===== %d of 6: %s =====\r\n", i + 1, AUTO_TITLE[i]);
        if (!AutoDecode(body->p, form, i, &t) || strncmp(p, head, strlen(head)) || (size_t)(copy.p + copy.n - p) < strlen(head) + t.n + 2 || memcmp(p + strlen(head), t.p, t.n) || strncmp(p + strlen(head) + t.n, "\r\n", 2)) g_atPost.bad = 1;
        p += strlen(head) + t.n + 2; free(t.p);
    }
    if (p != copy.p + copy.n) g_atPost.bad = 1;
    free(copy.p);
    return g_atPost.answer;
}
/* Whether field 1 of the last report says skipped=n. */
static int AtSkipped(int n)
{
    Buf t = { 0 }; char want[30]; sprintf(want, " | skipped=%d", n);
    const int same = g_atPost.last.p && AutoDecode(g_atPost.last.p, g_autoForm, 0, &t) && t.n > strlen(want) && !strcmp(t.p + t.n - strlen(want), want);
    free(t.p);
    return same;
}
static int AtSending(const wchar_t *root, const wchar_t *logPath)
{
    AutoJob *j = (AutoJob *)malloc(sizeof *j); wchar_t w[MAX_PATH], id[17], id2[17], fine[MAX_PATH]; DWORD d; int bad = 0; Buf t = { 0 };
    if (!j) return 9257;
    LaunchAutoReportTest(3); g_autoPost = AtPost; ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200;
    JoinPath(fine, MAX_PATH, root, L"fine_play.log"); BufAdd(&t, AT_ENGINE[0], strlen(AT_ENGINE[0])); BufAdd(&t, "\n", 1); WriteBuf(fine, &t);
    AtJob(j, root, fine, L"Player"); j->s.exitCode = 0; g_atPost.cfg = j->cfg;
#define NEED(x) do { if (!bad && !(x)) { bad = 9257; if (g_atDump) printf("line %d: %s\n", __LINE__, #x); } } while (0)
#define NEWDAY() RegWriteDword(L"launch.report_day", 20200101)
    NEED(AutoSend(j) == -1 && !g_atPost.calls && LaunchPlayNeedsYes());  /* nobody was asked */
    LaunchAutoReportSet(0); NEED(AutoSend(j) == -1 && !g_atPost.calls && LaunchPlayNeedsYes());  /* no */
    LaunchAutoReport(j->v, &j->cfg, j->extra, &j->s, NULL, 0); NEED(!g_atPost.calls);
    LaunchAutoReportSet(1); RegWriteStr(L"launch.report_due", fine);
    NEED(LaunchAutoReportState(w, 40) == -1);
    NEED(AutoSend(j) == 1 && g_atPost.calls == 1 && AtSkipped(0) && LaunchAutoReportState(w, 40) == 1 && wcslen(w) == 16);
    NEED(RegReadStr(L"launch.report_due", w, MAX_PATH) && !w[0]);        /* one try */
    NEED(LaunchAutoReportCopy(&j->cfg, 0));
    LaunchAutoReport(j->v, &j->cfg, j->extra, &j->s, NULL, 0); Sleep(50); NEED(g_atPost.calls == 1);      /* no game has ended since */
    g_atPost.answer = 302; NEED(AutoSend(j) == 0 && g_atPost.calls == 2 && LaunchAutoReportState(w, 40) == 0);   /* the form wants a sign-in */
    NEED(!LaunchPlayNeedsYes());                                         /* PLAY asks for the yes, not for a report that arrived */
    g_atPost.answer = 200;
    NEED(AutoSend(j) == -1 && g_atPost.calls == 2);                      /* two a day when nothing went wrong */
    NEWDAY(); j->ran = 119; NEED(AutoSend(j) == -1); j->ran = -1; NEED(AutoSend(j) == -1 && g_atPost.calls == 2);      /* too short, or nobody knows */
    j->ran = 120; NEED(AutoSend(j) == 1 && g_atPost.calls == 3 && AtSkipped(4));      /* the one that did not arrive, one too many, two short ones */
    NEED(AutoSend(j) == 1 && AtSkipped(0));

    /* after a crash or an error: two a day, each cause once, however short the game was */
    j->ran = 5; j->s.exitCode = 0xC0000005u; NEED(AutoSend(j) == 1 && g_atPost.calls == 5);
    NEED(AutoSend(j) == -1 && g_atPost.calls == 5);                      /* the same again */
    static const char *const WHY[] = { "x\n--- Fatal Error ---\nread of 0x00007ffb1a2b3c4d failed\n", "x\n--- Fatal Error ---\nread of 0x00007ffb1a2b9999 failed\n", "x\nLast words (round 125): thread 5\n", "x\n--- Error ---\n\nother\n" };
    static const int GOES[] = { 1, -1, -1, 1, 1 };
    for (int i = 0; i < 5; i++) {                                        /* the second is the first one with another address, the third is one too many; it goes the next day */
        if (i == 3) NEWDAY();
        const char *const why = WHY[i < 3 ? i : i - 1]; t.n = 0; BufAdd(&t, why, strlen(why)); WriteBuf(fine, &t);
        j->s.exitCode = 1; NEED(AutoSend(j) == GOES[i]);
    }
    NEED(g_atPost.calls == 8); g_atPost.calls = 7;
    /* without network: the try counts for the day, but the crash is not done with: it goes out the next time, once */
    NEWDAY(); g_atPost.answer = 0; NEED(AutoSend(j) == 0); g_atPost.answer = 200; NEED(AutoSend(j) == 1 && AutoSend(j) == -1 && g_atPost.calls == 9);
    NEWDAY(); g_atPost.answer = 0; for (int i = 0; i < 2; i++) NEED(AutoSend(j) == 0); NEED(AutoSend(j) == -1 && g_atPost.calls == 11); g_atPost.answer = 200; NEED(AutoSend(j) == -1 && g_atPost.calls == 11);
    NEED(!LaunchPlayNeedsYes());                                         /* nor does it care about the network, or that there were enough today */
    g_atPost.calls = 7; RegWriteDword(L"launch.report_skipped", 1);
    NEWDAY(); j->s.exitKnown = 0; NEED(AutoSend(j) == 1 && AtSkipped(1) && g_atPost.calls == 8);      /* nobody saw it end: the log says that it was an error */
    NEED(RegReadDword(L"launch.report_crashes", &d) && d == 1 && RegReadDword(L"launch.report_count", &d) && d == 0);
    NEWDAY();
    lstrcpynW(j->cfg.runDir, L"C:\\no such folder\\here", MAX_PATH); NEED(AutoSend(j) == 0 && g_atPost.calls == 8);   /* no copy, no report */
    lstrcpynW(j->cfg.runDir, root, MAX_PATH);

    RegWriteStr(L"launch.report_due", logPath); lstrcpynW(j->s.logFile, logPath, MAX_PATH); NEWDAY();      /* the way of a real game: on a thread of its own */
    LaunchAutoReport(j->v, &j->cfg, j->extra, &j->s, NULL, 0);
    for (int i = 0; i < 300 && !bad && LaunchAutoReportState(w, 40) != 1; i++) Sleep(50);
    NEED(g_atPost.calls == 9 && LaunchAutoReportState(w, 40) == 1);
    {   Buf s = { 0 }; NEED(AutoDecode(g_atPost.last.p, g_autoForm, 2, &s) && !strncmp(s.p, "settings as they are now; the launcher was restarted since that game\n", 69)); free(s.p); }   /* this launcher started no game */
    AcquireSRWLockExclusive(&g_autoLock); ReleaseSRWLockExclusive(&g_autoLock);      /* that thread is done with the settings */

    /* a yes counts for what was sent then */
    NEWDAY(); RegWriteDword(L"launch.report_format", AUTOFORMAT - 1); NEED(LaunchAutoReportAsk() && !LaunchAutoReportOn() && AutoSend(j) == -1);
    LaunchAutoReportSet(1); NEED(!LaunchAutoReportAsk() && LaunchAutoReportOn());
    RegDeleteKeyValueW(HKEY_CURRENT_USER, Key(), L"launch.report_format"); NEED(LaunchAutoReportAsk() && !LaunchAutoReportOn() && AutoSend(j) == -1);      /* nobody knows for what the yes was */
    LaunchAutoReportSet(1);
    AutoReportDue(L"x"); NEED(RegReadStr(L"launch.report_due", w, MAX_PATH) && !wcscmp(w, L"x"));      /* a game starts: stored in a test version, never in a release */
    RegDeleteKeyValueW(HKEY_CURRENT_USER, Key(), L"launch.report_due"); g_ownVer = L"v1.4"; AutoReportDue(L"x"); g_ownVer = L"v1.4-test1"; NEED(!RegReadStr(L"launch.report_due", w, MAX_PATH));
    RegWriteDword(L"launch.report_format", AUTOFORMAT + 1); NEED(!LaunchAutoReportAsk() && LaunchAutoReportOn());      /* an older launcher sends less */
    LaunchAutoReportSet(0); NEED(!LaunchAutoReportAsk() && !LaunchAutoReportOn() && LaunchPlayNeedsYes());      /* a no stays a no, */
    RegWriteDword(L"launch.report_format", AUTOFORMAT + 1); NEED(!LaunchAutoReportAsk() && !LaunchAutoReportOn());
    RegWriteDword(L"launch.report_format", AUTOFORMAT - 1); NEED(LaunchAutoReportAsk() && !LaunchAutoReportOn() && LaunchPlayNeedsYes() && AutoSend(j) == -1);      /* but it answered another question */
    for (DWORD said = 0; said < 2; said++) { LaunchAutoReportStored(said, AUTOFORMAT - 1); NEED(LaunchAutoReportAsk() && LaunchPlayNeedsYes()); }      /* what v1.3.7-test7 and -test8 stored */
    LaunchAutoReportSet(1); NEED(!LaunchPlayNeedsYes());
    RegDeleteKeyW(HKEY_CURRENT_USER, Key()); NEED(!LaunchPlayNeedsYes() && !LaunchAutoReportOn() && LaunchAutoReportAsk() && AutoSend(j) == -1);      /* Windows kept nothing of the yes: he plays, nothing is sent, the next start asks */
    LaunchAutoReportSet(0); RegDeleteKeyW(HKEY_CURRENT_USER, Key()); NEED(LaunchPlayNeedsYes());
    for (int a = -1; a < 2; a++) for (int older = 0; older < 2; older++) {      /* a release and a build without the form ask for nothing, whatever is stored */
        LaunchAutoReportStored(a, older); NEED(LaunchPlayNeedsYes() == !(a == 1 && !older));
        g_ownVer = L"v1.4"; NEED(!LaunchPlayNeedsYes()); g_ownVer = L"v1.4-test1";
        g_autoForm = &AUTO_NONE; NEED(!LaunchPlayNeedsYes()); g_autoForm = &AUTO_MADE;
    }
    LaunchAutoReportSet(1);
    g_ownVer = L"v1.4"; NEED(LaunchAutoReportThere() == 0 && LaunchAutoReportOn() == 0 && AutoSend(j) == -1);     /* a release, whatever is stored */
    g_ownVer = L"v1.4-test1"; g_autoForm = &AUTO_NONE; NEED(!LaunchAutoReportThere() && !LaunchAutoReportOn() && AutoSend(j) == -1);
    NEED(g_atPost.calls == 9 && !g_atPost.bad);
    free(t.p); DeleteFileW(fine);
#undef NEED

    /* the launcher ends in the middle of storing an answer, after n values, whatever stood there before: only a yes that is stored whole is one at the next start */
    LaunchAutoReportTest(3);
    for (int on = 0; on < 2; on++) for (int a = -1; a < 2; a++) for (int older = -1; older < 3; older++) for (int left = 0; left < 7; left++) {
        LaunchAutoReportStored(a, older < 2 ? older : 0); if (older == 2) RegDeleteKeyValueW(HKEY_CURRENT_USER, Key(), L"launch.report_format");      /* -1: of a newer launcher, 2: without its number */
        const int before = LaunchAutoReportOn();
        g_regLeft = left; LaunchAutoReportSet(on); g_regLeft = -1; g_autoRun = 0;
        if (LaunchAutoReportOn() != (left ? on && left > 2 : before) && !bad) bad = 9293;
    }
    /* Windows stores nothing at all: in this run of the launcher the answer counts all the same */
    LaunchAutoReportStored(1, 0); g_regLeft = 0; LaunchAutoReportSet(0); g_autoPost = AtPost; g_atPost.calls = 0;
    if (!bad && (AutoAnswer() != 1 || LaunchAutoReportOn() || !LaunchPlayNeedsYes() || AutoSend(j) != -1 || g_atPost.calls)) bad = 9294;
    LaunchAutoReportStored(0, 0); LaunchAutoReportSet(1); if (!bad && (AutoAnswer() != -1 || LaunchPlayNeedsYes() || LaunchAutoReportOn())) bad = 9294;
    g_regLeft = -1; LaunchAutoReportStored(0, 0); g_regLeft = 0; LaunchAutoReportSet(1); if (!bad && (AutoAnswer() != 0 || LaunchPlayNeedsYes() || LaunchAutoReportOn())) bad = 9294;
    LaunchAutoReportSet(0); if (!bad && !LaunchPlayNeedsYes()) bad = 9294;
    g_regLeft = -1;

    /* the answer and the random number */
    LaunchAutoReportTest(3);
    if (!LaunchAutoReportAsk() || LaunchAutoReportOn() || RegReadStr(L"launch.report_id", w, 40)) bad = bad ? bad : 9250;
    LaunchAutoReportSet(1); AutoInstall(id, 0);
    if (LaunchAutoReportAsk() || !LaunchAutoReportOn() || wcslen(id) != 16) bad = bad ? bad : 9250;
    LaunchAutoReportSet(1); AutoInstall(id2, 1); if (wcscmp(id, id2)) bad = bad ? bad : 9250;
    LaunchAutoReportSet(0); AutoInstall(id2, 0); if (LaunchAutoReportAsk() || LaunchAutoReportOn() || id2[0]) bad = bad ? bad : 9250;
    LaunchAutoReportSet(1); AutoInstall(id2, 0); if (wcslen(id2) != 16 || !wcscmp(id, id2)) bad = bad ? bad : 9250;
    RegWriteDword(L"launch.auto_report", 7); if (!LaunchAutoReportAsk() || LaunchAutoReportOn()) bad = bad ? bad : 9250;   /* not an answer */
    LaunchAutoReportTest(4); LaunchAutoReportSet(1); if (LaunchAutoReportAsk() || LaunchAutoReportOn() || RegReadDword(L"launch.auto_report", &d)) bad = bad ? bad : 9250;
    static const AutoForm HALF = { "1FAIpQLSc-made-up_form-for-tests-0123456789", { "1000001", "1000002", "1000003", "", "1000005", "1000006" } },
                          TWICE = { "1FAIpQLSc-made-up_form-for-tests-0123456789", { "1000001", "1000002", "1000003", "1000003", "1000005", "1000006" } },
                          WORD = { "1FAIpQLSc-made-up_form-for-tests-0123456789", { "entry.1000001", "1000002", "1000003", "1000004", "1000005", "1000006" } },
                          LINK = { "https://docs.google.com/forms/d/e/1FAIpQLSc/viewform", { "1000001", "1000002", "1000003", "1000004", "1000005", "1000006" } };
    if (AutoFormState(&AUTO_FORM) < 0 || AutoFormState(&AUTO_NONE) || AutoFormState(&AUTO_MADE) != 1 || AutoFormState(&HALF) != -1 || AutoFormState(&TWICE) != -1 || AutoFormState(&WORD) != -1 || AutoFormState(&LINK) != -1) bad = bad ? bad : 9250;

    {   Buf x = { 0 }; BufAdd(&x, "x", 1); if (AutoHttpGet() || AutoPost(&x, &AUTO_MADE)) bad = bad ? bad : 9257; free(x.p); }   /* the real way out is closed here */

    /* --send-test */
    LaunchAutoReportTest(5); g_autoPost = AtPostTest; g_atTest = 0; if (LaunchSendTest() != 2 || g_atTest) bad = bad ? bad : 9259;
    LaunchAutoReportTest(4); g_autoPost = AtPostTest; if (LaunchSendTest() != 3 || g_atTest) bad = bad ? bad : 9259;
    LaunchAutoReportTest(3); g_autoPost = AtPostTest; g_autoForm = &HALF; if (LaunchSendTest() != 4 || g_atTest) bad = bad ? bad : 9259;
    g_autoForm = &AUTO_MADE; if (LaunchSendTest() != 0 || g_atTest != 1) bad = bad ? bad : 9259;
    g_atTest = 7; if (LaunchSendTest() != 400) bad = bad ? bad : 9259;
    /* a form that takes 40,000 bytes: the test report is halved until it fits, twice here, and says so; one that takes nothing gets AUTOAGAIN + 1 tries */
    ZeroMemory(&g_atLarge, sizeof g_atLarge); g_atLarge.most = 40000; g_autoPost = AtPostLarge;
    if (LaunchSendTest() != 0 || g_atLarge.calls != 3 || g_atLarge.refused != 2 || g_atLarge.last > 40000 || g_atLarge.last < 15000) bad = bad ? bad : 9286;
    ZeroMemory(&g_atLarge, sizeof g_atLarge); g_atLarge.most = 10;
    if (LaunchSendTest() != 413 || g_atLarge.calls != AUTOAGAIN + 1) bad = bad ? bad : 9286;
    free(j);
    return bad;
}

/* The whole way as a player's launcher goes it: AutoSend with this PC's real names, and a look at what reaches the sending step. */
static int AtMarks(const char *s)                                        /* up to the end of the line there are only marks for names */
{
    int any = 0;
    while (*s && *s != '\n' && *s != ',') {
        const char *const M[3] = { "<user>", "<pc>", "<player>" }; int k = 0;
        while (k < 3 && strncmp(s, M[k], strlen(M[k]))) k++;
        if (k < 3) { s += strlen(M[k]); any = 1; } else if (strchr("-_. ", *s)) s++; else return 0;
    }
    return any;
}
static int AtRealWay(const wchar_t *root)
{
    AutoJob *j = (AutoJob *)malloc(sizeof *j); wchar_t user[MAX_PATH] = L"", pc[MAX_PATH] = L"", path[MAX_PATH]; DWORD n = MAX_PATH; int bad = 0; Buf log = { 0 }, x = { 0 }, l = { 0 };
    static const wchar_t PLAYER[] = L"Zorblatt Qx7";
    if (!j) return 9261;
    GetUserNameW(user, &n); n = MAX_PATH; GetComputerNameW(pc, &n);
    LaunchAutoReportTest(3); LaunchAutoReportSet(1); g_autoPost = AtPost; ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200;
    JoinPath(path, MAX_PATH, root, L"20261230_110000_play.log"); AtJob(j, root, path, PLAYER); g_atPost.cfg = j->cfg;
    lstrcpynW(j->s.logName, L"20261230_110000_play.log", 96);
    BufF(&log, L"player %s, ready\nplayer %s, ready\nplayer %s, ready\n", user, pc, PLAYER);
    BufF(&log, L"player Borislav Sperling is ready\nconnect 203.0.113.77:3074\nopen C:\\Users\\%s\\Sperling Games\\UFC 6\\run\n", user);
    for (int i = 0; i < 1000; i++) BufF(&log, L"Borislav Sperlings Hund bellt laut im Garten und im Keller %d\n", i);   /* more than a field: they go before the text is cut, not behind */
    BufF(&log, L"core reserve: 4711 physical cores\nrax=6e686f6a5c737265 rbx=0000000000000001\nfill-write-exact: cs=6e686f6a5c737265 groups=16x1x1\n");
    AtLine(&log, 1, user); AtLine(&log, 9, PLAYER); AtLine(&log, 0, pc);
    WriteBuf(path, &log);
    _snwprintf(j->extra, 2048, L"Cheats on: x\r\nuser %s\r\npc %s\r\nplayer %s\r\nfile C:\\Users\\%s\\Sperling\r\n", user, pc, PLAYER, user);   /* a field without the word list: only the names themselves take them out */
    if (AutoSend(j) != 1 || g_atPost.calls != 1 || g_atPost.bad) bad = 9261;
    static const wchar_t *const NOT[] = { L"borislav", L"sperling", L"203.0.113", L"zorblatt", L"qx7", L"6e686f6a", L"play.log", L"20261230", L"\\", L"users" };
    for (int k = 0; k < (int)(sizeof NOT / sizeof NOT[0]) && !bad; k++) if (AtBodyHas(&g_atPost.last, NOT[k])) bad = 9261;
    if (!bad && AutoDecode(g_atPost.last.p, g_autoForm, 2, &x)) {
        const char *u = strstr(x.p, "\nuser "), *p = strstr(x.p, "\npc "), *q = strstr(x.p, "\nplayer ");
        if (!u || !p || !q || !AtMarks(u + 6) || !AtMarks(p + 4) || !AtMarks(q + 8)) bad = 9261;
    } else bad = 9261;
    if (!bad && AutoDecode(g_atPost.last.p, g_autoForm, 4, &l)) {
        const char *p = strchr(l.p, '\n');                               /* the first line counts what was left out */
        for (int k = 0; k < 3 && !bad; k++, p = p ? strchr(p + 1, '\n') : NULL) if (!p || strncmp(p + 1, "player ", 7) || !AtMarks(p + 8)) bad = 9261;
        if (!strstr(l.p, "core reserve: 4711 physical cores") || !strstr(l.p, "rax=<value> rbx=0000000000000001") || !strstr(l.p, "cs=<id> groups")) bad = 9261;
    } else bad = 9261;
    if (bad && g_atDump) printf("%.*s\n%.1500s\n%.1500s\n", 200, g_atPost.last.p ? g_atPost.last.p : "", x.p ? x.p : "", l.p ? l.p : "");
    free(x.p); free(l.p); ZeroMemory(&x, sizeof x); ZeroMemory(&l, sizeof l);
    /* something behind the sweep: the check stops it, and it is not tried */
    static const char *const PLANT[] = { " C:\\x", " player Zorblatt", " 203.0.113.77", " rax=6e686f6a5c737265" };
    for (int k = 0; k < 4 && !bad; k++) {
        RegWriteDword(L"launch.report_day", 20200101); g_autoPlant = PLANT[k];
        if (AutoSend(j) != 0 || g_atPost.calls != 1) bad = 9261;
    }
    g_autoPlant = NULL;
    /* the form finds it too large: a smaller one is taken; the copy is what was sent last (AtPost looks), no name came back, the last field
       kept its end and the first says how often; and a name behind the sweep still stops it on the way */
    if (!bad) {
        for (int i = 0; i < 900; i++) BufF(&log, L"core reserve: %d physical cores\n", i);
        WriteBuf(path, &log);
        RegWriteDword(L"launch.report_day", 20200101); free(g_atPost.last.p); ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200; g_atPost.cfg = j->cfg;
        ZeroMemory(&g_atLarge, sizeof g_atLarge); g_atLarge.then = AtPost; g_autoPost = AtPostLarge;
        g_atLarge.most = 1u << 30; if (AutoSend(j) != 1 || g_atLarge.calls != 1) bad = 9287;
        const size_t whole = g_atLarge.last; char want[40];
        RegWriteDword(L"launch.report_day", 20200101); free(g_atPost.last.p); ZeroMemory(&g_atPost, sizeof g_atPost); g_atPost.answer = 200; g_atPost.cfg = j->cfg;
        g_atLarge.calls = g_atLarge.refused = 0; g_atLarge.most = whole * 2 / 5;
        if (!bad && (whole < 12000 || AutoSend(j) != 1 || g_atLarge.refused < 1 || g_atLarge.refused > AUTOAGAIN || g_atPost.calls != 1 || g_atPost.bad || g_atLarge.last > whole * 2 / 5)) bad = 9288;
        for (int k = 0; k < (int)(sizeof NOT / sizeof NOT[0]) && !bad; k++) if (AtBodyHas(&g_atPost.last, NOT[k])) bad = 9289;
        sprintf(want, " | resent=%d", g_atLarge.refused);
        if (!bad && AutoDecode(g_atPost.last.p, g_autoForm, 0, &x) && AutoDecode(g_atPost.last.p, g_autoForm, 5, &l)) {
            /* (behind the log's last line stands the sweep's own line about what it left out: it is the end, and it stays) */
            static const char END[] = "core reserve: 899 physical cores\nlauncher: ";
            const char *e = strstr(l.p, END);
            if (x.n < strlen(want) || strcmp(x.p + x.n - strlen(want), want) || !strstr(x.p, " | resent=1") || !e || strchr(e + sizeof END - 1, '\n') || strstr(l.p, "core reserve: 0 physical cores")) bad = 9290;
        } else if (!bad) bad = 9290;
        free(x.p); free(l.p); ZeroMemory(&x, sizeof x); ZeroMemory(&l, sizeof l);
        /* he says no while a report is on its way that the form will find too large: no smaller one follows. And a no right before the first one */
        for (int at = -2; at < 4 && !bad; at++) {
            LaunchAutoReportSet(1); RegWriteDword(L"launch.report_day", 20200101); g_atLarge.calls = g_atLarge.refused = 0; g_atLarge.most = 10; g_atLarge.noAt = at;
            const int got = AutoSend(j); if (at ? got != -1 || g_atLarge.calls != abs(at) : got != 0 || g_atLarge.calls < 4) bad = 9292;
        }
        g_atLarge.noAt = 0; g_atLarge.calls = 0; LaunchAutoReportSet(0); if (!bad && (AutoPostAsked(&log, &j->cfg) != -1 || g_atLarge.calls)) bad = 9292;
        LaunchAutoReportSet(1); g_atLarge.most = whole * 2 / 5;
        RegWriteDword(L"launch.report_day", 20200101); g_atLarge.calls = g_atLarge.refused = 0; g_autoPlant = " player Zorblatt";
        if (!bad && (AutoSend(j) != 0 || g_atLarge.calls != 0)) bad = 9291;
        g_autoPlant = NULL; g_autoPost = AtPost;
    }
    free(log.p); free(g_atPost.last.p); ZeroMemory(&g_atPost, sizeof g_atPost); free(j); DeleteFileW(path);
    return bad;
}

/* A WinHTTP that sends nothing and writes down what it is asked for. */
static struct { int open, closed, bad, limits, options, secure, answer, fail; Buf body; wchar_t host[80], path[200]; DWORD total; } g_atHttp;
static HINTERNET WINAPI AtOpen(LPCWSTR a, DWORD t, LPCWSTR p, LPCWSTR b, DWORD f) { (void)a; (void)p; (void)b; g_atHttp.bad |= f != 0 || t != WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY; g_atHttp.open++; return (HINTERNET)(ULONG_PTR)1; }
static BOOL WINAPI AtLimits(HINTERNET h, int r, int c, int s, int v) { g_atHttp.bad |= h != (HINTERNET)(ULONG_PTR)1 || r <= 0 || c <= 0 || s <= 0 || v <= 0; g_atHttp.limits = r + c + s + v; return TRUE; }
static HINTERNET WINAPI AtConnect(HINTERNET h, LPCWSTR host, INTERNET_PORT port, DWORD f) { (void)h; g_atHttp.bad |= f != 0 || port != 443; lstrcpynW(g_atHttp.host, host, 80); g_atHttp.open++; return (HINTERNET)(ULONG_PTR)2; }
static HINTERNET WINAPI AtRequest(HINTERNET h, LPCWSTR verb, LPCWSTR path, LPCWSTR v, LPCWSTR r, LPCWSTR *t, DWORD f)
{ (void)h; (void)v; (void)r; (void)t; g_atHttp.bad |= wcscmp(verb, L"POST") != 0; g_atHttp.secure = f == WINHTTP_FLAG_SECURE; lstrcpynW(g_atHttp.path, path, 200); g_atHttp.open++; return (HINTERNET)(ULONG_PTR)3; }
static BOOL WINAPI AtOption(HINTERNET h, DWORD o, LPVOID p, DWORD n)
{   /* two options only: no cookies, no other address, no Windows name; and how long to wait for the answer. Anything else, first of all WINHTTP_OPTION_SECURITY_FLAGS, is wrong */
    const DWORD v = n == sizeof(DWORD) ? *(DWORD *)p : 0;
    if (o == WINHTTP_OPTION_RECEIVE_RESPONSE_TIMEOUT) g_atHttp.bad |= !v || v > AUTOTIME / 2;
    else g_atHttp.bad |= o != WINHTTP_OPTION_DISABLE_FEATURE || v != (WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION);
    g_atHttp.bad |= h != (HINTERNET)(ULONG_PTR)3; g_atHttp.options += o == WINHTTP_OPTION_DISABLE_FEATURE ? 1 : 10; return TRUE;
}
static BOOL WINAPI AtSend(HINTERNET h, LPCWSTR head, DWORD hn, LPVOID p, DWORD n, DWORD total, DWORD_PTR x)
{ (void)h; (void)hn; (void)p; (void)x; g_atHttp.bad |= n != 0 || !wcsstr(head, L"application/x-www-form-urlencoded"); g_atHttp.total = total; return g_atHttp.fail != 1; }
static BOOL WINAPI AtWrite(HINTERNET h, LPCVOID p, DWORD n, LPDWORD wrote) { (void)h; *wrote = n > 1 ? n - 1 : n; BufAdd(&g_atHttp.body, (const char *)p, *wrote); return g_atHttp.fail != 2; }
static BOOL WINAPI AtReceive(HINTERNET h, LPVOID x) { (void)h; (void)x; return g_atHttp.fail != 3; }
static BOOL WINAPI AtQuery(HINTERNET h, DWORD what, LPCWSTR name, LPVOID p, LPDWORD n, LPDWORD i) { (void)h; (void)name; (void)i; g_atHttp.bad |= what != (WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER) || *n != sizeof(DWORD); *(DWORD *)p = (DWORD)g_atHttp.answer; return TRUE; }
static BOOL WINAPI AtClose(HINTERNET h) { g_atHttp.bad |= (int)(ULONG_PTR)h != 3 - g_atHttp.closed && !g_atHttp.fail; g_atHttp.closed++; return TRUE; }
static int g_atLoads, g_atLoadBad; static ULONGLONG g_atTime;
static HMODULE WINAPI AtLoad(LPCWSTR name, HANDLE h, DWORD flags) { g_atLoads++; g_atLoadBad |= wcscmp(name, L"winhttp.dll") || h || flags != LOAD_LIBRARY_SEARCH_SYSTEM32; return NULL; }
static ULONGLONG WINAPI AtClock(void) { return g_atTime += 4000; }       /* each look at the clock is four seconds later */
static int AtHttp(void)
{
    static const AutoHttp FAKE = { AtOpen, AtLimits, AtConnect, AtRequest, AtOption, AtSend, AtWrite, AtReceive, AtQuery, AtClose };
    Buf b = { 0 }; int bad = 0;
    for (int i = 0; i < 3000; i++) BufAdd(&b, "entry.1=a%20b", 13);
    for (int k = 0; k < 5 && !bad; k++) {                                /* taken, refused, and no network at three places */
        ZeroMemory(&g_atHttp, sizeof g_atHttp); g_atHttp.answer = k == 1 ? 302 : 200; g_atHttp.fail = k > 1 ? k - 1 : 0;
        g_autoFake = &FAKE; const int got = AutoPost(&b, &AUTO_MADE); g_autoFake = NULL;
        if (got != (k == 0 ? 200 : k == 1 ? 302 : 0) || g_atHttp.bad || !g_atHttp.secure || g_atHttp.options != 11 || g_atHttp.open != 3 || g_atHttp.closed != 3 || g_atHttp.limits <= 0 || g_atHttp.limits > AUTOTIME || g_atHttp.total != b.n ||
            wcscmp(g_atHttp.host, L"docs.google.com") || wcscmp(g_atHttp.path, L"/forms/d/e/1FAIpQLSc-made-up_form-for-tests-0123456789/formResponse")) bad = 9262;
        if (k < 2 && (g_atHttp.body.n != b.n || memcmp(g_atHttp.body.p, b.p, b.n))) bad = 9262;
        free(g_atHttp.body.p);
    }
    /* a slow line: the text does not go on for ever, and everything is closed */
    ZeroMemory(&g_atHttp, sizeof g_atHttp); g_atHttp.answer = 200; g_autoFake = &FAKE; g_autoClock = AtClock;
    if (AutoPost(&b, &AUTO_MADE) || !g_atHttp.body.n || g_atHttp.body.n >= b.n || g_atHttp.closed != 3) bad = bad ? bad : 9262;
    g_autoFake = NULL; g_autoClock = NULL; free(g_atHttp.body.p);
    /* Windows' own winhttp.dll, never one from another folder (nothing is loaded here) */
    g_autoLoad = AtLoad; if (AutoPost(&b, &AUTO_MADE) || g_atLoads != 1 || g_atLoadBad) bad = bad ? bad : 9262; g_autoLoad = NULL;
    free(b.p);
    return bad;
}

static int AtLanguages(const wchar_t *root, const wchar_t *logPath)
{
    AutoJob *j = (AutoJob *)malloc(sizeof *j); SweepNames s = { 0 }; Buf log = { 0 }, en = { 0 }, now; AutoReport r; int bad = 0; const int was = UiLangGet();
    if (!j) return 9258;
    LaunchAutoReportTest(3); AtJob(j, root, logPath, L"Player"); ReadTrimmed(logPath, &log, 4u << 20, 0);
    for (int l = -1; l <= UiLangCount() && !bad; l++) {                  /* English, the test language, then every real one */
        UiLangSet(l < 0 ? UILANG_EN : l == 0 ? UILANG_TEST : l < UiLangCount() ? l : UILANG_EN);
        AtMake(&r, j, &log, &s, &now, 1); AutoFree(&r);
        if (l < 0) en = now; else { if (!now.p || now.n != en.n || memcmp(now.p, en.p, en.n)) bad = 9258; free(now.p); }
        if (wcscmp(Tr(L"Settings"), L"Settings") == 0 && l == 0) bad = 9258;                /* and the screen has its language back */
    }
    UiLangSet(was); free(en.p); free(log.p); free(j);
    return bad;
}

/* The draw workers that did not come back, and a game that stood still. All of it is made up. */
#define ST_LOST "fork-draws: the second drawing thread does not come back (stopping for: image lookup; its last wait: game memory (a page fault)). The game goes on without it: Multi-thread rendering is off until the next start.\n"
#define ST_LOST2 "fork-draws: the second drawing thread does not come back (stopping for: -; its last wait: none). The game goes on without it: Multi-thread rendering is off until the next start.\n"
#define ST_HEAD "thread-stacks: the second drawing thread is stuck\n"
#define ST_STOOD(n) "freeze: no new frame for " n " s (a long loading screen does that, too)\n"
#define ST_FHEAD "thread-stacks: no new frame\n"
#define ST_ON(n) "freeze: the game goes on after about " n " s\n"
#define ST_WIN "  Thread_Window: win32u!NtUserGetMessage < kyty_emulator < ntdll!RtlUserThreadStart\n"
#define ST_GPU "  Thread_Gpu: ntdll!NtWaitForAlertByThreadId < KERNELBASE!SleepConditionVariableSRW < kyty_emulator < kyty_emulator\n"
#define ST_FORK "  Thread_ForkWorker: ntdll!NtDelayExecution < nvoglv64.dll+0x12ab3f < kyty_emulator < ?+0x907ee52e9\n"
#define ST_FORK2 "  Thread_ForkWorker2: ntdll!NtWaitForAlertByThreadId < kyty_emulator\n"
#define ST_SUBMIT "  GpuQueueSubmit: ntdll!NtWaitForSingleObject\n"
static int StLines(const char *is, const char *log, int all)             /* every line stands in the log, whole or up to a place in it, and (all) none of them more often than there */
{
    for (const char *l = is, *e; *l; l = e + 1) {
        e = strchr(l, '\n'); if (!e) return 0;
        int n = (int)(e - l), cut = 0, in = 0, twice = 0; char x[2100];
        if (!n || !strncmp(l, "launcher: ", 10)) continue;
        if (n > 2000) return 0;
        if (n > 4 && !memcmp(e - 4, " ...", 4)) { cut = 1; n -= 4; }
        memcpy(x, l, (size_t)n); strcpy(x + n, cut ? " < " : "");
        for (const char *p = log; (p = strstr(p, x)) != NULL; p++) in += (p == log || p[-1] == '\n') && (cut || p[n] == '\n' || p[n] == '\r');
        for (const char *p = is; (p = strstr(p, x)) != NULL; p++) twice += (p == is || p[-1] == '\n') && (cut || p[n] == '\n');
        if (!in || (all && twice > in)) { if (g_atDump) printf("line %.*s: %d in the log, %d here\n", n, l, in, twice); return 0; }
    }
    return 1;
}
static int StIs(const char *log, size_t size, const char *front, const char *behind)
{
    Buf f = { 0 }; AutoStucks s; int bad = 0;
    AutoStuckFind(log, size, &s);
    AutoStuckAdd(&f, &s, 1); bad |= strcmp(f.p ? f.p : "", front) != 0;
    if (bad && g_atDump) printf("front:\n%s\nwant:\n%s\n", f.p ? f.p : "", front);
    f.n = 0; if (f.p) f.p[0] = 0;
    AutoStuckAdd(&f, &s, 0); if (strcmp(f.p ? f.p : "", behind)) { bad = 1; if (g_atDump) printf("behind:\n%s\nwant:\n%s\n", f.p ? f.p : "", behind); }
    free(f.p);
    return !bad;
}
static int StPicks(void)
{
    static const struct { const char *log, *front, *behind; } PICK[] = {
        { "", "", "" }, { "x\n", "", "" }, { ST_WIN ST_HEAD ST_WIN, "", "" },
        { "a\n" ST_LOST "fork-draws: forks=1\n" ST_HEAD ST_WIN ST_GPU ST_SUBMIT ST_FORK ST_FORK2 "b\n" ST_GPU, ST_LOST ST_HEAD ST_FORK ST_FORK2 ST_GPU ST_WIN ST_SUBMIT "\n", "" },      /* the workers first */
        { ST_LOST "b\n", ST_LOST "\n", "" },                             /* the engine has written its four blocks already */
        { ST_LOST ST_HEAD, ST_LOST ST_HEAD "\n", "" }, { ST_LOST ST_HEAD "  Thread_Gpu:\n", ST_LOST ST_HEAD "  Thread_Gpu:\n\n", "" },      /* no threads; a thread without a place */
        { ST_LOST ST_HEAD ST_FORK "  Thread_Gpu: ntdll!NtWaitFor", ST_LOST ST_HEAD ST_FORK "\n", "" }, { ST_LOST "thread-stacks: the second draw", ST_LOST "\n", "" }, { "fork-draws: the second drawing thread does not come back (stopp", "", "" },      /* the log ends there */
        { ST_LOST ST_HEAD ST_FORK "  #3  0x1 a.dll\n" ST_GPU, ST_LOST ST_HEAD ST_FORK "\n", "" }, { ST_LOST ST_HEAD ST_FORK "  two words: x\n" ST_GPU, ST_LOST ST_HEAD ST_FORK "\n", "" },
        { ST_LOST ST_HEAD ST_FORK ST_LOST2 ST_HEAD ST_FORK2, ST_LOST ST_HEAD ST_FORK "\n", "" }, { ST_LOST ST_LOST2 ST_HEAD ST_FORK2, ST_LOST "\n", "" },      /* only the first loss, and never the block of the second */
        { ST_LOST "\n[... 5 MB cut from the middle of this log ...]\n" ST_HEAD ST_FORK2, ST_LOST "\n", "" },
        { "thread-stacks: the second drawing thread is stuck again\n" ST_LOST "thread-stacks: something else\n" ST_FORK, ST_LOST "\n", "" },
        { "fork-draws: the worker does not come back (window open, stopping for: submit)\n" ST_HEAD ST_FORK, "", "" },
        { ST_STOOD("12") ST_FHEAD ST_WIN ST_FORK2 ST_GPU ST_FORK, ST_STOOD("12") ST_FHEAD ST_GPU ST_FORK ST_FORK2 ST_WIN "\n", "" },                                                             /* the game never went on */
        { ST_STOOD("12") ST_FHEAD ST_WIN ST_ON("20") "x\n", "", "\n\n" ST_STOOD("12") ST_FHEAD ST_WIN "freeze: the game goes on after about 20 s" },          /* it did */
        { ST_STOOD("12") ST_FHEAD ST_WIN ST_ON("20") ST_STOOD("14") ST_FHEAD ST_GPU, ST_ON("20") ST_STOOD("14") ST_FHEAD ST_GPU "\n", "" },                    /* the newest, in the order of the log */
        { ST_STOOD("12") ST_FHEAD ST_WIN ST_ON("20") ST_STOOD("14") ST_ON("16"), "", "\n\n" ST_STOOD("14") "freeze: the game goes on after about 16 s" },      /* the fifth has no block: none of another one */
        { "[... 5 MB cut from the middle of this log ...]\n" ST_ON("20"), "", "\n\nfreeze: the game goes on after about 20 s" },
        { ST_LOST ST_STOOD("12") ST_HEAD ST_FORK ST_FHEAD ST_GPU ST_ON("20"), ST_LOST ST_HEAD ST_FORK "\n", "\n\n" ST_STOOD("12") ST_FHEAD ST_GPU "freeze: the game goes on after about 20 s" },      /* one into the other */
        { ST_LOST ST_HEAD ST_FORK ST_STOOD("12") ST_FHEAD ST_GPU, ST_LOST ST_HEAD ST_FORK ST_STOOD("12") ST_FHEAD ST_GPU "\n", "" } };
    static char lg[90000]; int k;
    for (int i = 0; i < (int)(sizeof PICK / sizeof PICK[0]); i++) {
        if (!StIs(PICK[i].log, strlen(PICK[i].log), PICK[i].front, PICK[i].behind)) { if (g_atDump) printf("pick %d\n", i); return 9310; }
        k = 0; for (const char *p = PICK[i].log; *p; p++) { if (*p == '\n') lg[k++] = '\r'; lg[k++] = *p; }      /* the same with Windows' line ends */
        if (!StIs(lg, (size_t)k, PICK[i].front, PICK[i].behind)) return 9310;
    }
    /* cut off at every letter: only whole lines of it, none twice */
    static const char ALL[] = "x\n" ST_LOST "y\n" ST_HEAD ST_WIN ST_GPU ST_FORK ST_FORK2 ST_STOOD("12") ST_FHEAD ST_GPU ST_SUBMIT ST_ON("20") ST_STOOD("14") ST_FHEAD ST_FORK2 "z\n" ST_ON("16");
    for (int size = 0; size <= (int)sizeof ALL - 1; size++) {
        Buf f = { 0 }; AutoStucks s; char *cut = (char *)malloc((size_t)size + 1);      /* (as long as it is: a look behind it is one too many) */
        if (!cut) return 9310;
        memcpy(cut, ALL, (size_t)size); cut[size] = 0; AutoStuckFind(cut, (size_t)size, &s);
        BufAdd(&f, "", 0); AutoStuckAdd(&f, &s, 1); AutoStuckAdd(&f, &s, 0); BufAdd(&f, "\n", 1);
        const int good = StLines(f.p, cut, 1);
        free(f.p); free(cut);
        if (!good) return 9310;
    }
    /* long blocks: at most STUCKBLOCK letters behind the line, whole places, every thread is there or counted, and the workers have their places first */
    for (int threads = 1; threads < 80; threads += 7) for (int size = 5; size < 700; size += size < 60 ? 11 : 160) if (threads * size < 5000) {
        Buf f = { 0 }; AutoStucks s; int lines = 0, more = 0;
        k = sprintf(lg, ST_LOST ST_HEAD);
        for (int t = 0; t < threads; t++) {
            k += sprintf(lg + k, t == threads - 1 ? "  Thread_ForkWorker:" : t == threads / 2 ? "  Thread_Gpu:" : "  UploadHelper%d:", t);
            for (int p = 0; p < 14 && k < 80000; p++) { k += sprintf(lg + k, "%sf%d_%d_", p ? " < " : " ", t, p); for (int c = 0; c < size; c++) lg[k++] = (char)('a' + c % 26); }
            k += sprintf(lg + k, "\n");
        }
        AutoStuckFind(lg, (size_t)k, &s); AutoStuckAdd(&f, &s, 1);
        const char *b = f.p ? strstr(f.p, ST_HEAD) : NULL, *m = b ? strstr(b, "launcher: no room here for ") : NULL;
        for (const char *p = b; p && (p = strstr(p, "\n  ")) != NULL; p++) lines++;
        if (m) more = atoi(m + 27);
        if (!b || strlen(b) > STUCKBLOCK + 1 || !StLines(f.p, lg, 1) || lines + more != threads || (threads < STUCKTHREADS && size < 600 && strncmp(b + sizeof ST_HEAD - 1, "  Thread_ForkWorker: f", 22)) ||
            (threads > 1 && threads < STUCKTHREADS && size < 40 && !strstr(b, "\n  Thread_Gpu: f"))) { if (g_atDump) printf("%d threads of %d: %d lines, %d more, %d letters\n%s\n", threads, size, lines, more, b ? (int)strlen(b) : -1, f.p); free(f.p); return 9310; }
        free(f.p);
    }
    {   Buf f = { 0 }; AutoStucks s; k = sprintf(lg, "fork-draws: the second drawing thread does not come back"); for (int i = 0; i < 5000; i++) k += sprintf(lg + k, " word%d", i % 10); k += sprintf(lg + k, "\n");      /* a line that is none of the engine's */
        AutoStuckFind(lg, (size_t)k, &s); AutoStuckAdd(&f, &s, 1); const int good = f.n > 300 && f.n <= STUCKLINE + 2; free(f.p); if (!good) return 9310;
        Buf o = { 0 }; memcpy(lg, "freeze: the game goes on ", 25); AutoStuckFind(lg, (size_t)k, &s); AutoStuckAdd(&o, &s, 0); const int cut = o.n > 300 && o.n <= STUCKLINE + 2 && o.p[o.n - 6] == ' '; free(o.p); if (!cut) return 9310; }
    /* a freeze beside a loss that has no block has all the room of one, beside one that has a block STUCKSECOND */
    for (int block = 0; block < 2; block++) {
        Buf f = { 0 }; AutoStucks s;
        k = sprintf(lg, "%s%s%s%s", ST_LOST, block ? ST_HEAD : "", ST_STOOD("12"), ST_FHEAD);
        for (int t = 0; t < 12; t++) { k += sprintf(lg + k, "  UploadHelper%d:", t); for (int p = 0; p < 9; p++) k += sprintf(lg + k, "%s%s", p ? " < " : " ", "ntdll!NtWaitForSingleObject"); k += sprintf(lg + k, "\n"); }
        AutoStuckFind(lg, (size_t)k, &s); AutoStuckAdd(&f, &s, 1);
        const char *b = f.p ? strstr(f.p, ST_FHEAD) : NULL; const int n = b ? (int)strlen(b) : 0; free(f.p);
        if (block ? n > STUCKSECOND + 1 || n < STUCKSECOND - 200 : n > STUCKBLOCK + 1 || n < STUCKBLOCK - 200) return 9310;
    }
    return 0;
}
static int StSweep(void)
{
    static const char *const SAME[] = {                                  /* every shape that the engine prints: not a letter goes */
        ST_LOST, ST_LOST2, ST_HEAD, ST_FHEAD, ST_STOOD("12"), ST_ON("20"), ST_WIN, ST_GPU, ST_FORK, ST_FORK2, ST_SUBMIT, "launcher: no room here for 5 more threads",
        "  Thread_Gpu:", "  Thread_Render: vulkan-1.dll+0x1234 < amdvlk64.dll+0x9abcdef < VCRUNTIME140.dll+0x12b0 < MSVCP140_ATOMIC_WAIT.dll+0x10 < XINPUT1_4.dll+0x1 < kyty_emulator.exe+0x92a084",
        "  Thread_ForkWorker: Libs::Graphics::DrawForker::GiveUp < Libs::Graphics::DrawForker::RunWorker::<lambda_1>::operator() < std::thread::_Invoke<std::tuple<unsigned int, class Foo *>, 0> < `anonymous namespace'::SerializeQueue < (anonymous namespace)::Drain",
        "  DrawSpeculator: std::pair<int, int>::operator= < Foo::operator bool < Foo::Bar(int) const < operator new < a::~a < vkQueueSubmit < DrvPresentBuffers ...",
        "  UploadAssist: win32u!NtGdiDdDDISubmitCommand", "  Thread_Gpu: std::map<int, std::pair<int, Foo> >::find < v<int> const < f(int) const < std::vector<A, B<C> > const", "  UploadHelper: ucrtbase!thread_start < KERNEL32!BaseThreadInitThunk < ntdll!RtlUserThreadStart", "  GpuPriorityOps: MSVCP140!_Cnd_wait",
        "  Thread_Gpu: ab_1-2.x.dll+0x4 < 3DVision64.dll!x < A_very_long_name_of_a_file_that_has.dll!x < Foo::operator!= < Foo::operator! < ntdll!NtWaitForSingleObject ..." };
    static const char *const WANT[][2] = {                               /* and what is this PC's, or none of the engine's */
        { "  Thread_Gpu: C:\\Program Files\\Bob's games\\UFC 6\\kyty_emulator.exe+0x92a084 < C:\\Windows\\System32\\DriverStore\\nv a\\nvoglv64.dll+0x12ab3f < ntdll!NtWaitForSingleObject",
          "  Thread_Gpu: <path>kyty_emulator.exe+0x92a084 < <path>nvoglv64.dll+0x12ab3f < ntdll!NtWaitForSingleObject" },
        { "  Thread_Gpu: ntdll.dll+0x9d4 < D:\\Bob Q\\x.y\\mine.dll!DoIt < E:/a b/kyty_emulator < \\\\server\\Bob\\z.dll+0x1 < main", "  Thread_Gpu: ntdll.dll+0x9d4 < <path>mine.dll!DoIt < <path> < <path>z.dll+0x1 < main" },
        { "  Thread_Gpu: Zoltan Qvistgaard < DESKTOP-4F2A9B1!Main < x::zoltanFoo < xXKillerqXx.dll+0x5 < main", "  Thread_Gpu: <user> < <id>!Main < x::<user> < <player>.dll+0x5 < main" },
        { "  Thread_Gpu: ntdll!a < Bob\\Q.dll+0x1 < x::y < main\\", "<path>" }, { "  Thread_Gpu: ntdll!a < Bob/Q < Kim\\Q.dll+0x1 < x::y", "<path>Q.dll+0x1 < x::y" },      /* a folder without its front: nobody knows where it begins */
        { "  Thread_Gpu: Borislav said hello to me < main", "  Thread_Gpu: <...> < main" }, { "  Thread_Gpu: name: Borislav < main", "  Thread_Gpu: <...> < main" },
        /* a module's name is a file's on this PC: in the PC's own code page (what is no UTF-8 arrives as "?"), in UTF-8, with blanks, too long */
        { "  Thread_Gpu: Jos\xE9M\xFCller.asi+0x1 < M\xFCllerOverlay!Main < M\xFCller.dll+0x2 < \xCE\xF1\xE8\xEF.dll+0x3 < Jos?!x < ?!x < a?+0x5 < ?+0x5", "  Thread_Gpu: <...>+0x1 < <...>!Main < <...>+0x2 < <...>+0x3 < <...>!x < ?!x < <...>+0x5 < ?+0x5" },
        { "  Thread_Gpu: \xD0\x9E\xD1\x81\xD0\xB8\xD0\xBF.dll+0x1 < \xEA\xB9\x80\xEC\xB2\xA0\xEC\x88\x98!Main < \xE5\xB1\xB1\xE7\x94\xB0.dll!x < Osip\xC3\xA9.dll+0x2 < \xC5\x9E\x61kir!x < main", "  Thread_Gpu: <...>+0x1 < <...>!Main < <...>!x < <...>+0x2 < <...>!x < main" },
        { "  Thread_Gpu: Two Words.dll+0x3 < Kovac's.dll!x < Osip Kovac Overlay!Main < a(b).dll+0x4 < main", "  Thread_Gpu: <...>+0x3 < <...>!x < <...>!Main < <...>+0x4 < main" },
        { "  Thread_Gpu: A_very_long_name_of_a_file_that_has_1.dll!x < Osip?Kovac < \xCE\xF1\xE8\xEF < main", "  Thread_Gpu: <...>!x < <...> < <...> < main" },
        { "  Thread_Gpu: Zoltan?.dll+0x1 < zoltanq_hook.dll!x < C:\\Zoltan\\Zoltan Q.dll+0x2 < main", "  Thread_Gpu: <user><...>+0x1 < <user>_hook.dll!x < <path>+0x2 < main" },
        { "  Thread_Gpu: 1987Kovac12 < x!key=Kovac;b < 0171Kovac < x!1987Kovac < a.dll+0xKovac < a.dll+0x6c617369726f42 < main", "  Thread_Gpu: <...> < x!<...> < <...> < x!<...> < a.dll+<...> < a.dll+<id> < main" },      /* no names of functions */
        { "main M\xFCller.dll+0x2 and Osip\xE9.dll", "main M?<...>.dll+0x2 and <...>?.dll" },      /* the same file in another line */
        { "  Thread_Gpu: serial 77123 < main", "" }, { "  Thread_Gpu: 01715551234567 < 203.0.113.77 < a@b.de < main", "  Thread_Gpu: <id> < <address> < <mail> < main" },
        { "  Thread_Gpu: main, Borislav < x::y, Kovac < f() Zorb < v<int> Mumu < main", "  Thread_Gpu: <...> < <...> < <...> < <...> < main" },      /* a comma and a bracket outside of C++'s own */
        { "  player: Kovac < Zorb < main", "  player: <...> < main" }, { "  Gpu: Kovac < Zorb < main < main", "  Gpu: <...> < main < main" },      /* no thread of the engine's */
        { "  Borislav: Kovac < Zorb < main", "" }, { "Thread_Gpu: Borislav < Zorb < main", "Thread_Gpu: <...> < main" }, { "  Gpu: Borislav Kovac < Zorb Mumu", "" },
        { "  Thread_Gpu: ntdll!Nt\xC3\x84hm < main", "  Thread_Gpu: ntdll!<...> < main" } };
    SweepNames s = { 0 }, none = { 0 }; int bad = 0;
    AtNames(&s, &AT_WHO[0]);
    for (int i = 0; i < (int)(sizeof SAME / sizeof SAME[0]) && !bad; i++) for (int who = 0; who < 2 && !bad; who++) {
        char t[600]; strcpy(t, SAME[i]); if (t[strlen(t) - 1] == '\n') t[strlen(t) - 1] = 0;
        if (!AtSwept(t, who ? &s : &none, 1, t) || AutoShapes(t, strlen(t), who ? &s : &none)) bad = 9311;
    }
    for (int i = 0; i < (int)(sizeof WANT / sizeof WANT[0]) && !bad; i++) {
        Buf b = { 0 }; BufF(&b, L"main 1\n"); BufAdd(&b, WANT[i][0], strlen(WANT[i][0]));
        char want[600]; sprintf(want, "main 1%s%s%s", WANT[i][1][0] ? "\n" : "", WANT[i][1], WANT[i][1][0] ? "" : "\nlauncher: 1 lines left out, not the engine's own words");
        SweepText(&b, &s, 2);
        if (strcmp(b.p ? b.p : "", want)) { bad = 9311; if (g_atDump) printf("in:   %s\ngot:  %s\nwant: %s\n", WANT[i][0], b.p, want); }
        if (!bad && (!AtSame(&b, &s, 1) || AutoShapes(b.p, b.n, &s))) bad = 9311;
        free(b.p);
    }
    /* a file's name of 300 letters, a function's of 120 and one more */
    for (int n = 119; n < 302 && !bad; n += n < 121 ? 1 : 179) for (int file = 0; file < 2 && !bad; file++) {
        char in[700], want[700], x[310]; for (int i = 0; i < n; i++) x[i] = (char)('g' + i % 19); x[n] = 0;      /* (no hex letters: they are a number's) */
        sprintf(in, file ? "  Thread_Gpu: %s.dll!x < main" : "  Thread_Gpu: ntdll!%s < main", x); if (file) strcpy(want, "  Thread_Gpu: <...>!x < main"); else sprintf(want, "  Thread_Gpu: ntdll!%s < main", n > 120 ? "<...>" : x);
        if (!AtSwept(in, &none, 1, want)) bad = 9311;
    }
    SweepFree(&s);
    return bad;
}
/* The whole way: a long game that lost its workers and stood still, with full blocks and full log fields. Then the two smaller sizes of AutoPostSmaller. */
#define TT_HEAPS_LIKE "descriptor-buffer: blocks=160246 reuse=83.1% written=5.21MiB | cache(buf=99.1% img=99.9% smp=100.0%) getDesc=812 | offsets(emit=61234 skip=22.0%) grows=0 verify-diff=0/0"
/* the engine's longest line of the draw template, as a check game has it */
#define TT_DRAW_LIKE "draw-template: hits=61234/80123 (76.4%) entries=1812 us/hit=1.31 us/miss=4.02 submits/f=12.3 patch-buf=1.75 patch-img=12 verify-diff=0/80123 | miss: not-indexed=3 stages=812 unsupported=1 too-large=2 no-entry=1201 pipeline=4 rt-meta=5 rt-dirty=6 img-dirty=7 feedback=8 | " \
    "buf: kept=120345 same=20456 full=9034 (vsharp=4000 written=2034 formatted=1 no-rebind=2 map-gen=3 buf-alive=4 cpu-dirty=3000 clamped0=5) | rt-meta: c-valid=1 c-desc=2 c-meta=3 c-gpudirty=4 c-dcc=5 c-keys=6 d-dlgen=7 d-gen=8 d-stale=9 | new: cx=60.1% prog=2.0% topo=0.0% vtx=1.2% img=30.4% smp=0.5% combo=5.0% | drawn=61230 given-up=4 of=61234 | tables=3 MiB=178.4 mt=-"
static int StReport(const wchar_t *root)
{
    AutoJob *j = (AutoJob *)malloc(sizeof *j); SweepNames none = { 0 }; int bad = 0;
    static const char *const FRAMES[] = { "ntdll!NtWaitForAlertByThreadId", "KERNELBASE!SleepConditionVariableSRW", "nvoglv64!vk_optimusGetInstanceProcAddr", "kyty_emulator.exe+0x92a084", "kyty_emulator.exe+0x9285c7", "nvoglv64.dll+0x12ab3f", "?+0x907ee52e9" };
    static const char *const THREADS[] = { "Thread_Main", "Thread_Window", "Thread_Gpu", "Thread_Render", "GpuQueueSubmit", "GpuPriorityOps", "DrawSpeculator", "UploadAssist", "UploadHelper", "Thread_Present", "Thread_ForkWorker", "Thread_ForkWorker2" };
    if (!j) return 9312;
    AtJob(j, root, L"", L"Player"); j->s.exitCode = 0; lstrcpynW(j->tries, L"try=desc | try-n=2 | try-mt=1", 160);
    static const char *const SIX[6] = { "gt-time: ", "gt-threads: ", "gt-frame: ", "gt-frame-passes: ", "gt-frame-shaders: ", "gt-frame-steps: " };
    for (int full = 0; full < 2 && !bad; full++) for (int kind = 0; kind < 5 && !bad; kind++) {      /* full: every kind of line there is, also those of two players and of a game with the speed-up in testing */
        /* 0 nothing of it, 1 the workers, 2 and a freeze that ended, 3 and one that did not, 4 the workers, but only the "gt-fork:" line says so */
        AutoReport r; Buf log = { 0 }, body; static char lg[20000]; int k = 0; char t[100]; const char *line;
        for (int i = 0; i < 400; i++) { sprintf(t, "core reserve: %d physical cores, 6 fast: gpu=1 spec=1 worker=0\n", i); BufAdd(&log, t, strlen(t)); }
        for (int i = 0; i < NML; i++) if (MEASURES[i].kind != MK_WINDOW && (full || strncmp(MEASURES[i].start, "pad-", 4))) for (int e = 0; e < ATENGINE; e++) if (!strncmp(AT_ENGINE[e], MEASURES[i].start, strlen(MEASURES[i].start))) { BufAdd(&log, AT_ENGINE[e], strlen(AT_ENGINE[e])); BufAdd(&log, "\n", 1); }
        for (int i = 0; i < 3 && full; i++) { sprintf(lg, "%s\n%s", TT_HEAPS_LIKE, i ? "" : TT_DRAW_LIKE "\n"); BufAdd(&log, lg, strlen(lg)); }
        for (int w = 0; w < 3; w++) {
            k = SelfTestWindow(lg, w == 1 ? 1890 : 1600 + w, 89, "15.3", 31); if (kind == 4 && w == 2) memcpy(strstr(lg, "workers=2 off=0"), "workers=1 off=1", 15);
            for (int x = 0; x < 6; x++) { line = NULL; for (int e = 0; e < ATENGINE && !line; e++) if (!strncmp(AT_ENGINE[e], SIX[x], strlen(SIX[x]))) line = AT_ENGINE[e]; if (line) k += sprintf(lg + k, "%s\n", line); }      /* as long as in a real game */
            k += sprintf(lg + k, "hitch: frame %d took 92 ms: draws=1846 other 91.0ms card-busy 17.5ms n=56 upload-wait 0.7ms n=2 no-work 0.1ms n=2 upload=5MiB mostly: drawing and other work\n", w);
            BufAdd(&log, lg, (size_t)k);
        }
        for (int b = 0; b < 2; b++) if (b ? kind == 2 || kind == 3 : kind > 0 && kind < 4) {
            const char *const head = b ? ST_STOOD("12") ST_FHEAD : ST_LOST ST_HEAD; BufAdd(&log, head, strlen(head));
            for (int i = 0; i < 12; i++) { k = sprintf(lg, "  %s:", THREADS[i]); for (int p = 0; p < 14; p++) k += sprintf(lg + k, "%s%s", p ? " < " : " ", FRAMES[(i + p) % 7]); lg[k++] = '\n'; BufAdd(&log, lg, (size_t)k); }
            if (b && kind == 2) BufAdd(&log, ST_ON("20"), sizeof ST_ON("20") - 1);
        }
        for (int i = 0; i < 400; i++) { sprintf(t, "core reserve: %d physical cores, 6 fast: gpu=1 spec=1 worker=0\n", i); BufAdd(&log, t, strlen(t)); }
        AtMake(&r, j, &log, &none, &body, 0);
        const char *const sum = r.f[0].p, *const m = r.f[3].p, *const lost = strstr(m, ST_LOST), *const stood = strstr(m, "freeze: no new frame"), *const where = strstr(m, "gt-where: ");
        if (g_atDump) { printf("%s kind %d: %d bytes, fields", full ? "full" : "one player, no speed-up,", kind, (int)body.n); for (int i = 0; i < NAUTO; i++) printf(" %d", (int)r.f[i].n); printf("\n"); if (g_atDump > 1) printf("%s\n%s\n\n", sum, m); }
        if (!strstr(sum, " | try-mt=1 | ") || !strstr(sum, kind ? " | try-mt=1 | mt-lost=1 | skipped=0" : " | try-mt=1 | skipped=0")) bad = 9312;
        if (!where || (kind > 0 && kind < 4 ? lost != m : lost != NULL) || (kind == 2 || kind == 3 ? !stood : stood != NULL) || (kind == 2 && (stood < strstr(m, "\n\nLong frames") || !strstr(stood, "\nfreeze: the game goes on after about 20 s"))) || (kind == 3 && stood > where)) bad = bad ? bad : 9310;
        if (kind && kind < 4 && (!strstr(m, ST_HEAD "  Thread_ForkWorker: ") || !strstr(m, "\nlauncher: no room here for ") || strstr(m, "<...>"))) bad = bad ? bad : 9310;
        if (AutoLeaks(&body, &AUTO_MADE, &none)) bad = bad ? bad : 9311;
        if (body.n > (full ? 32000 : 31000)) bad = bad ? bad : 9315;
        if (kind > 1 && kind < 4 && strncmp(strstr(stood, "\n  "), "\n  Thread_Gpu: ", 15)) bad = bad ? bad : 9310;
        /* smaller: the workers' line, the block's head and the first worker's places are always there */
        for (int c = 0; c < 2 && kind && kind < 4 && !bad; c++) {
            AutoCap(&r.f[3], c ? AUTOLEAST : AUTOMEASURE, 0); const char *e = strstr(m, ST_HEAD);
            if (strncmp(m, ST_LOST, sizeof ST_LOST - 1) || !e || !strstr(e, "\n  Thread_ForkWorker: ") || !strstr(e, "\n  Thread_ForkWorker2: ") || (!c && (!strstr(m, "\ngt-where: ") || (kind == 3 && !strstr(m, "\nfreeze: no new frame"))))) bad = 9310;
            if (g_atDump > 1) printf("--- cut to %d ---\n%s\n\n", c ? AUTOLEAST : AUTOMEASURE, m);
        }
        AutoFree(&r); free(body.p); free(log.p);
    }
    free(j);
    return bad;
}

static int SelfTestAutoReport(void)
{
    wchar_t tmp[MAX_PATH], root[MAX_PATH], log[MAX_PATH], p[MAX_PATH]; Buf t = { 0 }; int bad;
    g_autoNever = 1; bad = AtSweep();
    if (!bad) bad = AtRandom(150);
    if (!bad) bad = StPicks();
    if (!bad) bad = StSweep();
    if (!bad) bad = AtBody();
    if (bad) return bad;
    GetTempPathW(MAX_PATH, tmp); _snwprintf(root, MAX_PATH, L"%sufc6-autoreport-%lu-%lu", tmp, GetCurrentProcessId(), GetTickCount()); root[MAX_PATH - 1] = 0;
    CreateDirectoryW(root, NULL); JoinPath(log, MAX_PATH, root, L"20261230_100000_play.log");
    for (int i = 0; i < ATENGINE; i++) { BufAdd(&t, AT_ENGINE[i], strlen(AT_ENGINE[i])); BufAdd(&t, "\r\n", 2); }
    if (!WriteBuf(log, &t)) bad = 9257;
    free(t.p);
    if (!bad) bad = AtSizes(root);
    if (!bad) bad = StReport(root);
    if (!bad) bad = AtSending(root, log);
    if (!bad) bad = AtRealWay(root);
    if (!bad) bad = AtHttp();
    if (!bad) bad = AtLanguages(root, log);
    LaunchAutoReportTest(0);
    DeleteFileW(log); JoinPath(p, MAX_PATH, root, L"_Reports\\last-sent-report.txt"); DeleteFileW(p); JoinPath(p, MAX_PATH, root, L"_Reports"); RemoveDirectoryW(p); RemoveDirectoryW(root);
    return bad;
}
