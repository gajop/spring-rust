/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <cstdint>

// When the next drawn frame is due under a limit of drawn frames a second. Times in microseconds.
// The clock, the window and the sleeping are FrameLimiter's.

// Lower limits a module asks for while nobody looks closely (0: none).
struct RestFrameRates {
	int idle = 0;           // once there has been no input for `idleSeconds`
	float idleSeconds = 0.0f;
	int background = 0;     // while the window does not have the input focus
};

class FramePacer {
public:
	// Input reaches a window without the focus too (the pointer over it, the wheel): full rate for this long.
	static constexpr std::int64_t BACKGROUND_INPUT_US = 1000 * 1000;

	struct State {
		int limit = 0;       // the player's: 0 none and no lower ones either, below 0 the screen's rate
		int screenRate = 60; // whole frames a second, as the display reports it (59.94 is 59)
		bool focused = true;
		RestFrameRates rest;
	};
	struct Limit {
		int rate = 0;        // 0: none
		bool resting = false; // one of the lower limits; input lifts it
	};

	// Input arrived, or the window came to the front.
	void Active(std::int64_t now) { lastInput = lastMoved = now; }
	// The view moved, by itself perhaps: not idle, but behind other windows still in the background.
	void Moved(std::int64_t now) { lastMoved = now; }

	Limit Current(const State& state, std::int64_t now) const
	{
		if (state.limit == 0)
			return {};
		// One above the screen's: its rate is rounded down, and with VSync on the screen paces.
		const int full = (state.limit < 0) ? std::max(1, state.screenRate) + 1 : state.limit;
		int rest = 0;
		const auto lower = [&rest](int rate) { if (rate > 0) rest = (rest > 0) ? std::min(rest, rate) : rate; };
		if (now - lastMoved >= static_cast<std::int64_t>(state.rest.idleSeconds * 1e6f))
			lower(state.rest.idle);
		if (!state.focused && now - lastInput >= BACKGROUND_INPUT_US)
			lower(state.rest.background);
		if (rest > 0 && rest < full)
			return {rest, true};
		return {full, false};
	}

	// Until the next frame is due under `rate`; 0: now.
	std::int64_t Remaining(int rate, std::int64_t now) const
	{
		return (rate <= 0) ? 0 : std::max<std::int64_t>(0, last + Period(rate) - now);
	}

	// A frame begins. One a little late (a sleep that ran over) keeps the schedule, so that the
	// rate holds; after a slow one the schedule starts anew, so that no burst makes up for it.
	void Begin(int rate, std::int64_t now)
	{
		const std::int64_t due = last + Period(std::max(1, rate));
		last = (rate > 0 && now >= due && now - due < Period(rate) / 2) ? due : now;
	}

private:
	// Half a percent short: a limit equal to the screen's rate must not fall behind the screen,
	// which would drop a frame every so often.
	static std::int64_t Period(int rate) { return 995000 / rate; }

	std::int64_t last = 0;
	std::int64_t lastInput = 0;
	std::int64_t lastMoved = 0; // never before lastInput
};
