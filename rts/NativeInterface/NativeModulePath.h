/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <vector>
#include <string>

struct NativeModuleSource {
	std::string path;
	bool isVfsFile = false;
};

/// Resolve the selected game's native module, or an explicit development override.
std::vector<NativeModuleSource> ResolveNativeModuleSources();
