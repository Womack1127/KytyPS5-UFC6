// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_RUNS_H
#define GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_RUNS_H

#include "graphics/guest_gpu/command_processor/forkGains.h"
#include "graphics/guest_gpu/pm4.h"

#include <algorithm>
#include <array>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <span>
#include <string>
#include <utility>

// The runs of draws Multi-thread rendering (KYTY_FORK_DRAWS, DrawForker) can share out, and the counters
// behind the log's "fork-runs:" line. No state but its own and no engine headers, so tests/ForkRunsTests.cpp
// feeds it made-up packets.
namespace Libs::Graphics {

class ForkRuns {
public:
	enum class Kind : uint8_t { End, Skip, Register, RegisterIndirect, State, Draw };
	struct Packet {
		Kind     kind = Kind::End;
		uint32_t dw   = 0;
	};
	struct Run {
		uint32_t end   = 0; // Offset of the first packet that is not part of the run.
		uint32_t draws = 0;
	};
	// KYTY_FORK_MORE_PACKETS=<1..3> (off by default), set once by the DrawForker before its workers start: two packets
	// that Classify was written to let through but looks for under the wrong opcode, so that they end each run.
	// 1: the indexed draw with object ids (0xc0073a00, packet 0x3a), as another draw of the run; 2: ACQUIRE_MEM in its
	// native form (0xc0055800), as its form in a NOP is; 3: both.
	static inline uint32_t s_more = 0;
	// The packets runs are made of: ProcessPm4 shows these to ForkAfterDraw; all other draws are counted apart.
	[[nodiscard]] static bool RunDraw(uint32_t opcode) noexcept {
		return opcode == Pm4::IT_DRAW_INDEX_2 || opcode == Pm4::IT_DRAW_INDEX_OFFSET_2 ||
		       (opcode == Pm4::IT_DISPATCH_DRAW_PREAMBLE && (s_more & 1u) != 0);
	}
	// The longest run handed over at once (the present thread waits for the render lock meanwhile).
	static constexpr uint32_t MaxDraws = 256;

	// As ProcessPm4 and the handlers treat the packets. Whatever is not listed ends a run.
	[[nodiscard]] static Packet Classify(const uint32_t* packet, uint32_t remaining) noexcept {
		const auto header = packet[0];
		if (header == 0x80000000u || Pm4::PacketSizeDw(header) == 1u) {
			return {Kind::Skip, 1};
		}
		const auto dw = KYTY_PM4_LEN(header);
		// Predicated packets may be skipped; other packet types and broken lengths are not ours.
		if ((header >> 30u) != 3u || remaining < 2 || dw > remaining || (header & 1u) != 0) {
			return {};
		}
		switch ((header >> 8u) & 0xffu) {
			case Pm4::IT_SET_CONTEXT_REG:
			case Pm4::IT_SET_SH_REG:
			case Pm4::IT_SET_UCONFIG_REG:
			case Pm4::IT_SET_UCONFIG_REG_INDEX: return {Kind::Register, dw};
			case Pm4::IT_SET_CONTEXT_REG_INDIRECT:
			case Pm4::IT_SET_SH_REG_INDIRECT:
			case Pm4::IT_SET_UCONFIG_REG_INDIRECT: return dw == 5u ? Packet {Kind::RegisterIndirect, dw} : Packet {};
			case Pm4::IT_INDEX_TYPE: return header == 0xC0002A00u ? Packet {Kind::State, dw} : Packet {};
			case Pm4::IT_INDEX_BUFFER_SIZE: return header == 0xc0001300u ? Packet {Kind::State, dw} : Packet {};
			case Pm4::IT_INDEX_BASE: return header == 0xc0012600u ? Packet {Kind::State, dw} : Packet {};
			case Pm4::IT_NUM_INSTANCES: return header == 0xc0002f00u ? Packet {Kind::State, dw} : Packet {};
			case Pm4::IT_NOP: {
				const auto r = KYTY_PM4_R(header);
				if (r == Pm4::R_ZERO) {
					if ((packet[1] & 0xffff0000u) != 0x68750000u) {
						return {Kind::Skip, dw};
					}
					// User data markers (see CpOpMarker); the flip markers end a run.
					const auto id = packet[1] & 0xfffu;
					return id == 0x4u || id == 0xdu ? Packet {Kind::State, dw}
					       : id == 0x0u             ? Packet {Kind::Skip, dw}
					                                : Packet {};
				}
				// Debug markers, and ACQUIRE_MEM, which only ends a compute chain (none is open
				// between two draws of a pass).
				if (r == Pm4::R_PUSH_MARKER || r == Pm4::R_POP_MARKER ||
				    (r == Pm4::R_ACQUIRE_MEM && (header == 0xC0055800u || header == 0xc0061050u))) {
					return {Kind::Skip, dw};
				}
				return {};
			}
			case Pm4::IT_EVENT_WRITE:
				// The event types TriggerEvent ignores (it only ends a compute chain for them).
				switch (packet[1] & 0x3fu) {
					case 0x0d:
					case 0x0e:
					case 0x12:
					case 0x17:
					case 0x18:
					case 0x19:
					case 0x1a:
					case 0x1b:
					case 0x38:
					case 0x3a: return {Kind::Skip, dw};
					default: return {};
				}
			case Pm4::IT_DRAW_INDEX_2:
				return header == 0xc0073a00u || header == 0xc0042700u ? Packet {Kind::Draw, dw} : Packet {};
			case Pm4::IT_DRAW_INDEX_OFFSET_2: return {Kind::Draw, dw};
			case Pm4::IT_DISPATCH_DRAW_PREAMBLE:
				return (s_more & 1u) != 0 && header == 0xc0073a00u ? Packet {Kind::Draw, dw} : Packet {};
			case Pm4::IT_ACQUIRE_MEM:
				return (s_more & 2u) != 0 && header == 0xc0055800u ? Packet {Kind::Skip, dw} : Packet {};
			default: return {};
		}
	}

	[[nodiscard]] static Run Scan(std::span<const uint32_t> commands, uint32_t offset) noexcept {
		Run        run;
		const auto total = static_cast<uint32_t>(commands.size());
		while (offset < total && run.draws < MaxDraws) {
			const auto packet = Classify(commands.data() + offset, total - offset);
			if (packet.kind == Kind::End) {
				run.end = offset;
				return run;
			}
			run.draws += packet.kind == Kind::Draw ? 1u : 0u;
			offset += packet.dw;
		}
		run.end = offset;
		return run;
	}

	// How many of the `draws` that follow the one just done the workers are given (DrawForker::MaybeFork
	// splits a run this way when nothing else speaks against it).
	[[nodiscard]] static uint32_t Share(uint32_t draws, uint32_t min_draws, uint32_t percent, uint32_t max_workers,
	                                    bool concurrent) noexcept {
		return ForkGains::Today(draws, {.min_draws = min_draws, .percent = percent, .workers = max_workers, .concurrent = concurrent});
	}

	// What stands behind a run. Names: EndNames, in the log and in ufc6/lab/tools/forkread/forkread.py.
	enum class End : uint8_t {
		Dispatch, DispatchIndirect,
		CsFlush, GsFlush, PsFlush, CbDbFlush, CbFlush, DbFlush, DbMetaFlush, CbMetaFlush, OcclusionQuery,
		EventEop, EventEos, ReleaseMem, AcquireMem,
		DrawAuto, DrawMultiInstanced, DrawIndirect, DrawIndexIndirect, DrawIndirectMulti, DrawIndexIndirectMulti,
		SetBase, ClearState, ContextState, Reset,
		WriteData, CopyData, DmaData, LodStats, WriteConstRam, DumpConstRam,
		WaitReg, WaitReg64, WaitCe, WaitDe, CountCe, CountDe, WaitFlip, PfpSync, Rewind,
		IndirectBuffer, CondExec, SetPredication, Predicated,
		Flip, FlipMarker, UnknownMarker, Pssr,
		EndOfSubmission, EndOfBuffer,
		UnknownPacket,
		Count
	};
	static constexpr std::array<const char*, static_cast<size_t>(End::Count)> EndNames {
	    "dispatch", "dispatch-indirect",
	    "cs-flush", "gs-flush", "ps-flush", "cbdb-flush", "cb-flush", "db-flush", "db-meta-flush", "cb-meta-flush",
	    "occlusion-query",
	    "event-eop", "event-eos", "release-mem", "acquire-mem",
	    "draw-auto", "draw-multi-instanced", "draw-indirect", "draw-index-indirect", "draw-indirect-multi",
	    "draw-index-indirect-multi",
	    "set-base", "clear-state", "context-state", "reset",
	    "write-data", "copy-data", "dma-data", "lod-stats", "write-const-ram", "dump-const-ram",
	    "wait-reg", "wait-reg-64", "wait-ce", "wait-de", "count-ce", "count-de", "wait-flip", "pfp-sync", "rewind",
	    "indirect-buffer", "cond-exec", "set-predication", "predicated",
	    "flip", "flip-marker", "unknown-marker", "pssr",
	    "end-of-submission", "end-of-buffer",
	    "unknown-packet"};

	// The kind of a packet that ends a run (Classify: Kind::End). UnknownPacket: the engine stops on all of them (no
	// handler, a form the handler does not take, a broken length), so no log line should ever name it.
	[[nodiscard]] static constexpr End EndOf(const uint32_t* packet, uint32_t remaining) noexcept {
		const auto header = packet[0];
		if ((header >> 30u) != 3u || remaining < 2 || KYTY_PM4_LEN(header) > remaining) {
			return End::UnknownPacket;
		}
		if ((header & 1u) != 0) {
			return End::Predicated;
		}
		switch ((header >> 8u) & 0xffu) {
			case Pm4::IT_DISPATCH_DIRECT: return End::Dispatch;
			case Pm4::IT_DISPATCH_INDIRECT: return End::DispatchIndirect;
			case Pm4::IT_EVENT_WRITE:
				// As CommandProcessor::TriggerEvent names them.
				switch (packet[1] & 0x3fu) {
					case 0x07: return End::CsFlush;
					case 0x0f: return End::GsFlush;
					case 0x10: return End::PsFlush;
					case 0x16: return End::CbDbFlush;
					case 0x31: return End::CbFlush;
					case 0x2a: return End::DbFlush;
					case 0x2c: return End::DbMetaFlush;
					case 0x2e: return End::CbMetaFlush;
					case 0x39: return End::OcclusionQuery;
					default: return End::UnknownPacket;
				}
			case Pm4::IT_EVENT_WRITE_EOP: return End::EventEop;
			case Pm4::IT_EVENT_WRITE_EOS: return End::EventEos;
			case Pm4::IT_ACQUIRE_MEM: return End::AcquireMem;
			case Pm4::IT_DRAW_INDEX_AUTO: return End::DrawAuto;
			case Pm4::IT_DISPATCH_DRAW_PREAMBLE: return End::DrawMultiInstanced;
			case Pm4::IT_DRAW_INDIRECT: return End::DrawIndirect;
			case Pm4::IT_DRAW_INDEX_INDIRECT: return End::DrawIndexIndirect;
			case Pm4::IT_DRAW_INDIRECT_MULTI: return End::DrawIndirectMulti;
			case Pm4::IT_DRAW_INDEX_INDIRECT_MULTI: return End::DrawIndexIndirectMulti;
			case Pm4::IT_SET_BASE: return End::SetBase;
			case Pm4::IT_CLEAR_STATE: return End::ClearState;
			case Pm4::IT_WRITE_DATA: return End::WriteData;
			case Pm4::IT_COPY_DATA: return End::CopyData;
			case Pm4::IT_DMA_DATA: return End::DmaData;
			case Pm4::IT_GET_LOD_STATS: return End::LodStats;
			case Pm4::IT_WRITE_CONST_RAM: return End::WriteConstRam;
			case Pm4::IT_DUMP_CONST_RAM: return End::DumpConstRam;
			case Pm4::IT_WAIT_REG_MEM: return End::WaitReg;
			case Pm4::IT_WAIT_REG_MEM_64: return End::WaitReg64;
			case Pm4::IT_WAIT_ON_CE_COUNTER: return End::WaitCe;
			case Pm4::IT_WAIT_ON_DE_COUNTER_DIFF: return End::WaitDe;
			case Pm4::IT_INCREMENT_CE_COUNTER: return End::CountCe;
			case Pm4::IT_INCREMENT_DE_COUNTER: return End::CountDe;
			case Pm4::IT_PFP_SYNC_ME: return End::PfpSync;
			case Pm4::IT_REWIND: return End::Rewind;
			case Pm4::IT_INDIRECT_BUFFER: return End::IndirectBuffer;
			case Pm4::IT_COND_EXEC: return End::CondExec;
			case Pm4::IT_SET_PREDICATION: return End::SetPredication;
			case Pm4::IT_NOP:
				switch (KYTY_PM4_R(header)) {
					case Pm4::R_ZERO:
						switch (packet[1] & 0xfffu) {
							case 0x777:
							case 0x778:
							case 0x781: return End::FlipMarker;
							default: return End::UnknownMarker;
						}
					case Pm4::R_DISPATCH_RESET: return End::Reset;
					case Pm4::R_WAIT_FLIP_DONE: return End::WaitFlip;
					case Pm4::R_ACQUIRE_MEM: return End::AcquireMem;
					case Pm4::R_FLIP: return End::Flip;
					case Pm4::R_RELEASE_MEM: return End::ReleaseMem;
					case Pm4::R_CONTEXT_STATE: return End::ContextState;
					case Pm4::R_PSSR: return End::Pssr;
					default: return End::UnknownPacket;
				}
			default: return End::UnknownPacket;
		}
	}

	// The same in the words of the "gt-fork: " line.
	[[nodiscard]] static constexpr ForkGains::Ender EnderOf(End end) noexcept {
		switch (end) {
			case End::EventEop:
			case End::EventEos:
			case End::ReleaseMem: return ForkGains::Label;
			case End::CsFlush:
			case End::GsFlush:
			case End::PsFlush:
			case End::CbDbFlush:
			case End::CbFlush:
			case End::DbFlush:
			case End::DbMetaFlush:
			case End::CbMetaFlush:
			case End::AcquireMem:
			case End::PfpSync: return ForkGains::Flush;
			case End::Dispatch:
			case End::DispatchIndirect: return ForkGains::Compute;
			case End::DrawAuto:
			case End::DrawMultiInstanced:
			case End::DrawIndirect:
			case End::DrawIndexIndirect:
			case End::DrawIndirectMulti:
			case End::DrawIndexIndirectMulti: return ForkGains::OtherDraws;
			case End::WaitReg:
			case End::WaitReg64:
			case End::WaitCe:
			case End::WaitDe:
			case End::CountCe:
			case End::CountDe:
			case End::Rewind: return ForkGains::Wait;
			case End::WriteData:
			case End::CopyData:
			case End::DmaData:
			case End::LodStats:
			case End::WriteConstRam:
			case End::DumpConstRam: return ForkGains::Write;
			case End::IndirectBuffer:
			case End::CondExec:
			case End::EndOfBuffer: return ForkGains::NextBuffer;
			case End::OcclusionQuery:
			case End::SetBase:
			case End::ClearState:
			case End::ContextState:
			case End::Reset:
			case End::SetPredication:
			case End::Predicated:
			case End::UnknownMarker: return ForkGains::State;
			case End::WaitFlip:
			case End::Flip:
			case End::FlipMarker:
			case End::Pssr:
			case End::EndOfSubmission:
			case End::UnknownPacket:
			case End::Count: break;
		}
		return ForkGains::Rest;
	}

	// ---- The counters. Only the GPU thread touches them, and it never looks ahead for them: a run is the draws done
	// (its own and the workers' that stand) until this thread itself meets the packet that ends it.
	static constexpr std::array<const char*, 6> BucketNames {"1", "2-7", "8-23", "24-31", "32-63", "64+"};
	[[nodiscard]] static uint32_t Bucket(uint32_t draws) noexcept {
		return draws < 2 ? 0u : draws < 8 ? 1u : draws < 24 ? 2u : draws < 32 ? 3u : draws < 64 ? 4u : 5u;
	}
	struct Pair {
		uint64_t runs  = 0;
		uint64_t draws = 0;
	};
	// Whole runs only: a run belongs to the interval it ends in, with all of its draws.
	struct Counters {
		uint64_t kept        = 0; // Draws in runs done by workers.
		uint64_t long_draws  = 0; // Draws of the runs in which a look of the forker found enough draws ahead.
		uint64_t long_missed = 0; // Draws of the other runs that are longer than the shortest one it forks.
		uint64_t could_fork  = 0; // What the workers would have been given of long_draws, had each look opened a fork.
		std::array<Pair, BucketNames.size()>                  buckets {};
		std::array<Pair, static_cast<size_t>(End::Count)>     ends {};  // Runs; draws of the short ones.
		std::array<uint64_t, static_cast<size_t>(End::Count)> other {}; // Draws of the other kinds, by their End.
	};

	explicit ForkRuns(uint32_t min_draws = 24) noexcept: m_min_draws(min_draws) {}

	// The GPU thread did a draw of a kind that runs are made of.
	void Draw() noexcept { m_draws++; }
	// Whether such a packet has to be shown. (m_joining: only with Watch.)
	[[nodiscard]] bool     Open() const noexcept { return (m_draws | m_joining) != 0; }
	[[nodiscard]] uint32_t Done() const noexcept { return m_draws; } // The open run's draws.
	// KYTY_GT_WHERE: the ends of runs are for the "gt-fork: " line, too, from now on.
	void                     Watch(ForkGains* gains) noexcept { m_gains = gains; }
	[[nodiscard]] ForkGains* Gains() const noexcept { return m_gains; }
	[[nodiscard]] static constexpr bool HarmlessEvent(uint32_t body) noexcept { return ((HarmlessEvents >> (body & 0x3fu)) & 1u) != 0; }
	// A run is open, and this thread meets a packet that can end it. (Never one that cannot: registers, index and
	// instance state, plain NOPs, push and pop markers, the harmless events; see pm4Dispatch.cpp.)
	void Next(const uint32_t* packet, uint32_t remaining) noexcept {
		if (m_draws == 0) { // (Only with Watch.)
			Passes(packet, remaining);
			return;
		}
		// (Only these two have forms that end a run and forms that do not; and those of KYTY_FORK_MORE_PACKETS.)
		const auto opcode = (packet[0] >> 8u) & 0xffu;
		if ((opcode == Pm4::IT_NOP || opcode == Pm4::IT_EVENT_WRITE || s_more != 0) && Classify(packet, remaining).kind != Kind::End) {
			return;
		}
		Close(EndOf(packet, remaining));
	}
	void BufferEnds(bool nested) noexcept { Close(nested ? End::EndOfBuffer : End::EndOfSubmission); }
	// The forker looked ahead, for itself, and found `draws` behind the draw just done; `share`: see Share. Draws
	// that an earlier look at the run found already are not counted again.
	void Looked(uint32_t draws, uint32_t share) noexcept {
		if (m_gains != nullptr && m_first == 0) [[unlikely]] {
			m_first = m_draws;
		}
		const auto from = std::max(m_draws, m_looked);
		const auto to   = m_draws + draws;
		if (share != 0) {
			m_enough = true;
			m_could += to > from ? static_cast<uint32_t>(uint64_t {share} * (to - from) / draws) : 0u;
		}
		m_looked = std::max(m_looked, to);
	}
	// Workers did `draws` of the run's next draws, and they stand.
	void Joined(uint32_t draws) noexcept {
		m_draws += draws;
		m_kept += draws;
	}
	// A draw of another kind. (It ended the run in front of it: Next.)
	void OtherDraw(uint32_t opcode) noexcept {
		const std::array<uint32_t, 2> packet {0xc0000000u | (opcode << 8u), 0u};
		m_counters.other[static_cast<size_t>(EndOf(packet.data(), 2))]++;
		if (m_gains != nullptr) [[unlikely]] {
			m_gains->OtherDraw();
			m_joining = 1u;
		}
	}

	[[nodiscard]] const Counters& Get() const noexcept { return m_counters; }
	void                          Reset() noexcept { m_counters = {}; } // (An open run stays open.)

	struct Interval {
		double   seconds    = 0;
		uint64_t frames     = 0;
		uint64_t thrown     = 0; // Draws done by workers and thrown away (the GPU thread did them again).
		// Why looks at a run opened no fork; empty when the "fork-draws:" line in front has them.
		std::span<const std::pair<const char*, uint64_t>> skips;
		bool     tail_fix   = true; // KYTY_FORK_TAIL_FIX: named only when it is off.
	};
	// The log line, with its line end.
	[[nodiscard]] static std::string Line(const Counters& c, const Interval& interval, uint32_t min_draws) {
		std::string line;
		char        text[160];
		const auto  add = [&](const char* format, auto... values) {
			std::snprintf(text, sizeof(text), format, values...);
			line += text;
		};
		uint64_t draws = 0;
		for (const auto other: c.other) {
			draws += other;
		}
		for (const auto& bucket: c.buckets) {
			draws += bucket.draws;
		}
		add("fork-runs: s=%.1f frames=%" PRIu64 " draws=%" PRIu64, interval.seconds, interval.frames,
		    draws);
		add(" gpu-thread=%" PRIu64 " workers-kept=%" PRIu64 " thrown-away=%" PRIu64, draws - c.kept, c.kept, interval.thrown);
		add(" | min-run=%u long-enough=%" PRIu64 " long-missed=%" PRIu64 " could-fork=%" PRIu64 " | not-forkable:",
		    min_draws + 1u, c.long_draws, c.long_missed, c.could_fork);
		for (size_t i = 0; i < c.other.size(); i++) {
			if (c.other[i] != 0) {
				add(" %s=%" PRIu64, EndNames[i], c.other[i]);
			}
		}
		line += " | runs(count/draws):";
		for (size_t i = 0; i < c.buckets.size(); i++) {
			add(" %s=%" PRIu64 "/%" PRIu64, BucketNames[i], c.buckets[i].runs, c.buckets[i].draws);
		}
		line += " | ended-by(runs/draws-in-short-runs):";
		for (size_t i = 0; i < c.ends.size(); i++) {
			if (c.ends[i].runs != 0) {
				add(" %s=%" PRIu64 "/%" PRIu64, EndNames[i], c.ends[i].runs, c.ends[i].draws);
			}
		}
		if (!interval.skips.empty()) {
			line += " | not-forked(looks):";
			for (const auto& [reason, count]: interval.skips) {
				if (reason != nullptr) {
					add(" %s=%" PRIu64, reason, count);
				}
			}
		}
		line += interval.tail_fix ? " | end\n" : " | tail-fix=0 | end\n";
		return line;
	}

private:
	// The event types Classify lets a run hold.
	static constexpr uint64_t HarmlessEvents = [] {
		uint64_t mask = 0;
		for (const auto event: {0x0du, 0x0eu, 0x12u, 0x17u, 0x18u, 0x19u, 0x1au, 0x1bu, 0x38u, 0x3au}) {
			mask |= uint64_t {1} << event;
		}
		return mask;
	}();

	// Watch: no run is open, but this packet can end what runs would be together. There are many of them (most compute steps are such), so for most
	// packets its kind comes out of a table.
	void Passes(const uint32_t* packet, uint32_t remaining) noexcept {
		static constexpr auto Kinds = [] {
			std::array<uint8_t, 256> kinds {};
			for (uint32_t opcode = 0; opcode < kinds.size(); opcode++) {
				const std::array<uint32_t, 2> form {0xc0000000u | (opcode << 8u), 0u};
				kinds[opcode] = opcode == Pm4::IT_NOP ? Forms : static_cast<uint8_t>(EnderOf(EndOf(form.data(), 2)));
			}
			return kinds;
		}();
		static constexpr auto EventKinds = [] {
			std::array<uint8_t, 64> kinds {};
			for (uint32_t event = 0; event < kinds.size(); event++) {
				const std::array<uint32_t, 2> form {0xc0000000u | (Pm4::IT_EVENT_WRITE << 8u), event};
				kinds[event] = HarmlessEvent(event) ? Forms : static_cast<uint8_t>(EnderOf(EndOf(form.data(), 2)));
			}
			return kinds;
		}();
		const auto opcode = (packet[0] >> 8u) & 0xffu;
		auto       kind   = opcode == Pm4::IT_EVENT_WRITE ? EventKinds[packet[1] & 0x3fu] : Kinds[opcode];
		if (kind == Forms || s_more != 0 || (packet[0] & 1u) != 0) [[unlikely]] {
			if (Classify(packet, remaining).kind != Kind::End) {
				return;
			}
			kind = static_cast<uint8_t>(EnderOf(EndOf(packet, remaining)));
		}
		m_gains->Between(static_cast<ForkGains::Ender>(kind));
		m_joining = m_gains->Joining() ? 1u : 0u;
	}
	static constexpr uint8_t Forms = 0xff; // Some forms end a run and some do not.

	void Close(End end) noexcept {
		if (m_gains != nullptr) [[unlikely]] {
			if (m_draws != 0) {
				m_gains->RunEnds(m_draws, m_first, EnderOf(end));
			} else {
				m_gains->Between(EnderOf(end));
			}
			m_joining = m_gains->Joining() ? 1u : 0u;
			m_first   = 0;
			if (m_draws == 0) {
				return;
			}
		}
		auto& bucket = m_counters.buckets[Bucket(m_draws)];
		bucket.runs++;
		bucket.draws += m_draws;
		auto& ended = m_counters.ends[static_cast<size_t>(end)];
		ended.runs++;
		(m_enough ? m_counters.long_draws : m_draws > m_min_draws ? m_counters.long_missed : ended.draws) += m_draws;
		m_counters.could_fork += m_could;
		m_counters.kept += m_kept;
		m_draws = m_kept = m_looked = m_could = 0;
		m_enough = false;
	}

	// The open run.
	uint32_t       m_draws  = 0; // Done so far; 0: none is open.
	uint32_t       m_kept   = 0; // Of those, by workers.
	uint32_t       m_looked = 0; // Its draws up to here are in m_could.
	uint32_t       m_could  = 0;
	bool           m_enough = false;
	// Watch only:
	uint32_t       m_joining = 0; // 1: no run may be open, but what comes now can join runs (ForkGains::Between).
	uint32_t       m_first   = 0; // The open run's draws at the first look, 0: none yet.
	ForkGains*     m_gains   = nullptr;
	const uint32_t m_min_draws;
	Counters       m_counters;
};

} // namespace Libs::Graphics

#endif // GRAPHICS_GUEST_GPU_COMMAND_PROCESSOR_FORK_RUNS_H
