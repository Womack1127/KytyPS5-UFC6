// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.
// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

#include "graphics/host_gpu/renderer/threadSampler.h"

#include "graphics/host_gpu/renderer/coreRank.h"

#include "common/common.h"
#include "common/hostSymbols.h"
#include "common/switches.h"

#if KYTY_PLATFORM == KYTY_PLATFORM_WINDOWS

#include "graphics/host_gpu/renderer/coreGuardWait.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "libs/imeDialog.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cinttypes>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <mutex>
#include <vector>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // IWYU pragma: keep
#include <psapi.h>
#include <tlhelp32.h>
#include "graphics/host_gpu/renderer/coreKeeper.h"
#undef min
#undef max

namespace Libs::Graphics {

namespace {

constexpr size_t   StackCopyBytes = 64 * 1024;
constexpr uint32_t MaxFrames      = 48;
constexpr auto     Window         = std::chrono::seconds(10);

struct Stack {
	std::array<uint64_t, MaxFrames> frames {};
	uint32_t                        count = 0;

	bool operator==(const Stack& other) const {
		return count == other.count &&
		       std::equal(frames.begin(), frames.begin() + count, other.frames.begin());
	}
};

struct StackHash {
	size_t operator()(const Stack& stack) const {
		uint64_t hash = 0xcbf29ce484222325ull;
		for (uint32_t i = 0; i < stack.count; i++) {
			hash = (hash ^ stack.frames[i]) * 0x100000001b3ull;
		}
		return static_cast<size_t>(hash);
	}
};

#if defined(__MINGW32__) && !defined(_MSC_VER)
// llvm-mingw build: no SEH blocks; the guarded unwind runs unguarded (profiling sampler only).
#define __try if (true)
#define __except(filter) else
#endif

// Moves every register that points into the sampled stack range into the copy, so that the
// unwinder reads saved registers and return addresses from the copy.
void RebaseRegisters(CONTEXT& context, uint64_t live, uint64_t copy, uint64_t size) {
	for (DWORD64* reg: {&context.Rax, &context.Rcx, &context.Rdx, &context.Rbx, &context.Rsp,
	                    &context.Rbp, &context.Rsi, &context.Rdi, &context.R8, &context.R9,
	                    &context.R10, &context.R11, &context.R12, &context.R13, &context.R14,
	                    &context.R15}) {
		if (*reg >= live && *reg < live + size) {
			*reg = *reg - live + copy;
		}
	}
}

// Unwinds a context whose stack registers point into `copy`. Plain data only: the guarded
// block cannot hold objects with destructors.
uint32_t UnwindCopy(CONTEXT* context, uint64_t live, uint64_t copy, uint64_t size,
                    uint64_t* frames) {
	uint32_t count = 0;
	__try {
		while (count < MaxFrames) {
			frames[count++] = context->Rip;
			DWORD64 image_base = 0;
			auto*   function   = RtlLookupFunctionEntry(context->Rip, &image_base, nullptr);
			if (function == nullptr) {
				// A leaf function: the return address is at the stack pointer.
				if (context->Rsp < copy || context->Rsp + 8 > copy + size) {
					break;
				}
				context->Rip = *reinterpret_cast<const DWORD64*>(context->Rsp);
				context->Rsp += 8;
			} else {
				PVOID   handler_data = nullptr;
				DWORD64 establisher  = 0;
				RtlVirtualUnwind(UNW_FLAG_NHANDLER, image_base, context->Rip, function, context,
				                 &handler_data, &establisher, nullptr);
			}
			// Restored registers hold live stack addresses.
			RebaseRegisters(*context, live, copy, size);
			if (context->Rip == 0 || context->Rsp < copy || context->Rsp >= copy + size) {
				break;
			}
		}
	} __except (EXCEPTION_EXECUTE_HANDLER) {
		// A corrupt frame ends the stack; the frames before it stay.
	}
	return count;
}

class ThreadSampler {
public:
	ThreadSampler(std::string name, HANDLE thread, uint64_t stack_low, uint64_t stack_high,
	              uint32_t period_us)
	    : m_name(std::move(name)), m_thread(thread), m_stack_low(stack_low),
	      m_stack_high(stack_high), m_period_us(period_us),
	      m_copy(std::make_unique<uint8_t[]>(StackCopyBytes)) {}

	void Run() {
		HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr,
		                                      CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
		auto window_start = std::chrono::steady_clock::now();
		for (;;) {
			if (timer != nullptr) {
				LARGE_INTEGER due {};
				due.QuadPart = -static_cast<LONGLONG>(m_period_us) * 10;
				SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
				WaitForSingleObject(timer, INFINITE);
			} else {
				Sleep(1);
			}
			Stack stack;
			if (Sample(stack)) {
				m_stacks[stack]++;
				m_samples++;
			} else {
				m_lost++;
			}
			const auto now = std::chrono::steady_clock::now();
			if (now - window_start >= Window) {
				Dump(std::chrono::duration<double>(now - window_start).count());
				window_start = now;
			}
		}
	}

private:
	bool Sample(Stack& stack) {
		CONTEXT context {};
		context.ContextFlags = CONTEXT_FULL;
		if (SuspendThread(m_thread) == static_cast<DWORD>(-1)) {
			return false;
		}
		// GetThreadContext also waits until the thread has actually stopped.
		const bool got  = GetThreadContext(m_thread, &context) != 0;
		const auto live = static_cast<uint64_t>(context.Rsp);
		uint64_t   size = 0;
		if (got && live >= m_stack_low && live < m_stack_high) {
			size = std::min<uint64_t>(m_stack_high - live, StackCopyBytes);
			std::memcpy(m_copy.get(), reinterpret_cast<const void*>(live), size);
		}
		ResumeThread(m_thread);
		if (size == 0) {
			return false;
		}
		const auto copy = reinterpret_cast<uint64_t>(m_copy.get());
		RebaseRegisters(context, live, copy, size);
		stack.count = UnwindCopy(&context, live, copy, size, stack.frames.data());
		return stack.count != 0;
	}

public:
	struct Module {
		uint64_t    base = 0;
		uint64_t    size = 0;
		std::string name;
	};

	static std::vector<Module> Modules() {
		std::vector<HMODULE> handles(1024);
		DWORD                needed = 0;
		const auto           process = GetCurrentProcess();
		if (!K32EnumProcessModules(process, handles.data(),
		                           static_cast<DWORD>(handles.size() * sizeof(HMODULE)), &needed)) {
			return {};
		}
		handles.resize(std::min<size_t>(handles.size(), needed / sizeof(HMODULE)));
		std::vector<Module> modules;
		for (const auto handle: handles) {
			MODULEINFO info {};
			char       name[MAX_PATH] {};
			if (K32GetModuleInformation(process, handle, &info, sizeof(info)) &&
			    K32GetModuleBaseNameA(process, handle, name, MAX_PATH) != 0) {
				modules.push_back({reinterpret_cast<uint64_t>(info.lpBaseOfDll), info.SizeOfImage,
				                   name});
			}
		}
		return modules;
	}

private:
	void Dump(double seconds) {
		const auto modules = Modules();
		const auto frame   = [&](uint64_t address) {
			for (const auto& module: modules) {
				if (address >= module.base && address < module.base + module.size) {
					char text[MAX_PATH + 32];
					std::snprintf(text, sizeof(text), "%s+0x%llx", module.name.c_str(),
					              static_cast<unsigned long long>(address - module.base));
					return std::string(text);
				}
			}
			char text[32];
			std::snprintf(text, sizeof(text), "?+0x%llx", static_cast<unsigned long long>(address));
			return std::string(text);
		};
		std::vector<std::pair<const Stack*, uint32_t>> sorted;
		sorted.reserve(m_stacks.size());
		for (const auto& [stack, count]: m_stacks) {
			sorted.emplace_back(&stack, count);
		}
		std::ranges::sort(sorted, [](const auto& a, const auto& b) { return a.second > b.second; });
		char path[MAX_PATH];
		std::snprintf(path, sizeof(path), "sample-%s-%03u.txt", m_name.c_str(), m_window);
		if (FILE* file = std::fopen(path, "w"); file != nullptr) {
			std::fprintf(file, "# window=%u seconds=%.2f samples=%llu lost=%llu period_us=%u\n",
			             m_window, seconds, static_cast<unsigned long long>(m_samples),
			             static_cast<unsigned long long>(m_lost), m_period_us);
			for (const auto& [stack, count]: sorted) {
				std::fprintf(file, "%u", count);
				for (uint32_t i = 0; i < stack->count; i++) {
					std::fprintf(file, "%c%s", i == 0 ? ' ' : ';', frame(stack->frames[i]).c_str());
				}
				std::fputc('\n', file);
			}
			std::fclose(file);
		}
		m_window++;
		m_stacks.clear();
		m_samples = 0;
		m_lost    = 0;
	}

	std::string                                  m_name;
	HANDLE                                       m_thread;
	uint64_t                                     m_stack_low;
	uint64_t                                     m_stack_high;
	uint32_t                                     m_period_us;
	std::unique_ptr<uint8_t[]>                   m_copy;
	std::unordered_map<Stack, uint32_t, StackHash> m_stacks;
	uint64_t                                     m_samples = 0;
	uint64_t                                     m_lost    = 0;
	uint32_t                                     m_window  = 0;
};

// One thread of the process: its call stack as it is now. Guest code has no unwind data, so a stack
// usually ends at the first guest frame after the emulator's own.
struct ThreadStack {
	DWORD       id = 0;
	std::string name;
	Stack       stack;
	bool        read = false;
};

// Every other thread whose name `wanted` takes (it gets "" for a thread without one). Each thread
// stops only while its registers and the top of its stack are copied.
template <class Wanted>
std::vector<ThreadStack> CaptureThreads(Wanted&& wanted) {
	const auto process = GetCurrentProcessId();
	const auto self    = GetCurrentThreadId();
	std::vector<DWORD> ids;
	if (HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
	    snapshot != INVALID_HANDLE_VALUE) {
		THREADENTRY32 entry {};
		entry.dwSize = sizeof(entry);
		for (BOOL more = Thread32First(snapshot, &entry); more;
		     more      = Thread32Next(snapshot, &entry)) {
			if (entry.th32OwnerProcessID == process && entry.th32ThreadID != self) {
				ids.push_back(entry.th32ThreadID);
			}
		}
		CloseHandle(snapshot);
	}
	std::vector<ThreadStack> threads;
	auto                     copy = std::make_unique<uint8_t[]>(StackCopyBytes);
	for (const auto id: ids) {
		HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
		                               THREAD_QUERY_LIMITED_INFORMATION,
		                           FALSE, id);
		if (thread == nullptr) {
			continue;
		}
		ThreadStack result;
		result.id         = id;
		PWSTR description = nullptr;
		if (SUCCEEDED(GetThreadDescription(thread, &description)) && description != nullptr) {
			for (const auto* c = description; *c != 0; c++) {
				result.name.push_back(*c < 128 ? static_cast<char>(*c) : '?');
			}
			LocalFree(description);
		}
		if (!wanted(result.name)) {
			CloseHandle(thread);
			continue;
		}
		// Nothing may allocate or lock while the thread is suspended: it may hold those locks.
		CONTEXT context {};
		context.ContextFlags = CONTEXT_FULL;
		uint64_t live        = 0;
		uint64_t size        = 0;
		if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
			if (GetThreadContext(thread, &context) != 0) {
				live = context.Rsp;
				MEMORY_BASIC_INFORMATION region {};
				if (VirtualQuery(reinterpret_cast<const void*>(live), &region, sizeof(region)) != 0 &&
				    region.State == MEM_COMMIT) {
					const auto end = reinterpret_cast<uint64_t>(region.BaseAddress) + region.RegionSize;
					size           = std::min<uint64_t>(end - live, StackCopyBytes);
					std::memcpy(copy.get(), reinterpret_cast<const void*>(live), size);
				}
			}
			ResumeThread(thread);
		}
		CloseHandle(thread);
		if (size != 0) {
			const auto base = reinterpret_cast<uint64_t>(copy.get());
			RebaseRegisters(context, live, base, size);
			result.stack.count = UnwindCopy(&context, live, base, size, result.stack.frames.data());
			result.read        = true;
		}
		threads.push_back(std::move(result));
	}
	return threads;
}

// "module+0x<offset>", or "?+0x<address>" outside every module.
std::string ModuleOffset(const std::vector<ThreadSampler::Module>& modules, uint64_t address) {
	char text[MAX_PATH + 32];
	for (const auto& module: modules) {
		if (address >= module.base && address < module.base + module.size) {
			std::snprintf(text, sizeof(text), "%s+0x%llx", module.name.c_str(),
			              static_cast<unsigned long long>(address - module.base));
			return text;
		}
	}
	std::snprintf(text, sizeof(text), "?+0x%llx", static_cast<unsigned long long>(address));
	return text;
}

// Writes the call stack of every other thread of the process to thread-dump-<index>.txt: a
// "# tid=<id> name=<description>" line, then "1 <frames>" in the sampler's format.
void DumpThreads(uint32_t index) {
	const auto threads = CaptureThreads([](const std::string&) { return true; });
	const auto modules = ThreadSampler::Modules();
	char       path[MAX_PATH];
	std::snprintf(path, sizeof(path), "thread-dump-%03u.txt", index);
	FILE* file = std::fopen(path, "w");
	if (file == nullptr) {
		return;
	}
	std::fprintf(file, "# window=%u seconds=0 samples=%zu lost=0 period_us=0\n", index, threads.size());
	for (const auto& thread: threads) {
		std::fprintf(file, "# tid=%lu name=%s\n", thread.id, thread.name.empty() ? "-" : thread.name.c_str());
		if (!thread.read) {
			continue;
		}
		std::fprintf(file, "1");
		for (uint32_t i = 0; i < thread.stack.count; i++) {
			std::fprintf(file, "%c%s", i == 0 ? ' ' : ';', ModuleOffset(modules, thread.stack.frames[i]).c_str());
		}
		std::fputc('\n', file);
	}
	std::fclose(file);
}


enum class CoreGuardMode : uint8_t {
	Off = 0,
	Guard,
	Watch,
};

CoreGuardMode GetCoreGuardMode() noexcept {
	static const CoreGuardMode mode = [] {
		const char* value = KYTY_GETENV("KYTY_CORE_GUARD");
		if (value == nullptr) {
			return CoreGuardMode::Off;
		}
		if (std::strcmp(value, "1") == 0) {
			return CoreGuardMode::Guard;
		}
		if (std::strcmp(value, "watch") == 0) {
			return CoreGuardMode::Watch;
		}
		return CoreGuardMode::Off;
	}();
	return mode;
}

// Windows with virtualization-based security hides MWAITX in CPUID though it works (7800X3D, 2026-12-12).
// KYTY_CORE_GUARD_WAIT=mwaitx uses it anyway (experiment: an illegal instruction where it is trapped).
// No PAUSE fallback: it made the owner threads 9% slower in a fight replay (3 of 3 pairs).
CoreGuardWait::WaitMethod CoreGuardMethod() noexcept {
	static const auto method = [] {
		const char* value = KYTY_GETENV("KYTY_CORE_GUARD_WAIT");
		return value != nullptr && std::strcmp(value, "mwaitx") == 0 ? CoreGuardWait::WaitMethod::Mwaitx
		                                                             : CoreGuardWait::DetectWaitMethod();
	}();
	return method;
}

// KYTY_CORE_GUARD_AB=<seconds>: the guards rest in every other window of that length, to compare both
// within one fight. CoreGuardReporterProc prints each change with its frame number.
bool CoreGuardAbOff() noexcept {
	static const uint64_t seconds = [] {
		const char* value = KYTY_GETENV("KYTY_CORE_GUARD_AB");
		return value != nullptr ? std::strtoull(value, nullptr, 10) : 0ull;
	}();
	return seconds != 0 && (GetTickCount64() / 1000u / seconds) % 2u != 0;
}

bool CoreGuardLogEnabled() noexcept {
	static const bool enabled = [] {
		const char* value = KYTY_GETENV("KYTY_CORE_GUARD_LOG");
		return value != nullptr && std::strcmp(value, "1") == 0;
	}();
	return enabled;
}

bool CoreGuardVerifyEnabled() noexcept {
	static const bool enabled = [] {
		const char* value = KYTY_GETENV("KYTY_VERIFY_CORE_GUARD");
		return value != nullptr && std::strcmp(value, "1") == 0;
	}();
	return enabled;
}

struct GuardedCore {
	std::string                label;
	uint32_t                   core           = 0;
	WORD                       group          = 0;
	BYTE                       owner_lp       = 0;
	BYTE                       sibling_lp     = 0;
	ULONG                      sibling_set_id = 0;
	HANDLE                     owner_thread   = nullptr;
	HANDLE                     thread         = nullptr;
	CoreGuardWait::MonitorLine monitor {};

	// Written by this core's guard/watcher thread, read & reset once per second by reporter.
	std::atomic<uint64_t> win_total_tsc {0};
	std::atomic<uint64_t> win_stolen_tsc {0};
	std::atomic<uint64_t> win_max_int_tsc {0};
	std::atomic<uint32_t> win_frames {0};
	std::atomic<uint32_t> win_hit10 {0};
};

// Immortal storage: never destroyed during ExitProcess/crash if a thread is still unwinding.
std::mutex& GuardMutex() noexcept {
	static auto* m = new std::mutex();
	return *m;
}
std::vector<std::unique_ptr<GuardedCore>>& Guards() noexcept {
	static auto* v = new std::vector<std::unique_ptr<GuardedCore>>();
	return *v;
}
HANDLE                                    g_guard_stop_event = nullptr;
HANDLE                                    g_guard_reporter   = nullptr;
HANDLE                                    g_guard_watcher    = nullptr;
std::atomic<bool>                         g_guard_stop {false};
std::atomic<bool>                         g_guard_window_focused {true};
std::atomic<uint64_t>                     g_guard_frame_seq {0};
std::atomic<uint64_t>                     g_guard_tsc_per_us {0};
bool                                      g_guard_atexit_registered = false;

// Verify-mode counters (KYTY_VERIFY_CORE_GUARD=1).
std::mutex& GuardVerifyMutex() noexcept {
	static auto* m = new std::mutex();
	return *m;
}
std::atomic<uint64_t> g_guard_verify_checked {0};
std::atomic<uint64_t> g_guard_verify_diffs {0};
uint32_t              g_guard_verify_logged = 0;

void GuardVerifyNoteDiff(const char* detail) {
	g_guard_verify_diffs.fetch_add(1, std::memory_order_relaxed);
	std::scoped_lock lock {GuardVerifyMutex()};
	if (g_guard_verify_logged < 20) {
		g_guard_verify_logged++;
		std::printf("core-guard verify diff #%u: %s\n", g_guard_verify_logged, detail);
		std::fflush(stdout);
	}
}

// Per-frame buffered log (same 1-second batching pattern as KYTY_FRAME_LOG, never called on Thread_Gpu).
void CoreGuardLogLine(const std::string& line, bool force_flush = false) {
	static auto& mutex = *new std::mutex();
	static auto& text  = *new std::string();
	static std::chrono::steady_clock::time_point last_flush {};
	std::string                                  out;
	{
		std::scoped_lock lock {mutex};
		text += line;
		const auto now = std::chrono::steady_clock::now();
		if (!force_flush && last_flush != std::chrono::steady_clock::time_point {} &&
		    now - last_flush < std::chrono::seconds(1)) {
			return;
		}
		last_flush = now;
		out.swap(text);
	}
	if (!out.empty()) {
		std::fwrite(out.data(), 1, out.size(), stdout);
		std::fflush(stdout);
	}
}

uint64_t CalibrateTscPerUs() noexcept {
	if (const uint64_t cached = g_guard_tsc_per_us.load(std::memory_order_acquire); cached != 0) {
		return cached;
	}
	LARGE_INTEGER freq {};
	LARGE_INTEGER q0 {};
	LARGE_INTEGER q1 {};
	if (!QueryPerformanceFrequency(&freq) || freq.QuadPart <= 0) {
		g_guard_tsc_per_us.store(3000, std::memory_order_release);
		return 3000;
	}
	QueryPerformanceCounter(&q0);
	const uint64_t t0 = CoreGuardWait::ReadTsc();
	Sleep(10);
	QueryPerformanceCounter(&q1);
	const uint64_t t1      = CoreGuardWait::ReadTsc();
	const double   us      = static_cast<double>(q1.QuadPart - q0.QuadPart) * 1e6 /
	                         static_cast<double>(freq.QuadPart);
	uint64_t       per_us  = (us > 100.0 && t1 > t0) ? static_cast<uint64_t>(static_cast<double>(t1 - t0) / us) : 3000;
	per_us                 = std::clamp<uint64_t>(per_us, 500, 20000);
	uint64_t expected      = 0;
	if (!g_guard_tsc_per_us.compare_exchange_strong(expected, per_us, std::memory_order_acq_rel)) {
		return expected;
	}
	return per_us;
}

void AtomicMax(std::atomic<uint64_t>& target, uint64_t value) noexcept {
	uint64_t cur = target.load(std::memory_order_relaxed);
	while (value > cur && !target.compare_exchange_weak(cur, value, std::memory_order_relaxed)) {}
}

DWORD WINAPI CoreGuardThreadProc(LPVOID param) {
	auto* guard = static_cast<GuardedCore*>(param);
	(void)SetThreadSelectedCpuSets(GetCurrentThread(), &guard->sibling_set_id, 1);
	// Priority HIGHEST (10 in normal class): keeps ordinary NORMAL (8) and +1 boosted (9) apps
	// off the sibling LP, while staying well below Thread_Gpu (15), MMCSS/audio, drivers, and IRQs.
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
	SetThreadDescription(GetCurrentThread(), L"KytyCoreGuard");

	const auto     method      = CoreGuardMethod();
	const uint64_t tsc_per_us  = CalibrateTscPerUs();
	const uint64_t wait_tsc    = tsc_per_us * 1000; // ~1 ms per hardware wait.
	const uint64_t noise_floor = tsc_per_us * 5;    // 5 us jitter floor for RDTSC vs CycleTime pair.
	const bool     log_frames  = CoreGuardLogEnabled();
	const bool     verify      = CoreGuardVerifyEnabled();

	ULONG64  prev_cyc        = 0;
	uint64_t prev_tsc        = CoreGuardWait::ReadTsc();
	(void)QueryThreadCycleTime(GetCurrentThread(), &prev_cyc);

	ULONG64  prev_owner_cyc  = 0;
	uint64_t prev_owner_tsc  = prev_tsc;
	if (guard->owner_thread != nullptr) {
		(void)QueryThreadCycleTime(guard->owner_thread, &prev_owner_cyc);
	}
	uint32_t low_activity_streak = 0;
	bool     owner_idle_backoff  = false;

	uint64_t cur_frame           = g_guard_frame_seq.load(std::memory_order_relaxed);
	uint64_t cur_frame_total_tsc = 0;
	uint64_t cur_frame_stolen    = 0;
	uint64_t cur_frame_max_int   = 0;

	// Verify-mode window cross-check state.
	uint64_t ver_win_start_tsc   = prev_tsc;
	ULONG64  ver_win_start_cyc   = prev_cyc;
	uint64_t ver_win_iter_stolen = 0;
	bool     ver_win_had_backoff = false;
	uint32_t iter_count          = 0;

	while (!g_guard_stop.load(std::memory_order_acquire)) {
		// Release the sibling LP when unfocused/minimized or when the owner thread is idle/menu.
		if (!g_guard_window_focused.load(std::memory_order_relaxed) || owner_idle_backoff || CoreGuardAbOff()) {
			ver_win_had_backoff = true;
			const DWORD sleep_ms = !g_guard_window_focused.load(std::memory_order_relaxed) ? 50u : 20u;
			if (g_guard_stop_event != nullptr) {
				if (WaitForSingleObject(g_guard_stop_event, sleep_ms) == WAIT_OBJECT_0) {
					break;
				}
			} else {
				Sleep(sleep_ms);
			}
			// Re-check owner activity while backed off so we re-engage promptly on fight start.
			const uint64_t now_tsc = CoreGuardWait::ReadTsc();
			if (guard->owner_thread != nullptr) {
				if (WaitForSingleObject(guard->owner_thread, 0) == WAIT_OBJECT_0) {
					break;
				}
				ULONG64 owner_cyc = 0;
				if (QueryThreadCycleTime(guard->owner_thread, &owner_cyc) != 0 &&
				    now_tsc > prev_owner_tsc) {
					const uint64_t dt = now_tsc - prev_owner_tsc;
					const uint64_t dc = owner_cyc >= prev_owner_cyc ? (owner_cyc - prev_owner_cyc) : 0;
					if (dt >= tsc_per_us * 50'000) { // Check every >= 50 ms.
						if (dc * 100 >= dt * 35) { // >= 35% busy -> re-engage.
							owner_idle_backoff  = false;
							low_activity_streak = 0;
						}
						prev_owner_cyc = owner_cyc;
						prev_owner_tsc = now_tsc;
					}
				}
			}
			prev_tsc = CoreGuardWait::ReadTsc();
			(void)QueryThreadCycleTime(GetCurrentThread(), &prev_cyc);
			ver_win_start_tsc   = prev_tsc;
			ver_win_start_cyc   = prev_cyc;
			ver_win_iter_stolen = 0;
			continue;
		}

		const uint32_t expected_word = guard->monitor.word.load(std::memory_order_acquire);
		if (g_guard_stop.load(std::memory_order_acquire)) {
			break;
		}
		CoreGuardWait::WaitTicks(method, guard->monitor.word, expected_word, wait_tsc);

		iter_count++;
		// No Sleep(0) here: it lets lower-priority programs in too (guardtest 2026-12-12: the busy program
		// kept 64% of its work, and 8% without it). Higher and equal priorities and starvation boosts
		// preempt the guard anyway.

		const uint64_t now_tsc = CoreGuardWait::ReadTsc();
		ULONG64        now_cyc = prev_cyc;
		(void)QueryThreadCycleTime(GetCurrentThread(), &now_cyc);

		const uint64_t dtsc   = now_tsc > prev_tsc ? (now_tsc - prev_tsc) : 0;
		const uint64_t dcyc   = now_cyc > prev_cyc ? (now_cyc - prev_cyc) : 0;
		const uint64_t raw_st = dtsc > dcyc ? (dtsc - dcyc) : 0;
		const uint64_t stolen = raw_st > noise_floor ? raw_st : 0;

		prev_tsc = now_tsc;
		prev_cyc = now_cyc;

		guard->win_total_tsc.fetch_add(dtsc, std::memory_order_relaxed);
		guard->win_stolen_tsc.fetch_add(stolen, std::memory_order_relaxed);
		if (stolen > 0) {
			AtomicMax(guard->win_max_int_tsc, stolen);
		}

		// Per-frame attribution (lock-free, driven by CountFrame's relaxed atomic sequence).
		const uint64_t frame = g_guard_frame_seq.load(std::memory_order_relaxed);
		if (frame != cur_frame) {
			if (cur_frame_total_tsc > 0) {
				guard->win_frames.fetch_add(1, std::memory_order_relaxed);
				if (cur_frame_stolen * 10 > cur_frame_total_tsc) {
					guard->win_hit10.fetch_add(1, std::memory_order_relaxed);
				}
				if (log_frames) {
					char buf[128];
					std::snprintf(buf, sizeof(buf), "cg %" PRIu64 " %s %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
					              cur_frame, guard->label.c_str(), cur_frame_stolen / tsc_per_us,
					              cur_frame_total_tsc / tsc_per_us, cur_frame_max_int / tsc_per_us);
					CoreGuardLogLine(buf);
				}
			}
			cur_frame           = frame;
			cur_frame_total_tsc = dtsc;
			cur_frame_stolen    = stolen;
			cur_frame_max_int   = stolen;
		} else {
			cur_frame_total_tsc += dtsc;
			cur_frame_stolen += stolen;
			cur_frame_max_int = std::max(cur_frame_max_int, stolen);
		}

		// Verify-mode checks (KYTY_VERIFY_CORE_GUARD=1).
		if (verify) {
			ver_win_iter_stolen += stolen;
			if ((iter_count % 50u) == 0u) {
				PROCESSOR_NUMBER pn {};
				GetCurrentProcessorNumberEx(&pn);
				g_guard_verify_checked.fetch_add(1, std::memory_order_relaxed);
				if (pn.Group != guard->group || pn.Number != guard->sibling_lp) {
					char msg[160];
					std::snprintf(msg, sizeof(msg), "%s guard ran on G%u:LP%u expected G%u:LP%u (owner LP%u)",
					              guard->label.c_str(), pn.Group, pn.Number, guard->group, guard->sibling_lp,
					              guard->owner_lp);
					GuardVerifyNoteDiff(msg);
				}
				g_guard_verify_checked.fetch_add(1, std::memory_order_relaxed);
				if (dcyc > dtsc + tsc_per_us * 50) {
					char msg[160];
					std::snprintf(msg, sizeof(msg), "%s dcyc(%" PRIu64 ") > dtsc(%" PRIu64 ") + 50us",
					              guard->label.c_str(), dcyc, dtsc);
					GuardVerifyNoteDiff(msg);
				}
			}
			if (now_tsc - ver_win_start_tsc >= tsc_per_us * 1'000'000) {
				if (!ver_win_had_backoff) {
					const uint64_t w_dtsc   = now_tsc - ver_win_start_tsc;
					const uint64_t w_dcyc   = now_cyc >= ver_win_start_cyc ? (now_cyc - ver_win_start_cyc) : 0;
					const uint64_t w_stolen = w_dtsc > w_dcyc ? (w_dtsc - w_dcyc) : 0;
					const uint64_t diff     = ver_win_iter_stolen > w_stolen
					                              ? (ver_win_iter_stolen - w_stolen)
					                              : (w_stolen - ver_win_iter_stolen);
					const uint64_t tol      = std::max<uint64_t>(w_dtsc / 50, tsc_per_us * 2000);
					g_guard_verify_checked.fetch_add(1, std::memory_order_relaxed);
					if (diff > tol) {
						char msg[160];
						std::snprintf(msg, sizeof(msg), "%s window stolen mismatch: iter=%" PRIu64 "us win=%" PRIu64 "us",
						              guard->label.c_str(), ver_win_iter_stolen / tsc_per_us, w_stolen / tsc_per_us);
						GuardVerifyNoteDiff(msg);
					}
				}
				ver_win_start_tsc   = now_tsc;
				ver_win_start_cyc   = now_cyc;
				ver_win_iter_stolen = 0;
				ver_win_had_backoff = false;
			}
		}

		// Every ~100 ms: check owner thread exit and menu/pause low-activity backoff.
		if (guard->owner_thread != nullptr && now_tsc - prev_owner_tsc >= tsc_per_us * 100'000) {
			if (WaitForSingleObject(guard->owner_thread, 0) == WAIT_OBJECT_0) {
				break;
			}
			ULONG64 owner_cyc = 0;
			if (QueryThreadCycleTime(guard->owner_thread, &owner_cyc) != 0) {
				const uint64_t dt = now_tsc - prev_owner_tsc;
				const uint64_t dc = owner_cyc >= prev_owner_cyc ? (owner_cyc - prev_owner_cyc) : 0;
				if (dc * 100 < dt * 25) { // < 25% busy for 3 consecutive 100 ms windows -> menu/pause.
					low_activity_streak++;
					if (low_activity_streak >= 3) {
						owner_idle_backoff = true;
					}
				} else {
					low_activity_streak = 0;
				}
				prev_owner_cyc = owner_cyc;
				prev_owner_tsc = now_tsc;
			}
		}
	}
	return 0;
}

DWORD WINAPI CoreGuardReporterProc(LPVOID /*param*/) {
	SetThreadDescription(GetCurrentThread(), L"KytyCoreGuardLog");
	const bool     log_enabled = CoreGuardLogEnabled();
	const bool     verify      = CoreGuardVerifyEnabled();
	const uint64_t tsc_per_us  = CalibrateTscPerUs();
	uint32_t       sec_count   = 0;

	bool           ab_off      = CoreGuardAbOff();
	while (!g_guard_stop.load(std::memory_order_acquire)) {
		if (g_guard_stop_event != nullptr) {
			if (WaitForSingleObject(g_guard_stop_event, 1000) == WAIT_OBJECT_0) {
				break;
			}
		} else {
			Sleep(1000);
		}
		if (CoreGuardAbOff() != ab_off) {
			ab_off = !ab_off;
			std::printf("core-guard ab: %s from frame %" PRIu64 "\n", ab_off ? "off" : "on", DrainStats::FrameCount());
			std::fflush(stdout);
		}
		sec_count++;
		if (log_enabled) {
			std::scoped_lock lock {GuardMutex()};
			if (!Guards().empty()) {
				uint32_t    frames = 0;
				std::string line;
				for (const auto& g: Guards()) {
					const uint64_t total  = g->win_total_tsc.exchange(0, std::memory_order_relaxed);
					const uint64_t stolen = g->win_stolen_tsc.exchange(0, std::memory_order_relaxed);
					const uint64_t max_i  = g->win_max_int_tsc.exchange(0, std::memory_order_relaxed);
					const uint32_t gf     = g->win_frames.exchange(0, std::memory_order_relaxed);
					const uint32_t hit10  = g->win_hit10.exchange(0, std::memory_order_relaxed);
					frames                = std::max(frames, gf);
					const double pct      = total > 0 ? (100.0 * static_cast<double>(stolen) /
					                                     static_cast<double>(total))
					                                  : 0.0;
					const double max_ms   = static_cast<double>(max_i) /
					                        (static_cast<double>(tsc_per_us) * 1000.0);
					char part[128];
					std::snprintf(part, sizeof(part), " %s(core%u)=%.1f%% max=%.2fms hit10=%u",
					              g->label.c_str(), g->core, pct, max_ms, hit10);
					line += part;
				}
				std::printf("core-guard: frames=%u%s\n", frames, line.c_str());
				std::fflush(stdout);
			}
		}
		if (verify && (sec_count % 5u) == 0u) {
			std::printf("core-guard verify: %" PRIu64 " checked, %" PRIu64 " differences\n",
			            g_guard_verify_checked.load(std::memory_order_relaxed),
			            g_guard_verify_diffs.load(std::memory_order_relaxed));
			std::fflush(stdout);
		}
	}
	if (log_enabled) {
		CoreGuardLogLine("", true);
	}
	return 0;
}

// Watch-only mode (KYTY_CORE_GUARD=watch): samples per-LP kernel counters from an unpinned
// background thread (never touching the guarded cores), avoiding the observer effect of parking
// a thread on the sibling LP.
struct SysProcPerfInfo {
	LARGE_INTEGER IdleTime;
	LARGE_INTEGER KernelTime;
	LARGE_INTEGER UserTime;
	LARGE_INTEGER DpcTime;
	LARGE_INTEGER InterruptTime;
	ULONG         InterruptCount;
};

using NtQuerySystemInformationFn = LONG(NTAPI*)(ULONG, PVOID, ULONG, PULONG);

DWORD WINAPI CoreGuardWatcherProc(LPVOID /*param*/) {
	SetThreadDescription(GetCurrentThread(), L"KytyCoreGuardWatch");
	HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
	auto    query = ntdll != nullptr ? reinterpret_cast<NtQuerySystemInformationFn>(
	                                       GetProcAddress(ntdll, "NtQuerySystemInformation"))
	                                 : nullptr;
	if (query == nullptr) {
		std::printf("core-guard(watch): NtQuerySystemInformation unavailable\n");
		std::fflush(stdout);
		return 0;
	}
	const DWORD proc_count = GetActiveProcessorCount(0);
	if (proc_count == 0) {
		return 0;
	}
	std::vector<SysProcPerfInfo> prev(proc_count);
	std::vector<SysProcPerfInfo> cur(proc_count);
	ULONG                        ret_len = 0;
	constexpr ULONG              kSystemProcessorPerformanceInformation = 8;
	if (query(kSystemProcessorPerformanceInformation, prev.data(),
	          static_cast<ULONG>(prev.size() * sizeof(SysProcPerfInfo)), &ret_len) != 0) {
		return 0;
	}

	struct WatchCoreState {
		uint64_t frame_total = 0;
		uint64_t frame_busy  = 0;
		uint64_t frame_max   = 0;
		uint64_t run_busy    = 0;
		uint64_t sec_total   = 0;
		uint64_t sec_busy    = 0;
		uint64_t sec_max     = 0;
		uint32_t sec_frames  = 0;
		uint32_t sec_hit10   = 0;
	};
	std::vector<WatchCoreState> states;
	uint64_t                    cur_frame  = g_guard_frame_seq.load(std::memory_order_relaxed);
	const bool                  log_frames = CoreGuardLogEnabled();
	const bool                  verify     = CoreGuardVerifyEnabled();
	auto                        last_sec   = std::chrono::steady_clock::now();
	uint32_t                    sec_count  = 0;

	HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
	                                      TIMER_ALL_ACCESS);
	while (!g_guard_stop.load(std::memory_order_acquire)) {
		if (timer != nullptr) {
			LARGE_INTEGER due {};
			due.QuadPart = -20'000; // 2 ms in 100-ns ticks.
			SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
			HANDLE waits[2] = {timer, g_guard_stop_event};
			const DWORD w   = WaitForMultipleObjects(g_guard_stop_event != nullptr ? 2u : 1u, waits,
			                                         FALSE, INFINITE);
			if (w == WAIT_OBJECT_0 + 1) {
				break;
			}
		} else {
			if (g_guard_stop_event != nullptr &&
			    WaitForSingleObject(g_guard_stop_event, 2) == WAIT_OBJECT_0) {
				break;
			}
		}
		if (query(kSystemProcessorPerformanceInformation, cur.data(),
		          static_cast<ULONG>(cur.size() * sizeof(SysProcPerfInfo)), &ret_len) != 0) {
			continue;
		}
		const uint64_t frame = g_guard_frame_seq.load(std::memory_order_relaxed);
		{
			std::scoped_lock lock {GuardMutex()};
			if (states.size() < Guards().size()) {
				states.resize(Guards().size());
			}
			PROCESSOR_NUMBER self_pn {};
			if (verify) {
				GetCurrentProcessorNumberEx(&self_pn);
			}
			for (size_t i = 0; i < Guards().size(); i++) {
				const auto& g = *Guards()[i];
				if (g.group != 0 || g.sibling_lp >= proc_count) {
					continue;
				}
				if (verify) {
					g_guard_verify_checked.fetch_add(1, std::memory_order_relaxed);
					if (self_pn.Group == g.group &&
					    (self_pn.Number == g.owner_lp || self_pn.Number == g.sibling_lp)) {
						char msg[128];
						std::snprintf(msg, sizeof(msg), "watch thread ran on guarded %s LP%u",
						              g.label.c_str(), self_pn.Number);
						GuardVerifyNoteDiff(msg);
					}
				}
				const auto&    p      = prev[g.sibling_lp];
				const auto&    c      = cur[g.sibling_lp];
				const int64_t  d_idle = c.IdleTime.QuadPart - p.IdleTime.QuadPart;
				const int64_t  d_kern = c.KernelTime.QuadPart - p.KernelTime.QuadPart;
				const int64_t  d_user = c.UserTime.QuadPart - p.UserTime.QuadPart;
				const uint64_t total  = (d_kern > 0 ? static_cast<uint64_t>(d_kern) : 0) +
				                        (d_user > 0 ? static_cast<uint64_t>(d_user) : 0);
				const uint64_t busy   = (d_kern > d_idle ? static_cast<uint64_t>(d_kern - d_idle) : 0) +
				                        (d_user > 0 ? static_cast<uint64_t>(d_user) : 0);
				if (verify) {
					g_guard_verify_checked.fetch_add(1, std::memory_order_relaxed);
					if (busy > total) {
						char msg[128];
						std::snprintf(msg, sizeof(msg), "watch %s busy(%" PRIu64 ") > total(%" PRIu64 ")",
						              g.label.c_str(), busy, total);
						GuardVerifyNoteDiff(msg);
					}
				}
				auto& st = states[i];
				st.sec_total += total;
				st.sec_busy += busy;
				if (total > 0 && busy * 2 >= total) {
					st.run_busy += busy;
					st.sec_max   = std::max(st.sec_max, st.run_busy);
					st.frame_max = std::max(st.frame_max, st.run_busy);
				} else {
					st.run_busy = 0;
				}
				if (frame != cur_frame) {
					if (st.frame_total > 0) {
						st.sec_frames++;
						if (st.frame_busy * 10 > st.frame_total) {
							st.sec_hit10++;
						}
						if (log_frames) {
							char buf[128];
							std::snprintf(buf, sizeof(buf),
							              "cg %" PRIu64 " %s %" PRIu64 " %" PRIu64 " %" PRIu64 "\n",
							              cur_frame, g.label.c_str(), st.frame_busy / 10,
							              st.frame_total / 10, st.frame_max / 10);
							CoreGuardLogLine(buf);
						}
					}
					st.frame_total = total;
					st.frame_busy  = busy;
					st.frame_max   = busy;
				} else {
					st.frame_total += total;
					st.frame_busy += busy;
				}
			}
			cur_frame = frame;
			const auto now = std::chrono::steady_clock::now();
			if (now - last_sec >= std::chrono::seconds(1)) {
				last_sec = now;
				sec_count++;
				if (!Guards().empty()) {
					uint32_t    frames = 0;
					std::string line;
					for (size_t i = 0; i < Guards().size(); i++) {
						const auto& g   = *Guards()[i];
						auto&       st  = states[i];
						frames          = std::max(frames, st.sec_frames);
						const double pct = st.sec_total > 0
						                       ? (100.0 * static_cast<double>(st.sec_busy) /
						                          static_cast<double>(st.sec_total))
						                       : 0.0;
						const double max_ms = static_cast<double>(st.sec_max) / 10000.0;
						char         part[128];
						std::snprintf(part, sizeof(part), " %s(core%u)=%.1f%% max=%.2fms hit10=%u",
						              g.label.c_str(), g.core, pct, max_ms, st.sec_hit10);
						line += part;
						st.sec_total  = 0;
						st.sec_busy   = 0;
						st.sec_max    = 0;
						st.sec_frames = 0;
						st.sec_hit10  = 0;
					}
					std::printf("core-guard(watch): frames=%u%s\n", frames, line.c_str());
					std::fflush(stdout);
				}
				if (verify && (sec_count % 5u) == 0u) {
					std::printf("core-guard verify: %" PRIu64 " checked, %" PRIu64 " differences\n",
					            g_guard_verify_checked.load(std::memory_order_relaxed),
					            g_guard_verify_diffs.load(std::memory_order_relaxed));
					std::fflush(stdout);
				}
			}
		}
		prev.swap(cur);
	}
	if (timer != nullptr) {
		CloseHandle(timer);
	}
	if (log_frames) {
		CoreGuardLogLine("", true);
	}
	return 0;
}

void MaybeStartCoreGuard(const uint8_t* buffer, ULONG size, ULONG owner_set_id, uint32_t core,
                         const char* label) {
	const auto mode = GetCoreGuardMode();
	if (mode == CoreGuardMode::Off) {
		return;
	}
	struct Entry {
		WORD     group;
		uint32_t core_index;
		BYTE     lp_index;
		ULONG    id;
	};
	std::vector<Entry> entries;
	for (ULONG offset = 0; offset < size;) {
		const auto* info = reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(buffer + offset);
		if (info->Type == CpuSetInformation) {
			entries.push_back({info->CpuSet.Group, info->CpuSet.CoreIndex,
			                   info->CpuSet.LogicalProcessorIndex, info->CpuSet.Id});
		}
		offset += info->Size;
	}
	const auto owner_it = std::ranges::find_if(entries, [&](const Entry& e) { return e.id == owner_set_id; });
	if (owner_it == entries.end()) {
		return;
	}
	if (GetActiveProcessorGroupCount() > 1 && owner_it->group != 0) {
		std::printf("core-guard: %s core %u is in processor group %u, skipped\n", label, core,
		            owner_it->group);
		std::fflush(stdout);
		return;
	}
	std::vector<Entry> siblings;
	for (const auto& e: entries) {
		if (e.group == owner_it->group && e.core_index == owner_it->core_index && e.id != owner_it->id) {
			siblings.push_back(e);
		}
	}
	if (siblings.size() != 1) {
		std::printf("core-guard: %s core %u has %zu sibling logical processors, skipped\n", label, core,
		            siblings.size());
		std::fflush(stdout);
		return;
	}
	if (mode == CoreGuardMode::Guard && CoreGuardMethod() == CoreGuardWait::WaitMethod::None) {
		std::printf("core-guard: %s core %u skipped (no MWAITX or WAITPKG support)\n", label, core);
		std::fflush(stdout);
		return;
	}

	auto guard            = std::make_unique<GuardedCore>();
	guard->label          = label != nullptr ? label : "core";
	guard->core           = core;
	guard->group          = siblings[0].group;
	guard->owner_lp       = owner_it->lp_index;
	guard->sibling_lp     = siblings[0].lp_index;
	guard->sibling_set_id = siblings[0].id;
	(void)DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
	                      &guard->owner_thread, THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
	                      FALSE, 0);

	std::scoped_lock lock {GuardMutex()};
	if (g_guard_stop.load(std::memory_order_acquire)) {
		if (guard->owner_thread != nullptr) {
			CloseHandle(guard->owner_thread);
		}
		return;
	}
	if (g_guard_stop_event == nullptr) {
		g_guard_stop_event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	}
	if (!g_guard_atexit_registered) {
		g_guard_atexit_registered = true;
		std::atexit([] { StopCoreGuards(); });
	}
	GuardedCore* raw = guard.get();
	Guards().push_back(std::move(guard));

	if (mode == CoreGuardMode::Guard) {
		raw->thread = CreateThread(nullptr, 0, CoreGuardThreadProc, raw, 0, nullptr);
		if ((CoreGuardLogEnabled() || CoreGuardVerifyEnabled()) && g_guard_reporter == nullptr) {
			g_guard_reporter = CreateThread(nullptr, 0, CoreGuardReporterProc, nullptr, 0, nullptr);
		}
		std::printf("core-guard: %s core %u guarding G%u:LP%u (cpu set %lu) via %s\n",
		            raw->label.c_str(), raw->core, raw->group, raw->sibling_lp, raw->sibling_set_id,
		            CoreGuardWait::WaitMethodName(CoreGuardMethod()));
		std::fflush(stdout);
	} else if (mode == CoreGuardMode::Watch) {
		if (g_guard_watcher == nullptr) {
			g_guard_watcher = CreateThread(nullptr, 0, CoreGuardWatcherProc, nullptr, 0, nullptr);
		}
		std::printf("core-guard(watch): %s core %u watching G%u:LP%u\n", raw->label.c_str(),
		            raw->core, raw->group, raw->sibling_lp);
		std::fflush(stdout);
	}
}

// KYTY_CORE_KEEP_OTHERS=1: the user's other programs are asked off the reserved cores as well
// (CoreKeeper); another value names the only program to ask (tests). `allowed`: the other cores' sets.
// A crash skips the restore. _core-keep.txt in the working folder then stays behind with the CPU sets
// that were given out, and the launcher takes them back (launch.c LaunchCoreKeepCleanup). The file is held
// open without sharing, so nobody can read it while this process lives.
struct KeepOthers {
	std::mutex                  mutex;
	std::unique_ptr<CoreKeeper> keeper;
	HANDLE                      file    = INVALID_HANDLE_VALUE;
	bool                        stopped = false;

	void Note(const std::vector<ULONG>& allowed) {
		if (file == INVALID_HANDLE_VALUE) {
			file = CreateFileW(L"_core-keep.txt", GENERIC_WRITE | DELETE, 0, nullptr, CREATE_ALWAYS,
			                   FILE_ATTRIBUTE_NORMAL, nullptr);
		}
		std::string text;
		for (const auto id: allowed) {
			text += std::to_string(id) + ' ';
		}
		DWORD written = 0;
		SetFilePointer(file, 0, nullptr, FILE_BEGIN);
		(void)WriteFile(file, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
		SetEndOfFile(file);
	}
	void Forget() {
		if (file != INVALID_HANDLE_VALUE) {
			CloseHandle(file);
			file = INVALID_HANDLE_VALUE;
			DeleteFileW(L"_core-keep.txt");
		}
	}
};

KeepOthers& GetKeepOthers() {
	static auto* keep = new KeepOthers; // Never destroyed: the exit handlers below use it.
	return *keep;
}

void KeepOthersOffReservedCores(const std::vector<ULONG>& allowed) {
	const char* value = KYTY_GETENV("KYTY_CORE_KEEP_OTHERS");
	if (value == nullptr || value[0] == '\0' || std::strcmp(value, "0") == 0) {
		return;
	}
	auto&            keep = GetKeepOthers();
	std::scoped_lock lock {keep.mutex};
	keep.Note(allowed);
	if (keep.keeper != nullptr) {
		keep.keeper->Allow(allowed);
		return;
	}
	const std::string only = std::strcmp(value, "1") == 0 ? "" : value;
	keep.keeper            = std::make_unique<CoreKeeper>(allowed, std::wstring(only.begin(), only.end()));
	const auto restore     = [] {
		auto&            state = GetKeepOthers();
		std::scoped_lock state_lock {state.mutex};
		state.stopped = true;
		state.keeper->Restore();
		state.Forget();
	};
	std::atexit(restore);
	std::at_quick_exit(restore);
	std::thread([] {
		auto& state = GetKeepOthers();
		// KYTY_DEBUG_AB=corekeep: the programs get their setting back in every other window.
		static const bool ab = AbSelected("corekeep");
		for (bool first = true;; first = false) {
			const bool off = ab && AbFeatureOff();
			if (off) {
				std::scoped_lock state_lock {state.mutex};
				state.keeper->Restore();
			} else {
				std::scoped_lock state_lock {state.mutex};
				if (state.stopped) {
					return;
				}
				const auto added = state.keeper->Update();
				if (first) {
					std::printf("core-keep: %zu other programs asked off the reserved cores\n", added);
					std::fflush(stdout);
				}
			}
			// A look takes about 3 ms, on a core that is not reserved.
			for (int i = 0; i < 40 && (ab && AbFeatureOff()) == off; i++) {
				std::this_thread::sleep_for(std::chrono::milliseconds(250));
			}
		}
	}).detach();
}

} // namespace

static std::vector<LogicalProcessor> LogicalProcessors(std::span<const uint8_t> cpu_sets) {
	std::vector<LogicalProcessor> processors;
	for (size_t offset = 0; offset < cpu_sets.size();) {
		const auto* info =
		    reinterpret_cast<const SYSTEM_CPU_SET_INFORMATION*>(cpu_sets.data() + offset);
		if (info->Type == CpuSetInformation) {
			processors.push_back({info->CpuSet.Group, info->CpuSet.CoreIndex,
			                      info->CpuSet.EfficiencyClass, info->CpuSet.Id});
		}
		offset += info->Size;
	}
	return processors;
}

HostCores CountHostCores() {
	ULONG size = 0;
	GetSystemCpuSetInformation(nullptr, 0, &size, GetCurrentProcess(), 0);
	std::vector<uint8_t> buffer(size);
	if (size == 0 ||
	    !GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()),
	                                size, &size, GetCurrentProcess(), 0)) {
		return {};
	}
	const auto cores = RankCores(LogicalProcessors({buffer.data(), size}));
	return cores.empty() ? HostCores {}
	                     : HostCores {static_cast<uint32_t>(cores.size()), FastCoreCount(cores)};
}

// KYTY_GPU_CORE=<physical core>: the calling thread gets that core to itself. The process's other
// threads are kept off both of its logical processors (CPU sets), so no busy sibling thread shares
// the core's execution resources, and the thread runs at raised priority. Other threads reserve
// their own core the same way through their own variable (KYTY_SPEC_CORE: the draw speculator,
// KYTY_SUBMIT_CORE: the queue submit thread); the process default excludes every reserved core.
// "off" reserves nothing.
void ReserveCoreForCurrentThread(const char* value, const char* label) {
	if (value == nullptr || _stricmp(value, "off") == 0) {
		return;
	}
	const auto core = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
	ULONG      size = 0;
	GetSystemCpuSetInformation(nullptr, 0, &size, GetCurrentProcess(), 0);
	std::vector<uint8_t> buffer(size);
	if (size == 0 ||
	    !GetSystemCpuSetInformation(reinterpret_cast<PSYSTEM_CPU_SET_INFORMATION>(buffer.data()),
	                                size, &size, GetCurrentProcess(), 0)) {
		return;
	}
	const auto processors = LogicalProcessors({buffer.data(), size});
	const auto cores      = RankCores(processors);
	if (core >= cores.size()) {
		return;
	}
	const auto key = [](const auto& entry) { return std::pair(entry.group, entry.core); };
	static std::mutex                                 reserved_mutex;
	static std::vector<std::pair<uint32_t, uint32_t>> reserved; // Group and core of reserved cores.
	std::scoped_lock                                  lock {reserved_mutex};
	if (std::ranges::find(reserved, key(cores[core])) != reserved.end()) {
		std::printf("%s-core: core %u is already reserved, not taken\n", label, core);
		std::fflush(stdout);
		return;
	}
	reserved.push_back(key(cores[core]));
	std::vector<ULONG> others;
	std::vector<ULONG> own;
	for (const auto& processor: processors) {
		if (key(processor) == key(cores[core])) {
			own.push_back(processor.id);
		} else if (std::ranges::find(reserved, key(processor)) == reserved.end()) {
			others.push_back(processor.id);
		}
	}
	if (own.empty() || others.empty()) {
		return;
	}
	const bool process_ok = SetProcessDefaultCpuSets(GetCurrentProcess(), others.data(),
	                                                static_cast<ULONG>(others.size())) != 0;
	const bool thread_ok  = SetThreadSelectedCpuSets(GetCurrentThread(), own.data(), 1) != 0;
	KeepOthersOffReservedCores(others);
	// Time-critical (15 in every non-realtime class), not HIGHEST: Process Lasso's ProBalance drops the
	// process to below normal (HIGHEST = 8), and the launcher's GUI thread (normal + boost = 10) then held
	// this core for whole 60 ms quanta while the thread waited, unable to run elsewhere (2026-12-11 trace).
	SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
	std::printf("%s-core: core %u reserved (cpu set %lu of %zu, others %zu, class %u) process=%d "
	            "thread=%d\n",
	            label, core, own.front(), own.size(), others.size(), cores[core].efficiency,
	            process_ok ? 1 : 0, thread_ok ? 1 : 0);
	std::fflush(stdout);
	if (thread_ok && GetCoreGuardMode() != CoreGuardMode::Off) {
		MaybeStartCoreGuard(buffer.data(), size, own.front(), core, label);
	}
}

void StartThreadSampler(const char* name) {
	const char* value = KYTY_GETENV("KYTY_DEBUG_SAMPLE_GPU");
	if (value == nullptr) {
		return;
	}
	// KYTY_DEBUG_SAMPLE_ONLY=<name>: only that thread (gpu, submit, spec). Sampling several
	// threads at once crashed the emulator within seconds.
	if (const char* only = KYTY_GETENV("KYTY_DEBUG_SAMPLE_ONLY");
	    only != nullptr && std::strcmp(only, name) != 0) {
		return;
	}
	auto period_us = static_cast<uint32_t>(std::strtoul(value, nullptr, 10));
	if (period_us < 100) {
		period_us = 500;
	}
	HANDLE thread = nullptr;
	if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &thread,
	                     THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION,
	                     FALSE, 0)) {
		return;
	}
	ULONG_PTR low  = 0;
	ULONG_PTR high = 0;
	GetCurrentThreadStackLimits(&low, &high);
	std::thread([sampler = std::make_shared<ThreadSampler>(name, thread, low, high, period_us)] {
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
		sampler->Run();
	}).detach();
	std::printf("thread-sampler: sampling %s every %u us\n", name, period_us);
}

void LogThreadStacks(const char* reason) {
	static std::atomic<uint32_t> reports {0};
	if (reports.fetch_add(1, std::memory_order_relaxed) >= 4u) {
		return; // The first few say it all; the log stays readable.
	}
	// The emulator's own graphics threads (KYTY_PROFILER_THREAD).
	const auto threads = CaptureThreads([](const std::string& name) {
		return name.starts_with("Thread_") || name.starts_with("Gpu") || name.starts_with("Draw") ||
		       name.starts_with("Upload");
	});
	const auto  modules = ThreadSampler::Modules();
	std::string text    = std::string("thread-stacks: ") + reason + "\n";
	for (const auto& thread: threads) {
		text += "  " + thread.name + ":";
		for (uint32_t i = 0; i < std::min<uint32_t>(thread.stack.count, 14u); i++) {
			// Without a map or an export below the place, HostSymbol gives the module's name alone and
			// leaves `start` as it was: that is every place in our own program on a player's PC. The
			// name alone says nothing; the offset in the module says where.
			uint64_t   start  = 0;
			const auto symbol = Common::HostSymbol(thread.stack.frames[i], &start);
			text += i == 0 ? " " : " < ";
			text += symbol.empty() || start == 0 ? ModuleOffset(modules, thread.stack.frames[i]) : symbol;
		}
		text += "\n";
	}
	std::printf("%s", text.c_str());
	std::fflush(stdout);
}

void StartFreezeReporter() {
	if (const char* text = KYTY_GETENV("KYTY_FREEZE_REPORT"); text != nullptr && std::strcmp(text, "0") == 0) {
		return;
	}
	std::thread([] {
		SetThreadDescription(GetCurrentThread(), L"FreezeReporter");
		constexpr uint32_t PeriodSeconds = 2;
		constexpr uint32_t StallSeconds  = 12;
		constexpr uint64_t FirstFrames   = 600; // Starting up and loading for the first time do not count.
		uint64_t           last          = 0;
		uint32_t           still         = 0;
		for (;;) {
			std::this_thread::sleep_for(std::chrono::seconds(PeriodSeconds));
			const auto frames = g_game_frames.load(std::memory_order_relaxed);
			const auto before = still;
			// (The game may wait for its open text keyboard, KYTY_KEYBOARD_PAUSES_GAME.)
			const bool typing = Dialog::ImeDialog::GetVisualState().active;
			still             = frames != last || frames < FirstFrames || typing ? 0 : still + PeriodSeconds;
			last              = frames;
			if (before >= StallSeconds && still == 0) {
				std::printf("freeze: the game goes on after about %u s\n", before);
				std::fflush(stdout);
			}
			if (before < StallSeconds && still >= StallSeconds) {
				std::printf("freeze: no new frame for %u s (a long loading screen does that, too)\n", still);
				LogThreadStacks("no new frame");
			}
		}
	}).detach();
}

void StartThreadDumper() {
	const char* value = KYTY_GETENV("KYTY_DEBUG_DUMP_THREADS");
	if (value == nullptr) {
		return;
	}
	const auto period = std::max(1ul, std::strtoul(value, nullptr, 10));
	std::thread([period] {
		for (uint32_t index = 0;; index++) {
			std::this_thread::sleep_for(std::chrono::seconds(period));
			DumpThreads(index);
		}
	}).detach();
	std::printf("thread-dumper: dumping all threads every %lu s\n", period);
}


void CoreGuardNoteWindowFocus(bool focused) noexcept {
	if (GetCoreGuardMode() == CoreGuardMode::Off) {
		return;
	}
	g_guard_window_focused.store(focused, std::memory_order_relaxed);
}

void CoreGuardNoteFrame() noexcept {
	if (GetCoreGuardMode() == CoreGuardMode::Off) {
		return;
	}
	g_guard_frame_seq.fetch_add(1, std::memory_order_relaxed);
}

void StopCoreGuards() noexcept {
	if (GetCoreGuardMode() == CoreGuardMode::Off) {
		return;
	}
	g_guard_stop.store(true, std::memory_order_release);
	std::vector<HANDLE> handles;
	{
		std::scoped_lock lock {GuardMutex()};
		if (g_guard_stop_event != nullptr) {
			SetEvent(g_guard_stop_event);
		}
		for (auto& g: Guards()) {
			// Wake MONITORX/MWAITX or UMONITOR/UMWAIT immediately.
			g->monitor.word.fetch_add(1, std::memory_order_release);
			if (g->thread != nullptr) {
				handles.push_back(g->thread);
			}
		}
		if (g_guard_reporter != nullptr) {
			handles.push_back(g_guard_reporter);
		}
		if (g_guard_watcher != nullptr) {
			handles.push_back(g_guard_watcher);
		}
	}
	if (!handles.empty()) {
		// Bounded wait: never keep the process alive or delay shutdown / crash reporting.
		const DWORD count = static_cast<DWORD>(std::min<size_t>(handles.size(), MAXIMUM_WAIT_OBJECTS));
		(void)WaitForMultipleObjects(count, handles.data(), TRUE, 50);
	}
}

} // namespace Libs::Graphics

#else

namespace Libs::Graphics {

void StartThreadSampler(const char* /*name*/) {}
void StartThreadDumper() {}
void LogThreadStacks(const char* /*reason*/) {}
void StartFreezeReporter() {}
HostCores CountHostCores() { return {}; }
void ReserveCoreForCurrentThread(const char* /*value*/, const char* /*label*/) {}
void CoreGuardNoteWindowFocus(bool /*focused*/) noexcept {}
void CoreGuardNoteFrame() noexcept {}
void StopCoreGuards() noexcept {}

} // namespace Libs::Graphics

#endif
