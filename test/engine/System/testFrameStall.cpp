/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStallSpans.h"

#include <catch_amalgamated.hpp>

namespace {
	FrameStall::Span Ms(const char* name, int start, int end)
	{
		return {name, spring_time::fromMilliSecs(start), spring_time::fromMilliSecs(end)};
	}
}

TEST_CASE("A slow frame's spans read as a tree in time order")
{
	// Spans arrive as they end: inner ones first.
	CHECK(FrameStall::Describe({Ms("callin", 20, 90), Ms("world", 10, 95), Ms("draw", 10, 100), Ms("swap", 100, 110)}) ==
		"draw 90 [world 85 [callin 70]], swap 10");
	CHECK(FrameStall::Describe({Ms("input", 0, 10), Ms("a", 10, 20), Ms("b", 20, 40), Ms("draw", 10, 50)}) ==
		"input 10, draw 40 [a 10, b 20]");
	CHECK(FrameStall::Describe({}) == "nothing the engine times");
}

TEST_CASE("A slow machine's usual frames are no stalls")
{
	CHECK(FrameStall::Threshold(100, 5) == 100);
	CHECK(FrameStall::Threshold(100, 60) == 240);
	CHECK(FrameStall::Threshold(0, 60) == 0);
}
