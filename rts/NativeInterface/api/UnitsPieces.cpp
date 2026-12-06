/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"

#include "UnitsPieces.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "System/SimRenderBridge.h"

#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Units/Scripts/UnitScript.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Rendering/Models/IModelParser.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "System/Matrix44f.h"
#include <string>
#include <vector>

namespace {

static thread_local std::vector<std::string> stringStorage;
static thread_local std::vector<const char*> pointerStorage;
static thread_local std::vector<PieceMapEntry> pieceMapEntries;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Game not ready" };
static const Error INVALID_UNIT_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid unit or feature ID" };
static const Error INVALID_PIECE_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid piece number" };

static bool IsReady() {
	return (gs != nullptr);
}

static const char* CopyString(const std::string& str) {
	stringStorage.push_back(str);
	return stringStorage.back().c_str();
}

static void NativeGetModelRootPiece(const GetModelRootPieceQuery* query, GetModelRootPieceResult* result) {
	result->error = nullptr;
	result->rootPiece = 0;

	const auto* model = modelLoader.LoadModel(query->modelName);
	if (model != nullptr)
		result->rootPiece = static_cast<int32_t>(model->GetRootPieceIndex() + 1);
}

static void NativeGetUnitRootPiece(const GetUnitRootPieceQuery* query, GetUnitRootPieceResult* result) {
	result->error = nullptr;
	result->rootPiece = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (u->model != nullptr)
			result->rootPiece = static_cast<int32_t>(u->model->GetRootPieceIndex() + 1);
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	if (unit->localModel.Initialized())
		result->rootPiece = static_cast<int32_t>(unit->localModel.GetRoot()->GetLModelPieceIndex() + 1);
}

static void NativeGetFeatureRootPiece(const GetFeatureRootPieceQuery* query, GetFeatureRootPieceResult* result) {
	result->error = nullptr;
	result->rootPiece = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (f->model != nullptr)
			result->rootPiece = static_cast<int32_t>(f->model->GetRootPieceIndex() + 1);
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	if (feature->localModel.Initialized())
		result->rootPiece = static_cast<int32_t>(feature->localModel.GetRoot()->GetLModelPieceIndex() + 1);
}

static void NativeGetModelPieceList(const GetModelPieceListQuery* query, GetModelPieceListResult* result) {
	stringStorage.clear();
	pointerStorage.clear();
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	const auto* model = modelLoader.LoadModel(query->modelName);
	if (model == nullptr)
		return;

	const uint32_t count = static_cast<uint32_t>(model->pieceObjects.size());
	if (count == 0)
		return;

	stringStorage.reserve(count);
	pointerStorage.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		pointerStorage[i] = CopyString(model->pieceObjects[i]->name);
	}

	result->names = pointerStorage.data();
	result->count = count;
}

static void NativeGetModelPieceMap(const GetModelPieceMapQuery* query, GetModelPieceMapResult* result) {
	stringStorage.clear();
	pieceMapEntries.clear();
	result->error = nullptr;
	result->entries = nullptr;
	result->count = 0;

	if (query->modelName == nullptr || query->modelName[0] == '\0')
		return;

	const auto* model = modelLoader.LoadModel(query->modelName);
	if (model == nullptr)
		return;

	const uint32_t count = static_cast<uint32_t>(model->pieceObjects.size());
	if (count == 0)
		return;

	stringStorage.reserve(count);
	pieceMapEntries.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		pieceMapEntries[i].name = CopyString(model->pieceObjects[i]->name);
		pieceMapEntries[i].pieceNum = static_cast<int32_t>(i + 1);
	}

	result->entries = pieceMapEntries.data();
	result->count = count;
}

static void NativeGetUnitPieceList(const GetUnitPieceListQuery* query, GetUnitPieceListResult* result) {
	stringStorage.clear();
	pointerStorage.clear();
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (u->pieceCount == 0) return;
		stringStorage.reserve(u->pieceCount);
		pointerStorage.resize(u->pieceCount);
		for (uint32_t i = 0; i < u->pieceCount; ++i) {
			const auto& p = snap->pieces[u->pieceOffset + i];
			pointerStorage[i] = CopyString((p.original != nullptr) ? p.original->name : "");
		}
		result->names = pointerStorage.data();
		result->count = u->pieceCount;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (!localModel.Initialized())
		return;

	uint32_t count = static_cast<uint32_t>(localModel.pieces.size());
	if (count == 0) {
		return;
	}

	stringStorage.reserve(count);
	pointerStorage.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		const LocalModelPiece& piece = localModel.pieces[i];
		const std::string name = (piece.original != nullptr) ? piece.original->name : "";
		pointerStorage[i] = CopyString(name);
	}

	result->names = pointerStorage.data();
	result->count = count;
}

static void NativeGetUnitPieceMap(const GetUnitPieceMapQuery* query, GetUnitPieceMapResult* result) {
	stringStorage.clear();
	pieceMapEntries.clear();
	result->error = nullptr;
	result->entries = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (u->pieceCount == 0) return;
		stringStorage.reserve(u->pieceCount);
		pieceMapEntries.resize(u->pieceCount);
		for (uint32_t i = 0; i < u->pieceCount; ++i) {
			const auto& p = snap->pieces[u->pieceOffset + i];
			const std::string name = (p.original != nullptr) ? p.original->name : "";
			pieceMapEntries[i].name = CopyString(name);
			pieceMapEntries[i].pieceNum = static_cast<int32_t>(i + 1);
		}
		result->entries = pieceMapEntries.data();
		result->count = u->pieceCount;
		return;
	}
	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (!localModel.Initialized()) {
		return;
	}

	uint32_t count = static_cast<uint32_t>(localModel.pieces.size());
	if (count == 0) {
		return;
	}

	stringStorage.reserve(count);
	pieceMapEntries.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		const LocalModelPiece& piece = localModel.pieces[i];
		const std::string name = (piece.original != nullptr) ? piece.original->name : "";
		pieceMapEntries[i].name = CopyString(name);
		pieceMapEntries[i].pieceNum = static_cast<int32_t>(i + 1);
	}

	result->entries = pieceMapEntries.data();
	result->count = count;
}

static void NativeGetFeaturePieceList(const GetFeaturePieceListQuery* query, GetFeaturePieceListResult* result) {
	stringStorage.clear();
	pointerStorage.clear();
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (f->pieceCount == 0) return;
		stringStorage.reserve(f->pieceCount);
		pointerStorage.resize(f->pieceCount);
		for (uint32_t i = 0; i < f->pieceCount; ++i) {
			const auto& p = snap->pieces[f->pieceOffset + i];
			pointerStorage[i] = CopyString((p.original != nullptr) ? p.original->name : "");
		}
		result->names = pointerStorage.data();
		result->count = f->pieceCount;
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (!localModel.Initialized()) {
		return;
	}

	uint32_t count = static_cast<uint32_t>(localModel.pieces.size());
	if (count == 0) {
		return;
	}

	stringStorage.reserve(count);
	pointerStorage.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		const LocalModelPiece& piece = localModel.pieces[i];
		const std::string name = (piece.original != nullptr) ? piece.original->name : "";
		pointerStorage[i] = CopyString(name);
	}

	result->names = pointerStorage.data();
	result->count = count;
}

static void NativeGetFeaturePieceMap(const GetFeaturePieceMapQuery* query, GetFeaturePieceMapResult* result) {
	stringStorage.clear();
	pieceMapEntries.clear();
	result->error = nullptr;
	result->entries = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (f->pieceCount == 0) return;
		stringStorage.reserve(f->pieceCount);
		pieceMapEntries.resize(f->pieceCount);
		for (uint32_t i = 0; i < f->pieceCount; ++i) {
			const auto& p = snap->pieces[f->pieceOffset + i];
			const std::string name = (p.original != nullptr) ? p.original->name : "";
			pieceMapEntries[i].name = CopyString(name);
			pieceMapEntries[i].pieceNum = static_cast<int32_t>(i + 1);
		}
		result->entries = pieceMapEntries.data();
		result->count = f->pieceCount;
		return;
	}
	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (!localModel.Initialized()) {
		return;
	}

	uint32_t count = static_cast<uint32_t>(localModel.pieces.size());
	if (count == 0) {
		return;
	}

	stringStorage.reserve(count);
	pieceMapEntries.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		const LocalModelPiece& piece = localModel.pieces[i];
		const std::string name = (piece.original != nullptr) ? piece.original->name : "";
		pieceMapEntries[i].name = CopyString(name);
		pieceMapEntries[i].pieceNum = static_cast<int32_t>(i + 1);
	}

	result->entries = pieceMapEntries.data();
	result->count = count;
}

static bool FillPieceInfo(const S3DModelPiece* piece, int32_t pieceNum, PieceInfo& info)
{
	if (piece == nullptr)
		return false;

	stringStorage.reserve(2 + piece->children.size());
	pointerStorage.clear();
	pointerStorage.reserve(piece->children.size());

	info.name = CopyString(piece->name);
	info.parent = CopyString(piece->parent != nullptr ? piece->parent->name : "[null]");
	info.childCount = static_cast<uint32_t>(piece->children.size());
	info.children = nullptr;
	if (info.childCount != 0) {
		for (uint32_t i = 0; i < info.childCount; ++i) {
			pointerStorage.push_back(CopyString(piece->children[i]->name));
		}
		info.children = pointerStorage.data();
	}

	info.isEmpty = !piece->HasGeometryData();
	info.min.x = piece->mins.x;
	info.min.y = piece->mins.y;
	info.min.z = piece->mins.z;
	info.max.x = piece->maxs.x;
	info.max.y = piece->maxs.y;
	info.max.z = piece->maxs.z;
	info.pieceNum = pieceNum;
	info.offset.x = piece->offset.x;
	info.offset.y = piece->offset.y;
	info.offset.z = piece->offset.z;
	const float3 emitDir = piece->GetEmitDir();
	info.emitDir.x = emitDir.x;
	info.emitDir.y = emitDir.y;
	info.emitDir.z = emitDir.z;
	return info.name != nullptr && info.parent != nullptr;
}

static void NativeGetUnitPieceInfo(const GetUnitPieceInfoQuery* query, GetUnitPieceInfoResult* result) {
	stringStorage.clear();
	pointerStorage.clear();
	result->error = nullptr;
	result->info = {};
	result->exists = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= u->pieceCount)
			return;
		const auto& p = snap->pieces[u->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		if (FillPieceInfo(p.original, query->pieceNum, result->info))
			result->exists = true;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	if (piece == nullptr || piece->original == nullptr) {
		return;
	}

	if (!FillPieceInfo(piece->original, query->pieceNum, result->info)) {
		return;
	}

	result->exists = true;
}

static void NativeGetFeaturePieceInfo(const GetFeaturePieceInfoQuery* query, GetFeaturePieceInfoResult* result) {
	stringStorage.clear();
	pointerStorage.clear();
	result->error = nullptr;
	result->info = {};
	result->exists = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= f->pieceCount)
			return;
		const auto& p = snap->pieces[f->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		if (FillPieceInfo(p.original, query->pieceNum, result->info))
			result->exists = true;
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	if (piece == nullptr || piece->original == nullptr) {
		return;
	}

	if (!FillPieceInfo(piece->original, query->pieceNum, result->info)) {
		return;
	}

	result->exists = true;
}

static void NativeGetUnitPiecePosition(const GetUnitPiecePositionQuery* query, GetUnitPiecePositionResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= u->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[u->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const float3 pos = p.currentTransform.t;
		result->position = {pos.x, pos.y, pos.z};
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	// Spring.GetUnitPiecePosition returns the piece's model-relative
	// coordinates.  GetUnitPiecePosDir is the separate API that transforms
	// its position into object/world space.
	const float3 pos = piece->GetAbsolutePos();

	result->position.x = pos.x;
	result->position.y = pos.y;
	result->position.z = pos.z;
}

static void NativeGetUnitPieceDirection(const GetUnitPieceDirectionQuery* query, GetUnitPieceDirectionResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= u->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[u->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const float3 dir = p.GetEmitDir();
		result->direction = {dir.x, dir.y, dir.z};
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	// Spring.GetUnitPieceDirection returns the piece's model-relative
	// direction.  GetUnitPiecePosDir is the separate API that transforms its
	// direction into object/world space.
	const float3 dir = piece->GetDirection();

	result->direction.x = dir.x;
	result->direction.y = dir.y;
	result->direction.z = dir.z;
}

static void NativeGetUnitPiecePosDir(const GetUnitPiecePosDirQuery* query, GetUnitPiecePosDirResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= u->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[u->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const float3 err = WasmUiVisibility::EffectiveUnitErrorVector(*u, *snap);
		const float3 emitPos = p.GetEmitPos();
		const float3 emitDir = p.GetEmitDir();
		const float3 pos = u->pos + err + u->rightdir * emitPos.x + u->updir * emitPos.y + u->frontdir * emitPos.z;
		const float3 dir =                u->rightdir * emitDir.x + u->updir * emitDir.y + u->frontdir * emitDir.z;
		result->posDir.position  = {pos.x, pos.y, pos.z};
		result->posDir.direction = {dir.x, dir.y, dir.z};
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	float3 pos;
	float3 dir;
	piece->GetEmitDirPos(pos, dir);
	pos = unit->GetObjectSpacePos(pos);
	dir = unit->GetObjectSpaceVec(dir);

	result->posDir.position.x = pos.x;
	result->posDir.position.y = pos.y;
	result->posDir.position.z = pos.z;
	result->posDir.direction.x = dir.x;
	result->posDir.direction.y = dir.y;
	result->posDir.direction.z = dir.z;
}

static void NativeGetFeaturePiecePosition(const GetFeaturePiecePositionQuery* query, GetFeaturePiecePositionResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= f->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[f->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const float3 pos = p.currentTransform.t;
		result->position = {pos.x, pos.y, pos.z};
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	// Spring.GetFeaturePiecePosition returns the piece's model-relative
	// coordinates.  GetFeaturePiecePosDir is the separate API that transforms
	// its position into object/world space.
	const float3 pos = piece->GetAbsolutePos();

	result->position.x = pos.x;
	result->position.y = pos.y;
	result->position.z = pos.z;
}

static void NativeGetFeaturePieceDirection(const GetFeaturePieceDirectionQuery* query, GetFeaturePieceDirectionResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= f->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[f->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const float3 dir = p.GetEmitDir();
		result->direction = {dir.x, dir.y, dir.z};
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	const float3& dir = piece->GetDirection();

	result->direction.x = dir.x;
	result->direction.y = dir.y;
	result->direction.z = dir.z;
}

static void NativeGetFeaturePiecePosDir(const GetFeaturePiecePosDirQuery* query, GetFeaturePiecePosDirResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= f->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[f->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const float3 emitPos = p.GetEmitPos();
		const float3 emitDir = p.GetEmitDir();
		const float3 pos = f->pos + f->rightdir * emitPos.x + f->updir * emitPos.y + f->frontdir * emitPos.z;
		const float3 dir =          f->rightdir * emitDir.x + f->updir * emitDir.y + f->frontdir * emitDir.z;
		result->posDir.position  = {pos.x, pos.y, pos.z};
		result->posDir.direction = {dir.x, dir.y, dir.z};
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	float3 pos;
	float3 dir;
	piece->GetEmitDirPos(pos, dir);
	pos = feature->GetObjectSpacePos(pos);
	dir = feature->GetObjectSpaceVec(dir);

	result->posDir.position.x = pos.x;
	result->posDir.position.y = pos.y;
	result->posDir.position.z = pos.z;
	result->posDir.direction.x = dir.x;
	result->posDir.direction.y = dir.y;
	result->posDir.direction.z = dir.z;
}

static void NativeGetUnitPieceMatrix(const GetUnitPieceMatrixQuery* query, GetUnitPieceMatrixResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= u->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[u->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const auto matrix = p.GetModelSpaceMatrix();
		std::ranges::copy(matrix.m, result->matrix.m);
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = unit->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	const CMatrix44f& mat = piece->GetModelSpaceMatrix();

	// Copy matrix in column-major order
	for (int i = 0; i < 16; ++i) {
		result->matrix.m[i] = mat.m[i];
	}
}

static void NativeGetFeaturePieceMatrix(const GetFeaturePieceMatrixQuery* query, GetFeaturePieceMatrixResult* result) {
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->featureID, true);
		if (f == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		if (query->pieceNum <= 0 || static_cast<uint32_t>(query->pieceNum - 1) >= f->pieceCount) {
			result->error = &INVALID_PIECE_ERROR;
			return;
		}
		const auto& p = snap->pieces[f->pieceOffset + static_cast<uint32_t>(query->pieceNum - 1)];
		const auto matrix = p.GetModelSpaceMatrix();
		std::ranges::copy(matrix.m, result->matrix.m);
		return;
	}

	const CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const LocalModel& localModel = feature->localModel;
	if (query->pieceNum <= 0 || !localModel.HasPiece(query->pieceNum - 1)) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const LocalModelPiece* piece = localModel.GetPiece(query->pieceNum - 1);
	const CMatrix44f& mat = piece->GetModelSpaceMatrix();

	// Copy matrix in column-major order
	for (int i = 0; i < 16; ++i) {
		result->matrix.m[i] = mat.m[i];
	}
}

static void NativeGetUnitScriptPiece(const GetUnitScriptPieceQuery* query, GetUnitScriptPieceResult* result) {
	result->error = nullptr;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	if (query->scriptNum < 0 || unit->script == nullptr) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	const int piece = unit->script->ScriptToModel(query->scriptNum);
	if (piece < 0) {
		result->error = &INVALID_PIECE_ERROR;
		return;
	}

	result->pieceNum = piece + 1;
}

static void NativeGetUnitScriptNames(const GetUnitScriptNamesQuery* query, GetUnitScriptNamesResult* result) {
	stringStorage.clear();
	pointerStorage.clear();
	result->error = nullptr;
	result->names = nullptr;
	result->count = 0;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	if (unit->script == nullptr) {
		return;
	}

	const std::vector<LocalModelPiece*>& pieces = unit->script->pieces;
	uint32_t count = static_cast<uint32_t>(pieces.size());
	if (count == 0) {
		return;
	}

	stringStorage.reserve(count);
	pointerStorage.resize(count);

	for (uint32_t i = 0; i < count; ++i) {
		const LocalModelPiece* piece = pieces[i];
		if (piece != nullptr && piece->original != nullptr) {
			pointerStorage[i] = CopyString(piece->original->name);
		} else {
			pointerStorage[i] = CopyString("");
		}
	}

	result->names = pointerStorage.data();
	result->count = count;
}

} // namespace

using spring::frame_stage::ProfiledHostCall;

const UnitsPiecesApi UNITS_PIECES_API = {
	.GetModelRootPiece = ProfiledHostCall<NativeGetModelRootPiece>(),
	.GetUnitRootPiece = ProfiledHostCall<NativeGetUnitRootPiece>(),
	.GetFeatureRootPiece = ProfiledHostCall<NativeGetFeatureRootPiece>(),
	.GetModelPieceList = ProfiledHostCall<NativeGetModelPieceList>(),
	.GetModelPieceMap = ProfiledHostCall<NativeGetModelPieceMap>(),
	.GetUnitPieceList = ProfiledHostCall<NativeGetUnitPieceList>(),
	.GetUnitPieceMap = ProfiledHostCall<NativeGetUnitPieceMap>(),
	.GetFeaturePieceList = ProfiledHostCall<NativeGetFeaturePieceList>(),
	.GetFeaturePieceMap = ProfiledHostCall<NativeGetFeaturePieceMap>(),
	.GetUnitPieceInfo = ProfiledHostCall<NativeGetUnitPieceInfo>(),
	.GetFeaturePieceInfo = ProfiledHostCall<NativeGetFeaturePieceInfo>(),
	.GetUnitPiecePosition = ProfiledHostCall<NativeGetUnitPiecePosition>(),
	.GetUnitPieceDirection = ProfiledHostCall<NativeGetUnitPieceDirection>(),
	.GetUnitPiecePosDir = ProfiledHostCall<NativeGetUnitPiecePosDir>(),
	.GetFeaturePiecePosition = ProfiledHostCall<NativeGetFeaturePiecePosition>(),
	.GetFeaturePieceDirection = ProfiledHostCall<NativeGetFeaturePieceDirection>(),
	.GetFeaturePiecePosDir = ProfiledHostCall<NativeGetFeaturePiecePosDir>(),
	.GetUnitPieceMatrix = ProfiledHostCall<NativeGetUnitPieceMatrix>(),
	.GetFeaturePieceMatrix = ProfiledHostCall<NativeGetFeaturePieceMatrix>(),
	.GetUnitScriptPiece = ProfiledHostCall<NativeGetUnitScriptPiece>(),
	.GetUnitScriptNames = ProfiledHostCall<NativeGetUnitScriptNames>(),
};
