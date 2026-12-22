/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include "Game/VideoSubframes.h"

namespace {

// Expects a draw at time offset `offset`.
void Draws(const VideoSubframes::Output& out, float offset)
{
	CHECK(!out.advance);
	CHECK(out.setOffset);
	CHECK(out.offset == offset);
}

}

TEST_CASE("A sim frame is drawn at every offset, then the next is asked for")
{
	VideoSubframes subframes;
	for (int frame = 7; frame < 10; frame++) {
		for (int k = 0; k < 4; k++)
			Draws(subframes.Next({true, 1, false, frame, 4}), k / 4.0f);
		CHECK(subframes.Next({true, 1, false, frame, 4}).advance);
	}
}

TEST_CASE("A recording restarted between two draws of a frame starts it over")
{
	VideoSubframes subframes;
	Draws(subframes.Next({true, 1, false, 7, 4}), 0.0f);
	Draws(subframes.Next({true, 1, false, 7, 4}), 0.25f);
	// Stopped and started with no draw between: only the count of starts tells.
	for (int k = 0; k < 2; k++)
		Draws(subframes.Next({true, 2, false, 7, 2}), k / 2.0f);
	CHECK(subframes.Next({true, 2, false, 7, 2}).advance);
}

TEST_CASE("A recording started while paused leaves no old offset")
{
	VideoSubframes subframes;
	Draws(subframes.Next({true, 1, true, 7, 4}), 0.0f);
	CHECK(!subframes.Next({true, 1, true, 7, 4}).setOffset);
	// Unpaused, the rest of the frame's offsets, none twice.
	for (int k = 1; k < 4; k++)
		Draws(subframes.Next({true, 1, false, 7, 4}), k / 4.0f);
	CHECK(subframes.Next({true, 1, false, 7, 4}).advance);
}

TEST_CASE("Paused part way through a frame, it goes on from the same draw")
{
	VideoSubframes subframes;
	Draws(subframes.Next({true, 1, false, 7, 4}), 0.0f);
	Draws(subframes.Next({true, 1, false, 7, 4}), 0.25f);
	for (int k = 0; k < 3; k++) {
		const auto out = subframes.Next({true, 1, true, 7, 4});
		CHECK(!out.advance);
		CHECK(!out.setOffset);
	}
	Draws(subframes.Next({true, 1, false, 7, 4}), 0.5f);
}

TEST_CASE("One draw a frame keeps a caller's offset after the first")
{
	VideoSubframes subframes;
	Draws(subframes.Next({true, 1, false, 7, 1}), 0.0f);
	CHECK(subframes.Next({true, 1, false, 7, 1}).advance);
	CHECK(!subframes.Next({true, 1, false, 8, 1}).setOffset);
}
