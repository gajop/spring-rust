/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Tracing.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "System/SimRenderBridge.h"

#include "Game/TraceRay.h"
#include "Game/GlobalUnsynced.h"
#include "Sim/Units/Unit.h"
#include "Sim/Features/Feature.h"
#include "Sim/Misc/CollisionHandler.h"
#include "Sim/Misc/QuadField.h"
#include "Map/Ground.h"
#include "System/float3.h"
#include "System/Sync/SyncChecker.h"

#include <algorithm>
#include <cstring>
#include <tuple>
#include <unordered_set>
#include <vector>

namespace {

// Scratch buffer for dynamic data
static thread_local char scratchBuffer[1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;

// Static errors
static const Error NOT_READY_ERROR = {
	.code = native_error::NotAvailable,
	.message = "Tracing system not ready"
};

static const Error INVALID_ARGUMENT_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid tracing argument"
};

static thread_local std::vector<TraceRayHit> traceHitStorage;

static bool NativeTraceIsSynced()
{
#ifdef SYNCCHECK
	return CSyncChecker::InSyncedCode();
#else
	return false;
#endif
}

static bool NativeTraceHasFullRead()
{
	return NativeTraceIsSynced() || (gu == nullptr) || gu->spectatingFullView;
}

static bool NativeTraceUnitVisible(const CUnit* unit)
{
	if (NativeTraceHasFullRead() || gu->myAllyTeam < 0)
		return NativeTraceHasFullRead();

	if (unit->allyteam == gu->myAllyTeam)
		return true;

	return (unit->losStatus[gu->myAllyTeam] & LOS_INLOS) != 0;
}

static bool NativeTraceFeatureVisible(const CFeature* feature)
{
	if (NativeTraceHasFullRead())
		return true;
	if (gu == nullptr || gu->myAllyTeam < 0)
		return false;

	return feature->IsInLosForAllyTeam(gu->myAllyTeam);
}

static bool IsTraceTypeValid(const char* type)
{
	return type != nullptr && (
		std::strcmp(type, "unit") == 0 ||
		std::strcmp(type, "feature") == 0 ||
		std::strcmp(type, "both") == 0
	);
}

static void CollectSnapshotHits(const SimRenderBridge::RenderSnapshot& snap, const float3& pos,
	const float3& dir, float maxLength, bool testUnits, bool testFeatures)
{
	if (dir == ZeroVector || !(maxLength > 0.0f))
		return;

	const float3 end = pos + dir * maxLength;
	const auto test = [&](const auto& obj, int type) {
		if (obj.isInVoid || (obj.collidableState & CSolidObject::CSTATE_BIT_QUADMAPRAYS) == 0)
			return;

		float distance;
		if (SimRenderBridge::IntersectSnapshotObject(snap, obj, pos, dir, end, distance) && distance <= maxLength)
			traceHitStorage.push_back({.hitLength = distance, .objectID = obj.id, .objectType = type});
	};

	const float pad = snap.collisionReach;
	const float minX = std::min(pos.x, end.x) - pad;
	const float minZ = std::min(pos.z, end.z) - pad;
	const float maxX = std::max(pos.x, end.x) + pad;
	const float maxZ = std::max(pos.z, end.z) + pad;
	if (testUnits) {
		snap.ForEachUnitInBox(minX, minZ, maxX, maxZ, [&](const auto& unit) {
			if (WasmUiVisibility::IsUnitInLos(unit))
				test(unit, 1);
		});
	}
	if (testFeatures) {
		snap.ForEachFeatureInBox(minX, minZ, maxX, maxZ, [&](const auto& feature) {
			if (WasmUiVisibility::IsFeatureVisible(feature))
				test(feature, 2);
		});
	}
	std::stable_sort(traceHitStorage.begin(), traceHitStorage.end(), [](const auto& lhs, const auto& rhs) {
		return lhs.hitLength < rhs.hitLength;
	});
}

template <typename Result>
static void TraceSnapshot(const SimRenderBridge::RenderSnapshot& snap, const float3& pos,
	const float3& dir, float length, bool units, bool features, bool ground, Result* result)
{
	traceHitStorage.clear();
	CollectSnapshotHits(snap, pos, dir, length, units, features);
	const float groundDist = ground ? CGround::LineGroundCol(pos, dir, length, false) : -1.0f;
	result->error = nullptr;
	result->hit = false;
	result->hitType = 0;
	result->hitID = -1;
	float distance;
	if (!traceHitStorage.empty() && (groundDist < 0.0f || traceHitStorage.front().hitLength <= groundDist)) {
		const auto& hit = traceHitStorage.front();
		result->hitType = hit.objectType;
		result->hitID = hit.objectID;
		distance = hit.hitLength;
	} else if (groundDist >= 0.0f) {
		result->hitType = 3;
		distance = groundDist;
	} else {
		return;
	}

	result->hit = true;
	const float3 hitPos = pos + dir * distance;
	result->hitPos = {hitPos.x, hitPos.y, hitPos.z};
	if constexpr (requires { result->hitNormal; }) {
		if (result->hitType == 3) {
			const auto& normal = CGround::GetNormal(hitPos.x, hitPos.z, false);
			result->hitNormal = {normal.x, normal.y, normal.z};
		}
	}
}

static void NativeTraceRayAllHits(const float3& pos, const float3& dir, float maxLength, const char* type, const Error*& error, TraceRayHit*& hits, uint32_t& count)
{
	traceHitStorage.clear();
	error = nullptr;
	hits = nullptr;
	count = 0;

	if (!IsTraceTypeValid(type)) {
		error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const bool testUnits = (std::strcmp(type, "unit") == 0 || std::strcmp(type, "both") == 0);
	const bool testFeatures = (std::strcmp(type, "feature") == 0 || std::strcmp(type, "both") == 0);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		CollectSnapshotHits(*snap, pos, dir, maxLength, testUnits, testFeatures);
		hits = traceHitStorage.empty() ? nullptr : traceHitStorage.data();
		count = static_cast<uint32_t>(traceHitStorage.size());
		return;
	}

	QuadFieldQuery qfQuery;
	quadField.GetQuadsOnRay(qfQuery, pos, dir, maxLength);

	std::unordered_set<int> testedUnitIDs;
	std::unordered_set<int> testedFeatureIDs;
	std::vector<std::tuple<float, int, int>> foundHits;

	for (const int quadIdx : *qfQuery.quads) {
		const CQuadField::Quad& quad = quadField.GetQuad(quadIdx);

		if (testUnits) {
			for (const CUnit* unit : quad.units) {
				if (!unit->HasCollidableStateBit(CSolidObject::CSTATE_BIT_QUADMAPRAYS))
					continue;
				if (!testedUnitIDs.insert(unit->id).second)
					continue;
				if (!NativeTraceUnitVisible(unit))
					continue;

				CollisionQuery collisionQuery;
				if (!CCollisionHandler::DetectHit(unit, unit->GetTransformMatrix(true), pos, pos + dir * maxLength, &collisionQuery, true))
					continue;

				const float hitLength = collisionQuery.GetHitPosDist(pos, dir);
				if (hitLength <= maxLength)
					foundHits.emplace_back(hitLength, unit->id, 1);
			}
		}

		if (testFeatures) {
			for (const CFeature* feature : quad.features) {
				if (!feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_QUADMAPRAYS))
					continue;
				if (!testedFeatureIDs.insert(feature->id).second)
					continue;
				if (!NativeTraceFeatureVisible(feature))
					continue;

				CollisionQuery collisionQuery;
				if (!CCollisionHandler::DetectHit(feature, feature->GetTransformMatrix(true), pos, pos + dir * maxLength, &collisionQuery, true))
					continue;

				const float hitLength = collisionQuery.GetHitPosDist(pos, dir);
				if (hitLength <= maxLength)
					foundHits.emplace_back(hitLength, feature->id, 2);
			}
		}
	}

	std::stable_sort(foundHits.begin(), foundHits.end(), [](const auto& lhs, const auto& rhs) {
		return std::get<0>(lhs) < std::get<0>(rhs);
	});

	traceHitStorage.reserve(foundHits.size());
	for (const auto& [hitLength, objectID, objectType] : foundHits) {
		traceHitStorage.push_back({
			.hitLength = hitLength,
			.objectID = objectID,
			.objectType = objectType,
		});
	}

	hits = traceHitStorage.empty() ? nullptr : traceHitStorage.data();
	count = static_cast<uint32_t>(traceHitStorage.size());
}

// General ray trace
static void NativeTraceRay(const TraceRayQuery* query, TraceRayResult* result)
{
	bufferPos = 0;

	const Ray& ray = query->ray;
	const float3 origin(ray.origin.x, ray.origin.y, ray.origin.z);
	const float3 dir(ray.direction.x, ray.direction.y, ray.direction.z);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		TraceSnapshot(*snap, origin, dir, ray.length, true, true, true, result);
		return;
	}

	CUnit* hitUnit = nullptr;
	CFeature* hitFeature = nullptr;

	// Determine trace flags
	int traceFlags = 0;
	if (!(ray.flags & TRACE_NO_ENEMY_UNITS)) {
		// Include units by default
	}
	if (ray.flags & TRACE_FEATURES) {
		// Include features
	}

	const float dist = TraceRay::TraceRay(origin, dir, ray.length, traceFlags, ray.allyTeamID, nullptr, hitUnit, hitFeature, nullptr);

	result->error = nullptr;
	result->hit = false;
	result->hitType = 0;
	result->hitID = -1;

	if (hitUnit != nullptr) {
		result->hit = true;
		result->hitType = 1; // Unit
		result->hitID = hitUnit->id;
		const float3 hitPos = origin + (dir * dist);
		result->hitPos.x = hitPos.x;
		result->hitPos.y = hitPos.y;
		result->hitPos.z = hitPos.z;
	} else if (hitFeature != nullptr) {
		result->hit = true;
		result->hitType = 2; // Feature
		result->hitID = hitFeature->id;
		const float3 hitPos = origin + (dir * dist);
		result->hitPos.x = hitPos.x;
		result->hitPos.y = hitPos.y;
		result->hitPos.z = hitPos.z;
	} else if (dist > 0.0f) {
		result->hit = true;
		result->hitType = 3; // Ground
		const float3 hitPos = origin + (dir * dist);
		result->hitPos.x = hitPos.x;
		result->hitPos.y = hitPos.y;
		result->hitPos.z = hitPos.z;

		// Get ground normal
		const float3 normal = CGround::GetNormal(hitPos.x, hitPos.z, SimRenderBridge::RenderSnapshotPtr() == nullptr);
		result->hitNormal.x = normal.x;
		result->hitNormal.y = normal.y;
		result->hitNormal.z = normal.z;
	}
}

// Unit-only trace
static void NativeTraceRayUnits(const TraceRayUnitsQuery* query, TraceRayUnitsResult* result)
{
	bufferPos = 0;

	const Ray& ray = query->ray;
	const float3 origin(ray.origin.x, ray.origin.y, ray.origin.z);
	const float3 dir(ray.direction.x, ray.direction.y, ray.direction.z);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		result->error = nullptr;
		result->hit = false;
		result->hitType = 0;
		result->hitID = -1;
		if (dir == ZeroVector || !(ray.length > 0.0f))
			return;

		// Match TraceRay's iteration and shortening of the segment after each hit.
		static thread_local std::vector<int> quads;
		quadField.CollectQuadsOnRay(quads, origin, dir, ray.length);
		float length = ray.length;
		for (const int quad : quads) {
			for (const auto index : snap->GetQuadUnitIndices(quad)) {
				const auto& unit = snap->units[index];
				if (unit.isInVoid || (unit.collidableState & CSolidObject::CSTATE_BIT_QUADMAPRAYS) == 0 ||
					!WasmUiVisibility::IsUnitInLos(unit))
					continue;

				float distance;
				if (!SimRenderBridge::IntersectSnapshotObject(*snap, unit, origin, dir, origin + dir * length, distance) ||
					distance >= length)
					continue;
				length = distance;
				result->hitID = unit.id;
			}
		}
		if (result->hitID >= 0) {
			result->hit = true;
			result->hitType = 1;
			const float3 hitPos = origin + dir * length;
			result->hitPos = {hitPos.x, hitPos.y, hitPos.z};
		}
		return;
	}

	CUnit* hitUnit = nullptr;
	CFeature* hitFeature = nullptr;

	const int traceFlags = Collision::NOFEATURES | Collision::NOGROUND;
	const float dist = TraceRay::TraceRay(origin, dir, ray.length, traceFlags, ray.allyTeamID, nullptr, hitUnit, hitFeature, nullptr);

	result->error = nullptr;
	result->hit = false;
	result->hitType = 0;
	result->hitID = -1;

	if (hitUnit != nullptr) {
		result->hit = true;
		result->hitType = 1; // Unit
		result->hitID = hitUnit->id;
		const float3 hitPos = origin + (dir * dist);
		result->hitPos.x = hitPos.x;
		result->hitPos.y = hitPos.y;
		result->hitPos.z = hitPos.z;
	}
}

// Feature-only trace
static void NativeTraceRayFeatures(const TraceRayFeaturesQuery* query, TraceRayFeaturesResult* result)
{
	bufferPos = 0;

	const Ray& ray = query->ray;
	const float3 origin(ray.origin.x, ray.origin.y, ray.origin.z);
	const float3 dir(ray.direction.x, ray.direction.y, ray.direction.z);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		TraceSnapshot(*snap, origin, dir, ray.length, false, true, false, result);
		return;
	}

	CUnit* hitUnit = nullptr;
	CFeature* hitFeature = nullptr;

	const int traceFlags = Collision::NOUNITS | Collision::NOGROUND;
	const float dist = TraceRay::TraceRay(origin, dir, ray.length, traceFlags, ray.allyTeamID, nullptr, hitUnit, hitFeature, nullptr);

	result->error = nullptr;
	result->hit = false;
	result->hitType = 0;
	result->hitID = -1;

	if (hitFeature != nullptr) {
		result->hit = true;
		result->hitType = 2; // Feature
		result->hitID = hitFeature->id;
		const float3 hitPos = origin + (dir * dist);
		result->hitPos.x = hitPos.x;
		result->hitPos.y = hitPos.y;
		result->hitPos.z = hitPos.z;
	}
}

static void NativeTraceRayInDirection(const TraceRayInDirectionQuery* query, TraceRayInDirectionResult* result)
{
	bufferPos = 0;

	if (query == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		result->hits = nullptr;
		result->count = 0;
		return;
	}

	const float3 pos(query->pos.x, query->pos.y, query->pos.z);
	const float3 dir(query->dir.x, query->dir.y, query->dir.z);
	const float maxLength = query->options.hasMaxLength ? query->options.maxLength : 999999.0f;

	NativeTraceRayAllHits(pos, dir, maxLength, query->type, result->error, result->hits, result->count);
}

static void NativeTraceRayBetweenPositions(const TraceRayBetweenPositionsQuery* query, TraceRayBetweenPositionsResult* result)
{
	bufferPos = 0;

	if (query == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		result->hits = nullptr;
		result->count = 0;
		return;
	}

	const float3 start(query->start.x, query->start.y, query->start.z);
	const float3 end(query->end.x, query->end.y, query->end.z);
	const auto [dir, length] = (end - start).GetNormalized();

	NativeTraceRayAllHits(start, dir, length, query->type, result->error, result->hits, result->count);
}

// Ground trace between positions
static void NativeTraceRayGroundBetweenPositions(const TraceRayGroundBetweenPositionsQuery* query, TraceRayGroundBetweenPositionsResult* result)
{
	bufferPos = 0;

	result->error = nullptr;
	result->hit = false;
	result->hitLength = -1.0f;
	result->hitPos = {};
	result->hitNormal = {};

	if (query == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const float3 start(query->start.x, query->start.y, query->start.z);
	const float3 end(query->end.x, query->end.y, query->end.z);
	const auto [dir, length] = (end - start).GetNormalized();
	const bool testWater = query->options.hasTestWater ? query->options.testWater : true;
	const float hitLength = CGround::LineGroundWaterCol(start, dir, length, testWater, NativeTraceIsSynced());

	if (hitLength < 0.0f)
		return;

	const float3 hitPos = start + dir * hitLength;
	result->hit = true;
	result->hitLength = hitLength;
	result->hitPos.x = hitPos.x;
	result->hitPos.y = hitPos.y;
	result->hitPos.z = hitPos.z;

	const float3 normal = CGround::GetNormal(hitPos.x, hitPos.z, SimRenderBridge::RenderSnapshotPtr() == nullptr);
	result->hitNormal.x = normal.x;
	result->hitNormal.y = normal.y;
	result->hitNormal.z = normal.z;
}

// Ground trace in direction
static void NativeTraceRayGroundInDirection(const TraceRayGroundInDirectionQuery* query, TraceRayGroundInDirectionResult* result)
{
	bufferPos = 0;

	result->error = nullptr;
	result->hit = false;
	result->hitLength = -1.0f;
	result->hitPos = {};
	result->hitNormal = {};

	if (query == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const float3 vStart(query->start.x, query->start.y, query->start.z);
	const float3 vDir = float3(query->dir.x, query->dir.y, query->dir.z).SafeNormalize();
	const float maxLength = query->options.hasLength ? query->options.length : 999999.0f;
	const bool testWater = query->options.hasTestWater ? query->options.testWater : true;
	const float hitLength = CGround::LineGroundWaterCol(vStart, vDir, maxLength, testWater, NativeTraceIsSynced());

	if (hitLength < 0.0f)
		return;

	const float3 hitPos = vStart + (vDir * hitLength);
	result->hit = true;
	result->hitLength = hitLength;
	result->hitPos.x = hitPos.x;
	result->hitPos.y = hitPos.y;
	result->hitPos.z = hitPos.z;

	const float3 normal = CGround::GetNormal(hitPos.x, hitPos.z, SimRenderBridge::RenderSnapshotPtr() == nullptr);
	result->hitNormal.x = normal.x;
	result->hitNormal.y = normal.y;
	result->hitNormal.z = normal.z;
}

} // namespace

const TracingApi TRACING_API = {
	.TraceRay = NativeTraceRay,
	.TraceRayUnits = NativeTraceRayUnits,
	.TraceRayFeatures = NativeTraceRayFeatures,
	.TraceRayInDirection = NativeTraceRayInDirection,
	.TraceRayBetweenPositions = NativeTraceRayBetweenPositions,
	.TraceRayGroundBetweenPositions = NativeTraceRayGroundBetweenPositions,
	.TraceRayGroundInDirection = NativeTraceRayGroundInDirection,
};
