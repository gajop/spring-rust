/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "AudioChannel.h"

#include "ALShared.h"
#include "SoundItem.h"
#include "SoundSource.h"
#include "Game/GlobalUnsynced.h"
#include "Sim/Misc/GuiSoundSet.h"
#include "Sim/Objects/WorldObject.h"
#include "System/Sound/ISound.h"
#include "System/Sound/SoundLog.h"
#include "System/Threading/SpringThreading.h"

#include <algorithm>
#include <climits>
#include <iterator>
#include <vector>

extern spring::recursive_mutex soundMutex;



void AudioChannel::SetVolume(float newVolume)
{
	// the sound thread reads the volume and takes finished sources out of curSources
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	volume = std::max(newVolume, 0.0f);

	if (curSources.empty())
		return;

	for (CSoundSource* src: curSources) {
		src->UpdateVolume();
	}

	CheckError("AudioChannel::SetVolume");
}


void AudioChannel::Enable(bool newState)
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	if ((enabled = newState))
		return;

	StreamClearQueue();
	SetVolume(0.0f);
}


void AudioChannel::SoundSourceFinished(CSoundSource* sndSource)
{
	curSources.erase(sndSource);

	// StreamPlay takes the source out of curStreamSrc while it replaces the stream on it
	if (curStreamSrc != sndSource)
		return;

	if (streamQueue.empty()) {
		curStreamSrc = nullptr;
		return;
	}

	const StreamQueueItem next = std::move(streamQueue.front());
	streamQueue.pop_front();
	StreamPlay(next, false);
}


CSoundSource* AudioChannel::FindSourceAndPlay(size_t id, const float3& pos, const float3& velocity, float volume, bool relative)
{
	if (id == 0 || volume <= 0.0f)
		return nullptr;

	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	if (!enabled)
		return nullptr;

	// get the sound item, then find a source for it
	const SoundItem* sndItem = sound->GetSoundItem(id);

	if (sndItem == nullptr) {
		sound->numEmptyPlayRequests++;
		return nullptr;
	}

	// check distance to listener
	if (pos.distance(sound->GetListenerPos()) > sndItem->MaxDistance()) {
		if (!relative)
			return nullptr;

		LOG("[AudioChannel::%s] maximum distance ignored for relative playback of sound-item \"%s\"", __func__, (sndItem->Name()).c_str());
	}

	// don't spam to many sounds per frame
	if (emitsThisFrame >= emitsPerFrame)
		return nullptr;

	emitsThisFrame++;

	// check if the sound item is already played
	if (curSources.size() >= maxConcurrentSources) {
		CSoundSource* src = nullptr;

		int prio = INT_MAX;

		for (CSoundSource* tmp: curSources) {
			if (tmp->GetCurrentPriority() < prio) {
				src  = tmp;
				prio = src->GetCurrentPriority();
			}
		}

		if (src == nullptr || prio > sndItem->GetPriority()) {
			LOG_L(L_DEBUG, "[AudioChannel::%s] maximum concurrent playbacks reached for sound-item %s", __func__, (sndItem->Name()).c_str());
			return nullptr;
		}

		src->Stop();
	}

	// find a sound source to play the item in
	CSoundSource* sndSource = sound->GetNextBestSource();

	if (sndSource == nullptr || (sndSource->GetCurrentPriority() >= sndItem->GetPriority())) {
		LOG_L(L_DEBUG, "[AudioChannel::%s] no source found for sound-item %s", __func__, (sndItem->Name()).c_str());
		return nullptr;
	}
	if (sndSource->IsPlaying())
		sound->numAbortedPlays++;

	// play the sound item
	sndSource->PlayAsync(this, id, pos, velocity, volume, sndItem->GetPriority(), relative);
	curSources.insert(sndSource);
	return sndSource;
}


int AudioChannel::PlayLoop(size_t id, const float3& pos, const float3& velocity, float volume, bool relative, float fadeIn, float keepAlive)
{
	// the sound thread must not start the source before it knows that it repeats
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	CSoundSource* sndSource = FindSourceAndPlay(id, pos, velocity, volume, relative);

	return (sndSource != nullptr) ? sndSource->RepeatAsync(fadeIn, keepAlive) : 0;
}


void AudioChannel::PlaySample(size_t id, float volume)
{
	FindSourceAndPlay(id, -FwdVector, ZeroVector, volume, true);
}

void AudioChannel::PlaySample(size_t id, const float3& pos, float volume)
{
	FindSourceAndPlay(id, pos, ZeroVector, volume, false);
}

void AudioChannel::PlaySample(size_t id, const float3& pos, const float3& velocity, float volume)
{
	FindSourceAndPlay(id, pos, velocity, volume, false);
}

void AudioChannel::PlaySample(size_t id, const CWorldObject* obj, float volume)
{
	FindSourceAndPlay(id, obj->pos, obj->speed, volume, false);
}


void AudioChannel::PlayRandomSample(const GuiSoundSet& soundSet, const CWorldObject* obj) { PlayRandomSample(soundSet, obj->pos, obj->speed); }
void AudioChannel::PlayRandomSample(const GuiSoundSet& soundSet, const float3& pos, const float3& vel)
{
	int soundIdx = -1;

	switch (soundSet.NumSounds()) {
		case  0: {                                         return; } break;
		case  1: { soundIdx =                                   0; } break;
		default: {
			// Audio calls from the simulation and renderer must not consume the VFX stream.
			std::lock_guard<spring::recursive_mutex> lock(soundMutex);
			static CGlobalUnsyncedRNG soundRng;
			soundIdx = soundRng.NextInt(soundSet.NumSounds());
		} break;
	}

	FindSourceAndPlay(soundSet.getID(soundIdx), pos, vel, soundSet.getVolume(soundIdx), false);
}


void AudioChannel::StreamPlay(const std::string& filepath, float volume, bool enqueue)
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	if (!enabled)
		return;

	if (curStreamSrc != nullptr && enqueue) {
		if (streamQueue.size() > MAX_STREAM_QUEUESIZE) {
			streamQueue.resize(MAX_STREAM_QUEUESIZE);
			streamQueue.pop_back(); // make room for the new item
		}

		streamQueue.emplace_back(filepath, volume);
		return;
	}

	CSoundSource* streamSrc = (curStreamSrc != nullptr) ? curStreamSrc : sound->GetNextBestSource(); // may return 0 if no sources available

	if (streamSrc == nullptr)
		return;

	// PlayStream first stops what the source plays, which calls SoundSourceFinished: that must
	// neither start the queue's next stream nor let go of the source for the new one
	curStreamSrc = nullptr;
	streamSrc->PlayStream(this, filepath, volume);

	curStreamSrc = streamSrc;
	curSources.insert(streamSrc);
	StopFadingStreams(true);
}

void AudioChannel::StreamPause()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	// two that cross over stop and go on together
	for (CSoundSource* src: curSources) {
		if (src->HasStream())
			src->StreamPause();
	}
}

bool AudioChannel::StreamFadeTo(const std::string& filepath, float volume, float fadeOut, float fadeIn, bool repeat, bool keep)
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	if (!enabled)
		return false;

	if (curStreamSrc != nullptr && curStreamSrc->PlaysStream(filepath, repeat)) {
		curStreamSrc->SetStream(volume, keep);
		return true;
	}

	CSoundSource* oldSrc = curStreamSrc;
	CSoundSource* newSrc = sound->GetNextBestSource(); // may return 0 if no sources available

	// streams on every source there is: one of this channel's makes room, on its way out if any is
	if (newSrc != nullptr && newSrc->HasStream()) {
		const auto fading = std::find_if(curSources.begin(), curSources.end(), [&](const CSoundSource* src) {
			return src->HasStream() && src != oldSrc;
		});
		newSrc = (fading != curSources.end()) ? *fading : oldSrc;
	}

	if (newSrc == nullptr)
		return false;
	if (newSrc == oldSrc)
		oldSrc = nullptr;

	// the end of either must not start the queue's next stream meanwhile (SoundSourceFinished)
	curStreamSrc = nullptr;
	newSrc->PlayStream(this, filepath, volume, {.fadeIn = fadeIn, .repeat = repeat, .keep = keep, .archivesOnly = true});

	if (!newSrc->IsStreaming()) {
		newSrc->Stop();
		curStreamSrc = oldSrc;
		return false;
	}

	if (oldSrc != nullptr)
		oldSrc->FadeOutStream(fadeOut);

	curStreamSrc = newSrc;
	curSources.insert(newSrc);
	StopFadingStreams(true);
	return true;
}

bool AudioChannel::StreamKept()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	return (curStreamSrc != nullptr && curStreamSrc->KeepsStream());
}

void AudioChannel::ForgetSamples()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	streamQueue.clear();

	for (auto it = curSources.begin(); it != curSources.end(); ) {
		if ((*it)->HasStream())
			++it;
		else
			it = curSources.erase(it);
	}

	emitsThisFrame = 0;
	enabled = true;
}

void AudioChannel::StopFadingStreams(bool pausedOnly)
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	// ending one takes it out of curSources
	std::vector<CSoundSource*> fading;
	std::copy_if(curSources.begin(), curSources.end(), std::back_inserter(fading), [&](const CSoundSource* src) {
		return src->HasStream() && src != curStreamSrc && (!pausedOnly || src->PausesStream());
	});

	for (CSoundSource* src: fading) {
		src->StreamStop();
	}
}

void AudioChannel::StreamStop()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	StopFadingStreams(false);

	if (curStreamSrc != nullptr)
		curStreamSrc->StreamStop();
}

void AudioChannel::StreamClearQueue()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	streamQueue.clear();
}

float AudioChannel::StreamGetTime()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	if (curStreamSrc != nullptr)
		return curStreamSrc->GetStreamTime();

	return 0.0f;
}

float AudioChannel::StreamGetPlayTime()
{
	std::lock_guard<spring::recursive_mutex> lck(soundMutex);

	if (curStreamSrc != nullptr)
		return curStreamSrc->GetStreamPlayTime();

	return 0.0f;
}
