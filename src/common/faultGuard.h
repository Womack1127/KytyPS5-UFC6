// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_COMMON_FAULTGUARD_H_
#define EMULATOR_INCLUDE_EMULATOR_COMMON_FAULTGUARD_H_

#include <cstdint>
#include <memory>
#include <string>
#include <type_traits>

// Calls into code that is not ours (a video driver's DLSS files) which the game can do without. Report #41: the
// game ended with 0xc0000005 inside NVIDIA's DLSS start, without a word in the log. Windows only: elsewhere a
// guarded call is an ordinary one.
namespace Common::FaultGuard {

struct Fault {
	uint32_t code    = 0; // the Windows exception, 0 = none
	uint64_t address = 0; // of the code that failed
	uint64_t target  = 0; // the memory it wanted (0xc0000005)
	uint32_t access  = 0; // 0 = read, 1 = write, 8 = execute
	uint64_t offset  = 0; // of the code in its file
	char     module[64] {}; // the file's name, without its folder

	// "exception 0xc0000005 in x.dll+0x1234 (a read of 0x0)"
	[[nodiscard]] std::string Text() const;
};

// False when the call failed with a hardware fault on this thread; fault then says where. C++ exceptions pass.
bool RunRaw(void (*call)(void*), void* context, Fault& fault);

template <typename Call>
bool Run(Call&& call, Fault& fault) {
	using Function = std::remove_reference_t<Call>;
	return RunRaw([](void* context) { (*static_cast<Function*>(context))(); },
	              const_cast<void*>(static_cast<const void*>(std::addressof(call))), fault);
}

// After a fault: whether Windows can still load files and start threads. A call that failed while it loaded a file
// can leave the loader locked for good; the program would stand still at its next thread instead of ending.
[[nodiscard]] bool LoaderWorks(uint32_t wait_ms = 3000) noexcept;
// Ends the program when that is so, with a line that the launcher explains. Otherwise returns.
void EndIfStuck();

// This thread is in a guarded call: a fault is not the end of the game and gets no crash report.
[[nodiscard]] bool Active() noexcept;

// While it lives, the first faults of every thread go straight into the log, whoever handles them: a file that
// fails while Windows loads it only says that its start failed. Not for the time when the game runs: page faults
// are part of the emulation then.
class Watch {
public:
	explicit Watch(const char* step) noexcept;
	~Watch();
	Watch(const Watch&)            = delete;
	Watch& operator=(const Watch&) = delete;

private:
	[[maybe_unused]] void* m_handler = nullptr;
};

} // namespace Common::FaultGuard

#endif // EMULATOR_INCLUDE_EMULATOR_COMMON_FAULTGUARD_H_
