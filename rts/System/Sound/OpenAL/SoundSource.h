/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SOUNDSOURCE_H
#define SOUNDSOURCE_H

#include <cstdint>
#include <string>
#include <memory>

#include <al.h>

#include "System/Misc/NonCopyable.h"
#include "System/Misc/SpringTime.h"
#include "System/float3.h"

class IAudioChannel;
class SoundItem;
class MusicStream;

/// how IAudioChannel::StreamFadeTo starts a stream; by default as StreamPlay does
struct StreamStart {
	float fadeIn = 0.0f;
	bool repeat = false;
	bool keep = false;
	/// not from anywhere on the disk
	bool archivesOnly = false;
};

/**
 * @brief One soundsource which can play some sounds
 *
 * Construct some of them, and they can play SoundItems positioned anywhere in 3D-space for you.
 */
class CSoundSource
{
public:
	/// is ready after this
	CSoundSource();
	CSoundSource(CSoundSource&& src);
	CSoundSource(const CSoundSource& src) = delete;
	~CSoundSource();

	CSoundSource& operator = (CSoundSource&& src);
	CSoundSource& operator = (const CSoundSource& src) = delete;

	void Update();
	void Delete();
	/// stops, forgets what it was to play and lets go of its sound's buffer and effects
	void Reset();

	void UpdateVolume();
	bool IsValid() const { return (id != 0); };

	int GetCurrentPriority() const;
	bool IsPlaying(const bool checkOpenAl = false) const;
	void Stop();

	/// will stop a currently playing sound, if any
	void Play(IAudioChannel* channel, SoundItem* item, float3 pos, float3 velocity, float volume, bool relative = false);
	void PlayAsync(IAudioChannel* channel, size_t id, float3 pos, float3 velocity, float volume, float priority, bool relative = false);

	/// makes the sound just given to PlayAsync repeat (IAudioChannel::PlayLoop), returns its number
	int RepeatAsync(float fadeIn, float keepAlive);
	/// false if loop is not (or no longer) playing here
	bool SetLoop(int loop, const float3& pos, const float3& velocity, float volume);
	bool StopLoop(int loop, float fadeOut);

	void PlayStream(IAudioChannel* channel, const std::string& file, float volume, const StreamStart& start = {});
	/// silent and over after this many seconds
	void FadeOutStream(float seconds);
	/// `file`, out of an archive, plays here as a stream, repeating or not, and is not on its way out
	bool PlaysStream(const std::string& file, bool repeat) const;
	/// false once the file has ended, or if it did not start
	bool IsStreaming() const;
	bool HasStream() const { return (curStream != nullptr); }
	bool KeepsStream() const { return HasStream() && streamFade.keep; }
	bool PausesStream() const;
	void SetStream(float volume, bool keep);
	void StreamStop();
	void StreamPause();
	float GetStreamTime();
	float GetStreamPlayTime();

	static void SetPitch(const float& newPitch) { globalPitch = newPitch; }
	static void SetHeightRolloffModifer(const float& mod) { heightRolloffModifier = mod; }

private:
	void swap(CSoundSource& other);

	/// a sound that repeats until it is stopped; number 0 is a sound played once
	struct Loop {
		int number = 0;

		float level = 1.0f; ///< of the fade, multiplies the volume
		float fade = 0.0f; ///< seconds from silent to full, or back once ending
		float keepAlive = 0.0f;

		spring_time lastSet;
		spring_time lastUpdate;

		bool ending = false;
		bool moved = false;

		float3 position;
		float3 velocity;
	};

	struct StreamFade {
		std::string file;

		float level = 1.0f; ///< 0 silent, 1 its volume
		float fade = 0.0f; ///< seconds from one to the other
		spring_time lastUpdate;

		bool ending = false;
		bool keep = false;
		bool fromArchive = false;

		/// two streams that cross over stay as loud together as each alone
		float Gain() const;
	};

	void UpdateStreamFade();
	/// forgets the sound it was to play next
	void DropAsync();
	void UpdateLoop();
	void EndLoop(Loop& l, float fadeOut);

	struct AsyncSoundItemData {
		IAudioChannel* channel = nullptr;

		size_t id = 0;

		float3 position;
		float3 velocity;

		float volume = 1.0f;
		float priority = 0.0f;

		bool relative = false;

		Loop loop;
	};

	// light-weight SoundItem with only the data needed for playback
	struct SoundItemData {
		size_t id = 0;

		unsigned int loopTime = 0;
		int priority = 0;

		float rndGain = 0.0f;
		float rolloff = 0.0f;
		float dopplerScale = 1.0f;
	};

private:
	// used to adjust the pitch to the GameSpeed (optional)
	static float globalPitch;

	// reduce the rolloff when the camera is height above the ground (so we still hear something in tab mode or far zoom)
	static float heightRolloffModifier;

private:
	ALuint id = 0;

	SoundItemData curPlayingItem;
	AsyncSoundItemData asyncPlayItem;
	Loop curLoop;

	IAudioChannel* curChannel = nullptr;
	std::unique_ptr <MusicStream> curStream;
	StreamFade streamFade;

	float curVolume = 1.0f;
	spring_time loopStop {1e9};
	bool in3D = false;
	bool efxEnabled = false;
	int efxUpdates = 0;

	ALfloat curHeightRolloffModifier = 1.0f;
};

#endif
