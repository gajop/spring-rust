/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Features.h"
#include "System/SimRenderBridge.h"

#include "NativeInterface/WasmUiVisibility.h"

#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Features/FeatureHandler.h"
#include "Map/Ground.h"
#include "Sim/Misc/QuadField.h"
#include "Sim/Misc/GlobalSynced.h"
#include "System/float3.h"
#include "Rendering/Features/FeatureDrawer.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "Game/Game.h"
#include <cstddef>
#include <cstring>
#include <limits>
#include <vector>

namespace {

// Scratch buffer
static thread_local char scratchBuffer[1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;
static thread_local std::vector<int32_t> featureIDs;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Feature system not ready" };
static const Error INVALID_FEATURE_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid feature ID" };

// Helper: check if ready
static bool IsReady()
{
	return (gs != nullptr);
}

static char* AllocScratch(size_t size, size_t alignment = alignof(std::max_align_t))
{
	const size_t alignedPos = (bufferPos + alignment - 1) & ~(alignment - 1);
	if (alignedPos + size > sizeof(scratchBuffer)) {
		return nullptr;
	}

	char* ptr = &scratchBuffer[alignedPos];
	bufferPos = alignedPos + size;
	return ptr;
}

static const char* CopyString(const std::string& str)
{
	const size_t len = str.size() + 1;
	char* ptr = AllocScratch(len, alignof(char));
	if (ptr == nullptr) {
		return "";
	}

	memcpy(ptr, str.c_str(), len);
	return ptr;
}

// Validation
static void NativeValidFeatureID(const ValidFeatureIDQuery* query, ValidFeatureIDResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->valid = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		result->valid = (WasmUiVisibility::FindFeatureSnap(*snap, query->featureID) != nullptr);
		return;
	}
	result->valid = WasmUiVisibility::FindFeature(query->featureID) != nullptr;
}

// Get all features
static void NativeGetAllFeatures(const GetAllFeaturesQuery* query, GetAllFeaturesResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->features = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		featureIDs.clear();
		featureIDs.reserve(snap->features.size());
		for (const auto& f : snap->features) {
			if (WasmUiVisibility::IsFeatureVisible(f))
				featureIDs.push_back(f.id);
		}
		result->features = featureIDs.empty() ? nullptr : featureIDs.data();
		result->count = featureIDs.size();
		return;
	}
	featureIDs.clear();

	for (const auto featureID : featureHandler.GetActiveFeatureIDs()) {
		if (WasmUiVisibility::IsFeatureVisible(WasmUiVisibility::FindFeature(featureID)))
			featureIDs.push_back(featureID);
	}

	result->features = featureIDs.empty() ? nullptr : featureIDs.data();
	result->count = featureIDs.size();
}

// Spatial queries
static void NativeGetFeaturesInRectangle(const GetFeaturesInRectangleQuery* query, GetFeaturesInRectangleResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->features = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		featureIDs.clear();
		snap->ForEachFeatureInBox(query->minX, query->minZ, query->maxX, query->maxZ, [&](const SimRenderBridge::FeatureSnap& f) {
			if (!WasmUiVisibility::IsFeatureVisible(f)) return;
			if (f.pos.x < query->minX || f.pos.x > query->maxX || f.pos.z < query->minZ || f.pos.z > query->maxZ) return;
			featureIDs.push_back(f.id);
		});
		result->features = featureIDs.empty() ? nullptr : featureIDs.data();
		result->count = featureIDs.size();
		return;
	}

	const float3 mins(query->minX, 0.0f, query->minZ);
	const float3 maxs(query->maxX, 0.0f, query->maxZ);

	featureIDs.clear();

	QuadFieldQuery qfq;
	quadField.GetFeaturesExact(qfq, mins, maxs);
	if (qfq.features != nullptr) {
		for (const CFeature* feature : *(qfq.features)) {
			if (feature != nullptr && WasmUiVisibility::IsFeatureVisible(feature))
				featureIDs.push_back(feature->id);
		}
	}

	result->features = featureIDs.empty() ? nullptr : featureIDs.data();
	result->count = featureIDs.size();
}

static void NativeGetFeaturesInSphere(const GetFeaturesInSphereQuery* query, GetFeaturesInSphereResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->features = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const float3 pos(query->center.x, query->center.y, query->center.z);
	const float radiusSq = query->radius * query->radius;

	featureIDs.clear();

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const float r = query->radius;
		snap->ForEachFeatureInBox(pos.x - r, pos.z - r, pos.x + r, pos.z + r, [&](const SimRenderBridge::FeatureSnap& f) {
			if (!WasmUiVisibility::IsFeatureVisible(f)) return;
			if (f.pos.SqDistance(pos) <= radiusSq)
				featureIDs.push_back(f.id);
		});
		result->features = featureIDs.empty() ? nullptr : featureIDs.data();
		result->count = featureIDs.size();
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetFeaturesExact(qfq, pos, query->radius);
	if (qfq.features != nullptr) {
		for (const CFeature* feature : *(qfq.features)) {
			if (feature != nullptr && WasmUiVisibility::IsFeatureVisible(feature)) {
				const float distSq = feature->pos.SqDistance(pos);
				if (distSq <= radiusSq)
					featureIDs.push_back(feature->id);
			}
		}
	}

	result->features = featureIDs.empty() ? nullptr : featureIDs.data();
	result->count = featureIDs.size();
}

static void NativeGetFeaturesInCylinder(const GetFeaturesInCylinderQuery* query, GetFeaturesInCylinderResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->features = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	// 2D like Lua's GetFeaturesInCylinder; a positive height limits the
	// cylinder to height/2 above and below the ground at its centre.
	const float3 pos(query->x, CGround::GetHeightReal(query->x, query->z), query->z);
	const float radiusSq = query->radius * query->radius;
	const float halfHeight = (query->height > 0.0f)? query->height * 0.5f: std::numeric_limits<float>::infinity();

	featureIDs.clear();

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const float r = query->radius;
		snap->ForEachFeatureInBox(pos.x - r, pos.z - r, pos.x + r, pos.z + r, [&](const SimRenderBridge::FeatureSnap& f) {
			if (!WasmUiVisibility::IsFeatureVisible(f)) return;
			const float dx = f.pos.x - pos.x;
			const float dz = f.pos.z - pos.z;
			const float dy = std::abs(f.pos.y - pos.y);
			if (dx * dx + dz * dz <= radiusSq && dy <= halfHeight)
				featureIDs.push_back(f.id);
		});
		result->features = featureIDs.empty() ? nullptr : featureIDs.data();
		result->count = featureIDs.size();
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetFeaturesExact(qfq, pos, query->radius, false);
	if (qfq.features != nullptr) {
		for (const CFeature* feature : *(qfq.features)) {
			if (feature != nullptr && WasmUiVisibility::IsFeatureVisible(feature)) {
				const float3& fpos = feature->pos;
				const float dx = fpos.x - pos.x;
				const float dz = fpos.z - pos.z;
				const float distXZSq = dx * dx + dz * dz;
				const float dy = std::abs(fpos.y - pos.y);

				if (distXZSq <= radiusSq && dy <= halfHeight)
					featureIDs.push_back(feature->id);
			}
		}
	}

	result->features = featureIDs.empty() ? nullptr : featureIDs.data();
	result->count = featureIDs.size();
}

// Basic info
static void NativeGetFeatureDefID(const GetFeatureDefIDQuery* query, GetFeatureDefIDResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->defID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr || f->featureDefId < 0) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->defID = f->featureDefId;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->defID = feature->def->id;
}

static void NativeGetFeatureTeam(const GetFeatureTeamQuery* query, GetFeatureTeamResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->teamID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->teamID = f->team;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->teamID = feature->team;
}

static void NativeGetFeatureAllyTeam(const GetFeatureAllyTeamQuery* query, GetFeatureAllyTeamResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->allyTeamID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->allyTeamID = f->allyTeam;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->allyTeamID = feature->allyteam;
}

// Health
static void NativeGetFeatureHealth(const GetFeatureHealthQuery* query, GetFeatureHealthResult* result)
{
	bufferPos = 0;
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->health.health = f->health;
		result->health.maxHealth = f->maxHealth;
		result->health.reclaimLeft = f->reclaimLeft;
		result->health.resurrectProgress = 0.0f;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->health.health = feature->health;
	result->health.maxHealth = feature->maxHealth;
	result->health.reclaimLeft = feature->reclaimLeft;
	result->health.resurrectProgress = feature->resurrectProgress;
}

// Physical properties
static void NativeGetFeatureHeight(const GetFeatureHeightQuery* query, GetFeatureHeightResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->height = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->height = (f->model != nullptr) ? f->model->height : f->radius;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->height = feature->height;
}

static void NativeGetFeatureRadius(const GetFeatureRadiusQuery* query, GetFeatureRadiusResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->radius = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->radius = f->radius;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->radius = feature->radius;
}

static void NativeGetFeatureMass(const GetFeatureMassQuery* query, GetFeatureMassResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->mass = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->mass = (f->featureDef != nullptr) ? f->featureDef->mass : 0.0f;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->mass = feature->mass;
}

// Position and orientation
static void NativeGetFeaturePosition(const GetFeaturePositionQuery* query, GetFeaturePositionResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->position.x = 0.0f;
	result->position.y = 0.0f;
	result->position.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->position = {f->pos.x, f->pos.y, f->pos.z};
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->position.x = feature->pos.x;
	result->position.y = feature->pos.y;
	result->position.z = feature->pos.z;
}

static void NativeGetFeaturePositionExt(const GetFeaturePositionExtQuery* query, GetFeaturePositionExtResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->position = {};

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->position.position    = {f->pos.x, f->pos.y, f->pos.z};
		result->position.midPosition = {f->midPos.x, f->midPos.y, f->midPos.z};
		result->position.aimPosition = {f->midPos.x, f->midPos.y, f->midPos.z};
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->position.position.x = feature->pos.x;
	result->position.position.y = feature->pos.y;
	result->position.position.z = feature->pos.z;
	result->position.midPosition.x = feature->midPos.x;
	result->position.midPosition.y = feature->midPos.y;
	result->position.midPosition.z = feature->midPos.z;
	result->position.aimPosition.x = feature->aimPos.x;
	result->position.aimPosition.y = feature->aimPos.y;
	result->position.aimPosition.z = feature->aimPos.z;
}

static void NativeGetFeatureSeparation(const GetFeatureSeparationQuery* query, GetFeatureSeparationResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->separation = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f1 = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID1, true);
		const auto* f2 = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID2, true);
		if (f1 == nullptr || f2 == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		const float dist = f1->pos.distance(f2->pos);
		result->separation = query->positional ? dist : std::max(0.0f, dist - (f1->radius + f2->radius));
		return;
	}

	const CFeature* feature1 = WasmUiVisibility::FindFeature(query->featureID1);
	const CFeature* feature2 = WasmUiVisibility::FindFeature(query->featureID2);

	if (feature1 == nullptr || feature2 == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	if (query->positional) {
		result->separation = feature1->pos.distance(feature2->pos);
	} else {
		const float radSum = feature1->radius + feature2->radius;
		const float dist = feature1->pos.distance(feature2->pos);
		result->separation = std::max(0.0f, dist - radSum);
	}
}

static void NativeGetFeatureDirection(const GetFeatureDirectionQuery* query, GetFeatureDirectionResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->direction.x = 0.0f;
	result->direction.y = 0.0f;
	result->direction.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->direction = {f->frontdir.x, f->frontdir.y, f->frontdir.z};
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const float3 dir = feature->frontdir;
	result->direction.x = dir.x;
	result->direction.y = dir.y;
	result->direction.z = dir.z;
}

static void NativeGetFeatureVelocity(const GetFeatureVelocityQuery* query, GetFeatureVelocityResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->velocity.x = 0.0f;
	result->velocity.y = 0.0f;
	result->velocity.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->velocity = {f->speed.x, f->speed.y, f->speed.z};
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->velocity.x = feature->speed.x;
	result->velocity.y = feature->speed.y;
	result->velocity.z = feature->speed.z;
}

static void NativeGetFeatureHeading(const GetFeatureHeadingQuery* query, GetFeatureHeadingResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->heading = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->heading = f->heading;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->heading = feature->heading;
}

static void NativeGetFeatureRotation(const GetFeatureRotationQuery* query, GetFeatureRotationResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->rotation.pitch = 0.0f;
	result->rotation.yaw = 0.0f;
	result->rotation.roll = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		const CMatrix44f m = f->currTra.ToMatrix();
		const float3 angles = m.GetEulerAnglesLftHand();
		result->rotation.pitch = angles[CMatrix44f::ANGLE_P];
		result->rotation.yaw = angles[CMatrix44f::ANGLE_Y];
		result->rotation.roll = angles[CMatrix44f::ANGLE_R];
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const CMatrix44f& matrix = feature->GetTransformMatrix(true);
	const float3 angles = matrix.GetEulerAnglesLftHand();
	result->rotation.pitch = angles[CMatrix44f::ANGLE_P];
	result->rotation.yaw = angles[CMatrix44f::ANGLE_Y];
	result->rotation.roll = angles[CMatrix44f::ANGLE_R];
}

// Resources
static void NativeGetFeatureResources(const GetFeatureResourcesQuery* query, GetFeatureResourcesResult* result)
{
	bufferPos = 0;
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->resources.metal = f->metal;
		result->resources.defMetal = (f->featureDef != nullptr) ? f->featureDef->cost.metal : f->metal;
		result->resources.energy = f->energy;
		result->resources.defEnergy = (f->featureDef != nullptr) ? f->featureDef->cost.energy : f->energy;
		result->resources.reclaimLeft = f->reclaimLeft;
		result->resources.reclaimTime = (f->featureDef != nullptr) ? f->featureDef->reclaimTime : 0.0f;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->resources.metal = feature->resources.metal;
	result->resources.defMetal = feature->defResources.metal;
	result->resources.energy = feature->resources.energy;
	result->resources.defEnergy = feature->defResources.energy;
	result->resources.reclaimLeft = feature->reclaimLeft;
	result->resources.reclaimTime = feature->reclaimTime;
}

// Blocking
static void NativeGetFeatureBlocking(const GetFeatureBlockingQuery* query, GetFeatureBlockingResult* result)
{
	bufferPos = 0;
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->blockingState.isBlocking = f->blocking;
		result->blockingState.isSolidObjectCollidable = (f->collidableState & CSolidObject::CSTATE_BIT_SOLIDOBJECTS) != 0;
		result->blockingState.isProjectileCollidable = (f->collidableState & CSolidObject::CSTATE_BIT_PROJECTILES) != 0;
		result->blockingState.isRaySegmentCollidable = (f->collidableState & CSolidObject::CSTATE_BIT_QUADMAPRAYS) != 0;
		result->blockingState.crushable = f->crushable;
		result->blockingState.blockEnemyPushing = f->blockEnemyPushing;
		result->blockingState.blockHeightChanges = f->blockHeightChanges;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->blockingState.isBlocking = feature->HasPhysicalStateBit(CSolidObject::PSTATE_BIT_BLOCKING);
	result->blockingState.isSolidObjectCollidable = feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_SOLIDOBJECTS);
	result->blockingState.isProjectileCollidable = feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_PROJECTILES);
	result->blockingState.isRaySegmentCollidable = feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_QUADMAPRAYS);
	result->blockingState.crushable = feature->crushable;
	result->blockingState.blockEnemyPushing = feature->blockEnemyPushing;
	result->blockingState.blockHeightChanges = feature->blockHeightChanges;
}

// No select
static void NativeGetFeatureNoSelect(const GetFeatureNoSelectQuery* query, GetFeatureNoSelectResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->noSelect = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->noSelect = SimRenderBridge::GetRenderFeatureNoSelect(f->id, f->noSelect);
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->noSelect = feature->noSelect;
}

// Resurrection
static void NativeGetFeatureResurrect(const GetFeatureResurrectQuery* query, GetFeatureResurrectResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->canResurrect = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	if (feature->udef != nullptr) {
		result->canResurrect = true;
		result->resurrect.resurrectAs = feature->udef->name.c_str();
		result->resurrect.resurrectDefID = feature->udef->id;
		result->resurrect.facingDir = feature->buildFacing;
	}
}

// Last attacked piece
static void NativeGetFeatureLastAttackedPiece(const GetFeatureLastAttackedPieceQuery* query, GetFeatureLastAttackedPieceResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->piece.name = "";
	result->piece.pieceNum = -1;
	result->piece.frame = -1;
	result->piece.wasHit = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const LocalModelPiece* piece = feature->hitModelPieces[true];
	if (piece == nullptr || piece->original == nullptr) {
		return;
	}

	result->piece.name = CopyString(piece->original->name);
	result->piece.pieceNum = piece->GetLModelPieceIndex() + 1;
	result->piece.frame = feature->pieceHitFrames[true];
	result->piece.wasHit = true;
}

// Collision volumes
static void NativeGetFeatureCollisionVolumeData(const GetFeatureCollisionVolumeDataQuery* query, GetFeatureCollisionVolumeDataResult* result)
{
	bufferPos = 0;
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		const CollisionVolume& cv = (f->featureDef != nullptr) ? f->featureDef->collisionVolume : f->selectionVolume;
		result->volume.scaleX = cv.GetScales().x;
		result->volume.scaleY = cv.GetScales().y;
		result->volume.scaleZ = cv.GetScales().z;
		result->volume.offsetX = cv.GetOffsets().x;
		result->volume.offsetY = cv.GetOffsets().y;
		result->volume.offsetZ = cv.GetOffsets().z;
		result->volume.volumeType = cv.GetVolumeType();
		result->volume.testType = cv.UseContHitTest() ? 1 : 0;
		result->volume.primaryAxis = cv.GetPrimaryAxis();
		result->volume.disabled = cv.IgnoreHits();
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const CollisionVolume& cv = feature->collisionVolume;
	result->volume.scaleX = cv.GetScales().x;
	result->volume.scaleY = cv.GetScales().y;
	result->volume.scaleZ = cv.GetScales().z;
	result->volume.offsetX = cv.GetOffsets().x;
	result->volume.offsetY = cv.GetOffsets().y;
	result->volume.offsetZ = cv.GetOffsets().z;
	result->volume.volumeType = cv.GetVolumeType();
	result->volume.testType = cv.UseContHitTest() ? 1 : 0;  // 1=continuous, 0=discrete
	result->volume.primaryAxis = cv.GetPrimaryAxis();
	result->volume.disabled = cv.IgnoreHits();
}

static void NativeGetFeaturePieceCollisionVolumeData(const GetFeaturePieceCollisionVolumeDataQuery* query, GetFeaturePieceCollisionVolumeDataResult* result)
{
	bufferPos = 0;
	result->error = nullptr;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	if (piece == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const CollisionVolume& cv = piece->GetCollisionVolume();
	result->volume.scaleX = cv.GetScales().x;
	result->volume.scaleY = cv.GetScales().y;
	result->volume.scaleZ = cv.GetScales().z;
	result->volume.offsetX = cv.GetOffsets().x;
	result->volume.offsetY = cv.GetOffsets().y;
	result->volume.offsetZ = cv.GetOffsets().z;
	result->volume.volumeType = cv.GetVolumeType();
	result->volume.testType = cv.UseContHitTest() ? 1 : 0;  // 1=continuous, 0=discrete
	result->volume.primaryAxis = cv.GetPrimaryAxis();
	result->volume.disabled = cv.IgnoreHits();
}

static void NativeClearFeaturesPreviousDrawFlag(const ClearFeaturesPreviousDrawFlagQuery* query, ClearFeaturesPreviousDrawFlagResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->success = false;

	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!IsReady() || featureDrawer == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	featureDrawer->ClearPreviousDrawFlags();
	result->success = true;
}

static void NativeGetFeatureNoDraw(const GetFeatureNoDrawQuery* query, GetFeatureNoDrawResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->noDraw = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->noDraw = SimRenderBridge::GetRenderFeatureNoDraw(f->id, f->noDraw);
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->noDraw = feature->noDraw;
}

static void NativeGetFeatureLuaDraw(const GetFeatureLuaDrawQuery* query, GetFeatureLuaDrawResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->luaDraw = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->luaDraw = SimRenderBridge::GetRenderFeatureLuaDraw(f->id, f->luaDraw);
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->luaDraw = feature->luaDraw;
}

static void NativeGetFeatureEngineDrawMask(const GetFeatureEngineDrawMaskQuery* query, GetFeatureEngineDrawMaskResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->mask = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->mask = SimRenderBridge::GetRenderFeatureEngineDrawMask(f->id, 0xFF);
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->mask = feature->engineDrawMask;
}

static void NativeGetFeatureDrawFlag(const GetFeatureDrawFlagQuery* query, GetFeatureDrawFlagResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->flag = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->flag = (f->drawFlag != 0);
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->flag = feature->drawFlag;
}

static void NativeGetFeatureAlwaysUpdateMatrix(const GetFeatureAlwaysUpdateMatrixQuery* query, GetFeatureAlwaysUpdateMatrixResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->update = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		result->update = SimRenderBridge::GetRenderFeatureAlwaysUpdateMat(f->id, f->alwaysUpdateMat);
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->update = feature->alwaysUpdateMat;
}

static void NativeGetFeatureTransformMatrix(const GetFeatureTransformMatrixQuery* query, GetFeatureTransformMatrixResult* result)
{
	bufferPos = 0;
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		const CMatrix44f m = SimRenderBridge::GetRenderFeatureTransform(f->id, f != snap->FindFeature(f->id));
		for (size_t i = 0; i < 16; ++i)
			result->matrix.values[i] = m[i];
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const CMatrix44f m = feature->GetTransformMatrix(false);
	for (size_t i = 0; i < 16; ++i) {
		result->matrix.values[i] = m[i];
	}
}

static void NativeGetFeatureSelectionVolumeData(const GetFeatureSelectionVolumeDataQuery* query, GetFeatureSelectionVolumeDataResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->data.scales = {0.0f, 0.0f, 0.0f};
	result->data.offsets = {0.0f, 0.0f, 0.0f};
	result->data.volumeType = 0;
	result->data.primaryAxis = 0;
	result->data.useContHitTest = false;
	result->data.ignoreHits = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		const CollisionVolume& vol = f->selectionVolume;
		result->data.scales = {vol.GetScales().x, vol.GetScales().y, vol.GetScales().z};
		result->data.offsets = {vol.GetOffsets().x, vol.GetOffsets().y, vol.GetOffsets().z};
		result->data.volumeType = vol.GetVolumeType();
		result->data.primaryAxis = vol.GetPrimaryAxis();
		result->data.useContHitTest = vol.UseContHitTest();
		result->data.ignoreHits = vol.IgnoreHits();
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	const CollisionVolume& vol = feature->selectionVolume;
	result->data.scales = {vol.GetScales().x, vol.GetScales().y, vol.GetScales().z};
	result->data.offsets = {vol.GetOffsets().x, vol.GetOffsets().y, vol.GetOffsets().z};
	result->data.volumeType = vol.GetVolumeType();
	result->data.primaryAxis = vol.GetPrimaryAxis();
	result->data.useContHitTest = vol.UseContHitTest();
	result->data.ignoreHits = vol.IgnoreHits();
}

static void NativeGetFeatureFireTime(const GetFeatureFireTimeQuery* query, GetFeatureFireTimeResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->fireTime = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->fireTime = feature->fireTime * (1.0f / GAME_SPEED);
}

static void NativeGetFeatureSmokeTime(const GetFeatureSmokeTimeQuery* query, GetFeatureSmokeTimeResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->smokeTime = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_FEATURE_ERROR; return; }
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_FEATURE_ERROR;
		return;
	}

	result->smokeTime = feature->smokeTime * (1.0f / GAME_SPEED);
}

static void NativeGetRenderFeatures(const GetRenderFeaturesQuery* query, GetRenderFeaturesResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->features = nullptr;
	result->count = 0;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		featureIDs.clear();
		for (const auto& f : snap->features) {
			if (!WasmUiVisibility::IsFeatureVisible(f) || (f.drawFlag & query->drawMask) == 0)
				continue;
			featureIDs.push_back(f.id);
		}
		result->features = featureIDs.empty() ? nullptr : featureIDs.data();
		(void)query->sendMask;
		result->count = featureIDs.size();
		return;
	}

	if (!IsReady() || featureDrawer == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const auto& features = featureDrawer->GetUnsortedFeatures();
	if (features.empty())
		return;

	featureIDs.clear();

	for (const CFeature* feature : features) {
		if (!WasmUiVisibility::IsFeatureVisible(feature) ||
			(feature->drawFlag & query->drawMask) == 0)
			continue;

		featureIDs.push_back(feature->id);
	}

	result->features = featureIDs.empty() ? nullptr : featureIDs.data();
	(void)query->sendMask;
	result->count = featureIDs.size();
}

static void NativeGetRenderFeaturesDrawFlagChanged(const GetRenderFeaturesDrawFlagChangedQuery* query, GetRenderFeaturesDrawFlagChangedResult* result)
{
	bufferPos = 0;
	result->error = nullptr;
	result->features = nullptr;
	result->count = 0;

	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		(void)query->sendMask;
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!IsReady() || featureDrawer == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const auto& features = featureDrawer->GetUnsortedFeatures();

	if (features.empty())
		return;

	featureIDs.clear();

	for (const CFeature* f : features) {
		if (!WasmUiVisibility::IsFeatureVisible(f) || f->previousDrawFlag == f->drawFlag)
			continue;

		featureIDs.push_back(f->id);
	}

	result->features = featureIDs.empty() ? nullptr : featureIDs.data();
	(void)query->sendMask;
	result->count = featureIDs.size();
}

} // namespace

const FeaturesApi FEATURES_API = {
	.ValidFeatureID = NativeValidFeatureID,
	.GetAllFeatures = NativeGetAllFeatures,

	.GetFeaturesInRectangle = NativeGetFeaturesInRectangle,
	.GetFeaturesInSphere = NativeGetFeaturesInSphere,
	.GetFeaturesInCylinder = NativeGetFeaturesInCylinder,

	.GetFeatureDefID = NativeGetFeatureDefID,
	.GetFeatureTeam = NativeGetFeatureTeam,
	.GetFeatureAllyTeam = NativeGetFeatureAllyTeam,

	.GetFeatureHealth = NativeGetFeatureHealth,

	.GetFeatureHeight = NativeGetFeatureHeight,
	.GetFeatureRadius = NativeGetFeatureRadius,
	.GetFeatureMass = NativeGetFeatureMass,

		.GetFeaturePosition = NativeGetFeaturePosition,
		.GetFeaturePositionExt = NativeGetFeaturePositionExt,
		.GetFeatureSeparation = NativeGetFeatureSeparation,
	.GetFeatureDirection = NativeGetFeatureDirection,
	.GetFeatureVelocity = NativeGetFeatureVelocity,
	.GetFeatureHeading = NativeGetFeatureHeading,

	.GetFeatureRotation = NativeGetFeatureRotation,

	.GetFeatureResources = NativeGetFeatureResources,

	.GetFeatureBlocking = NativeGetFeatureBlocking,
	.GetFeatureNoSelect = NativeGetFeatureNoSelect,

	.GetFeatureResurrect = NativeGetFeatureResurrect,
	.GetFeatureLastAttackedPiece = NativeGetFeatureLastAttackedPiece,

	.GetFeatureCollisionVolumeData = NativeGetFeatureCollisionVolumeData,
	.GetFeaturePieceCollisionVolumeData = NativeGetFeaturePieceCollisionVolumeData,
	.ClearFeaturesPreviousDrawFlag = NativeClearFeaturesPreviousDrawFlag,
	.GetFeatureNoDraw = NativeGetFeatureNoDraw,
	.GetFeatureLuaDraw = NativeGetFeatureLuaDraw,
	.GetFeatureEngineDrawMask = NativeGetFeatureEngineDrawMask,
	.GetFeatureDrawFlag = NativeGetFeatureDrawFlag,
	.GetFeatureAlwaysUpdateMatrix = NativeGetFeatureAlwaysUpdateMatrix,
	.GetFeatureTransformMatrix = NativeGetFeatureTransformMatrix,
	.GetFeatureSelectionVolumeData = NativeGetFeatureSelectionVolumeData,
	.GetFeatureFireTime = NativeGetFeatureFireTime,
	.GetFeatureSmokeTime = NativeGetFeatureSmokeTime,
	.GetRenderFeatures = NativeGetRenderFeatures,
	.GetRenderFeaturesDrawFlagChanged = NativeGetRenderFeaturesDrawFlagChanged,
};
