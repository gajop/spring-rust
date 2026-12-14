/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SAVE_FILE_WRITER_H
#define SAVE_FILE_WRITER_H

#include <string>

namespace SaveFileWriter {
	// The gzip calls a save makes (zlib's by default; a test substitutes failing or slow ones).
	struct GzCalls {
		void* (*open)(const char* path, const char* mode);
		// bytes written, 0 on an error (gzwrite)
		int (*write)(void* file, const void* data, unsigned size);
		int (*flush)(void* file); // Z_OK
		int (*close)(void* file); // Z_OK
	};
	const GzCalls& ZlibCalls();

	// The partial file a save writes before it is complete.
	std::string PartPath(const std::string& finalPath);

	// Open `PartPath(finalPath)` for a save; null on failure (nothing written).
	void* Open(const std::string& finalPath, const GzCalls& calls = ZlibCalls());

	// Write `data` to the file Open returned, then flush and close it; only when every call
	// succeeded is the partial file renamed to `finalPath` (atomically, replacing a file
	// there: CreateSave already refused one unless asked to overwrite). On any failure the
	// partial file is removed and `finalPath` left as it was. A reader that sees `finalPath`
	// sees a complete save. False, with the error logged, on failure.
	bool Finish(void* file, const std::string& data, const std::string& finalPath,
		const GzCalls& calls = ZlibCalls());
}

#endif
