/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>

// Threads of their own for the jobs of a module that is not synced and runs on the render thread
// while the simulation runs on a thread of its own (a menu or interface in front of a live game).
// The simulation's thread pool never runs this work: its workers, task groups and joins never
// wait on it, so the two compete only for cores. There are as many threads as the pool has
// workers, started on first use and ended by Stop.
class WasmJobThreads {
public:
	// `count` calls of `work`, each index once. `work` must not throw.
	class Group {
	public:
		Group(int count, std::function<void(int)> work);
		// Runs the calls no thread has taken yet, then waits for those the threads took.
		void Wait();
		bool Finished() const;
		// Some call no thread or waiter has taken yet.
		bool Untaken() const;
		// Runs one call no thread has taken yet; false when none is left.
		bool RunOne();

	private:
		const int count;
		const std::function<void(int)> work;
		std::atomic<int> next{0};
		std::atomic<int> done{0};
		std::mutex mutex;
		std::condition_variable finished;
	};

	// Throws, with none of the calls published to the threads, when it cannot publish them all.
	static std::shared_ptr<Group> Start(int count, std::function<void(int)> work);
	// Threads running now.
	static int Threads();
	// Queue entries of groups with calls no one has taken yet.
	static int QueuedUntaken();
	// Ends and joins the threads; the next Start makes as many as the pool then has workers.
	// The engine calls it once every queue has drained, at reload and shutdown.
	static void Stop();
};
