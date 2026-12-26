// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

// The log's "fork-runs:" line (ForkRuns): every packet that ends a run and every one that does not, the arithmetic of the
// counters, and the line's text. (The engine's calls of it are run by ForkHooksTests.cpp.)
// With "sample" as the only argument it prints the lines of a made-up fight (the reader's test input).
#include "graphics/guest_gpu/command_processor/forkRuns.h"

#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <random>
#include <vector>

using Libs::Graphics::ForkRuns;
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

} // namespace

int main(int argc, char** argv) {
	if (argc == 2 && std::strcmp(argv[1], "sample") == 0) {
		Sample();
		return 0;
	}
	TestPackets();
	TestLengths();
	TestShare();
	TestLooks();
	TestLine();
	TestMorePackets();
	return 0;
}
