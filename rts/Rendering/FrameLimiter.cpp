/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "FrameLimiter.h"

#include <algorithm>
#include <array>

#include <SDL_events.h>
#include <SDL_video.h>

#include "Game/Game.h"
#include "Menu/LuaMenuController.h"
#include "Rendering/GlobalRendering.h"
#include "System/Config/ConfigHandler.h"
#include "System/Misc/SpringTime.h"

#include <tracy/Tracy.hpp>

CONFIG(int, FrameRateLimit)
	.defaultValue(0)
	.minimumValue(-1)
	.maximumValue(1000)
	.description("The most frames drawn a second; simulation, input and network do not slow down."
		" -1: the display's refresh rate. 0: no limit, nor the lower ones a game asks for while"
		" nobody looks (idle, or the window not in front).");

namespace {
	// Sleeps between looks at the input while a lower limit holds, and between runs of `pump`.
	constexpr std::int64_t INPUT_SLICE_US = 5000;
	constexpr std::int64_t PUMP_SLICE_US = 2000;
	// Some drivers and remote desktops report no refresh rate, or 1 for "the default".
	constexpr int LOWEST_SCREEN_RATE = 24;
	constexpr int UNKNOWN_SCREEN_RATE = 60;

	FramePacer pacer;
	FramePacer::Limit current;
	std::array<RestFrameRates, 2> rests; // the game's, the menu's
	std::array<float, 6> view = {};
	bool wasFocused = true;
	int screenRate = 0;
	spring_time screenRateRead = spring_notime;

	std::int64_t Now() { return spring_gettime().toMicroSecsi(); }

	bool IsInput(std::uint32_t type) { return type >= SDL_KEYDOWN && type <= SDL_MOUSEWHEEL; }

	bool InputWaits()
	{
	#ifdef HEADLESS
		return false;
	#else
		SDL_PumpEvents();
		return SDL_HasEvents(SDL_KEYDOWN, SDL_MOUSEWHEEL) == SDL_TRUE;
	#endif
	}

	FramePacer::State ReadState()
	{
		SDL_Window* window = globalRendering->GetWindow();
		FramePacer::State state;
		state.limit = configHandler->GetInt("FrameRateLimit");
		if (state.limit == 0)
			return state;
		state.screenRate = FrameLimiter::ScreenRate();
		state.focused = window == nullptr || (SDL_GetWindowFlags(window) & SDL_WINDOW_INPUT_FOCUS) != 0;
		if (state.focused && !wasFocused)
			pacer.Active(Now());
		wasFocused = state.focused;
		state.rest = rests[game == nullptr || CLuaMenuController::GameBehindMenu()];
		return state;
	}
}

int FrameLimiter::ScreenRate()
{
	const spring_time now = spring_gettime();
	// asked again now and then: the window may move to another display, or the display change its mode
	if (screenRate == 0 || (now - screenRateRead).toMilliSecsi() >= 1000) {
		SDL_DisplayMode mode;
		const bool known = SDL_GetCurrentDisplayMode(std::max(0, globalRendering->GetCurrentDisplayIndex()), &mode) == 0;
		screenRate = (known && mode.refresh_rate >= LOWEST_SCREEN_RATE) ? mode.refresh_rate : UNKNOWN_SCREEN_RATE;
		screenRateRead = now;
	}
	return screenRate;
}

void FrameLimiter::Wait(const std::function<bool()>& pump)
{
	ZoneScopedN("FrameLimiter::Wait");
	FramePacer::State state = ReadState();
	for (;;) {
		std::int64_t now = Now();
		current = pacer.Current(state, now);
		if (current.resting) {
			if (InputWaits())
				pacer.Active(now);
			state.focused = ReadState().focused; // the pump above may have brought it back
			current = pacer.Current(state, now);
		}
		std::int64_t left = pacer.Remaining(current.rate, now);
		if (left <= 0)
			break;
		if (pump) {
			if (!pump())
				break;
			now = Now();
			left = std::min(pacer.Remaining(current.rate, now), PUMP_SLICE_US);
		}
		if (current.resting)
			left = std::min(left, INPUT_SLICE_US);
		if (left > 0)
			spring_time::fromMicroSecs(left).sleep(true);
	}
	pacer.Begin(current.rate, Now());
}

void FrameLimiter::Skip()
{
	current = {};
	const std::int64_t now = Now();
	pacer.Begin(0, now);
	pacer.Active(now); // what follows loading is new to look at, however long that took
}

void FrameLimiter::NoteEvent(const SDL_Event& event)
{
	if (IsInput(event.type))
		pacer.Active(Now());
}

void FrameLimiter::NoteView(const float* position, const float* direction)
{
	std::array<float, 6> seen;
	std::copy_n(position, 3, seen.begin());
	std::copy_n(direction, 3, seen.begin() + 3);
	if (seen != view)
		pacer.Moved(Now());
	view = seen;
}

void FrameLimiter::SetRest(bool menu, const RestFrameRates& rates) { rests[menu] = rates; }
FramePacer::Limit FrameLimiter::Current() { return current; }
