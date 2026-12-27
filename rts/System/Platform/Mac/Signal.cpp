/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Signal.h"

void mac_signal::wait(std::uint32_t ticket)
{
	std::unique_lock<std::mutex> lk(mtx);
	cv.wait(lk, [&] { return count.load() != ticket; });
}


void mac_signal::notify(int threads)
{
	{
		std::lock_guard<std::mutex> lk(mtx);
		count.fetch_add(1);
	}
	for (int i = 0; i < threads; ++i)
		cv.notify_one();
}

