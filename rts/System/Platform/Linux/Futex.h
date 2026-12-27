/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SPRINGFUTEX_H
#define SPRINGFUTEX_H

#include <cinttypes>
#include <atomic>
#include "System/Misc/SpringTime.h"



class spring_futex
{
private:
	typedef std::uint32_t native_type;

public:
	typedef native_type* native_handle_type;

	spring_futex() noexcept;
	~spring_futex();

	spring_futex(const spring_futex&) = delete;
	spring_futex& operator=(const spring_futex&) = delete;

	void lock();
	bool try_lock() noexcept;
	void unlock();

	native_handle_type native_handle() { return &mtx; }

protected:
	native_type mtx;
};

/*FIXME
class recursive_futex
{
private:
	typedef std::uint32_t native_type;

public:
	typedef native_type* native_handle_type;

	recursive_futex() noexcept;
	~recursive_futex();

	recursive_futex(const recursive_futex&) = delete;
	recursive_futex& operator=(const recursive_futex&) = delete;

	void lock();
	bool try_lock() noexcept;
	void unlock();

	native_handle_type native_handle() { return &mtx; }

protected:
	native_type mtx;
};
*/



// Sleeps threads until there is work, without polling. A thread takes a ticket, looks for work, and
// waits with the ticket when it finds none; work announced after the ticket was taken ends the wait
// at once, so none is missed:
//   const auto ticket = signal.ticket(); if (!FindWork()) signal.wait(ticket);
// The announcer publishes the work first, then calls notify with how many threads it is for.
class linux_signal {
public:
	linux_signal() noexcept = default;

	linux_signal(const linux_signal&) = delete;
	linux_signal& operator=(const linux_signal&) = delete;

	std::uint32_t ticket() { return std::atomic_ref(count).load(); }
	void wait(std::uint32_t ticket);
	void notify(int threads);

protected:
	std::atomic_int sleepers{0};
	// The kernel needs a raw 32-bit word; C++ readers/writers use atomic_ref.
	alignas(std::atomic_ref<std::uint32_t>::required_alignment) std::uint32_t count = 0;
};

#endif // SPRINGFUTEX_H
