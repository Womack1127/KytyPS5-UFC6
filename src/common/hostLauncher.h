#ifndef KYTY_COMMON_HOSTLAUNCHER_H_
#define KYTY_COMMON_HOSTLAUNCHER_H_

#include <cstdint>
#include <span>
#include <string>

namespace Common {

// One process of the system, as a process list names it.
struct HostProcess {
	uint32_t    id     = 0;
	uint32_t    parent = 0;
	std::string name; // The exe's file name.
};

// Whether PORTHEON's launcher (PORTHEON*.exe) started process `id`, itself or through helpers of its
// own. Not when this project's launcher did, wherever its folder is.
[[nodiscard]] bool StartedByPortheon(std::span<const HostProcess> processes, uint32_t id);

// The same for this process, looked up once. Windows only; false elsewhere. For the credit line shown at
// the game's start (SystemOverlay): nothing else depends on it.
[[nodiscard]] bool StartedByPortheon();

} // namespace Common

#endif // KYTY_COMMON_HOSTLAUNCHER_H_
