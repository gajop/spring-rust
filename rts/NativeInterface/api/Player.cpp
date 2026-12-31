/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Player.h"

#include "NativeInterface/WasmUiVisibility.h"

#include <cstdlib>
#include <cstring>
#include <vector>

#include "Game/Game.h"
#include "Game/GlobalUnsynced.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/UI/PlayerRoster.h"
#include "Sim/Misc/TeamHandler.h"
#include "System/SimRenderBridge.h"

namespace {

// Scratch buffer for dynamic data
static thread_local char scratchBuffer[1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;
static thread_local std::vector<RosterEntry> rosterEntries;

// Static errors
static const Error PLAYER_NOT_AVAILABLE_ERROR = {
	.code = native_error::NotAvailable,
	.message = "Player system is not available"
};

static const Error INVALID_PLAYER_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid player ID"
};

// Helper: check if player system is ready
static bool PlayerSystemReady()
{
	return (game != nullptr) && (gu != nullptr);
}

// Local player info
static void NativeGetLocalPlayerID(const GetLocalPlayerIDQuery* query, GetLocalPlayerIDResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	result->error = nullptr;
	result->playerID = gu->myPlayerNum;
}

static void NativeGetLocalTeamID(const GetLocalTeamIDQuery* query, GetLocalTeamIDResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	result->error = nullptr;
	result->teamID = gu->myTeam;
}

static void NativeGetLocalAllyTeamID(const GetLocalAllyTeamIDQuery* query, GetLocalAllyTeamIDResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	result->error = nullptr;
	result->allyTeamID = gu->myAllyTeam;
}

static void NativeGetSpectatingState(const GetSpectatingStateQuery* query, GetSpectatingStateResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	result->error = nullptr;
	result->spectating = gu->spectating;
}

static void NativeGetSpectatingFullView(const GetSpectatingFullViewQuery* query, GetSpectatingFullViewResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	result->error = nullptr;
	result->fullView = gu->spectating && gu->spectatingFullView;
}

// Player roster
static void NativeGetPlayerRoster(const GetPlayerRosterQuery* query, GetPlayerRosterResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	static thread_local PlayerRoster simulationRoster;
	auto& roster = SimRenderBridge::IsSimulationContext() ? simulationRoster : playerRoster;
	const PlayerRoster::SortType oldSortType = roster.GetSortType();
	roster.SetSortTypeByCode(static_cast<PlayerRoster::SortType>(query->sortMode));

	const std::vector<int>& playerIndices = roster.GetIndices(query->showPathingPlayers);
	roster.SetSortTypeByCode(oldSortType);

	rosterEntries.clear();
	rosterEntries.reserve(playerIndices.size());

	const auto appendPlayer = [&](const auto* p, int playerID, const std::string& country) {
		if (!p->active)
			return;

		RosterEntry& entry = rosterEntries.emplace_back();
		entry.name = p->name.c_str();
		entry.playerID = playerID;
		entry.teamID = p->team;
		entry.allyTeamID = teamHandler.AllyTeam(p->team);
		entry.isAI = false;
		entry.isSpec = p->spectator;
		entry.isActive = p->active;
		entry.pingTime = (query->showPathingPlayers && p->ping == PATHING_FLAG)
			? static_cast<float>(p->ping)
			: p->ping * 0.001f;
		entry.cpuUsage = p->cpuUsage;
		entry.country = country.empty() ? nullptr : country.c_str();
		entry.rank = p->rank;
	};

	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	for (const int playerID : playerIndices) {
		if (snapshot != nullptr) {
			if (const auto* player = snapshot->FindPlayer(playerID))
				appendPlayer(player, playerID, player->country);
		} else if (const auto* player = playerHandler.Player(playerID)) {
			appendPlayer(player, playerID, player->countryCode);
		}
	}

	result->error = nullptr;
	result->entries = rosterEntries.empty() ? nullptr : rosterEntries.data();
	result->count = rosterEntries.size();
}

// Player traffic
static void NativeGetPlayerTraffic(const GetPlayerTrafficQuery* query, GetPlayerTrafficResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady() || SimRenderBridge::IsRenderThread()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	const auto& traffic = game->GetPlayerTraffic();
	const auto it = traffic.find(query->playerID);

	if (it == traffic.end()) {
		result->error = nullptr;
		result->count = 0;
		result->traffic = nullptr;
		return;
	}

	// Write traffic data to scratch buffer
	PlayerTraffic* trafficData = reinterpret_cast<PlayerTraffic*>(&scratchBuffer[bufferPos]);
	if (bufferPos + sizeof(PlayerTraffic) > sizeof(scratchBuffer)) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	const CGame::PlayerTrafficInfo& pti = it->second;
	trafficData->playerID = query->playerID;
	trafficData->packetsSent = 0;
	trafficData->packetsReceived = 0;
	trafficData->bytesSent = pti.total;
	if (query->packetID != -1) {
		const auto pit = pti.packets.find(query->packetID);
		trafficData->bytesSent = (pit != pti.packets.end()) ? pit->second : static_cast<uint32_t>(-1);
	}
	trafficData->bytesReceived = 0;

	bufferPos += sizeof(PlayerTraffic);

	result->error = nullptr;
	result->traffic = trafficData;
	result->count = 1;
}

// Player statistics
static void NativeGetPlayerStatistics(const GetPlayerStatisticsQuery* query, GetPlayerStatisticsResult* result)
{
	bufferPos = 0;

	if (!PlayerSystemReady()) {
		result->error = &PLAYER_NOT_AVAILABLE_ERROR;
		return;
	}

	const PlayerStatistics* stats = nullptr;
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		if (const auto* player = snapshot->FindPlayer(query->playerID))
			stats = &player->currentStats;
	} else if (playerHandler.IsValidPlayer(query->playerID)) {
		stats = &playerHandler.Player(query->playerID)->currentStats;
	}
	if (stats == nullptr) {
		result->error = &INVALID_PLAYER_ERROR;
		return;
	}

	const PlayerStatistics& pStats = *stats;
	result->error = nullptr;
	result->stats.mousePixels = pStats.mousePixels;
	result->stats.mouseClicks = pStats.mouseClicks;
	result->stats.keyPresses = pStats.keyPresses;
	result->stats.unitCommands = pStats.unitCommands;
	result->stats.avgCommandSize = (pStats.numCommands > 0) ?
		(static_cast<float>(pStats.unitCommands) / static_cast<float>(pStats.numCommands)) : 0.0f;
}

} // namespace

const PlayerApi PLAYER_API = {
	.GetLocalPlayerID = NativeGetLocalPlayerID,
	.GetLocalTeamID = NativeGetLocalTeamID,
	.GetLocalAllyTeamID = NativeGetLocalAllyTeamID,
	.GetSpectatingState = NativeGetSpectatingState,

	.GetPlayerRoster = NativeGetPlayerRoster,
	.GetPlayerTraffic = NativeGetPlayerTraffic,
	.GetPlayerStatistics = NativeGetPlayerStatistics,
	.GetSpectatingFullView = NativeGetSpectatingFullView,
};
