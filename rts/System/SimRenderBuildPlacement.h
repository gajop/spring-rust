/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "System/float3.h"

struct BuildInfo;

namespace SimRenderBridge {
struct RenderSnapshot;

struct BuildPlacementRequest {
	std::uint64_t serial = 0;
	int unitDefId = -1;
	int facing = 0;
	int allyTeam = -1;
	float3 position;
	float height = 0.0f;
	bool nativeQuery = false;
	std::vector<std::uint8_t> allowedTerrain;
};

struct BuildPlacementReply {
	std::uint64_t serial = 0;
	int featureId = -1;
	std::uint8_t status = 0;
	std::vector<std::uint8_t> cells;
};

std::shared_ptr<const BuildPlacementReply> QueryBuildPlacement(const RenderSnapshot& snapshot, const BuildInfo& build, int allyTeam, bool nativeQuery, bool prioritize);
void ApplyBuildPlacementRequests();
bool HasPendingBuildPlacementRequests();

}
