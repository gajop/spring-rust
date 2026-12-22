#pragma once

#include "System/Platform/Threading.h"
#include "System/Platform/Watchdog.h"
#include "System/Input/InputHandler.h"

namespace spring {
	static void UnfreezeSpring(WatchdogThreadnum num = WDT_MAIN, int everyN = 1) {
		assert(everyN > 0);
		static int counter = 0;
		static int pEveryN = -1;
		if (everyN != pEveryN) {
			counter = 0;
			pEveryN = everyN;
		}

		if (counter % everyN == 0) {
			Watchdog::ClearTimer(num);
			// a loading thread has the main thread beside it, which reads them
			if (Threading::IsMainThread())
				input.PushEvents();
		}
		++counter;
	}
}