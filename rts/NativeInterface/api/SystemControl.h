/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <stdint.h>
#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

struct CallAsTeamQuery {
	int32_t teamID;
	NativeCallback callback;
	void* userData;
};
struct CallAsTeamResult { const Error* error; bool success; };

struct GarbageCollectCtrlQuery {
	int32_t itersPerBatch;
	int32_t numStepsPerIter;
	int32_t minStepsPerIter;
	int32_t maxStepsPerIter;
	float minLoopRunTime;
	float maxLoopRunTime;
	float baseRunTimeMult;
	float baseMemLoadMult;
};
struct GarbageCollectCtrlResult { const Error* error; bool success; };

struct ClearWatchDogTimerQuery { const char* threadName; bool keepStopped; };
struct ClearWatchDogTimerResult { const Error* error; bool success; };

struct QuitQuery { uint8_t _unused; };
struct QuitResult { const Error* error; bool success; };

struct ReloadQuery { const char* startScript; };
struct ReloadResult { const Error* error; bool success; };

struct RestartQuery { const char* cmdArgs; const char* startScript; };
struct RestartResult { const Error* error; bool success; };

/// Launches another engine process. An error is returned in every case, also after the process was
/// launched (a failed launch is only in the log): NotAvailable when the call was refused, where
/// nothing was tried: a game is still loading behind the menu, or the call came from drawing or
/// input while a game that is not behind the menu simulates beside drawing (SimRenderOverlap),
/// whose server keeps running; "Operation failed" otherwise.
/// A game behind the menu goes on beside the new process; any other game hosted here loses its server.
struct StartQuery { const char* cmdArgs; const char* startScript; };
struct StartResult { const Error* error; bool success; };

struct YieldQuery { uint8_t _unused; };
struct YieldResult { const Error* error; bool keepYielding; };

struct RequestStartPositionQuery { Float3 pos; bool ready; };
struct RequestStartPositionResult { const Error* error; bool success; };

struct PingQuery { uint32_t tag; };
struct PingResult { const Error* error; bool success; };

struct GetGameStateQuery { float maxLatency; };
struct GetGameStateResult { const Error* error; bool doneLoading; bool isSavedGame; bool isClientPaused; bool isSimLagging; };

struct GetGameNameQuery { uint8_t _unused; };
struct GetGameNameResult { const Error* error; const char* name; };

struct GetMenuNameQuery { uint8_t _unused; };
struct GetMenuNameResult { const Error* error; const char* name; };

struct GetReplayLengthQuery { uint8_t _unused; };
struct GetReplayLengthResult { const Error* error; float seconds; bool success; };

struct GetReplayFilePathQuery { uint8_t _unused; };
struct GetReplayFilePathResult { const Error* error; const char* path; bool success; };

struct GetReplayRecordingFilePathQuery { uint8_t _unused; };
struct GetReplayRecordingFilePathResult { const Error* error; const char* path; bool success; };

struct IsReplayQuery { uint8_t _unused; };
struct IsReplayResult { const Error* error; bool isReplay; };

struct GetVideoCapturingModeQuery { uint8_t _unused; };
struct GetVideoCapturingModeResult { const Error* error; bool allowRecord; };

struct GetWindowDisplayModeQuery { uint8_t _unused; };
struct GetWindowDisplayModeResult { const Error* error; int32_t width; int32_t height; int32_t bpp; int32_t refresh; const char* formatName; bool success; };

struct GetGatherModeQuery { uint8_t _unused; };
struct GetGatherModeResult { const Error* error; int32_t mode; };

struct SetShareLevelQuery { const char* resource; float level; };
struct SetShareLevelResult { const Error* error; bool success; };

struct ShareResourcesQuery { int32_t teamID; const char* resource; float amount; };
struct ShareResourcesResult { const Error* error; bool success; };

// Called from inside a callin: the engine stops sending this module that callin, as a Lua handle
// drops one no widget or gadget handles (Script.UpdateCallIn). For handlers that find none of
// their parts implement an event. `dropped` is false outside a callin.
struct DropCurrentCallinQuery { uint8_t _unused; };
struct DropCurrentCallinResult { const Error* error; bool dropped; };

// Called from inside the AllowWeaponTargets callin, once, after reading its lists: the module's
// answer for each target listed, in order, as AllowWeaponTarget answers one (`allowed` nonzero:
// the weapon may pick it; `priorities`: its priority). `answered` is false outside that callin or
// when a list's length is not the callin's target count; the targets then keep what they had.
struct AnswerWeaponTargetsQuery {
	const uint8_t* allowed;
	uint32_t allowedCount;
	const float* priorities;
	uint32_t priorityCount;
};
struct AnswerWeaponTargetsResult { const Error* error; bool answered; };

// The start script this game was started from, as every player received it: what Reload or a
// lobby gave, with the options it set. `available` is false in the menu and before the game's
// setup has arrived.
struct GetStartScriptQuery { uint8_t _unused; };
struct GetStartScriptResult { const Error* error; const char* startScript; bool available; };

struct SystemControlApi {
	void (*CallAsTeam)(const CallAsTeamQuery* query, CallAsTeamResult* result);
	void (*GarbageCollectCtrl)(const GarbageCollectCtrlQuery* query, GarbageCollectCtrlResult* result);
	void (*ClearWatchDogTimer)(const ClearWatchDogTimerQuery* query, ClearWatchDogTimerResult* result);
	void (*Quit)(const QuitQuery* query, QuitResult* result);
	void (*Reload)(const ReloadQuery* query, ReloadResult* result);
	void (*Restart)(const RestartQuery* query, RestartResult* result);
	void (*Start)(const StartQuery* query, StartResult* result);
	void (*Yield)(const YieldQuery* query, YieldResult* result);
	void (*RequestStartPosition)(const RequestStartPositionQuery* query, RequestStartPositionResult* result);
	void (*Ping)(const PingQuery* query, PingResult* result);
	void (*GetGameState)(const GetGameStateQuery* query, GetGameStateResult* result);
	void (*GetGameName)(const GetGameNameQuery* query, GetGameNameResult* result);
	void (*GetMenuName)(const GetMenuNameQuery* query, GetMenuNameResult* result);
	void (*GetReplayLength)(const GetReplayLengthQuery* query, GetReplayLengthResult* result);
	void (*GetReplayFilePath)(const GetReplayFilePathQuery* query, GetReplayFilePathResult* result);
	void (*GetReplayRecordingFilePath)(const GetReplayRecordingFilePathQuery* query, GetReplayRecordingFilePathResult* result);
	void (*IsReplay)(const IsReplayQuery* query, IsReplayResult* result);
	void (*GetVideoCapturingMode)(const GetVideoCapturingModeQuery* query, GetVideoCapturingModeResult* result);
	void (*GetWindowDisplayMode)(const GetWindowDisplayModeQuery* query, GetWindowDisplayModeResult* result);
	void (*GetGatherMode)(const GetGatherModeQuery* query, GetGatherModeResult* result);
	void (*SetShareLevel)(const SetShareLevelQuery* query, SetShareLevelResult* result);
	void (*ShareResources)(const ShareResourcesQuery* query, ShareResourcesResult* result);
	void (*DropCurrentCallin)(const DropCurrentCallinQuery* query, DropCurrentCallinResult* result);
	void (*AnswerWeaponTargets)(const AnswerWeaponTargetsQuery* query, AnswerWeaponTargetsResult* result);
	void (*GetStartScript)(const GetStartScriptQuery* query, GetStartScriptResult* result);
};

extern const SystemControlApi SYSTEM_CONTROL_API;

#ifdef __cplusplus
}
#endif
