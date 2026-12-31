/* This file is part of the Recoil engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <string>
#include <vector>

/// What a replay's file says of the match in it, read without starting it.
struct ReplayInfo {
	/// The start script the match was played with.
	std::string startScript;
	/// The engine that recorded it (SpringVersion::GetSync there).
	std::string engineVersion;
	/// The complete checksum of the game archive it was played on, in hex.
	std::string gameChecksum;
	/// When the match was started, seconds since 1970 in UTC.
	std::int64_t startTime = 0;
	/// Seconds of game time; 0 when the recording was cut short.
	std::int32_t gameSeconds = 0;
	/// Whether it has a byte of the match after its set-up.
	bool hasMatch = false;
};

/// Reads only the start of the file at `path` (a place on disk). False for what is no replay in the
/// format this engine writes, or is damaged that far.
bool ReadReplayInfo(const std::string& path, ReplayInfo& info);

/// The alliances that won the match in the replay at `path`: none when it was drawn, left before its
/// end or the recording cut short. They are written after the match, so this unpacks the whole file.
/// False as for ReadReplayInfo, and for a file that ends before them.
bool ReadReplayWinners(const std::string& path, std::vector<int>& allyTeams);
