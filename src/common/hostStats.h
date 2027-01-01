#ifndef KYTY_COMMON_HOST_STATS_H_
#define KYTY_COMMON_HOST_STATS_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace Common {

enum class MemoryPressure { Unknown, Normal, Warning, Critical };
enum class ThermalPressure { Unknown, Nominal, Moderate, Heavy, Critical };

struct ThreadUsage {
	std::string name;
	double      cpu_percent = 0.0; // Of one core.
};

// Host-wide and process-wide resource usage. Missing values are std::nullopt; rates are per
// second since the previous sample.
struct HostStats {
	uint32_t logical_cores = 0;

	// Processing.
	std::optional<double>    process_cpu_percent; // Share of all logical cores, 0-100.
	std::optional<double>    system_cpu_percent;  // Whole machine, 0-100.
	std::optional<uint32_t>  thread_count;
	std::vector<ThreadUsage> busiest_threads; // Busiest first.
	std::optional<double>    context_switches_per_s;
	std::optional<double>    page_faults_per_s;
	std::optional<double>    page_ins_per_s; // Faults that read from disk.
	ThermalPressure          thermal_pressure = ThermalPressure::Unknown;

	// Emulator process memory.
	std::optional<uint64_t> process_memory; // Physical footprint / resident set.
	std::optional<uint64_t> process_resident;
	std::optional<uint64_t> process_compressed; // Compressed or swapped out.
	std::optional<uint64_t> process_file_backed;
	std::optional<uint64_t> process_virtual; // Reserved address space.

	// System memory.
	std::optional<uint64_t> system_memory_used;
	std::optional<uint64_t> system_memory_total;
	std::optional<uint64_t> system_wired;
	std::optional<uint64_t> system_compressed;
	std::optional<uint64_t> system_cached; // File cache, reclaimable.
	std::optional<uint64_t> system_free;
	std::optional<uint64_t> swap_used;
	std::optional<uint64_t> swap_total;
	MemoryPressure          memory_pressure = MemoryPressure::Unknown;

	// Disk I/O of the emulator process.
	std::optional<double> disk_read_per_s;
	std::optional<double> disk_write_per_s;

	// GPU, whole device (macOS IOAccelerator).
	std::string             gpu_model;
	std::optional<uint32_t> gpu_cores;
	std::optional<double>   gpu_percent;
	std::optional<double>   gpu_renderer_percent;
	std::optional<double>   gpu_tiler_percent;
	std::optional<uint64_t> gpu_memory_in_use; // System memory the GPU driver has in use.
	std::optional<uint64_t> gpu_memory_allocated;
	std::optional<uint64_t> gpu_recoveries; // GPU resets since boot.
};

// May block for a few milliseconds (thread enumeration, OS registry reads), so call it off the
// render thread. The first sample has no rates.
class HostStatsSampler final {
public:
	HostStatsSampler();
	~HostStatsSampler();
	HostStatsSampler(const HostStatsSampler&)            = delete;
	HostStatsSampler& operator=(const HostStatsSampler&) = delete;

	[[nodiscard]] HostStats Sample();

private:
	struct Impl;
	std::unique_ptr<Impl> m_impl;
};

// Only the threads: the processor time of each since it began. May block for some milliseconds.
struct ThreadTimes {
	struct One {
		uint64_t    id = 0;
		std::string name; // Empty: none.
		uint64_t    cpu_ns = 0;
		bool        game   = false; // NoteGameThread.
	};
	std::vector<One> threads;
	uint64_t         process_ns    = 0; // With threads that have ended.
	uint32_t         logical_cores = 0;
};
[[nodiscard]] ThreadTimes ReadThreadTimes();
// A thread that the game made begins or ends: its number in the operating system.
void NoteGameThread(uint64_t id, bool begins);

// How fast the processor runs, in percent of the speed it is sold with, over 100 while it goes faster (Windows' "% Processor Performance").
class CpuSpeed final {
public:
	CpuSpeed();
	~CpuSpeed();
	CpuSpeed(const CpuSpeed&)            = delete;
	CpuSpeed& operator=(const CpuSpeed&) = delete;

	// The mean since the last call (or since this was made). 0: not known (and always on other systems).
	[[nodiscard]] double Percent();

private:
	void* m_query   = nullptr;
	void* m_counter = nullptr;
};

} // namespace Common

#endif /* KYTY_COMMON_HOST_STATS_H_ */
