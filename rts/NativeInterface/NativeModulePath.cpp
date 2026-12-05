/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "NativeModulePath.h"

#include <cstdlib>
#include <filesystem>
#include <string_view>

#include "Sim/Misc/ModInfo.h"
#include "System/Log/ILog.h"

namespace fs = std::filesystem;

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
	const char* overridePath = std::getenv("SPRING_NATIVE_MODULE");
	if (overridePath != nullptr && overridePath[0] != '\0')
		return {{overridePath, false}};

	std::vector<NativeModuleSource> sources;
	std::string_view paths = modInfo.nativeModule;
	while (!paths.empty()) {
		const auto comma = paths.find(',');
		const fs::path moduleStem(paths.substr(0, comma));
		const fs::path normalized = moduleStem.lexically_normal();
		if (moduleStem.is_absolute() || normalized.empty() || *normalized.begin() == "..") {
			LOG_L(L_ERROR, "Game nativeModule must be a relative VFS path inside its archive: %s",
				moduleStem.string().c_str());
			return {};
		}

		sources.push_back({PlatformLibraryPath(normalized.generic_string()), true});
		if (comma == std::string_view::npos)
			break;
		paths.remove_prefix(comma + 1);
	}
	return sources;
}
