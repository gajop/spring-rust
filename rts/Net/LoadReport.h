/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <cstdint>
#include <string>

#include "System/Misc/SpringTime.h"

// Where one client's loading stands, as it tells the server (NETMSG_LOAD_REPORT) and as the server
// tells every client about each player (NETMSG_LOAD_STATUS) until the match starts, and after it
// while one it started without still loads, so that who waits can tell a player still loading from one that is stuck or gone.
struct LoadReport {
	// The step's name on the wire; a longer one is cut.
	static constexpr std::size_t MAX_STEP = 63;

	std::uint8_t phase = 0; // loading::Phase
	// The step's count, of `total`; 0 while its size is not known.
	std::uint32_t done = 0;
	std::uint32_t total = 0;
	std::string step;

	bool operator==(const LoadReport&) const = default;
};

struct PlayerLoadStatus {
	enum Connection : std::uint8_t {
		// has not reached the server yet
		Never = 0,
		Connected = 1,
		// left or timed out
		Lost = 2,
	};

	std::uint8_t connection = Never;
	// How often the player connected: past 1, it came back.
	std::uint8_t connections = 0;
	LoadReport report;
	// Milliseconds since the server heard of the player's loading, since its loading was seen to
	// run, and since what it reports last changed; all since it connected until the first report,
	// which has a step or a count, and 0 when it never did.
	std::uint32_t heardMs = 0;
	std::uint32_t aliveMs = 0;
	std::uint32_t changedMs = 0;
	// StartVote.h
	std::uint8_t vote = 0;

	// Connected, and heard of and seen to load within these times: neither gone nor stuck.
	static constexpr std::uint32_t SILENT_MS = 10'000;
	static constexpr std::uint32_t STUCK_MS = 20'000;
	// at one step for this long is stuck too
	static constexpr std::uint32_t STANDING_MS = 120'000;
	bool Runs() const
	{
		return connection == Connected && heardMs < SILENT_MS && aliveMs < STUCK_MS && changedMs < STANDING_MS;
	}
};

// What the server keeps of one player's reports.
class PlayerLoading {
public:
	void Connected(spring_time now)
	{
		*this = {};
		heard = alive = changed = now;
	}

	// `newBeat` counts the loading's signs of life: the same as before, and nobody has seen it run.
	void Reported(const LoadReport& newReport, std::uint32_t newBeat, spring_time now)
	{
		heard = now;
		if (!reported || beat != newBeat)
			alive = now;
		if (!reported || report != newReport)
			changed = now;
		reported = true;
		beat = newBeat;
		report = newReport;
	}

	// The connection is the caller's to fill in.
	PlayerLoadStatus Status(spring_time now) const
	{
		const auto since = [now](spring_time then) {
			return spring_istime(then) ? static_cast<std::uint32_t>(std::max<std::int64_t>(0, spring_tomsecs(now - then))) : 0u;
		};
		PlayerLoadStatus status;
		status.report = report;
		status.heardMs = since(heard);
		status.aliveMs = since(alive);
		status.changedMs = since(changed);
		return status;
	}
private:
	LoadReport report;
	std::uint32_t beat = 0;
	bool reported = false;
	spring_time heard = spring_notime;
	spring_time alive = spring_notime;
	spring_time changed = spring_notime;
};
