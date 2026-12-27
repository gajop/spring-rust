/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

// When a match of several players starts without those who have not loaded (GAME\StartWaitSeconds):
// a majority of the players who are there decides, or the wait runs out. They can also call it off.
enum class StartVote : std::uint8_t {
	None = 0,
	// start now, without the missing
	Start = 1,
	// call the match off
	Cancel = 2,
};

enum class StartDecision : std::uint8_t { Wait, Start, Cancel };

// One the match has a place for.
struct StartVoter {
	// plays, rather than watches
	bool player = false;
	// the match does not start before it has loaded, whatever the votes: the host's own client
	bool required = false;
	// connected, and its game loaded
	bool ready = false;
	// connected, and its game's loading runs
	bool loading = false;
	int allyTeam = 0;
	StartVote vote = StartVote::None;
};

struct StartWait {
	static constexpr std::uint32_t NO_LIMIT = std::numeric_limits<std::uint32_t>::max();

	std::uint8_t players = 0;
	std::uint8_t ready = 0;
	std::uint8_t votesStart = 0;
	std::uint8_t votesCancel = 0;
	// Votes that decide: more than half of the players who are ready or still load. One who is
	// stuck, silent or gone does not count; one who loads keeps the first to be ready from
	// deciding for all.
	std::uint8_t needed = 0;
	// Whether it may start without the missing: two sides have a player who is ready, or the
	// players are all on one side.
	bool canStart = false;
	// until it starts without the missing, while it may
	std::uint32_t leftMs = NO_LIMIT;

	StartDecision Count(std::span<const StartVoter> voters, std::uint32_t waitedMs, std::uint32_t limitMs)
	{
		*this = {};
		// Only watchers (a match among computer players): they are who it waits for.
		const bool watched = std::ranges::none_of(voters, &StartVoter::player);
		std::vector<int> sides, readySides;
		bool required = true;
		int there = 0;
		for (const StartVoter& voter: voters) {
			required &= (voter.ready || !voter.required);
			if (!voter.player && !watched)
				continue;
			players += 1;
			AddSide(sides, watched ? 0 : voter.allyTeam);
			there += (voter.ready || voter.loading);
			if (!voter.ready)
				continue;
			ready += 1;
			AddSide(readySides, watched ? 0 : voter.allyTeam);
			votesStart += (voter.vote == StartVote::Start);
			votesCancel += (voter.vote == StartVote::Cancel);
		}
		needed = there / 2 + 1;
		canStart = required && !readySides.empty() && readySides.size() >= std::min<std::size_t>(sides.size(), 2);
		leftMs = canStart ? limitMs - std::min(waitedMs, limitMs) : NO_LIMIT;

		if (ready > 0 && votesCancel >= needed)
			return StartDecision::Cancel;
		if (required && ready > 0 && ready == players)
			return StartDecision::Start;
		return (canStart && (votesStart >= needed || leftMs == 0)) ? StartDecision::Start : StartDecision::Wait;
	}
private:
	static void AddSide(std::vector<int>& sides, int side)
	{
		if (std::ranges::find(sides, side) == sides.end())
			sides.push_back(side);
	}
};
