/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"

#include "UnitsQuery.h"
#include "System/SimRenderBridge.h"
#include "NativeInterface/ResultStorage.h"

#include "NativeInterface/WasmUiVisibility.h"

#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitDefHandler.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/QuadField.h"
#include "Game/GameHelper.h"
#include "System/float3.h"
#include "Rendering/Units/UnitDrawer.h"

#include <algorithm>
#include <limits>
#include <utility>
#include <vector>

namespace {

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Unit system not ready" };
static const Error INVALID_UNIT_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid unit ID" };
static const Error INVALID_TEAM_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid team ID" };
static const Error INVALID_ALLYTEAM_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid ally team ID" };
static const Error INVALID_DEFS_ERROR = { .code = native_error::InvalidArgument, .message = "Unit definition IDs are required" };
static const Error RESULT_BUFFER_ERROR = { .code = native_error::BufferOverflow, .message = "Unit query result buffer allocation failed" };

static thread_local NativeResultStorage resultStorage;

template <typename T>
static T* AllocateResult(size_t count, const Error*& error)
{
	T* result = resultStorage.Allocate<T>(count);
	if (count != 0 && result == nullptr)
		error = &RESULT_BUFFER_ERROR;
	return result;
}

// Helper: check if ready
static bool IsReady()
{
	return (gs != nullptr);
}

// Helper: check if unit matches filter
static bool UnitMatchesFilter(const CUnit* unit, const UnitFilterParams& filter)
{
	if (unit == nullptr) return false;

	switch (filter.filter) {
		case UNIT_FILTER_ALL:
			return true;
		case UNIT_FILTER_TEAM:
			return unit->team == filter.teamID;
		case UNIT_FILTER_ALLYTEAM:
			return teamHandler.AllyTeam(unit->team) == filter.allyTeamID;
		default:
			return true;
	}
}

// Lua's allegiance (LuaUtils): a team id, or all (-1), my (-2), ally (-3) and enemy (-4) units of
// the reading module's perspective. A synced module reads as no team (-1).
static bool UnitMatchesAllegiance(const CUnit* unit, int32_t allegiance)
{
	if (unit == nullptr)
		return false;
	if (allegiance >= 0)
		return unit->team == allegiance;
	switch (allegiance) {
		case -2: return unit->team == WasmUiVisibility::ReadTeam();
		case -3: return unit->allyteam == WasmUiVisibility::ReadAllyTeam();
		case -4: return unit->allyteam != WasmUiVisibility::ReadAllyTeam();
		default: return true;
	}
}

static bool UnitInPlanes(const CUnit* unit, const PlanesQuery& planes)
{
	if (unit == nullptr)
		return false;

	for (uint32_t i = 0; i < planes.planeCount && i < 6; ++i) {
		const Float4& plane = planes.planes[i];
		const float distance = (unit->pos.x * plane.x) +
			(unit->pos.y * plane.y) +
			(unit->pos.z * plane.z) + plane.w;
		if ((distance - unit->radius) > 0.0f)
			return false;
	}

	return true;
}

static bool SnapMatchesAllegiance(const SimRenderBridge::UnitSnap& u, int32_t allegiance)
{
	if (allegiance >= 0)
		return u.team == allegiance;
	switch (allegiance) {
		case -2: return u.team == WasmUiVisibility::ReadTeam();
		case -3: return u.allyTeam == WasmUiVisibility::ReadAllyTeam();
		case -4: return u.allyTeam != WasmUiVisibility::ReadAllyTeam();
		default: return true;
	}
}

static bool SnapInPlanes(const SimRenderBridge::UnitSnap& u, const float3& pos, const PlanesQuery& planes)
{
	for (uint32_t i = 0; i < planes.planeCount && i < 6; ++i) {
		const Float4& plane = planes.planes[i];
		const float distance = (pos.x * plane.x) + (pos.y * plane.y) + (pos.z * plane.z) + plane.w;
		if ((distance - u.radius) > 0.0f)
			return false;
	}
	return true;
}

// Validation
static void NativeValidUnitID(const ValidUnitIDQuery* query, ValidUnitIDResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->valid = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		result->valid = (WasmUiVisibility::FindUnitSnap(*snap, query->unitID,
			WasmUiVisibility::UnitAccess::Visible, true) != nullptr);
		return;
	}
	result->valid = (WasmUiVisibility::FindUnit(query->unitID,
		WasmUiVisibility::UnitAccess::Visible) != nullptr);
}

// Get all units
static void NativeGetAllUnits(const GetAllUnitsQuery* query, GetAllUnitsResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		int32_t* units = AllocateResult<int32_t>(snap->units.size(), result->error);
		if (result->error != nullptr)
			return;
		uint32_t count = 0;
		for (const auto& u : snap->units) {
			// The active list retains units while their death animation runs.
			if (WasmUiVisibility::UnitPasses(u, WasmUiVisibility::UnitAccess::Visible))
				units[count++] = u.id;
		}
		result->units = (count == 0) ? nullptr : units;
		result->count = count;
		return;
	}
	const auto& activeUnits = unitHandler.GetActiveUnits();
	int32_t* units = AllocateResult<int32_t>(activeUnits.size(), result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	// each unit's id line loaded a few units ahead (the units lie a page apart)
	constexpr std::size_t ahead = 8;
	for (std::size_t i = 0; i < activeUnits.size(); ++i) {
		if (i + ahead < activeUnits.size() && activeUnits[i + ahead] != nullptr)
			__builtin_prefetch(&activeUnits[i + ahead]->id);
		const CUnit* unit = activeUnits[i];
		if (unit != nullptr && WasmUiVisibility::UnitPasses(unit,
			WasmUiVisibility::UnitAccess::Visible))
			units[count++] = unit->id;
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

// Get units by team
static void NativeGetTeamUnits(const GetTeamUnitsQuery* query, GetTeamUnitsResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidTeam(query->teamID)) {
		result->error = &INVALID_TEAM_ERROR;
		return;
	}

	const bool allied = !WasmUiVisibility::Active() ||
		(WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(query->teamID, WasmUiVisibility::ReadTeam()));
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto& idxs = snap->GetTeamUnitIndices(query->teamID);
		int32_t* units = AllocateResult<int32_t>(idxs.size(), result->error);
		if (result->error != nullptr)
			return;
		uint32_t count = 0;
		// Team membership lasts until deletion, including the unit's death animation.
		for (std::uint32_t idx : idxs) {
			const auto& u = snap->units[idx];
			if (allied || WasmUiVisibility::IsUnitVisible(u))
				units[count++] = u.id;
		}
		result->units = (count == 0) ? nullptr : units;
		result->count = count;
		return;
	}
	const auto& teamUnits = unitHandler.GetUnitsByTeam(query->teamID);
	int32_t* units = AllocateResult<int32_t>(teamUnits.size(), result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	for (const CUnit* unit : teamUnits) {
		if (unit != nullptr && (allied || WasmUiVisibility::IsUnitVisible(unit)))
			units[count++] = unit->id;
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

static void NativeGetTeamUnitsSorted(const GetTeamUnitsSortedQuery* query, GetTeamUnitsSortedResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->groups = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidTeam(query->teamID)) {
		result->error = &INVALID_TEAM_ERROR;
		return;
	}
	const bool allied = !WasmUiVisibility::Active() ||
		(WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(query->teamID, WasmUiVisibility::ReadTeam()));

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		std::unordered_map<int32_t, std::vector<int32_t>> byDef;
		size_t totalUnitCount = 0;
		for (std::uint32_t idx : snap->GetTeamUnitIndices(query->teamID)) {
			const auto& u = snap->units[idx];
			if (!allied && !WasmUiVisibility::IsUnitVisible(u))
				continue;
			const UnitDef* eff = WasmUiVisibility::EffectiveUnitDef(u);
			const int32_t defId = (eff != nullptr) ? eff->id : u.unitDefId;
			byDef[defId].push_back(u.id);
			++totalUnitCount;
		}
		const size_t groupCount = byDef.size();
		if (groupCount == 0)
			return;
		if (!resultStorage.ReserveAdditional(groupCount * sizeof(TeamUnitsByDef) + totalUnitCount * sizeof(int32_t) + alignof(std::max_align_t))) {
			result->error = &RESULT_BUFFER_ERROR;
			return;
		}
		TeamUnitsByDef* groups = AllocateResult<TeamUnitsByDef>(groupCount, result->error);
		if (result->error != nullptr)
			return;
		uint32_t groupIndex = 0;
		for (const auto& [defId, vec] : byDef) {
			int32_t* arr = AllocateResult<int32_t>(vec.size(), result->error);
			if (result->error != nullptr)
				return;
			for (size_t i = 0; i < vec.size(); ++i)
				arr[i] = vec[i];
			groups[groupIndex++] = { .unitDefID = defId, .units = arr, .count = static_cast<uint32_t>(vec.size()) };
		}
		result->groups = groups;
		result->count = static_cast<uint32_t>(groupCount);
		return;
	}

	size_t groupCount = 0;
	size_t totalUnitCount = 0;
	for (unsigned int i = 0, n = unitDefHandler->NumUnitDefs(); i < n; ++i) {
		const int unitDefID = i + 1;
		const auto& unitsByDef = unitHandler.GetUnitsByTeamAndDef(query->teamID, unitDefID);
		if (unitsByDef.empty())
			continue;

		size_t visibleCount = 0;
		for (const CUnit* unit : unitsByDef) {
			if (!allied && !WasmUiVisibility::IsUnitVisible(unit))
				continue;
			++visibleCount;
		}
		if (visibleCount == 0)
			continue;

		++groupCount;
		if (visibleCount > std::numeric_limits<size_t>::max() - totalUnitCount) {
			result->error = &RESULT_BUFFER_ERROR;
			return;
		}
		totalUnitCount += visibleCount;
	}

	if (totalUnitCount > std::numeric_limits<size_t>::max() / sizeof(int32_t) ||
		groupCount > (std::numeric_limits<size_t>::max() - totalUnitCount * sizeof(int32_t) - alignof(std::max_align_t)) / sizeof(TeamUnitsByDef) ||
		!resultStorage.ReserveAdditional(groupCount * sizeof(TeamUnitsByDef) + totalUnitCount * sizeof(int32_t) + alignof(std::max_align_t))) {
		result->error = &RESULT_BUFFER_ERROR;
		return;
	}
	TeamUnitsByDef* groups = AllocateResult<TeamUnitsByDef>(groupCount, result->error);
	if (result->error != nullptr)
		return;
	uint32_t groupIndex = 0;
	for (unsigned int i = 0, n = unitDefHandler->NumUnitDefs(); i < n; ++i) {
		const int unitDefID = i + 1;
		const auto& unitsByDef = unitHandler.GetUnitsByTeamAndDef(query->teamID, unitDefID);
		if (unitsByDef.empty())
			continue;

		size_t visibleCount = 0;
		for (const CUnit* unit : unitsByDef) {
			if (!allied && !WasmUiVisibility::IsUnitVisible(unit))
				continue;
			++visibleCount;
		}
		if (visibleCount == 0)
			continue;

		int32_t* units = AllocateResult<int32_t>(visibleCount, result->error);
		if (result->error != nullptr)
			return;
		size_t unitIndex = 0;
		for (const CUnit* unit : unitsByDef) {
			if (!allied && !WasmUiVisibility::IsUnitVisible(unit))
				continue;
			units[unitIndex++] = unit->id;
		}
		groups[groupIndex++] = {
			.unitDefID = unitDefID,
			.units = units,
			.count = static_cast<uint32_t>(visibleCount),
		};
	}

	result->groups = (groupCount == 0) ? nullptr : groups;
	result->count = static_cast<uint32_t>(groupCount);
}

static void NativeGetTeamUnitsCounts(const GetTeamUnitsCountsQuery* query, GetTeamUnitsCountsResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->counts = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidTeam(query->teamID)) {
		result->error = &INVALID_TEAM_ERROR;
		return;
	}
	const bool allied = !WasmUiVisibility::Active() ||
		(WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(query->teamID, WasmUiVisibility::ReadTeam()));

	// Count units by def
	std::unordered_map<int32_t, uint32_t> defCounts;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (std::uint32_t idx : snap->GetTeamUnitIndices(query->teamID)) {
			const auto& u = snap->units[idx];
			if (allied || WasmUiVisibility::IsUnitVisible(u)) {
				const UnitDef* eff = WasmUiVisibility::EffectiveUnitDef(u);
				defCounts[(eff != nullptr) ? eff->id : u.unitDefId]++;
			}
		}
	} else {
		for (const CUnit* unit : unitHandler.GetUnitsByTeam(query->teamID)) {
			if (unit != nullptr && (allied || WasmUiVisibility::IsUnitVisible(unit))) {
				defCounts[unit->unitDef->id]++;
			}
		}
	}

	UnitDefCount* counts = AllocateResult<UnitDefCount>(defCounts.size(), result->error);
	if (result->error != nullptr)
		return;
	size_t count = 0;
	for (const auto& [defID, defCount] : defCounts)
		counts[count++] = { .unitDefID = defID, .count = defCount };

	result->counts = (count == 0) ? nullptr : counts;
	result->count = static_cast<uint32_t>(count);
}

static void NativeGetTeamUnitsByDefs(const GetTeamUnitsByDefsQuery* query, GetTeamUnitsByDefsResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidTeam(query->teamID)) {
		result->error = &INVALID_TEAM_ERROR;
		return;
	}
	const bool allied = !WasmUiVisibility::Active() ||
		(WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(query->teamID, WasmUiVisibility::ReadTeam()));

	if (query->defCount != 0 && query->unitDefIDs == nullptr) {
		result->error = &INVALID_DEFS_ERROR;
		return;
	}
	std::vector<int32_t> requestedDefs;
	if (query->defCount != 0)
		requestedDefs.assign(query->unitDefIDs, query->unitDefIDs + query->defCount);
	std::sort(requestedDefs.begin(), requestedDefs.end());
	requestedDefs.erase(std::unique(requestedDefs.begin(), requestedDefs.end()), requestedDefs.end());

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto& idxs = snap->GetTeamUnitIndices(query->teamID);
		std::vector<int32_t> out;
		for (const int32_t unitDefID : requestedDefs) {
			for (std::uint32_t idx : idxs) {
				const auto& u = snap->units[idx];
				if (!allied && !WasmUiVisibility::IsUnitVisible(u))
					continue;
				const UnitDef* eff = WasmUiVisibility::EffectiveUnitDef(u);
				const int32_t defId = (eff != nullptr) ? eff->id : u.unitDefId;
				if (defId == unitDefID)
					out.push_back(u.id);
			}
		}
		int32_t* units = AllocateResult<int32_t>(out.size(), result->error);
		if (result->error != nullptr)
			return;
		for (size_t i = 0; i < out.size(); ++i)
			units[i] = out[i];
		result->units = out.empty() ? nullptr : units;
		result->count = static_cast<uint32_t>(out.size());
		return;
	}

	const auto& teamUnits = unitHandler.GetUnitsByTeam(query->teamID);
	size_t matchingCount = 0;
	for (const int32_t unitDefID : requestedDefs) {
		for (const CUnit* unit : teamUnits) {
			if (unit != nullptr && (allied || WasmUiVisibility::IsUnitVisible(unit)) &&
				unit->unitDef->id == unitDefID) {
				++matchingCount;
			}
		}
	}

	int32_t* units = AllocateResult<int32_t>(matchingCount, result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	for (const int32_t unitDefID : requestedDefs) {
		for (const CUnit* unit : teamUnits) {
			if (unit != nullptr && (allied || WasmUiVisibility::IsUnitVisible(unit)) &&
				unit->unitDef->id == unitDefID) {
				units[count++] = unit->id;
			}
		}
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

static void NativeGetTeamUnitDefCount(const GetTeamUnitDefCountQuery* query, GetTeamUnitDefCountResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidTeam(query->teamID)) {
		result->error = &INVALID_TEAM_ERROR;
		return;
	}
	const bool allied = !WasmUiVisibility::Active() ||
		(WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(query->teamID, WasmUiVisibility::ReadTeam()));

	uint32_t count = 0;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (std::uint32_t idx : snap->GetTeamUnitIndices(query->teamID)) {
			const auto& u = snap->units[idx];
			if (allied || WasmUiVisibility::IsUnitTyped(u)) {
				const UnitDef* eff = WasmUiVisibility::EffectiveUnitDef(u);
				const int32_t defId = (eff != nullptr) ? eff->id : u.unitDefId;
				if (defId == query->unitDefID)
					count++;
			}
		}
		result->count = count;
		return;
	}
	for (const CUnit* unit : unitHandler.GetUnitsByTeam(query->teamID)) {
		if (unit != nullptr && (allied || WasmUiVisibility::IsUnitTyped(unit)) &&
			unit->unitDef->id == query->unitDefID) {
			count++;
		}
	}

	result->count = count;
}

static void NativeGetTeamUnitCount(const GetTeamUnitCountQuery* query, GetTeamUnitCountResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidTeam(query->teamID)) {
		result->error = &INVALID_TEAM_ERROR;
		return;
	}
	const bool allied = !WasmUiVisibility::Active() ||
		(WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(query->teamID, WasmUiVisibility::ReadTeam()));

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		uint32_t count = 0;
		for (std::uint32_t idx : snap->GetTeamUnitIndices(query->teamID)) {
			const auto& u = snap->units[idx];
			if (allied || WasmUiVisibility::IsUnitVisible(u))
				count++;
		}
		result->count = count;
		return;
	}
	result->count = allied ? unitHandler.NumUnitsByTeam(query->teamID) : std::count_if(
		unitHandler.GetUnitsByTeam(query->teamID).begin(),
		unitHandler.GetUnitsByTeam(query->teamID).end(), [](const CUnit* unit) {
			return WasmUiVisibility::IsUnitVisible(unit);
		});
}

// Spatial queries
static void NativeGetUnitsInRectangle(const GetUnitsInRectangleQuery* query, GetUnitsInRectangleResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const float3 mins(query->xmin, 0.0f, query->zmin);
	const float3 maxs(query->xmax, 0.0f, query->zmax);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const float pad = std::max(64.0f, snap->baseRadarErrorSize * 2.0f);
		std::vector<int32_t> hits;
		snap->ForEachUnitInBox(mins.x - pad, mins.z - pad, maxs.x + pad, maxs.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
			if (u.isDead || !SnapMatchesAllegiance(u, query->allegiance) ||
				!WasmUiVisibility::UnitPasses(u, WasmUiVisibility::UnitAccess::Visible))
				return;
			const float3 pos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
			if (pos.x >= mins.x && pos.x <= maxs.x && pos.z >= mins.z && pos.z <= maxs.z)
				hits.push_back(u.id);
		});
		int32_t* units = AllocateResult<int32_t>(hits.size(), result->error);
		if (result->error != nullptr)
			return;
		for (size_t i = 0; i < hits.size(); ++i)
			units[i] = hits[i];
		result->units = hits.empty() ? nullptr : units;
		result->count = static_cast<uint32_t>(hits.size());
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetUnitsExact(qfq, mins, maxs);
	const size_t capacity = (qfq.units == nullptr) ? 0 : qfq.units->size();
	int32_t* units = AllocateResult<int32_t>(capacity, result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	if (qfq.units != nullptr) {
		for (const CUnit* unit : *(qfq.units)) {
			if (UnitMatchesAllegiance(unit, query->allegiance) &&
				WasmUiVisibility::UnitPasses(unit, WasmUiVisibility::UnitAccess::Visible))
				units[count++] = unit->id;
		}
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

static void NativeGetUnitsInBox(const GetUnitsInBoxQuery* query, GetUnitsInBoxResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const float3 mins(query->xmin, query->ymin, query->zmin);
	const float3 maxs(query->xmax, query->ymax, query->zmax);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const float pad = std::max(64.0f, snap->baseRadarErrorSize * 2.0f);
		std::vector<int32_t> hits;
		snap->ForEachUnitInBox(mins.x - pad, mins.z - pad, maxs.x + pad, maxs.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
			if (u.isDead || !SnapMatchesAllegiance(u, query->allegiance) ||
				!WasmUiVisibility::UnitPasses(u, WasmUiVisibility::UnitAccess::Visible))
				return;
			const float3 pos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
			if (pos.x >= mins.x && pos.x <= maxs.x &&
				pos.y >= mins.y && pos.y <= maxs.y &&
				pos.z >= mins.z && pos.z <= maxs.z)
				hits.push_back(u.id);
		});
		int32_t* units = AllocateResult<int32_t>(hits.size(), result->error);
		if (result->error != nullptr)
			return;
		for (size_t i = 0; i < hits.size(); ++i)
			units[i] = hits[i];
		result->units = hits.empty() ? nullptr : units;
		result->count = static_cast<uint32_t>(hits.size());
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetUnitsExact(qfq, mins, maxs);
	const size_t capacity = (qfq.units == nullptr) ? 0 : qfq.units->size();
	int32_t* units = AllocateResult<int32_t>(capacity, result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	if (qfq.units != nullptr) {
		for (const CUnit* unit : *(qfq.units)) {
			if (UnitMatchesAllegiance(unit, query->allegiance) &&
				WasmUiVisibility::UnitPasses(unit, WasmUiVisibility::UnitAccess::Visible)) {
				const float3& pos = unit->pos;
				if (pos.x >= mins.x && pos.x <= maxs.x &&
					pos.y >= mins.y && pos.y <= maxs.y &&
					pos.z >= mins.z && pos.z <= maxs.z)
					units[count++] = unit->id;
			}
		}
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

static void NativeGetUnitsInPlanes(const GetUnitsInPlanesQuery* query, GetUnitsInPlanesResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		int32_t* units = AllocateResult<int32_t>(snap->units.size(), result->error);
		if (result->error != nullptr)
			return;
		uint32_t count = 0;
		for (const auto& u : snap->units) {
			if (u.isDead || !SnapMatchesAllegiance(u, query->allegiance) ||
				!WasmUiVisibility::UnitPasses(u, WasmUiVisibility::UnitAccess::Visible))
				continue;
			const float3 pos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
			if (SnapInPlanes(u, pos, query->planes))
				units[count++] = u.id;
		}
		result->units = (count == 0) ? nullptr : units;
		result->count = count;
		return;
	}

	const auto& activeUnits = unitHandler.GetActiveUnits();
	int32_t* units = AllocateResult<int32_t>(activeUnits.size(), result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	for (const CUnit* unit : activeUnits) {
		if (UnitMatchesAllegiance(unit, query->allegiance) &&
			WasmUiVisibility::UnitPasses(unit, WasmUiVisibility::UnitAccess::Visible) &&
			UnitInPlanes(unit, query->planes))
			units[count++] = unit->id;
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

static void NativeGetUnitsInSphere(const GetUnitsInSphereQuery* query, GetUnitsInSphereResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const float3 center(query->x, query->y, query->z);
	const float radiusSq = query->radius * query->radius;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		std::vector<int32_t> hits;
		if (WasmUiVisibility::Active() && !WasmUiVisibility::FullRead()) {
			const float pad = query->radius + std::max(64.0f, snap->baseRadarErrorSize * 2.0f);
			snap->ForEachUnitInBox(center.x - pad, center.z - pad, center.x + pad, center.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
				if (!SnapMatchesAllegiance(u, query->allegiance) ||
					!WasmUiVisibility::UnitPasses(u, WasmUiVisibility::UnitAccess::Visible))
					return;
				const float3 pos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
				if (pos.SqDistance(center) <= radiusSq)
					hits.push_back(u.id);
			});
		} else {
			static thread_local std::vector<int> quads;
			static thread_local std::vector<std::uint8_t> seen;
			quadField.CollectQuads(quads, center, query->radius);
			seen.assign(snap->units.size(), 0);
			for (const int quad : quads) {
				for (const auto index : snap->GetQuadUnitIndices(quad)) {
					if (std::exchange(seen[index], 1) != 0)
						continue;
					const auto& unit = snap->units[index];
					const float distSq = unit.pos.SqDistance(center);
					const float reach = query->radius + unit.radius;
					if (distSq < reach * reach && distSq <= radiusSq && SnapMatchesAllegiance(unit, query->allegiance))
						hits.push_back(unit.id);
				}
			}
		}
		int32_t* units = AllocateResult<int32_t>(hits.size(), result->error);
		if (result->error != nullptr)
			return;
		for (size_t i = 0; i < hits.size(); ++i)
			units[i] = hits[i];
		result->units = hits.empty() ? nullptr : units;
		result->count = static_cast<uint32_t>(hits.size());
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetUnitsExact(qfq, center, query->radius);
	const size_t capacity = (qfq.units == nullptr) ? 0 : qfq.units->size();
	int32_t* units = AllocateResult<int32_t>(capacity, result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	if (qfq.units != nullptr) {
		for (const CUnit* unit : *(qfq.units)) {
			if (UnitMatchesAllegiance(unit, query->allegiance) &&
				WasmUiVisibility::UnitPasses(unit, WasmUiVisibility::UnitAccess::Visible)) {
				const float distSq = unit->pos.SqDistance(center);
				if (distSq <= radiusSq)
					units[count++] = unit->id;
			}
		}
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

static void NativeGetUnitsInCylinder(const GetUnitsInCylinderQuery* query, GetUnitsInCylinderResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const float3 center(query->x, 0.0f, query->z);
	const float radiusSq = query->radius * query->radius;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const float pad = query->radius + std::max(64.0f, snap->baseRadarErrorSize * 2.0f);
		std::vector<int32_t> hits;
		snap->ForEachUnitInBox(center.x - pad, center.z - pad, center.x + pad, center.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
			if (u.isDead || !SnapMatchesAllegiance(u, query->allegiance) ||
				!WasmUiVisibility::UnitPasses(u, WasmUiVisibility::UnitAccess::Visible))
				return;
			const float3 pos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
			const float dx = pos.x - center.x;
			const float dz = pos.z - center.z;
			if (dx * dx + dz * dz <= radiusSq)
				hits.push_back(u.id);
		});
		int32_t* units = AllocateResult<int32_t>(hits.size(), result->error);
		if (result->error != nullptr)
			return;
		for (size_t i = 0; i < hits.size(); ++i)
			units[i] = hits[i];
		result->units = hits.empty() ? nullptr : units;
		result->count = static_cast<uint32_t>(hits.size());
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetUnitsExact(qfq, center, query->radius, false); // 2D, like Lua
	const size_t capacity = (qfq.units == nullptr) ? 0 : qfq.units->size();
	int32_t* units = AllocateResult<int32_t>(capacity, result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	if (qfq.units != nullptr) {
		for (const CUnit* unit : *(qfq.units)) {
			if (UnitMatchesAllegiance(unit, query->allegiance) &&
				WasmUiVisibility::UnitPasses(unit, WasmUiVisibility::UnitAccess::Visible)) {
				const float3& pos = unit->pos;
				const float dx = pos.x - center.x;
				const float dz = pos.z - center.z;
				const float distXZSq = dx * dx + dz * dz;

				if (distXZSq <= radiusSq)
					units[count++] = unit->id;
			}
		}
	}

	result->units = (count == 0) ? nullptr : units;
	result->count = count;
}

// Centroid calculations
static void NativeGetUnitArrayCentroid(const GetUnitArrayCentroidQuery* query, GetUnitArrayCentroidResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->centroid.x = 0.0f;
	result->centroid.y = 0.0f;
	result->centroid.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (query->count == 0 || query->unitIDs == nullptr) {
		return;
	}

	float3 centroid(0.0f, 0.0f, 0.0f);
	uint32_t validCount = 0;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (uint32_t i = 0; i < query->count; i++) {
			const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitIDs[i], WasmUiVisibility::UnitAccess::Visible);
			if (u != nullptr) {
				centroid += u->midPos + WasmUiVisibility::EffectiveUnitErrorVector(*u, *snap);
				validCount++;
			}
		}
	} else {
		for (uint32_t i = 0; i < query->count; i++) {
			const CUnit* unit = WasmUiVisibility::FindUnit(query->unitIDs[i], WasmUiVisibility::UnitAccess::Visible);
			if (unit != nullptr) {
				centroid += unit->midPos;
				validCount++;
			}
		}
	}

	if (validCount > 0) {
		centroid /= static_cast<float>(validCount);
	}

	result->centroid.x = centroid.x;
	result->centroid.y = centroid.y;
	result->centroid.z = centroid.z;
}

static void NativeGetUnitMapCentroid(const GetUnitMapCentroidQuery* query, GetUnitMapCentroidResult* result)
{
	// Native inputs represent both Lua map keys and array values as an ID list.
	GetUnitArrayCentroidQuery q = { .unitIDs = query->unitIDs, .count = query->count };
	GetUnitArrayCentroidResult r;
	NativeGetUnitArrayCentroid(&q, &r);
	result->error = r.error;
	result->centroid = r.centroid;
}

// Nearest unit
static void NativeGetUnitNearestAlly(const GetUnitNearestAllyQuery* query, GetUnitNearestAllyResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->unitID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* unit = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Ally);
		if (unit == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		const float maxDistSq = query->range * query->range;
		float bestSq = maxDistSq;
		int32_t bestId = -1;
		const float pad = query->range + 64.0f;
		snap->ForEachUnitInBox(unit->pos.x - pad, unit->pos.z - pad, unit->pos.x + pad, unit->pos.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
			if (u.isDead || u.id == unit->id || !teamHandler.Ally(unit->allyTeam, u.allyTeam))
				return;
			if (!WasmUiVisibility::IsUnitVisible(u))
				return;
			const float dSq = unit->pos.SqDistance(u.pos);
			if (dSq < bestSq) { bestSq = dSq; bestId = u.id; }
		});
		result->unitID = bestId;
		return;
	}

	const CUnit* unit = WasmUiVisibility::FindUnit(query->unitID, WasmUiVisibility::UnitAccess::Ally);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CUnit* target = CGameHelper::GetClosestFriendlyUnit(unit, unit->pos, query->range, unit->allyteam);
	if (target != nullptr && WasmUiVisibility::IsUnitVisible(target)) {
		result->unitID = target->id;
	}
}

static void NativeGetUnitNearestEnemy(const GetUnitNearestEnemyQuery* query, GetUnitNearestEnemyResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->unitID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* unit = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Ally);
		if (unit == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		const float maxDistSq = query->range * query->range;
		float bestSq = maxDistSq;
		int32_t bestId = -1;
		const float pad = query->range + std::max(64.0f, snap->baseRadarErrorSize * 2.0f);
		snap->ForEachUnitInBox(unit->pos.x - pad, unit->pos.z - pad, unit->pos.x + pad, unit->pos.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
			if (u.isDead || u.id == unit->id || teamHandler.Ally(unit->allyTeam, u.allyTeam))
				return;
			if (!WasmUiVisibility::IsUnitVisible(u))
				return;
			if (query->options.useLOS && !(u.inLosMask.Contains(unit->allyTeam) || u.inRadarMask.Contains(unit->allyTeam)))
				return;
			const float3 upos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
			const float dSq = query->options.sphereDistTest
				? unit->pos.SqDistance(upos)
				: unit->pos.SqDistance2D(upos);
			if (dSq < bestSq) { bestSq = dSq; bestId = u.id; }
		});
		result->unitID = bestId;
		return;
	}

	const CUnit* unit = WasmUiVisibility::FindUnit(query->unitID, WasmUiVisibility::UnitAccess::Ally);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CUnit* target = query->options.useLOS
		? CGameHelper::GetClosestEnemyUnit(unit, unit->pos, query->range, unit->allyteam)
		: CGameHelper::GetClosestEnemyUnitNoLosTest(unit, unit->pos, query->range, unit->allyteam, query->options.sphereDistTest, query->options.checkSightDist);
	if (target != nullptr && WasmUiVisibility::IsUnitVisible(target)) {
		result->unitID = target->id;
	}
}

static void NativeGetClosestEnemyUnit(const GetClosestEnemyUnitQuery* query, GetClosestEnemyUnitResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->unitID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!teamHandler.IsValidAllyTeam(query->allyTeamID)) {
		result->error = &INVALID_ALLYTEAM_ERROR;
		return;
	}
	if (!WasmUiVisibility::IsLosPerspectiveAllowed(query->allyTeamID)) {
		result->error = &INVALID_ALLYTEAM_ERROR;
		return;
	}

	const float3 pos(query->pos.x, query->pos.y, query->pos.z);
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const float maxDistSq = query->range * query->range;
		float bestSq = maxDistSq;
		int32_t bestId = -1;
		const float pad = query->range + std::max(64.0f, snap->baseRadarErrorSize * 2.0f);
		snap->ForEachUnitInBox(pos.x - pad, pos.z - pad, pos.x + pad, pos.z + pad, [&](const SimRenderBridge::UnitSnap& u) {
			if (u.isDead || teamHandler.Ally(query->allyTeamID, u.allyTeam))
				return;
			if (!WasmUiVisibility::IsUnitVisible(u))
				return;
			if (query->options.useLOS && !(u.inLosMask.Contains(query->allyTeamID) || u.inRadarMask.Contains(query->allyTeamID)))
				return;
			const float3 upos = u.pos + WasmUiVisibility::EffectiveUnitErrorVector(u, *snap);
			const float dSq = query->options.sphereDistTest
				? pos.SqDistance(upos)
				: pos.SqDistance2D(upos);
			if (dSq < bestSq) { bestSq = dSq; bestId = u.id; }
		});
		result->unitID = bestId;
		return;
	}
	const CUnit* unit =
		query->options.useLOS
			? CGameHelper::GetClosestEnemyUnit(nullptr, pos, query->range, query->allyTeamID)
			: CGameHelper::GetClosestEnemyUnitNoLosTest(nullptr, pos, query->range, query->allyTeamID, query->options.sphereDistTest, query->options.checkSightDist);

	if (unit != nullptr && WasmUiVisibility::IsUnitVisible(unit))
		result->unitID = unit->id;
}

// Separation
static void NativeGetUnitSeparation(const GetUnitSeparationQuery* query, GetUnitSeparationResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->separation = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* unit1 = WasmUiVisibility::FindUnitSnap(*snap, query->unitID1, WasmUiVisibility::UnitAccess::InLos);
		const auto* unit2 = WasmUiVisibility::FindUnitSnap(*snap, query->unitID2, WasmUiVisibility::UnitAccess::InLos);
		if (unit1 == nullptr || unit2 == nullptr) {
			result->error = &INVALID_UNIT_ERROR;
			return;
		}
		if (query->options.positional) {
			result->separation = unit1->pos.distance(unit2->pos);
		} else {
			result->separation = std::max(0.0f, unit1->pos.distance(unit2->pos) - (unit1->radius + unit2->radius));
		}
		return;
	}

	const CUnit* unit1 = WasmUiVisibility::FindUnit(query->unitID1, WasmUiVisibility::UnitAccess::Visible);
	const CUnit* unit2 = WasmUiVisibility::FindUnit(query->unitID2, WasmUiVisibility::UnitAccess::Visible);

	if (unit1 == nullptr || unit2 == nullptr ||
		!WasmUiVisibility::IsUnitInLos(unit1) || !WasmUiVisibility::IsUnitInLos(unit2)) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	if (query->options.positional) {
		result->separation = unit1->pos.distance(unit2->pos);
	} else {
		// Collision volume based distance
		const float radSum = unit1->radius + unit2->radius;
		const float dist = unit1->pos.distance(unit2->pos);
		result->separation = std::max(0.0f, dist - radSum);
	}
}

static void NativeGetRenderUnits(const GetRenderUnitsQuery* query, GetRenderUnitsResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady() || unitDrawer == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		int32_t* units = AllocateResult<int32_t>(snap->units.size(), result->error);
		if (result->error != nullptr)
			return;
		uint32_t count = 0;
		for (const auto& u : snap->units) {
			if (!u.isDead && WasmUiVisibility::IsUnitVisible(u) && u.inView)
				units[count++] = u.id;
		}
		result->units = (count == 0) ? nullptr : units;
		(void)query->sendMask;
		result->count = count;
		return;
	}

	const auto& renderUnits = unitDrawer->GetUnsortedUnits();
	if (renderUnits.empty())
		return;

	int32_t* units = AllocateResult<int32_t>(renderUnits.size(), result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	for (const CUnit* unit : renderUnits) {
		if (!WasmUiVisibility::IsUnitVisible(unit) || (unit->drawFlag & query->drawMask) == 0)
			continue;

		units[count++] = unit->id;
	}

	result->units = (count == 0) ? nullptr : units;
	(void)query->sendMask;
	result->count = count;
}

static void NativeGetRenderUnitsDrawFlagChanged(const GetRenderUnitsDrawFlagChangedQuery* query, GetRenderUnitsDrawFlagChangedResult* result)
{
	resultStorage.Reset();
	result->error = nullptr;
	result->units = nullptr;
	result->count = 0;

	if (!IsReady() || unitDrawer == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		(void)query->sendMask;
		return;
	}

	const auto& renderUnits = unitDrawer->GetUnsortedUnits();
	int32_t* units = AllocateResult<int32_t>(renderUnits.size(), result->error);
	if (result->error != nullptr)
		return;
	uint32_t count = 0;
	for (const CUnit* u : renderUnits) {
		if (!WasmUiVisibility::IsUnitVisible(u) || u->previousDrawFlag == u->drawFlag)
			continue;

		units[count++] = u->id;
	}

	result->units = (count == 0) ? nullptr : units;
	(void)query->sendMask;
	result->count = count;
}

} // namespace

using spring::frame_stage::ProfiledHostCall;

const UnitsQueryApi UNITS_QUERY_API = {
	.ValidUnitID = ProfiledHostCall<NativeValidUnitID>(),

	.GetAllUnits = ProfiledHostCall<NativeGetAllUnits>(),

	.GetTeamUnits = ProfiledHostCall<NativeGetTeamUnits>(),
	.GetTeamUnitsSorted = ProfiledHostCall<NativeGetTeamUnitsSorted>(),
	.GetTeamUnitsCounts = ProfiledHostCall<NativeGetTeamUnitsCounts>(),
	.GetTeamUnitsByDefs = ProfiledHostCall<NativeGetTeamUnitsByDefs>(),
	.GetTeamUnitDefCount = ProfiledHostCall<NativeGetTeamUnitDefCount>(),
	.GetTeamUnitCount = ProfiledHostCall<NativeGetTeamUnitCount>(),

	.GetUnitsInRectangle = ProfiledHostCall<NativeGetUnitsInRectangle>(),
	.GetUnitsInBox = ProfiledHostCall<NativeGetUnitsInBox>(),
	.GetUnitsInPlanes = ProfiledHostCall<NativeGetUnitsInPlanes>(),
	.GetUnitsInSphere = ProfiledHostCall<NativeGetUnitsInSphere>(),
	.GetUnitsInCylinder = ProfiledHostCall<NativeGetUnitsInCylinder>(),

	.GetUnitArrayCentroid = ProfiledHostCall<NativeGetUnitArrayCentroid>(),
	.GetUnitMapCentroid = ProfiledHostCall<NativeGetUnitMapCentroid>(),

	.GetUnitNearestAlly = ProfiledHostCall<NativeGetUnitNearestAlly>(),
	.GetUnitNearestEnemy = ProfiledHostCall<NativeGetUnitNearestEnemy>(),
	.GetClosestEnemyUnit = ProfiledHostCall<NativeGetClosestEnemyUnit>(),

	.GetUnitSeparation = ProfiledHostCall<NativeGetUnitSeparation>(),
	.GetRenderUnits = ProfiledHostCall<NativeGetRenderUnits>(),
	.GetRenderUnitsDrawFlagChanged = ProfiledHostCall<NativeGetRenderUnitsDrawFlagChanged>(),
};
