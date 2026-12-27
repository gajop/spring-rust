/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _GAME_PARTICIPANT_H
#define _GAME_PARTICIPANT_H

#include <memory>

#include "Game/Players/PlayerBase.h"
#include "Game/Players/PlayerStatistics.h"
#include "Net/LoadReport.h"
#include "Net/StartVote.h"
#include "System/Net/LoopbackConnection.h"
#include "System/UnorderedMap.hpp"
#include "System/Misc/SpringTime.h"

namespace netcode
{
	class CConnection;
	class RawPacket;
}

class GameParticipant : public PlayerBase
{
public:
	GameParticipant();
	~GameParticipant();

	void SendData(std::shared_ptr<const netcode::RawPacket> packet);
	void Connected(std::shared_ptr<netcode::CConnection> link, bool local);
	void Kill(const std::string& reason, const bool flush = false);

	void CheckForExpiredConnection();

	GameParticipant& operator=(const PlayerBase& base) { PlayerBase::operator=(base); return *this; };

public:
	int id = -1;
	int lastFrameResponse = 0;

	enum State {
		UNCONNECTED,
		CONNECTED,
		INGAME,
		DISCONNECTING,
		DISCONNECTED
	};
	State myState = UNCONNECTED;

	bool isLocal = false;
	bool isReconn = false;
	bool isMidgameJoin = false;

	PlayerStatistics lastStats;

	spring_time disconnectDelay;

	/// what the player reported of its loading since it connected (NETMSG_LOAD_REPORT)
	PlayerLoading loading;
	std::uint8_t connections = 0;
	/// before the match starts, once loaded (NETMSG_START_VOTE)
	StartVote startVote = StartVote::None;

	/// packets of this connection the server could not take (ClientPacketCheck.h), since `firstBadPacket`
	unsigned badPackets = 0;
	spring_time firstBadPacket;
	/// when the host was last told that it did what it may not (CGameServer::WarnOf)
	spring_time lastWarning;
	/// how often it was removed for them, over all its connections
	unsigned timesRemoved = 0;
	/// the last of its sync checksums passed on to everybody
	int lastSyncEcho = -1;
	bool sentClientData = false;

	PlayerLoadStatus LoadStatus(spring_time now) const;

	struct ClientLinkData {
		ClientLinkData(bool connect = true) {
			if (connect)
				link.reset(new netcode::CLoopbackConnection());
		}

		std::shared_ptr<netcode::CConnection> link;

		int bandwidthUsage = 0;
		int numPacketsSent = 0;
	};

	std::shared_ptr<netcode::CConnection> clientLink;
	spring::unordered_map<uint8_t, ClientLinkData> aiClientLinks;

	#ifdef SYNCCHECK
	spring::unordered_map<int, unsigned int> syncResponse; // syncResponse[frameNum] = checksum
	#endif

private:
	void CloseConnection(bool flush);
};

#endif // _GAME_PARTICIPANT_H
