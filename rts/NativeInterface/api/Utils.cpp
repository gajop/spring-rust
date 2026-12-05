/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Utils.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "Sim/MoveTypes/MoveDefHandler.h"
#include "Sim/MoveTypes/MoveMath/MoveMath.h"
#include "Sim/Misc/LosHandler.h"

#include "Sim/Projectiles/ExplosionGenerator.h"
#include "Sim/Units/UnitDefHandler.h"
#include "Sim/Units/BuildInfo.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/FeatureDefHandler.h"
#include "Game/GameHelper.h"
#include "Rendering/Models/3DModel.hpp"
#include "System/SimRenderBridge.h"
#include "System/SimRenderBuildPlacement.h"
#include "System/float3.h"

namespace {

// Scratch buffer for dynamic data
static thread_local char scratchBuffer[1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;

// Static errors
static const Error NOT_READY_ERROR = {
	.code = native_error::NotAvailable,
	.message = "System not ready"
};

static const Error INVALID_UNITDEF_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid unit definition ID"
};

static const Error BUILD_PLACEMENT_PENDING_ERROR = {
	.code = native_error::NotAvailable,
	.message = "TestBuildOrder is awaiting a simulation boundary"
};

static const Error INVALID_FEATUREDEF_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid feature definition ID"
};

// Helper: check if ready
static bool IsReady()
{
	return (unitDefHandler != nullptr);
}

// CEG
static void NativeGetCEGID(const GetCEGIDQuery* query, GetCEGIDResult* result)
{
	bufferPos = 0;

	if (query->cegName == nullptr || query->cegName[0] == '\0') {
		result->error = nullptr;
		result->cegID = -1;
		return;
	}

	result->error = nullptr;
	result->cegID = static_cast<int32_t>(explGenHandler.LoadCustomGeneratorID(query->cegName));
}

// Build testing
static void NativeTestBuildOrder(const TestBuildOrderQuery* query, TestBuildOrderResult* result)
{
	bufferPos = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const UnitDef* unitDef = unitDefHandler->GetUnitDefByID(query->unitDefID);
	if (unitDef == nullptr) {
		result->error = &INVALID_UNITDEF_ERROR;
		return;
	}

	BuildInfo bi;
	bi.def = unitDef;
	bi.pos = float3(query->pos.x, query->pos.y, query->pos.z);
	bi.buildFacing = query->facing;
	int status;
	int featureId;
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		const auto reply = SimRenderBridge::QueryBuildPlacement(*snapshot, bi, 0, true, true);
		if (!reply) {
			result->error = &BUILD_PLACEMENT_PENDING_ERROR;
			return;
		}
		status = reply->status;
		featureId = reply->featureId;
	} else {
		bi.pos = CGameHelper::Pos2BuildPos(bi, true);
		CFeature* feature = nullptr;
		status = CGameHelper::TestUnitBuildSquare(bi, feature, 0, true);
		featureId = feature == nullptr ? -1 : feature->id;
	}

	// Keep backward compatibility: map OPEN to RECLAIMABLE
	const int mappedStatus = (status == CGameHelper::BUILDSQUARE_OPEN) ?
		CGameHelper::BUILDSQUARE_RECLAIMABLE : status;

	result->error = nullptr;
	result->status = mappedStatus;
	result->canBuild = (mappedStatus >= CGameHelper::BUILDSQUARE_RECLAIMABLE);
	result->feature = featureId;
}

static void NativePos2BuildPos(const Pos2BuildPosQuery* query, Pos2BuildPosResult* result)
{
	bufferPos = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const UnitDef* unitDef = unitDefHandler->GetUnitDefByID(query->unitDefID);
	if (unitDef == nullptr) {
		result->error = &INVALID_UNITDEF_ERROR;
		return;
	}

	BuildInfo bi;
	bi.def = unitDef;
	bi.pos = float3(query->pos.x, query->pos.y, query->pos.z);
	bi.buildFacing = query->facing;

	const float3 buildPos = CGameHelper::Pos2BuildPos(bi, SimRenderBridge::RenderSnapshotPtr() == nullptr);

	result->error = nullptr;
	result->buildPos.x = buildPos.x;
	result->buildPos.y = buildPos.y;
	result->buildPos.z = buildPos.z;
}

static void NativeClosestBuildPos(const ClosestBuildPosQuery* query, ClosestBuildPosResult* result)
{
	bufferPos = 0;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const UnitDef* unitDef = unitDefHandler->GetUnitDefByID(query->unitDefID);
	if (unitDef == nullptr) {
		result->error = &INVALID_UNITDEF_ERROR;
		return;
	}

	const float3 worldPos(query->pos.x, query->pos.y, query->pos.z);
	const float3 buildPos = CGameHelper::ClosestBuildPos(query->teamID, unitDef, worldPos, query->searchRadius, query->minDist, query->facing, true);

	result->error = nullptr;
	result->buildPos.x = buildPos.x;
	result->buildPos.y = buildPos.y;
	result->buildPos.z = buildPos.z;
}

// Move testing
static void NativeTestMoveOrder(const TestMoveOrderQuery* query, TestMoveOrderResult* result)
{
	bufferPos = 0;
	result->canMove = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const UnitDef* unitDef = unitDefHandler->GetUnitDefByID(query->unitDefID);
	if (unitDef == nullptr || unitDef->pathType == -1u) {
		result->error = nullptr;
		result->canMove = false;
		return;
	}

	result->error = nullptr;
	const MoveDef* moveDef = moveDefHandler.GetMoveDefByPathType(unitDef->pathType);
	if (moveDef == nullptr) {
		result->canMove = !unitDef->IsImmobileUnit();
		return;
	}
	const float3 pos(query->pos.x, query->pos.y, query->pos.z);
	const float3 dir(query->dir.x, query->dir.y, query->dir.z);
	// Lua checks ground LOS, rather than radar or air LOS, before testing an
	// unsynced player's movement square. Authoritative native callers have full read.
	if (WasmUiVisibility::Active() && !WasmUiVisibility::FullRead()) {
		const int allyTeam = WasmUiVisibility::ReadAllyTeam();
		if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
			const bool globalLos = snap->globalLos.Contains(allyTeam);
			if (allyTeam < 0 || (!globalLos && !snap->losMap.InSight(pos, allyTeam)))
				return;
		} else if (allyTeam < 0 || losHandler == nullptr || !losHandler->InLos(pos, allyTeam)) {
			return;
		}
	}
	MoveTypes::CheckCollisionQuery collisionQuery(moveDef, pos);
	result->canMove = moveDef->TestMoveSquare(collisionQuery, pos, dir,
		query->options.testTerrain, query->options.testObjects, query->options.centerOnly);
}

// Unit dimensions
static void NativeGetUnitDefDimensions(const GetUnitDefDimensionsQuery* query, GetUnitDefDimensionsResult* result)
{
	bufferPos = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const UnitDef* unitDef = unitDefHandler->GetUnitDefByID(query->unitDefID);
	if (unitDef == nullptr) {
		result->error = &INVALID_UNITDEF_ERROR;
		return;
	}

	const S3DModel* model = unitDef->LoadModel();
	result->error = nullptr;
	if (model != nullptr) {
		const float3& mid = model->relMidPos;
		result->dimensions.height = model->height;
		result->dimensions.radius = model->radius;
		result->dimensions.midx = mid.x;
		result->dimensions.minx = model->mins.x;
		result->dimensions.maxx = model->maxs.x;
		result->dimensions.midy = mid.y;
		result->dimensions.miny = model->mins.y;
		result->dimensions.maxy = model->maxs.y;
		result->dimensions.midz = mid.z;
		result->dimensions.minz = model->mins.z;
		result->dimensions.maxz = model->maxs.z;
	} else {
		result->dimensions = {};
	}
}

static void NativeGetFeatureDefDimensions(const GetFeatureDefDimensionsQuery* query, GetFeatureDefDimensionsResult* result)
{
	bufferPos = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const FeatureDef* featureDef = featureDefHandler->GetFeatureDefByID(query->featureDefID);
	if (featureDef == nullptr) {
		result->error = &INVALID_FEATUREDEF_ERROR;
		return;
	}

	const S3DModel* model = featureDef->LoadModel();
	result->error = nullptr;
	if (model != nullptr) {
		const float3& mid = model->relMidPos;
		result->dimensions.height = model->height;
		result->dimensions.radius = model->radius;
		result->dimensions.midx = mid.x;
		result->dimensions.minx = model->mins.x;
		result->dimensions.maxx = model->maxs.x;
		result->dimensions.midy = mid.y;
		result->dimensions.miny = model->mins.y;
		result->dimensions.maxy = model->maxs.y;
		result->dimensions.midz = mid.z;
		result->dimensions.minz = model->mins.z;
		result->dimensions.maxz = model->maxs.z;
	} else {
		result->dimensions = {};
	}
}

} // namespace

const UtilsApi UTILS_API = {
	.GetCEGID = NativeGetCEGID,

	.TestBuildOrder = NativeTestBuildOrder,
	.Pos2BuildPos = NativePos2BuildPos,
	.ClosestBuildPos = NativeClosestBuildPos,

	.TestMoveOrder = NativeTestMoveOrder,

	.GetUnitDefDimensions = NativeGetUnitDefDimensions,
	.GetFeatureDefDimensions = NativeGetFeatureDefDimensions,
};
