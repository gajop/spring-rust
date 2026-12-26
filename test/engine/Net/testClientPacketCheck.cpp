/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Net/ClientPacketCheck.h"
#include "Net/Protocol/BaseNetProtocol.h"
#include "Game/Players/PlayerStatistics.h"
#include "Sim/Misc/TeamStatistics.h"
#include "System/Net/PackPacket.h"
#include "System/Net/ProtocolDef.h"

#include <cmath>
#include <limits>

#include <catch_amalgamated.hpp>

using netcode::PackPacket;
using netcode::RawPacket;

namespace {
	constexpr uint8_t ME = 3;
	constexpr ClientPacketLimits LIMITS = {ME, 4, 2};

	std::string Check(const RawPacket& packet) { return CheckClientPacket(packet, LIMITS); }
	std::string Check(const std::shared_ptr<const RawPacket>& packet) { return Check(*packet); }
	std::string Check(const std::vector<uint8_t>& bytes) { return Check(RawPacket(bytes.data(), bytes.size())); }

	std::vector<uint8_t> Bytes(const std::shared_ptr<const RawPacket>& packet) { return {packet->data, packet->data + packet->length}; }

	// Every message an honest client sends.
	std::vector<std::shared_ptr<const RawPacket>> Honest()
	{
		CBaseNetProtocol& p = CBaseNetProtocol::Get();
		const float params[3] = {1.0f, 2.0f, 3.0f};
		return {
			p.SendKeyFrame(100),
			p.SendQuit("bye"),
			p.SendQuit(""),
			p.SendStartPlaying(0),
			p.SendPlayerName(ME, "Ann"),
			p.SendPathCheckSum(ME, 1234),
			p.SendSelect(ME, {}),
			p.SendSelect(ME, {1, 2, 3}),
			p.SendPause(ME, 1),
			p.SendCommand(ME, 10, 0, 0, 3, params),
			p.SendCommand(ME, 10, 0, 0, 0, nullptr),
			p.SendAICommand(ME, 0, 1, 5, 10, -1, 0, 0, 3, params),
			p.SendAICommand(ME, 0, 1, 5, 10, 7, 0, 0, 3, params),
			p.SendAIShare(ME, 0, 0, 1, 10.0f, 5.0f, {4, 5}),
			p.SendAIShare(ME, 0, 0, 4, 10.0f, 5.0f, {}),
			p.SendUserSpeed(ME, 2.0f),
			p.SendCPUUsage(0.5f),
			p.SendDirectControl(ME),
			p.SendDirectControlUpdate(ME, 1, 2, 3),
			p.SendShare(ME, 1, 0, 10.0f, 5.0f),
			p.SendSetShare(ME, 1, 0.5f, 0.9f),
			p.SendGameOver(ME, {}),
			p.SendGameOver(ME, {0, 1}),
			p.SendGameOver(ME, {2}), // the game's own team
			p.SendMapErase(ME, 10, 20),
			p.SendMapDrawLine(ME, 10, 20, 30, 40, true),
			p.SendMapDrawPoint(ME, 10, 20, "here", false),
			p.SendMapDrawPoint(ME, 10, 20, "", false),
			p.SendMapDrawPoint(ME, 10, 20, std::string(241, 'x'), true),
			p.SendMapDrawPoint(ME, 10, 20, std::string(5000, 'x'), true),
			p.SendSyncResponse(ME, 100, 0xDEADBEEF),
			p.SendSystemMessage(ME, "hello"),
			p.SendStartPos(ME, 0, 1, 100.0f, 0.0f, 100.0f),
			p.SendLogMsg(ME, 30, "text"),
			p.SendLuaMsg(ME, 100, 0, {}),
			p.SendLuaMsg(ME, 100, 0, {1, 2, 3}),
			p.SendPing(ME, 1, 0.5f),
			p.SendLoadReport(ME, LoadReport{}, 5),
			p.SendStartVote(ME, StartVote{}),
			p.SendPlayerStat(ME, PlayerStatistics{}),
			p.SendTeamStat(0, TeamStatistics{}),
			p.SendGiveAwayEverything(ME, 1, 0),
			p.SendResign(ME),
			p.SendJoinTeam(ME, 1),
			p.SendTeamDied(ME, 1),
			p.SendAICreated(ME, 255, 0, "AI"),
			p.SendAIStateChanged(ME, 0, 3),
			p.SendSetAllied(ME, 1, 1),
			p.SendClientData(ME, {1, 2, 3}),
			p.SendGameStateDump(100),
		};
	}

	std::shared_ptr<RawPacket> AICommands(int16_t numUnits, int16_t numCommands, uint16_t sameParams, unsigned units, unsigned commands, unsigned params, bool pairwise = false)
	{
		const uint16_t size = 1 + 2 + 1 + 1 + 1 + 4 + 1 + 2 + 2 + units * 2 + 2 + commands * (4 + 1 + 2 * (sameParams == 0xFFFF) + params * 4);
		PackPacket* packet = new PackPacket(size, NETMSG_AICOMMANDS);
		*packet << size << ME << uint8_t(0) << uint8_t(pairwise) << uint32_t(0) << uint8_t(0xFF) << sameParams << numUnits;
		for (unsigned i = 0; i < units; ++i)
			*packet << int16_t(i);
		*packet << numCommands;
		for (unsigned i = 0; i < commands; ++i) {
			*packet << uint32_t(10) << uint8_t(0);
			if (sameParams == 0xFFFF)
				*packet << uint16_t(params);
			for (unsigned j = 0; j < params; ++j)
				*packet << 1.0f;
		}
		return std::shared_ptr<RawPacket>(packet);
	}
}

TEST_CASE("Everything an honest client sends passes")
{
	for (const auto& packet: Honest()) {
		INFO(int(packet->data[0]));
		CHECK(Check(packet) == "");
	}

	CHECK(Check(AICommands(2, 3, 0xFFFF, 2, 3, 4)) == "");
	CHECK(Check(AICommands(2, 3, 4, 2, 3, 4)) == "");
	CHECK(Check(AICommands(0, 0, 0xFFFF, 0, 0, 0)) == "");
	// the most a client sends at once: a place in a formation each, or many targets for many
	CHECK(Check(AICommands(583, 583, 3, 583, 583, 3, true)) == "");
	CHECK(Check(AICommands(1500, 175, 3, 1500, 175, 3)) == "");
	CHECK(Check(AICommands(1100, 1000, 1, 1100, 1000, 1)) == "");
}

TEST_CASE("A message cut short or with bytes too many is refused")
{
	for (const auto& packet: Honest()) {
		const std::vector<uint8_t> whole = Bytes(packet);
		INFO(int(whole[0]));

		for (size_t length = 0; length < whole.size(); ++length)
			CHECK(Check(std::vector<uint8_t>(whole.begin(), whole.begin() + length)) != "");

		std::vector<uint8_t> longer = whole;
		longer.push_back(0);
		CHECK(Check(longer) != "");
	}
}

TEST_CASE("A cut message that says so itself does not read past its end")
{
	// its length field agrees with what is there, its content does not
	for (const auto& packet: Honest()) {
		const std::vector<uint8_t> whole = Bytes(packet);
		const int kind = netcode::ProtocolDef::GetInstance()->PacketLength(whole.data(), 1);

		if (kind != 0)
			continue; // of fixed length

		for (size_t length = 1; length < whole.size(); ++length) {
			std::vector<uint8_t> cut(whole.begin(), whole.begin() + length);
			// one of the two is right, the other wrong; neither may crash (run with ASAN to see more)
			if (length >= 2) {
				cut[1] = length;
				Check(cut);
			}
			if (length >= 3) {
				cut[2] = 0;
				Check(cut);
			}
		}
	}

	CBaseNetProtocol& p = CBaseNetProtocol::Get();

	std::vector<uint8_t> command = Bytes(p.SendCommand(ME, 10, 0, 0, 0, nullptr));
	command[13] = 200; // parameters
	CHECK(Check(command) != "");

	std::vector<uint8_t> chat = Bytes(p.SendSystemMessage(ME, "hello"));
	chat.back() = 'x';
	CHECK(Check(chat) != "");
}

TEST_CASE("Any bytes at all are survived")
{
	uint32_t state = 12345;
	const auto next = [&]() { return (state = state * 1664525 + 1013904223) >> 16; };

	for (int i = 0; i < 300000; ++i) {
		std::vector<uint8_t> bytes(1 + next() % 40);
		for (uint8_t& b: bytes)
			b = (next() % 3 == 0) ? ME : next();
		// so that most get past the first check
		if (bytes.size() >= 3 && next() % 4 != 0) {
			const int length = netcode::ProtocolDef::GetInstance()->PacketLength(bytes.data(), 1);
			if (length == 0) {
				bytes[1] = bytes.size();
				bytes[2] = (next() % 2) ? 0 : ME;
			} else if (length > 0) {
				bytes.resize(length);
			}
		}
		Check(bytes);
	}
	SUCCEED();
}

TEST_CASE("Nobody speaks for another player")
{
	CBaseNetProtocol& p = CBaseNetProtocol::Get();
	CHECK(Check(p.SendPause(ME + 1, 1)) != "");
	CHECK(Check(p.SendPause(255, 1)) != "");
	CHECK(Check(p.SendPlayerName(200, "Ann")) != "");
	CHECK(Check(p.SendSyncResponse(200, 1, 1)) != "");
	CHECK(Check(p.SendLuaMsg(200, 0, 0, {})) != "");
}

TEST_CASE("What only a server sends is refused")
{
	CBaseNetProtocol& p = CBaseNetProtocol::Get();
	CHECK(Check(p.SendNewFrame()) != "");
	CHECK(Check(p.SendSetPlayerNum(ME)) != "");
	CHECK(Check(p.SendRandSeed(1)) != "");
	CHECK(Check(p.SendAttemptConnect("Ann", "", "1", "Linux", "", 0)) != "");
	CHECK(Check(p.SendPlayerLeft(ME, 0)) != "");
	CHECK(Check(p.SendCreateNewPlayer(ME, true, 0, "Ann")) != "");
	CHECK(Check(std::vector<uint8_t>{0}) != "");
	CHECK(Check(std::vector<uint8_t>{255, 3, 0}) != "");
}

TEST_CASE("Teams exist and numbers are numbers")
{
	CBaseNetProtocol& p = CBaseNetProtocol::Get();
	constexpr float NaN = std::numeric_limits<float>::quiet_NaN();
	constexpr float INF = std::numeric_limits<float>::infinity();

	CHECK(Check(p.SendShare(ME, 200, 0, 1.0f, 1.0f)) != "");
	CHECK(Check(p.SendShare(ME, 1, 0, NaN, 1.0f)) != "");
	CHECK(Check(p.SendShare(ME, 1, 0, 1.0f, INF)) != "");
	CHECK(Check(p.SendSetShare(ME, 200, 0.5f, 0.5f)) != "");
	CHECK(Check(p.SendSetShare(ME, 1, NaN, 0.5f)) != "");
	CHECK(Check(p.SendAIShare(ME, 0, 200, 1, 1.0f, 1.0f, {})) != "");
	CHECK(Check(p.SendAIShare(ME, 0, 0, 200, 1.0f, 1.0f, {})) != "");
	CHECK(Check(p.SendAIShare(ME, 0, 0, 1, NaN, 1.0f, {})) != "");
	CHECK(Check(p.SendStartPos(ME, 0, 1, NaN, 0.0f, 0.0f)) != "");
	CHECK(Check(p.SendUserSpeed(ME, NaN)) != "");
	CHECK(Check(p.SendSetAllied(ME, 2, 1)) != "");
	CHECK(Check(p.SendGameOver(ME, {0, 3})) != "");
	CHECK(Check(p.SendAIStateChanged(ME, 0, 200)) != "");
	CHECK(Check(p.SendAIStateChanged(ME, 255, 0)) != "");
}

TEST_CASE("Orders to many units hold what they claim")
{
	CHECK(Check(AICommands(-1, 0, 0xFFFF, 0, 0, 0)) != "");
	CHECK(Check(AICommands(0, -1, 0xFFFF, 0, 0, 0)) != "");
	CHECK(Check(AICommands(32767, 0, 0xFFFF, 2, 0, 0)) != "");
	CHECK(Check(AICommands(2, 32767, 0xFFFF, 2, 3, 4)) != "");
	CHECK(Check(AICommands(2, 3, 60000, 2, 3, 4)) != "");

	// many units, each told many times, in one small message
	CHECK(Check(AICommands(8000, 9000, 0, 8000, 9000, 0)) != "");
}

TEST_CASE("Text from a stranger is shown as one line")
{
	CHECK(PrintableText("Ann", 10) == "Ann");
	CHECK(PrintableText("a\nb\x1b[0m\x7f", 100) == "a?b?[0m?");
	CHECK(PrintableText(std::string(1000, 'x'), 10).size() == 10);
	CHECK(IsPrintableText("Änn", 10));
	CHECK_FALSE(IsPrintableText("", 10));
	CHECK_FALSE(IsPrintableText("a\nb", 10));
	CHECK_FALSE(IsPrintableText(std::string(11, 'x'), 10));
}

TEST_CASE("Every message of the server is as long as it says")
{
	// UDPConnection sends no other
	CBaseNetProtocol& p = CBaseNetProtocol::Get();
	const uint8_t gameID[16] = {};
	const std::vector<std::shared_ptr<const RawPacket>> packets = {
		p.SendNewFrame(), p.SendKeyFrame(1), p.SendQuit("bye"), p.SendStartPlaying(3), p.SendSetPlayerNum(1), p.SendRandSeed(1), p.SendGameID(gameID),
		p.SendInternalSpeed(1.0f), p.SendUserSpeed(ME, 1.0f), p.SendRejectConnect("no"), p.SendAttemptConnect("Ann", "", "1", "Linux", "a=b\n", 0), p.SendPlayerInfo(1, 0.5f, 10),
		p.SendPlayerLeft(1, 0), p.SendCurrentFrameProgress(1), p.SendLoadStatus(1, PlayerLoadStatus{}), p.SendStartWait(StartWait{}), p.SendTeamStat(1, TeamStatistics{}),
		p.SendCreateNewPlayer(1, true, 0, "Ann"), p.SendGameStateDump(1),
	};

	for (const auto& packet: packets) {
		INFO(int(packet->data[0]));
		CHECK(netcode::ProtocolDef::GetInstance()->PacketLength(packet->data, packet->length) == int(packet->length));
	}
}
