/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SAVE_FILE_WRITER_H
#define SAVE_FILE_WRITER_H

#include <string>

namespace SaveFileWriter {
	// The gzip calls a save makes (zlib's by default; a test substitutes failing or slow ones).
	struct GzCalls {
		// create `path`, which must not exist (exclusively: O_EXCL), for writing; null on failure
		void* (*open)(const char* path, const char* mode);
		// bytes written, 0 on an error (gzwrite)
		int (*write)(void* file, const void* data, unsigned size);
		int (*flush)(void* file); // Z_OK
		int (*close)(void* file); // Z_OK
	};
	const GzCalls& ZlibCalls();

	// One save being written: its own partial file beside `finalPath`, which no other job
	// shares (created exclusively under a name of its own), and whether it may replace a
	// file at `finalPath` (the request's overwrite, `/save <name> -y`).
	struct Job {
		void* file = nullptr;
		std::string part;
		std::string finalPath;
		bool overwrite = false;
	};

	// Open a job's partial file; `file` null on failure (nothing created).
	Job Open(const std::string& finalPath, bool overwrite, const GzCalls& calls = ZlibCalls());

	// Write `data` to the job's file, then flush and close it; only when every call succeeded
	// is the partial file published at `finalPath`: replacing a file there only with
	// `overwrite`, else failing if one appeared meanwhile (another save's, published first).
	// The publish is atomic: a reader that sees `finalPath` sees a complete save. On any
	// failure the job's own partial file is removed and `finalPath` left as it was. False,
	// with the error logged, on failure.
	bool Finish(const Job& job, const std::string& data, const GzCalls& calls = ZlibCalls());

	// Move `from` to `to` atomically, failing if `to` exists (renameat2 RENAME_NOREPLACE, or
	// link and unlink, or on Windows a rename, which never replaces); errno-style text on failure.
	bool PublishNoReplace(const std::string& from, const std::string& to, std::string& error);
}

#endif
