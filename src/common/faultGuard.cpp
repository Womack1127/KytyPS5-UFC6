// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#include "common/faultGuard.h"

#include <atomic>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace Common::FaultGuard {

namespace {

thread_local int t_depth = 0;

const char* AccessName(uint32_t access) {
	return access == 1 ? "a write to" : access == 8 ? "a jump to" : "a read of";
}

// Into a buffer, without the heap: Watch calls it on a thread that may hold any lock.
int Describe(const Fault& fault, char* text, size_t size) {
	int length = std::snprintf(text, size, "exception 0x%08x in %s+0x%llx", fault.code,
	                           fault.module[0] != 0 ? fault.module : "(no file)",
	                           static_cast<unsigned long long>(fault.offset));
	if (fault.code == 0xc0000005u && length > 0 && static_cast<size_t>(length) < size) {
		length += std::snprintf(text + length, size - static_cast<size_t>(length), " (%s 0x%llx)",
		                        AccessName(fault.access), static_cast<unsigned long long>(fault.target));
	}
	return length;
}

#ifdef _WIN32

bool IsFault(DWORD code) {
	switch (code) {
		case EXCEPTION_ACCESS_VIOLATION:
		case EXCEPTION_IN_PAGE_ERROR:
		case EXCEPTION_ILLEGAL_INSTRUCTION:
		case EXCEPTION_PRIV_INSTRUCTION:
		case EXCEPTION_DATATYPE_MISALIGNMENT:
		case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
		case EXCEPTION_INT_DIVIDE_BY_ZERO:
		case EXCEPTION_INT_OVERFLOW: return true;
		default: return false;
	}
}

// Without the loader's lock (GetModuleHandleEx takes it): the thread that failed may hold it, or wait for one that
// does. The memory manager knows the file by itself.
void Fill(const EXCEPTION_RECORD& record, Fault& fault) {
	fault         = {};
	fault.code    = record.ExceptionCode;
	fault.address = reinterpret_cast<uint64_t>(record.ExceptionAddress);
	fault.offset  = fault.address;
	if (record.NumberParameters >= 2) {
		fault.access = static_cast<uint32_t>(record.ExceptionInformation[0]);
		fault.target = record.ExceptionInformation[1];
	}
	MEMORY_BASIC_INFORMATION region {};
	if (VirtualQuery(record.ExceptionAddress, &region, sizeof(region)) == 0 || region.Type != MEM_IMAGE) {
		return;
	}
	char path[512] {};
	if (K32GetMappedFileNameA(GetCurrentProcess(), record.ExceptionAddress, path, sizeof(path)) == 0) {
		return;
	}
	const char* name = std::strrchr(path, '\\');
	std::snprintf(fault.module, sizeof(fault.module), "%s", name != nullptr ? name + 1 : path);
	fault.offset = fault.address - reinterpret_cast<uint64_t>(region.AllocationBase);
}

int Filter(const EXCEPTION_POINTERS* pointers, Fault* fault) {
	if (!IsFault(pointers->ExceptionRecord->ExceptionCode)) {
		return EXCEPTION_CONTINUE_SEARCH;
	}
	Fill(*pointers->ExceptionRecord, *fault);
	return EXCEPTION_EXECUTE_HANDLER;
}

// By itself: a function with __try cannot have objects to destroy.
__declspec(noinline) bool Call(void (*call)(void*), void* context, Fault* fault) {
	__try {
		call(context);
		return true;
	} __except (Filter(GetExceptionInformation(), fault)) {
		return false;
	}
}

std::atomic<const char*> g_step {nullptr};
std::atomic<int>         g_seen {0};
constexpr int            MaxSeen = 12;

LONG CALLBACK Note(EXCEPTION_POINTERS* pointers) {
	const char* step = g_step.load(std::memory_order_acquire);
	if (step == nullptr || !IsFault(pointers->ExceptionRecord->ExceptionCode) ||
	    g_seen.fetch_add(1, std::memory_order_relaxed) >= MaxSeen) {
		return EXCEPTION_CONTINUE_SEARCH;
	}
	Fault fault;
	Fill(*pointers->ExceptionRecord, fault);
	// Straight to the file: the C runtime's own lock may be held.
	char text[400];
	int  length = std::snprintf(text, sizeof(text), "%s: thread %lu: ", step, GetCurrentThreadId());
	length += Describe(fault, text + length, sizeof(text) - static_cast<size_t>(length) - 2);
	if (length > static_cast<int>(sizeof(text)) - 2) {
		length = static_cast<int>(sizeof(text)) - 2;
	}
	text[length++] = '\n';
	DWORD written  = 0;
	WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, static_cast<DWORD>(length), &written, nullptr);
	return EXCEPTION_CONTINUE_SEARCH;
}

#endif

} // namespace

std::string Fault::Text() const {
	char text[256];
	Describe(*this, text, sizeof(text));
	return text;
}

bool LoaderWorks([[maybe_unused]] uint32_t wait_ms) noexcept {
#ifdef _WIN32
	// A new thread runs its function only after the loader has told every file about it.
	HANDLE thread = CreateThread(
	    nullptr, 0, [](LPVOID) -> DWORD { return 0; }, nullptr, 0, nullptr);
	if (thread == nullptr) {
		return false;
	}
	const bool done = WaitForSingleObject(thread, wait_ms) == WAIT_OBJECT_0;
	CloseHandle(thread);
	return done;
#else
	return true;
#endif
}

void EndIfStuck() {
	if (LoaderWorks()) {
		return;
	}
	std::printf("Windows cannot load files or start threads after this crash, so the game ends here\n");
	std::fflush(stdout);
#ifdef _WIN32
	// Not through exit(): it would wait for the loader as well.
	TerminateProcess(GetCurrentProcess(), EXCEPTION_ACCESS_VIOLATION);
#endif
}

bool Active() noexcept {
	return t_depth != 0;
}

bool RunRaw(void (*call)(void*), void* context, Fault& fault) {
	fault = {};
	struct Depth {
		Depth() { t_depth++; }
		~Depth() { t_depth--; }
	} depth;
#ifdef _WIN32
	return Call(call, context, &fault);
#else
	call(context);
	return true;
#endif
}

Watch::Watch([[maybe_unused]] const char* step) noexcept {
#ifdef _WIN32
	std::fflush(stdout); // what was printed before comes first
	g_seen.store(0, std::memory_order_relaxed);
	g_step.store(step, std::memory_order_release);
	m_handler = AddVectoredExceptionHandler(1, Note);
#endif
}

Watch::~Watch() {
#ifdef _WIN32
	g_step.store(nullptr, std::memory_order_release);
	if (m_handler != nullptr) {
		RemoveVectoredExceptionHandler(m_handler);
	}
#endif
}

} // namespace Common::FaultGuard
