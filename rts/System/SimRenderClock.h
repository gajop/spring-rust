/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace SimRenderBridge {

// The draw's place in game time, for interpolating between simulation states.
//
// Draw time is counted in simulation frames: frame N's state is drawn at time N. The state of
// frame N keeps frame N-1's transforms too (`preFrameTra`), so it can be drawn anywhere from
// N-1 to N, with interpolation fraction t = time - (N - 1).
//
// This is snapshot interpolation with a playout delay (G. Fiedler, "Snapshot Interpolation",
// Gaffer on Games, 2014; Valve, "Source Multiplayer Networking": cl_interp, entity
// interpolation). The clock runs on the draw's own time at the simulation's measured pace and
// is steered gently toward a target a little behind the newest frame. Frames that arrive
// irregularly are absorbed by that margin: a frame that comes early waits in the snapshot
// mailbox's spare slot until the draw reaches it, and one that comes late finds the draw
// still inside the frame before. The draw time never goes backwards and never passes the
// newest frame (no extrapolation); during a stall longer than the margin it holds on the
// newest state.
//
// Without a spare snapshot (the simulation and the draw on one thread) the margin is zero:
// the draw stays between the newest frame and the one before it.
class DrawClock {
public:
	struct Input {
		double nowMs = 0.0;
		// The state drawn so far (the adopted snapshot, or the simulation's own frame), and
		// when it became drawable.
		int frame = 0;
		double frameMs = 0.0;
		// A newer published snapshot that has not been adopted yet.
		bool hasPending = false;
		int pendingFrame = 0;
		double pendingMs = 0.0;
		// Whether the pending snapshot may wait in the mailbox (simulation on its own thread).
		bool canHold = false;
		bool paused = false;
		// Frames per millisecond to assume before any have been measured.
		double nominalPace = 0.03;
	};

	struct Output {
		// Interpolation fraction (0 to 1) for the snapshot drawn this frame.
		float t = 1.0f;
		// Take the pending snapshot now.
		bool adopt = false;
	};

	Output Update(const Input& in)
	{
		const int newest = in.hasPending ? in.pendingFrame : in.frame;
		const double newestMs = in.hasPending ? in.pendingMs : in.frameMs;
		// A new game, a reload or a rewind: start again.
		if (started && (newest < lastNewest || in.frame < lastFrame))
			Reset();

		if (!started || newest > lastNewest)
			Published(newest, newestMs, in.paused);
		pausedSincePublished |= in.paused;

		const double pace = Pace(in.nominalPace);
		lag = in.canHold ? std::clamp<double>(LAG_PER_JITTER * jitter, MIN_LAG, MAX_LAG) : 0;
		// Where the clock should be: a frame and `lag` behind where the simulation is now (the
		// newest frame, moved on at the pace since it was published), never past the newest frame.
		const double phase = std::max<double>(0, (in.nowMs - newestMs) * pace);
		const double target = std::min<double>(newest, (newest - 1) - lag + phase);

		if (!started) {
			time = target;
		} else {
			const double dt = std::max<double>(0, in.nowMs - lastMs);
			const double error = target - time;
			if (error > RESYNC_FRAMES) {
				// Far behind (fast-forward, a long pause at a new speed): jump.
				time = target;
			} else {
				// Steer: a little faster or slower than the pace until the clock is on target;
				// more than a frame behind, catch up faster.
				const double faster = (error > 1) ? std::min<double>(MAX_CATCH_UP, MAX_STEER + CATCH_UP_GAIN * (error - 1)) : MAX_STEER;
				time += dt * pace * (1 + std::clamp<double>(STEER_GAIN * error, -MAX_STEER, faster));
			}
		}
		time = std::min<double>(time, newest);

		Output out;
		int drawn = in.frame;
		if (in.hasPending) {
			// Take the pending snapshot once the draw has reached the end of the adopted one, or
			// at once when it may not wait or brings the same frame again (orders while paused).
			out.adopt = !in.canHold || in.pendingFrame <= in.frame || time >= in.frame;
			if (out.adopt)
				drawn = in.pendingFrame;
		}
		// Inside the drawn snapshot's range: forward when it starts later (a skipped frame),
		// never backward (the time is never past the newest frame).
		time = std::clamp<double>(time, drawn - 1, drawn);
		out.t = static_cast<float>(time - (drawn - 1));

		started = true;
		lastMs = in.nowMs;
		lastFrame = drawn;
		lastNewest = newest;
		return out;
	}

	void Reset()
	{
		started = false;
		pausedSincePublished = false;
		samples = 0;
		jitter = 0;
	}

	double Lag() const { return lag; }
	double Pace(double nominal) const
	{
		if (samples < 2)
			return nominal;
		const Sample& first = history[(next + HISTORY - samples) % HISTORY];
		const Sample& last = history[(next + HISTORY - 1) % HISTORY];
		const double ms = last.ms - first.ms;
		return (ms > 0) ? (last.frame - first.frame) / ms : nominal;
	}

private:
	struct Sample {
		int frame = 0;
		double ms = 0.0;
	};

	void Published(int frame, double ms, bool paused)
	{
		// After a pause the interval says nothing of the pace: measure again.
		if (pausedSincePublished || paused)
			samples = 0;
		pausedSincePublished = false;

		if (samples >= 2) {
			// How irregularly frames arrive, in frames: how much later or earlier than the pace
			// this one came. One stall longer than the margin can cover is no reason to draw
			// further behind all the time, so a sample counts at most a frame.
			const Sample& last = history[(next + HISTORY - 1) % HISTORY];
			const double late = (ms - last.ms) * Pace(0) - (frame - last.frame);
			jitter += JITTER_WEIGHT * (std::min<double>(std::abs(late), MAX_JITTER_SAMPLE) - jitter);
		}
		history[next] = {frame, ms};
		next = (next + 1) % HISTORY;
		samples = std::min(samples + 1, HISTORY);
	}

	// Steering: fraction of the pace added per frame of error, and its limit either way.
	static constexpr double STEER_GAIN = 0.5;
	static constexpr double MAX_STEER = 0.2;
	// More than a frame behind: up to this much faster.
	static constexpr double CATCH_UP_GAIN = 0.5;
	static constexpr double MAX_CATCH_UP = 1.5;
	// Further behind than this, jump.
	static constexpr double RESYNC_FRAMES = 8.0;
	// The margin behind the newest frame, from how irregularly frames arrive (their mean
	// deviation from the pace): a frame later than the margin finds the draw holding the newest
	// state, one earlier than a frame less the margin replaces the waiting one (the draw skips
	// it). 2.5 deviations cover about nine in ten arrivals.
	static constexpr double LAG_PER_JITTER = 2.5;
	static constexpr double MIN_LAG = 0.25;
	static constexpr double MAX_LAG = 0.75;
	static constexpr double JITTER_WEIGHT = 0.05;
	static constexpr double MAX_JITTER_SAMPLE = 1.0;
	// Frames the pace is measured over.
	static constexpr int HISTORY = 8;

	std::array<Sample, HISTORY> history{};
	int next = 0;
	int samples = 0;
	double jitter = 0.0;
	double lag = 0.0;
	bool pausedSincePublished = false;

	bool started = false;
	double time = 0.0;
	double lastMs = 0.0;
	int lastFrame = 0;
	int lastNewest = 0;
};

}
