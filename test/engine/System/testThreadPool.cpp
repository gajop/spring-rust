/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/Threading/ThreadPool.h"
#include "System/Log/ILog.h"
#include "System/Threading/SpringThreading.h"
#include "System/Misc/SpringTime.h"
#include "System/SpringMath.h"
#include "System/GlobalRNG.h"

#include <vector>
#include <atomic>
#include <future>
#include <array>

#include <catch_amalgamated.hpp>


// Catch is not threadsafe
#define SAFE_CHECK( P )                \
	do {                                     \
		std::lock_guard<spring::mutex> _(m); \
		CHECK( (P) );                  \
	} while (0);

struct do_once {
	do_once() { printf("[%s]\n", __func__); Threading::DetectCores(); } // make GetMaxThreads() work
};

InitSpringTime ist;
do_once doonce;


// static do_once o;
static spring::mutex m;

static constexpr int NUM_RUNS = 5000;
static           int NUM_THREADS = 0;

TEST_CASE("waiting for background work does not wait for a blocked worker", "[background-queue-drain]")
{
	if (ThreadPool::GetMaxThreads() < 2) return;
	struct StopThreads { ~StopThreads() { ThreadPool::SetThreadCount(1); } } stopThreads;
	ThreadPool::SetThreadCount(2);
	std::atomic<bool> blocked{false}, release{false};
	// before the threads stop, also when a check fails
	struct Release {
		std::atomic<bool>& flag;
		~Release() { flag.store(true); flag.notify_all(); }
	} releaseAtEnd{release};
	auto* blocker = new SyncTask<std::function<void()>>(std::function<void()>([&] {
		blocked.store(true);
		blocked.notify_all();
		release.wait(false);
	}));
	blocker->wantedThread.store(1);
	ThreadPool::PushTaskGroup(blocker);
	blocked.wait(false);

	// The waiter finishes all work itself, and does not wait for the blocked worker, which still
	// has this group's raw pointer queued: no other work gets the group until that entry is gone.
	const auto start = [] { return for_mt_background(0, 2, [](const int) {}); };
	auto group = start();
	std::thread waiter([&] { wait_for_mt_background(group); });
	waiter.join();
	CHECK(group->IsFinished());
	CHECK(group->IsInJobQueue());
	// the pool's 255 others, each left queued in turn, and then none: never the first again
	for (int i = 1; i < 256; ++i) {
		auto other = start();
		REQUIRE(other);
		CHECK(other != group);
		wait_for_mt_background(other);
	}
	CHECK_FALSE(start());
	release.store(true);
	release.notify_all();
	while (group->IsInJobQueue()) std::this_thread::yield();
}

TEST_CASE("background work past the pool's held groups runs on the caller", "[background-exhausted]")
{
	if (ThreadPool::GetMaxThreads() < 2) return;
	struct StopThreads { ~StopThreads() { ThreadPool::SetThreadCount(1); } } stopThreads;
	ThreadPool::SetThreadCount(2);
	// Every group of this pool held, as deferred Wasm jobs are until their delivery frame: none is
	// joined, so none goes back to the pool.
	const auto start = [](std::atomic<int>* calls) {
		return for_mt_background(0, 2, [calls](const int) { calls->fetch_add(1); });
	};
	std::atomic<int> heldCalls{0}, extraCalls{0};
	std::vector<decltype(start(&heldCalls))> held;
	for (int i = 0; i < 256; ++i) {
		held.push_back(start(&heldCalls));
		REQUIRE(held.back());
	}
	// Waiting for a free group would wait for this caller, which joins them only later.
	auto extra = start(&extraCalls);
	CHECK_FALSE(extra);
	CHECK(extraCalls.load() == 2);
	for (auto& group: held)
		wait_for_mt_background(group);
	CHECK(heldCalls.load() == 2 * 256);
	// joined groups go back to the pool, each once the worker has dequeued it
	while (held.front()->IsInJobQueue()) std::this_thread::yield();
	auto again = start(&extraCalls);
	CHECK(again);
	wait_for_mt_background(again);
	CHECK(extraCalls.load() == 4);

	// What for_mt_background did before: ask the pool for a group anyway, and wait for one to be
	// joined.
	TaskPool<ForBackgroundTaskGroup, std::function<void(int)>> pool;
	std::vector<decltype(pool.GetTaskGroup())> taken;
	for (int i = 0; i < 256; ++i)
		taken.push_back(pool.GetTaskGroup());
	CHECK_FALSE(pool.TryGetTaskGroup());
	auto waiting = std::async(std::launch::async, [&] { return pool.GetTaskGroup(); });
	CHECK(waiting.wait_for(std::chrono::milliseconds(300)) == std::future_status::timeout);
	// as WaitForFinished leaves a joined group
	for (auto& group: taken)
		group->ResetState(false, true, false);
	CHECK(waiting.get());
}

TEST_CASE("work pushed while the workers fall asleep is never left lying", "[wake]")
{
	if (ThreadPool::GetMaxThreads() < 3) return;
	struct StopThreads { ~StopThreads() { ThreadPool::SetThreadCount(1); } } stopThreads;
	ThreadPool::SetThreadCount(3);
	// Nobody but a woken worker runs an async task, and an idle worker does not look again by
	// itself: a missed wake-up leaves the future waiting. The pauses land the push around the
	// moment the workers go to sleep.
	for (int i = 0; i < 20000; ++i) {
		auto done = ThreadPool::Enqueue([i] { return i; });
		REQUIRE(done.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
		CHECK(done.get() == i);
		for (std::atomic<int> pause{0}; pause.load(std::memory_order_relaxed) < (i % 64) * 16; pause.fetch_add(1, std::memory_order_relaxed));
	}
	// the same for a task that names its worker, among others that do not
	for (int i = 0; i < 5000; ++i) {
		auto* named = new SyncTask<std::function<int()>>(std::function<int()>([] { return ThreadPool::GetThreadNum(); }));
		auto ranOn = named->GetFuture();
		named->wantedThread.store(1 + i % 2);
		ThreadPool::PushTaskGroup(named);
		REQUIRE(ranOn.wait_for(std::chrono::seconds(20)) == std::future_status::ready);
		CHECK(ranOn.get() == 1 + i % 2);
	}
}

TEST_CASE("a caller asleep at the end of its loop wakes when the last item ends", "[join]")
{
	if (ThreadPool::GetMaxThreads() < 3) return;
	struct StopThreads { ~StopThreads() { ThreadPool::SetThreadCount(1); } } stopThreads;
	ThreadPool::SetThreadCount(3);
	for (int round = 0; round < 300; ++round) {
		// long items on the workers, around the time the caller spins before it sleeps
		std::array<int, 3> results{};
		for_mt<true>(0, 3, 1, [&](const int i) {
			const auto end = spring_now() + spring_time::fromMicroSecs((ThreadPool::GetThreadNum() == 0) ? 0 : round);
			while (spring_now() < end);
			results[i] = i + 1;
		});
		CHECK(results == std::array{1, 2, 3});
	}
}

TEST_CASE("a loop is shared out only when it costs more than waking the workers", "[loop-cost]")
{
	if (ThreadPool::GetMaxThreads() < 3) return;
	struct StopThreads { ~StopThreads() { ThreadPool::SetThreadCount(1); } } stopThreads;
	ThreadPool::SetThreadCount(3);
	std::atomic<int> onWorkers{0};
	std::atomic<int> ran{0};
	int workMicros = 0;
	const auto loop = [&] {
		onWorkers = 0;
		for_mt(0, 8, [&](const int) {
			const auto end = spring_now() + spring_time::fromMicroSecs(workMicros);
			while (spring_now() < end);
			onWorkers += (ThreadPool::GetThreadNum() != 0);
			ran += 1;
		});
	};
	int away = 0;
	for (int i = 0; i < 2000; ++i) { loop(); away += (onWorkers.load() > 0); }
	CHECK(away < 1000); // not none: a thread that loses its processor for a while looks like a long loop
	// grown: shared out again after one run
	workMicros = 1000;
	loop();
	int shared = 0;
	for (int i = 0; i < 20; ++i) { loop(); shared += onWorkers.load(); }
	CHECK(shared > 0);
	CHECK(ran.load() == 2021 * 8);
	// one long run after many short ones: the workers get the rest of that very run
	shared = 0;
	for (int i = 0; i < 5; ++i) {
		workMicros = 0;
		for (int j = 0; j < 100; ++j) loop();
		workMicros = 2000;
		loop();
		shared += onWorkers.load();
	}
	CHECK(shared > 0);
	CHECK(ran.load() == (2021 + 505) * 8);
}

TEST_CASE("background completion publishes plain results before pool reuse", "[background-publication]")
{
	struct StopThreads { ~StopThreads() { ThreadPool::SetThreadCount(1); } } stopThreads;
	for (const int threads: {1, 2, 4}) {
		if (threads > ThreadPool::GetMaxThreads()) continue;
		ThreadPool::SetThreadCount(threads);
		REQUIRE(ThreadPool::GetNumThreads() == threads);
		// More than the task pool's 256 slots, with no result-side mutex or
		// atomics that could accidentally provide the completion barrier.
		for (int round = 0; round < 270; ++round) {
			std::array<int, 128> results{};
			std::array<int, 128> expected{};
			std::atomic<int> completed{0};
			for (int i = 0; i < int(expected.size()); ++i)
				expected[i] = round * 1000 + i;
			auto group = for_mt_background(0, int(results.size()), [&](const int i) {
				results[i] = round * 1000 + i;
				completed.fetch_add(1, std::memory_order_relaxed);
			});
			// Ensure workers participate; this relaxed progress flag supplies
			// no happens-before edge for the plain result writes.
			if (threads > 1) {
				while (completed.load(std::memory_order_relaxed) == 0)
					std::this_thread::yield();
				// none: every group still queued by a worker without a core, the work ran here
				if (group)
					wait_for_mt_background(group);
			}
			REQUIRE(results == expected);
		}
	}
}


TEST_CASE("test_for_mt")
{
	LOG("[%s::test_for_mt] {NUM,MAX}_THREADS={%d,%d}", __func__, NUM_THREADS = ThreadPool::GetMaxThreads(), ThreadPool::MAX_THREADS);

	std::atomic<int> cnt(0);

	CHECK(cnt.is_lock_free());

	std::vector<int> nums(NUM_RUNS, 0);
	std::vector<int> runs(NUM_THREADS, 0);

	ThreadPool::SetThreadCount(NUM_THREADS);
	CHECK(ThreadPool::GetNumThreads() == NUM_THREADS);

	for_mt(0, NUM_RUNS, 2, [&](const int i) {
		const int threadnum = ThreadPool::GetThreadNum();
		SAFE_CHECK(threadnum < NUM_THREADS);
		SAFE_CHECK(threadnum >= 0);
		SAFE_CHECK(i < NUM_RUNS);
		SAFE_CHECK(i >= 0);
		assert(i < NUM_RUNS);
		runs[threadnum]++;
		nums[i] = 1;
		++cnt;
	});
	CHECK(cnt == NUM_RUNS / 2);

	int rounds = 0;
	for (size_t i = 0; i < runs.size(); i++) {
		rounds += runs[i];
	}
	CHECK(rounds == (NUM_RUNS / 2));

	for (int i = 0; i < NUM_RUNS; i++) {
		CHECK((i % 2) == (1 - nums[i]));
	}
}



TEST_CASE("test_stepped_for_mt")
{
	LOG("[%s::test_stepped_for_mt]", __func__);

	std::atomic_int hashMT = {0};
	std::atomic_int hash = {0};

	for_mt(0, NUM_RUNS, 2, [&](const int i) {
		hashMT += i;
	});
	for (int i = 0; i < NUM_RUNS; i += 2) {
		hash += i;
	}

	CHECK(hash == hashMT);
	assert(hash == hashMT);
}

TEST_CASE("test_parallel")
{
	LOG("[%s::test_parallel]", __func__);
	CHECK(ThreadPool::GetNumThreads() == NUM_THREADS);

	std::vector<int> runs(NUM_THREADS, 0);

	// should be executed exactly once by each worker, and never by WaitForFinished (tid=0)
	// threadnum=0 only in the special case that the pool is actually empty (NUM_THREADS=1)
	parallel([&]{
		const int threadnum = ThreadPool::GetThreadNum();
		SAFE_CHECK(threadnum >           0 || runs.size() == 1);
		SAFE_CHECK(threadnum < NUM_THREADS                    );
		runs[threadnum]++;
	});

	for (int i = 0; i < NUM_THREADS; i++) {
		CHECK((runs[i] == 1 || (i == 0 && NUM_THREADS != 1)));
	}
}

TEST_CASE("test_parallel_reduce")
{
	LOG("[%s::test_parallel_reduce]", __func__);

	const auto ReduceFunc = [](int a, std::shared_future<int>& b) -> int { return (a + b.get()); };
	const auto TestFunc = []() -> int {
		const int threadnum = ThreadPool::GetThreadNum();
		SAFE_CHECK(threadnum >= 0);
		SAFE_CHECK(threadnum < NUM_THREADS);
		return threadnum;
	};

	const int result = parallel_reduce<SyncTask<decltype(TestFunc)>>(TestFunc, ReduceFunc);
	CHECK(result == ((NUM_THREADS - 1) * ((NUM_THREADS - 1) + 1)) / 2);
}

TEST_CASE("test_nested_for_mt")
{
	LOG("[%s::test_nested_for_mt]", __func__);

	for_mt(0, 100, [&](const int y) {
		for_mt(0, 100, [&](const int x) {
			const int threadnum = ThreadPool::GetThreadNum();
			SAFE_CHECK(threadnum < NUM_THREADS);
			SAFE_CHECK(threadnum >= 0);
		});
	});
}

TEST_CASE("test_nested_parallel")
{
	#if 0
	parallel([&] {
		parallel([&] {
			const int threadnum = ThreadPool::GetThreadNum();
			SAFE_CHECK(threadnum >= 0);
			SAFE_CHECK(threadnum < NUM_THREADS);
		});
	});
	#endif
}

TEST_CASE("test_throw_for_mt")
{
	//FIXME FAILS ATM
	/*try {
		for_mt(0, 100, [&](const int i) {
			throw std::exception();
		});
	} catch(std::exception ex) {
		LOG_L(L_WARNING, "exception handling: fine");
	}*/
}

TEST_CASE("test_null_for_mt")
{
	for_mt(0, -100, [&](const int i) {
		SAFE_CHECK(false); // shouldn't be called once
	});
	for_mt(0, 0, [&](const int i) {
		SAFE_CHECK(false); // shouldn't be called once
	});
	for_mt(100, 10, -1, [&](const int i) {
		SAFE_CHECK(false); // shouldn't be called once
	});
}


TEST_CASE("test_sse_for_mt")
{
	LOG("[%s::test_sse_for_mt]", __func__);

	std::vector<CGlobalUnsyncedRNG> rngs(NUM_THREADS);

	for (size_t n = 0; n < rngs.size(); n++)
		rngs[n].Seed(n);

	for_mt(0, 1000000, [&](const int i) {
		const float r = rngs[ThreadPool::GetThreadNum()].NextFloat() * 1000.0f;
		const float s = math::sqrt(r); // test SSE intrinsics (should be 100% reentrant)

		SAFE_CHECK(!std::isinf(s));
		SAFE_CHECK(!std::isnan(s));
	});
}





//////////////////////////////////////////////////////////////////////////////////////////////////////////
/// Performance Benchmarks below
///

static void for_vs_for_mt_kernel(const int numRuns, const spring_time kernelLoad)
{
	LOG("\t[%s] running %.3fms kernel for %i runs (%.0fms total runtime):", __func__, kernelLoad.toMilliSecsf(), numRuns, (kernelLoad * numRuns).toMilliSecsf());

	spring_time t_for;
	spring_time t_formt;

	const auto& ExecKernel = [](const spring_time t) {
		const spring_time finish = spring_now() + t;
		while (spring_now() < finish) {}
	};

	{
		const spring_time start = spring_now();

		for (int i = 0; i < numRuns; ++i) {
			ExecKernel(kernelLoad);
		}

		t_for = (spring_now() - start);
	}
	{
		const spring_time start = spring_now();

		for_mt(0, numRuns, [&](const int i) {
			ExecKernel(kernelLoad);
		});

		t_formt = (spring_now() - start);
	}

	LOG("\t\tfor    took %.4fms", t_for.toMilliSecsf());
	LOG("\t\tfor_mt took %.4fms", t_formt.toMilliSecsf());
	LOG("\t\tmt runtime: %.0f%%", (t_formt.toMilliSecsf() / t_for.toMilliSecsf()) * 100.0f);
}

TEST_CASE("test_for_vs_for_mt")
{
	for_vs_for_mt_kernel(100,  spring_time::fromMicroSecs(10));
	for_vs_for_mt_kernel(1000, spring_time::fromMicroSecs(5));
	for_vs_for_mt_kernel(100,  spring_time::fromMicroSecs(50));
	for_vs_for_mt_kernel(10,   spring_time::fromMicroSecs(500));
	for_vs_for_mt_kernel(10,   spring_time::fromMicroSecs(1000));
}


static void test_parallel_reaction_times_aux(int numRuns)
{
	LOG("\t[%s]", __func__);

	std::vector<float> totalWakeupTimes(ThreadPool::MAX_THREADS, 0);

	parallel([&]() {}); // just wake up the threads (to force reloading of the new spin timer)
	spring_time::fromSecs(1).sleep(); // make them sleep again

	for (int i = 0; i < numRuns; ++i) {
		const auto start = spring_now();

		parallel([&]() {
			totalWakeupTimes[ThreadPool::GetThreadNum()] += (spring_now() - start).toMilliSecsf();
		});
	}

	for (int i = 0; i < ThreadPool::GetNumThreads(); ++i) {
		LOG("\t\tparallel-thread %i: %.6fms (%d runs)", i, totalWakeupTimes[i] / numRuns, numRuns);
	}
}


TEST_CASE("test_parallel_reaction_times")
{
	LOG("[%s::test_parallel_reaction_times]", __func__);

	for (int i: {0, 1, 2, 3, 4}) {
		test_parallel_reaction_times_aux(i * 100);
	}
}


TEST_CASE("test_for_mt_reaction_times")
{
	constexpr int RUNS = 10;

	LOG("[%s::test_for_mt_reaction_times]", __func__);

	std::vector<float> wakeupTimes(RUNS, 0);
	std::vector<int  > wakeupThread(RUNS, 0);

	ThreadPool::SetThreadCount(ThreadPool::GetMaxThreads());

	for (const char* s: {"cold", "hot"}) {
		const spring_time start = spring_now();

		for_mt(0, RUNS, [&](const int i) {
			wakeupTimes[i] = (spring_now() - start).toMilliSecsf();
			wakeupThread[i] = ThreadPool::GetThreadNum();
		});

		LOG("\treaction times (%s)", s);

		for (int i = 0; i < RUNS; ++i) {
			LOG("\t\tfor_mt %i: %.6fms (handled on thread %i)", i, wakeupTimes[i], wakeupThread[i]);
		}
	}
}


TEST_CASE("test_parallel_gtn_cost")
{
	std::vector<float> costs(NUM_THREADS);
	std::atomic<int> threads(0);

	parallel([&]() {
		const spring_time start = spring_now();
		const int i = ThreadPool::GetThreadNum();

		costs[i] = (spring_now() - start).toMilliSecsf();
		threads++;
	});

	float totalCost = 0.0f;
	for (float f: costs) {
		totalCost += f;
	}

	LOG("[%s::test_parallel_gtn_cost] %.6fms (avg)", __func__, totalCost / threads);
}

TEST_CASE("Cleanup")
{
	ThreadPool::SetThreadCount(0);
	CHECK(ThreadPool::GetNumThreads() == 1);
}
