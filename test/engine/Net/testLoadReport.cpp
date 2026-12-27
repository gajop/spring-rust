/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Game/LoadingState.h"
#include "Net/LoadReport.h"

#include <catch_amalgamated.hpp>

namespace {
	spring_time At(int ms) { return spring_time::fromMilliSecs(ms); }

	LoadReport Step(const char* step, std::uint32_t done)
	{
		LoadReport report;
		report.done = done;
		report.total = 10;
		report.step = step;
		return report;
	}
}

TEST_CASE("The server tells a slow load from a stuck one and from silence")
{
	PlayerLoading loading;
	CHECK(loading.Status(At(5000)).heardMs == 0);

	loading.Reported(Step("Models", 3), 7, At(10000));
	// A long step: the loading runs and its count stands.
	loading.Reported(Step("Models", 3), 9, At(12000));
	PlayerLoadStatus status = loading.Status(At(12500));
	CHECK(status.heardMs == 500);
	CHECK(status.aliveMs == 500);
	CHECK(status.changedMs == 2500);
	CHECK(status.report.step == "Models");

	// The player's game answers, and nothing ran since.
	loading.Reported(Step("Models", 3), 9, At(40000));
	status = loading.Status(At(40500));
	CHECK(status.heardMs == 500);
	CHECK(status.aliveMs == 28500);

	// Then nothing is heard at all.
	status = loading.Status(At(60000));
	CHECK(status.heardMs == 20000);
	CHECK(status.aliveMs == 48000);
}

TEST_CASE("A player whose loading has not begun is counted from its connection")
{
	PlayerLoading loading;
	loading.Reported(Step("Models", 3), 7, At(1000));
	loading.Connected(At(20000));
	PlayerLoadStatus status = loading.Status(At(32000));
	CHECK(status.report == LoadReport());
	CHECK(status.heardMs == 12000);
	CHECK(status.aliveMs == 12000);

	// The first report is a sign of life, whatever its count.
	loading.Reported(LoadReport(), 0, At(40000));
	status = loading.Status(At(40100));
	CHECK(status.aliveMs == 100);
	CHECK(status.changedMs == 100);
}

TEST_CASE("A client reports the step it is at, and a sign of life with each")
{
	loading::Begin();
	LoadReport report;
	const std::uint32_t start = loading::GetReport(report);
	CHECK(report.step.empty());

	loading::SetStep("Loading Map Tiles");
	loading::SetWorldStep(3, 13);
	CHECK(loading::GetReport(report) > start);
	CHECK(report.step == "Loading Map Tiles");
	CHECK(report.done == 3);
	CHECK(report.total == 13);

	const std::uint32_t before = loading::GetReport(report);
	CHECK(loading::GetReport(report) == before);
	loading::Beat();
	CHECK(loading::GetReport(report) == before + 1);

	// While the game prepares: the count that moved last, not the last one set again.
	loading::SetPhase(loading::Phase::Preparing);
	loading::SetStage("textures", 1, 4);
	loading::SetStage("models", 5, 9);
	loading::SetStage("textures", 1, 4);
	loading::GetReport(report);
	CHECK(report.step == "models");
	CHECK(report.done == 5);
}

TEST_CASE("A new load knows nothing of the last one's players")
{
	loading::Begin();
	PlayerLoadStatus status;
	status.connection = PlayerLoadStatus::Lost;
	status.heardMs = 400;
	loading::SetPlayer(1, status);
	PlayerLoadStatus read;
	spring_sleep(spring_msecs(20));
	CHECK(loading::GetPlayer(1, read));
	CHECK(read.connection == PlayerLoadStatus::Lost);
	// told 20 ms ago or more
	CHECK(read.heardMs >= 420);
	CHECK_FALSE(loading::GetPlayer(0, read));
	loading::Begin();
	CHECK_FALSE(loading::GetPlayer(1, read));
}
