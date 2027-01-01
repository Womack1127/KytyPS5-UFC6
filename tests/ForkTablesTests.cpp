// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// Multi-thread rendering and register tables that the card writes. A worker reads such a table long before the graphics
// thread gets to it: while the card's bytes are on their way, it finds the old ones. Each stream here is run without
// workers first, where the graphics thread reads each table when it gets there (and waits for the card if it must).
// With workers the same draws have to be recorded, with the same registers, and the same registers have to stand at the end.
// The engine's code runs as it is: drawForker.cpp (included below), and the fork functions of graphicsRun.cpp and the
// functions of BufferCache that know the card's bytes, cut out at build time (forkTables/cut.cmake). Guest memory is a model
// (forkTables/cardMemory.h), so is the renderer (forkHooks/engine.h). Where the order of two threads matters the
// streams force it with gates. A join asks a worker to stop when it is held up for 50 ms (ForkWorkerGate), by a busy computer
// for example. The draws have to be right then, too, but how far the workers got says nothing: such a stream is played again.
// Results go to stderr (the engine's own lines go to stdout).
//   fork_tables_tests                  all checks
//   fork_tables_tests off              without KYTY_FORK_TABLE_CHECK=1, as players run it: the fault is there, and the log's
//                                      "old-bytes:" line tells the truth about each stream (OldTables): "changed" stays 0
//                                      where all draws are right, and a wrong stream is counted somewhere
//   fork_tables_tests as-before        KYTY_FORK_TABLE_CHECK=0: the fault is there, and nothing is asked or counted
//   fork_tables_tests trace <draws> <table before draw> <case> [<workers>]     one stream: who recorded what, and the stops
//   fork_tables_tests trace-off ...    the same without KYTY_FORK_TABLE_CHECK=1
//   ... hold <ms>                      behind each of these: some streams hold a worker up for so long
#define FORK_HOOKS_OWN_MEMORY "cardMemory.h"
#include "engine.h"

#include <cinttypes>
#include <random>
#include <utility>
#define private public // The test reads the forker's counters and picks the number of workers.
#include "graphics/guest_gpu/command_processor/drawForker.cpp"
#undef private

namespace Libs::Graphics {

CommandProcessor::~CommandProcessor() = default;
#include "fork_tables_cut.inc"
using LibKernel::Memory::g_memory;
using LibKernel::Memory::GuestMemory;
using MemoryKind = LibKernel::Memory::Kind;

#define FORK_TABLES_CACHE
#include "fork_tables_cut.inc"
#undef FORK_TABLES_CACHE


#include "cardMemory.inc"

namespace {

#include "streams.inc"

// --- Streams -------------------------------------------------------------------------------------------------------

struct Stream {
	std::vector<uint32_t>                       packets;
	uint32_t                                    draws = 0;
	std::vector<std::pair<uint32_t, uint32_t>>  memory; // Word, value: guest memory at the start (else 0).
	std::vector<std::pair<uint32_t, MemoryKind>> kinds; // Page, kind (else Backed).
	std::vector<std::vector<Step>>              steps;
	// The card's bytes arrive between a worker's look at this table (its first word) and the graphics thread's.
	enum class When { GpuThreadWaits, BehindTheWorkers, BehindTheRead } when = When::GpuThreadWaits;
	uint32_t late_table = UINT32_MAX;
	bool     read_later = true; // Behind the stream somebody downloads all that the card has. (Else nobody ever does.)

	static constexpr uint32_t Header(uint32_t opcode, uint32_t dwords) {
		return 0xc0000000u | ((dwords - 2u) << 16u) | (opcode << 8u);
	}
	void Add(std::initializer_list<uint32_t> packet) { packets.insert(packets.end(), packet); }
	void Draw() { Add({Header(Pm4::IT_DRAW_INDEX_2, 6), draws++, 0, 0, 0, 0}); }
	void Sh(uint32_t reg, uint32_t value) { Add({Header(Pm4::IT_SET_SH_REG, 3), reg, value}); }
	void Cx(uint32_t reg, uint32_t value) { Add({Header(Pm4::IT_SET_CONTEXT_REG, 3), reg, value}); }
	void Table(uint32_t word, uint32_t pairs) {
		const auto address = g_memory.Address(word);
		Add({Header(Pm4::IT_SET_SH_REG_INDIRECT, 5), static_cast<uint32_t>(address), static_cast<uint32_t>(address >> 32u), 0,
		     pairs});
	}
	void Compute(std::vector<Step> what) { // Ends the run and the pass.
		Add({Header(Pm4::IT_WRITE_DATA, 3), static_cast<uint32_t>(steps.size()), 0});
		steps.push_back(std::move(what));
	}
};

const Stream*     g_stream = nullptr;
DrawForker*       g_running = nullptr; // The forker of the run with workers.
std::atomic<bool> g_read_by[ForkLanes]; // A worker has read the late table.
// The graphics thread waits until no worker of the open window will still read the late table for the first time.
void WaitForTheWorkers() {
	if (g_running == nullptr || t_fork_quiesce == nullptr) {
		return;
	}
	for (uint32_t i = 0; i < g_running->m_posted; i++) {
		const auto& gate = g_running->m_workers[i].gate;
		for (auto job = gate.m_job.load(std::memory_order_acquire);
		     !g_read_by[i].load(std::memory_order_acquire) && (job == gate.JobPosted || job == gate.JobRunning);
		     job = gate.m_job.load(std::memory_order_acquire)) {
			std::this_thread::yield();
		}
	}
}

uint32_t Draw(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	auto&      scheduler = cp.m_renderer.scheduler;
	const bool worker    = t_fork != nullptr;
	if (!worker && t_fork_quiesce != nullptr && !g_running->m_window.quiesced) {
		// (A worker that has not begun at the join is sent home, and with it what this test is about.)
		while (scheduler.begun.load(std::memory_order_acquire) < scheduler.posted) {
			std::this_thread::yield();
		}
	}
	if (worker) {
		MaybeHold();
	}
	auto& buffer = scheduler.Current();
	if (!buffer.rendering) {
		if (ForkBail("new pass")) {
			return 5;
		}
		ForkNote("new pass");
		buffer.rendering = true;
	}
	const auto hash = [](const auto& regs) {
		uint32_t h = 2166136261u;
		for (const auto r: regs) {
			h = (h ^ r) * 16777619u;
		}
		return h;
	};
	auto&    out = worker ? scheduler.capture[t_fork->index].draws : scheduler.stream;
	Recorded draw;
	draw.args.index_count = body[0];
	draw.sh               = hash(cp.m_sh_ctx.reg);
	draw.cx               = hash(cp.m_ctx.reg);
	draw.worker           = worker;
	out.push_back(draw);
	return 5;
}
uint32_t SetSh(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	if (!NoDrawLooksAt(body[0])) {
		cp.m_sh_ctx.reg[body[0]] = body[1];
	}
	return 2;
}
uint32_t SetCx(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	cp.m_ctx.reg[body[0]] = body[1];
	HW::g_context_register_writes++;
	return 2;
}
uint32_t SetShTable(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	const auto            address = body[0] | (uint64_t {body[1]} << 32u);
	const auto            count   = body[3] & 0x3fffu;
	std::vector<uint32_t> copy;
	const auto*           pairs = reinterpret_cast<const uint32_t*>(address);
	if (t_fork == nullptr) { // (A worker hands over a copy.)
		auto& buffers = cp.m_renderer.buffers;
		if (g_stream->when == Stream::When::BehindTheWorkers && address == g_memory.Address(g_stream->late_table)) {
			WaitForTheWorkers();
			while (buffers.Arrives()) {
			}
		}
		copy.resize(size_t {count} * 2u);
		buffers.ReadOnGpuThread(address, copy.data(), copy.size() * 4u);
		pairs = copy.data();
	}
	for (uint32_t i = 0; i < count; i++) {
		if (!NoDrawLooksAt(pairs[i * 2u])) {
			cp.m_sh_ctx.reg.at(pairs[i * 2u]) = pairs[i * 2u + 1u];
		}
	}
	return 4;
}
uint32_t Compute(CommandProcessor& cp, uint32_t, const uint32_t* body, uint32_t, uint32_t) {
	EXIT_IF(t_fork != nullptr);
	ForkNote("pass end");
	cp.m_renderer.scheduler.cmd.rendering = false;
	auto& buffers = cp.m_renderer.buffers;
	DoSteps(buffers, g_stream->steps[body[0]]);
	return 2;
}

constexpr std::array<cp_op_parser_func_t, 256> Handlers() {
	std::array<cp_op_parser_func_t, 256> table {};
	table[Pm4::IT_DRAW_INDEX_2]        = Draw;
	table[Pm4::IT_SET_SH_REG]          = SetSh;
	table[Pm4::IT_SET_CONTEXT_REG]     = SetCx;
	table[Pm4::IT_SET_SH_REG_INDIRECT] = SetShTable;
	table[Pm4::IT_WRITE_DATA]          = Compute;
	return table;
}

} // namespace
constinit const std::array<cp_op_parser_func_t, 256> g_cp_op_func = Handlers();
namespace {

struct Result {
	std::vector<Recorded>           draws;
	std::array<uint32_t, 8>         sh {}, cx {}; // The graphics thread's registers at the end.
	uint64_t                        kept = 0, forks = 0, dropped = 0, unbacked = 0, faults = 0;
	Counts                          old;
	bool                            late = false; // A worker was held up: how far they got depends on the computer.
	std::map<std::string, uint64_t> stops;

	[[nodiscard]] uint64_t Stops(const char* name) const {
		const auto found = stops.find(name);
		return found != stops.end() ? found->second : 0;
	}
	[[nodiscard]] uint64_t TableStops() const {
		uint64_t sum = 0;
		for (const auto& [name, count]: stops) {
			sum += name.find("table") != std::string::npos ? count : 0;
		}
		return sum;
	}
};

// As CommandProcessor::ProcessPm4 runs the packets of one submission. `workers` 0: no forker.
// `other_thread`: downloads arrive on a thread of their own, at any time.
Result Play(const Stream& stream, uint32_t workers, bool other_thread = false) {
	g_memory.Reset();
	for (const auto& [word, value]: stream.memory) {
		g_memory.words[word] = value;
	}
	for (const auto& [page, kind]: stream.kinds) {
		g_memory.kind[page] = kind;
	}
	for (auto& read: g_read_by) {
		read = false;
	}
	Result           result;
	auto             renderer = std::make_unique<RenderContext>();
	auto&            buffers  = renderer->buffers;
	CommandProcessor cp(*renderer, 0);
	cp.m_speculator    = std::make_unique<DrawSpeculator>();
	g_stream           = &stream;
	g_memory.read_done = nullptr;
	if (stream.late_table != UINT32_MAX) {
		g_memory.read_done = [&stream, &buffers](uint64_t address) {
			if (address == g_memory.Address(stream.late_table)) {
				if (stream.when == Stream::When::BehindTheRead) {
					while (buffers.Arrives()) {
					}
				}
				g_read_by[t_fork->index].store(true, std::memory_order_release);
			}
		};
	}
	if (workers != 0) {
		cp.m_forker          = std::make_unique<DrawForker>(*renderer, 0);
		cp.m_forker->m_count = workers;
	}
	g_running = cp.m_forker.get();
	std::atomic<bool> quit {false};
	std::thread       other;
	if (other_thread) {
		other = std::thread([&quit, &buffers] {
			t_look_ahead = true; // (Not the graphics thread.)
			while (!quit) {
				if (!buffers.Arrives()) {
					std::this_thread::yield();
				}
			}
		});
	}
	Pm4Execution execution;
	execution.m_buffer_stack.push_back({std::span<const uint32_t>(stream.packets), 0});
	while (!execution.m_buffer_stack.empty()) {
		if (cp.m_fork_busy) {
			cp.ForkLoopCheck(execution, false);
		}
		auto& cursor = execution.m_buffer_stack.back();
		if (cursor.offset_dw == cursor.commands.size()) {
			execution.m_buffer_stack.pop_back();
			continue;
		}
		const auto* packet = cursor.commands.data() + cursor.offset_dw;
		const auto  total  = static_cast<uint32_t>(cursor.commands.size());
		const auto  opcode = (packet[0] >> 8u) & 0xffu;
		cursor.offset_dw += g_cp_op_func[opcode](cp, packet[0], packet + 1, total - cursor.offset_dw, total) + 1u;
		if (opcode == Pm4::IT_DRAW_INDEX_2 && cp.m_forker != nullptr) {
			cp.ForkAfterDraw(cursor.commands, cursor.offset_dw, true);
		}
	}
	if (cp.m_fork_busy) {
		cp.ForkLeave(execution);
	}
	quit = true;
	if (other.joinable()) {
		other.join();
	}
	if (cp.m_forker != nullptr) {
		const auto& stats = cp.m_forker->m_stats;
		result.kept       = stats.worker_draws;
		result.forks      = stats.forks;
		result.dropped    = stats.discards;
		for (const auto& [name, count]: stats.reasons) {
			if (name != nullptr) {
				result.stops[name] += count;
			}
		}
		result.late = WaitForLateWorkers(*cp.m_forker);
		g_running = nullptr;
		cp.m_forker.reset();
	}
	g_memory.read_done = nullptr;
	if (workers != 0) {
		FramesBehind(buffers, stream.read_later);
		result.old      = Counts::Of(buffers, 0);
		result.unbacked = buffers.Counted(0, 7);
	}
	result.faults      = g_memory.faults;
	result.draws       = std::move(renderer->scheduler.stream);
	result.sh          = cp.m_sh_ctx.reg;
	result.cx          = cp.m_ctx.reg;
	return result;
}

// --- The cases: one table in a run ---------------------------------------------------------------------------------

enum Case : uint32_t {
	Clean,         // The card wrote none of it, nor of its page.
	OnTheCard,     // The card wrote it, and nobody asked for a download yet.
	OnTheWay,      // A download is on its way, on its own queue; the graphics thread will wait for it.
	WithCommands,  // The same, a download recorded with the commands.
	ArrivesLater,  // It arrives between the worker's look and the graphics thread's: that one does not wait, no guard is passed.
	ArrivesBehind, // It arrives right behind the first worker's read of the old bytes.
	Arrived,       // Downloaded, and another part of the page is on the card: the page is held, the table is good.
	Beside,        // Only another part of the page was ever written.
	LongMiddle,    // A table over three pages; the card wrote its middle.
	LongEnd,       // A table over two pages; the card wrote its end.
	Rewritten,     // Good and read by the workers in one run (its page is held), written by the card before the next.
	Unbacked,      // In memory without a backing.
	UnbackedHeld,  // The same, and its page is held.
	BeingMapped,   // Its mapping is just being changed.
	SameBytes,     // The card wrote the bytes that were there.
	Covered,       // A shader has a binding over the whole page, and writes another part of it.
	Superseded,    // The card wrote one register's value, and that register is set again in front of the next draw.
	WrittenAgain,  // As OnTheCard; before anybody asks for a download the card writes the table again.
	StoredBehind,  // As OnTheCard; before anybody asks for a download a shader stores somewhere by address.
	LabelBehind,   // As OnTheCard; before anybody asks for a download the command processor writes a label there.
	NobodyAsks,    // As OnTheCard, and there is never a download.
	ThrownAway,    // The card wrote another value for a register that the emulator throws away.
	ForCompute,    // The same for a register of compute shaders.
	Cases
};
constexpr std::array<const char*, Cases> CaseNames {
    "clean",  "on the card", "on the way",  "with the commands", "arrives later", "arrives behind the read", "arrived",
    "beside", "long, middle", "long, end", "rewritten",         "unbacked",      "unbacked, held",          "being mapped",
    "same bytes", "covered by a binding", "superseded", "written again", "stored behind", "label behind", "nobody asks",
    "thrown away", "for compute"};
// Whether a worker has to stop at the table.
constexpr bool Stops(uint32_t what) {
	return what != Clean && what != Arrived && what != Beside && what != Unbacked;
}

constexpr uint32_t TablePage = 10, TableWord = TablePage * GuestMemory::PageWords + 64;

void AddRun(Stream& stream, uint32_t draws, uint32_t before, uint32_t word, uint32_t pairs, bool set_again = false) {
	for (uint32_t i = 1; i <= draws + 1u; i++) { // (draws + 1: the table stands behind the last draw.)
		if (i > draws && i != before) {
			break;
		}
		stream.Sh(i % 5u, i); // (5 and 6 are the table's alone: a wrong value stays.)
		if (i % 5u == 0) {
			stream.Cx(i % 8u, i);
		}
		if (i == before) {
			stream.Table(word, pairs);
			if (set_again) {
				stream.Sh(5, 4242);
			}
		}
		if (i <= draws) {
			stream.Draw();
		}
	}
}

Stream OneTable(uint32_t draws, uint32_t before, uint32_t what) {
	Stream   stream;
	uint32_t word = TableWord, pairs = 2;
	if (what == LongMiddle || what == LongEnd) {
		pairs = what == LongMiddle ? 1100u : 300u; // From the end of one page: over the whole next, or into it.
		word  = (TablePage + 1u) * GuestMemory::PageWords - 32u;
	}
	for (uint32_t i = 0; i < pairs; i++) {
		stream.memory.emplace_back(word + i * 2u, 7u);
		stream.memory.emplace_back(word + i * 2u + 1u, i);
	}
	const uint32_t written = what == LongMiddle ? 500u : what == LongEnd ? 200u : 0u; // The pair the card writes.
	const uint32_t at      = word + written * 2u;
	if (written != 0) { // (At the ends of a long table stand registers of their own.)
		stream.memory.emplace_back(at, 5u);
		stream.memory.emplace_back(at + 1u, 555u);
	} else {
		stream.memory.emplace_back(word, 5u);
		stream.memory.emplace_back(word + 1u, 555u);
		stream.memory.emplace_back(word + 2u, what == ThrownAway ? Pm4::SPI_SHADER_PACE_ID_PS : what == ForCompute ? Pm4::COMPUTE_USER_DATA_0 : 3u);
		stream.memory.emplace_back(word + 3u, 666u);
	}
	const std::vector<uint32_t> now    = {5u, 5000u + draws}; // What the card writes.
	const uint32_t              beside = TablePage * GuestMemory::PageWords + 512u;
	std::vector<Step>           steps;
	switch (what) {
		case NobodyAsks: stream.read_later = false; [[fallthrough]];
		case OnTheCard:
		case WrittenAgain:
		case StoredBehind:
		case LabelBehind:
		case Superseded:
		case LongMiddle:
		case LongEnd: steps = {{Step::Write, at, now}}; break;
		case OnTheWay: steps = {{Step::Write, at, now}, {Step::Download, at}}; break;
		case WithCommands: steps = {{Step::Write, at, now}, {Step::DownloadWithCommands, at}}; break;
		case ArrivesLater:
		case ArrivesBehind:
			steps             = {{Step::Write, at, now}, {Step::Download, at}};
			stream.late_table = word;
			stream.when       = what == ArrivesLater ? Stream::When::BehindTheWorkers : Stream::When::BehindTheRead;
			break;
		case Arrived: steps = {{Step::Write, at, now}, {Step::Download, at}, {Step::Write, beside, now}, {Step::Arrive}}; break;
		case Beside:
		case Rewritten: steps = {{Step::Write, beside, now}}; break;
		case Unbacked: stream.kinds = {{TablePage, MemoryKind::Unbacked}}; break;
		case UnbackedHeld:
			stream.kinds = {{TablePage, MemoryKind::Unbacked}};
			steps        = {{Step::Write, beside, now}};
			break;
		case BeingMapped: stream.kinds = {{TablePage, MemoryKind::BeingMapped}}; break;
		case ThrownAway:
		case ForCompute: steps = {{Step::Write, at + 3u, {667u}}}; break;
		case SameBytes: steps = {{Step::Write, at, {5u, 555u}}}; break;
		case Covered: steps = {{Step::Write, beside, now, 512u, 510u}}; break;
		default: break;
	}
	stream.Compute(std::move(steps));
	if (what == Rewritten) {
		AddRun(stream, draws, before, word, pairs);
		stream.Compute({{Step::Write, at, now}});
	}
	AddRun(stream, draws, before, word, pairs, what == Superseded);
	std::vector<Step> behind;
	switch (what) {
		case WrittenAgain: behind = {{Step::Write, at, {5u, 777u}}}; break;
		case StoredBehind: behind = {{Step::Store, at + 1u, {888u}}}; break;
		case LabelBehind: behind = {{Step::Label, at + 1u, {999u}}}; break;
		default: break;
	}
	stream.Compute(std::move(behind));
	stream.Draw(); // In the next submission's place: the registers that a wrong table leaves behind.
	return stream;
}

// Tables all over a few pages, and compute steps between the runs that write some of them, download, or let downloads arrive.
Stream RandomStream(std::mt19937& rng) {
	const auto pick = [&rng](uint32_t n) { return static_cast<uint32_t>(rng() % n); };
	Stream     stream;
	struct Place {
		uint32_t word, pairs;
	};
	std::vector<Place> places;
	for (uint32_t i = 0; i < 12; i++) {
		const Place place {(1u + i * 2u) * 512u + pick(200) * 2u, i % 4u == 0 ? 60u + pick(500) : 1u + pick(12)};
		for (uint32_t p = 0; p < place.pairs; p++) {
			stream.memory.emplace_back(place.word + p * 2u, pick(8));
			stream.memory.emplace_back(place.word + p * 2u + 1u, rng());
		}
		places.push_back(place);
	}
	// (Tables overlap: whatever lies there, the odd words are values and the even ones registers.)
	stream.read_later = pick(4) != 0;
	for (uint32_t runs = 2 + pick(6); runs > 0; runs--) {
		std::vector<Step> steps;
		for (uint32_t i = pick(5); i > 0; i--) {
			const auto& place = places[pick(static_cast<uint32_t>(places.size()))];
			const auto  word  = place.word + pick(place.pairs) * 2u;
			switch (pick(12)) {
				case 0: { // A binding around it, and nothing new.
					steps.push_back({Step::Write, word, {}, pick(32) * 2u, 2u + pick(32) * 2u});
					break;
				}
				case 1: steps.push_back({Step::GameWrites, word + 1u, {static_cast<uint32_t>(rng())}}); break;
				case 2:
					if (pick(3) == 0) {
						steps.push_back({Step::Store, word + 1u, {static_cast<uint32_t>(rng())}});
					}
					[[fallthrough]];
				case 3:
				case 4: steps.push_back({Step::Write, word, {pick(8), static_cast<uint32_t>(rng())}, pick(4) * 2u, pick(4) * 2u}); break;
				default: steps.push_back({Step::Write, word + 1u, {static_cast<uint32_t>(rng())}, 1u + pick(4) * 2u, pick(4) * 2u}); break;
			}
			if (pick(3) != 0) {
				steps.push_back({pick(2) == 0 ? Step::Download : Step::DownloadWithCommands, word, {}});
			}
			if (pick(3) == 0) {
				steps.push_back({Step::Arrive});
			}
		}
		stream.Compute(std::move(steps));
		static constexpr std::array<uint32_t, 8> Lengths {3, 25, 26, 40, 60, 100, 257, 300};
		const uint32_t                           tables = 5u + pick(60);
		for (uint32_t i = Lengths[pick(Lengths.size())]; i > 0; i--) {
			if (pick(2) == 0) {
				stream.Sh(pick(8), rng());
			}
			if (pick(9) == 0) {
				stream.Cx(pick(8), rng());
			}
			if (pick(tables) == 0) {
				const auto& place = places[pick(static_cast<uint32_t>(places.size()))];
				stream.Table(place.word, place.pairs);
			}
			stream.Draw();
		}
	}
	stream.Compute({});
	return stream;
}

// --- Checks --------------------------------------------------------------------------------------------------------

struct Totals {
	uint64_t streams = 0, wrong = 0, forks = 0, kept = 0, dropped = 0, stops = 0, faults = 0;
	uint64_t uncounted = 0, unknown = 0; // Wrong streams that no count tells of; that are not among "changed" or "never-arrived".
	uint64_t accused = 0;                // Streams with all draws right, and "changed" is not 0.
	uint64_t late = 0;                   // Streams in which a worker was held up each time.
	Counts   old;
};
uint32_t g_failed = 0;

void Fail(const std::string& what) {
	if (g_failed++ < 12) {
		std::fprintf(stderr, "FAILED: %s\n", what.c_str());
	}
}

// Plays the stream until no worker is held up by the computer, at most this often. `hold`: the first time one is, on purpose.
constexpr uint32_t Tries = 30;
uint32_t           g_held = 0; // Streams that were.
uint32_t           g_patience = 5; // So many streams may use all their tries: then the others get one.
// `check` looks at what has to be right however late a worker is, and says whether to play the stream again (two threads that
// want a lock at a time make a count "not-kept" or "unsure": that is the computer's doing, too).
template <class Check>
Result PlayInTime(const Stream& stream, uint32_t workers, bool other_thread, int hold, Check&& check, uint32_t tries) {
	for (uint32_t i = 1;; i++) {
		g_hold_at = i == 1 && g_hold_ms != 0 ? hold : -1;
		auto got  = Play(stream, workers, other_thread);
		g_held += i == 1 && hold >= 0 && g_hold_ms != 0 && g_hold_at < 0 ? 1u : 0u;
		g_hold_at = -1;
		const bool again = check(got);
		if (!got.late && !again) {
			return got;
		}
		if (i >= tries || g_patience == 0) {
			g_patience -= tries > 1 && g_patience > 0 ? 1u : 0u;
			return got;
		}
	}
}

Result Compare(const Stream& stream, uint32_t workers, bool other_thread, const std::string& name, Totals& totals, uint32_t tries = Tries,
               bool never_sure = false) {
	static uint32_t streams = 0;
	streams++;
	const auto want = Play(stream, 0);
	EXIT_IF(want.draws.size() != stream.draws);
	bool       wrong = false, uncounted = false, unknown = false, accused = false;
	const auto got = PlayInTime(stream, workers, other_thread, streams % 97u == 0 ? static_cast<int>(streams / 97u % 20u) : -1, [&](const Result& r) {
		uint64_t differ = r.draws.size() != want.draws.size() ? 1 : 0;
		for (size_t i = 0; i < std::min(r.draws.size(), want.draws.size()); i++) {
			differ += r.draws[i] == want.draws[i] ? 0u : 1u;
		}
		const bool registers = r.sh == want.sh && r.cx == want.cx;
		totals.faults += r.faults;
		if (differ == 0 && registers) {
			accused = accused || r.old.changed != 0;
			return false;
		}
		uncounted = uncounted || r.old.changed + r.old.NotKnown() == 0;
		unknown   = r.old.Known() + r.old.not_kept == 0;
		if (!wrong && totals.wrong < 2) {
			std::fprintf(stderr, "wrong: %s, %u worker%s: %" PRIu64 " of %u draws differ from the run without workers; registers at the end %s\n",
			             name.c_str(), workers, workers == 1 ? "" : "s", differ, stream.draws, registers ? "the same" : "differ, too");
		}
		wrong = true;
		return unknown && !never_sure; // (Playing it again would not change that.)
	}, tries);
	totals.streams++;
	totals.wrong += wrong ? 1u : 0u;
	totals.uncounted += uncounted ? 1u : 0u;
	totals.unknown += unknown ? 1u : 0u;
	totals.accused += accused ? 1u : 0u;
	totals.late += got.late && tries != 1 ? 1u : 0u;
	totals.forks += got.forks;
	totals.kept += got.kept;
	totals.dropped += got.dropped;
	totals.stops += got.TableStops();
	totals.old.Add(got.old);
	return got;
}

void Trace(uint32_t draws, uint32_t before, uint32_t what, uint32_t workers) {
	const auto stream = OneTable(draws, before, what);
	Totals     totals;
	const auto result = Compare(stream, workers, false, CaseNames[what], totals);
	std::fprintf(stderr, "%s, %u draws, table before draw %u, %u workers: %s picture\n", CaseNames[what], draws, before, workers,
	             totals.wrong != 0 ? "WRONG" : "right");
	for (size_t i = 0; i < result.draws.size();) {
		size_t end = i + 1;
		while (end < result.draws.size() && result.draws[end].worker == result.draws[i].worker) {
			end++;
		}
		std::fprintf(stderr, "  draws %zu..%zu: %s\n", i + 1, end, result.draws[i].worker ? "a worker" : "the graphics thread");
		i = end;
	}
	std::fprintf(stderr, "  old-bytes: registers %s\n", result.old.Text().c_str());
	std::fprintf(stderr, "  forks=%" PRIu64 " worker-draws=%" PRIu64 " dropped-forks=%" PRIu64 " | stops:", result.forks, result.kept, result.dropped);
	for (const auto& [name, count]: result.stops) {
		std::fprintf(stderr, " %s=%" PRIu64, name.c_str(), count);
	}
	std::fprintf(stderr, "\n");
}

// How far a worker gets, to the draw, and what is counted. 60 draws and two workers: the look behind the first draw finds
// 59, the graphics thread keeps 2..32, the workers get 33..46 and 47..60, and each of them walks the packets from the start.
struct Expect {
	uint32_t    what, before;
	uint64_t    kept, dropped;
	const char* stop;
	Counts      old {};
};
void ExactChecks(std::span<const Expect> all) {
	int hold = 0;
	for (const auto& e: all) {
		const auto counted = [&e](const Result& r) {
			return r.old.changed == e.old.changed && r.old.same == e.old.same && r.old.never_arrived == e.old.never_arrived &&
			       r.old.unsure == e.old.unsure && r.old.not_kept == e.old.not_kept && r.old.not_looked_at == 0;
		};
		// (Both workers want the lock at the same moment, each time: one of them says "not-kept" instead. That a count is not always
		// that, CounterChecks shows without threads.)
		const auto met = [&e](const Counts& c) {
			return c.not_kept > e.old.not_kept && c.changed <= e.old.changed && c.same <= e.old.same && c.never_arrived <= e.old.never_arrived &&
			       c.unsure <= e.old.unsure && c.NotKnown() + c.changed + c.same == e.old.NotKnown() + e.old.changed + e.old.same;
		};
		const auto got = PlayInTime(OneTable(60, e.before, e.what), 2, false, hold++ % 20, [&](const Result& r) { return !counted(r); }, Tries);
		if (got.late) {
			std::fprintf(stderr, "(%s: not checked, this computer holds up a worker each time)\n", CaseNames[e.what]);
			continue;
		}
		if (got.kept != e.kept || got.dropped != e.dropped || got.Stops(e.stop) != 1 || got.stops.size() != 1 || !(counted(got) || met(got.old))) {
			std::string stops;
			for (const auto& [name, count]: got.stops) {
				stops += " " + name + "=" + std::to_string(count);
			}
			Fail(std::string(CaseNames[e.what]) + ", table before draw " + std::to_string(e.before) + ": the workers kept " +
			     std::to_string(got.kept) + " draws (expected " + std::to_string(e.kept) + "), dropped windows " +
			     std::to_string(got.dropped) + " (" + std::to_string(e.dropped) + "), stops" + stops + " (" + e.stop + "=1), counted " +
			     got.old.Text() + " (" + e.old.Text() + ")");
		}
	}
}
constexpr const char* Card  = "card-written table";
constexpr const char* Early = "card-written table before its part";
const std::vector<Expect> Checked {
    {Clean, 40, 28, 0, "end"},
    {Beside, 40, 28, 0, "end"}, // A held page alone stops nobody.
    {Arrived, 40, 28, 0, "end"},
    {Arrived, 10, 28, 0, "end"},
    {Unbacked, 40, 28, 0, "end"}, // Read at its address.
    {Unbacked, 10, 28, 0, "end"},
    {OnTheCard, 40, 7, 0, Card}, // 33..39, then the graphics thread.
    {OnTheWay, 40, 7, 0, Card},
    {WithCommands, 40, 7, 0, Card},
    {ArrivesLater, 40, 7, 0, Card},
    {ArrivesBehind, 40, 7, 0, Card},
    {LongMiddle, 40, 7, 0, Card},
    {LongEnd, 40, 7, 0, Card},
    {Covered, 40, 7, 0, Card},         // (Good bytes, but nobody can know that.)
    {OnTheCard, 50, 17, 0, Card},      // The first worker's part, and 47..49.
    {ArrivesLater, 10, 0, 1, Early},   // No guard is passed: the workers' stop drops the window.
    {OnTheCard, 10, 0, 1, "readback"}, // The graphics thread's own read stops the workers.
    {UnbackedHeld, 40, 7, 0, "register table"},
    {BeingMapped, 40, 7, 0, "register table"},
    {BeingMapped, 10, 0, 1, "register table before its part"},
};
// Without the check the workers go on as they did before, and each of the two tables used too early is counted once.
const std::vector<Expect> Unchecked {
    {Clean, 40, 28, 0, "end"},
    {Beside, 40, 28, 0, "end"},
    {Arrived, 40, 28, 0, "end"},
    {OnTheCard, 40, 28, 0, "end", {.changed = 2}},
    {OnTheCard, 50, 28, 0, "end", {.changed = 1}}, // (The first worker does not get there.)
    {OnTheWay, 40, 28, 0, "end", {.changed = 2}},
    {WithCommands, 40, 28, 0, "end", {.changed = 2}},
    {OnTheCard, 10, 0, 1, "readback"}, // The graphics thread's own part: the window is dropped, and its count with it.
    {SameBytes, 40, 28, 0, "end", {.same = 2}},
    {Covered, 40, 28, 0, "end", {.same = 2}},
    {Superseded, 40, 28, 0, "end", {.same = 2}},
    {OnTheCard, 61, 28, 0, "end", {.unsure = 1}}, // Behind the last draw: whoever draws with it is not a worker.
    {WrittenAgain, 40, 28, 0, "end", {.never_arrived = 2}},
    {StoredBehind, 40, 28, 0, "end", {.unsure = 2}},
    {LabelBehind, 40, 28, 0, "end", {.never_arrived = 2}},
    {NobodyAsks, 40, 28, 0, "end", {.never_arrived = 2}},
    {ThrownAway, 40, 28, 0, "end", {.same = 2}},
    {ForCompute, 40, 28, 0, "end", {.unsure = 2}}, // (A dispatch may look at it. No draw does.)
    {LongMiddle, 40, 28, 0, "end", {.not_kept = 2}},
    {LongEnd, 40, 28, 0, "end", {.not_kept = 2}},
};

} // namespace

// The parts of the counts that no stream above reaches for certain, with the cache alone.
#ifdef FORK_TABLES_COUNTED
struct CounterChecks {
	std::unique_ptr<BufferCache> owner = std::make_unique<BufferCache>();
	BufferCache&                 cache = *owner;
	std::array<uint32_t, 4>      words {5, 1, 6, 2};

	CounterChecks() { g_memory.Reset(); }
	void Put(uint32_t word) {
		for (uint32_t i = 0; i < 4; i++) {
			g_memory.words[word + i] = words[i];
		}
	}
	// A worker makes a draw of the words read from this table a while ago; without `lane` its draws stand at once.
	void Use(uint32_t word, OldTables::Lane* lane = nullptr, uint64_t backing_writes = 0) {
		OldTables::Use use {.kind = OldTables::Registers, .space = OldTables::Space::Shader, .words = words.data(), .backing_writes = backing_writes};
		use.reads[0] = {g_memory.Address(word), 4, 0};
		if (lane != nullptr) {
			cache.KeepOldTable(use, lane);
			return;
		}
		OldTables::Lane own;
		cache.KeepOldTable(use, &own);
		own.Drawn();
		cache.CommitOldTables(own, true);
	}
	void Frames(uint32_t n) {
		for (; n > 0; n--) {
			cache.TickFrame();
		}
	}
	void Expect(const char* what, uint64_t changed, uint64_t same, uint64_t never, uint64_t unsure, uint64_t not_kept) {
		const Counts got {cache.Counted(0, 0), cache.Counted(0, 1), cache.Counted(0, 2), cache.Counted(0, 3), cache.Counted(0, 4)};
		const Counts want {changed, same, never, unsure, not_kept};
		if (got.Text() != want.Text()) {
			Fail(std::string(what) + ": " + got.Text() + ", expected " + want.Text());
		}
	}

	static void Run() {
		constexpr uint32_t          At = 5000;
		const std::vector<uint32_t> now {5, 77};
		{ // A download that was recorded in front of the card's last write brings the bytes of the write before.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At), std::vector<uint32_t> {5, 1});
			c.cache.StartDownload(g_memory.Address(At), 4, true);
			c.cache.CardWrites(g_memory.Address(At), now);
			c.Use(At);
			(void)c.cache.Arrives();
			c.Frames(3);
			c.Expect("an older download arrives", 0, 0, 0, 0, 0);
			c.cache.DownloadAll();
			c.Frames(1);
			c.Expect("then the right one", 1, 0, 0, 0, 0);
		}
		{ // Two on their way: the second one has the bytes that count.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At), std::vector<uint32_t> {5, 1});
			c.cache.StartDownload(g_memory.Address(At), 4, true);
			c.cache.CardWrites(g_memory.Address(At), now);
			c.cache.StartDownload(g_memory.Address(At), 4, false);
			c.Use(At);
			(void)c.cache.Arrives();
			c.Frames(1);
			(void)c.cache.Arrives();
			c.Frames(1);
			c.Expect("two downloads", 1, 0, 0, 0, 0);
		}
		for (const bool own_queue: {true, false}) { // One on its way, and the card writes again behind the draw: the download has the right bytes.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At), now);
			c.cache.StartDownload(g_memory.Address(At), 4, own_queue);
			c.Use(At);
			c.cache.CardWrites(g_memory.Address(At), std::vector<uint32_t> {5, 1});
			c.Frames(1);
			(void)c.cache.Arrives();
			c.cache.DownloadAll();
			c.Frames(1);
			c.Expect("written again behind the download", 1, 0, 0, 0, 0);
		}
		{ // The card's bytes arrived between the read and the draw; or it is not sure that they are what differs.
			for (const bool game: {false, true}) {
				CounterChecks c;
				c.Put(At);
				c.cache.CardWrites(g_memory.Address(At), now);
				const auto before = LibKernel::Memory::BackingWriteGeneration();
				c.cache.DownloadAll();
				if (game) {
					c.cache.GameWrites(g_memory.Address(At + 1), 78);
				}
				c.Use(At, nullptr, before);
				c.Frames(1);
				c.Expect(game ? "the game wrote behind the read" : "arrived behind the read", game ? 0 : 1, 0, 0, game ? 1 : 0, 0);
				c.Use(At, nullptr, LibKernel::Memory::BackingWriteGeneration()); // (Read behind the arrival, and it differs: nobody knows why.)
				c.Frames(1);
				c.Expect("another reason", game ? 0 : 1, 0, 0, game ? 2 : 1, 0);
			}
		}
		{ // The newest bytes were used after all: nothing to count.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At + 100), now);
			c.Use(At);
			c.Frames(1);
			c.Expect("nothing old", 0, 0, 0, 0, 0);
		}
		{ // The write log goes on behind the draw, with writes elsewhere, and its front is taken out.
			for (const uint32_t frames: {1u, 0u}) {
				CounterChecks c;
				c.Put(At);
				c.cache.CardWrites(g_memory.Address(At), now);
				c.Use(At);
				for (uint32_t i = 0; i < 12000; i++) {
					c.cache.CardWrites(g_memory.Address(20000 + i % 64u), now);
					if (i % 1000u == 999u) {
						c.cache.EndTick();
						c.Frames(frames);
						(void)c.cache.InflightWriteTick(0, 1, c.cache.m_scheduler.CurrentTick() - 1u);
					}
				}
				c.cache.DownloadAll();
				c.Frames(1);
				EXIT_IF(c.cache.m_gpu_writes_gone == 0);
				c.Expect(frames != 0 ? "a long log" : "a long log that nobody followed", frames, 0, 0, 0, 1u - frames);
			}
		}
		{ // More of the log than there is time for in a frame.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At), now);
			c.Use(At);
			for (uint32_t i = 0; i < static_cast<uint32_t>(OldTables::Work::FrameNs); i++) {
				c.cache.CardWrites(g_memory.Address(20000 + i % 64u), now);
			}
			c.cache.DownloadAll();
			c.Frames(1);
			c.Expect("too much log", 0, 0, 0, 0, 1);
		}
		for (const uint32_t where: {0u, 1u, 2u, 3u, 4u}) { // More ranges in downloads than there is time for: said, not hidden.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At), now);
			const std::vector<std::pair<uint64_t, uint64_t>> many(20000, {g_memory.Address(30000), 4u});
			const std::vector<vk::BufferCopy>                copies(20000, {30000u * 4u, 0, 4u});
			const std::array<uint8_t, 4>                     bytes {};
			if (where == 0) { // Recorded behind the draw.
				c.Use(At);
				c.cache.m_old_tables.DownloadRecorded(77, many);
				c.Frames(1);
				c.Expect("a long download is recorded", 0, 0, 0, 0, 1);
			} else if (where == 1 || where == 2) { // Arrives, on the GPU thread or another.
				c.Use(At);
				c.cache.m_old_tables.DownloadRecorded(78, std::vector<std::pair<uint64_t, uint64_t>> {{g_memory.Address(At), 8u}});
				const auto arrive = [&] { c.cache.TellOldTables(78, copies, g_memory.Address(0), bytes.data()); };
				if (where == 1) {
					arrive();
				} else {
					std::thread([&] {
						t_look_ahead = true;
						arrive();
					}).join();
				}
				c.Frames(1);
				c.Expect("a long download arrives", 0, 0, 0, 0, 1);
			} else { // On its way at the draw.
				auto& download  = c.cache.m_inflight_downloads.emplace_back();
				download.token  = 79;
				download.tick   = 4000;
				download.ranges = many;
				if (where == 3) {
					c.Use(At);
					c.Expect("a long download is on its way", 0, 0, 0, 0, 1);
				} else {
					OldTables::Lane                      lane;
					const std::array<OldTables::Read, 1> read {{{g_memory.Address(At + 100u), 4, 0}}};
					(void)c.cache.LookAtTable(OldTables::Registers, &lane, read);
					if (lane.Here().counts[0][OldTables::NotLookedAt] != 1) {
						Fail("a question over a long download has no end");
					}
				}
			}
		}
		{ // The registers no draw looks at, by themselves and with another one.
			const auto compare = [](OldTables::Space space, uint32_t reg, bool other) {
				OldTables::Slot slot;
				slot.space   = space;
				slot.drawn   = true;
				slot.count   = 1;
				slot.dwords  = 4;
				slot.used    = {reg, 1, 1, 7};
				slot.now     = {reg, 2, 1, other ? 8u : 7u};
				return OldTables::Compare(slot);
			};
			using Space = OldTables::Space;
			for (const auto [space, reg]: {std::pair {Space::Shader, Pm4::SPI_SHADER_PGM_CHKSUM_HS}, {Space::Shader, Pm4::SPI_SHADER_USER_ACCUM_PS_0 + 3u},
			                               {Space::Shader, Pm4::SPI_SHADER_USER_ACCUM_ESGS_0}, {Space::Shader, Pm4::SPI_SHADER_USER_ACCUM_LSHS_0},
			                               {Space::Shader, 0x0cau}, {Space::Context, Pm4::PA_SC_MODE_CNTL_1}, {Space::Context, Pm4::CB_DCC_CONTROL},
			                               {Space::User, Pm4::IA_MULTI_VGT_PARAM}, {Space::Shader, Pm4::COMPUTE_USER_DATA_0}}) {
				const auto alone = compare(space, reg, false), with = compare(space, reg, true);
				if (alone != (reg == Pm4::COMPUTE_USER_DATA_0 ? OldTables::Unsure : OldTables::Same) || with != OldTables::Changed) {
					Fail("register " + std::to_string(reg) + " that no draw looks at: result " + std::to_string(alone) + ", with another one " + std::to_string(with));
				}
			}
			for (const auto [space, reg]: {std::pair {Space::Shader, Pm4::SPI_SHADER_USER_DATA_PS_0}, {Space::Context, Pm4::PA_SC_MODE_CNTL_0}}) {
				if (compare(space, reg, false) != OldTables::Changed) {
					Fail("register " + std::to_string(reg) + " differs, and it is not \"changed\"");
				}
			}
		}
		{ // Of two values for one register the last one stays.
			OldTables::Slot slot;
			slot.drawn  = true;
			slot.count  = 1;
			slot.dwords = 4;
			slot.used   = {5, 1, 5, 7};
			slot.now    = {5, 2, 5, 7};
			if (OldTables::Compare(slot) != OldTables::Same) {
				Fail("a value that the same table writes over counts");
			}
			slot.now = {5, 1, 5, 8};
			if (OldTables::Compare(slot) != OldTables::Changed) {
				Fail("the last value for a register does not count");
			}
		}
		{ // Registers written again for longer than a worker can follow: not sure any more.
			CounterChecks c;
			c.Put(At);
			c.cache.CardWrites(g_memory.Address(At), now);
			OldTables::Lane                      lane;
			const std::array<OldTables::Read, 1> read {{{g_memory.Address(At), 4, 0}}};
			(void)c.cache.LookAtTable(OldTables::Registers, &lane, read);
			c.Use(At, &lane);
			for (int32_t i = 0; i < OldTables::MaxFollow && lane.Undrawn(); i++) {
				lane.Overwritten(OldTables::Space::Shader, 100, 1);
			}
			lane.Drawn();
			c.cache.CommitOldTables(lane, true);
			c.cache.DownloadAll();
			c.Frames(1);
			c.Expect("too many registers to follow", 0, 0, 0, 1, 0);
		}
		{ // No room; a dropped window makes room again; a thread that holds the lock costs the count, not time.
			CounterChecks c;
			for (uint32_t i = 0; i < 14; i++) {
				c.Put(At + i * 8u);
				c.cache.CardWrites(g_memory.Address(At + i * 8u), now);
			}
			for (uint32_t round = 0; round < 3; round++) {
				OldTables::Lane lane;
				for (uint32_t i = 0; i < 14; i++) {
					c.Use(At + i * 8u, &lane);
				}
				lane.Clear();
			}
			c.Frames(70);
			c.Expect("dropped windows", 0, 0, 0, 0, 0);
			for (uint32_t i = 0; i < 14; i++) {
				c.Use(At + i * 8u);
			}
			c.Expect("no room", 0, 0, 0, 0, 14u - OldTables::Slots);
			c.cache.DownloadAll();
			c.Frames(1);
			c.Expect("no room", OldTables::Slots, 0, 0, 0, 14u - OldTables::Slots);
			std::thread other([&] {
				const std::lock_guard lock(c.cache.m_old_tables.mutex);
				std::thread([&] {
					c.cache.CardWrites(g_memory.Address(At), now);
					c.Use(At);
				}).join();
			});
			other.join();
			c.Expect("locked", OldTables::Slots, 0, 0, 0, 15u - OldTables::Slots);
			// The counts are those since the last line.
			const auto line = c.cache.m_old_tables.Line();
			if (line.find("old-bytes: registers changed=" + std::to_string(OldTables::Slots) + " same=0 never-arrived=0 unsure=0 not-kept=3 ") != 0) {
				Fail("the log line: " + line);
			}
			c.Expect("behind the line", 0, 0, 0, 0, 0);
		}
		{ // The questions of a frame cost no more than Budget::FrameNs, and all tables have their turn.
			CounterChecks c;
			using Budget = OldTables::Budget;
			c.cache.CardWrites(g_memory.Address(1024), now); // (Holds the page.)
			OldTables::Lane           lane;
			constexpr uint32_t        Tables = 5000;
			std::vector<bool>         asked(Tables);
			uint64_t                  most = 0;
			for (uint32_t frame = 0; frame < 400; frame++) {
				uint64_t looked = 0;
				for (uint32_t i = 0; i < Tables; i++) {
					const std::array<OldTables::Read, 1> read {{{g_memory.Address(i % 8u != 0 ? 8192u + i : 1100u + i % 512u), 2, 0}}};
					const auto                           before = lane.Here().counts[0][OldTables::LookedAt];
					(void)c.cache.LookAtTable(OldTables::Registers, &lane, read);
					if (lane.Here().counts[0][OldTables::LookedAt] != before) {
						looked++;
						asked[i] = true;
					}
				}
				most = std::max(most, looked);
				c.Frames(1);
			}
			const auto never = std::count(asked.begin(), asked.end(), false);
			if (const uint64_t all = uint64_t {lane.Here().counts[0][OldTables::LookedAt]} + lane.TakeSkipped()[0]; all != uint64_t {400} * Tables) {
				Fail("the budget: " + std::to_string(all) + " tables are looked at or not looked at, of " + std::to_string(uint64_t {400} * Tables));
			}
			if (most > static_cast<uint64_t>(Budget::FrameNs / Budget::HintNs) + 1u || most < 100 || never != 0) {
				Fail("the budget: up to " + std::to_string(most) + " tables looked at in a frame, " + std::to_string(never) + " never");
			}
		}
	}
};
#endif

} // namespace Libs::Graphics

int main(int argc, char** argv) {
	using namespace Libs::Graphics;
	if (argc > 3 && std::string_view(argv[argc - 2]) == "hold") {
		g_hold_ms = static_cast<uint32_t>(std::atoi(argv[argc - 1]));
		argc -= 2;
	} else if (argc == 3 && std::string_view(argv[1]) == "hold") {
		g_hold_ms = static_cast<uint32_t>(std::atoi(argv[2]));
		argc = 1;
	}
	const std::string mode = argc > 1 ? argv[1] : "";
	// As the launcher and the title profile set them for players (without KYTY_FORK_FEED: the model has no look-ahead).
	const auto set = [](const char* name, const char* value) {
#if defined(_WIN32)
		_putenv_s(name, value);
#else
		setenv(name, value, 1);
#endif
	};
	set("KYTY_FORK_DRAWS", "3");
	set("KYTY_FORK_WORKERS", "2");
	set("KYTY_FORK_WORKER_PERCENT", "25");
	if (mode != "off" && mode != "trace-off") {
		set("KYTY_FORK_TABLE_CHECK", mode == "as-before" ? "0" : "1");
	}
	if ((mode == "trace" || mode == "trace-off") && argc >= 5) {
		Trace(static_cast<uint32_t>(std::atoi(argv[2])), static_cast<uint32_t>(std::atoi(argv[3])),
		      static_cast<uint32_t>(std::atoi(argv[4])) % Cases, argc > 5 ? static_cast<uint32_t>(std::atoi(argv[5])) : 2u);
		return 0;
	}

	std::array<Totals, Cases> cases;
	for (uint32_t what = 0; what < Cases; what++) {
		for (const uint32_t draws: {26u, 40u, 60u, 300u}) {
			for (uint32_t before = 1; before <= draws; before += draws > 100 ? 23 : 3) {
				for (const uint32_t workers: {1u, 2u}) {
					(void)Compare(OneTable(draws, before, what), workers, false,
					              std::string(CaseNames[what]) + ", " + std::to_string(draws) + " draws, table before draw " +
					                  std::to_string(before),
					              cases[what], Tries, what == StoredBehind);
				}
			}
		}
	}
	Totals random;
	for (uint32_t seed = 0; seed < 300; seed++) {
		std::mt19937 rng(seed);
		(void)Compare(RandomStream(rng), 1u + seed % 2u, seed % 4u >= 2u, "random stream " + std::to_string(seed), random, 1);
	}
	Totals     sum;
	const auto print = [&sum](const char* name, const Totals& t) {
		std::fprintf(stderr, "%-24s %4" PRIu64 " streams, %4" PRIu64 " wrong; forks %4" PRIu64 ", dropped %4" PRIu64 ", worker draws kept %6" PRIu64
		                     ", stops at tables %4" PRIu64 "; %s\n",
		             name, t.streams, t.wrong, t.forks, t.dropped, t.kept, t.stops, t.old.Text().c_str());
		sum.wrong += t.wrong;
		sum.faults += t.faults;
		sum.uncounted += t.uncounted;
		sum.accused += t.accused;
		sum.late += t.late;
		sum.old.Add(t.old);
	};
	for (uint32_t what = 0; what < Cases; what++) {
		print(CaseNames[what], cases[what]);
	}
	print("random", random);
	uint64_t forks = random.forks;
	for (const auto& t: cases) {
		forks += t.forks;
	}
	if (forks == 0) {
		Fail("no stream had a worker");
	}
	if (g_hold_ms != 0) {
		std::fprintf(stderr, "held a worker for %u ms in %u streams\n", g_hold_ms, g_held);
	}
	if (sum.late != 0) {
		std::fprintf(stderr, "in %" PRIu64 " streams this computer held up a worker %u times in a row: how far it gets there is not checked\n", sum.late, Tries);
	}
	if (mode == "as-before") {
		std::fprintf(stderr, "KYTY_FORK_TABLE_CHECK=0: %" PRIu64 " streams wrong, counted: %s\n", sum.wrong, sum.old.Text().c_str());
		return sum.wrong != 0 && sum.old.All() == 0 && g_failed == 0 ? 0 : 1;
	}
	if (mode == "off") {
		std::fprintf(stderr, "without KYTY_FORK_TABLE_CHECK=1: %" PRIu64 " streams wrong, %" PRIu64 " of them not counted; %" PRIu64 " right ones counted as changed\n",
		             sum.wrong, sum.uncounted, sum.accused);
		if (sum.accused != 0) {
			Fail(std::to_string(sum.accused) + " streams have all draws right, and \"changed\" says otherwise");
		}
		if ((sum.wrong == 0 && sum.late == 0) || sum.uncounted != 0) {
			Fail(std::to_string(sum.wrong) + " streams wrong, and nothing tells of " + std::to_string(sum.uncounted) + " of them");
		}
		for (uint32_t what = 0; what < Cases; what++) {
			const auto& t = cases[what];
			if (t.wrong != 0 && (what == Clean || what == Beside || what == Arrived || what == SameBytes || what == Covered || what == Superseded ||
			                     what == ThrownAway || what == ForCompute)) {
				Fail(std::string(CaseNames[what]) + ": wrong draws");
			}
			// One table, and room for it: "changed" or "never-arrived" tells of each wrong stream. (ArrivesBehind can meet the other
			// worker at the lock and be "unsure". CounterChecks has it without threads.)
			if (t.unknown != 0 && what != LongMiddle && what != LongEnd && what != StoredBehind && what != ArrivesBehind) {
				Fail(std::string(CaseNames[what]) + ": " + std::to_string(t.unknown) + " wrong streams are neither \"changed\" nor \"never-arrived\"");
			}
		}
		if (sum.late == 0 && (random.old.changed == 0 || random.old.same == 0 || random.old.never_arrived == 0)) {
			Fail("the random streams did not reach all counts");
		}
		ExactChecks(Unchecked);
#ifdef FORK_TABLES_COUNTED
		CounterChecks::Run();
#endif
		std::fprintf(stderr, g_failed == 0 ? "fork_tables off: ok\n" : "fork_tables off: failed\n");
		return g_failed == 0 ? 0 : 1;
	}
	if (sum.wrong != 0) {
		Fail(std::to_string(sum.wrong) + " streams end with other draws or registers than without workers");
	}
	if (sum.faults != 0) {
		Fail("a worker read a held page at its address " + std::to_string(sum.faults) + " times");
	}
	if (sum.old.changed + sum.old.same + sum.old.NotKnown() != 0) {
		Fail("the workers stop at such tables, and some were counted as used: " + sum.old.Text());
	}
	ExactChecks(Checked);
	for (uint32_t what = 0; what < Cases; what++) {
		// A table that a worker can read costs it nothing; one it cannot read is really met.
		if (!Stops(what) && (cases[what].stops != 0 || (cases[what].kept != cases[Clean].kept && cases[what].late + cases[Clean].late == 0))) {
			Fail(std::string(CaseNames[what]) + ": the workers stop at a table they can read");
		}
		if (Stops(what) && cases[what].stops == 0 && cases[what].late == 0) {
			Fail(std::string(CaseNames[what]) + ": no worker stopped");
		}
	}
	if (sum.late == 0 && (random.kept == 0 || random.stops == 0)) {
		Fail("the random streams did not reach the case");
	}
	if (g_failed != 0) {
		return 1;
	}
	std::fprintf(stderr, "fork_tables: ok\n");
	return 0;
}
