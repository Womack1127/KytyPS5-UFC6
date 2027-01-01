// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "gt-where:", "gt-cache:", "gt-buffers:" and "gt-draw:" lines, and when the "gt-frame" lines come (gtWhere.h): a thread that says what it does, and one that looks now and then.
//   gt_where_tests       Time is a number here, so nothing depends on the computer's load. The moments to look at are the
//                        engine's (Moments). What says where the thread is are the engine's own marks and waits: DrawPhaseTimer,
//                        WaitTimer, and the functions that wait, cut out of their files at build time (gtWhere/cut.cmake).
//                        A draw's and a compute step's way through them: gtWhere/parts.h. What misses count: gtWhere/misses.h.
//   gt_where_tests off   The same without KYTY_GT_WHERE: no byte is written, no thread is started.
//   gt_where_tests on    KYTY_GT_WHERE=1 as in the engine: a real thread looks at this one, and the lines come out.
#include "common/debugCounters.h"
#include "common/latencyMeter.h"
#include "common/switches.h"
#include "common/threads.h"
#include "graphics/guest_gpu/command_processor/forkGains.h"
#include "graphics/host_gpu/renderer/debug.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/frameCensus.h"
#include "graphics/host_gpu/renderer/gtTime.h"
#include "graphics/host_gpu/renderer/gtStops.h"
#include "graphics/host_gpu/renderer/gtWhere.h"
#include "graphics/host_gpu/renderer/threadSampler.h"

#include <array>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <semaphore>
#include <string>
#include <thread>
#include <vector>

#undef EXIT
#undef EXIT_IF
#undef EXIT_NOT_IMPLEMENTED
#define EXIT(...) (std::fprintf(stderr, __VA_ARGS__), std::abort())
#define EXIT_IF(x) ((x) ? (std::fprintf(stderr, "EXIT_IF(%s) %s:%d\n", #x, __FILE__, __LINE__), std::abort()) : (void)0)
#define EXIT_NOT_IMPLEMENTED(x) EXIT_IF(x)
#undef KYTY_PROFILER_BLOCK
#define KYTY_PROFILER_BLOCK(name) ((void)0)

namespace {

void Check(bool condition, const std::string& text, double got = 0, double want = 0) {
	if (!condition) {
		std::fprintf(stderr, "GtWhereTests: %s (got %g, want %g)\n", text.c_str(), got, want);
		std::fflush(stderr);
		std::_Exit(1);
	}
}

using namespace Libs::Graphics;

// --- Time ----------------------------------------------------------------------------------------------------------

// The busy thread is this program: it lets time pass with Spend. The looking thread is a thread of its own that only runs
// when its moment has come, while this one stands still. `grid`: its timed waits end on whole steps of so many ns.
class Time {
public:
	uint64_t now = 1'000'000'000;

	void Start(uint64_t grid, uint64_t seed) {
		m_grid   = grid;
		m_quit   = false;
		m_look   = std::thread([this, seed] {
            m_turn.acquire();
            GtWhere::Moments moments(seed);
            while (!m_quit) {
                moments.Round(*this, [this] {
                    if (!m_quit) {
                        interval.Count(GtWhere::Look());
                    }
                });
            }
            m_back.release();
		});
		Turn();
	}
	void Stop() {
		m_quit = true;
		Turn();
		m_look.join();
	}
	// The busy thread.
	void Pass(uint64_t ns) {
		const auto to = now + ns;
		while (m_look.joinable() && m_due <= to) {
			now = std::max(now, m_due);
			Turn();
		}
		now = to;
	}
	// The looking thread's clock.
	void Sleep(uint64_t ns) {
		auto at = now + ns;
		if (m_grid != 0) {
			at = (at + m_grid - 1u) / m_grid * m_grid;
		}
		WaitUntil(at);
	}
	[[nodiscard]] uint64_t Now() const { return now; }
	void                   SpinUntil(uint64_t at) { WaitUntil(std::max(at, now)); }

	GtWhere::Interval interval;

private:
	void Turn() {
		m_turn.release();
		m_back.acquire();
	}
	void WaitUntil(uint64_t at) {
		if (m_quit) {
			return;
		}
		m_due = at;
		m_back.release();
		m_turn.acquire();
	}
	std::thread           m_look;
	std::binary_semaphore m_turn {0}, m_back {0};
	uint64_t              m_grid = 0, m_due = UINT64_MAX;
	bool                  m_quit = false; // (Changed while the other one waits.)
};
Time g_time;

struct TestClock {
	using duration   = std::chrono::nanoseconds;
	using time_point = std::chrono::time_point<TestClock, duration>;
	using rep        = duration::rep;
	using period     = duration::period;
	static time_point     now() { return time_point(duration(g_time.now)); }
};

// What really was, in ns, by kind.
std::array<uint64_t, GtWhere::Kinds> g_truth {};
bool                                 g_on = true;
constexpr uint8_t                    Untouched = 77;
// The thread is in this kind of work for so long.
void Spend(GtWhere::Kind kind, uint64_t ns) {
	if (g_on) {
		Check(GtWhere::Look() == kind, "a wrong place", GtWhere::Look(), kind);
	} else {
		Check(GtWhere::g_place.kind.load() == Untouched, "the byte was written", GtWhere::g_place.kind.load(), Untouched);
	}
	g_truth[kind] += ns;
	g_time.Pass(ns);
}
// What a wait does while it waits: time passes in this kind, and at its end something happens.
GtWhere::Kind         g_pause_kind = GtWhere::Kinds;
uint64_t              g_pause_until = 0;
std::function<void()> g_pause_end;
void                  Wait(GtWhere::Kind kind, uint64_t ns, std::function<void()> end) {
    g_pause_kind  = kind;
    g_pause_until = g_time.now + ns;
    g_pause_end   = std::move(end);
}
void Pause() {
	Spend(g_pause_kind, 7'000);
	if (g_pause_end && g_time.now >= g_pause_until) {
		std::exchange(g_pause_end, nullptr)();
	}
}
void SleepUntil(TestClock::time_point at) {
	if (const auto to = static_cast<uint64_t>(at.time_since_epoch().count()); to > g_time.now) {
		Spend(g_pause_kind, to - g_time.now);
	}
}

} // namespace

// --- What stands around the engine's functions ---------------------------------------------------------------------

namespace Libs::Graphics {

static uint64_t g_hash = 0; // KYTY_DEBUG_DRAW_PHASES
uint64_t        DrawPhaseTimer::Hash() { return g_hash; }
#include "gtWhere/parts.h"
#include "gtWhere/misses.h"

namespace DrainStats {
void     Record(Kind, Reason, uint32_t, uint64_t) noexcept {}
bool     TimelineActive() noexcept { return false; }
uint64_t TimelineNow() noexcept { return 0; }
void     TimelineWait(Kind, Reason, uint32_t, std::chrono::steady_clock::time_point, std::chrono::steady_clock::time_point) noexcept {}
} // namespace DrainStats
namespace DrainStats { // (Asked by the timers above and by what waits, for the log's "hitch:" line.)
void     RecordUntil(Kind, Reason, uint32_t, uint64_t, uint64_t) noexcept {}
uint64_t OpenWait(Kind, Reason, uint64_t) noexcept { return NoOpenWait; }
void     CloseWait(uint64_t) noexcept {}
void     NoteUploadWait(uint64_t) noexcept {}
} // namespace DrainStats
static uint64_t TestTime(TestClock::time_point time) { return static_cast<uint64_t>(time.time_since_epoch().count()); }
struct GuestGpu {
	static bool IsGpuThread() { return true; }
};
namespace GpuZones {
static bool g_op_ring = false;
}

class CommandStream {
public:
	struct Impl;
};
static thread_local CommandStream::Impl* t_consuming = nullptr;
#define GT_WHERE_STREAM
#include "gt_where_cut.inc"
#undef GT_WHERE_STREAM

struct AsyncUploads {
	std::atomic<uint64_t> pending {0}, completed {0};
	static bool           JoinAssist() { return true; }
	static bool           JoinAssistAb() { return false; }
	void                  AssistIfOpen() {}
#define GT_WHERE_JOIN
#include "gt_where_cut.inc"
#undef GT_WHERE_JOIN
};
bool AbFeatureOff() noexcept { return false; }

struct TestDevice {
	bool timeout = false;
	vk::Result waitSemaphores(const vk::SemaphoreWaitInfo*, uint64_t) const {
		Spend(GtWhere::Card, 900'000);
		return vk::Result::eSuccess;
	}
	vk::Result getSemaphoreCounterValue(vk::Semaphore, uint64_t*) const { return vk::Result::eSuccess; }
};
struct MasterSemaphore {
	struct {
		TestDevice device;
		bool       checkpoints_enabled = false;
	} m_graphics;
	vk::Semaphore                       m_semaphore;
	std::atomic<uint64_t>               m_believed_tick {0};
	bool                                IsFree(uint64_t tick) const { return tick == 0; }
	void                                Refresh() {}
	uint64_t                            CurrentTick() const { return 1; }
	void                                Wait(uint64_t tick);
};
static void ReportOpRing(uint64_t) {}
template <class T>
static void ReportCheckpoints(T&) {}
template <class T>
static void ReportDeviceFault(T&, vk::Result, uint64_t) {}

struct CommandScheduler {
	uint32_t flushed = 0;
	void     Flush() {
        flushed++;
        Spend(GtWhere::Events, 60'000);
	}
};
void DebugFrameRepeatFlip() {}
void DrawRepeatFlip() {}
void DebugWatchTick() {}
bool StampTraceEnabled() noexcept { return false; }
void StampTraceFrame() noexcept {}

namespace VideoOut {
constexpr int VIDEO_OUT_ERROR_FLIP_QUEUE_FULL = -7;
}
constexpr int OK = 0;
struct TestVideoOut {
	int full = 0; // How often there is no slot.
	template <class Buffer>
	int SubmitFlipFromGpu(Buffer&, int, int, int, int64_t, uint64_t& id) {
		id = 1;
		return full-- > 0 ? VideoOut::VIDEO_OUT_ERROR_FLIP_QUEUE_FULL : OK;
	}
	void WaitForSubmitSlot(int) { Spend(GtWhere::Cap, 300'000); }
};
class CommandBuffer {
public:
	TestVideoOut   video_out;
	CommandBuffer& GetContext() { return *this; }
	TestVideoOut&  GetVideoOut() { return video_out; }
};

struct TestFuture {
	bool        ready = false, there = true;
	std::future_status wait_for(std::chrono::seconds) const { return ready ? std::future_status::ready : std::future_status::timeout; }
	void        wait() {
        if (!ready) {
            Spend(GtWhere::Compile, 200'000);
        }
        ready = true;
	}
	bool         valid() const { return there; }
	vk::Pipeline get() {
		wait();
		return vk::Pipeline(reinterpret_cast<VkPipeline>(uintptr_t {16}));
	}
};
struct PipelineLibraryCache {
	struct Found {
		vk::Pipeline pipeline;
		bool         prefetched = false;
	};
	struct Entry {
		vk::Pipeline pipeline;
		bool         prefetched = true;
		TestFuture   pending;
	};
	std::map<std::string, Entry> m_libraries;
	Found                        Find(const std::string& key);
};
struct Use { // Of a file: marks and scopes, and counts.
	const char* file;
	uint32_t    places, counts;
};
#include "gt_where_cut.inc"

enum class ComputeOrigin { Replay, Prefetch, Sync };
template <class... T>
static void PipelineCacheLog(const char*, T&&...) {}
static vk::Pipeline ComputePipeline(TestFuture result) {
	struct {
		bool RunHere(uint64_t) { return false; }
	} queue;
	auto* const m_compute_queue = &queue;
	struct {
		uint64_t id = 1;
	} compute_program;
	const auto origin_waited = ComputeOrigin::Prefetch;
#define GT_WHERE_COMPUTE
#include "gt_where_cut.inc"
#undef GT_WHERE_COMPUTE
	return pipeline;
}

// The look-up of a compute step's pipeline: the engine's function, around a table that takes its time.
static bool     ComputeFastPathEnabled() { return true; }
struct PipelineCache {
	struct Pipeline {
		uint32_t looked = 0;
	};
	struct Entry {
		uint64_t  id       = 7;
		Pipeline* pipeline = nullptr;
	};
	static constexpr size_t ComputePipelineFastSize = 512;
	struct Table {
		Entry  entry;
		Entry& operator[](size_t) {
			entry.pipeline->looked++;
			Spend(GtWhere::Pipelines, 9'000);
			return entry;
		}
	} m_compute_pipeline_fast;
	std::map<uint64_t, std::unique_ptr<Pipeline>> m_compute_pipelines;
	Common::Mutex m_mutex;
	PipelineCache() { m_compute_pipeline_fast.entry.pipeline = (m_compute_pipelines[7] = std::make_unique<Pipeline>()).get(); }
	Pipeline* FastComputePipeline(uint64_t id);
};
#define GT_WHERE_FAST
#include "gt_where_cut.inc"
#undef GT_WHERE_FAST

// How a draw finds its pipeline: the engine's lines of ExecutePreparedDraw, around tables that this test fills. What they say of it
// (short_key) has to be what happened: no look-up. It is the second number of pso=.
struct DrawPipelines {
	struct Pipeline {
		bool optimize_pending = false;
	};
	struct PipelineChainKey {
		uint32_t                 size   = 0;
		bool                     usable = true;
		std::array<uint64_t, 64> words {};
		bool                     operator==(const PipelineChainKey&) const = default;
	};
	struct PipelineChain {
		Pipeline*        pipeline  = nullptr;
		uint64_t         cx_writes = 0, cx_hash = 0;
		PipelineChainKey key;
	};
	struct Memo {
		Pipeline*        pipeline = nullptr;
		PipelineChainKey chain_key;
	};
	struct Case {
		uint64_t context = 0, key = 0; // The context registers, and all else a pipeline depends on.
		bool     memo_taken = false, keyed = false;
	};
	bool                       lean = true, table = true, chains = true; // KYTY_DRAW_LEAN, KYTY_PIPELINE_CHAIN
	uint32_t                   lookups = 0;
	std::map<uint64_t, Pipeline> all;
	PipelineChain              m_pipeline_chain;
	std::vector<PipelineChain> m_pipeline_table;
	static constexpr size_t    PipelineTableSize = 256;
	Memo                       memo_entry;
	struct {
		bool keyed = false;
	} m_draw_memo_draw;
	struct {
		uint64_t pipelines_taken = 0;
	} g_draw_memo_stats;

	// True: the engine's lines say that the short key found it.
	bool Draw(const Case& draw) {
		struct Id {
			uint64_t id = 0;
		};
		struct {
			struct {
				std::array<Id, 3> vertex;
				Id                pixel;
			} programs;
			bool     ps_active   = true;
			uint32_t color_count = 2;
			uint64_t key         = 0;
			struct Vertex {
				int buffers_num = 2, resources_num = 3;
			} vertex;
			const Vertex& VertexInfo(int) const { return vertex; }
		} state;
		state.key = draw.key;
		struct {
			uint64_t                 hash;
			decltype(auto)           GetRegisters() const { return (*this); }
			uint64_t                 ContentHash() const { return hash; }
		} buffer {draw.context};
		struct {
			int GetPrimType() const { return 4; }
		} ucfg;
		struct Cold {
			static void VerifyPipelineChainHit(Pipeline*, Pipeline*) {}
			static void UpdateDrawMemoPipeline(Memo* memo, Pipeline* found, bool, const PipelineChainKey& key) { *memo = {found, key}; }
		};
		struct HitStats {
			enum { PipelineCalls, PipelineHits };
			static void Add(int) {}
		};
		const auto DrawLeanEnabled = [&] { return lean; };
		const auto PipelineTableEnabled = [&] { return table; };
		const auto PipelineChainEnabled = [&] { return chains; };
		const auto VerifyPipelineChain = [] { return false; };
		const auto VerifyDrawMemo = [] { return false; };
		const auto ActiveCxWrites = [] { return uint64_t {0}; };
		const auto ContextUnchanged = [](uint64_t, uint64_t then, uint64_t now) { return then == now; };
		const int  topology = 0, feedback_aspects = 0;
		const bool primitive_restart_enable = false, mesh_active = false, memo_taken = draw.memo_taken;
		auto* const memo = memo_taken ? &memo_entry : nullptr;
		// (As many words as ExecutePreparedDraw expects: 3 programs and 6 more, the pixel stage, 2 a color target, vertex buffers and attributes.)
		const auto EmitPipelineChainKey = [](const auto& from, int, bool, int, int, bool, auto&& word) {
			for (uint64_t i = 0; i < 3u + 6u + 1u + 4u + 5u; i++) {
				if (!word(i == 7 ? from.key : i)) {
					return false;
				}
			}
			return true;
		};
		const auto BuildPipelineChainKey = [&](PipelineChainKey& key, const auto& from, int a, bool b, int c, int d, bool e) {
			key.size = 0;
			return EmitPipelineChainKey(from, a, b, c, d, e, [&](uint64_t word) {
				key.words[key.size++] = word;
				return true;
			});
		};
		const auto lookup_pipeline = [&] {
			lookups++;
			return &all[draw.context * 1000u + draw.key];
		};
		using PipelineCache    = DrawPipelines;
		m_draw_memo_draw.keyed = draw.keyed;
#define GT_WHERE_SHORT_KEY
#include "gt_where_cut.inc"
#undef GT_WHERE_SHORT_KEY
		Check(found_pipeline == &all[draw.context * 1000u + draw.key], "a draw got another pipeline than its own: this test's tables are wrong");
		return short_key;
	}
};

} // namespace Libs::Graphics

namespace {

using GtWhere::Kind;

void TestShortKey() {
	for (const bool lean: {true, false}) {
		DrawPipelines pipelines {.lean = lean};
		uint32_t      by_key = 0, draws = 0;
		const auto    draw   = [&](const DrawPipelines::Case& one, bool want, const char* text) {
            const auto before = pipelines.lookups;
            const bool said   = pipelines.Draw(one);
            Check((pipelines.lookups == before) == want, std::string("this test expects another way: ") + text);
            Check(said == want, std::string("pso= says something else than what happened: ") + text, said, want);
            by_key += said ? 1u : 0u;
            draws++;
		};
		draw({1, 1}, false, "the first draw");
		draw({1, 1}, true, "the same again");
		draw({2, 1}, false, "other context registers");
		draw({2, 1}, true, "the same again");
		draw({2, 2}, false, "another key in the same context");
		draw({2, 2}, true, "the same again");
		draw({1, 1}, lean, "the first one again: only the table has it"); // (KYTY_DRAW_LEAN=2, as the launcher sets it.)
		pipelines.all[2002].optimize_pending = true;
		draw({2, 2}, false, "a pipeline that will be replaced");
		draw({3, 1, true, true}, false, "a remembered draw without a pipeline yet");
		draw({3, 1, true, true}, true, "a remembered draw");
		pipelines.chains = false;
		draw({1, 1}, false, "without the short key");
		draw({3, 1, true, true}, true, "a remembered draw, without the short key");
		Check(by_key >= 5 && by_key < draws, "one answer only", by_key, draws);
	}
}

// Every file that stores a place or counts, and how often. A new one: add it to the way of a draw or a step (parts.h) or see that it gives
// back what was there (a Scope, a Part), and that only the GPU thread gets there. Then write it down here.
void TestUses() {
	static constexpr Use Known[] = {
		{"graphics/guest_gpu/command_processor/drawForker.cpp", 5, 0},
		{"graphics/guest_gpu/command_processor/drawSpeculator.cpp", 1, 0},
		{"graphics/guest_gpu/command_processor/pm4Handlers.cpp", 1, 0},
		{"graphics/guest_gpu/graphicsRun.cpp", 8, 0},
		{"graphics/host_gpu/renderer/cache/bufferCache.cpp", 9, 3},
		{"graphics/host_gpu/renderer/colorRenderTarget.cpp", 0, 2},
		{"graphics/host_gpu/renderer/commandHooks.cpp", 2, 0},
		{"graphics/host_gpu/renderer/debug.cpp", 1, 0},
		{"graphics/host_gpu/renderer/drainStats.h", 1, 0},
		{"graphics/host_gpu/renderer/image/imageView.cpp", 1, 0},
		{"graphics/host_gpu/renderer/masterSemaphore.cpp", 1, 0},
		{"graphics/host_gpu/renderer/pipeline/descriptors.cpp", 17, 12},
		{"graphics/host_gpu/renderer/pipeline/pipelineCache.cpp", 22, 0},
		{"graphics/host_gpu/renderer/pipeline/pipelineLibrary.cpp", 1, 0},
		{"graphics/host_gpu/renderer/renderCompute.cpp", 11, 0},
		{"graphics/host_gpu/renderer/renderContext.cpp", 1, 0},
		{"graphics/host_gpu/renderer/renderDraw.cpp", 23, 8},
		{"graphics/host_gpu/renderer/sync.cpp", 1, 0},
		{"graphics/presentation/window/swapchain.cpp", 3, 0},
	};
	std::map<std::string, std::pair<uint32_t, uint32_t>> known;
	for (const auto& use: Known) {
		known[use.file] = {use.places, use.counts};
	}
	for (const auto& use: Uses) {
		const auto it = known.find(use.file);
		Check(it != known.end(), std::string(use.file) + " stores a place or counts, and is not known here (TestUses)", use.places + use.counts, 0);
		Check(it->second.first == use.places, std::string(use.file) + " has more or fewer marks than are known here (TestUses)", use.places, it->second.first);
		Check(it->second.second == use.counts, std::string(use.file) + " counts in more or fewer places than are known here (TestUses)", use.counts, it->second.second);
		known.erase(it);
	}
	Check(known.empty(), known.empty() ? "" : known.begin()->first + " has no mark any more (TestUses)");
}

// --- The moments ---------------------------------------------------------------------------------------------------

// A share of 30% in each frame, in so many pieces, looked at for 30 seconds: what comes out. `once`: one look for a wait of 4
// to 5 ms, as the study of this had it.
double Share(uint64_t frame, uint64_t grid, uint64_t pieces, uint64_t phase, uint64_t seed, bool once = false) {
	struct Clock {
		uint64_t now = 0, grid = 0;
		void     Sleep(uint64_t ns) {
            now += ns;
            now = grid != 0 ? (now / grid + 1u) * grid : now;
		}
		[[nodiscard]] uint64_t Now() const { return now; }
		void                   SpinUntil(uint64_t at) { now = std::max(now, at); }
	} clock {.now = 0, .grid = grid};
	GtWhere::Moments moments(seed);
	uint64_t         looks = 0, hits = 0;
	const auto       look = [&] {
        // (In units of a frame's thousandth of a piece: 300 of 1000.)
        hits += (clock.now + phase) % frame * pieces % frame < frame * 3u / 10u ? 1u : 0u;
        looks++;
	};
	uint64_t state = seed;
	while (clock.now < 30'000'000'000) {
		if (once) {
			state = state * 6364136223846793005ull + 1442695040888963407ull;
			clock.Sleep(4'000'000 + (state >> 33u) % 1'000'000);
			look();
		} else {
			moments.Round(clock, look);
		}
	}
	return 100.0 * static_cast<double>(hits) / static_cast<double>(looks);
}

void TestMoments() {
	uint32_t runs = 0;
	double   worst = 0, worst_once = 0;
	double   sum = 0;
	for (const uint64_t frame: {20'000'000ull, 16'667'000ull, 33'333'000ull, 16'500'000ull, 33'500'000ull, 10'000'000ull}) { // (Three on a grid of 0.5 ms.)
		for (const uint64_t grid: {0ull, 500'000ull, 1'000'000ull, 15'625'000ull}) {
			for (const uint64_t pieces: {1ull, 40ull, 4000ull}) {
				double here = 0;
				for (uint64_t phase = 0; phase < 8; phase++) {
					for (uint64_t seed = 1; seed <= 5; seed++) {
						const auto share = Share(frame, grid, pieces, phase * frame / 8u / pieces, seed * 77u);
						here             = std::max(here, std::abs(share - 30.0));
						sum += (share - 30.0) * (share - 30.0);
						runs++;
					}
					if (grid == 1'000'000) {
						worst_once = std::max(worst_once, std::abs(Share(frame, grid, pieces, phase * frame / 8u / pieces, 5, true) - 30.0));
					}
				}
				worst = std::max(worst, here);
				std::fprintf(stderr, "  frame %6.3f ms, timer %6.3f ms, %4d pieces: at most %.2f points off\n", static_cast<double>(frame) / 1e6,
				             static_cast<double>(grid) / 1e6, static_cast<int>(pieces), here);
				// Four standard deviations. (A timer of 15.6 ms has fewer looks, and work in step with it is seen worse. The engine's is not that.)
				const double limit = grid > 1'000'000 ? 5.0 : 3.4;
				Check(here <= limit, "a share of 30% comes out as something else", here, limit);
			}
		}
	}
	const auto deviation = std::sqrt(sum / runs);
	Check(deviation <= 0.95, "one standard deviation of a share of 30%", deviation, 0.95); // sqrt(0.3 * 0.7 / 2900) = 0.85 points.
	Check(worst_once > 20.0, "this test does not see the fault it is for", worst_once, 20.0);
	std::fprintf(stderr, "GtWhereTests: %u times 30 seconds: one standard deviation %.2f points, at most %.2f off (one look for 4 to 5 ms on a 1 ms timer: %.1f)\n", runs,
	             deviation, worst, worst_once);
	// The waits themselves: 5 to 15 ms, evenly, and at most half a millisecond of spinning.
	struct Clock {
		std::array<uint32_t, 10> waits {};
		double                  spun = 0;
		uint64_t                now = 0;
		void                    Sleep(uint64_t ns) {
            Check(ns >= 5'000'000 && ns < 15'000'000, "a wait", static_cast<double>(ns), 5e6);
            waits[(ns - 5'000'000) / 1'000'000]++;
            now += ns;
		}
		[[nodiscard]] uint64_t Now() const { return now; }
		void                   SpinUntil(uint64_t at) {
            Check(at - now < 500'000, "a look", static_cast<double>(at - now), 5e5);
            spun += static_cast<double>(at - now);
            now = at;
		}
	} clock;
	GtWhere::Moments moments(3);
	uint32_t         looks = 0;
	for (uint32_t i = 0; i < 10000; i++) {
		moments.Round(clock, [&] { looks++; });
	}
	Check(looks == 10000, "looks for a wait", looks, 10000);
	const auto spin = 100.0 * clock.spun / static_cast<double>(clock.now);
	Check(spin > 2.0 && spin < 3.0, "percent of the time spent spinning", spin, 2.4);
	for (const auto n: clock.waits) {
		Check(n > 850 && n < 1150, "waits of one length", n, 1000);
	}
}

// --- A frame -------------------------------------------------------------------------------------------------------

MasterSemaphore                            g_semaphore;
CommandScheduler                           g_scheduler;
CommandBuffer                              g_buffer;
AsyncUploads                               g_uploads;
std::unique_ptr<CommandStream::Impl>       g_stream;
PipelineLibraryCache                       g_library;

// Behind a packet's handler: GtLeavePacket (graphicsRun.cpp).
void LeavePacket() {
	GtWhere::Mark(GtWhere::Registers);
	g_draw_phases.StopPlacing();
}

std::array<uint64_t, GtWhere::Counters> g_counted {}; // What the second line has to count, by hand.

Parts::Stage OneStage(Parts::ShaderType type, uint32_t buffers, uint32_t from_small_cache, uint32_t images, bool kept) {
	g_counted[GtWhere::BufferBinds] += buffers;
	g_counted[GtWhere::BufferHits] += from_small_cache;
	g_counted[GtWhere::TextureBinds] += images;
	g_counted[GtWhere::TextureHits] += kept ? images : 0u;
	return {type, buffers, images, kept, from_small_cache};
}

// --- Where the small tables do not serve: each time a known sequence, and what has to be counted, by hand.
using Counted = std::array<uint64_t, GtWhere::Counters>;
struct Missing {
	std::function<void(GtWhere::Counter, uint64_t)> want = [](GtWhere::Counter, uint64_t) {};
	Misses::BufferTable    table;
	Misses::RenderExecutor executor;
	uint64_t               fresh = 0; // Numbers for addresses that were never used.
	static constexpr uint64_t Alone = 0x100000, Trio = 0x20000000, Large = 0x40000000;
	bool                      m_started = false;
	std::array<uint64_t, 3>   trio {}; // Three addresses for the same two places.

	Missing() {
		for (uint64_t at = Trio, n = 0; n < trio.size(); at += 0x100) {
			if (table.SetOf(at, 256) == table.SetOf(Trio, 256)) {
				trio[n++] = at;
			}
		}
	}
	// In FindBuffers.
	void Find() {
		using namespace GtWhere;
		const bool first = !std::exchange(m_started, true);
		table.map_generation++;
		want(MapsSeen, 1);
		if (first) { // One Buffer around all that is not `Alone`.
			table.Find(Large, 0x20000000);
			table.Find(Trio, 0x20000000);
			want(MissNew, 2);
			want(MadeInside, 2);
			want(NewKiB, 2u * 0x20000000u / 1024u);
		}
		table.Find(0x5000, 64); // Not mapped.
		want(MissVoid, 1);
		table.Find(Alone, 0x4000);
		want(first ? MissNew : MissMap, 1);
		if (first) {
			want(MadeInside, 1);
			want(NewKiB, 16);
		}
		table.Find(Alone, 0x4000); // (The table has it.)
		table.Find(0, 64);         // (An empty slot.)
		table.Find(Alone, 0);
		table.cache.DeleteBuffer(table.cache.m_buffers.at(Alone)); // The clean-up.
		want(Gone, 1);
		table.Find(Alone, 0x4000);
		want(MissDead, 1);
		want(MadeInside, 1);
		want(NewKiB, 16);
		uint64_t at = 0;
		do {
			at = Large + ++fresh * 0x100;
		} while (table.SetOf(at, 256) == table.SetOf(Trio, 256) || table.SetOf(at, 256) == table.SetOf(Alone, 0x4000));
		table.Find(at, 256);
		want(MissNew, 1);
		for (const auto address: trio) {
			table.Find(address, 256);
		}
		want(first ? MissNew : MissMap, first ? 3 : 1); // (The first is in the table, for the map before.)
		want(MissBoth, first ? 0 : 2);                  // (The other two were pushed out, too.)
		table.Find(trio[2], 256); // (There.)
		table.Find(trio[0], 256); // The third took its place.
		want(MissBack, 1);
	}
	void Bind() {
		Misses::Bind(false, true);
		Misses::Bind(false, true);
		Misses::Bind(true, false);
		Misses::Bind(true, true);
		Misses::Bind(false, false);
		want(GtWhere::SlowBinds, 2);
	}
	void Vertices() {
		Misses::BindVertex();
		want(GtWhere::VertexMisses, 2);
	}
	// Outside the caches' buffers: an event asks for a Buffer, over the two that `Alone` has around it.
	void Elsewhere() {
		using namespace GtWhere;
		const uint64_t at = 0x2000000;
		(void)table.cache.CreateBuffer(at, 0x4000);
		(void)table.cache.CreateBuffer(at + 0x8000, 0x4000);
		(void)table.cache.CreateBuffer(at, 0xc000); // Takes both in: 16 KiB of it are new.
		table.cache.DeleteBuffer(table.cache.m_buffers.at(at));
		want(MadeOutside, 3);
		want(Gone, 3);
		want(NewKiB, 48);
	}
	Misses::Commands Regs(uint64_t address) {
		Misses::Commands commands;
		commands.registers.targets[0].base.addr = address;
		commands.registers.hash                 = address;
		return commands;
	}
	bool Draw(const Misses::Commands& registers, uint32_t slots, uint32_t slice = 0) {
		Misses::g_writes++; // (They are written in front of each draw, equal or not.)
		return executor.Draw(registers, slots, slice);
	}
	// In PrepareDrawRenderState. Each reason of the chain, and each answer of the slot's last 8.
	void Targets() {
		using namespace GtWhere;
		auto&      textures = executor.m_context.textures;
		const auto n        = ++fresh * 0x1000;
		const auto p = Regs(n), q = Regs(n + 0x400), r = Regs(n + 0x800);
		const auto draw = [&](const Misses::Commands& registers, uint32_t slots, bool taken) {
			Check(Draw(registers, slots) == taken, "this test expects another way for a draw's targets");
		};
		draw(p, 1, false); // None before. Not seen before.
		draw(p, 1, true);
		draw(q, 1, false); // Registers.
		draw(p, 1, false); // Registers; one of the last 8.
		draw(p, 3, false); // Another slot, without a target. Slot 0's own memory serves.
		textures.PictureComes(n + 0xc00);
		draw(p, 3, false); // Pictures; its own memory serves.
		textures.PictureComes(n);
		draw(p, 3, false); // Pictures; one of the last 8, but not the same picture any more.
		textures.state.tick++;
		draw(p, 3, false);
		textures.state.tick++;
		draw(p, 3, false);
		textures.state.gc_tick++;
		draw(p, 3, false);
		textures.clear_waits = true;
		draw(p, 3, false);
		textures.clear_waits = false;
		Misses::g_chain_on   = false;
		draw(p, 3, false);
		Misses::g_chain_on = true;
		draw(p, 3, false); // None before.
		textures.repeats = false;
		draw(r, 1, false); // Registers; nothing that can be kept.
		textures.repeats = true;
		want(RefusedNone, 2);
		want(RefusedRegisters, 3);
		want(RefusedSlots, 1);
		want(RefusedImages, 2);
		want(RefusedTick, 2);
		want(RefusedFrame, 1);
		want(RefusedClear, 1);
		want(RefusedOff, 1);
		want(TargetMisses, 5);
		want(TargetsRecent, 1);
		want(TargetsStale, 1);
	}
};
std::unique_ptr<Missing> g_missing = std::make_unique<Missing>();
// The engine's work behind a miss, in the planted frame: how long.
const std::function<void(Kind)> g_miss_work = [](Kind kind) { Spend(kind, kind == GtWhere::BufferRange ? 12'000 : kind == GtWhere::BufferMiss ? 25'000 : 90'000); };

// What is counted by `run` on this thread, in the place `at`.
Counted CountedBy(Kind at, const std::function<void()>& run) {
	GtWhere::Set(at);
	Counted before {};
	for (size_t i = 0; i < before.size(); i++) {
		before[i] = GtWhere::g_counts.n[i];
	}
	g_draw_phases.Begin();
	GtWhere::Set(at);
	run();
	Check(GtWhere::Look() == at, "a place is not given back", GtWhere::Look(), at);
	LeavePacket();
	for (size_t i = 0; i < before.size(); i++) {
		before[i] = GtWhere::g_counts.n[i] - before[i];
	}
	return before;
}
void Same(const Counted& got, std::map<GtWhere::Counter, uint64_t> want, const std::string& text) {
	for (uint32_t i = 0; i < got.size(); i++) {
		const auto counter = static_cast<GtWhere::Counter>(i);
		Check(got[i] == want[counter], text + ": counter " + std::to_string(i), static_cast<double>(got[i]), static_cast<double>(want[counter]));
	}
}

// The reasons for a look-up of a shader's buffer that the table does not serve, and what is made and dropped.
void TestBuffers() {
	using namespace GtWhere;
	std::vector<Kind>               way;
	const std::function<void(Kind)> work = [&](Kind kind) {
		Check(Look() == kind, "a wrong place behind a miss", Look(), kind);
		way.push_back(kind);
	};
	Misses::t_work = &work;
	g_lost         = {};
	const auto  test  = std::make_unique<Missing>();
	auto&       table = test->table;
	const auto  find  = [&](uint64_t address, uint64_t size) { return CountedBy(Buffers, [&] { table.Find(address, size); }); };
	const uint64_t at = 0x7700000000;
	table.map_generation = 5;
	Same(find(at, 0x100), {{MissNew, 1}, {MapsSeen, 1}, {MadeInside, 1}, {NewKiB, 16}}, "a new buffer");
	Check(way == std::vector<Kind>({BufferRange, BufferRange, BufferMiss, BufferMake, BufferMake, BufferMiss}), "the way of a new buffer");
	way.clear();
	Same(find(at, 0x100), {}, "a look-up that hits");
	Same(find(0, 0x100), {}, "an empty slot");
	Check(way.empty(), "work behind a hit");
	Same(find(at, 0x200), {{MissNew, 1}}, "another size is another buffer");
	Same(find(0x5000, 0x100), {{MissVoid, 1}}, "no memory there");
	Same(find(0x5000, 0x100), {{MissVoid, 1}}, "no memory there, again");
	table.map_generation = 6;
	Same(find(at, 0x100), {{MissMap, 1}, {MapsSeen, 1}}, "the map has changed");
	Same(find(at, 0x200), {{MissMap, 1}}, "the map has changed, the second one");
	Same(find(at, 0x100), {}, "it is there again");
	Same(CountedBy(Events, [&] { table.cache.DeleteBuffer(table.cache.m_buffers.at(at)); }), {{Gone, 1}}, "the clean-up drops one");
	Same(find(at, 0x100), {{MissDead, 1}, {MadeInside, 1}, {NewKiB, 16}}, "its Buffer is gone");
	Same(find(at, 0x200), {{MissDead, 1}}, "the other one's, too");
	// Three buffers for two places.
	const auto [a, b, c] = test->trio;
	Same(find(a, 256), {{MissNew, 1}, {MadeInside, 1}, {NewKiB, 16}}, "the first of three");
	(void)find(b, 256);
	(void)find(c, 256); // Takes a's place.
	auto got = find(a, 256);
	Check(got[MissBack] == 1 && got[MissNew] == 0, "pushed out, and it comes back");
	got = find(b, 256);
	Check(got[MissBack] == 1 && got[MissNew] == 0, "pushed out by the one that came back");
	table.map_generation = 7;
	got = find(c, 256); // Pushed out in the state before: a larger table would not have served it either.
	Check(got[MissBoth] == 1 && got[MissMap] == 0 && got[MissBack] == 0, "pushed out, and then the map changed", static_cast<double>(got[MissBoth]), 1);
	got = find(a, 256); // Its entry stayed in the table.
	Check(got[MissMap] == 1 && got[MissBoth] == 0, "still there, and the map changed", static_cast<double>(got[MissMap]), 1);
	// A Buffer that takes two older ones in, asked for by a shader and by something else.
	for (const bool shader: {true, false}) {
		const uint64_t base = shader ? 0x7800000000 : 0x7900000000;
		Misses::t_work = nullptr;
		(void)CountedBy(Events, [&] {
			(void)table.cache.CreateBuffer(base, 0x4000);
			(void)table.cache.CreateBuffer(base + 0xc000, 0x8000);
		});
		Misses::t_work = &work;
		if (shader) {
			Same(find(base, 0x10000), {{MissNew, 1}, {MadeInside, 1}, {NewKiB, 32}}, "a Buffer over two others");
		} else {
			const std::function<void(Kind)> anywhere = [](Kind) { Check(Look() == Events, "work for an event is taken for a shader's", Look(), Events); };
			Misses::t_work = &anywhere;
			Same(CountedBy(Events, [&] { (void)table.cache.CreateBuffer(base, 0x10000); }), {{MadeOutside, 1}, {Gone, 2}, {NewKiB, 32}}, "the same for an event");
			Misses::t_work = &work;
		}
	}
	{ // Asked for by something that is no buffer's: the search does the same, but stays that one's time and is not counted.
		const std::function<void(Kind)> anywhere = [](Kind) { Check(Look() == Textures, "a search for a texture is taken for a shader's", Look(), Textures); };
		Misses::t_work = &anywhere;
		Same(CountedBy(Textures, [&] { table.Find(0x7a00000000, 256); }), {{MadeOutside, 1}, {NewKiB, 16}}, "a search outside the buffers' share");
		Misses::t_work = &work;
	}
	Same(CountedBy(Buffers, [] { Misses::Bind(false, true); }), {{SlowBinds, 1}}, "a slow bind");
	Same(CountedBy(Buffers, [] { Misses::Bind(true, false); Misses::Bind(true, true); Misses::Bind(false, false); }), {}, "binds that are not slow");
	Same(CountedBy(Buffers, [] { Misses::BindVertex(); }), {{VertexMisses, 2}}, "a vertex and an index range");
	Misses::t_work = nullptr;
	Same(CountedBy(Textures, [] { Misses::Bind(false, true); Misses::BindVertex(); }), {}, "outside the buffers' share nothing is timed, so nothing is counted");
	// The parts inside each other: only in buffers, and each gives back what was there.
	for (uint32_t kind = 0; kind < Kinds; kind++) {
		const auto here = static_cast<Kind>(kind);
		const bool acts = kind >= Buffers && kind < Addresses;
		Set(here);
		{
			const BufferPart part(BufferMiss);
			Check(part.On() == acts && Look() == (acts ? BufferMiss : here), "a part of buffers", Look(), kind);
			{
				const BufferPart inner(BufferMake);
				const BufferPart copy(Buffers);
				Check(Look() == (acts ? Buffers : here), "a copy inside", Look(), kind);
			}
			Check(Look() == (acts ? BufferMiss : here), "a part inside is not given back", Look(), kind);
			Check(part.To(BufferSlow) == acts && Look() == (acts ? BufferSlow : here), "the next piece", Look(), kind);
			const BufferPart nothing(Kinds);
			Check(!nothing.On() && Look() == (acts ? BufferSlow : here), "nothing", Look(), kind);
		}
		Check(Look() == here, "a part of buffers is not given back", Look(), kind);
	}
}

// Measuring only looks: the table and the targets do the same with it as without, in a long sequence of all that can happen to them.
void TestLooksOnly() {
	struct Way {
		Misses::BufferTable    table;
		Misses::RenderExecutor executor;
	};
	const auto on = std::make_unique<Way>(), off = std::make_unique<Way>();
	uint64_t   state = 99;
	const auto random = [&state](uint64_t below) { return ((state = state * 6364136223846793005ull + 1442695040888963407ull) >> 33u) % below; };
	std::vector<uint64_t> crowd; // Addresses for a few sets only: they push each other out.
	for (uint64_t at = 0x40000000; crowd.size() < 60; at += 0x100) {
		if (on->table.SetOf(at, 256) < 16) {
			crowd.push_back(at);
		}
	}
	uint32_t taken = 0, pushed = 0;
	for (uint32_t i = 0; i < 40'000; i++) {
		const auto address = crowd[random(crowd.size())];
		const auto drop = random(400) == 0, map = random(300) == 0, picture = random(30) == 0, tick = random(20) == 0;
		const auto target = random(12) * 0x1000 + 0x1000;
		std::array<bool, 2> chain {};
		for (const bool measuring: {true, false}) {
			auto& way = measuring ? *on : *off;
			GtWhere::t_on = measuring;
			const auto run = [&] {
				way.table.map_generation += map ? 1u : 0u;
				if (drop && !way.table.cache.m_buffers.empty()) {
					way.table.cache.DeleteBuffer(way.table.cache.m_buffers.begin()->second);
				}
				way.table.Find(address, 256);
				auto& textures = way.executor.m_context.textures;
				textures.state.tick += tick ? 1u : 0u;
				if (picture) {
					textures.PictureComes(target);
				}
				Misses::Commands registers;
				registers.registers.targets[0].base.addr = target;
				registers.registers.hash                 = target;
				Misses::g_writes++;
				chain[measuring ? 0 : 1] = way.executor.Draw(registers, 1);
			};
			const auto counted = CountedBy(GtWhere::Buffers, run);
			Check(measuring || counted == Counted {}, "counted without the switch");
			pushed += static_cast<uint32_t>(counted[GtWhere::MissBack]);
		}
		GtWhere::t_on = true;
		taken += chain[0] ? 1u : 0u;
		Check(chain[0] == chain[1], "measuring changes whether a draw keeps the targets of the one before");
		Check(on->executor.m_context.textures.found == off->executor.m_context.textures.found, "measuring changes how often targets are looked up");
		Check(on->table.cache.set == off->table.cache.set && on->table.cache.m_slot_buffers.next == off->table.cache.m_slot_buffers.next, "measuring changes which Buffers are made");
		const auto set = on->table.SetOf(address, 256);
		Check(on->table.m_cross_v2_lru[set] == off->table.m_cross_v2_lru[set], "measuring changes whose turn it is to make room");
		for (const auto place: {set * 2u, set * 2u + 1u}) {
			const auto &a = on->table.m_cross_buffer_cache_v2[place], &b = off->table.m_cross_buffer_cache_v2[place];
			Check(a.address == b.address && a.requested_size == b.requested_size && a.clamped_size == b.clamped_size && a.id == b.id && a.map_generation == b.map_generation && a.buffer_set == b.buffer_set,
			      "measuring changes the table of buffers");
		}
	}
	Check(taken > 1000 && pushed > 1000, "this sequence is too tame", taken, pushed);
}

// Why a draw's targets are looked up again, on made-up sequences of targets.
void TestTargets() {
	using namespace GtWhere;
	auto       test = std::make_unique<Missing>();
	auto&      textures = test->executor.m_context.textures;
	uint64_t   next = 0x9000000000;
	const auto draw = [&](const Misses::Commands& registers, uint32_t slots = 1, uint32_t slice = 0) {
		return CountedBy(Targets, [&] { (void)test->Draw(registers, slots, slice); });
	};
	const auto targets = [&](size_t n) {
		std::vector<Misses::Commands> all;
		for (size_t i = 0; i < n; i++) {
			all.push_back(test->Regs(next += 0x1000));
		}
		return all;
	};
	const auto two = targets(2);
	Same(draw(two[0]), {{RefusedNone, 1}, {TargetMisses, 1}}, "the first draw");
	Same(draw(two[0]), {}, "the same targets again");
	Same(draw(two[1]), {{RefusedRegisters, 1}, {TargetMisses, 1}}, "the second target");
	for (uint32_t i = 0; i < 10; i++) {
		Same(draw(two[i % 2u]), {{RefusedRegisters, 1}, {TargetMisses, 1}, {TargetsRecent, 1}}, "two targets in turn");
	}
	for (const size_t n: {8u, 9u}) { // A memory of 8 serves 8 in turn, and never 9.
		const auto many = targets(n);
		Counted    sum {};
		for (size_t i = 0; i < n * 5u; i++) {
			const auto one = draw(many[i % n]);
			for (size_t k = 0; k < sum.size(); k++) {
				sum[k] += one[k];
			}
		}
		Same(sum, {{RefusedRegisters, n * 5u}, {TargetMisses, n * 5u}, {TargetsRecent, n == 8u ? n * 4u : 0u}}, std::to_string(n) + " targets in turn");
	}
	const auto a = targets(1)[0], b = targets(1)[0];
	(void)draw(a);
	textures.PictureComes(0x123000); // Somewhere else.
	Same(draw(a), {{RefusedImages, 1}}, "a picture came somewhere else: the slot's own memory serves");
	(void)draw(b);
	textures.PictureComes(a.registers.targets[0].base.addr);
	Same(draw(a), {{RefusedRegisters, 1}, {TargetMisses, 1}, {TargetsStale, 1}}, "a picture came there: no memory helps");
	Same(draw(b), {{RefusedRegisters, 1}, {TargetMisses, 1}, {TargetsRecent, 1}}, "the other one still holds");
	Same(draw(b, 1, 1), {{RefusedSlots, 1}, {TargetMisses, 1}}, "another slice is another target");
	auto masked = b;
	masked.registers.mask = 1;
	masked.registers.hash++;
	Same(draw(masked, 1, 1), {{RefusedRegisters, 1}, {TargetMisses, 1}}, "another mask is another target");
	auto other = b;
	other.registers.targets[0].info = 1;
	other.registers.hash += 2;
	Same(draw(other, 1, 1), {{RefusedRegisters, 1}, {TargetMisses, 1}}, "another format is another target");
	Same(draw(b, 1, 1), {{RefusedRegisters, 1}, {TargetMisses, 1}, {TargetsRecent, 1}}, "the slice before");
	{ // Found by way of another picture: such a target is kept only where KYTY_OVERLAP_TARGETS is on.
		const auto over = targets(2);
		textures.overlap = true;
		(void)draw(over[0]);
		(void)draw(over[1]);
		Same(draw(over[0]), {{RefusedRegisters, 1}, {TargetMisses, 1}, {TargetsRecent, 1}}, "a target over another picture");
		Misses::g_yes = false;
		Same(draw(over[1]), {{RefusedRegisters, 1}, {TargetMisses, 1}, {TargetsStale, 1}}, "the same without KYTY_OVERLAP_TARGETS");
		Misses::g_yes    = true;
		textures.overlap = false;
	}
	{ // Two slots have a memory each, and the flags of a packet that only clears are part of what a target is.
		const auto here = targets(1)[0];
		auto       both = here;
		both.registers.targets[1] = here.registers.targets[0];
		(void)draw(here);
		Same(CountedBy(Targets, [&] {
			     Misses::RenderColorInfo info;
			     test->executor.ResolveRenderColorTarget(both, info, 0, 1, false, false);
		     }), {{TargetMisses, 1}}, "the other slot does not know it");
		Same(CountedBy(Start, [&] {
			     Misses::RenderColorInfo info;
			     test->executor.ResolveRenderColorTarget(here, info, 0, 0, true, false);
		     }), {{TargetMisses, 1}}, "a packet that only clears");
		Same(draw(here), {}, "the chain does not notice");
	}
	{ // Each reason alone, one behind the other: what changed is what is named.
		const auto here = targets(1)[0];
		(void)draw(here);
		Same(draw(here), {}, "nothing changed");
		textures.state.tick++;
		Same(draw(here), {{RefusedTick, 1}}, "the commands before were sent");
		textures.state.gc_tick++;
		Same(draw(here), {{RefusedFrame, 1}}, "a new frame");
		textures.state.tick++;
		textures.state.gc_tick++;
		Same(draw(here), {{RefusedTick, 1}}, "both: the submission is asked for first");
		textures.clear_waits = true;
		Same(draw(here), {{RefusedClear, 1}}, "a clear waits");
		textures.clear_waits = false;
		Misses::g_chain_on   = false;
		Same(draw(here), {{RefusedOff, 1}}, "switched off");
		Misses::g_chain_on = true;
		Same(draw(here), {{RefusedNone, 1}}, "none before");
	}
	// The planted frame's sequence, alone.
	Counted want {};
	test->executor = {};
	test->want     = [&](GtWhere::Counter counter, uint64_t n) { want[counter] += n; };
	const auto got = CountedBy(Targets, [&] { test->Targets(); });
	Check(got == want, "the planted sequence of targets");
}

void OneDraw(uint32_t i) {
	using Parts::ShaderType;
	Spend(GtWhere::Registers, 20'000);
	g_draw_phases.Begin(i % 7u == 0);
	Spend(GtWhere::Start, 11'000);
	if (i % 9u == 0) { // At the render lock, which the present thread has.
		const GtWhere::RenderLockTaken taken;
		Spend(g_on ? GtWhere::Lock : GtWhere::Start, 70'000);
	}
	Spend(GtWhere::Start, 5'000);
	{ // What is outside the caches stays that, also where it asks them for a view that is not there yet or for the pass by address.
		const GtWhere::Part view(GtWhere::Views);
		Spend(GtWhere::Start, 1'000);
	}
	if (i % 11u == 0) { // (Something else than a draw: it leaves without End.)
		LeavePacket();
		g_draw_phases.Mark(DrawPhaseTimer::VertexProgram); // (A look-ahead behind it asks for programs.)
		Spend(GtWhere::Registers, 1'000);
		return;
	}
	GtWhere::Mark(GtWhere::Tests);
	Spend(GtWhere::Tests, 9'000);
	if (i % 13u == 0) { // KYTY_DRAW_TEMPLATE: ExecuteDrawTemplateHit.
		g_draw_phases.Mark(DrawPhaseTimer::Setup);
		Spend(GtWhere::LookUp, 13'000);
		g_draw_phases.Mark(DrawPhaseTimer::VertexProgram);
		Spend(GtWhere::Targets, 5'000);
		Parts::TemplateFound();
		Spend(GtWhere::Buffers, 5'000);
		g_draw_phases.Mark(DrawPhaseTimer::GraphicsBindings);
		Spend(GtWhere::Targets, 5'000);
		g_draw_phases.MarkThrough(DrawPhaseTimer::RenderTargets, DrawPhaseTimer::Records);
		Spend(GtWhere::Record, 10'000);
		g_draw_phases.Mark(DrawPhaseTimer::Commit);
		Spend(GtWhere::Commands, 10'000);
	} else if (i % 17u == 9) { // KYTY_DRAW_MEMO: the stages' bindings are the remembered ones.
		g_draw_phases.Mark(DrawPhaseTimer::Setup);
		Spend(GtWhere::LookUp, 13'000);
		g_draw_phases.Mark(DrawPhaseTimer::VertexProgram);
		Spend(GtWhere::Targets, 5'000);
		g_draw_phases.Mark(DrawPhaseTimer::Targets);
		Spend(GtWhere::Textures, 5'000); // ReuseMemoImages
		Parts::MemoImagesDone();
		Spend(GtWhere::Buffers, 5'000); // ApplyMemoStage, then the vertex and index buffers.
		g_draw_phases.Mark(DrawPhaseTimer::GraphicsBindings);
		Spend(GtWhere::Targets, 5'000);
		g_draw_phases.Mark(DrawPhaseTimer::RenderTargets);
		Spend(GtWhere::Pipelines, 5'000);
		g_draw_phases.Mark(DrawPhaseTimer::Records);
		Spend(GtWhere::Record, 10'000);
		g_draw_phases.Mark(DrawPhaseTimer::Commit);
		Spend(GtWhere::Commands, 10'000);
	} else {
		Parts::DrawCase draw {.stages = {OneStage(ShaderType::Vertex, 4, 3, i % 4u == 0 ? 1u : 0u, false)}, .vertex = {i % 3u}, .state = {i % 5u, {i % 2u == 0}}};
		if (i % 8u != 0) { // (Else: depth only.)
			draw.stages.push_back(OneStage(ShaderType::Pixel, 3, 1, 5, i % 3u != 0));
		}
		draw.index.buffer   = i % 2u != 0 ? &draw : nullptr;
		draw.targets_kept   = i % 3u == 1;
		draw.pipeline_found = i % 6u != 0;
		draw.card_arguments = i % 10u == 5;
		draw.new_view       = i % 4u == 2;
		draw.new_epoch      = i % 5u == 3;
		if (i % 20u == 4) {
			draw.targets  = [] { g_missing->Targets(); };
			draw.find     = [] { g_missing->Find(); };
			draw.bind     = [] { g_missing->Bind(); };
			draw.vertices = [] { g_missing->Vertices(); };
		}
		g_counted[GtWhere::VertexBinds] += draw.vertex.count + i % 2u;
		g_counted[GtWhere::TargetBinds] += draw.state.color_count + (draw.state.depth_info.image_id ? 1u : 0u);
		g_counted[GtWhere::TargetHits] += draw.targets_kept ? draw.state.color_count + (draw.state.depth_info.image_id ? 1u : 0u) : 0u;
		g_counted[GtWhere::PipelineLooks]++;
		g_counted[GtWhere::PipelineHits] += draw.pipeline_found ? 1u : 0u;
		uint32_t works = 0;
		Parts::Draw(draw, [&](Kind kind) {
			Spend(kind, kind == GtWhere::Addresses ? 40'000 : 4'000); // (Rare, and long.)
			if (i == 17 && ++works == 12) { // A wait in the middle of the caches' work is a wait, and then it goes on where it was.
				Wait(GtWhere::Uploads, 90'000, [] { g_uploads.pending = 0; });
				g_uploads.pending = 1;
				g_uploads.Join();
				Spend(kind, 4'000);
			}
		});
	}
	g_draw_phases.End(1);
	g_draw_phases.Mark(DrawPhaseTimer::Setup); // (Behind End a mark is nobody's: a look-ahead asks for programs, too.)
	Spend(GtWhere::Commands, 1'000);
	LeavePacket();
}

PipelineCache g_pipelines;

void OneStep(uint32_t i) { // RenderExecutor::DispatchDirect, DispatchIndirect
	GtWhere::Mark(GtWhere::Start);
	Spend(GtWhere::Start, 6'000);
	if (i == 5) { // It cleared a picture and is not run.
		GtWhere::Mark(GtWhere::LookUp);
		Spend(GtWhere::LookUp, 12'000);
		g_draw_phases.BeginStep();
		Spend(GtWhere::Caches, 20'000);
		LeavePacket();
		g_draw_phases.Mark(DrawPhaseTimer::VertexProgram);
		Spend(GtWhere::Registers, 1'000);
		return;
	}
	auto stage = OneStage(Parts::ShaderType::Compute, 5, 2, i % 3u, i % 2u == 0);
	Parts::Step(
	    stage, i % 2u == 0, i % 4u == 1, [](Kind kind) { Spend(kind, 7'000); },
	    [i] {
		    Check(g_pipelines.FastComputePipeline(i == 4 ? 519u : 7u) == (i == 4 ? nullptr : g_pipelines.m_compute_pipelines.at(7).get()), "a compute step's pipeline");
		    if (i == 3) {
			    const GtWhere::Part place(GtWhere::Pipelines); // The rest of GetComputePipeline.
			    Check(static_cast<bool>(ComputePipeline({})), "a pipeline");
			    Spend(GtWhere::Pipelines, 5'000);
			    g_library.m_libraries["a"] = {};
			    Check(static_cast<bool>(g_library.Find("a").pipeline), "a part of a pipeline");
			    Spend(GtWhere::Pipelines, 5'000);
		    }
	    });
	g_draw_phases.Mark(DrawPhaseTimer::StageBindings); // (Behind EndStep a mark is nobody's.)
	Spend(GtWhere::Commands, 2'000);
	LeavePacket();
}

void OneFrame() {
	{ // GuestGpu::ThreadRun
		const DrainStats::WaitTimer idle(DrainStats::Kind::GpuThreadIdle);
		Spend(GtWhere::Idle, 600'000);
	}
	Spend(GtWhere::Events, 100'000);
	{
		const GtWhere::Scope process(GtWhere::Registers);
		for (uint32_t i = 0; i < 60; i++) {
			OneDraw(i);
		}
		for (uint32_t i = 0; i < 12; i++) {
			OneStep(i);
		}
		{ // DrawForker::MaybeFork, JoinWindow
			const GtWhere::Scope fork(GtWhere::Fork);
			Spend(GtWhere::Fork, 400'000);
			const GtWhere::Scope join(GtWhere::Workers);
			Spend(GtWhere::Workers, 500'000);
		}
		GtWhere::Mark(GtWhere::Events);
		{ // A Buffer for an event, and one that the clean-up drops.
			Misses::t_work = nullptr;
			g_missing->Elsewhere();
			Misses::t_work = &g_miss_work;
			Spend(GtWhere::Events, 10'000);
		}
		// The waits that no timer stands around.
		g_uploads.pending = 3;
		Wait(GtWhere::Uploads, 1'100'000, [] { g_uploads.pending = 0; });
		g_uploads.Join();
		Spend(GtWhere::Events, 50'000);
		Wait(GtWhere::Uploads, 700'000, [] { g_uploads.completed += 5; });
		g_uploads.Join(g_uploads.completed + 5u);
		Spend(GtWhere::Events, 50'000);
		g_uploads.Join(g_uploads.completed); // (Nothing to wait for.)
		auto& stream = *g_stream;
		stream.write = stream.read.load() + 100u;
		Wait(GtWhere::Stream, 500'000, [] { g_stream->read = g_stream->write.load(); });
		stream.Drain();
		Spend(GtWhere::Events, 50'000);
		stream.Drain();
		stream.pending_write = stream.read + CommandStream::Impl::RingBytes;
		Wait(GtWhere::Stream, 400'000, [] { g_stream->read = g_stream->pending_write; });
		stream.WaitForSpace(64);
		stream.WaitForSpace(64);
		Spend(GtWhere::Events, 50'000);
		g_semaphore.Wait(1);
		g_semaphore.Wait(0);
		{
			const DrainStats::WaitTimer tick(DrainStats::Kind::TickWait);
			Spend(GtWhere::Card, 300'000);
			g_semaphore.Wait(1); // (One in the other.)
			Spend(GtWhere::Card, 50'000);
		}
		Spend(GtWhere::Events, 50'000);
		g_buffer.video_out.full = 2;
		Check(PrepareVideoOutFlip(g_buffer, 0, 0, 0, 0) == 1, "a flip");
		Spend(GtWhere::Events, 50'000);
		g_pause_kind = GtWhere::Cap;
		DebugFrameLimit(g_scheduler);
		Spend(GtWhere::Events, 50'000);
		{
			const DrainStats::WaitTimer walk(DrainStats::Kind::Lookahead); // (A timer, but no wait.)
			Spend(GtWhere::LookUp, 80'000);
		}
		{ // The program cache's lock, free and then taken: PipelineCache::GetGraphicsPrograms.
			GtWhere::Mark(GtWhere::LookUp);
			struct {
				bool taken = false;
				bool held  = false;
				bool TryLock() { return !taken && (held = true); }
				void Lock() {
					Check(taken || !g_on, "a free lock was taken for a wait");
					if (taken) {
						Spend(g_on ? GtWhere::Lock : GtWhere::LookUp, 500'000);
					}
					held = true;
				}
				void Unlock() { held = false; }
			} mutex;
			for (const bool taken: {false, true}) {
				mutex.taken = taken;
				const GtWhere::LockGuard lock(mutex);
				Check(mutex.held, "a lock that is not taken");
				Spend(GtWhere::LookUp, 40'000);
			}
			Check(!mutex.held, "a lock that is not given back");
		}
		GtWhere::Mark(GtWhere::Registers);
		Spend(GtWhere::Registers, 100'000);
	}
	Spend(GtWhere::Events, 100'000);
}

// A draw worker runs the same functions on a thread of its own: it stores no place and counts nothing, though the switch is on. The GPU
// thread draws meanwhile, so it can be anywhere. (A Part does nothing outside the caches: only there a worker's would show.)
void TestWorkerBeside(Kind gpu_thread) {
	GtWhere::Set(gpu_thread);
	std::array<uint64_t, GtWhere::Counters> before {};
	for (size_t i = 0; i < before.size(); i++) {
		before[i] = GtWhere::g_counts.n[i];
	}
	std::thread([gpu_thread] {
		Parts::DrawCase draw {.stages = {{Parts::ShaderType::Pixel, 3, 5, true, 3}}, .vertex = {3}, .index = {&draw}, .state = {4, {true}}, .targets_kept = true, .pipeline_found = true,
		                      .card_arguments = true, .new_view = true, .new_epoch = true};
		Parts::Stage    step {Parts::ShaderType::Compute, 5, 2, true, 2};
		const std::function<void(Kind)> work = [gpu_thread](Kind) { Check(GtWhere::Look() == gpu_thread, "a worker says where the GPU thread is", GtWhere::Look(), gpu_thread); };
		Missing                         missing;
		Misses::t_work = &work;
		draw.targets   = [&] { missing.Targets(); };
		draw.find      = [&] { missing.Find(); };
		draw.bind      = [&] { missing.Bind(); };
		draw.vertices  = [&] { missing.Vertices(); };
		missing.Elsewhere();
		g_draw_phases.Begin(true); // (DrawAuto begins on any thread.)
		Parts::Draw(draw, work);
		g_draw_phases.End(1);
		Parts::Step(step, true, true, work, [] {});
		{ // What the functions between the marks have: a wait, and the two that ask for the thread themselves.
			const GtWhere::Scope wait(gpu_thread == GtWhere::Card ? GtWhere::Idle : GtWhere::Card);
			work(GtWhere::Card);
			const GtWhere::Part part(gpu_thread == GtWhere::Views ? GtWhere::Buffers : GtWhere::Views);
			work(GtWhere::Views);
			GtWhere::Mark(gpu_thread == GtWhere::Caches ? GtWhere::Record : GtWhere::Caches);
			work(GtWhere::Caches);
			const GtWhere::BufferPart buffers(gpu_thread == GtWhere::BufferSlow ? GtWhere::BufferMiss : GtWhere::BufferSlow);
			work(GtWhere::BufferSlow);
		}
		work(GtWhere::Record);
	}).join();
	for (size_t i = 0; i < before.size(); i++) {
		Check(GtWhere::g_counts.n[i] == before[i], "a worker counts");
	}
	Check(GtWhere::Look() == gpu_thread, "a worker's place is left behind");
}
void TestWorker() {
	for (uint32_t kind = 0; kind < GtWhere::Kinds; kind++) {
		TestWorkerBeside(static_cast<Kind>(kind));
	}
}

double TruePercent(uint32_t from, uint32_t to) {
	uint64_t part = 0, all = 0;
	for (uint32_t kind = 0; kind < GtWhere::Kinds; kind++) {
		all += g_truth[kind];
		part += kind >= from && kind < to ? g_truth[kind] : 0u;
	}
	return 100.0 * static_cast<double>(part) / static_cast<double>(all);
}

// name=number, of a line.
std::map<std::string, double> Fields(const std::string& line) {
	std::map<std::string, double> fields;
	for (size_t at = line.find('='); at != std::string::npos; at = line.find('=', at + 1u)) {
		const auto name = line.find_last_of(" ", at) + 1u;
		Check(fields.emplace(line.substr(name, at - name), std::atof(line.c_str() + at + 1u)).second, "two fields of one name: " + line);
	}
	return fields;
}

// What a reader may add up: the first line's kinds are 100, the second line's parts are its cache=, and that is the first line's.
void CheckSums(const GtWhere::Interval& interval) {
	const auto first = Fields(interval.Line()), second = Fields(interval.CacheLine());
	const auto rounded = [](double value) { return value < 9.95 ? 0.05 : 0.5; };
	double     all = 0, off = 0.001;
	for (const auto* name: {"regs", "tests", "find", "start", "cache", "record", "events", "fork", "idle", "card", "upload", "join", "cap", "other"}) {
		all += first.at(name);
		off += rounded(first.at(name));
	}
	Check(std::abs(all - 100.0) <= off, "the first line's kinds are not 100: " + interval.Line(), all, 100);
	double parts = 0;
	for (const auto* name: {"targets", "textures", "views", "buffers", "bda", "pipeline", "rest"}) {
		parts += second.at(name);
	}
	Check(std::abs(parts - second.at("cache")) <= 8 * 0.05 + 0.001, "the parts are not cache=: " + interval.CacheLine(), parts, second.at("cache"));
	Check(std::abs(first.at("cache") - second.at("cache")) <= rounded(first.at("cache")) + 0.051, "the two lines' cache= differ: " + interval.Line() + interval.CacheLine(),
	      first.at("cache"), second.at("cache"));
	// The third: all= is buffers=, and its six parts with what none of them has (plain Buffers) are that. The fourth: bind= and cmds= are record=.
	const auto third = Fields(interval.BufferLine()), fourth = Fields(interval.DrawLine());
	Check(third.at("all") == second.at("buffers"), "all= is not buffers=: " + interval.CacheLine() + interval.BufferLine(), third.at("all"), second.at("buffers"));
	parts = interval.Percent(interval.looks[GtWhere::Buffers], interval.Sum(0, GtWhere::Kinds));
	for (const auto* name: {"range", "miss", "make", "slow", "written", "vi"}) {
		parts += third.at(name);
	}
	Check(std::abs(parts - third.at("all")) <= 7 * 0.05 + 0.001, "the parts and the rest are not all=: " + interval.BufferLine(), parts, third.at("all"));
	Check(std::abs(fourth.at("bind") + fourth.at("cmds") - fourth.at("record")) <= 3 * 0.05 + 0.001, "bind= and cmds= are not record=: " + interval.DrawLine());
	Check(std::abs(first.at("record") - fourth.at("record")) <= rounded(first.at("record")) + 0.051, "the two lines' record= differ: " + interval.Line() + interval.DrawLine(),
	      first.at("record"), fourth.at("record"));
}

void TestPlanted(uint64_t grid, uint64_t seed) {
	g_truth         = {};
	g_time.interval = {};
	GtWhere::Set(GtWhere::Events);
	const auto from = g_time.now;
	g_counted       = {};
	g_missing       = std::make_unique<Missing>();
	GtWhere::g_lost = {};
	g_missing->want = [](GtWhere::Counter counter, uint64_t n) { g_counted[counter] += n; };
	Misses::t_work  = &g_miss_work;
	std::array<uint64_t, GtWhere::Counters> counted {};
	for (size_t i = 0; i < counted.size(); i++) {
		counted[i] = GtWhere::g_counts.n[i];
	}
	g_time.Start(grid, seed);
	uint32_t frames = 0;
	for (; g_time.now - from < 30'000'000'000; frames++) {
		OneFrame();
	}
	g_time.Stop();
	const auto& seen  = g_time.interval;
	const auto  looks = seen.Sum(0, GtWhere::Kinds);
	Check(looks > (grid > 9'000'000 ? 1200u : 2700u) && looks < 3100, "looks in 30 seconds", static_cast<double>(looks), 2900);
	// 2 points, or three standard deviations of so many looks where that is more: 2.5 at 30%.
	const auto Points = [looks](double percent) { return std::max(2.0, 300.0 * std::sqrt(percent / 100.0 * (1.0 - percent / 100.0) / static_cast<double>(looks))); };
	double     worst  = 0;
	for (uint32_t kind = 0; kind < GtWhere::Kinds; kind++) {
		const auto want = TruePercent(kind, kind + 1u), got = seen.Percent(seen.looks[kind], looks);
		Check(want > 0.5, "a kind that this frame does not have", kind);
		Check(std::abs(got - want) <= Points(want), "the share of kind " + std::to_string(kind), got, want);
		worst = std::max(worst, std::abs(got - want));
	}
	// What a first stage could take: regs, tests and find, of what is no wait.
	const auto first = 100.0 * TruePercent(GtWhere::Registers, GtWhere::Start) / TruePercent(0, GtWhere::FirstWait);
	Check(std::abs(seen.First() - first) <= Points(first) + 0.5, "first=", seen.First(), first);
	Check(std::abs(seen.Wait() - TruePercent(GtWhere::FirstWait, GtWhere::Kinds)) <= Points(TruePercent(GtWhere::FirstWait, GtWhere::Kinds)), "wait=", seen.Wait(), TruePercent(GtWhere::FirstWait, GtWhere::Kinds));
	std::fprintf(stderr, "GtWhereTests: planted, timer of %.1f ms: at most %.2f points off in %u kinds, first=%.1f (%.1f), wait=%.1f (%.1f)\n",
	             static_cast<double>(grid) / 1e6, worst, unsigned {GtWhere::Kinds}, seen.First(), first, seen.Wait(),
	             TruePercent(GtWhere::FirstWait, GtWhere::Kinds));
	auto line     = seen;
	line.wall_ns  = g_time.now - from;
	line.cpu_ns   = static_cast<int64_t>(line.wall_ns * 93u / 100u);
	line.frames   = frames;
	line.draws    = frames * 60u;
	line.dispatches = frames * 12u;
	for (size_t i = 0; i < counted.size(); i++) {
		line.counts[i] = GtWhere::g_counts.n[i] - counted[i];
		Check(line.counts[i] == g_counted[i] && g_counted[i] != 0, "counter " + std::to_string(i), static_cast<double>(line.counts[i]), static_cast<double>(g_counted[i]));
	}
	std::fprintf(stderr, "  %s  %s  %s  %s", line.Line().c_str(), line.CacheLine().c_str(), line.BufferLine().c_str(), line.DrawLine().c_str());
	Misses::t_work = nullptr;
	CheckSums(line);
	// The parts as printed, against what really was.
	const auto parts = Fields(line.CacheLine());
	const auto shares = [&](const std::map<std::string, double>& fields, const std::vector<std::pair<const char*, Kind>>& names, Kind end) {
		for (size_t i = 0; i < names.size(); i++) {
			const auto [name, from] = names[i];
			const auto want         = TruePercent(from, i + 1u < names.size() ? names[i + 1u].second : end);
			Check(std::abs(fields.at(name) - want) <= Points(want) + 0.05, std::string("the printed share of ") + name, fields.at(name), want);
		}
	};
	shares(parts, {{"targets", GtWhere::Targets}, {"textures", GtWhere::Textures}, {"views", GtWhere::Views}, {"buffers", GtWhere::Buffers}, {"bda", GtWhere::Addresses},
	               {"pipeline", GtWhere::Pipelines}, {"rest", GtWhere::Caches}}, GtWhere::Record);
	const auto buffers = Fields(line.BufferLine()), draws = Fields(line.DrawLine());
	shares(buffers, {{"range", GtWhere::BufferRange}, {"miss", GtWhere::BufferMiss}, {"make", GtWhere::BufferMake}, {"slow", GtWhere::BufferSlow},
	                 {"written", GtWhere::BufferWritten}, {"vi", GtWhere::BufferVertex}}, GtWhere::Addresses);
	shares(buffers, {{"all", GtWhere::Buffers}}, GtWhere::Addresses);
	shares(draws, {{"bind", GtWhere::Record}, {"cmds", GtWhere::Commands}}, GtWhere::Events);
	shares(draws, {{"record", GtWhere::Record}}, GtWhere::Events);
	// Every count as printed, against what was planted.
	const auto counts = [&](const std::map<std::string, double>& fields, const std::vector<std::pair<const char*, GtWhere::Counter>>& names) {
		for (const auto& [name, counter]: names) {
			const auto want = static_cast<double>(g_counted[counter]) / frames;
			Check(std::abs(fields.at(name) - want) <= (want < 9.95 ? 0.0501 : 0.501), std::string("the printed ") + name + "=", fields.at(name), want);
		}
	};
	counts(buffers, {{"map", GtWhere::MissMap}, {"dead", GtWhere::MissDead}, {"back", GtWhere::MissBack}, {"both", GtWhere::MissBoth}, {"new", GtWhere::MissNew}, {"void", GtWhere::MissVoid},
	                 {"slows", GtWhere::SlowBinds}, {"vis", GtWhere::VertexMisses}, {"made", GtWhere::MadeInside}, {"gone", GtWhere::Gone}, {"newKiB", GtWhere::NewKiB}});
	Check(buffers.at("maps") == static_cast<double>(g_counted[GtWhere::MapsSeen]), "the printed maps=", buffers.at("maps"), static_cast<double>(g_counted[GtWhere::MapsSeen]));
	counts(draws, {{"none", GtWhere::RefusedNone}, {"regs", GtWhere::RefusedRegisters}, {"slots", GtWhere::RefusedSlots}, {"images", GtWhere::RefusedImages}, {"tick", GtWhere::RefusedTick},
	               {"gc", GtWhere::RefusedFrame}, {"clear", GtWhere::RefusedClear}, {"off", GtWhere::RefusedOff}, {"missed", GtWhere::TargetMisses}, {"last8", GtWhere::TargetsRecent},
	               {"stale", GtWhere::TargetsStale}});
	const auto cache = TruePercent(GtWhere::Targets, GtWhere::Record);
	Check(std::abs(parts.at("cache") - cache) <= Points(cache) + 0.05, "the printed cache=", parts.at("cache"), cache);
	Check(line.Line().find(" cpu=93 | regs=") != std::string::npos && line.Line().find(" draws=60 disp=12 ") != std::string::npos, "the line: " + line.Line());
	Check(line.Line().starts_with("gt-where: first="), "the line's start");
}

// --- The line ------------------------------------------------------------------------------------------------------

void TestLine() {
	using GtWhere::Interval;
	size_t longest = 0, longest_cache = 0, longest_buffers = 0, longest_draw = 0;
	for (uint32_t many = 0; many <= GtWhere::Kinds; many++) { // Sums of 100 in many ways, the largest other numbers.
		Interval i {.wall_ns = 30'000'000'000, .cpu_ns = 30'100'000'000, .draws = 99'999'000, .dispatches = 9'999'000, .frames = 1000};
		for (uint32_t kind = 0; kind < GtWhere::Kinds; kind++) {
			i.looks[(kind * 7u + many) % GtWhere::Kinds] = many == 0 ? (kind == 0 ? 99'999u : 0u) : kind < many ? 99'900u / many : 1u;
		}
		const auto line = i.Line();
		longest         = std::max(longest, line.size() - 1u);
		Check(line.size() - 1u <= 220u && line.back() == '\n', "a line of more than 220 characters: " + line, static_cast<double>(line.size()), 220);
		i.counts.fill(99'999'000);
		i.counts[GtWhere::MapsSeen] = 99'999; // (In all the 30 seconds.)
		const auto cache = i.CacheLine();
		longest_cache    = std::max(longest_cache, cache.size() - 1u);
		Check(cache.size() - 1u <= 220u && cache.back() == '\n', "a line of more than 220 characters: " + cache, static_cast<double>(cache.size()), 220);
		const auto buffers = i.BufferLine(), draws = i.DrawLine();
		longest_buffers    = std::max(longest_buffers, buffers.size() - 1u);
		longest_draw       = std::max(longest_draw, draws.size() - 1u);
		Check(buffers.size() - 1u <= 220u && buffers.back() == '\n', "a line of more than 220 characters: " + buffers, static_cast<double>(buffers.size()), 220);
		Check(draws.size() - 1u <= 220u && draws.back() == '\n', "a line of more than 220 characters: " + draws, static_cast<double>(draws.size()), 220);
		CheckSums(i);
	}
	Interval i {.wall_ns = 30'000'000'000, .draws = 0};
	Check(i.Line().find(" cpu=? ") != std::string::npos && i.Line().find("first=0.0 wait=0.0") != std::string::npos, "an empty line: " + i.Line());
	i.looks[GtWhere::Registers] = 10;
	i.looks[GtWhere::Tests]     = 20;
	i.looks[GtWhere::LookUp]    = 30;
	i.looks[GtWhere::Start]     = 40;
	i.looks[GtWhere::Caches]    = 100;
	i.looks[GtWhere::Card]      = 50;
	i.looks[GtWhere::Lock]      = 25;
	i.looks[GtWhere::Compile]   = 25;
	i.cpu_ns                    = 15'000'000'000;
	Check(i.Line() == "gt-where: first=30.0 wait=33.3 cpu=50 | regs=3.3 tests=6.7 find=10 start=13 cache=33 record=0.0 events=0.0 fork=0.0 | idle=0.0 "
	                  "card=17 upload=0.0 join=0.0 cap=0.0 other=17 | draws=0 disp=0 fps=0.0 looks=300\n",
	      "a line by hand: " + i.Line());
	Check(i.CacheLine() == "gt-cache: cache=33.3 targets=0.0 textures=0.0 views=0.0 buffers=0.0 bda=0.0 pipeline=0.0 rest=33.3 | buf=0/0 vtx=0 tex=0/0 rt=0/0 pso=0/0\n",
	      "a second line by hand: " + i.CacheLine());
	i.looks[GtWhere::Caches]    = 9;
	i.looks[GtWhere::Targets]   = 6;
	i.looks[GtWhere::Textures]  = 15;
	i.looks[GtWhere::Views]     = 3;
	i.looks[GtWhere::Buffers]   = 45;
	i.looks[GtWhere::Addresses] = 12;
	i.looks[GtWhere::Pipelines] = 10;
	i.frames                    = 2;
	i.counts                    = {18'824, 16'210, 6'240, 10'420, 9'644, 4'602, 3'300, 2'784, 2'480};
	Check(i.CacheLine() == "gt-cache: cache=33.3 targets=2.0 textures=5.0 views=1.0 buffers=15.0 bda=4.0 pipeline=3.3 rest=3.0 | buf=9412/8105 vtx=3120 tex=5210/4822 "
	                       "rt=2301/1650 pso=1392/1240\n",
	      "a second line by hand: " + i.CacheLine());
	Check(i.Line().find(" cache=33 ") != std::string::npos, "cache= is no longer the sum: " + i.Line());
	CheckSums(i);
	i.looks                          = {}; // 1,000 looks.
	i.looks[GtWhere::Registers]      = 753;
	i.looks[GtWhere::Buffers]        = 80;
	i.looks[GtWhere::BufferRange]    = 4;
	i.looks[GtWhere::BufferMiss]     = 8;
	i.looks[GtWhere::BufferMake]     = 1;
	i.looks[GtWhere::BufferSlow]     = 34;
	i.looks[GtWhere::BufferWritten]  = 20;
	i.looks[GtWhere::BufferVertex]   = 6;
	i.looks[GtWhere::Record]         = 61;
	i.looks[GtWhere::Commands]       = 33;
	i.frames                         = 10;
	i.counts                         = {0, 0, 0, 0, 0, 0, 0, 0, 0, 6'100, 20, 400, 30, 1'780, 3, 1, 7'900, 750, 4, 1, 2, 1'200,
	                                    120, 1'300, 40, 101, 80, 1, 20, 0, 1'660, 1'200, 30};
	Check(i.BufferLine() == "gt-buffers: all=15.3 range=0.4 miss=0.8 make=0.1 slow=3.4 written=2.0 vi=0.6 | map=610 dead=2.0 back=40 both=3.0 new=178 void=0.3 maps=1 slows=790 vis=75 "
	                        "made=0.4/0.1 gone=0.2 newKiB=120\n",
	      "a third line by hand: " + i.BufferLine());
	Check(i.DrawLine() == "gt-draw: record=9.4 bind=6.1 cmds=3.3 | refused none=12 regs=130 slots=4.0 images=10 tick=8.0 gc=0.1 clear=2.0 off=0.0 | color missed=166 last8=120 stale=3.0\n",
	      "a fourth line by hand: " + i.DrawLine());
	CheckSums(i);
	std::fprintf(stderr, "GtWhereTests: lines of at most %zu, %zu, %zu and %zu characters\n", longest, longest_cache, longest_buffers, longest_draw);
}

// --- What it costs ---------------------------------------------------------------------------------------------------

// The marks and counters of one draw and of one compute step, with nothing between them: as this program was started, off or on.
void Cost(const char* how) {
	using Clock = std::chrono::steady_clock;
	static volatile uint32_t sink = 0;
	Parts::DrawCase draw {.stages = {{Parts::ShaderType::Vertex, 4, 0, false, 3}, {Parts::ShaderType::Pixel, 3, 5, true, 3}},
	                      .vertex = {3}, .index = {&draw}, .state = {4, {true}}, .targets_kept = true, .pipeline_found = true};
	Parts::Stage    step {Parts::ShaderType::Compute, 5, 2, false, 2};
	const auto      nothing = [](Kind) { std::atomic_signal_fence(std::memory_order_seq_cst); };
	constexpr uint32_t Many = 100'000;
	const auto         best = [](auto&& once) {
        double least = 1e9;
        for (uint32_t run = 0; run < 15; run++) {
            const auto from = Clock::now();
            for (uint32_t i = 0; i < Many; i++) {
                once();
            }
            least = std::min(least, std::chrono::duration<double, std::nano>(Clock::now() - from).count() / Many);
        }
        return least;
	};
	const auto a_draw = best([&] {
		g_draw_phases.Begin();
		nothing(GtWhere::Start);
		GtWhere::Mark(GtWhere::Tests);
		nothing(GtWhere::Tests);
		Parts::Draw(draw, nothing);
		g_draw_phases.End(1);
		LeavePacket();
		sink = sink + 1u;
	});
	const auto a_step = best([&] {
		GtWhere::Mark(GtWhere::Start);
		Parts::Step(step, false, false, nothing, [] {});
		LeavePacket();
		sink = sink + 1u;
	});
	std::fprintf(stderr, "GtWhereTests: the marks alone, %s: %.1f ns a draw, %.1f ns a compute step\n", how, a_draw, a_step);
	Check(a_draw < 5000 && a_step < 5000, "a draw's marks take microseconds", a_draw, a_step); // (No measurement: a call that waits or allocates would show.)
}

// --- Off, and on for real ------------------------------------------------------------------------------------------

size_t Threads() {
	size_t n = 0; // (0: this system does not say.)
#ifdef __linux__
	std::error_code error;
	for (auto it = std::filesystem::directory_iterator("/proc/self/task", error); !error && it != std::filesystem::directory_iterator(); it.increment(error)) {
		n++;
	}
#endif
	return n;
}

// Waits until so many are left: Linux still lists a thread for a moment after its join.
bool ThreadsBecome(size_t n) {
	for (uint32_t i = 0; i < 10'000 && Threads() != n; i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	return Threads() == n;
}

void TestOff() {
	const auto threads = Threads();
	GtWhere::t_on      = false;
	GtWhere::g_place.kind = Untouched;
	GtWhere::Attach();
	Check(!GtWhere::On() && !GtWhere::t_on, "on without the switch");
	Check(Threads() == threads, "a thread was started", static_cast<double>(Threads()), static_cast<double>(threads));
	g_on = false;
	for (uint32_t i = 0; i < 20; i++) {
		OneFrame();
	}
	Check(GtWhere::g_place.kind == Untouched, "the byte was written");
	for (const auto& n: GtWhere::g_counts.n) {
		Check(n == 0, "something was counted", static_cast<double>(n), 0);
	}
	Check(!g_gt_stops.Logging(), "something is noted");
	Check(!FrameCensus::g_census.Busy() && !FrameCensus::Taking(), "a frame is taken");
	GtWhere::Detach();
}

// One whole frame in each time between two lines, by the engine's own Attach (frameCensus.h): not more, not less, behind the other lines, and never
// with KYTY_GT_FRAME=0. This thread does what RenderContext::TickFrame does at a flip, and what a draw and a step do.
template <class Lines>
void TestFrames(Lines&& lines) {
	using Common::DebugCounters::Counter;
	uint64_t   shown = 0;
	const auto play  = [&lines, &shown](std::string_view start, size_t more) { // Until so many more lines with this start are there. How many frames were taken?
		const auto have = [&lines, start] { return static_cast<size_t>(std::ranges::count_if(lines(), [start](const std::string& line) { return line.starts_with(start); })); };
		const auto goal = have() + more;
		uint32_t   taken = 0;
		for (uint32_t frame = 0; frame % 16u != 0 || have() < goal; frame++) {
			Check(frame < 60'000, "the lines do not come");
			const uint32_t draws = frame % 4u == 1 ? 100 : 10; // (33 on average: three of four frames are too light to be taken.)
			for (uint32_t i = 0; i < draws; i++) {
				Common::DebugCounters::Add(Counter::Draws);
				if (FrameCensus::Taking()) {
					FrameCensus::g_census.Now().Add({.vertex = frame, .pixel = frame % 4u, .depth = 1, .indices = 3, .width = 64, .height = 64}, {}, {});
				}
			}
			Common::DebugCounters::Add(Counter::Dispatches);
			if (FrameCensus::Taking()) {
				FrameCensus::g_census.Now().Add(FrameCensus::Step {.shader = frame, .groups = 1});
			}
			taken += FrameCensus::Taking() ? 1u : 0u;
			Check(GtTime::g_on, "frames are not timed");
			GtTime::g_frames.Shown(1000u + shown++, 100); // 10 ms by this clock.
			g_game_frames.fetch_add(1);
			if (FrameCensus::g_census.Busy()) {
				FrameCensus::g_census.Flip(Common::DebugCounters::Get(Counter::Draws), Common::DebugCounters::Get(Counter::Dispatches));
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		return taken;
	};
	Check(!GtTime::g_on, "frames are timed without a block");
	const auto before = lines().size();
	GtWhere::g_line_every_ns = 300'000'000;
	GtWhere::Attach();
	const auto taken = play("gt-frame: ", 8); // (On a busy computer the looking thread can miss a time.)
	GtWhere::Detach();
	Check(!FrameCensus::Taking() && !FrameCensus::g_census.Busy(), "a frame is still taken behind the end");
	std::fflush(stdout);
	const auto all     = lines();
	uint32_t   windows = 0, frames = 0, timed = 0, light = 0;
	bool       here = false;
	for (size_t i = before; i < all.size(); i++) {
		if (all[i].starts_with("gt-time: n=") && !all[i].starts_with("gt-time: n=0 ")) {
			// (100 draws are no fight. The frame times are the test's own numbers and exact; fps= is frames by the clock between two
			//  lines, and under the thread checker on a busy machine it came out as 99.7 once, on GitHub: a little below 100 is right, too.)
			const auto fps_at = all[i].find(" fps=");
			const auto fps    = fps_at == std::string::npos ? 0.0 : std::strtod(all[i].c_str() + fps_at + 5, nullptr);
			Check(fps > 90.0 && fps < 100.5 && all[i].find(" avg=10.0 p50=10.0 p95=10.0 p99=10.0 max=10.0 | fights=0\n") != std::string::npos,
			      "times: " + all[i]);
			timed++;
		}
		if (all[i].starts_with("gt-where: first=")) {
			windows++;
			here = false;
		} else if (all[i].starts_with("gt-frame: ")) {
			Check(windows != 0 && !here, "two frames between two lines");
			here = true;
			frames++;
			unsigned long long draws = 0, counted = 0, steps = 0, counted_steps = 0;
			Check(std::sscanf(all[i].c_str(), "gt-frame: draws=%llu/%llu steps=%llu/%llu passes=1 ", &draws, &counted, &steps, &counted_steps) == 4 && (draws == 10 || draws == 100) && counted == draws &&
			          steps == 1 && counted_steps == 1, "not one whole frame: " + all[i]);
			light += draws == 10 ? 1u : 0u;
			Check(i + 3u < all.size() && all[i + 1u] == "gt-frame-passes: shadow 64x64=1/1/" + std::to_string(draws) + "\n" && all[i + 2u].starts_with("gt-frame-shaders: kinds=1 | shadow-") &&
			          all[i + 3u].starts_with("gt-frame-steps: kinds=1 groups=1 | "), "the lines behind it: " + all[i]);
			Check(i + 4u == all.size() || all[i + 4u].starts_with("gt-where: first=") || all[i + 4u].starts_with("gt-thread-name: "), "something behind the last lines of the block: " + all[i]);
			Check(all[i - 1u].starts_with("gt-threads: "), "not behind the other lines: " + all[i - 1u]);
		}
	}
	// (A frame can be under way when the lines are written, or when all ends.)
	Check(timed >= 3 && windows >= 8 && frames >= 8 && taken >= frames && taken <= 5u * (windows + 1u), "frames taken, and lines about them", taken, frames);
	// (Any frame will do in the last sixth of the time, which can be all that a busy computer leaves.)
	Check(light <= 2, "frames with less than 9 of 10 of the usual draws were taken", light, 0);
#ifdef _WIN32
	_putenv_s("KYTY_GT_FRAME", "0");
#else
	setenv("KYTY_GT_FRAME", "0", 1);
#endif
	const auto off = lines().size();
	GtWhere::Attach();
	Check(play("gt-where: first=", 2) == 0, "KYTY_GT_FRAME=0 takes a frame");
	GtWhere::Detach();
	std::fflush(stdout);
	const auto quiet = lines();
	Check(std::none_of(quiet.begin() + static_cast<std::ptrdiff_t>(off), quiet.end(), [](const std::string& line) { return line.starts_with("gt-frame"); }), "KYTY_GT_FRAME=0 writes a line");
	std::fprintf(stderr, "GtWhereTests: %u frames in %u times between two lines\n", frames, windows);
}

int TestOn(const char* self) {
	const auto file = std::filesystem::path(self).concat(".lines.txt").string();
	Check(std::freopen(file.c_str(), "w", stdout) != nullptr, "no file for the lines");
	const auto lines = [&file](bool noise = false) { // (Without what another thread writes at the same time.)
		std::vector<std::string> all;
		if (FILE* f = std::fopen(file.c_str(), "r"); f != nullptr) {
			char text[4096];
			while (std::fgets(text, sizeof(text), f) != nullptr) {
				if (noise || (std::string_view(text) != "another thread writes, too\n" && !std::string_view(text).starts_with("gt-thread-name: "))) {
					all.emplace_back(text);
				}
			}
			std::fclose(f);
		}
		return all;
	};
	const auto until = [&lines](size_t n) {
		for (uint32_t i = 0; i < 6000 && lines().size() < n; i++) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
		Check(lines().size() >= n, "the lines do not come", static_cast<double>(lines().size()), static_cast<double>(n));
	};
	// (A checker may start a thread of its own with the first one. The count is taken once that first one is off the list.)
	std::string first;
	std::thread([&first] {
#ifdef __linux__
		first = std::filesystem::read_symlink("/proc/thread-self").filename().string();
#endif
	}).join();
	for (uint32_t i = 0; i < 10'000 && !first.empty() && std::filesystem::exists("/proc/self/task/" + first); i++) {
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	const auto threads       = Threads();
	GtWhere::g_line_every_ns = UINT64_MAX;
	GtWhere::Attach();
	Check(GtWhere::t_on, "off with the switch");
	Check(threads == 0 || Threads() == threads + 1u, "one thread looks", static_cast<double>(Threads()), static_cast<double>(threads + 1u));
	// A thread that has work and does not run: Windows took its core. It must not look busy.
	GtWhere::Set(GtWhere::Registers);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Draws, 5000);
	Common::DebugCounters::Add(Common::DebugCounters::Counter::Dispatches, 1000);
	GtWhere::Add(GtWhere::BufferBinds, 9000);
	GtWhere::Add(GtWhere::BufferHits, 8000);
	GtWhere::Add(GtWhere::MissMap, 70);
	GtWhere::Add(GtWhere::TargetMisses, 60);
	g_game_frames.fetch_add(1);
	GtWhere::g_line_every_ns = 100'000'000;
	until(8); // "on", and the first seven.
	std::this_thread::sleep_for(std::chrono::milliseconds(500));
	Check(lines().size() == 8, "a line for a time without a frame", static_cast<double>(lines().size()), 8);
	std::atomic<bool> quiet {false};
	std::thread       other([&quiet] {
        while (!quiet) {
            static constexpr std::string_view text = "another thread writes, too\n"; // (One call: a printf of mingw's can be cut in two.)
            std::fwrite(text.data(), 1, text.size(), stdout);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
	});
	// From here on there are draw workers, and two lines more.
	g_fork_gains.Start({.min_draws = 24, .percent = 25, .workers = 2, .concurrent = true});
	for (uint32_t i = 0; i < 100; i++) { // Frames, on and on.
		g_fork_gains.Handed(2, 16, 0);
		g_game_frames.fetch_add(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	until(8 + 3 * 9); // "on", seven, then three times nine. (This thread sleeps meanwhile.)
	quiet = true;
	other.join();
	GtWhere::Detach();
	std::fflush(stdout);
	const auto all = lines(), mixed = lines(true);
	// The lines of one window stand directly behind one another, in this order, whatever else is written: the launcher takes them together by it.
	uint32_t windows = 0;
	for (size_t i = 0; i < mixed.size(); i++) {
		if (mixed[i].starts_with("gt-where: first=")) {
			size_t k = i;
			for (const char* start: {"gt-where: first=", "gt-cache: ", "gt-buffers: ", "gt-draw: ", "gt-stops: ", "gt-fork: s=", "gt-fork2: handed=", "gt-time: n=", "gt-threads: threads="}) {
				if (windows == 0 && std::string_view(start).starts_with("gt-fork")) {
					Check(k >= mixed.size() || !mixed[k].starts_with(start), "a line about workers that there are not");
					continue;
				}
				Check(k < mixed.size() && mixed[k].starts_with(start), std::string("not directly behind the line before: ") + start);
				k++;
			}
			windows++;
		}
	}
	Check(windows >= 3 && mixed.size() > all.size() + 20u, "too few windows, or nobody else wrote", windows, static_cast<double>(mixed.size() - all.size()));
	Check(all[0].starts_with("gt-where: on"), "the first line: " + all[0]);
	uint64_t handed = 0;
	for (size_t i = 1; i + (i == 1 ? 6u : 8u) < all.size(); i += i == 1 ? 7u : 9u) {
		Check(all[i].starts_with("gt-where: first=100 wait=0.0 cpu=") && all[i].find(" regs=100 ") != std::string::npos, "a line: " + all[i]);
		Check(all[i + 1u].starts_with("gt-cache: cache=0.0 targets=0.0 "), "a line behind it: " + all[i + 1u]);
		Check(all[i + 2u].starts_with("gt-buffers: all=0.0 range=0.0 "), "the third: " + all[i + 2u]);
		Check(all[i + 3u].starts_with("gt-draw: record=0.0 bind=0.0 cmds=0.0 | refused none="), "the fourth: " + all[i + 3u]);
		Check(all[i + 4u].starts_with("gt-stops: stops="), "the last of the five: " + all[i + 4u]);
		const size_t time = i == 1 ? 5u : 7u;
		Check(all[i + time] == (i == 1 ? "gt-time: n=0 | fights=0\n" : all[i + time]) && all[i + time].starts_with("gt-time: n=") && all[i + time + 1u].starts_with("gt-threads: threads=") &&
		          all[i + time + 1u].find(" cores=") != std::string::npos, "the last two: " + all[i + time] + all[i + time + 1u]);
		if (i != 1) {
			double             seconds = 0;
			unsigned long long frames = 0, draws = 0, given = 0, hands = 0, hand_draws = 0;
			Check(std::sscanf(all[i + 5u].c_str(), "gt-fork: s=%lf frames=%llu draws=%llu workers=2 off=0 given=%llu |", &seconds, &frames, &draws, &given) == 4 && seconds >= 0.1 && seconds < 60 &&
			          frames > 0 && frames <= 100 && draws == 0,
			      "the sixth: " + all[i + 5u]);
			Check(std::sscanf(all[i + 6u].c_str(), "gt-fork2: handed=%llu/%llu ", &hands, &hand_draws) == 2 && hand_draws == 16 * hands && given == hand_draws, "the seventh: " + all[i + 6u]);
			handed += hands;
		}
#if defined(__linux__) || defined(_WIN32)
		double cpu = -1;
		Check(std::sscanf(all[i].c_str(), "gt-where: first=100 wait=0.0 cpu=%lf", &cpu) == 1 && cpu < 50.0, "a thread without a core looks busy: " + all[i], cpu, 0);
#endif
	}
	Check(handed > 20 && handed <= 100, "hand-overs in the lines", static_cast<double>(handed), 100);
	Check(all[1].find(" draws=5000 disp=1000 ") != std::string::npos, "what a frame had: " + all[1]);
	Check(all[2].find(" | buf=9000/8000 vtx=0 ") != std::string::npos, "what this thread counted: " + all[2]);
	Check(all[3].find(" | map=70 dead=0.0 ") != std::string::npos && all[4].find(" | color missed=60 ") != std::string::npos, "what this thread counted: " + all[3] + all[4]);
	Check(all[8].find(" draws=0 disp=0 ") != std::string::npos, "the next line counts from the first: " + all[8]);
	Check(all[9].find(" | buf=0/0 vtx=0 ") != std::string::npos, "the next second line counts from the first: " + all[9]);
	Check(all[10].find(" | map=0.0 ") != std::string::npos && all[11].find(" missed=0.0 ") != std::string::npos, "the next lines count from the first: " + all[10] + all[11]);
	std::fprintf(stderr, "GtWhereTests: %s", all[1].c_str());
	// A few thousand stores while the other thread looks (for the thread checker), then the end.
	GtWhere::Attach();
	for (uint32_t i = 0; i < 200'000; i++) {
		const GtWhere::Scope place(static_cast<Kind>(i % GtWhere::Kinds));
		const GtWhere::RenderLockTaken taken;
		g_gt_stops.HasLog((i & 1u) != 0);
		GtWhere::Add(static_cast<GtWhere::Counter>(i % GtWhere::Counters), 1u);
	}
	GtWhere::Detach();
	Check(!GtWhere::t_on && (threads == 0 || ThreadsBecome(threads)), "the thread did not end");
	TestFrames(lines);
	// With phases timed as well (KYTY_DEBUG_DRAW_PHASES) the places are the same.
	g_hash        = DrawPhaseTimer::AllDraws;
	GtWhere::t_on = true;
	Check(DrawPhaseTimer::Wanted() == (DrawPhaseTimer::Timed | DrawPhaseTimer::Placed), "timed and placed", DrawPhaseTimer::Wanted());
	g_stream = std::make_unique<CommandStream::Impl>();
	GtWhere::Set(GtWhere::Events);
	OneFrame();
	Check(g_truth[GtWhere::Record] != 0 && g_draw_phases.Active(), "no draw was timed");
	TestWorker(); // (There a worker's draws have marks, for the phases. They are no places, and nothing is counted.)
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	for (const auto& [part, right]: InOrder) {
		Check(right, std::string("the places of ") + part + " are not where the engine's work is (gtWhere/cut.cmake)");
	}
	const auto set = [](const char* name, const char* value) {
#ifdef _WIN32
		_putenv_s(name, value);
#else
		setenv(name, value, 1);
#endif
	};
	const std::string mode = argc > 1 ? argv[1] : "";
	set("KYTY_GT_WHERE", mode == "off" ? "0" : "1");
	set("KYTY_DEBUG_FRAME_LIMIT_MS", "24");
	if (mode == "on") {
		return TestOn(argv[0]);
	}
	g_stream = std::make_unique<CommandStream::Impl>();
	if (mode == "off") {
		TestOff();
		Cost("off");
		std::fprintf(stderr, "GtWhereTests: ok (off)\n");
		return 0;
	}
	GtWhere::t_on = true; // (As Attach, but with this test's own looking thread.)
	TestPlanted(0, 11);
	TestPlanted(500'000, 12);
	TestPlanted(15'625'000, 13);
	TestLine();
	TestWorker();
	TestBuffers();
	TestLooksOnly();
	TestTargets();
	TestShortKey();
	TestUses();
	TestMoments();
	Cost("on");
	std::fprintf(stderr, "GtWhereTests: ok\n");
	return 0;
}
