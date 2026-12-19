/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LoadingState.h"

#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {
	struct Stage {
		std::string name;
		std::uint32_t done = 0;
		std::uint32_t total = 0;
	};

	// Written by the loading thread (LoadingMT=1) and the main thread, read by the screen.
	std::mutex mutex;
	// Atomic on its own: every module call reads it (the slow-call log while preparing).
	std::atomic<loading::Phase> phase = loading::Phase::Started;
	std::uint32_t worldDone = 0;
	std::uint32_t worldTotal = 0;
	std::vector<Stage> stages;
}

namespace loading {
	void Begin()
	{
		std::lock_guard<std::mutex> lock(mutex);
		phase.store(Phase::World, std::memory_order_relaxed);
		worldDone = 0;
		worldTotal = 0;
		stages.clear();
	}

	void SetPhase(Phase next)
	{
		phase.store(next, std::memory_order_relaxed);
	}

	Phase GetPhase()
	{
		return phase.load(std::memory_order_relaxed);
	}

	void SetWorldStep(std::uint32_t done, std::uint32_t total)
	{
		std::lock_guard<std::mutex> lock(mutex);
		worldDone = done;
		worldTotal = total;
	}

	void GetWorldStep(std::uint32_t& done, std::uint32_t& total)
	{
		std::lock_guard<std::mutex> lock(mutex);
		done = worldDone;
		total = worldTotal;
	}

	void SetStage(std::string_view name, std::uint32_t done, std::uint32_t total)
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (Stage& stage: stages) {
			if (stage.name == name) {
				stage.done = done;
				stage.total = total;
				return;
			}
		}
		stages.push_back({std::string(name), done, total});
	}

	bool GetStage(std::string_view name, std::uint32_t& done, std::uint32_t& total)
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (const Stage& stage: stages) {
			if (stage.name == name) {
				done = stage.done;
				total = stage.total;
				return true;
			}
		}
		return false;
	}
}
