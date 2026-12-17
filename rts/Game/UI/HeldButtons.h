/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <bit>
#include <cstdint>

/**
 * Who a held mouse button belongs to, and so who hears of its release.
 */
class HeldButtons {
public:
	enum class Press {
		None,      ///< no press was seen
		Taken,     ///< a receiver took it, and gets the moves and the release
		RmlUi,     ///< a document took it
		Stray,     ///< offered to RmlUi and refused by it and by everyone after
		Abandoned, ///< held while the pointer changed hands: not a press of who has it now
	};

	/// Who a release is offered to, in this order. `others`: the receivers, the selection, the camera.
	/// `rmlUiFirst`: RmlUi before map drawing, which did not see the press.
	struct Release {
		bool rmlUiCapture;
		bool rmlUi;
		bool others;
		bool rmlUiFirst;
	};
	static constexpr Release ReleaseOf(Press press)
	{
		switch (press) {
			case Press::Taken:     return {true, false, true, false};
			case Press::RmlUi:     return {true, true, true, true};
			case Press::Stray:     return {true, true, false, false};
			case Press::Abandoned: return {false, false, false, false};
			default:               return {true, true, true, false};
		}
	}

	void Set(int button, Press press)
	{
		for (uint32_t& mask: held)
			mask &= ~(1u << button);
		if (press != Press::None)
			Held(press) |= 1u << button;
	}
	Press Get(int button) const
	{
		for (uint32_t i = 0; i < held.size(); ++i) {
			if ((held[i] & (1u << button)) != 0)
				return static_cast<Press>(i);
		}
		return Press::None;
	}
	/// The button went up: whose press it was.
	Press Up(int button)
	{
		const Press press = Get(button);
		Set(button, Press::None);
		return press;
	}
	/// Someone else has the pointer from here on.
	void Abandon()
	{
		uint32_t all = 0;
		for (uint32_t& mask: held) {
			all |= mask;
			mask = 0;
		}
		Held(Press::Abandoned) = all;
	}

	bool AnyTaken() const { return held[static_cast<uint32_t>(Press::Taken)] != 0; }
	bool IsTaken(int button) const { return Get(button) == Press::Taken; }
	/// The button whose drag goes on: `button`, unless only another one is taken.
	int DragButton(int button) const
	{
		return (!AnyTaken() || IsTaken(button)) ? button : std::countr_zero(held[static_cast<uint32_t>(Press::Taken)]);
	}

private:
	uint32_t& Held(Press press) { return held[static_cast<uint32_t>(press)]; }

	/// by Press, a bit for each button
	std::array<uint32_t, 5> held = {};
};
