// Runs the log-hook machine code (staged/src/loader/modLogStub.h) on hand-written "guest"
// functions: arguments reach the logger, registers the logger clobbers are restored, the return
// thunk sends the real return value back, and the logger runs with an aligned stack.
// Build and run (no emulator needed):
//   clang-cl /std:c++17 /O2 /Oy- /EHsc /I staged/src test_stub.cpp /Fe:<scratch>\test_stub.exe
#include "loader/modLogStub.h"

#include <cstdio>
#include <cstring>
#include <windows.h>

using namespace Loader::ModLog::Stub;

#define SYSV __attribute__((sysv_abi))

static uint64_t g_args[6], g_id, g_real_ret, *g_slot, g_ret_value, g_thunk;
static int      g_enters, g_leaves, g_misaligned;

static void Clobber() {
	asm volatile("mov $11, %%rcx\n mov $12, %%rdx\n mov $13, %%rsi\n mov $14, %%rdi\n"
	             "mov $15, %%r8\n mov $16, %%r9\n mov $17, %%r10\n mov $18, %%r11\n mov $19, %%rax\n"
	             "xorps %%xmm0, %%xmm0\n xorps %%xmm1, %%xmm1\n xorps %%xmm7, %%xmm7" ::
	                 : "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "rax", "xmm0", "xmm1",
	                   "xmm7", "memory");
}

static SYSV __attribute__((noinline)) void Enter(EntryFrame* f) {
	if ((reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) & 15) != 0) {
		g_misaligned++;
	}
	const uint64_t regs[] = {f->rdi, f->rsi, f->rdx, f->rcx, f->r8, f->r9};
	std::memcpy(g_args, regs, sizeof(regs));
	g_id       = f->id;
	g_real_ret = f->ret;
	g_slot     = &f->ret;
	f->ret     = g_thunk;
	g_enters++;
	Clobber();
}

static SYSV __attribute__((noinline)) void Leave(LeaveFrame* f) {
	if ((reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) & 15) != 0) {
		g_misaligned++;
	}
	if (&f->ret != g_slot) {
		std::printf("FAIL: thunk slot %p != entry slot %p\n", static_cast<void*>(&f->ret),
		            static_cast<void*>(g_slot));
		std::exit(1);
	}
	g_ret_value = f->rax;
	f->ret      = g_real_ret;
	g_leaves++;
	Clobber();
}

static int g_failures;
static void Check(bool ok, const char* what) {
	std::printf("%s: %s\n", ok ? "ok  " : "FAIL", what);
	g_failures += ok ? 0 : 1;
}

int main() {
	auto* mem = static_cast<uint8_t*>(
	    VirtualAlloc(nullptr, 0x10000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
	g_thunk = reinterpret_cast<uint64_t>(mem + 0x8000);
	auto thunk = Thunk(reinterpret_cast<uint64_t>(&Leave));
	std::memcpy(mem + 0x8000, thunk.data(), thunk.size());

	// f1(a..f) = a+b+c+d+e+f: mov rax,rdi; add rax,rsi | add rax,rdx; add rax,rcx; add rax,r8;
	// add rax,r9; ret. The first two instructions (6 bytes) are moved.
	const uint8_t f1[] = {0x48, 0x89, 0xF8, 0x48, 0x01, 0xF0, 0x48, 0x01, 0xD0, 0x48, 0x01,
	                      0xC8, 0x4C, 0x01, 0xC0, 0x4C, 0x01, 0xC8, 0xC3};
	// f2(x) = (int64)x for a double in xmm0: push rbp; mov rbp,rsp; cvttsd2si rax,xmm0 | pop rbp;
	// ret. The first three instructions (9 bytes) are moved.
	const uint8_t f2[] = {0x55, 0x48, 0x89, 0xE5, 0xF2, 0x48, 0x0F, 0x2C, 0xC0, 0x5D, 0xC3};
	std::memcpy(mem, f1, sizeof(f1));
	std::memcpy(mem + 0x100, f2, sizeof(f2));

	struct {
		uint64_t at;
		size_t   moved;
		uint32_t id;
	} hooks[] = {{reinterpret_cast<uint64_t>(mem), 6, 7}, {reinterpret_cast<uint64_t>(mem + 0x100), 9, 8}};
	uint64_t stub_at = reinterpret_cast<uint64_t>(mem + 0x1000);
	for (const auto& h: hooks) {
		std::vector<uint8_t> moved(reinterpret_cast<uint8_t*>(h.at),
		                           reinterpret_cast<uint8_t*>(h.at) + h.moved);
		auto stub = Entry(h.id, reinterpret_cast<uint64_t>(&Enter), moved, h.at + h.moved);
		std::memcpy(reinterpret_cast<void*>(stub_at), stub.data(), stub.size());
		auto jump = Jump(h.at, stub_at, h.moved);
		Check(jump.size() == h.moved && jump[0] == 0xE9, "jump built");
		std::memcpy(reinterpret_cast<void*>(h.at), jump.data(), jump.size());
		stub_at += (stub.size() + 15) & ~15ull;
	}
	FlushInstructionCache(GetCurrentProcess(), mem, 0x10000);

	using F1 = SYSV uint64_t (*)(uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t);
	using F2 = SYSV int64_t (*)(double);
	const uint64_t r1 = reinterpret_cast<F1>(mem)(1, 20, 300, 4000, 50000, 600000);
	Check(r1 == 654321, "six integer arguments survive the logger and the sum comes back");
	Check(g_args[0] == 1 && g_args[1] == 20 && g_args[2] == 300 && g_args[3] == 4000 &&
	          g_args[4] == 50000 && g_args[5] == 600000,
	      "the logger sees rdi, rsi, rdx, rcx, r8, r9");
	Check(g_id == 7, "the logger sees the hook id");
	Check(g_ret_value == 654321, "the return thunk sees rax");

	const int64_t r2 = reinterpret_cast<F2>(mem + 0x100)(1234.75);
	Check(r2 == 1234, "xmm0 argument survives the logger");
	Check(g_id == 8, "second hook id");

	for (int i = 0; i < 100000; i++) {
		if (reinterpret_cast<F1>(mem)(i, 1, 1, 1, 1, 1) != static_cast<uint64_t>(i) + 5) {
			Check(false, "repeated calls");
			break;
		}
	}
	Check(g_enters == 100002 && g_leaves == 100002, "every call went through the stub and the thunk");
	Check(g_misaligned == 0, "the logger always runs with a 16-byte aligned stack");
	std::printf(g_failures == 0 ? "ALL OK\n" : "%d FAILED\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
