/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef MUSIC_STREAM_H
#define MUSIC_STREAM_H

#include "System/Misc/SpringTime.h"
#include "System/Sound/OpenAL/OggDecoder.h"
#include "System/Sound/OpenAL/Mp3Decoder.h"
#include "System/FileSystem/FileHandler.h"

#include <al.h>
#include <ogg/ogg.h>
#include <vorbis/vorbisfile.h>

#include <array>
#include <string>
#include <variant>


class MusicStream
{
public:
	MusicStream();
	~MusicStream();

	MusicStream(const MusicStream& rhs) = delete;
	MusicStream& operator=(const MusicStream& rhs) = delete;

	MusicStream(MusicStream&& rhs) = delete;
	MusicStream& operator=(MusicStream&& rhs) = delete;

	/// @param vfsModes where the file may come from
	/// @param repeat begin again at the end, without a gap
	void Play(const std::string& path, const char* vfsModes, ALuint src, bool repeat);
	void Stop();
	void Update();

	float GetPlayTime() const;
	float GetTotalTime() const { return totalTime; }

	bool TogglePause();
	bool Repeats() const { return repeat; }
	bool IsPaused() const { return paused; }
	bool Valid() const { return source != 0; }
	/// the source has played all there was (Update lets go of it then), or never began
	bool IsFinished() const { return !Valid(); }

private:
	bool IsPlaying();
	bool StartPlaying();

	bool DecodeStream(ALuint buffer);
	void EmptyBuffers();
	void ReleaseBuffers();

	/**
	 * @brief Take buffers that have been played from the front of the queue, and queue each again
	 *   with the next part of the stream while there is more
	 * @return how many it queued again
	 */
	int RefillBuffers(int played);

	static constexpr unsigned int NUM_BUFFERS = 2;

	std::vector<uint8_t> pcmDecodeBuffer;

	std::array<ALuint, NUM_BUFFERS> buffers;
	ALuint source;
	ALenum format;

	bool stopped;
	bool paused;
	bool repeat = false;

	spring_time msecsPlayed;
	spring_time lastTick;
	float totalTime;

	std::variant <OggDecoder, Mp3Decoder> decoder;
	CFileHandler fileBuffer;
};

#endif // MUSIC_STREAM_H
