// KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Copyright (C) 2026 Womack1127. License: GPL-2.0, see LICENSE. This notice has to stay.

#ifndef EMULATOR_INCLUDE_EMULATOR_COMMON_CLOSING_H_
#define EMULATOR_INCLUDE_EMULATOR_COMMON_CLOSING_H_

// Closing the game when the player asks for it (window.cpp, emulator.cpp). The game's threads cannot be asked to
// stop, so they go on while its files, controllers and log are closed under them: whichever ran into that wrote
// "Unhandled host exception" as the last thing into the log of every normal exit (#26).
namespace Common::Closing {

// The game wrote to a file of its own, a save for example.
void NoteWrite() noexcept;
// Nothing was written for a moment: no save is under way.
[[nodiscard]] bool WritesSettled() noexcept;

// From here on the calling thread ends the program, and does so within a few seconds even if something it closes
// is held by a thread that stopped.
void Begin();
// For a thread that failed: does nothing before Begin(). After it the thread stops here for good, without a report;
// the one that ends the program ends it at once.
void StopThread() noexcept;

} // namespace Common::Closing

#endif // EMULATOR_INCLUDE_EMULATOR_COMMON_CLOSING_H_
