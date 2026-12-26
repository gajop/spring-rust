/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Net/SyncSettings.h"

#include <catch_amalgamated.hpp>

TEST_CASE("Settings arrive as they were sent")
{
	const SyncSettings sent = {{"a", "1"}, {"b", ""}, {"c", "x = y"}};
	SyncSettings got = {{"old", "gone"}};

	REQUIRE(UnpackSyncSettings(PackSyncSettings(sent), got));
	CHECK(got == sent);

	REQUIRE(UnpackSyncSettings("", got));
	CHECK(got.empty());
}

TEST_CASE("Text that is no settings is refused")
{
	SyncSettings got;
	CHECK_FALSE(UnpackSyncSettings("a", got));
	CHECK_FALSE(UnpackSyncSettings("a=1", got));
	CHECK_FALSE(UnpackSyncSettings("=1\n", got));
	CHECK_FALSE(UnpackSyncSettings("a\nb=1\n", got));
	CHECK_FALSE(UnpackSyncSettings("a=1\na=2\n", got));
	CHECK_FALSE(UnpackSyncSettings("a=\x1b[31m\n", got));
	CHECK_FALSE(UnpackSyncSettings("a=\xff\n", got));
	CHECK_FALSE(UnpackSyncSettings("a=" + std::string(5000, 'x') + "\n", got));

	std::string many;
	for (int i = 0; i < 100; ++i)
		many += std::to_string(i) + "=1\n";
	CHECK_FALSE(UnpackSyncSettings(many, got));
}

TEST_CASE("A difference names the setting and both values")
{
	const SyncSettings host = {{"NANS", "sinks"}, {"TIMERS", "off"}};

	CHECK(DescribeSyncDifference(host, "Ann", host).empty());
	CHECK(DescribeSyncDifference(host, "Ann", {{"NANS", "all"}, {"TIMERS", "off"}}) == "NANS is \"all\", Ann has \"sinks\"");
	CHECK(DescribeSyncDifference(host, "Ann", {{"NANS", "sinks"}}) == "TIMERS is not known, Ann has \"off\"");
	CHECK(DescribeSyncDifference(host, "Ann", {{"NANS", "all"}, {"TIMERS", "on"}}) ==
		"NANS is \"all\", Ann has \"sinks\"; TIMERS is \"on\", Ann has \"off\"");
	CHECK(DescribeSyncDifference({}, "Ann", {{"1", ""}, {"2", ""}, {"3", ""}, {"4", ""}, {"5", ""}, {"6", ""}}).ends_with("; and 2 more"));
}
