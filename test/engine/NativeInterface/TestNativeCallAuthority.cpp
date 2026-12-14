/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include "NativeInterface/NativeCallAuthority.h"

using namespace NativeCallAuthority;

namespace {
	constexpr Module SYNCED{true, false};
	constexpr Module UNSYNCED{false, false};
	constexpr Module ALL{false, true};

	bool Runs(Module m, bool synced, bool overlapping = false, bool sim = false) { return For(m, {synced, overlapping, sim}).run; }
	bool Authority(Module m, bool synced, bool overlapping = false, bool sim = false) { return For(m, {synced, overlapping, sim}).syncedAuthority; }
}

TEST_CASE("A synced native module runs synced invocations alone, with synced authority", "[native-authority]")
{
	// a local callin (input, drawing, a local garbage collection, Save) is not the simulation's
	CHECK_FALSE(Runs(SYNCED, false));
	CHECK_FALSE(Runs(SYNCED, false, true, true));
	CHECK(Runs(SYNCED, true));
	CHECK(Authority(SYNCED, true));
	CHECK(Authority(SYNCED, true, true, true));
}

TEST_CASE("The All module has synced authority in synced invocations without overlap", "[native-authority]")
{
	// GameFrame and the simulation's garbage collection, simulation and rendering in turn
	CHECK(Runs(ALL, true));
	CHECK(Authority(ALL, true));
	// a local callin runs, without authority (a batched CUS flush there would be refused, so
	// the SDK sends each operation alone: CusOperations with count 0)
	CHECK(Runs(ALL, false));
	CHECK_FALSE(Authority(ALL, false));
	// overlapping, it runs beside the simulation on the render thread: never synced authority
	CHECK(Runs(ALL, true, true, false));
	CHECK_FALSE(Authority(ALL, true, true, false));
	CHECK_FALSE(Runs(ALL, true, true, true));
}

TEST_CASE("Other unsynced modules never have synced authority", "[native-authority]")
{
	CHECK(Runs(UNSYNCED, true));
	CHECK_FALSE(Authority(UNSYNCED, true));
	CHECK(Runs(UNSYNCED, false));
	CHECK_FALSE(Runs(UNSYNCED, true, true, true));
}

TEST_CASE("Initialisation and shutdown reach every module", "[native-authority]")
{
	CHECK(ForLifecycle(SYNCED, {false, false, false}).run);
	CHECK(ForLifecycle(SYNCED, {false, false, false}).syncedAuthority);
	CHECK(ForLifecycle(ALL, {false, false, false}).run);
	CHECK_FALSE(ForLifecycle(ALL, {false, false, false}).syncedAuthority);
	CHECK_FALSE(ForLifecycle(UNSYNCED, {false, true, true}).run);
}

namespace {
	// One frame's garbage collections a native module gets, as the client sends them: the
	// simulation's (CollectSimulationGarbage, on the simulation thread when overlapping), the
	// local one when the GC setting or idle time asks for it (CollectGarbage: on the simulation
	// thread when overlapping, CollectIdleGarbage), and, overlapping, the replay of the
	// simulation's on the render thread for unsynced modules (ReplayDeferredCallin).
	struct Delivered { int calls = 0; int withAuthority = 0; };
	Delivered Frame(Module m, bool overlapping, bool localThisFrame)
	{
		Delivered d;
		const auto take = [&](Answer a) { d.calls += a.run; d.withAuthority += a.run && a.syncedAuthority; };
		take(ForSimulationGarbage(m, {true, overlapping, overlapping}));
		if (localThisFrame)
			take(For(m, {false, overlapping, overlapping}));
		if (overlapping)
			take(For(m, {false, overlapping, false}));
		return d;
	}
}

TEST_CASE("Each native module collects garbage once a frame, synced modules with authority", "[native-authority]")
{
	for (const bool overlapping: {false, true}) {
		// a synced module: the simulation's collection only, whatever the local setting
		for (const bool local: {false, true}) {
			const Delivered synced = Frame(SYNCED, overlapping, local);
			CHECK(synced.calls == 1);
			CHECK(synced.withAuthority == 1);
		}
		// unsynced and All: the local collection (or, overlapping, the replay), never synced authority
		for (const Module m: {UNSYNCED, ALL}) {
			const Delivered local = Frame(m, overlapping, true);
			CHECK(local.calls == 1);
			CHECK(local.withAuthority == 0);
			// idle collection not due this frame: none (overlapping: the replay)
			CHECK(Frame(m, overlapping, false).calls == (overlapping ? 1 : 0));
		}
	}
}
