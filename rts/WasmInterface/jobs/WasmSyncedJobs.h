/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "WasmJobProgram.h"
#include "WasmJobBatch.h"

// Owned and mutated exclusively by the sim thread. Background work reads an
// immutable sealed batch and writes one private result slot per submission.
class WasmSyncedJobs {
public:
	enum class Mode { Synced, Update };
	// Where a window's work runs. A local queue on the render thread, while the simulation runs
	// on a thread of its own, uses threads of its own (WasmJobThreads.h): the simulation's joins
	// never wait on that work. Everything else uses the thread pool.
	enum class Workers { Pool, Own };
	static constexpr std::size_t MAX_JOBS_PER_FRAME = WasmJobBatch::MAX_JOBS;
	static constexpr std::size_t MAX_INPUT_BYTES = WasmJobBatch::MAX_BYTES;
	static constexpr std::size_t MAX_FRAME_INPUT_BYTES = WasmJobBatch::MAX_TOTAL_BYTES;
	static constexpr std::uint32_t MAX_DELAY_TICKS = 300;
	static constexpr std::size_t MAX_IN_FLIGHT_JOBS = MAX_JOBS_PER_FRAME * 8;
	static constexpr std::size_t MAX_IN_FLIGHT_INPUT_BYTES = MAX_FRAME_INPUT_BYTES * 4;
	struct Delivery {
		void* owner;
		std::uint32_t id;
		int submittedFrame;
		WasmJobResult result;
	};

	explicit WasmSyncedJobs(Mode mode = Mode::Synced);
	~WasmSyncedJobs();
	// Returns zero for a bounded admission rejection; never depends on worker
	// completion, queue readiness, wall time or worker count.
	// `delayTicks` selects the fixed delivery boundary `submittedFrame + delayTicks`
	// (default 1 = next frame; local Update queues only allow 1).
	std::uint32_t Submit(void* owner, std::shared_ptr<const WasmJobProgram> program,
		std::string exportName, std::span<const std::uint8_t> input,
		WasmJobInstanceMode instanceMode = WasmJobInstanceMode::Fresh,
		std::uint32_t delayTicks = 1
#if defined(TRACY_ENABLE)
		// Immutable owner name, valid until this queue drains; not synced data.
		, std::string_view profileOwner = "native"
#endif
	);
	std::vector<Delivery> BeginFrame(int frame);
	void EndFrame();
	// Dispatch the next-frame jobs submitted so far, while the window stays open.
	// Delivery is unchanged (next BeginFrame, submission order); only wall-clock
	// overlap with the rest of the frame changes.
	void Flush();
	// Local update queues stay open between Update calls (input/draw/init may
	// submit). EndUpdate seals that window and opens the following window.
	std::vector<Delivery> BeginUpdate();
	void EndUpdate(Workers workers = Workers::Pool);
	bool Accepting() const;
	enum class BatchStatus { Ok, InvalidState, InvalidArgument, BufferOverflow };
	// Same-frame results. An optional caller buffer holds fixed spans of each
	// job's declared size. It must remain valid and unobserved until the join.
	// Admission shares this window's job/input quotas.
	BatchStatus RunBatch(void* owner, std::shared_ptr<const WasmJobProgram> program,
		std::string exportName, std::vector<WasmJobBatchInput> inputs,
		std::vector<WasmJobResult>& results, WasmJobInstanceMode instanceMode = WasmJobInstanceMode::Fresh,
		std::optional<std::span<std::uint8_t>> destination = std::nullopt, Workers workers = Workers::Pool);
	// A C-ABI import must unwind by returning a trap, not a C++ exception.
	// Retain host failures so the native frame boundary still terminates the
	// simulation instead of accepting a locally faulted/missing rules module.
	void FailBatch(std::exception_ptr failure);
	void CancelOwner(void* owner);
	void Reset();
	std::uint64_t StateHash(void* owner) const;

private:
	struct State;
	std::unique_ptr<State> state;
};
