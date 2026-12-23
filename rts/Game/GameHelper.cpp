/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"
#include "GameHelper.h"
#include "NearestUnitQuery.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "Camera.h"
#include "GameSetup.h"
#include "Game/GlobalUnsynced.h"
#include "Lua/LuaUI.h"
#include "Map/Ground.h"
#include "Map/MapDamage.h"
#include "Map/ReadMap.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Misc/BuildingMaskMap.h"
#include "Sim/Misc/CollisionHandler.h"
#include "Sim/Misc/CollisionVolume.h"
#include "Sim/Misc/DamageArray.h"
#include "Sim/Misc/YardmapStatusEffectsMap.h"
#include "Sim/Misc/GeometricObjects.h"
#include "Sim/Misc/GroundBlockingObjectMap.h"
#include "Sim/Misc/LosHandler.h"
#include "Sim/Misc/QuadField.h"
#include "Sim/Misc/QuadFieldUnitMembership.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/ModInfo.h"
#include "Sim/MoveTypes/MoveType.h"
#include "Sim/MoveTypes/MoveDefHandler.h"
#include "Sim/MoveTypes/MoveMath/MoveMath.h"
#include "Sim/Projectiles/ExplosionGenerator.h"
#include "Sim/Projectiles/ExplosionListener.h"
#include "Sim/Projectiles/Projectile.h"
#include "Sim/Units/CommandAI/MobileCAI.h"
#include "Sim/Units/UnitTypes/Factory.h"
#include "Sim/Units/BuildInfo.h"
#include "Sim/Units/QueuedBuildOverlap.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/WeaponDefHandler.h"
#include "System/Threading/ThreadPool.h"
#include "Sim/Weapons/Weapon.h"
#include "System/EventHandler.h"
#include "System/SimRenderBridge.h"
#include "System/SimRenderBuildPlacement.h"
#include "System/SpringMath.h"
#include "System/Sound/ISoundChannels.h"

#include "System/Misc/TracyDefs.h"


static CGameHelper gGameHelper;
CGameHelper* helper = &gGameHelper;

void CGameHelper::Init()
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (auto& wdVec: waitingDamages) {
		wdVec.clear();
		wdVec.reserve(32);
	}
}

void CGameHelper::Kill()
{
}

void CGameHelper::Update()
{
	ZoneScopedC(tracy::Color::Goldenrod);
	const int wdIdx = gs->frameNum & (waitingDamages.size() - 1);

	// need to use explicit indexing because CUnit::DoDamage
	// can add *new* WaitingDamage's for this frame while we
	// are still iterating
	// NOLINTNEXTLINE(modernize-loop-convert)
	for (size_t n = 0; n < waitingDamages[wdIdx].size(); n++) {
		const WaitingDamage& wd = waitingDamages[wdIdx][n];

		CUnit* attackee = unitHandler.GetUnit(wd.targetID);
		CUnit* attacker = unitHandler.GetUnit(wd.attackerID); // null if wd.attacker is -1

		if (attackee == nullptr)
			continue;

		attackee->DoDamage(wd.damage, wd.impulse, attacker, wd.weaponID, wd.projectileID);
	}

	waitingDamages[wdIdx].clear();
}


//////////////////////////////////////////////////////////////////////
// Explosions/Damage
//////////////////////////////////////////////////////////////////////

float CGameHelper::CalcImpulseScale(const DamageArray& damages, const float expDistanceMod)
{
	// limit the impulse to prevent later FP overflow
	// (several weapons have _default_ damage values in the order of 1e4,
	// which make the simulation highly unstable because they can impart
	// speeds of several thousand elmos/frame to units and throw them far
	// outside the map)
	// DamageArray::operator* scales damage multipliers,
	// not the impulse factor --> need to scale manually
	// by it for impulse
	const float impulseDmgMult = (damages.GetDefault() + damages.impulseBoost);
	const float rawImpulseScale = damages.impulseFactor * expDistanceMod * impulseDmgMult;

	return std::clamp(rawImpulseScale, -MAX_EXPLOSION_IMPULSE, MAX_EXPLOSION_IMPULSE);
}

void CGameHelper::DoExplosionDamage(
	CUnit* unit,
	CUnit* owner,
	const float3& expPos,
	const float expRadius,
	const float expSpeed,
	const float expEdgeEffect,
	const bool ignoreOwner,
	const DamageArray& damages,
	const int weaponDefID,
	const int projectileID
) {
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unit != nullptr);

	if (ignoreOwner && (unit == owner))
		return;

	const LocalModelPiece* lhp = unit->GetLastHitPiece(gs->frameNum);
	const CollisionVolume* vol = unit->GetCollisionVolume(lhp);

	const float3& lhpPos = (lhp != nullptr && vol == lhp->GetCollisionVolume())? lhp->GetAbsolutePos(): ZeroVector;
	const float3& volPos = vol->GetWorldSpacePos(unit, lhpPos);

	// linear damage falloff with distance
	const float expDist = (expRadius != 0.0f) ? vol->GetPointSurfaceDistance(unit, lhp, expPos) : 0.0f;
	const float expRim = expDist * expEdgeEffect;

	// return early if (distance > radius)
	if (expDist > expRadius)
		return;

	// expEdgeEffect should be in [0, 1], so expRadius >= expDist >= expDist*expEdgeEffect
	assert(expRadius >= expRim);

	// expMod will also be in [0, 1], no negatives
	// TODO: damage attenuation for underwater units from surface explosions?

	// avoid float calculations when not needed, these can introduce
	// tiny errors where a unit then survives on 0.0001 health
	const float expDistanceMod = expEdgeEffect == 1.0f || expDist < 1.0f
		? 1.0f
		: (expRadius + 0.001f - expDist) / (expRadius + 0.001f - expRim)
	;
	const float modImpulseScale = CalcImpulseScale(damages, expDistanceMod);

	// NOTE: if an explosion occurs right underneath a
	// unit's map footprint, it might cause damage even
	// if the unit's collision volume is greatly offset
	// (because CQuadField coverage is based exclusively
	// on unit->radius, so the DoDamage() iteration will
	// include units that should not be touched)

	const float3 impulseDir = (volPos - expPos).SafeNormalize();
	const float3 expImpulse = impulseDir * modImpulseScale;

	DamageArray expDamages = damages * expDistanceMod;

	if (expDist < (expSpeed * DIRECT_EXPLOSION_DAMAGE_SPEED_SCALE)) {
		// damage directly
		unit->DoDamage(expDamages, expImpulse, owner, weaponDefID, projectileID);
	} else {
		// damage later
		waitingDamages[(gs->frameNum + int(expDist / expSpeed) - (DIRECT_EXPLOSION_DAMAGE_SPEED_SCALE - 1)) & (waitingDamages.size() - 1)].emplace_back(std::move(expDamages), expImpulse, ((owner != nullptr)? owner->id: -1), unit->id, weaponDefID, projectileID);
	}
}

void CGameHelper::DoExplosionDamage(
	CFeature* feature,
	CUnit* owner,
	const float3& expPos,
	const float expRadius,
	const float expEdgeEffect,
	const DamageArray& damages,
	const int weaponDefID,
	const int projectileID
) {
	RECOIL_DETAILED_TRACY_ZONE;
	assert(feature != nullptr);

	const LocalModelPiece* lhp = feature->GetLastHitPiece(gs->frameNum);
	const CollisionVolume* vol = feature->GetCollisionVolume(lhp);

	const float3& lhpPos = (lhp != nullptr && vol == lhp->GetCollisionVolume())? lhp->GetAbsolutePos(): ZeroVector;
	const float3& volPos = vol->GetWorldSpacePos(feature, lhpPos);

	const float expDist = (expRadius != 0.0f) ? vol->GetPointSurfaceDistance(feature, nullptr, expPos) : 0.0f;
	const float expRim = expDist * expEdgeEffect;

	if (expDist > expRadius)
		return;

	assert(expRadius >= expRim);

	const float expDistanceMod = expEdgeEffect == 1.0f || expDist < 1.0f
		? 1.0f
		: (expRadius + 0.001f - expDist) / (expRadius + 0.001f - expRim)
	;
	const float modImpulseScale = CalcImpulseScale(damages, expDistanceMod);

	const float3 impulseDir = (volPos - expPos).SafeNormalize();
	const float3 expImpulse = impulseDir * modImpulseScale;

	feature->DoDamage(damages * expDistanceMod, expImpulse, owner, weaponDefID, projectileID);
}



void CGameHelper::DamageObjectsInExplosionRadius(
	const CExplosionParams& params,
	const float expRad,
	const int weaponDefID
) {
	RECOIL_DETAILED_TRACY_ZONE;
	static std::vector<CUnit*> unitCache;
	static std::vector<CFeature*> featureCache;

	const unsigned int oldNumUnits = unitCache.size();
	const unsigned int oldNumFeatures = featureCache.size();

	quadField.GetUnitsAndFeaturesColVol(params.pos, expRad, unitCache, featureCache);

	// Solid cover that was struck takes the blast wherever its volume says it is.
	if (params.hitObject.HasStored<CFeature>()) {
		CFeature* struck = params.hitObject.GetTyped<CFeature>();
		if (struck->def->occludesLos && std::find(featureCache.begin() + oldNumFeatures, featureCache.end(), struck) == featureCache.end())
			featureCache.push_back(struck);
	}

	const unsigned int newNumUnits = unitCache.size();
	const unsigned int newNumFeatures = featureCache.size();

	// damage all units within the explosion radius
	// NOTE:
	//   this can recursively trigger ::Explosion() again
	//   which would overwrite our object cache if we did
	//   not keep track of end-markers --> certain objects
	//   would not be damaged AT ALL (!)
	for (unsigned int n = oldNumUnits; n < newNumUnits; n++)
		DoExplosionDamage(unitCache[n], params.owner, params.pos, expRad, params.explosionSpeed, params.edgeEffectiveness, params.ignoreOwner, params.damages, weaponDefID, params.projectileID);

	unitCache.resize(oldNumUnits);

	// damage all features within the explosion radius
	for (unsigned int n = oldNumFeatures; n < newNumFeatures; n++)
		DoExplosionDamage(featureCache[n], params.owner, params.pos, expRad, params.edgeEffectiveness, params.damages, weaponDefID, params.projectileID);

	featureCache.resize(oldNumFeatures);
}

void CGameHelper::Explosion(const CExplosionParams& params) {
	RECOIL_DETAILED_TRACY_ZONE;
	const DamageArray& damages = params.damages;

	// if weaponDef is NULL, this is a piece-explosion
	// (implicit damage-type -DAMAGE_EXPLOSION_DEBRIS)
	const WeaponDef* weaponDef = params.weaponDef;

	const int weaponDefID = (weaponDef != nullptr)? weaponDef->id: -CSolidObject::DAMAGE_EXPLOSION_DEBRIS;
	const int explosionID = (weaponDef != nullptr)? weaponDef->impactExplosionGeneratorID: CExplosionGeneratorHandler::EXPGEN_ID_STANDARD;


	const float craterAOE = std::max(1.0f, params.craterAreaOfEffect);
	const float damageAOE = std::max(1.0f, params.damageAreaOfEffect);

	const float realHeight = CGround::GetHeightReal(params.pos);
	const float altitude = (params.pos).y - realHeight;

	// NOTE: event triggers before damage is applied to objects
	const bool noGfx = eventHandler.Explosion(weaponDefID, weaponDef, params);

	if (luaUI != nullptr && weaponDef != nullptr)
		luaUI->ShockFront(params.pos, weaponDef->cameraShake, damageAOE);

	if (params.impactOnly) {
		if (params.hitObject.HasStored<CUnit>()) {
			DoExplosionDamage(
				params.hitObject.GetTyped<CUnit>(),
				params.owner,
				params.pos,
				0.0f,
				params.explosionSpeed,
				params.edgeEffectiveness,
				params.ignoreOwner,
				params.damages,
				weaponDefID,
				params.projectileID
			);
		}

		if (params.hitObject.HasStored<CFeature>()) {
			DoExplosionDamage(
				params.hitObject.GetTyped<CFeature>(),
				params.owner,
				params.pos,
				0.0f,
				params.edgeEffectiveness,
				params.damages,
				weaponDefID,
				params.projectileID
			);
		}
	} else {
		DamageObjectsInExplosionRadius(params, damageAOE, weaponDefID);

		// deform the map if the explosion was above-ground
		// (but had large enough radius to touch the ground)
		if (altitude >= -1.0f) {
			if (params.damageGround && !mapDamage->Disabled() && (craterAOE > altitude) && (damages.craterMult > 0.0f)) {
				// limit the depth somewhat
				const float craterDepth = damages.GetDefault() * (1.0f - (altitude / craterAOE));
				const float damageDepth = std::min(craterAOE * 10.0f, craterDepth);
				const float craterStrength = (damageDepth + damages.craterBoost) * damages.craterMult;
				const float craterRadius = craterAOE - altitude;

				mapDamage->Explosion(params.pos, craterStrength, craterRadius, params.maxGroundDeformation);
			}
		}
	}

	if (!noGfx) {
		explGenHandler.GenExplosion(
			explosionID,
			params.pos,
			params.dir,
			damages.GetDefault(),
			damageAOE,
			params.gfxMod,
			params.owner,
			params.hitObject
		);
	}

	CExplosionCreator::FireExplosionEvent(params);

	{
		RECOIL_DETAILED_TRACY_ZONE;
		if (weaponDef == nullptr)
			return;

		const GuiSoundSet& soundSet = weaponDef->hitSound;

		const unsigned int soundFlags = CCustomExplosionGenerator::GetFlagsFromHeight(params.pos.y, realHeight);
		const unsigned int soundMask = CCustomExplosionGenerator::CEG_SPWF_WATER | CCustomExplosionGenerator::CEG_SPWF_UNDERWATER;

		// 0 or 1, use regular sound if explosion went off in voidwater
		const int soundNum = ((soundFlags & soundMask) != 0);
		const int soundID = soundSet.getID(soundNum);

		if (soundID <= 0)
			return;

		Channels::Battle->PlaySample(soundID, params.pos, soundSet.getVolume(soundNum));
	}
}



//////////////////////////////////////////////////////////////////////
// Spatial unit queries
//////////////////////////////////////////////////////////////////////

/**
 * @brief Generic spatial unit query.
 *
 * Filter should implement two methods:
 *  - bool Team(int allyTeam): returns true if this allyteam should be considered
 *  - bool Unit(const CUnit*): returns true if the unit should be returned
 *
 * Query should implement three methods:
 *  - float3 GetPos(): returns the center of the (circular) search area
 *  - float GetRadius(): returns the radius of the search area
 *  - void AddUnit(const CUnit*): add the unit to the result
 *
 * The area as returned by Query is approximate; exact circular filtering
 * should be implemented in the Query object if desired.
 * (It isn't necessary for e.g. GetClosest** methods.)
 */
static bool SupportedEmptyUnitQuery(const float3& pos, float radius)
{
	return std::isfinite(pos.x) && std::isfinite(pos.y) && std::isfinite(pos.z) && std::isfinite(radius) && radius >= 0.0f;
}

template<typename TFilter>
static bool HasEligibleQuadUnits(TFilter& filter, const float3& pos, float radius)
{
	QuadFieldUnitQueryRectangle region;
	bool regionPrepared = false;
	bool regionSupported = false;
	for (int t = 0; t < teamHandler.ActiveAllyTeams(); ++t) {
		if (!filter.Team(t) || !QuadFieldMayHaveUnitsInAllyTeam(quadField, t))
			continue;
		if (!regionPrepared) {
			regionSupported = QuadFieldGetUnitQueryRectangle(quadField, pos, radius, region);
			regionPrepared = true;
		}
		if (!regionSupported || QuadFieldMayHaveUnitsInAllyTeam(quadField, t, region))
			return true;
	}
	return false;
}

template<bool rejectEmptyTeams = false, bool nearestRings = false, typename TFilter, typename TQuery>
static inline void QueryUnits(TFilter filter, TQuery& query)
{
	if constexpr (rejectEmptyTeams) {
		if (SupportedEmptyUnitQuery(query.pos, query.radius) && !HasEligibleQuadUnits(filter, query.pos, query.radius)) {
			// Keep the original query generation, including for an empty search.
			gs->GetTempNum();
			return;
		}
	}

	if constexpr (nearestRings) {
		QuadFieldUnitQueryRectangle area;
		if (query.pos.x >= 0 && query.pos.x <= float3::maxxpos && query.pos.z >= 0 && query.pos.z <= float3::maxzpos
			&& QuadFieldGetUnitQueryRectangle(quadField, query.pos, query.radius, area)) {
			const int tempNum = gs->GetTempNum();
			VisitNearestUnitQuads(quadField, query.pos, query.radius, area, quadField.GetMaxSolidMidPosOffset(), [&](int qi) {
				const auto& quad = quadField.GetQuad(qi);
				for (int t = 0; t < teamHandler.ActiveAllyTeams(); ++t) {
					if (!filter.Team(t)) continue;
					for (CUnit* u: quad.teamUnits[t]) {
						if (u->tempNum == tempNum) continue;
						u->tempNum = tempNum;
						if (!query.Reject(u) && filter.Unit(u)) query.AddUnit(u);
					}
				}
			}, [&] { return query.closeSqDist; });
			if (!query.tied)
				return;
			// Equal distances depend on legacy team / quad / insertion order.
			// Replay that order only when the final minimum is shared.
			query.closeSqDist = query.sqRadius;
			query.closeUnit = nullptr;
			query.tied = false;
		}
	}

	QuadFieldQuery qfQuery;
	quadField.GetQuads(qfQuery, query.pos, query.radius);
	const int tempNum = gs->GetTempNum();

	for (int t = 0; t < teamHandler.ActiveAllyTeams(); ++t) { //FIXME
		if (!filter.Team(t))
			continue;

		for (const int qi: *qfQuery.quads) {
			const auto& allyTeamUnits = quadField.GetQuad(qi).teamUnits[t];

			for (CUnit* u: allyTeamUnits) {
				if (u->tempNum == tempNum)
					continue;

				u->tempNum = tempNum;

				// cheap exact rejection before the (LOS) filter, if the query has one
				if constexpr (requires { query.Reject(u); }) {
					if (query.Reject(u))
						continue;
				}

				if (!filter.Unit(u))
					continue;

				query.AddUnit(u);
			}
		}
	}
}


namespace {
	namespace Filter {

		/**
		 * Base class for Filter::Friendly and Filter::Enemy.
		 */
		struct Base
		{
			const int searchAllyteam;
			Base(int at) : searchAllyteam(at) {}
		};

		/**
		 * Look for friendly units only.
		 * All units are included by default.
		 */
		struct Friendly : public Base
		{
		public:
			Friendly(const CUnit* exclUnit, int allyTeam) : Base(allyTeam), excludeUnit(exclUnit) {}
			bool Team(int allyTeam) { return teamHandler.Ally(searchAllyteam, allyTeam); }
			bool Unit(const CUnit* unit) { return (unit != excludeUnit); }
		protected:
			const CUnit* excludeUnit;
		};

		/**
		 * Look for enemy units only.
		 * All units are included by default.
		 */
		struct Enemy : public Base
		{
		public:
			Enemy(const CUnit* exclUnit, int allyTeam) : Base(allyTeam), excludeUnit(exclUnit) {}
			bool Team(int allyTeam) { return !teamHandler.Ally(searchAllyteam, allyTeam); }
			bool Unit(const CUnit* unit) { return (unit != excludeUnit && !unit->IsNeutral()); }
		protected:
			const CUnit* excludeUnit;
		};

		/**
		 * Look for enemy units which are in LOS/Radar only.
		 */
		struct Enemy_InLos : public Enemy
		{
			Enemy_InLos(const CUnit* exclUnit, int allyTeam) : Enemy(exclUnit, allyTeam) {}
			bool Unit(const CUnit* u) {
				return (u->losStatus[searchAllyteam] & (LOS_INLOS | LOS_INRADAR) && Enemy::Unit(u));
			}
		};

		/**
		 * Look for enemy aircraft which are in LOS/Radar only.
		 */
		struct EnemyAircraft : public Enemy_InLos
		{
			EnemyAircraft(const CUnit* exclUnit, int allyTeam) : Enemy_InLos(exclUnit, allyTeam) {}
			bool Unit(const CUnit* u) {
				return (u->unitDef->canfly && (modInfo.fireAtCrashing || !u->IsCrashing()) && Enemy_InLos::Unit(u));
			}
		};

		/**
		 * Look for units of any team. Enemy units must be in LOS/Radar.
		 *
		 * NOT SYNCED
		 */
		struct Friendly_All_Plus_Enemy_InLos_NOT_SYNCED
		{
			bool Team(int) const { return true; }
			bool Unit(const CUnit* u) const {
				return (u->allyteam == gu->myAllyTeam) ||
					   (u->losStatus[gu->myAllyTeam] & (LOS_INLOS | LOS_INRADAR)) ||
					   gu->spectatingFullView;
			}
		};

	} // end of namespace Filter


	namespace Query {

		/**
		 * Base class for Query objects, containing the basic methods needed by
		 * QueryUnits which defined the search area.
		 */
		struct Base
		{
			const float3& pos;
			const float radius;
			const float sqRadius;
			Base(const float3& pos, float searchRadius) :
				pos(pos), radius(searchRadius), sqRadius(searchRadius * searchRadius) {}
		};

		/**
		 * Return the closest unit.
		 */
		struct ClosestUnit : public Base, public NearestUnitResult<CUnit>
		{
		public:
			ClosestUnit(const float3& pos, float searchRadius) :
				Base(pos, searchRadius), NearestUnitResult<CUnit>(sqRadius) {}

			void AddUnit(CUnit* u) {
				const float sqDist = (pos - u->midPos).SqLength2D();
				Consider(u, sqDist);
			}

			/**
			 * A unit already farther than the current best can never be added
			 * (closeSqDist only shrinks), so QueryUnits skips the filter for
			 * it. The result, including tie order, is unchanged. Queries that
			 * measure from another position must override this.
			 */
			bool Reject(const CUnit* u) const {
				return (pos - u->midPos).SqLength2D() > closeSqDist;
			}

			CUnit* GetClosestUnit() const { return closeUnit; }
		};

		/**
		 * Return the closest unit which CMobileCAI::IsValidTarget accepts, so
		 * that CMobileCAI and CAirCAI skip invalid targets (e.g. noChaseCategory).
		 * The distance is tested first since IsValidTarget is the expensive part.
		 */
		struct ClosestValidTarget : public ClosestUnit
		{
			const CMobileCAI* const cai;

			ClosestValidTarget(const float3& pos, float searchRadius, const CMobileCAI* cai) :
				ClosestUnit(pos, searchRadius), cai(cai) {}

			void AddUnit(CUnit* u) {
				const float sqDist = (pos - u->midPos).SqLength2D();
				if (sqDist <= closeSqDist && cai->IsValidTarget(u, nullptr)) {
					Consider(u, sqDist);
				}
			}
		};

		/**
		 * Return the closest unit, using GetUnitErrorPos
		 * instead of the unit's actual position.
		 *
		 * NOT SYNCED
		 */
		struct ClosestUnit_ErrorPos_NOT_SYNCED : public ClosestUnit
		{
			ClosestUnit_ErrorPos_NOT_SYNCED(const float3& pos, float searchRadius) :
				ClosestUnit(pos, searchRadius) {}

			// measures from the error position, not midPos
			bool Reject(const CUnit*) const { return false; }

			void AddUnit(CUnit* u) {
				float3 unitPos;
				if (gu->spectatingFullView) {
					unitPos = u->midPos;
				} else {
					unitPos = u->GetErrorPos(gu->myAllyTeam);
				}
				const float sqDist = (pos - unitPos).SqLength2D();
				if (sqDist <= closeSqDist) {
					closeSqDist = sqDist;
					closeUnit = u;
				}
			}
		};

		/**
		 * Returns the closest unit (3D) which may have LOS on the search position.
		 * LOS is spherical in the context of this query. Whether the unit actually has
		 * LOS depends on nearby obstacles.
		 *
		 * Search area just needs to touch the unit's radius: this query includes the
		 * target unit's radius.
		 *
		 * If checkSightDist is false then the LOS test is skipped.
		 */
		struct ClosestUnit_InLos : public Base
		{
		protected:
			float closeDist;
			CUnit* closeUnit;
			const bool checkSightDist;

		public:
			ClosestUnit_InLos(const float3& pos, float searchRadius, bool checkSightDistance) :
				Base(pos, searchRadius + unitHandler.MaxUnitRadius()),
				closeDist(searchRadius), closeUnit(nullptr), checkSightDist(checkSightDistance) {}

			void AddUnit(CUnit* u) {
				// FIXME: use volumeBoundingRadius?
				// (more for consistency than need)
				const float dist = pos.distance(u->midPos) - u->radius;

				if (dist <= closeDist && (!checkSightDist || (dist <= u->losRadius))) {
					closeDist = dist;
					closeUnit = u;
				}
			}

			CUnit* GetClosestUnit() const { return closeUnit; }
		};

		/**
		 * Returns the closest unit (2D) which may have LOS on the search position.
		 * Whether it actually has LOS depends on nearby obstacles.
		 *
		 * If checkSightDist is false then the LOS test is skipped.
		 */
		struct ClosestUnit_InLos_Cylinder : public ClosestUnit
		{
			const bool checkSightDist;

			ClosestUnit_InLos_Cylinder(const float3& pos, float searchRadius, bool checkSightDistance) :
				ClosestUnit(pos, searchRadius), checkSightDist(checkSightDistance) {}

			void AddUnit(CUnit* u) {
				const float sqDist = (pos - u->midPos).SqLength2D();

				if (sqDist <= closeSqDist && (!checkSightDist || sqDist <= Square(u->losRadius))) {
					Consider(u, sqDist);
				}
			}
		};

		/**
		 * Return the unitIDs of all units exactly within the search area.
		 */
		struct AllUnitsById : public Base
		{
		protected:
			vector<int>& found;

		public:
			AllUnitsById(const float3& pos, float searchRadius, vector<int>& found) :
				Base(pos, searchRadius), found(found) {}

			void AddUnit(CUnit* u) {
				if ((pos - u->midPos).SqLength2D() <= sqRadius) {
					found.push_back(u->id);
				}
			}
		};

	} // end of namespace Query
} // end of namespace



size_t CGameHelper::GenerateWeaponTargets(const CWeapon* weapon, const CUnit* avoidUnit, std::vector<std::pair<float, CUnit*>>& targets)
{
	spring::frame_stage::Measure measure(spring::frame_stage::Stage::WeaponTargetSearch);
	const CUnit*  weaponOwner = weapon->owner;
	const CUnit* lastAttacker = ((weaponOwner->lastAttackFrame + 200) <= gs->frameNum) ? weaponOwner->lastAttacker : nullptr;

	const      WeaponDef* weaponDef = weapon->weaponDef;
	const DynDamageArray* weaponDmg = weapon->damages;

	const float3& ownerPos = weaponOwner->pos;
	const float3 testPos;

	const float aimPosHeight = weapon->aimFromPos.y;
	const float minMapHeight = std::max(0.0f, readMap->GetCurrMinHeight());

	// how much damage the weapon deals over 1 second
	const float secDamage = weaponDmg->GetDefault() * weapon->salvoSize / weapon->reloadTime * GAME_SPEED;
	const float heightMod = weaponDef->heightmod;

	const float3 worldMainDir = weapon->weaponDir;
	const float weaponAimAdjustPriority = weapon->weaponAimAdjustPriority;

	const float  baseRange = weapon->range;
	const float rangeBoost = weapon->autoTargetRangeBoost;
	// find theoretical maximum range based on height above lowest point on map
	// const float scanRadius = weapon->GetRange2D(rangeBoost, (minMapHeight - aimPosHeight) * heightMod);
	const float scanRadius = baseRange + rangeBoost + (aimPosHeight - minMapHeight) * heightMod;

	// [0] := default, [1,2,3,4,5,6] := target is {avoidee, in bad category, crashing, last attacker, paralyzed, outside unboosted range}
	constexpr float tgtPriorityMults[] = {1.0f, 10.0f, 100.0f, 1000.0f, 0.5f, 4.0f, 100000.0f};

	const bool paralyzer = (weaponDmg->paralyzeDamageTime != 0);

	auto enemyTeams = Filter::Enemy(nullptr, weaponOwner->allyteam);
	if (SupportedEmptyUnitQuery(ownerPos, scanRadius) && !HasEligibleQuadUnits(enemyTeams, ownerPos, scanRadius)) {
		targets.clear();
		targets.reserve(32);
		gs->GetTempNum();
		return 0;
	}

	// copy on purpose since the below calls lua
	QuadFieldQuery qfQuery;
	quadField.GetQuads(qfQuery, ownerPos, scanRadius);

	targets.clear();
	targets.reserve(32);

	const int tempNum = gs->GetTempNum();

	for (int t = 0; t < teamHandler.ActiveAllyTeams(); ++t) {
		if (teamHandler.Ally(weaponOwner->allyteam, t))
			continue;

		for (const int qi: *qfQuery.quads) {
			const std::vector<CUnit*>& allyTeamUnits = quadField.GetQuad(qi).teamUnits[t];

			for (CUnit* targetUnit: allyTeamUnits) {
				if (targetUnit->tempNum == tempNum)
					continue;

				targetUnit->tempNum = tempNum;

				if (!weapon->TestTarget(testPos, SWeaponTarget(targetUnit)))
					continue;

				const unsigned short targetLOSState = targetUnit->losStatus[weaponOwner->allyteam];

				float targetPriority = tgtPriorityMults[(targetUnit == avoidUnit) * 1];
				float3 targetPos;

				if (targetLOSState & LOS_INLOS) {
					targetPos = targetUnit->aimPos;
				} else if (targetLOSState & LOS_INRADAR) {
					targetPos = weapon->GetUnitPositionWithError(targetUnit);
					targetPriority *= tgtPriorityMults[1];
				} else {
					continue;
				}

				const float modRange = weapon->GetRange2D(rangeBoost, (targetPos.y - aimPosHeight) * heightMod);
				const float sqDist2D = ownerPos.SqDistance2D(targetPos);

				if (sqDist2D > Square(modRange))
					continue;

				const float3 worldTargetDir = (targetPos - ownerPos).SafeNormalize();
				const float angleOffset =  (1.f - worldMainDir.dot(worldTargetDir));
				const float angleMod = angleOffset * weaponAimAdjustPriority + 1.f;

				// Strengthen focus towards the front, desire should weaken quadratically rather
				// than linearly otherwise target distance can too easily cause units to choose a
				// target that requires turning around to fire at.
				const float angleMul = angleMod*angleMod;

				const float dist2D = math::sqrt(sqDist2D);
				const float rangeMul = (dist2D * weaponDef->proximityPriority + modRange * 0.4f + 100.0f);
				const float damageMul = std::max(0.0001f, weaponDmg->Get(targetUnit->armorType) * targetUnit->curArmorMultiple);

				targetPriority *= angleMul;
				targetPriority *= rangeMul;
				targetPriority *= tgtPriorityMults[(dist2D > baseRange) * 6];

				if (targetLOSState & LOS_INLOS) {
					targetPriority *= (secDamage + targetUnit->health);

					if (paralyzer && targetUnit->paralyzeDamage > (modInfo.paralyzeOnMaxHealth? targetUnit->maxHealth: targetUnit->health))
						targetPriority *= tgtPriorityMults[5];

					if (weapon->hasTargetWeight)
						targetPriority *= weapon->TargetWeight(targetUnit);

				} else {
					targetPriority *= (secDamage + 10000.0f);
				}

				if (targetLOSState & LOS_PREVLOS) {
					targetPriority /= (damageMul * targetUnit->power);
					targetPriority *= tgtPriorityMults[((targetUnit->category & weapon->badTargetCategory) != 0) * 2];
					targetPriority *= tgtPriorityMults[(targetUnit->IsCrashing()) * 3];
					targetPriority *= tgtPriorityMults[(targetUnit == lastAttacker) * 4];
				}

				targets.emplace_back(targetPriority, targetUnit);
			}
		}
	}

	// What the event clients allow of them, asked for all of them at once.
	if (!targets.empty()) {
		thread_local std::vector<int> targetIDs;
		thread_local std::vector<float> targetPriorities;
		thread_local std::vector<unsigned char> allowed;
		// a client's callin may search again: this search's lists are its own while it asks
		std::vector<int> ids;
		std::vector<float> priorities;
		std::vector<unsigned char> allows;
		ids.swap(targetIDs);
		priorities.swap(targetPriorities);
		allows.swap(allowed);
		ids.clear();
		priorities.clear();
		for (const auto& [priority, unit]: targets) {
			ids.push_back(unit->id);
			priorities.push_back(priority);
		}
		allows.assign(targets.size(), 1);
		eventHandler.AllowWeaponTargets(weaponOwner->id, weapon->weaponNum, weaponDef->id, ids.data(), priorities.data(), allows.data(), targets.size());

		size_t kept = 0;
		for (size_t i = 0; i < targets.size(); ++i) {
			if (allows[i] != 0)
				targets[kept++] = {priorities[i], targets[i].second};
		}
		targets.resize(kept);
		ids.swap(targetIDs);
		priorities.swap(targetPriorities);
		allows.swap(allowed);
	}

	{
		spring::frame_stage::Measure sort(spring::frame_stage::Stage::WeaponTargetSort);
		std::stable_sort(targets.begin(), targets.end(), [](const std::pair<float, CUnit*>& a, const std::pair<float, CUnit*>& b) { return (a.first < b.first); });
	}
	return (targets.size());
}



CUnit* CGameHelper::GetClosestUnit(const float3& pos, float searchRadius)
{
	RECOIL_DETAILED_TRACY_ZONE;
	Query::ClosestUnit_ErrorPos_NOT_SYNCED q(pos, searchRadius);
	QueryUnits(Filter::Friendly_All_Plus_Enemy_InLos_NOT_SYNCED(), q);
	return q.GetClosestUnit();
}

CUnit* CGameHelper::GetClosestEnemyUnit(const CUnit* excludeUnit, const float3& pos, float searchRadius, int searchAllyteam)
{
	RECOIL_DETAILED_TRACY_ZONE;
	Query::ClosestUnit q(pos, searchRadius);
	QueryUnits<true, true>(Filter::Enemy_InLos(excludeUnit, searchAllyteam), q);
	return q.GetClosestUnit();
}

namespace {
	/**
	 * The enemies of one ally team that Filter::Enemy_InLos passes, per quad in
	 * QueryUnits' team and insertion order, filed the first time a query of the
	 * batch visits the quad and read again by the batch's later queries.
	 */
	struct VisibleEnemies {
		struct Entry { float3 midPos; CUnit* unit; };

		std::vector<Entry> entries;       // each filed quad's run, in filing order
		std::vector<std::uint32_t> first; // per quad: where its run starts
		std::vector<std::uint32_t> count; // per quad: its length
		std::vector<std::uint32_t> stamp; // per quad: the batch that filed it
		std::uint32_t batch = 0;
		// the GetClosestEnemyUnits call that filed them: 64 bits, so it never comes round to a
		// dormant thread's old value (on a wrap, every thread's is cleared all the same)
		std::uint64_t call = 0;
		int allyTeam = -1;

		void Reset(int team) {
			const size_t quads = size_t(quadField.GetNumQuadsX()) * quadField.GetNumQuadsZ();
			if (stamp.size() != quads) {
				first.assign(quads, 0);
				count.assign(quads, 0);
				stamp.assign(quads, 0);
				batch = 0;
			}
			if (++batch == 0) {
				std::fill(stamp.begin(), stamp.end(), 0);
				batch = 1;
			}
			entries.clear();
			allyTeam = team;
		}

		template<typename Visit>
		void Quad(int q, Visit&& visit) {
			if (stamp[q] != batch) {
				stamp[q] = batch;
				first[q] = entries.size();
				Filter::Enemy_InLos filter(nullptr, allyTeam);
				const auto& quad = quadField.GetQuad(q);
				for (int t = 0; t < teamHandler.ActiveAllyTeams(); ++t) {
					if (!filter.Team(t))
						continue;
					for (CUnit* u: quad.teamUnits[t]) {
						if (filter.Unit(u))
							entries.push_back({u->midPos, u});
					}
				}
				count[q] = entries.size() - first[q];
			}
			for (std::uint32_t i = first[q], end = first[q] + count[q]; i < end; ++i)
				visit(entries[i]);
		}
	};
}

void CGameHelper::GetClosestEnemyUnits(const CUnit* const* units, const float* radii, size_t count, CUnit** closest)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// One walk is read-only (quads, LOS states, unit positions), so the walks run
	// on the worker threads, each thread with its own lazily filed quads. What a
	// walk cannot answer (outside the map, an unsupported query, an exact tie)
	// asks the single query afterwards on this thread, in the queries' order.
	struct Walk { size_t query; QuadFieldUnitQueryRectangle area; };
	enum Answer : std::uint8_t { Walked = 0, Single = 1 };
	static std::vector<size_t> order;
	static std::vector<Walk> walks;
	static std::vector<std::uint8_t> answer;
	static std::array<VisibleEnemies, ThreadPool::MAX_THREADS> enemies;
	static std::uint64_t call = 0;

	// by ally team, each team's queries in their order
	order.resize(count);
	for (size_t i = 0; i < count; ++i)
		order[i] = i;
	std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return units[a]->allyteam < units[b]->allyteam; });

	walks.clear();
	answer.assign(count, Walked);
	for (const size_t i: order) {
		const CUnit* unit = units[i];
		const float3& pos = unit->pos;
		const float radius = radii[i];
		QuadFieldUnitQueryRectangle area;

		// what QueryUnits<true, true> walks in rings; anything else asks it
		if (!(pos.x >= 0 && pos.x <= float3::maxxpos && pos.z >= 0 && pos.z <= float3::maxzpos &&
			SupportedEmptyUnitQuery(pos, radius) && QuadFieldGetUnitQueryRectangle(quadField, pos, radius, area))) {
			answer[i] = Single;
			continue;
		}
		// QueryUnits<true>'s empty-area check: no eligible unit in the area, no walk
		Filter::Enemy_InLos eligible(unit, unit->allyteam);
		if (!HasEligibleQuadUnits(eligible, pos, radius)) {
			closest[i] = nullptr;
			continue;
		}
		walks.push_back({i, area});
	}

	if (++call == 0) {
		for (VisibleEnemies& filed: enemies)
			filed.call = 0;
		call = 1;
	}
	const float maxOffset = quadField.GetMaxSolidMidPosOffset();
	const auto walk = [&](const Walk& w) {
		const size_t i = w.query;
		const CUnit* unit = units[i];
		const float3& pos = unit->pos;
		const float radius = radii[i];
		VisibleEnemies& filed = enemies[ThreadPool::GetThreadNum()];
		if (filed.call != call || filed.allyTeam != unit->allyteam) {
			filed.Reset(unit->allyteam);
			filed.call = call;
		}

		// Query::ClosestUnit's test and NearestUnitResult::Consider; a unit filed
		// under several quads is the same unit again, never a tie with itself
		NearestUnitResult<CUnit> best(radius * radius);
		VisitNearestUnitQuads(quadField, pos, radius, w.area, maxOffset, [&](int q) {
			filed.Quad(q, [&](const VisibleEnemies::Entry& e) {
				const float sqDist = (pos - e.midPos).SqLength2D();
				if (sqDist > best.closeSqDist || e.unit == best.closeUnit)
					return;
				best.Consider(e.unit, sqDist);
			});
		}, [&] { return best.closeSqDist; });

		// equal distances take the legacy team / quad / insertion order
		closest[i] = best.closeUnit;
		answer[i] = best.tied ? Single : Walked;
	};
	// Consecutive walks share a thread's filed quads: a few runs per thread.
	const size_t runs = std::min(walks.size(), size_t(ThreadPool::GetNumThreads()) * 4);
	// (a caller on a worker thread walks them itself)
	if (runs <= 1 || ThreadPool::GetThreadNum() != 0) {
		for (const Walk& w: walks)
			walk(w);
	} else {
		for_mt(0, int(runs), [&](const int r) {
			const size_t from = walks.size() * r / runs, to = walks.size() * (r + 1) / runs;
			for (size_t k = from; k < to; ++k)
				walk(walks[k]);
		});
	}

	// No unit is stamped in a walk, so no query generation is drawn: gs->tempNum's
	// value is never compared across queries (unsynced code draws generations too).
	// The single queries run in the queries' own order.
	for (size_t i = 0; i < count; ++i) {
		if (answer[i] == Single)
			closest[i] = GetClosestEnemyUnit(units[i], units[i]->pos, radii[i], units[i]->allyteam);
	}
}

CUnit* CGameHelper::GetClosestValidTarget(const float3& pos, float searchRadius, int searchAllyteam, const CMobileCAI* cai)
{
	RECOIL_DETAILED_TRACY_ZONE;
	Query::ClosestValidTarget q(pos, searchRadius, cai);
	QueryUnits<true, true>(Filter::Enemy_InLos(nullptr, searchAllyteam), q);
	return q.GetClosestUnit();
}

CUnit* CGameHelper::GetClosestEnemyUnitNoLosTest(
	const CUnit* excludeUnit,
	const float3& searchPos,
	float searchRadius,
	int searchAllyteam,
	bool sphereDistTest,
	bool checkSightDist
) {
	RECOIL_DETAILED_TRACY_ZONE;
	CUnit* closestUnit = nullptr;

	if (sphereDistTest) {
		// includes target radius
		Query::ClosestUnit_InLos q(searchPos, searchRadius, checkSightDist);
		QueryUnits<true>(Filter::Enemy(excludeUnit, searchAllyteam), q);
		closestUnit = q.GetClosestUnit();
	} else {
		// excludes target radius
		Query::ClosestUnit_InLos_Cylinder q(searchPos, searchRadius, checkSightDist);
		QueryUnits<true, true>(Filter::Enemy(excludeUnit, searchAllyteam), q);
		closestUnit = q.GetClosestUnit();
	}

	return closestUnit;
}

CUnit* CGameHelper::GetClosestFriendlyUnit(const CUnit* excludeUnit, const float3& pos, float searchRadius, int searchAllyteam)
{
	RECOIL_DETAILED_TRACY_ZONE;
	Query::ClosestUnit q(pos, searchRadius);
	QueryUnits<false, true>(Filter::Friendly(excludeUnit, searchAllyteam), q);
	return q.GetClosestUnit();
}

CUnit* CGameHelper::GetClosestEnemyAircraft(const CUnit* excludeUnit, const float3& pos, float searchRadius, int searchAllyteam)
{
	RECOIL_DETAILED_TRACY_ZONE;
	Query::ClosestUnit q(pos, searchRadius);
	QueryUnits<false, true>(Filter::EnemyAircraft(excludeUnit, searchAllyteam), q);
	return q.GetClosestUnit();
}

size_t CGameHelper::GetEnemyUnits(const float3& pos, float searchRadius, int searchAllyteam, std::vector<int>& found)
{
	RECOIL_DETAILED_TRACY_ZONE;
	found.clear();
	found.reserve(128);

	Query::AllUnitsById q(pos, searchRadius, found);
	QueryUnits(Filter::Enemy_InLos(nullptr, searchAllyteam), q);

	return (found.size());
}

size_t CGameHelper::GetEnemyUnitsNoLosTest(const float3& pos, float searchRadius, int searchAllyteam, std::vector<int>& found)
{
	RECOIL_DETAILED_TRACY_ZONE;
	found.clear();
	found.reserve(128);

	Query::AllUnitsById q(pos, searchRadius, found);
	QueryUnits(Filter::Enemy(nullptr, searchAllyteam), q);

	return (found.size());
}


//////////////////////////////////////////////////////////////////////
// Miscellaneous (i.e. not yet categorized)
//////////////////////////////////////////////////////////////////////

namespace {
	template <typename ExcludeCallable>
	void BuggerOffImpl(const float3& pos, float radius, bool spherical, bool forced, int teamId, ExcludeCallable test)
	{
		// copy on purpose since BuggerOff can call risky stuff
		QuadFieldQuery qfQuery;
		quadField.GetUnitsExact(qfQuery, pos, radius + SQUARE_SIZE, spherical);
		const int allyTeamId = teamHandler.AllyTeam(teamId);

		for (CUnit* u : *qfQuery.units) {
			if (test(u))
				continue;

			// don't send BuggerOff commands to enemy units
			if (!teamHandler.Ally(u->allyteam, allyTeamId) && !teamHandler.Ally(allyTeamId, u->allyteam))
				continue;
			if (!forced && (u->moveType->IsPushResistant() || u->UsingScriptMoveType()))
				continue;

			u->commandAI->BuggerOff(pos, radius + SQUARE_SIZE);
		}
	}
}

void CGameHelper::BuggerOff(const float3& pos, float radius, bool spherical, bool forced, int teamId, const CUnit* excludeUnit)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto testPredicate = [excludeUnit](const CUnit* u) { return u == excludeUnit; };

	::BuggerOffImpl(pos, radius, spherical, forced, teamId, testPredicate);
}

// version of bugger off that takes into account the unit's movedef footprint, which is what gets
// used to check for square testing for building other units.
void CGameHelper::BuggerOffRectangle(const float3& mins, const float3& maxs, bool forced, int teamId, const CUnit* excludeUnit)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const int bufferSize = (moveDefHandler.GetLargestFootPrintSizeH() + 1) * SQUARE_SIZE;
	const float3 min((mins.x - bufferSize), mins.y, (mins.z - bufferSize));
	const float3 max((maxs.x + bufferSize), maxs.y, (maxs.z + bufferSize));

	const float3 baseBufferOffLengths = (maxs - mins) * 0.5f;
	const float3 centreOfBuggerOff = mins + baseBufferOffLengths;
	const float baseBuggerOffRadius = baseBufferOffLengths.Length2D() + SQUARE_SIZE;

	// copy on purpose since BuggerOff can call risky stuff
	QuadFieldQuery qfQuery;
	quadField.GetUnitsExact(qfQuery, min, max);
	const int allyTeamId = teamHandler.AllyTeam(teamId);

	for (CUnit* u : *qfQuery.units) {
		if (u->unitDef->IsImmobileUnit()) { continue; }

		// apparently air units may not have a move def.
		const bool useMoveDef = (u->moveDef != nullptr);

		const float footPrintX = ((useMoveDef ? u->moveDef->xsizeh : u->xsize/2) + 1) * SQUARE_SIZE;
		const float footPrintZ = ((useMoveDef ? u->moveDef->zsizeh : u->zsize/2) + 1) * SQUARE_SIZE;

		if (u->pos.x + footPrintX < mins.x) { continue; }
		if (u->pos.z + footPrintZ < mins.z) { continue; }
		if (u->pos.x - footPrintX > maxs.x) { continue; }
		if (u->pos.z - footPrintZ > maxs.z) { continue; }

		if (u == excludeUnit)
			continue;

		// don't send BuggerOff commands to enemy units
		if (!teamHandler.Ally(u->allyteam, allyTeamId) && !teamHandler.Ally(allyTeamId, u->allyteam))
			continue;
		if (!forced && (u->moveType->IsPushResistant() || u->UsingScriptMoveType()))
			continue;

		const float footPrintRadius = math::sqrtf(footPrintX*footPrintX + footPrintZ*footPrintZ);
		const float buggerOffRadius = baseBuggerOffRadius + footPrintRadius;

		u->commandAI->BuggerOff(centreOfBuggerOff, buggerOffRadius);
	}
}

void CGameHelper::BuggerOff(const float3& pos, float radius, bool spherical, bool forced, int teamId, const CUnit* excludeUnit, const std::vector<const UnitDef*> excludeUnitDefs)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto testPredicate = [excludeUnit, &excludeUnitDefs](const CUnit* u) {
		if (u == excludeUnit)
			return true;

		const auto it = std::find(excludeUnitDefs.cbegin(), excludeUnitDefs.cend(), u->unitDef);
		if (it != excludeUnitDefs.cend())
			return true;

		return false;
	};

	::BuggerOffImpl(pos, radius, spherical, forced, teamId, testPredicate);
}


float3 CGameHelper::Pos2BuildPos(const BuildInfo& buildInfo, bool synced)
{
	RECOIL_DETAILED_TRACY_ZONE;
	float3 pos;

	static_assert(BUILD_GRID_RESOLUTION == 2);

	// snap build-positions to 16-elmo grid
	if (buildInfo.GetXSize() & 2)
		pos.x = math::floor((buildInfo.pos.x              ) / BUILD_SQUARE_SIZE) * BUILD_SQUARE_SIZE + SQUARE_SIZE;
	else
		pos.x = math::floor((buildInfo.pos.x + SQUARE_SIZE) / BUILD_SQUARE_SIZE) * BUILD_SQUARE_SIZE;

	if (buildInfo.GetZSize() & 2)
		pos.z = math::floor((buildInfo.pos.z              ) / BUILD_SQUARE_SIZE) * BUILD_SQUARE_SIZE + SQUARE_SIZE;
	else
		pos.z = math::floor((buildInfo.pos.z + SQUARE_SIZE) / BUILD_SQUARE_SIZE) * BUILD_SQUARE_SIZE;

	pos.y = CGameHelper::GetBuildHeight(pos, buildInfo.def, synced);
	return pos;
}

float4 CGameHelper::BuildPosToRect(const float3& midPoint, int facing, int xsize, int zsize)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto xs = ((facing & 1) == 0) ? xsize : zsize;
	const auto zs = ((facing & 1) == 1) ? xsize : zsize;

	return float4{
		midPoint.x - xs * (SQUARE_SIZE >> 1),
		midPoint.z - zs * (SQUARE_SIZE >> 1),
		midPoint.x + xs * (SQUARE_SIZE >> 1),
		midPoint.z + zs * (SQUARE_SIZE >> 1)
	};
}

int CGameHelper::GetYardMapIndex(int buildFacing, const int2& yardPos, const int2& xrange, const int2& zrange)
{
	RECOIL_DETAILED_TRACY_ZONE;
	return QueuedBuildOverlap::GetYardMapIndex(buildFacing, yardPos, xrange, zrange);
}

QueuedBuildOverlap::Result CGameHelper::TestQueuedBuildOverlap(const BuildInfo& queuedBuild, const BuildInfo& buildInfo)
{
	RECOIL_DETAILED_TRACY_ZONE;
	return QueuedBuildOverlap::Test(queuedBuild, buildInfo, modInfo.useYardmapsForQueuedBuildOverlap);
}


struct SearchOffset {
	int dx, dy;
	int qdist; // dx*dx+dy*dy
};

static const std::vector<SearchOffset>& GetSearchOffsetTable(int radius)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(radius >= 0);

	static std::vector<SearchOffset> searchOffsets;
	static std::function<bool(const SearchOffset&, const SearchOffset&)> searchOffsetCmp = [](const SearchOffset& a, const SearchOffset& b) {
		return (a.qdist < b.qdist);
	};

	const unsigned int diam = radius * 2;
	const unsigned int size = Square(diam);

	if (size > searchOffsets.size()) {
		searchOffsets.resize(size);

		for (unsigned int y = 0; y < diam; y++) {
			for (unsigned int x = 0; x < diam; x++) {
				SearchOffset& i = searchOffsets[y * diam + x];

				i.dx = x - radius;
				i.dy = y - radius;
				i.qdist = Square(i.dx) + Square(i.dy);
			}
		}

		std::stable_sort(searchOffsets.begin(), searchOffsets.end(), searchOffsetCmp);
	}

	return searchOffsets;
}

// used by AICallback, ResourceMapAnalyzer (unsynced), LuaSyncedRead
float3 CGameHelper::ClosestBuildPos(
	int team,
	const UnitDef* unitDef,
	const float3& worldPos,
	float searchRadius,
	int minDistance,
	int buildFacing,
	bool synced
) {
	RECOIL_DETAILED_TRACY_ZONE;
	if (unitDef == nullptr)
		return -RgtVector;

	CFeature* feature = nullptr;

	const int allyTeam = teamHandler.AllyTeam(team);
	const int rawRadius = static_cast<int>(searchRadius / BUILD_SQUARE_SIZE);
	const int maxRadius = std::clamp(rawRadius, 1, 128);

	const auto& offsets = GetSearchOffsetTable(maxRadius);

	// no ranged loop, table can store more offsets than we are interested in checking
	for (int i = 0, n = Square(maxRadius * 2); i < n; i++) {
		const float wxpos = worldPos.x + offsets[i].dx * BUILD_SQUARE_SIZE;
		const float wzpos = worldPos.z + offsets[i].dy * BUILD_SQUARE_SIZE;

		BuildInfo bi(unitDef, {wxpos, 0.0f, wzpos}, buildFacing);
		bi.pos = Pos2BuildPos(bi, false);

		if (!TestUnitBuildSquare(bi, feature, allyTeam, synced) && (feature == nullptr || feature->allyteam != allyTeam))
			continue;

		const int xsqr  = static_cast<int>(wxpos / SQUARE_SIZE);
		const int zsqr  = static_cast<int>(wzpos / SQUARE_SIZE);
		const int xsize = bi.GetXSize();
		const int zsize = bi.GetZSize();

		/* I'm not sure which of these two the `2` below represents,
		 * maybe it even assumes both are the same? */
		static_assert(BUILD_GRID_RESOLUTION == 2);
		static_assert(SPRING_FOOTPRINT_SCALE == 2);

		int xmin = std::max(           0, xsqr - (xsize    ) / 2 - minDistance);
		int zmin = std::max(           0, zsqr - (zsize    ) / 2 - minDistance);
		int xmax = std::min(mapDims.mapx, xsqr + (xsize + 1) / 2 + minDistance);
		int zmax = std::min(mapDims.mapy, zsqr + (zsize + 1) / 2 + minDistance);

		bool free = true;

		// check for nearby blocking objects
		for (int z = zmin; z < zmax; ++z) {
			for (int x = xmin; x < xmax; ++x) {
				const CSolidObject* solObj = groundBlockingObjectMap.GroundBlockedUnsafe(z * mapDims.mapx + x);

				if (solObj == nullptr)
					continue;
				// immobile=true implies Feature or Building
				if (!solObj->immobile)
					continue;

				free = false;
				break;
			}
		}

		if (free) {
			xmin = std::max(           0, xmin - 2);
			zmin = std::max(           0, zmin - 2);
			xmax = std::min(mapDims.mapx, xmax + 2);
			zmax = std::min(mapDims.mapy, zmax + 2);

			// none found, check for nearby factories with open yards
			for (int z = zmin; z < zmax; ++z) {
				for (int x = xmin; x < xmax; ++x) {
					const CSolidObject* solObj = groundBlockingObjectMap.GroundBlockedUnsafe(z * mapDims.mapx + x);

					if (solObj == nullptr)
						continue;
					if (!solObj->immobile)
						continue;
					if (!solObj->yardOpen)
						continue;

					free = false;
					break;
				}
			}
		}

		if (free)
			return bi.pos;
	}

	return -RgtVector;
}

// find the reference height for a build-position
// against which to compare all footprint squares
float CGameHelper::GetBuildHeight(const float3& pos, const UnitDef* unitdef, bool synced)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// we are not going to terraform the ground for mobile units
	// (so we do not care about maxHeightDif constraints either)
	// TODO: maybe respect waterline if <pos> is in water
	if (!unitdef->IsImmobileUnit() || !unitdef->levelGround) {
		if (unitdef->floatOnWater)
			return CGround::GetHeightAboveWater(pos.x, pos.z, synced);
		else
			return CGround::GetHeightReal(pos.x, pos.z, synced);
	}

	const float* curHeightMap = readMap->GetSharedCornerHeightMap(synced);
	const float* orgHeightMap = synced ? readMap->GetOriginalHeightMapSynced() : curHeightMap;

	const float maxDifHgt = unitdef->maxHeightDif;

	float minHgt = synced ? readMap->GetCurrMinHeight() : readMap->GetDrawMinHeight();
	float maxHgt = synced ? readMap->GetCurrMaxHeight() : readMap->GetDrawMaxHeight();

	unsigned int numBorderSquares = 0;
	float sumBorderSquareHeight = 0.0f;

	constexpr int xsize = 1;
	constexpr int zsize = 1;

	// top-left footprint corner (sans clamping)
	const int px = (pos.x - (xsize * (SQUARE_SIZE >> 1))) / SQUARE_SIZE;
	const int pz = (pos.z - (zsize * (SQUARE_SIZE >> 1))) / SQUARE_SIZE;
	// top-left and bottom-right footprint corner (clamped)
	const int x1 = std::clamp(px        , 0, mapDims.mapx);
	const int z1 = std::clamp(pz        , 0, mapDims.mapy);
	const int x2 = std::clamp(x1 + xsize, 0, mapDims.mapx);
	const int z2 = std::clamp(z1 + zsize, 0, mapDims.mapy);

	for (int x = x1; x <= x2; x++) {
		for (int z = z1; z <= z2; z++) {
			const float sqOrgHgt = orgHeightMap[z * mapDims.mapxp1 + x];
			const float sqCurHgt = curHeightMap[z * mapDims.mapxp1 + x];
			const float sqMinHgt = std::min(sqCurHgt, sqOrgHgt);
			const float sqMaxHgt = std::max(sqCurHgt, sqOrgHgt);

			if (x == x1 || x == x2 || z == z1 || z == z2) {
				sumBorderSquareHeight += sqCurHgt;
				numBorderSquares += 1;
			}

			// restrict the range of {min,max}Hgt to
			// the minimum and maximum square height
			// within the footprint
			minHgt = std::max(minHgt, sqMinHgt - maxDifHgt);
			maxHgt = std::min(maxHgt, sqMaxHgt + maxDifHgt);
		}
	}

	// find the average height of the footprint-border squares
	float avgHgt = sumBorderSquareHeight / numBorderSquares;

	// and clamp it to [minH, maxH] if necessary
	if (avgHgt < minHgt && minHgt < maxHgt) { avgHgt = minHgt + 0.01f; }
	if (avgHgt > maxHgt && maxHgt > minHgt) { avgHgt = maxHgt - 0.01f; }

	if (avgHgt < 0.0f && unitdef->floatOnWater)
		avgHgt = -unitdef->waterline;

	return avgHgt;
}


CGameHelper::BuildSquareStatus CGameHelper::TestUnitBuildSquare(
	const BuildInfo& buildInfo,
	CFeature*& feature,
	int allyteam,
	bool synced,
	std::vector<uint8_t>* statuses,
	const std::vector<Command>* commands,
	int threadOwner,
	const SimRenderBridge::RenderSnapshot* renderSnapshot,
	const SimRenderBridge::BuildPlacementRequest* buildRequest,
	int* featureId
) {
	RECOIL_DETAILED_TRACY_ZONE;
	feature = nullptr;
	if (featureId != nullptr)
		*featureId = -1;

	const int xsize = buildInfo.GetXSize();
	const int zsize = buildInfo.GetZSize();

	const float3 testPos = buildInfo.pos;
	      float3 sqrPos;

	const int x1 = int(testPos.x / SQUARE_SIZE) - (xsize >> 1), x2 = x1 + xsize;
	const int z1 = int(testPos.z / SQUARE_SIZE) - (zsize >> 1), z2 = z1 + zsize;
	const int2 xrange = int2(x1, x2);
	const int2 zrange = int2(z1, z2);
	const int numCells = (x2 - x1) * (z2 - z1);
	const bool cursorQuery = renderSnapshot == nullptr;
	if (renderSnapshot == nullptr && !synced && buildRequest == nullptr)
		renderSnapshot = SimRenderBridge::RenderSnapshotPtr();
	if (renderSnapshot != nullptr) {
		const auto reply = SimRenderBridge::QueryBuildPlacement(*renderSnapshot, buildInfo, allyteam, false, cursorQuery);
		if (featureId != nullptr && reply)
			*featureId = reply->featureId;
		if (statuses != nullptr) {
			if (reply)
				*statuses = reply->cells;
			else
				statuses->assign(numCells, BUILDSQUARE_OCCUPIED);
		}
		auto status = reply ? static_cast<BuildSquareStatus>(reply->status) : BUILDSQUARE_OCCUPIED;
		if (commands != nullptr) {
			std::vector<uint8_t> blocked(numCells, false);
			size_t open = numCells;
			for (const auto& command : *commands) {
				if (QueuedBuildOverlap::AddBlockedCells(BuildInfo(command), buildInfo, modInfo.useYardmapsForQueuedBuildOverlap, blocked, open))
					break;
			}
			for (int i = 0; i < numCells; ++i) {
				if (!blocked[i])
					continue;
				status = BUILDSQUARE_BLOCKED;
				if (statuses != nullptr)
					(*statuses)[i] = BUILDSQUARE_BLOCKED;
			}
		}
		return status;
	}

	if (statuses != nullptr)
		statuses->assign(numCells, 0);

	const MoveDef* moveDef = (buildInfo.def->pathType != -1U) ? moveDefHandler.GetMoveDefByPathType(buildInfo.def->pathType) : nullptr;

	// const float buildHeight = GetBuildHeight(testPos, buildInfo.def, synced);
	// const float modelHeight = (model != nullptr) ? math::fabs(model->height) : 10.0f;

	const bool terrainChecked = buildRequest != nullptr && !buildRequest->nativeQuery;
	sqrPos.y = terrainChecked ? buildRequest->height : GetBuildHeight(testPos, buildInfo.def, synced);

	BuildSquareStatus testStatus = BUILDSQUARE_OPEN;

	if (buildInfo.def->needGeo) {
		if (!synced && renderSnapshot == nullptr)
			renderSnapshot = SimRenderBridge::RenderSnapshotPtr();

		bool foundGeo;
		if (renderSnapshot != nullptr) {
			// The live QuadField query also writes its visitation stamps.
			foundGeo = renderSnapshot->HasGeothermalSpot(testPos, xsize, zsize);
		} else {
			QuadFieldQuery qfQuery;
			qfQuery.threadOwner = threadOwner;
			quadField.GetFeaturesExact(qfQuery, testPos, std::max(xsize, zsize) * 6);
			const int mindx = xsize * (SQUARE_SIZE >> 1) - (SQUARE_SIZE >> 1);
			const int mindz = zsize * (SQUARE_SIZE >> 1) - (SQUARE_SIZE >> 1);
			foundGeo = std::ranges::any_of(*qfQuery.features, [&](const CFeature* candidate) {
				return candidate->def->geoThermal &&
					math::fabs(candidate->pos.x - testPos.x) < mindx &&
					math::fabs(candidate->pos.z - testPos.z) < mindz;
			});
		}
		testStatus = foundGeo ? BUILDSQUARE_OPEN : BUILDSQUARE_BLOCKED;
	}

	// Units update their positions on slow update. Synced code must avoid building and trapping
	// units - so check that all nearby mobile units have correctly accurate positions up to date.
	if (synced && buildRequest == nullptr)
	{
		assert(!ThreadPool::IsInMultiThreadedSection());

		// buffer should be the maximum distance given by the movetype using the formula:
		// maxspeed * modInfo.unitQuadPositionUpdateRate + half footStep + 1
		// +1 on end is a safety buffer against rounding issues with square placement.
		// placeholder values are given here for the moment.
		const int largestMoveTypSizeH = moveDefHandler.GetLargestFootPrintSizeH() + 1;
		const int bufferSize = SQUARE_SIZE * modInfo.unitQuadPositionUpdateRate * 2 + largestMoveTypSizeH + 1;
		const float3 min((x1 - bufferSize) * SQUARE_SIZE, 0.f, (z1 - bufferSize) * SQUARE_SIZE);
		const float3 max((x2 + bufferSize) * SQUARE_SIZE, 0.f, (z2 + bufferSize) * SQUARE_SIZE);

		QuadFieldQuery qfQuery;
		qfQuery.threadOwner = threadOwner;
		quadField.GetUnitsExact(qfQuery, min, max);
		for (const CUnit* unit: *qfQuery.units) {
			if (unit->moveDef != nullptr) 
				unit->moveType->UpdateGroundBlockMap();
		}
	}

	if (commands != nullptr) {
		assert(!synced);
		std::vector<uint8_t> queuedBuildBlockedCells(numCells, false);
		size_t queuedBuildOpenCellCount = numCells;
		for (const Command& command: *commands) {
			const BuildInfo queuedBuild(command);
			if (QueuedBuildOverlap::AddBlockedCells(
				queuedBuild,
				buildInfo,
				modInfo.useYardmapsForQueuedBuildOverlap,
				queuedBuildBlockedCells,
				queuedBuildOpenCellCount
			))
				break;
		}

		for (int z = z1; z < z2; z++) {
			for (int x = x1; x < x2; x++) {
				const int idx = (z - z1) * (x2 - x1) + (x - x1);
				sqrPos.x = x * SQUARE_SIZE;
				sqrPos.z = z * SQUARE_SIZE;

				BuildSquareStatus sqrStatus = BUILDSQUARE_BLOCKED;

				if (sqrPos.IsInBounds())
					sqrStatus = TestBuildSquare(sqrPos, xrange, zrange, buildInfo, moveDef, feature, gu->myAllyTeam, synced);

				if (sqrStatus != BUILDSQUARE_BLOCKED && queuedBuildBlockedCells[idx])
					sqrStatus = BUILDSQUARE_BLOCKED;

				if (statuses != nullptr)
					(*statuses)[idx] = sqrStatus;

				testStatus = std::min(testStatus, sqrStatus);
			}
		}
	} else {
		// out of map?
		if (!terrainChecked && (static_cast<unsigned>(x1) > mapDims.mapx || static_cast<unsigned>(x2) > mapDims.mapx ||
			static_cast<unsigned>(z1) > mapDims.mapy || static_cast<unsigned>(z2) > mapDims.mapy)) {
			return BUILDSQUARE_BLOCKED;
		}

		// this can be called in either context (synced and unsynced)
		for (int z = z1; z < z2; z++) {
			for (int x = x1; x < x2; x++) {
				sqrPos.x = x * SQUARE_SIZE;
				sqrPos.z = z * SQUARE_SIZE;

				const int index = (z - z1) * xsize + x - x1;
				const auto sqrStatus = terrainChecked && !buildRequest->allowedTerrain[index] ? BUILDSQUARE_BLOCKED
					: TestBuildSquare(sqrPos, xrange, zrange, buildInfo, moveDef, feature, allyteam, synced, terrainChecked);
				if (statuses != nullptr)
					(*statuses)[index] = sqrStatus;

				if ((testStatus = std::min(testStatus, sqrStatus)) == BUILDSQUARE_BLOCKED && (buildRequest == nullptr || statuses == nullptr)) {
					return BUILDSQUARE_BLOCKED;
				}
			}
		}
	}

	return testStatus;
}

CGameHelper::BuildSquareStatus CGameHelper::TestBuildSquare(
	const float3& pos,
	const int2& xrange,
	const int2& zrange,
	const BuildInfo& buildInfo,
	const MoveDef* moveDef,
	CFeature*& feature,
	int allyteam,
	bool synced,
	bool terrainChecked
) {
	RECOIL_DETAILED_TRACY_ZONE;
	assert(pos.IsInBounds());

	const int sqx = unsigned(pos.x) / SQUARE_SIZE;
	const int sqz = unsigned(pos.z) / SQUARE_SIZE;

	const UnitDef* unitDef = buildInfo.def;

	if (!terrainChecked && !CheckTerrainConstraints(unitDef, moveDef, pos.y, CGround::GetApproximateHeightUnsafe(sqx, sqz, synced), CGround::GetSlope(pos.x, pos.z, synced)))
		return BUILDSQUARE_BLOCKED;

	if (!buildingMaskMap.TestTileMaskUnsafe(sqx >> 1, sqz >> 1, unitDef->buildingMask))
		return BUILDSQUARE_BLOCKED;

	BuildSquareStatus ret = BUILDSQUARE_OPEN;
	const int yardxpos = unsigned(pos.x) / SQUARE_SIZE;
	const int yardypos = unsigned(pos.z) / SQUARE_SIZE;
	const int2 yardpos = { yardxpos, yardypos };
	const int ymIdx = GetYardMapIndex(buildInfo.buildFacing, yardpos, xrange, zrange);

	if (yardmapStatusEffectsMap.AreAnyFlagsSet(sqx, sqz, YardmapStatusEffectsMap::BLOCK_BUILDING)) {
		bool isStackable = (!unitDef->yardmap.empty() && unitDef->yardmap[ymIdx] <= YardmapStates::YARDMAP_STACKABLE);
		if ( !isStackable && (synced || ((allyteam < 0) || losHandler->InLos(pos, allyteam))) ) {
			return BUILDSQUARE_BLOCKED;
		}
	}

	CSolidObject* so = groundBlockingObjectMap.GroundBlocked(yardxpos, yardypos);

	if (so != nullptr) {
		CFeature* f = dynamic_cast<CFeature*>(so);
		CUnit* u = dynamic_cast<CUnit*>(so);

		// blocking-map can lag behind because it is not updated every frame
		assert(true || (so->pos.x >= xrange.x && so->pos.x <= xrange.y)); // NOLINT{misc-static-assert}
		assert(true || (so->pos.z >= zrange.x && so->pos.z <= zrange.y)); // NOLINT{misc-static-assert}

		if (f != nullptr) {
			if ((allyteam < 0) || f->IsInLosForAllyTeam(allyteam)) {
				if (!f->def->reclaimable) {
					ret = BUILDSQUARE_BLOCKED;
				} else {
					ret = BUILDSQUARE_RECLAIMABLE;
					feature = f;
				}
			}
		} else {
			assert(u);
			if ((allyteam < 0) || (u->losStatus[allyteam] & LOS_INLOS)) {
				if (so->immobile) {
					bool isStackable = (!unitDef->yardmap.empty() && unitDef->yardmap[ymIdx] <= YardmapStates::YARDMAP_GEOSTACKABLE);
					ret = isStackable ? BUILDSQUARE_OPEN :
							(TestBlockSquareForBuildOnly(so, yardpos) ? BUILDSQUARE_OPEN : BUILDSQUARE_BLOCKED);
				} else {
					ret = BUILDSQUARE_OCCUPIED;
				}
			}
		}

		if (ret == BUILDSQUARE_BLOCKED || ret == BUILDSQUARE_OCCUPIED) {
			// if the to-be-buildee has a MoveDef, test if <so> would block it
			// note:
			//   <so> might be another new buildee and if that happens to be located
			//   on sloped ground, then so->pos.y will equal Builder::StartBuild -->
			//   ::Pos2BuildPos --> ::GetBuildHeight which can differ from the actual
			//   ground height at so->pos (s.t. !so->IsOnGround() and the object will
			//   be non-blocking)
			//   fixed: no longer true for mobile units
			#if 0
			if (synced) {
				so->PushPhysicalStateBit(CSolidObject::PSTATE_BIT_ONGROUND);
				so->UpdatePhysicalStateBit(CSolidObject::PSTATE_BIT_ONGROUND, (math::fabs(so->pos.y - groundHeight) <= 0.5f));
			}
			#endif

			if (moveDef != nullptr) {
				MoveTypes::CheckCollisionQuery collisionQuery(moveDef, pos);
				if (CMoveMath::IsNonBlocking(so, &collisionQuery))
					ret = BUILDSQUARE_OPEN;
			}

			#if 0
			if (synced)
				so->PopPhysicalStateBit(CSolidObject::PSTATE_BIT_ONGROUND);
			#endif
		}

		if (ret == BUILDSQUARE_BLOCKED)
			return ret;
	}

	return ret;
}

bool CGameHelper::TestBlockSquareForBuildOnly(
	const CSolidObject *blockingObject,
	const int2 yardpos
)
{
	RECOIL_DETAILED_TRACY_ZONE;
	bool ret = false;
	auto so = blockingObject;
	
	// check whether the current building allows for building in the given square.
	auto soYardMap = so->GetBlockMap();
	if (soYardMap != nullptr) {
		const int sox1 = int(so->pos.x / SQUARE_SIZE) - (so->xsize >> 1), sox2 = sox1 + so->xsize;
		const int soz1 = int(so->pos.z / SQUARE_SIZE) - (so->zsize >> 1), soz2 = soz1 + so->zsize;
		const int2 soxrange = int2(sox1, sox2);
		const int2 sozrange = int2(soz1, soz2);

		auto soYmIdx = GetYardMapIndex(so->buildFacing, yardpos, soxrange, sozrange);
		if (soYardMap[soYmIdx] == YardmapStates::YARDMAP_BUILDONLY)
			// While the square is blocked for walking, it is open for building.
			ret = true;
	}

	return ret;
}

/**
 * @brief returns a build Command that intersects the ray described by pos and dir
 * @return the build Command, or a Command with id 0 if none is found
 */
Command CGameHelper::GetBuildCommand(const float3& pos, const float3& dir) {
	for (const auto& [bid, builderCAI] : unitHandler.GetBuilderCAIs()) {
		const CUnit* unit = unitHandler.GetUnit(bid);

		if (unit->team != gu->myTeam)
			continue;

		for (const Command& cmd: unit->commandAI->commandQue) {
			if (!cmd.IsBuildCommand())
				continue;
			if (cmd.GetNumParams() < 3)
				continue;

			const BuildInfo bi(cmd);

			const float3 vec = dir * ((bi.pos.y - pos.y) / dir.y);
			const float3 dif = float3::fabs(pos + vec - bi.pos);

			if (bi.def == nullptr)
				continue;
			if ((bi.GetXSize() / 2) * SQUARE_SIZE > dif.x && (bi.GetZSize() / 2) * SQUARE_SIZE > dif.z)
				return cmd;
		}
	}

	return (Command(CMD_STOP));
}

bool CGameHelper::CheckTerrainConstraints(
	const UnitDef* unitDef,
	const MoveDef* moveDef,
	float wantedHeight,
	float groundHeight,
	float groundSlope,
	float* clampedHeight
) {
	RECOIL_DETAILED_TRACY_ZONE;
	bool depthCheck =  true;
	bool slopeCheck = false;

	// can fail if LuaMoveCtrl has changed a unit's MoveDef (UnitDef::pathType is not updated)
	// assert(pathType == -1u || moveDef == moveDefHandler.GetMoveDefByPathType(pathType));

	float minDepth = MoveDef::GetDefaultMinWaterDepth();
	float maxDepth = MoveDef::GetDefaultMaxWaterDepth();
	float maxSlope = 90.0f; // NB: aircraft use this too
	bool isFloating;

	if (moveDef != nullptr) {
		// we are a mobile ground-unit, use MoveDef limits
		if (moveDef->speedModClass == MoveDef::Ship) {
			minDepth = moveDef->depth;
		} else {
			maxDepth = moveDef->depth;
		}

		maxSlope = moveDef->maxSlope;
		isFloating = moveDef->FloatOnWater();
	} else {
		if (!unitDef->canfly) {
			// we are a building, use UnitDef limits
			minDepth = unitDef->minWaterDepth;
			maxDepth = unitDef->maxWaterDepth;
		} else {
			// submerging or floating aircraft
			maxDepth *= (unitDef->canSubmerge || unitDef->floatOnWater);
		}
		isFloating = unitDef->floatOnWater;
	}

	if (clampedHeight != nullptr)
		*clampedHeight = std::clamp(groundHeight, -maxDepth, -minDepth);

	/* NB: mobiles also have maxHeightDiff, which can have a different
	 * value compared to moveDef and could be used here (for example,
	 * maybe a spiderbot still needs to be constructed on flat terrain).
	 * This applies to depth as well (maybe a tortoise still needs to
	 * hatch on land). Doing that is potentially a breaking change though
	 * since games may not have paid attention to those values. */
	if (unitDef->IsImmobileUnit())
		slopeCheck |= (std::abs(wantedHeight - groundHeight) <= unitDef->maxHeightDif);
	else
		slopeCheck |= (groundSlope <= maxSlope);

	// floaters don't mind the slope of the seafloor
	slopeCheck |= (isFloating && groundHeight <= 0.0f);

	// <groundHeight> must lie in the range [-maxDepth, -minDepth]
	depthCheck &= (groundHeight >= -maxDepth);
	depthCheck &= (groundHeight <= -minDepth);

	return (depthCheck && slopeCheck);
}
