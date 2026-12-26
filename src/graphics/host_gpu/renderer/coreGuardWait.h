// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COREGUARDWAIT_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COREGUARDWAIT_H_

#include <atomic>
#include <cstdint>

#if defined(_MSC_VER) && !defined(__clang__)
#include <immintrin.h>
#include <intrin.h>
#endif

namespace CoreGuardWait {

enum class WaitMethod : uint8_t {
	None = 0,
	Mwaitx, // AMD MONITORX / MWAITX (CPUID 0x80000001 ECX[29])
	Umwait, // Intel WAITPKG UMONITOR / UMWAIT (CPUID 0x7:0 ECX[5])
};

[[nodiscard]] inline const char* WaitMethodName(WaitMethod method) noexcept {
	switch (method) {
	case WaitMethod::Mwaitx:
		return "mwaitx";
	case WaitMethod::Umwait:
		return "umwait";
	default:
		return "none";
	}
}

// Dedicated cache line for MONITORX / UMONITOR so unrelated writes never cause false wakeups.
struct alignas(64) MonitorLine {
	std::atomic<uint32_t> word {0};
};

#if defined(__x86_64__) || defined(_M_X64)

inline void CpuId(uint32_t leaf, uint32_t subleaf, uint32_t out[4]) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
	int regs[4] {};
	__cpuidex(regs, static_cast<int>(leaf), static_cast<int>(subleaf));
	for (int i = 0; i < 4; i++) {
		out[i] = static_cast<uint32_t>(regs[i]);
	}
#else
	uint32_t eax = 0;
	uint32_t ebx = 0;
	uint32_t ecx = 0;
	uint32_t edx = 0;
	__asm__ volatile("cpuid"
	                 : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx)
	                 : "a"(leaf), "c"(subleaf));
	out[0] = eax;
	out[1] = ebx;
	out[2] = ecx;
	out[3] = edx;
#endif
}

[[nodiscard]] inline uint64_t ReadTsc() noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
	return __rdtsc();
#else
	uint32_t lo = 0;
	uint32_t hi = 0;
	__asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
	return (static_cast<uint64_t>(hi) << 32u) | lo;
#endif
}

[[nodiscard]] inline WaitMethod DetectWaitMethod() noexcept {
	uint32_t regs[4] {};
	// Check AMD MWAITX first: CPUID Fn8000_0001_ECX[29].
	CpuId(0x80000000u, 0u, regs);
	if (regs[0] >= 0x80000001u) {
		CpuId(0x80000001u, 0u, regs);
		if ((regs[2] & (1u << 29u)) != 0u) {
			return WaitMethod::Mwaitx;
		}
	}
	// Check Intel WAITPKG (UMONITOR / UMWAIT / TPAUSE): CPUID.(EAX=07H, ECX=0H):ECX[5].
	CpuId(0u, 0u, regs);
	if (regs[0] >= 7u) {
		CpuId(7u, 0u, regs);
		if ((regs[2] & (1u << 5u)) != 0u) {
			return WaitMethod::Umwait;
		}
	}
	return WaitMethod::None;
}

// One AMD MONITORX / MWAITX wait in C1 (EAX=0x00) with timer enabled (ECX=0x2) and timeout in
// 32-bit TSC ticks (EBX). Inline bytes keep the translation unit free of -mmwaitx.
inline void WaitMwaitxOnce(const std::atomic<uint32_t>& wake_word, uint32_t expected,
                           uint32_t timeout_tsc) noexcept {
	if (timeout_tsc == 0u) {
		timeout_tsc = 1u;
	}
#if defined(_MSC_VER) && !defined(__clang__)
	_mm_monitorx(const_cast<std::atomic<uint32_t>*>(&wake_word), 0u, 0u);
	if (wake_word.load(std::memory_order_acquire) != expected) {
		return;
	}
	_mm_mwaitx(2u, 0u, timeout_tsc);
#else
	const void* addr = &wake_word;
	// MONITORX: rax = address, ecx = 0 (extensions), edx = 0 (hints).
	__asm__ volatile(".byte 0x0f, 0x01, 0xfa" : : "a"(addr), "c"(0u), "d"(0u) : "memory");
	if (wake_word.load(std::memory_order_acquire) != expected) {
		return;
	}
	// MWAITX: eax = 0 (C1), ebx = timeout_tsc, ecx = 2 (timer enable).
	__asm__ volatile(".byte 0x0f, 0x01, 0xfb"
	                 :
	                 : "a"(0u), "b"(timeout_tsc), "c"(2u)
	                 : "memory");
#endif
}

// One Intel UMONITOR / UMWAIT wait in C0.2 (control=0) up to the 64-bit TSC deadline (EDX:EAX).
// Windows caps a single UMWAIT via IA32_UMWAIT_CONTROL (typically ~100k TSC ticks), so callers
// loop until ReadTsc() >= deadline_tsc. Inline bytes keep the file free of -mwaitpkg.
inline void WaitUmwaitOnce(const std::atomic<uint32_t>& wake_word, uint32_t expected,
                           uint64_t deadline_tsc) noexcept {
#if defined(_MSC_VER) && !defined(__clang__)
	_umonitor(const_cast<std::atomic<uint32_t>*>(&wake_word));
	if (wake_word.load(std::memory_order_acquire) != expected) {
		return;
	}
	(void)_umwait(0u, deadline_tsc);
#else
	const void* addr = &wake_word;
	// UMONITOR rax
	__asm__ volatile(".byte 0xf3, 0x0f, 0xae, 0xf0" : : "a"(addr) : "memory");
	if (wake_word.load(std::memory_order_acquire) != expected) {
		return;
	}
	const uint32_t lo = static_cast<uint32_t>(deadline_tsc);
	const uint32_t hi = static_cast<uint32_t>(deadline_tsc >> 32u);
	// UMWAIT ecx: edx:eax = deadline_tsc, ecx = 0 (C0.2).
	__asm__ volatile(".byte 0xf2, 0x0f, 0xae, 0xf1"
	                 :
	                 : "a"(lo), "d"(hi), "c"(0u)
	                 : "cc", "memory");
#endif
}

// Waits for up to `duration_tsc` TSC ticks using the detected low-power user-mode wait instruction,
// returning early if `wake_word` changes from `expected`. Shared verbatim by Part A and Part C.
inline void WaitTicks(WaitMethod method, const std::atomic<uint32_t>& wake_word, uint32_t expected,
                      uint64_t duration_tsc) noexcept {
	if (method == WaitMethod::None || duration_tsc == 0u) {
		return;
	}
	const uint64_t deadline = ReadTsc() + duration_tsc;
	while (wake_word.load(std::memory_order_acquire) == expected) {
		const uint64_t now = ReadTsc();
		if (now >= deadline) {
			break;
		}
		const uint64_t remaining = deadline - now;
		if (method == WaitMethod::Mwaitx) {
			const uint32_t chunk = remaining > 0xFFFFFFFFull ? 0xFFFFFFFFu
			                                                 : static_cast<uint32_t>(remaining);
			WaitMwaitxOnce(wake_word, expected, chunk);
		} else if (method == WaitMethod::Umwait) {
			WaitUmwaitOnce(wake_word, expected, deadline);
		} else {
			break;
		}
	}
}

#else

[[nodiscard]] inline uint64_t ReadTsc() noexcept {
	return 0;
}

[[nodiscard]] inline WaitMethod DetectWaitMethod() noexcept {
	return WaitMethod::None;
}

inline void WaitTicks(WaitMethod /*method*/, const std::atomic<uint32_t>& /*wake_word*/,
                      uint32_t /*expected*/, uint64_t /*duration_tsc*/) noexcept {}

#endif

} // namespace CoreGuardWait

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COREGUARDWAIT_H_
