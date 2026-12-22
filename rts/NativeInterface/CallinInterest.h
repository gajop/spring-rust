/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>

// The game module callin this thread is dispatching, so that the module can say it has no use for
// it (SystemControlApi::DropCurrentCallin), as a Lua handle drops a callin no widget or gadget
// handles (Script.UpdateCallIn). Wasm modules and native modules each set it around their own
// dispatch; nested dispatches restore the outer one.
namespace callin_interest {

using Drop = bool (*)(void* owner, std::uint32_t callin);

struct Current {
	Drop drop = nullptr;
	void* owner = nullptr;
	std::uint32_t callin = 0;
};

inline thread_local Current current{};

class Scope {
public:
	Scope(Drop drop, void* owner, std::uint32_t callin)
		: saved(current)
	{
		current = {drop, owner, callin};
	}
	~Scope() { current = saved; }
	Scope(const Scope&) = delete;
	Scope& operator=(const Scope&) = delete;

private:
	Current saved;
};

// No game module callin is running on this thread: subscriber lists may be rebuilt.
inline bool Idle() { return current.drop == nullptr; }

} // namespace callin_interest
