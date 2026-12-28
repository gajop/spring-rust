/* This file is part of the Recoil engine (GPL v2 or later), see LICENSE.html */

#include <cstdint>
#include <cstring>
#include <memory>
#include <string>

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

static bool Read(const std::string& bytes, ReplayInfo& info)
{
	const spring::test::TempDirectory directory{"recoil-replay-"};
	const std::string path = (directory.Path() / "replay.sdfz").string();
	gzFile file = gzopen(path.c_str(), "wb");
	REQUIRE(file != nullptr);
	if (!bytes.empty())
		gzwrite(file, bytes.data(), bytes.size());
	gzclose(file);
	return ReadReplayInfo(path, info);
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
