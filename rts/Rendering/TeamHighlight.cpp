/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "TeamHighlight.h"

#include "ExternalAI/SkirmishAIHandler.h"
#include "Game/GlobalUnsynced.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/GlobalSynced.h"
#include "System/Config/ConfigHandler.h"
#include "System/GlobalConfig.h"
#include "System/SimRenderBridge.h"
#include "System/UnorderedMap.hpp"

#include <algorithm>
#include <climits>


bool CTeamHighlight::highlight = false;

static spring::unsynced_map<int, int> oldColors;
static std::array<float, MAX_TEAMS> snapshotHighlights;
static std::array<std::array<unsigned char, 4>, MAX_TEAMS> snapshotColors;
static bool haveSnapshotColors = false;

const unsigned char* CTeamHighlight::SnapshotColor(const SimRenderBridge::TeamSnap& team)
{
	return haveSnapshotColors ? snapshotColors[team.teamId].data() : team.color.data();
}

void CTeamHighlight::Enable(unsigned currentTime)
{
	if (!highlight)
		return;
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		const float s = float(currentTime & 255) * 4.0f / 255.0f;
		const int shift = int(255.0f * (s > 2.0f ? 3.0f - s : s - 1.0f));
		for (const auto& team : snapshot->teams) {
			auto& color = snapshotColors[team.teamId];
			color = team.color;
			const int change = shift * snapshotHighlights[team.teamId];
			for (int channel = 0; channel < 3; ++channel)
				color[channel] = std::clamp(color[channel] + change, 0, 255);
		}
		haveSnapshotColors = true;
		return;
	}

	oldColors.clear();
	oldColors.reserve(teamHandler.ActiveTeams());

	for (int i = 0; i < teamHandler.ActiveTeams(); ++i) {
		CTeam* t = teamHandler.Team(i);

		if (t->highlight <= 0.0f)
			continue;

		oldColors[i] = *reinterpret_cast<int*>(t->color);
		float s = (float)(currentTime & 255) * 4.0f / 255.0f;
		int c = (int)(255.0f * ((s > 2.0f) ? 3.0f - s : s - 1.0f));
		c *= t->highlight;

		for (int n = 0; n < 3; ++n) {
			t->color[n] = std::max(0, std::min(t->color[n] + c , 255));
		}
	}
}

void CTeamHighlight::Disable()
{
	haveSnapshotColors = false;
	if (oldColors.empty())
		return;

	for (const auto& pair: oldColors) {
		CTeam* team = teamHandler.Team(pair.first);
		*reinterpret_cast<int*>(team->color) = pair.second;
	}

	oldColors.clear();
}

void CTeamHighlight::Update(int frameNum) {
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		highlight = false;
		snapshotHighlights.fill(0.0f);
		if ((globalConfig.teamHighlight != HIGHLIGHT_PLAYERS || gu->spectatingFullView) && globalConfig.teamHighlight != HIGHLIGHT_ALL)
			return;
		const int maxPing = 1000 * (globalConfig.networkTimeout + 1);
		for (const auto& team : snapshot->teams) {
			if (team.gaia || team.isDead || team.unitCount == 0 || team.hasAI ||
				(!gu->spectatingFullView && !teamHandler.Ally(gu->myAllyTeam, team.allyTeam)))
				continue;
			bool hasPlayer = false;
			int bestPing = INT_MAX;
			for (const auto& player : snapshot->players) {
				if (!player.active || player.spectator || player.team != team.teamId)
					continue;
				hasPlayer = true;
				if (player.ping != PATHING_FLAG && player.ping >= 0)
					bestPing = std::min(bestPing, player.ping);
			}
			float intensity = 0.0f;
			if (!hasPlayer || !team.hasLeader)
				intensity = 1.0f;
			else if (bestPing != INT_MAX && bestPing > 1000)
				intensity = std::clamp(bestPing, 0, maxPing) / float(maxPing);
			snapshotHighlights[team.teamId] = intensity;
			highlight |= intensity > 0.0f;
		}
		return;
	}
	if ((frameNum % TEAM_SLOWUPDATE_RATE))
		return;

	bool hl = false;

	if ((globalConfig.teamHighlight == HIGHLIGHT_PLAYERS && !gu->spectatingFullView) || globalConfig.teamHighlight == HIGHLIGHT_ALL) {
		const int maxhl = 1000 * (globalConfig.networkTimeout + 1);

		for (int ti = 0; ti < teamHandler.ActiveTeams(); ++ti) {
			CTeam* t = teamHandler.Team(ti);
			float teamhighlight = 0.0f;

			if (t->gaia)
				continue;
			if (t->isDead)
				continue;
			if (t->GetNumUnits() == 0)
				continue;
			if (!skirmishAIHandler.GetSkirmishAIsInTeam(ti).empty())
				continue;
			if (!gu->spectatingFullView && !teamHandler.AlliedTeams(gu->myTeam, ti))
				continue;

			int minPing = INT_MAX;
			bool hasPlayers = false;

			for (int pi = 0; pi < playerHandler.ActivePlayers(); ++pi) {
				CPlayer* p = playerHandler.Player(pi);

				if (!p->active)
					continue;
				if (p->spectator)
					continue;
				if ((p->team != ti))
					continue;

				hasPlayers = true;

				if (p->ping != PATHING_FLAG && p->ping >= 0) {
					minPing = std::min(p->ping, minPing);
				}
			}
			if (!hasPlayers || !t->HasLeader()) {
				teamhighlight = 1.0f;
			} else if (minPing != INT_MAX && minPing > 1000) {
				teamhighlight = std::max(0, std::min(minPing, maxhl)) / float(maxhl);
			}

			hl |= (teamhighlight > 0.0f);
			t->highlight = teamhighlight;
		}
	}

	highlight = hl;
}

