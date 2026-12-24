/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "System/FrameStallSpans.h"

// Freezes a player can see, named in the infolog when they happen: a drawn frame or a simulation
// frame that took longer than FrameStallLogMs. One "[stall]" line gives how long it took, how much
// of that the thread computed and how much it waited, what ran for long inside it (engine timers
// and module callins, inner ones in brackets), page faults, whether the simulation went on
// meanwhile and what the driver says about video memory.
//
// Always on: a frame costs a few clock reads; the report is built only once a frame was slow.
namespace FrameStall {
	void BeginDraw();
	// `draws`: a match or menu was running for the whole frame, rather than loading.
	void EndDraw(bool draws);

	// Around CGame::SimFrame. `speed` is simulation speed over normal.
	void BeginSim(int frame, float speed);
	void EndSim(int frame);
	// Something other than time decides when the next simulation frame comes (a pause, a recording):
	// the wait for it is no stall.
	void SimPaused();
}
