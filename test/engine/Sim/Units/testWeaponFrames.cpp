/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <limits>
#include <vector>

#include "Sim/Units/UnitChangeLog.h"
#include "Sim/Weapons/WeaponFrames.h"
#include "Sim/Weapons/WeaponTarget.h"

using WeaponFrames::ForcedAimFrame;
using WeaponFrames::NotedTarget;
using WeaponFrames::ReaimDue;

namespace {
	constexpr int INT_MAX_ = std::numeric_limits<int>::max();
	constexpr int INT_MIN_ = std::numeric_limits<int>::min();
}

TEST_CASE("A reaim deadline past an int's range is not due", "[weapon-frames]")
{
	// the first frame at which lastAimedFrame + reaimTime leaves an int (it wrapped negative,
	// so every frame was "due")
	CHECK_FALSE(ReaimDue(100, 100, INT_MAX_ - 99));
	CHECK_FALSE(ReaimDue(100, 100, INT_MAX_));
	CHECK(ReaimDue(INT_MAX_, 0, INT_MAX_));
	CHECK_FALSE(ReaimDue(INT_MAX_ - 1, 0, INT_MAX_));
	CHECK(ReaimDue(130, 100, 30));
	CHECK_FALSE(ReaimDue(129, 100, 30));
}

TEST_CASE("Two forced aims in a row stay in the past", "[weapon-frames]")
{
	// forceAim by a huge amount, twice: the second used to wrap into the far future
	int last = ForcedAimFrame(1000, INT_MAX_);
	CHECK(last == 1000 - INT_MAX_);
	last = ForcedAimFrame(last, INT_MAX_);
	CHECK(last == INT_MIN_);
	CHECK(ReaimDue(1000, last, INT_MAX_));
	CHECK(ForcedAimFrame(INT_MIN_, 15) == INT_MIN_);
	// a negative amount moves it forward, held to the range too
	CHECK(ForcedAimFrame(INT_MAX_ - 1, -5) == INT_MAX_);
}

TEST_CASE("A restored weapon's first target is a change, whatever it is", "[weapon-frames]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t cursor = log.Head();
	const auto read = [&] {
		std::vector<std::int32_t> units(8);
		std::vector<std::uint32_t> kinds(8);
		std::uint32_t count = 0;
		std::uint64_t next = 0;
		REQUIRE(log.Collect(cursor, CUnitChangeLog::WeaponTargets, units.data(), kinds.data(), 8, count, next) == CUnitChangeLog::Read::Ok);
		cursor = next;
		units.resize(count);
		return units;
	};

	// a restored weapon (the noted target is not saved): its target is none, at the origin
	NotedTarget noted;
	// a reader reads it, reads again (nothing), and only then does the weapon update to no
	// target: the reader must still hear of it, it cannot tell the restored target was none
	CHECK(read().empty());
	CHECK(read().empty());
	if (noted.Note(Target_None, -1, float3()))
		log.Mark(4, CUnitChangeLog::WeaponTargets);
	CHECK(read() == std::vector<std::int32_t>{4});

	// the same target again is no change; a ground target at the origin is one
	CHECK_FALSE(noted.Note(Target_None, -1, float3()));
	CHECK(noted.Note(Target_Pos, -1, float3()));
	CHECK_FALSE(noted.Note(Target_Pos, -1, float3()));
	// exactly compared: -0 is another position than 0
	CHECK(noted.Note(Target_Pos, -1, float3(-0.0f, 0.0f, 0.0f)));
	CHECK(noted.Note(Target_Unit, 7, float3()));
}

TEST_CASE("Salvo deadlines and counts stay in an int's range", "[weapon-frames]")
{
	using WeaponFrames::FirstOfSalvo;
	using WeaponFrames::FrameAfter;
	using WeaponFrames::SalvoLeftAfterShot;
	// a windup of 71,582,784 s is 2,147,483,520 frames in binary32: at frame 128 the deadline
	// is the first past INT_MAX, held there (never reached, not wrapped into the past)
	const int windup = static_cast<int>(71582784.0f * 30.0f);
	CHECK(FrameAfter(127, windup) == INT_MAX_);
	CHECK(FrameAfter(128, windup) == INT_MAX_);
	CHECK(FrameAfter(100, -200) == -100);
	CHECK(FrameAfter(INT_MIN_, -1) == INT_MIN_);
	// a burst of INT_MIN: no overflow in the first-shot test, and no decrement past INT_MIN
	CHECK_FALSE(FirstOfSalvo(INT_MAX_, INT_MIN_));
	CHECK(FirstOfSalvo(4, 5));
	CHECK(SalvoLeftAfterShot(INT_MIN_) == INT_MIN_);
	CHECK(SalvoLeftAfterShot(1) == 0);
}

TEST_CASE("The reload display stays in 0..100 for any frame and duration", "[weapon-frames]")
{
	using WeaponFrames::ReloadPercent;
	CHECK(ReloadPercent(330, 300, 30.0f) == 0);
	CHECK(ReloadPercent(315, 300, 30.0f) == 50);
	CHECK(ReloadPercent(315, 300, 30.9f) == 50); // whole frames, as before
	// a far-future frame an API set (7.16e9 percent before)
	CHECK(ReloadPercent(2147483520, 300, 30.0f) == 0);
	CHECK(ReloadPercent(INT_MAX_, INT_MIN_, 1.0f) == 0);
	// below one frame, none, NaN: one frame
	CHECK(ReloadPercent(301, 300, 0.25f) == 0);
	CHECK(ReloadPercent(301, 300, -5.0f) == 0);
	CHECK(ReloadPercent(301, 300, std::numeric_limits<float>::quiet_NaN()) == 0);
	// a very slow reload speed: a huge or infinite duration
	CHECK(ReloadPercent(301, 300, 1e30f) == 100);
	CHECK(ReloadPercent(301, 300, std::numeric_limits<float>::infinity()) == 100);
	CHECK(ReloadPercent(INT_MAX_, 0, 1e30f) == 100);
}

TEST_CASE("An API's float becomes an int only where it truncates to one", "[weapon-frames]")
{
	using WeaponFrames::TruncateToInt;
	int out = 7;
	CHECK(TruncateToInt(12.9f, out));
	CHECK(out == 12);
	CHECK(TruncateToInt(-12.9f, out));
	CHECK(out == -12);
	CHECK(TruncateToInt(2147483520.0f, out));
	CHECK(out == 2147483520);
	CHECK(TruncateToInt(-2147483648.0f, out));
	CHECK(out == INT_MIN_);
	// the first float past either end, infinities and NaN: refused (the int is still defined)
	CHECK_FALSE(TruncateToInt(2147483648.0f, out));
	CHECK_FALSE(TruncateToInt(-2147483904.0f, out));
	CHECK_FALSE(TruncateToInt(std::numeric_limits<float>::infinity(), out));
	CHECK_FALSE(TruncateToInt(-std::numeric_limits<float>::infinity(), out));
	CHECK_FALSE(TruncateToInt(std::numeric_limits<float>::quiet_NaN(), out));
}
