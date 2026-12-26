/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "FrameStall.h"

#include <algorithm>
#include <atomic>
#include <string>

#if defined(__linux__)
	#include <sys/resource.h>
	#include <time.h>
#elif defined(_WIN32)
	#include <windows.h>
#endif

#include "Rendering/GL/myGL.h"
#include "Sim/Misc/GlobalConstants.h"
#include "System/Config/ConfigHandler.h"
#include "System/Log/ILog.h"
#include "System/StringUtil.h"

CONFIG(int, FrameStallLogMs).defaultValue(100).minimumValue(0).description(
	"Log a [stall] line naming what a drawn or simulated frame waited for when it takes longer than this many milliseconds. 0 turns it off.");

namespace {
	struct Usage {
		float cpuMs = 0.0f;
		long diskFaults = 0;
		long memoryFaults = 0;
		long waits = 0;
		long preempted = 0;
	};

	Usage ThreadUsage()
	{
		Usage usage;
	#if defined(__linux__)
		timespec time{};
		if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &time) == 0)
			usage.cpuMs = time.tv_sec * 1000.0 + time.tv_nsec * 1e-6;
		rusage resources{};
		if (getrusage(RUSAGE_THREAD, &resources) == 0) {
			usage.diskFaults = resources.ru_majflt;
			usage.memoryFaults = resources.ru_minflt;
			usage.waits = resources.ru_nvcsw;
			usage.preempted = resources.ru_nivcsw;
		}
	#elif defined(_WIN32)
		FILETIME created, exited, kernel, user;
		if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
			const auto ticks = [](const FILETIME& time) {
				return (static_cast<unsigned long long>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
			};
			usage.cpuMs = (ticks(kernel) + ticks(user)) * 1e-4;
		}
	#endif
		return usage;
	}

	struct Recorder {
		spring_time begin = spring_notime;
		Usage usage;
		// What this thread's frames usually take, in ms.
		float usual = 0.0f;
	};
	thread_local Recorder recorder;

	std::atomic<int> simFrames{0};
	std::atomic<bool> simRestarted{true};
	int simFramesAtDraw = 0;

	float LimitMs()
	{
		static const float limit = configHandler->GetInt("FrameStallLogMs");
		return limit;
	}

	void Start(bool callins)
	{
		FrameStall::Spans().clear();
		recorder.begin = spring_gettime();
		recorder.usage = ThreadUsage();
		FrameStall::watching = true;
		FrameStall::watchingCallins = callins;
	}

	std::string DescribeUsage()
	{
		const Usage now = ThreadUsage();
		const Usage& was = recorder.usage;
		std::string text = "computed for " + FloatToString(now.cpuMs - was.cpuMs, "%.0f") + " ms";
	#if defined(__linux__)
		text += ", " + IntToString(now.waits - was.waits) + " waits, " +
			IntToString(now.preempted - was.preempted) + " times put aside for other threads, " +
			IntToString(now.diskFaults - was.diskFaults) + " page faults read from disk and " +
			IntToString(now.memoryFaults - was.memoryFaults) + " from memory";
	#endif
		return text;
	}

	// What the driver moved out of video memory since the last time this was asked, which is once
	// as drawing starts (its counters run from before that) and then at each report.
	std::string DescribeVideoMemory()
	{
	#ifndef HEADLESS
		if (GLAD_GL_NVX_gpu_memory_info) {
			static GLint movesBefore = 0, movedBefore = 0;
			GLint available = 0, moves = 0, moved = 0;
			glGetIntegerv(GL_GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX, &available);
			glGetIntegerv(GL_GPU_MEMORY_INFO_EVICTION_COUNT_NVX, &moves);
			glGetIntegerv(GL_GPU_MEMORY_INFO_EVICTED_MEMORY_NVX, &moved);
			const std::string text = "; video memory: " + IntToString(available / 1024) + " MiB free, " +
				IntToString((moved - movedBefore) / 1024) + " MiB moved out in " +
				IntToString(moves - movesBefore) + " moves since the last report";
			movesBefore = moves;
			movedBefore = moved;
			return text;
		}
	#endif
		return "";
	}

	// A running mean that one stall does not raise by much.
	void Learn(float& usual, float took, float threshold)
	{
		constexpr float KEEP = 0.95f;
		usual = usual * KEEP + std::min(took, std::max(threshold, 1.0f)) * (1.0f - KEEP);
	}

	// The frame that just ended, in ms, if it was a stall; otherwise 0. Ends the timing.
	float Stalled()
	{
		FrameStall::watching = false;
		FrameStall::watchingCallins = false;
		const float took = (spring_gettime() - recorder.begin).toMilliSecsf();
		const float threshold = FrameStall::Threshold(LimitMs(), recorder.usual);
		Learn(recorder.usual, took, threshold);
		return (threshold > 0.0f && took > threshold) ? took : 0.0f;
	}
}

void FrameStall::BeginDraw()
{
	if (LimitMs() <= 0.0f)
		return;
	[[maybe_unused]] static const std::string before = DescribeVideoMemory();
	Start(true);
	simFramesAtDraw = simFrames.load(std::memory_order_relaxed);
}

void FrameStall::EndDraw(bool draws)
{
	if (!watching)
		return;
	const float took = Stalled();
	if (took <= 0.0f || !draws)
		return;
	const std::string usage = DescribeUsage();
	LOG("[stall] a drawn frame took %.0f ms (%s): %s; %d simulation frames ran meanwhile%s", took, usage.c_str(),
		Describe(Spans()).c_str(), simFrames.load(std::memory_order_relaxed) - simFramesAtDraw, DescribeVideoMemory().c_str());
}

namespace {
	spring_time simEnded = spring_notime;
	int simLastFrame = -1;
	// What the simulation usually waits for its next frame, in ms: on one thread, for the drawing.
	float simUsualWait = 0.0f;
	// Drawing and simulating on one thread: the simulation frame is a part of the drawn one.
	thread_local bool simInsideDraw = false;
}

void FrameStall::SimPaused() { simRestarted.store(true, std::memory_order_relaxed); }

void FrameStall::BeginSim(int frame, float speed)
{
	const float limit = LimitMs();
	if (limit <= 0.0f)
		return;
	const bool restarted = simRestarted.exchange(false, std::memory_order_relaxed);
	// Another match, or a loaded save, starts counting elsewhere.
	const bool follows = frame == simLastFrame + 1;
	simLastFrame = frame;
	if (!restarted && follows && speed > 0.0f) {
		constexpr float FRAME_MS = 1000.0f / GAME_SPEED;
		const float waited = (spring_gettime() - simEnded).toMilliSecsf();
		const float threshold = Threshold(limit, std::max(FRAME_MS / speed, simUsualWait));
		// On one thread only the first of a drawn frame's simulation frames waits for the drawing.
		if (!watching || simFrames.load(std::memory_order_relaxed) == simFramesAtDraw)
			Learn(simUsualWait, waited, threshold);
		if (waited > threshold)
			LOG("[stall] the simulation waited %.0f ms for frame %d", waited, frame);
	}
	simInsideDraw = watching;
	if (simInsideDraw)
		watchingCallins = false; // too many of them
	else
		Start(false);
}

void FrameStall::EndSim(int frame)
{
	if (LimitMs() <= 0.0f)
		return;
	simEnded = spring_gettime();
	simFrames.fetch_add(1, std::memory_order_relaxed);
	if (simInsideDraw) {
		watchingCallins = true;
		return;
	}
	const float took = Stalled();
	if (took <= 0.0f)
		return;
	const std::string usage = DescribeUsage();
	LOG("[stall] simulation frame %d took %.0f ms (%s): %s", frame, took, usage.c_str(), Describe(Spans()).c_str());
}
