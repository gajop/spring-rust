/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _GAME_SERVER_H
#define _GAME_SERVER_H

// #include <asio/ip/udp.hpp>

#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <array>
#include <deque>
#include <map>
#include <set>
#include <vector>

#include "StartVote.h"
#include "Game/GameData.h"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/TeamBase.h"
#include "System/float3.h"
#include "System/GlobalRNG.h"
#include "System/Misc/SpringTime.h"
#include "System/Threading/SpringThreading.h"

/**
 * "player" number for GameServer-generated messages
 */
#define SERVER_PLAYER 255

namespace netcode
{
	class RawPacket;
	class CConnection;
	class UDPListener;
}
class CDemoReader;
class Action;
class CDemoRecorder;
class AutohostInterface;
class ClientSetup;
class CGameSetup;
class ChatMessage;
class GameParticipant;
class GameSkirmishAI;

class GameTeam : public TeamBase
{
public:
	GameTeam() : active(false) {}
	GameTeam& operator=(const TeamBase& base) { TeamBase::operator=(base); return *this; }

	void SetActive(bool b) { active = b; }
	bool IsActive() const { return active; }

private:
	bool active;
};

/**
 * @brief Server class for game handling
 * This class represents a gameserver. It is responsible for receiving,
 * checking and forwarding gamedata to the clients. It keeps track of the sync,
 * cpu and other stats and informs all clients about events.
 */
class CGameServer
{
	friend class CCregLoadSaveHandler; // For initializing server state after load
public:
	CGameServer(
		const std::shared_ptr<const ClientSetup> newClientSetup,
		const std::shared_ptr<const    GameData> newGameData,
		const std::shared_ptr<const  CGameSetup> newGameSetup
	);

	CGameServer(const CGameServer&) = delete; // no-copy
	~CGameServer();

	static void Reload(const std::shared_ptr<const CGameSetup> newGameSetup);

	void AddLocalClient(const std::string& myName, const std::string& myVersion, const std::string& myPlatform, const std::string& mySyncSettings);
	void AddAutohostInterface(const std::string& autohostIP, const int autohostPort);

	void Initialize();
	/**
	 * @brief Set frame after loading
	 * WARNING! No checks are done, so be careful
	 */
	void PostLoad(int serverFrameNum);
	void AdvanceVideoFrame(int renderedFrame);

	void CreateNewFrame(bool fromServerThread, bool fixedFrameTime);

	void SetGamePausable(const bool arg);
	void SetReloading(const bool arg) { reloadingServer = arg; }

	bool PreSimFrame() const { return (serverFrameNum == -1); }
	bool HasStarted() const { return gameHasStarted; }
	bool HasGameID() const { return generatedGameID; }
	bool HasLocalClient() const { return (localClientNumber != -1u); }
	/// Is the server still running?
	bool HasFinished() const;

	void UpdateSpeedControl(int speedCtrl);
	void AddPauseAtFrame(const std::string& arg);
	static std::string SpeedControlToString(int speedCtrl);

	static bool IsServerCommand(const std::string& cmd) {
		const auto pred = [](const std::string& a, const std::string& b) { return (a < b); };
		const auto iter = std::lower_bound(commandBlacklist.begin(), commandBlacklist.end(), cmd, pred);
		return (iter != commandBlacklist.end() && *iter == cmd);
	}

	std::string GetPlayerNames(const std::vector<int>& indices) const;

	const std::shared_ptr<const ClientSetup> GetClientSetup() const { return myClientSetup; }
	const std::shared_ptr<const    GameData> GetGameData() const { return myGameData; }
	const std::shared_ptr<const  CGameSetup> GetGameSetup() const { return myGameSetup; }

	const std::unique_ptr<CDemoReader>& GetDemoReader() const { return demoReader; }
	// The replay's file name and length in game seconds, while the server plays one. Its thread
	// drops the reader at the replay's end: other threads read them here, under its lock.
	std::optional<std::string> GetDemoName() const;
	std::optional<int> GetDemoGameTime() const;
	const std::unique_ptr<CDemoRecorder>& GetDemoRecorder() const { return demoRecorder; }

private:
	/**
	 * @brief relay chat messages to players / autohost
	 */
	void GotChatMessage(const ChatMessage& msg);

	/// Execute textual messages received from clients
	void PushAction(const Action& action, bool fromAutoHost);

	void StripGameSetupText(GameData* gameData);

	/**
	 * @brief kick the specified player from the battle
	 */
	void KickPlayer(int playerNum, const std::string& reason = "");
	/// A packet that cannot be what an intact client sends (ClientPacketCheck.h): it is not used,
	/// the host reads why, and whoever keeps sending them is removed. False once it is.
	bool BadPacket(GameParticipant& player, const std::string& wrong);
	/// Tells the host and the player itself of something it may not do, five times a second at most.
	void WarnOf(GameParticipant& player, const std::string& message);
	/**
	 * @brief force the specified player to spectate
	 */
	void SpecPlayer(int playerNum);
	/**
	 * @brief drops chat or draw messages for given playerNum
	 */
	void MutePlayer(int playerNum, bool muteChat, bool muteDraw);
	void ResignPlayer(int playerNum);

	bool CheckPlayerPassword(const int playerNum, const std::string& pw) const;

	/// What in a client's settings differs from those of refClientVersion's (SyncSettings.h), in words.
	std::string CompareSyncSettings(const std::string& clientSettings) const;

	unsigned BindConnection(
		std::shared_ptr<netcode::CConnection> clientLink,
		std::string clientName,
		const std::string& clientPassword,
		const std::string& clientVersion,
		const std::string& clientPlatform,
		const std::string& clientSyncSettings,
		bool isLocal,
		bool reconnect = false,
		int netloss = 0
	);

	void CheckForGameStart(bool forced = false);
	/// tells every client where each player's loading stands, once a second until the start,
	/// and with StartWaitSeconds while any still loads after it
	void SendLoadStatus();
	/// with StartWaitSeconds: whether the match starts, without some or not at all (StartVote.h)
	StartDecision CountStartWait();
	/// Players see the match before it starts: no order, share, pause or speed reaches it until then.
	bool HeldForPlayers() const;
	void StartGame(bool forced);
	void UpdateLoop();
	void Update();
	void ProcessPacket(const unsigned playerNum, std::shared_ptr<const netcode::RawPacket> packet);
	void CheckSync();
	void HandleConnectionAttempts();
	/// Counts a refused connection attempt from an address; true for the first few, which are logged
	/// (and answered, if they made any sense at all).
	bool AnswerRejected(const std::string& address);
	bool ValidateAICommandTeam(uint8_t aiID, int cmdID, const netcode::RawPacket& packet, GameParticipant& player);
	void ServerReadNet();

	void LagProtection();

	/** @brief Generate a unique game identifier and send it to all clients. */
	void GenerateAndSendGameID();

	void WriteDemoData();
	/// read data from demo and send it to clients
	bool SendDemoData(int targetFrameNum);

	void Broadcast(std::shared_ptr<const netcode::RawPacket> packet);

	/**
	 * @brief skip frames
	 *
	 * If you are watching a demo, this will push out all data until
	 * targetFrame to all clients
	 */
	void SkipTo(int targetFrameNum);

	void Message(const std::string& message, bool broadcast = true, bool internal = false);
	void PrivateMessage(int playerNum, const std::string& message);

	float GetDemoTime() const;

private:
	///////////////// internal stuff //////////////////
	void InternalSpeedChange(float newSpeed);
	void UserSpeedChange(float newSpeed, int player);

	void AddAdditionalUser( const std::string& name, const std::string& passwd, bool fromDemo = false, bool spectator = true, int team = 0, int playerNum = -1);

	uint8_t ReserveSkirmishAIId();

private:
	/////////////////// game settings ///////////////////
	std::shared_ptr<const ClientSetup> myClientSetup;
	std::shared_ptr<const    GameData> myGameData;
	std::shared_ptr<const  CGameSetup> myGameSetup;

	// nullptr if myGameData does not fit into one packet
	std::shared_ptr<const netcode::RawPacket> myGameDataPacket;


	std::vector< std::pair<bool, GameSkirmishAI> > skirmishAIs;
	std::vector<uint8_t> freeSkirmishAIs;

	std::vector<GameParticipant> players;
	std::vector<GameTeam> teams;
	std::vector<unsigned char> winningAllyTeams;

	std::array<           spring_time           , MAX_PLAYERS> netPingTimings; // throttles NETMSG_PING
	std::array< std::pair<spring_time, uint32_t>, MAX_PLAYERS> mapDrawTimings; // throttles NETMSG_MAPDRAW
	std::array< std::pair<       bool,     bool>, MAX_PLAYERS> chatMutedFlags; // blocks NETMSG_{CHAT,DRAW}
	std::array<                            bool , MAX_PLAYERS> aiControlFlags; // blocks NETMSG_AI_CREATED (aicontrol)

	// std::map<asio::ip::udp::endpoint, int> rejectedConnections;
	/// How many refusals of an address are still answered and logged, as of when; more come back with time.
	struct RejectedAddress { float left; spring_time time; bool told; };
	std::map<std::string, RejectedAddress> rejectedConnections;

	std::pair<std::string, std::string> refClientVersion;
	/// of the same client
	std::string refSyncSettings;

	std::deque< std::shared_ptr<const netcode::RawPacket> > packetCache;

	/////////////////// sync stuff ///////////////////
#ifdef SYNCCHECK
	std::set<int> outstandingSyncFrames;
#endif

	/////////////////// game status variables ///////////////////
	spring_time serverStartTime = spring_gettime();
	spring_time readyTime = spring_notime;
	/// since when the match may start without the missing
	spring_time startableSince = spring_notime;
	StartWait startWait;
	bool startsWithout = false;
	/// SendLoadStatus tells at least once more, the match running
	bool toldLate = false;

	spring_time lastNewFrameTick = spring_notime;
	spring_time lastPlayerInfo = spring_notime;
	spring_time lastLoadStatus = spring_notime;
	spring_time lastUpdate = spring_notime;
	spring_time lastBandwidthUpdate = spring_notime;

	float modGameTime = 0.0f;
	float gameTime = 0.0f;
	float startTime = 0.0f;
	float frameTimeLeft = 0.0f;

	float userSpeedFactor = 1.0f;
	float internalSpeed = 1.0f;

	float medianCpu = 0.0f;
	int medianPing = 0;
	int curSpeedCtrl = 0;
	int loopSleepTime = 0;


	int serverFrameNum = -1;

	int syncErrorFrame = 0;
	int syncWarningFrame = 0;
	bool desyncHasOccurred = false;

	int linkMinPacketSize = 1;

	unsigned localClientNumber = -1u;


	/// The maximum speed users are allowed to set
	float maxUserSpeed = 1.0f;
	/// The minimum speed users are allowed to set (actual speed can be lower due to high cpu usage)
	float minUserSpeed = 1.0f;

	bool isPaused = false;

	// Server frames at which to pause (ascending); set by the host through
	// /pauseatframe, so e.g. a profiling harness can stop the server from
	// queuing frames past a measurement boundary.
	std::vector<int> pauseAtFrames;
	/// whether the game is pausable for others than the host
	bool gamePausable = true;

	bool cheating = false;
	bool noHelperAIs = false;
	bool canReconnect = false;
	bool allowSpecDraw = true;
	bool allowSpecJoin = false;
	bool whiteListAdditionalPlayers = false;

	bool logInfoMessages = false;
	bool logDebugMessages = false;


	/// If the server receives a command, it will forward it to clients if it is not in this set
	static std::array<std::string, 27> commandBlacklist;

	std::unique_ptr<netcode::UDPListener> udpListener;
	std::unique_ptr<CDemoReader> demoReader;
	std::unique_ptr<CDemoRecorder> demoRecorder;
	std::unique_ptr<AutohostInterface> hostif;

	CGlobalUnsyncedRNG rng;
	spring::thread thread;

	mutable spring::recursive_mutex gameServerMutex;

	std::atomic<bool> gameHasStarted{false};
	std::atomic<bool> generatedGameID{false};
	std::atomic<bool> reloadingServer{false};
	std::atomic<bool> quitServer{false};

	union {
		unsigned char charArray[16];
		unsigned int intArray[4];
	} gameID;
};

extern CGameServer* gameServer;

#endif // _GAME_SERVER_H
