/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <stdint.h>
#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

struct GetArchitectureQuery { uint8_t _unused; };
struct GetArchitectureResult { const Error* error; const char* architecture; };

struct IsHeadlessQuery { uint8_t _unused; };
struct IsHeadlessResult { const Error* error; bool isHeadless; };

// NEW (Lua's os.date): the local wall-clock date and time, for names and
// stamps a player reads, such as an output file's. Not for synced code
// (UNSYNCED_ONLY in WasmAnnotations.def): it differs between machines. Month
// 1-12, day 1-31, hour 0-23; second 0-60 (a leap second).
struct GetLocalTimeQuery { uint8_t _unused; };
struct GetLocalTimeResult { const Error* error; int32_t year; int32_t month; int32_t day; int32_t hour; int32_t minute; int32_t second; };

// NEW (Lua has no counterpart): the processor's current speed, to tell a computer that is being held
// back (heat, power, a battery) from one that has too much to do. Not for synced code.
struct GetProcessorSpeedQuery { uint8_t _unused; };
struct GetProcessorSpeedResult {
	const Error* error;
	// Its speed as a share of its rated one: above 1 while it boosts. 0: not known on this system,
	// or not measured yet. Linux: the fastest core's now; Windows: the average over all cores' busy
	// time since the measurement before.
	float speed;
	// Seconds since it was measured. Asking has the next measurement made, at most one a second and
	// never on the caller's time, so ask again and again to follow it.
	float age;
};

struct PlatformApi {
	void (*GetArchitecture)(const GetArchitectureQuery* query, GetArchitectureResult* result);
	void (*IsHeadless)(const IsHeadlessQuery* query, IsHeadlessResult* result);
	// NEW (no Spring Lua call; Lua uses os.date) — see GetLocalTimeQuery above.
	void (*GetLocalTime)(const GetLocalTimeQuery* query, GetLocalTimeResult* result);
	void (*GetProcessorSpeed)(const GetProcessorSpeedQuery* query, GetProcessorSpeedResult* result);
};

extern const PlatformApi PLATFORM_API;

#ifdef __cplusplus
}
#endif
