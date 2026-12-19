/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <string_view>

// Where loading stands, for the one loading screen that covers it from its first frame to the start
// of the match: the engine's steps building the world, then the game's own preparation (LoadFrame)
// until every module says it is ready, then the wait for the other clients. Stages are named counts
// any module or the engine reports (`engine:models`, a game's `materials`), read by the screen.
namespace loading {
	enum class Phase : std::uint8_t {
		// The engine builds the world: map, definitions, simulation, the game's modules.
		World = 0,
		// The world is built; the game prepares in LoadFrame until every module is ready.
		Preparing = 1,
		// This client is ready and has said so; the match starts when every client has.
		Waiting = 2,
		// The match has begun, or no game is loading.
		Started = 3,
	};

	// A game starts loading: phase World, no stages.
	void Begin();
	void SetPhase(Phase phase);
	Phase GetPhase();

	// Microseconds since Begin, 0 before any.
	std::uint64_t ElapsedMicros();

	// The engine's steps building the world: `done` of `total`.
	void SetWorldStep(std::uint32_t done, std::uint32_t total);
	void GetWorldStep(std::uint32_t& done, std::uint32_t& total);

	// A named count of work done; `total` 0 is a stage whose size is not known yet.
	void SetStage(std::string_view name, std::uint32_t done, std::uint32_t total);
	bool GetStage(std::string_view name, std::uint32_t& done, std::uint32_t& total);

	// A module asks for the world to be drawn, hidden under the loading screen, at the end of this
	// loading frame (its warm-up draws); the engine takes the request when it draws.
	void RequestWorldDraw();
	bool TakeWorldDrawRequest();
}
