/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <chrono>
#include <cstdlib>
#include <mutex>

#include "System/Log/ILog.h"
#include "System/SimRenderState.h"

namespace SimRenderBridge {

inline bool CollectIntervals()
{
	static const bool enabled = std::getenv("SPRING_OVERLAP_INTERVALS") != nullptr;
	return enabled;
}

class TimingInterval {
public:
	explicit TimingInterval(const char* kind, bool enabled = CollectIntervals())
		: kind(kind), enabled(enabled), begin(enabled ? Clock::now() : Clock::time_point{})
	{}

	bool Active() const { return enabled; }

	void Finish(int frame = -1, unsigned draw = 0)
	{
		if (!enabled)
			return;

		const auto end = Clock::now();
		enabled = false;
		const auto micros = [](Clock::time_point time) {
			return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count());
		};
		LOG("[overlap-interval] %s frame=%d draw=%u begin_us=%lld end_us=%lld",
			kind, frame, draw, micros(begin), micros(end));
	}

private:
	using Clock = std::chrono::steady_clock;
	const char* kind;
	bool enabled;
	Clock::time_point begin;
};

// Record contention on the short exchanges between the sim and render threads.
// The worker's idle pacing delay is independent of the renderer.
class HandoffMutex {
public:
	void lock()
	{
		if (!CollectIntervals()) {
			mutex.lock();
			return;
		}
		if (mutex.try_lock())
			return;
		TimingInterval wait(IsSimThread() ? "worker-wait" : "render-wait", true);
		mutex.lock();
		wait.Finish();
	}

	void unlock() { mutex.unlock(); }

private:
	std::mutex mutex;
};

}
