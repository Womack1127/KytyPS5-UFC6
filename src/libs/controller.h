// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_CONTROLLER_H_
#define EMULATOR_INCLUDE_EMULATOR_CONTROLLER_H_

#include "common/abi.h"
#include "common/common.h"

#include <string>

namespace Libs::Controller {

void Initialize();
void Shutdown();
void EmergencyShutdown();

struct Lifecycle {
	static constexpr const char* name               = "Controller";
	static constexpr auto        initialize         = Libs::Controller::Initialize;
	static constexpr auto        shutdown           = Libs::Controller::Shutdown;
	static constexpr auto        emergency_shutdown = Libs::Controller::EmergencyShutdown;
};

constexpr int HOST_INPUT_CONTROLLER_ID = -1000;
// A finger on the touchpad from a mouse drag: touches without pressing the touchpad button.
constexpr int HOST_MOUSE_TOUCH_ID = -1001;

constexpr uint32_t PAD_BUTTON_L3        = 0x00000002;
constexpr uint32_t PAD_BUTTON_R3        = 0x00000004;
constexpr uint32_t PAD_BUTTON_OPTIONS   = 0x00000008;
constexpr uint32_t PAD_BUTTON_UP        = 0x00000010;
constexpr uint32_t PAD_BUTTON_RIGHT     = 0x00000020;
constexpr uint32_t PAD_BUTTON_DOWN      = 0x00000040;
constexpr uint32_t PAD_BUTTON_LEFT      = 0x00000080;
constexpr uint32_t PAD_BUTTON_L2        = 0x00000100;
constexpr uint32_t PAD_BUTTON_R2        = 0x00000200;
constexpr uint32_t PAD_BUTTON_L1        = 0x00000400;
constexpr uint32_t PAD_BUTTON_R1        = 0x00000800;
constexpr uint32_t PAD_BUTTON_TRIANGLE  = 0x00001000;
constexpr uint32_t PAD_BUTTON_CIRCLE    = 0x00002000;
constexpr uint32_t PAD_BUTTON_CROSS     = 0x00004000;
constexpr uint32_t PAD_BUTTON_SQUARE    = 0x00008000;
constexpr uint32_t PAD_BUTTON_TOUCH_PAD = 0x00100000;

enum class Axis {
	LeftX        = 0,
	LeftY        = 1,
	RightX       = 2,
	RightY       = 3,
	TriggerLeft  = 4,
	TriggerRight = 5,

	AxisMax
};

enum class Sensor { Accel, Gyro };

struct PadControllerInformation;
struct PadData;
struct PadVibrationParam;
struct PadLightBarParam;
struct PadTriggerEffectParam;
struct PadTriggerEffectStateInformation;

struct PadTriggerEffectStateInformation {
	int32_t state[2];
};

inline int controller_get_axis(int min, int max, int value) {
	int v = (255 * (value - min)) / (max - min);
	if (v < 0) {
		return 0;
	}
	if (v > 255) {
		return 255;
	}
	return v;
}

void Connect(int id);
void Disconnect(int id);
void SetButton(int id, uint32_t button, bool down);
void SetAxis(int id, Axis axis, int value);
void SetRightStick(int id, int x, int y);
void SetTouchPad(int id, int finger, bool down, float x, float y);
void SetSensor(int id, Sensor sensor, const float* data, uint64_t time_us);
void ResetInputState();
int  GetActiveControllerId();
// Whether this gamepad opens our own menu (LB+RB+Start) and moves in it. Two players: only player 1's, so that a guest cannot
// quit the host's game; what the others press goes to the game. KYTY_MENU_ANY_PAD=1: every gamepad, as with one player.
bool ControlsMenu(int id);
// Two players: what the screen should say after a gamepad came or went (window.cpp asks behind each). false: nothing.
bool TakePlayerNote(std::string* title, std::string* text);
// Two players, neither fixed to the keyboard: player 1's and player 2's gamepads change places (our menu's row; window thread).
bool CanSwapPlayers();
void SwapPlayers();
// The window thread's, two players: a key that plays, or the mouse as a stick; a gamepad's button. (Which one player 1 used last.)
void NoteKey();
void NotePress(int id);
// Once per round of the window thread's loop: the "pad-player" lines every 30 seconds (KYTY_PAD_PLAYERS, two players).
//   pad-player 1: ps5, reads 3750 (list 0), longest pause 17 ms, presses 212, lost 0, full 0, unplugs 0 | run: presses 1212, lost 0, unplugs 1
//     The device: ps5, xbox360 ..., keyboard, none (never had one), lost (unplugged, and the game was told). reads: how often the
//     game read this player's pad (about 3750 are one every 8 ms), and how many of them asked for the list of states. lost:
//     presses that were over before the game read again. full: reads that found the list overrun. run: since the start.
//   pad-player 2: the same | waiting 1, their presses 12   (gamepads that nobody plays with, and what is pressed on them)
void ReportPlayers();

enum class Setting { SpeakerVolume, VibrationIntensity, TriggerEffectIntensity };

void  CycleSetting(Setting setting);
float GetSettingScale(Setting setting);

bool PadTraceEnabled();
void PadTraceVibrationMode(int mode);
void PadTraceTiltCorrection(bool enabled);
void PadTraceWeakWhileMic(bool enabled);
void PadTraceAudioPortEvent(int type, bool opened, uint32_t samples_num, uint32_t freq,
                            int channels_num);
// route: 0=dropped, 1=dualsense, 2=main_fallback, 3=rumble_fallback
void PadTraceAudioPortBlock(int type, uint32_t frames, uint32_t freq, uint32_t channels,
                            float peak, int route);
// Fallback for non-DualSense pads: downmix an AudioOut VIBRATION block to two-motor rumble.
bool SubmitAudioHaptics(const void* data, uint32_t frames, uint32_t channels, bool is_float,
                        uint32_t freq, const int* volume, float gain,
                        const float* gains = nullptr);

int PadCheckHandle(int handle);

int KYTY_SYSV_ABI PadInit();
int KYTY_SYSV_ABI PadOpen(int user_id, int type, int index, const void* param);
int KYTY_SYSV_ABI PadGetHandle(int user_id, int type, int index);
int KYTY_SYSV_ABI PadClose(int handle);
int KYTY_SYSV_ABI PadSetMotionSensorState(int handle, bool enable);
int KYTY_SYSV_ABI PadSetAngularVelocityDeadbandState(int handle, bool enable);
int KYTY_SYSV_ABI PadResetOrientation(int handle);
int KYTY_SYSV_ABI PadGetControllerInformation(int handle, PadControllerInformation* info);
int KYTY_SYSV_ABI PadIsRemoteController(int handle, bool* is_remote);
int KYTY_SYSV_ABI PadReadState(int handle, PadData* data);
int KYTY_SYSV_ABI PadRead(int handle, PadData* data, int num);
int KYTY_SYSV_ABI PadSetVibration(int handle, const PadVibrationParam* param);
int KYTY_SYSV_ABI PadSetTriggerEffect(int handle, const PadTriggerEffectParam* param);
int KYTY_SYSV_ABI PadGetTriggerEffectState(int handle, PadTriggerEffectStateInformation* info);
int KYTY_SYSV_ABI PadResetLightBar(int handle);
int KYTY_SYSV_ABI PadSetLightBar(int handle, const PadLightBarParam* param);

} // namespace Libs::Controller

#endif /* EMULATOR_INCLUDE_EMULATOR_CONTROLLER_H_ */
