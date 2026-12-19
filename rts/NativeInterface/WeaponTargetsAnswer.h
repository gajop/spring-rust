/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <cstdint>

// Where a game module's answer to the AllowWeaponTargets callin goes: the dispatch that runs it
// points this thread's slot at the search's lists, and SystemControlApi::AnswerWeaponTargets
// writes the module's answers there (each target's `allowed` taken with what earlier clients
// said, its priority replaced).
namespace weapon_targets {
struct Answer {
	std::uint8_t* allowed = nullptr;
	float* priorities = nullptr;
	std::size_t count = 0;
	bool answered = false;
};

inline thread_local Answer* current = nullptr;

class Scope {
public:
	explicit Scope(Answer* answer): previous(current) { current = answer; }
	~Scope() { current = previous; }
	Scope(const Scope&) = delete;
	Scope& operator=(const Scope&) = delete;
private:
	Answer* previous;
};
} // namespace weapon_targets
