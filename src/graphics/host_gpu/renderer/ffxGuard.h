// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FFXGUARD_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FFXGUARD_H_

#include "common/faultGuard.h"

#include <atomic>
#include <cstdio>
#include <type_traits>

// The calls into AMD's files (FSR and its frame generation). The game can do without either, so a crash in there is
// a failed call instead of the end of the game (#41). After one crash that part of AMD's code is not called again,
// not even to clean up: what state it is in is not known.
namespace Libs::Graphics {

class FfxGuard {
public:
	constexpr FfxGuard(const char* name, void (*crashed)()): m_name(name), m_on_crash(crashed) {}

	template <typename Function, typename... Arguments>
	auto operator()(const char* step, Function function, Arguments... arguments) {
		using Result = decltype(function(arguments...));
		const auto failed = [] {
			if constexpr (!std::is_void_v<Result>) {
				return static_cast<Result>(Failed);
			}
		};
		if (Crashed()) {
			return failed();
		}
		std::conditional_t<std::is_void_v<Result>, int, Result> result {};
		Common::FaultGuard::Fault                               fault;
		const auto                                              call = [&] {
			if constexpr (std::is_void_v<Result>) {
				function(arguments...);
			} else {
				result = function(arguments...);
			}
		};
		if (!Common::FaultGuard::Run(call, fault)) {
			m_crashed.store(true, std::memory_order_release);
			std::printf("WARNING: %s: AMD's code crashed (%s): %s; it is off this session\n", m_name, step,
			            fault.Text().c_str());
			std::fflush(stdout);
			Common::FaultGuard::EndIfStuck();
			m_on_crash();
			return failed();
		}
		if constexpr (!std::is_void_v<Result>) {
			return result;
		}
	}

	[[nodiscard]] bool Crashed() const noexcept { return m_crashed.load(std::memory_order_acquire); }

private:
	static constexpr int Failed = 3; // FFX_API_RETURN_ERROR_RUNTIME_ERROR; also no VkResult a caller takes for good

	const char*       m_name;
	void (*m_on_crash)();
	std::atomic<bool> m_crashed {false};
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_FFXGUARD_H_
