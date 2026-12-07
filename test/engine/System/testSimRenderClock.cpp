/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include <catch_amalgamated.hpp>

#include "System/SimRenderClock.h"

namespace {

using SimRenderBridge::DrawClock;

// A simulation publishing a snapshot as each frame ends (times in ms), drawn at its own rate.
struct Timeline {
	std::vector<double> published;  // per frame
	double end = 0.0;
};

struct Scenario {
	double frameMs;    // mean time between frames
	double spreadMs;   // each frame comes this much earlier or later at most (uniform)
	int stallEvery;    // every this many frames one takes `stallMs` instead (0: none)
	double stallMs;
	double drawMs;     // time between draws
	bool overlap;      // a spare snapshot can wait (the simulation on its own thread)
};

Timeline MakeTimeline(const Scenario& s, std::uint32_t seed, double length = 20000.0)
{
	std::mt19937 rng(seed);
	std::uniform_real_distribution<double> spread(-s.spreadMs, s.spreadMs);
	Timeline out;
	double at = 0.0;
	for (int frame = 0; at < length; ++frame) {
		out.published.push_back(at);
		const bool stall = (s.stallEvery > 0 && frame % s.stallEvery == s.stallEvery - 1);
		at += stall ? s.stallMs : std::max<double>(1, s.frameMs + spread(rng));
	}
	out.end = at;
	return out;
}

struct Playback {
	int draws = 0;
	int backwards = 0;
	int pastNewest = 0;
	int outOfRange = 0;
	// Draws that showed the same time as the one before while frames kept coming.
	int frozen = 0;
	// Draws that moved on by more than twice their own duration at the pace.
	int skips = 0;
	// Mean distance, in frames, of each draw's step from the step its time asks for.
	double paceError = 0.0;
};

// `estimate(frame, now, frameStart, published)`: the old estimate of t, for comparison; else the clock.
template<typename Estimate>
Playback Play(const Scenario& s, const Timeline& line, Estimate&& estimate, bool useClock)
{
	DrawClock clock;
	Playback out;
	const double pace = 1.0 / s.frameMs;
	int adopted = 0;
	double lastShown = -1.0;
	double lastNow = 0.0;
	for (double now = 1000.0; now < line.end - 1000.0; now += s.drawMs) {
		int newest = adopted;
		while (newest + 1 < static_cast<int>(line.published.size()) && line.published[newest + 1] <= now)
			++newest;
		const bool hasPending = s.overlap && newest > adopted;
		if (!s.overlap)
			adopted = newest;

		double t = 0.0;
		if (useClock) {
			DrawClock::Input in;
			in.nowMs = now;
			in.frame = adopted;
			in.frameMs = line.published[adopted];
			in.hasPending = hasPending;
			in.pendingFrame = newest;
			in.pendingMs = line.published[newest];
			in.canHold = s.overlap;
			in.nominalPace = pace;
			const DrawClock::Output o = clock.Update(in);
			if (o.adopt)
				adopted = newest;
			t = o.t;
		} else {
			adopted = newest;
			t = estimate(adopted, now, line);
		}
		const double shown = adopted - 1.0 + t;
		if (out.draws > 0) {
			const double step = shown - lastShown;
			out.backwards += (step < -1e-9);
			out.frozen += (std::abs(step) < 1e-9);
			out.skips += (step > 2.0 * (now - lastNow) * pace + 0.05);
			out.paceError += std::abs(step - (now - lastNow) * pace);
		}
		out.pastNewest += (shown > newest + 1e-9);
		out.outOfRange += (t < -1e-6 || t > 1.0 + 1e-6);
		out.draws += 1;
		lastShown = shown;
		lastNow = now;
	}
	out.paceError /= std::max(1, out.draws - 1);
	return out;
}

Playback PlayClock(const Scenario& s, std::uint32_t seed)
{
	const Timeline line = MakeTimeline(s, seed);
	return Play(s, line, [](int, double, const Timeline&) { return 0.0; }, true);
}

// The engine's estimate before: time since the frame began (here: since the one before was
// published, the simulation running frames back to back) at the measured pace.
Playback PlayOld(const Scenario& s, std::uint32_t seed)
{
	const Timeline line = MakeTimeline(s, seed);
	return Play(s, line, [&s](int frame, double now, const Timeline& l) {
		return (now - l.published[std::max(0, frame - 1)]) / s.frameMs;
	}, false);
}

}

TEST_CASE("The draw time never goes backwards nor past the newest frame")
{
	const Scenario scenarios[] = {
		// 2000 ships: frames 25-55 ms, a 250 ms stall every 15; drawn at 60, 25 and 18 Hz.
		{40.0, 15.0, 15, 250.0, 1000.0 / 60.0, true},
		{40.0, 15.0, 15, 250.0, 1000.0 / 25.0, true},
		{40.0, 15.0, 15, 250.0, 1000.0 / 18.0, true},
		// Keeping up at 30 Hz with small jitter, drawn at 60 and 144 Hz.
		{1000.0 / 30.0, 2.0, 0, 0.0, 1000.0 / 60.0, true},
		{1000.0 / 30.0, 2.0, 0, 0.0, 1000.0 / 144.0, true},
		// The simulation and the draw on one thread: no spare snapshot.
		{40.0, 15.0, 15, 250.0, 1000.0 / 60.0, false},
		{1000.0 / 30.0, 2.0, 0, 0.0, 1000.0 / 60.0, false},
	};
	for (const Scenario& s: scenarios) {
		for (const std::uint32_t seed: {1u, 2u, 3u}) {
			const Playback p = PlayClock(s, seed);
			CAPTURE(s.frameMs, s.spreadMs, s.stallEvery, s.drawMs, s.overlap, seed, p.frozen, p.skips, p.paceError);
			CHECK(p.backwards == 0);
			CHECK(p.pastNewest == 0);
			CHECK(p.outOfRange == 0);
		}
	}
}

TEST_CASE("Irregular frames are absorbed: few freezes and skips")
{
	// 2000 ships drawn at 60 Hz: frames 25-55 ms apart.
	const Scenario irregular{40.0, 15.0, 0, 0.0, 1000.0 / 60.0, true};
	const Playback p = PlayClock(irregular, 1);
	CAPTURE(p.draws, p.frozen, p.skips, p.paceError);
	CHECK(p.frozen < p.draws / 50);
	CHECK(p.skips < p.draws / 50);
	CHECK(p.paceError < 0.1);

	// Keeping up: smooth.
	const Playback steady = PlayClock({1000.0 / 30.0, 2.0, 0, 0.0, 1000.0 / 60.0, true}, 1);
	CAPTURE(steady.frozen, steady.skips, steady.paceError);
	CHECK(steady.frozen == 0);
	CHECK(steady.skips == 0);
	CHECK(steady.paceError < 0.05);

	// The old estimate drew past the newest frame, and went back after each stall.
	const Scenario stalls{40.0, 15.0, 15, 250.0, 1000.0 / 60.0, true};
	const Playback old = PlayOld(stalls, 1);
	CAPTURE(old.draws, old.backwards, old.pastNewest);
	CHECK(old.backwards > 10);
	CHECK(old.pastNewest > old.draws / 5);
	CHECK(PlayClock(stalls, 1).backwards == 0);
}

TEST_CASE("Pause, resume, a speed change and a new game")
{
	DrawClock clock;
	DrawClock::Input in;
	in.canHold = true;
	in.nominalPace = 0.03;
	double shown = -1.0;
	int adopted = 0;
	const auto draw = [&](double now, int newest, double newestMs, bool paused) {
		in.nowMs = now;
		in.frame = adopted;
		in.hasPending = newest != adopted;
		in.pendingFrame = newest;
		in.pendingMs = newestMs;
		in.paused = paused;
		const auto o = clock.Update(in);
		if (o.adopt)
			adopted = newest;
		in.frameMs = (o.adopt ? newestMs : in.frameMs);
		const double now_shown = adopted - 1.0 + o.t;
		CHECK(now_shown >= shown - 1e-9);
		CHECK(now_shown <= newest + 1e-9);
		shown = now_shown;
	};
	// 30 frames a second for 2 s.
	double now = 0.0;
	int frame = 0;
	for (; frame < 60; ++frame)
		for (int i = 0; i < 2; ++i, now += 1000.0 / 60.0)
			draw(now, frame, frame * 1000.0 / 30.0, false);
	// Paused for 3 s: the draw reaches the newest frame and stays there.
	for (int i = 0; i < 180; ++i, now += 1000.0 / 60.0)
		draw(now, frame - 1, (frame - 1) * 1000.0 / 30.0, true);
	CHECK(shown == Catch::Approx(frame - 1));
	// Resumed at double speed: it follows within a second.
	const double resumed = now;
	for (int i = 0; i < 120; ++i, ++frame) {
		draw(now, frame, resumed + i * 1000.0 / 60.0, false);
		now += 1000.0 / 60.0;
	}
	CHECK(shown > frame - 3.0);
	// A new game from frame 0: starts again.
	adopted = 0;
	shown = -1.0;
	in.frameMs = now;
	draw(now + 10.0, 0, now, false);
	CHECK(shown <= 0.0);
}
