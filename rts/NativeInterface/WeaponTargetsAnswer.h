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

// Takes a module's answer into this thread's lists. False, with nothing written, outside the
// callin (on any other thread too) and for lists of another length.
inline bool Give(const std::uint8_t* allowed, std::size_t allowedCount, const float* priorities, std::size_t priorityCount)
{
	Answer* answer = current;
	if (answer == nullptr || allowedCount != answer->count || priorityCount != answer->count ||
		(answer->count != 0 && (allowed == nullptr || priorities == nullptr)))
		return false;
	for (std::size_t i = 0; i < answer->count; ++i) {
		answer->allowed[i] = answer->allowed[i] && allowed[i] != 0;
		answer->priorities[i] = priorities[i];
	}
	answer->answered = true;
	return true;
}
} // namespace weapon_targets
