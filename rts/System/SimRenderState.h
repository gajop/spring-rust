/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SIM_RENDER_STATE_H
#define SIM_RENDER_STATE_H

#include <atomic>

namespace SimRenderBridge {

struct RenderSnapshot;

namespace detail {
	extern std::atomic<bool> running;
	extern thread_local bool isSimThread;
	extern thread_local bool isSimTask;
	extern thread_local bool serializingSave;
	extern thread_local const RenderSnapshot* renderSnapshot;
}

inline bool IsRunning()
{
#ifdef HEADLESS
	return false;
#else
	return detail::running.load(std::memory_order_acquire);
#endif
}

inline bool IsSimThread()
{
	return IsRunning() && detail::isSimThread;
}

inline bool IsSimulationContext()
{
	return IsRunning() && (detail::isSimThread || detail::isSimTask);
}

#ifdef SIM_RENDER_OVERLAP_CHECKS
void CheckSimAccess(const char* accessor = __builtin_FUNCTION());
#else
inline void CheckSimAccess() {}
#endif

inline const RenderSnapshot* RenderSnapshotPtr()
{
	return IsRunning() ? detail::renderSnapshot : nullptr;
}

inline bool IsRenderThread()
{
	return RenderSnapshotPtr() != nullptr;
}

}

#endif
