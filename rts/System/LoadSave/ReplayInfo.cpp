/* This file is part of the Recoil engine (GPL v2 or later), see LICENSE.html */

#include "ReplayInfo.h"

#include <algorithm>
#include <cstring>
#include <exception>
#include <memory>

#include <zlib.h>

#include "demofile.h"
#include "Game/GameData.h"
#include "Net/Protocol/BaseNetProtocol.h"
#include "Sim/Misc/GlobalConstants.h"
#include "System/Net/RawPacket.h"
#include "System/Sync/SHA512.hpp"

/// More than any start script; a damaged size must not ask for all the memory there is.
static constexpr int MAX_SCRIPT_SIZE = 16 << 20;

static bool ReadWhole(gzFile file, void* data, unsigned size)
{
	return gzread(file, data, size) == static_cast<int>(size);
}

using File = std::unique_ptr<gzFile_s, int (*)(gzFile)>;

static File Open(const std::string& path)
{
	return File(gzopen(path.c_str(), "rb"), gzclose);
}

static bool ReadHeader(gzFile file, DemoFileHeader& header)
{
	if (!ReadWhole(file, &header, sizeof(header)))
		return false;
	header.swab();

	if (memcmp(header.magic, DEMOFILE_MAGIC, sizeof(header.magic)) != 0)
		return false;
	if (header.version != DEMOFILE_VERSION || header.headerSize != sizeof(DemoFileHeader))
		return false;
	if (header.scriptSize <= 0 || header.scriptSize > MAX_SCRIPT_SIZE)
		return false;
	// What a playback makes room for, and how far it reads.
	return header.numPlayers >= 0 && header.numPlayers <= MAX_PLAYERS && header.demoStreamSize >= 0;
}

bool ReadReplayInfo(const std::string& path, ReplayInfo& info)
{
	info = {};

	const File file = Open(path);
	DemoFileHeader header;
	if (file == nullptr || !ReadHeader(file.get(), header))
		return false;

	// The playback goes by the script in the game data, below.
	std::string script(header.scriptSize, '\0');
	if (!ReadWhole(file.get(), script.data(), script.size()))
		return false;

	// The stream begins with the game data every player was sent.
	DemoStreamChunkHeader chunk;
	if (!ReadWhole(file.get(), &chunk, sizeof(chunk)))
		return false;
	chunk.swab();
	if (chunk.length == 0 || chunk.length > GameData::MAX_PACKED_SIZE)
		return false;

	const auto packet = std::make_shared<netcode::RawPacket>(chunk.length);
	if (!ReadWhole(file.get(), packet->data, chunk.length) || packet->data[0] != NETMSG_GAMEDATA)
		return false;

	try {
		const GameData data(packet);
		sha512::raw_digest checksum;
		sha512::hex_digest hex;
		std::copy_n(data.GetModChecksum(), checksum.size(), checksum.begin());
		sha512::dump_digest(checksum, hex);
		info.gameChecksum = hex.data();
		info.startScript = data.GetSetupText();
	} catch (const std::exception&) {
		return false;
	}

	info.engineVersion.assign(header.versionString, strnlen(header.versionString, sizeof(header.versionString)));
	info.startTime = static_cast<std::int64_t>(header.unixTime);
	info.gameSeconds = std::max(header.gameTime, 0);
	info.hasMatch = ReadWhole(file.get(), &chunk, sizeof(chunk));
	return true;
}

bool ReadReplayWinners(const std::string& path, std::vector<int>& allyTeams)
{
	allyTeams.clear();

	const File file = Open(path);
	DemoFileHeader header;
	if (file == nullptr || !ReadHeader(file.get(), header))
		return false;
	// One cut short has neither the stream's length nor winners.
	if (header.demoStreamSize == 0 || header.winningAllyTeamsSize == 0)
		return true;
	if (header.winningAllyTeamsSize < 0 || header.winningAllyTeamsSize > MAX_TEAMS)
		return false;

	std::vector<std::uint8_t> passed(1 << 16);
	for (std::int64_t left = std::int64_t{header.scriptSize} + header.demoStreamSize; left > 0; ) {
		const auto size = static_cast<unsigned>(std::min<std::int64_t>(left, passed.size()));
		if (!ReadWhole(file.get(), passed.data(), size))
			return false;
		left -= size;
	}

	std::vector<std::uint8_t> winners(header.winningAllyTeamsSize);
	if (!ReadWhole(file.get(), winners.data(), winners.size()))
		return false;
	allyTeams.assign(winners.begin(), winners.end());
	return true;
}
