/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SaveFileWriter.h"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <system_error>
#include <zlib.h>

#include "System/Log/ILog.h"

namespace SaveFileWriter {

const GzCalls& ZlibCalls()
{
	static const GzCalls calls = {
		[](const char* path, const char* mode) -> void* { return gzopen(path, mode); },
		[](void* file, const void* data, unsigned size) { return gzwrite(static_cast<gzFile>(file), data, size); },
		[](void* file) { return gzflush(static_cast<gzFile>(file), Z_FINISH); },
		[](void* file) { return gzclose(static_cast<gzFile>(file)); },
	};
	return calls;
}

std::string PartPath(const std::string& finalPath)
{
	return finalPath + ".part";
}

void* Open(const std::string& finalPath, const GzCalls& calls)
{
	return calls.open(PartPath(finalPath).c_str(), "wb5");
}

bool Finish(void* file, const std::string& data, const std::string& finalPath, const GzCalls& calls)
{
	const std::string part = PartPath(finalPath);
	bool written = true;
	// gzwrite takes an unsigned size and answers an int: at most 1 GiB a call
	constexpr size_t CHUNK = size_t(1) << 30;
	for (size_t at = 0; written && at < data.size(); at += CHUNK) {
		const unsigned size = static_cast<unsigned>(std::min(CHUNK, data.size() - at));
		written = (calls.write(file, data.data() + at, size) == static_cast<int>(size));
	}
	const bool flushed = written && (calls.flush(file) == Z_OK);
	// closed whatever happened before: the handle is released either way
	const bool closed = (calls.close(file) == Z_OK);
	std::error_code error;
	if (!(written && flushed && closed)) {
		LOG_L(L_ERROR, "[SaveFileWriter::%s] could not write \"%s\" (%s failed); no save written",
			__func__, part.c_str(), !written ? "write" : (!flushed ? "flush" : "close"));
		std::filesystem::remove(part, error);
		return false;
	}
	std::filesystem::rename(part, finalPath, error);
	if (error) {
		LOG_L(L_ERROR, "[SaveFileWriter::%s] could not rename \"%s\" to \"%s\": %s; no save written",
			__func__, part.c_str(), finalPath.c_str(), error.message().c_str());
		std::error_code ignored;
		std::filesystem::remove(part, ignored);
		return false;
	}
	LOG("[SaveFileWriter::%s] saved game to \"%s\"", __func__, finalPath.c_str());
	return true;
}

}
