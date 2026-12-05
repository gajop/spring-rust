/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/SimRenderState.h"

#ifdef SIM_RENDER_OVERLAP_CHECKS
#include <cstdio>
#include <cstdlib>

void SimRenderBridge::CheckSimAccess(const char* accessor)
{
	if (!IsDrawingWorld())
		return;

	std::fprintf(stderr, "SimRenderOverlap: live simulation access from world draw: %s\n", accessor);
	std::abort();
}
#endif

namespace SimRenderBridge::detail {

constinit std::atomic<bool> running{false};
constinit thread_local bool isSimThread = false;
constinit thread_local bool drawingWorld = false;
constinit thread_local const RenderSnapshot* renderSnapshot = nullptr;

}
