/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Video.h"
#include "System/Log/ILog.h"
#include "api/Gfx.h"
#include "Rml/Backends/RmlUi_Backend.h"
#include "System/FileSystem/FileHandler.h"
#include "System/Sound/ISound.h"
#include "System/Sound/ISoundChannels.h"
#include "System/Sound/IAudioChannel.h"
#include "System/Threading/SpringThreading.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <thread>
#include <unordered_map>
#include <vector>

#if !defined(HEADLESS) && !defined(NO_SOUND)
#include <al.h>
#include <alc.h>
extern spring::recursive_mutex soundMutex;
#endif

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 4096
#include "lib/lunasvg/plutovg/source/plutovg-stb-image.h"

namespace NativeVideo {
namespace {
using Bytes = std::span<const uint8_t>;
using Clock = std::chrono::steady_clock;
using Image = std::unique_ptr<stbi_uc, decltype(&stbi_image_free)>;

bool Is(Bytes bytes, const char* tag) {
	return bytes.size() >= 4 && std::memcmp(bytes.data(), tag, 4) == 0;
}

uint32_t Word(Bytes bytes, size_t at) {
	const auto* p = bytes.data() + at;
	return p[0] | p[1] << 8 | p[2] << 16 | uint32_t(p[3]) << 24;
}

template<typename Visitor>
bool Chunks(Bytes bytes, Visitor visit) {
	while (!bytes.empty()) {
		if (bytes.size() < 8)
			return false;
		const size_t n = Word(bytes, 4);
		const size_t length = 8 + n + (n & 1);
		if (length > bytes.size() || !visit(bytes.first(4), bytes.subspan(8, n)))
			return false;
		bytes = bytes.subspan(length);
	}
	return true;
}

struct Film {
	std::vector<uint8_t> file;
	std::vector<Bytes> frames;
	std::vector<uint8_t> audio;
	int width = 0, height = 0, streams = 0;
	double fps = 0;
	bool playing = false, started = false;
	double elapsed = 0;
	Clock::time_point start;
	size_t next = 0, presented = 0;
	double maxDrift = 0;
	bool heard = false;
	std::mutex mutex;
	std::condition_variable space;
	std::array<std::deque<Image>, 2> ready;
	bool cancelled = false, failed = false;
	std::array<std::thread, 2> workers;
#if !defined(HEADLESS) && !defined(NO_SOUND)
	ALuint source = 0, buffer = 0;
	ALCcontext* context = nullptr;
#endif

	bool Stream(Bytes list) {
		bool header = false, format = false;
		if (!Chunks(list, [&](Bytes tag, Bytes data) {
			if (Is(tag, "strh") && data.size() >= 28) {
				if (streams == 0 && Is(data, "vids") && Is(data.subspan(4), "MJPG") && Word(data, 20)) {
					fps = double(Word(data, 24)) / Word(data, 20);
					header = fps >= 1 && fps <= 120;
				} else {
					header = streams == 1 && Is(data, "auds");
				}
			}
			if (Is(tag, "strf") && data.size() >= 16) {
				if (streams == 0) {
					width = Word(data, 4);
					height = Word(data, 8);
					format = Is(data.subspan(16), "MJPG") && width > 0 && width <= 4096 && height > 0 && height <= 4096;
				} else {
					format = Word(data, 0) == 0x20001 && Word(data, 4) == 48000 && Word(data, 12) == 0x100004;
				}
			}
			return true;
		})) return false;
		++streams;
		return header && format;
	}

	bool Read(const char* path) {
		constexpr auto modes = SPRING_VFS_MOD SPRING_VFS_MENU;
		const int size = CFileHandler::FileSize(path, modes);
		if (size < 12 || size > (1<<30)) return false;
		CFileHandler f(path, modes);
		if (f.FileSize() != size || !f.IsBuffered()) return false;
		file.swap(f.GetBuffer());
		if (file.size() != size_t(size)) return false;
		const Bytes bytes(file);
		if (!Is(bytes, "RIFF") || !Is(bytes.subspan(8), "AVI ") || Word(bytes, 4) != bytes.size() - 8)
			return false;
		return Chunks(bytes.subspan(12), [&](Bytes tag, Bytes list) {
			if (!Is(tag, "LIST")) return true;
			if (Is(list, "hdrl"))
				return Chunks(list.subspan(4), [&](Bytes key, Bytes data) {
					return !Is(key, "LIST") || !Is(data, "strl") || Stream(data.subspan(4));
				});
			if (!Is(list, "movi")) return true;
			return Chunks(list.subspan(4), [&](Bytes key, Bytes data) {
				if (Is(key, "00dc") || Is(key, "00db")) {
					if (frames.size() >= 100000 || data.empty()) return false;
					frames.push_back(data);
				} else if (Is(key, "01wb") && streams == 2 && data.size()%4 == 0) {
					audio.insert(audio.end(), data.begin(), data.end());
				} else if (!Is(key, "JUNK")) return false;
				return true;
			});
		}) && streams > 0 && !frames.empty();
	}

	void Decode(size_t lane) {
		auto& queue = ready[lane];
		for (size_t i = lane; i < frames.size(); i += ready.size()) {
			std::unique_lock lock(mutex);
			space.wait(lock, [&] {return cancelled || queue.size() < 2;});
			if (cancelled) return;
			lock.unlock();
			const auto jpeg = frames[i];
			int w, h, channels;
			Image pixels(stbi_load_from_memory(jpeg.data(), jpeg.size(), &w, &h, &channels, 4), stbi_image_free);
			lock.lock();
			if (!pixels || w != width || h != height) {
				failed = true;
				return;
			}
			queue.push_back(std::move(pixels));
		}
	}

	void PrepareSound() {
#if !defined(HEADLESS) && !defined(NO_SOUND)
		std::lock_guard lock(soundMutex);
		if (audio.empty() || !ISound::IsInitialized() || !(context = alcGetCurrentContext())) return;
		alGenSources(1, &source);
		if (!source) return;
		alGenBuffers(1, &buffer);
		alBufferData(buffer, AL_FORMAT_STEREO16, audio.data(), audio.size(), 48000);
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
			if (playing) alSourcePlay(source);
			else alSourcePause(source);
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
		const size_t due = position * fps;
		if (due >= frames.size() && next == frames.size()) return false;
		Image pixels(nullptr, stbi_image_free);
		{
			std::lock_guard lock(mutex);
			if (failed) return false;
			// A late draw can catch up on the next refresh. Discard only a sustained backlog
			// (for example when returning from a minimised window).
			while (next <= due && next < frames.size()) {
				auto& queue = ready[next % ready.size()];
				if (queue.empty()) break;
				pixels = std::move(queue.front());
				queue.pop_front();
				++next;
				if (due < next + 4) break;
			}
		}
		if (pixels) {
			space.notify_all();
			const GfxUploadTextureQuery upload = {
				.name = name, .target = 0x0DE1, .level = 0, .xoff = 0, .yoff = 0, .zoff = 0,
				.width = width, .height = height, .depth = 1, .format = 0x1908, .pixelType = 0x1401,
				.data = pixels.get(), .dataSize = uint32_t(width * height * 4)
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
		if (heard && next)
			maxDrift = std::max(maxDrift, std::abs(position - (next - 1) / fps));
		Sound(begin);
		return true;
	}

	~Film() {
		if (started)
			LOG("[Video] presented=%zu total=%zu skipped=%zu audio=%d max-frame-age=%.3fs", presented, frames.size(), next - presented, int(heard), maxDrift);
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
		for (auto& worker: workers)
			if (worker.joinable()) worker.join();
	}
};

thread_local std::unordered_map<void*, std::unique_ptr<Film>> films;
}

void Release(void* owner) { films.erase(owner); }

void Open(const OpenVideoQuery* query, OpenVideoResult* result) {
	*result = {};
	auto* owner = RmlGui::GetCurrentContextOwner();
	if (!owner || !query->path || !*query->path) return;
	Release(owner);
	auto film = std::make_unique<Film>();
	if (!film->Read(query->path)) return;
	film->PrepareSound();
	std::vector<uint8_t>().swap(film->audio);
	for (size_t i = 0; i < film->workers.size(); ++i)
		film->workers[i] = std::thread(&Film::Decode, film.get(), i);
	result->dimensions = (film->width << 16) | film->height;
	films.emplace(owner, std::move(film));
}

void Control(const VideoControlQuery* query, VideoControlResult* result) {
	*result = {nullptr, -1.f};
	const auto it = films.find(RmlGui::GetCurrentContextOwner());
	if (it == films.end() || query->slot != 0) return;
	auto& film = *it->second;
	const double seconds = film.Position();
	if (query->action == 3 || (seconds * film.fps >= film.frames.size() && film.next == film.frames.size())) {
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
	const auto it = films.find(RmlGui::GetCurrentContextOwner());
	if (it == films.end()) return;
	result->active = query->texture && it->second->Present(query->texture, result->error);
	if (!result->active) films.erase(it);
}
}
