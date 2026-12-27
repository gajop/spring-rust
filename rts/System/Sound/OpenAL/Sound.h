/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _SOUND_H_
#define _SOUND_H_

#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <al.h>
#include <alc.h>
#include <SDL.h>

#include "System/Sound/ISound.h"
#include "System/float3.h"
#include "System/UnorderedMap.hpp"
#include "System/UnorderedSet.hpp"
#include "System/Threading/SpringThreading.h"

#include "SoundItem.h"

class CSoundSource;
class SoundBuffer;
class SoundItem;

/// Default sound system implementation (OpenAL)
class CSound : public ISound
{
public:
	CSound();
	~CSound();

	void Init() override;
	void Kill() override;
	bool KeepStream() override;

	bool HasSoundItem(const std::string& name) const override;
	bool PreloadSoundItem(const std::string& name) override;
	size_t GetDefSoundId(const std::string& name) override;
	size_t GetSoundId(const std::string& name) override;

	SoundItem* GetSoundItem(size_t id) override;
	CSoundSource* GetNextBestSource(bool lock = true) override;

	bool SetLoop(int loop, const float3& pos, const float3& velocity, float volume) override;
	bool StopLoop(int loop, float fadeOut) override;

	void NewFrame() override;
	void UpdateListener(const float3& position, const float3& direction, const float3& up) override;

	/// @see ConfigHandler::ConfigNotifyCallback
	void ConfigNotify(const std::string& key, const std::string& value) override;
	void PitchAdjust(const float newPitch) override;

	bool Mute() override;
	bool IsMuted() const override { return mute; }

	void DeviceChanged(uint32_t sdlDeviceIndex, bool added) override;

	void Iconified(bool state) override;

	void PrintDebugInfo() override;

	bool SoundThreadQuit() const override { return soundThreadQuit; }
	bool CanLoadSoundDefs() const override { return canLoadDefs; }

	bool LoadSoundDefsImpl(LuaParser* defsParser) override;
	float3 GetListenerPos() const override;

	ALCdevice* GetCurrentDevice() { return curDevice; }
	int GetFrameSize() const { return frameSize; }

	std::vector<std::string> GetSoundDevices() override;
private:
	typedef spring::unordered_map<std::string, std::string> SoundItemNameMap;
	typedef spring::unordered_map<std::string, SoundItemNameMap> SoundItemDefsMap;

private:
	void Cleanup();
	void FadeOut();
	void FadeOutSamples();
	/// moves whatever `setLevel` sets from its full level to silence, as long as SDL's blocks need
	template<typename F> void Fade(F&& setLevel);
	void ForgetSounds();
	void OpenOpenALDevice(const std::string& deviceName);
	bool OpenSdlDevice(const std::string& deviceName, SDL_AudioSpec& obtainedSpec);
	void ReopenSdlDevice();
	void OpenLoopbackDevice(const std::string& deviceName);

	void InitThread(int cfgMaxSounds);
	void UpdateThread(int cfgMaxSounds);

	void Update();
	void UpdateListenerReal();

	int GetMaxMonoSources(ALCdevice* device, int cfgMaxSounds);
	void GenSources(int alMaxSounds);

	size_t MakeItemFromDef(const SoundItemNameMap& itemDef);
	size_t LoadSoundBuffer(const std::string& filename);

private:
	ALCdevice* curDevice = nullptr;
	ALCcontext* curContext = nullptr;
	int sdlDeviceID = -1;
	bool hasAlcSoftLoopBack = false;
	// OpenAL renders into the loopback device and SDL plays it
	bool sdlOutput = false;
	// how long SDL plays between two requests for more
	int sdlBlockMs = 0;

	std::string selectedDeviceName = "";

	spring::thread soundThread;
	spring::unordered_map<std::string, size_t> soundMap; // <name, id>
	spring::unordered_set<std::string> preloadSet;
	spring::unordered_set<std::string> failureSet;

	std::vector<SoundItem> soundItems;
	std::vector<CSoundSource> soundSources; // fixed-size

	std::vector<std::uint8_t> loadBuffer;

	SoundItemNameMap defaultItemNameMap;
	SoundItemDefsMap soundItemDefsMap; // parsed from sounds.lua

	float masterVolume = 0.0f;

	struct ListenerPose {
		float3 position;
		float3 direction;
		float3 up;
	};

	mutable std::mutex listenerMutex;
	ListenerPose listenerPose;
	float3 prevVelocity;

	int pitchAdjustMode = 0;
	int frameSize = -1;

	bool mute = false;

	/// we do not play if minimized / iconified
	bool appIsIconified = false;

	std::atomic<bool> updateListener = {false};
	std::atomic<bool> soundThreadQuit = {false};
	std::atomic<bool> canLoadDefs = {false};
};

#endif // _SOUND_H_
