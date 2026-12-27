/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SoundSource.h"

#include <algorithm>
#include <climits>
#include <cmath>
#include <alc.h>

#include "ALShared.h"
#include "EFX.h"
#include "System/Sound/IAudioChannel.h"
#include "MusicStream.h"
#include "System/FileSystem/VFSModes.h"
#include "System/Sound/SoundLog.h"
#include "SoundBuffer.h"
#include "SoundItem.h"

#include "Sound.h" //remove when unified ElmoInMeters

#include "Sim/Misc/GlobalConstants.h"
#include "System/float3.h"
#include "System/StringUtil.h"
#include "System/SpringMath.h"


static constexpr float ROLLOFF_FACTOR = 5.0f;
static constexpr float REFERENCE_DIST = 200.0f;


// used to adjust the pitch to the GameSpeed (optional)
float CSoundSource::globalPitch = 1.0f;

// reduce the rolloff when the camera is height above the ground (so we still hear something in tab mode or far zoom)
float CSoundSource::heightRolloffModifier = 1.0f;

void CSoundSource::swap(CSoundSource& r)
{
	std::swap(id, r.id);
	std::swap(curChannel, r.curChannel);
	std::swap(curStream, r.curStream);
	std::swap(streamFade, r.streamFade);
	std::swap(curVolume, r.curVolume);
	std::swap(loopStop, r.loopStop);
	std::swap(in3D, r.in3D);
	std::swap(efxEnabled, r.efxEnabled);
	std::swap(efxUpdates, r.efxUpdates);
	std::swap(curHeightRolloffModifier, r.curHeightRolloffModifier);

	std::swap(curPlayingItem, r.curPlayingItem);
	std::swap(asyncPlayItem, r.asyncPlayItem);
	std::swap(curLoop, r.curLoop);
}

CSoundSource::CSoundSource()
{
	alGenSources(1, &id);

	if (!CheckError("CSoundSource::CSoundSource")) {
		id = 0;
	} else {
		alSourcef(id, AL_REFERENCE_DISTANCE, REFERENCE_DIST * ELMOS_TO_METERS);
		CheckError("CSoundSource::CSoundSource");
	}
}


CSoundSource::CSoundSource(CSoundSource&& src)
{
	// can't use naive/default move because `id` member has to be unique
	this->swap(src);
}

CSoundSource& CSoundSource::operator = (CSoundSource&& src) {
	this->swap(src);
	return *this;
}

CSoundSource::~CSoundSource()
{
	Delete();
}

void CSoundSource::Update()
{
	if (asyncPlayItem.id != 0) {
		// Sound::Update() holds mutex, soundItems can not be accessed concurrently
		Play(asyncPlayItem.channel, sound->GetSoundItem(asyncPlayItem.id), asyncPlayItem.position, asyncPlayItem.velocity, asyncPlayItem.volume, asyncPlayItem.relative);
		asyncPlayItem = AsyncSoundItemData();
	}

	if (curPlayingItem.id != 0) {
		if (in3D && (efxEnabled != efx.Enabled())) {
			alSourcef(id, AL_AIR_ABSORPTION_FACTOR, (efx.Enabled()) ? efx.GetAirAbsorptionFactor() : 0);
			alSource3i(id, AL_AUXILIARY_SEND_FILTER, (efx.Enabled()) ? efx.sfxSlot : AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
			alSourcei(id, AL_DIRECT_FILTER, (efx.Enabled()) ? efx.sfxFilter : AL_FILTER_NULL);
			efxEnabled = efx.Enabled();
			efxUpdates = efx.updates;
		}

		if (heightRolloffModifier != curHeightRolloffModifier) {
			curHeightRolloffModifier = heightRolloffModifier;
			alSourcef(id, AL_ROLLOFF_FACTOR, ROLLOFF_FACTOR * curPlayingItem.rolloff * heightRolloffModifier);
		}

		if (!IsPlaying(true) || ((curLoop.number == 0) && (curPlayingItem.loopTime > 0) && (spring_gettime() > loopStop)))
			Stop();
		else if (curLoop.number != 0)
			UpdateLoop();
	}

	if (curStream) {
		if (curStream->IsFinished()) {
			Stop();
		} else {
			curStream->Update();
			UpdateStreamFade();
			CheckError("CSoundSource::Update");
		}
	}

	if (efxEnabled && (efxUpdates != efx.updates)) {
		// airAbsorption & LowPass aren't auto updated by OpenAL on change, so we need to do it per source
		alSourcef(id, AL_AIR_ABSORPTION_FACTOR, efx.GetAirAbsorptionFactor());
		alSourcei(id, AL_DIRECT_FILTER, efx.sfxFilter);
		efxUpdates = efx.updates;
	}
}

void CSoundSource::Reset()
{
	if (efxEnabled) {
		alSource3i(id, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
		alSourcei(id, AL_DIRECT_FILTER, AL_FILTER_NULL);
		efxEnabled = false;
	}

	Stop();
	alSourcei(id, AL_BUFFER, AL_NONE);
	asyncPlayItem = {};
}

void CSoundSource::Delete()
{
	Reset();
	alDeleteSources(1, &id);
	CheckError("CSoundSource::Delete");
}


int CSoundSource::GetCurrentPriority() const
{
	if (asyncPlayItem.id != 0)
		return asyncPlayItem.priority;

	if (curStream)
		return INT_MAX;

	if (curPlayingItem.id == 0)
		return INT_MIN;

	return (curPlayingItem.priority);
}

bool CSoundSource::IsPlaying(const bool checkOpenAl) const
{
	if (curStream)
		return true;

	if (asyncPlayItem.id != 0)
		return true;

	if (curPlayingItem.id == 0)
		return false;

	// calling OpenAL has a high chance of generating a L2 cache miss, avoid if possible
	if (!checkOpenAl)
		return true;

	CheckError("CSoundSource::IsPlaying");
	ALint state;
	alGetSourcei(id, AL_SOURCE_STATE, &state);
	CheckError("CSoundSource::IsPlaying");
	return (state == AL_PLAYING);
}


void CSoundSource::Stop()
{
	alSourceStop(id);

	{
		SoundItem* item = nullptr;

		// callers marked * are mutex-guarded
		//   ::Delete via ~CSoundSource via CSound::Kill
		//   ::Play via ::Update (*)
		//   ::PlayStream via AudioChannel::StreamPlay (*)
		//   ::StreamStop via AudioChannel::StreamStop (*)
		//   AudioChannel::FindSourceAndPlay (*)
		if (sound != nullptr)
			item = sound->GetSoundItem(curPlayingItem.id);
		if (item != nullptr)
			item->StopPlay();

		curPlayingItem = {};
		curLoop = {};
	}

	curStream.reset();
	streamFade = {};

	if (curChannel != nullptr) {
		IAudioChannel* oldChannel = curChannel;
		curChannel = nullptr;
		oldChannel->SoundSourceFinished(this);
	}
	CheckError("CSoundSource::Stop");
}

void CSoundSource::DropAsync()
{
	if (asyncPlayItem.id == 0)
		return;

	IAudioChannel* channel = asyncPlayItem.channel;
	asyncPlayItem = {};

	// it may still play another sound of that channel
	if (channel != curChannel)
		channel->SoundSourceFinished(this);
}

void CSoundSource::Play(IAudioChannel* channel, SoundItem* item, float3 pos, float3 velocity, float volume, bool relative)
{
	assert(!curStream);
	assert(channel);

	if (!item->PlayNow())
		return;

	const SoundBuffer& itemBuffer = SoundBuffer::GetById(item->GetSoundBufferID());

	Stop();

	curVolume = volume;
	curPlayingItem = {item->soundItemID,  item->loopTime, item->priority,  item->GetGain(), item->rolloff, item->dopplerScale};
	curChannel = channel;
	// PlayAsync and RepeatAsync filled it in, and only Update plays a sound
	curLoop = asyncPlayItem.loop;

	alSourcei(id, AL_BUFFER, itemBuffer.GetId());
	alSourcef(id, AL_GAIN, volume * curPlayingItem.rndGain * channel->volume * curLoop.level);
	alSourcef(id, AL_PITCH, item->GetPitch() * globalPitch);

	velocity *= item->dopplerScale * ELMOS_TO_METERS;
	alSource3f(id, AL_VELOCITY, velocity.x, velocity.y, velocity.z);
	alSourcei(id, AL_LOOPING, (item->loopTime > 0 || curLoop.number != 0) ? AL_TRUE : AL_FALSE);

	loopStop = spring_gettime() + spring_msecs(item->loopTime);

	if (relative || !item->in3D) {
		in3D = false;
		if (efxEnabled) {
			alSource3i(id, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
			alSourcei(id, AL_DIRECT_FILTER, AL_FILTER_NULL);
			efxEnabled = false;
		}
		alSourcei(id, AL_SOURCE_RELATIVE, AL_TRUE);
		alSourcef(id, AL_ROLLOFF_FACTOR, 0.f);
		alSource3f(id, AL_POSITION, 0.0f, 0.0f, -1.0f * ELMOS_TO_METERS);
#if defined(__APPLE__) || defined(__OpenBSD__)
		alSourcef(id, AL_REFERENCE_DISTANCE, REFERENCE_DIST * ELMOS_TO_METERS);
#endif
	} else {
		if (itemBuffer.GetChannels() > 1)
			LOG_L(L_WARNING, "Can not play non-mono \"%s\" in 3d.", itemBuffer.GetFilename().c_str());

		in3D = true;
		if (efx.Enabled()) {
			efxEnabled = true;
			alSourcef(id, AL_AIR_ABSORPTION_FACTOR, efx.GetAirAbsorptionFactor());
			alSource3i(id, AL_AUXILIARY_SEND_FILTER, efx.sfxSlot, 0, AL_FILTER_NULL);
			alSourcei(id, AL_DIRECT_FILTER, efx.sfxFilter);
			efxUpdates = efx.updates;
		}

		alSourcei(id, AL_SOURCE_RELATIVE, AL_FALSE);
		pos *= ELMOS_TO_METERS;
		alSource3f(id, AL_POSITION, pos.x, pos.y, pos.z);
		curHeightRolloffModifier = heightRolloffModifier;
		alSourcef(id, AL_ROLLOFF_FACTOR, ROLLOFF_FACTOR * item->rolloff * heightRolloffModifier);


#if defined(__APPLE__) || defined(__OpenBSD__)
		alSourcef(id, AL_MAX_DISTANCE, 1000000.0f);
		// Max distance is too small by default on my Mac...
		ALfloat gain = channel->volume * item->GetGain() * volume;
		if (gain > 1.0f) {
			// OpenAL on Mac cannot handle AL_GAIN > 1 well, so we will adjust settings to get the same output with AL_GAIN = 1.
			const ALint model = alGetInteger(AL_DISTANCE_MODEL);
			const ALfloat rolloff = ROLLOFF_FACTOR * item->rolloff * heightRolloffModifier;
			const ALfloat refDist = REFERENCE_DIST * ELMOS_TO_METERS;

			if ((model == AL_INVERSE_DISTANCE_CLAMPED) || (model == AL_INVERSE_DISTANCE)) {
				alSourcef(id, AL_REFERENCE_DISTANCE, ((gain - 1.0f) * refDist / rolloff) + refDist);
				alSourcef(id, AL_ROLLOFF_FACTOR, (gain + rolloff - 1.0f) / gain);
				alSourcef(id, AL_GAIN, 1.0f);
			}
		} else {
			alSourcef(id, AL_REFERENCE_DISTANCE, REFERENCE_DIST * ELMOS_TO_METERS);
		}
#endif

	}
	alSourcePlay(id);

	if (itemBuffer.GetId() == 0)
		LOG_L(L_WARNING, "CSoundSource::Play: Empty buffer for item %s (file %s)", item->name.c_str(), itemBuffer.GetFilename().c_str());

	CheckError("CSoundSource::Play");
}


void CSoundSource::PlayAsync(IAudioChannel* channel, size_t id, float3 pos, float3 velocity, float volume, float priority, bool relative)
{
	// the channel of a sound this one comes before counts it no more
	if (asyncPlayItem.channel != channel)
		DropAsync();

	asyncPlayItem.channel  = channel;
	asyncPlayItem.id       = id;

	asyncPlayItem.position = pos;
	asyncPlayItem.velocity = velocity;

	asyncPlayItem.volume   = volume;
	asyncPlayItem.priority = priority;

	asyncPlayItem.relative = relative;
	asyncPlayItem.loop     = {};
}


int CSoundSource::RepeatAsync(float fadeIn, float keepAlive)
{
	// callers hold soundMutex
	static int lastNumber = 0;

	lastNumber = lastNumber % INT_MAX + 1;

	Loop& l = asyncPlayItem.loop;
	l = {};
	l.number     = lastNumber;
	l.fade       = std::max(fadeIn, 0.0f);
	l.level      = (l.fade > 0.0f) ? 0.0f : 1.0f;
	l.keepAlive  = std::max(keepAlive, 0.0f);
	l.lastSet    = spring_gettime();
	l.lastUpdate = l.lastSet;

	return l.number;
}

bool CSoundSource::SetLoop(int loop, const float3& pos, const float3& velocity, float volume)
{
	if (asyncPlayItem.id != 0 && asyncPlayItem.loop.number == loop) {
		if (asyncPlayItem.loop.ending)
			return false;

		asyncPlayItem.position = pos;
		asyncPlayItem.velocity = velocity;
		asyncPlayItem.volume = volume;
		asyncPlayItem.loop.lastSet = spring_gettime();
		return true;
	}

	if (curLoop.number != loop || curLoop.ending)
		return false;

	curVolume = volume;
	curLoop.position = pos;
	curLoop.velocity = velocity;
	curLoop.moved = true;
	curLoop.lastSet = spring_gettime();
	return true;
}

bool CSoundSource::StopLoop(int loop, float fadeOut)
{
	if (asyncPlayItem.id != 0 && asyncPlayItem.loop.number == loop) {
		// not heard yet: starts silent and ends at the update after
		asyncPlayItem.loop.level = 0.0f;
		asyncPlayItem.loop.ending = true;
		return true;
	}

	if (curLoop.number != loop)
		return false;

	EndLoop(curLoop, fadeOut);
	return true;
}

void CSoundSource::EndLoop(Loop& l, float fadeOut)
{
	l.ending = true;
	l.fade = std::max(fadeOut, 0.0f);
}

void CSoundSource::UpdateLoop()
{
	// a loop nobody asks for any more: its owner is paused, unloaded or has failed
	static constexpr float ABANDONED_FADE = 0.15f;

	const spring_time now = spring_gettime();
	const float seconds = (now - curLoop.lastUpdate).toSecsf();
	curLoop.lastUpdate = now;

	if (!curLoop.ending && curLoop.keepAlive > 0.0f && (now - curLoop.lastSet).toSecsf() > curLoop.keepAlive)
		EndLoop(curLoop, ABANDONED_FADE);

	const float step = (curLoop.fade > 0.0f) ? (seconds / curLoop.fade) : 1.0f;
	curLoop.level = std::clamp(curLoop.level + (curLoop.ending ? -step : step), 0.0f, 1.0f);

	if (curLoop.ending && curLoop.level <= 0.0f) {
		Stop();
		return;
	}

	if (curLoop.moved && in3D) {
		const float3 pos = curLoop.position * ELMOS_TO_METERS;
		const float3 vel = curLoop.velocity * (curPlayingItem.dopplerScale * ELMOS_TO_METERS);
		alSource3f(id, AL_POSITION, pos.x, pos.y, pos.z);
		alSource3f(id, AL_VELOCITY, vel.x, vel.y, vel.z);
	}
	curLoop.moved = false;

	UpdateVolume();
	CheckError("CSoundSource::UpdateLoop");
}


float CSoundSource::StreamFade::Gain() const
{
	return std::sin(level * math::HALFPI);
}

void CSoundSource::UpdateStreamFade()
{
	const spring_time now = spring_gettime();
	const float seconds = (now - streamFade.lastUpdate).toSecsf();
	streamFade.lastUpdate = now;

	if (curStream->IsPaused() || (!streamFade.ending && streamFade.level >= 1.0f))
		return;

	const float step = (streamFade.fade > 0.0f) ? (seconds / streamFade.fade) : 1.0f;
	streamFade.level = std::clamp(streamFade.level + (streamFade.ending ? -step : step), 0.0f, 1.0f);

	if (streamFade.ending && streamFade.level <= 0.0f)
		Stop();
	else
		UpdateVolume();
}

void CSoundSource::FadeOutStream(float seconds)
{
	if (!curStream)
		return;

	// nobody hears a paused one, and it would never end
	if (seconds <= 0.0f || curStream->IsPaused()) {
		Stop();
		return;
	}

	streamFade.fade = seconds;
	streamFade.ending = true;
	// begins now, as the stream that takes over does: opening that one took a while
	streamFade.lastUpdate = spring_gettime();
}

bool CSoundSource::IsStreaming() const
{
	return curStream && !curStream->IsFinished();
}

bool CSoundSource::PlaysStream(const std::string& file, bool repeat) const
{
	return IsStreaming() && !curStream->IsPaused() && !streamFade.ending && streamFade.fromArchive && streamFade.file == file && curStream->Repeats() == repeat;
}

bool CSoundSource::PausesStream() const
{
	return curStream && curStream->IsPaused();
}

void CSoundSource::SetStream(float volume, bool keep)
{
	curVolume = volume;
	streamFade.keep = keep;
	UpdateVolume();
}

void CSoundSource::PlayStream(IAudioChannel* channel, const std::string& file, float volume, const StreamStart& start)
{
	// stop any current playback
	Stop();
	DropAsync();

	if (!curStream)
		curStream = std::make_unique <MusicStream> ();

	// OpenAL params
	curChannel = channel;
	curVolume = volume;
	in3D = false;

	streamFade.file = file;
	streamFade.level = (start.fadeIn > 0.0f) ? 0.0f : 1.0f;
	streamFade.fade = start.fadeIn;
	streamFade.keep = start.keep;
	streamFade.fromArchive = start.archivesOnly;

	if (efxEnabled) {
		alSource3i(id, AL_AUXILIARY_SEND_FILTER, AL_EFFECTSLOT_NULL, 0, AL_FILTER_NULL);
		alSourcei(id, AL_DIRECT_FILTER, AL_FILTER_NULL);
		efxEnabled = false;
	}

	alSource3f(id, AL_POSITION,       0.0f, 0.0f, 0.0f);
	alSourcef(id, AL_GAIN,            volume * channel->volume * streamFade.Gain());
	alSourcef(id, AL_PITCH,           globalPitch);
	alSource3f(id, AL_VELOCITY,       0.0f,  0.0f,  0.0f);
	alSource3f(id, AL_DIRECTION,      0.0f,  0.0f,  0.0f);
	alSourcef(id, AL_ROLLOFF_FACTOR,  0.0f);
	alSourcei(id, AL_SOURCE_RELATIVE, AL_TRUE);
	// a looping source, as a sound that repeats leaves it, never lets go of its queued buffers
	alSourcei(id, AL_LOOPING,         AL_FALSE);

	// COggStreams only appends buffers, giving errors when a buffer of another format is still assigned
	alSourcei(id, AL_BUFFER, AL_NONE);
	curStream->Play(file, start.archivesOnly ? SPRING_VFS_ZIP : SPRING_VFS_RAW_FIRST, id, start.repeat);
	curStream->Update();
	// opening the file took a while
	streamFade.lastUpdate = spring_gettime();
	CheckError("CSoundSource::Update");
}

void CSoundSource::StreamStop()
{
	if (!curStream)
		return;

	Stop();
}

void CSoundSource::StreamPause()
{
	if (!curStream)
		return;

	if (curStream->TogglePause()) {
		alSourcePause(id);
		return;
	}

	// one that had played all it had goes on, or ends, with the stream's next update
	ALint state = AL_STOPPED;
	alGetSourcei(id, AL_SOURCE_STATE, &state);

	if (state == AL_PAUSED)
		alSourcePlay(id);
}

float CSoundSource::GetStreamTime()
{
	return curStream
		? curStream->GetTotalTime()
		: 0.0f
	;
}

float CSoundSource::GetStreamPlayTime()
{
	return curStream
		? curStream->GetPlayTime()
		: 0.0f
	;
}

void CSoundSource::UpdateVolume()
{
	if (curChannel == nullptr)
		return;

	if (curStream) {
		alSourcef(id, AL_GAIN, curVolume * curChannel->volume * streamFade.Gain());
		return;
	}
	if (curPlayingItem.id != 0) {
		alSourcef(id, AL_GAIN, curVolume * curPlayingItem.rndGain * curChannel->volume * curLoop.level);
		return;
	}
}

