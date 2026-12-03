/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <string_view>

namespace WasmJobSnapshot {
inline constexpr std::size_t MAX_BYTES = 1024 * 1024;
inline constexpr std::size_t PAGES = (MAX_BYTES + 4 + 65535) / 65536;
inline constexpr std::string_view MODULE = "spring:job-snapshot";
inline constexpr std::string_view LOAD_I32 = "load-i32";
inline constexpr std::string_view COPY_TO = "copy-to";
inline constexpr std::string_view SIZE = "size";
inline constexpr std::string_view ARRAY_I32 = "array-i32";
inline constexpr std::string_view LOAD_IMPORT = "spring:job-snapshot.load-i32";
inline constexpr std::string_view COPY_IMPORT = "spring:job-snapshot.copy-to";
inline constexpr std::string_view SIZE_IMPORT = "spring:job-snapshot.size";
inline constexpr std::string_view ARRAY_IMPORT = "spring:job-snapshot.array-i32";
inline constexpr std::string_view MEMORY_MODULE = "spring:job-memory";
inline constexpr std::string_view PRIVATE = "private";
inline constexpr std::string_view SNAPSHOT = "snapshot";

inline bool IsReaderImport(std::string_view name)
{
	return name == LOAD_IMPORT || name == COPY_IMPORT || name == SIZE_IMPORT || name == ARRAY_IMPORT;
}
}
