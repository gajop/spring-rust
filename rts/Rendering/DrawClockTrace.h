/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdlib>

#include "System/float3.h"
#include "System/UnorderedMap.hpp"

// Developer trace of the draw clock (`SPRING_DRAWCLOCK_TRACE=1`, off by default): per drawn
// frame, how many moving objects were drawn behind where the previous draw put them, along
// their own motion (objects whose motion turned back in the simulation do not count), and how
// many did not move at all. Game.cpp logs one `[drawclock]` line per drawn frame.
namespace DrawClockTrace {

inline bool Enabled()
{
	static const bool enabled = [] {
		const char* value = std::getenv("SPRING_DRAWCLOCK_TRACE");
		return value != nullptr && (value[0] == '1' || value[0] == '2');
	}();
	return enabled;
}

// `SPRING_DRAWCLOCK_TRACE=2`: the trace, and each drawn frame's number (the `draw=` of its
// `[drawclock]` line) stamped into the picture's top-left corner just before the swap, so a
// screen recording of real-time drawing can be matched to the trace frame by frame. Bit i of
// the number is the 8x8 pixel cell i along the top edge (white 1, black 0); cells 24 and 25
// are always white and black.
inline bool Stamp()
{
	static const bool stamp = [] {
		const char* value = std::getenv("SPRING_DRAWCLOCK_TRACE");
		return value != nullptr && value[0] == '2';
	}();
	return stamp;
}

class Tracker {
public:
	int moving = 0;
	int back = 0;
	int frozen = 0;
	float backElmos = 0.0f;

	void Begin()
	{
		moving = back = frozen = 0;
		backElmos = 0.0f;
		next.clear();
	}

	// `tick`: the object's motion over its last simulation frame (pos - preFrameTra).
	void Add(int id, const float3& drawPos, const float3& tick)
	{
		next[id] = {drawPos, tick};
		const float tickLength = tick.Length();
		if (tickLength < 0.5f)
			return;
		const auto it = last.find(id);
		if (it == last.end())
			return;
		const float3 step = drawPos - it->second.drawPos;
		// Much further than its own motion: a reused id or a teleport, not a draw step.
		if (step.Length() > 4.0f * tickLength + 8.0f)
			return;
		const float along = step.dot(tick) / tickLength;
		moving += 1;
		// Its simulated motion turned back (a push, a turn): drawing it back is right.
		if (it->second.tick.dot(tick) <= 0.0f)
			return;
		if (along < -0.05f * tickLength) {
			back += 1;
			backElmos -= along;
		} else if (step.Length() < 0.02f * tickLength) {
			frozen += 1;
		}
	}

	void End() { last.swap(next); }

private:
	struct Seen {
		float3 drawPos;
		float3 tick;
	};
	spring::unordered_map<int, Seen> last;
	spring::unordered_map<int, Seen> next;
};

inline Tracker& Units()
{
	static Tracker tracker;
	return tracker;
}

inline Tracker& Projectiles()
{
	static Tracker tracker;
	return tracker;
}

}
