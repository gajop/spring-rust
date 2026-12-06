/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <fstream>
#include <memory>
#include <random>

#if defined BUILDING_AI
#include "System/StringUtil.h"
#else // defined BUILDING_AI
#include "System/Log/ILog.h"
#endif // defined BUILDING_AI

// OS dependent stuff
#ifdef _WIN32
	#include "Win/DllLib.h"
	#define SL_IMPL_CLS DllLib
	#define SL_IMPL_EXT "dll"
#else // _WIN32
	#include "Linux/SoLib.h"
	#define SL_IMPL_CLS SoLib
	#if defined __APPLE__
		#define SL_IMPL_EXT "dylib"
	#else // defined __APPLE__
		#define SL_IMPL_EXT "so"
	#endif // defined __APPLE__
#endif // _WIN32

/**
 * Used to create a platform-specific shared library handler.
 */
SharedLib* SharedLib::Instantiate(const char* fileName)
{
	SharedLib* lib = nullptr;

	lib = new SL_IMPL_CLS(fileName);

	if (lib == nullptr || lib->LoadFailed()) {
		// loading failed
		delete lib;
		lib = nullptr;
	}

	return lib;
}

/**
 * Used to create a platform-specific shared library handler.
 */
SharedLib* SharedLib::Instantiate(const std::string& fileName)
{
	return Instantiate(fileName.c_str());
}

std::shared_ptr<SharedLib> SharedLib::InstantiateTemporary(
	std::span<const char> bytes, std::string_view extension)
{
	namespace fs = std::filesystem;
	struct TemporaryDirectory {
		fs::path path;
		~TemporaryDirectory()
		{
			if (!path.empty()) {
				std::error_code error;
				fs::remove_all(path, error);
			}
		}
	} temporary;

	try {
		const auto root = fs::temp_directory_path();
		std::random_device random;
		for (unsigned attempt = 0; attempt < 10 && temporary.path.empty(); ++attempt) {
			auto directory = root / ("recoil-module-" + std::to_string(random()) + "-" + std::to_string(random()));
			if (fs::create_directory(directory))
				temporary.path = std::move(directory);
		}
		if (temporary.path.empty()) {
			reportError("Could not create a temporary library directory");
			return nullptr;
		}

		const auto path = temporary.path / ("module" + std::string(extension));
		std::ofstream output(path, std::ios::binary | std::ios::trunc);
		output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
		output.close();
		if (!output) {
			reportError("Could not write the temporary library copy");
			return nullptr;
		}

		auto library = std::make_shared<SL_IMPL_CLS>(path.c_str());
		if (library->LoadFailed())
			return nullptr;
#ifdef _WIN32
		// Windows holds the file open until FreeLibrary.
		library->temporaryPath.swap(temporary.path);
#endif
		return library;
	} catch (const std::exception& error) {
		reportError(error.what());
		return nullptr;
	}
}

const char* SharedLib::GetLibExtension() 
{
	return SL_IMPL_EXT;
}

void SharedLib::reportError(const char* errorMsg, const char* fileName, int lineNumber, const char* function) {

#if defined BUILDING_AI
	// when used by an AI Interface eg, we define a macro, eg. this:
	// EXTERNAL_LOGGER(msg) printf(msg);
	// so we can log SharedLib errors/failures in our AI if we want so.
	// see the C AI Interface for an example
	// Note: the msg passed to the macro is of type: const char*
	#if defined EXTERNAL_LOGGER
		const int MAX_MSG_LENGTH = 511;
		char s_msg[MAX_MSG_LENGTH + 1];
		SNPRINTF(s_msg, MAX_MSG_LENGTH, "%s:%d: %s: %s", fileName, lineNumber, function, errorMsg);
		EXTERNAL_LOGGER(s_msg)
	#else // defined EXTERNAL_LOGGER
		// DO NOTHING
	#endif // defined EXTERNAL_LOGGER
#else // defined BUILDING_AI
	LOG_L(L_ERROR, "%s:%d: %s: %s", fileName, lineNumber, function, errorMsg);
#endif // defined BUILDING_AI
}

SharedLib::~SharedLib()
{
#ifdef _WIN32
	// The derived destructor closes the DLL before Windows allows deletion.
	if (!temporaryPath.empty()) {
		std::error_code error;
		std::filesystem::remove_all(temporaryPath, error);
	}
#endif
}

#undef SL_IMPL_CLS
#undef SL_IMPL_EXT
