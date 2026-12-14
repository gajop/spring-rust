/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef WEAPON_FRAMES_H
#define WEAPON_FRAMES_H

#include <algorithm>
#include <cstdint>
#include <limits>

#include "System/float3.h"

// Frame arithmetic and target bookkeeping of CWeapon, apart so tests reach it without a sim.
namespace WeaponFrames {
	// Whether `reaimTime` frames have passed since `lastAimedFrame`, in 64 bits: any two ints
	// (a reaim time Lua or a native module set, a last aim forceAim moved into the past).
	constexpr bool ReaimDue(int frameNum, int lastAimedFrame, int reaimTime)
	{
		return std::int64_t(frameNum) >= std::int64_t(lastAimedFrame) + reaimTime;
	}

	// The last aim moved `frames` into the past (forceAim), held to an int's range: forcing
	// again keeps it forced, never wraps it into the future.
	constexpr int ForcedAimFrame(int lastAimedFrame, int frames)
	{
		const std::int64_t frame = std::int64_t(lastAimedFrame) - frames;
		return static_cast<int>(std::clamp<std::int64_t>(frame, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
	}

	// The target as the change log last saw it. Not saved: a new or restored weapon has seen
	// none (a type no target has), so its first Note always reports a change, whatever the
	// target, a target at the origin and no target included.
	struct NotedTarget {
		static constexpr int NONE_SEEN = -1;
		int type = NONE_SEEN;
		int id = -1;
		float3 pos;

		// Note a target; true when it differs from the last one noted. Positions compare
		// exactly, as a reader reads them (float3's == allows a relative tolerance).
		bool Note(int newType, int newID, const float3& newPos)
		{
			if (newType == type && newID == id && newPos.binarySame(pos))
				return false;
			type = newType;
			id = newID;
			pos = newPos;
			return true;
		}
	};
}

#endif
