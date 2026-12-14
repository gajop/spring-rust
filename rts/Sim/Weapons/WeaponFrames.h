/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef WEAPON_FRAMES_H
#define WEAPON_FRAMES_H

#include <algorithm>
#include <cmath>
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

	// `delay` frames after `frame`, held to an int's range (a windup or burst delay any int
	// may be: a deadline past the range is never reached, not wrapped into the past).
	constexpr int FrameAfter(int frame, int delay)
	{
		const std::int64_t at = std::int64_t(frame) + delay;
		return static_cast<int>(std::clamp<std::int64_t>(at, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
	}

	// Whether a salvo with `salvoLeft` shots left of `salvoSize` is at its first shot.
	constexpr bool FirstOfSalvo(int salvoLeft, int salvoSize)
	{
		return std::int64_t(salvoLeft) == std::int64_t(salvoSize) - 1;
	}

	// Shots left after one more (a negative count, which never reaches 0, stops at INT_MIN).
	constexpr int SalvoLeftAfterShot(int salvoLeft)
	{
		return (salvoLeft == std::numeric_limits<int>::min()) ? salvoLeft : salvoLeft - 1;
	}

	// The last aim moved `frames` into the past (forceAim), held to an int's range: forcing
	// again keeps it forced, never wraps it into the future.
	constexpr int ForcedAimFrame(int lastAimedFrame, int frames)
	{
		const std::int64_t frame = std::int64_t(lastAimedFrame) - frames;
		return static_cast<int>(std::clamp<std::int64_t>(frame, std::numeric_limits<int>::min(), std::numeric_limits<int>::max()));
	}

	// `value` held to the floats whose truncation is an int, [INT_MIN, the last float below
	// 2^31] (NaN to the top), and truncated: no branch (minss and maxss, written in their
	// operand order, then the conversion, defined for any input). Whether it was in range is
	// whether holding it left it as it was: false for NaN, infinities and anything an int
	// cannot hold.
	constexpr bool TruncateToInt(float value, int& out)
	{
		constexpr float top = 2147483520.0f, bottom = -2147483648.0f;
		const float below = value < top ? value : top;
		const float held = below > bottom ? below : bottom;
		out = static_cast<int>(held);
		return held == value;
	}

	// The reload done, in percent (0..100), of a weapon off reload at `reloadStatus` with a
	// reload of `duration` frames: for display, any frame an API set and any duration (below
	// one frame, NaN, a very slow reload speed's huge one) without leaving an int.
	inline int ReloadPercent(int reloadStatus, int frameNum, float duration)
	{
		const float frames = (duration >= 1.0f) ? std::trunc(duration) : 1.0f;
		const float left = float(std::int64_t(reloadStatus) - frameNum) / frames;
		return 100 - int(100.0f * std::clamp(left, 0.0f, 1.0f) + 0.5f);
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
