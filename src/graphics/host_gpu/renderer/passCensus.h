// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PASSCENSUS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PASSCENSUS_H_

#include "common/common.h"
#include "common/switches.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <source_location>
#include <type_traits>
#include <utility>
#include <vector>

// Opt-in render-pass and draw-run census (KYTY_PASS_CENSUS=1). Collects per-frame pass lengths,
// run end reasons, shares of draws in runs of >=16/32/64/128 draws, and CPU-side state changes
// inside those runs, printing a summary every 5 s. When off, each call costs one predictable
// branch. KYTY_VERIFY_PASS_CENSUS=1 replays the raw per-frame event stream to verify the tallies.
namespace Libs::Graphics::PassCensus {

enum class EndReason : uint8_t {
	NewTargets,
	Dispatch,
	ForcedGpuWait,
	UploadOrBarrier,
	Readback,
	Flip,
	Other,
	Count,
};

inline constexpr std::array<const char*, static_cast<size_t>(EndReason::Count)> EndReasonNames {
	"new-targets",
	"dispatch",
	"forced-wait",
	"upload/barrier",
	"readback",
	"flip",
	"other",
};

[[nodiscard]] inline bool VerifyEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_VERIFY_PASS_CENSUS");
		return text != nullptr && std::strcmp(text, "1") == 0;
	}();
	return enabled;
}

[[nodiscard]] inline bool Enabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_PASS_CENSUS");
		return (text != nullptr && std::strcmp(text, "1") == 0) || VerifyEnabled();
	}();
	return enabled;
}

namespace Detail {

inline constexpr uint64_t Mix64(uint64_t h, uint64_t v) noexcept {
	h ^= v + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
	h *= 0xbf58476d1ce4e5b9ull;
	h ^= h >> 31u;
	return h;
}

template <typename HandleT>
[[nodiscard]] inline uint64_t HandleBits(const HandleT& handle) noexcept {
	if constexpr (std::is_integral_v<HandleT>) {
		return static_cast<uint64_t>(handle);
	} else if constexpr (std::is_pointer_v<HandleT>) {
		return reinterpret_cast<uintptr_t>(handle);
	} else {
		// Handles vulkan.hpp wrappers (e.g. vk::ImageView) via their underlying C handle.
		using Raw = typename HandleT::NativeType;
		const Raw raw = static_cast<Raw>(handle);
		if constexpr (std::is_pointer_v<Raw>) {
			return reinterpret_cast<uintptr_t>(raw);
		} else {
			return static_cast<uint64_t>(raw);
		}
	}
}

template <typename RenderStateT>
[[nodiscard]] inline uint64_t HashTargets(const RenderStateT& state) noexcept {
	uint64_t h = 0x517cc1b727220a95ull;
	h          = Mix64(h, (static_cast<uint64_t>(state.width) << 32u) | state.height);
	h          = Mix64(h, (static_cast<uint64_t>(state.num_layers) << 32u) | state.num_color_attachments);
	for (uint32_t i = 0; i < state.num_color_attachments && i < state.color_attachments.size(); i++) {
		h = Mix64(h, HandleBits(state.color_attachments[i].image_view));
		h = Mix64(h, static_cast<uint64_t>(state.color_attachments[i].image_layout));
	}
	h = Mix64(h, HandleBits(state.depth_stencil_attachment.image_view));
	h = Mix64(h, static_cast<uint64_t>(state.depth_stencil_attachment.image_layout));
	return h;
}

struct StateChanges {
	uint64_t runs           = 0;
	uint64_t draws          = 0;
	uint64_t layout_changes = 0;
	uint64_t buffer_merges  = 0;
	uint64_t new_pipelines  = 0;
	uint64_t stream_wraps   = 0;

	void Add(uint32_t run_draws, uint32_t layouts, uint32_t merges, uint32_t pipelines,
	         uint32_t wraps) noexcept {
		runs++;
		draws += run_draws;
		layout_changes += layouts;
		buffer_merges += merges;
		new_pipelines += pipelines;
		stream_wraps += wraps;
	}

	void Accumulate(const StateChanges& other) noexcept {
		runs += other.runs;
		draws += other.draws;
		layout_changes += other.layout_changes;
		buffer_merges += other.buffer_merges;
		new_pipelines += other.new_pipelines;
		stream_wraps += other.stream_wraps;
	}
};

struct FrameTally {
	uint64_t draws       = 0;
	uint64_t passes      = 0;
	uint64_t runs        = 0;
	uint64_t draws_ge16  = 0;
	uint64_t draws_ge32  = 0;
	uint64_t draws_ge64  = 0;
	uint64_t draws_ge128 = 0;
	std::array<uint64_t, static_cast<size_t>(EndReason::Count)> end_reasons {};
	StateChanges changes_ge16 {};
	StateChanges changes_ge32 {};
};

struct VerifyEvent {
	enum class Kind : uint8_t { Draw, End, LayoutChange, StreamWrap };
	Kind      kind              = Kind::Draw;
	EndReason reason            = EndReason::Other;
	bool      flag0             = false;
	bool      flag1             = false;
	uint64_t  target_hash       = 0;
	uint64_t  buffer_set_gen    = 0;
	uint64_t  pipelines_created = 0;
};

struct State {
	std::mutex mutex;

	// Current open run & render pass.
	uint32_t cur_run_draws          = 0;
	uint32_t cur_pass_draws         = 0;
	uint64_t cur_target_hash        = 0;
	uint64_t last_buffer_set_gen    = 0;
	uint64_t last_pipelines_created = 0;
	uint32_t pending_layout_changes = 0;
	uint32_t pending_stream_wraps   = 0;
	uint32_t cur_run_layout_changes = 0;
	uint32_t cur_run_buffer_merges  = 0;
	uint32_t cur_run_new_pipelines  = 0;
	uint32_t cur_run_stream_wraps   = 0;

	// Current frame tally (folded into window on flip).
	FrameTally frame {};

	// 5-second reporting window.
	uint64_t              window_frames = 0;
	FrameTally            window {};
	std::vector<uint32_t> pass_draw_counts;
	std::map<std::pair<const char*, uint32_t>, uint64_t> other_ends; // By caller.
	std::chrono::steady_clock::time_point window_start {};
	bool                                  window_started = false;

	// KYTY_VERIFY_PASS_CENSUS=1 state.
	std::vector<VerifyEvent>              verify_events;
	uint64_t                              verify_checked      = 0;
	uint64_t                              verify_diffs        = 0;
	uint32_t                              verify_printed      = 0;
	std::chrono::steady_clock::time_point verify_window_start {};
	bool                                  verify_started      = false;

	void ClosePassLocked() {
		if (cur_pass_draws == 0) {
			return;
		}
		frame.passes++;
		pass_draw_counts.push_back(cur_pass_draws);
		cur_pass_draws = 0;
	}

	void CloseRunLocked(EndReason reason) {
		if (cur_run_draws == 0) {
			return;
		}
		frame.runs++;
		frame.end_reasons[static_cast<size_t>(reason)]++;
		if (cur_run_draws >= 16u) {
			frame.draws_ge16 += cur_run_draws;
			frame.changes_ge16.Add(cur_run_draws, cur_run_layout_changes, cur_run_buffer_merges,
			                       cur_run_new_pipelines, cur_run_stream_wraps);
		}
		if (cur_run_draws >= 32u) {
			frame.draws_ge32 += cur_run_draws;
			frame.changes_ge32.Add(cur_run_draws, cur_run_layout_changes, cur_run_buffer_merges,
			                       cur_run_new_pipelines, cur_run_stream_wraps);
		}
		if (cur_run_draws >= 64u) {
			frame.draws_ge64 += cur_run_draws;
		}
		if (cur_run_draws >= 128u) {
			frame.draws_ge128 += cur_run_draws;
		}
		cur_run_draws          = 0;
		cur_run_layout_changes = 0;
		cur_run_buffer_merges  = 0;
		cur_run_new_pipelines  = 0;
		cur_run_stream_wraps   = 0;
		if (reason != EndReason::UploadOrBarrier) {
			ClosePassLocked();
		}
	}

	void OnDrawLocked(uint64_t target_hash, uint64_t buffer_set_gen, uint64_t pipelines_created) {
		if (VerifyEnabled()) [[unlikely]] {
			verify_events.push_back({VerifyEvent::Kind::Draw, EndReason::Other, false, false,
			                         target_hash, buffer_set_gen, pipelines_created});
		}
		if (cur_run_draws > 0 && target_hash != cur_target_hash) {
			CloseRunLocked(EndReason::NewTargets);
		} else if (cur_pass_draws > 0 && cur_run_draws == 0 && target_hash != cur_target_hash) {
			ClosePassLocked();
		}
		if (cur_run_draws > 0) {
			cur_run_layout_changes += pending_layout_changes;
			cur_run_stream_wraps += pending_stream_wraps;
			if (buffer_set_gen != last_buffer_set_gen) {
				cur_run_buffer_merges++;
			}
			if (pipelines_created != last_pipelines_created) {
				cur_run_new_pipelines++;
			}
		}
		pending_layout_changes = 0;
		pending_stream_wraps   = 0;
		cur_target_hash        = target_hash;
		last_buffer_set_gen    = buffer_set_gen;
		last_pipelines_created = pipelines_created;
		cur_run_draws++;
		cur_pass_draws++;
		frame.draws++;
	}

	void OnEndLocked(EndReason reason) {
		if (VerifyEnabled()) [[unlikely]] {
			verify_events.push_back({VerifyEvent::Kind::End, reason, false, false, 0, 0, 0});
		}
		CloseRunLocked(reason);
		if (reason != EndReason::UploadOrBarrier) {
			ClosePassLocked();
		}
		pending_layout_changes = 0;
		pending_stream_wraps   = 0;
	}

	void OnLayoutChangeLocked(bool layout_changed, bool ended_rendering) {
		if (VerifyEnabled()) [[unlikely]] {
			verify_events.push_back(
			    {VerifyEvent::Kind::LayoutChange, EndReason::UploadOrBarrier, layout_changed,
			     ended_rendering, 0, 0, 0});
		}
		if (ended_rendering) {
			CloseRunLocked(EndReason::UploadOrBarrier);
		}
		if (layout_changed) {
			pending_layout_changes++;
		}
	}

	void OnStreamWrapLocked() {
		if (VerifyEnabled()) [[unlikely]] {
			verify_events.push_back({VerifyEvent::Kind::StreamWrap, EndReason::Other, false, false,
			                         0, 0, 0});
		}
		pending_stream_wraps++;
	}

	[[nodiscard]] FrameTally ReplayVerifyEventsLocked() const {
		FrameTally ref {};
		uint32_t   run_draws     = 0;
		uint32_t   pass_draws    = 0;
		uint64_t   target_hash   = 0;
		uint64_t   buf_gen       = 0;
		uint64_t   pipe_gen      = 0;
		uint32_t   pend_layouts  = 0;
		uint32_t   pend_wraps    = 0;
		uint32_t   run_layouts   = 0;
		uint32_t   run_merges    = 0;
		uint32_t   run_pipelines = 0;
		uint32_t   run_wraps     = 0;
		const auto close_pass    = [&] {
			if (pass_draws != 0) {
				ref.passes++;
				pass_draws = 0;
			}
		};
		const auto close_run = [&](EndReason reason) {
			if (run_draws == 0) {
				return;
			}
			ref.runs++;
			ref.end_reasons[static_cast<size_t>(reason)]++;
			if (run_draws >= 16u) {
				ref.draws_ge16 += run_draws;
				ref.changes_ge16.Add(run_draws, run_layouts, run_merges, run_pipelines, run_wraps);
			}
			if (run_draws >= 32u) {
				ref.draws_ge32 += run_draws;
				ref.changes_ge32.Add(run_draws, run_layouts, run_merges, run_pipelines, run_wraps);
			}
			if (run_draws >= 64u) {
				ref.draws_ge64 += run_draws;
			}
			if (run_draws >= 128u) {
				ref.draws_ge128 += run_draws;
			}
			run_draws = run_layouts = run_merges = run_pipelines = run_wraps = 0;
			if (reason != EndReason::UploadOrBarrier) {
				close_pass();
			}
		};
		for (const auto& ev: verify_events) {
			switch (ev.kind) {
				case VerifyEvent::Kind::Draw:
					if (run_draws > 0 && ev.target_hash != target_hash) {
						close_run(EndReason::NewTargets);
					} else if (pass_draws > 0 && run_draws == 0 && ev.target_hash != target_hash) {
						close_pass();
					}
					if (run_draws > 0) {
						run_layouts += pend_layouts;
						run_wraps += pend_wraps;
						if (ev.buffer_set_gen != buf_gen) {
							run_merges++;
						}
						if (ev.pipelines_created != pipe_gen) {
							run_pipelines++;
						}
					}
					pend_layouts = 0;
					pend_wraps   = 0;
					target_hash  = ev.target_hash;
					buf_gen      = ev.buffer_set_gen;
					pipe_gen     = ev.pipelines_created;
					run_draws++;
					pass_draws++;
					ref.draws++;
					break;
				case VerifyEvent::Kind::End:
					close_run(ev.reason);
					if (ev.reason != EndReason::UploadOrBarrier) {
						close_pass();
					}
					pend_layouts = 0;
					pend_wraps   = 0;
					break;
				case VerifyEvent::Kind::LayoutChange:
					if (ev.flag1) {
						close_run(EndReason::UploadOrBarrier);
					}
					if (ev.flag0) {
						pend_layouts++;
					}
					break;
				case VerifyEvent::Kind::StreamWrap:
					pend_wraps++;
					break;
			}
		}
		close_run(EndReason::Flip);
		close_pass();
		return ref;
	}

	void VerifyFrameLocked(std::chrono::steady_clock::time_point now) {
		const FrameTally ref = ReplayVerifyEventsLocked();
		verify_events.clear();
		verify_checked++;
		const auto check = [&](const char* field, uint64_t got, uint64_t expected) {
			if (got != expected) {
				verify_diffs++;
				if (verify_printed < 20u) {
					verify_printed++;
					std::printf("pass-census verify diff #%" PRIu32 ": %s got=%" PRIu64
					            " expected=%" PRIu64 "\n",
					            verify_printed, field, got, expected);
				}
			}
		};
		check("draws", frame.draws, ref.draws);
		check("passes", frame.passes, ref.passes);
		check("runs", frame.runs, ref.runs);
		check("draws_ge16", frame.draws_ge16, ref.draws_ge16);
		check("draws_ge32", frame.draws_ge32, ref.draws_ge32);
		check("draws_ge64", frame.draws_ge64, ref.draws_ge64);
		check("draws_ge128", frame.draws_ge128, ref.draws_ge128);
		check("ge16.layouts", frame.changes_ge16.layout_changes, ref.changes_ge16.layout_changes);
		check("ge16.merges", frame.changes_ge16.buffer_merges, ref.changes_ge16.buffer_merges);
		check("ge16.pipelines", frame.changes_ge16.new_pipelines, ref.changes_ge16.new_pipelines);
		check("ge16.wraps", frame.changes_ge16.stream_wraps, ref.changes_ge16.stream_wraps);
		check("ge32.layouts", frame.changes_ge32.layout_changes, ref.changes_ge32.layout_changes);
		check("ge32.merges", frame.changes_ge32.buffer_merges, ref.changes_ge32.buffer_merges);
		check("ge32.pipelines", frame.changes_ge32.new_pipelines, ref.changes_ge32.new_pipelines);
		check("ge32.wraps", frame.changes_ge32.stream_wraps, ref.changes_ge32.stream_wraps);
		uint64_t reason_sum = 0;
		for (size_t i = 0; i < frame.end_reasons.size(); i++) {
			reason_sum += frame.end_reasons[i];
			check(EndReasonNames[i], frame.end_reasons[i], ref.end_reasons[i]);
		}
		check("reason_sum_vs_runs", reason_sum, frame.runs);
		if (!verify_started) {
			verify_window_start = now;
			verify_started      = true;
		} else if (now - verify_window_start >= std::chrono::seconds(5)) {
			std::printf("pass-census verify: %" PRIu64 " checked, %" PRIu64 " differences\n",
			            verify_checked, verify_diffs);
			std::fflush(stdout);
			verify_window_start = now;
		}
	}

	void OnFlipLocked() {
		CloseRunLocked(EndReason::Flip);
		ClosePassLocked();
		pending_layout_changes = 0;
		pending_stream_wraps   = 0;

		const auto now = std::chrono::steady_clock::now();
		if (VerifyEnabled()) [[unlikely]] {
			VerifyFrameLocked(now);
		}

		window_frames++;
		window.draws += frame.draws;
		window.passes += frame.passes;
		window.runs += frame.runs;
		window.draws_ge16 += frame.draws_ge16;
		window.draws_ge32 += frame.draws_ge32;
		window.draws_ge64 += frame.draws_ge64;
		window.draws_ge128 += frame.draws_ge128;
		for (size_t i = 0; i < window.end_reasons.size(); i++) {
			window.end_reasons[i] += frame.end_reasons[i];
		}
		window.changes_ge16.Accumulate(frame.changes_ge16);
		window.changes_ge32.Accumulate(frame.changes_ge32);
		frame = {};

		if (!window_started) {
			window_start   = now;
			window_started = true;
			return;
		}
		if (now - window_start < std::chrono::seconds(5)) {
			return;
		}

		PrintWindowLocked();
		window_frames = 0;
		window        = {};
		pass_draw_counts.clear();
		window_start = now;
	}

	void PrintWindowLocked() {
		const double frames = window_frames != 0 ? static_cast<double>(window_frames) : 1.0;
		const double draws  = window.draws != 0 ? static_cast<double>(window.draws) : 1.0;
		const double runs   = window.runs != 0 ? static_cast<double>(window.runs) : 1.0;
		uint32_t     p50    = 0;
		uint32_t     p90    = 0;
		uint32_t     max_p  = 0;
		if (!pass_draw_counts.empty()) {
			std::sort(pass_draw_counts.begin(), pass_draw_counts.end());
			const size_t n = pass_draw_counts.size();
			p50            = pass_draw_counts[n / 2u];
			p90            = pass_draw_counts[(n - 1u) * 90u / 100u];
			max_p          = pass_draw_counts.back();
		}
		std::printf(
		    "pass-census (%" PRIu64 " frames): draws/f=%.1f passes/f=%.1f runs/f=%.1f"
		    " | draws/pass p50=%" PRIu32 " p90=%" PRIu32 " max=%" PRIu32 "\n",
		    window_frames, static_cast<double>(window.draws) / frames,
		    static_cast<double>(window.passes) / frames, static_cast<double>(window.runs) / frames,
		    p50, p90, max_p);
		std::printf(
		    "  run-share: >=16=%.1f%% >=32=%.1f%% >=64=%.1f%% >=128=%.1f%%\n",
		    100.0 * static_cast<double>(window.draws_ge16) / draws,
		    100.0 * static_cast<double>(window.draws_ge32) / draws,
		    100.0 * static_cast<double>(window.draws_ge64) / draws,
		    100.0 * static_cast<double>(window.draws_ge128) / draws);
		std::printf("  run-ends:");
		for (size_t i = 0; i < window.end_reasons.size(); i++) {
			std::printf(" %s=%" PRIu64 "(%.1f%%)", EndReasonNames[i], window.end_reasons[i],
			            100.0 * static_cast<double>(window.end_reasons[i]) / runs);
		}
		std::printf("\n  other ends by caller:");
		for (const auto& [site, count]: other_ends) {
			const char* name = site.first;
			for (const char* c = name; *c != 0; c++) {
				if (*c == '/' || *c == '\\') {
					name = c + 1;
				}
			}
			std::printf(" %s:%" PRIu32 "=%.1f/f", name, site.second, static_cast<double>(count) / frames);
		}
		other_ends.clear();
		std::printf("\n");
		const auto print_changes = [](const char* label, const StateChanges& sc) {
			const double d = sc.draws != 0 ? static_cast<double>(sc.draws) : 1.0;
			std::printf(
			    "  state-changes(%s, %" PRIu64 " runs, %" PRIu64 " draws):"
			    " layout=%" PRIu64 "(%.2f%%) buf-merge=%" PRIu64 "(%.2f%%)"
			    " new-pipe=%" PRIu64 "(%.2f%%) stream-wrap=%" PRIu64 "(%.2f%%)\n",
			    label, sc.runs, sc.draws, sc.layout_changes,
			    100.0 * static_cast<double>(sc.layout_changes) / d, sc.buffer_merges,
			    100.0 * static_cast<double>(sc.buffer_merges) / d, sc.new_pipelines,
			    100.0 * static_cast<double>(sc.new_pipelines) / d, sc.stream_wraps,
			    100.0 * static_cast<double>(sc.stream_wraps) / d);
		};
		print_changes(">=16", window.changes_ge16);
		print_changes(">=32", window.changes_ge32);
		std::fflush(stdout);
	}
};

inline State g_state;

inline void NoteDrawSlow(uint64_t target_hash, uint64_t buffer_set_gen,
                         uint64_t pipelines_created) noexcept {
	std::scoped_lock lock(g_state.mutex);
	g_state.OnDrawLocked(target_hash, buffer_set_gen, pipelines_created);
}

inline void NoteEndSlow(EndReason reason, const std::source_location& from) noexcept {
	std::scoped_lock lock(g_state.mutex);
	if (reason == EndReason::Other && g_state.cur_run_draws != 0) {
		g_state.other_ends[{from.file_name(), from.line()}]++;
	}
	g_state.OnEndLocked(reason);
}

inline void NoteLayoutChangeSlow(bool layout_changed, bool ended_rendering) noexcept {
	std::scoped_lock lock(g_state.mutex);
	g_state.OnLayoutChangeLocked(layout_changed, ended_rendering);
}

inline void NoteStreamWrapSlow() noexcept {
	std::scoped_lock lock(g_state.mutex);
	g_state.OnStreamWrapLocked();
}

inline void NoteFlipSlow() noexcept {
	std::scoped_lock lock(g_state.mutex);
	g_state.OnFlipLocked();
}

} // namespace Detail

template <typename RenderStateT>
inline void NoteDraw(const RenderStateT& rendering, uint64_t buffer_set_gen,
                     uint64_t pipelines_created) noexcept {
	if (!Enabled()) [[likely]] {
		return;
	}
	Detail::NoteDrawSlow(Detail::HashTargets(rendering), buffer_set_gen, pipelines_created);
}

inline void NoteEnd(EndReason reason,
                    std::source_location from = std::source_location::current()) noexcept {
	if (!Enabled()) [[likely]] {
		return;
	}
	Detail::NoteEndSlow(reason, from);
}

inline void NoteLayoutChange(bool layout_changed, bool ended_rendering = false) noexcept {
	if (!Enabled()) [[likely]] {
		return;
	}
	Detail::NoteLayoutChangeSlow(layout_changed, ended_rendering);
}

inline void NoteStreamWrap() noexcept {
	if (!Enabled()) [[likely]] {
		return;
	}
	Detail::NoteStreamWrapSlow();
}

inline void NoteFlip() noexcept {
	if (!Enabled()) [[likely]] {
		return;
	}
	Detail::NoteFlipSlow();
}

} // namespace Libs::Graphics::PassCensus

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_PASSCENSUS_H_
