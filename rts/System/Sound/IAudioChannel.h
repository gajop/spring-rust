/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef I_AUDIO_CHANNEL_H
#define I_AUDIO_CHANNEL_H

#include "System/float3.h"

#include <cstdint>
#include <string>

struct GuiSoundSet;
class CSoundSource;
class CWorldObject;

/**
 * @brief Channel for playing sounds
 *
 * Has its own volume "slider", and can be enabled / disabled separately.
 * Abstract base class.
 */
class IAudioChannel {
protected:
	IAudioChannel();
public:
	virtual ~IAudioChannel() {}

	virtual void Enable(bool newState) = 0;
	bool IsEnabled() const { return enabled; }

	/**
	 * @param newVolume [0.0, 1.0]
	 */
	virtual void SetVolume(float newVolume) = 0;
	/**
	 * @return [0.0, 1.0]
	 */
	float GetVolume() const { return volume; }

	virtual void PlaySample(size_t id, float volume = 1.0f) = 0;
	virtual void PlaySample(size_t id, const float3& p, float volume = 1.0f) = 0;
	virtual void PlaySample(size_t id, const float3& p, const float3& velocity, float volume = 1.0f) = 0;

	virtual void PlaySample(size_t id, const CWorldObject* p, float volume = 1.0f) = 0;

	/**
	 * @brief Start a sound that repeats until it is stopped
	 *
	 * @param relative play at the listener, ignoring p
	 * @param fadeIn seconds until it reaches its volume
	 * @param keepAlive seconds it goes on without a call to ISound::SetLoop; 0 = until ISound::StopLoop
	 * @return the loop's number for ISound::SetLoop and StopLoop, 0 if it did not start
	 */
	virtual int PlayLoop(size_t id, const float3& p, const float3& velocity, float volume, bool relative, float fadeIn, float keepAlive) = 0;

	virtual void PlayRandomSample(const GuiSoundSet& soundSet, const CWorldObject* obj) = 0;
	virtual void PlayRandomSample(const GuiSoundSet& soundSet, const float3& pos, const float3& vel = ZeroVector) = 0;

	/**
	 * @brief Start playing an ogg-file
	 *
	 * NOT threadsafe, unlike the other functions!
	 * If another file is playing, it will stop it and play the new one instead.
	 */
	virtual void StreamPlay(const std::string& path, float volume = 1.0f, bool enqueue = false) = 0;

	/**
	 * @brief Stop playback
	 *
	 * Don't call this if you just want to play another file (for performance).
	 */
	virtual void StreamStop() = 0;
	/// forget the streams that wait for the one playing to end
	virtual void StreamClearQueue() = 0;

	/**
	 * @brief Start a file in place of the stream that plays, the two crossing over
	 *
	 * The sound thread moves the fades and repeats the file, however long a frame takes.
	 * The file that plays already goes on from where it is, unless it repeats and shall not or the
	 * other way round. It has to be in an archive. Without a second sound source for it, it takes
	 * the one of the stream that plays, which ends at once.
	 *
	 * @param fadeOut seconds until the stream that plays is silent
	 * @param fadeIn seconds until this one reaches its volume
	 * @param repeat begin again at its end, without a gap
	 * @param keep go on while the engine reloads (ISound::Shutdown(true))
	 * @return false if it does not play; the other then goes on
	 */
	virtual bool StreamFadeTo(const std::string& path, float volume, float fadeOut, float fadeIn, bool repeat, bool keep) = 0;
	/// a stream plays that goes on while the engine reloads
	virtual bool StreamKept() = 0;
	virtual void StreamPause() = 0;
	virtual float StreamGetTime() = 0;
	virtual float StreamGetPlayTime() = 0;

	void UpdateFrame() { emitsThisFrame = 0; }
	void SetMaxEmits(unsigned max) { emitsPerFrame = max; }
	void SetMaxConcurrent(unsigned max) { maxConcurrentSources = max; }

protected:
	/// the source it will play in, nullptr if it will not play
	virtual CSoundSource* FindSourceAndPlay(size_t id, const float3& p, const float3& velocity, float volume, bool relative) = 0;
	virtual void SoundSourceFinished(CSoundSource* sndSource) = 0;

	friend class CSoundSource;

public:
	float volume;
	bool enabled;

protected:
	unsigned emitsPerFrame;
	unsigned emitsThisFrame;
	unsigned maxConcurrentSources;
};

#endif // I_AUDIO_CHANNEL_H
