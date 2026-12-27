/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"

#include "Projectiles.h"
#include "System/SimRenderBridge.h"

#include "NativeInterface/WasmUiVisibility.h"

#include "Sim/Projectiles/Projectile.h"
#include "Sim/Projectiles/ProjectileHandler.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/MissileProjectile.h"
#include "Sim/Projectiles/PieceProjectile.h"
#include "Sim/Features/Feature.h"
#include "Sim/Misc/QuadField.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/DamageArray.h"
#include "Sim/Units/Unit.h"
#include "Sim/Weapons/WeaponDef.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "System/float3.h"

#include <vector>

namespace {

static thread_local std::vector<int32_t> projectileIDs;
static thread_local std::vector<float> damageValues;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Projectile system not ready" };
static const Error INVALID_PROJECTILE_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid projectile ID" };

// Helper: check if ready
static bool IsReady()
{
	return (gs != nullptr);
}

// Spatial queries
static void NativeGetProjectilesInRectangle(const GetProjectilesInRectangleQuery* query, GetProjectilesInRectangleResult* result)
{
	result->error = nullptr;
	result->projectiles = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		projectileIDs.clear();
		for (const auto& p : snap->projectiles) {
			if (!p.synced) continue;
			if (!WasmUiVisibility::IsProjectileVisible(p, *snap)) continue;
			if (p.weapon && query->options.excludeWeaponProjectiles) continue;
			if (p.piece && query->options.excludePieceProjectiles) continue;
			if (p.pos.x < query->minX || p.pos.x > query->maxX || p.pos.z < query->minZ || p.pos.z > query->maxZ) continue;
			projectileIDs.push_back(p.id);
		}
		result->projectiles = projectileIDs.empty() ? nullptr : projectileIDs.data();
		result->count = projectileIDs.size();
		return;
	}

	const float3 mins(query->minX, 0.0f, query->minZ);
	const float3 maxs(query->maxX, 0.0f, query->maxZ);

	projectileIDs.clear();

	QuadFieldQuery qfq;
	quadField.GetProjectilesExact(qfq, mins, maxs);
	if (qfq.projectiles != nullptr) {
		for (const CProjectile* proj : *(qfq.projectiles)) {
			if (proj != nullptr) {
				if (!proj->synced) continue;
				if (!WasmUiVisibility::IsProjectileVisible(proj)) continue;
				if (proj->weapon && query->options.excludeWeaponProjectiles) continue;
				if (proj->piece && query->options.excludePieceProjectiles) continue;
				projectileIDs.push_back(proj->id);
			}
		}
	}

	result->projectiles = projectileIDs.empty() ? nullptr : projectileIDs.data();
	result->count = projectileIDs.size();
}

static void NativeGetProjectilesInSphere(const GetProjectilesInSphereQuery* query, GetProjectilesInSphereResult* result)
{
	result->error = nullptr;
	result->projectiles = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const float3 pos(query->center.x, query->center.y, query->center.z);
	const float radiusSq = query->radius * query->radius;

	projectileIDs.clear();

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (const auto& p : snap->projectiles) {
			if (!p.synced) continue;
			if (!WasmUiVisibility::IsProjectileVisible(p, *snap)) continue;
			if (p.weapon && query->options.excludeWeaponProjectiles) continue;
			if (p.piece && query->options.excludePieceProjectiles) continue;
			if (p.pos.SqDistance(pos) <= radiusSq)
				projectileIDs.push_back(p.id);
		}
		result->projectiles = projectileIDs.empty() ? nullptr : projectileIDs.data();
		result->count = projectileIDs.size();
		return;
	}

	QuadFieldQuery qfq;
	quadField.GetProjectilesExact(qfq, pos, query->radius);
	if (qfq.projectiles != nullptr) {
		for (const CProjectile* proj : *(qfq.projectiles)) {
			if (proj != nullptr) {
				if (!proj->synced) continue;
				if (!WasmUiVisibility::IsProjectileVisible(proj)) continue;
				if (proj->weapon && query->options.excludeWeaponProjectiles) continue;
				if (proj->piece && query->options.excludePieceProjectiles) continue;

				const float distSq = proj->pos.SqDistance(pos);
				if (distSq <= radiusSq)
					projectileIDs.push_back(proj->id);
			}
		}
	}

	result->projectiles = projectileIDs.empty() ? nullptr : projectileIDs.data();
	result->count = projectileIDs.size();
}

// Basic info
static void NativeGetProjectilePosition(const GetProjectilePositionQuery* query, GetProjectilePositionResult* result)
{
	result->error = nullptr;
	result->position.x = 0.0f;
	result->position.y = 0.0f;
	result->position.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->position.x = p->pos.x;
		result->position.y = p->pos.y;
		result->position.z = p->pos.z;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	result->position.x = proj->pos.x;
	result->position.y = proj->pos.y;
	result->position.z = proj->pos.z;
}

static void NativeGetProjectileDirection(const GetProjectileDirectionQuery* query, GetProjectileDirectionResult* result)
{
	result->error = nullptr;
	result->direction.x = 0.0f;
	result->direction.y = 0.0f;
	result->direction.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->direction.x = p->dir.x;
		result->direction.y = p->dir.y;
		result->direction.z = p->dir.z;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const float3 dir = proj->dir;
	result->direction.x = dir.x;
	result->direction.y = dir.y;
	result->direction.z = dir.z;
}

static void NativeGetProjectileVelocity(const GetProjectileVelocityQuery* query, GetProjectileVelocityResult* result)
{
	result->error = nullptr;
	result->velocity.x = 0.0f;
	result->velocity.y = 0.0f;
	result->velocity.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->velocity.x = p->speed.x;
		result->velocity.y = p->speed.y;
		result->velocity.z = p->speed.z;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const float3 speed = proj->speed;
	result->velocity.x = speed.x;
	result->velocity.y = speed.y;
	result->velocity.z = speed.z;
}

static void NativeGetProjectileGravity(const GetProjectileGravityQuery* query, GetProjectileGravityResult* result)
{
	result->error = nullptr;
	result->gravity.x = 0.0f;
	result->gravity.y = 0.0f;
	result->gravity.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->gravity.y = p->mygravity;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	// Lua returns the stored gravity directly. The simulation applies this
	// value as an UpVector delta during projectile updates.
	result->gravity.y = proj->mygravity;
}
// Piece projectile
static void NativeGetPieceProjectileParams(const GetPieceProjectileParamsQuery* query, GetPieceProjectileParamsResult* result)
{
	result->error = nullptr;
	result->isPieceProjectile = false;
	result->params.explFlags = 0;
	result->params.spinAngle = 0.0f;
	result->params.spinSpeed = 0.0f;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const CPieceProjectile* pProj = dynamic_cast<const CPieceProjectile*>(proj);
	if (pProj == nullptr) {
		return; // Not a piece projectile
	}

	result->isPieceProjectile = true;
	result->params.pos.x = pProj->pos.x;
	result->params.pos.y = pProj->pos.y;
	result->params.pos.z = pProj->pos.z;
	result->params.speed.x = pProj->speed.x;
	result->params.speed.y = pProj->speed.y;
	result->params.speed.z = pProj->speed.z;
	result->params.gravity.x = 0.0f;
	result->params.gravity.y = pProj->mygravity;
	result->params.gravity.z = 0.0f;
	result->params.explFlags = static_cast<int32_t>(pProj->explFlags);
	result->params.spinAngle = pProj->spinAngle;
	result->params.spinSpeed = pProj->spinSpeed;
	result->params.spinVec.x = pProj->spinVec.x;
	result->params.spinVec.y = pProj->spinVec.y;
	result->params.spinVec.z = pProj->spinVec.z;
	result->params.modelPieceNum = -1;
	result->params.modelObjectType = -1;
	result->params.modelName = nullptr;
	if (pProj->omp != nullptr) {
		if (const S3DModel* model = pProj->omp->GetParentModel(); model != nullptr) {
			result->params.modelPieceNum = model->FindPieceOffset(pProj->omp->name);
			result->params.modelObjectType = model->type;
			result->params.modelName = model->name.c_str();
		}
	}
	result->params.team = pProj->GetTeamID();
}

// Target
static void NativeGetProjectileTarget(const GetProjectileTargetQuery* query, GetProjectileTargetResult* result)
{
	result->error = nullptr;
	result->target.targetType = 0; // No target
	result->target.targetID = -1;
	result->target.targetPos.x = 0.0f;
	result->target.targetPos.y = 0.0f;
	result->target.targetPos.z = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		if (p->targetType == 'u') {
			if (WasmUiVisibility::FindUnitSnap(*snap, p->targetId, WasmUiVisibility::UnitAccess::Visible) == nullptr)
				return;
		} else if (p->targetType == 'f') {
			if (WasmUiVisibility::FindFeatureSnap(*snap, p->targetId) == nullptr)
				return;
		} else if (p->targetType == 'p') {
			if (WasmUiVisibility::FindProjectileSnap(*snap, p->targetId) == nullptr)
				return;
		}
		result->target.targetType = p->targetType;
		result->target.targetID = p->targetId;
		result->target.targetPos.x = p->targetPos.x;
		result->target.targetPos.y = p->targetPos.y;
		result->target.targetPos.z = p->targetPos.z;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const CWeaponProjectile* wProj = dynamic_cast<const CWeaponProjectile*>(proj);
	if (wProj == nullptr) {
		return; // Not a weapon projectile
	}

	const CWorldObject* target = wProj->GetTargetObject();
	if (target == nullptr) {
		result->target.targetType = 'g';
		result->target.targetID = -1;
		result->target.targetPos.x = wProj->GetTargetPos().x;
		result->target.targetPos.y = wProj->GetTargetPos().y;
		result->target.targetPos.z = wProj->GetTargetPos().z;
	} else if (dynamic_cast<const CUnit*>(target) != nullptr) {
		if (!WasmUiVisibility::IsUnitVisible(static_cast<const CUnit*>(target)))
			return;
		result->target.targetType = 'u';
		result->target.targetID = target->id;
	} else if (dynamic_cast<const CFeature*>(target) != nullptr) {
		if (!WasmUiVisibility::IsFeatureVisible(static_cast<const CFeature*>(target)))
			return;
		result->target.targetType = 'f';
		result->target.targetID = target->id;
	} else if (dynamic_cast<const CWeaponProjectile*>(target) != nullptr) {
		if (!WasmUiVisibility::IsProjectileVisible(static_cast<const CProjectile*>(target)))
			return;
		result->target.targetType = 'p';
		result->target.targetID = target->id;
	}
}

// State
static void NativeGetProjectileIsIntercepted(const GetProjectileIsInterceptedQuery* query, GetProjectileIsInterceptedResult* result)
{
	result->error = nullptr;
	result->isIntercepted = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->isIntercepted = p->intercepted;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const CWeaponProjectile* wProj = dynamic_cast<const CWeaponProjectile*>(proj);
	if (wProj != nullptr) {
		result->isIntercepted = wProj->IsBeingIntercepted();
	}
}

static void NativeGetProjectileTimeToLive(const GetProjectileTimeToLiveQuery* query, GetProjectileTimeToLiveResult* result)
{
	result->error = nullptr;
	result->ttl = 0.0f;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) {
			result->error = &INVALID_PROJECTILE_ERROR;
			return;
		}
		result->ttl = p->ttl;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const CWeaponProjectile* wProj = dynamic_cast<const CWeaponProjectile*>(proj);
	if (wProj != nullptr) {
		result->ttl = wProj->GetTimeToLive();
	}
}

// Owner
static void NativeGetProjectileOwnerID(const GetProjectileOwnerIDQuery* query, GetProjectileOwnerIDResult* result)
{
	result->error = nullptr;
	result->ownerID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->ownerID = p->ownerId;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	result->ownerID = proj->GetOwnerID();
}

static void NativeGetProjectileTeamID(const GetProjectileTeamIDQuery* query, GetProjectileTeamIDResult* result)
{
	result->error = nullptr;
	result->teamID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->teamID = p->team;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	result->teamID = proj->GetTeamID();
}

static void NativeGetProjectileAllyTeamID(const GetProjectileAllyTeamIDQuery* query, GetProjectileAllyTeamIDResult* result)
{
	result->error = nullptr;
	result->allyTeamID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->allyTeamID = p->allyTeam;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	result->allyTeamID = proj->GetAllyteamID();
}

// Type
static void NativeGetProjectileType(const GetProjectileTypeQuery* query, GetProjectileTypeResult* result)
{
	result->error = nullptr;
	result->weapon = false;
	result->piece = false;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->weapon = p->weapon;
		result->piece = p->piece;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	result->weapon = proj->weapon;
	result->piece = proj->piece;
}

static void NativeGetProjectileDefID(const GetProjectileDefIDQuery* query, GetProjectileDefIDResult* result)
{
	result->error = nullptr;
	result->defID = -1;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, query->projectileID);
		if (p == nullptr) { result->error = &INVALID_PROJECTILE_ERROR; return; }
		result->defID = p->weaponDefId;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const CWeaponProjectile* wProj = dynamic_cast<const CWeaponProjectile*>(proj);
	if (wProj != nullptr && wProj->GetWeaponDef() != nullptr) {
		result->defID = wProj->GetWeaponDef()->id;
	}
}

// Damages
static void NativeGetProjectileDamages(const GetProjectileDamagesQuery* query, GetProjectileDamagesResult* result)
{
	result->error = nullptr;
	result->damages.damages = nullptr;
	result->damages.damageCount = 0;
	result->damages.paralyzeDamageTime = 0.0f;
	result->damages.impulseFactor = 0.0f;
	result->damages.impulseBoost = 0.0f;
	result->damages.craterMult = 0.0f;
	result->damages.craterBoost = 0.0f;
	result->damages.defaultDamage = 0.0f;
	result->damages.dynDamageExp = 0.0f;
	result->damages.dynDamageMin = 0.0f;
	result->damages.dynDamageRange = 0.0f;
	result->damages.dynDamageInverted = false;
	result->damages.craterAreaOfEffect = 0.0f;
	result->damages.damageAreaOfEffect = 0.0f;
	result->damages.edgeEffectiveness = 0.0f;
	result->damages.explosionSpeed = 0.0f;

	if (!IsReady() || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const CProjectile* proj = WasmUiVisibility::FindProjectile(query->projectileID);
	if (proj == nullptr) {
		result->error = &INVALID_PROJECTILE_ERROR;
		return;
	}

	const CWeaponProjectile* wProj = dynamic_cast<const CWeaponProjectile*>(proj);
	if (wProj == nullptr || wProj->damages == nullptr) {
		return;
	}

	const DynDamageArray& damages = *wProj->damages;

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
	result->damages.dynDamageExp = damages.dynDamageExp;
	result->damages.dynDamageMin = damages.dynDamageMin;
	result->damages.dynDamageRange = damages.dynDamageRange;
	result->damages.dynDamageInverted = damages.dynDamageInverted;
	result->damages.craterAreaOfEffect = damages.craterAreaOfEffect;
	result->damages.damageAreaOfEffect = damages.damageAreaOfEffect;
	result->damages.edgeEffectiveness = damages.edgeEffectiveness;
	result->damages.explosionSpeed = damages.explosionSpeed;
}

static void NativeGetAllProjectiles(const GetAllProjectilesQuery* query, GetAllProjectilesResult* result)
{
	result->error = nullptr;
	result->projectiles = nullptr;
	result->count = 0;

	if (!IsReady()) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		projectileIDs.clear();
		projectileIDs.reserve(snap->projectiles.size());
		for (const auto& p : snap->projectiles) {
			if (!p.synced || p.ended) continue;
			if (!WasmUiVisibility::IsProjectileVisible(p, *snap)) continue;
			if (p.weapon && query->options.excludeWeaponProjectiles) continue;
			if (p.piece && query->options.excludePieceProjectiles) continue;
			projectileIDs.push_back(p.id);
		}
		result->projectiles = projectileIDs.empty() ? nullptr : projectileIDs.data();
		result->count = projectileIDs.size();
		return;
	}

	const auto& projectiles = projectileHandler.GetActiveProjectiles(true).GetData();

	if (projectiles.empty())
		return;

	projectileIDs.clear();
	projectileIDs.reserve(projectiles.size());

	for (const CProjectile* proj : projectiles) {
		if (proj == nullptr || proj->deleteMe) // one that has ended goes with the next frame
			continue;
		if (!WasmUiVisibility::IsProjectileVisible(proj))
			continue;
		if (proj->weapon && query->options.excludeWeaponProjectiles)
			continue;
		if (proj->piece && query->options.excludePieceProjectiles)
			continue;

		projectileIDs.push_back(proj->id);
	}

	result->projectiles = projectileIDs.empty() ? nullptr : projectileIDs.data();
	result->count = projectileIDs.size();
}

} // namespace

using spring::frame_stage::ProfiledHostCall;

const ProjectilesApi PROJECTILES_API = {
	.GetAllProjectiles = ProfiledHostCall<NativeGetAllProjectiles>(),
	.GetProjectilesInRectangle = ProfiledHostCall<NativeGetProjectilesInRectangle>(),
	.GetProjectilesInSphere = ProfiledHostCall<NativeGetProjectilesInSphere>(),

	.GetProjectilePosition = ProfiledHostCall<NativeGetProjectilePosition>(),
	.GetProjectileDirection = ProfiledHostCall<NativeGetProjectileDirection>(),
	.GetProjectileVelocity = ProfiledHostCall<NativeGetProjectileVelocity>(),
	.GetProjectileGravity = ProfiledHostCall<NativeGetProjectileGravity>(),

	.GetPieceProjectileParams = ProfiledHostCall<NativeGetPieceProjectileParams>(),

	.GetProjectileTarget = ProfiledHostCall<NativeGetProjectileTarget>(),

	.GetProjectileIsIntercepted = ProfiledHostCall<NativeGetProjectileIsIntercepted>(),
	.GetProjectileTimeToLive = ProfiledHostCall<NativeGetProjectileTimeToLive>(),

	.GetProjectileOwnerID = ProfiledHostCall<NativeGetProjectileOwnerID>(),
	.GetProjectileTeamID = ProfiledHostCall<NativeGetProjectileTeamID>(),
	.GetProjectileAllyTeamID = ProfiledHostCall<NativeGetProjectileAllyTeamID>(),

	.GetProjectileType = ProfiledHostCall<NativeGetProjectileType>(),
	.GetProjectileDefID = ProfiledHostCall<NativeGetProjectileDefID>(),

	.GetProjectileDamages = ProfiledHostCall<NativeGetProjectileDamages>(),
};
