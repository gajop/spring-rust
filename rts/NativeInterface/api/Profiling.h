/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <stdint.h>
#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

struct GetTimerQuery { uint8_t _unused; };
struct GetTimerResult { const Error* error; uint64_t timer; };

struct GetTimerMicrosQuery { uint8_t _unused; };
struct GetTimerMicrosResult { const Error* error; uint64_t timer; };

struct DiffTimersOptions { bool returnMs; bool fromMicroSecs; };
struct DiffTimersQuery { uint64_t endTimer; uint64_t startTimer; DiffTimersOptions options; };
struct DiffTimersResult { const Error* error; float seconds; };

struct GetFrameTimerQuery { bool lastFrameTime; };
struct GetFrameTimerResult { const Error* error; uint64_t timer; };

struct GetDrawSecondsQuery { uint8_t _unused; };
struct GetDrawSecondsResult { const Error* error; float seconds; };

struct GetProfilerTimeRecordQuery { const char* name; bool includeFrameData; };
struct GetProfilerTimeRecordResult { const Error* error; float totalMs; float currentMs; float maxDt; float timePct; float peakPct; const float* frameData; uint32_t frameCount; };

// The intervals a profiler record has added up: one per scoped timer, or the spans and callins
// the frame stage clocks counted for their Stage:: and Callin:: records. 0 for an unknown name.
struct GetProfilerRecordCallsQuery { const char* name; };
struct GetProfilerRecordCallsResult { const Error* error; uint64_t calls; };

struct GetProfilerRecordNamesQuery { uint8_t _unused; };
struct GetProfilerRecordNamesResult { const Error* error; const char** names; uint32_t count; };

struct GetLuaMemUsageQuery { uint8_t _unused; };
struct GetLuaMemUsageResult { const Error* error; float handleAllocedKB; float handleAllocsK; float globalAllocedKB; float globalAllocsK; float unsyncedAllocedKB; float unsyncedAllocsK; float syncedAllocedKB; float syncedAllocsK; };

struct GetVidMemUsageQuery { uint8_t _unused; };
struct GetVidMemUsageResult { const Error* error; float usedMB; float availableMB; };

struct GetSyncedGCInfoQuery { bool collect; };
struct GetSyncedGCInfoResult { const Error* error; float gcKB; };

// Unsynced draw-thread capture. Takes effect at the next draw boundary. Unsupported
// renderers report enabled=false. Disabling lets outstanding samples finish.
struct SetRenderProfileEnabledQuery { bool enabled; };
struct SetRenderProfileEnabledResult { const Error* error; bool enabled; };

// Read the oldest retained completed record with sequence > afterSequence.
// Start at zero and advance to each returned sequence. An empty result means no
// record is ready; gaps mark lost samples. The buffer is borrowed until the next
// call. Version 1 uses little-endian integers, independently of native layout.
struct GetRenderProfileFrameQuery { uint32_t afterSequence; };
struct GetRenderProfileFrameResult { const Error* error; RECOIL_WASM_BYTES const uint8_t* data; uint32_t size; };

struct ProfilingApi {
	void (*GetTimer)(const GetTimerQuery* query, GetTimerResult* result);
	void (*GetTimerMicros)(const GetTimerMicrosQuery* query, GetTimerMicrosResult* result);
	void (*DiffTimers)(const DiffTimersQuery* query, DiffTimersResult* result);
	void (*GetFrameTimer)(const GetFrameTimerQuery* query, GetFrameTimerResult* result);
	void (*GetDrawSeconds)(const GetDrawSecondsQuery* query, GetDrawSecondsResult* result);
	void (*GetProfilerTimeRecord)(const GetProfilerTimeRecordQuery* query, GetProfilerTimeRecordResult* result);
	void (*GetProfilerRecordNames)(const GetProfilerRecordNamesQuery* query, GetProfilerRecordNamesResult* result);
	void (*GetLuaMemUsage)(const GetLuaMemUsageQuery* query, GetLuaMemUsageResult* result);
	void (*GetVidMemUsage)(const GetVidMemUsageQuery* query, GetVidMemUsageResult* result);
	void (*GetSyncedGCInfo)(const GetSyncedGCInfoQuery* query, GetSyncedGCInfoResult* result);
	void (*SetRenderProfileEnabled)(const SetRenderProfileEnabledQuery* query, SetRenderProfileEnabledResult* result);
	void (*GetRenderProfileFrame)(const GetRenderProfileFrameQuery* query, GetRenderProfileFrameResult* result);
	void (*GetProfilerRecordCalls)(const GetProfilerRecordCallsQuery* query, GetProfilerRecordCallsResult* result);
};

extern const ProfilingApi PROFILING_API;

#ifdef __cplusplus
}
#endif
