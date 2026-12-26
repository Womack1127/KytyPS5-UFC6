// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_COMMON_PICTUREFIXES_H_
#define EMULATOR_INCLUDE_EMULATOR_COMMON_PICTUREFIXES_H_

#include "common/switches.h"

namespace Common {

// The picture fixes brought over from the original KytyPS5 (each names its commit where it is). They are new for
// UFC 6: KYTY_PICTURE_FIXES=0 turns all of them off, to tell whether one of them breaks something.
inline bool PictureFixesEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_PICTURE_FIXES");
		return text == nullptr || text[0] != '0';
	}();
	return enabled;
}

} // namespace Common

#endif // EMULATOR_INCLUDE_EMULATOR_COMMON_PICTUREFIXES_H_
