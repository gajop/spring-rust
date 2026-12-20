/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"

#include <cstdlib>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "System/TimeProfiler.h"
#include "wasm/generated/WasmCallinRegistry.h"

namespace spring::frame_stage {

namespace {
constexpr unsigned NUM_KINDS = static_cast<unsigned>(CallinKind::Count);
constexpr std::size_t NUM_CALLINS = sizeof(recoil::wasm::generated::kCallins) / sizeof(recoil::wasm::generated::kCallins[0]);
static_assert(NUM_CALLINS < MAX_CALLINS, "raise MAX_CALLINS: callin ordinals index a fixed table");

constexpr const char* KIND_NAMES[NUM_KINDS] = {"Wasm::Synced", "Wasm::Unsynced", "Native::Synced", "Native::Unsynced"};

std::string HostName(unsigned id)
{
	auto& hosts = Hosts();
	std::lock_guard lock(hosts.mutex);
	return id < hosts.names.size() ? hosts.names[id] : hosts.names[0];
}

const char* CallinName(unsigned ordinal)
{
	return ordinal == 0 || ordinal > NUM_CALLINS ? "Other" : recoil::wasm::generated::kCallins[ordinal - 1].name;
}

// A profiler timer name, registered the first time it has something to report.
struct Name {
	std::string text;
	unsigned hash = 0;
	bool registered = false;

	void Set(std::string value) { text = std::move(value); hash = hashString(text.c_str()); }
	void Add(const Sample& sample, CTimeProfiler& profiler)
	{
		if (sample.calls == 0)
			return;
		if (!registered) {
			CTimeProfiler::RegisterTimer(text.c_str());
			registered = true;
		}
		// sampled spans: scale the timed calls' total to all calls
		const double ns = sample.timed == 0 ? 0.0 : double(sample.ns) * double(sample.calls) / double(sample.timed);
		profiler.AddCounted(hash, spring_time::fromNanoSecs(static_cast<std::int64_t>(ns)), sample.calls);
	}
};

struct Names {
	std::array<std::array<Name, 4>, names.size()> stages;
	std::array<std::array<Name, MAX_CALLINS>, NUM_KINDS> callins;
	std::array<Name, NUM_KINDS> kinds;
	std::array<Name, MAX_HOSTS> hosts;
	Name clocks;

	Names()
	{
		static constexpr const char* parts[4] = {"", "::Callins", "::Scripts", "::Host"};
		for (unsigned i = 0; i < names.size(); ++i)
			for (unsigned p = 0; p < 4; ++p)
				stages[i][p].Set(std::string("Stage::") + names[i] + parts[p]);
		for (unsigned k = 0; k < NUM_KINDS; ++k) {
			for (unsigned c = 0; c < MAX_CALLINS; ++c)
				callins[k][c].Set(std::string("Callin::") + KIND_NAMES[k] + "::" + CallinName(c));
		}
		// the names the Wasm dispatch's scoped timers used before these clocks replaced them
		kinds[static_cast<unsigned>(CallinKind::WasmSynced)].Set("Wasm::Callins::Synced");
		kinds[static_cast<unsigned>(CallinKind::WasmUnsynced)].Set("Wasm::Callins::Unsynced");
		kinds[static_cast<unsigned>(CallinKind::NativeSynced)].Set("Native::Callins::Synced");
		kinds[static_cast<unsigned>(CallinKind::NativeUnsynced)].Set("Native::Callins::Unsynced");
		clocks.Set("Misc::Profiler::StageClocks");
	}
};

// One Names per frame thread: Name::registered is written without a lock.
thread_local std::unique_ptr<Names> threadNames;
thread_local State threadState;

// Cost of one timed interval (two clock reads and the bookkeeping), measured once.
double ClockPairNs()
{
	static const double ns = [] {
		constexpr int N = 4096;
		Sample sample;
		State scratch;
		const auto begin = Clock::now();
		for (int i = 0; i < N; ++i)
			AddTime(scratch, sample, Clock::now());
		const auto total = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count();
		return double(total) / N;
	}();
	return ns;
}

void Publish(const State& state, Stage root)
{
	CTimeProfiler& profiler = CTimeProfiler::GetInstance();
	if (!profiler.IsEnabled())
		return;
	if (threadNames == nullptr)
		threadNames = std::make_unique<Names>();
	Names& n = *threadNames;

	for (unsigned i = 0; i < names.size(); ++i) {
		const Totals& t = state.totals[i];
		n.stages[i][0].Add(t.stage, profiler);
		n.stages[i][1].Add(t.callin, profiler);
		n.stages[i][2].Add(t.script, profiler);
		n.stages[i][3].Add(t.host, profiler);
	}
	for (unsigned h = 0; h < MAX_HOSTS; ++h) {
		if (state.hosts[h].calls == 0)
			continue;
		if (n.hosts[h].text.empty())
			n.hosts[h].Set("Host::" + HostName(h));
		n.hosts[h].Add(state.hosts[h], profiler);
	}
	for (unsigned k = 0; k < NUM_KINDS; ++k) {
		n.kinds[k].Add(state.kinds[k], profiler);
		for (unsigned c = 0; c < MAX_CALLINS; ++c)
			n.callins[k][c].Add(state.callins[k][c], profiler);
	}
	Sample clocks;
	clocks.calls = state.clocks;
	clocks.timed = state.clocks;
	clocks.ns = static_cast<std::int64_t>(double(state.clocks) * ClockPairNs());
	n.clocks.Add(clocks, profiler);
	(void)root;
}

void Write(const State& state, Stage root, int number)
{
	static std::mutex mutex;
	static std::ofstream output(OutputPath());
	std::lock_guard lock(mutex);
	for (unsigned i = 0; i < names.size(); ++i) {
		const auto& s = state.totals[i];
		if (s.stage.calls + s.callin.calls + s.script.calls + s.host.calls == 0)
			continue;
		output << names[static_cast<unsigned>(root)] << '\t' << number << '\t' << names[i];
		for (const auto* sample: {&s.stage, &s.callin, &s.script, &s.host})
			output << '\t' << sample->ns << '\t' << sample->calls << '\t' << sample->timed;
		output << '\n';
	}
	for (unsigned k = 0; k < NUM_KINDS; ++k) {
		for (unsigned c = 0; c < MAX_CALLINS; ++c) {
			const auto& s = state.callins[k][c];
			if (s.calls == 0)
				continue;
			output << names[static_cast<unsigned>(root)] << '\t' << number << "\tCallin::" << KIND_NAMES[k]
				<< "::" << CallinName(c) << '\t' << s.ns << '\t' << s.calls << '\t' << s.timed
				<< "\t0\t0\t0\t0\t0\t0\t0\t0\t0\n"; // the stage row's shape, no crossings
		}
	}
	for (unsigned h = 0; h < MAX_HOSTS; ++h) {
		const auto& s = state.hosts[h];
		if (s.calls == 0)
			continue;
		output << names[static_cast<unsigned>(root)] << '\t' << number << "\tHost::" << HostName(h)
			<< '\t' << s.ns << '\t' << s.calls << '\t' << s.timed << "\t0\t0\t0\t0\t0\t0\t0\t0\t0\n";
	}
}
} // namespace

const char* OutputPath()
{
	static const char* const path = std::getenv("SPRING_FRAME_STAGE_PROFILE");
	return path;
}

Frame::Frame(Stage root, int number): number(number), root(root)
{
	if (active != nullptr)
		return;
	if (OutputPath() == nullptr && !CTimeProfiler::GetInstance().IsEnabled())
		return;
	threadState = {};
	threadState.current = root;
	phase = static_cast<unsigned>(number);
	state = &threadState;
	active = state;
	start = Clock::now();
}

Frame::~Frame()
{
	if (state == nullptr)
		return;
	active = nullptr;
	auto& total = state->totals[static_cast<unsigned>(root)].stage;
	total.calls = 1;
	AddTime(*state, total, start);
	if (OutputPath() != nullptr)
		Write(*state, root, number);
	Publish(*state, root);
}

} // namespace spring::frame_stage
