/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SIGNAL_H
#define SIGNAL_H


#include <mutex>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <algorithm>

#include "System/Misc/SpringTime.h" // files that include ThreadPool.h rely on what this brings


// Sleeps threads until there is work, without polling. A thread takes a ticket, looks for work, and
// waits with the ticket when it finds none; work announced after the ticket was taken ends the wait
// at once, so none is missed:
//   const auto ticket = signal.ticket(); if (!FindWork()) signal.wait(ticket);
// The announcer publishes the work first, then calls notify with how many threads it is for.
class mac_signal {
public:
	mac_signal() noexcept = default;

	mac_signal(const mac_signal&) = delete;
	mac_signal& operator=(const mac_signal&) = delete;

	std::uint32_t ticket() { return count.load(); }
	void wait(std::uint32_t ticket);
	void notify(int threads);

protected:
	std::mutex mtx;
	std::condition_variable cv;
	std::atomic<std::uint32_t> count{0};
};

#endif // SIGNAL_H
