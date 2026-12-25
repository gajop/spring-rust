/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <cstdint>

#include <catch_amalgamated.hpp>

#include "Rendering/FramePacer.h"

namespace {

constexpr std::int64_t SECOND = 1000 * 1000;

// Frames begun in ten seconds, each taking `frameUs` and each sleep running over by `lateUs`; with
// `screenUs`, a frame ends at the screen's next refresh, as with VSync.
int FramesIn10s(int rate, std::int64_t frameUs, std::int64_t lateUs, std::int64_t screenUs = 0)
{
	FramePacer pacer;
	std::int64_t now = SECOND;
	pacer.Begin(0, now);
	int frames = 0;
	while (now < 11 * SECOND) {
		if (const std::int64_t left = pacer.Remaining(rate, now); left > 0)
			now += left + lateUs;
		pacer.Begin(rate, now);
		++frames;
		now += frameUs;
		if (screenUs > 0)
			now = (now / screenUs + 1) * screenUs;
	}
	return frames;
}

}

TEST_CASE("FramePacer: the drawn rate holds at the limit")
{
	for (const int rate : {30, 40, 60, 120}) {
		CAPTURE(rate);
		CHECK(FramesIn10s(rate, 2000, 0) == Catch::Approx(rate * 10).epsilon(0.01));
		// a sleep that runs over by a millisecond, as on Windows, does not lower it
		CHECK(FramesIn10s(rate, 2000, 1000) == Catch::Approx(rate * 10).epsilon(0.01));
	}
	// no limit, and a frame slower than the limit: neither waits
	CHECK(FramesIn10s(0, 2000, 1000) == 5000);
	CHECK(FramesIn10s(120, 20000, 1000) == 500);
}

TEST_CASE("FramePacer: a limit at the screen's rate drops no refresh")
{
	for (const double hz : {59.94, 60.0, 60.05}) {
		CAPTURE(hz);
		const auto screenUs = static_cast<std::int64_t>(1e6 / hz);
		CHECK(FramesIn10s(60, 2000, 100, screenUs) >= static_cast<int>(hz * 10) - 1);
	}
	CHECK(FramesIn10s(40, 2000, 100, 16667) == Catch::Approx(400).epsilon(0.02));
	CHECK(FramesIn10s(60, 2000, 100, 1000000 / 144) == Catch::Approx(600).epsilon(0.02));
}

TEST_CASE("FramePacer: no burst after a slow frame")
{
	FramePacer pacer;
	pacer.Begin(60, SECOND);
	pacer.Begin(60, SECOND + 200000);
	CHECK(pacer.Remaining(60, SECOND + 200000) > 16000);
}

TEST_CASE("FramePacer: lower limits while nobody looks")
{
	FramePacer pacer;
	FramePacer::State state{.limit = 60, .screenRate = 144, .focused = true, .rest = {30, 3.0f, 15}};
	const std::int64_t input = 100 * SECOND;
	pacer.Active(input);
	const auto rate = [&](double seconds) { return pacer.Current(state, input + static_cast<std::int64_t>(seconds * SECOND)).rate; };

	CHECK(rate(0) == 60);
	CHECK(rate(2.9) == 60);
	CHECK(rate(3) == 30);
	CHECK(pacer.Current(state, input + 3 * SECOND).resting);

	// behind other windows, the lowest of the two; the pointer over it lifts it for a second
	state.focused = false;
	CHECK(rate(0.5) == 60);
	CHECK(rate(1) == 15);
	CHECK(rate(5) == 15);
	// a view that moves by itself does not, and keeps a window in front from being idle
	pacer.Moved(input + 5 * SECOND);
	CHECK(rate(5.5) == 15);
	state.focused = true;
	CHECK(rate(5.5) == 60);
	CHECK(rate(8) == 30);
	state.focused = false;

	// input lifts it at once: the frame that was far off is due
	pacer.Begin(15, input + 5 * SECOND);
	CHECK(pacer.Remaining(rate(5), input + 5 * SECOND + 20000) > 40000);
	pacer.Active(input + 5 * SECOND + 20000);
	CHECK(pacer.Current(state, input + 5 * SECOND + 20000).rate == 60);
	CHECK(pacer.Remaining(60, input + 5 * SECOND + 20000) == 0);

	// a player's limit below the lower ones stays; without one nothing is limited
	pacer.Active(input);
	state.focused = true;
	state.limit = 24;
	CHECK(rate(5) == 24);
	CHECK_FALSE(pacer.Current(state, input + 5 * SECOND).resting);
	state.limit = 0;
	state.focused = false;
	CHECK(rate(5) == 0);

	// the screen's rate, over the 144 it reports for 144.0 to 144.99
	state = {.limit = -1, .screenRate = 144};
	CHECK(rate(0) == 145);
	CHECK(rate(100) == 145);
}
