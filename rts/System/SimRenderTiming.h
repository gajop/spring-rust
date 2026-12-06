/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <chrono>
#include <cstdlib>
#include <mutex>
#if defined(__linux__)
#include <time.h>
#endif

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
	explicit TimingInterval(const char* kind, bool enabled = CollectIntervals(), bool measureCpu = false)
		: kind(kind), enabled(enabled), begin(enabled ? Clock::now() : Clock::time_point{}),
		  cpuBegin(enabled && measureCpu ? ThreadCpuMicros() : -1)
	{}

	bool Active() const { return enabled; }

	void Finish(int frame = -1, unsigned draw = 0)
	{
		if (!enabled)
			return;

		const auto end = Clock::now();
		const long long cpuElapsed = cpuBegin >= 0 ? ThreadCpuMicros() - cpuBegin : -1;
		enabled = false;
		const auto micros = [](Clock::time_point time) {
			return static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count());
		};
		LOG("[overlap-interval] %s frame=%d draw=%u begin_us=%lld end_us=%lld cpu_us=%lld",
			kind, frame, draw, micros(begin), micros(end), cpuElapsed);
	}

private:
	static long long ThreadCpuMicros()
	{
#if defined(__linux__)
		timespec time{};
		if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0)
			return static_cast<long long>(time.tv_sec) * 1000000 + time.tv_nsec / 1000;
#endif
		return -1;
	}

	using Clock = std::chrono::steady_clock;
	const char* kind;
	bool enabled;
	Clock::time_point begin;
	const long long cpuBegin;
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
