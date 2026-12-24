/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <algorithm>
#include <climits>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

#include "System/TimeProfiler.h"
#include "System/FrameStallSpans.h"
#include "System/GlobalRNG.h"
#include "System/StringHash.h"
#include "System/Log/ILog.h"
#include "System/SimRenderState.h"
#include "System/Threading/SpringThreading.h"

#ifdef THREADPOOL
	#include "System/Threading/ThreadPool.h"
#endif

using ProfileMutexType = spring::mutex; //spring::spinlock
using HashNamMutexType = spring::mutex; //spring::spinlock

static ProfileMutexType profileMutex;
static HashNamMutexType hashToNameMutex;
static spring::unordered_map<unsigned, std::string> hashToName;

// The registered name, empty when there is none.
static std::string TimerName(unsigned nameHash)
{
	std::lock_guard<HashNamMutexType> lock(hashToNameMutex);
	const auto iter = hashToName.find(nameHash);
	return iter != hashToName.end() ? iter->second : std::string();
}

static thread_local spring::unordered_map<unsigned, int> timerRefCounters;

static CGlobalUnsyncedRNG profileColorRNG;

// Timings recorded by AddTime while enabled go to a per-thread buffer first;
// taking the global profileMutex on every scoped timer made the profiler a
// contention point (and skewed what it measured). Buffers are merged into the
// shared profiles under profileMutex once per frame and before reads.
namespace {
	struct PendingTime {
		unsigned nameHash;
		spring_time startTime;
		spring_time deltaTime;
		spring_time endTime;
		int threadNum;
		bool showGraph;
		bool threadTimer;
		std::uint64_t calls;
	};

	struct PendingTimes {
		std::mutex mutex; // contended only while merging
		std::vector<PendingTime> items;
	};

	constexpr size_t MAX_PENDING_TIMES = 1 << 16;

	// all threads' buffers, guarded by profileMutex
	std::vector<std::shared_ptr<PendingTimes>> pendingBuffers;
	thread_local std::shared_ptr<PendingTimes> threadPending;

	PendingTimes& GetThreadPending()
	{
		if (threadPending == nullptr) {
			threadPending = std::make_shared<PendingTimes>();

			std::lock_guard<ProfileMutexType> lock(profileMutex);
			pendingBuffers.push_back(threadPending);
		}

		return *threadPending;
	}
}

const std::array<CTimeProfiler::ProfileSortFunc, CTimeProfiler::SortType::ST_COUNT> CTimeProfiler::SortingFunctions = {
	[](const TimeRecordPair& a, const TimeRecordPair& b) { return (a.first          < b.first         ); }, // ST_ALPHABETICAL = 0,
	[](const TimeRecordPair& a, const TimeRecordPair& b) { return (a.second.total   > b.second.total  ); }, // ST_TOTALTIME    = 1,
	[](const TimeRecordPair& a, const TimeRecordPair& b) { return (a.second.stats.y > b.second.stats.y); }, // ST_CURRENTTIME  = 2,
	[](const TimeRecordPair& a, const TimeRecordPair& b) { return (a.second.stats.z > b.second.stats.z); }, // ST_MAXTIME      = 3,
	[](const TimeRecordPair& a, const TimeRecordPair& b) { return (a.second.stats.x > b.second.stats.x); }, // ST_LAG          = 4,
};


spring_time BasicTimer::GetDuration() const
{
	return spring_difftime(spring_gettime(), startTime);
}

ScopedTimer::ScopedTimer(const unsigned _nameHash, bool _autoShowGraph, bool _specialTimer)
	: BasicTimer(_nameHash)

	// Game::SendClientProcUsage depends on "Sim" and "Draw" percentages, BenchMark on "Lua"
	// note that address-comparison is intended here, timer names are (and must be) literals
	, autoShowGraph(_autoShowGraph)
	, specialTimer(_specialTimer)
{
	auto& counters = timerRefCounters;
	auto iter = counters.find(nameHash);

	if (iter == counters.end())
		iter = counters.insert(std::pair<unsigned, int>(nameHash, 0)).first;

	++(iter->second);
}

ScopedTimer::~ScopedTimer()
{
	// no avoiding a second lookup since iterators can be invalidated with unordered_map
	auto& counters = timerRefCounters;
	auto iter = counters.find(nameHash);

	assert(iter != counters.end());
	assert(iter->second > 0);

	if (--(iter->second) == 0) {
		const spring_time duration = GetDuration();
		if (FrameStall::watching && duration.toMilliSecsf() >= FrameStall::MIN_SPAN_MS)
			FrameStall::AddSpan(TimerName(nameHash), startTime, duration);
		CTimeProfiler::GetInstance().AddTime(nameHash, startTime, duration, autoShowGraph, specialTimer, false);
	}
}



ScopedOnceTimer::ScopedOnceTimer(const char* timerName, const char* timerFrmt): startTime(spring_gettime())
{
	strncpy(name, timerName, sizeof(name));
	strncpy(frmt, timerFrmt, sizeof(frmt));

	name[sizeof(name) - 1] = 0;
	frmt[sizeof(frmt) - 1] = 0;
}

ScopedOnceTimer::ScopedOnceTimer(const std::string& timerName, const char* timerFrmt): startTime(spring_gettime())
{
	strncpy(name, timerName.c_str(), sizeof(name));
	strncpy(frmt, timerFrmt        , sizeof(frmt));

	name[sizeof(name) - 1] = 0;
	frmt[sizeof(frmt) - 1] = 0;
}

ScopedOnceTimer::~ScopedOnceTimer()
{
	LOG(frmt, __func__, name, int(GetDuration().toMilliSecsi()));
}

spring_time ScopedOnceTimer::GetDuration() const
{
	return spring_difftime(spring_gettime(), startTime);
}



ScopedMtTimer::ScopedMtTimer(unsigned _nameHash, bool _autoShowGraph)
	: BasicTimer(_nameHash)
	, autoShowGraph(_autoShowGraph)
{
}

ScopedMtTimer::~ScopedMtTimer()
{
	CTimeProfiler::GetInstance().AddTime(nameHash, startTime, GetDuration(), autoShowGraph, false, true);
}



//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

CTimeProfiler::CTimeProfiler()
{
	// self
	RegisterTimer("Misc::Profiler::AddTime");
	// specials (conditional on LuaContextData)
	RegisterTimer("Lua::Callins::Synced");
	RegisterTimer("Lua::Callins::Unsynced");
	RegisterTimer("Lua::CollectGarbage::Synced");
	RegisterTimer("Lua::CollectGarbage::Unsynced");
	ResetState();
}

#if 1
CTimeProfiler::~CTimeProfiler() = default;
#else
CTimeProfiler::~CTimeProfiler()
{
	// should not be needed, destructor runs after main returns and all threads are gone
	std::lock_guard<ProfileMutexType> lock(profileMutex);
}
#endif


CTimeProfiler& CTimeProfiler::GetInstance()
{
	static CTimeProfiler tp;
	return tp;
}

bool CTimeProfiler::RegisterTimer(const char* timerName)
{
	const unsigned nameHash = hashString(timerName);

	std::lock_guard<HashNamMutexType> lock(hashToNameMutex);

	const auto iter = hashToName.find(nameHash);

	if (iter == hashToName.end()) {
		hashToName.emplace(nameHash, timerName);
		return true;
	}
	if (iter->second == timerName)
		return true;

	LOG_L(L_ERROR, "[%s] timer hash collision: %s <=> %s", __func__, timerName, iter->second.c_str());
	assert(false);
	return false;
}

bool CTimeProfiler::UnRegisterTimer(const char* timerName)
{
	const unsigned nameHash = hashString(timerName);

	std::lock_guard<HashNamMutexType> lock(hashToNameMutex);

	const auto iter = hashToName.find(nameHash);

	if (iter == hashToName.end())
		return false;

	hashToName.erase(iter);
	return true;
}


void CTimeProfiler::ResetState() {
	// grab lock; ThreadPool workers might already be running SCOPED_MT_TIMER
	std::lock_guard<ProfileMutexType> lock(profileMutex);

	for (const auto& buffer: pendingBuffers) {
		std::lock_guard<std::mutex> bufferLock(buffer->mutex);
		buffer->items.clear();
	}

	profiles.clear();
	profiles.reserve(128);
	sortedProfiles.clear();
	#ifdef THREADPOOL
	threadProfiles.clear();
	threadProfiles.resize(ThreadPool::GetMaxThreads());
	#endif

	profileColorRNG.Seed(spring_tomsecs(lastBigUpdate = spring_gettime()));

	currentPosition = 0;
	resortProfiles = 0;

	enabled = false;
}

void CTimeProfiler::ToggleLock(bool lock)
{
	if (lock) {
		profileMutex.lock();
		FlushPendingRaw();
	} else {
		profileMutex.unlock();
	}
}


void CTimeProfiler::Update()
{
	if (!enabled && !SimRenderBridge::IsRunning()) {
		UpdateRaw();
		ResortProfilesRaw();
		RefreshProfilesRaw();
		return;
	}

	std::lock_guard<ProfileMutexType> lock(profileMutex);
	FlushPendingRaw();

	if (sortingType != ST_ALPHABETICAL)
		++resortProfiles;

	UpdateRaw();
	ResortProfilesRaw();
	RefreshProfilesRaw();
	// Now cleanup old thread profiles, no need to do it if
	// disabled since won't be accepting data.
	if (enabled)
		CleanupOldThreadProfiles();
}

void CTimeProfiler::UpdateRaw()
{
	currentPosition += 1;
	currentPosition &= (TimeRecord::numFrames - 1);

	for (auto& pi: profiles) {
		pi.second.frames[currentPosition] = spring_notime;
	}

	const spring_time curTime = spring_gettime();
	const float timeDiff = spring_diffmsecs(curTime, lastBigUpdate);

	if (timeDiff > 500.0f) {
		// update percentages and peaks twice every second
		for (auto& pi: profiles) {
			auto& p = pi.second;

			p.stats.y = spring_tomsecs(p.current) / timeDiff;
			p.current = spring_notime;

			p.newLagPeak = false;
			p.newPeak = (p.stats.y > p.stats.z);

			if (!p.newPeak)
				continue;

			p.stats.z = p.stats.y;

		}

		lastBigUpdate = curTime;
	}

	if (curTime.toSecsi() % 6 == 0) {
		for (auto& pi: profiles) {
			(pi.second).stats.x *= 0.5f;
		}
	}
}

void CTimeProfiler::ResortProfilesRaw()
{
	if (resortProfiles > 0) {
		resortProfiles = 0;

		sortedProfiles.clear();
		sortedProfiles.reserve(profiles.size());

		// either caller already has lock, or we are disabled and thread-safe
		{
			std::lock_guard<HashNamMutexType> lock(hashToNameMutex);

			for (const auto& profile: profiles) {
				const auto iter = hashToName.find(profile.first);

				if (iter == hashToName.end()) {
					LOG_L(L_ERROR, "[%s] timer with hash %u wasn't registered", __func__, profile.first);
					assert(false);
					hashToName.emplace(profile.first, "???");
					continue;
				}

				sortedProfiles.emplace_back(iter->second, profile.second);
			}
		}

		const auto& sortFunc = SortingFunctions[sortingType];
		std::sort(sortedProfiles.begin(), sortedProfiles.end(), sortFunc);
	}
}


void CTimeProfiler::RefreshProfiles()
{
	// ProfileDrawer calls this, and is only enabled when we are
	assert(enabled);

	// lock so nothing modifies *unsorted* profiles during the refresh
	std::lock_guard<ProfileMutexType> lock(profileMutex);
	FlushPendingRaw();

	RefreshProfilesRaw();
}

void CTimeProfiler::RefreshProfilesRaw()
{
	// either called from ProfileDrawer or from Update; the latter
	// makes the "/debuginfo profiling" command work when disabled
	for (auto& sortedProfile: sortedProfiles) {
		TimeRecord& rec = sortedProfile.second;

		const bool showGraph = rec.showGraph;

		rec = profiles[hashString(sortedProfile.first.c_str())];
		rec.showGraph = showGraph;
	}
}

void CTimeProfiler::CleanupOldThreadProfiles()
{
	#ifdef THREADPOOL
	const spring_time curTime = spring_gettime();
	const spring_time maxTime = spring_secs(MAX_THREAD_HIST_TIME);
	const size_t numThreads = std::min(threadProfiles.size(), (size_t)ThreadPool::GetNumThreads());
	size_t i = 0;

	for (auto& threadProf: threadProfiles) {
		if (i++ >= numThreads) break;
		while (!threadProf.empty() && (curTime - threadProf.front().second) > maxTime) {
			threadProf.pop_front();
		}
	}
	#endif
}

CTimeProfiler::TimeRecord CTimeProfiler::GetTimeRecord(const char* name) const
{
	if (!enabled && !SimRenderBridge::IsRunning())
		return (GetTimeRecordRaw(name));

	std::lock_guard<ProfileMutexType> lock(profileMutex);
	const_cast<CTimeProfiler*>(this)->FlushPendingRaw();

	return (GetTimeRecordRaw(name));
}


void CTimeProfiler::AddTime(
	const unsigned nameHash,
	const spring_time startTime,
	const spring_time deltaTime,
	const bool showGraph,
	const bool specialTimer,
	const bool threadTimer
) {
	const spring_time t0 = spring_now();
	const bool profilingEnabled = enabled;

	if (!profilingEnabled && !specialTimer)
		return;

	if (!profilingEnabled && !SimRenderBridge::IsRunning()) {
		assert(!threadTimer);
		AddTimeRaw(nameHash, startTime, deltaTime, showGraph, threadTimer);
		AddTimeRaw(hashString("Misc::Profiler::AddTime"), t0, spring_now() - t0, false, false);
		return;
	}

	#ifdef THREADPOOL
	const int threadNum = threadTimer ? ThreadPool::GetThreadNum() : 0;
	#else
	const int threadNum = 0;
	#endif
	const spring_time endTime = threadTimer ? spring_gettime() : spring_notime;

	PendingTimes& pending = GetThreadPending();
	size_t numPending = 0;
	{
		std::lock_guard<std::mutex> lock(pending.mutex);

		pending.items.push_back({nameHash, startTime, deltaTime, endTime, threadNum, showGraph, threadTimer, 1});
		pending.items.push_back({hashString("Misc::Profiler::AddTime"), t0, spring_now() - t0, spring_notime, 0, false, false, 1});
		numPending = pending.items.size();
	}

	// bound memory if nothing has merged for a long time
	if (numPending >= MAX_PENDING_TIMES) {
		std::lock_guard<ProfileMutexType> lock(profileMutex);
		FlushPendingRaw();
	}
}

void CTimeProfiler::FlushPendingRaw()
{
	std::vector<PendingTime> items;

	for (auto it = pendingBuffers.begin(); it != pendingBuffers.end(); ) {
		{
			std::lock_guard<std::mutex> bufferLock((*it)->mutex);
			items.insert(items.end(), (*it)->items.begin(), (*it)->items.end());
			(*it)->items.clear();
		}

		// the owning thread has exited
		if (it->use_count() == 1) {
			it = pendingBuffers.erase(it);
		} else {
			++it;
		}
	}

	for (const PendingTime& item: items) {
		AddTimeRaw(item.nameHash, item.startTime, item.deltaTime, item.showGraph, item.threadTimer, item.threadNum, item.endTime, item.calls);
	}
}

void CTimeProfiler::AddCounted(const unsigned nameHash, const spring_time deltaTime, const std::uint64_t calls)
{
	if (!enabled)
		return;

	PendingTimes& pending = GetThreadPending();
	size_t numPending = 0;
	{
		std::lock_guard<std::mutex> lock(pending.mutex);
		pending.items.push_back({nameHash, spring_now(), deltaTime, spring_notime, 0, false, false, calls});
		numPending = pending.items.size();
	}

	if (numPending >= MAX_PENDING_TIMES) {
		std::lock_guard<ProfileMutexType> lock(profileMutex);
		FlushPendingRaw();
	}
}

void CTimeProfiler::AddTimeRaw(
	const unsigned nameHash,
	const spring_time startTime,
	const spring_time deltaTime,
	const bool showGraph,
	const bool threadTimer
) {
#ifdef THREADPOOL
	const int threadNum = threadTimer ? ThreadPool::GetThreadNum() : 0;
#else
	const int threadNum = 0;
#endif
	AddTimeRaw(nameHash, startTime, deltaTime, showGraph, threadTimer, threadNum, threadTimer ? spring_gettime() : spring_notime);
}

void CTimeProfiler::AddTimeRaw(
	const unsigned nameHash,
	const spring_time startTime,
	const spring_time deltaTime,
	const bool showGraph,
	const bool threadTimer,
	const int threadNum,
	const spring_time endTime,
	const std::uint64_t calls
) {
#ifdef THREADPOOL
	if (threadTimer)
		threadProfiles[threadNum].emplace_back(startTime, endTime);
#else
	(void)threadNum;
	(void)endTime;
#endif

	auto pi = profiles.find(nameHash);
	auto& p = (pi != profiles.end()) ? pi->second: profiles[nameHash];

	// these are 0 if just created, works for both paths
	p.total   += deltaTime;
	p.current += deltaTime;
	p.calls   += calls;

	p.newLagPeak = (p.stats.x > 0.0f && deltaTime.toMilliSecsf() > p.stats.x);
	p.stats.x    = std::max(p.stats.x, deltaTime.toMilliSecsf());

	if (pi != profiles.end()) {
		// profile already exists, add dt
		p.frames[currentPosition] += deltaTime;
	} else {
		// new profile, new color
		p.color.x = profileColorRNG.NextFloat();
		p.color.y = profileColorRNG.NextFloat();
		p.color.z = profileColorRNG.NextFloat();
		p.showGraph = showGraph;

		resortProfiles += 1;
	}
}

void CTimeProfiler::PrintProfilingInfo() const
{
	if (sortedProfiles.empty())
		return;

	LOG("%35s|%18s|%s", "Part", "Total Time", "Time of the last 0.5s");

	for (const auto& sortedProfile: sortedProfiles) {
		const std::string& name = sortedProfile.first;
		const TimeRecord& tr = sortedProfile.second;

		LOG("%35s %16.2fms %5.2f%%", name.c_str(), tr.total.toMilliSecsf(), tr.stats.y * 100);
	}
}

