/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <string_view>

#include "Net/LoadReport.h"
#include "Net/StartVote.h"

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
		// This client is ready and has said so; the match starts when every client has, or without
		// the missing (GAME\StartWaitSeconds).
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

	// The step the engine is at while it builds the world, in its own words.
	void SetStep(std::string_view text);
	// The loading runs: a sign of life from whoever does the work, at least once a second or so
	// where that is possible (every step and count above is one too).
	void Beat();
	// What this client tells the server: the engine's step while the world is built, then the count
	// that moved last. Returns the signs of life so far.
	std::uint32_t GetReport(LoadReport& report);

	// The players of the match being loaded, as the server last told of them.
	void SetPlayer(std::uint8_t playerID, const PlayerLoadStatus& status);
	bool GetPlayer(std::uint8_t playerID, PlayerLoadStatus& status);
	// What the start still waits for, as the server last told it; false until it did, or when the
	// match has no StartWaitSeconds.
	void SetStartWait(const StartWait& wait);
	bool GetStartWait(StartWait& wait);

	// While this client waits for others (Phase::Waiting), a module wants the world and the game's
	// interface shown: the loading screen goes, the match has not begun.
	void RequestShowWorld();
	bool TakeShowWorldRequest();

	// A module asks for the world to be drawn, hidden under the loading screen, at the end of this
	// loading frame (its warm-up draws); the engine takes the request when it draws.
	void RequestWorldDraw();
	bool TakeWorldDrawRequest();
}
