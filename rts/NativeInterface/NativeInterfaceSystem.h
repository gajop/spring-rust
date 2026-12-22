/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct WasmModuleDescriptor;
enum class WasmCoreCallin : std::uint16_t;
class NativeInterfaceEventClient;
class WasmInterfaceSystem;

/**
 * NativeInterfaceSystem - Manager for native module integration
 *
 * This class:
 * - Manages DLL loading/unloading
 * - Creates and owns the NativeInterfaceEventClient
 * - Provides interface for Lua message handling
 * - Uses pimpl pattern for fast compilation
 */
class NativeInterfaceSystem {
public:
	NativeInterfaceSystem();
	~NativeInterfaceSystem();
	// Release module resources and library handles while the game's UI, sound
	// and simulation still exist.
	void ShutdownModules();
	bool SupportsOverlap() const;
	void PrepareDeferredNativeCallins();
	// One callin's entry again, after a module dropped it (DropCurrentCallin).
	void RefreshDeferredNativeSubscriber(WasmCoreCallin callin);
	bool HasDeferredNativeSubscriber(WasmCoreCallin callin) const;
	void ReplayDeferredNativeCallin(WasmCoreCallin callin, const void* query);

	bool LoadNativeModules(const struct NativeModuleSelection& selection);
	bool AllowsWasmManifests(const struct NativeModuleSelection& selection) const;
	bool FinalizeModuleAdmission(const struct NativeModuleSelection& selection);
	// Queued until Update. Synced guests require a new match.
	bool ReloadLocalNativeModules();
	bool ReloadWasmModules(std::string_view selection);
	void ReportNativeFault(const NativeInterfaceEventClient& client);
	bool HasPendingNativeFault() const { return nativeFaultPending.load(std::memory_order_acquire); }
	bool StopAfterNativeFault();
	// SPRING_EXIT_ON_SYNCED_FAULT: end the run when a synced Wasm module faulted.
	bool StopAfterSyncedWasmFault();
	// Called by CGame after eventHandler.Update(), when native callbacks have
	// returned and it is safe to unload a module.
	void Update();
	// Loading: each unsynced module's LoadFrame; whether all of them are ready to play.
	bool LoadFrame(std::uint32_t frame);
	// Advance native and Core-Wasm CUS schedulers once per deterministic
	// simulation frame.
	void Tick(std::uint32_t frame);
	// Give a native module first refusal on keyboard input before RmlUi performs
	// focus traversal. Returning true consumes the event.
	bool KeyPress(int keyCode, int scanCode, bool isRepeat);
	bool KeyRelease(int keyCode, int scanCode);
	// Clear the pending duplicate-dispatch guard when Rml/Lua consumes the
	// event before it reaches the CEventHandler native client.
	void CancelKeyPressPreDispatch();
	void CancelKeyReleasePreDispatch();

	// Special events (called from Lua)
	void HandleLuaMsg(int playerID, int script, int mode, const std::vector<std::uint8_t>& data);
	void HandleLuaCall(const char* msg, size_t msgLength, bool synced);
	/// A chat command or action nothing in the engine handled; true if a module took it.
	bool GotChatMsg(const std::string& msg, int playerID);
	// One-way synced-to-unsynced Wasm message delivery. Unsynced receiver
	// failures are reported to the caller for logging but never feed back into
	// the simulation result.
	bool DispatchWasmSyncedMessage(std::string_view message, std::string& error);
	// SendLuaRulesMsg from a synced Wasm module. It runs on every client, so
	// the message is delivered locally instead of over the network, from no
	// player (-1) so all clients see the same arguments.
	void DeliverSyncedLuaRulesMsg(std::string_view message);

	// Wasm module lifecycle is explicit so game/map discovery can feed the same
	// instance registry without exposing runtime internals to CGame.
	bool LoadWasmModule(WasmModuleDescriptor descriptor, std::string& error);
	// Load an optional content-relative manifest through the selected VFS
	// namespace. Missing manifests are intentional; malformed manifests or
	// modules fail closed.
	bool LoadWasmManifest(std::string_view manifestPath, std::string_view vfsModes,
		std::string& error);
	bool UnloadWasmModule(const std::string& moduleName);
	void UnloadAllWasmModules();
	WasmInterfaceSystem* GetWasmInterfaceSystem();
	std::uint32_t WasmWorldFBO() const;

	// Attach the active native module's CUS instance to an engine unit.  The
	// module must register its instance before calling this entry point; the
	// host creates the adapter and invokes its Create callin synchronously.
	bool AttachCusScript(int unitID, std::uint32_t instanceID, std::uint64_t capabilities);

public:
	static NativeInterfaceSystem* s_instance;

private:
	// Pimpl implementation
	class Impl;
	std::unique_ptr<Impl> pImpl;
	std::atomic<bool> nativeFaultPending{false};
};
