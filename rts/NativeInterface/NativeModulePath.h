/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <vector>
#include <string>

struct NativeModuleSource {
	std::string path;
	bool isVfsFile = false;
	std::uint32_t allowedEnvironments = ~0u;
};

struct NativeModuleSelection {
	std::vector<NativeModuleSource> sources;
	bool selectable = false;
	bool nativeSynced = false;
	bool valid = true;
};

/// Snapshot the host's synced choice and the local rendering choice at admission.
NativeModuleSelection SelectGameModules();
bool UseNativeUnsyncedModules();

class SharedLib;
std::shared_ptr<SharedLib> LoadNativeModuleImage(
	std::span<const char> bytes, std::string_view extension, bool reuseImage);
