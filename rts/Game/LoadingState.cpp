/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LoadingState.h"

#include "System/Misc/SpringTime.h"

#include <algorithm>
#include <atomic>
#include <map>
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
	std::atomic<bool> worldDrawRequested = false;
	// When Begin was called, on the engine's clock (spring_gettime, microseconds); 0: never.
	std::atomic<std::int64_t> began = 0;
	std::uint32_t worldDone = 0;
	std::uint32_t worldTotal = 0;
	std::vector<Stage> stages;
	std::string step;
	std::string movedStage; // the stage whose count moved last
	std::uint32_t beats = 0;
	struct ToldPlayer {
		PlayerLoadStatus status;
		spring_time told;
	};
	std::map<std::uint8_t, ToldPlayer> players;
	StartWait startWait;
	spring_time startWaitTold = spring_notime;
	std::atomic<bool> showWorldRequested = false;
}

namespace loading {
	void Begin()
	{
		std::lock_guard<std::mutex> lock(mutex);
		phase.store(Phase::World, std::memory_order_relaxed);
		worldDrawRequested.store(false, std::memory_order_relaxed);
		began.store(spring_gettime().toMicroSecsi(), std::memory_order_relaxed);
		worldDone = 0;
		worldTotal = 0;
		stages.clear();
		step.clear();
		movedStage.clear();
		beats = 0;
		players.clear();
		startWaitTold = spring_notime;
		showWorldRequested.store(false, std::memory_order_relaxed);
	}

	void SetPhase(Phase next)
	{
		phase.store(next, std::memory_order_relaxed);
	}

	Phase GetPhase()
	{
		return phase.load(std::memory_order_relaxed);
	}

	std::uint64_t ElapsedMicros()
	{
		const std::int64_t at = began.load(std::memory_order_relaxed);
		if (at == 0)
			return 0;
		return static_cast<std::uint64_t>(std::max<std::int64_t>(0, spring_gettime().toMicroSecsi() - at));
	}

	void SetWorldStep(std::uint32_t done, std::uint32_t total)
	{
		std::lock_guard<std::mutex> lock(mutex);
		beats += 1;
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
		beats += 1;
		for (Stage& stage: stages) {
			if (stage.name == name) {
				if (stage.done != done || stage.total != total)
					movedStage = name;
				stage.done = done;
				stage.total = total;
				return;
			}
		}
		movedStage = name;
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

	void SetStep(std::string_view text)
	{
		std::lock_guard<std::mutex> lock(mutex);
		beats += 1;
		step = text;
	}

	void Beat()
	{
		std::lock_guard<std::mutex> lock(mutex);
		beats += 1;
	}

	std::uint32_t GetReport(LoadReport& report)
	{
		std::lock_guard<std::mutex> lock(mutex);
		const Phase at = GetPhase();
		report = {};
		report.phase = static_cast<std::uint8_t>(at);
		if (at == Phase::World) {
			report.done = worldDone;
			report.total = worldTotal;
			report.step = step;
		} else if (at == Phase::Preparing) {
			for (const Stage& stage: stages) {
				if (stage.name != movedStage)
					continue;
				report.done = stage.done;
				report.total = stage.total;
				report.step = stage.name;
			}
		}
		// as it arrives: the server compares reports
		report.step.resize(std::min(report.step.size(), LoadReport::MAX_STEP));
		return beats;
	}

	void SetPlayer(std::uint8_t playerID, const PlayerLoadStatus& status)
	{
		std::lock_guard<std::mutex> lock(mutex);
		players[playerID] = {status, spring_gettime()};
	}

	bool GetPlayer(std::uint8_t playerID, PlayerLoadStatus& status)
	{
		std::lock_guard<std::mutex> lock(mutex);
		const auto found = players.find(playerID);
		if (found == players.end())
			return false;
		status = found->second.status;
		// The ages go on when the server falls silent too.
		if (status.connection != PlayerLoadStatus::Never) {
			const auto since = static_cast<std::uint32_t>(std::max<std::int64_t>(0, spring_tomsecs(spring_gettime() - found->second.told)));
			status.heardMs += since;
			status.aliveMs += since;
			status.changedMs += since;
		}
		return true;
	}

	void SetStartWait(const StartWait& wait)
	{
		std::lock_guard<std::mutex> lock(mutex);
		startWait = wait;
		startWaitTold = spring_gettime();
	}

	bool GetStartWait(StartWait& wait)
	{
		std::lock_guard<std::mutex> lock(mutex);
		if (!spring_istime(startWaitTold))
			return false;
		wait = startWait;
		if (wait.leftMs != StartWait::NO_LIMIT) {
			const auto since = static_cast<std::uint32_t>(std::max<std::int64_t>(0, spring_tomsecs(spring_gettime() - startWaitTold)));
			wait.leftMs -= std::min(wait.leftMs, since);
		}
		return true;
	}

	void RequestShowWorld()
	{
		showWorldRequested.store(true, std::memory_order_relaxed);
	}

	bool TakeShowWorldRequest()
	{
		return showWorldRequested.exchange(false, std::memory_order_relaxed);
	}

	void RequestWorldDraw()
	{
		worldDrawRequested.store(true, std::memory_order_relaxed);
	}

	bool TakeWorldDrawRequest()
	{
		return worldDrawRequested.exchange(false, std::memory_order_relaxed);
	}
}
