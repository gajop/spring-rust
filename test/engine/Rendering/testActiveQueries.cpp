/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Rendering/GL/ActiveQueries.h"

#include <catch_amalgamated.hpp>

#include <thread>

static constexpr uint32_t TIME_ELAPSED = 0x88BF;
static constexpr uint32_t PRIMITIVES_GENERATED = 0x8C87;
static constexpr uint32_t SAMPLES_PASSED = 0x8914;
static constexpr uint32_t ANY_SAMPLES_PASSED = 0x8C2F;
static constexpr uint32_t ANY_SAMPLES_PASSED_CONSERVATIVE = 0x8D6A;

TEST_CASE("One query of a target runs at a time")
{
	GL::ActiveQueries queries;
	CHECK(queries.Begin(TIME_ELAPSED));
	CHECK_FALSE(queries.Begin(TIME_ELAPSED));
	CHECK(queries.Begin(PRIMITIVES_GENERATED));
	queries.End(TIME_ELAPSED);
	CHECK(queries.Begin(TIME_ELAPSED));
	CHECK_FALSE(queries.Begin(PRIMITIVES_GENERATED));
}

TEST_CASE("The targets that count samples are one")
{
	for (const uint32_t running: {SAMPLES_PASSED, ANY_SAMPLES_PASSED, ANY_SAMPLES_PASSED_CONSERVATIVE}) {
		GL::ActiveQueries queries;
		CHECK(queries.Begin(running));
		CHECK_FALSE(queries.Begin(SAMPLES_PASSED));
		CHECK_FALSE(queries.Begin(ANY_SAMPLES_PASSED));
		CHECK_FALSE(queries.Begin(ANY_SAMPLES_PASSED_CONSERVATIVE));
		CHECK(queries.Begin(TIME_ELAPSED));
		queries.End(running);
		CHECK(queries.Begin(ANY_SAMPLES_PASSED));
	}
}

TEST_CASE("The thread that takes the context over sees what runs in it")
{
	REQUIRE(GL::activeQueries.Begin(TIME_ELAPSED));
	bool other = true;
	std::thread([&] { other = GL::activeQueries.Begin(TIME_ELAPSED); }).join();
	CHECK_FALSE(other);
	GL::activeQueries.End(TIME_ELAPSED);
}
