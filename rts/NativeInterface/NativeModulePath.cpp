/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "NativeModulePath.h"

#include <cstdlib>
#include <filesystem>
#include <string_view>

#include "Game/GameSetup.h"
#include "Sim/Misc/ModInfo.h"
#include "System/Config/ConfigHandler.h"
#include "WasmInterface/runtime/WasmEnvironment.h"
#include "System/Log/ILog.h"

namespace fs = std::filesystem;

CONFIG(std::string, UnsyncedModuleBackend).defaultValue("auto")
	.description("Local module backend: wasm, native, or auto for legacy content.");

CONFIG(std::string, SyncedModuleBackend).defaultValue("wasm")
	.description("Menu preference for the synced module backend proposed by the host.");

namespace {
	constexpr auto SYNCED = WasmEnvironmentMatrix::ApiMask(WasmEnvironment::RulesSynced);
	constexpr auto UNSYNCED = WasmEnvironmentMatrix::ApiMask(WasmEnvironment::RulesUnsynced) |
		WasmEnvironmentMatrix::ApiMask(WasmEnvironment::UI);

	const char* NativeModuleOverride()
	{
		const char* path = std::getenv("SPRING_NATIVE_MODULE");
		return (path != nullptr && path[0] != '\0') ? path : nullptr;
	}

	bool UseNativeSyncedModules()
	{
		const auto& options = CGameSetup::GetModOptions();
		const auto backend = options.find("syncedmodulebackend");
		return !modInfo.nativeSyncedModule.empty() && backend != options.end() &&
			backend->second == "native";
	}
}

bool HasSelectableGameModules()
{
	return !modInfo.nativeSyncedModule.empty() || !modInfo.nativeUnsyncedModules.empty();
}

bool UseNativeUnsyncedModules()
{
	if (HasSelectableGameModules())
		return !modInfo.nativeUnsyncedModules.empty() &&
			configHandler->GetString("UnsyncedModuleBackend") == "native";
	return PreferNativeStandaloneModules();
}

bool PreferNativeStandaloneModules()
{
	return configHandler->GetString("UnsyncedModuleBackend") != "wasm";
}

bool UsesNativeGameModules()
{
	return NativeModuleOverride() != nullptr || !modInfo.nativeModule.empty() || UseNativeSyncedModules() ||
		(!modInfo.nativeUnsyncedModules.empty() && UseNativeUnsyncedModules());
}

std::uint32_t GameWasmEnvironmentMask()
{
	std::uint32_t mask = ~0u;
	if (UseNativeSyncedModules())
		mask &= ~SYNCED;
	if (!modInfo.nativeUnsyncedModules.empty() && UseNativeUnsyncedModules())
		mask &= ~UNSYNCED;
	return mask;
}

namespace {
	std::string PlatformLibraryPath(const std::string& pathStem)
	{
		fs::path path(pathStem);
		if (path.has_extension())
			return path.generic_string();

		std::string filename = path.filename().string();

	#if defined(_WIN32)
		filename += ".dll";
	#elif defined(__APPLE__)
		filename = "lib" + filename + ".dylib";
	#else
		filename = "lib" + filename + ".so";
	#endif

		return (path.parent_path() / filename).generic_string();
	}
}

std::vector<NativeModuleSource> ResolveNativeModuleSources()
{
	if (const char* overridePath = NativeModuleOverride())
		return {{overridePath, false}};

	std::vector<NativeModuleSource> sources;
	const auto append = [&sources](std::string_view paths, std::uint32_t environments) {
		while (!paths.empty()) {
			const auto comma = paths.find(',');
			const fs::path moduleStem(paths.substr(0, comma));
			const fs::path normalized = moduleStem.lexically_normal();
			if (moduleStem.is_absolute() || normalized.empty() || *normalized.begin() == "..") {
				LOG_L(L_ERROR, "Native modules must use VFS paths relative to their archive: %s",
					moduleStem.string().c_str());
				return false;
			}
			sources.push_back({PlatformLibraryPath(normalized.generic_string()), true, environments});
			if (comma == std::string_view::npos)
				break;
			paths.remove_prefix(comma + 1);
		}
		return true;
	};
	if (!append(modInfo.nativeModule, ~0u) ||
		(UseNativeSyncedModules() && !append(modInfo.nativeSyncedModule, SYNCED)) ||
		(UseNativeUnsyncedModules() && !append(modInfo.nativeUnsyncedModules, UNSYNCED)))
		return {};
	return sources;
}
