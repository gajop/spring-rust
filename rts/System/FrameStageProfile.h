/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>
#include <utility>

// Frame stage clocks: inclusive intervals of the simulation and draw frames, the time spent in
// callins, unit scripts and engine calls made from game code within each stage, and per-callin
// counts and times by backend (Wasm, native) and environment (synced, unsynced).
//
// Off unless the engine profiler is enabled (`/debug`, CTimeProfiler) or SPRING_FRAME_STAGE_PROFILE
// names a file; off, a measure is one thread-local pointer test. On, every interval is counted;
// stages that run once a frame are fully timed, high-frequency spans and callins time their first
// calls of each frame and then one in eight, and the published times are scaled by calls/timed.
// The totals go to the profiler as timers (`Stage::<name>`, `Stage::<name>::Callins|Scripts|Host`,
// `Callin::<Wasm|Native>::<Synced|Unsynced>::<callin>`, `Wasm::Callins::<Synced|Unsynced>`,
// `Host::<engine call>` for the named engine calls made from game code), each
// with its call count, and to the file as raw rows. `Misc::Profiler::StageClocks` estimates their
// own cost (clock reads times a calibrated cost per read pair).
namespace spring::frame_stage {

// Inclusive intervals. The names are stable keys in the profiler and the opt-in frame log.
#define FRAME_STAGE_NAMES(X) \
	X(Sim) X(PreFrame) X(GameFrame) X(Jobs) X(MapAndTerrain) X(Units) \
	X(UnitDelete) X(UnitMovement) X(UnitLosStatus) X(UnitSlowUpdate) \
	X(UnitSlowState) X(UnitCommandAI) X(UnitSlowWeapons) X(WeaponSlowUpdate) X(WeaponHoldCheck) \
	X(WeaponAutoTarget) X(WeaponAutoTargetCheck) \
	X(WeaponTargetSearch) X(WeaponTargetSort) X(WeaponTargetTry) \
	X(UnitUpdate) X(UnitWeaponVectors) X(UnitWeapons) X(WeaponUpdate) X(WeaponAim) X(WeaponFire) \
	X(WeaponSalvo) X(WeaponTryTarget) X(WeaponLineOfFire) \
	X(Path) X(Projectiles) X(ProjectileCollisions) X(ProjectileBroadPhase) \
	X(ProjectileUnitCollision) X(ProjectileFeatureCollision) X(ProjectileShieldCollision) \
	X(ProjectileGroundCollision) X(ProjectileUpdate) X(ProjectileCreateDestroy) \
	X(ProjectileSyncedUpdate) X(ProjectileMove) X(ProjectileQuadField) X(ProjectileUnsyncedUpdate) \
	X(NanoParticles) X(Features) X(Scripts) X(ScriptCob) X(ScriptTick) \
	X(ScriptAnimate) X(ScriptFinished) X(ScriptPostAnimation) \
	X(Environment) X(LosRadar) X(GhostsAndIntercept) X(TeamsPlayers) X(PostFrame) X(Draw)

#define FRAME_STAGE_ENUM(name) name,
enum class Stage { FRAME_STAGE_NAMES(FRAME_STAGE_ENUM) Count };
#undef FRAME_STAGE_ENUM

#define FRAME_STAGE_NAME(name) #name,
inline constexpr std::array names{ FRAME_STAGE_NAMES(FRAME_STAGE_NAME) };
#undef FRAME_STAGE_NAME

using Clock = std::chrono::steady_clock;

// Callin backends and environments, for the per-callin totals.
enum class CallinKind : unsigned { WasmSynced, WasmUnsynced, NativeSynced, NativeUnsynced, Count };
inline constexpr unsigned MAX_CALLINS = 256; // generated Core callin ordinals; 0 is "other"
inline constexpr unsigned MAX_HOSTS = 2048; // named engine calls made from game code; 0 is "other"

// The names of the engine calls counted, by id (0: "Other").
struct HostNames {
	std::mutex mutex;
	std::vector<std::string> names{"Other"};
};
inline HostNames& Hosts()
{
	static HostNames hosts;
	return hosts;
}
// The id of an engine call named `name` for the per-call totals, registered on first use (keep it
// in a function-local static). 0 once MAX_HOSTS are named.
inline unsigned HostId(const char* name)
{
	auto& hosts = Hosts();
	std::lock_guard lock(hosts.mutex);
	if (hosts.names.size() >= MAX_HOSTS)
		return 0;
	hosts.names.emplace_back(name);
	return static_cast<unsigned>(hosts.names.size() - 1);
}
// The engine call the next host boundary on this thread is for: set just before it, read once.
inline thread_local unsigned nextHost = 0;

struct Sample {
	std::int64_t ns = 0;
	std::uint64_t calls = 0;
	std::uint64_t timed = 0;
};
struct Totals {
	Sample stage;
	Sample callin;
	Sample script;
	Sample host;
};
struct State {
	std::array<Totals, names.size()> totals{};
	std::array<std::array<Sample, MAX_CALLINS>, static_cast<unsigned>(CallinKind::Count)> callins{};
	// outermost callins of each kind, so nested callins are not counted twice
	std::array<Sample, static_cast<unsigned>(CallinKind::Count)> kinds{};
	// outermost engine calls from game code, by HostId
	std::array<Sample, MAX_HOSTS> hosts{};
	std::array<unsigned, static_cast<unsigned>(CallinKind::Count)> kindDepth{};
	std::uint64_t clocks = 0;
	Stage current = Stage::Count;
	unsigned hostDepth = 0;
	unsigned callDepth = 0;
};
inline thread_local State* active = nullptr;
inline thread_local unsigned phase = 0;

// Time the first calls of a frame, then one in eight (rotating with the frame number).
inline bool Due(std::uint64_t index) { return index < 16 || ((index + phase) & 7) == 0; }

inline void AddTime(State& state, Sample& sample, Clock::time_point start)
{
	++sample.timed;
	++state.clocks;
	sample.ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}

// Capture on the thread running the frame (sim or draw). Worker time stays in the enclosing interval.
class Frame {
public:
	Frame(Stage root, int number);
	~Frame();
private:
	int number;
	Stage root;
	State* state = nullptr;
	Clock::time_point start;
};

class Measure {
public:
	explicit Measure(Stage stage, bool sampled = false): state(active)
	{
		if (state == nullptr)
			return;
		parent = std::exchange(state->current, stage);
		sample = &state->totals[static_cast<unsigned>(stage)].stage;
		const auto index = sample->calls++;
		time = !sampled || Due(index);
		if (time)
			start = Clock::now();
	}
	~Measure()
	{
		if (state == nullptr)
			return;
		if (time)
			AddTime(*state, *sample, start);
		state->current = parent;
	}
private:
	State* state;
	Stage parent = Stage::Count;
	Sample* sample = nullptr;
	bool time = false;
	Clock::time_point start;
};

enum class Crossing { Callin, Script, Host };
class Boundary {
public:
	explicit Boundary(Crossing kind): state(active)
	{
		const unsigned host = kind == Crossing::Host ? std::exchange(nextHost, 0u) : 0u;
		if (state == nullptr || state->current == Stage::Count)
			return;
		depth = kind == Crossing::Host ? &state->hostDepth : &state->callDepth;
		if ((*depth)++ != 0)
			return;
		auto& total = state->totals[static_cast<unsigned>(state->current)];
		auto& target = kind == Crossing::Host ? total.host : kind == Crossing::Script ? total.script : total.callin;
		if (Due(target.calls++))
			sample = &target;
		if (kind == Crossing::Host) {
			auto& named = state->hosts[host < MAX_HOSTS ? host : 0];
			if (Due(named.calls++))
				hostSample = &named;
		}
		if (sample != nullptr || hostSample != nullptr)
			start = Clock::now();
	}
	~Boundary()
	{
		if (depth == nullptr)
			return;
		--*depth;
		if (sample == nullptr && hostSample == nullptr)
			return;
		const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
		++state->clocks;
		for (Sample* s: {sample, hostSample}) {
			if (s != nullptr) {
				s->ns += ns;
				++s->timed;
			}
		}
	}
private:
	State* state;
	unsigned* depth = nullptr;
	Sample* sample = nullptr;
	Sample* hostSample = nullptr;
	Clock::time_point start;
};

// One callin raised into one backend: counted per callin ordinal, and per kind at the outermost level.
class CallinMeasure {
public:
	CallinMeasure(CallinKind kind, unsigned callin): state(active)
	{
		if (state == nullptr)
			return;
		const unsigned k = static_cast<unsigned>(kind);
		sample = &state->callins[k][callin < MAX_CALLINS ? callin : 0];
		const bool timeCallin = Due(sample->calls++);
		if (!timeCallin)
			sample = nullptr;
		if (state->kindDepth[k]++ == 0) {
			outer = &state->kinds[k];
			if (!Due(outer->calls++))
				outer = nullptr;
		}
		depth = &state->kindDepth[k];
		if (sample != nullptr || outer != nullptr)
			start = Clock::now();
	}
	~CallinMeasure()
	{
		if (state == nullptr)
			return;
		--*depth;
		if (sample == nullptr && outer == nullptr)
			return;
		const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
		++state->clocks;
		if (sample != nullptr) { sample->ns += ns; ++sample->timed; }
		if (outer != nullptr) { outer->ns += ns; ++outer->timed; }
	}
private:
	State* state;
	Sample* sample = nullptr;
	Sample* outer = nullptr;
	unsigned* depth = nullptr;
	Clock::time_point start;
};

// The callin ordinal of a native callin pointer member named m_<Callin>FuncPtr, else 0.
template<std::size_t N>
consteval std::string_view NativeCallinName(const char (&member)[N])
{
	std::string_view name(member, N - 1);
	constexpr std::string_view prefix = "m_";
	constexpr std::string_view suffix = "FuncPtr";
	if (name.size() <= prefix.size() + suffix.size() || name.substr(0, prefix.size()) != prefix ||
			name.substr(name.size() - suffix.size()) != suffix)
		return {};
	return name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
}

// A diagnostics build can put this wrapper in an API table without changing the
// signature. Engine calls reached from a Wasm import are counted at its outer boundary.
template<auto Function> struct HostCall;
template<typename Result, typename... Arguments, Result (*Function)(Arguments...)>
struct HostCall<Function> {
	static Result Invoke(Arguments... arguments)
	{
		if (active == nullptr || active->hostDepth != 0)
			return Function(arguments...);
		Boundary boundary(Crossing::Host);
		return Function(arguments...);
	}
};

const char* OutputPath();

template<auto Function>
auto ProfiledHostCall()
{
	return OutputPath() == nullptr ? Function : &HostCall<Function>::Invoke;
}

} // namespace spring::frame_stage
