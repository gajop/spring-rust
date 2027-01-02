/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Video.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#include "api/Gfx.h"
#include "Rml/Backends/RmlUi_Backend.h"
#include "System/FileSystem/FileHandler.h"
#include "System/Sound/ISound.h"
#include "System/Sound/ISoundChannels.h"
#include "System/Sound/IAudioChannel.h"
#include "System/Threading/SpringThreading.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

#if !defined(HEADLESS) && !defined(NO_SOUND)
#include <al.h>
#include <alc.h>
extern spring::recursive_mutex soundMutex;
#endif

#include "lib/webm/movie.h"

namespace NativeVideo {
namespace {
using Clock = std::chrono::steady_clock;
struct FrameData {
	double pts;
	std::vector<uint8_t> pixels;
};

struct Film {
	std::vector<uint8_t> file;
	std::unique_ptr<Movie, decltype(&movie_close)> movie{nullptr, movie_close};
	std::unique_ptr<int16_t, decltype(&movie_free_audio)> audio{nullptr, movie_free_audio};
	int samples = 0;
	int width = 0, height = 0;
	double duration = 0, timestamp = 0;
	bool playing = false, started = false;
	double elapsed = 0;
	Clock::time_point start;
	size_t next = 0, presented = 0;
	double maxDrift = 0;
	bool heard = false;
	std::mutex mutex;
	std::condition_variable space;
	std::deque<FrameData> ready;
	bool cancelled = false, failed = false;
	std::thread worker;
	bool done = false;
#if !defined(HEADLESS) && !defined(NO_SOUND)
	ALuint source = 0, buffer = 0;
	ALCcontext* context = nullptr;
#endif

	bool Read(const char* path) {
		constexpr auto modes = SPRING_VFS_MOD SPRING_VFS_MENU;
		const int size = CFileHandler::FileSize(path, modes);
		if (size < 12 || size > (1<<29)) return false;
		CFileHandler f(path, modes);
		if (f.FileSize() != size || !f.IsBuffered()) return false;
		file.swap(f.GetBuffer());
		if (file.size() != size_t(size)) return false;
		movie.reset(movie_open(file.data(), file.size(), &width, &height, &duration));
		return bool(movie);
	}

	void Decode() try {
		int16_t* pcm = nullptr;
		samples = movie_audio(movie.get(), &pcm);
		audio.reset(pcm);
		for (;;) {
			{
				std::unique_lock lock(mutex);
				space.wait(lock, [&] { return cancelled || ready.size() < 5; });
				if (cancelled) return;
			}
			FrameData frame{0, std::vector<uint8_t>(width * height * 4)};
			const int status = samples < 0 ? -1 : movie_next(movie.get(), frame.pixels.data(), &frame.pts);
			std::lock_guard lock(mutex);
			if (status <= 0) {
				done = true;
				failed = status < 0;
				return;
			}
			ready.push_back(std::move(frame));
		}
	}
	catch (const std::bad_alloc&) {
		std::lock_guard lock(mutex);
		failed = true;
	}

	void PrepareSound() {
#if !defined(HEADLESS) && !defined(NO_SOUND)
		std::lock_guard lock(soundMutex);
		if (!audio || !ISound::IsInitialized() || !(context = alcGetCurrentContext())) return;
		alGenSources(1, &source);
		if (!source) return;
		alGenBuffers(1, &buffer);
		alBufferData(buffer, AL_FORMAT_STEREO16, audio.get(), samples * sizeof(int16_t), 48000);
		alSourcei(source, AL_BUFFER, buffer);
		alSourcei(source, AL_SOURCE_RELATIVE, AL_TRUE);
#endif
	}

	double Time() const {
		return elapsed + ((started && playing) ? std::chrono::duration<double>(Clock::now() - start).count() : 0.);
	}

	void Sound(bool transition) {
#if !defined(HEADLESS) && !defined(NO_SOUND)
		if (!source || !started) return;
		std::lock_guard lock(soundMutex);
		if (context != alcGetCurrentContext()) return;
		alSourcef(source, AL_GAIN, Channels::UserInterface->GetVolume());
		if (transition) {
			// Playing an exhausted source would rewind the clock during a silent tail.
			ALint state = 0;
			alGetSourcei(source, AL_SOURCE_STATE, &state);
			if (playing && (state == AL_INITIAL || state == AL_PAUSED))
				alSourcePlay(source);
			if (!playing && state == AL_PLAYING)
				alSourcePause(source);
		}
#endif
	}

	// Audio devices and the renderer run at slightly different rates. Between mixer blocks
	// OpenAL may report the same position twice. Keep wall time for silent films and tails.
	double Position() {
#if !defined(HEADLESS) && !defined(NO_SOUND)
		if (source && started && playing) {
			std::lock_guard lock(soundMutex);
			if (context == alcGetCurrentContext()) {
				ALint state = 0;
				alGetSourcei(source, AL_SOURCE_STATE, &state);
				if (state == AL_PLAYING) {
					ALfloat at = 0;
					alGetSourcef(source, AL_SEC_OFFSET, &at);
					heard = true;
					elapsed = at;
					start = Clock::now();
					return elapsed;
				}
			}
		}
#endif
		return Time();
	}

	bool Present(const char* name, const Error*& error) {
		const double position = Position();
		std::vector<uint8_t> pixels;
		{
			std::lock_guard lock(mutex);
			if (failed || (done && ready.empty() && (!next || position >= duration))) return false;
			// Recover from a late refresh without dropping frames for a single missed draw.
			while (!ready.empty() && (!next || ready.front().pts <= position)) {
				timestamp = ready.front().pts;
				pixels = std::move(ready.front().pixels);
				ready.pop_front();
				++next;
				if (position - timestamp < 0.15) break;
			}
		}
		if (!pixels.empty()) {
			space.notify_one();
			if (!presented) {
				PrepareSound();
				audio.reset();
			}
			const GfxUploadTextureQuery upload = {
				.name = name, .target = 0x0DE1, .level = 0, .xoff = 0, .yoff = 0, .zoff = 0,
				.width = width, .height = height, .depth = 1, .format = 0x1908, .pixelType = 0x1401,
				.data = pixels.data(), .dataSize = uint32_t(width * height * 4)
			};
			GfxEmptyResult result{};
			GFX_API.UploadTexture(&upload, &result);
			if ((error = result.error)) return false;
			++presented;
		}
		const bool begin = next && !started && playing;
		if (begin) {
			started = true;
			start = Clock::now();
		}
		if (next)
			maxDrift = std::max(maxDrift, std::abs(position - timestamp));
		Sound(begin);
		return true;
	}

	~Film() {
		if (started)
			LOG("[Video] presented=%zu total=%zu skipped=%zu audio=%d max-frame-age=%.3fs", presented, next, next - presented, int(heard), maxDrift);
		{
			std::lock_guard lock(mutex);
			cancelled = true;
		}
		space.notify_all();
#if !defined(HEADLESS) && !defined(NO_SOUND)
		if (source) {
			std::lock_guard lock(soundMutex);
			if (context == alcGetCurrentContext()) {
				alSourceStop(source);
				alDeleteSources(1, &source);
				alDeleteBuffers(1, &buffer);
			}
		}
#endif
		if (worker.joinable()) worker.join();
	}
};

thread_local std::unordered_map<void*, std::unique_ptr<Film>> films;
}

void Release(void* owner) { films.erase(owner); }

void Open(const OpenVideoQuery* query, OpenVideoResult* result) {
	*result = {};
	if (SimRenderBridge::IsSimThread()) return;
	auto* owner = RmlGui::GetCurrentContextOwner();
	if (!owner || !query->path || !*query->path) return;
	Release(owner);
	auto film = std::make_unique<Film>();
	if (!film->Read(query->path)) return;
	film->worker = std::thread(&Film::Decode, film.get());
	result->dimensions = (film->width << 16) | film->height;
	films.emplace(owner, std::move(film));
}

void Control(const VideoControlQuery* query, VideoControlResult* result) {
	*result = {nullptr, -1.f};
	if (SimRenderBridge::IsSimThread()) return;
	const auto it = films.find(RmlGui::GetCurrentContextOwner());
	if (it == films.end() || query->slot != 0) return;
	auto& film = *it->second;
	const double seconds = film.Position();
	if (query->action == 3 || seconds >= film.duration) {
		films.erase(it);
		return;
	}
	if ((query->action == 1 || query->action == 2) && film.playing != (query->action == 1)) {
		film.elapsed = seconds;
		film.start = Clock::now();
		film.playing = query->action == 1;
		film.Sound(true);
	}
	result->seconds = seconds;
}

void Frame(const VideoFrameQuery* query, VideoFrameResult* result) {
	*result = {};
	if (SimRenderBridge::IsSimThread()) return;
	const auto it = films.find(RmlGui::GetCurrentContextOwner());
	if (it == films.end()) return;
	result->active = query->texture && it->second->Present(query->texture, result->error);
	if (!result->active) films.erase(it);
}
}
