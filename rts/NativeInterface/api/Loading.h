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

struct DrawBootScreenQuery {
	uint8_t _unused;
};

struct DrawBootScreenResult {
	const Error* error;
	// Whether there was a boot screen to draw.
	bool drawn;
	// Seconds since this showing began, as drawn: what the game draws over it moves in step.
	float seconds;
};

enum LoadPlayerConnection {
	LOAD_PLAYER_NEVER_CONNECTED = 0,
	LOAD_PLAYER_CONNECTED = 1,
	LOAD_PLAYER_LOST = 2,
};

struct GetLoadPlayerQuery {
	int32_t playerID;
};

struct GetLoadPlayerResult {
	const Error* error;
	// Whether the server told of this player yet: never in a match of one player or a replay.
	bool known;
	// LoadPlayerConnection
	uint32_t connection;
	// How often the player connected: past 1, it came back.
	uint32_t connections;
	// LoadingPhase, of the player's own loading.
	uint32_t phase;
	// The count of the player's step: done of total (0 while its size is not known).
	uint32_t done;
	uint32_t total;
	// Milliseconds since the server heard of the player's loading, since that loading was seen to
	// run, and since its phase, step or count changed. All since the player connected while its
	// loading has not begun: no step and no count then.
	uint32_t heardMs;
	uint32_t aliveMs;
	uint32_t changedMs;
	// StartWaitVote
	uint32_t vote;
	// The step in words: the engine's own while the player's world is built, then the name of the
	// stage that moved last. Empty when there is none.
	const char* step;
};

enum StartWaitVote {
	START_WAIT_VOTE_NONE = 0,
	// Start now, without the players who have not loaded.
	START_WAIT_VOTE_START = 1,
	// Call the match off.
	START_WAIT_VOTE_CANCEL = 2,
};

struct GetStartWaitQuery {
	uint8_t _unused;
};

struct GetStartWaitResult {
	const Error* error;
	// Whether the server told of the wait yet: never without `StartWaitSeconds` in the start script.
	bool known;
	// Players of the match, and those who are ready.
	uint32_t players;
	uint32_t ready;
	uint32_t votesStart;
	uint32_t votesCancel;
	// Votes that decide.
	uint32_t needed;
	// Whether the match may start without the missing: two sides have a player who is ready, or
	// all players are on one side.
	bool canStart;
	// Milliseconds until it does by itself, while it may; -1 while it may not.
	int64_t leftMs;
};

struct VoteStartQuery {
	// StartWaitVote
	uint32_t vote;
};

struct VoteStartResult {
	const Error* error;
};

struct ShowWorldQuery {
	uint8_t _unused;
};

struct ShowWorldResult {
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
	// For a loading screen (1.34+): draws the boot screen (the `BootScreen` setting: the picture
	// chosen for this match, the game's shader and the time it has been up) over the current
	// viewport, to draw on. The boot screen's own window, where the platform has one, then gives
	// way at that frame without a fade, so the picture carries on. Not drawn without the setting.
	void (*DrawBootScreen)(const DrawBootScreenQuery* query, DrawBootScreenResult* result);
	// Where another player's loading stands (API 1.36+), for the wait before a match of several
	// players: who holds up the start and at which step. A player whose loading runs is still
	// loading, however slowly; one the server hears of whose loading does not run is stuck.
	void (*GetLoadPlayer)(const GetLoadPlayerQuery* query, GetLoadPlayerResult* result);
	// API 1.36+, with `StartWaitSeconds` in the start script: what the start still waits for, and
	// this player's vote to start without the missing or to call the match off (LOADING_PHASE_WAITING).
	void (*GetStartWait)(const GetStartWaitQuery* query, GetStartWaitResult* result);
	void (*VoteStart)(const VoteStartQuery* query, VoteStartResult* result);
	// While this client waits for others (LOADING_PHASE_WAITING, API 1.36+): the loading screen
	// goes and the world and the game's interface show, with input and chat, before the match
	// begins. No effect in the other phases.
	void (*ShowWorld)(const ShowWorldQuery* query, ShowWorldResult* result);
};

extern const LoadingApi LOADING_API;

#ifdef __cplusplus
}
#endif
