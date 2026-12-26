/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _THREADPOOL_H
#define _THREADPOOL_H

#include <thread>

#ifndef THREADPOOL
#include <functional>
#include <future>
#include "System/Threading/SpringThreading.h"

namespace ThreadPool {
	template<class F, class... Args>
	static auto Enqueue(F&& f, Args&&... args)
	-> std::shared_future<std::invoke_result_t<F, Args...>>
	{
		return std::shared_future(std::async(std::launch::deferred, std::forward<F>(f), std::forward<Args>(args)...));
	}

	static inline void AddExtJob(spring::thread&& t) { t.join(); }
	static inline void AddExtJob(std::future<void>&& f) { f.get(); }
	static inline void ClearExtJobs() {}

	static inline void SetMaximumThreadCount() {}
	static inline void SetDefaultThreadCount() {}
	static inline void SetThreadCount(int num) {}
	static inline int GetThreadNum() { return 0; }
	static inline int IsInMultiThreadedSection() { return false; }
	static inline void SetInMultiThreadedSection(const bool ignored) {}
	static inline int GetMaxThreads() { return 1; }
	static inline int GetNumThreads() { return 1; }
	static inline bool HasThreads() { return false; }

	static constexpr int MAX_THREADS = 1;
}

template <bool everyThread = false, typename F>
static inline void for_mt(int start, int end, int step, F&& f)
{
	for (int i = start; i < end; i += step) {
		f(i);
	}
}

template <typename F>
static inline void for_mt(int start, int end, F&& f)
{
	for_mt(start, end, 1, std::move(f));
}

template <typename F>
static inline void for_mt_background(int start, int end, int step, F&& f)
{
	for (int i = start; i < end; i += step) {
		f(i);
	}
}

template <typename F>
static inline void for_mt_background(int start, int end, F&& f)
{
	for_mt(start, end, 1, std::move(f));
}

template <typename F>
static inline void wait_for_mt_background(F taskGroup)
{
	return;
}


template <typename F>
static inline void for_mt_chunk(int b, int e, F&& f, int chunkSize = 0)
{
	for_mt(b, e, f);
}

static inline void parallel(const std::function<void()>&& f)
{
	f();
}

template<class F, class G>
static inline auto parallel_reduce(F&& f, G&& g) -> std::invoke_result_t<F>
{
	return f();
}

#else

#include "System/Platform/Threading.h"
#include "System/SimRenderState.h"
#include "System/Threading/SpringThreading.h"

#include  <array>
#include <vector>
#include <numeric>
#include <atomic>

#undef gt
#include <memory>

#ifdef UNITSYNC
	#undef SCOPED_MT_TIMER
	#define SCOPED_MT_TIMER(x)
#else
	#include "System/TimeProfiler.h"
#endif

class ITaskGroup;
namespace ThreadPool {
	template<class F, class... Args>
	static auto Enqueue(F&& f, Args&&... args)
	-> std::shared_future<std::invoke_result_t<F, Args...>>;

	void AddExtJob(spring::thread&& t);
	void AddExtJob(std::future<void>&& f);
	void ClearExtJobs();

	void PushTaskGroup(ITaskGroup* taskGroup);
	void PushTaskGroup(std::shared_ptr<ITaskGroup>&& taskGroup);
	// `drain`: also wait until every worker queue has released its entry of the group, so the
	// caller may reset it at once. A pooled group need not: its pool skips a group whose entries
	// are still queued (SPRING_THREADPOOL_DRAIN=1 drains anyway, as before).
	void WaitForFinished(std::shared_ptr<ITaskGroup>&& taskGroup, bool drain = true);
	bool DrainPooledGroups();

	template<typename T>
	inline void PushTaskGroup(std::shared_ptr<T>& taskGroup) { PushTaskGroup(std::move(std::static_pointer_cast<ITaskGroup>(taskGroup))); } //FIXME std::move? doesn't it delete the original arg?
	template<typename T>
	inline void WaitForFinished(std::shared_ptr<T>& taskGroup, bool drain = true) { WaitForFinished(std::move(std::static_pointer_cast<ITaskGroup>(taskGroup)), drain); }

	void SetMaximumThreadCount();
	void SetDefaultThreadCount();
	void SetThreadCount(int num);
	int GetThreadNum();
	int IsInMultiThreadedSection();
	void SetInMultiThreadedSection(const bool value);
	bool HasThreads();
	int GetMaxThreads();
	int GetNumThreads();

	// Hands `entries` shares of a loop to whichever workers are free and wakes that many.
	void PushSlices(ITaskGroup* taskGroup, int entries);
	// Wakes the callers that sleep until their loop is finished.
	void NotifyJoiners();

	static constexpr int MAX_THREADS = 32;
	// The queue of loops' shares, beside the global one [0] and one per worker.
	static constexpr int SLICE_QUEUE = MAX_THREADS;

	// What one parallel loop in the code has cost lately, over all threads. A loop that takes less
	// time than waking the workers for it runs on its caller. The choice changes only which threads
	// do the work, as the number of cores does: never what a loop computes.
	class LoopCost {
	public:
		// Two or more wake-ups and the wait for the last worker come to about this much.
		static constexpr int64_t WORTH_WAKING_NS = 50000;

		bool RunsOnCaller(int items) const {
			const int64_t seen = seenItems.load(std::memory_order_relaxed);
			// never measured: as before
			return seen > 0 && busyNs.load(std::memory_order_relaxed) / seen * items < WORTH_WAKING_NS;
		}
		void AddItems(int items) {
			// halved now and then, so the average follows the match
			if ((runs.fetch_add(1, std::memory_order_relaxed) & 15) == 15) {
				seenItems.store(seenItems.load(std::memory_order_relaxed) / 2, std::memory_order_relaxed);
				busyNs.store(busyNs.load(std::memory_order_relaxed) / 2, std::memory_order_relaxed);
			}
			seenItems.fetch_add(items, std::memory_order_relaxed);
		}
		void AddTime(int64_t ns) { busyNs.fetch_add(ns, std::memory_order_relaxed); }

	private:
		std::atomic<int64_t> busyNs{0};
		std::atomic<int64_t> seenItems{0};
		std::atomic<uint32_t> runs{0};
	};
}


struct MultithreadedSection {
	MultithreadedSection() {
		ThreadPool::SetInMultiThreadedSection(true);
	}

	~MultithreadedSection() {
		ThreadPool::SetInMultiThreadedSection(false);
	}
};


class ITaskGroup
{
public:
	ITaskGroup(const bool getid = true, const bool pooled = false): id(getid ? lastId.fetch_add(1) : -1u), ts(0) {
		ResetState(!pooled, pooled, false);
	}

	virtual ~ITaskGroup() {
		assert(AllowDelete());
	}

	virtual bool IsAsyncTask() const { return false; }
	virtual bool IsSliceTask() const { return false; }
	virtual bool ExecuteStep(int tid) = 0;
	virtual bool SelfDelete() const { return false; }
	virtual bool IsHighPriority() const { return true; }
	virtual bool ShouldReschedule() const { return false; }

	uint64_t ExecuteLoop(int tid, bool wffCall) {
		const spring_time t0 = spring_now();

		#if !defined(UNITSYNC) && !defined(UNIT_TEST) && !defined(DEDICATED)
		auto& renderView = SimRenderBridge::detail::renderSnapshot;
		auto& simTask = SimRenderBridge::detail::isSimTask;
		const auto* previousView = renderView;
		const bool previousTask = simTask;
		renderView = IsAsyncTask() ? nullptr : renderSnapshot;
		simTask = !IsAsyncTask() && simulationTask;
		#endif
		while (ExecuteStep(tid));
		#if !defined(UNITSYNC) && !defined(UNIT_TEST) && !defined(DEDICATED)
		renderView = previousView;
		simTask = previousTask;
		#endif

		const spring_time t1 = spring_now();
		const spring_time dt = t1 - t0;

		if (loopCost != nullptr)
			loopCost->AddTime(dt.toNanoSecsi());

		if (IsSliceTask()) {
			// inTaskQueue would be set to false prematurely by the
			// first slice to finish, let it be handled by WFF which
			// blocks until all threads are
			if (!wffCall)
				return (dt.toNanoSecsi());

			inTaskQueue.store(false);
		} else {
			// do not set this to false from WFF, defeats the purpose
			if (!wffCall) {
				assert(inTaskQueue.load());
				inTaskQueue.store(wffCall);
			}
		}

		if (SelfDelete()) {
			// store *after* the check in both branches, avoids UAF
			// async-tasks can never have a parent waiting for them
			execLoopDone.store(true);
			delete this;
		} else {
			execLoopDone.store(ExecLoopDone() || !wffCall);
		}

		return (dt.toNanoSecsi());
	}

	// The final task decrement releases callback writes. Waiting callers must
	// acquire that publication before reading results or reusing the group.
	bool IsFinished() const { assert(remainingTasks.load() >= 0); return (remainingTasks.load(std::memory_order_acquire) == 0); }
	bool IsInJobQueue() const {
		return inTaskQueue.load(std::memory_order_acquire) ||
			outstandingQueueEntries.load(std::memory_order_acquire) != 0;
	}
	// Slice groups are published to multiple worker queues. A completed
	// callback does not mean every queue has released its raw group pointer.
	void AddQueueEntries(int count) { outstandingQueueEntries.fetch_add(count, std::memory_order_relaxed); }
	void FinishQueueEntry() {
		assert(outstandingQueueEntries.load() > 0);
		outstandingQueueEntries.fetch_sub(1, std::memory_order_release);
	}
	bool IsInTaskPool() const { return ((taskPoolMask.load(std::memory_order_relaxed) & (1 << 0)) != 0); }
	bool IsInPoolUse() const { return ((taskPoolMask.load(std::memory_order_relaxed) & (1 << 1)) != 0); }

	// Deletion must also acquire the worker's last object access, after its
	// callback and queue bookkeeping, rather than just task completion.
	bool ExecLoopDone() const { return (execLoopDone.load(std::memory_order_acquire)); }
	// pooled tasks are deleted only when their pool dies (on exit) which is always allowed
	bool AllowDelete() const { return (IsFinished() && ((!IsInJobQueue() && ExecLoopDone()) || IsInTaskPool())); }

	int RemainingTasks() const { return remainingTasks; }
	int WantedThread() const { return wantedThread; }

	bool WaitFor(const spring_time& rel_time) const {
		const auto end = spring_now() + rel_time;
		while (!IsFinished() && (spring_now() < end));
		return IsFinished();
	}

	uint32_t GetId() const { return id; }
	uint64_t GetDeltaTime(const spring_time t0) const {
		const uint64_t t1 = ts.load();
		return (std::max(t1, uint64_t(t0.toNanoSecsi())) - t1);
	}

	void UpdateId() { id = lastId.fetch_add(1); }
	void SetLoopCost(ThreadPool::LoopCost* cost) { loopCost = cost; }

	// A caller about to sleep until the group is finished, and the thread that finishes the last
	// item. Sequentially consistent: the caller sees the group finished, or the thread sees the caller.
	void ExpectJoiner() { joiner.store(true); }
	void FinishItem() {
		if (remainingTasks.fetch_sub(1) == 1 && joiner.load())
			ThreadPool::NotifyJoiners();
	}
	void SetTimeStamp(const spring_time t) { ts = t.toNanoSecsi(); }

	// A pooled group finished without draining its queue entries: no longer in use, and
	// reset by its pool once no queue holds it.
	void ReleaseToPool() { taskPoolMask.store(taskPoolMask.load() & (1 << 0)); }

	void ResetState(bool queued, bool pooled, bool inuse) {
		assert(outstandingQueueEntries.load() == 0);
		#if !defined(UNITSYNC) && !defined(UNIT_TEST) && !defined(DEDICATED)
		renderSnapshot = queued ? SimRenderBridge::RenderSnapshotPtr() : nullptr;
		simulationTask = queued && SimRenderBridge::IsSimulationContext();
		#endif
		remainingTasks.store(0);
		wantedThread.store(0);
		taskPoolMask.store(((1 * pooled) << 0) + ((1 * inuse) << 1));
		joiner.store(false);
		loopCost = nullptr;

		inTaskQueue.store(queued);
		execLoopDone.store(false);
	}

public:
	std::atomic_int remainingTasks;
	std::atomic_int wantedThread; // if 0 (default), task will be executed by an arbitrary thread
	std::atomic_int taskPoolMask; // whether this task is managed (owned) and in use by a TaskPool

	std::atomic_bool inTaskQueue; // whether this task is still in a thread's queue
	std::atomic_bool execLoopDone; // whether the thread running this task is about to exit ExecLoop

private:
	#if !defined(UNITSYNC) && !defined(UNIT_TEST) && !defined(DEDICATED)
	const SimRenderBridge::RenderSnapshot* renderSnapshot = nullptr;
	bool simulationTask = false;
	#endif
	std::atomic_int outstandingQueueEntries{0};
	std::atomic_bool joiner{false};
	ThreadPool::LoopCost* loopCost = nullptr;
	static std::atomic_uint lastId;

	std::atomic<uint32_t> id;
	std::atomic<uint64_t> ts; // timestamp (ns)
};


template<class F, class... Args>
class AsyncTask: public ITaskGroup
{
public:
	using return_type = std::invoke_result_t<F, Args...>;

	AsyncTask(F f, Args... args) : selfDelete(true) {
		task = std::make_shared<std::packaged_task<return_type()>>(std::bind(f, std::forward<Args>(args)...));
		result = std::move(task->get_future());

		remainingTasks += 1;
	}

	bool IsAsyncTask() const override { return true; }
	bool SelfDelete() const override { return (selfDelete.load()); }
	bool ExecuteStep(int tid) override {
		// note: *never* called from WaitForFinished
		(*task)();
		remainingTasks -= 1;
		return false;
	}

	// FIXME: rethrow exceptions some time
	std::shared_future<return_type> GetFuture() { assert(result.valid()); return std::move(result); }

public:
	// if true, we are not managed by a shared_ptr
	std::atomic<bool> selfDelete;

	std::shared_ptr<std::packaged_task<return_type()>> task;
	std::shared_future<return_type> result;
};


template<class F, class... Args>
class SyncTask: public ITaskGroup
{
public:
	using return_type = std::invoke_result_t<F, Args...>;

	SyncTask(F f, Args... args) : selfDelete(true) {
		task = std::make_shared<std::packaged_task<return_type()>>(std::bind(f, std::forward<Args>(args)...));
		result = std::move(task->get_future());

		remainingTasks += 1;
	}

	bool SelfDelete() const override { return (selfDelete.load()); }
	bool ExecuteStep(int tid) override {
		// note: *never* called from WaitForFinished
		(*task)();
		remainingTasks -= 1;
		return false;
	}

	// FIXME: rethrow exceptions some time
	std::shared_future<return_type> GetFuture() { assert(result.valid()); return std::move(result); }

public:
	// if true, we are not managed by a shared_ptr
	std::atomic<bool> selfDelete;

	std::shared_ptr<std::packaged_task<return_type()>> task;
	std::shared_future<return_type> result;
};


template<class F, typename R = int, class... Args>
class TTaskGroup: public ITaskGroup
{
public:
	TTaskGroup(const int num = 0) : curtask(0) {
		results.reserve(num);
		tasks.reserve(num);
	}

	typedef R return_type;

	void Enqueue(F f, Args... args)
	{
		auto task = std::make_shared<std::packaged_task<return_type()>>(std::bind(f, std::forward<Args>(args)...));
		results.emplace_back(std::move(task->get_future()));
		tasks.emplace_back(task);
		remainingTasks.fetch_add(1, std::memory_order_release);
	}


	bool ExecuteStep(int tid) override
	{
		const int pos = curtask.fetch_add(1, std::memory_order_relaxed);

		if (pos < tasks.size()) {
			tasks[pos]();
			remainingTasks.fetch_sub(1, std::memory_order_release);
			return true;
		}

		return false;
	}

	template<typename G>
	return_type GetResult(const G&& g) {
		return std::accumulate(results.begin(), results.end(), 0, g);
	}

public:
	std::atomic<int> curtask;
	std::vector<std::function<void()>> tasks;
	std::vector<std::future<return_type>> results;
};




template<class F, typename ...Args>
class TTaskGroup<F, void, Args...>: public ITaskGroup
{
public:
	TTaskGroup(const int num = 0) : curtask(0) {
		tasks.reserve(num);
	}

	void Enqueue(F f, Args... args)
	{
		tasks.emplace_back(std::bind(f, args...));
		remainingTasks.fetch_add(1, std::memory_order_release);
	}

	bool ExecuteStep(int tid) override
	{
		const int pos = curtask.fetch_add(1, std::memory_order_relaxed);

		if (pos < tasks.size()) {
			tasks[pos]();
			remainingTasks.fetch_sub(1, std::memory_order_release);
			return true;
		}

		return false;
	}

public:
	std::atomic<int> curtask;
	std::vector<std::function<void()>> tasks;
};


template<class F>
class TTaskGroup<F, void>: public ITaskGroup
{
public:
	TTaskGroup(const int num = 0) : curtask(0) {
		tasks.reserve(num);
	}

	void Enqueue(F f)
	{
		tasks.emplace_back(f);
		remainingTasks.fetch_add(1, std::memory_order_release);
	}

	bool ExecuteStep(int tid) override
	{
		const int pos = curtask.fetch_add(1, std::memory_order_relaxed);

		if (pos < tasks.size()) {
			tasks[pos]();
			remainingTasks.fetch_sub(1, std::memory_order_release);
			return true;
		}

		return false;
	}

public:
	std::atomic<int> curtask;
	std::vector<std::function<void()>> tasks;
};


template<typename F, typename ...Args>
class TaskGroup: public TTaskGroup<F, decltype(std::declval<F>()((std::declval<Args>())...)), Args...> {
public:
	typedef decltype(std::declval<F>()((std::declval<Args>())...)) R;

	TaskGroup(const int num = 0) : TTaskGroup<F, R, Args...>(num) {}
};




#if 0
template<typename F, typename return_type = int, typename... Args>
class TParallelTaskGroup: public TTaskGroup<F, return_type, Args...>
{
public:
	TParallelTaskGroup(const int num = 0) : TTaskGroup<F, return_type, Args...>(num) {
		uniqueTasks.fill(nullptr);
	}

	void EnqueueUnique(const int threadNum, F& f, Args... args)
	{
		auto task = std::make_shared< std::packaged_task<return_type()> >(std::bind(std::forward<F>(f), std::forward<Args>(args)...));

		this->results.emplace_back(task->get_future());
		this->remainingTasks += 1;

		// NOTE:
		//   here we want task <task> to be executed by thread <threadNum>
		//   this does not actually happen, thread i can call ExecuteStep
		//   multiple times while thread j never calls it (because any TG
		//   is pulled from the queue *once*, by a random thread) meaning
		//   we will have leftover unexecuted tasks and hang
		uniqueTasks[threadNum] = [=](){ (*task)(); };
	}

	bool ExecuteStep(int tid) override
	{
		auto& func = uniqueTasks[ThreadPool::GetThreadNum()];

		// does nothing when num=0 except return false (no change to remainingTasks)
		if (func == nullptr)
			return TTaskGroup<F, return_type, Args...>::ExecuteStep(tid);

		// no need to make threadsafe; each thread has its own container
		func();
		func = nullptr;

		if (!this->IsFinished()) {
			this->remainingTasks -= 1;
			return true;
		}

		return false;
	}

public:
	std::array<std::function<void()>, ThreadPool::MAX_THREADS> uniqueTasks;
};
#endif


#if 0
template<typename F, typename ...Args>
class ParallelTaskGroup: public TParallelTaskGroup<F, decltype(std::declval<F>()((std::declval<Args>())...)), Args...> {
public:
	typedef decltype(std::declval<F>()((std::declval<Args>())...)) R;

	ParallelTaskGroup(const int num = 0) : TParallelTaskGroup<F, R, Args...>(num) {}
};
#endif




#if 0
template<typename F>
class Parallel2TaskGroup: public ITaskGroup
{
public:
	Parallel2TaskGroup(bool pooled) : ITaskGroup(false, pooled) {
		// uniqueTasks.fill(false);
	}


	void Enqueue(F& func)
	{
		f = func;
		remainingTasks = ThreadPool::GetNumThreads();

		uniqueTasks.fill(false);
	}

	// NOTE:
	//   as written, this can only work *by accident* if 1) the thread
	//   that executes it in DoTask has a different id than the one in
	//   WaitForFinished and 2) the pool contains at most two threads
	//   (three or more will inevitably cause a hang, same conditions
	//   as TParallelTaskGroup)
	bool ExecuteStep(int tid) override
	{
		auto& ut = uniqueTasks[ThreadPool::GetThreadNum()];

		if (!ut) {
			// no need to make threadsafe; each thread has its own container
			ut = true;
			f();

			remainingTasks -= 1;
			return (!IsFinished());
		}

		return false;
	}

public:
	std::array<bool, ThreadPool::MAX_THREADS> uniqueTasks;
	std::function<void()> f;
};

#else

template<typename F>
class Parallel2TaskGroup: public ITaskGroup
{
public:
	typedef  TTaskGroup<F, void>  ChildTaskType;

	Parallel2TaskGroup(bool pooled) : ITaskGroup(false, pooled) {}

	void Enqueue(F& func)
	{
		// note: GNT counts main so we would be short one worker
		// (final task would never be executed and hang the pool)
		remainingTasks.store(ThreadPool::GetNumThreads() - 1);

		childTasks.clear();
		childTasks.reserve(remainingTasks);

		for (int i = 0; i < remainingTasks; i++) {
			auto task = std::make_shared<ChildTaskType>(1);

			task->Enqueue(func);
			task->wantedThread.store(1 + i % (ThreadPool::GetNumThreads() - 1));

			childTasks.push_back(task);
			ThreadPool::PushTaskGroup(task);
		}
	}

	bool ExecuteStep(int tid) override
	{
		bool isFinished = true;

		for (size_t n = 0; n < childTasks.size(); n++) {
			isFinished &= childTasks[n]->AllowDelete();
		}

		if (!isFinished)
			return true;

		// P2TG's are never actually in the queue, let WFF terminate
		inTaskQueue.store(false);
		remainingTasks.store(0);

		childTasks.clear();
		return false;
	}

private:
	std::vector< std::shared_ptr<ITaskGroup> > childTasks;
};
#endif



#if 0
template<typename F>
class ForTaskGroup: public ITaskGroup
{
public:
	typedef  TTaskGroup<F, void, int>  ChildTaskType;

	ForTaskGroup(bool pooled) : ITaskGroup(false, pooled) {}

	void Enqueue(const int from, const int to, const int step, F& func)
	{
		assert(to >= from);

		remainingTasks.store((step == 1) ? (to - from) : ((to - from + step - 1) / step));

		childTasks.clear();
		childTasks.reserve(remainingTasks);

		for (int i = 0; i < remainingTasks; i++) {
			auto task = std::make_shared<ChildTaskType>(1);

			task->Enqueue(func, from + (step * i));
			task->wantedThread.store(1 + i % (ThreadPool::GetNumThreads() - 1));

			childTasks.push_back(task);
			ThreadPool::PushTaskGroup(task);
		}
	}


	bool ExecuteStep(int tid) override
	{
		bool isFinished = true;

		for (size_t n = 0; n < childTasks.size(); n++) {
			isFinished &= (childTasks[n]->IsFinished() && !childTasks[n]->IsInJobQueue());
		}

		if (!isFinished)
			return true;

		remainingTasks.store(0);
		childTasks.clear();
		return false;
	}

private:
	std::vector< std::shared_ptr<ITaskGroup> > childTasks;
};

#else

template<typename F>
class ForTaskGroup: public ITaskGroup
{
public:
	typedef  TTaskGroup<F, void, int>  ChildTaskType;

	ForTaskGroup(bool pooled) : ITaskGroup(false, pooled) {}

	void Enqueue(const int from, const int to, const int step, F& func)
	{
		assert(to >= from);

		remainingTasks.store((step == 1) ? (to - from) : ((to - from + step - 1) / step));
		ctr.store(0);

		this->from = from;
		this->to   = to;
		this->step = step;
		this->func = func;
	}

	bool IsSliceTask() const override { return true; }
	bool ExecuteStep(int tid) override
	{
		const int i = from + (step * ctr.fetch_add(1, std::memory_order_relaxed));

		if (i < to) {
			func(i);
			FinishItem();
			return true;
		}

		return false;
	}

protected:
	std::atomic<int> ctr;
	std::function<void(const int)> func;

	int from;
	int to;
	int step;
};

template<typename F>
class ForBackgroundTaskGroup : public ForTaskGroup<F>
{
public:
	ForBackgroundTaskGroup(bool pooled) : ForTaskGroup<F>(pooled) {}
	bool IsHighPriority() const override { return false; }
	// Back in the queue only while an item is untaken: once every item is out, an entry put back
	// would only cycle through the workers until the last item ends (tens of thousands of turns a
	// frame under long jobs), and the group's waiter waits on its items, not its entries.
	bool ShouldReschedule() const override
	{
		return this->from + this->step * this->ctr.load(std::memory_order_relaxed) < this->to;
	}

	bool ExecuteStep(int tid) override
	{
		const int i = this->from + (this->step * this->ctr.fetch_add(1, std::memory_order_relaxed));

		if (i < this->to) {
			this->func(i);
			this->FinishItem();
			return (tid == 0); // If the main thread is doing this, then the activity is no longer a background task.
		}

		// Only carries a single step. It should be rescheduled if needed. This is necessary to allow high priority
		// items to be processed in preference.
		return false;
	}
};

#endif


template <template<typename> class TG, typename F>
struct TaskPool {
	typedef TG<F> FuncTaskGroup;
	typedef std::shared_ptr<FuncTaskGroup> FuncTaskGroupPtr;

	// more than 256 nested for_mt's or parallel's should be uncommon
	std::array<FuncTaskGroupPtr, 256> tgPool;
	std::atomic_int pos = {0};

	TaskPool() {
		for (size_t i = 0; i < tgPool.size(); ++i) {
			tgPool[i] = FuncTaskGroupPtr(new FuncTaskGroup(true));
		}
	}


	// A free group, or none when every group is in use or still queued.
	FuncTaskGroupPtr TryGetTaskGroup() {
		// A group whose last use returned without draining (WaitForFinished's `drain`) may still
		// sit in a busy worker's queue: take the next one free.
		for (size_t tries = 0; tries < tgPool.size(); ++tries) {
			auto tg = tgPool[pos.fetch_add(1) % tgPool.size()];
			if (tg->IsInJobQueue() || tg->IsInPoolUse())
				continue;
			assert(tg->IsFinished());
			assert(tg->IsInTaskPool());
			tg->ResetState(true, true, true);
			return tg;
		}
		return {};
	}

	FuncTaskGroupPtr GetTaskGroup() {
		if (auto tg = TryGetTaskGroup())
			return tg;
		auto tg = tgPool[pos.fetch_add(1) % tgPool.size()];
		while (tg->IsInJobQueue())
			std::this_thread::yield();
		assert(tg->IsFinished());
		assert(tg->IsInTaskPool());
		tg->ResetState(true, true, true);
		return tg;
	}
};


// `everyThread`: the items wait for each other (a barrier), so each needs a thread of its own.
template <bool everyThread = false, typename F>
static inline void for_mt(int start, int end, int step, F&& f)
{
	MultithreadedSection mtSection;

	static ThreadPool::LoopCost cost;
	const int items = (end > start) ? (end - start + step - 1) / step : 0;

	if (!ThreadPool::HasThreads() || items <= 1) {
		for (int i = start; i < end; i += step) {
			f(i);
		}
	}
	else {
		if (!everyThread && cost.RunsOnCaller(items)) {
			// Its last runs were short. One that is not gives the workers what is left of it.
			const spring_time t0 = spring_now();
			int64_t ns = 0;
			int done = 0;
			for (int batch = 1; done < items && ns < ThreadPool::LoopCost::WORTH_WAKING_NS; batch *= 2) {
				for (const int until = done + std::min(batch, items - done); done < until; ++done, start += step) {
					f(start);
				}
				ns = (spring_now() - t0).toNanoSecsi();
			}
			cost.AddItems(done);
			cost.AddTime(ns);

			if (done == items)
				return;
		}

		SCOPED_MT_TIMER("ThreadPool::AddTask");

		// static, so TaskGroup's are recycled
		static TaskPool<ForTaskGroup, F> pool;
		auto taskGroup = pool.GetTaskGroup();

		taskGroup->Enqueue(start, end, step, f);
		taskGroup->UpdateId();
		taskGroup->SetLoopCost(&cost);
		const int shared = (end - start + step - 1) / step;
		cost.AddItems(shared);

		assert(taskGroup->IsInJobQueue());

		// a share for each worker that can find an item beside this thread
		if (shared > 1)
			ThreadPool::PushSlices(taskGroup.get(), std::min(shared - 1, ThreadPool::GetNumThreads() - 1));

		// make calling thread also run ExecuteLoop; return once the work is done, not once
		// every worker (one may be busy with a long background task) has dequeued its entry
		ThreadPool::WaitForFinished(taskGroup, ThreadPool::DrainPooledGroups());
	}
}

// Schedule Synced, background task. This is a task that will break between each execution step to let other sync tasks
// take priority. The purpose for this task is to run while other systems are, using any available worker threads. Only
// tasks that can run in complete isolation from the rest of the simulation can use this. Only QTPFS Path Searching
// meets this criteria. If we need multiple systems to make use of this then we may need to revisit the rescheduling
// logic because the background tasks will likely interleave their execution steps, which won't be ideal for
// performance.
// Background synced tasks will take priority over unsynced threading tasks.
template <typename F>
static inline auto for_mt_background(int start, int end, int step, F&& f)
{
	// mt section delcaration is not needed here because the main thread won't be working on the mt tasks here.

	if (!ThreadPool::HasThreads() || ((end - start) < step)) {
		for (int i = start; i < end; i += step) {
			f(i);
		}
		typename TaskPool<ForBackgroundTaskGroup, F>::FuncTaskGroupPtr emptyPtr;
		return emptyPtr;
	}
	else {
		SCOPED_MT_TIMER("ThreadPool::AddTask");

		// static, so TaskGroup's are recycled
		static TaskPool<ForBackgroundTaskGroup, F> pool;
		auto taskGroup = pool.TryGetTaskGroup();
		if (!taskGroup) {
			// Every group is held by work not joined yet, and a caller joins its groups only when
			// it needs their results (Wasm jobs up to 300 frames later): waiting here for one
			// could wait for this caller itself. Run the work here instead.
			for (int i = start; i < end; i += step) {
				f(i);
			}
			return taskGroup;
		}

		taskGroup->Enqueue(start, end, step, f);
		taskGroup->UpdateId();

		assert(taskGroup->IsInJobQueue());

		const int items = (end - start + step - 1) / step;
		ThreadPool::PushSlices(taskGroup.get(), std::min(items, ThreadPool::GetNumThreads() - 1));

		// This will not wait for the task group to finish.
		return taskGroup;
	}
}


template <typename F>
static inline void for_mt(int start, int end, F&& f)
{
	for_mt(start, end, 1, f);
}

template <typename F>
static inline auto for_mt_background(int start, int end, F&& f)
{
	return for_mt_background(start, end, 1, f);
}


template <typename F>
static inline void wait_for_mt_background(F taskGroup)
{
	MultithreadedSection mtSection;

	if (!ThreadPool::HasThreads())
		return;

	SCOPED_MT_TIMER("ThreadPool::AddTask");

	// make calling thread also run ExecuteLoop; as in for_mt, not waiting for workers that have
	// nothing left to do but dequeue their entry: one without a CPU core takes long to
	ThreadPool::WaitForFinished(taskGroup, ThreadPool::DrainPooledGroups());
}


template <typename F>
static inline void for_mt_chunk(int b, int e, F&& f, int minChunkSize = 1, int maxChunkSize = std::numeric_limits<int>::max())
{
	MultithreadedSection mtSection;

	const int numElems = e - b;
	if (numElems <= 0)
		return;

	static const int maxThreads = ThreadPool::GetNumThreads();

	const int chunkSize = std::clamp(numElems / maxThreads + (numElems % maxThreads != 0), minChunkSize, maxChunkSize);
	const int numThreads = numElems / chunkSize + (numElems % chunkSize != 0);

	if (numThreads == 1) {
		for (int i = b; i < e; ++i)
			f(i);

		return;
	}

	for_mt(0, numThreads, 1, [&f, b, e, chunkSize](const int jobId) {
		const int bb = b + jobId * chunkSize;
		const int ee = std::min(bb + chunkSize, e);

		for (int i = bb; i < ee; ++i)
			std::forward<F>(f)(i);
	});
}


template <typename F>
static inline void parallel(F&& f)
{
	MultithreadedSection mtSection;

	if (!ThreadPool::HasThreads())
		return f();

	SCOPED_MT_TIMER("ThreadPool::AddTask");

	// static, so TaskGroup's are recycled
	static TaskPool<Parallel2TaskGroup, F> pool;
	auto taskGroup = pool.GetTaskGroup();

	taskGroup->Enqueue(f);
	taskGroup->UpdateId();

	assert(taskGroup->IsInJobQueue());

	// note: child-tasks are pushed, parent itself should not be
	// ThreadPool::PushTaskGroup(taskGroup);
	ThreadPool::WaitForFinished(taskGroup);
}


template<typename TaskType, class F, class G>
static inline auto parallel_reduce(F&& f, G&& g) -> std::invoke_result_t<F>
{
	MultithreadedSection mtSection;

	if (!ThreadPool::HasThreads())
		return f();

	SCOPED_MT_TIMER("ThreadPool::AddTask");

	using RetType = std::invoke_result_t<F>;
	using FoldType = std::shared_future<RetType>;

	std::array<TaskType*, ThreadPool::MAX_THREADS> tasks;
	std::array<FoldType, ThreadPool::MAX_THREADS> results;

	// NOTE:
	//   results become available in TaskType::ExecuteStep, and can allow
	//   accumulate to return (followed by tasks going out of scope) before
	//   ExecuteStep's themselves have returned --> premature task deletion
	//   if shared_ptr were used (all tasks *must* have exited ExecuteLoop)
	//
	tasks[0] = new TaskType(std::forward<F>(f));
	results[0] = std::move(tasks[0]->GetFuture());

	// first job in a reduction usually wants to run on the main thread
	tasks[0]->ExecuteLoop(0, false);

	// need to push N individual tasks; see NOTE in TParallelTaskGroup
	for (size_t i = 1, n = ThreadPool::GetNumThreads(); i < n; ++i) {
		tasks[i] = new TaskType(std::forward<F>(f));
		results[i] = std::move(tasks[i]->GetFuture());

		// tasks[i]->selfDelete.store(false);
		tasks[i]->wantedThread.store(i);

		ThreadPool::PushTaskGroup(tasks[i]);
	}

	return (std::accumulate(results.begin(), results.begin() + ThreadPool::GetNumThreads(), 0, g));
}




namespace ThreadPool {
	template<class F, class... Args>
	static inline auto Enqueue(F&& f, Args&&... args)
	-> std::shared_future<std::invoke_result_t<F, Args...>>
	{
		using return_type = std::invoke_result_t<F, Args...>;

		if (!ThreadPool::HasThreads()) {
			// directly process when there are no worker threads
			auto task = std::make_shared< std::packaged_task<return_type()> >(std::bind(f, args ...));
			std::shared_future<return_type> fut = std::move(task->get_future());
			(*task)();
			return fut;
		}

		// can not use shared_ptr here, make async tasks delete themselves instead
		// auto task = std::make_shared<AsyncTask<F, Args...>>(std::forward<F>(f), std::forward<Args>(args)...);
		auto task = new AsyncTask<F, Args...>(std::forward<F>(f), std::forward<Args>(args)...);
		auto fut = task->GetFuture();

		ThreadPool::PushTaskGroup(task);
		return fut;
	}
}

#endif
#endif
