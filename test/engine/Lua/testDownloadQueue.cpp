/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Lua/DownloadQueue.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Item {
	int id = -1;
};

// Downloads that take until they are aborted (`slow` ids), or no time at all.
struct Downloads {
	std::mutex mutex;
	std::condition_variable changed;
	std::vector<int> started;
	std::vector<std::string> outcomes;
	std::vector<int> slow;
	bool aborted = false;

	void Run(const Item& item)
	{
		std::unique_lock<std::mutex> lock(mutex);
		started.push_back(item.id);
		changed.notify_all();
		if (std::find(slow.begin(), slow.end(), item.id) != slow.end())
			changed.wait(lock, [&] { return aborted; });
		// as pr-downloader: a download started while the abort is set fails at once
		outcomes.push_back(std::to_string(item.id) + (aborted ? " failed" : " finished"));
		changed.notify_all();
	}

	void Abort(bool value)
	{
		std::lock_guard<std::mutex> lock(mutex);
		aborted = value;
		changed.notify_all();
	}

	bool WaitStarted(int id)
	{
		std::unique_lock<std::mutex> lock(mutex);
		return changed.wait_for(lock, std::chrono::seconds(10), [&] {
			return std::find(started.begin(), started.end(), id) != started.end();
		});
	}

	bool WaitOutcomes(std::size_t count)
	{
		std::unique_lock<std::mutex> lock(mutex);
		return changed.wait_for(lock, std::chrono::seconds(10), [&] { return outcomes.size() >= count; });
	}

	std::vector<std::string> Outcomes()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return outcomes;
	}
};

using Queue = DownloadQueue<Item>;

Queue MakeQueue(Downloads& downloads)
{
	return Queue([&](const Item& item) { downloads.Run(item); }, [&](bool value) { downloads.Abort(value); });
}

// The worker has left: nothing runs and nothing will.
bool Idle(Queue& queue)
{
	for (int i = 0; i < 1000 && queue.Running(); ++i)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	return !queue.Running();
}

} // namespace

TEST_CASE("Cancelling the only download, while it runs, leaves the queue empty and working")
{
	Downloads downloads;
	downloads.slow = {1};
	Queue queue = MakeQueue(downloads);
	queue.Push({1});
	REQUIRE(downloads.WaitStarted(1));

	CHECK(queue.Remove(1));
	CHECK(downloads.Outcomes() == std::vector<std::string>{"1 failed"});
	CHECK(queue.Size() == 0);
	CHECK(Idle(queue));
	// the abort is over: the next download runs
	queue.Push({2});
	REQUIRE(downloads.WaitOutcomes(2));
	CHECK(downloads.Outcomes() == std::vector<std::string>{"1 failed", "2 finished"});
	CHECK(Idle(queue));
	CHECK_FALSE(queue.Remove(1));
}

TEST_CASE("Cancelling the running download starts the next one, and only that one is aborted")
{
	Downloads downloads;
	downloads.slow = {1};
	Queue queue = MakeQueue(downloads);
	queue.Push({1});
	REQUIRE(downloads.WaitStarted(1));
	queue.Push({2});
	queue.Push({3});

	CHECK(queue.Remove(1));
	REQUIRE(downloads.WaitOutcomes(3));
	CHECK(downloads.Outcomes() == std::vector<std::string>{"1 failed", "2 finished", "3 finished"});
	CHECK(Idle(queue));
	CHECK(queue.Size() == 0);
}

TEST_CASE("Cancelling a queued download takes it out; the running one goes on")
{
	Downloads downloads;
	downloads.slow = {1};
	Queue queue = MakeQueue(downloads);
	queue.Push({1});
	REQUIRE(downloads.WaitStarted(1));
	queue.Push({2});
	queue.Push({3});

	CHECK(queue.Remove(2));
	CHECK(queue.Size() == 2);
	CHECK(queue.Remove(1));
	REQUIRE(downloads.WaitOutcomes(2));
	CHECK(downloads.Outcomes() == std::vector<std::string>{"1 failed", "3 finished"});
	CHECK(Idle(queue));
}

TEST_CASE("A download cancelled before the worker took it never runs")
{
	// Join stops the worker after its download: what is queued then waits for a worker
	Downloads downloads;
	downloads.slow = {1};
	Queue queue = MakeQueue(downloads);
	queue.Push({1});
	REQUIRE(downloads.WaitStarted(1));
	queue.Push({2});
	std::thread join([&] { queue.Join(); });
	// Join has stopped the worker after 1 long before this; then 1 is aborted, as Free(true) does
	std::this_thread::sleep_for(std::chrono::milliseconds(200));
	downloads.Abort(true);
	join.join();
	downloads.Abort(false);
	CHECK(Idle(queue));
	CHECK(queue.Size() == 1);

	CHECK(queue.Remove(2));
	CHECK(queue.Size() == 0);
	queue.Push({3});
	REQUIRE(downloads.WaitOutcomes(2));
	CHECK(downloads.Outcomes() == std::vector<std::string>{"1 failed", "3 finished"});
}

TEST_CASE("Cancelling a download as it is pushed, many times over, runs it at most once")
{
	// The worker may not have started, may run the download, or may have finished it.
	Downloads downloads;
	Queue queue = MakeQueue(downloads);
	for (int id = 0; id < 500; ++id) {
		queue.Push({id});
		queue.Remove(id);
		CHECK(queue.Size() == 0);
	}
	CHECK(Idle(queue));
	std::vector<int> started;
	{
		std::lock_guard<std::mutex> lock(downloads.mutex);
		started = downloads.started;
	}
	for (std::size_t i = 1; i < started.size(); ++i)
		CHECK(started[i - 1] < started[i]);
	queue.Push({1000});
	REQUIRE(downloads.WaitStarted(1000));
	CHECK(Idle(queue));
}

TEST_CASE("A download reports one outcome: a search that finds nothing, a failed or a finished download")
{
	std::vector<std::string> events;
	const auto started = [&](int id) { events.push_back(std::to_string(id) + " started"); };
	const auto finished = [&](int id) { events.push_back(std::to_string(id) + " finished"); };
	const auto failed = [&](int id, int code) { events.push_back(std::to_string(id) + " failed " + std::to_string(code)); };
	bool downloaded = false;
	const auto download = [&](int result) { return [&downloaded, result] { downloaded = true; return result; }; };

	// pr-downloader's search counts nothing when it fails or is aborted before it has results
	RunDownloadJob(1, [] { return 0; }, download(0), started, finished, failed);
	CHECK(events == std::vector<std::string>{"1 failed 2"});
	CHECK_FALSE(downloaded);

	events.clear();
	RunDownloadJob(2, [] { return 1; }, download(4), started, finished, failed);
	CHECK(events == std::vector<std::string>{"2 started", "2 failed 4"});

	events.clear();
	RunDownloadJob(3, [] { return 2; }, download(0), started, finished, failed);
	CHECK(events == std::vector<std::string>{"3 started", "3 finished"});
}
