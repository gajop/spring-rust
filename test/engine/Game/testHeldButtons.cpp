/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Game/UI/HeldButtons.h"

#include <catch_amalgamated.hpp>

using Press = HeldButtons::Press;

TEST_CASE("A press and its release")
{
	HeldButtons held;
	CHECK(held.Release(1) == Press::None);
	held.Take(1);
	held.Take(3);
	CHECK(held.AnyTaken());
	CHECK(held.Release(1) == Press::Taken);
	CHECK(held.AnyTaken());
	CHECK(held.Release(3) == Press::Taken);
	CHECK_FALSE(held.AnyTaken());
	CHECK(held.Release(3) == Press::None);
}

TEST_CASE("A press nobody took is a stray")
{
	HeldButtons held;
	held.Take(1);
	held.Leave(1);
	CHECK_FALSE(held.AnyTaken());
	CHECK(held.IsStray(1));
	CHECK(held.Release(1) == Press::Stray);
	CHECK(held.Release(1) == Press::None);
}

TEST_CASE("A button held across a change of owner is not the new owner's")
{
	HeldButtons held;
	held.Take(1);
	held.HandOver();
	CHECK_FALSE(held.AnyTaken());
	held.Take(3);
	CHECK(held.Release(1) == Press::Stray);
	CHECK(held.Release(3) == Press::Taken);

	// its release was not seen: the next press is a press as any
	held.Take(1);
	held.HandOver();
	held.ForgetStray(1);
	CHECK(held.Release(1) == Press::None);
	held.Take(1);
	held.HandOver();
	held.Take(1);
	CHECK(held.Release(1) == Press::Taken);
}
