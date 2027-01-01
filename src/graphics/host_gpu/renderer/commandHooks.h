// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDHOOKS_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDHOOKS_H_

#include "common/common.h"
#include "common/uniqueFunction.h"
#include "graphics/host_gpu/vulkanCommon.h"

#include <stop_token>

namespace Libs::Graphics {

// Hooks the Vulkan functions the renderer records commands with (and descriptor updates, command
// buffer and pool calls, queue submits) in the default dispatcher. Install once the device
// dispatcher is initialized. Without either mode below the dispatcher is left alone.
// - Deferred recording (Config::RecordThreadEnabled(); KYTY_RECORD_THREAD=0 or 1 overrides it):
//   commands the routing thread records into its stream's routed command buffer are copied into
//   that CommandStream and recorded by its consumer (the render scheduler's submit thread) in the
//   same order, together with the submits. Other threads' commands into that buffer, and
//   commands without a copying hook, run after what the stream holds, recorded directly.
// - Otherwise KYTY_DEBUG_VK_TIME=1: the GPU thread's calls are timed; a line every 5 s says how
//   much of the thread they took.
void InstallCommandHooks();

// The GPU thread's current thread counts as the GPU thread for the timing.
void MarkCommandHookThread();

// Whether InstallCommandHooks installed the recording hooks.
[[nodiscard]] bool CommandRecordingDeferred();

// On a thread that routes a stream (the GPU thread): waits until that stream has recorded and
// submitted everything appended so far. Call before submitting to the queue directly, and before
// taking the queue lock.
void DrainGpuThreadCommands();

// A call with a payload, recorded in order with the commands this thread records into `buffer`:
// ReserveRecordedCall returns 16-byte-aligned room for `bytes` of payload, or null when `buffer` is
// not routed through a stream this thread produces for (recording is not deferred, or another
// thread routed it); then record the commands directly. Fill the payload, making no other Vulkan
// calls into the stream, and CommitRecordedCall appends the call: the stream's consumer runs
// run(buffer, payload), whose Vulkan calls go straight to the driver. The payload lives until run
// returns.
[[nodiscard]] uint8_t* ReserveRecordedCall(VkCommandBuffer buffer, size_t bytes);
void CommitRecordedCall(void (*run)(VkCommandBuffer buffer, const uint8_t* payload));

// KYTY_ASYNC_QUEUE (CommandScheduler::ObserveThunk): told, on the thread that records, about each
// command that touches memory: buffer ranges it reads or writes (Bind: a binding, direction
// unknown), image-only commands, and commands the hooks cannot decode. Needs deferred recording
// (the hooks are installed only then).
enum class AsyncUse : uint8_t { Read, Write, Bind, Image, Unknown };
inline void (*g_async_observer)(VkCommandBuffer buffer, AsyncUse use, VkBuffer target,
                                VkDeviceSize offset, VkDeviceSize size) = nullptr;
// For the log: which command the observer could not decode.
inline thread_local const char* t_async_command = "";

// An ordered stream of recorded Vulkan calls and other work, from the thread that routed it last
// to one consumer. At most four exist at a time.
class CommandStream {
public:
	CommandStream();
	~CommandStream();
	KYTY_CLASS_NO_COPY(CommandStream);

	// From now on, Vulkan commands this thread records into `buffer` (and its descriptor updates)
	// go into this stream; a null buffer ends the routing. This thread becomes its producer.
	void Route(VkCommandBuffer buffer);
	// Producer (the thread that routed last): appends a call to run in order with the commands.
	void Push(Common::UniqueFunction<void>&& call);
	// Wakes the consumer if it sleeps (after a submit, or with much work queued).
	void Wake();
	// Waits until the consumer has run everything appended so far.
	void Drain();
	// Consumer: runs appended work until `stop` is requested and nothing is left.
	void Consume(std::stop_token stop);

	struct Impl;
	struct Slot;

private:
	friend class CommandCapture;
	Slot* m_slot = nullptr;
	Impl* m_impl = nullptr;
};

// KYTY_FORK_DRAWS: a private stream of one thread's recorded commands, run later by a routed
// stream's consumer at the place they are spliced in. Needs deferred recording.
class CommandCapture {
public:
	CommandCapture();
	~CommandCapture();
	KYTY_CLASS_NO_COPY(CommandCapture);

	// The capturing thread: from now on its commands into `buffer` and its descriptor updates go
	// into the capture; End stops that. A command without a copying hook ends the program.
	void Begin(VkCommandBuffer buffer);
	void End();
	// The capturing thread (or another while that one is parked): the position after the last
	// captured command, and dropping everything captured after a position.
	[[nodiscard]] uint64_t Mark() const;
	void                   Rollback(uint64_t mark);
	// The owner of `stream`, while the capturing thread is parked: appends a call to `stream` that
	// runs the captured commands [from, to) in order. Spliced ranges must be consecutive.
	void Splice(CommandStream& stream, uint64_t from, uint64_t to);

private:
	CommandStream::Impl* m_impl = nullptr;
};

} // namespace Libs::Graphics

#endif /* EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDHOOKS_H_ */
