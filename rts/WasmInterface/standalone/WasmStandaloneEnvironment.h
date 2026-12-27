/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

enum class WasmEnvironment : std::uint8_t;
enum class WasmCoreCallin : std::uint16_t;
struct NativeInterface;
class WasmInterfaceSystem;
class NativeInterfaceEventClient;
class SharedLib;

class WasmStandaloneEnvironment {
public:
	~WasmStandaloneEnvironment();

	WasmStandaloneEnvironment(const WasmStandaloneEnvironment&) = delete;
	WasmStandaloneEnvironment& operator=(const WasmStandaloneEnvironment&) = delete;

	static std::unique_ptr<WasmStandaloneEnvironment> Create();

	bool LoadManifest(const std::string& manifestPath);
	bool TryLoadNativeDLL(const std::string& pathStem, bool intro = false);
	void RestoreWasmAfterNativeFault(const std::string& manifestPath);
	/// Takes a native module that stopped out of the events and input; its library stays loaded.
	/// Main thread, outside its callins.
	void RetireStoppedNativeModule();
	void DrawNativeLoadScreen();
	void NativeLoadProgress(const std::string& message, bool replaceLastLine);

	void EnsureEventClient();
	void RemoveEventClient();
	void ActivateMenu(const std::string& message);
	void ActivateGame();

	void Update();
	/// Input for the menu's module alone, while a game runs behind the menu; true if taken.
	bool KeyPress(int keyCode, int scanCode, bool isRepeat);
	bool KeyRelease(int keyCode, int scanCode);
	bool TextInput(const std::string& utf8Text);
	bool TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length);
	bool MousePress(int x, int y, int button);
	void MouseRelease(int x, int y, int button);
	bool MouseMove(int x, int y, int dx, int dy, int button);
	bool MouseWheel(bool up, float value);
	/// The menu module's DrawScreen alone, while a game's hidden interface skips the shared one.
	void DrawScreen();
	/// The menu module's Update and DrawScreenPost callins alone, while a game loads behind the menu.
	void UpdateCallin();
	void DrawScreenPost();
	bool HasModules(WasmEnvironment environment) const;
	bool HasNativeModule() const { return m_nativeModuleLoaded; }
	/// Why the native module or manifest did not load, one line per attempt.
	const std::string& LastError() const { return m_lastError; }
	/// Why the last module that was running stopped (a fault), in one line; empty while one runs
	/// or none has stopped. Main thread only.
	std::string StoppedReason();
	WasmInterfaceSystem* GetWasmSystem() const;
	NativeInterface* GetNativeInterface() const;

private:
	WasmStandaloneEnvironment();
	void CollectFaults();

	std::unique_ptr<NativeInterface> m_nativeInterface;
	std::unique_ptr<WasmInterfaceSystem> m_wasmSystem;
	std::unique_ptr<NativeInterfaceEventClient> m_eventClient;
	std::shared_ptr<SharedLib> m_sharedLib;
	bool m_nativeModuleLoaded = false;
	std::string m_lastError;
	std::string m_stoppedReason;
};
