/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"

#include "UnitsWeapons.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "System/SimRenderBridge.h"

#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/Weapon.h"
#include "Sim/Weapons/WeaponDef.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/GlobalSynced.h"
#include "System/float3.h"

#include <vector>

namespace {

static thread_local std::vector<float> damageValues;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Unit system not ready" };
static const Error INVALID_UNIT_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid unit ID" };
static const Error INVALID_WEAPON_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid weapon number" };

static bool IsReady() {
	return (gs != nullptr);
}

static const CWeapon* GetWeaponByOneBasedNumber(const CUnit* unit, int32_t weaponNum)
{
	if (weaponNum < 1 || size_t(weaponNum) > unit->weapons.size())
		return nullptr;

	return unit->weapons[weaponNum - 1];
}

static void NativeGetUnitWeaponCount(const GetUnitWeaponCountQuery* query, GetUnitWeaponCountResult* result)
{
	result->error = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		result->count = u->weaponCount;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	result->count = unit->weapons.size();
}

static void NativeGetUnitMaxRange(const GetUnitMaxRangeQuery* query, GetUnitMaxRangeResult* result)
{
	result->error = nullptr;
	result->maxRange = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Typed, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		result->maxRange = u->maxRange;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	result->maxRange = unit->maxRange;
}

static void NativeGetUnitWeaponState(const GetUnitWeaponStateQuery* query, GetUnitWeaponStateResult* result)
{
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

	// The whole state struct is returned at once, so the key only selects a field
	// on the guest side.
	(void)query->key;

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr || weapon->weaponDef == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	// The live reload, not weaponDef->reload: SetUnitWeaponState writes
	// weapon->reloadTime, so reading the def value made every write look lost.
	// Stored in frames, reported in seconds, matching Spring.GetUnitWeaponState.
	result->state.reloadTime = weapon->reloadTime * INV_GAME_SPEED;
	result->state.reloadFrame = weapon->reloadStatus;
	result->state.range = weapon->range;
	result->state.projectileSpeed = weapon->projectileSpeed;
	result->state.accuracy = weapon->AccuracyExperience();
	result->state.sprayAngle = weapon->SprayAngleExperience();
	result->state.aimFromHeight = weapon->aimFromPos.y;
	result->state.salvoSize = weapon->salvoSize;
	result->state.salvoDelay = weapon->salvoDelay * INV_GAME_SPEED;
	result->state.salvoError = weapon->salvoError.Length();
	result->state.targetMoveError = weapon->MoveErrorExperience();
	result->state.turnRate = weapon->weaponDef->turnrate;
	result->state.autoTarget = !weapon->noAutoTarget;
}

static void NativeGetUnitWeaponDamages(const GetUnitWeaponDamagesQuery* query, GetUnitWeaponDamagesResult* result)
{
	result->error = nullptr;
	result->damages.damages = nullptr;
	result->damages.damageCount = 0;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr || weapon->damages == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	// Read the live weapon damage array. SetUnitWeaponDamages mutates this
	// array; the weapon definition contains only its initial values.
	const DynDamageArray& damages = *weapon->damages;

	damageValues.clear();
	damageValues.reserve(damages.GetNumTypes());
	for (int i = 0; i < damages.GetNumTypes(); i++)
		damageValues.push_back(damages.Get(i));

	result->damages.damages = damageValues.empty() ? nullptr : damageValues.data();
	result->damages.damageCount = damageValues.size();
	result->damages.paralyzeDamageTime = damages.paralyzeDamageTime;
	result->damages.impulseFactor = damages.impulseFactor;
	result->damages.impulseBoost = damages.impulseBoost;
	result->damages.craterMult = damages.craterMult;
	result->damages.craterBoost = damages.craterBoost;
	result->damages.defaultDamage = damages.GetDefault();
}

static void SetWeaponVectors(UnitWeaponVectors& vectors, const float3& muzzle, const float3& aim, const float3& dir)
{
	vectors.weaponMuzzlePos = {muzzle.x, muzzle.y, muzzle.z};
	vectors.weaponAimPos = {aim.x, aim.y, aim.z};
	vectors.weaponDir = {dir.x, dir.y, dir.z};
}

static void NativeGetUnitWeaponVectors(const GetUnitWeaponVectorsQuery* query, GetUnitWeaponVectorsResult* result)
{
	result->error = nullptr;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		const auto weapons = snap->GetUnitWeapons(*u);
		if (query->weaponNum < 1 || static_cast<size_t>(query->weaponNum) > weapons.size()) {
			result->error = &INVALID_WEAPON_ERROR;
			return;
		}
		const auto& w = weapons[query->weaponNum - 1];
		const float3 error = WasmUiVisibility::EffectiveUnitErrorVector(*u, *snap);
		SetWeaponVectors(result->vectors, w.weaponMuzzlePos + error, w.aimFromPos + error, w.weaponDir);
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	SetWeaponVectors(result->vectors, weapon->weaponMuzzlePos, weapon->aimFromPos, weapon->GetPointingDir());
}

static void NativeGetUnitWeaponTryTarget(const GetUnitWeaponTryTargetQuery* query, GetUnitWeaponTryTargetResult* result)
{
	result->error = nullptr;
	result->canTarget = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	const float3 targetPos(query->targetPos.x, query->targetPos.y, query->targetPos.z);
	SWeaponTarget target;
	if (query->options.isGroundTarget) {
		// Keep the explicit position in the target.  The old native path
		// discarded query->targetPos and consequently tested every ground
		// target at the origin.
		target = SWeaponTarget(targetPos, query->options.userTarget);
	} else if (query->targetID >= 0) {
		const CUnit* targetUnit = unitHandler.GetUnit(query->targetID);
		if (targetUnit == nullptr)
			return;
		target = SWeaponTarget(targetUnit, query->options.userTarget);
	} else {
		return; // Invalid target
	}

	result->canTarget = weapon->TryTarget(target);
}

static void NativeGetUnitWeaponTestTarget(const GetUnitWeaponTestTargetQuery* query, GetUnitWeaponTestTargetResult* result)
{
	result->error = nullptr;
	result->canTarget = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	SWeaponTarget target;
	float3 tgtPos(query->targetPos.x, query->targetPos.y, query->targetPos.z);

	if (query->options.isGroundTarget) {
		target.type = Target_Pos;
		target.groundPos = tgtPos;
	} else if (query->targetID >= 0) {
		const CUnit* targetUnit = unitHandler.GetUnit(query->targetID);
		if (targetUnit == nullptr)
			return;
		tgtPos = weapon->GetUnitLeadTargetPos(targetUnit);
		target = SWeaponTarget(targetUnit, tgtPos, true);
	} else {
		return; // Invalid target
	}

	result->canTarget = weapon->TestTarget(tgtPos, target);
}

static void NativeGetUnitWeaponTestRange(const GetUnitWeaponTestRangeQuery* query, GetUnitWeaponTestRangeResult* result)
{
	result->error = nullptr;
	result->inRange = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	float3 tgtPos(query->targetPos.x, query->targetPos.y, query->targetPos.z);
	SWeaponTarget target;
	target.type = Target_Pos;
	target.groundPos = tgtPos;

	result->inRange = weapon->TestRange(tgtPos, target);
}

static void NativeGetUnitWeaponHaveFreeLineOfFire(const GetUnitWeaponHaveFreeLineOfFireQuery* query, GetUnitWeaponHaveFreeLineOfFireResult* result)
{
	result->error = nullptr;
	result->hasFreeLineOfFire = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	SWeaponTarget target;
	float3 srcPos(query->sourcePos.x, query->sourcePos.y, query->sourcePos.z);
	float3 tgtPos(query->targetPos.x, query->targetPos.y, query->targetPos.z);

	if (query->options.isGroundTarget) {
		target.type = Target_Pos;
		target.groundPos = tgtPos;
	} else if (query->targetID >= 0) {
		const CUnit* targetUnit = unitHandler.GetUnit(query->targetID);
		if (targetUnit == nullptr)
			return;
		tgtPos = weapon->GetUnitLeadTargetPos(targetUnit);
		target = SWeaponTarget(targetUnit, tgtPos, true);
	} else {
		return; // Invalid target
	}

	result->hasFreeLineOfFire = weapon->HaveFreeLineOfFire(srcPos, tgtPos, target);
}

static void NativeGetUnitWeaponCanFire(const GetUnitWeaponCanFireQuery* query, GetUnitWeaponCanFireResult* result)
{
	result->error = nullptr;
	result->canFire = false;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	result->canFire = weapon->CanFire(false, false, false);
}

static void NativeGetUnitWeaponTarget(const GetUnitWeaponTargetQuery* query, GetUnitWeaponTargetResult* result)
{
	result->error = nullptr;
	result->target.targetType = 0; // No target
	result->target.targetID = -1;
	result->target.targetPos = {0.0f, 0.0f, 0.0f};

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->unitID, WasmUiVisibility::UnitAccess::Visible, true);
		if (u == nullptr) { result->error = &INVALID_UNIT_ERROR; return; }
		const auto weapons = snap->GetUnitWeapons(*u);
		if (query->weaponNum < 1 || static_cast<size_t>(query->weaponNum) > weapons.size()) {
			result->error = &INVALID_WEAPON_ERROR;
			return;
		}
		const auto& w = weapons[query->weaponNum - 1];
		result->target.targetType = w.targetType;
		result->target.targetID = w.targetId;
		if (w.targetType != 0)
			result->target.targetPos = {w.targetPos.x, w.targetPos.y, w.targetPos.z};
		return;
	}

	const CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr) {
		result->error = &INVALID_UNIT_ERROR;
		return;
	}

	const CWeapon* weapon = GetWeaponByOneBasedNumber(unit, query->weaponNum);
	if (weapon == nullptr) {
		result->error = &INVALID_WEAPON_ERROR;
		return;
	}

	const SWeaponTarget& target = weapon->GetCurrentTarget();
	const float3& targetPos = weapon->GetCurrentTargetPos();

	switch (target.type) {
		case Target_None:
			result->target.targetType = 0;
			result->target.targetID = -1;
			break;
		case Target_Unit:
			result->target.targetType = 1;
			result->target.targetID = (target.unit != nullptr) ? target.unit->id : -1;
			result->target.targetPos.x = targetPos.x;
			result->target.targetPos.y = targetPos.y;
			result->target.targetPos.z = targetPos.z;
			break;
		case Target_Pos:
			result->target.targetType = 2;
			result->target.targetID = -1;
			result->target.targetPos.x = targetPos.x;
			result->target.targetPos.y = targetPos.y;
			result->target.targetPos.z = targetPos.z;
			break;
		case Target_Intercept:
			result->target.targetType = 3;
			result->target.targetID = (target.intercept != nullptr) ? target.intercept->id : -1;
			result->target.targetPos.x = targetPos.x;
			result->target.targetPos.y = targetPos.y;
			result->target.targetPos.z = targetPos.z;
			break;
		default:
			result->target.targetType = 0;
			result->target.targetID = -1;
			break;
	}
}

} // namespace

using spring::frame_stage::ProfiledHostCall;

const UnitsWeaponsApi UNITS_WEAPONS_API = {
	.GetUnitWeaponCount = ProfiledHostCall<NativeGetUnitWeaponCount>(),
	.GetUnitMaxRange = ProfiledHostCall<NativeGetUnitMaxRange>(),
	.GetUnitWeaponState = ProfiledHostCall<NativeGetUnitWeaponState>(),
	.GetUnitWeaponDamages = ProfiledHostCall<NativeGetUnitWeaponDamages>(),
	.GetUnitWeaponVectors = ProfiledHostCall<NativeGetUnitWeaponVectors>(),
	.GetUnitWeaponTryTarget = ProfiledHostCall<NativeGetUnitWeaponTryTarget>(),
	.GetUnitWeaponTestTarget = ProfiledHostCall<NativeGetUnitWeaponTestTarget>(),
	.GetUnitWeaponTestRange = ProfiledHostCall<NativeGetUnitWeaponTestRange>(),
	.GetUnitWeaponHaveFreeLineOfFire = ProfiledHostCall<NativeGetUnitWeaponHaveFreeLineOfFire>(),
	.GetUnitWeaponCanFire = ProfiledHostCall<NativeGetUnitWeaponCanFire>(),
	.GetUnitWeaponTarget = ProfiledHostCall<NativeGetUnitWeaponTarget>(),
};
