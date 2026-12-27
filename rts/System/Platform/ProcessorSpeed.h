/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

namespace Platform {
	struct ProcessorSpeed {
		// The speed it runs at as a share of its rated one: above 1 while it boosts, far below while
		// it is held back (heat, power, a battery). 0: not known, or not measured yet.
		float share = 0.0f;
		// Seconds since that was measured.
		float age = 0.0f;
	};

	// The newest measurement. Asking has the next one made, on a thread of its own and at most once
	// a second, so it never waits; nothing is measured while nobody asks.
	// Linux: the fastest core's speed now. Windows: the busy time's average over all cores since the
	// measurement before (the "% Processor Performance" counter).
	ProcessorSpeed GetProcessorSpeed();
}
