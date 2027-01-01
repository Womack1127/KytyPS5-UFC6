// Changed in 2026 for KytyPS5-UFC6: https://github.com/Womack1127/KytyPS5-UFC6
// Changes: Copyright (C) 2026 Womack1127, except where a comment or NOTICE.md names someone else.
// License: this file's own (GPL-2.0, see LICENSE). This notice has to stay.

#ifndef EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
#define EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_

#include "common/common.h"
#include "common/tickQueue.h"
#include "common/uniqueFunction.h"
#include "graphics/host_gpu/renderer/commandHooks.h"
#include "graphics/host_gpu/renderer/drainStats.h"
#include "graphics/host_gpu/renderer/forkJoin.h"
#include "graphics/host_gpu/renderer/masterSemaphore.h"
#include "graphics/host_gpu/renderer/render.h"

#include <source_location>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>

#include <map>
#include <queue>

#include <thread>
#include <vector>

namespace Libs::Graphics {

// KYTY_HAIR_QUEUE (off by default): UFC 6's hair tile binning (cs eaa2e431, ~18 dispatches in a row
// on a guest compute ring, 2.1 ms a fight frame and 6.7 in the heaviest) runs on the async queue
// beside the drawing, as on the PS5. Uses KYTY_ASYNC_QUEUE's machinery (commandScheduler.cpp), but
// joins by the guest's own labels.
//   dry   no second queue, everything stays in line: only logs where the drawing would wait
//   join  the second queue with every decision of 1, but the drawing always waits (first proof)
//   1     the real thing
enum class HairQueue : uint8_t { Off, Dry, Join, On };
[[nodiscard]] HairQueue HairQueueMode() noexcept;

class CommandScheduler {
public:
	CommandScheduler(RenderContext& context, GraphicContext& graphics);
	~CommandScheduler();
	KYTY_CLASS_NO_COPY(CommandScheduler);

	void           Begin(HW::Context& registers, HW::UserConfig& user_config, HW::Shader& shaders);
	void           BeginRendering(const RenderState& state);
	void           EndRendering(std::source_location from = std::source_location::current());
	void           Flush();
	void           Flush(SubmitInfo& submit);
	void           FlushAndWait();
	void           Finish();
	CommandBuffer& BeginCommand();
	uint64_t       Submit(SubmitInfo submit = {});
	// Deferred callbacks can observe an externally owned drain, but cannot initiate shutdown:
	// the priority runner cannot join itself.
	void                      Shutdown();
	void                      Wait(uint64_t tick);
	// Runs the deferred operations of completed ticks. `wait_for_priority` = false (draw and
	// dispatch entry) leaves an operation queued until the priority thread has run the priority
	// operations of its tick, instead of waiting for it.
	void                      PopPendingOperations(bool wait_for_priority = true);
	void                      DrainPriorityOperations();
	void                      WaitPriorityOperations(uint64_t tick);
	// Whether `tick` completed and every priority operation deferred up to it has run.
	[[nodiscard]] bool        IsPublished(uint64_t tick);
	// Guest-memory completions use the priority queue; normal callbacks maintain GPU resources.
	void                      DeferOperation(Common::UniqueFunction<void>&& operation);
	void                      DeferPriorityOperation(Common::UniqueFunction<void>&& operation);
	[[nodiscard]] bool        HasPendingPriorityOperations();
	[[nodiscard]] static bool InDeferredOperation() noexcept;
	// Hands later submissions to a dedicated queue thread, which submits them in tick order.
	// Submit() then returns once the tick is allocated. Host waits on the timeline stay valid
	// before the submission happens. Enable before the first Submit().
	void EnableAsyncSubmit();
	// Submits to `queue` (same family as GraphicContext::queue) instead (KYTY_PRESENT_OWN_QUEUE).
	// Not with EnableAsyncQueue. Set before the first Submit().
	void UseQueue(vk::Queue queue, Common::Mutex* queue_mutex) noexcept {
		m_queue       = queue;
		m_queue_mutex = queue_mutex;
	}
	// Runs at the start of every Submit, while the buffer is still open: the buffer cache records
	// the uploads it batched there (see BufferCache::FlushUploadBatch). One slot: the render
	// context's buffer cache.
	void SetPreSubmitHook(void (*hook)(void*), void* context) noexcept {
		m_pre_submit         = hook;
		m_pre_submit_context = context;
	}

	// KYTY_ASYNC_QUEUE=1 (see commandScheduler.cpp): selected dispatches run on a second queue and
	// may overlap the graphics queue. Enable after EnableAsyncSubmit, before the first Submit.
	void EnableAsyncQueue();
	// On, and not in an off window of KYTY_DEBUG_AB=asyncqueue.
	[[nodiscard]] bool AsyncQueueEnabled() const noexcept;
	// The recording thread, around one dispatch: BeginAsyncSlice submits what was recorded so far
	// (to the graphics queue, without ending the tick) and opens a buffer for the async queue;
	// EndAsyncSlice submits that one and opens a graphics buffer again.
	void               BeginAsyncSlice();
	void               EndAsyncSlice();
	// KYTY_HAIR_BUNDLE (default on): the buffer stays open after a slice, so that a slice directly
	// after it goes into the same one. Whoever records anything else (CommandBuffer::Handle and its
	// siblings) or submits closes it first.
	[[nodiscard]] bool AsyncHeld() const noexcept { return m_async_held; }
	void               CloseAsyncBundle();
	[[nodiscard]] bool RecordingAsync() const noexcept { return m_command_async && m_async_slice; }
	// A buffer range the open async buffer's dispatch binds (`written`: it may write it).
	void AsyncBindBuffer(VkBuffer buffer, uint64_t offset, uint64_t size, bool written);
	// Whether graphics work recorded now may still overlap async work (recording thread).
	[[nodiscard]] bool AsyncOutstanding() const noexcept {
		return !m_async_slice && m_async_recorded > m_gfx_wait_async;
	}
	// The next three: KYTY_HAIR_QUEUE. Whether an outstanding async dispatch writes the range, or
	// reads it and `write`.
	[[nodiscard]] bool AsyncOverlaps(VkBuffer buffer, uint64_t offset, uint64_t size,
	                                 bool write) const noexcept;
	// An image the open async dispatch samples; graphics work that changes its layout or writes it
	// (Image::GetBarriers) waits first.
	void AsyncBindImage(VkImage image) { m_async_open_images.push_back(image); }
	void AsyncCheckImage(VkImage image, bool changes);
	// The guest's labels: the CP wrote `value` (on the queue now processed), and the CP waits for
	// one and read `value`. A wait joins if the label was written by a compute ring after an async
	// dispatch that is still outstanding, or if nobody knows who wrote the value.
	static void NoteGuestLabel(uint64_t address, uint64_t size, uint64_t value);
	void        JoinAsyncForLabel(uint64_t address, uint64_t size, uint64_t value, bool satisfied);
	// The guest's CPU may order the two as well: it sees a ring's label and only then submits
	// drawing. A submission takes AsyncStamp (any thread) along when the guest hands it over; a
	// graphics one that then carries async work a ring has signalled follows that work.
	[[nodiscard]] static uint64_t AsyncStamp() noexcept {
		return s_async_stamp.load(std::memory_order_acquire);
	}
	void JoinAsyncHandedOver(uint64_t stamp);
	// Graphics work recorded now accesses this buffer range: it waits for the async queue if an
	// outstanding async dispatch writes the range, or reads it and `write`.
	void AsyncCheck(VkBuffer buffer, uint64_t offset, uint64_t size, bool write, const char* reason);
	// The graphics buffers submitted from now on wait for every async buffer submitted so far.
	// `reason` is a literal (counted).
	void JoinAsync(const char* reason);
	// A listed dispatch stays on the graphics queue (`reason` a literal, counted with the shader).
	void NoteAsyncRefusal(const char* reason, uint64_t shader);

	// KYTY_FORK_DRAWS (see forkJoin.h). GPU thread: whether the open command buffer can take a fork
	// now (its recording is deferred through the stream, on the graphics queue, nothing async open).
	[[nodiscard]] bool ForkPossible() const noexcept;
	// GPU thread, with the fork worker parked: the worker's command buffer object, set up as a copy
	// of the open one's recording position (same Vulkan buffer and pass, dynamic state unknown) over
	// the worker's registers. The worker records through it into ForkCapture().
	CommandBuffer&  PrepareForkCommand(uint32_t lane, HW::Context& registers, HW::UserConfig& user_config,
	                                   HW::Shader& shaders);
	[[nodiscard]] CommandCapture& ForkCapture(uint32_t lane = 0) { return *m_fork_capture[lane]; }
	// GPU thread, with the worker parked: whether the open command buffer is still the one the fork
	// command was set up from, at the same pass.
	[[nodiscard]] bool ForkCommandCurrent() const noexcept;
	// GPU thread, with the worker parked: the commands the worker captured in [from, to) follow
	// what the GPU thread has recorded so far, and the open command buffer goes on where the
	// worker's left off (its pass, its pending barriers; pipeline and dynamic state unknown).
	void            SpliceFork(uint32_t lane, uint64_t from, uint64_t to);

	[[nodiscard]] bool Active() const noexcept { return m_command.m_registers != nullptr; }
	void                           CheckActive() const;
	CommandBuffer&                 Current();
	[[nodiscard]] uint64_t         CurrentTick() const noexcept { return m_master.CurrentTick(); }
	[[nodiscard]] bool             IsFree(uint64_t tick);
	// Microseconds since this scheduler last submitted (recording thread only).
	[[nodiscard]] uint64_t         MicrosSinceSubmit() const noexcept;
	[[nodiscard]] MasterSemaphore& GetMasterSemaphore() noexcept { return m_master; }
	[[nodiscard]] RenderContext&   Context() const noexcept { return m_context; }
	[[nodiscard]] GraphicContext&  Graphics() const noexcept { return m_graphics; }

private:
	class CommandPool {
	public:
		CommandPool(GraphicContext& graphics, MasterSemaphore& master, uint32_t family);
		~CommandPool();
		KYTY_CLASS_NO_COPY(CommandPool);

		vk::CommandBuffer Commit();

	private:
		static constexpr size_t GrowStep = 4;

		size_t Grow();

		GraphicContext&                m_graphics;
		MasterSemaphore&               m_master;
		vk::CommandPool                m_pool = nullptr;
		std::vector<vk::CommandBuffer> m_buffers;
		std::vector<uint64_t>          m_ticks;
		size_t                         m_hint = 0;
	};

	enum class OperationState { Open, Draining, Closed };

	struct PendingOperation {
		Common::UniqueFunction<void> callback;
		uint64_t                     tick = 0;
	};

	// A finished command buffer and everything its vkQueueSubmit needs, including the debug
	// state for fatal reports and the drain-stats attribution of the submitting thread.
	struct SubmitJob {
		vk::CommandBuffer buffer = nullptr;
		SubmitInfo        submit;
		uint64_t          tick         = 0;
		uint32_t          debug_op     = 0;
		uint64_t          debug_submit = 0;
		uint32_t          debug_arg0   = 0;
		uint32_t          debug_arg1   = 0;
		uint32_t          debug_arg2   = 0;
		uint32_t          debug_arg3   = 0;
		uint64_t          debug_arg4   = 0;
		uint8_t           reason       = 0;
		uint32_t          pm4_op       = 0;
		// KYTY_ASYNC_QUEUE: for the async queue; a part (does not end the tick); the async
		// timeline value a graphics buffer waits for.
		bool              async        = false;
		bool              part         = false;
		uint64_t          async_wait   = 0;
	};

	void     BeginNext();
	uint64_t SubmitOpen(SubmitInfo submit, bool part);
	void     SubmitToQueues(SubmitJob& job, vk::Result& result);
	void PriorityOperationsThread(std::stop_token stop);
	void SubmitThread(std::stop_token stop);
	void QueueSubmit(SubmitJob& job);
	void StopSubmitThread();
	void QueueOperation(Common::UniqueFunction<void>&& operation, bool priority);
	void RunOperation(Common::UniqueFunction<void>&& operation);

	MasterSemaphore              m_master;
	vk::Queue                    m_queue = nullptr;
	Common::Mutex*               m_queue_mutex = nullptr;
	RenderContext&               m_context;
	GraphicContext&              m_graphics;
	void (*m_pre_submit)(void*)  = nullptr;
	void*                        m_pre_submit_context = nullptr;
	CommandPool                  m_command_pool;
	CommandBuffer                m_command;
	Common::TickQueue<PendingOperation> m_pending_operations;
	Common::TickQueue<PendingOperation> m_priority_operations;
	std::mutex                   m_operation_mutex;
	std::condition_variable      m_operation_available;
	std::jthread                 m_priority_thread;
	bool                         m_priority_active      = false;
	uint64_t                     m_priority_active_tick = 0;
	OperationState               m_operation_state      = OperationState::Open;
	// Asynchronous submission; jobs are queued in tick order by the recording thread.
	std::mutex                   m_submit_mutex;
	std::condition_variable_any  m_submit_available;
	std::deque<SubmitJob>        m_submit_jobs;
	std::jthread                 m_submit_thread;
	// Deferred recording: the GPU thread's commands and submits, recorded and submitted in
	// order by the submit thread (see CommandStream).
	std::unique_ptr<CommandStream> m_stream;
	std::array<std::unique_ptr<CommandBuffer>, ForkLanes>  m_fork_command;
	std::array<std::unique_ptr<CommandCapture>, ForkLanes> m_fork_capture;
	bool                         m_async_submit = false;
	// KYTY_ASYNC_QUEUE. Recording thread: the open buffer is a part for the async queue, inside a
	// slice; async buffers submitted, and the newest one graphics buffers wait for; the ranges the
	// async buffers since that join bind (and the open one's).
	static void ObserveThunk(VkCommandBuffer buffer, AsyncUse use, VkBuffer target,
	                         VkDeviceSize offset, VkDeviceSize size);
	void        PrintAsyncStats();
	struct AsyncRange {
		VkBuffer buffer;
		uint64_t begin;
		uint64_t end;
		bool     written;
	};
	std::unique_ptr<CommandPool> m_async_pool;
	bool                         m_async_queue      = false;
	bool                         m_async_slice      = false;
	bool                         m_command_async    = false;
	uint64_t                     m_async_recorded   = 0;
	uint64_t                     m_gfx_wait_async   = 0;
	// Byte ranges of buffers, sorted, without overlaps.
	struct AsyncSpans {
		struct Span {
			VkBuffer buffer;
			uint64_t begin;
			uint64_t end;
		};
		std::vector<Span> spans;

		void               Add(VkBuffer buffer, uint64_t begin, uint64_t end);
		[[nodiscard]] bool Hits(VkBuffer buffer, uint64_t begin, uint64_t end) const noexcept;
	};
	// Ends a slice's bookkeeping: its buffer counts as recorded, its ranges and images as in use.
	void                         CountAsyncSlice();
	bool                         m_async_held    = false;
	bool                         m_async_counted = false; // The open async buffer is in m_async_recorded.
	AsyncSpans                   m_async_written;
	AsyncSpans                   m_async_read;
	std::vector<AsyncRange>      m_async_open_ranges;
	// KYTY_HAIR_QUEUE. Dry: the slices are only counted. Labels: the value written and how many
	// async buffers were recorded before it (0: written by the graphics ring).
	struct GuestLabel {
		uint64_t size;
		uint64_t value;
		uint64_t async_before;
	};
	bool                           m_async_dry = false;
	std::vector<VkImage>           m_async_images;
	std::vector<VkImage>           m_async_open_images;
	std::map<uint64_t, GuestLabel> m_guest_labels;
	uint64_t                       m_ring_signalled = 0; // Async buffers before a ring's last label.
	static inline std::atomic<uint64_t> s_async_stamp {0};
	std::thread::id              m_async_thread;
	// For the observer on any thread: the open async buffer, whether async work may be
	// outstanding, a join requested by another thread's command, unexpected async commands.
	std::atomic<VkCommandBuffer> m_async_buffer {VK_NULL_HANDLE};
	std::atomic<bool>            m_async_any {false};
	std::atomic<bool>            m_join_request {false};
	std::atomic<uint64_t>        m_async_unexpected {0};
	// Submit thread, under graphics.queue_mutex: each queue's own timeline.
	vk::Semaphore                m_gfx_semaphore   = nullptr;
	vk::Semaphore                m_async_semaphore = nullptr;
	uint64_t                     m_gfx_value       = 0;
	uint64_t                     m_async_value     = 0;
	// The last tick the join queue signals, until a graphics submission waited for it.
	uint64_t                     m_join_tick       = 0;
	// Counted on the recording thread, printed every 5 s ("async-queue:" lines).
	uint64_t                                                           m_async_parts = 0;
	uint64_t                                                           m_async_slices = 0;
	std::vector<std::pair<std::pair<const char*, uint64_t>, uint64_t>> m_async_refusals;
	std::vector<std::pair<const char*, uint64_t>>                      m_async_joins;
	std::chrono::steady_clock::time_point                              m_async_print {};
	// --drain-stats on the render scheduler: GPU execution time from timestamps written at the
	// start and end of each command buffer, read back once its tick completes.
	static constexpr uint32_t TimestampSlots = 4096;
	void                      WriteStartTimestamp();
	void                      WriteEndTimestamp();
	void                      ReadTimestamps(uint32_t slot, uint64_t frame = 0);
	vk::QueryPool             m_timestamp_pool = nullptr;
	uint32_t                  m_timestamp_next = 0;
	uint32_t                  m_timestamp_slot = UINT32_MAX; // Slot of the recording buffer.
	uint64_t                  m_gpu_last_end   = 0;          // Latest end seen, in ticks.
	// KYTY_DEBUG_GPU_TIMELINE: when the GPU thread handed each slot's buffer over (0: outside the
	// window), printed with the buffer's GPU interval (see DrainStats::TimelineActive).
	std::vector<uint64_t>     m_timeline_handover = std::vector<uint64_t>(TimestampSlots);
	// The PM4 packet (DrainStats::Pm4Op) and drain reason that closed each slot's buffer.
	std::vector<uint32_t>     m_timeline_cause    = std::vector<uint32_t>(TimestampSlots);
	// Steady-clock ns when each slot's buffer was closed, and the smallest GPU-start minus close seen:
	// maps GPU timestamps to the CPU clock (a buffer cannot start before it is handed over).
	std::vector<uint64_t>     m_slot_close_ns     = std::vector<uint64_t>(TimestampSlots);
	int64_t                   m_gpu_cpu_offset    = INT64_MAX;
	// Stall recorder tags per slot: tick, draws << 32 | dispatches, upload bytes.
	std::vector<uint64_t>     m_slot_tick         = std::vector<uint64_t>(TimestampSlots);
	std::vector<uint64_t>     m_slot_calls        = std::vector<uint64_t>(TimestampSlots);
	std::vector<uint64_t>     m_slot_upload       = std::vector<uint64_t>(TimestampSlots);
	std::vector<std::array<uint64_t, DrainStats::BufferShaderSlots>> m_slot_shaders =
	    std::vector<std::array<uint64_t, DrainStats::BufferShaderSlots>>(TimestampSlots);
	uint64_t                  m_timeline_cb       = 0; // Handover of the buffer read last (zones).
	// KYTY_GPU_ZONES=1 with --drain-stats: a timestamp at each change of zone (gpuZones.h) in
	// the recording buffer. Each buffer takes one chunk of the pool, reset when it begins, and
	// its intervals are read once its tick completes.
	static constexpr uint32_t ZoneChunkQueries = 4096;
	static constexpr uint32_t ZoneChunks       = 64;
	struct ZoneMark {
		DrainStats::Zone zone;
		uint64_t         key;
		uint64_t         pixels; // Render area of the interval's first draw.
		uint64_t         order = 0; // KYTY_DEBUG_ZONE_ORDER
		uint32_t         queue = 0;
	};
	static void MarkZoneThunk(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
	                          uint64_t key, uint64_t pixels);
	// KYTY_DEBUG_GPU_CHECKPOINTS: each mark on the recording buffer sets a checkpoint instead.
	static void CheckpointThunk(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
	                            uint64_t key, uint64_t pixels);
	// KYTY_DEBUG_OP_RING: each mark goes into the host-side ring only (see GpuZones).
	static void OpRingThunk(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
	                        uint64_t key, uint64_t pixels);
	// KYTY_NSIGHT_LABELS=1: a debug label per zone ("dispatch <hash>", ...) instead of timestamps,
	// so an Nsight GPU Trace export (D3DPERF_EVENTS / GPUTRACE_REGIMES) ranks the work by shader.
	static void LabelThunk(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
	                       uint64_t key, uint64_t pixels);
	void        EndLabel();
	static void BarrierLabelThunk(const char* source) noexcept;
	bool                  m_label_open = false;
	DrainStats::Zone      m_label_zone = DrainStats::Zone::Unmarked;
	uint64_t              m_label_key  = 0;
	std::thread::id       m_label_thread;
	void        BeginZones();
	void        MarkZone(DrainStats::Zone zone, uint64_t key, uint64_t pixels = 0);
	void        EndZones();
	void        ReadZones(uint32_t chunk, const std::vector<ZoneMark>& marks, uint64_t frame = 0);
	// KYTY_GPU_ZONES_SAMPLE=<n> (and KYTY_GPU_ZONES_SAMPLE_BURST=<k>): record zone timestamps only
	// on k consecutive frames every n frames, accumulating each sampled frame's zones and GPU busy
	// time against its non-sampled neighbours on the recording thread.
	struct SampledFrameRecord {
		uint64_t                            frame       = 0;
		uint64_t                            gpu_busy_ns = 0;
		uint64_t                            zone_ns     = 0;
		bool                                sampled     = false;
		bool                                committed   = false;
		std::vector<DrainStats::ZoneSample> samples;
	};
	static constexpr uint64_t SampleNeighbourRadius = 2;
	[[nodiscard]] bool        IsZoneSampledFrame(uint64_t frame) const noexcept;
	SampledFrameRecord&       FindOrAddFrameRecord(uint64_t frame);
	void                      RetireSampledFrames(uint64_t current_frame);
	// KYTY_PIPELINE_COST_MAP=<csv path>: per-pipeline GPU timestamp profiler using
	// vkCmdWriteTimestamp2 (resolved off the GPU thread), coalescing consecutive identical
	// marks while counting exact calls/frame.
	struct CostMapMark {
		DrainStats::Zone zone             = DrainStats::Zone::Unmarked;
		uint64_t         ps_or_cs_hash    = 0;
		uint64_t         vs_hash          = 0;
		uint64_t         translation_xxh3 = 0;
		uint32_t         calls            = 1;
		bool             replaced         = false;
	};
	struct CostMapKey {
		DrainStats::Zone zone             = DrainStats::Zone::Unmarked;
		uint64_t         ps_or_cs_hash    = 0;
		uint64_t         vs_hash          = 0;
		uint64_t         translation_xxh3 = 0;
		bool             operator==(const CostMapKey&) const = default;
	};
	struct CostMapKeyHash {
		size_t operator()(const CostMapKey& k) const noexcept {
			size_t h = static_cast<size_t>(k.zone);
			h ^= std::hash<uint64_t> {}(k.ps_or_cs_hash) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
			h ^= std::hash<uint64_t> {}(k.vs_hash) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
			h ^= std::hash<uint64_t> {}(k.translation_xxh3) + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
			return h;
		}
	};
	struct CostMapAgg {
		uint64_t total_ns    = 0;
		uint64_t total_calls = 0;
		bool     replaced    = false;
	};
	static void CostMapThunk(void* context, vk::CommandBuffer buffer, DrainStats::Zone zone,
	                         uint64_t key, uint64_t pixels);
	static void FlushCostMapThunk();
	void        BeginCostMapZones();
	void        MarkCostMapZone(DrainStats::Zone zone, uint64_t key);
	void        EndCostMapZones();
	void        ReadCostMapZones(uint32_t chunk, const std::vector<CostMapMark>& marks);
	void        FlushCostMapCsv();
	bool                                                          m_cost_map               = false;
	bool                                                          m_cost_map_flushed       = false;
	uint32_t                                                      m_cost_map_sample_period = 1;
	std::string                                                   m_cost_map_path;
	std::vector<CostMapMark>                                      m_cost_marks;
	std::unordered_set<uint64_t>                                  m_replaced_hashes;
	std::mutex                                                    m_cost_mutex;
	std::unordered_map<CostMapKey, CostMapAgg, CostMapKeyHash>    m_cost_table;
	uint64_t                                                      m_cost_total_ns          = 0;
	bool                  m_zones           = false;
	uint64_t              m_zone_sample_period = 0;
	uint64_t              m_zone_sample_burst  = 1;
	uint64_t              m_command_frame      = 0;
	std::deque<SampledFrameRecord> m_frame_samples;
	vk::QueryPool         m_zone_pool       = nullptr;
	uint32_t              m_zone_next_chunk = 0;
	uint32_t              m_zone_chunk      = UINT32_MAX; // Chunk of the recording buffer.
	// The tick of the submission that last wrote each chunk: a chunk is reset for reuse only once
	// that submission has completed (resetting queries a running buffer still writes lost the
	// device in Ghost of Yotei at ~7000 submits per 10 s, which cycles the 64 chunks in ~100 ms).
	std::array<uint64_t, ZoneChunks> m_zone_chunk_ticks {};
	std::vector<ZoneMark> m_zone_marks;
	std::chrono::steady_clock::time_point m_last_submit {};
	std::chrono::steady_clock::time_point m_last_pending_refresh {}; // See PopPendingOperations.
	uint32_t                              m_pending_calls = 0;     // See PopPendingOperations.
};

} // namespace Libs::Graphics

#endif // EMULATOR_SRC_GRAPHICS_HOST_GPU_RENDERER_COMMANDSCHEDULER_H_
