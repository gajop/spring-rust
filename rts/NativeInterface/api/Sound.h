#pragma once

#include <stdint.h>
#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Sound API
// @see rts/Lua/LuaUnsyncedCtrl.cpp
//
// Sound playback control (unsynced)
// ============================================================================

// Queries
struct PlaySoundFileQuery {
	const char* soundFile;
	float volume;
	Float3 pos;
	Float3 velocity;
	int32_t channel;
};

struct PlaySoundFileResult {
	const Error* error;
	bool success;
};

struct LoadSoundDefQuery {
	const char* soundName;
};

struct LoadSoundDefResult {
	const Error* error;
	bool success;
};

struct PlaySoundStreamQuery {
	const char* oggFile;
	float volume;
	bool enqueue;
};

struct PlaySoundStreamResult {
	const Error* error;
	bool success;
};

struct StopSoundStreamQuery { uint8_t _unused; };
struct StopSoundStreamResult { const Error* error; bool success; };

struct PauseSoundStreamQuery { uint8_t _unused; };
struct PauseSoundStreamResult { const Error* error; bool success; };

struct SetSoundStreamVolumeQuery { float volume; };
struct SetSoundStreamVolumeResult { const Error* error; bool success; };

struct GetSoundStreamTimeQuery { uint8_t _unused; };
struct GetSoundStreamTimeResult { const Error* error; float time; };

// The first value of Lua's Spring.GetSoundStreamTime: seconds played so far.
struct GetSoundStreamPlayTimeQuery { uint8_t _unused; };
struct GetSoundStreamPlayTimeResult { const Error* error; float playTime; };

struct GetSoundDevicesQuery { uint8_t _unused; };
struct GetSoundDevicesResult { const Error* error; const char** devices; uint32_t count; };

struct GetSoundEffectParamsQuery { uint8_t _unused; };
struct GetSoundEffectParamsResult { const Error* error; bool success; };

struct SetSoundEffectParamsQuery { SoundEffectParams params; };
struct SetSoundEffectParamsResult { const Error* error; bool success; };

struct PreloadSoundItemQuery { const char* soundName; };
struct PreloadSoundItemResult { const Error* error; bool success; };

// A sound that repeats until it is stopped: an engine, a beam, an alarm. `soundFile`, `volume`, `pos`,
// `velocity` and `channel` as for PlaySoundFile (a `pos` of zero plays at the listener). It reaches
// its volume in `fadeIn` seconds, and ends by itself after `keepAlive` seconds without a
// SetSoundLoop, so that one whose owner is paused, reloaded or failed does not go on; 0 keeps it
// until StopSoundLoop. `loop` is its number for the calls below, 0 if it did not start: no such
// sound, a volume of zero, out of hearing, or no free source.
struct PlaySoundLoopQuery {
	const char* soundFile;
	float volume;
	Float3 pos;
	Float3 velocity;
	int32_t channel;
	float fadeIn;
	float keepAlive;
};
struct PlaySoundLoopResult { const Error* error; int loop; };

// Moves a repeating sound, sets its volume and keeps it going; `pos` is ignored for one that plays at
// the listener. `playing` is false once it has ended: stopped, not kept going, or its source taken by
// another sound.
struct SetSoundLoopQuery {
	int loop;
	float volume;
	Float3 pos;
	Float3 velocity;
};
struct SetSoundLoopResult { const Error* error; bool playing; };

// Ends a repeating sound, silent after `fadeOut` seconds. `stopped` is false if it had ended already.
struct StopSoundLoopQuery { int loop; float fadeOut; };
struct StopSoundLoopResult { const Error* error; bool stopped; };

// API structure
struct SoundApi {
	void (*PlaySoundFile)(const PlaySoundFileQuery* query, PlaySoundFileResult* result);
	void (*LoadSoundDef)(const LoadSoundDefQuery* query, LoadSoundDefResult* result);
	void (*PlaySoundStream)(const PlaySoundStreamQuery* query, PlaySoundStreamResult* result);
	void (*StopSoundStream)(const StopSoundStreamQuery* query, StopSoundStreamResult* result);
	void (*PauseSoundStream)(const PauseSoundStreamQuery* query, PauseSoundStreamResult* result);
	void (*SetSoundStreamVolume)(const SetSoundStreamVolumeQuery* query, SetSoundStreamVolumeResult* result);
	void (*GetSoundStreamTime)(const GetSoundStreamTimeQuery* query, GetSoundStreamTimeResult* result);
	void (*GetSoundDevices)(const GetSoundDevicesQuery* query, GetSoundDevicesResult* result);
	void (*GetSoundEffectParams)(const GetSoundEffectParamsQuery* query, GetSoundEffectParamsResult* result);
	void (*SetSoundEffectParams)(const SetSoundEffectParamsQuery* query, SetSoundEffectParamsResult* result);
	void (*PreloadSoundItem)(const PreloadSoundItemQuery* query, PreloadSoundItemResult* result);
	void (*GetSoundStreamPlayTime)(const GetSoundStreamPlayTimeQuery* query, GetSoundStreamPlayTimeResult* result);
	void (*PlaySoundLoop)(const PlaySoundLoopQuery* query, PlaySoundLoopResult* result);
	void (*SetSoundLoop)(const SetSoundLoopQuery* query, SetSoundLoopResult* result);
	void (*StopSoundLoop)(const StopSoundLoopQuery* query, StopSoundLoopResult* result);
};

extern const SoundApi SOUND_API;

#ifdef __cplusplus
}
#endif
