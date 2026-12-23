/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _VIDEO_CAPTURING_H
#define _VIDEO_CAPTURING_H

#include <atomic>

#include "System/Misc/NonCopyable.h"

class IVideoCapturing : public spring::noncopyable {

protected:
	IVideoCapturing() {}
	virtual ~IVideoCapturing() { FreeInstance(); }

public:
	static IVideoCapturing* GetInstance();
	static void FreeInstance();
	static bool SetCapturing(bool enable);

	virtual void RenderFrame() = 0;

	void SetAllowRecord(bool enable)
	{
		// One step, so enabling twice at once from two threads is one start.
		unsigned int now = recordTurns.load(std::memory_order_relaxed);
		while ((now % 2 == 1) != enable && !recordTurns.compare_exchange_weak(now, now + 1, std::memory_order_relaxed)) {}
	}
	/// Times recording was allowed anew: tells a recording stopped and started between two draws.
	unsigned int RecordStarts() const { return (recordTurns.load(std::memory_order_relaxed) + 1) / 2; }

	void SetLastFrameTime(float time) { lastFrameTime = time; }
	void SetTimeOffset(float offset) { timeOffset = offset; }

	float GetLastFrameTime() const { return lastFrameTime; }
	float GetTimeOffset() const { return timeOffset; }

	/**
	 * Indicates whether it is possible/supported to capture a video.
	 *
	 * @return	true if it is possible/supported to capture a video
	 */
	virtual bool IsCapturingSupported() const = 0;

	/**
	 * Indicates whether a video is currently being captured.
	 *
	 * @return	true if a video is currently being captured
	 */
	bool IsCapturing() const { return capturing; }
	bool AllowRecord() const { return recordTurns.load(std::memory_order_relaxed) % 2 == 1; }

protected:
	virtual void StartCapturing() {}
	virtual void StopCapturing() {}

protected:
	// (can also be) set by Lua; regulates framerate and timing interpolation.
	// Times recording was allowed or stopped: odd while it is allowed.
	std::atomic<unsigned int> recordTurns{0};
	// internal state
	bool capturing = false;

	float lastFrameTime = 0.0f;
	float timeOffset = 0.0f;
};

#define videoCapturing IVideoCapturing::GetInstance()

#endif // _VIDEO_CAPTURING_H
