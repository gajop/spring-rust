/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#ifdef RECOIL_FRAME_STAGE_PROFILE
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <utility>

#endif

namespace spring::frame_stage {

// Inclusive intervals. The names are stable keys in the opt-in frame log.
#define FRAME_STAGE_NAMES(X) \
	X(Sim) X(PreFrame) X(GameFrame) X(Jobs) X(MapAndTerrain) X(Units) \
	X(UnitDelete) X(UnitMovement) X(UnitLosStatus) X(UnitSlowUpdate) \
	X(UnitSlowState) X(UnitCommandAI) X(UnitSlowWeapons) X(WeaponAutoTarget) \
	X(WeaponTargetSearch) X(WeaponTargetSort) \
	X(UnitUpdate) X(UnitWeapons) X(WeaponAim) X(WeaponFire) X(WeaponSalvo) \
	X(Path) X(Projectiles) X(ProjectileCollisions) X(ProjectileBroadPhase) \
	X(ProjectileUnitCollision) X(ProjectileFeatureCollision) X(ProjectileShieldCollision) \
	X(ProjectileGroundCollision) X(ProjectileUpdate) X(ProjectileSyncedUpdate) \
	X(NanoParticles) X(Features) X(Scripts) X(ScriptCob) X(ScriptTick) \
	X(ScriptAnimate) X(ScriptFinished) X(ScriptPostAnimation) \
	X(Environment) X(LosRadar) X(GhostsAndIntercept) X(TeamsPlayers) X(PostFrame) X(Draw)

#define FRAME_STAGE_ENUM(name) name,
enum class Stage { FRAME_STAGE_NAMES(FRAME_STAGE_ENUM) Count };
#undef FRAME_STAGE_ENUM
#ifdef RECOIL_FRAME_STAGE_PROFILE
using Clock = std::chrono::steady_clock;

#define FRAME_STAGE_NAME(name) #name,
inline constexpr std::array names{ FRAME_STAGE_NAMES(FRAME_STAGE_NAME) };
#undef FRAME_STAGE_NAME
#undef FRAME_STAGE_NAMES

inline const char* OutputPath()
{
	static const char* const path = std::getenv("SPRING_FRAME_STAGE_PROFILE");
	return path;
}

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
	Stage current;
	unsigned hostDepth = 0;
	unsigned callDepth = 0;
};
inline thread_local State frameState;
inline thread_local State* active = nullptr;

inline void AddTime(Sample& sample, Clock::time_point start)
{
	++sample.timed;
	sample.ns += std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
}

// Capture only on the frame thread. Worker time stays in the enclosing wall interval.
class Frame {
public:
	Frame(Stage root, int number): number(number), root(root)
	{
		if (OutputPath() == nullptr || active != nullptr)
			return;
		frameState = {};
		frameState.current = root;
		active = &frameState;
		started = true;
		start = Clock::now();
	}
	~Frame()
	{
		if (!started)
			return;
		active = nullptr;
		auto& total = frameState.totals[static_cast<unsigned>(root)].stage;
		total.calls = 1;
		AddTime(total, start);
		static std::ofstream output(OutputPath());
		for (unsigned i = 0; i < names.size(); ++i) {
			const auto& s = frameState.totals[i];
			if (s.stage.calls + s.callin.calls + s.script.calls + s.host.calls == 0)
				continue;
			output << names[static_cast<unsigned>(root)] << '\t' << number << '\t' << names[i];
			for (const auto* sample: {&s.stage, &s.callin, &s.script, &s.host})
				output << '\t' << sample->ns << '\t' << sample->calls << '\t' << sample->timed;
			output << '\n';
		}
	}
private:
	int number;
	Stage root;
	bool started = false;
	Clock::time_point start;
};

// High-frequency spans count every call and time a rotating eighth. Their enclosing
// per-frame stage is fully timed. The raw log carries both counts for scaling.
class Measure {
public:
	explicit Measure(Stage stage, bool sampled = false): state(active)
	{
		if (state == nullptr)
			return;
		parent = std::exchange(state->current, stage);
		sample = &state->totals[static_cast<unsigned>(stage)].stage;
		const auto index = sample->calls++;
		time = !sampled || ((index + phase) & 7) == 0;
		if (time)
			start = Clock::now();
	}
	~Measure()
	{
		if (state == nullptr)
			return;
		if (time)
			AddTime(*sample, start);
		state->current = parent;
	}
	inline static thread_local unsigned phase = 0;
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
		if (state == nullptr)
			return;
		depth = kind == Crossing::Host ? &state->hostDepth : &state->callDepth;
		if ((*depth)++ != 0)
			return;
		auto& total = state->totals[static_cast<unsigned>(state->current)];
		auto& target = kind == Crossing::Host ? total.host : kind == Crossing::Script ? total.script : total.callin;
		const auto index = target.calls++;
		if (((index + Measure::phase) & 7) == 0) {
			sample = &target;
			start = Clock::now();
		}
	}
	~Boundary()
	{
		if (state == nullptr)
			return;
		--*depth;
		if (sample != nullptr)
			AddTime(*sample, start);
	}
private:
	State* state;
	unsigned* depth;
	Sample* sample = nullptr;
	Clock::time_point start;
};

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

template<auto Function>
auto ProfiledHostCall()
{
	return OutputPath() == nullptr ? Function : &HostCall<Function>::Invoke;
}

#else
struct Frame { constexpr Frame(Stage, int) {} };
struct Measure { constexpr explicit Measure(Stage, bool = false) {} };
enum class Crossing { Callin, Script, Host };
struct Boundary { constexpr explicit Boundary(Crossing) {} };
template<auto Function>
constexpr auto ProfiledHostCall() { return Function; }
#endif

} // namespace spring::frame_stage
