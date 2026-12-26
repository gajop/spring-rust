/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifdef THREADPOOL

#include "ThreadPool.h"

#include <cstdlib>
#include "System/Exceptions.h"
#include "System/SpringMath.h"
#if (!defined(UNITSYNC) && !defined(UNIT_TEST))
	#include "System/GameLoadThread.h"
#endif
// #include "System/TimeProfiler.h"
#include "System/StringUtil.h"
#ifndef UNIT_TEST
	#include "System/Config/ConfigHandler.h"
#endif
#include "System/Log/ILog.h"
#include "System/Platform/CpuTopology.h"
#include "System/Platform/Threading.h"
#include "System/SimRenderTiming.h"
#include "System/Threading/SpringThreading.h"

#ifdef   likely
#undef   likely
#undef unlikely
#endif

#include <utility>
#include <functional>
#include <cinttypes>
#include <mutex>
#include <span>

#define USE_TASK_STATS_TRACKING

// not in mingwlibs
// #define USE_BOOST_LOCKFREE_QUEUE

#ifdef USE_BOOST_LOCKFREE_QUEUE
#include <boost/lockfree/queue.hpp>
#else
#include "System/ConcurrentQueue.h"
#endif



#ifndef UNIT_TEST
CONFIG(int, WorkerThreadCount).defaultValue(-1).safemodeValue(0).minimumValue(-1).description("Number of workers (including the main thread!) used by ThreadPool.");
#endif



struct ThreadStats {
	uint64_t numTasksRun;
	uint64_t sumExecTime;
	uint64_t minExecTime;
	uint64_t maxExecTime;
	uint64_t sumWaitTime;
	uint64_t minWaitTime;
	uint64_t maxWaitTime;
};



// external background threads which are only joined on exit
static std::vector< spring::thread > extThreads;
static std::vector< std::future<void> > extFutures;

static _threadlocal bool inMultiThreadedSection(false);

// global [idx = 0] and smaller per-thread [idx > 0] queues; the latter are
// for tasks that want to execute on specific threads, e.g. parallel_reduce;
// the last [idx = SLICE_QUEUE] holds loops' shares, for any worker
// note: std::shared_ptr<T> can not be made atomic, queues must store T*'s
#ifdef USE_BOOST_LOCKFREE_QUEUE
static std::array<boost::lockfree::queue<ITaskGroup*>, ThreadPool::MAX_THREADS + 1> taskQueues[2];
#else
static std::array<moodycamel::ConcurrentQueue<ITaskGroup*>, ThreadPool::MAX_THREADS + 1> taskQueues[2];
static std::array<moodycamel::ConcurrentQueue<ITaskGroup*>, ThreadPool::MAX_THREADS + 1> taskQueuesSyncBackground[2];
#endif

static std::vector<void*> workerThreads[2];
// The controlling thread requests exit while workers poll their own flag.
static std::array<std::atomic<bool>, ThreadPool::MAX_THREADS> exitFlags{};
static std::array<ThreadStats, ThreadPool::MAX_THREADS> threadStats[2];
static std::mutex callerStatsMutex;
static thread_local bool asyncWorker = false;
// idle workers sleep on the first two; callers waiting for the end of their loop on the last
static spring::signal newTasksSignal[2];
static spring::signal joinSignal;

static _threadlocal int threadnum(0);

#ifndef UNITSYNC
// if enabled, allows OpenGL calls from ThreadPool tasks
// so certain logic (e.g. loading models) can be written
// without forcing GL code to run within the main thread
// this is highly experimental, use at own risk
static bool glThreadSupport = false;
#endif



std::atomic_uint ITaskGroup::lastId(0);



namespace ThreadPool {

int GetThreadNum() { return threadnum; }
static void SetThreadNum(const int idx) { threadnum = idx; }

#ifdef USE_TASK_STATS_TRACKING
static void RecordTaskStats(int tid, uint64_t execTime, uint64_t waitTime)
{
	// A worker can help the other queue in WaitForFinished without changing
	// its own slot. Non-pool callers share slot 0.
	std::unique_lock lock(callerStatsMutex, std::defer_lock);
	if (tid == 0)
		lock.lock();

	auto& stats = threadStats[asyncWorker][tid];
	stats.numTasksRun += 1;
	stats.sumExecTime += execTime;
	stats.sumWaitTime += waitTime;
	stats.minExecTime = std::min(stats.minExecTime, execTime);
	stats.maxExecTime = std::max(stats.maxExecTime, execTime);
	stats.minWaitTime = std::min(stats.minWaitTime, waitTime);
	stats.maxWaitTime = std::max(stats.maxWaitTime, waitTime);
}
#endif

int IsInMultiThreadedSection() { return inMultiThreadedSection; }
void SetInMultiThreadedSection(const bool value) { inMultiThreadedSection = value; }

static int GetConfigNumWorkers() {
	#ifndef UNIT_TEST
	return configHandler->GetInt("WorkerThreadCount");
	#else
	return -1;
	#endif
}

static int GetDefaultNumWorkers() {
	const int maxNumThreads = GetMaxThreads(); // min(MAX_THREADS, logicalCpus)
	const int cfgNumWorkers = GetConfigNumWorkers();

	if (cfgNumWorkers < 0) {
		return Threading::GetOptimalThreadCount();
	}

	if (cfgNumWorkers > maxNumThreads) {
		LOG_L(L_WARNING, "[ThreadPool::%s] workers set to %i, but there are just %i hardware threads!", __func__, cfgNumWorkers, maxNumThreads);
		return maxNumThreads;
	}

	return cfgNumWorkers;
}


// FIXME: mutex/atomic?
// NOTE: +1 because we also count the main thread, workers start at 1
int GetNumThreads() { return (workerThreads[false].size() + 1); }
int GetMaxThreads() { return std::min(MAX_THREADS, Threading::GetLogicalCpuCores()); }

bool HasThreads() { return !workerThreads[false].empty(); }



static bool DoTask(int tid, bool async)
{
	ITaskGroup* tg = nullptr;

	// any external thread calling WaitForFinished will have
	// id=0 and *only* processes tasks from the global queue
	const std::array<int, 3> queueIndices = {0, tid, SLICE_QUEUE};
	for (const int idx: std::span(queueIndices).first((tid == 0) ? 1 : 3)) {
		auto& queue = taskQueues[async][idx];
		auto& queue_background = taskQueuesSyncBackground[async][idx];

		auto tryDequeue = [&](ITaskGroup*& tg){
		#if !defined(UNIT_TEST) && defined(SYNCCHECK)
			if (CSyncChecker::InSyncedCode()) {
				return ( queue.try_dequeue(tg) || queue_background.try_dequeue(tg) );
			}
			else {
				// Synced tasks take priority over unsynced tasks.
				return ( queue_background.try_dequeue(tg) || queue.try_dequeue(tg) );
			}
		#else
			return ( queue.try_dequeue(tg) || queue_background.try_dequeue(tg) );
		#endif
		};

		#ifdef USE_BOOST_LOCKFREE_QUEUE
		if (queue.pop(tg)) {
		#else
		if (tryDequeue(tg)) {
		#endif
			// Measure dequeued work, not empty scheduler polls. The latter can
			// spin very frequently and the timer itself reads the clock.
			#ifndef UNIT_TEST
			SCOPED_MT_TIMER("ThreadPool::RunTask");
			#endif

			const bool queuedSlice = tg->IsSliceTask() && !tg->SelfDelete();
			bool reschedule = !tg->IsHighPriority() && !tg->SelfDelete() && tg->ShouldReschedule();

			assert(!async || tg->IsAsyncTask());

			#ifdef USE_TASK_STATS_TRACKING
			const uint64_t wdt = tg->GetDeltaTime(spring_now());
			const uint64_t edt = tg->ExecuteLoop(tid, false);

			RecordTaskStats(tid, edt, wdt);
			#else
			tg->ExecuteLoop(tid, false);
			#endif

			if (reschedule)
				while (!queue_background.enqueue(tg));
			else if (queuedSlice)
				tg->FinishQueueEntry();
		}

		#ifdef USE_BOOST_LOCKFREE_QUEUE
		while (queue.pop(tg)) {
		#else
		while (tryDequeue(tg)) {
		#endif
			#ifndef UNIT_TEST
			SCOPED_MT_TIMER("ThreadPool::RunTask");
			#endif

			assert(!async || tg->IsAsyncTask());

			const bool queuedSlice = tg->IsSliceTask() && !tg->SelfDelete();
			bool reschedule = !tg->IsHighPriority() && !tg->SelfDelete() && tg->ShouldReschedule();

			#ifdef USE_TASK_STATS_TRACKING
			const uint64_t wdt = tg->GetDeltaTime(spring_now());
			const uint64_t edt = tg->ExecuteLoop(tid, false);

			RecordTaskStats(tid, edt, wdt);
			#else
			tg->ExecuteLoop(tid, false);
			#endif

			if (reschedule)
				while (!queue_background.enqueue(tg));
			else if (queuedSlice)
				tg->FinishQueueEntry();
		}
	}

	// if true, queue contained at least one element
	return (tg != nullptr);
}


__FORCE_ALIGN_STACK__
static void WorkerLoop(int tid, bool async)
{
	assert(tid != 0);
	SetThreadNum(tid);
	asyncWorker = async;
	SetInMultiThreadedSection(true);
	#ifndef UNIT_TEST
	Threading::SetThreadName(IntToString(tid, "worker%i"));
	#endif

	// Every push wakes the workers it is for, so an idle worker sleeps until then: it does not
	// look again by itself.
	while (!exitFlags[tid]) {
		const auto ticket = newTasksSignal[async].ticket();

		if (!DoTask(tid, async) && !exitFlags[tid])
			newTasksSignal[async].wait(ticket);
	}
}





bool DrainPooledGroups()
{
	static const bool drain = [] {
		const char* value = std::getenv("SPRING_THREADPOOL_DRAIN");
		return value != nullptr && value[0] == '1';
	}();
	return drain;
}

void WaitForFinished(std::shared_ptr<ITaskGroup>&& taskGroup, bool drain)
{
	// Only a pooled group can skip the drain: its pool will not reuse it while queued.
	drain |= !taskGroup->IsInTaskPool();
	// can be any worker-thread (for_mt inside another for_mt, etc)
	const int tid = GetThreadNum();
	constexpr bool canOverlap =
#if !defined(UNITSYNC) && !defined(UNIT_TEST) && !defined(DEDICATED)
		true;
#else
		false;
#endif
	const bool sampleJoin = canOverlap && tid == 0 && SimRenderBridge::CollectIntervals();
	const char* joinKind = sampleJoin && SimRenderBridge::IsSimThread() ? "worker-pool-join" : "render-pool-join";
	const auto help = [tid]() {
		#if !defined(UNITSYNC) && !defined(UNIT_TEST) && !defined(DEDICATED)
		// The sim and render callers each finish their own group. Pool workers
		// can help either side without making one caller run the other's work.
		if (tid == 0 && SimRenderBridge::IsRunning()) {
			std::this_thread::yield();
			return false;
		}
		#endif
		return DoTask(tid, false);
	};

	{
		#ifndef UNIT_TEST
		SCOPED_MT_TIMER("ThreadPool::WaitFor");
		#endif

		assert(!taskGroup->IsAsyncTask());
		assert(!taskGroup->SelfDelete());
		taskGroup->ExecuteLoop(tid, true);
	}

	// NOTE:
	//   it is possible for the task-group to have been completed
	//   entirely by the loop above, before any worker thread has
	//   even had a chance to pop it from the queue (so returning
	//   under that condition could cause the group to be deleted
	//   or reassigned prematurely) --> wait
	if (taskGroup->IsFinished()) {
		if (!drain) {
			taskGroup->ReleaseToPool();
			return;
		}
		// Main-thread help may finish the callbacks before the woken workers
		// have drained their queue entries.
		SimRenderBridge::TimingInterval wait(joinKind, sampleJoin && taskGroup->IsInJobQueue());
		while (taskGroup->IsInJobQueue()) {
			help();
		}
		wait.Finish();

		taskGroup->ResetState(false, taskGroup->IsInTaskPool(), false);
		return;
	}


	// task hasn't completed yet, use waiting time to execute other tasks
	SimRenderBridge::TimingInterval wait(joinKind, sampleJoin);
	// Every item of a loop is with some thread by now. Most last a few microseconds more: look for
	// that long, then sleep until the last one ends.
	// A worker that waits here inside another loop's item stays awake: tasks may be meant for it alone.
	const bool sleeps = taskGroup->IsSliceTask() && tid == 0;
	const auto spinEnd = spring_now() + spring_time::fromMicroSecs(20);

	while (!taskGroup->IsFinished() && !exitFlags[tid]) {
		const auto ticket = joinSignal.ticket();

		if (help() || !sleeps || spring_now() < spinEnd)
			continue;

		taskGroup->ExpectJoiner();
		if (taskGroup->remainingTasks.load() != 0) // sequentially consistent, see ExpectJoiner
			joinSignal.wait(ticket);
	}

	if (!drain) {
		wait.Finish();
		taskGroup->ReleaseToPool();
		return;
	}
	while (taskGroup->IsInJobQueue()) {
		help();
	}
	wait.Finish();

	taskGroup->ResetState(false, taskGroup->IsInTaskPool(), false);
}


// WARNING:
//   leaking the raw pointer *forces* caller to WaitForFinished
//   otherwise task might get deleted while its pointer is still
//   in the queue
void PushTaskGroup(std::shared_ptr<ITaskGroup>&& taskGroup) { PushTaskGroup(taskGroup.get()); }
void PushTaskGroup(ITaskGroup* taskGroup)
{
	// A self-deleting task can finish as soon as enqueue publishes its pointer.
	// Read everything needed for notification before handing it to workers.
	const bool async = taskGroup->IsAsyncTask();
	const bool queuedSlice = taskGroup->IsSliceTask() && !taskGroup->SelfDelete();
	// one thread for a task any may take; only waking all is sure to wake a certain one
	const int wake = (taskGroup->WantedThread() == 0) ? 1 : GetNumThreads();
	auto& queue = (taskGroup->IsHighPriority())
			? taskQueues[ async ][ taskGroup->WantedThread() ]
			: taskQueuesSyncBackground[ async ][ taskGroup->WantedThread() ];

	#if 0
	// fake single-task group, handled by WaitForFinished to
	// avoid a (delete) race-condition between it and DoTask
	if (taskGroup->RemainingTasks() == 1 && !taskGroup->IsAsyncTask())
		return;
	#endif

	taskGroup->SetTimeStamp(spring_now());
	if (queuedSlice)
		taskGroup->AddQueueEntries(1);

	#ifdef USE_BOOST_LOCKFREE_QUEUE
	while (!queue.push(taskGroup));
	#else
	while (!queue.enqueue(taskGroup));
	#endif

	newTasksSignal[async].notify(wake);
}

void PushSlices(ITaskGroup* taskGroup, int entries)
{
	assert(taskGroup->IsSliceTask() && !taskGroup->SelfDelete() && !taskGroup->IsAsyncTask());
	auto& queue = (taskGroup->IsHighPriority() ? taskQueues : taskQueuesSyncBackground)[false][SLICE_QUEUE];

	taskGroup->SetTimeStamp(spring_now());
	taskGroup->AddQueueEntries(entries);

	for (int i = 0; i < entries; ++i)
		while (!queue.enqueue(taskGroup));

	newTasksSignal[false].notify(entries);
}

void NotifyJoiners() { joinSignal.notify(MAX_THREADS); }




static void SpawnThreads(int wantedNumThreads, int curNumThreads)
{
#ifndef UNITSYNC
	if (glThreadSupport) {
		try {
			for (int i = curNumThreads; i < wantedNumThreads; ++i) {
				exitFlags[i] = false;

				workerThreads[false].push_back(new CGameLoadThread(std::bind(&WorkerLoop, i, false)));
				workerThreads[ true].push_back(new CGameLoadThread(std::bind(&WorkerLoop, i,  true)));
			}
		} catch (const opengl_error&) {
			// shared gl context creation failed
			ThreadPool::SetThreadCount(0);

			glThreadSupport = false;
			curNumThreads = ThreadPool::GetNumThreads();
		}
	} else
#endif
	{
		for (int i = curNumThreads; i < wantedNumThreads; ++i) {
			exitFlags[i] = false;

			workerThreads[false].push_back(new spring::thread(std::bind(&WorkerLoop, i, false)));
			workerThreads[ true].push_back(new spring::thread(std::bind(&WorkerLoop, i,  true)));
		}
	}
}

static void KillThreads(int wantedNumThreads, int curNumThreads)
{
	for (int i = curNumThreads - 1; i >= wantedNumThreads && i > 0; --i) {
		exitFlags[i] = true;
	}

	newTasksSignal[false].notify(MAX_THREADS);
	newTasksSignal[ true].notify(MAX_THREADS);

	for (int i = curNumThreads - 1; i >= wantedNumThreads && i > 0; --i) {
		assert(!workerThreads[false].empty());
		assert(!workerThreads[ true].empty());

	#ifndef UNITSYNC
		if (glThreadSupport) {
			{ auto th = reinterpret_cast<CGameLoadThread*>(workerThreads[false].back()); th->join(); delete th; }
			{ auto th = reinterpret_cast<CGameLoadThread*>(workerThreads[ true].back()); th->join(); delete th; }
		} else
	#endif
		{
			{ auto th = reinterpret_cast<spring::thread*>(workerThreads[false].back()); th->join(); delete th; }
			{ auto th = reinterpret_cast<spring::thread*>(workerThreads[ true].back()); th->join(); delete th; }
		}

		workerThreads[false].pop_back();
		workerThreads[ true].pop_back();
	}

	// A pooled group is free again only without an entry left, its work long done.
	const auto drop = [](ITaskGroup* tg) {
		if (tg->IsInTaskPool() && tg->IsSliceTask())
			tg->FinishQueueEntry();
	};

	// play it safe; what any worker may take is lost only with the last one
	const auto drain = [&drop](int i) {
		ITaskGroup* tg = nullptr;

		#ifdef USE_BOOST_LOCKFREE_QUEUE
		while (taskQueues[false][i].pop(tg)) drop(tg);
		while (taskQueues[ true][i].pop(tg)) drop(tg);
		#else
		while (taskQueues[false][i].try_dequeue(tg)) drop(tg);
		while (taskQueues[ true][i].try_dequeue(tg)) drop(tg);
		while (taskQueuesSyncBackground[false][i].try_dequeue(tg)) drop(tg);
		while (taskQueuesSyncBackground[ true][i].try_dequeue(tg)) drop(tg);
		#endif
	};
	for (int i = curNumThreads - 1; i >= wantedNumThreads && i > 0; --i)
		drain(i);
	if (wantedNumThreads <= 1) {
		drain(0);
		drain(SLICE_QUEUE);
	}

	assert((wantedNumThreads != 0) || workerThreads[false].empty());
}


static std::uint32_t FindWorkerThreadCore(std::int32_t index, std::uint32_t availCores, std::uint32_t avoidCores)
{
	// find an unused core for worker-thread <index>
	const auto FindCore = [&index](std::uint32_t targetCores) {
		std::uint32_t workerCore = 1;
		std::int32_t n = index;

		while ((workerCore != 0) && !(workerCore & targetCores))
			workerCore <<= 1;

		// select n'th bit in targetCores
		// counts down because hyper-thread cores are appended to the end
		// and we prefer those for our worker threads (physical cores are
		// preferred for task specific threads)
		while (n--)
			do workerCore <<= 1; while ((workerCore != 0) && !(workerCore & targetCores));

		return workerCore;
	};

	const std::uint32_t threadAvailCore = FindCore(availCores);
	const std::uint32_t threadAvoidCore = FindCore(avoidCores);

	if (threadAvailCore != 0)
		return threadAvailCore;
	// select one of the main-thread cores if no others are available
	if (threadAvoidCore != 0)
		return threadAvoidCore;

	// fallback; use all
	return (~0u);
}




void SetThreadCount(int wantedNumThreads)
{
	const int curNumThreads = GetNumThreads(); // includes main
	const int wtdNumThreads = std::clamp(wantedNumThreads, 1, GetMaxThreads());

	constexpr const char* fmts[] = {
		"[ThreadPool::%s][1] wanted=%d current=%d maximum=%d (init=%d)",
		"[ThreadPool::%s][2] workers=%u",
		"\t[async=%d] threads=%d tasks=%" PRIu64 " {sum,avg}{exec,wait}time={{%.3f, %.3f}, {%.3f, %.3f}}ms",
		"\t\tthread=%d tasks=%" PRIu64 " {sum,min,max,avg}{exec,wait}time={{%.3f, %.3f, %.3f, %.3f}, {%.3f, %.3f, %.3f, %.3f}}ms",
	};

	// total number of tasks executed by pool; total time spent in DoTask
	uint64_t pNumTasksRun [2] = {0lu, 0lu};
	uint64_t pSumExecTimes[2] = {0lu, 0lu};
	uint64_t pSumWaitTimes[2] = {0lu, 0lu};

	LOG(fmts[0], __func__, wantedNumThreads, curNumThreads, GetMaxThreads(), workerThreads[false].empty());

	if (workerThreads[false].empty()) {
		assert(workerThreads[true].empty());

		#ifdef USE_BOOST_LOCKFREE_QUEUE
		taskQueues[false][0].reserve(1024);
		taskQueues[ true][0].reserve(1024);
		#endif

		#ifdef USE_TASK_STATS_TRACKING
		std::lock_guard statsLock(callerStatsMutex);
		for (bool async: {false, true}) {
			for (int i = 0; i < MAX_THREADS; i++) {
				threadStats[async][i].numTasksRun = std::numeric_limits<uint64_t>::min();
				threadStats[async][i].sumExecTime = std::numeric_limits<uint64_t>::min();
				threadStats[async][i].minExecTime = std::numeric_limits<uint64_t>::max();
				threadStats[async][i].maxExecTime = std::numeric_limits<uint64_t>::min();
				threadStats[async][i].sumWaitTime = std::numeric_limits<uint64_t>::min();
				threadStats[async][i].minWaitTime = std::numeric_limits<uint64_t>::max();
				threadStats[async][i].maxWaitTime = std::numeric_limits<uint64_t>::min();
			}
		}
		#endif
	}


	#if (!defined(UNITSYNC) && !defined(UNIT_TEST))
	if (wantedNumThreads != 0) {
		CTimeProfiler::RegisterTimer("ThreadPool::AddTask");
		CTimeProfiler::RegisterTimer("ThreadPool::RunTask");
		CTimeProfiler::RegisterTimer("ThreadPool::WaitFor");
	}
	#endif

	if (curNumThreads < wtdNumThreads) {
		SpawnThreads(wtdNumThreads, curNumThreads);
	} else {
		KillThreads(wtdNumThreads, curNumThreads);
	}

	#if (!defined(UNITSYNC) && !defined(UNIT_TEST))
	if (wantedNumThreads == 0) {
		CTimeProfiler::UnRegisterTimer("ThreadPool::AddTask");
		CTimeProfiler::UnRegisterTimer("ThreadPool::RunTask");
		CTimeProfiler::UnRegisterTimer("ThreadPool::WaitFor");
	}
	#endif


	#ifdef USE_TASK_STATS_TRACKING
	if (workerThreads[false].empty()) {
		assert(workerThreads[true].empty());
		std::lock_guard statsLock(callerStatsMutex);

		for (bool async: {false, true}) {
			for (int i = 0; i < curNumThreads; i++) {
				pNumTasksRun [async] += threadStats[async][i].numTasksRun;
				pSumExecTimes[async] += threadStats[async][i].sumExecTime;
				pSumWaitTimes[async] += threadStats[async][i].sumWaitTime;
			}
		}

		for (bool async: {false, true}) {
			const float pSumExecTime =  pSumExecTimes[async] * 1e-6f;
			const float pSumWaitTime =  pSumWaitTimes[async] * 1e-6f;
			const float pAvgExecTime = (pSumExecTimes[async] * 1e-6f) / std::max(pNumTasksRun[async], uint64_t(1));
			const float pAvgWaitTime = (pSumWaitTimes[async] * 1e-6f) / std::max(pNumTasksRun[async], uint64_t(1));

			LOG(fmts[2], async, curNumThreads, pNumTasksRun[async],  pSumExecTime, pAvgExecTime,  pSumWaitTime, pAvgWaitTime);

			for (int i = 0; i < curNumThreads; i++) {
				const ThreadStats& ts = threadStats[async][i];

				if (ts.numTasksRun == 0)
					continue;

				const float tSumExecTime = ts.sumExecTime * 1e-6f; // ms
				const float tSumWaitTime = ts.sumWaitTime * 1e-6f; // ms
				const float tMinExecTime = ts.minExecTime * 1e-6f; // ms
				const float tMinWaitTime = ts.minWaitTime * 1e-6f; // ms
				const float tMaxExecTime = ts.maxExecTime * 1e-6f; // ms
				const float tMaxWaitTime = ts.maxWaitTime * 1e-6f; // ms
				const float tAvgExecTime = tSumExecTime / std::max(ts.numTasksRun, uint64_t(1));
				const float tAvgWaitTime = tSumWaitTime / std::max(ts.numTasksRun, uint64_t(1));

				LOG(fmts[3], i, ts.numTasksRun,  tSumExecTime, tMinExecTime, tMaxExecTime, tAvgExecTime,  tSumWaitTime, tMinWaitTime, tMaxWaitTime, tAvgWaitTime);
			}
		}
	}
	#endif

	LOG(fmts[1], __func__, static_cast <uint32_t> (workerThreads[false].size()));
}

void SetMaximumThreadCount()
{
	if (workerThreads[false].empty()) {
		workerThreads[false].reserve(MAX_THREADS);
		workerThreads[ true].reserve(MAX_THREADS);

		// NOTE:
		//   do *not* remove, this makes sure the profiler instance
		//   exists before any thread creates a timer that accesses
		//   it on destruction
		#ifndef UNIT_TEST
		CTimeProfiler::GetInstance().ResetState();
		#endif
	}

	if (GetConfigNumWorkers() <= 0)
		return;

	SetThreadCount(GetMaxThreads());
}

/**
 * ThreadPolicyObject
 */

void SetDefaultThreadCount()
{
	#if !defined(THREADPOOL)
	return;
	#endif

	const int threadCount = GetDefaultNumWorkers();
	SetThreadCount(threadCount);

	std::uint32_t systemCores = Threading::GetSystemAffinityMask(threadCount);
	std::uint32_t mainAffinity = systemCores;

	const cpu_topology::ThreadPinPolicy threadPinPolicy = Threading::GetChosenThreadPinPolicy();

	#ifndef UNIT_TEST
	std::uint32_t configAffinity = configHandler->GetUnsigned("SetCoreAffinity");
	mainAffinity &= (configAffinity != 0) ? configAffinity
		: (threadPinPolicy == cpu_topology::THREAD_PIN_POLICY_PER_PERF_CORE)
			? Threading::GetPreferredMainThreadMask(systemCores)
			: 0;
	LOG("[ThreadPool] Main thread affinity requested as 0x%08x", mainAffinity);
	#endif

	std::uint32_t workerAvailCores = systemCores & ~mainAffinity;

	{
		// parallel_reduce now folds over shared_ptrs to futures
		// const auto ReduceFunc = [](std::uint32_t a, std::future<std::uint32_t>& b) -> std::uint32_t { return (a | b.get()); };
		const auto ReduceFunc = [](std::uint32_t a, std::shared_future<std::uint32_t> b) -> std::uint32_t { return (a | (b.get())); };
		const auto AffinityFunc = [&]() -> std::uint32_t {
			const int i = ThreadPool::GetThreadNum();

			// 0 is the source thread, skip
			if (i == 0)
				return 0;

			const std::uint32_t workerCore =
				 (threadPinPolicy == cpu_topology::THREAD_PIN_POLICY_PER_PERF_CORE)
				 ? FindWorkerThreadCore(i - 1, workerAvailCores, mainAffinity)
				 : workerAvailCores;

			char threadName[20];
			std::snprintf(threadName, sizeof(threadName), "Worker %d", i);

			Threading::SetAffinityHelper(threadName, workerCore);
			return workerCore;
		};

		const std::uint32_t poolCoreAffinity = parallel_reduce<SyncTask<decltype(AffinityFunc)>>(AffinityFunc, ReduceFunc);
		const std::uint32_t mainCoreAffinity = ~poolCoreAffinity & systemCores;

		if (mainAffinity == 0)
			mainAffinity = systemCores;

		if (threadPinPolicy == cpu_topology::THREAD_PIN_POLICY_PER_PERF_CORE)
			mainAffinity &= mainCoreAffinity;

		Threading::SetAffinityHelper("Main", mainAffinity);
	}
}



void AddExtJob(spring::thread&& t) {
	for (auto& et: extThreads) {
		if (et.joinable())
			continue;

		et = std::move(t);
		return;
	}

	extThreads.emplace_back(std::move(t));
}

void AddExtJob(std::future<void>&& f) {
	#ifndef _WIN32
	for (auto& ef: extFutures) {
		// find a future whose (void) result is already available, without blocking
		// FIXME: does not currently (august 2017) compile on Windows mingw buildbots
		if (ef.wait_until(std::chrono::system_clock::now() + std::chrono::seconds(0)) != std::future_status::ready)
			continue;

		ef = std::move(f);
		return;
	}
	#endif

	extFutures.emplace_back(std::move(f));
}

static void JoinExtThreads() {
	for (auto& t: extThreads) {
		t.join();
	}

	extThreads.clear();
}

static void GetExtFutures() {
	for (auto& f: extFutures) {
		f.get();
	}

	extFutures.clear();
}

void ClearExtJobs() {
	JoinExtThreads();
	GetExtFutures();
}

}

#endif
