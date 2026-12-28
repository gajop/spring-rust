/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <functional>
#include <pthread.h>
#include <unistd.h>
#include <csignal>
#include <sys/syscall.h>

#include "System/Log/ILog.h"
#include "System/Platform/Threading.h"
#include "System/Threading/SpringThreading.h"


#define LOG_SECTION_CRASHHANDLER "CrashHandler"


// already registered in CrashHandler.cpp
//LOG_REGISTER_SECTION_GLOBAL(LOG_SECTION_CRASHHANDLER);

// use the specific section for all LOG*() calls in this source file
#ifdef LOG_SECTION_CURRENT
        #undef LOG_SECTION_CURRENT
#endif
#define LOG_SECTION_CURRENT LOG_SECTION_CRASHHANDLER


namespace Threading {


static pid_t gettid()
{
#ifdef __APPLE__
	// its SYS_gettid is another call
	uint64_t id = 0;
	pthread_threadid_np(nullptr, &id);
	return static_cast<pid_t>(id);
#else
	// older glibc has no wrapper
	return syscall(SYS_gettid);
#endif
}

/**
 * Signals a thread; signal 0 only asks whether it is still there.
 * @return 0 or an error, ESRCH for a thread that has ended
 */
static int SignalThread(const ThreadControls& ctls, int signum)
{
#ifdef __linux__
	// by the kernel's id: the C library gives the pthread_t of a thread that ended to the next one
	return (syscall(SYS_tgkill, getpid(), ctls.thread_id, signum) == 0) ? 0 : errno;
#else
	return pthread_kill(ctls.handle, signum);
#endif
}


// The one capture under way. Static, since a thread may answer after its caller has given up.
static struct StackCapture {
	static constexpr pid_t NONE = 0;
	static constexpr pid_t ANSWERING = -1;
	static constexpr pid_t ANSWERED = -2;

	// or the id of the thread asked for its stack
	std::atomic<pid_t> state = {NONE};

	ThreadControls::StackWalker walker = nullptr;
	std::array<void*, 128> frames;
	int numFrames = 0;
} capture;

static spring::mutex captureMutex;


static void ThreadSIGUSR1Handler(int signum, siginfo_t* info, void* pCtx)
{
	const int interruptedErrno = errno;
	pid_t asked = gettid();

	// a signal can also come late, after the request was withdrawn
	if (capture.state.compare_exchange_strong(asked, capture.ANSWERING)) {
		capture.numFrames = capture.walker(capture.frames.data(), capture.frames.size());
		capture.state = capture.ANSWERED;
	}

	errno = interruptedErrno;
}


static bool SetThreadSignalHandler()
{
	// Installing new ThreadControls object, so install signal handler also
	int err = 0;
	sigset_t sigSet;
	sigemptyset(&sigSet);
	sigaddset(&sigSet, SIGUSR1);

	err = pthread_sigmask(SIG_UNBLOCK, &sigSet, nullptr);

	if (err != 0) {
		LOG_L(L_FATAL, "[%s] error while setting new pthread's signal mask: %s", __func__, strerror(err));
		return false;
	}

	struct sigaction sa;
	memset(&sa, 0, sizeof(struct sigaction));
	sa.sa_sigaction = ThreadSIGUSR1Handler;
	sa.sa_flags |= SA_SIGINFO;

	if (sigaction(SIGUSR1, &sa, nullptr)) {
		LOG_L(L_FATAL, "[%s] error while installing pthread SIGUSR1 handler", __func__);
		return false;
	}

	return true;
}


void SetupCurrentThreadControls(std::shared_ptr<ThreadControls>& threadCtls)
{
	assert(!Threading::IsWatchDogThread());

	#ifndef _WIN32
	if (threadCtls.get() != nullptr) {
		// old shared_ptr will be deleted by the reset below
		LOG_L(L_WARNING, "[%s] thread already has ThreadControls installed", __func__);
	} else {
		// new ThreadControls object, so install SIGUSR1 signal handler also
		if (!SetThreadSignalHandler())
			return;
	}

	{
		threadCtls.reset(new Threading::ThreadControls());

		threadCtls->handle = GetCurrentThread();
		threadCtls->thread_id = gettid();
	}
	#endif
}


/**
 * @brief ThreadStart Entry point for wrapped pthread. Allows us to register signal handlers specific to that thread, for CaptureStack.
 * @param ptr Points to a platform-specific ThreadControls object.
 */
void ThreadStart(
	std::function<void()> taskFunc,
	std::shared_ptr<ThreadControls>* threadCtls,
	ThreadControls* tempCtls
) {
	// install the SIGUSR1 handler
	SetupCurrentThreadControls(localThreadControls);

	if (threadCtls != nullptr)
		*threadCtls = localThreadControls;

	{
		// Taken once the parent waits.
		tempCtls->mutInitialized.lock();

		LOG_L(L_DEBUG, "[%s] new thread handle %.4lx", __func__, localThreadControls->handle);

		// We are fully initialized, so notify the condition variable. The
		// thread's parent will unblock in whatever function created this
		// thread.
		tempCtls->condInitialized.notify_all();

		tempCtls->mutInitialized.unlock();
	}

	// Run the task function...
	taskFunc();
}



ThreadControls::Capture ThreadControls::CaptureStack(StackWalker walker, void** frames, int maxFrames, int& numFrames) const
{
	constexpr auto pollInterval = std::chrono::milliseconds(1);
	// a thread that waits for the disk or for a processor of a busy machine takes the signal late
	constexpr auto maxWait = std::chrono::seconds(5);

	std::lock_guard<spring::mutex> lock(captureMutex);

	// an earlier thread still is where its caller gave up on it
	if (capture.state == capture.ANSWERING)
		return Capture::NoAnswer;

	capture.walker = walker;
	capture.state = thread_id;

	int err = SignalThread(*this, SIGUSR1);

	for (const auto start = std::chrono::steady_clock::now(); err == 0 && capture.state != capture.ANSWERED; err = SignalThread(*this, 0)) {
		if (std::chrono::steady_clock::now() - start > maxWait)
			break;

		spring::this_thread::sleep_for(pollInterval);
	}

	if (capture.state != capture.ANSWERED) {
		// fails when the thread is at it by now, and then sets the state itself
		pid_t asked = thread_id;
		capture.state.compare_exchange_strong(asked, capture.NONE);

		return (err == ESRCH) ? Capture::ThreadEnded : Capture::NoAnswer;
	}

	numFrames = std::min(capture.numFrames, maxFrames);
	std::copy_n(capture.frames.begin(), numFrames, frames);
	return Capture::Done;
}

}
