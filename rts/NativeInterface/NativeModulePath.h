/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <vector>
#include <string>

struct NativeModuleSource {
	std::string path;
	bool isVfsFile = false;
	std::uint32_t allowedEnvironments = ~0u;
};

/// Resolve the selected game's native module, or an explicit development override.
std::vector<NativeModuleSource> ResolveNativeModuleSources();

// The synced choice comes from the host's start script and the recorded demo.
// The unsynced choice belongs to the local client's configuration.
bool HasSelectableGameModules();
bool UsesNativeGameModules();
bool UseNativeUnsyncedModules();
bool PreferNativeStandaloneModules();
std::uint32_t GameWasmEnvironmentMask();
