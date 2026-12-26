/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef CRITICALSECTION_H
#define CRITICALSECTION_H

#if   defined(_WIN32)

#include <windows.h>
#include <atomic>
#include <cstdint>
#include <algorithm>

#include "System/Misc/SpringTime.h" // files that include ThreadPool.h rely on what this brings


class CriticalSection
{
private:
	typedef CRITICAL_SECTION native_type;

public:
	typedef native_type* native_handle_type;

	CriticalSection() noexcept;
	~CriticalSection();

	CriticalSection(const CriticalSection&) = delete;
	CriticalSection& operator=(const CriticalSection&) = delete;

	void lock();
	bool try_lock() noexcept;
	void unlock();

	native_handle_type native_handle() { return &mtx; }

protected:
	native_type mtx;
};



// Sleeps threads until there is work, without polling. A thread takes a ticket, looks for work, and
// waits with the ticket when it finds none; work announced after the ticket was taken ends the wait
// at once, so none is missed:
//   const auto ticket = signal.ticket(); if (!FindWork()) signal.wait(ticket);
// The announcer publishes the work first, then calls notify with how many threads it is for.
class win_signal {
public:
	win_signal() noexcept = default;

	win_signal(const win_signal&) = delete;
	win_signal& operator=(const win_signal&) = delete;

	std::uint32_t ticket() { return count.load(); }
	void wait(std::uint32_t ticket);
	void notify(int threads);

protected:
	SRWLOCK lock = SRWLOCK_INIT;
	CONDITION_VARIABLE changed = CONDITION_VARIABLE_INIT;
	std::atomic<std::uint32_t> count{0}; // Written under the lock.
	int sleepers = 0; // Under the lock.
};

#endif

#endif // CRITICALSECTION_H
