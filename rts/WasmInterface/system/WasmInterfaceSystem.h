/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "WasmEnvironment.h"
#include "WasmInterface/core/host/WasmCoreCallinPolicy.h"
#include "WasmModuleManifest.h"
#include "WasmRuntime.h"

struct NativeInterface;
class NativeInterfaceSystem;
class WasmCoreHost;
enum class WasmCoreCallin : std::uint16_t;
namespace recoil::wasm::core { struct WasmCoreDispatchPlan; }

namespace SimRenderBridge {
	struct DeferredWasmEvent;
}

class WasmInterfaceSystem {
public:
	explicit WasmInterfaceSystem(NativeInterface* nativeInterface,
		WasmRuntimeConfig runtimeConfig = {}, NativeInterfaceSystem* nativeSystem = nullptr);
	~WasmInterfaceSystem();

	WasmInterfaceSystem(const WasmInterfaceSystem&) = delete;
	WasmInterfaceSystem& operator=(const WasmInterfaceSystem&) = delete;

	bool LoadModule(WasmModuleDescriptor descriptor, std::string& error);
	using ModuleBytesProvider = std::function<bool(std::string_view path,
		std::vector<std::uint8_t>& bytes, std::string& error)>;
	bool LoadManifest(std::string_view manifest, const ModuleBytesProvider& bytesProvider,
		std::string& error, std::uint32_t environments = ~0u);
	using ArchiveModuleBytesProvider = std::function<bool(std::string_view archive,
		std::string_view path, std::vector<std::uint8_t>& bytes, std::string& error)>;
	bool LoadManifests(const std::vector<WasmManifestSource>& sources,
		const ArchiveModuleBytesProvider& bytesProvider, std::string& error,
		std::uint32_t environments = ~0u);
	bool UnloadModule(std::string_view moduleName);
	// Local development reload. All selects only UI/RulesUnsynced/GaiaUnsynced;
	// simulation-capable guests are never restarted from an unsynced command.
	using ReloadBytesProvider = std::function<bool(const WasmModuleDescriptor&,
		std::vector<std::uint8_t>&, std::string&)>;
	bool ReloadLocalModules(WasmEnvironment selection, const ReloadBytesProvider& provider,
		std::string& error);
	void UnloadAll();
	void Update();
	// A module the engine stopped after a fault, reported once: unloaded, or for
	// a synced module while the simulation runs on its own thread, left inert
	// until the match ends.
	struct ModuleFaultReport {
		std::string module;
		std::string environment;
		std::string reason;
		// The module's own account (`spring:fault/abort`); empty when it gave none.
		std::string message;
		bool synced = false;
	};
	// Faults seen since the last call, oldest first. Main thread only.
	std::vector<ModuleFaultReport> TakeFaultReports();
	bool PrepareOverlap();
	// Advance every synced Core guest exactly once at the simulation frame
	// boundary. This is separate from Update(), which runs on the unsynced
	// render/update path and cannot drive deterministic CUS tasks.
	void Tick(std::uint32_t frame);

	// Per-owner dispatch. Mirrors how each Lua handle receives every event and
	// runs only its own state: one client, its own modules, exactly once.
	// `coveredBy` names a batched form of `callin` (AllowWeaponTargets for AllowWeaponTarget):
	// modules that export it are left out, so that after the batch only the modules without
	// it are asked item by item.
	bool DispatchOwnCoreCallin(WasmCoreCallin callin, const void* query,
		bool synced, void* nativeResult, bool& handled, std::string& error,
		WasmCoreCallin coveredBy = static_cast<WasmCoreCallin>(0));
	// Whether a module on this thread takes `callin` but not its batched form `coveredBy`.
	bool HasSubscribersNotCoveredBy(WasmCoreCallin callin, WasmCoreCallin coveredBy);
	struct CoreCallinInvocation {
		WasmEnvironment environment;
		const void* query = nullptr;
		bool contributesResult = true;
	};
	bool DispatchCoreCallin(WasmCoreCallin callin,
		std::span<const CoreCallinInvocation> invocations, void* nativeResult,
		bool& handled, std::string& error,
		WasmCoreCallin coveredBy = static_cast<WasmCoreCallin>(0));
	bool DispatchSyncedMessage(std::string_view message, std::string& error);
	void ReplayDeferredEvents(std::span<const SimRenderBridge::DeferredWasmEvent> events);

	std::size_t ModuleCount() const;
	bool HasModules(WasmEnvironment environment) const;
	bool HasCoreModules(WasmEnvironment environment) const;
	const WasmRuntime& Runtime() const { return *runtime; }
	std::vector<std::string> SyncedConfiguration() const;

private:
	struct CoreModuleRecord {
		WasmModuleDescriptor descriptor;
		WasmModuleIdentity identity;
		WasmCoreHost* host = nullptr;
		bool faultReported = false;
	};

	void ProcessDeferredRmlCleanup();
	void ShutdownAndClearModule(CoreModuleRecord& module);

	// Which guests receive a given callin changes only when a module is loaded,
	// unloaded or dropped after a fault. Resolving it per dispatch meant walking
	// every module for every event; it is precomputed here instead and rebuilt
	// on those three lifecycle points.
	class CoreSubscriberIndex {
	public:
		static constexpr std::size_t kEnvironmentCount =
			WasmEnvironmentMatrix::All().size();
		struct Range {
			std::uint32_t begin = 0;
			std::uint32_t count = 0;
		};

		// Every routing decision for one callin, in one cache line: which worlds
		// it can reach, how its results aggregate, whether the UI copy needs
		// visibility filtering, and where its dispatch plans live. A dispatch
		// reads this and then the plans; it consults no other table.
		struct alignas(64) CallinRoute {
			std::uint32_t environmentMask = 0;
			recoil::wasm::core::CoreAggregation aggregation =
				recoil::wasm::core::CoreAggregation::Unsupported;
			recoil::wasm::core::CoreResultKind resultKind =
				recoil::wasm::core::CoreResultKind::Unsupported;
			bool valid = false;
			bool uiNeedsFilter = false;
			bool uiContributesResult = true;
			Range perEnvironment[kEnvironmentCount];
		};

		void Rebuild(const std::vector<CoreModuleRecord>& modules, bool renderOnly = false);
		const CallinRoute& Route(WasmCoreCallin callin) const;
		// Entries are resolved dispatch plans, not module handles: a dispatch
		// reads the plan and calls the guest, with no lookup in between.
		std::span<const recoil::wasm::core::WasmCoreDispatchPlan* const> Plans(
			const CallinRoute& route, WasmEnvironment environment) const;
		// Whether `plan`'s module also takes `coveredBy` in `environment`; never for Invalid.
		bool Covered(const recoil::wasm::core::WasmCoreDispatchPlan* plan,
			WasmEnvironment environment, WasmCoreCallin coveredBy) const;

	private:
		std::vector<const recoil::wasm::core::WasmCoreDispatchPlan*> plans;
		// Held inline rather than behind a vector so reaching a route is one
		// load, not a load of the vector header followed by a load of the data.
		std::array<CallinRoute, recoil::wasm::core::CORE_CALLIN_COUNT> routes{};
	};

	const CoreSubscriberIndex& Subscribers();
	void InvalidateSubscribers();
	bool DispatchIgnoredCallin(WasmCoreCallin callin,
		const CoreSubscriberIndex::CallinRoute& route, const void* query,
		std::uint32_t reachable, std::span<const WasmEnvironment> primary,
		bool& handled, std::string& error, WasmCoreCallin coveredBy);
	bool ResetBudgetWindow(bool synced, std::string& error);
	void RemoveFaultedModules();
	void RemoveFaultedSyncedBackends();
	void RemoveFaultedUnsyncedModules() { RemoveFaultedModules(); }

	std::unique_ptr<WasmRuntime> runtime;
	NativeInterface* nativeInterface = nullptr;
	NativeInterfaceSystem* nativeSystem = nullptr;
	std::vector<CoreModuleRecord> coreModules;
	std::vector<CoreModuleRecord> simModules;
	// Keep the last good binaries after a fault so a developer can repair and reload them.
	std::vector<WasmModuleDescriptor> localReloadModules;
	std::vector<void*> deferredRmlOwners;
	std::vector<ModuleFaultReport> faultReports;
	CoreSubscriberIndex coreSubscribers;
	CoreSubscriberIndex simSubscribers;
	std::array<std::atomic<bool>, recoil::wasm::core::CORE_CALLIN_COUNT> renderSubscribers{};
	bool coreSubscribersDirty = true;
	bool renderOnlySubscribers = false;
};
