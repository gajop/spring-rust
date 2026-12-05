/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "Sim/Misc/TeamHandler.h"
#include "System/SimRenderBridge.h"

struct TeamDisplayInfo {
	static TeamDisplayInfo Read(int teamId, bool includeName = false)
	{
		if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
			const auto* team = snapshot->FindTeam(teamId);
			if (team == nullptr)
				return {};
			return {team->gaia, team->isDead, {team->metal, team->energy}, team->controllerName.c_str()};
		}
		const auto* team = teamHandler.IsValidTeam(teamId) ? teamHandler.Team(teamId) : nullptr;
		if (team == nullptr)
			return {};
		return {team->gaia, team->isDead, team->res, includeName ? team->GetControllerName() : ""};
	}

	bool gaia = false;
	bool isDead = true;
	SResourcePack resources;
	const char* controllerName = "";
};
