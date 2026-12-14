/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SaveFileWriter.h"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <system_error>
#include <zlib.h>

#ifdef _WIN32
#include <io.h>
#include <process.h>
#else
#include <unistd.h>
#ifdef __linux__
#include <sys/syscall.h>
#include <linux/fs.h>
#endif
#endif

#include "System/Log/ILog.h"

namespace SaveFileWriter {

namespace {
	void* OpenExclusive(const char* path, const char* mode)
	{
#ifdef _WIN32
		const int fd = _open(path, _O_WRONLY | _O_CREAT | _O_EXCL | _O_BINARY, 0644);
#else
		const int fd = ::open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
#endif
		if (fd < 0)
			return nullptr;
		gzFile file = gzdopen(fd, mode);
		if (file == nullptr) {
#ifdef _WIN32
			_close(fd);
			_unlink(path);
#else
			::close(fd);
			::unlink(path);
#endif
		}
		return file;
	}

	int ProcessID()
	{
#ifdef _WIN32
		return _getpid();
#else
		return static_cast<int>(::getpid());
#endif
	}
}

const GzCalls& ZlibCalls()
{
	static const GzCalls calls = {
		OpenExclusive,
		[](void* file, const void* data, unsigned size) { return gzwrite(static_cast<gzFile>(file), data, size); },
		[](void* file) { return gzflush(static_cast<gzFile>(file), Z_FINISH); },
		[](void* file) { return gzclose(static_cast<gzFile>(file)); },
	};
	return calls;
}

Job Open(const std::string& finalPath, bool overwrite, const GzCalls& calls)
{
	// a name of this job's own (process and a counter), created exclusively: a name left by
	// a crashed run, or taken by another process, is passed over
	static std::atomic<unsigned> counter{0};
	Job job{nullptr, {}, finalPath, overwrite};
	for (int attempt = 0; attempt < 16 && job.file == nullptr; ++attempt) {
		job.part = finalPath + "." + std::to_string(ProcessID()) + "-" + std::to_string(counter++) + ".part";
		job.file = calls.open(job.part.c_str(), "wb5");
		if (job.file == nullptr && errno != EEXIST)
			break;
	}
	if (job.file == nullptr)
		job.part.clear();
	return job;
}

bool PublishNoReplace(const std::string& from, const std::string& to, std::string& error)
{
#ifdef _WIN32
	// MoveFile semantics: a rename onto an existing file fails
	if (std::rename(from.c_str(), to.c_str()) == 0)
		return true;
	error = std::strerror(errno);
	return false;
#else
#if defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
	if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(), RENAME_NOREPLACE) == 0)
		return true;
	if (errno != EINVAL && errno != ENOSYS) {
		error = std::strerror(errno);
		return false;
	}
	// a filesystem without RENAME_NOREPLACE: link and unlink, which never replaces either
#endif
	if (::link(from.c_str(), to.c_str()) == 0) {
		::unlink(from.c_str());
		return true;
	}
	if (errno != EPERM && errno != EOPNOTSUPP && errno != ENOTSUP && errno != ENOSYS) {
		error = std::strerror(errno);
		return false;
	}
	// nor hard links (FAT, some network mounts): a rename where the name is free, which only
	// a save landing in between these two steps could replace
	if (::access(to.c_str(), F_OK) == 0 || errno != ENOENT) {
		error = std::strerror(EEXIST);
		return false;
	}
	if (std::rename(from.c_str(), to.c_str()) != 0) {
		error = std::strerror(errno);
		return false;
	}
	return true;
#endif
}

bool Finish(const Job& job, const std::string& data, const GzCalls& calls)
{
	bool written = true;
	// gzwrite takes an unsigned size and answers an int: at most 1 GiB a call
	constexpr size_t CHUNK = size_t(1) << 30;
	for (size_t at = 0; written && at < data.size(); at += CHUNK) {
		const unsigned size = static_cast<unsigned>(std::min(CHUNK, data.size() - at));
		written = (calls.write(job.file, data.data() + at, size) == static_cast<int>(size));
	}
	const bool flushed = written && (calls.flush(job.file) == Z_OK);
	// closed whatever happened before: the handle is released either way
	const bool closed = (calls.close(job.file) == Z_OK);
	std::error_code ignored;
	if (!(written && flushed && closed)) {
		LOG_L(L_ERROR, "[SaveFileWriter::%s] could not write \"%s\" (%s failed); no save written",
			__func__, job.part.c_str(), !written ? "write" : (!flushed ? "flush" : "close"));
		std::filesystem::remove(job.part, ignored);
		return false;
	}
	std::string error;
	bool published = false;
	if (job.overwrite) {
		std::error_code renamed;
		std::filesystem::rename(job.part, job.finalPath, renamed);
		published = !renamed;
		error = renamed.message();
	} else {
		published = PublishNoReplace(job.part, job.finalPath, error);
	}
	if (!published) {
		LOG_L(L_ERROR, "[SaveFileWriter::%s] could not publish \"%s\" as \"%s\": %s; no save written",
			__func__, job.part.c_str(), job.finalPath.c_str(), error.c_str());
		std::filesystem::remove(job.part, ignored);
		return false;
	}
	LOG("[SaveFileWriter::%s] saved game to \"%s\"", __func__, job.finalPath.c_str());
	return true;
}

}
