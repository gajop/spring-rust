/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Game/UI/HeldButtons.h"
#include "Game/UI/ModulePointer.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <utility>

using Press = HeldButtons::Press;

// Who hears of a release that nobody on the way takes, as CMouseHandler offers it.
static std::string Heard(HeldButtons& held, int button)
{
	const HeldButtons::Release release = HeldButtons::ReleaseOf(held.Up(button));
	return std::string(release.rmlUiCapture ? "capture " : "") + (release.rmlUi ? "rmlui " : "") + (release.others ? "others" : "");
}

TEST_CASE("A release goes to whose press it was")
{
	HeldButtons held;
	held.Set(1, Press::Taken);
	CHECK(Heard(held, 1) == "capture others");
	held.Set(1, Press::RmlUi);
	CHECK(Heard(held, 1) == "capture rmlui others");
	held.Set(1, Press::Stray);
	CHECK(Heard(held, 1) == "capture rmlui ");
	// up already, or the press was never seen
	CHECK(Heard(held, 1) == "capture rmlui others");
}

TEST_CASE("A button held while the pointer changes hands is released to nobody")
{
	for (const Press press: {Press::Taken, Press::RmlUi, Press::Stray}) {
		HeldButtons held;
		held.Set(3, press);
		held.Abandon();
		CHECK_FALSE(held.AnyTaken());
		// into the load and out of it again
		held.Abandon();
		held.Set(1, Press::Taken);
		CHECK(Heard(held, 3) == "");
		CHECK(Heard(held, 1) == "capture others");

		// its release was not seen: the next press is a press as any
		held.Set(3, press);
		held.Abandon();
		held.Set(3, Press::RmlUi);
		CHECK(Heard(held, 3) == "capture rmlui others");
	}
	HeldButtons held;
	held.Abandon();
	CHECK(held.Get(1) == Press::None);
}

TEST_CASE("A second button does not take over the first one's drag")
{
	HeldButtons held;
	CHECK(held.DragButton(1) == 1);
	held.Set(1, Press::Taken);
	CHECK(held.DragButton(1) == 1);
	// refused by the module
	held.Set(3, Press::Stray);
	CHECK(held.DragButton(3) == 1);
	held.Up(3);
	// taken, and up before the first
	held.Set(3, Press::Taken);
	CHECK(held.DragButton(3) == 3);
	held.Up(3);
	CHECK(held.DragButton(3) == 1);
	held.Up(1);
	CHECK(held.DragButton(1) == 1);
}

TEST_CASE("While a thread loads the game the intro hears only of its own presses")
{
	// as CMouseHandler while only the loading screen has the pointer: the release reaches the intro
	// when the press was the intro's, and the moves while it has one
	const auto introHears = [](HeldButtons& held, int button) { return held.Up(button) == Press::Taken; };

	HeldButtons held;
	held.Set(1, Press::Taken);
	// the load starts with the left button held
	held.Abandon();
	CHECK_FALSE(held.AnyTaken());
	// the intro takes the right button, refuses the middle one
	held.Set(3, Press::Taken);
	held.Set(2, Press::Stray);
	CHECK(held.AnyTaken());
	CHECK_FALSE(introHears(held, 1));
	CHECK_FALSE(introHears(held, 2));
	// its drag goes on
	CHECK(held.AnyTaken());
	CHECK(introHears(held, 3));
	CHECK_FALSE(held.AnyTaken());
	// up already
	CHECK_FALSE(introHears(held, 3));
}

TEST_CASE("While a thread loads the game the intro's moves are of its own button")
{
	// as CMouseHandler while only the loading screen has the pointer: the last press is the active
	// button, and the moves go to the intro as of DragButton(active) while it has a press
	HeldButtons held;
	int active = 0;
	const auto press = [&](int button, bool taken) {
		active = button;
		held.Set(button, taken ? Press::Taken : Press::Stray);
	};
	const auto moveButton = [&] { return held.DragButton(active); };

	press(1, true);
	CHECK(moveButton() == 1);
	// the intro refuses the right button, which goes up while the left is held
	press(3, false);
	CHECK(moveButton() == 1);
	held.Up(3);
	REQUIRE(held.AnyTaken());
	CHECK(moveButton() == 1);
	// one it takes is its drag until it is up
	press(2, true);
	CHECK(moveButton() == 2);
	held.Up(2);
	CHECK(moveButton() == 1);
	held.Up(1);
	CHECK_FALSE(held.AnyTaken());
}

// Who ends a release while map drawing is on, in CMouseHandler::MouseRelease's order. `rmlUiTakes`:
// whether RmlUi takes the release it is offered.
static std::string EndedInMapDrawing(HeldButtons& held, int button, bool rmlUiTakes)
{
	const HeldButtons::Release release = HeldButtons::ReleaseOf(held.Up(button));
	if (!release.others)
		return (release.rmlUi && rmlUiTakes) ? "rmlui" : "nobody";
	if (release.rmlUiFirst && rmlUiTakes)
		return "rmlui";
	return "map drawing";
}

TEST_CASE("In map drawing a document's press is released to RmlUi, the map's press to map drawing")
{
	HeldButtons held;
	// pressed where a document is seen but cannot be reached: RmlUi keeps the pointer off its
	// contexts until it hears of this release
	held.Set(1, Press::RmlUi);
	CHECK(EndedInMapDrawing(held, 1, true) == "rmlui");
	// the map's press, released over a document
	held.Set(1, Press::Taken);
	CHECK(EndedInMapDrawing(held, 1, true) == "map drawing");
	// a document's press whose release RmlUi does not take: map drawing, as before
	held.Set(1, Press::RmlUi);
	CHECK(EndedInMapDrawing(held, 1, false) == "map drawing");
	// a press nobody saw
	CHECK(EndedInMapDrawing(held, 1, true) == "map drawing");
}

TEST_CASE("A module gets the end of an abandoned press at (-1, -1), also in a view that is offset")
{
	for (const auto& [viewPosX, viewSizeY]: {std::pair{0, 640}, std::pair{320, 640}, std::pair{17, 1}}) {
		const ModulePointer::Position renderer = ModulePointer::ToRenderer(-1, -1, viewPosX, viewSizeY);
		const ModulePointer::Position module = ModulePointer::FromRenderer(renderer.x, renderer.y, viewPosX, viewSizeY);
		CHECK(module.x == -1);
		CHECK(module.y == -1);
	}
	// the renderer's (-1, -1) is no (-1, -1) for the module
	const ModulePointer::Position renderer = ModulePointer::FromRenderer(-1, -1, 320, 640);
	CHECK(renderer.x == -321);
	CHECK(renderer.y == 640);
	// the view's top-left pixel
	const ModulePointer::Position corner = ModulePointer::FromRenderer(320, 0, 320, 640);
	CHECK(corner.x == 0);
	CHECK(corner.y == 639);
}
