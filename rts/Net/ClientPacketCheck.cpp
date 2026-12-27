/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ClientPacketCheck.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "ExternalAI/SkirmishAIData.h"
#include "Game/ChatMessage.h"
#include "Game/LoadingState.h"
#include "Net/LoadReport.h"
#include "Net/Protocol/NetMessageTypes.h"
#include "Sim/Misc/GlobalConstants.h"
#include "System/Net/ProtocolDef.h"
#include "System/Net/RawPacket.h"

namespace {
	// Orders one NETMSG_AICOMMANDS may give, each command to each unit: a few bytes can name
	// many commands without parameters, and every client carries out all of them.
	// More than fit in what CSelectedUnitsHandler::SendCommandsToUnits sends, with a target each.
	constexpr std::uint32_t MAX_ORDERS = 1 << 21;

	struct Reader {
		const std::uint8_t* data;
		std::uint32_t length;

		template<typename T> T At(std::uint32_t pos) const
		{
			T value{};
			if (std::size_t(pos) + sizeof(T) <= length)
				std::memcpy(&value, data + pos, sizeof(T));
			return value;
		}

		bool IsNumber(std::uint32_t pos) const { return std::isfinite(At<float>(pos)); }

		// `count` texts from `pos`, each to its end.
		bool HasTexts(std::uint32_t pos, int count = 1) const
		{
			for (; count > 0; --count) {
				if (pos >= length)
					return false;
				const void* end = std::memchr(data + pos, 0, length - pos);
				if (end == nullptr)
					return false;
				pos = static_cast<const std::uint8_t*>(end) - data + 1;
			}
			return true;
		}
	};

	const char* CheckAICommands(const Reader& in)
	{
		if (in.length < 17)
			return "is too short";

		const auto pairwise = in.At<std::uint8_t>(5);
		const auto sameID = in.At<std::uint32_t>(6);
		const auto sameOptions = in.At<std::uint8_t>(10);
		const auto sameParams = in.At<std::uint16_t>(11);
		const auto numUnits = in.At<std::int16_t>(13);

		if (numUnits < 0)
			return "has a negative number of units";

		std::uint32_t pos = 15 + numUnits * sizeof(std::int16_t);

		if (pos + sizeof(std::int16_t) > in.length)
			return "has fewer units than it says";

		const auto numCommands = in.At<std::int16_t>(pos);
		pos += sizeof(std::int16_t);

		if (numCommands < 0)
			return "has a negative number of commands";
		if (pairwise == 0 && std::uint32_t(numUnits) * std::uint32_t(numCommands) > MAX_ORDERS)
			return "gives too many orders";

		for (std::int16_t i = 0; i < numCommands; ++i) {
			std::uint32_t numParams = sameParams;

			pos += sizeof(std::uint32_t) * (sameID == 0);
			pos += sizeof(std::uint8_t) * (sameOptions == 0xFF);

			if (sameParams == 0xFFFF) {
				if (pos + sizeof(std::uint16_t) > in.length)
					return "has fewer commands than it says";
				numParams = in.At<std::uint16_t>(pos);
				pos += sizeof(std::uint16_t);
			}

			pos += numParams * sizeof(float);

			if (pos > in.length)
				return "has fewer commands than it says";
		}

		return nullptr;
	}

	// `head` bytes, the last four of them the number of parameters (before `tail` more), then those.
	const char* CheckParams(const Reader& in, std::uint32_t head, std::uint32_t tail = 0)
	{
		if (in.length < head + tail)
			return "is too short";
		if (std::uint64_t(in.At<std::uint32_t>(head - 4)) * sizeof(float) != in.length - head - tail)
			return "has not as many parameters as it says";
		return nullptr;
	}

	// The byte that names the sender; 0 for a kind of message without.
	std::uint32_t SenderPos(std::uint8_t id)
	{
		switch (id) {
			case NETMSG_PING:
			case NETMSG_PAUSE:
			case NETMSG_USER_SPEED:
			case NETMSG_START_VOTE:
			case NETMSG_PATH_CHECKSUM:
			case NETMSG_STARTPOS:
			case NETMSG_SYNCRESPONSE:
			case NETMSG_SHARE:
			case NETMSG_SETSHARE:
			case NETMSG_PLAYERSTAT:
			case NETMSG_DIRECT_CONTROL:
			case NETMSG_DC_UPDATE:
			case NETMSG_TEAM:
			case NETMSG_AI_STATE_CHANGED:
			case NETMSG_ALLIANCE:
				return 1;
			case NETMSG_PLAYERNAME:
			case NETMSG_LOAD_REPORT:
			case NETMSG_CHAT:
			case NETMSG_MAPDRAW:
			case NETMSG_AI_CREATED:
			case NETMSG_GAMEOVER:
				return 2;
			case NETMSG_SYSTEMMSG:
			case NETMSG_COMMAND:
			case NETMSG_SELECT:
			case NETMSG_AICOMMAND:
			case NETMSG_AICOMMAND_TRACKED:
			case NETMSG_AICOMMANDS:
			case NETMSG_AISHARE:
			case NETMSG_LOGMSG:
			case NETMSG_LUAMSG:
			case NETMSG_CLIENTDATA:
				return 3;
			default:
				return 0;
		}
	}

	const char* CheckContent(const Reader& in, const ClientPacketLimits& limits)
	{
		constexpr const char* TOO_SHORT = "is too short";
		constexpr const char* NO_TEXT_END = "has a text without an end";
		constexpr const char* NO_NUMBER = "has a value that is no number";
		constexpr const char* NO_TEAM = "names a team that does not exist";

		// one more than the players' teams: the game's own (gaia), which clients may lack
		const auto isTeam = [&](std::uint32_t pos) { return in.At<std::uint8_t>(pos) <= limits.numTeams; };

		switch (in.data[0]) {
			// their length is all there is to check
			case NETMSG_KEYFRAME:
			case NETMSG_PING:
			case NETMSG_PAUSE:
			case NETMSG_QUIT:
			case NETMSG_PATH_CHECKSUM:
			case NETMSG_PLAYERSTAT:
			case NETMSG_DIRECT_CONTROL:
			case NETMSG_DC_UPDATE:
			case NETMSG_STARTPLAYING:
			case NETMSG_START_VOTE:
			case NETMSG_SYNCRESPONSE:
			case NETMSG_TEAMSTAT:
			case NETMSG_GAMESTATE_DUMP:
			// their teams mean different things to each action, whose handler knows
			case NETMSG_TEAM:
			// the count of blocks on a path while the client loads, a share of a second after
			case NETMSG_CPU_USAGE:
		#ifdef SYNCDEBUG
			case NETMSG_SD_CHKRESPONSE:
			case NETMSG_SD_BLKRESPONSE:
			case NETMSG_SD_CHKREQUEST:
			case NETMSG_SD_BLKREQUEST:
			case NETMSG_SD_RESET:
		#endif
				return nullptr;

			case NETMSG_USER_SPEED:
				return in.IsNumber(2) ? nullptr : NO_NUMBER;

			case NETMSG_PLAYERNAME:
				return in.HasTexts(3) ? nullptr : NO_TEXT_END;

			case NETMSG_LOAD_REPORT:
				if (in.length < 17)
					return TOO_SHORT;
				if (in.At<std::uint8_t>(3) > static_cast<std::uint8_t>(loading::Phase::Started))
					return "names a phase that does not exist";
				if (!in.HasTexts(16))
					return NO_TEXT_END;
				if (std::strlen(reinterpret_cast<const char*>(in.data + 16)) > LoadReport::MAX_STEP)
					return "has too long a text";
				return nullptr;

			case NETMSG_CHAT:
				if (!in.HasTexts(4))
					return NO_TEXT_END;
				if (std::strlen(reinterpret_cast<const char*>(in.data + 4)) > ChatMessage::MAX_MSG_SIZE)
					return "has too long a text";
				return nullptr;

			case NETMSG_SYSTEMMSG:
				return in.HasTexts(4) ? nullptr : NO_TEXT_END;

			case NETMSG_LOGMSG:
				return in.HasTexts(5) ? nullptr : NO_TEXT_END;

			case NETMSG_LUAMSG:
				return (in.length >= 7) ? nullptr : TOO_SHORT;

			case NETMSG_CLIENTDATA:
				return (in.length >= 5) ? nullptr : TOO_SHORT;

			case NETMSG_AI_CREATED:
				return in.HasTexts(5) ? nullptr : NO_TEXT_END;

			case NETMSG_AI_STATE_CHANGED:
				if (in.At<std::uint8_t>(2) >= MAX_AIS)
					return "names an AI that does not exist";
				if (in.At<std::uint8_t>(3) > SKIRMAISTATE_DEAD)
					return "names a state that does not exist";
				return nullptr;

			case NETMSG_CCOMMAND:
				if (in.length < 9)
					return TOO_SHORT;
				if (in.At<std::int32_t>(3) != static_cast<std::int32_t>(limits.player))
					return "speaks for another player";
				return in.HasTexts(7, 2) ? nullptr : NO_TEXT_END;

			case NETMSG_COMMAND:
				return CheckParams(in, 17);
			case NETMSG_AICOMMAND:
				return CheckParams(in, 21);
			case NETMSG_AICOMMAND_TRACKED:
				return CheckParams(in, 21, 4);
			case NETMSG_AICOMMANDS:
				return CheckAICommands(in);

			case NETMSG_SELECT:
				return ((in.length % 2) == 0) ? nullptr : "has half a unit";

			case NETMSG_AISHARE:
				if (in.length < 15)
					return TOO_SHORT;
				if (((in.length - 15) % 2) != 0)
					return "has half a unit";
				if (!isTeam(5) || !isTeam(6))
					return NO_TEAM;
				return (in.IsNumber(7) && in.IsNumber(11)) ? nullptr : NO_NUMBER;

			case NETMSG_SHARE:
				if (!isTeam(2))
					return NO_TEAM;
				return (in.IsNumber(4) && in.IsNumber(8)) ? nullptr : NO_NUMBER;

			case NETMSG_SETSHARE:
				if (!isTeam(2))
					return NO_TEAM;
				return (in.IsNumber(3) && in.IsNumber(7)) ? nullptr : NO_NUMBER;

			case NETMSG_STARTPOS:
				return (in.IsNumber(4) && in.IsNumber(8) && in.IsNumber(12)) ? nullptr : NO_NUMBER;

			case NETMSG_ALLIANCE:
				return (in.At<std::uint8_t>(2) < limits.numAllyTeams) ? nullptr : "names an alliance that does not exist";

			case NETMSG_GAMEOVER:
				for (std::uint32_t pos = 3; pos < in.length; ++pos) {
					// the game's own (gaia) can win too
					if (in.At<std::uint8_t>(pos) > limits.numAllyTeams)
						return "names an alliance that does not exist";
				}
				return nullptr;

			case NETMSG_MAPDRAW:
				switch (in.At<std::uint8_t>(3)) {
					case MAPDRAW_ERASE: return (in.length == 12) ? nullptr : "has the wrong length";
					case MAPDRAW_LINE: return (in.length == 21) ? nullptr : "has the wrong length";
					case MAPDRAW_POINT: return in.HasTexts(13) ? nullptr : NO_TEXT_END;
					default: return "draws what does not exist";
				}

			default:
				return "is not one a client sends";
		}
	}

	bool IsControl(char c)
	{
		const auto u = static_cast<unsigned char>(c);
		return u < 0x20 || u == 0x7F;
	}
}

std::string CheckClientPacket(const netcode::RawPacket& packet, const ClientPacketLimits& limits)
{
	if (packet.data == nullptr || packet.length == 0)
		return "empty message";

	const Reader in{packet.data, packet.length};
	const std::string name = "message " + std::to_string(packet.data[0]) + " (" + std::to_string(packet.length) + " bytes) ";

	// not longer either: the rest would go unread, but not unsent, to everybody
	if (netcode::ProtocolDef::GetInstance()->PacketLength(packet.data, packet.length) != static_cast<int>(packet.length))
		return name + "has not the length of its kind";

	if (const std::uint32_t pos = SenderPos(packet.data[0]); pos != 0) {
		if (pos >= packet.length)
			return name + "is too short";
		if (packet.data[pos] != limits.player)
			return name + "speaks for player " + std::to_string(packet.data[pos]);
	}

	if (const char* wrong = CheckContent(in, limits); wrong != nullptr)
		return name + wrong;

	return {};
}

std::string PrintableText(const std::string& text, size_t maxLength)
{
	std::string line = text.substr(0, maxLength);
	std::replace_if(line.begin(), line.end(), IsControl, '?');
	return line;
}

bool IsPrintableText(const std::string& text, size_t maxLength)
{
	return !text.empty() && text.size() <= maxLength && std::none_of(text.begin(), text.end(), IsControl);
}
