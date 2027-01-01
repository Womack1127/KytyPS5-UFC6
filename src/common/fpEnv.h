// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef KYTY_COMMON_FP_ENV_H_
#define KYTY_COMMON_FP_ENV_H_

#include "common/common.h"
#include "common/switches.h"

#include <cstdint>

namespace Common {

struct FpEnv {
	uint32_t mxcsr;
	uint16_t control;
};

// The console starts its threads with denormal floats read and written as zero. Windows and Linux
// don't: every denormal then takes a slow microcode path, and results differ from the console.
inline constexpr FpEnv GuestFpEnv {0x9fc0, 0x037f};

inline FpEnv ReadFpEnv() {
	FpEnv env {};
#if defined(__x86_64__) || defined(_M_X64)
	asm volatile("stmxcsr %0\n\tfnstcw %1" : "=m"(env.mxcsr), "=m"(env.control) : : "memory");
#endif
	return env;
}

inline void WriteFpEnv(FpEnv env) {
#if defined(__x86_64__) || defined(_M_X64)
	asm volatile("ldmxcsr %0\n\tfldcw %1" : : "m"(env.mxcsr), "m"(env.control) : "memory");
#else
	(void)env;
#endif
}

// KYTY_GUEST_FP_ENV=0 leaves the host's floating-point mode, as before.
inline bool GuestFpEnvEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_GUEST_FP_ENV");
		return text == nullptr || text[0] != '0';
	}();
	return enabled;
}

inline void EnterGuestFpEnv() {
	if (GuestFpEnvEnabled()) {
		WriteFpEnv(GuestFpEnv);
	}
}

} // namespace Common

#endif /* KYTY_COMMON_FP_ENV_H_ */
