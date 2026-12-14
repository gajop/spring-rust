/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

// Whether a native module runs a callin, and with synced authority (NativeCallerScope: the
// change log and the synced-only column calls). A synced invocation is part of the
// simulation, at the same point on every peer: the callin reaches synced Wasm worlds too (the
// dispatch's `synced`).
namespace NativeCallAuthority {
	struct Module {
		bool synced;          // a RulesSynced module
		bool allEnvironments; // loaded for every environment (All, a legacy DLL)
	};
	struct Call {
		bool syncedInvocation;
		bool overlapping; // simulation and rendering run on their own threads
		bool onSimThread;
	};
	struct Answer {
		bool run;
		bool syncedAuthority;
	};

	// A synced module runs synced invocations alone, with synced authority, as no local callin
	// reaches a synced Wasm world. An unsynced module never runs on the simulation thread. The
	// All module runs every callin, with synced authority in synced invocations while the
	// simulation does not overlap (then it runs beside it, on the render thread). Other modules
	// never have synced authority.
	constexpr Answer For(Module module, Call call)
	{
		if (module.synced)
			return {call.syncedInvocation, call.syncedInvocation};
		if (call.onSimThread)
			return {false, false};
		return {true, module.allEnvironments && call.syncedInvocation && !call.overlapping};
	}

	// The simulation's garbage collection (CollectSimulationGarbage, every frame): synced
	// modules alone. Every other module, the All module included, collects on the local
	// collection only (CollectGarbage, an unsynced invocation), so each module gets one stream.
	constexpr Answer ForSimulationGarbage(Module module, Call call)
	{
		return module.synced ? For(module, call) : Answer{false, false};
	}

	// Initialisation and shutdown: every module, a synced one with its authority.
	constexpr Answer ForLifecycle(Module module, Call call)
	{
		if (!module.synced && call.onSimThread)
			return {false, false};
		return {true, module.synced};
	}
}
