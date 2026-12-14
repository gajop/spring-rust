/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"

#include "RulesParams.h"
#include "RulesParamsBulk.h"
#include "System/SimRenderBridge.h"
#include "System/SimRenderRulesParams.h"

#include "NativeInterface/WasmUiVisibility.h"

#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Units/UnitChangeLog.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/Team.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/Game.h"
#include "Game/GlobalUnsynced.h"
#include "Lua/LuaHandleSynced.h"
#include "Lua/LuaRulesParams.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <variant>
#include <vector>

namespace {

// Scratch buffer
static thread_local char scratchBuffer[64 * 1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;
static thread_local std::vector<std::string> visibleNameStorage;
static thread_local std::vector<const char*> visibleNamePointers;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Game not ready" };
static const Error INVALID_ID_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid ID" };
static const Error BUFFER_OVERFLOW_ERROR = { .code = native_error::BufferOverflow, .message = "Buffer overflow" };

static bool IsReady() {
	return (gs != nullptr);
}

// Helper to copy string to scratch buffer
static const char* CopyString(const std::string& str) {
	size_t len = str.length() + 1;
	if (bufferPos + len > sizeof(scratchBuffer)) {
		return nullptr;
	}
	char* ptr = &scratchBuffer[bufferPos];
	memcpy(ptr, str.c_str(), len);
	bufferPos += len;
	return ptr;
}

static void ResetParamValue(RulesParamValue& value) {
	// Every member is cleared, not just the tagged one: the members no longer
	// alias, and a generated encoder may serialise stringValue whatever `type`
	// says, so it has to be a valid pointer rather than whatever was on the stack.
	value.type = RULESPARAM_TYPE_BOOL;
	value.boolValue = false;
	value.floatValue = 0.0f;
	value.stringValue = "";
}

// Helper to convert LuaRulesParams::Param to RulesParamValue
static bool ConvertParam(const LuaRulesParams::Param& param, RulesParamValue& outValue) {
	if (std::holds_alternative<bool>(param.value)) {
		outValue.type = RULESPARAM_TYPE_BOOL;
		outValue.boolValue = std::get<bool>(param.value);
	} else if (std::holds_alternative<float>(param.value)) {
		outValue.type = RULESPARAM_TYPE_FLOAT;
		outValue.floatValue = std::get<float>(param.value);
	} else if (std::holds_alternative<std::string>(param.value)) {
		outValue.type = RULESPARAM_TYPE_STRING;
		outValue.stringValue = CopyString(std::get<std::string>(param.value));
		return outValue.stringValue != nullptr;
	}
	return true;
}

static int TeamRulesParamMask(int teamID) {
	if (!WasmUiVisibility::Active() || WasmUiVisibility::FullRead() ||
		(game != nullptr && game->IsGameOver()) ||
		(WasmUiVisibility::ReadAllyTeam() >= 0 &&
			teamHandler.AllyTeam(teamID) == WasmUiVisibility::ReadAllyTeam()))
		return RULESPARAMLOS_PRIVATE_MASK;

	if (WasmUiVisibility::ReadTeam() >= 0 &&
		teamHandler.AlliedTeams(teamID, WasmUiVisibility::ReadTeam()))
		return RULESPARAMLOS_ALLIED_MASK;

	return RULESPARAMLOS_PUBLIC_MASK;
}

static int PlayerRulesParamMask(int playerID) {
	if (!WasmUiVisibility::Active() || WasmUiVisibility::FullRead() ||
		(game != nullptr && game->IsGameOver()) ||
		playerID == WasmUiVisibility::ReadPlayer())
		return RULESPARAMLOS_PRIVATE_MASK;

	return RULESPARAMLOS_PUBLIC_MASK;
}

template<typename Params>
static size_t CountVisibleParams(const Params& params, int allowedMask) {
	size_t count = 0;
	for (const auto& pair : params) {
		if (WasmUiVisibility::RulesParamVisible(pair.second.los, allowedMask))
			++count;
	}
	return count;
}

template<typename Params>
static bool WriteVisibleParamNames(const Params& params, int allowedMask,
	const char**& names, uint32_t& count, const Error*& error) {
	const size_t visibleCount = CountVisibleParams(params, allowedMask);
	if (visibleCount == 0)
		return true;

	visibleNameStorage.clear();
	visibleNamePointers.clear();
	visibleNameStorage.reserve(visibleCount);
	visibleNamePointers.reserve(visibleCount);
	for (const auto& pair : params) {
		if (!WasmUiVisibility::RulesParamVisible(pair.second.los, allowedMask))
			continue;
		visibleNameStorage.push_back(pair.first);
	}

	for (const std::string& name : visibleNameStorage)
		visibleNamePointers.push_back(name.c_str());

	names = visibleNamePointers.data();
	count = visibleNamePointers.size();
	return true;
}

static void NativeGetGameRulesParam(const GetGameRulesParamQuery* query, GetGameRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	ResetParamValue(result->value);
	result->exists = false;
	result->los = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		if (const auto* p = snap->FindGameRulesParam(query->paramName)) {
			if (WasmUiVisibility::RulesParamVisible(p->los, RULESPARAMLOS_PRIVATE_MASK)) {
				if (p->kind == 0) { result->value.type = RULESPARAM_TYPE_FLOAT; result->value.floatValue = p->numVal; }
				else if (p->kind == 1) { result->value.type = RULESPARAM_TYPE_BOOL; result->value.boolValue = p->boolVal; }
				else if (p->kind == 2) {
					result->value.type = RULESPARAM_TYPE_STRING;
					result->value.stringValue = CopyString(p->strVal);
				}
				result->los = p->los;
				result->exists = true;
			}
		}
		return;
	}
	const LuaRulesParams::Params& params = CSplitLuaHandle::GetGameParams();
	auto it = params.find(query->paramName);
	if (it != params.end() && WasmUiVisibility::RulesParamVisible(it->second.los,
		RULESPARAMLOS_PRIVATE_MASK)) {
		if (!ConvertParam(it->second, result->value)) {
			result->error = &BUFFER_OVERFLOW_ERROR;
			return;
		}
		result->los = it->second.los;
		result->exists = true;
	}
}

static void NativeGetGameRulesParams(const GetGameRulesParamsQuery* query, GetGameRulesParamsResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		visibleNameStorage.clear();
		visibleNamePointers.clear();
		for (const auto& p : snap->gameRulesParams) {
			if (WasmUiVisibility::RulesParamVisible(p.los, RULESPARAMLOS_PRIVATE_MASK))
				visibleNameStorage.emplace_back(p.name);
		}
		for (const auto& name : visibleNameStorage)
			visibleNamePointers.push_back(name.c_str());
		result->names = visibleNamePointers.empty() ? nullptr : visibleNamePointers.data();
		result->count = visibleNamePointers.size();
		return;
	}
	const LuaRulesParams::Params& params = CSplitLuaHandle::GetGameParams();
	if (params.empty()) {
		return;
	}

	WriteVisibleParamNames(params, RULESPARAMLOS_PRIVATE_MASK, result->names,
		result->count, result->error);
}

static void NativeGetTeamRulesParam(const GetTeamRulesParamQuery* query, GetTeamRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	ResetParamValue(result->value);
	result->exists = false;
	result->los = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* team = snap->FindTeam(query->teamID);
		if (team == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		const int allowedMask = TeamRulesParamMask(query->teamID);
		const uint32_t end = team->rulesParamOffset + team->rulesParamCount;
		for (uint32_t i = team->rulesParamOffset; i < end; ++i) {
			const auto& p = snap->teamRulesParams[i];
			if (p.name == query->paramName) {
				if (WasmUiVisibility::RulesParamVisible(p.los, allowedMask)) {
					if (p.kind == 0) { result->value.type = RULESPARAM_TYPE_FLOAT; result->value.floatValue = p.numVal; }
					else if (p.kind == 1) { result->value.type = RULESPARAM_TYPE_BOOL; result->value.boolValue = p.boolVal; }
					else if (p.kind == 2) {
						result->value.type = RULESPARAM_TYPE_STRING;
						result->value.stringValue = CopyString(p.strVal);
					}
					result->los = p.los;
					result->exists = true;
				}
				break;
			}
		}
		return;
	}

	const CTeam* team = teamHandler.IsValidTeam(query->teamID) ? teamHandler.Team(query->teamID) : nullptr;
	if (team == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	auto it = team->modParams.find(query->paramName);
	const int allowedMask = TeamRulesParamMask(query->teamID);
	if (it != team->modParams.end() && WasmUiVisibility::RulesParamVisible(it->second.los,
		allowedMask)) {
		if (!ConvertParam(it->second, result->value)) {
			result->error = &BUFFER_OVERFLOW_ERROR;
			return;
		}
		result->los = it->second.los;
		result->exists = true;
	}
}

static void NativeGetTeamRulesParams(const GetTeamRulesParamsQuery* query, GetTeamRulesParamsResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* team = snap->FindTeam(query->teamID);
		if (team == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		visibleNameStorage.clear();
		visibleNamePointers.clear();
		const int allowedMask = TeamRulesParamMask(query->teamID);
		const uint32_t end = team->rulesParamOffset + team->rulesParamCount;
		for (uint32_t i = team->rulesParamOffset; i < end; ++i) {
			const auto& p = snap->teamRulesParams[i];
			if (WasmUiVisibility::RulesParamVisible(p.los, allowedMask))
				visibleNameStorage.emplace_back(p.name);
		}
		for (const auto& name : visibleNameStorage)
			visibleNamePointers.push_back(name.c_str());
		result->names = visibleNamePointers.empty() ? nullptr : visibleNamePointers.data();
		result->count = visibleNamePointers.size();
		return;
	}

	const CTeam* team = teamHandler.IsValidTeam(query->teamID) ? teamHandler.Team(query->teamID) : nullptr;
	if (team == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	if (team->modParams.empty()) {
		return;
	}

	WriteVisibleParamNames(team->modParams, TeamRulesParamMask(query->teamID),
		result->names, result->count, result->error);
}

static void NativeGetPlayerRulesParam(const GetPlayerRulesParamQuery* query, GetPlayerRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	ResetParamValue(result->value);
	result->exists = false;
	result->los = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* ps = snap->FindPlayer(query->playerID);
		if (ps == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		const int allowedMask = PlayerRulesParamMask(query->playerID);
		if (const auto* p = snap->FindPlayerRulesParam(*ps, query->paramName)) {
			if (WasmUiVisibility::RulesParamVisible(p->los, allowedMask)) {
				if (p->kind == 0) { result->value.type = RULESPARAM_TYPE_FLOAT; result->value.floatValue = p->numVal; }
				else if (p->kind == 1) { result->value.type = RULESPARAM_TYPE_BOOL; result->value.boolValue = p->boolVal; }
				else if (p->kind == 2) {
					const char* copied = CopyString(p->strVal);
					if (copied == nullptr) { result->error = &BUFFER_OVERFLOW_ERROR; return; }
					result->value.type = RULESPARAM_TYPE_STRING;
					result->value.stringValue = copied;
				}
				result->los = p->los;
				result->exists = true;
			}
		}
		return;
	}

	const CPlayer* player = playerHandler.IsValidPlayer(query->playerID) ? playerHandler.Player(query->playerID) : nullptr;
	if (player == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	auto it = player->modParams.find(query->paramName);
	const int allowedMask = PlayerRulesParamMask(query->playerID);
	if (it != player->modParams.end() && WasmUiVisibility::RulesParamVisible(it->second.los,
		allowedMask)) {
		if (!ConvertParam(it->second, result->value)) {
			result->error = &BUFFER_OVERFLOW_ERROR;
			return;
		}
		result->los = it->second.los;
		result->exists = true;
	}
}

static void NativeGetPlayerRulesParams(const GetPlayerRulesParamsQuery* query, GetPlayerRulesParamsResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* ps = snap->FindPlayer(query->playerID);
		if (ps == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		if (ps->rulesParamCount == 0)
			return;
		const int allowedMask = PlayerRulesParamMask(query->playerID);
		const std::uint32_t end = ps->rulesParamOffset + ps->rulesParamCount;
		visibleNameStorage.clear();
		visibleNamePointers.clear();
		for (std::uint32_t i = ps->rulesParamOffset; i < end; ++i) {
			const auto& p = snap->playerRulesParams[i];
			if (WasmUiVisibility::RulesParamVisible(p.los, allowedMask))
				visibleNameStorage.emplace_back(p.name);
		}
		for (const auto& name : visibleNameStorage)
			visibleNamePointers.push_back(name.c_str());
		result->names = visibleNamePointers.empty() ? nullptr : visibleNamePointers.data();
		result->count = static_cast<uint32_t>(visibleNamePointers.size());
		return;
	}

	const CPlayer* player = playerHandler.IsValidPlayer(query->playerID) ? playerHandler.Player(query->playerID) : nullptr;
	if (player == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	if (player->modParams.empty()) {
		return;
	}

	WriteVisibleParamNames(player->modParams, PlayerRulesParamMask(query->playerID),
		result->names, result->count, result->error);
}

static void NativeGetUnitRulesParam(const GetUnitRulesParamQuery* query, GetUnitRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	ResetParamValue(result->value);
	result->exists = false;
	result->los = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		const int allowedMask = WasmUiVisibility::UnitRulesParamMask(*u, *snap);
		if (const auto* p = snap->FindUnitRulesParam(*u, query->paramName)) {
			if (WasmUiVisibility::RulesParamVisible(p->los, allowedMask)) {
				if (p->kind == 0) { result->value.type = RULESPARAM_TYPE_FLOAT; result->value.floatValue = p->numVal; }
				else if (p->kind == 1) { result->value.type = RULESPARAM_TYPE_BOOL; result->value.boolValue = p->boolVal; }
				else if (p->kind == 2) {
					result->value.type = RULESPARAM_TYPE_STRING;
					result->value.stringValue = CopyString(p->strVal);
				}
				result->los = p->los;
				result->exists = true;
			}
		}
		return;
	}
	const CUnit* unit = WasmUiVisibility::FindUnit(query->unitID, WasmUiVisibility::UnitAccess::Visible);
	if (unit == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	auto it = unit->modParams.find(query->paramName);
	if (it != unit->modParams.end() && WasmUiVisibility::RulesParamVisible(it->second.los,
		WasmUiVisibility::UnitRulesParamMask(unit))) {
		if (!ConvertParam(it->second, result->value)) {
			result->error = &BUFFER_OVERFLOW_ERROR;
			return;
		}
		result->los = it->second.los;
		result->exists = true;
	}
}

static void NativeGetUnitRulesParams(const GetUnitRulesParamsQuery* query, GetUnitRulesParamsResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		visibleNameStorage.clear();
		visibleNamePointers.clear();
		const int allowedMask = WasmUiVisibility::UnitRulesParamMask(*u, *snap);
		for (const auto& p : snap->GetUnitRulesParams(*u)) {
			if (WasmUiVisibility::RulesParamVisible(p.los, allowedMask))
				visibleNameStorage.emplace_back(p.name);
		}
		for (const auto& name : visibleNameStorage)
			visibleNamePointers.push_back(name.c_str());
		result->names = visibleNamePointers.empty() ? nullptr : visibleNamePointers.data();
		result->count = visibleNamePointers.size();
		return;
	}
	const CUnit* unit = WasmUiVisibility::FindUnit(query->unitID, WasmUiVisibility::UnitAccess::Visible);
	if (unit == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	if (unit->modParams.empty()) {
		return;
	}

	WriteVisibleParamNames(unit->modParams, WasmUiVisibility::UnitRulesParamMask(unit),
		result->names, result->count, result->error);
}

static void NativeGetFeatureRulesParam(const GetFeatureRulesParamQuery* query, GetFeatureRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	ResetParamValue(result->value);
	result->exists = false;
	result->los = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		const int allowedMask = WasmUiVisibility::FeatureRulesParamMask(*f, *snap);
		const uint32_t end = f->rulesParamOffset + f->rulesParamCount;
		for (uint32_t i = f->rulesParamOffset; i < end; ++i) {
			const auto& p = snap->featureRulesParams[i];
			if (p.name == query->paramName) {
				if (WasmUiVisibility::RulesParamVisible(p.los, allowedMask)) {
					if (p.kind == 0) { result->value.type = RULESPARAM_TYPE_FLOAT; result->value.floatValue = p.numVal; }
					else if (p.kind == 1) { result->value.type = RULESPARAM_TYPE_BOOL; result->value.boolValue = p.boolVal; }
					else if (p.kind == 2) {
						result->value.type = RULESPARAM_TYPE_STRING;
						result->value.stringValue = CopyString(p.strVal);
					}
					result->los = p.los;
					result->exists = true;
				}
				break;
			}
		}
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	auto it = feature->modParams.find(query->paramName);
	if (it != feature->modParams.end() && WasmUiVisibility::RulesParamVisible(it->second.los,
		WasmUiVisibility::FeatureRulesParamMask(feature))) {
		if (!ConvertParam(it->second, result->value)) {
			result->error = &BUFFER_OVERFLOW_ERROR;
			return;
		}
		result->los = it->second.los;
		result->exists = true;
	}
}

static void NativeGetFeatureRulesParams(const GetFeatureRulesParamsQuery* query, GetFeatureRulesParamsResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) {
			result->error = &INVALID_ID_ERROR;
			return;
		}
		visibleNameStorage.clear();
		visibleNamePointers.clear();
		const int allowedMask = WasmUiVisibility::FeatureRulesParamMask(*f, *snap);
		const uint32_t end = f->rulesParamOffset + f->rulesParamCount;
		for (uint32_t i = f->rulesParamOffset; i < end; ++i) {
			const auto& p = snap->featureRulesParams[i];
			if (WasmUiVisibility::RulesParamVisible(p.los, allowedMask))
				visibleNameStorage.emplace_back(p.name);
		}
		for (const auto& name : visibleNameStorage)
			visibleNamePointers.push_back(name.c_str());
		result->names = visibleNamePointers.empty() ? nullptr : visibleNamePointers.data();
		result->count = visibleNamePointers.size();
		return;
	}

	const CFeature* feature = WasmUiVisibility::FindFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	if (feature->modParams.empty()) {
		return;
	}

	WriteVisibleParamNames(feature->modParams, WasmUiVisibility::FeatureRulesParamMask(feature),
		result->names, result->count, result->error);
}

static void NativeSetGameRulesParam(const SetGameRulesParamQuery* query, SetGameRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->success = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	LuaRulesParams::Params& params = const_cast<LuaRulesParams::Params&>(CSplitLuaHandle::GetGameParams());
	LuaRulesParams::Param param;
	param.los = query->los;

	switch (query->value.type) {
		case RULESPARAM_TYPE_BOOL:
			param.value = query->value.boolValue;
			break;
		case RULESPARAM_TYPE_FLOAT:
			param.value = query->value.floatValue;
			break;
		case RULESPARAM_TYPE_STRING:
			param.value = std::string(query->value.stringValue);
			break;
	}

	params[query->paramName] = param;
	result->success = true;
}

static void NativeSetTeamRulesParam(const SetTeamRulesParamQuery* query, SetTeamRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->success = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	CTeam* team = teamHandler.IsValidTeam(query->teamID) ? teamHandler.Team(query->teamID) : nullptr;
	if (team == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	LuaRulesParams::Param param;
	param.los = query->los;

	switch (query->value.type) {
		case RULESPARAM_TYPE_BOOL:
			param.value = query->value.boolValue;
			break;
		case RULESPARAM_TYPE_FLOAT:
			param.value = query->value.floatValue;
			break;
		case RULESPARAM_TYPE_STRING:
			param.value = std::string(query->value.stringValue);
			break;
	}

	team->modParams[query->paramName] = param;
	result->success = true;
}

static void NativeSetPlayerRulesParam(const SetPlayerRulesParamQuery* query, SetPlayerRulesParamResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->success = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	CPlayer* player = playerHandler.IsValidPlayer(query->playerID) ? playerHandler.Player(query->playerID) : nullptr;
	if (player == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	LuaRulesParams::Param param;
	param.los = query->los;

	switch (query->value.type) {
		case RULESPARAM_TYPE_BOOL:
			param.value = query->value.boolValue;
			break;
		case RULESPARAM_TYPE_FLOAT:
			param.value = query->value.floatValue;
			break;
		case RULESPARAM_TYPE_STRING:
			param.value = std::string(query->value.stringValue);
			break;
	}

	player->modParams[query->paramName] = param;
	result->success = true;
}

LuaRulesParams::Params::KeyHash NameHash(const std::string& name)
{
	return LuaRulesParams::Params::key_hash_of(name);
}

template<SimRenderBridge::RulesParamObject Kind, bool TrackChanges>
void StoreObjectRulesParam(const auto* query, auto* result, int id, const auto& findObject, const auto& name,
	LuaRulesParams::Params::KeyHash nameHash)
{
	auto* object = findObject(id);
	if (object == nullptr) {
		result->error = &INVALID_ID_ERROR;
		return;
	}

	LuaRulesParams::Param param;
	param.los = query->los;

	switch (query->value.type) {
		case RULESPARAM_TYPE_BOOL:
			param.value = query->value.boolValue;
			break;
		case RULESPARAM_TYPE_FLOAT:
			param.value = query->value.floatValue;
			break;
		case RULESPARAM_TYPE_STRING:
			param.value = std::string(query->value.stringValue);
			break;
	}

	auto& params = object->modParams;
	const auto size = params.size();
	const auto first = params.empty() ? std::uintptr_t{0} : reinterpret_cast<std::uintptr_t>(&*params.begin());
	auto& previous = params.subscript_hashed(name, nameHash);
	// operator[] can rehash before finding an existing key. Preserve the
	// resulting iteration order even when the assigned value is identical.
	bool changed = params.size() != size || first != reinterpret_cast<std::uintptr_t>(&*params.begin()) ||
		previous.los != param.los;
	if (!changed) {
		// Float payloads, including signed zero and NaNs, must survive publication.
		const auto* before = std::get_if<float>(&previous.value);
		const auto* after = std::get_if<float>(&param.value);
		if (before != nullptr && after != nullptr)
			changed = std::bit_cast<std::uint32_t>(*before) != std::bit_cast<std::uint32_t>(*after);
		else
			changed = previous.value != param.value;
	}
	previous = param;
	if (changed) {
		if constexpr (TrackChanges)
			SimRenderBridge::RulesParamsChanged(Kind, id);
		if constexpr (Kind == SimRenderBridge::RulesParamObject::Unit)
			unitChangeLog.Mark(id, CUnitChangeLog::RulesParams);
	}
	result->success = true;
}

template<SimRenderBridge::RulesParamObject Kind>
void SetObjectRulesParam(const auto* query, auto* result, int id, const auto& findObject)
{
	bufferPos = 0;
	result->error = nullptr;
	result->success = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	// Use the existing overlap check to select the write path. Legacy synced
	// Lua and save loading run outside overlap and seed the first publications.
	const bool running = SimRenderBridge::IsRunning();
	if (running && SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	// one string for the hash and the lookup
	const std::string name(query->paramName);
	const auto nameHash = NameHash(name);
	if (running)
		StoreObjectRulesParam<Kind, true>(query, result, id, findObject, name, nameHash);
	else
		StoreObjectRulesParam<Kind, false>(query, result, id, findObject, name, nameHash);
}

static void NativeSetUnitRulesParam(const SetUnitRulesParamQuery* query, SetUnitRulesParamResult* result)
{
	SetObjectRulesParam<SimRenderBridge::RulesParamObject::Unit>(
		query, result, query->unitID, [](int id) { return unitHandler.GetUnit(id); });
}

static void NativeSetFeatureRulesParam(const SetFeatureRulesParamQuery* query, SetFeatureRulesParamResult* result)
{
	SetObjectRulesParam<SimRenderBridge::RulesParamObject::Feature>(
		query, result, query->featureID, [](int id) { return featureHandler.GetFeature(id); });
}

} // namespace

using spring::frame_stage::ProfiledHostCall;

const RulesParamsApi RULES_PARAMS_API = {
	.GetGameRulesParam = ProfiledHostCall<NativeGetGameRulesParam>(),
	.GetGameRulesParams = ProfiledHostCall<NativeGetGameRulesParams>(),
	.GetTeamRulesParam = ProfiledHostCall<NativeGetTeamRulesParam>(),
	.GetTeamRulesParams = ProfiledHostCall<NativeGetTeamRulesParams>(),
	.GetPlayerRulesParam = ProfiledHostCall<NativeGetPlayerRulesParam>(),
	.GetPlayerRulesParams = ProfiledHostCall<NativeGetPlayerRulesParams>(),
	.GetUnitRulesParam = ProfiledHostCall<NativeGetUnitRulesParam>(),
	.GetUnitRulesParams = ProfiledHostCall<NativeGetUnitRulesParams>(),
	.GetFeatureRulesParam = ProfiledHostCall<NativeGetFeatureRulesParam>(),
	.GetFeatureRulesParams = ProfiledHostCall<NativeGetFeatureRulesParams>(),
	.SetGameRulesParam = ProfiledHostCall<NativeSetGameRulesParam>(),
	.SetTeamRulesParam = ProfiledHostCall<NativeSetTeamRulesParam>(),
	.SetPlayerRulesParam = ProfiledHostCall<NativeSetPlayerRulesParam>(),
	.SetUnitRulesParam = ProfiledHostCall<NativeSetUnitRulesParam>(),
	.SetFeatureRulesParam = ProfiledHostCall<NativeSetFeatureRulesParam>(),
};


namespace recoil::native {

std::uint32_t SetUnitsRulesParamF32(const std::string& name, const std::int32_t* ids, const float* values,
	std::uint32_t count, std::int32_t los, std::uint8_t* done)
{
	using Kind = SimRenderBridge::RulesParamObject;
	// SetObjectRulesParam's checks, once for every entry
	bufferPos = 0;
	if (done != nullptr)
		std::fill(done, done + count, std::uint8_t{0});
	if (!IsReady())
		return 0;
	const bool running = SimRenderBridge::IsRunning();
	if (running && SimRenderBridge::RenderSnapshotPtr() != nullptr)
		return 0;
	const auto find = [](int id) { return unitHandler.GetUnit(id); };
	// the name hashed once; each entry's unit, its parameters and their bucket loaded a few
	// entries ahead
	const auto nameHash = NameHash(name);
	constexpr std::uint32_t ahead[3] = {24, 16, 8};
	std::uint32_t applied = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		if (i + ahead[0] < count)
			unitHandler.PrefetchUnit(static_cast<unsigned int>(ids[i + ahead[0]]));
		if (i + ahead[1] < count) {
			if (const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(ids[i + ahead[1]])))
				__builtin_prefetch(&unit->modParams);
		}
		if (i + ahead[2] < count) {
			if (const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(ids[i + ahead[2]])))
				unit->modParams.prefetch_hashed(nameHash);
		}
		SetUnitRulesParamQuery query{};
		query.unitID = ids[i];
		query.value.type = RULESPARAM_TYPE_FLOAT;
		query.value.floatValue = values[i];
		query.los = los;
		SetUnitRulesParamResult result{};
		if (running)
			StoreObjectRulesParam<Kind::Unit, true>(&query, &result, ids[i], find, name, nameHash);
		else
			StoreObjectRulesParam<Kind::Unit, false>(&query, &result, ids[i], find, name, nameHash);
		if (result.success) {
			++applied;
			if (done != nullptr)
				done[i] = 1;
		}
	}
	return applied;
}

} // namespace recoil::native
