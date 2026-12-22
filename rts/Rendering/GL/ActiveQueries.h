/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <vector>

namespace GL {

/**
 * The query targets being measured. GL runs one query of a target at a time: beginning another
 * fails, and its end ends the one that ran. Whoever calls glBeginQuery asks here first, since what
 * it measures may run a module's code, or the engine's, that measures too.
 */
class ActiveQueries {
public:
	/// False when a query of the target runs already: do not begin one then, nor call End.
	bool Begin(uint32_t target)
	{
		for (const uint32_t running: targets) {
			if (Slot(running) == Slot(target))
				return false;
		}
		targets.push_back(target);
		return true;
	}

	void End(uint32_t target) { std::erase(targets, target); }

private:
	// The three that count samples share one (ARB_occlusion_query2).
	static uint32_t Slot(uint32_t target)
	{
		constexpr uint32_t SAMPLES_PASSED = 0x8914;
		constexpr uint32_t ANY_SAMPLES_PASSED = 0x8C2F;
		constexpr uint32_t ANY_SAMPLES_PASSED_CONSERVATIVE = 0x8D6A;
		const bool samples = target == ANY_SAMPLES_PASSED || target == ANY_SAMPLES_PASSED_CONSERVATIVE;
		return samples ? SAMPLES_PASSED : target;
	}

	std::vector<uint32_t> targets;
};

/// Those of the engine's one GL context. Threads take turns with the context (CLoadLock), also in the
/// middle of a measurement, and whoever has it may use this.
inline ActiveQueries activeQueries;

} // namespace GL
