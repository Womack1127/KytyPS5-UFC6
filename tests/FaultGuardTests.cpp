// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// A guarded call that fails is caught, says where it failed, and leaves the program running.
#include "common/faultGuard.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

using namespace Common;

namespace {

void Check(bool condition, const char* text) {
	if (!condition) {
		std::fprintf(stderr, "FaultGuardTests: %s\n", text);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

#ifdef _WIN32
volatile int  g_value = 0;
volatile int* volatile g_nowhere = nullptr;

#if defined(_MSC_VER)
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void WriteNowhere() {
	*reinterpret_cast<volatile int*>(reinterpret_cast<char*>(const_cast<int*>(g_nowhere)) + 0x18) = 1;
	g_value = 1;
}
#endif

} // namespace

int main() {
	FaultGuard::Fault fault;
	int               calls = 0;
	Check(!FaultGuard::Active(), "active before a call");
	Check(FaultGuard::Run(
	          [&] {
		          calls++;
		          Check(FaultGuard::Active(), "not active in a call");
		          bool other = true;
		          std::thread([&] { other = FaultGuard::Active(); }).join();
		          Check(!other, "active on another thread");
	          },
	          fault) &&
	          calls == 1 && fault.code == 0,
	      "an ordinary call");
	Check(!FaultGuard::Active(), "active after a call");

	bool thrown = false;
	try {
		(void)FaultGuard::Run([] { throw std::runtime_error("x"); }, fault);
	} catch (const std::runtime_error&) {
		thrown = true;
	}
	Check(thrown && !FaultGuard::Active(), "a C++ exception passes");

#ifdef _WIN32
	for (int i = 0; i < 20; i++) {
		const FaultGuard::Watch watch("FaultGuardTests");
		Check(!FaultGuard::Run([] { WriteNowhere(); }, fault), "a fault was not caught");
		Check(!FaultGuard::Active(), "active after a fault");
		Check(fault.code == 0xc0000005u && fault.access == 1 && fault.target == 0x18, "what the fault was");
		const auto text = fault.Text();
		if (i == 0) {
			std::printf("%s\n", text.c_str());
		}
		Check(std::strstr(fault.module, ".exe") != nullptr && fault.offset != 0 && fault.offset < 0x10000000u,
		      "the file of the fault");
		Check(text.find("exception 0xc0000005 in ") == 0 && text.find("(a write to 0x18)") != std::string::npos,
		      "the text");
	}
	Check(FaultGuard::LoaderWorks(), "the loader works after an ordinary fault");
	// A fault while a file is loaded, with the loader's lock held as it is then.
	using Lock   = LONG(WINAPI*)(ULONG, ULONG*, ULONG_PTR*);
	using Unlock = LONG(WINAPI*)(ULONG, ULONG_PTR);
	HMODULE    ntdll  = GetModuleHandleA("ntdll.dll");
	const auto lock   = reinterpret_cast<Lock>(reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrLockLoaderLock")));
	const auto unlock = reinterpret_cast<Unlock>(reinterpret_cast<void*>(GetProcAddress(ntdll, "LdrUnlockLoaderLock")));
	Check(lock != nullptr && unlock != nullptr, "the loader's lock functions");
	ULONG_PTR cookie = 0;
	Check(!FaultGuard::Run(
	          [&] {
		          lock(0, nullptr, &cookie);
		          WriteNowhere();
	          },
	          fault) &&
	          std::strstr(fault.module, ".exe") != nullptr,
	      "a fault under the loader's lock");
	Check(!FaultGuard::LoaderWorks(300), "a locked loader was not noticed");
	unlock(0, cookie);
	Check(FaultGuard::LoaderWorks(), "the loader works again");
	// The next call is not affected.
	Check(FaultGuard::Run([&] { calls++; }, fault) && calls == 2 && fault.code == 0, "a call after a fault");
	// Inside another guarded call only the inner one ends.
	bool inner = true;
	Check(FaultGuard::Run(
	          [&] {
		          FaultGuard::Fault other;
		          inner = FaultGuard::Run([] { WriteNowhere(); }, other);
		          Check(FaultGuard::Active(), "the outer call goes on");
	          },
	          fault) &&
	          !inner,
	      "one call inside another");
#endif
	std::printf("FaultGuardTests: ok\n");
	return 0;
}
