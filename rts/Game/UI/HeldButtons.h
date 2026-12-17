/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>

/**
 * Who a held mouse button belongs to. A press is taken by a receiver, which then gets the moves and
 * the release, or it is a stray: held, but not a press of whoever has the pointer now. The release
 * of a stray is nobody's click, drag or selection.
 */
class HeldButtons {
public:
	enum class Press { None, Taken, Stray };

	void Take(int button) { taken |= Bit(button); stray &= ~Bit(button); }
	void Leave(int button) { stray |= Bit(button); taken &= ~Bit(button); }
	/// A new press, or RmlUi took it: an earlier stray was released where nobody saw it.
	void ForgetStray(int button) { stray &= ~Bit(button); }

	/// The button went up: whose press it was, None when no press was seen.
	Press Release(int button)
	{
		const Press press = (taken & Bit(button)) ? Press::Taken : (stray & Bit(button)) ? Press::Stray : Press::None;
		taken &= ~Bit(button);
		stray &= ~Bit(button);
		return press;
	}

	/// Someone else has the pointer from here on.
	void HandOver() { stray |= taken; taken = 0; }

	bool AnyTaken() const { return taken != 0; }
	bool IsTaken(int button) const { return (taken & Bit(button)) != 0; }
	bool IsStray(int button) const { return (stray & Bit(button)) != 0; }

private:
	static constexpr uint32_t Bit(int button) { return 1u << button; }

	uint32_t taken = 0;
	uint32_t stray = 0;
};
