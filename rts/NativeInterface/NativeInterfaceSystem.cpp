/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "NativeInterface/ApiCallRecord.h"
#include "NativeInterfaceSystem.h"
#include "System/SimRenderBridge.h"
#ifdef NATIVE_API_TEST_HOOKS
#include "../../test/native_api_parity/generated/NativeApiMutants.h"
#endif
#include <stdexcept>

#include <algorithm>
#include <atomic>
#include <bit>
#include <charconv>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <optional>
#include <utility>

#include "NativeInterface.h"
#include "NativeInterfaceEventClient.h"
#include "NativeModulePath.h"
#include "NativeInterface/api/RmlUi.h"
#include "Game/GameSetup.h"
#include "Game/GlobalUnsynced.h"
#include "Lua/LuaHandle.h"
#include "Lua/LuaRules.h"
#include "Menu/LuaMenuController.h"
#include "Sim/Misc/ModInfo.h"
#include "Game/GameVersion.h"
#include "System/FileSystem/DataDirsAccess.h"
#include "System/FileSystem/FileQueryFlags.h"
#include "System/FileSystem/FileSystem.h"
#include "Sim/Units/Scripts/UnitScriptFactory.h"
#include "Sim/Units/Scripts/NativeUnitScript.h"
#include "Sim/Units/Scripts/UnitScriptEngine.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "WasmInterface/core/bindings/WasmCoreColumns.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"
#include "WasmInterface/runtime/WasmEnvironment.h"

#include "Rml/Backends/RmlUi_Backend.h"

#include "System/EventHandler.h"
#include "System/FileSystem/ArchiveScanner.h"
#include "System/FileSystem/FileHandler.h"
#include "System/FileSystem/VFSHandler.h"
#include "System/FileSystem/VFSModes.h"
#include "System/Log/ILog.h"
#include "System/Platform/SharedLib.h"
#include "System/Platform/Threading.h"
#include "System/SpringExitCode.h"
#include "System/Threading/ThreadPool.h"

namespace fs = std::filesystem;

NativeInterfaceSystem* NativeInterfaceSystem::s_instance = nullptr;

namespace {
	std::uint64_t ReadWasmLimitOption(std::string_view name, std::uint64_t fallback)
	{
		const auto& options = CGameSetup::GetModOptions();
		const auto iter = options.find(std::string(name));
		if (iter == options.end() || iter->second.empty())
			return fallback;

		std::string value = iter->second;
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char character) {
			return static_cast<char>(std::tolower(character));
		});
		if (value == "0" || value == "off" || value == "false" || value == "unlimited")
			return 0;

		std::uint64_t parsed = 0;
		const auto result = std::from_chars(value.data(), value.data() + value.size(), parsed);
		if (result.ec == std::errc{} && result.ptr == value.data() + value.size())
			return parsed;

		LOG_L(L_WARNING, "Ignoring invalid Wasm limit mod option %s=%s", iter->first.c_str(),
			iter->second.c_str());
		return fallback;
	}

	WasmRuntimeConfig WasmRuntimeConfigForGame()
	{
		WasmRuntimeConfig config;
		// 64 KiB pages; CModInfo keeps the limit within 1..4096 MiB.
		config.maxMemoryPages = static_cast<std::uint32_t>(modInfo.wasmMemoryLimitMiB) * 16u;
		LOG("[Wasm] linear memory limit per module: %d MiB (modrules system.WasmMemoryLimit)",
			modInfo.wasmMemoryLimitMiB);
		config.allowSimd = modInfo.wasmSimd;
		LOG("[Wasm] fixed-width SIMD: %s (modrules system.WasmSimd)", config.allowSimd ? "allowed" : "off");
		config.instructionFuel = ReadWasmLimitOption("wasm_instruction_fuel", config.instructionFuel);
		config.hostWorkLimit = ReadWasmLimitOption("wasm_host_work_limit", config.hostWorkLimit);
		// Compiled modules kept between runs (WasmRuntimeConfig::compiledCacheDir).
		config.compiledCacheDir = dataDirsAccess.LocateDir(FileSystem::GetCacheDir() + "/wasm",
			FileQueryFlags::WRITE | FileQueryFlags::CREATE_DIRS);
		config.compiledCacheBuild = SpringVersion::GetFull();
		return config;
	}

	void RemoveNativeRmlContext(uint64_t contextHandle) {
		RmlGui::RemoveContextImmediately(
			reinterpret_cast<Rml::Context*>(static_cast<uintptr_t>(contextHandle)));
	}

	std::shared_ptr<SharedLib> LoadLibrary(const NativeModuleSource& source)
	{
		std::vector<std::uint8_t> bytes;
		if (source.isVfsFile) {
			if (vfsHandler == nullptr || vfsHandler->LoadFileFromArchive(modInfo.humanNameVersioned, source.path,
					bytes, CVFSHandler::Section::Mod) != 1) {
				LOG_L(L_ERROR, "Native module is missing from the selected game archive: %s", source.path.c_str());
				return nullptr;
			}
		} else {
			std::ifstream input(fs::path(source.path), std::ios::binary);
			if (!input) {
				LOG_L(L_ERROR, "Native module source does not exist: %s", source.path.c_str());
				return nullptr;
			}
			bytes.assign(std::istreambuf_iterator<char>(input), {});
		}
		const auto view = std::span(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		auto library = LoadNativeModuleImage(view, fs::path(source.path).extension().string(), source.isVfsFile);
		if (!library)
			LOG_L(L_ERROR, "Failed to extract or open native module %s", source.path.c_str());
		return library;
	}

}

/**
 * Pimpl implementation - contains all the implementation details
 */
class NativeInterfaceSystem::Impl {
public:
	struct ScopedModule {
		WasmEnvironment environment;
		std::shared_ptr<SharedLib> library;
		std::unique_ptr<NativeInterfaceEventClient> client;
		NativeModuleSource source;
	};

	NativeInterface nativeInterface;
#ifdef NATIVE_API_TEST_HOOKS
	std::unique_ptr<NativeApiMutants> testApi;
#endif
	std::shared_ptr<SharedLib> sharedLib;
	std::unique_ptr<NativeInterfaceEventClient> eventClient;
	std::vector<std::unique_ptr<NativeInterfaceEventClient>> benchmarkEventClients;
	std::unique_ptr<WasmInterfaceSystem> wasmSystem;
	std::vector<ScopedModule> scopedModules;
	// Read on the sim thread (whether to queue an event for replay), rewritten on the render
	// thread when a module drops a callin (RefreshDeferredNativeSubscriber).
	std::array<std::atomic<bool>, recoil::wasm::core::CORE_CALLIN_COUNT> deferredNativeSubscribers{};
	NativeInterfaceEventClient* initializingSyncedClient = nullptr;
	std::uint32_t replacedEnvironments = 0;
	bool nativeSynced = false;
	bool admitted = false;

	NativeInterfaceEventClient* ScopedClient(WasmEnvironment environment) const {
		for (const auto& module : scopedModules) {
			if (module.environment == environment)
				return module.client.get();
		}
		return nullptr;
	}

	NativeInterfaceEventClient* InputClient() const {
		if (auto* ui = ScopedClient(WasmEnvironment::UI))
			return ui;
		return eventClient.get();
	}

	explicit Impl(NativeInterfaceSystem* owner) {
		// Initialize all API pointers
		nativeInterface.memory = &MEMORY_API;
		nativeInterface.game = &GAME_API;
		nativeInterface.terrain = &TERRAIN_API;
		nativeInterface.teams = &TEAMS_API;
		nativeInterface.unitsQuery = &UNITS_QUERY_API;
		nativeInterface.unitsInfo = &UNITS_INFO_API;
		nativeInterface.unitsWeapons = &UNITS_WEAPONS_API;
		nativeInterface.unitsCommands = &UNITS_COMMANDS_API;
		nativeInterface.unitsPieces = &UNITS_PIECES_API;
		nativeInterface.features = &FEATURES_API;
		nativeInterface.projectiles = &PROJECTILES_API;
		nativeInterface.los = &LOS_API;
		nativeInterface.unitDefs = &UNIT_DEFS_API;
		nativeInterface.featureDefs = &FEATURE_DEFS_API;
		nativeInterface.weaponDefs = &WEAPON_DEFS_API;
		nativeInterface.metalMap = &METAL_MAP_API;
		nativeInterface.pathFinder = &PATH_FINDER_API;
		nativeInterface.platform = &PLATFORM_API;
		nativeInterface.rulesParams = &RULES_PARAMS_API;
		nativeInterface.rmlUi = &RMLUI_API;
		nativeInterface.mathExtra = &MATH_EXTRA_API;
		nativeInterface.moveCtrl = &MOVE_CTRL_API;
		nativeInterface.syncedCtrl = &SYNCED_CTRL_API;
		nativeInterface.cameraApi = &CAMERA_API;
		nativeInterface.input = &INPUT_API;
		nativeInterface.debugInput = &DEBUG_INPUT_API;
		nativeInterface.cus = &CUS_API;
		nativeInterface.columns = &COLUMNS_API;
		nativeInterface.display = &DISPLAY_API;
		nativeInterface.selection = &SELECTION_API;
		nativeInterface.vfs = &VFS_API;
		nativeInterface.unsyncedCtrl = &UNSYNCED_CTRL_API;
		nativeInterface.unsyncedRead = &UNSYNCED_READ_API;
		nativeInterface.lights = &LIGHTS_API;
		nativeInterface.icons = &ICONS_API;
		nativeInterface.markers = &MARKERS_API;
		nativeInterface.groundDecals = &GROUND_DECALS_API;
		nativeInterface.systemControl = &SYSTEM_CONTROL_API;
		nativeInterface.profiling = &PROFILING_API;
		nativeInterface.gfx = &GFX_API;
		nativeInterface.objectRendering = &OBJECT_RENDERING_API;
		nativeInterface.loading = &LOADING_API;
		nativeInterface.soundApi = &SOUND_API;
		nativeInterface.messages = &MESSAGES_API;
		nativeInterface.config = &CONFIG_API;
		nativeInterface.encoding = &ENCODING_API;
		nativeInterface.tracing = &TRACING_API;
		nativeInterface.utils = &UTILS_API;
		nativeInterface.player = &PLAYER_API;
#ifdef NATIVE_API_TEST_HOOKS
		if (const char* selection = std::getenv("SPRING_NATIVE_API_MUTANT"); selection != nullptr && *selection != '\0') {
			const std::string_view spec(selection);
			const auto dot = spec.find('.');
			const auto colon = spec.find(':');
			if (dot == std::string_view::npos || colon == std::string_view::npos || dot >= colon)
				throw std::runtime_error("Expected SPRING_NATIVE_API_MUTANT=module.Function:zero|noop");
			const auto module = spec.substr(0,dot);
			const auto function = spec.substr(dot+1,colon-dot-1);
			const auto kind = spec.substr(colon+1);
			if (kind != "zero" && kind != "noop")
				throw std::runtime_error("Invalid native API mutant kind");
			testApi = std::make_unique<NativeApiMutants>(nativeInterface);
			if (!testApi->Select(module,function,kind == "noop"))
				throw std::runtime_error("Unknown native API mutant: " + std::string(spec));
			nativeInterface = testApi->api;
			LOG("[NativeApiMutant] %s", selection);
		}
#endif
		recoil::api_calls::Record(nativeInterface);
		// the per-unit calls of a native module's ColumnsApi
		recoil::wasm::core::columns::SetNativeHost(&nativeInterface);
		wasmSystem = std::make_unique<WasmInterfaceSystem>(&nativeInterface,
			WasmRuntimeConfigForGame(), owner);
	}

	~Impl() {
		// Stop callbacks, then let the module release resources while its shared
		// object (and therefore its shutdown function) is still loaded.
		UnloadEventClients();
		recoil::wasm::core::columns::SetNativeHost(nullptr);
	}

	void UnloadEventClients() {
		for (auto& module : scopedModules) {
			eventHandler.RemoveClient(module.client.get());
			if (unitScriptEngine != nullptr && module.environment == WasmEnvironment::RulesSynced)
				unitScriptEngine->RemoveCusBackend(module.client->CusBackend());
		}
		for (auto iter = scopedModules.rbegin(); iter != scopedModules.rend(); ++iter) {
			iter->client->Shutdown();
			NativeRmlUi::ClearOwnerContexts(iter->client->ContextOwner(), RemoveNativeRmlContext);
		}
		scopedModules.clear();
		if (unitScriptEngine != nullptr) {
			if (eventClient)
				unitScriptEngine->RemoveCusBackend(eventClient->CusBackend());
			for (auto& client : benchmarkEventClients)
				unitScriptEngine->RemoveCusBackend(client->CusBackend());
		}
		for (auto& client : benchmarkEventClients)
			eventHandler.RemoveClient(client.get());
		if (eventClient)
			eventHandler.RemoveClient(eventClient.get());

		for (auto& client : benchmarkEventClients)
			client->Shutdown();
		for (auto& client : benchmarkEventClients) {
			NativeRmlUi::ClearOwnerContexts(client->ContextOwner(), RemoveNativeRmlContext);
			if (RmlGui::GetCurrentContextOwner() == client->ContextOwner())
				RmlGui::SetCurrentContextOwner(nullptr, false);
		}
		benchmarkEventClients.clear();
		if (eventClient) {
			eventClient->Shutdown();
			NativeRmlUi::ClearOwnerContexts(eventClient->ContextOwner(), RemoveNativeRmlContext);
			if (RmlGui::GetCurrentContextOwner() == eventClient->ContextOwner())
				RmlGui::SetCurrentContextOwner(nullptr, false);
			eventClient.reset();
		}
		sharedLib.reset();
	}

	bool LoadDLL(const NativeModuleSource& source, ScopedModule* replacement = nullptr) {
		auto library = LoadLibrary(source);
		if (!library)
			return false;
		if (replacement != nullptr && library == replacement->library)
			return true;

		LOG("Successfully opened native module %s", source.path.c_str());

		// Check module API version BEFORE calling any module code
		uint32_t* moduleVersion = static_cast<uint32_t*>(library->FindAddress("NativeModuleApiVersion"));
		if (moduleVersion == nullptr) {
			LOG_L(L_ERROR, "Module does not export NativeModuleApiVersion symbol - incompatible module");
			return false;
		}

		// Extract version components
		const uint32_t moduleMajor = moduleVersion[0];
		const uint32_t moduleMinor = moduleVersion[1];
		const uint32_t modulePatch = moduleVersion[2];

		// Get host version
		const uint32_t hostMajor = NATIVE_API_MAJOR(NATIVE_API_CURRENT_VERSION);
		const uint32_t hostMinor = NATIVE_API_MINOR(NATIVE_API_CURRENT_VERSION);
		const uint32_t hostPatch = NATIVE_API_PATCH(NATIVE_API_CURRENT_VERSION);

		LOG("Module API version: %u.%u.%u, Host API version: %u.%u.%u",
			moduleMajor, moduleMinor, modulePatch,
			hostMajor, hostMinor, hostPatch);

		// MUST reject incompatible major version
		if (moduleMajor != hostMajor) {
			LOG_L(L_ERROR, "Incompatible API version: module v%u.%u.%u, host v%u.%u.%u (major version mismatch)",
				moduleMajor, moduleMinor, modulePatch,
				hostMajor, hostMinor, hostPatch);
			return false;
		}

		if (moduleMinor > hostMinor) {
			LOG_L(L_ERROR, "Incompatible API version: module v%u.%u.%u, host v%u.%u.%u (module requires newer minor version)",
				moduleMajor, moduleMinor, modulePatch,
				hostMajor, hostMinor, hostPatch);
			return false;
		}

		const auto* marker = static_cast<const uint32_t*>(library->FindAddress("NativeModuleEnvironment"));
		if (marker != nullptr && *marker != WasmEnvironmentMatrix::ApiMask(WasmEnvironment::All)) {
			for (const auto environment : {WasmEnvironment::RulesSynced, WasmEnvironment::RulesUnsynced, WasmEnvironment::UI}) {
				if (*marker != WasmEnvironmentMatrix::ApiMask(environment))
					continue;
				if ((source.allowedEnvironments & *marker) == 0) {
					LOG_L(L_ERROR, "Native module %s does not match its declared scope", source.path.c_str());
					return false;
				}
				if ((replacement == nullptr && ScopedClient(environment) != nullptr) ||
					(replacement != nullptr && replacement->environment != environment) || sharedLib != nullptr) {
					LOG_L(L_ERROR, "Duplicate or conflicting native module environment in %s", source.path.c_str());
					return false;
				}

				const bool synced = environment == WasmEnvironment::RulesSynced;
				auto client = std::make_unique<NativeInterfaceEventClient>(&nativeInterface, library.get(),
					nullptr, false, synced, 23254 + static_cast<int>(environment),
					WasmEnvironmentMatrix::Name(environment));
				client->LoadSymbols();
				if (replacement != nullptr)
					NativeRmlUi::IsolateReplacementContexts(client->ContextOwner());
				if (synced) {
					initializingSyncedClient = client.get();
					if (unitScriptEngine != nullptr)
						unitScriptEngine->AddCusBackend(client->CusBackend());
				}
				// Keep the combined game pools within the cores left by the
				// engine pool (which includes main) and the simulation thread.
				// The job bootstrap inherits the engine thread's affinity.
				const auto affinity = Threading::GetAffinity();
				const int available = affinity != 0 ? std::popcount(affinity) : Threading::GetLogicalCpuCores();
				const int spare = std::max(0,
					available - ThreadPool::GetNumThreads() - 1);
				const int rulesBudget = nativeSynced ? std::min(4, spare) : 0;
				const int localBudget = spare - rulesBudget;
				const int overlapBudget = synced ? rulesBudget :
					(environment == WasmEnvironment::UI ? localBudget / 2 : (localBudget + 1) / 2);
				client->Initialize(SimRenderBridge::IsEnabled() ? overlapBudget : -1);
				initializingSyncedClient = nullptr;
				if (!client->IsInitialized() || client->HasNativeFault()) {
					if (synced && unitScriptEngine != nullptr) {
						unitScriptEngine->CancelCusBackend(client->CusBackend());
						unitScriptEngine->RemoveCusBackend(client->CusBackend());
					}
					client->Shutdown();
					NativeRmlUi::ClearOwnerContexts(client->ContextOwner(), RemoveNativeRmlContext);
					return false;
				}
				if (replacement != nullptr) {
					eventHandler.RemoveClient(replacement->client.get());
					replacement->client->Shutdown();
					NativeRmlUi::ClearOwnerContexts(replacement->client->ContextOwner(), RemoveNativeRmlContext);
					replacement->client = std::move(client);
					replacement->library = std::move(library);
					eventHandler.AddClient(replacement->client.get());
				} else {
					eventHandler.AddClient(client.get());
					scopedModules.push_back({environment, std::move(library), std::move(client), source});
					replacedEnvironments |= *marker;
				}
				LOG("[Native] loaded %s (%s)", source.path.c_str(), WasmEnvironmentMatrix::Name(environment));
				return true;
			}
			LOG_L(L_ERROR, "Unsupported native in-game environment %u in %s", *marker, source.path.c_str());
			return false;
		}
		if (replacement != nullptr || source.allowedEnvironments != ~0u || sharedLib != nullptr || !scopedModules.empty()) {
			LOG_L(L_ERROR, "Native All module must be the only game library: %s", source.path.c_str());
			return false;
		}
		sharedLib = std::move(library);

		// Create event client, load symbols, and register with event handler
		eventClient = std::make_unique<NativeInterfaceEventClient>(&nativeInterface, sharedLib.get(), wasmSystem.get(), false);
		eventClient->LoadSymbols();
		initializingSyncedClient = eventClient.get();
		if (unitScriptEngine != nullptr)
			unitScriptEngine->AddCusBackend(eventClient->CusBackend());
		eventClient->Initialize();
		initializingSyncedClient = nullptr;
		if (!eventClient->IsInitialized() || eventClient->HasNativeFault()) {
			if (unitScriptEngine != nullptr)
				unitScriptEngine->CancelCusBackend(eventClient->CusBackend());
			UnloadEventClients();
			return false;
		}
		eventHandler.AddClient(eventClient.get());

		// The normal native integration has one module instance. The benchmark
		// explicitly opts into four independent event clients so its fan-out row
		// measures real module lifecycle/dispatch behavior rather than repeating a
		// callback in the benchmark guest.
		std::size_t benchmarkModuleCount = 1;
		if (const char* value = std::getenv("SPRING_NATIVE_BENCHMARK_MODULES");
			value != nullptr && *value != '\0') {
			std::uint64_t parsed = 0;
			const auto [end, conversionError] = std::from_chars(
				value, value + std::char_traits<char>::length(value), parsed);
			if (conversionError == std::errc{} && end == value + std::char_traits<char>::length(value))
				benchmarkModuleCount = std::clamp<std::size_t>(parsed, 1, 16);
		}
		for (std::size_t index = 1; index < benchmarkModuleCount; ++index) {
			auto client = std::make_unique<NativeInterfaceEventClient>(
				&nativeInterface, sharedLib.get(), wasmSystem.get(), false);
			client->LoadSymbols();
			client->Initialize();
			if (!client->IsInitialized()) {
				NativeRmlUi::ClearOwnerContexts(client->ContextOwner(), RemoveNativeRmlContext);
				if (RmlGui::GetCurrentContextOwner() == client->ContextOwner())
					RmlGui::SetCurrentContextOwner(nullptr, false);
				break;
			}
			if (unitScriptEngine != nullptr)
				unitScriptEngine->AddCusBackend(client->CusBackend());
			eventHandler.AddClient(client.get());
			benchmarkEventClients.push_back(std::move(client));
		}
		return true;
	}

	void EnsureWasmEventClient() {
		if (eventClient)
			return;

		// Keep a managed event client alive even when no legacy native DLL is
		// installed. This lets Wasm-only content receive the same engine event
		// stream without changing the native module loading contract.
		eventClient = std::make_unique<NativeInterfaceEventClient>(
			&nativeInterface, nullptr, wasmSystem.get(), false);
		if (unitScriptEngine != nullptr)
			unitScriptEngine->AddCusBackend(eventClient->CusBackend());
		eventHandler.AddClient(eventClient.get());
	}

	bool LoadNativeModules(const NativeModuleSelection& selection) {
		nativeSynced = selection.nativeSynced;
		if (!selection.valid)
			return false;
		for (const auto& source : selection.sources) {
			if (LoadDLL(source))
				continue;
			if ((source.allowedEnvironments & WasmEnvironmentMatrix::ApiMask(WasmEnvironment::RulesSynced)) != 0)
				return false;
			LOG("Using the available Wasm providers after native load failed: %s", source.path.c_str());
		}
		return true;
	}

	std::uint32_t WasmMask(bool primaryArchive) const {
		auto replaced = primaryArchive ? replacedEnvironments : 0u;
		if (nativeSynced)
			replaced |= WasmEnvironmentMatrix::ApiMask(WasmEnvironment::RulesSynced);
		return ~replaced;
	}

	// Every module still running hears of a module the engine stopped: the
	// Wasm ones through the managed client, the scoped native ones directly.
	void ReportModuleFault(const WasmInterfaceSystem::ModuleFaultReport& fault) {
		const ModuleFaultQuery query = {
			.name = fault.module.c_str(),
			.environment = fault.environment.c_str(),
			.reason = fault.reason.c_str(),
			.message = fault.message.c_str(),
			.synced = fault.synced,
		};
		if (eventClient)
			eventClient->ModuleFault(query);
		for (auto& module : scopedModules) {
			if (module.environment != WasmEnvironment::RulesSynced)
				module.client->ModuleFault(query);
		}
	}

	// Faults reported by the last Update, for the caller's policy.
	std::vector<WasmInterfaceSystem::ModuleFaultReport> faults;

	void Update() {
		faults.clear();
		if (reloadRequested && SimRenderBridge::IsRunning()) {
			LOG("[ReloadNativeModules] Restart with SimRenderOverlap disabled to reload native modules.");
			reloadRequested = false;
		}
		if (reloadRequested) {
			reloadRequested = false;
			for (auto& module : scopedModules) {
				if (module.environment == WasmEnvironment::RulesSynced)
					continue;
				if (!LoadDLL(module.source, &module))
					LOG_L(L_ERROR, "Native reload failed; keeping the active %s module",
						WasmEnvironmentMatrix::Name(module.environment));
			}
		}
		wasmSystem->Update();
		for (auto& fault : wasmSystem->TakeFaultReports()) {
			ReportModuleFault(fault);
			faults.push_back(std::move(fault));
		}
		if (wasmReloadRequested) {
			wasmReloadRequested = false;
			std::string error;
			const bool loaded = wasmSystem->ReloadLocalModules(wasmReloadSelection,
				[](const WasmModuleDescriptor& descriptor, std::vector<std::uint8_t>& bytes, std::string& error) {
					const auto section = descriptor.environment == WasmEnvironment::GaiaUnsynced ?
						CVFSHandler::Section::Map : CVFSHandler::Section::Mod;
					if (!descriptor.archive.empty() && vfsHandler != nullptr) {
						if (vfsHandler->LoadFileFromArchive(descriptor.archive, descriptor.source, bytes, section) == 1)
							return true;
					} else {
						CFileHandler file(descriptor.source, section == CVFSHandler::Section::Map ? SPRING_VFS_MAP : SPRING_VFS_MOD);
						std::string data;
						if (file.FileExists() && file.LoadStringData(data)) {
							bytes.assign(data.begin(), data.end());
							return true;
						}
					}
					error = "could not reread Wasm module " + descriptor.source + " from its original archive";
					return false;
				}, error);
			if (!loaded)
				LOG_L(L_ERROR, "[ReloadWasmModules] %s", error.c_str());
		}
	}

	bool reloadRequested = false;
	bool wasmReloadRequested = false;
	WasmEnvironment wasmReloadSelection = WasmEnvironment::All;
};

NativeInterfaceSystem::NativeInterfaceSystem()
	: pImpl(std::make_unique<Impl>(this))
{
	LOG("Native interface system initialization...");

	s_instance = this;
}

NativeInterfaceSystem::~NativeInterfaceSystem() {
	s_instance = nullptr;
	// pImpl destructor handles cleanup
}

void NativeInterfaceSystem::ShutdownModules() {
	pImpl->UnloadEventClients();
	pImpl->wasmSystem->UnloadAll();
}

bool NativeInterfaceSystem::SupportsOverlap() const
{
	if (pImpl->sharedLib != nullptr || !pImpl->benchmarkEventClients.empty())
		return false;
	for (const auto& module : pImpl->scopedModules) {
		if (module.environment == WasmEnvironment::RulesSynced &&
			module.library->FindAddress("NativeModuleSupportsOverlap") == nullptr)
			return false;
	}
	return true;
}

bool NativeInterfaceSystem::HasDeferredNativeSubscriber(WasmCoreCallin callin) const
{
	return pImpl->deferredNativeSubscribers[static_cast<std::size_t>(callin)].load(std::memory_order_relaxed);
}

void NativeInterfaceSystem::RefreshDeferredNativeSubscriber(WasmCoreCallin callin)
{
	const auto i = static_cast<std::size_t>(callin);
	if (i == 0 || i >= pImpl->deferredNativeSubscribers.size())
		return;
	const auto name = std::string(recoil::wasm::core::CallinName(callin));
	pImpl->deferredNativeSubscribers[i].store(std::any_of(
		pImpl->scopedModules.begin(), pImpl->scopedModules.end(), [&name](const auto& module) {
			return module.environment != WasmEnvironment::RulesSynced &&
				module.client->WantsEvent(name);
		}), std::memory_order_relaxed);
}

void NativeInterfaceSystem::PrepareDeferredNativeCallins()
{
	for (std::size_t i = 1; i < pImpl->deferredNativeSubscribers.size(); ++i)
		RefreshDeferredNativeSubscriber(static_cast<WasmCoreCallin>(i));
}

void NativeInterfaceSystem::ReplayDeferredNativeCallin(WasmCoreCallin callin, const void* query)
{
	if (!HasDeferredNativeSubscriber(callin))
		return;
	for (const auto& module : pImpl->scopedModules) {
		if (module.environment != WasmEnvironment::RulesSynced)
			module.client->ReplayDeferredCallin(callin, query, module.environment == WasmEnvironment::UI);
	}
}

bool NativeInterfaceSystem::LoadNativeModules(const NativeModuleSelection& selection) {
	return pImpl->LoadNativeModules(selection);
}

bool NativeInterfaceSystem::AllowsWasmManifests(const NativeModuleSelection& selection) const {
	// A legacy library from SPRING_NATIVE_MODULE stands in for the one the game declares
	// (modinfo nativeModule) and is admitted as that one is: it does not take the place of the
	// Wasm modules the game and its mutators declare. An editor that runs as such a library
	// (SpringBoard) hosts a mounted game's Wasm modules beside it.
	return selection.selectable || pImpl->scopedModules.empty();
}

bool NativeInterfaceSystem::FinalizeModuleAdmission(const NativeModuleSelection& selection)
{
	if (selection.selectable || selection.nativeSynced) {
		const bool wasmRules = pImpl->wasmSystem->HasCoreModules(WasmEnvironment::RulesSynced) ||
			pImpl->wasmSystem->HasCoreModules(WasmEnvironment::All);
		const bool nativeRules = pImpl->ScopedClient(WasmEnvironment::RulesSynced) != nullptr;
		if (nativeRules != selection.nativeSynced || wasmRules == nativeRules)
			return false;
	}
	if (pImpl->wasmSystem->ModuleCount() != 0 ||
		(SimRenderBridge::IsEnabled() && !pImpl->scopedModules.empty()))
		pImpl->EnsureWasmEventClient();
	pImpl->admitted = true;
	return true;
}

bool NativeInterfaceSystem::ReloadLocalNativeModules()
{
	if (SimRenderBridge::IsRunning()) {
		LOG("[ReloadNativeModules] Restart with SimRenderOverlap disabled to reload native modules.");
		return false;
	}
	const bool local = std::any_of(pImpl->scopedModules.begin(), pImpl->scopedModules.end(), [](const auto& module) {
		return module.environment != WasmEnvironment::RulesSynced;
	});
	if (!pImpl->admitted || !local) {
		LOG("[ReloadNativeModules] No local native modules to reload. Synced modules require a new match.");
		return false;
	}
	pImpl->reloadRequested = true;
	return true;
}

void NativeInterfaceSystem::ReportNativeFault(const NativeInterfaceEventClient& client)
{
	// The intro has its own recovery path. A candidate that faults before it is
	// installed is discarded by the caller without changing the active module.
	if ((pImpl->sharedLib && pImpl->eventClient.get() == &client) ||
		std::any_of(pImpl->scopedModules.begin(), pImpl->scopedModules.end(), [&client](const auto& module) {
			return module.client.get() == &client;
		}) ||
		std::any_of(pImpl->benchmarkEventClients.begin(), pImpl->benchmarkEventClients.end(), [&client](const auto& module) {
			return module.get() == &client;
		}))
		nativeFaultPending.store(true, std::memory_order_release);
}

bool NativeInterfaceSystem::StopAfterNativeFault()
{
	if (!HasPendingNativeFault())
		return false;
	SimRenderBridge::StopSimThread();
	nativeFaultPending.store(false, std::memory_order_relaxed);
	if (unitScriptEngine != nullptr) {
		if (pImpl->eventClient && pImpl->sharedLib)
			unitScriptEngine->CancelCusBackend(pImpl->eventClient->CusBackend());
		if (auto* synced = pImpl->ScopedClient(WasmEnvironment::RulesSynced))
			unitScriptEngine->CancelCusBackend(synced->CusBackend());
	}
	pImpl->UnloadEventClients();
	LOG_L(L_ERROR, "Ending the match after a native module fault");
	if (luaMenuController != nullptr && luaMenuController->Valid()) {
		gameSetup->reloadScript.clear();
		gu->globalReload = true;
	} else {
		spring::exitCode = spring::EXIT_CODE_FAILURE;
		gu->globalQuit = true;
	}
	return true;
}

bool NativeInterfaceSystem::ReloadWasmModules(std::string_view selection)
{
	WasmEnvironment environment = WasmEnvironment::All;
	if ((!selection.empty() && !WasmEnvironmentMatrix::Parse(selection, environment)) ||
		(environment != WasmEnvironment::All && environment != WasmEnvironment::UI &&
		 environment != WasmEnvironment::RulesUnsynced && environment != WasmEnvironment::GaiaUnsynced)) {
		LOG_L(L_WARNING, "Usage: /reloadwasmmodules [ui|rules-unsynced|gaia-unsynced|all]. Synced guests require a new match.");
		return false;
	}
	pImpl->wasmReloadSelection = environment;
	pImpl->wasmReloadRequested = true;
	return true;
}

void NativeInterfaceSystem::Update() {
	if (StopAfterNativeFault())
		return;
	pImpl->Update();
	StopAfterSyncedWasmFault();
}

bool NativeInterfaceSystem::LoadFrame(std::uint32_t frame)
{
	if (StopAfterNativeFault())
		return true;
	// The Wasm modules are all dispatched through the main client; native scoped modules each
	// have their own.
	bool ready = true;
	if (pImpl->eventClient)
		ready = pImpl->eventClient->LoadFrame(frame) && ready;
	for (auto& module : pImpl->scopedModules) {
		if (module.environment != WasmEnvironment::RulesSynced && module.environment != WasmEnvironment::GaiaSynced)
			ready = module.client->LoadFrame(frame) && ready;
	}
	return ready;
}

// SPRING_EXIT_ON_SYNCED_FAULT=1: a run nobody watches (a test, a tool, an
// agent) ends with a failing exit code when a synced module faults, rather
// than going on with no rules or waiting on whatever the game shows a player.
// The modules still running have already been told (ModuleFault), so a game
// can log its own account first.
bool NativeInterfaceSystem::StopAfterSyncedWasmFault()
{
	static const bool exitOnFault = [] {
		const char* value = std::getenv("SPRING_EXIT_ON_SYNCED_FAULT");
		return value != nullptr && *value != '\0' && std::string_view(value) != "0";
	}();
	if (!exitOnFault)
		return false;
	const auto& faults = pImpl->faults;
	const auto fault = std::find_if(faults.begin(), faults.end(),
		[](const auto& report) { return report.synced; });
	if (fault == faults.end())
		return false;
	LOG_L(L_ERROR, "Ending the run after a synced module fault (SPRING_EXIT_ON_SYNCED_FAULT): "
		"module %s (%s): %s%s%s", fault->module.c_str(), fault->environment.c_str(),
		fault->reason.c_str(), fault->message.empty() ? "" : "\n  module's message: ",
		fault->message.c_str());
	spring::exitCode = spring::EXIT_CODE_FAILURE;
	gu->globalQuit = true;
	return true;
}

void NativeInterfaceSystem::Tick(std::uint32_t frame)
{
	// Clients the unit script engine drives as CUS backends are ticked there; ticking them here
	// too ran every CUS script twice a frame.
	const auto tick = [frame](auto& client) {
		if (client && (unitScriptEngine == nullptr || !unitScriptEngine->HasCusBackend(client->CusBackend())))
			client->Tick(frame);
	};
	tick(pImpl->eventClient);
	for (auto& client : pImpl->benchmarkEventClients)
		tick(client);
	pImpl->wasmSystem->Tick(frame);
}

bool NativeInterfaceSystem::KeyPress(int keyCode, int scanCode, bool isRepeat) {
	auto* client = pImpl->InputClient();
	if (client == nullptr)
		return false;

	const bool handled = client->KeyPress(keyCode, scanCode, isRepeat);
	if (!handled)
		client->SuppressNextKeyPress();
	return handled;
}

bool NativeInterfaceSystem::KeyRelease(int keyCode, int scanCode) {
	auto* client = pImpl->InputClient();
	if (client == nullptr)
		return false;

	const bool handled = client->KeyRelease(keyCode, scanCode);
	if (!handled)
		client->SuppressNextKeyRelease();
	return handled;
}

void NativeInterfaceSystem::CancelKeyPressPreDispatch() {
	if (auto* client = pImpl->InputClient())
		client->CancelSuppressedKeyPress();
}

void NativeInterfaceSystem::CancelKeyReleasePreDispatch() {
	if (auto* client = pImpl->InputClient())
		client->CancelSuppressedKeyRelease();
}

void NativeInterfaceSystem::HandleLuaMsg(int playerID, int script, int mode, const std::vector<std::uint8_t>& data) {
	if (pImpl->eventClient)
		pImpl->eventClient->HandleLuaMsg(playerID, script, mode, data);
	const auto environment = script == LUA_HANDLE_ORDER_RULES ? WasmEnvironment::RulesSynced : WasmEnvironment::UI;
	if (script != LUA_HANDLE_ORDER_GAIA) {
		if (auto* client = pImpl->ScopedClient(environment);
			client != nullptr && (!SimRenderBridge::IsSimThread() || client->GetSynced()))
			client->HandleLuaMsg(playerID, script, mode, data);
	}
}

void NativeInterfaceSystem::HandleLuaCall(const char* msg, size_t msgLength, bool synced) {
	if (pImpl->eventClient)
		pImpl->eventClient->HandleLuaCall(msg, msgLength, synced);
	for (auto& module : pImpl->scopedModules) {
		if (synced == (module.environment == WasmEnvironment::RulesSynced))
			module.client->HandleLuaCall(msg, msgLength, synced);
	}
}

bool NativeInterfaceSystem::GotChatMsg(const std::string& msg, int playerID) {
	if (pImpl->eventClient != nullptr && pImpl->eventClient->GotChatMsg(msg, playerID))
		return true;
	for (auto& module : pImpl->scopedModules) {
		if (SimRenderBridge::IsRunning() && module.environment == WasmEnvironment::RulesSynced)
			continue;
		if (module.client->GotChatMsg(msg, playerID))
			return true;
	}
	return false;
}

bool NativeInterfaceSystem::DispatchWasmSyncedMessage(std::string_view message,
	std::string& error)
{
	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::QueueDeferredSyncedMessage(message);
		return true;
	}
	for (auto& module : pImpl->scopedModules) {
		if (module.environment != WasmEnvironment::RulesSynced)
			module.client->RecvFromSynced(message);
	}
	return pImpl->wasmSystem->DispatchSyncedMessage(message, error);
}

void NativeInterfaceSystem::DeliverSyncedLuaRulesMsg(std::string_view message)
{
	constexpr int noPlayer = -1;
	if (luaRules != nullptr)
		luaRules->RecvLuaMsg(std::string(message), noPlayer);
	HandleLuaMsg(noPlayer, LUA_HANDLE_ORDER_RULES, 0, std::vector<std::uint8_t>(message.begin(), message.end()));
}

bool NativeInterfaceSystem::LoadWasmModule(WasmModuleDescriptor descriptor, std::string& error) {
	return pImpl->wasmSystem->LoadModule(std::move(descriptor), error);
}

bool NativeInterfaceSystem::LoadWasmManifest(std::string_view manifestPath,
	std::string_view vfsModes, std::string& error)
{
	const std::string path(manifestPath);
	const std::string modes(vfsModes);
	CVFSHandler::Section section = CVFSHandler::Section::Error;
	for (const char mode : modes) {
		section = CVFSHandler::GetModeSection(mode);
		if (section != CVFSHandler::Section::Error)
			break;
	}
	if (vfsHandler != nullptr && section != CVFSHandler::Section::Error) {
		std::vector<std::string> archiveNames = vfsHandler->GetAllArchiveNames(section);
		std::sort(archiveNames.begin(), archiveNames.end());
		archiveNames.erase(std::unique(archiveNames.begin(), archiveNames.end()), archiveNames.end());
		std::vector<WasmManifestSource> sources;
		for (const auto& archive : archiveNames) {
			const int fileExists = vfsHandler->FileExistsInArchive(archive, path, section);
			if (fileExists < 0)
				continue;
			if (fileExists == 0)
				continue;
			std::vector<std::uint8_t> bytes;
			const int loadCode = vfsHandler->LoadFileFromArchive(archive, path, bytes, section);
			if (loadCode != 1) {
				error = "could not read Wasm manifest " + path + " from archive " + archive;
				return false;
			}
			const bool primary = section == CVFSHandler::Section::Mod &&
				archiveScanner->ArchiveFromName(archive) == archiveScanner->ArchiveFromName(modInfo.humanNameVersioned);
			sources.push_back({archive, std::string(bytes.begin(), bytes.end()), pImpl->WasmMask(primary)});
		}
		if (!sources.empty()) {
			const bool loaded = pImpl->wasmSystem->LoadManifests(sources,
				[section](std::string_view archive, std::string_view modulePath,
					std::vector<std::uint8_t>& bytes, std::string& providerError) {
					const std::string archiveName(archive);
					const std::string path(modulePath);
					if (vfsHandler == nullptr) {
						providerError = "Wasm VFS is unavailable";
						return false;
					}
					const int loadCode = vfsHandler->LoadFileFromArchive(archiveName, path, bytes, section);
					if (loadCode != 1) {
						providerError = "Wasm module does not exist in archive " + archiveName + ": " + path;
						return false;
					}
					return true;
				}, error);
			if (!loaded)
				error = "failed to load Wasm manifests from " + path + ": " + error;
			return loaded;
		}
	}

	// Preserve the legacy single-source behavior for raw development files and
	// VFS implementations that do not expose archive enumeration.
	CFileHandler manifestFile(path, modes);
	if (!manifestFile.FileExists())
		return true;
	std::string manifest;
	if (!manifestFile.LoadStringData(manifest)) {
		error = "could not read Wasm manifest: " + path;
		return false;
	}
	const bool loaded = pImpl->wasmSystem->LoadManifest(manifest,
		[modes](std::string_view modulePath, std::vector<std::uint8_t>& bytes,
			std::string& providerError) {
			const std::string modulePathString(modulePath);
			CFileHandler moduleFile(modulePathString, modes);
			if (!moduleFile.FileExists()) {
				providerError = "Wasm module does not exist in the selected content: " + modulePathString;
				return false;
			}
			std::string data;
			if (!moduleFile.LoadStringData(data)) {
				providerError = "could not read Wasm module: " + modulePathString;
				return false;
			}
			bytes.assign(data.begin(), data.end());
			return true;
		}, error, pImpl->WasmMask(section == CVFSHandler::Section::Mod));
	if (!loaded)
		error = "failed to load Wasm manifest " + path + ": " + error;
	return loaded;
}

bool NativeInterfaceSystem::UnloadWasmModule(const std::string& moduleName) {
	return pImpl->wasmSystem->UnloadModule(moduleName);
}

void NativeInterfaceSystem::UnloadAllWasmModules() {
	pImpl->wasmSystem->UnloadAll();
}

WasmInterfaceSystem* NativeInterfaceSystem::GetWasmInterfaceSystem() {
	return pImpl->wasmSystem.get();
}

std::uint32_t NativeInterfaceSystem::WasmWorldFBO() const
{
	for (const auto& module : pImpl->scopedModules) {
		if (auto fbo = module.client->WasmWorldFBO(); fbo != 0)
			return fbo;
	}
	return pImpl->eventClient != nullptr ? pImpl->eventClient->WasmWorldFBO() : 0;
}

bool NativeInterfaceSystem::AttachCusScript(int unitID, std::uint32_t instanceID,
	std::uint64_t capabilities)
{
	auto* client = pImpl->initializingSyncedClient;
	if (client == nullptr)
		client = pImpl->ScopedClient(WasmEnvironment::RulesSynced);
	if (client == nullptr && pImpl->sharedLib)
		client = pImpl->eventClient.get();
	if (client == nullptr)
		return false;
	CUnit* unit = unitID >= 0 ? unitHandler.GetUnit(static_cast<unsigned int>(unitID)) : nullptr;
	if (unit == nullptr)
		return false;

	CUnitScript* script = CUnitScriptFactory::AttachCusScript(
		unit, client->CusBackend(), instanceID, capabilities);
	if (script == nullptr)
		return false;
	client->StartCreate(static_cast<CNativeUnitScript*>(script));
	return true;
}
