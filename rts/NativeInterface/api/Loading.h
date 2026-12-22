/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <stdint.h>

#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

// Loading (API 1.32+): one loading screen covers a game from its first loading frame to the start
// of the match. The engine builds the world (LOADING_PHASE_WORLD), then calls each unsynced module's
// LoadFrame every frame until all of them say they are ready (LOADING_PHASE_PREPARING); only then
// does this client tell the server it has loaded, and the match starts once every client has
// (LOADING_PHASE_WAITING). The Intro module draws the screen throughout and reads where loading
// stands here; any module reports its own work as named stages.

enum LoadingPhase {
	LOADING_PHASE_WORLD = 0,
	LOADING_PHASE_PREPARING = 1,
	LOADING_PHASE_WAITING = 2,
	LOADING_PHASE_STARTED = 3,
};

struct GetLoadStateQuery {
	uint8_t _unused;
};

struct GetLoadStateResult {
	const Error* error;
	// LoadingPhase
	uint32_t phase;
	// The engine's steps building the world: worldDone of worldTotal.
	uint32_t worldDone;
	uint32_t worldTotal;
	// Microseconds since this game began loading, on the engine's clock: a loading screen times
	// its own parts by it (0 when no game is loading).
	uint64_t elapsedMicros;
};

struct SetLoadStageQuery {
	const char* name;
	uint32_t done;
	// 0 while the stage's size is not known.
	uint32_t total;
};

struct SetLoadStageResult {
	const Error* error;
};

struct GetLoadStageQuery {
	const char* name;
};

struct GetLoadStageResult {
	const Error* error;
	// Whether anything reported the stage yet.
	bool known;
	uint32_t done;
	uint32_t total;
};

struct RequestWorldDrawQuery {
	uint8_t _unused;
};

struct RequestWorldDrawResult {
	const Error* error;
};

struct LoadingApi {
	// Where loading stands: its phase and the engine's world steps.
	void (*GetLoadState)(const GetLoadStateQuery* query, GetLoadStateResult* result);
	// Reports a named stage's count of work done. The engine reports `engine:models` (models read)
	// and `engine:modules` (the game's modules compiled and initialized).
	void (*SetLoadStage)(const SetLoadStageQuery* query, SetLoadStageResult* result);
	// A named stage's count as last reported.
	void (*GetLoadStage)(const GetLoadStageQuery* query, GetLoadStageResult* result);
	// While the game prepares (LOADING_PHASE_PREPARING): draw the world at the end of this loading
	// frame, hidden under the loading screen, for a module's warm-up draws. A loading frame nobody
	// asks this of draws the loading screen alone, so what a first draw would make is made in
	// LoadFrame first, at the game's pace.
	void (*RequestWorldDraw)(const RequestWorldDrawQuery* query, RequestWorldDrawResult* result);
};

extern const LoadingApi LOADING_API;

#ifdef __cplusplus
}
#endif
