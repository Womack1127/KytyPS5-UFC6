// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "fork-runs:" line (ForkRuns): every packet that ends a run and every one that does not, the arithmetic of the
// counters, and the line's text. And the "gt-fork:" and "gt-fork2:" lines (ForkGains): what the draw workers would be given if ...,
// against numbers worked out by hand and against a slow model. (The engine's calls of both are run by ForkHooksTests.cpp.)
// With "sample" as the only argument it prints the lines of a made-up fight (forkread.py's test input), with "gains" two pairs of "gt-fork:" and
// "gt-fork2:" lines of one (forkwhat.py's: ufc6/lab/tools/testdata/gt-fork.txt). With "words" and the engine's
// source folder: whether every reason that the engine gives for stopping the workers has a name of its own in the "gt-fork2:" line.
#include "graphics/guest_gpu/command_processor/forkRuns.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <numeric>
#include <regex>
#include <set>
#include <cstring>
#include <initializer_list>
#include <random>
#include <vector>

using Libs::Graphics::ForkGains;
using Libs::Graphics::ForkRuns;
using Libs::Graphics::SkippedDraws;
using End   = ForkRuns::End;
using Words = std::vector<uint32_t>;
namespace Pm4 = Libs::Graphics::Pm4;

namespace {

void Check(bool condition, const char* text, uint64_t got = 0, uint64_t want = 0) {
	if (!condition) {
		std::fprintf(stderr, "ForkRunsTests: %s (got %llu, want %llu)\n", text, static_cast<unsigned long long>(got),
		             static_cast<unsigned long long>(want));
		std::fflush(stderr);
		std::_Exit(1);
	}
}
void Same(uint64_t got, uint64_t want, const char* text) { Check(got == want, text, got, want); }

void Put(Words& w, uint32_t header, std::initializer_list<uint32_t> body = {}) {
	w.push_back(header);
	w.insert(w.end(), body);
	w.resize(w.size() + KYTY_PM4_LEN(header) - 1u - body.size(), 0u);
}
constexpr uint32_t Op(uint32_t len, uint32_t op, uint32_t r = 0) { return KYTY_PM4(len, op, r); }

void PutDraw(Words& w) { Put(w, 0xc0042700u); }
void PutOffsetDraw(Words& w) { Put(w, 0xc0033500u); }

// Every packet a run may hold beside its draws.
const std::vector<Words> Inside = [] {
	std::vector<Words> all;
	const auto         one = [&all](uint32_t header, std::initializer_list<uint32_t> body = {}) { Put(all.emplace_back(), header, body); };
	all.push_back({0x80000000u});
	all.push_back({0xffff1000u});
	one(Op(3, Pm4::IT_SET_CONTEXT_REG));
	one(Op(7, Pm4::IT_SET_SH_REG));
	one(Op(3, Pm4::IT_SET_UCONFIG_REG));
	one(Op(3, Pm4::IT_SET_UCONFIG_REG_INDEX));
	one(Op(5, Pm4::IT_SET_CONTEXT_REG_INDIRECT));
	one(Op(5, Pm4::IT_SET_SH_REG_INDIRECT));
	one(Op(5, Pm4::IT_SET_UCONFIG_REG_INDIRECT));
	one(0xc0002a00u);
	one(0xc0001300u);
	one(0xc0012600u);
	one(0xc0002f00u);
	one(Op(4, Pm4::IT_NOP), {0x1234u});
	for (const uint32_t id: {0x0u, 0x4u, 0xdu}) {
		one(Op(4, Pm4::IT_NOP), {0x68750000u | id});
	}
	one(Op(6, Pm4::IT_NOP, Pm4::R_PUSH_MARKER));
	one(Op(2, Pm4::IT_NOP, Pm4::R_POP_MARKER));
	one(0xc0061050u);
	for (const uint32_t event: {0x0du, 0x0eu, 0x12u, 0x17u, 0x18u, 0x19u, 0x1au, 0x1bu, 0x38u, 0x3au}) {
		one(Op(2, Pm4::IT_EVENT_WRITE), {event});
	}
	return all;
}();

struct Ender {
	End   end;
	Words packet;
};
// Every packet that ends a run. (EndOfSubmission and EndOfBuffer are no packets.)
const std::vector<Ender> Enders = [] {
	std::vector<Ender> all;
	const auto         one = [&all](End end, uint32_t header, std::initializer_list<uint32_t> body = {}) {
        all.push_back({end, {}});
        Put(all.back().packet, header, body);
	};
	one(End::Dispatch, Op(5, Pm4::IT_DISPATCH_DIRECT));
	one(End::DispatchIndirect, Op(3, Pm4::IT_DISPATCH_INDIRECT));
	one(End::DispatchIndirect, Op(4, Pm4::IT_DISPATCH_INDIRECT));
	const std::pair<End, uint32_t> events[] = {
	    {End::CsFlush, 0x07},     {End::GsFlush, 0x0f},     {End::PsFlush, 0x10},        {End::CbDbFlush, 0x16},
	    {End::CbFlush, 0x31},     {End::DbFlush, 0x2a},     {End::DbMetaFlush, 0x2c},    {End::CbMetaFlush, 0x2e}};
	for (const auto& [end, event]: events) {
		one(end, Op(2, Pm4::IT_EVENT_WRITE), {event | 0x700u});
	}
	one(End::OcclusionQuery, Op(4, Pm4::IT_EVENT_WRITE), {0x139u});
	one(End::EventEop, 0xc0044700u);
	one(End::EventEos, 0xc0034802u);
	one(End::ReleaseMem, 0xc0061060u);
	one(End::AcquireMem, 0xc0055800u);
	one(End::DrawAuto, 0xc0012d00u);
	one(End::DrawMultiInstanced, 0xc0073a00u);
	one(End::DrawIndirect, 0xc0032400u);
	one(End::DrawIndexIndirect, 0xc0032500u);
	one(End::DrawIndirectMulti, 0xc0082c00u);
	one(End::DrawIndexIndirectMulti, 0xc0083800u);
	one(End::SetBase, Op(4, Pm4::IT_SET_BASE), {1u});
	one(End::ClearState, 0xc0001200u);
	one(End::ContextState, Op(3, Pm4::IT_NOP, Pm4::R_CONTEXT_STATE));
	one(End::Reset, Op(2, Pm4::IT_NOP, Pm4::R_DISPATCH_RESET));
	one(End::WriteData, Op(5, Pm4::IT_WRITE_DATA));
	one(End::CopyData, Op(6, Pm4::IT_COPY_DATA));
	one(End::DmaData, Op(7, Pm4::IT_DMA_DATA));
	one(End::LodStats, Op(5, Pm4::IT_GET_LOD_STATS));
	one(End::WriteConstRam, Op(4, Pm4::IT_WRITE_CONST_RAM));
	one(End::DumpConstRam, Op(5, Pm4::IT_DUMP_CONST_RAM));
	one(End::WaitReg, Op(7, Pm4::IT_WAIT_REG_MEM));
	one(End::WaitReg64, Op(9, Pm4::IT_WAIT_REG_MEM_64));
	one(End::WaitCe, Op(2, Pm4::IT_WAIT_ON_CE_COUNTER));
	one(End::WaitDe, Op(2, Pm4::IT_WAIT_ON_DE_COUNTER_DIFF));
	one(End::CountCe, Op(2, Pm4::IT_INCREMENT_CE_COUNTER));
	one(End::CountDe, Op(2, Pm4::IT_INCREMENT_DE_COUNTER));
	one(End::WaitFlip, 0xc0051018u);
	one(End::PfpSync, 0xc0004200u);
	one(End::Rewind, 0xc0005900u);
	one(End::IndirectBuffer, Op(4, Pm4::IT_INDIRECT_BUFFER));
	one(End::CondExec, Op(5, Pm4::IT_COND_EXEC));
	one(End::SetPredication, Op(4, Pm4::IT_SET_PREDICATION));
	one(End::Predicated, 0xc0042701u);
	one(End::Predicated, Op(5, Pm4::IT_DISPATCH_DIRECT) | 1u);
	one(End::Flip, 0xc004105cu);
	one(End::FlipMarker, Op(6, Pm4::IT_NOP), {0x68750777u});
	one(End::FlipMarker, Op(6, Pm4::IT_NOP), {0x68750778u});
	one(End::FlipMarker, Op(8, Pm4::IT_NOP), {0x68750781u});
	one(End::UnknownMarker, Op(4, Pm4::IT_NOP), {0x68750010u});
	one(End::Pssr, Op(20, Pm4::IT_NOP, Pm4::R_PSSR));
	// The engine stops on these.
	one(End::UnknownPacket, 0x00010000u); // a type 0 packet
	one(End::UnknownPacket, Op(3, Pm4::IT_SET_CONFIG_REG));
	one(End::UnknownPacket, Op(3, Pm4::IT_NOP, Pm4::R_DRAW_RESET));
	one(End::UnknownPacket, Op(2, Pm4::IT_EVENT_WRITE), {0x3fu});
	return all;
}();

// The GPU thread's loop, the counters' part of it: nobody forks.
void Play(ForkRuns& runs, const Words& words, bool nested = false) {
	const auto total = static_cast<uint32_t>(words.size());
	for (uint32_t offset = 0; offset < total;) {
		const auto* packet = words.data() + offset;
		if (packet[0] == 0x80000000u || Pm4::PacketSizeDw(packet[0]) == 1u) {
			offset++;
			continue;
		}
		if (runs.Open() && ForkRuns::Classify(packet, total - offset).kind == ForkRuns::Kind::End) {
			runs.Next(packet, total - offset);
		}
		const auto opcode = (packet[0] >> 8u) & 0xffu;
		offset += KYTY_PM4_LEN(packet[0]);
		if ((packet[0] & 1u) != 0) {
			continue; // (Predicated, and skipped.)
		}
		switch (opcode) {
			case Pm4::IT_DRAW_INDEX_2:
			case Pm4::IT_DRAW_INDEX_OFFSET_2: runs.Draw(); break;
			case Pm4::IT_DRAW_INDEX_AUTO:
			case Pm4::IT_DISPATCH_DRAW_PREAMBLE:
			case Pm4::IT_DRAW_INDIRECT:
			case Pm4::IT_DRAW_INDEX_INDIRECT:
			case Pm4::IT_DRAW_INDIRECT_MULTI:
			case Pm4::IT_DRAW_INDEX_INDIRECT_MULTI: runs.OtherDraw(opcode); break;
			default: break;
		}
	}
	if (runs.Open()) {
		runs.BufferEnds(nested);
	}
}

void Append(Words& w, const Words& more) { w.insert(w.end(), more.begin(), more.end()); }

// A run of `length` draws with some packets between them, and what ends it.
void PutRun(Words& w, uint32_t length, std::mt19937& random) {
	for (uint32_t i = 0; i < length; i++) {
		for (auto n = random() % 3u; n != 0; n--) {
			Append(w, Inside[random() % Inside.size()]);
		}
		random() % 4u == 0 ? PutOffsetDraw(w) : PutDraw(w);
	}
	if (random() % 2u == 0) {
		Append(w, Inside[random() % Inside.size()]);
	}
}

void TestPackets() {
	for (const auto& packet: Inside) {
		const auto size = static_cast<uint32_t>(packet.size());
		const auto got  = ForkRuns::Classify(packet.data(), size);
		Check(got.kind != ForkRuns::Kind::End && got.kind != ForkRuns::Kind::Draw && got.dw == size,
		      "a packet that belongs in a run ends it", packet[0]);
	}
	std::array<bool, static_cast<size_t>(End::Count)> seen {};
	for (const auto& ender: Enders) {
		const auto size = static_cast<uint32_t>(ender.packet.size());
		Check(ForkRuns::Classify(ender.packet.data(), size).kind == ForkRuns::Kind::End, "should end a run", ender.packet[0]);
		ForkRuns runs;
		runs.Draw();
		runs.Next(ender.packet.data(), size);
		Same(runs.Get().ends[static_cast<size_t>(ender.end)].runs, 1, ForkRuns::EndNames[static_cast<size_t>(ender.end)]);
		Check(!runs.Open(), "still open", ender.packet[0]);
		seen[static_cast<size_t>(ender.end)] = true;
	}
	seen[static_cast<size_t>(End::EndOfSubmission)] = seen[static_cast<size_t>(End::EndOfBuffer)] = true; // TestLengths
	for (size_t i = 0; i < seen.size(); i++) {
		Check(seen[i] && ForkRuns::EndNames[i] != nullptr, "an end without a test", i);
		for (size_t k = 0; k < i; k++) {
			Check(std::strcmp(ForkRuns::EndNames[i], ForkRuns::EndNames[k]) != 0, "a name used twice", i, k);
		}
	}
	// NOPs with each custom code, and events, in lengths of 2 to 9: the counters and the forker's look ahead agree on what
	// ends a run. (Of the other packets the handler table shows the counters only those that always do.)
	for (const uint32_t opcode: {Pm4::IT_NOP, Pm4::IT_EVENT_WRITE}) {
		for (uint32_t low = 0; low < 256; low++) {
			for (uint32_t length = 2; length < 10; length++) {
				for (const uint32_t body: {low, 0x68750000u | low, 0x68750700u | low}) {
					Words w;
					Put(w, KYTY_PM4(length, opcode, low & 63u) | (low >> 7u), {body});
					const bool ends = ForkRuns::Classify(w.data(), length).kind == ForkRuns::Kind::End;
					ForkRuns   runs;
					runs.Draw();
					runs.Next(w.data(), length);
					Check(runs.Open() != ends, "the counters and the forker differ", w[0], body);
					if (opcode == Pm4::IT_EVENT_WRITE && (w[0] & 1u) == 0) {
						Check(ForkRuns::HarmlessEvent(body) != ends, "a harmless event", body);
					}
				}
			}
		}
	}
}

// DrawForker::Classify as it was before KYTY_FORK_MORE_PACKETS, word for word, its two mistakes included.
ForkRuns::Packet ClassifyBefore(const uint32_t* packet, uint32_t remaining) noexcept {
	using Packet = ForkRuns::Packet;
	using Kind   = ForkRuns::Kind;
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
		default: return {};
	}
}

// Off, nothing changes; on, just the packets it names.
void TestMorePackets() {
	for (uint32_t more = 0; more < 4; more++) {
		ForkRuns::s_more = more;
		for (uint32_t opcode = 0; opcode < 256; opcode++) {
			Check(ForkRuns::RunDraw(opcode) == (opcode == 0x27u || opcode == 0x35u || (opcode == 0x3au && (more & 1u) != 0)), "RunDraw", opcode);
			for (uint32_t low = 0; low < 256; low++) {
				for (uint32_t length = 1; length < 12; length++) {
					for (const uint32_t body: {low, 0x68750000u | low, 0x68750700u | low}) {
						const uint32_t words[2] = {0xc0000000u | ((length - 2u) & 0x3fffu) << 16u | opcode << 8u | low, body};
						for (const uint32_t remaining: {length, length + 3u, length - 1u}) {
							const auto now    = ForkRuns::Classify(words, remaining);
							const auto before = ClassifyBefore(words, remaining);
							const bool whole  = remaining >= length;
							if (whole && (more & 1u) != 0 && words[0] == 0xc0073a00u) {
								Check(now.kind == ForkRuns::Kind::Draw && now.dw == 9 && before.kind == ForkRuns::Kind::End, "0x3a");
							} else if (whole && (more & 2u) != 0 && words[0] == 0xc0055800u) {
								Check(now.kind == ForkRuns::Kind::Skip && now.dw == 7 && before.kind == ForkRuns::Kind::End, "ACQUIRE_MEM");
							} else {
								Check(now.kind == before.kind && now.dw == before.dw, "classified in another way than before", words[0], more);
							}
						}
					}
				}
			}
		}
		// The counters go by the same.
		for (const auto& ender: Enders) {
			const auto size = static_cast<uint32_t>(ender.packet.size());
			ForkRuns   runs;
			runs.Draw();
			runs.Next(ender.packet.data(), size);
			Check(runs.Open() == (ForkRuns::Classify(ender.packet.data(), size).kind != ForkRuns::Kind::End), "the counters", ender.packet[0], more);
		}
	}
	ForkRuns::s_more = 0;
}

// Runs at each edge of the buckets, by each end.
void TestLengths() {
	const std::pair<uint32_t, size_t> lengths[] = {{1, 0}, {2, 1}, {7, 1}, {8, 2}, {23, 2}, {24, 3}, {25, 3}, {31, 3}, {32, 4}, {63, 4}, {64, 5}, {600, 5}};
	std::mt19937                      random(1);
	for (const auto& [length, bucket]: lengths) {
		for (size_t i = 0; i < Enders.size() + 2; i++) {
			Words w;
			PutRun(w, length, random);
			if (i < Enders.size()) {
				Append(w, Enders[i].packet);
				Append(w, Enders[i].packet); // Only the first counts.
			}
			ForkRuns runs;
			Play(runs, w, i == Enders.size());
			const auto end = i < Enders.size() ? Enders[i].end : i == Enders.size() ? End::EndOfBuffer : End::EndOfSubmission;
			const auto& c  = runs.Get();
			for (size_t b = 0; b < c.buckets.size(); b++) {
				Same(c.buckets[b].runs, b == bucket ? 1 : 0, ForkRuns::BucketNames[b]);
				Same(c.buckets[b].draws, b == bucket ? length : 0, ForkRuns::BucketNames[b]);
			}
			const auto e = static_cast<size_t>(end);
			Same(c.ends[e].runs, 1, ForkRuns::EndNames[e]);
			Same(c.ends[e].draws, length < 25 ? length : 0, "draws of a short run");
			Same(c.long_missed, length < 25 ? 0 : length, "nobody looked");
			Same(c.long_draws + c.could_fork + c.kept, 0, "nobody looked");
			uint64_t others = 0;
			for (const auto n: c.other) {
				others += n;
			}
			Same(others, end >= End::DrawAuto && end <= End::DrawIndexIndirectMulti ? 2 : 0, "draws of other kinds");
		}
	}
}

void TestShare() {
	// (draws, with two workers of 25%, with one of 34%) as MaybeFork splits them.
	const uint32_t want[][3] = {{23, 0, 0}, {24, 16, 8}, {31, 16, 10}, {32, 16, 10}, {36, 18, 12}, {40, 20, 13}, {256, 128, 87}};
	for (const auto& row: want) {
		Same(ForkRuns::Share(row[0], 24, 25, 2, true), row[1], "two workers");
		Same(ForkRuns::Share(row[0], 24, 34, 1, true), row[2], "one worker");
	}
	Same(ForkRuns::Share(24, 24, 25, 1, false), 24, "the worker does all");
	Same(ForkRuns::Share(12, 2, 90, 1, true), 0, "no part left for the GPU thread");
}

// Several looks at one run. (draws done when it looks, draws it finds, the workers' share)
void TestLooks() {
	const auto play = [](std::initializer_list<std::array<uint32_t, 3>> looks, uint32_t length) {
		ForkRuns runs;
		auto     look = looks.begin();
		for (uint32_t i = 1; i <= length; i++) {
			runs.Draw();
			for (; look != looks.end() && (*look)[0] == i; ++look) {
				runs.Looked((*look)[1], (*look)[2]);
			}
		}
		runs.BufferEnds(false);
		return runs.Get();
	};
	auto c = play({{1, 24, 16}}, 25);
	Check(c.could_fork == 16 && c.long_draws == 25 && c.long_missed == 0, "one look", c.could_fork);
	c = play({{1, 24, 0}}, 25); // (another minimum)
	Check(c.could_fork == 0 && c.long_missed == 25, "one look, refused", c.could_fork);
	c = play({{1, 99, 48}, {1, 99, 48}, {40, 60, 30}}, 100);
	Check(c.could_fork == 48 && c.long_draws == 100, "later looks inside the first", c.could_fork);
	c = play({{1, 256, 128}, {258, 42, 20}}, 300);
	Check(c.could_fork == 148, "a run in two pieces", c.could_fork);
	c = play({{1, 256, 128}, {157, 144, 72}}, 301); // 257 were known, 44 of these 144 are new.
	Check(c.could_fork == 128 + 72 * 44 / 144, "a piece that reaches further", c.could_fork);
	// A look at the next run starts anew.
	ForkRuns two;
	for (uint32_t run = 0; run < 2; run++) {
		two.Draw();
		two.Looked(run == 0 ? 99 : 24, run == 0 ? 48 : 16);
		two.BufferEnds(false);
	}
	Same(two.Get().could_fork, 64, "two runs");
	// Workers' draws.
	ForkRuns runs;
	runs.Draw();
	runs.Looked(24, 16);
	for (uint32_t i = 0; i < 8; i++) {
		runs.Draw();
	}
	runs.Joined(16);
	Same(runs.Get().kept, 0, "an open run is not in the interval yet");
	runs.Reset();
	runs.BufferEnds(true);
	Check(runs.Get().kept == 16 && runs.Get().buckets[3].draws == 25, "an open run outlasts the interval", runs.Get().kept);
}

void TestLine() {
	// An interval with runs, none long enough: the line comes, says so and why.
	ForkRuns     runs;
	std::mt19937 random(4);
	Words        w;
	for (uint32_t i = 0; i < 100; i++) {
		PutRun(w, i % 2 == 0 ? 1 : 24, random);
		Append(w, Enders[i % 2 == 0 ? 0 : 3].packet);
	}
	Put(w, 0xc0012d00u);
	Play(runs, w);
	const std::array<std::pair<const char*, uint64_t>, 3> skips {{{"short run", 100}, {"image upload", 7}, {nullptr, 0}}};
	const auto line = ForkRuns::Line(runs.Get(), {.seconds = 5.04, .frames = 2, .thrown = 0, .skips = skips}, 24);
	const std::string want =
	    "fork-runs: s=5.0 frames=2 draws=1251 gpu-thread=1251 workers-kept=0 thrown-away=0 | min-run=25 long-enough=0 "
	    "long-missed=0 could-fork=0 | not-forkable: draw-auto=1 | runs(count/draws): 1=50/50 2-7=0/0 8-23=0/0 "
	    "24-31=50/1200 32-63=0/0 64+=0/0 | ended-by(runs/draws-in-short-runs): dispatch=50/50 cs-flush=50/1200 | "
	    "not-forked(looks): short run=100 image upload=7 | end\n";
	if (line != want) {
		std::fprintf(stderr, "%s%s", line.c_str(), want.c_str());
	}
	Check(line == want, "the line's text");
	// The largest numbers fit.
	ForkRuns::Counters big;
	big.long_draws = big.long_missed = big.could_fork = big.kept = UINT64_MAX;
	big.buckets.fill({UINT64_MAX, UINT64_MAX});
	big.ends.fill({UINT64_MAX, UINT64_MAX});
	big.other.fill(UINT64_MAX);
	const auto long_line = ForkRuns::Line(big, {.seconds = 1e9, .frames = UINT64_MAX, .thrown = UINT64_MAX, .skips = {}}, 24);
	Check(long_line.find("unknown-packet=18446744073709551615/18446744073709551615 | end\n") != std::string::npos, "big numbers");
}

// ---- "gt-fork:" and "gt-fork2:"

constexpr ForkGains::Split Players {.min_draws = 24, .percent = 25, .workers = 2, .concurrent = true};
using Chain = ForkGains::Chain;

// What each end of a run is called there.
const char* const EnderNamesOf[][2] = {
    {"dispatch", "compute"}, {"dispatch-indirect", "compute"}, {"cs-flush", "flush"}, {"gs-flush", "flush"}, {"ps-flush", "flush"}, {"cbdb-flush", "flush"}, {"cb-flush", "flush"},
    {"db-flush", "flush"}, {"db-meta-flush", "flush"}, {"cb-meta-flush", "flush"}, {"occlusion-query", "state"}, {"event-eop", "label"}, {"event-eos", "label"},
    {"release-mem", "label"}, {"acquire-mem", "flush"}, {"draw-auto", "other-draws"}, {"draw-multi-instanced", "other-draws"}, {"draw-indirect", "other-draws"},
    {"draw-index-indirect", "other-draws"}, {"draw-indirect-multi", "other-draws"}, {"draw-index-indirect-multi", "other-draws"}, {"set-base", "state"}, {"clear-state", "state"},
    {"context-state", "state"}, {"reset", "state"}, {"write-data", "write"}, {"copy-data", "write"}, {"dma-data", "write"}, {"lod-stats", "write"}, {"write-const-ram", "write"},
    {"dump-const-ram", "write"}, {"wait-reg", "wait"}, {"wait-reg-64", "wait"}, {"wait-ce", "wait"}, {"wait-de", "wait"}, {"count-ce", "wait"}, {"count-de", "wait"},
    {"wait-flip", "rest"}, {"pfp-sync", "flush"}, {"rewind", "wait"}, {"indirect-buffer", "buffer"}, {"cond-exec", "buffer"}, {"set-predication", "state"}, {"predicated", "state"},
    {"flip", "rest"}, {"flip-marker", "rest"}, {"unknown-marker", "state"}, {"pssr", "rest"}, {"end-of-submission", "rest"}, {"end-of-buffer", "buffer"}, {"unknown-packet", "rest"}};
// The chains by name, and the ends that each lets pass.
struct Lift {
	const char*           name;
	std::set<std::string> passes;
};
const std::vector<Lift> Lifts = [] {
	std::vector<Lift> all;
	for (const char* one: {"label", "flush", "compute", "other-draws", "wait", "write", "buffer", "state"}) {
		all.push_back({one, {one}});
	}
	all.push_back({"sync", {"label", "flush", "wait", "write"}});
	all.push_back({"sync-compute", {"label", "flush", "wait", "write", "compute"}});
	all.push_back({"all", {"label", "flush", "compute", "other-draws", "wait", "write", "buffer", "state"}});
	return all;
}();

uint64_t GainOf(const ForkGains& gains, size_t chain) { return gains.Read().n[ForkGains::At(ForkGains::Gain, static_cast<uint32_t>(chain))]; }
uint64_t Count(const ForkGains& gains, ForkGains::Counter counter, uint32_t which = 0) { return gains.Read().n[ForkGains::At(counter, which)]; }

std::unique_ptr<ForkGains> Counting() {
	auto gains = std::make_unique<ForkGains>();
	gains->Start(Players);
	return gains;
}

// Two runs with each kind of packet between them, that would only be long enough together.
void TestEnders() {
	Same(std::size(EnderNamesOf), static_cast<size_t>(End::Count), "ends");
	const auto play = [](uint32_t first, const Words& between, uint32_t second) {
		auto     gains = Counting();
		ForkRuns runs;
		runs.Watch(gains.get());
		Words w;
		for (uint32_t i = 0; i < first; i++) {
			PutDraw(w);
		}
		Append(w, between);
		for (uint32_t i = 0; i < second; i++) {
			PutDraw(w);
		}
		Play(runs, w);
		Check(!runs.Open(), "something waits behind the end of a submission");
		return gains;
	};
	for (const auto& ender: Enders) {
		const auto        index = static_cast<size_t>(ender.end);
		const std::string kind  = EnderNamesOf[index][1];
		Check(std::strcmp(EnderNamesOf[index][0], ForkRuns::EndNames[index]) == 0, "the table's order", index);
		Check(kind == ForkGains::EnderNames[ForkRuns::EnderOf(ender.end)], ForkRuns::EndNames[index]);
		// (A draw of another kind is a draw of the run, too, when it ends nothing.)
		const uint32_t more = kind == "other-draws" ? 1u : 0u;
		for (const auto& [first, second]: {std::pair {10u, 14u - more}, {10u, 15u - more}, {24u, 1u}, {24u, 25u}, {25u, 24u}, {30u, 40u}, {1u, 1u}}) {
			const auto     gains = play(first, ender.packet, second);
			const uint32_t total = first + second + more;
			const uint32_t small = (first <= 24u ? first : 0u) + (second <= 24u ? second : 0u) + more;
			for (size_t i = 0; i < Lifts.size(); i++) {
				// Chains that do not let it pass have the other draw alone in front of the second run, or not at all: "other-draws" is let pass by two only.
				Same(GainOf(*gains, i), Lifts[i].passes.contains(kind) && total > 24u ? small : 0u, Lifts[i].name);
			}
			Same(Count(*gains, ForkGains::Ended, ForkRuns::EnderOf(ender.end)), kind == "rest" ? 2 : 1, "ends of this kind");
			uint64_t ends = 0, single = 0;
			for (uint32_t i = 0; i < ForkGains::Enders; i++) {
				ends += Count(*gains, ForkGains::Ended, i);
			}
			Same(ends, 2, "ends");
			for (const auto draws: {first, second}) {
				single += draws > 1 && draws < 17 ? draws : 0u;
			}
			Same(Count(*gains, ForkGains::Short), single, "draws in runs of 2 to 16");
		}
	}
	// Three runs, by hand: 10 draws, a label, 10, a flush, 10: together 30.
	Words     label, flush, step, three;
	const auto ten = [&three] {
		for (uint32_t i = 0; i < 10; i++) {
			PutDraw(three);
		}
	};
	Put(label, 0xc0061060u);
	Put(flush, Op(2, Pm4::IT_EVENT_WRITE), {0x716u});
	Put(step, Op(5, Pm4::IT_DISPATCH_DIRECT));
	ten();
	Append(three, label);
	ten();
	Append(three, flush);
	auto gains = play(0, three, 10);
	Check(GainOf(*gains, ForkGains::Label) == 0 && GainOf(*gains, ForkGains::Flush) == 0, "20 draws each are too few");
	Check(GainOf(*gains, Chain::Sync) == 30 && GainOf(*gains, Chain::SyncCompute) == 30 && GainOf(*gains, Chain::All) == 30, "30 together");
	// A compute step between them where no run is open: 10, a label, a step, 20.
	three.clear();
	ten();
	Append(three, label);
	Append(three, step);
	gains = play(0, three, 20);
	Check(GainOf(*gains, ForkGains::Label) == 0 && GainOf(*gains, ForkGains::Compute) == 0 && GainOf(*gains, Chain::Sync) == 0, "one of the two still ends it");
	Check(GainOf(*gains, Chain::SyncCompute) == 30 && GainOf(*gains, Chain::All) == 30, "with both gone");
	Same(Count(*gains, ForkGains::Ended, ForkGains::Compute), 0, "a step behind a label ended no run");
	// Nested buffers: 10 draws, a buffer with 10, 10 behind it.
	gains = Counting();
	ForkRuns runs;
	runs.Watch(gains.get());
	const auto draws = [&runs](uint32_t n) {
		for (; n != 0; n--) {
			runs.Draw();
		}
	};
	Words call;
	Put(call, Op(4, Pm4::IT_INDIRECT_BUFFER));
	draws(10);
	runs.Next(call.data(), 4);
	draws(10);
	runs.BufferEnds(true);
	draws(10);
	runs.BufferEnds(false);
	Check(GainOf(*gains, ForkGains::NextBuffer) == 30 && GainOf(*gains, Chain::Sync) == 0 && GainOf(*gains, Chain::All) == 30, "through a buffer");
	Same(Count(*gains, ForkGains::Ended, ForkGains::NextBuffer), 2, "a buffer begins and ends");
}

// Long streams of all kinds, against a model that keeps every run and joins them at the end. And: the "fork-runs:" line is the same with and without.
void TestChainsAgainstModel() {
	std::mt19937 random(11);
	for (uint32_t round = 0; round < 300; round++) {
		struct Piece {
			uint32_t draws;
			End      end;
		};
		std::vector<Piece> pieces;
		const auto         kinds = 1u + random() % 6u;
		std::array<size_t, 6> some {};
		for (auto& one: some) {
			one = random() % Enders.size();
		}
		auto     gains = Counting();
		ForkRuns runs, plain;
		runs.Watch(gains.get());
		for (uint32_t i = 0; i < 200; i++) {
			const auto& ender  = Enders[some[random() % kinds]];
			const auto  length = static_cast<uint32_t>(random() % 3u == 0 ? 0u : random() % 8u == 0 ? 20u + random() % 12u : 1u + random() % 13u);
			pieces.push_back({length, ender.end});
			for (auto* const r: {&runs, &plain}) {
				for (uint32_t k = 0; k < length; k++) {
					r->Draw();
				}
				if (r->Open()) {
					r->Next(ender.packet.data(), static_cast<uint32_t>(ender.packet.size()));
				}
				if (ender.end >= End::DrawAuto && ender.end <= End::DrawIndexIndirectMulti && (ender.packet[0] & 1u) == 0) {
					r->OtherDraw((ender.packet[0] >> 8u) & 0xffu);
				}
			}
		}
		pieces.push_back({0, End::EndOfSubmission});
		if (runs.Open()) {
			runs.BufferEnds(false);
		}
		for (size_t i = 0; i < Lifts.size(); i++) {
			uint64_t want = 0, all = 0, small = 0;
			for (const auto& piece: pieces) {
				const std::string kind = EnderNamesOf[static_cast<size_t>(piece.end)][1];
				all += piece.draws;
				small += piece.draws <= 24 ? piece.draws : 0;
				if (Lifts[i].passes.contains(kind)) {
					all += kind == "other-draws" ? 1 : 0;
					small += kind == "other-draws" ? 1 : 0;
					continue;
				}
				want += all > 24 ? small : 0;
				all = small = 0;
			}
			Same(GainOf(*gains, i), want, Lifts[i].name);
		}
		const ForkRuns::Interval interval {.seconds = 5, .frames = 1, .thrown = 0, .skips = {}};
		Check(ForkRuns::Line(runs.Get(), interval, 24) == ForkRuns::Line(plain.Get(), interval, 24), "the other line changed");
	}
}

// Other shares and longer stretches: by hand at each limit, and each length against a model that hands out single draws.
void TestWhatIf() {
	const auto given = [](uint32_t rest, uint32_t cut, uint32_t workers) {
		ForkGains::Counts c;
		c.rests[rest] = 1;
		return ForkGains::WhatIf(c, cut, [&](uint32_t draws) { return workers == 0 ? ForkGains::Today(draws, Players) : ForkGains::Even(draws, 24, workers); });
	};
	// rest: today's shares, a third, a quarter, a fifth kept, with stretches of 256; then the same with 512.
	const uint32_t want[][9] = {{23, 0, 0, 0, 0, 0, 0, 0, 0},
	                            {24, 16, 16, 16, 16, 16, 16, 16, 16}, // two parts of 8, and 8 for Thread_Gpu
	                            {31, 16, 20, 16, 16, 16, 20, 16, 16}, // 10 + 10 + 11
	                            {32, 16, 20, 24, 24, 16, 20, 24, 24}, // 8 + 8 + 8 + 8
	                            {40, 20, 26, 30, 32, 20, 26, 30, 32}, // 10 of 40 twice; 13 twice; 10 three times; 8 four times
	                            {255, 126, 170, 189, 204, 126, 170, 189, 204},
	                            {256, 128, 170, 192, 204, 128, 170, 192, 204},
	                            {257, 128, 170, 192, 204, 128, 170, 192, 204}, // (the one behind the stretch is Thread_Gpu's; 64, 85, 64 and 51 of 257)
	                            {280, 128, 170, 192, 204, 140, 186, 210, 224}, // 23 are left behind it: too few
	                            {281, 144, 186, 208, 220, 140, 186, 210, 224}, // 24 are left: 16 more
	                            {512, 254, 340, 381, 408, 256, 340, 384, 408}, // 256, one, 255
	                            {513, 256, 340, 384, 408, 256, 340, 384, 408},
	                            {514, 256, 340, 384, 408, 256, 340, 384, 408},
	                            {537, 256 + 0, 340, 384, 408, 256 + 16, 340 + 16, 384 + 16, 408 + 16}};
	for (const auto& row: want) {
		for (uint32_t i = 0; i < 8; i++) {
			Same(given(row[0], i < 4 ? 256 : 512, i % 4 == 0 ? 0 : i % 4 + 1), row[i + 1], ("a rest of " + std::to_string(row[0]) + ", column " + std::to_string(i + 1)).c_str());
		}
	}
	for (uint32_t rest = 1; rest < ForkGains::Rests; rest++) {
		for (const uint32_t cut: {256u, 512u}) {
			for (uint32_t workers = 0; workers < 5; workers += workers == 0 ? 2 : 1) {
				uint32_t left = rest, sum = 0;
				while (left >= 24) {
					const auto            stretch = std::min(left, cut);
					std::vector<uint32_t> parts(workers == 0 ? 2 : workers);
					uint32_t              own = 0;
					// Each worker's part, in full, while Thread_Gpu keeps 8 of what is left.
					uint32_t each = workers == 0 ? stretch / 4 : stretch / (workers + 1);
					each          = each < 8 ? 8 : each;
					uint32_t free = stretch;
					for (auto& part: parts) {
						if (free >= each + 8) {
							part = each;
							free -= each;
						}
					}
					own = free;
					Check(own >= 8 && own + std::accumulate(parts.begin(), parts.end(), 0u) == stretch, "the model");
					sum += stretch - own;
					left -= stretch;
					left -= left != 0 ? 1 : 0;
				}
				Same(given(rest, cut, workers), sum, "a rest against the model");
			}
		}
	}
	// Long ones, as if all had their mean length: 3000 and 5000 count as two of 4000.
	auto gains = Counting();
	for (const uint32_t draws: {3001u, 5001u}) {
		gains->RunEnds(draws, 1, ForkGains::Rest);
	}
	const auto        half = [](uint32_t draws) { return draws < 24 ? 0u : draws / 2; };
	Same(ForkGains::WhatIf(gains->Read(), 512, half), 2 * ForkGains::OfRest(4000, 512, half), "very long runs");
	// Which rest a run has: behind its first look, and only when that is long enough.
	gains = Counting();
	ForkRuns runs;
	runs.Watch(gains.get());
	const auto run = [&runs](uint32_t length, std::initializer_list<uint32_t> looks) {
		for (uint32_t i = 1; i <= length; i++) {
			runs.Draw();
			for (const auto look: looks) {
				if (look == i) {
					runs.Looked(length - i, 0);
				}
			}
		}
		runs.BufferEnds(false);
	};
	run(100, {});
	run(100, {4, 50});
	run(25, {1});
	run(25, {2});
	run(2049, {1});
	run(2050, {1});
	const auto c = gains->Read();
	uint64_t   n = 0;
	for (const auto count: c.rests) {
		n += count;
	}
	Check(n == 4 && c.rests[96] == 1 && c.rests[24] == 1 && c.rests[2048] == 1 && c.rests[0] == 1 && c.n[ForkGains::LongRests] == 2049, "the rests of runs", n);
}

void TestHandOvers() {
	auto gains = Counting();
	auto& g    = *gains;
	// Runs of 282 draws (281 behind the first look: 256, one, 24), 16, 17, 24, 25, 2 and 1.
	g.RunEnds(282, 1, ForkGains::Rest);
	for (const uint32_t draws: {16u, 17u, 24u, 25u, 2u, 1u}) {
		g.RunEnds(draws, 0, ForkGains::Rest);
	}
	g.Handed(2, 50, 100, 1000);
	g.Kept(50, 50, nullptr, 1000);
	g.Handed(2, 60, 62, 1000);
	g.Kept(60, 22, "image lookup", 1000); // A worker's: it had looked into the small memory.
	g.Handed(2, 64, 63, 1000);
	g.Kept(64, 0, "target lookup", 1000);
	g.Handed(1, 40, 126, 1000);
	g.Dropped(40, 126, ForkGains::ReasonOf("image lookup"), 100, 39);
	g.Handed(2, 50, 100, 1000);
	g.Dropped(50, 100, ForkGains::NotStarted, 49, 49);
	for (const uint32_t stretch: {24u, 62u, 127u}) { // 25, 63 and 128 draws. The last two leave too few for another hand-over.
		g.Handed(2, 16, stretch, 0);
		g.Dropped(16, stretch, stretch == 24u ? ForkGains::ReasonOf("gpu command") : ForkGains::NotStarted, 23, 15);
	}
	g.Missing(true, true, 7); // (The first one had not started: it has no draws ready.)
	g.Missing(true, false, 7);
	g.Waited(3'000'000, true);
	g.Waited(2'000'000, false);
	g.WaitedAtGuard(4'000'000);
	g.Last(0);
	g.Last(1);
	g.Last(1);
	g.Missing(false, true, 25);
	g.Redone(25);
	g.Worked(0, {.woken = 1'000'000, .began = 1'008'000, .first = 1'032'000, .ended = 1'532'000, .packets = 700}, 1'600'000);
	g.Worked(1, {.woken = 1'000'000, .began = 1'016'000, .first = 0, .ended = 3'020'000, .packets = 30}, 1'000'000);
	g.Compare(500'000, 25, 900'000, 90);
	g.PreparedTwice();
	// (Times come as the middle of a bucket: 8 us are in the one from 7.168 to 8.192, 16 in that from 14.3 to 16.4, 32 in that from 28.7 to 32.8.)
	ForkGains::Report report;
	const auto        lines = report.Lines(g, {.seconds = 30.04, .frames = 100, .draws = 400'000});
	const std::string want =
	    "gt-fork: s=30.0 frames=100 draws=400000 workers=2 given=312 | now=144/140 third=186/186 quarter=208/210 fifth=220/224 | short=18/41 label=0/0 flush=0/0 compute=0/0 other-draws=0/0 wait=0/0 "
	    "write=0/0 buffer=0/0 state=0/0 rest=7 | sync=0 sync-compute=0 all=0\n"
	    "gt-fork2: handed=8/312 kept=3/72 | dropped=5/138 drop-not-started=3/82 drop-look-up=1/40 drop-command=1/16 | runs-short=3/2 late-short=1/16 runs-middle=4/2 late-middle=1/50 runs-long=1/1 late-long=1/16 | again=74/42 again-times=2/2 redone=25 no-first=1 no-second=1 no-both=1 ready=25 | stopped=2/102 "
	    "stop-look-up=1/64 stop-search=1/38 | began=7.7/7.7 began-second=15/15 first=31/31 first-second=?/? cost-ns=20000/10000 | join-ms=3/2 guard-ms=4 last=1/2 | work-ms=1 replay-ms=0/2 ahead-ms=0 replayed=700/30 copyKiB=11 both-prepared=1\n";
	if (lines != want) {
		std::fprintf(stderr, "%s%s", lines.c_str(), want.c_str());
	}
	Check(lines == want, "the lines' text");
	// Ten times: five of 8 us, four of 16, one of 32. Half are done at 8, 90 of 100 at 16.
	ForkGains::Counts ten;
	ten.began[1][ForkGains::Bucket(8'000)]  = 5;
	ten.began[1][ForkGains::Bucket(16'000)] = 4;
	ten.began[1][ForkGains::Bucket(32'000)] = 1;
	Check(ForkGains::SecondLine(ten, Players).find(" began=?/? began-second=7.7/15 first=?/? ") != std::string::npos, "half and 90 of 100");
	// Only what came since.
	g.Handed(2, 7, 30, 0);
	const auto next = report.Lines(g, {.seconds = 1, .frames = 1, .draws = 1});
	Check(next.find(" given=7 ") != std::string::npos && next.find("handed=1/7 kept=0/0 | dropped=0/0 | ") != std::string::npos && next.find("began=?/? began-second=?/? first=?/? first-second=?/? cost-ns=?/? ") != std::string::npos,
	      "a second report");
	Check(ForkGains::Report().Lines(*std::make_unique<ForkGains>(), {}).empty(), "no workers, no lines");
	// Every reason there is, and eight digits for each number (30 seconds of 60 frames with 50,000 draws): below the launcher's longest line (2000).
	ForkGains::Counts big;
	big.n.fill(99'999'999u);
	for (uint32_t i = 0; i < ForkGains::Reasons; i++) { // (Some are never a worker's, some always.)
		(i <= ForkGains::Unguarded ? big.n[ForkGains::At(ForkGains::StopCount, i)] : i >= ForkGains::Texel ? big.n[ForkGains::At(ForkGains::DropCount, i)] : big.n[0]) = 0;
	}
	big.began[0].fill(1);
	for (const auto& line: {ForkGains::Line(big, Players, {.seconds = 30, .frames = 99'999, .draws = 99'999'999}), ForkGains::SecondLine(big, Players)}) {
		Check(line.size() < 2000, "a line's length", line.size(), 2000);
	}
	// Buckets: each time is in its own, four for a doubling.
	uint32_t last = 0;
	for (uint64_t ns = 0; ns < 100'000; ns++) {
		const auto bucket = ForkGains::Bucket(ns);
		Check((bucket == last || bucket == last + 1u) && ForkGains::BucketFrom(bucket) <= static_cast<double>(ns) && static_cast<double>(ns) < ForkGains::BucketFrom(bucket + 1u), "a bucket", ns, bucket);
		last = bucket;
	}
	Check(ForkGains::Bucket(UINT64_MAX) == ForkGains::Buckets - 1u, "the last bucket");
	// The memory of what was skipped: the last eight.
	SkippedDraws skipped;
	Check(!skipped.Has(0), "nothing was skipped");
	for (uint64_t i = 0; i < 9; i++) {
		skipped.Note(100 * i, 10);
	}
	Check(!skipped.Has(5) && !skipped.Has(99) && skipped.Has(100) && skipped.Has(109) && !skipped.Has(110) && skipped.Has(800) && skipped.Has(809) && !skipped.Has(810), "skipped draws");
}

// Every text that the engine hands to ForkNote, ForkGuard, ForkBail ... or notes as a worker's reason has its own name.
int TestWords(const char* source) {
	const std::regex call(R"re((?:Fork(?:Note|Guard|Bail|BailHard)\(|m_stop_reason = |->bail = |window\.dirty = |\*m_note = |m_window\.dirty = )([^;]*);)re");
	const std::regex text(R"re("([^"]+)")re");
	size_t           words = 0;
	int              bad   = 0;
	for (const auto& entry: std::filesystem::recursive_directory_iterator(std::filesystem::path(source) / "graphics")) {
		const auto name = entry.path().filename().string();
		if (!entry.is_regular_file() || (!name.ends_with(".cpp") && !name.ends_with(".h")) || name == "forkGains.h") {
			continue;
		}
		std::ifstream     file(entry.path(), std::ios::binary);
		const std::string all((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
		if (all.find("Fork") == std::string::npos && all.find("m_note") == std::string::npos) {
			continue;
		}
		for (std::sregex_iterator i(all.begin(), all.end(), call), end; i != end; ++i) {
			const auto argument = (*i)[1].str();
			for (std::sregex_iterator w(argument.begin(), argument.end(), text), none; w != none; ++w) {
				words++;
				if (ForkGains::ReasonOf((*w)[1].str().c_str()) == ForkGains::Other) {
					std::fprintf(stderr, "ForkRunsTests: %s: \"%s\" has no name in ForkGains::ReasonOf\n", name.c_str(), (*w)[1].str().c_str());
					bad = 1;
				}
			}
		}
	}
	// The one place that tells a real search from a look-up that the small memory answers (its function is run by ForkHooksTests).
	std::ifstream     cache(std::filesystem::path(source) / "graphics/host_gpu/renderer/cache/textureCache.cpp", std::ios::binary);
	std::string       text_of((std::istreambuf_iterator<char>(cache)), std::istreambuf_iterator<char>());
	std::erase(text_of, '\r');
	const std::string place = "			result               = remembered->id;\n			if (unique_generation != nullptr) {\n				*unique_generation = range_generation;\n			}\n		} else {\n"
	                          "			ForkSearches(); // KYTY_GT_WHERE\n			lookup();\n";
	if (text_of.find(place) == std::string::npos || text_of.find("ForkSearches") != text_of.rfind("ForkSearches")) {
		std::fprintf(stderr, "ForkRunsTests: TextureCache::FindImage does not call ForkSearches in front of its search\n");
		bad = 1;
	}
	std::fprintf(stderr, "ForkRunsTests: %zu reasons\n", words);
	return words >= 70 ? bad : 1;
}

// Three intervals of a made-up fight: 285 frames each, of the shape M1 and M3 describe (some 3,900 draws). In half of the runs
// the first draw changes state, and the workers keep nine tenths of what each look gives them.
void Sample() {
	std::mt19937 random(5);
	ForkRuns     runs;
	for (uint32_t interval = 0; interval < 3; interval++) {
		for (uint32_t i = 0; i < 285u * 24u * 20u; i++) {
			const auto kind   = random() % 20u;
			const auto length = kind == 0 && interval != 1 ? 25u + random() % 100u : 1u + random() % 9u;
			const auto looks  = 1u + random() % 2u;
			uint32_t   kept   = 0;
			for (uint32_t draw = 1; draw <= length - kept; draw++) {
				runs.Draw();
				if (draw == looks) {
					const auto share = ForkRuns::Share(length - draw, 24, 25, 2, true);
					runs.Looked(length - draw, share);
					kept = interval == 2 ? 0 : share * 9u / 10u;
				}
			}
			runs.Joined(kept);
			const auto& ender = Enders[kind < 8 ? 0 : kind < 15 ? 3 : kind < 17 ? 5 : kind == 17 ? 16 : kind == 18 ? 1 : 17];
			runs.Next(ender.packet.data(), static_cast<uint32_t>(ender.packet.size()));
			if (ender.end == End::DrawAuto || ender.end == End::DrawMultiInstanced) {
				runs.OtherDraw((ender.packet[0] >> 8u) & 0xffu);
			}
		}
		const std::array<std::pair<const char*, uint64_t>, 2> skips {{{"short run", 95000}, {"no pass", 4300}}};
		std::span<const std::pair<const char*, uint64_t>>     why;
		if (interval != 0) {
			why = skips;
		}
		std::fputs(ForkRuns::Line(runs.Get(), {.seconds = 5.0, .frames = 285, .thrown = runs.Get().kept / 50, .skips = why}, 24).c_str(), stdout);
		runs.Reset();
	}
}

// Two times 30 seconds of a made-up fight, with runs as a player's log of test version 6 has them (Ryzen 5 1600): 123 of a frame's 145 runs are single
// draws; a fifth of the hand-overs is thrown away. The prices are made up.
void SampleGains() {
	std::mt19937      random(6);
	auto              gains = Counting();
	ForkRuns          runs;
	ForkGains::Report report;
	runs.Watch(gains.get());
	const auto  label = Enders[13].packet, step = Enders[0].packet;
	static constexpr const char* Touched[] = {"image lookup", "in-flight prune", "gpu command", "gpu command", "worker waits", "buffer create", "gpu command"};
	static constexpr const char* Stops[]   = {"texel buffer", "texel start", "texel buffer", "program lookup"};
	for (uint32_t half = 0; half < 2; half++) {
		uint64_t draws = 0;
		for (uint32_t frame = 0; frame < 1350; frame++) {
			for (uint32_t i = 0; i < 145; i++) {
				const auto kind   = random() % 145u;
				const auto length = static_cast<uint32_t>(kind < 123 ? 1 : kind < 126 ? 2 + random() % 6 : kind < 131 ? 8 + random() % 18 : 32 + random() % 180);
				draws += length;
				for (uint32_t draw = 1; draw <= length; draw++) {
					runs.Draw();
					if (draw != 1) {
						continue;
					}
					const auto share = ForkRuns::Share(length - 1u, 24, 25, 2, true);
					runs.Looked(length - 1u, share);
					if (share == 0) {
						continue;
					}
					gains->Handed(2, share, length - 1u, 12212);
					const auto     luck  = random() % 100u;
					const uint64_t first = 25'000 + random() % 70'000, part = share / 2u;
					ForkGains::Times t {.woken = 1'000'000, .began = 1'002'000 + random() % 40'000, .first = 1'000'000 + first, .ended = 1'000'000 + first + part * 6000, .packets = (length - share) * 9u};
					if (luck < 13) { // The second worker is late, sometimes both are.
						gains->Dropped(share, length - 1u, ForkGains::NotStarted, share - 1u, share - 1u);
						gains->Missing(luck < 2, true, static_cast<uint32_t>(part));
						gains->Redone(luck < 2 ? 0u : static_cast<uint32_t>(part));
					} else if (luck < 20) {
						const auto* const why  = Touched[random() % std::size(Touched)];
						const auto        done = static_cast<uint32_t>(random() % (length - share));
						gains->Dropped(share, length - 1u, ForkGains::ReasonOf(why), length - 2u - done, share - 1u);
						gains->Redone(static_cast<uint32_t>(random() % share));
					} else {
						const bool whole = luck >= 26;
						gains->Kept(share, whole ? share : static_cast<uint32_t>(random() % share), whole ? nullptr : Stops[random() % std::size(Stops)], 12212);
						if (whole) {
							gains->Compare(part * 6000, static_cast<uint32_t>(part), uint64_t {length - share} * 3400u, length - share);
						}
					}
					const uint64_t joined = 1'000'000 + uint64_t {length - share} * 3400u;
					gains->Worked(0, t, joined);
					t.first += 20'000, t.ended += 20'000, t.packets += part * 9u;
					if (luck >= 13) { // (Else it has not begun.)
						gains->Worked(1, t, joined);
						if (luck >= 20 && t.ended > joined) {
							gains->Last(1);
						}
					}
					gains->Waited(ForkGains::Less(t.ended, joined), luck >= 20);
					if (random() % 4u == 0) {
						gains->PreparedTwice();
					}
				}
				runs.Next(label.data(), static_cast<uint32_t>(label.size()));
				if (runs.Open() && random() % 3u == 0) {
					runs.Next(step.data(), static_cast<uint32_t>(step.size()));
				}
			}
			runs.BufferEnds(false);
		}
		std::fputs(report.Lines(*gains, {.seconds = 30.0, .frames = 1350, .draws = draws}).c_str(), stdout);
	}
}

} // namespace

int main(int argc, char** argv) {
	if (argc == 2 && std::strcmp(argv[1], "sample") == 0) {
		Sample();
		return 0;
	}
	if (argc == 2 && std::strcmp(argv[1], "gains") == 0) {
		SampleGains();
		return 0;
	}
	if (argc == 3 && std::strcmp(argv[1], "words") == 0) {
		return TestWords(argv[2]);
	}
	TestPackets();
	TestEnders();
	TestChainsAgainstModel();
	TestWhatIf();
	TestHandOvers();
	TestLengths();
	TestShare();
	TestLooks();
	TestLine();
	TestMorePackets();
	return 0;
}
