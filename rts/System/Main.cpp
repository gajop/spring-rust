/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

/**
	\mainpage
	This is the documentation of the Spring RTS Engine.
	https://springrts.com/
*/

#include "System/ExportDefines.h"
#include "System/SpringApp.h"
#include "System/Exceptions.h"
#include "System/FileSystem/FileSystem.h"
#include "System/Platform/errorhandler.h"
#include "System/Platform/Threading.h"
#include "System/Platform/Misc.h"
#include "System/Platform/MessageBox.h"
#include "System/SpringExitCode.h"
#include "System/Platform/LeakSanitizerSuppressions.h"
#include "System/Log/ILog.h"

#include <nowide/args.hpp>

#include <clocale>
#include <cstdlib>
#include <cstdint>
#include <memory>

#ifdef __linux__
	#include <malloc.h>
	#include <sys/prctl.h>
#endif
#if defined(USE_MIMALLOC) && USE_MIMALLOC
	#include <mimalloc.h>
#endif
#ifdef _WIN32
	#include "lib/SOP/SOP.hpp" // NvOptimus
#endif

// https://stackoverflow.com/a/27881472/9819318
EXTERNALIZER_B EXPORT_CLAUSE uint32_t NvOptimusEnablement =                  1; EXTERNALIZER_E //Optimus/NV use discrete GPU hint
EXTERNALIZER_B EXPORT_CLAUSE uint32_t AmdPowerXpressRequestHighPerformance = 1; EXTERNALIZER_E // AMD use discrete GPU hint

int Run(int argc, char* argv[])
{
#ifdef __MINGW32__
	// For the MinGW backtrace() implementation we need to know the stack end.
	{
		extern void* stack_end;
		char here;
		stack_end = (void*) &here;
	}
#endif
	// already the default, but be explicit for locale-dependent functions (atof,strtof,...)
	setlocale(LC_ALL, "C");

	Threading::DetectCores();
	Threading::SetMainThread();

	LOG("%s: thread affinity %x", __func__, Threading::GetAffinity());
	// The data directories and the config are set up while SpringApp is constructed, before
	// the error handlers run; say why it could not start rather than terminate silently.
	std::unique_ptr<SpringApp> app;
	try {
		app = std::make_unique<SpringApp>(argc, argv);
	} catch (const std::exception& e) {
		LOG_L(L_FATAL, "%s", e.what());
		Platform::MsgBox(e.what(), "Recoil could not start", MBF_OK | MBF_EXCL);
		return spring::EXIT_CODE_FAILURE;
	}
	LOG("%s: thread affinity %x", __func__, Threading::GetAffinity());
	return (app->Run());
}


/**
 * Always run on dedicated GPU
 * @return true when restart is required with new env vars
 */
#if !defined(PROFILE) && !defined(HEADLESS)
static bool SetNvOptimusProfile(const std::string& processFileName)
{
#ifdef _WIN32
	if (SOP_CheckProfile("Spring"))
		return false;

	// sic; on Windows execvp spawns a new process which breaks lobby state-tracking by PID
	return (SOP_SetProfile("Spring", processFileName) == SOP_RESULT_CHANGE, false);
#endif
	return false;
}
#endif



/**
 * @brief main
 * @return exit code
 * @param argc argument count
 * @param argv array of argument strings
 *
 * Main entry point function
 */
int main(int argc, char* argv[])
{
#if defined(USE_MIMALLOC) && USE_MIMALLOC
	// Keep 2 MiB transparent huge pages disabled in mimalloc so mi_collect(true)
	// can purge freed 4 KiB pages back to the OS across match reloads instead of
	// pinning whole 2 MiB slices around a few long-lived menu allocations.
	mi_option_set(mi_option_allow_thp, 0);
#ifdef __linux__
	// The option alone comes too late for the memory mimalloc took before main: it has already
	// asked for huge pages there, and the kernel then stops a thread that first touches it to
	// compact memory (drawn frames of 100 ms and more on a fragmented machine). This is what
	// mimalloc does itself when the option is off as it starts.
	prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0);
#endif
#endif
#ifdef __linux__
	// Bound glibc per-thread arenas used by third-party/driver shared libraries so
	// torn-down worker pools do not leave hundreds of MiB stranded in un-trimmed arenas.
	mallopt(M_ARENA_MAX, 2);
#endif
	nowide::args a(argc, argv); // Fix arguments - make them UTF-8

// PROFILE builds exit on execv, HEADLESS does not use the GPU
#if !defined(PROFILE) && !defined(HEADLESS)
#define MAX_ARGS 32

	if (SetNvOptimusProfile(FileSystem::GetFilename(argv[0]))) {
		// prepare for restart
		std::array<std::string, MAX_ARGS> args;

		for (int i = 0, n = std::min(argc, MAX_ARGS); i < n; i++)
			args[i] = argv[i];

		// ExecProc normally does not return; if it does the retval is an error-string
		ErrorMessageBox(Platform::ExecuteProcess(args), "Execv error:", MBF_OK | MBF_EXCL);
	}
#undef MAX_ARGS
#endif

	return (Run(argc, argv));
}



#ifdef _WIN32
int WINAPI WinMain(HINSTANCE hInstanceIn, HINSTANCE hPrevInstance, LPSTR lpCmdLine, int nCmdShow)
{
	return main(__argc, __argv);
}
#endif

