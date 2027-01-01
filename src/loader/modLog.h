// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef KYTY_LOADER_MOD_LOG_H_
#define KYTY_LOADER_MOD_LOG_H_

// Read-only logging hooks on guest functions, set up by a cheat-file mod's "log" array (see
// gamePatch.cpp). Each hooked function jumps to a stub that calls the logger with the argument
// registers, then runs the function's moved first instructions and carries on. Off unless an
// enabled mod has a "log" array. F5 writes a marker line; F6 pauses and resumes logging.

#include "common/common.h"

#include <cstdint>
#include <string>
#include <vector>

namespace Loader::ModLog {

struct Hook {
	std::string          name;
	uint64_t             source_address = 0; // as written in the cheat file
	uint64_t             target_address = 0; // in the loaded module
	std::vector<uint8_t> moved;              // the function's first whole instructions, as in the game
	// "" every call; "once" first, 10th, 100th... call with the same caller and raw arguments;
	// "resp_open", "resp_set", "resp_send": group key/value sets on a thread into one response line
	// (a set outside an open response is logged like "once").
	std::string mode;
	// One letter per argument register (rdi, rsi, rdx, rcx, r8, r9): i int32, q int64, p pointer
	// with 0x40 bytes, s string, S string or else pointer, t table pointer (0x100 bytes, first time).
	std::string args;
	bool        ret = false; // also log the return value (rax)
};

// Installs the hooks whose bytes still match "moved" (others are skipped with a message) and starts
// the log at log_file, with a time stamp added to its name. module_begin/module_end: the module the
// hooks are in, for stub placement and caller addresses.
bool Install(std::vector<Hook> hooks, const std::string& log_file, uint64_t module_begin,
             uint64_t module_end, std::string* error);
// Writes what is buffered (at shutdown).
void Flush();

} // namespace Loader::ModLog

#endif // KYTY_LOADER_MOD_LOG_H_
