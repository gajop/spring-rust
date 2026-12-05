/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "NativeModulePath.h"

#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <string_view>

#include "Game/GameSetup.h"
#include "Sim/Misc/ModInfo.h"
#include "System/Config/ConfigHandler.h"
#include "WasmInterface/runtime/WasmEnvironment.h"
#include "System/Log/ILog.h"
#include "System/Platform/SharedLib.h"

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
		return backend != options.end() && backend->second == "native";
	}
}

bool UseNativeUnsyncedModules()
{
	const auto preference = configHandler->GetString("UnsyncedModuleBackend");
	return preference == "native" ||
		(preference == "auto" && modInfo.nativeSyncedModule.empty() && modInfo.nativeUnsyncedModules.empty());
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

NativeModuleSelection SelectGameModules()
{
	NativeModuleSelection selection;
	selection.selectable = !modInfo.nativeSyncedModule.empty() || !modInfo.nativeUnsyncedModules.empty();
	selection.nativeSynced = UseNativeSyncedModules();
	if (const char* overridePath = NativeModuleOverride()) {
		if (gameSetup->allowNativeOverride && !selection.selectable && !selection.nativeSynced) {
			selection.sources.push_back({overridePath, false});
			return selection;
		}
		LOG("Ignoring SPRING_NATIVE_MODULE outside a legacy offline development match");
	}

	const auto append = [&selection](std::string_view paths, std::uint32_t environments) {
		while (!paths.empty()) {
			const auto comma = paths.find(',');
			const fs::path moduleStem(paths.substr(0, comma));
			const fs::path normalized = moduleStem.lexically_normal();
			if (moduleStem.is_absolute() || normalized.empty() || *normalized.begin() == "..") {
				LOG_L(L_ERROR, "Native modules must use VFS paths relative to their archive: %s",
					moduleStem.string().c_str());
				return false;
			}
			selection.sources.push_back({PlatformLibraryPath(normalized.generic_string()), true, environments});
			if (comma == std::string_view::npos)
				break;
			paths.remove_prefix(comma + 1);
		}
		return true;
	};
	if (selection.selectable || selection.nativeSynced) {
		if (selection.nativeSynced &&
			(modInfo.nativeSyncedModule.empty() || modInfo.nativeSyncedModule.find(',') != std::string::npos)) {
			LOG_L(L_ERROR, "A native synced match requires exactly one declared native rules library");
			selection.valid = false;
		}
		selection.valid = selection.valid && (!selection.nativeSynced || append(modInfo.nativeSyncedModule, SYNCED));
		if (UseNativeUnsyncedModules())
			append(modInfo.nativeUnsyncedModules, UNSYNCED);
	} else {
		selection.valid = append(modInfo.nativeModule, ~0u);
	}
	return selection;
}

std::shared_ptr<SharedLib> LoadNativeModuleImage(
	std::span<const char> bytes, std::string_view extension, [[maybe_unused]] bool reuseImage)
{
#ifdef __GLIBC__
	// glibc retains images with registered TLS destructors after dlclose. Only
	// retain one image when the module promises it can start again after shutdown,
	// including resets of any state outside its module instance.
	if (reuseImage) {
		static std::mutex mutex;
		static std::map<sha512::raw_digest, std::shared_ptr<SharedLib>> images;
		sha512::raw_digest digest;
		sha512::calc_digest(reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), digest.data());
		const std::lock_guard lock(mutex);
		if (const auto image = images.find(digest); image != images.end())
			return image->second;
		auto library = SharedLib::InstantiateTemporary(bytes, extension);
		if (library != nullptr && library->FindAddress("NativeModuleImageReusable") != nullptr)
			images.emplace(digest, library);
		return library;
	}
#endif
	return SharedLib::InstantiateTemporary(bytes, extension);
}
