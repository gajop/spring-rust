/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <functional>

#include "FramePacer.h"

union SDL_Event;

// Holds drawn frames back to `FrameRateLimit` a second. The main loop waits here before it reads the
// input and takes the simulation's newest state, so a limited frame shows no older state than an
// unlimited one. It sleeps; it never spins.
namespace FrameLimiter {
	// Waits until the next drawn frame is due. `pump`, when given, runs every couple of milliseconds
	// meanwhile (the network and the simulation, where they share this thread with drawing) and
	// returns false to end the wait.
	void Wait(const std::function<bool()>& pump);
	// A frame that is not limited (loading, a recording) begins.
	void Skip();

	// Input lifts the lower limits at once, as does the window coming to the front.
	void NoteEvent(const SDL_Event& event);
	// The view this frame is drawn from: while it moves (a held key, the pointer at the screen's
	// edge, a camera that follows a unit) the game is not idle.
	void NoteView(const float* position, const float* direction);

	// The lower limits of the menu's module, or of the game's. The menu's hold while it is in front:
	// no game runs, or one runs as the scene behind it.
	void SetRest(bool menu, const RestFrameRates& rates);

	// The limit in force for the last frame waited for.
	FramePacer::Limit Current();
	// The refresh rate of the window's display.
	int ScreenRate();
}
