/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmInterfaceSystem.h"

#include <algorithm>
#include <limits>
#include <utility>

#include "Game/LoadingState.h"
#include "NativeInterface/NativeInterface.h"
#include "NativeInterface/api/Callins.h"
#include "Sim/Units/Scripts/UnitScriptEngine.h"
#include "System/Log/ILog.h"
#include "System/MainDefines.h"
#include "System/SimRenderBridge.h"
#include "WasmCoreHost.h"
#include "WasmInterface/core/host/WasmCoreValidation.h"
#include "NativeInterface/api/RmlUi.h"
#include "Rml/Backends/RmlUi_Backend.h"

namespace {
	void RemoveRmlContext(std::uint64_t contextHandle)
	{
		RmlGui::RemoveContextImmediately(
			reinterpret_cast<Rml::Context*>(static_cast<uintptr_t>(contextHandle)));
	}

	bool IsCoreModule(const std::vector<std::uint8_t>& bytes)
	{
		return bytes.size() >= 8 && bytes[0] == 0x00 && bytes[1] == 'a' &&
			bytes[2] == 's' && bytes[3] == 'm' && bytes[4] == 0x01 &&
			bytes[5] == 0x00 && bytes[6] == 0x00 && bytes[7] == 0x00;
	}

	bool DescriptorLess(const WasmModuleDescriptor& left, const WasmModuleDescriptor& right)
	{
		if (left.environment != right.environment)
			return static_cast<unsigned>(left.environment) < static_cast<unsigned>(right.environment);
		if (left.order != right.order)
			return left.order < right.order;
		if (left.archive != right.archive)
			return left.archive < right.archive;
		return left.name < right.name;
	}
	bool LocalReloadable(WasmEnvironment environment)
	{
		return environment == WasmEnvironment::UI || environment == WasmEnvironment::RulesUnsynced ||
			environment == WasmEnvironment::GaiaUnsynced;
	}
}

WasmInterfaceSystem::WasmInterfaceSystem(NativeInterface* nativeInterface,
	WasmRuntimeConfig runtimeConfig, NativeInterfaceSystem* nativeSystem)
	: runtime(std::make_unique<WasmRuntime>(std::move(runtimeConfig)))
	, nativeInterface(nativeInterface)
	, nativeSystem(nativeSystem)
{
	LOG("Wasm Core interface system initialized (backend: %s)",
		runtime->IsAvailable() ? "Wasmtime" : "unavailable");
}

WasmInterfaceSystem::~WasmInterfaceSystem()
{
	UnloadAll();
}

bool WasmInterfaceSystem::LoadModule(WasmModuleDescriptor descriptor, std::string& error)
{
	if (SimRenderBridge::IsRunning() && !LocalReloadable(descriptor.environment)) {
		error = "Only local Wasm modules can be loaded during simulation overlap";
		return false;
	}
	if (descriptor.name.empty()) {
		error = "Wasm module name is empty";
		return false;
	}
	if (!WasmEnvironmentMatrix::IsRuntimeEnabled(descriptor.environment)) {
		error = "Wasm module environment is disabled: " +
			std::string(WasmEnvironmentMatrix::Name(descriptor.environment));
		return false;
	}
	if (!IsCoreModule(descriptor.bytes)) {
		error = "Wasm module is not a Core WebAssembly binary";
		return false;
	}
	if (nativeInterface == nullptr) {
		error = "Core Wasm interface has no NativeInterface";
		return false;
	}
	if (std::any_of(coreModules.begin(), coreModules.end(), [&descriptor](const auto& module) {
			return module.descriptor.name == descriptor.name;
		})) {
		error = "duplicate Wasm module name: " + descriptor.name;
		return false;
	}

	WasmModuleIdentity identity;
	if (!WasmCoreHost::Load(descriptor.name, descriptor.bytes, nativeInterface,
			descriptor.environment, *runtime, identity, error)) {
		LOG_L(L_ERROR, "Failed to initialize Core Wasm module %s: %s",
			descriptor.name.c_str(), error.c_str());
		return false;
	}
	WasmCoreHost* host = WasmCoreHost::ModuleHandle(descriptor.name);
	CoreModuleRecord module{
		.descriptor = std::move(descriptor),
		.identity = std::move(identity),
		.host = host,
	};
	if (module.host == nullptr) {
		error = "Core Wasm host disappeared immediately after loading module " +
			module.descriptor.name;
		WasmCoreHost::Unload(module.descriptor.name);
		return false;
	}
	if (unitScriptEngine != nullptr && !SimRenderBridge::IsRunning())
		unitScriptEngine->AddCusBackend(module.host);
	if (LocalReloadable(module.descriptor.environment)) {
		std::erase_if(localReloadModules, [&](const auto& old) { return old.name == module.descriptor.name; });
		localReloadModules.push_back(module.descriptor);
	}
	LOG("[Wasm] loaded %s (%s)", module.descriptor.name.c_str(),
		WasmEnvironmentMatrix::Name(module.descriptor.environment));
	coreModules.push_back(std::move(module));
	std::stable_sort(coreModules.begin(), coreModules.end(),
		[](const CoreModuleRecord& left, const CoreModuleRecord& right) {
			return DescriptorLess(left.descriptor, right.descriptor);
		});
	InvalidateSubscribers();
	return true;
}

bool WasmInterfaceSystem::LoadManifest(std::string_view manifest,
	const ModuleBytesProvider& bytesProvider, std::string& error, std::uint32_t environments)
{
	if (!bytesProvider) {
		error = "Wasm module bytes provider is empty";
		return false;
	}
	return LoadManifests({WasmManifestSource{"", std::string(manifest)}},
		[&bytesProvider](std::string_view, std::string_view path,
			std::vector<std::uint8_t>& bytes, std::string& providerError) {
			return bytesProvider(path, bytes, providerError);
		}, error, environments);
}

bool WasmInterfaceSystem::LoadManifests(const std::vector<WasmManifestSource>& sources,
	const ArchiveModuleBytesProvider& bytesProvider, std::string& error, std::uint32_t environments)
{
	if (!bytesProvider) {
		error = "Wasm archive module bytes provider is empty";
		return false;
	}
	constexpr std::size_t maxDeclarations = 256;
	std::vector<WasmModuleDeclaration> declarations;
	for (const auto& source : sources) {
		std::vector<WasmModuleDeclaration> parsed;
		if (!WasmModuleManifest::Parse(source.text, parsed, error))
			return false;
		if (parsed.size() > maxDeclarations - std::min(maxDeclarations, declarations.size())) {
			error = "Wasm manifests contain more than " + std::to_string(maxDeclarations) +
				" modules";
			return false;
		}
		for (auto& declaration : parsed) {
			if ((environments & source.environments & (1u << static_cast<unsigned>(declaration.environment))) == 0)
				continue;
			if (std::any_of(declarations.begin(), declarations.end(), [&declaration](const auto& existing) {
					return existing.name == declaration.name;
				})) {
				error = "Wasm manifests contain duplicate module " + declaration.name;
				return false;
			}
			if (std::any_of(coreModules.begin(), coreModules.end(), [&declaration](const auto& existing) {
					return existing.descriptor.name == declaration.name;
				})) {
				error = "Wasm manifests duplicate loaded module " + declaration.name;
				return false;
			}
			declaration.archive = source.archive;
			declarations.push_back(std::move(declaration));
		}
	}

	std::vector<std::string> loaded;
	// The loading screen counts the modules compiled and initialized (`engine:modules`).
	const auto enabled = static_cast<std::uint32_t>(std::count_if(declarations.begin(), declarations.end(),
		[](const auto& declaration) { return WasmEnvironmentMatrix::IsRuntimeEnabled(declaration.environment); }));
	loading::SetStage("engine:modules", 0, enabled);
	for (const auto& declaration : declarations) {
		// A world that is disabled in this build is skipped, not an error. The UI
		// world is enabled by the runtime matrix even for headless builds; it can
		// process lifecycle and input events there, while renderer draw events are
		// never raised by the headless engine.
		if (!WasmEnvironmentMatrix::IsRuntimeEnabled(declaration.environment)) {
			LOG("Skipping Wasm module %s: the %s world is disabled in this build",
				declaration.name.c_str(),
				WasmEnvironmentMatrix::Name(declaration.environment));
			continue;
		}
		std::vector<std::uint8_t> bytes;
		if (!bytesProvider(declaration.archive, declaration.path, bytes, error)) {
			for (const auto& name : loaded)
				UnloadModule(name);
			return false;
		}
		WasmModuleDescriptor descriptor;
		descriptor.name = declaration.name;
		descriptor.source = declaration.path;
		descriptor.environment = declaration.environment;
		descriptor.order = declaration.order;
		descriptor.interfaceVersion = declaration.interfaceVersion;
		descriptor.bytes = std::move(bytes);
		descriptor.archive = declaration.archive;
		if (!LoadModule(std::move(descriptor), error)) {
			for (const auto& name : loaded)
				UnloadModule(name);
			return false;
		}
		loaded.push_back(declaration.name);
		loading::SetStage("engine:modules", static_cast<std::uint32_t>(loaded.size()), enabled);
	}
	return true;
}

bool WasmInterfaceSystem::UnloadModule(std::string_view moduleName)
{
	const auto iter = std::find_if(coreModules.begin(), coreModules.end(),
		[moduleName](const CoreModuleRecord& module) {
			return module.descriptor.name == moduleName;
		});
	if (iter == coreModules.end())
		return false;
	if (SimRenderBridge::IsRunning() && !LocalReloadable(iter->descriptor.environment))
		return false;
	std::erase_if(localReloadModules, [moduleName](const auto& module) { return module.name == moduleName; });
	// CUS detach is a guest call: finish it before SDK Shutdown releases the
	// module instance. Keep the host, module record and Rml services alive.
	if (unitScriptEngine != nullptr && !SimRenderBridge::IsRunning())
		unitScriptEngine->RemoveCusBackend(iter->host);
	ShutdownAndClearModule(*iter);
	coreModules.erase(iter);
	WasmCoreHost::Unload(moduleName);
	InvalidateSubscribers();
	return true;
}

void WasmInterfaceSystem::UnloadAll()
{
	localReloadModules.clear();
	for (CoreModuleRecord& module : coreModules) {
		// Match native event-client teardown: detach CUS while its guest lives.
		if (unitScriptEngine != nullptr)
			unitScriptEngine->RemoveCusBackend(module.host);
		ShutdownAndClearModule(module);
		WasmCoreHost::Unload(module.descriptor.name);
	}
	coreModules.clear();
	simModules.clear();
	faultReports.clear();
	InvalidateSubscribers();
}

bool WasmInterfaceSystem::ReloadLocalModules(WasmEnvironment selection,
	const ReloadBytesProvider& provider, std::string& error)
{
	if ((selection != WasmEnvironment::All && !LocalReloadable(selection)) || !provider) {
		error = "reloadwasmmodules accepts ui, rules-unsynced, gaia-unsynced or all (local worlds only)";
		return false;
	}
	ProcessDeferredRmlCleanup();
	std::vector<WasmModuleDescriptor> previous;
	for (const auto& descriptor : localReloadModules) {
		if (selection == WasmEnvironment::All || descriptor.environment == selection)
			previous.push_back(descriptor);
	}
	std::stable_sort(previous.begin(), previous.end(), DescriptorLess);
	if (previous.empty()) {
		error = "no local Wasm modules match this reload";
		return false;
	}
	// Read and validate every replacement before tearing down any working UI.
	auto replacements = previous;
	for (auto& descriptor : replacements) {
		if (!provider(descriptor, descriptor.bytes, error))
			return false;
		const auto validation = recoil::wasm::core::ValidateModule(descriptor.bytes,
			descriptor.environment, descriptor.interfaceVersion, runtime->Config());
		if (!validation.valid) {
			error = descriptor.name + ": " + validation.error;
			return false;
		}
	}
	for (const auto& descriptor : previous)
		UnloadModule(descriptor.name);
	for (const auto& descriptor : replacements) {
		if (LoadModule(descriptor, error))
			continue;
		const std::string reloadError = error;
		for (const auto& loaded : replacements)
			UnloadModule(loaded.name);
		bool restored = true;
		for (const auto& old : previous) {
			std::string restoreError;
			if (!LoadModule(old, restoreError)) {
				restored = false;
				LOG_L(L_ERROR, "[ReloadWasmModules] Could not restore %s: %s", old.name.c_str(), restoreError.c_str());
			}
		}
		error = (restored ? "replacement failed; restored previous binaries: " :
			"replacement failed; could not restore every previous module: ") + reloadError;
		return false;
	}
	LOG_L(L_NOTICE, "[ReloadWasmModules] Reloaded " _STPF_ " local module(s); guest state reinitialized", replacements.size());
	return true;
}

void WasmInterfaceSystem::Update()
{
	ProcessDeferredRmlCleanup();
	if (WasmCoreHost::PendingFaults() == 0)
		return;
	RemoveFaultedModules();
}

std::vector<WasmInterfaceSystem::ModuleFaultReport> WasmInterfaceSystem::TakeFaultReports()
{
	return std::exchange(faultReports, {});
}

void WasmInterfaceSystem::ShutdownAndClearModule(CoreModuleRecord& module)
{
	if (module.host == nullptr)
		return;

	if (!WasmCoreHost::ModuleFaulted(module.descriptor.name)) {
		ShutdownQuery query = {};
		std::string error;
		if (!WasmCoreHost::DispatchModule(module.host, CoreCallinOf("Shutdown"),
				&query, nullptr, error) && !error.empty()) {
			LOG_L(L_WARNING, "Core Wasm module %s shutdown failed: %s",
				module.descriptor.name.c_str(), error.c_str());
		}
	}

	NativeRmlUi::ClearOwnerContexts(module.host, RemoveRmlContext);
}

void WasmInterfaceSystem::ProcessDeferredRmlCleanup()
{
	for (void* owner : deferredRmlOwners)
		NativeRmlUi::ClearOwnerContexts(owner, RemoveRmlContext);
	deferredRmlOwners.clear();
}

void WasmInterfaceSystem::Tick(std::uint32_t frame)
{
	if (WasmCoreHost::PendingFaults() != 0 && SimRenderBridge::IsSimThread())
		RemoveFaultedSyncedBackends();
	// A host the unit script engine drives is ticked there, before piece animations are
	// integrated; ticking it here too ran every CUS script twice a frame.
	const auto& modules = SimRenderBridge::IsSimThread() ? simModules : coreModules;
	for (const CoreModuleRecord& module : modules) {
		if (module.host != nullptr &&
			(unitScriptEngine == nullptr || !unitScriptEngine->HasCusBackend(module.host)))
			module.host->Tick(frame);
	}
}

bool WasmInterfaceSystem::DispatchSyncedMessage(std::string_view message, std::string& error)
{
	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::QueueDeferredSyncedMessage(message);
		return true;
	}
	if (message.size() > std::numeric_limits<std::uint32_t>::max()) {
		error = "synced Wasm message exceeds the 32-bit length limit";
		return false;
	}
	RecvFromSyncedQuery query{message.data(), static_cast<std::uint32_t>(message.size())};
	bool handled = false;
	return DispatchOwnCoreCallin(CoreCallinOf("RecvFromSynced"), &query, false,
		nullptr, handled, error);
}

std::size_t WasmInterfaceSystem::ModuleCount() const
{
	return coreModules.size();
}

bool WasmInterfaceSystem::HasModules(WasmEnvironment environment) const
{
	return HasCoreModules(environment);
}

std::vector<std::string> WasmInterfaceSystem::SyncedConfiguration() const
{
	std::vector<std::pair<int, std::string>> ordered;
	const auto& modules = SimRenderBridge::IsSimThread() ? simModules : coreModules;
	for (const CoreModuleRecord& module : modules) {
		if (!WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced)
			continue;
		ordered.emplace_back(module.descriptor.order,
			module.descriptor.name + "|" +
			WasmEnvironmentMatrix::Name(module.descriptor.environment) + "|" +
			std::to_string(module.descriptor.order) + "|" + module.descriptor.archive + "|" +
			module.identity.sha512 + "|" + runtime->ConfigurationIdentity() + "|interface=" +
			module.descriptor.interfaceVersion + "|abi=core-v1");
	}
	std::sort(ordered.begin(), ordered.end());
	std::vector<std::string> result;
	result.reserve(ordered.size());
	for (auto& entry : ordered)
		result.push_back(std::move(entry.second));
	return result;
}
