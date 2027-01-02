/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Sound.h"
#include "NativeInterface/Video.h"

#include <algorithm>
#include <vector>

#include "Lua/LuaParser.h"
#include "System/Sound/ISound.h"
#include "System/Sound/ISoundChannels.h"
#include "System/Sound/IAudioChannel.h"
#if !defined(HEADLESS) && !defined(NO_SOUND)
#include "System/Sound/OpenAL/EFX.h"
#include "System/Threading/SpringThreading.h"
#endif
#include "System/FileSystem/VFSModes.h"
#include "System/float3.h"

#if !defined(HEADLESS) && !defined(NO_SOUND)
// The sound system's lock (OpenAL/Sound.cpp): its thread reads the effect as the listener moves.
extern spring::recursive_mutex soundMutex;
#endif

namespace {

// Scratch buffer
static thread_local char scratchBuffer[1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Sound system not ready" };
static const Error INVALID_SOUND_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid sound file or ID" };
static const Error SOUND_EFFECTS_UNSUPPORTED_ERROR = { .code = native_error::NotAvailable, .message = "Sound effects are not supported" };

static bool IsReady() { return (sound != nullptr) && ISound::IsInitialized(); }

static IAudioChannel* GetChannel(int32_t channel) {
	switch (channel) {
		case 1: return Channels::Battle;
		case 2: return Channels::UnitReply;
		case 3: return Channels::UserInterface;
		default: return Channels::General;
	}
}

static float3 ToFloat3(const Float3& v) { return float3(v.x, v.y, v.z); }

static void NativePlaySoundFile(const PlaySoundFileQuery* query, PlaySoundFileResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	if (query->soundFile == nullptr || query->soundFile[0] == '\0') {
		result->error = nullptr;
		result->success = false;
		return;
	}

	const unsigned int soundID = sound->GetSoundId(query->soundFile);
	if (soundID == 0) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	IAudioChannel* channel = GetChannel(query->channel);

	const bool hasPos = (query->pos.x != 0.0f) || (query->pos.y != 0.0f) || (query->pos.z != 0.0f);
	const bool hasVelocity = (query->velocity.x != 0.0f) || (query->velocity.y != 0.0f) || (query->velocity.z != 0.0f);
	if (hasPos && hasVelocity) {
		channel->PlaySample(soundID, float3(query->pos.x, query->pos.y, query->pos.z), float3(query->velocity.x, query->velocity.y, query->velocity.z), query->volume);
	} else if (hasPos) {
		channel->PlaySample(soundID, float3(query->pos.x, query->pos.y, query->pos.z), query->volume);
	} else {
		channel->PlaySample(soundID, query->volume);
	}

	result->error = nullptr;
	result->success = true;
}

static void NativeLoadSoundDef(const LoadSoundDefQuery* query, LoadSoundDefResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	if (query->soundName == nullptr || query->soundName[0] == '\0') {
		result->error = nullptr;
		result->success = false;
		return;
	}

	LuaParser soundDefsParser(query->soundName, SPRING_VFS_ZIP_FIRST, SPRING_VFS_ZIP_FIRST);

	result->error = nullptr;
	result->success = sound->LoadSoundDefs(&soundDefsParser);
}

static void NativePlaySoundStream(const PlaySoundStreamQuery* query, PlaySoundStreamResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	if (query->oggFile == nullptr || query->oggFile[0] == '\0') {
		result->error = &INVALID_SOUND_ERROR;
		return;
	}

	Channels::BGMusic->StreamPlay(query->oggFile, query->volume, query->enqueue);

	result->error = nullptr;
	result->success = true;
}

static void NativeStopSoundStream(const StopSoundStreamQuery* query, StopSoundStreamResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	Channels::BGMusic->StreamStop();
	result->error = nullptr;
	result->success = true;
}

static void NativePauseSoundStream(const PauseSoundStreamQuery* query, PauseSoundStreamResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	Channels::BGMusic->StreamPause();
	result->error = nullptr;
	result->success = true;
}

static void NativeSetSoundStreamVolume(const SetSoundStreamVolumeQuery* query, SetSoundStreamVolumeResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	Channels::BGMusic->SetVolume(query->volume);
	result->error = nullptr;
	result->success = true;
}

static void NativeGetSoundStreamTime(const GetSoundStreamTimeQuery* query, GetSoundStreamTimeResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	result->error = nullptr;
	result->time = Channels::BGMusic->StreamGetTime();
}

static void NativeGetSoundStreamPlayTime(const GetSoundStreamPlayTimeQuery* /*query*/, GetSoundStreamPlayTimeResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	result->error = nullptr;
	result->playTime = Channels::BGMusic->StreamGetPlayTime();
}

static void NativeGetSoundDevices(const GetSoundDevicesQuery* /*query*/, GetSoundDevicesResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	static thread_local std::vector<std::string> deviceStrings;
	static thread_local std::vector<const char*> devicePtrs;

	deviceStrings = sound->GetSoundDevices();
	devicePtrs.clear();
	devicePtrs.reserve(deviceStrings.size());

	for (const auto& name : deviceStrings) {
		devicePtrs.push_back(name.c_str());
	}

	result->error = nullptr;
	result->devices = devicePtrs.data();
	result->count = static_cast<uint32_t>(devicePtrs.size());
}

static void NativeGetSoundEffectParams(const GetSoundEffectParamsQuery* /*query*/, GetSoundEffectParamsResult* result) {
	bufferPos = 0;
#if defined(HEADLESS) || defined(NO_SOUND)
	// LuaUnsyncedRead::GetSoundEffectParams returns no values when EFX is
	// unavailable; lack of support is a normal result, not a failed native
	// invocation.
	result->error = nullptr;
	result->success = false;
#else
	std::lock_guard<spring::recursive_mutex> lock(soundMutex);
	result->success = efx.Supported();
	result->error = nullptr;
#endif
}

static void NativeSetSoundEffectParams(const SetSoundEffectParamsQuery* query, SetSoundEffectParamsResult* result) {
	bufferPos = 0;
#if defined(HEADLESS) || defined(NO_SOUND)
	(void)query;
	// LuaUnsyncedCtrl::SetSoundEffectParams is a no-op when EFX is
	// unavailable, including in headless builds.
	result->error = nullptr;
	result->success = false;
#else
	result->success = false;

	std::lock_guard<spring::recursive_mutex> lock(soundMutex);
	if (!efx.Supported()) {
		result->error = nullptr;
		return;
	}

	if (query->params.preset != nullptr && query->params.preset[0] != '\0') {
		efx.SetPreset(query->params.preset, false);
		result->success = true;
	}

	result->error = nullptr;
#endif
}

static void NativePreloadSoundItem(const PreloadSoundItemQuery* query, PreloadSoundItemResult* result) {
	bufferPos = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	if (query->soundName == nullptr || query->soundName[0] == '\0') {
		result->error = nullptr;
		result->success = false;
		return;
	}

	result->error = nullptr;
	result->success = sound->PreloadSoundItem(query->soundName);
}

static void NativePlaySoundLoop(const PlaySoundLoopQuery* query, PlaySoundLoopResult* result) {
	result->error = nullptr;
	result->loop = 0;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	if (query->soundFile == nullptr || query->soundFile[0] == '\0')
		return;

	const size_t soundID = sound->GetSoundId(query->soundFile);
	if (soundID == 0)
		return;

	const float3 pos = ToFloat3(query->pos);
	const bool relative = (pos.x == 0.0f && pos.y == 0.0f && pos.z == 0.0f);

	result->loop = GetChannel(query->channel)->PlayLoop(soundID, relative ? -FwdVector : pos, ToFloat3(query->velocity), query->volume, relative, query->fadeIn, query->keepAlive);
}

static void NativeSetSoundLoop(const SetSoundLoopQuery* query, SetSoundLoopResult* result) {
	result->error = nullptr;
	result->playing = false;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	result->playing = sound->SetLoop(query->loop, ToFloat3(query->pos), ToFloat3(query->velocity), std::max(query->volume, 0.0f));
}

static void NativeStopSoundLoop(const StopSoundLoopQuery* query, StopSoundLoopResult* result) {
	result->error = nullptr;
	result->stopped = false;
	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }

	result->stopped = sound->StopLoop(query->loop, query->fadeOut);
}

static void NativeFadeToSoundStream(const FadeToSoundStreamQuery* query, FadeToSoundStreamResult* result) {
	result->error = nullptr;
	result->success = false;

	if (!IsReady()) { result->error = &NOT_READY_ERROR; return; }
	if (query->oggFile == nullptr || query->oggFile[0] == '\0') { result->error = &INVALID_SOUND_ERROR; return; }

	result->success = Channels::BGMusic->StreamFadeTo(query->oggFile, std::max(query->volume, 0.0f), std::max(query->fadeOut, 0.0f), std::max(query->fadeIn, 0.0f), query->repeat, query->keep);
}

} // namespace

const SoundApi SOUND_API = {
	.PlaySoundFile = NativePlaySoundFile,
	.LoadSoundDef = NativeLoadSoundDef,
	.PlaySoundStream = NativePlaySoundStream,
	.StopSoundStream = NativeStopSoundStream,
	.PauseSoundStream = NativePauseSoundStream,
	.SetSoundStreamVolume = NativeSetSoundStreamVolume,
	.GetSoundStreamTime = NativeGetSoundStreamTime,
	.GetSoundDevices = NativeGetSoundDevices,
	.GetSoundEffectParams = NativeGetSoundEffectParams,
	.SetSoundEffectParams = NativeSetSoundEffectParams,
	.PreloadSoundItem = NativePreloadSoundItem,
	.GetSoundStreamPlayTime = NativeGetSoundStreamPlayTime,
	.PlaySoundLoop = NativePlaySoundLoop,
	.SetSoundLoop = NativeSetSoundLoop,
	.StopSoundLoop = NativeStopSoundLoop,
	.FadeToSoundStream = NativeFadeToSoundStream,
	.OpenVideo = NativeVideo::Open,
	.VideoControl = NativeVideo::Control,
	.VideoFrame = NativeVideo::Frame,
};
