/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmJobThreads.h"

#include <algorithm>
#include <deque>
#include <string>
#include <thread>
#include <vector>

#include "WasmJobProgram.h"
#include "System/Platform/Threading.h"
#include "System/Threading/ThreadPool.h"

namespace {
class ThreadSet {
public:
	~ThreadSet() { Stop(); }

	void Push(const std::shared_ptr<WasmJobThreads::Group>& group, int count)
	{
		int entries = 0;
		{
			std::lock_guard lock(mutex);
			const int wanted = std::max(0, ThreadPool::GetNumThreads() - 1);
			while (int(threads.size()) < wanted) {
				const int index = int(threads.size());
				threads.emplace_back([this, index, current = generation] { Run(index, current); });
			}
			// one entry per thread that can take part, each takes calls until none are left
			entries = std::min(count, int(threads.size()));
			// All entries or none: a group no caller holds must not reach a thread. The threads
			// take entries only under this lock, so none has seen the ones taken back.
			int published = 0;
			try {
				for (; published < entries; ++published)
					queue.push_back(group);
			} catch (...) {
				for (; published > 0; --published)
					queue.pop_back();
				throw;
			}
		}
		if (entries == 1)
			wake.notify_one();
		else if (entries > 1)
			wake.notify_all();
	}

	void Stop()
	{
		std::vector<std::thread> stopping;
		{
			std::lock_guard lock(mutex);
			++generation;
			stopping.swap(threads);
		}
		wake.notify_all();
		// A group's waiter runs whatever calls are still untaken, so none waits on these threads.
		for (auto& thread: stopping)
			thread.join();
		std::lock_guard lock(mutex);
		std::erase_if(queue, [](const auto& group) { return group->Finished(); });
	}

	int Count()
	{
		std::lock_guard lock(mutex);
		return int(threads.size());
	}

	int QueuedUntaken()
	{
		std::lock_guard lock(mutex);
		return int(std::count_if(queue.begin(), queue.end(), [](const auto& group) { return group->Untaken(); }));
	}

private:
	void Run(int index, unsigned started)
	{
		Threading::SetThreadName("wasm-jobs" + std::to_string(index + 1));
		// not the render thread's cores alone, which a thread started from it would inherit
		Threading::SetAffinity(~0u);
		// the pool's numbering, so a reused instance stays with one thread
		WasmJobProgram::SetReuseSlot(index + 1);
		for (;;) {
			std::shared_ptr<WasmJobThreads::Group> group;
			{
				std::unique_lock lock(mutex);
				wake.wait(lock, [this, started] { return generation != started || !queue.empty(); });
				if (generation != started)
					return;
				group = std::move(queue.front());
				queue.pop_front();
			}
			while (group->RunOne());
		}
	}

	std::mutex mutex;
	std::condition_variable wake;
	std::deque<std::shared_ptr<WasmJobThreads::Group>> queue;
	std::vector<std::thread> threads;
	// Stop starts a new one: the threads of earlier ones end.
	unsigned generation = 0;
};

ThreadSet& Instance()
{
	static ThreadSet threads;
	return threads;
}
}

WasmJobThreads::Group::Group(int count, std::function<void(int)> work): count(count), work(std::move(work)) {}

bool WasmJobThreads::Group::RunOne()
{
	const int index = next.fetch_add(1, std::memory_order_relaxed);
	if (index >= count)
		return false;
	work(index);
	// publishes this call's writes to the waiter
	if (done.fetch_add(1, std::memory_order_acq_rel) + 1 == count) {
		std::lock_guard lock(mutex);
		finished.notify_all();
	}
	return true;
}

void WasmJobThreads::Group::Wait()
{
	while (RunOne());
	std::unique_lock lock(mutex);
	finished.wait(lock, [this] { return done.load(std::memory_order_acquire) == count; });
}

bool WasmJobThreads::Group::Finished() const
{
	return done.load(std::memory_order_acquire) == count;
}

bool WasmJobThreads::Group::Untaken() const
{
	return next.load(std::memory_order_relaxed) < count;
}

std::shared_ptr<WasmJobThreads::Group> WasmJobThreads::Start(int count, std::function<void(int)> work)
{
	auto group = std::make_shared<Group>(count, std::move(work));
	if (count > 0)
		Instance().Push(group, count);
	return group;
}

int WasmJobThreads::Threads()
{
	return Instance().Count();
}

int WasmJobThreads::QueuedUntaken()
{
	return Instance().QueuedUntaken();
}

void WasmJobThreads::Stop()
{
	Instance().Stop();
}
