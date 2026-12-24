// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef KYTY_COMMON_LASTWORDS_H_
#define KYTY_COMMON_LASTWORDS_H_

#include <cstdint>

namespace Common::LastWords {

// Round 125: what the emulator writes to the console and the log, flushed, when the process ends
// in a way the fault handler does not report: an exception nothing handled (a stack overflow, a
// C++ exception such as a failed allocation, a division by zero), std::terminate, abort(), an
// invalid argument to a C runtime function or a pure virtual call. Before, such an end closed the
// window with nothing in the log (the last lines still in its buffer). The report is written by
// a thread of its own (the failing thread's stack may be exhausted), with the failing thread's
// host stack. Windows; elsewhere nothing is installed.
void Install();

// Whether Install succeeded (the fault handler then leaves abort() and std::terminate to it).
bool Installed();

// While guest code runs on its stack (RunOnGuestStack): with KYTY_GUEST_STACK_BOUNDS the TEB
// stack bounds name that stack instead of being cleared, so a guest stack can no longer be told
// by them being zero.
void SetGuestStack(bool guest);
bool OnGuestStack();

// From the host fault handler (first chance), with the fault's registers (a CONTEXT): an
// exception no handler can take on this thread is reported now, as the process will not reach
// the unhandled-exception filter (a thread running on a guest stack, whose stack bounds are
// cleared); so is a stack overflow or a division by zero on the host's own stacks (the first
// four). Windows only.
void ReportFirstChance(uint32_t code, uint64_t address, const uint64_t* parameters,
                       uint32_t parameter_count, const void* context);

// From the host fault handler: a fault its handler did not resolve (see lastWords.cpp).
void ReportUnresolvedFault(uint32_t code, uint64_t address, const uint64_t* parameters,
                           uint32_t parameter_count, const void* context);

} // namespace Common::LastWords

#endif // KYTY_COMMON_LASTWORDS_H_
