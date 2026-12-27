/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Net/StartVote.h"

#include <catch_amalgamated.hpp>

namespace {
	constexpr std::uint32_t LIMIT = 180'000;

	StartVoter Player(int side, bool ready, StartVote vote = StartVote::None)
	{
		return {.player = true, .ready = ready, .allyTeam = side, .vote = vote};
	}
	StartDecision After(std::uint32_t ms, const std::vector<StartVoter>& voters)
	{
		StartWait wait;
		return wait.Count(voters, ms, LIMIT);
	}
}

TEST_CASE("A match starts at once when everyone has loaded, and waits for who has not")
{
	CHECK(After(0, {Player(0, true), Player(1, true)}) == StartDecision::Start);
	CHECK(After(0, {Player(0, true), Player(1, false)}) == StartDecision::Wait);
	CHECK(After(0, {Player(0, false), Player(1, false)}) == StartDecision::Wait);
}

TEST_CASE("The wait ends by itself when two sides are there")
{
	const std::vector<StartVoter> big = {Player(0, true), Player(0, false), Player(1, true), Player(1, true)};
	CHECK(After(LIMIT - 1, big) == StartDecision::Wait);
	CHECK(After(LIMIT, big) == StartDecision::Start);

	StartWait wait;
	wait.Count(big, 60'000, LIMIT);
	CHECK(wait.leftMs == 120'000);
	CHECK(wait.ready == 3);
	CHECK(wait.needed == 2);
}

TEST_CASE("Nobody starts against an empty side, by time or by vote")
{
	const std::vector<StartVoter> duel = {Player(0, true, StartVote::Start), Player(1, false)};
	CHECK(After(LIMIT * 10, duel) == StartDecision::Wait);
	StartWait wait;
	wait.Count(duel, LIMIT, LIMIT);
	CHECK_FALSE(wait.canStart);
	CHECK(wait.leftMs == StartWait::NO_LIMIT);
	// Players all on one side, against the computer: one of them is enough.
	CHECK(After(0, {Player(0, true, StartVote::Start), Player(0, false)}) == StartDecision::Start);
	// Free for all: two of them are.
	CHECK(After(LIMIT, {Player(0, true), Player(1, true), Player(2, false)}) == StartDecision::Start);
}

TEST_CASE("More than half of those who have loaded decide")
{
	const auto four = [](StartVote a, StartVote b, StartVote c) {
		return std::vector<StartVoter>{Player(0, true, a), Player(0, true, b), Player(1, true, c), Player(1, true), Player(1, false)};
	};
	CHECK(After(0, four(StartVote::Start, StartVote::Start, StartVote::None)) == StartDecision::Wait);
	CHECK(After(0, four(StartVote::Start, StartVote::Start, StartVote::Start)) == StartDecision::Start);
	CHECK(After(0, four(StartVote::Cancel, StartVote::Cancel, StartVote::Start)) == StartDecision::Wait);
	CHECK(After(0, four(StartVote::Cancel, StartVote::Cancel, StartVote::Cancel)) == StartDecision::Cancel);
	// The one who is there in a match of two may call it off.
	CHECK(After(0, {Player(0, true, StartVote::Cancel), Player(1, false)}) == StartDecision::Cancel);
	// Who has not loaded, or left, has no vote.
	CHECK(After(0, {Player(0, true), Player(0, true), Player(1, false, StartVote::Cancel)}) == StartDecision::Wait);
}

TEST_CASE("Those whose loading runs count, so that the first to be ready does not decide for all")
{
	StartVoter loading = Player(1, false);
	loading.loading = true;
	const StartVoter cancel = Player(0, true, StartVote::Cancel);
	const StartVoter start = Player(0, true, StartVote::Start);
	CHECK(After(0, {cancel, loading}) == StartDecision::Wait);
	CHECK(After(0, {cancel, cancel, loading, loading}) == StartDecision::Wait);
	CHECK(After(0, {cancel, cancel, cancel, loading}) == StartDecision::Cancel);
	CHECK(After(0, {start, Player(1, true, StartVote::Start), loading, loading}) == StartDecision::Wait);
	CHECK(After(0, {start, Player(1, true, StartVote::Start), loading, Player(1, false)}) == StartDecision::Start);
	// Its time runs out all the same.
	CHECK(After(LIMIT, {start, Player(1, true), loading, loading}) == StartDecision::Start);
}

TEST_CASE("Watchers hold nothing up, but for the host's own client")
{
	const StartVoter watcher = {.vote = StartVote::Cancel};
	CHECK(After(0, {Player(0, true), Player(1, true), watcher}) == StartDecision::Start);
	// Watchers of a match among computer players are waited for like players are.
	const StartVoter there = {.ready = true};
	CHECK(After(0, {}) == StartDecision::Wait);
	CHECK(After(0, {watcher, watcher}) == StartDecision::Wait);
	CHECK(After(0, {there, watcher}) == StartDecision::Wait);
	CHECK(After(LIMIT, {there, watcher}) == StartDecision::Start);
	CHECK(After(0, {there, there}) == StartDecision::Start);
	const StartVoter host = {.required = true};
	CHECK(After(LIMIT, {Player(0, true), Player(1, true), host}) == StartDecision::Wait);
}
