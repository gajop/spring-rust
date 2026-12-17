/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef DOWNLOAD_QUEUE_H
#define DOWNLOAD_QUEUE_H

#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

// The events of one download: Started once the search has found something, then exactly one of
// Finished or Failed. `search` returns how many archives it found (none: failed with code 2) and
// `download` fetches them (0 when it succeeded, otherwise the error code it fails with).
template<typename Search, typename Download, typename Started, typename Finished, typename Failed>
void RunDownloadJob(int id, Search search, Download download, Started started, Finished finished, Failed failed)
{
	if (search() == 0) {
		failed(id, 2);
		return;
	}
	started(id);
	const int result = download();
	if (result == 0)
		finished(id);
	else
		failed(id, result);
}

// Archive downloads, one at a time and in order, on a worker thread that runs while the queue has
// work. Item is any type with an `int id`. Run downloads an item and reports its outcome; Abort
// asks a running download to stop (pr-downloader's SetAbortDownloads). Push, Remove and Join may
// be called from any thread; the worker takes only the queue's lock.
template<typename Item>
class DownloadQueue {
public:
	using Run = std::function<void(const Item&)>;
	using Abort = std::function<void(bool)>;

	DownloadQueue(Run run, Abort abort): run(std::move(run)), abort(std::move(abort)) {}
	~DownloadQueue() { Join(); }

	void Push(Item item)
	{
		std::lock_guard<std::mutex> control(controlMutex);
		std::lock_guard<std::mutex> lock(mutex);
		queue.push_back(std::move(item));
		if (!running)
			Start();
	}

	// Removes a queued download, or stops the one running; the next one then starts. False if
	// no download has this id.
	bool Remove(int id)
	{
		std::lock_guard<std::mutex> control(controlMutex);
		std::unique_lock<std::mutex> lock(mutex);
		auto it = Find(id);
		if (it == queue.end())
			return false;
		if (it != queue.begin() || !running) {
			queue.erase(it);
			return true;
		}
		// The worker runs this item or is about to take it: stop the worker after it.
		stop = true;
		abort(true);
		lock.unlock();
		thread.join();
		lock.lock();
		abort(false);
		stop = false;
		// still here if the worker stopped before it took the item
		if ((it = Find(id)) != queue.end())
			queue.erase(it);
		if (!queue.empty())
			Start();
		return true;
	}

	// Waits for the running download; what is still queued stays queued, for the next Push.
	void Join()
	{
		std::lock_guard<std::mutex> control(controlMutex);
		{
			std::lock_guard<std::mutex> lock(mutex);
			stop = true;
		}
		if (thread.joinable())
			thread.join();
		std::lock_guard<std::mutex> lock(mutex);
		stop = false;
	}

	std::size_t Size()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return queue.size();
	}

	bool Running()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return running;
	}

private:
	typename std::deque<Item>::iterator Find(int id)
	{
		auto it = queue.begin();
		while (it != queue.end() && it->id != id)
			++it;
		return it;
	}

	// With the queue's lock held and no worker running.
	void Start()
	{
		// a worker that has left Pump needs the lock no more
		if (thread.joinable())
			thread.join();
		running = true;
		thread = std::thread(&DownloadQueue::Pump, this);
	}

	void Pump()
	{
		for (;;) {
			Item item;
			{
				std::lock_guard<std::mutex> lock(mutex);
				if (stop || queue.empty()) {
					running = false;
					return;
				}
				item = queue.front();
			}
			run(item);
			std::lock_guard<std::mutex> lock(mutex);
			// only Remove's stop takes the front item from the queue, and it waits for this
			if (!queue.empty() && queue.front().id == item.id)
				queue.pop_front();
		}
	}

	const Run run;
	const Abort abort;
	// serialises Push, Remove and Join, which join the worker
	std::mutex controlMutex;
	// the queue, stop and running
	std::mutex mutex;
	std::deque<Item> queue;
	std::thread thread;
	bool stop = false;
	bool running = false;
};

#endif
