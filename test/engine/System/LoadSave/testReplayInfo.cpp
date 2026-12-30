/* This file is part of the Recoil engine (GPL v2 or later), see LICENSE.html */

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include <zlib.h>

#include <catch_amalgamated.hpp>

#include "Game/GameData.h"
#include "System/LoadSave/ReplayInfo.h"
#include "System/LoadSave/demofile.h"
#include "System/Net/RawPacket.h"
#include "../TempDirectory.h"

static const std::string SCRIPT = "[GAME]\n{\n  GameType=Some Game 1;\n  MapName=some_map;\n}\n";

struct Replay {
	DemoFileHeader header = {};
	std::string script = SCRIPT;
	std::string stream;

	Replay()
	{
		strcpy(header.magic, DEMOFILE_MAGIC);
		strcpy(header.versionString, "2026.12.01 somewhere");
		header.version = DEMOFILE_VERSION;
		header.headerSize = sizeof(DemoFileHeader);
		header.unixTime = 1798000000;
		header.gameTime = 754;
		header.scriptSize = script.size();

		GameData data(SCRIPT);
		uint8_t checksum[64];
		for (int i = 0; i < 64; ++i)
			checksum[i] = i;
		data.SetModChecksum(checksum);
		const std::unique_ptr<const netcode::RawPacket> packet(data.Pack());
		Append(packet->data, packet->length);
	}

	void Append(const void* data, uint32_t size)
	{
		DemoStreamChunkHeader chunk = {0.0f, size};
		stream.append(reinterpret_cast<const char*>(&chunk), sizeof(chunk));
		stream.append(static_cast<const char*>(data), size);
	}

	std::string Bytes() const
	{
		return std::string(reinterpret_cast<const char*>(&header), sizeof(header)) + script + stream;
	}
};

template<typename F>
static bool Write(const std::string& bytes, F read)
{
	const spring::test::TempDirectory directory{"recoil-replay-"};
	const std::string path = (directory.Path() / "replay.sdfz").string();
	gzFile file = gzopen(path.c_str(), "wb");
	REQUIRE(file != nullptr);
	if (!bytes.empty())
		gzwrite(file, bytes.data(), bytes.size());
	gzclose(file);
	return read(path);
}

static bool Read(const std::string& bytes, ReplayInfo& info)
{
	return Write(bytes, [&](const std::string& path) { return ReadReplayInfo(path, info); });
}

TEST_CASE("ReplayInfo: a replay's match")
{
	Replay replay;
	ReplayInfo info;
	REQUIRE(Read(replay.Bytes(), info));
	CHECK(info.startScript == SCRIPT);
	CHECK(info.engineVersion == "2026.12.01 somewhere");
	CHECK(info.gameChecksum.size() == 128);
	CHECK(info.gameChecksum.starts_with("00010203"));
	CHECK(info.startTime == 1798000000);
	CHECK(info.gameSeconds == 754);
	CHECK_FALSE(info.hasMatch);

	const uint8_t frame = 1;
	replay.Append(&frame, 1);
	REQUIRE(Read(replay.Bytes(), info));
	CHECK(info.hasMatch);
}

TEST_CASE("ReplayInfo: cut off anywhere, it is refused and never read past its end")
{
	const std::string whole = Replay().Bytes();
	ReplayInfo info;
	for (size_t size = 0; size < whole.size(); ++size)
		REQUIRE_FALSE(Read(whole.substr(0, size), info));
	CHECK(Read(whole, info));
	CHECK_FALSE(ReadReplayInfo("/nowhere/at/all.sdfz", info));
}

TEST_CASE("ReplayInfo: sizes and formats that cannot be")
{
	ReplayInfo info;
	const auto refused = [&](auto change) {
		Replay replay;
		change(replay);
		return !Read(replay.Bytes(), info);
	};
	CHECK(refused([](Replay& r) { r.header.magic[0] = 'S'; }));
	CHECK(refused([](Replay& r) { r.header.version += 1; }));
	CHECK(refused([](Replay& r) { r.header.headerSize += 4; }));
	CHECK(refused([](Replay& r) { r.header.scriptSize = -1; }));
	CHECK(refused([](Replay& r) { r.header.scriptSize = 0x7fffffff; }));
	CHECK(refused([](Replay& r) { r.header.numPlayers = -1; }));
	CHECK(refused([](Replay& r) { r.header.numPlayers = 0x7fffffff; }));
	CHECK(refused([](Replay& r) { r.header.demoStreamSize = -1; }));
	CHECK(refused([](Replay& r) { memset(r.stream.data() + 4, 0xff, 4); }));
	CHECK(refused([](Replay& r) { memset(r.stream.data() + 4, 0, 4); }));
	CHECK(refused([](Replay& r) { r.stream[8] = 0; }));
	// the packed script's bytes
	CHECK(refused([](Replay& r) { memset(r.stream.data() + 14, 0x55, 20); }));

	// the script is the one the playback goes by, whatever the header's copy says
	Replay other;
	other.script[1] = 'X';
	REQUIRE(Read(other.Bytes(), info));
	CHECK(info.startScript == SCRIPT);

	// a version string with no end stays inside its field
	Replay replay;
	memset(replay.header.versionString, 'x', sizeof(replay.header.versionString));
	REQUIRE(Read(replay.Bytes(), info));
	CHECK(info.engineVersion.size() == sizeof(replay.header.versionString));
	replay.header.gameTime = -5;
	REQUIRE(Read(replay.Bytes(), info));
	CHECK(info.gameSeconds == 0);
}

TEST_CASE("ReplayInfo: who won stands after the match")
{
	std::vector<int> winners = {9};
	const auto read = [&](const std::string& bytes) {
		return Write(bytes, [&](const std::string& path) { return ReadReplayWinners(path, winners); });
	};
	Replay replay;
	const std::string match(200000, 'x');
	replay.Append(match.data(), match.size());

	// cut short: no length of the stream, no winners
	REQUIRE(read(replay.Bytes()));
	CHECK(winners.empty());

	replay.header.demoStreamSize = replay.stream.size();
	REQUIRE(read(replay.Bytes()));
	CHECK(winners.empty());

	replay.header.winningAllyTeamsSize = 2;
	const std::string whole = replay.Bytes() + std::string("\x01\x03", 2) + "statistics";
	REQUIRE(read(whole));
	CHECK(winners == std::vector<int>{1, 3});

	CHECK_FALSE(read(replay.Bytes() + "\x01"));
	CHECK(winners.empty());
	replay.header.winningAllyTeamsSize = -1;
	CHECK_FALSE(read(replay.Bytes()));
	replay.header.winningAllyTeamsSize = 0x7fffffff;
	CHECK_FALSE(read(replay.Bytes()));
	CHECK_FALSE(ReadReplayWinners("/nowhere/at/all.sdfz", winners));
}
