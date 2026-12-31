// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.
// Also has code from PORTHEON by XAndromedaXR (GPL-2.0).

#include "libs/controller.h"

#include <SDL3/SDL.h>
#include "common/assert.h"
#include "common/common.h"
#include "common/emulatorConfig.h"
#include "common/latencyMeter.h"
#include "common/logging/log.h"
#include "common/stringUtils.h"
#include "common/threads.h"
#include "common/switches.h"
#include "kernel/pthread.h"
#include "libs/dualSenseHaptics.h"
#include "libs/errno.h"
#include "libs/libs.h"
#include "libs/padData.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <mutex>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace Libs::Controller {

LIB_NAME("Pad", "Pad");

constexpr int PAD_ERROR_INVALID_ARG     = -2137915391; /* 0x80920001 */
constexpr int PAD_ERROR_INVALID_HANDLE  = -2137915389; /* 0x80920003 */
constexpr int PAD_ERROR_ALREADY_OPENED  = -2137915388; /* 0x80920004 */
constexpr int PAD_ERROR_NOT_INITIALIZED = -2137915387; /* 0x80920005 */
constexpr int PAD_ERROR_NO_HANDLE       = -2137915384; /* 0x80920008 */
constexpr int PAD_HANDLE                = 1;

constexpr uint32_t RUMBLE_DURATION_MS = 0xffff;
constexpr uint32_t RELEASE_FLUSH_MS   = 50;

struct PadControllerInformation {
	float    touch_pixel_density;
	uint16_t touch_resolution_x;
	uint16_t touch_resolution_y;
	uint8_t  stick_dead_zone_left;
	uint8_t  stick_dead_zone_right;
	uint8_t  connection_type;
	uint8_t  connected_count;
	bool     connected;
	int      device_class;
	uint8_t  reserve[8];
};

struct PadLightBarParam {
	uint8_t r;
	uint8_t g;
	uint8_t b;
	uint8_t reserve;
};

struct PadVibrationParam {
	uint8_t large_motor;
	uint8_t small_motor;
};

struct PadTriggerEffectCommand {
	uint32_t mode;
	uint8_t  reserve[4];
	uint8_t  data[48];
};

struct PadTriggerEffectParam {
	uint8_t                 trigger_mask;
	uint8_t                 reserve[7];
	PadTriggerEffectCommand command[2];
};

static_assert(sizeof(PadTriggerEffectCommand) == 56);
static_assert(sizeof(PadTriggerEffectParam) == 120);
static_assert(sizeof(PadTriggerEffectStateInformation) == 8);

struct DualSenseEffects {
	uint8_t enable_bits;
	uint8_t reserve[9];
	uint8_t right_trigger[11];
	uint8_t left_trigger[11];
};

static_assert(sizeof(DualSenseEffects) == 32);

struct ControllerState {
	struct Touch {
		uint8_t  id   = 0;
		bool     down = false;
		uint16_t x    = 0;
		uint16_t y    = 0;
	};

	uint64_t time                                  = 0;
	uint32_t buttons                               = 0;
	int      axes[static_cast<int>(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
	Touch    touch[2];
	std::array<float, 3> accel {0.0f, 1.0f, 0.0f};
	std::array<float, 3> gyro {};
	std::array<float, 4> orientation {0.0f, 0.0f, 0.0f, 1.0f};
};

class GameController {
public:
	// player: 0, or 1 for the second local player's pad (Config::TwoPlayers).
	explicit GameController(int player): m_player(player) {}

	KYTY_CLASS_NO_COPY(GameController);

	int InitPort();
	int OpenPort(int user_id, int type, int index);
	int GetPortHandle(int user_id, int type, int index);
	int ClosePort(int handle);
	int CheckPortHandle(int handle);

	void Connect(int id);
	void Disconnect(int id);
	void Button(int id, uint32_t button, bool down);
	void Axis(int id, Axis axis, int value);
	void RightStick(int id, int x, int y);
	void TouchPad(int id, int finger, bool down, float x, float y);
	void Motion(int id, Sensor sensor, const float* data, uint64_t time_us);
	void SetMotionSensorState(bool enable);
	void ResetOrientation();
	void ResetInputState();
	void ReleaseHostPads();
	void GetConnectionInfo(bool* flag, int* count);
	void SetVibration(uint8_t large_motor, uint8_t small_motor);
	bool SetAudioHaptics(const void* data, uint32_t frames, uint32_t channels, bool is_float,
	                     uint32_t freq, const int* volume, float gain, const float* gains);
	int  GetActiveControllerId();
	void SetLightBar(uint8_t r, uint8_t g, uint8_t b);
	bool SetTriggerEffect(const PadTriggerEffectParam& param);
	void  GetTriggerEffectState(PadTriggerEffectStateInformation* info);
	void  CycleSetting(Setting setting);
	// Re-sends the cached output after a setting changed (player 2 follows player 1's settings).
	void  ApplySetting(Setting setting);
	float GetSettingScale(Setting setting) const;
	// Two players, player 1: his gamepad was unplugged, or he has one again. In between the game is told that he has no
	// controller, as on a console, until he presses a key: then he plays on with the keyboard, which is always his.
	void SetLost(bool lost);
	// counted: false when it is the second half of a PadRead (see Watch).
	void ReadState(ControllerState* state, bool* flag, int* count, bool counted = true);
	int  ReadStates(ControllerState* states, int states_num, bool* flag, int* count);

	// For the "pad-player" lines (PlayersWatched): what the game's reads saw of this player's presses.
	struct Watch {
		uint32_t state_reads = 0; // scePadReadState: the newest state only
		uint32_t list_reads  = 0; // scePadRead: every state since the last read
		uint64_t longest_ms  = 0; // from one read to the next
		uint32_t presses     = 0;
		uint32_t lost        = 0; // pressed and let go between two reads of the newest state: the game never saw them
		uint32_t full        = 0; // reads that found the list full: what was before it is gone
	};
	// The numbers since the last call. *lost: the game is told that this player has no controller.
	Watch TakeWatch(bool* lost);

private:
	static constexpr uint32_t STATES_MAX = 64;
	enum class PortState { Uninitialized, Closed, Open };

	int CheckPortHandleLocked(int handle) const;

	void CheckActive();
	void AddState();
	// Apply cached output without changing its game-requested lifetime; caller holds m_mutex.
	void ApplyVibration(bool from_audio_haptics = false);
	bool SendTriggerEffect(const PadTriggerEffectParam& param);
	void UpdateTriggerEffectState();
	// What the game is told; the caller holds m_mutex.
	bool Present();
	// Counts a read; the caller holds m_mutex.
	void WatchRead(bool list);

	// The handle of this player's port and whether the arguments name it.
	int  PortHandle() const { return PAD_HANDLE + m_player; }
	bool PadOpenArgsAreValid(int user_id, int type, int index) const;

	const int        m_player;
	Common::Mutex    m_mutex;
	PortState        m_port_state      = PortState::Uninitialized;
	std::vector<int> m_connected_ids;
	int              m_active_id       = -1;
	bool             m_connected       = false;
	int              m_connected_count = 0;
	bool             m_motion_enabled  = true;
	uint64_t         m_gyro_time       = 0;
	// Accelerometer gravity direction in the reset frame.
	std::array<float, 3> m_up_reference {0.0f, 1.0f, 0.0f};
	bool                 m_up_reference_valid = false;
	ControllerState  m_state;
	ControllerState  m_states[STATES_MAX];
	bool             m_obtained[STATES_MAX] {};
	uint32_t         m_states_num    = 0;
	uint32_t         m_first_state   = 0;
	uint8_t          m_next_touch_id = 1;
	// The game's last requests, re-sent when their intensity setting changes.
	std::array<uint8_t, 2> m_vibration {};
	uint64_t               m_vibration_until = 0;
	std::array<uint8_t, 2> m_audio_haptics {};
	uint64_t               m_audio_haptics_until = 0;
	float                  m_audio_lp            = 0.0f;
	uint64_t               m_last_rumble_send_ms = 0;
	std::array<uint8_t, 2> m_last_rumble_sent {};
	PadTriggerEffectParam  m_trigger_effect {};
	PadTriggerEffectStateInformation m_trigger_state {};
	// Setting changes share the output lock; audio only needs an atomic scale snapshot.
	std::array<std::atomic<uint32_t>, 3> m_setting_steps {};
	// See SetLost. (New members go here, at the end: the Parsectagon overlay reads m_active_id at its place in this class.)
	bool m_lost    = false;
	int  m_returns = 0; // Added to m_connected_count, which does not see him go: the keyboard keeps player 1 connected.
	Watch    m_watch;
	uint64_t m_watch_read_ms = 0; // when the game read last
	uint64_t m_watch_time    = 0; // of the newest state that was looked at, and its buttons
	uint32_t m_watch_buttons = 0;
};

static GameController* g_controller = nullptr;
// Two players (Config::TwoPlayers; otherwise nullptr and -1 for good): player 2's pad and the
// gamepad bound to it. The first gamepad to connect is player 1's, as with one player; the next
// one is bound to player 2 and is never in player 1's device list (see Seats). The window thread
// binds and unbinds, and delivers the gamepad events that are routed by it.
static GameController*  g_controller2 = nullptr;
static std::atomic<int> g_p2_device {-1};

static GameController* ForHandle(int handle) {
	return g_controller2 != nullptr && handle == PAD_HANDLE + 1 ? g_controller2 : g_controller;
}

static GameController* ForUser(int user_id) {
	return g_controller2 != nullptr && user_id == Config::GetPlayerUserId(1) ? g_controller2
	                                                                         : g_controller;
}

// The keyboard and the mouse (negative ids) always feed player 1.
static GameController* ForDevice(int id) {
	return g_controller2 != nullptr && id >= 0 && id == g_p2_device.load(std::memory_order_relaxed)
	           ? g_controller2
	           : g_controller;
}

// KYTY_PLAYER1_KEYBOARD=1, two players: player 1 plays with the keyboard alone, and the first gamepad is player 2's.
static bool Player1OnKeyboard() {
	static const bool wanted = [] {
		const char* text = KYTY_GETENV("KYTY_PLAYER1_KEYBOARD");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return wanted;
}

// KYTY_PAD_PLAYERS=1 (the launcher sets it in test versions), two players: every 30 seconds a "pad-player 1:" and a
// "pad-player 2:" line (ReportPlayers). Nothing is counted without both.
static bool PlayersWatched() {
	static const bool wanted = [] {
		const char* text = KYTY_GETENV("KYTY_PAD_PLAYERS");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return wanted && g_controller2 != nullptr;
}

// KYTY_DEBUG_PAD_TRIGGERS=1 prints the trigger effects the game sets and the trigger values.
static bool PadTriggerDebug() {
	static const bool enabled = KYTY_GETENV("KYTY_DEBUG_PAD_TRIGGERS") != nullptr;
	return enabled;
}

// KYTY_PAD_TRACE=1: once per second, prints counts and last parameters of scePad output calls
// and AudioOut VIBRATION/PADSPK port activity. Zero overhead when unset or "0".
bool PadTraceEnabled() {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_PAD_TRACE");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

namespace {

struct PadTraceState {
	std::mutex mutex;
	uint64_t   last_flush_ms = 0;

	uint32_t vib_calls      = 0;
	uint8_t  last_large     = 0;
	uint8_t  last_small     = 0;
	uint8_t  max_large      = 0;
	uint8_t  max_small      = 0;

	uint32_t trig_calls     = 0;
	uint32_t trig_get_calls = 0;
	uint8_t  last_trig_mask = 0;
	uint32_t last_trig_mode[2] {};
	uint8_t  last_trig_data[2][4] {};

	uint32_t led_calls       = 0;
	uint32_t led_reset_calls = 0;
	uint8_t  last_rgb[3] {};

	uint32_t motion_calls    = 0;
	bool     last_motion_on  = false;
	uint32_t orient_resets   = 0;
	uint32_t deadband_calls  = 0;
	bool     last_deadband   = false;
	uint32_t vib_mode_calls  = 0;
	int      last_vib_mode   = 0;
	uint32_t tilt_calls      = 0;
	bool     last_tilt_on    = false;
	uint32_t weak_mic_calls  = 0;
	bool     last_weak_mic   = false;

	struct AudioStats {
		uint32_t blocks     = 0;
		uint32_t last_frames = 0;
		uint32_t last_freq   = 0;
		uint32_t last_ch     = 0;
		float    max_peak    = 0.0f;
		int      last_route  = 0;
	};
	AudioStats vib_audio;
	AudioStats spk_audio;

	void MaybeFlushLocked() {
		const uint64_t now = SDL_GetTicks();
		if (last_flush_ms == 0) {
			last_flush_ms = now;
			return;
		}
		if (now - last_flush_ms < 1000) {
			return;
		}
		const bool any = vib_calls || trig_calls || trig_get_calls || led_calls || led_reset_calls ||
		                 motion_calls || orient_resets || deadband_calls || vib_mode_calls ||
		                 tilt_calls || weak_mic_calls || vib_audio.blocks || spk_audio.blocks;
		if (any) {
			static constexpr const char* ROUTE_NAME[] = {"drop", "ds", "main", "rumble"};
			const auto route_str = [](int r) {
				return (r >= 0 && r < 4) ? ROUTE_NAME[r] : "?";
			};
			std::printf(
			    "pad-trace t=%.1fs | vib=%u(last=%u/%u max=%u/%u) trig=%u(mask=%u L=%u:%02x%02x%02x%02x "
			    "R=%u:%02x%02x%02x%02x get=%u) led=%u(%u,%u,%u rst=%u) "
			    "mot=%u(%d rst=%u db=%u/%d tilt=%u/%d) vmode=%u(%d) micwk=%u(%d) | "
			    "aud_vib=%u(%uf/%uHz/%uch pk=%.2f %s) aud_spk=%u(%uf/%uHz/%uch pk=%.2f %s)\n",
			    static_cast<double>(now) / 1000.0, vib_calls, last_large, last_small, max_large,
			    max_small, trig_calls, last_trig_mask, last_trig_mode[0], last_trig_data[0][0],
			    last_trig_data[0][1], last_trig_data[0][2], last_trig_data[0][3], last_trig_mode[1],
			    last_trig_data[1][0], last_trig_data[1][1], last_trig_data[1][2], last_trig_data[1][3],
			    trig_get_calls, led_calls, last_rgb[0], last_rgb[1], last_rgb[2], led_reset_calls,
			    motion_calls, last_motion_on ? 1 : 0, orient_resets, deadband_calls,
			    last_deadband ? 1 : 0, tilt_calls, last_tilt_on ? 1 : 0, vib_mode_calls, last_vib_mode,
			    weak_mic_calls, last_weak_mic ? 1 : 0, vib_audio.blocks, vib_audio.last_frames,
			    vib_audio.last_freq, vib_audio.last_ch, static_cast<double>(vib_audio.max_peak),
			    route_str(vib_audio.last_route), spk_audio.blocks, spk_audio.last_frames,
			    spk_audio.last_freq, spk_audio.last_ch, static_cast<double>(spk_audio.max_peak),
			    route_str(spk_audio.last_route));
			std::fflush(stdout);
		}
		last_flush_ms  = now;
		vib_calls      = 0;
		max_large      = 0;
		max_small      = 0;
		trig_calls     = 0;
		trig_get_calls = 0;
		led_calls      = 0;
		led_reset_calls = 0;
		motion_calls   = 0;
		orient_resets  = 0;
		deadband_calls = 0;
		vib_mode_calls = 0;
		tilt_calls     = 0;
		weak_mic_calls = 0;
		vib_audio      = {};
		spk_audio      = {};
	}
};

PadTraceState& PadTrace() {
	static PadTraceState state;
	return state;
}

} // namespace

void PadTraceVibrationMode(int mode) {
	auto& t = PadTrace();
	const std::lock_guard lock(t.mutex);
	t.vib_mode_calls++;
	t.last_vib_mode = mode;
	t.MaybeFlushLocked();
}

void PadTraceTiltCorrection(bool enabled) {
	auto& t = PadTrace();
	const std::lock_guard lock(t.mutex);
	t.tilt_calls++;
	t.last_tilt_on = enabled;
	t.MaybeFlushLocked();
}

void PadTraceWeakWhileMic(bool enabled) {
	auto& t = PadTrace();
	const std::lock_guard lock(t.mutex);
	t.weak_mic_calls++;
	t.last_weak_mic = enabled;
	t.MaybeFlushLocked();
}

void PadTraceAudioPortEvent(int type, bool opened, uint32_t samples_num, uint32_t freq,
                            int channels_num) {
	std::printf("pad-trace t=%.1fs | audio port %s type=%d (%s) %uf %uHz %dch\n",
	            static_cast<double>(SDL_GetTicks()) / 1000.0, opened ? "OPEN" : "CLOSE", type,
	            type == 10 ? "VIBRATION" : (type == 4 ? "PADSPK" : "OTHER"), samples_num, freq,
	            channels_num);
	std::fflush(stdout);
}

void PadTraceAudioPortBlock(int type, uint32_t frames, uint32_t freq, uint32_t channels,
                            float peak, int route) {
	auto& t = PadTrace();
	const std::lock_guard lock(t.mutex);
	auto& a = (type == 10) ? t.vib_audio : t.spk_audio;
	a.blocks++;
	a.last_frames = frames;
	a.last_freq   = freq;
	a.last_ch     = channels;
	a.max_peak    = std::max(a.max_peak, peak);
	a.last_route  = route;
	t.MaybeFlushLocked();
}

// KYTY_DEBUG_PAD_LIVE_P2=<file> (two players): as KYTY_DEBUG_PAD_LIVE, for player 2's pad, which
// also counts as connected while the file holds such a line. A two-player fight can then be
// tested with one controller.
struct PadLive {
	uint32_t buttons;
	int      values[6];
};

static bool pad_live_p2(PadLive* out) {
	static const char* path = KYTY_GETENV("KYTY_DEBUG_PAD_LIVE_P2");
	if (path == nullptr) {
		return false;
	}
	static std::mutex                            mutex;
	static PadLive                               live {};
	static bool                                  valid = false;
	static std::chrono::steady_clock::time_point read {};
	const std::lock_guard                        lock(mutex);
	if (const auto now = std::chrono::steady_clock::now();
	    now - read >= std::chrono::milliseconds(50)) {
		read  = now;
		valid = false;
		if (auto* file = std::fopen(path, "r"); file != nullptr) {
			valid = std::fscanf(file, "%x %d %d %d %d %d %d", &live.buttons, &live.values[0],
			                    &live.values[1], &live.values[2], &live.values[3], &live.values[4],
			                    &live.values[5]) == 7;
			std::fclose(file);
		}
	}
	*out = live;
	return valid;
}

static void pad_fill_data(PadData* data, const ControllerState& state, bool connected,
                          int connected_count, int player) {
	EXIT_IF(data == nullptr);

	std::memset(data, 0, sizeof(*data));

	// The test injectors below (autopress, replay, live, record, autoswipe) are player 1's.
	const bool inject = player == 0;

	data->buttons           = state.buttons;
	// KYTY_DEBUG_PAD_AUTOPRESS=<seconds>: holds Cross for 150 ms every <seconds> (from 15 s on),
	// so an unattended test run gets past the title screen.
	static const double auto_period = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_PAD_AUTOPRESS");
		return text != nullptr ? std::atof(text) : 0.0;
	}();
	if (inject && auto_period > 0.0) {
		static const auto start = std::chrono::steady_clock::now();
		const double seconds =
		    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		// KYTY_DEBUG_PAD_AUTOPRESS_BUTTON=<hex pad button mask> presses that instead of Cross.
		static const uint32_t auto_button = [] {
			const char* text = KYTY_GETENV("KYTY_DEBUG_PAD_AUTOPRESS_BUTTON");
			return text != nullptr ? static_cast<uint32_t>(std::strtoul(text, nullptr, 16))
			                       : PAD_BUTTON_CROSS;
		}();
		// KYTY_DEBUG_PAD_AUTOPRESS_STOP_FILE=<path>: no presses while that file exists (a watcher
		// creates it when a cutscene starts, so the presses do not skip it, and removes it after).
		static const char* stop_file = KYTY_GETENV("KYTY_DEBUG_PAD_AUTOPRESS_STOP_FILE");
		static bool        paused    = false;
		if (seconds > 15.0 && std::fmod(seconds, auto_period) < 0.15) {
			bool pause = false;
			if (stop_file != nullptr) {
				if (auto* file = std::fopen(stop_file, "rb"); file != nullptr) {
					std::fclose(file);
					pause = true;
				}
			}
			if (pause != paused) {
				paused = pause;
				std::printf("pad: autopress %s (%s)\n", pause ? "paused" : "resumed", stop_file);
				std::fflush(stdout);
			}
			if (!pause) {
				data->buttons |= auto_button;
			}
		}
	}
	data->left_stick_x      = state.axes[static_cast<int>(Axis::LeftX)];
	data->left_stick_y      = state.axes[static_cast<int>(Axis::LeftY)];
	data->right_stick_x     = state.axes[static_cast<int>(Axis::RightX)];
	data->right_stick_y     = state.axes[static_cast<int>(Axis::RightY)];
	data->analog_buttons_l2 = state.axes[static_cast<int>(Axis::TriggerLeft)];
	data->analog_buttons_r2 = state.axes[static_cast<int>(Axis::TriggerRight)];
	// KYTY_DEBUG_PAD_RECORD=<file> writes every change of buttons, sticks and triggers with its
	// time since the first pad read; KYTY_DEBUG_PAD_REPLAY=<file> plays such a file back in place
	// of the controller (until its last entry), so a test run can reach a level unattended.
	if (inject) {
		struct PadEvent {
			double   time;
			uint32_t buttons;
			int      values[6];
		};
		static const auto  pad_start = std::chrono::steady_clock::now();
		const double       now =
		    std::chrono::duration<double>(std::chrono::steady_clock::now() - pad_start).count();
		static std::mutex  pad_mutex;
		const std::lock_guard pad_lock(pad_mutex);
		static const std::vector<PadEvent> replay = [] {
			std::vector<PadEvent> list;
			const char*           path = KYTY_GETENV("KYTY_DEBUG_PAD_REPLAY");
			if (auto* file = path != nullptr ? std::fopen(path, "r") : nullptr; file != nullptr) {
				PadEvent event {};
				while (std::fscanf(file, "%lf %x %d %d %d %d %d %d", &event.time, &event.buttons,
				                   &event.values[0], &event.values[1], &event.values[2],
				                   &event.values[3], &event.values[4], &event.values[5]) == 8) {
					list.push_back(event);
				}
				std::fclose(file);
			}
			return list;
		}();
		// KYTY_DEBUG_PAD_REPLAY_START_FILE=<path>: the replay clock starts only once that file exists
		// (checked twice a second), so a benchmark script can start the route when a scene has loaded.
		static const char* replay_start_file = KYTY_GETENV("KYTY_DEBUG_PAD_REPLAY_START_FILE");
		static double      replay_origin     = replay_start_file == nullptr ? 0.0 : -1.0;
		if (replay_origin < 0.0 && !replay.empty()) {
			static double next_check = 0.0;
			if (now >= next_check) {
				next_check = now + 0.5;
				if (auto* file = std::fopen(replay_start_file, "r"); file != nullptr) {
					std::fclose(file);
					replay_origin = now;
					std::printf("pad replay: started at %.2f s\n", now);
					std::fflush(stdout);
				}
			}
		}
		const double replay_now = now - replay_origin;
		if (!replay.empty() && replay_origin >= 0.0 && replay_now <= replay.back().time + 0.5) {
			static size_t cursor = 0;
			while (cursor + 1 < replay.size() && replay[cursor + 1].time <= replay_now) {
				cursor++;
			}
			const auto& event = replay[cursor];
			if (event.time <= replay_now) {
				data->buttons           = event.buttons;
				data->left_stick_x      = static_cast<uint8_t>(event.values[0]);
				data->left_stick_y      = static_cast<uint8_t>(event.values[1]);
				data->right_stick_x     = static_cast<uint8_t>(event.values[2]);
				data->right_stick_y     = static_cast<uint8_t>(event.values[3]);
				data->analog_buttons_l2 = static_cast<uint8_t>(event.values[4]);
				data->analog_buttons_r2 = static_cast<uint8_t>(event.values[5]);
			}
		}
		// KYTY_DEBUG_PAD_LIVE=<file>: while the file holds "<buttons hex> <lx> <ly> <rx> <ry> <l2>
		// <r2>", it replaces the controller (read every 50 ms), so a test can be steered from
		// outside by rewriting the file.
		static const char* live_path = KYTY_GETENV("KYTY_DEBUG_PAD_LIVE");
		if (live_path != nullptr) {
			static PadEvent live {};
			static bool     live_valid = false;
			static double   live_read  = -1.0;
			if (now - live_read >= 0.05) {
				live_read  = now;
				live_valid = false;
				if (auto* file = std::fopen(live_path, "r"); file != nullptr) {
					live_valid = std::fscanf(file, "%x %d %d %d %d %d %d", &live.buttons,
					                         &live.values[0], &live.values[1], &live.values[2],
					                         &live.values[3], &live.values[4], &live.values[5]) == 7;
					std::fclose(file);
				}
			}
			if (live_valid) {
				data->buttons           = live.buttons;
				data->left_stick_x      = static_cast<uint8_t>(live.values[0]);
				data->left_stick_y      = static_cast<uint8_t>(live.values[1]);
				data->right_stick_x     = static_cast<uint8_t>(live.values[2]);
				data->right_stick_y     = static_cast<uint8_t>(live.values[3]);
				data->analog_buttons_l2 = static_cast<uint8_t>(live.values[4]);
				data->analog_buttons_r2 = static_cast<uint8_t>(live.values[5]);
			}
		}
		static std::FILE* record = [] {
			const char* path = KYTY_GETENV("KYTY_DEBUG_PAD_RECORD");
			return path != nullptr ? std::fopen(path, "w") : nullptr;
		}();
		if (record != nullptr) {
			static PadEvent last {-1.0, 0, {}};
			PadEvent        event {now, data->buttons,
			                       {data->left_stick_x, data->left_stick_y, data->right_stick_x,
			                        data->right_stick_y, data->analog_buttons_l2,
			                        data->analog_buttons_r2}};
			bool changed = last.time < 0.0 || event.buttons != last.buttons;
			for (int i = 0; i < 6; i++) {
				changed |= std::abs(event.values[i] - last.values[i]) > 6;
			}
			if (changed) {
				std::fprintf(record, "%.3f %x %d %d %d %d %d %d\n", event.time, event.buttons,
				             event.values[0], event.values[1], event.values[2], event.values[3],
				             event.values[4], event.values[5]);
				std::fflush(record);
				last = event;
			}
		}
	}
	data->acceleration_x     = state.accel[0];
	data->acceleration_y     = state.accel[1];
	data->acceleration_z     = state.accel[2];
	data->angular_velocity_x = state.gyro[0];
	data->angular_velocity_y = state.gyro[1];
	data->angular_velocity_z = state.gyro[2];
	data->orientation_x      = state.orientation[0];
	data->orientation_y      = state.orientation[1];
	data->orientation_z      = state.orientation[2];
	data->orientation_w      = state.orientation[3];
	for (const auto& touch: state.touch) {
		if (touch.down) {
			auto& output = data->touch_data.touch[data->touch_data.touch_num++];
			output.x     = touch.x;
			output.y     = touch.y;
			output.id    = touch.id;
		}
	}
	// KYTY_DEBUG_PAD_AUTOSWIPE=<seconds>: from 15 s on, a finger swipes across the
	// touchpad during the first 1.5 s of every <seconds>, for unattended runs of touch scenes.
	static const double swipe_period = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_PAD_AUTOSWIPE");
		return text != nullptr ? std::atof(text) : 0.0;
	}();
	if (inject && swipe_period > 0.0 && data->touch_data.touch_num == 0) {
		static const auto start = std::chrono::steady_clock::now();
		const double seconds =
		    std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		const double phase = std::fmod(seconds, swipe_period);
		if (seconds > 15.0 && phase < 1.5) {
			// Each swipe takes the next of eight directions (calligraphy strokes follow guides that
			// run across, down or diagonally): from (x0, y0) to (x1, y1) in touchpad units.
			static constexpr std::array<std::array<double, 4>, 8> STROKES = {{
			    {200, 450, 1700, 600},  // left to right
			    {950, 100, 950, 950},   // top to bottom
			    {300, 150, 1600, 900},  // diagonal down-right
			    {1600, 150, 300, 900},  // diagonal down-left
			    {1700, 600, 200, 450},  // right to left
			    {950, 950, 950, 100},   // bottom to top
			    {1600, 900, 300, 150},  // diagonal up-left
			    {300, 900, 1600, 150},  // diagonal up-right
			}};
			const auto  swipe  = static_cast<int>(seconds / swipe_period);
			const auto& stroke = STROKES[static_cast<size_t>(swipe) % STROKES.size()];
			const auto  t      = phase / 1.5;
			auto&       output = data->touch_data.touch[data->touch_data.touch_num++];
			output.x           = static_cast<uint16_t>(stroke[0] + t * (stroke[2] - stroke[0]));
			output.y           = static_cast<uint16_t>(stroke[1] + t * (stroke[3] - stroke[1]));
			output.id          = static_cast<uint8_t>(1 + swipe % 120);
		}
	}
	data->connected              = connected;
	data->timestamp              = state.time;
	data->connected_count        = static_cast<uint8_t>(std::min(connected_count, 255));
	data->device_unique_data_len = 0;
	if (!inject) {
		if (PadLive live {}; pad_live_p2(&live)) {
			data->buttons           = live.buttons;
			data->left_stick_x      = static_cast<uint8_t>(live.values[0]);
			data->left_stick_y      = static_cast<uint8_t>(live.values[1]);
			data->right_stick_x     = static_cast<uint8_t>(live.values[2]);
			data->right_stick_y     = static_cast<uint8_t>(live.values[3]);
			data->analog_buttons_l2 = static_cast<uint8_t>(live.values[4]);
			data->analog_buttons_r2 = static_cast<uint8_t>(live.values[5]);
			data->connected         = true;
			data->timestamp         = LibKernel::KernelGetProcessTime();
			data->connected_count   = std::max<uint8_t>(data->connected_count, 1);
		}
	}
}

// In cycle order, starting at the PS5 default.
constexpr std::array SPEAKER_VOLUME = {1.0f, 0.0f, 0.02f, 0.12f, 0.42f};
constexpr std::array INTENSITY      = {1.0f, 0.0f, 0.33f, 0.66f};

void CycleSetting(Setting setting) {
	if (g_controller != nullptr) {
		g_controller->CycleSetting(setting);
	}
	if (g_controller2 != nullptr) {
		g_controller2->ApplySetting(setting);
	}
}

float GetSettingScale(Setting setting) {
	return g_controller != nullptr ? g_controller->GetSettingScale(setting) : 1.0f;
}

void GameController::CycleSetting(Setting setting) {
	Common::LockGuard lock(m_mutex);
	auto&             step = m_setting_steps[static_cast<size_t>(setting)];
	const auto count = setting == Setting::SpeakerVolume ? SPEAKER_VOLUME.size() : INTENSITY.size();
	step.store((step.load(std::memory_order_relaxed) + 1) % count, std::memory_order_relaxed);
	if (setting == Setting::VibrationIntensity) {
		ApplyVibration();
	} else if (setting == Setting::TriggerEffectIntensity) {
		(void)SendTriggerEffect(m_trigger_effect);
	}
}

void GameController::ApplySetting(Setting setting) {
	Common::LockGuard lock(m_mutex);
	if (setting == Setting::VibrationIntensity) {
		ApplyVibration();
	} else if (setting == Setting::TriggerEffectIntensity) {
		(void)SendTriggerEffect(m_trigger_effect);
	}
}

float GameController::GetSettingScale(Setting setting) const {
	// The setting hotkeys cycle player 1's steps; player 2's pad follows them.
	if (m_player != 0 && g_controller != nullptr) {
		return g_controller->GetSettingScale(setting);
	}
	const auto step = m_setting_steps[static_cast<size_t>(setting)].load(std::memory_order_relaxed);
	if (setting == Setting::SpeakerVolume) {
		// The old speaker level matches the PS5 slider's midpoint. Give the upper
		// half of the global slider up to 6 dB of extra software gain.
		return SPEAKER_VOLUME[step] * (Config::GetControllerSpeakerVolume() / 50.0f);
	}
	if (setting == Setting::VibrationIntensity) {
		return INTENSITY[step] * (Config::GetControllerVibrationIntensity() / 100.0f);
	}
	return INTENSITY[step];
}

static uint8_t Scale(uint8_t value, float scale) {
	if (value == 0 || scale == 0.0f) {
		return 0;
	}
	return static_cast<uint8_t>(std::max(1L, std::lround(value * scale)));
}

static bool trigger_effect_zones(uint8_t* effect, const uint8_t* strengths, float scale,
                                 uint8_t type, uint8_t frequency = 0) {
	uint16_t active = 0;
	uint32_t packed = 0;
	for (int i = 0; i < 10; i++) {
		if (strengths[i] > 8) {
			return false;
		}
		const auto strength = Scale(strengths[i], scale);
		if (strength != 0) {
			active |= static_cast<uint16_t>(1u << i);
			packed |= static_cast<uint32_t>(strength - 1u) << (3 * i);
		}
	}

	effect[0] = active != 0 && (type != 0x26 || frequency != 0) ? type : 0x05;
	effect[1] = static_cast<uint8_t>(active);
	effect[2] = static_cast<uint8_t>(active >> 8u);
	effect[3] = static_cast<uint8_t>(packed);
	effect[4] = static_cast<uint8_t>(packed >> 8u);
	effect[5] = static_cast<uint8_t>(packed >> 16u);
	effect[6] = static_cast<uint8_t>(packed >> 24u);
	effect[9] = frequency;
	return true;
}

static bool trigger_effect_to_dualsense(const PadTriggerEffectCommand& command, uint8_t* effect,
                                        float scale) {
	std::memset(effect, 0, 11);
	effect[0] = 0x05;

	uint8_t strengths[10] = {};
	switch (command.mode) {
		case 0: return true;
		case 1:
			if (command.data[0] > 9 || command.data[1] > 8) {
				return false;
			}
			std::fill(strengths + command.data[0], strengths + 10, command.data[1]);
			return trigger_effect_zones(effect, strengths, scale, 0x21);
		case 2: {
			const auto start    = command.data[0];
			const auto end      = command.data[1];
			const auto strength = command.data[2];
			if (start < 2 || start > 7 || end <= start || end > 8 || strength > 8) {
				return false;
			}
			const auto scaled = Scale(strength, scale);
			if (scaled == 0) {
				return true;
			}
			const uint16_t zones = static_cast<uint16_t>((1u << start) | (1u << end));
			effect[0]            = 0x25;
			effect[1]            = static_cast<uint8_t>(zones);
			effect[2]            = static_cast<uint8_t>(zones >> 8u);
			effect[3]            = scaled - 1u;
			return true;
		}
		case 3:
			if (command.data[0] > 9 || command.data[1] > 8) {
				return false;
			}
			std::fill(strengths + command.data[0], strengths + 10, command.data[1]);
			return trigger_effect_zones(effect, strengths, scale, 0x26, command.data[2]);
		case 4: return trigger_effect_zones(effect, command.data, scale, 0x21);
		case 5: {
			const int start          = command.data[0];
			const int end            = command.data[1];
			const int start_strength = command.data[2];
			const int end_strength   = command.data[3];
			if (start > 8 || end <= start || end > 9 || start_strength < 1 || start_strength > 8 ||
			    end_strength < 1 || end_strength > 8) {
				return false;
			}
			for (int i = start; i < 10; i++) {
				const int delta  = (end_strength - start_strength) * (i - start);
				const int length = end - start;
				strengths[i]     = static_cast<uint8_t>(
				    i >= end ? end_strength
				             : start_strength +
				                   (delta + (delta < 0 ? -length / 2 : length / 2)) / length);
			}
			return trigger_effect_zones(effect, strengths, scale, 0x21);
		}
		case 6: return trigger_effect_zones(effect, command.data + 1, scale, 0x26, command.data[0]);
		default: return false;
	}
}

enum TriggerState : int32_t {
	TRIGGER_STATE_OFF               = 0,
	TRIGGER_STATE_FEEDBACK_STANDBY  = 1,
	TRIGGER_STATE_FEEDBACK_ACTIVE   = 2,
	TRIGGER_STATE_WEAPON_STANDBY    = 3,
	TRIGGER_STATE_WEAPON_PULLING    = 4,
	TRIGGER_STATE_WEAPON_FIRED      = 5,
	TRIGGER_STATE_VIBRATION_STANDBY = 6,
	TRIGGER_STATE_VIBRATION_ACTIVE  = 7,
};

static int32_t TriggerEffectState(const PadTriggerEffectCommand& command, int value,
                                  int32_t previous) {
	// Trigger positions use nonuniform travel ranges, with endpoints at 0 and 255.
	const int pos = value == 0 ? 0 : value == 255 ? 9 : 1 + value / 32;
	switch (command.mode) {
		case 1: // feedback: resistance from position data[0], strength data[1]
			return command.data[1] != 0 && pos >= command.data[0] ? TRIGGER_STATE_FEEDBACK_ACTIVE
			                                                      : TRIGGER_STATE_FEEDBACK_STANDBY;
		case 2: // weapon: resistance from data[0], released at data[1]
			if (value < command.data[0] * 32) {
				return TRIGGER_STATE_WEAPON_STANDBY;
			}
			return previous == TRIGGER_STATE_WEAPON_FIRED ||
			               value >= std::min(command.data[1] * 32, 254)
			           ? TRIGGER_STATE_WEAPON_FIRED
			           : TRIGGER_STATE_WEAPON_PULLING;
		case 3: // vibration from position data[0], amplitude data[1], frequency data[2]
			return command.data[1] != 0 && command.data[2] != 0 && pos >= command.data[0]
			           ? TRIGGER_STATE_VIBRATION_ACTIVE
			           : TRIGGER_STATE_VIBRATION_STANDBY;
		case 4: // multiple-position feedback: strength per position
			return command.data[pos] != 0 ? TRIGGER_STATE_FEEDBACK_ACTIVE
			                              : TRIGGER_STATE_FEEDBACK_STANDBY;
		case 5: // slope feedback between data[0] and data[1]
			return pos >= command.data[0] && pos < command.data[1] ? TRIGGER_STATE_FEEDBACK_ACTIVE
			                                                       : TRIGGER_STATE_FEEDBACK_STANDBY;
		case 6: // multiple-position vibration: frequency data[0], amplitude per position
			return command.data[0] != 0 && command.data[1 + pos] != 0
			           ? TRIGGER_STATE_VIBRATION_ACTIVE
			           : TRIGGER_STATE_VIBRATION_STANDBY;
		default: return TRIGGER_STATE_OFF;
	}
}

static void ReleaseSeats();

void Initialize() {
	EXIT_IF(g_controller != nullptr);

	g_controller = new GameController(0);
	g_controller->Connect(HOST_INPUT_CONTROLLER_ID);

	if (Config::TwoPlayers()) {
		// Player 2's port reports no controller until a second gamepad connects.
		g_controller2 = new GameController(1);
		std::printf(Player1OnKeyboard() ? "pad: two players on: user %d is player 1 (keyboard), "
		                                  "user %d is player 2 (first gamepad)\n"
		                                : "pad: two players on: user %d is player 1 (keyboard and first gamepad), "
		                                  "user %d is player 2 (second gamepad)\n",
		            Config::GetPlayerUserId(0), Config::GetPlayerUserId(1));
		std::fflush(stdout);
	}
}

void Shutdown() {
	EmergencyShutdown();
	delete g_controller2;
	g_controller2 = nullptr;
	delete g_controller;
	g_controller = nullptr;
}

void EmergencyShutdown() {
	if (g_controller2 != nullptr) {
		ReleaseSeats();
	}
	if (g_controller != nullptr) {
		g_controller->ReleaseHostPads();
	}
	if (g_controller2 != nullptr) {
		g_p2_device.store(-1, std::memory_order_relaxed);
		g_controller2->ReleaseHostPads();
	}
}

void GameController::Connect(int id) {
	Common::LockGuard lock(m_mutex);

	if (std::find(m_connected_ids.begin(), m_connected_ids.end(), id) != m_connected_ids.end()) {
		return;
	}

	m_connected_ids.push_back(id);

	if (id != HOST_INPUT_CONTROLLER_ID) {
		if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id));
		    pad != nullptr) {
			if (const auto& color = Config::GetControllerColor()) {
				(void)SDL_SetGamepadLED(pad, (*color)[0], (*color)[1], (*color)[2]);
			}
			for (auto sensor: {SDL_SENSOR_ACCEL, SDL_SENSOR_GYRO}) {
				if (SDL_GamepadHasSensor(pad, sensor) &&
				    !SDL_SetGamepadSensorEnabled(pad, sensor, true)) {
					LOGF("\t enabling controller sensor failed: %s\n", SDL_GetError());
				}
			}
		}
	}

	CheckActive();
}

void GameController::Disconnect(int id) {
	Common::LockGuard lock(m_mutex);

	const auto it = std::find(m_connected_ids.begin(), m_connected_ids.end(), id);
	EXIT_IF(it == m_connected_ids.end());

	m_connected_ids.erase(it);

	CheckActive();
}

void GameController::CheckActive() {
	int  new_active_id = -1;
	bool new_connected = false;

	if (!m_connected_ids.empty()) {
		new_active_id = m_connected_ids[0];
		for (const auto id: m_connected_ids) {
			if (id != HOST_INPUT_CONTROLLER_ID) {
				new_active_id = id;
				break;
			}
		}
		new_connected = true;
	}

	if (m_connected == new_connected && m_active_id == new_active_id) {
		return;
	}
	if (!m_connected && new_connected) {
		m_connected_count++;
	}
	m_active_id     = new_active_id;
	m_connected     = new_connected;
	m_state         = {};
	m_gyro_time     = 0;
	m_up_reference_valid = false;
	m_states_num    = 0;
	m_first_state   = 0;
	m_next_touch_id = 1;
	m_vibration          = {};
	m_vibration_until    = 0;
	m_audio_haptics       = {};
	m_audio_haptics_until = 0;
	m_audio_lp            = 0.0f;
	m_last_rumble_send_ms = 0;
	m_last_rumble_sent    = {};
	m_trigger_effect     = {};
	m_trigger_state      = {};
}

void GameController::AddState() {
	if (m_states_num >= STATES_MAX) {
		m_states_num  = STATES_MAX - 1;
		m_first_state = (m_first_state + 1) % STATES_MAX;
	}

	const auto index  = (m_first_state + m_states_num) % STATES_MAX;
	m_states[index]   = m_state;
	m_obtained[index] = false;
	m_states_num++;
}

void GameController::Button(int id, uint32_t button, bool down) {
	Common::LockGuard lock(m_mutex);

	// The keyboard shares the player-1 pad with the active gamepad.
	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		m_state.time = LibKernel::KernelGetProcessTime();

		m_state.buttons = down ? m_state.buttons | button : m_state.buttons & ~button;

		AddState();
	}
}

void GameController::Axis(int id, Controller::Axis axis, int value) {
	Common::LockGuard lock(m_mutex);

	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		m_state.time = LibKernel::KernelGetProcessTime();

		int axis_id = static_cast<int>(axis);

		EXIT_IF(axis_id < 0 || axis_id >= static_cast<int>(Controller::Axis::AxisMax));

		m_state.axes[axis_id] = value;

		uint32_t trigger = 0;
		if (axis == Controller::Axis::TriggerLeft) {
			trigger = PAD_BUTTON_L2;
		} else if (axis == Controller::Axis::TriggerRight) {
			trigger = PAD_BUTTON_R2;
		}
		if (trigger != 0) {
			m_state.buttons = value > 0 ? m_state.buttons | trigger : m_state.buttons & ~trigger;
			if (PadTriggerDebug()) [[unlikely]] {
				static int last[2] = {-100, -100};
				auto&      previous = last[trigger == PAD_BUTTON_L2 ? 0 : 1];
				if (std::abs(value - previous) >= 32 || ((value == 0 || value == 255) && value != previous)) {
					std::printf("pad-trigger: t=%.2f %s value=%d\n",
					            static_cast<double>(LibKernel::KernelGetProcessTime()) / 1e6,
					            trigger == PAD_BUTTON_L2 ? "L2" : "R2", value);
					previous = value;
				}
			}
			UpdateTriggerEffectState();
		}

		AddState();
	}
}

void GameController::RightStick(int id, int x, int y) {
	Common::LockGuard lock(m_mutex);

	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID) {
		m_state.time                                 = LibKernel::KernelGetProcessTime();
		m_state.axes[static_cast<int>(Axis::RightX)] = x;
		m_state.axes[static_cast<int>(Axis::RightY)] = y;
		AddState();
	}
}

void GameController::TouchPad(int id, int finger, bool down, float x, float y) {
	if (finger < 0 || finger >= 2) {
		return;
	}

	Common::LockGuard lock(m_mutex);
	if (m_active_id == id || id == HOST_INPUT_CONTROLLER_ID || id == HOST_MOUSE_TOUCH_ID) {
		auto& touch  = m_state.touch[finger];
		m_state.time = LibKernel::KernelGetProcessTime();
		if (down && !touch.down) {
			touch.id        = m_next_touch_id;
			m_next_touch_id = m_next_touch_id == 127 ? 1 : m_next_touch_id + 1;
		}
		touch.down = down;
		touch.x    = static_cast<uint16_t>(std::clamp(x, 0.0f, 1.0f) * 1920.0f);
		touch.y    = static_cast<uint16_t>(std::clamp(y, 0.0f, 1.0f) * 943.0f);
		if (id == HOST_INPUT_CONTROLLER_ID) {
			m_state.buttons = down ? m_state.buttons | PAD_BUTTON_TOUCH_PAD
			                       : m_state.buttons & ~PAD_BUTTON_TOUCH_PAD;
		}
		AddState();
	}
}

namespace {

using Vec3 = std::array<float, 3>;
using Quat = std::array<float, 4>; // x, y, z, w

Vec3 QuatRotate(const Quat& q, const Vec3& v) {
	const Vec3 t {2.0f * (q[1] * v[2] - q[2] * v[1]), 2.0f * (q[2] * v[0] - q[0] * v[2]),
	              2.0f * (q[0] * v[1] - q[1] * v[0])};
	return {v[0] + q[3] * t[0] + (q[1] * t[2] - q[2] * t[1]),
	        v[1] + q[3] * t[1] + (q[2] * t[0] - q[0] * t[2]),
	        v[2] + q[3] * t[2] + (q[0] * t[1] - q[1] * t[0])};
}

Quat QuatConjugate(const Quat& q) {
	return {-q[0], -q[1], -q[2], q[3]};
}

float Length(const Vec3& v) {
	return std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
}

} // namespace

void GameController::Motion(int id, Sensor sensor, const float* data, uint64_t time_us) {
	Common::LockGuard lock(m_mutex);
	if (id != m_active_id || !m_motion_enabled) {
		return;
	}

	// Convert acceleration to G; angular velocity is already in rad/s.
	if (sensor == Sensor::Accel) {
		for (int i = 0; i < 3; i++) {
			m_state.accel[i] = data[i] / SDL_STANDARD_GRAVITY;
		}
		// Capture gravity near 1 G to limit interference from linear acceleration.
		const float magnitude = Length(m_state.accel);
		if (!m_up_reference_valid && magnitude > 0.9f && magnitude < 1.1f) {
			const Vec3 up {m_state.accel[0] / magnitude, m_state.accel[1] / magnitude,
			               m_state.accel[2] / magnitude};
			m_up_reference       = QuatRotate(m_state.orientation, up);
			m_up_reference_valid = true;
		}
	} else {
		std::copy_n(data, 3, m_state.gyro.begin());
		// Mahony tilt correction; heading is unobservable and reported gyro values stay raw.
		auto        rate      = m_state.gyro;
		const float magnitude = Length(m_state.accel);
		if (m_up_reference_valid && magnitude > 0.8f && magnitude < 1.2f) {
			const Vec3 measured {m_state.accel[0] / magnitude, m_state.accel[1] / magnitude,
			                     m_state.accel[2] / magnitude};
			const Vec3 predicted = QuatRotate(QuatConjugate(m_state.orientation), m_up_reference);
			rate[0] += measured[1] * predicted[2] - measured[2] * predicted[1];
			rate[1] += measured[2] * predicted[0] - measured[0] * predicted[2];
			rate[2] += measured[0] * predicted[1] - measured[1] * predicted[0];
		}
		// Do not extrapolate a single sample across lost reports (e.g. loss of window focus).
		constexpr uint64_t max_gyro_interval_us = 100000;
		if (m_gyro_time != 0 && time_us > m_gyro_time &&
		    time_us - m_gyro_time <= max_gyro_interval_us) {
			const float dt         = static_cast<float>(time_us - m_gyro_time) * 0.000001f;
			const float speed      = Length(rate);
			const float half_angle = speed * dt * 0.5f;
			const float scale      = speed > 0.0f ? std::sin(half_angle) / speed : 0.0f;
			const float x          = rate[0] * scale;
			const float y          = rate[1] * scale;
			const float z          = rate[2] * scale;
			const float w          = std::cos(half_angle);
			const auto  q          = m_state.orientation;
			// Accumulate body-local rotation relative to connection / orientation reset.
			m_state.orientation = {q[3] * x + q[0] * w + q[1] * z - q[2] * y,
			                       q[3] * y - q[0] * z + q[1] * w + q[2] * x,
			                       q[3] * z + q[0] * y - q[1] * x + q[2] * w,
			                       q[3] * w - q[0] * x - q[1] * y - q[2] * z};
			float length        = 0.0f;
			for (float value: m_state.orientation) {
				length += value * value;
			}
			length = std::sqrt(length);
			for (float& value: m_state.orientation) {
				value /= length;
			}
		}
		m_gyro_time = time_us;
	}
	m_state.time = LibKernel::KernelGetProcessTime();
	AddState();
}

void GameController::SetMotionSensorState(bool enable) {
	Common::LockGuard lock(m_mutex);
	if (m_motion_enabled != enable) {
		m_motion_enabled     = enable;
		m_gyro_time          = 0;
		m_state.accel        = {0.0f, 1.0f, 0.0f};
		m_state.gyro         = {};
		m_up_reference_valid = false;
		m_state.time         = LibKernel::KernelGetProcessTime();
		AddState();
	}
}

void GameController::ResetOrientation() {
	Common::LockGuard lock(m_mutex);
	m_state.orientation  = {0.0f, 0.0f, 0.0f, 1.0f};
	m_gyro_time          = 0;
	m_up_reference_valid = false;
	m_state.time        = LibKernel::KernelGetProcessTime();
	AddState();
}

void GameController::ResetInputState() {
	Common::LockGuard lock(m_mutex);
	m_state.buttons = 0;
	std::fill_n(m_state.axes, 4, 128);
	std::fill_n(m_state.axes + 4, 2, 0);
	UpdateTriggerEffectState();
	for (auto& touch: m_state.touch) {
		touch = {};
	}
	m_state.time    = LibKernel::KernelGetProcessTime();
	m_states_num    = 0;
	m_first_state   = 0;
	m_next_touch_id = 1;
	AddState();
}

void GameController::ReleaseHostPads() {
	Common::LockGuard lock(m_mutex);
	if (m_player == 0) {
		DualSenseHaptics::Shutdown();
	}

	std::vector<SDL_Gamepad*> pads;
	for (const auto id: m_connected_ids) {
		if (id == HOST_INPUT_CONTROLLER_ID) {
			continue;
		}
		if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id));
		    pad != nullptr) {
			if (SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
				DualSenseEffects effect {};
				effect.enable_bits     = 0x0c;
				effect.right_trigger[0] = 0x05;
				effect.left_trigger[0]  = 0x05;
				(void)SDL_SendGamepadEffect(pad, &effect, sizeof(effect));
			}
			(void)SDL_RumbleGamepad(pad, 0, 0, 0);
			(void)SDL_SetGamepadLED(pad, 0, 0, 0);
			pads.push_back(pad);
		}
	}

	if (!pads.empty()) {
		SDL_Delay(RELEASE_FLUSH_MS);
		for (auto* pad: pads) {
			SDL_CloseGamepad(pad);
		}
	}

	m_connected_ids.clear();
	CheckActive();
}

void GameController::SetVibration(uint8_t large_motor, uint8_t small_motor) {
	Common::LockGuard lock(m_mutex);
	m_vibration       = {large_motor, small_motor};
	m_vibration_until = SDL_GetTicks() + RUMBLE_DURATION_MS;
	ApplyVibration();
}

void GameController::ApplyVibration(bool from_audio_haptics) {
	const auto now = SDL_GetTicks();
	const auto duration =
	    m_vibration_until > now ? static_cast<uint32_t>(m_vibration_until - now) : 0;
	// KYTY_PAD_VIBRATION=0: no rumble either (see AudioOutOpen for the haptic ports).
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_PAD_VIBRATION");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	const auto scale =
	    duration != 0 && enabled ? GetSettingScale(Setting::VibrationIntensity) : 0.0f;
	const auto large_motor = Scale(m_vibration[0], scale);
	const auto small_motor = Scale(m_vibration[1], scale);
	// The DualSense haptics session is player 1's alone; player 2's pad rumbles through SDL.
	if (m_player == 0 &&
	    DualSenseHaptics::SetVibration(m_active_id, large_motor, small_motor, duration)) {
		return;
	}

	if (m_active_id == HOST_INPUT_CONTROLLER_ID) {
		return;
	}

	auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	if (pad == nullptr) {
		return;
	}

	const uint32_t haptics_dur =
	    m_audio_haptics_until > now ? static_cast<uint32_t>(m_audio_haptics_until - now) : 0;
	const uint8_t haptics_large = (haptics_dur != 0 && enabled) ? m_audio_haptics[0] : 0;
	const uint8_t haptics_small = (haptics_dur != 0 && enabled) ? m_audio_haptics[1] : 0;

	const uint8_t final_large = std::max(large_motor, haptics_large);
	const uint8_t final_small = std::max(small_motor, haptics_small);
	uint32_t      final_dur   = duration;
	if (haptics_dur != 0 && (haptics_large > large_motor || haptics_small > small_motor)) {
		final_dur = duration != 0 ? std::min(duration, haptics_dur) : haptics_dur;
	}
	if (final_large == 0 && final_small == 0) {
		final_dur = 0;
	}

	if (from_audio_haptics) {
		const bool edge = (final_large == 0 && final_small == 0) !=
		                  (m_last_rumble_sent[0] == 0 && m_last_rumble_sent[1] == 0);
		const int diff = std::max(std::abs(int(final_large) - int(m_last_rumble_sent[0])),
		                          std::abs(int(final_small) - int(m_last_rumble_sent[1])));
		if (!edge && (now - m_last_rumble_send_ms) < 16 && diff < 12) {
			return;
		}
	}

	const auto large = static_cast<uint16_t>(final_large * 0x101U);
	const auto small = static_cast<uint16_t>(final_small * 0x101U);
	if (!SDL_RumbleGamepad(pad, large, small, final_dur)) {
		LOGF("\t rumble failed: %s\n", SDL_GetError());
	} else {
		m_last_rumble_send_ms = now;
		m_last_rumble_sent    = {final_large, final_small};
	}
}

bool GameController::SetAudioHaptics(const void* data, uint32_t frames, uint32_t channels,
                                     bool is_float, uint32_t freq, const int* volume, float gain,
                                     const float* gains) {
	if (data == nullptr || frames == 0 || channels == 0 || freq == 0 || volume == nullptr) {
		return false;
	}
	Common::LockGuard lock(m_mutex);
	if (m_active_id == HOST_INPUT_CONTROLLER_ID) {
		return false;
	}
	auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	if (pad == nullptr || SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
		return false;
	}

	// 1-pole lowpass at ~150 Hz splits low-frequency thump (large motor) from crisp transients (small motor).
	constexpr float CUTOFF_RAD = 2.0f * 3.14159265f * 150.0f;
	const float     alpha      = CUTOFF_RAD / (CUTOFF_RAD + static_cast<float>(freq));
	const uint32_t  ch_used    = std::min<uint32_t>(channels, 2);
	float           lp         = m_audio_lp;
	double          low_sq     = 0.0;
	double          high_sq    = 0.0;

	for (uint32_t f = 0; f < frames; f++) {
		float mono = 0.0f;
		for (uint32_t c = 0; c < ch_used; c++) {
			const size_t idx = static_cast<size_t>(f) * channels + c;
			float        v   = is_float ? static_cast<const float*>(data)[idx]
			                            : static_cast<const int16_t*>(data)[idx] / 32768.0f;
			v *= (volume[c] / 32768.0f) * gain * (gains != nullptr ? gains[c] : 1.0f);
			mono += v;
		}
		mono /= static_cast<float>(ch_used);
		if (!std::isfinite(mono)) {
			mono = 0.0f;
		}
		lp += alpha * (mono - lp);
		const float hp = mono - lp;
		low_sq += static_cast<double>(lp) * lp;
		high_sq += static_cast<double>(hp) * hp;
	}
	m_audio_lp = lp;

	const auto rms_to_u8 = [](double sq, uint32_t n) -> uint8_t {
		const float rms = static_cast<float>(std::sqrt(sq / static_cast<double>(n)));
		if (rms < 0.01f) {
			return 0;
		}
		return static_cast<uint8_t>(std::lround(std::clamp(rms * 2.0f, 0.0f, 1.0f) * 255.0f));
	};

	const uint8_t large = rms_to_u8(low_sq, frames);
	const uint8_t small = rms_to_u8(high_sq, frames);
	const auto    now   = SDL_GetTicks();
	if (large == 0 && small == 0) {
		if (m_audio_haptics[0] == 0 && m_audio_haptics[1] == 0) {
			return true;
		}
		m_audio_haptics       = {0, 0};
		m_audio_haptics_until = 0;
	} else {
		const uint64_t block_ms = (1000ULL * frames) / freq;
		m_audio_haptics         = {large, small};
		m_audio_haptics_until   = now + std::max<uint64_t>(block_ms * 2, 60);
	}
	ApplyVibration(true);
	return true;
}

int GameController::GetActiveControllerId() {
	Common::LockGuard lock(m_mutex);
	return m_active_id;
}

void GameController::SetLightBar(uint8_t r, uint8_t g, uint8_t b) {
	Common::LockGuard lock(m_mutex);
	if (const auto& color = Config::GetControllerColor()) {
		r = (*color)[0];
		g = (*color)[1];
		b = (*color)[2];
	}
	if (auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	    pad != nullptr) {
		(void)SDL_SetGamepadLED(pad, r, g, b);
	}
}

bool GameController::SetTriggerEffect(const PadTriggerEffectParam& param) {
	Common::LockGuard lock(m_mutex);
	const bool sent = SendTriggerEffect(param);
	if (PadTriggerDebug()) [[unlikely]] {
		for (int i = 0; i < 2; i++) {
			if ((param.trigger_mask & (1u << i)) == 0) {
				continue;
			}
			const auto& command = param.command[i];
			std::printf("pad-trigger: t=%.2f %s mode=%u data=", static_cast<double>(LibKernel::KernelGetProcessTime()) / 1e6,
			            i == 0 ? "L2" : "R2", command.mode);
			for (int b = 0; b < 12; b++) {
				std::printf("%02x", command.data[b]);
			}
			std::printf(" sent=%d\n", sent ? 1 : 0);
		}
	}
	if (!sent) {
		return false;
	}
	for (int i = 0; i < 2; i++) {
		if ((param.trigger_mask & (1u << i)) != 0) {
			m_trigger_effect.trigger_mask |= static_cast<uint8_t>(1u << i);
			m_trigger_effect.command[i] = param.command[i];
		}
	}
	UpdateTriggerEffectState();
	return true;
}

void GameController::GetTriggerEffectState(PadTriggerEffectStateInformation* info) {
	Common::LockGuard lock(m_mutex);
	*info = m_trigger_state;
}

void GameController::UpdateTriggerEffectState() {
	// Track every input event so a weapon remains fired even when the game polls after release
	// starts.
	for (int i = 0; i < 2; i++) {
		m_trigger_state.state[i] = TriggerEffectState(
		    m_trigger_effect.command[i], m_state.axes[static_cast<int>(Axis::TriggerLeft) + i],
		    m_trigger_state.state[i]);
	}
}

bool GameController::SendTriggerEffect(const PadTriggerEffectParam& param) {
	if ((param.trigger_mask & ~0x03u) != 0) {
		return false;
	}

	DualSenseEffects effect {};
	const auto       scale = GetSettingScale(Setting::TriggerEffectIntensity);
	if ((param.trigger_mask & 0x01u) != 0) {
		effect.enable_bits |= 0x08;
		if (!trigger_effect_to_dualsense(param.command[0], effect.left_trigger, scale)) {
			return false;
		}
	}
	if ((param.trigger_mask & 0x02u) != 0) {
		effect.enable_bits |= 0x04;
		if (!trigger_effect_to_dualsense(param.command[1], effect.right_trigger, scale)) {
			return false;
		}
	}
	if (effect.enable_bits == 0) {
		return true;
	}
	// KYTY_PAD_TRIGGERS=0 (DualSense Fix off): the triggers get the "off" effect (mode 0) instead,
	// so they never resist; the game still sees the effect state it set.
	static const bool triggers = [] {
		const char* text = KYTY_GETENV("KYTY_PAD_TRIGGERS");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	if (!triggers) {
		std::memset(&effect.left_trigger, 0, sizeof(effect.left_trigger));
		std::memset(&effect.right_trigger, 0, sizeof(effect.right_trigger));
	}

	auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(m_active_id));
	if (pad != nullptr && SDL_GetGamepadType(pad) == SDL_GAMEPAD_TYPE_PS5) {
		(void)SDL_SendGamepadEffect(pad, &effect, sizeof(effect));
	}
	return true;
}

void GameController::SetLost(bool lost) {
	// KYTY_PAD_LOST=0: the game is not told (as up to v1.3.7).
	static const bool tell = [] {
		const char* text = KYTY_GETENV("KYTY_PAD_LOST");
		return text == nullptr || std::strcmp(text, "0") != 0;
	}();
	Common::LockGuard lock(m_mutex);
	if (m_lost && !lost) {
		m_returns++;
	}
	m_lost = lost && tell;
}

bool GameController::Present() {
	if (m_lost) {
		// CheckActive emptied the state when the gamepad went, so what is there now comes from the keyboard.
		const auto used = [](const ControllerState& state) {
			const auto* axes = state.axes;
			return state.buttons != 0 || std::any_of(axes, axes + 4, [](int value) { return value != 128; });
		};
		bool key = used(m_state);
		for (uint32_t i = 0; i < m_states_num && !key; i++) {
			key = used(m_states[(m_first_state + i) % STATES_MAX]);
		}
		if (key) {
			m_lost = false;
			m_returns++;
		}
	}
	return m_connected && !m_lost;
}

void GameController::WatchRead(bool list) {
	const auto now = SDL_GetTicks();
	if (m_watch_read_ms != 0) {
		m_watch.longest_ms = std::max<uint64_t>(m_watch.longest_ms, now - m_watch_read_ms);
	}
	m_watch_read_ms = now;
	(list ? m_watch.list_reads : m_watch.state_reads)++;
	if (m_states_num == 0) {
		m_watch_buttons = m_state.buttons; // (A gamepad came or went.)
		return;
	}
	const auto at = [this](uint32_t i) -> const ControllerState& { return m_states[(m_first_state + i) % STATES_MAX]; };
	uint32_t   from = m_states_num;
	while (from > 0 && at(from - 1).time > m_watch_time) {
		from--;
	}
	m_watch.full += from == 0 && m_states_num == STATES_MAX;
	uint32_t pressed = 0;
	for (uint32_t i = from; i < m_states_num; i++) {
		const uint32_t down = at(i).buttons & ~m_watch_buttons;
		m_watch.presses += static_cast<uint32_t>(std::popcount(down));
		if (!list) {
			m_watch.lost += static_cast<uint32_t>(std::popcount(down & pressed)); // (Twice since the last read.)
		}
		pressed |= down;
		m_watch_buttons = at(i).buttons;
	}
	if (!list) {
		m_watch.lost += static_cast<uint32_t>(std::popcount(pressed & ~m_state.buttons));
	}
	m_watch_time = at(m_states_num - 1).time;
}

GameController::Watch GameController::TakeWatch(bool* lost) {
	Common::LockGuard lock(m_mutex);
	*lost = m_lost;
	return std::exchange(m_watch, {});
}

void GameController::GetConnectionInfo(bool* flag, int* count) {
	EXIT_IF(flag == nullptr);
	EXIT_IF(count == nullptr);

	Common::LockGuard lock(m_mutex);

	*flag  = Present();
	*count = m_connected_count + m_returns;
}

void GameController::ReadState(ControllerState* state, bool* flag, int* count, bool counted) {
	EXIT_IF(flag == nullptr);
	EXIT_IF(count == nullptr);
	EXIT_IF(state == nullptr);

	Common::LockGuard lock(m_mutex);

	if (counted && PlayersWatched()) {
		WatchRead(false);
	}
	*flag  = Present();
	*count = m_connected_count + m_returns;
	*state = m_state;
}

int GameController::ReadStates(ControllerState* states, int states_num, bool* flag, int* count) {
	EXIT_IF(flag == nullptr);
	EXIT_IF(count == nullptr);
	EXIT_IF(states == nullptr);
	EXIT_IF(states_num < 1 || states_num > STATES_MAX);

	Common::LockGuard lock(m_mutex);

	if (PlayersWatched()) {
		WatchRead(true);
	}
	*flag  = Present();
	*count = m_connected_count + m_returns;

	int ret_num = 0;

	if (*flag) {
		if (m_states_num != 0) {
			for (uint32_t i = 0; i < m_states_num; i++) {
				if (ret_num >= states_num) {
					break;
				}
				auto index = (m_first_state + i) % STATES_MAX;
				if (!m_obtained[index]) {
					m_obtained[index] = true;

					states[ret_num++] = m_states[index];
				}
			}
		}
	}

	return ret_num;
}

// Two players: who has which gamepad. One that comes back after it was unplugged has a new number (SDL's instance id), so its
// player is found by what else is known of it.
namespace {

struct PadIdentity {
	std::string name, serial, path;
	SDL_GUID    kind {}; // The maker, the product and the way it is connected.
};

enum class Alike { No, Kind, Same };

Alike Compare(const PadIdentity& a, const PadIdentity& b) {
	if (!a.serial.empty() && !b.serial.empty()) {
		return a.serial == b.serial ? Alike::Same : Alike::No;
	}
	if (std::memcmp(&a.kind, &b.kind, sizeof(a.kind)) != 0) {
		return Alike::No;
	}
	// The place it is plugged into. "XInput#0" is no place: Windows gives the lowest free number to whoever comes first.
	return !a.path.empty() && a.path == b.path && !a.path.starts_with("XInput#") ? Alike::Same : Alike::Kind;
}

struct Seat {
	int         pad  = -1;
	bool        lost = false; // He had one, `last`, and it was unplugged.
	PadIdentity last;
	uint64_t    lost_at = 0;     // ms
	bool        alone   = false; // It came back to him while the other player's was still away.
};

// For the "pad-player" lines.
struct SeatCounts {
	uint32_t unplugs = 0; // since the last line
	uint32_t run_presses = 0, run_lost = 0, run_unplugs = 0;
};

struct Seats {
	std::recursive_mutex mutex; // The window thread's, and EmergencyShutdown's.
	std::array<Seat, 2>  seat;
	std::vector<int>     waiting; // Further gamepads, in the order they came.
	std::string          note_title, note_text;

	std::array<SeatCounts, 2> counts;
	uint32_t                  waiting_presses = 0; // since the last line
	uint64_t                  report_at       = 0; // ms, 0: no line yet

	uint64_t key_at = 0; // ms, player 1's last key and the last button of his gamepad
	uint64_t pad_at = 0;
};
Seats g_seats;

PadIdentity Identify(int id) {
	const auto  joystick = static_cast<SDL_JoystickID>(id);
	const auto  text     = [](const char* chars) { return std::string(chars != nullptr ? chars : ""); };
	PadIdentity identity {.name = text(SDL_GetGamepadNameForID(joystick)), .kind = SDL_GetGamepadGUIDForID(joystick)};
	if (auto* pad = SDL_GetGamepadFromID(joystick); pad != nullptr) {
		identity.serial = text(SDL_GetGamepadSerial(pad));
		identity.path   = text(SDL_GetGamepadPath(pad));
	}
	return identity;
}

// The player without a gamepad who gets this one: whose it was, else whose looked like it, else player 1 before player 2.
// -1: nobody needs one.
int ChooseSeat(const PadIdentity& pad) {
	int   best       = -1;
	Alike best_alike = Alike::No;
	for (int i = 0; i < 2; i++) {
		const auto& seat = g_seats.seat[i];
		if (seat.pad >= 0 || (i == 0 && Player1OnKeyboard())) {
			continue;
		}
		if (const auto alike = seat.lost ? Compare(seat.last, pad) : Alike::No; best < 0 || alike > best_alike) {
			best       = i;
			best_alike = alike;
		}
	}
	return best;
}

// Both gamepads are away: whether each goes back to its player. Only for what goes and comes by itself (a USB hub, a
// short break of Bluetooth): both went together and are soon back. Else the players did it, and the first one back is player 1's: that is
// how a host gets there whose guest's gamepad was the first.
bool WentByAccident() {
	constexpr uint64_t TOGETHER_MS = 2'000;
	constexpr uint64_t SOON_MS     = 10'000;
	const auto [first, second]     = std::minmax(g_seats.seat[0].lost_at, g_seats.seat[1].lost_at);
	return second - first <= TOGETHER_MS && SDL_GetTicks() - second <= SOON_MS;
}

void ForgetPads() {
	if (g_seats.key_at > g_seats.pad_at) {
		return; // Player 1 is there, at the keyboard: whoever comes back keeps his place.
	}
	for (auto& seat: g_seats.seat) {
		seat.last = {};
	}
}

void Sit(int player, int id, PadIdentity identity) {
	auto& seat = g_seats.seat[player];
	seat       = {.pad = id, .last = std::move(identity)};
	if (player == 0) {
		g_controller->Connect(id);
		g_controller->SetLost(false);
		g_seats.pad_at = SDL_GetTicks();
	} else {
		g_p2_device.store(id, std::memory_order_relaxed);
		g_controller2->Connect(id);
	}
	// (The launcher's log keeps the engine's output.)
	std::printf("pad: gamepad %d (%s) is player %d\n", id, seat.last.name.empty() ? "?" : seat.last.name.c_str(), player + 1);
	std::fflush(stdout);
}

void Note(std::string title, std::string text) {
	g_seats.note_title = std::move(title);
	g_seats.note_text  = std::move(text);
}

void ConnectPlayers(int id) {
	const std::scoped_lock lock(g_seats.mutex);
	if (id == g_seats.seat[0].pad || id == g_seats.seat[1].pad ||
	    std::find(g_seats.waiting.begin(), g_seats.waiting.end(), id) != g_seats.waiting.end()) {
		return;
	}
	if (g_seats.seat[0].lost && g_seats.seat[1].lost && !WentByAccident()) {
		ForgetPads();
	}
	auto      identity = Identify(id);
	const int player   = ChooseSeat(identity);
	if (player < 0) {
		g_seats.waiting.push_back(id);
		std::printf("pad: gamepad %d (%s) waits: nobody needs it\n", id, identity.name.empty() ? "?" : identity.name.c_str());
		std::fflush(stdout);
		return;
	}
	const bool back = g_seats.seat[player].lost;
	Sit(player, id, std::move(identity));
	g_seats.seat[player].alone     = back && g_seats.seat[1 - player].lost;
	g_seats.seat[1 - player].alone = false;
	if (back) {
		const auto& other = g_seats.seat[1 - player];
		auto        text  = g_seats.seat[player].last.name;
		if (other.lost) {
			text += player == 0 ? " (player 2 has no controller yet)" : " (player 1 has no controller yet)";
		}
		Note(player == 0 ? "Player 1: controller connected" : "Player 2: controller connected", std::move(text));
	}
}

void DisconnectPlayers(int id) {
	const std::scoped_lock lock(g_seats.mutex);
	if (std::erase(g_seats.waiting, id) != 0) {
		return;
	}
	const int player = id == g_seats.seat[0].pad ? 0 : id == g_seats.seat[1].pad ? 1 : -1;
	if (player < 0) {
		return;
	}
	auto& seat = g_seats.seat[player];
	seat.pad   = -1;
	seat.lost  = true;
	seat.lost_at = SDL_GetTicks();
	if (std::exchange(seat.alone, false) && g_seats.seat[1 - player].lost) {
		ForgetPads(); // Unplugged again with the other one still away: he wants the other place.
	}
	g_seats.counts[player].unplugs++;
	if (player == 0) {
		g_controller->Disconnect(id);
	} else {
		g_p2_device.store(-1, std::memory_order_relaxed);
		g_controller2->Disconnect(id);
	}
	std::printf("pad: gamepad %d removed, player %d has no gamepad\n", id, player + 1);
	std::fflush(stdout);
	const char* const title = player == 0 ? "Player 1: controller disconnected" : "Player 2: controller disconnected";
	if (!g_seats.waiting.empty()) {
		// A further gamepad that was waiting takes over.
		const int next = g_seats.waiting.front();
		g_seats.waiting.erase(g_seats.waiting.begin());
		Sit(player, next, Identify(next));
		Note(title, "The next controller takes over: " + g_seats.seat[player].last.name);
		return;
	}
	// His last press was a key: he plays with the keyboard, and only a gamepad beside it fell asleep.
	const bool at_keyboard = player == 0 && g_seats.key_at > g_seats.pad_at;
	if (player == 0 && !at_keyboard) {
		g_controller->SetLost(true);
	}
	if (g_seats.seat[1 - player].lost) {
		Note("Both controllers disconnected", "Connect player 1's controller first. The screen then says who is who.");
	} else if (at_keyboard) {
		Note(title, "The keyboard is still player 1's.");
	} else {
		Note(title, player == 0 ? "Connect it again. Or press a key to go on with the keyboard." : "Connect it again to go on.");
	}
}

std::string PadName(int player) {
	const auto& seat = g_seats.seat[player];
	return seat.pad < 0 ? player == 0 ? "keyboard" : "no controller" : seat.last.name.empty() ? "controller" : seat.last.name;
}

} // namespace

bool CanSwapPlayers() {
	return g_controller2 != nullptr && !Player1OnKeyboard();
}

void SwapPlayers() {
	if (!CanSwapPlayers()) {
		return;
	}
	const std::scoped_lock lock(g_seats.mutex);
	if (g_seats.seat[0].pad < 0 && g_seats.seat[1].pad < 0) {
		return;
	}
	std::swap(g_seats.seat[0], g_seats.seat[1]);
	const int one = g_seats.seat[0].pad;
	const int two = g_seats.seat[1].pad;
	(void)DualSenseHaptics::SetVibration(two, 0, 0, 0);
	for (const int id: {one, two}) {
		if (auto* pad = id >= 0 ? SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id)) : nullptr; pad != nullptr) {
			(void)SDL_RumbleGamepad(pad, 0, 0, 0); // The other player's.
		}
	}
	// The new one comes before the old one goes, so that the game does not see a player without a controller in between.
	if (one >= 0) {
		g_controller->Connect(one);
	}
	if (two >= 0) {
		g_controller2->Connect(two);
	}
	g_p2_device.store(two, std::memory_order_relaxed);
	if (two >= 0) {
		g_controller->Disconnect(two);
	}
	if (one >= 0) {
		g_controller2->Disconnect(one);
	}
	g_controller->SetLost(false); // Without a gamepad he has the keyboard: somebody has just chosen that.
	g_seats.pad_at        = SDL_GetTicks();
	g_seats.seat[0].alone = g_seats.seat[1].alone = false;
	const auto who = "Player 1: " + PadName(0) + ". Player 2: " + PadName(1) + ".";
	std::printf("pad: players swapped: gamepad %d is player 1, gamepad %d is player 2\n", one, two);
	std::fflush(stdout);
	Note("Players swapped", who);
}

// The waiting gamepads are nobody's: player 1's release turns them off and closes them, too.
static void ReleaseSeats() {
	const std::unique_lock lock(g_seats.mutex, std::try_to_lock);
	if (lock) {
		for (const int id: g_seats.waiting) {
			g_controller->Connect(id);
		}
		g_seats.waiting.clear();
		g_seats.seat = {};
		g_seats.note_title.clear();
		g_seats.counts          = {};
		g_seats.waiting_presses = 0;
		g_seats.report_at       = 0;
		g_seats.key_at = g_seats.pad_at = 0;
	}
}

static const char* PadKind(int id) {
	auto* pad = SDL_GetGamepadFromID(static_cast<SDL_JoystickID>(id));
	switch (pad != nullptr ? SDL_GetGamepadType(pad) : SDL_GAMEPAD_TYPE_UNKNOWN) {
		case SDL_GAMEPAD_TYPE_STANDARD: return "standard";
		case SDL_GAMEPAD_TYPE_XBOX360: return "xbox360";
		case SDL_GAMEPAD_TYPE_XBOXONE: return "xboxone";
		case SDL_GAMEPAD_TYPE_PS3: return "ps3";
		case SDL_GAMEPAD_TYPE_PS4: return "ps4";
		case SDL_GAMEPAD_TYPE_PS5: return "ps5";
		case SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO: return "switch";
		default: return "other";
	}
}

void NoteKey() {
	if (g_controller2 != nullptr) {
		const std::scoped_lock lock(g_seats.mutex);
		g_seats.key_at = SDL_GetTicks();
	}
}

void NotePress(int id) {
	if (g_controller2 != nullptr) {
		const std::scoped_lock lock(g_seats.mutex);
		if (id == g_seats.seat[0].pad) {
			g_seats.pad_at = SDL_GetTicks();
		}
		if (std::find(g_seats.waiting.begin(), g_seats.waiting.end(), id) != g_seats.waiting.end()) {
			g_seats.waiting_presses++;
		}
	}
}

// The two lines when it is time for them, else nothing.
static std::string PlayerLines() {
	constexpr uint64_t EVERY_MS = 30'000;
	if (!PlayersWatched()) {
		return {};
	}
	const std::scoped_lock lock(g_seats.mutex);
	const uint64_t         now = SDL_GetTicks();
	if (now < g_seats.report_at) {
		return {};
	}
	const bool first  = g_seats.report_at == 0;
	g_seats.report_at = now + EVERY_MS;
	if (first) {
		return {};
	}
	std::string text;
	uint32_t    reads = 0;
	for (int i = 0; i < 2; i++) {
		const auto& seat = g_seats.seat[i];
		auto&       all  = g_seats.counts[i];
		bool        lost = false;
		const auto  seen = (i == 0 ? g_controller : g_controller2)->TakeWatch(&lost);
		reads += seen.state_reads + seen.list_reads;
		all.run_presses += seen.presses;
		all.run_lost += seen.lost;
		all.run_unplugs += all.unplugs;
		std::array<char, 400> line {};
		// (Letters, digits and plain signs only: the launcher's report takes no others, see MeasurePlain there.)
		(void)std::snprintf(line.data(), line.size(),
		                    "pad-player %d: %s, reads %u (list %u), longest pause %llu ms, presses %u, lost %u, full %u, unplugs %u | "
		                    "run: presses %u, lost %u, unplugs %u",
		                    i + 1, seat.pad >= 0 ? PadKind(seat.pad) : lost || (seat.lost && i == 1) ? "lost" : i == 0 ? "keyboard" : "none",
		                    seen.state_reads + seen.list_reads, seen.list_reads, static_cast<unsigned long long>(seen.longest_ms), seen.presses,
		                    seen.lost, seen.full, std::exchange(all.unplugs, 0), all.run_presses, all.run_lost, all.run_unplugs);
		text += line.data();
		text += i == 0 ? "\n" : " | waiting " + std::to_string(g_seats.waiting.size()) + ", their presses " + std::to_string(std::exchange(g_seats.waiting_presses, 0)) + "\n";
	}
	// None while the game reads nothing (it loads, or hangs): its last lines are what a problem report shows.
	return reads != 0 ? text : std::string();
}

void ReportPlayers() {
	if (const auto text = PlayerLines(); !text.empty()) {
		std::fwrite(text.data(), 1, text.size(), stdout);
		std::fflush(stdout);
	}
}

bool TakePlayerNote(std::string* title, std::string* text) {
	if (g_controller2 == nullptr) {
		return false;
	}
	const std::scoped_lock lock(g_seats.mutex);
	if (g_seats.note_title.empty()) {
		return false;
	}
	*title = std::exchange(g_seats.note_title, {});
	*text  = std::exchange(g_seats.note_text, {});
	return true;
}

void Connect(int id) {
	if (g_controller2 != nullptr && id >= 0) {
		ConnectPlayers(id);
		return;
	}
	g_controller->Connect(id);
}

void Disconnect(int id) {
	if (g_controller2 != nullptr && id >= 0) {
		DisconnectPlayers(id);
		return;
	}
	g_controller->Disconnect(id);
}

void SetButton(int id, uint32_t button, bool down) {
	ForDevice(id)->Button(id, button, down);
}

void SetAxis(int id, Axis axis, int value) {
	ForDevice(id)->Axis(id, axis, value);
}

void SetRightStick(int id, int x, int y) {
	ForDevice(id)->RightStick(id, x, y);
}

void SetTouchPad(int id, int finger, bool down, float x, float y) {
	ForDevice(id)->TouchPad(id, finger, down, x, y);
}

void SetSensor(int id, Sensor sensor, const float* data, uint64_t time_us) {
	ForDevice(id)->Motion(id, sensor, data, time_us);
}

void ResetInputState() {
	g_controller->ResetInputState();
	if (g_controller2 != nullptr) {
		g_controller2->ResetInputState();
	}
}

int GetActiveControllerId() {
	return g_controller != nullptr ? g_controller->GetActiveControllerId() : -1;
}

bool ControlsMenu(int id) {
	static const bool any = [] {
		const char* text = KYTY_GETENV("KYTY_MENU_ANY_PAD");
		return text != nullptr && text[0] != '\0' && std::strcmp(text, "0") != 0;
	}();
	return g_controller2 == nullptr || any || id == GetActiveControllerId();
}

bool SubmitAudioHaptics(const void* data, uint32_t frames, uint32_t channels, bool is_float,
                        uint32_t freq, const int* volume, float gain, const float* gains) {
	return g_controller != nullptr &&
	       g_controller->SetAudioHaptics(data, frames, channels, is_float, freq, volume, gain,
	                                     gains);
}

bool GameController::PadOpenArgsAreValid(int user_id, int type, int index) const {
	// The host keyboard and gamepad feed one standard port for the configured user (two players:
	// the second gamepad feeds one for the second user).
	return user_id == Config::GetPlayerUserId(m_player) && type == 0 && index == 0;
}

int GameController::InitPort() {
	Common::LockGuard lock(m_mutex);
	if (m_port_state == PortState::Uninitialized) {
		m_port_state = PortState::Closed;
	}
	return OK;
}

int GameController::OpenPort(int user_id, int type, int index) {
	Common::LockGuard lock(m_mutex);
	if (m_port_state == PortState::Uninitialized) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	if (!PadOpenArgsAreValid(user_id, type, index)) {
		return PAD_ERROR_INVALID_ARG;
	}
	if (m_port_state == PortState::Open) {
		return PAD_ERROR_ALREADY_OPENED;
	}
	m_port_state = PortState::Open;
	return PortHandle();
}

int GameController::GetPortHandle(int user_id, int type, int index) {
	Common::LockGuard lock(m_mutex);
	if (m_port_state == PortState::Uninitialized) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	return m_port_state == PortState::Open && PadOpenArgsAreValid(user_id, type, index)
	           ? PortHandle()
	           : PAD_ERROR_NO_HANDLE;
}

int GameController::CheckPortHandleLocked(int handle) const {
	if (m_port_state == PortState::Uninitialized) {
		return PAD_ERROR_NOT_INITIALIZED;
	}
	return m_port_state == PortState::Open && handle == PortHandle() ? OK
	                                                                 : PAD_ERROR_INVALID_HANDLE;
}

int GameController::CheckPortHandle(int handle) {
	Common::LockGuard lock(m_mutex);
	return CheckPortHandleLocked(handle);
}

int GameController::ClosePort(int handle) {
	Common::LockGuard lock(m_mutex);
	if (const auto error = CheckPortHandleLocked(handle); error != OK) {
		return error;
	}
	m_port_state = PortState::Closed;
	return OK;
}

int PadCheckHandle(int handle) {
	return ForHandle(handle)->CheckPortHandle(handle);
}

// Two players: the first results of scePadOpen / scePadGetHandle per user show in the log which
// ports the game asks for and which handles it got.
static void PrintPortResult(const char* function, int user_id, int type, int index, int result) {
	static std::atomic<int> lines {0};
	if (g_controller2 != nullptr && lines.fetch_add(1, std::memory_order_relaxed) < 24) {
		std::printf("pad: %s(user %d, type %d, index %d) -> %d (0x%08x)%s\n", function, user_id,
		            type, index, result, static_cast<uint32_t>(result),
		            result == PAD_HANDLE       ? " player 1 port"
		            : result == PAD_HANDLE + 1 ? " player 2 port"
		                                       : "");
		std::fflush(stdout);
	}
}

int KYTY_SYSV_ABI PadInit() {
	PRINT_NAME();
	if (g_controller2 != nullptr) {
		(void)g_controller2->InitPort();
	}
	return g_controller->InitPort();
}

int KYTY_SYSV_ABI PadOpen(int user_id, int type, int index, const void* param) {
	PRINT_NAME();

	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n"
	     "\t param   = 0x%016" PRIx64 "\n",
	     user_id, type, index, reinterpret_cast<uint64_t>(param));

	const int result = ForUser(user_id)->OpenPort(user_id, type, index);
	PrintPortResult("scePadOpen", user_id, type, index, result);
	return result;
}

int KYTY_SYSV_ABI PadGetHandle(int user_id, int type, int index) {
	PRINT_NAME();

	LOGF("\t user_id = %d\n"
	     "\t type    = %d\n"
	     "\t index   = %d\n",
	     user_id, type, index);

	const int result = ForUser(user_id)->GetPortHandle(user_id, type, index);
	if (result < 0) {
		PrintPortResult("scePadGetHandle", user_id, type, index, result);
	}
	return result;
}

int KYTY_SYSV_ABI PadClose(int handle) {
	PRINT_NAME();
	LOGF("\t handle = %d\n", handle);
	return ForHandle(handle)->ClosePort(handle);
}

int KYTY_SYSV_ABI PadSetMotionSensorState(int handle, bool enable) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	LOGF("\t enable = %s\n", (enable ? "true" : "false"));
	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.motion_calls++;
		t.last_motion_on = enable;
		t.MaybeFlushLocked();
	}
	ForHandle(handle)->SetMotionSensorState(enable);

	return OK;
}

int KYTY_SYSV_ABI PadSetAngularVelocityDeadbandState(int handle, bool enable) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	LOGF("\t enable = %s\n", (enable ? "true" : "false"));
	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.deadband_calls++;
		t.last_deadband = enable;
		t.MaybeFlushLocked();
	}

	return OK;
}

int KYTY_SYSV_ABI PadResetOrientation(int handle) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}

	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.orient_resets++;
		t.MaybeFlushLocked();
	}
	ForHandle(handle)->ResetOrientation();
	return OK;
}

int KYTY_SYSV_ABI PadGetControllerInformation(int handle, PadControllerInformation* info) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (info == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	int  connected_count = 0;
	bool connected       = false;
	ForHandle(handle)->GetConnectionInfo(&connected, &connected_count);
	if (handle != PAD_HANDLE) {
		// Player 2's test pad (KYTY_DEBUG_PAD_LIVE_P2) counts as a connected controller.
		if (PadLive live {}; pad_live_p2(&live)) {
			connected       = true;
			connected_count = std::max(connected_count, 1);
		}
	}

	std::memset(info, 0, sizeof(*info));

	info->touch_pixel_density   = 44.86f;
	info->touch_resolution_x    = 1920;
	info->touch_resolution_y    = 943;
	info->stick_dead_zone_left  = controller_get_axis(-32768, 32767, 8000) - 128;
	info->stick_dead_zone_right = controller_get_axis(-32768, 32767, 8000) - 128;
	info->connection_type       = 0;
	info->connected_count       = static_cast<uint8_t>(std::min(connected_count, 255));
	info->connected             = connected;
	info->device_class          = 0;

	return OK;
}

int KYTY_SYSV_ABI PadIsRemoteController(int handle, bool* is_remote) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (is_remote == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	*is_remote = false;
	return OK;
}

static bool DebugLatencyEnabled() noexcept {
	static const bool enabled = [] {
		const char* text = KYTY_GETENV("KYTY_DEBUG_LATENCY");
		return text != nullptr && std::strcmp(text, "0") != 0;
	}();
	return enabled;
}

// Any controller: the game has just been given its state (latencyMeter.h).
static void NoteLatencyRead() noexcept {
	if (Common::Latency::Enabled() || DebugLatencyEnabled()) {
		Common::Latency::g_game.NoteRead(Common::Latency::NowNs());
	}
}

uint64_t LastPadReadNs() noexcept {
	return Common::Latency::g_game.LastRead();
}

// KYTY_PAD_RECORD=<file>: writes the first player's buttons and sticks whenever they change, one line
// "<ms of process time> <buttons hex> <6 axes>". KYTY_PAD_PLAY=<file>: plays such a file back in place
// of the first player's pad (reported connected), for repeatable hands-free runs (lab bench).
// ponytail: keyed on process time, so a load much longer than in the recording shifts later presses;
// record with slack after each load. Sync on a game event if that bites.
namespace PadScript {

struct Event {
	uint64_t ms      = 0;
	uint32_t buttons = 0;
	int      axes[static_cast<int>(Axis::AxisMax)] = {128, 128, 128, 128, 0, 0};
};

std::mutex g_mutex;

const char* Path(const char* name) {
	const char* text = KYTY_GETENV(name);
	return text != nullptr && text[0] != '\0' ? text : nullptr;
}

const char* RecordPath() {
	static const char* path = Path("KYTY_PAD_RECORD");
	return path;
}

const char* PlayPath() {
	static const char* path = Path("KYTY_PAD_PLAY");
	return path;
}

uint64_t NowMs() {
	return LibKernel::KernelGetProcessTime() / 1000u;
}

void Record(const ControllerState& state) {
	static FILE*  file = nullptr;
	static Event  last {UINT64_MAX, UINT32_MAX};
	std::scoped_lock lock(g_mutex);
	if (file == nullptr) {
		file = std::fopen(RecordPath(), "w");
		if (file == nullptr) {
			return;
		}
		std::printf("pad-record: writing %s\n", RecordPath());
	}
	if (last.buttons == state.buttons &&
	    std::equal(std::begin(last.axes), std::end(last.axes), std::begin(state.axes))) {
		return;
	}
	last.buttons = state.buttons;
	std::copy(std::begin(state.axes), std::end(state.axes), std::begin(last.axes));
	std::fprintf(file, "%llu %x", static_cast<unsigned long long>(NowMs()), state.buttons);
	for (const int axis: state.axes) {
		std::fprintf(file, " %d", axis);
	}
	std::fprintf(file, "\n");
	std::fflush(file);
}

void Play(ControllerState* state) {
	static std::vector<Event> events;
	static size_t             next   = 0;
	static bool               loaded = false;
	static Event              current;
	static uint64_t           time   = 0;
	std::scoped_lock lock(g_mutex);
	if (!loaded) {
		loaded = true;
		if (FILE* file = std::fopen(PlayPath(), "r"); file != nullptr) {
			Event              e;
			unsigned long long ms = 0;
			while (std::fscanf(file, "%llu %x %d %d %d %d %d %d", &ms, &e.buttons, &e.axes[0], &e.axes[1],
			                   &e.axes[2], &e.axes[3], &e.axes[4], &e.axes[5]) == 8) {
				e.ms = ms;
				events.push_back(e);
			}
			std::fclose(file);
		}
		std::printf("pad-play: %zu events from %s\n", events.size(), PlayPath());
		std::fflush(stdout);
	}
	const auto now = NowMs();
	while (next < events.size() && events[next].ms <= now) {
		current = events[next++];
		time    = LibKernel::KernelGetProcessTime();
		if (next == events.size()) {
			std::printf("pad-play: done at %llu ms\n", static_cast<unsigned long long>(now));
			std::fflush(stdout);
		}
	}
	state->buttons = current.buttons;
	std::copy(std::begin(current.axes), std::end(current.axes), std::begin(state->axes));
	state->time = time != 0 ? time : state->time;
}

// The first player's states as the game reads them: replaced while playing, written while recording.
void Apply(int handle, ControllerState* states, int count, bool* connected, int* connected_count) {
	if (handle != PAD_HANDLE) {
		return;
	}
	if (PlayPath() != nullptr) [[unlikely]] {
		*connected       = true;
		*connected_count = std::max(*connected_count, 1);
		for (int i = 0; i < count; i++) {
			Play(&states[i]);
		}
	} else if (RecordPath() != nullptr) [[unlikely]] {
		for (int i = 0; i < count; i++) {
			Record(states[i]);
		}
	}
}

} // namespace PadScript

int KYTY_SYSV_ABI PadReadState(int handle, PadData* data) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (data == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	int             connected_count = 0;
	bool            connected       = false;
	ControllerState state;

	ForHandle(handle)->ReadState(&state, &connected, &connected_count);
	PadScript::Apply(handle, &state, 1, &connected, &connected_count);

	pad_fill_data(data, state, connected, connected_count, handle == PAD_HANDLE ? 0 : 1);
	NoteLatencyRead();

	return OK;
}

int KYTY_SYSV_ABI PadRead(int handle, PadData* data, int num) {
	PRINT_NAME();

	EXIT_NOT_IMPLEMENTED(num < 1 || num > 64);
	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (data == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	std::memset(data, 0, sizeof(PadData) * static_cast<size_t>(num));

	int             connected_count = 0;
	bool            connected       = false;
	ControllerState states[64]      = {};

	auto* controller = ForHandle(handle);
	int   ret_num    = controller->ReadStates(states, num, &connected, &connected_count);

	if (!connected || ret_num == 0) {
		if (connected) {
			controller->ReadState(&states[0], &connected, &connected_count, false);
		}
		ret_num = 1;
	}
	PadScript::Apply(handle, states, ret_num, &connected, &connected_count);

	for (int i = 0; i < ret_num; i++) {
		pad_fill_data(&data[i], states[i], connected, connected_count, handle == PAD_HANDLE ? 0 : 1);
	}
	NoteLatencyRead();

	return ret_num;
}

int KYTY_SYSV_ABI PadSetVibration(int handle, const PadVibrationParam* param) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	LOGF("\t large_motor = %d\n"
	     "\t small_motor = %d\n",
	     static_cast<int>(param->large_motor), static_cast<int>(param->small_motor));

	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.vib_calls++;
		t.last_large = param->large_motor;
		t.last_small = param->small_motor;
		t.max_large  = std::max(t.max_large, param->large_motor);
		t.max_small  = std::max(t.max_small, param->small_motor);
		t.MaybeFlushLocked();
	}
	ForHandle(handle)->SetVibration(param->large_motor, param->small_motor);

	return OK;
}

int KYTY_SYSV_ABI PadResetLightBar(int handle) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.led_reset_calls++;
		t.MaybeFlushLocked();
	}

	return OK;
}

int KYTY_SYSV_ABI PadSetLightBar(int handle, const PadLightBarParam* param) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.led_calls++;
		t.last_rgb[0] = param->r;
		t.last_rgb[1] = param->g;
		t.last_rgb[2] = param->b;
		t.MaybeFlushLocked();
	}
	ForHandle(handle)->SetLightBar(param->r, param->g, param->b);

	return OK;
}

int KYTY_SYSV_ABI PadSetTriggerEffect(int handle, const PadTriggerEffectParam* param) {
	PRINT_NAME();

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (param == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.trig_calls++;
		t.last_trig_mask = param->trigger_mask;
		for (int i = 0; i < 2; i++) {
			if ((param->trigger_mask & (1u << i)) != 0) {
				t.last_trig_mode[i] = param->command[i].mode;
				std::memcpy(t.last_trig_data[i], param->command[i].data, 4);
			}
		}
		t.MaybeFlushLocked();
	}
	return ForHandle(handle)->SetTriggerEffect(*param) ? OK : PAD_ERROR_INVALID_ARG;
}

int KYTY_SYSV_ABI PadGetTriggerEffectState(int handle, PadTriggerEffectStateInformation* info) {
	PRINT_NAME();

	LOGF("\t handle = %d\n", handle);

	if (const auto error = PadCheckHandle(handle); error != OK) {
		return error;
	}
	if (info == nullptr) {
		return PAD_ERROR_INVALID_ARG;
	}

	if (PadTraceEnabled()) [[unlikely]] {
		auto& t = PadTrace();
		const std::lock_guard lock(t.mutex);
		t.trig_get_calls++;
		t.MaybeFlushLocked();
	}
	ForHandle(handle)->GetTriggerEffectState(info);

	return OK;
}

} // namespace Libs::Controller
