/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _CRASH_HANDLER_H_
#define _CRASH_HANDLER_H_

#include <string.h>
#include <memory>
#include <span>
#include "Threading.h"
#include "System/Log/Level.h"

namespace CrashHandler {
	void Install();
	void Remove();

	void Stacktrace(Threading::NativeThreadHandle thread, const std::string& threadName, const int logLevel = LOG_LEVEL_ERROR);
	void PrepareStacktrace(const int logLevel = LOG_LEVEL_ERROR);
	void CleanupStacktrace(const int logLevel = LOG_LEVEL_ERROR);
	
#ifndef _WIN32
	struct TracedThread {
		std::shared_ptr<Threading::ThreadControls> controls;
		const char* name;
	};

	/*
	 * Logs the stacks of other threads, for the Watchdog. They may be running; one that has ended is skipped.
	 */
	void ThreadStacktraces(std::span<const TracedThread> threads);
#else
	bool InitImageHlpDll();
#endif

	void OutputStacktrace();
}

#endif // _CRASH_HANDLER_H_
