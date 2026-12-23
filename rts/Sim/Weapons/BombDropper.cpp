/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "BombDropper.h"
#include "WeaponDef.h"
#include "Game/GameHelper.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/Team.h"
#include "Map/MapInfo.h"
#include "Sim/Projectiles/WeaponProjectiles/TorpedoProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectileFactory.h"
#include "Sim/Units/Unit.h"
#include "Sim/Misc/SolidCover.h"
#include "Sim/Units/UnitDef.h"
#include "System/SpringMath.h"
#include "System/Log/ILog.h"

#include "System/Misc/TracyDefs.h"


CR_BIND_DERIVED(CBombDropper, CWeapon, )

CR_REG_METADATA(CBombDropper,(
	CR_MEMBER(dropTorpedoes),
	CR_MEMBER(torpMoveRange),
	CR_MEMBER(tracking)
))

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

CBombDropper::CBombDropper(CUnit* owner, const WeaponDef* def, bool useTorps)
	: CWeapon(owner, def)
	, dropTorpedoes(useTorps)
{
	// null happens when loading
	if (def != nullptr) {
		torpMoveRange = def->range * useTorps;
		tracking = def->turnrate * def->tracks;
	}

	onlyForward = true;
	doTargetGroundPos = true;
	noAutoTarget = true;
	maxForwardAngleDif = -1.0f;
}


float CBombDropper::GetPredictedImpactTime(const float3& impactPos) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (weaponMuzzlePos.y <= impactPos.y)
		return 0.0f;

	// Definitions:
	// d := (mostly negative) distance from plane to explosion position
	// v := vertical plane speed (bomb starts with it)
	// g := myGravity (negative)
	//
	// We want to solve:    d = v * t + 0.5 * g * t^2
	//                  <=> 0 = t^2 + (2v/g) * t - (2d/g)
	//                             -> a=2v/g    b=-(2d/g)
	// Using pq-formula there are 2 solutions (we want the t>0 +solution):
	//                 x(+,-) = -p +- sqrt((p^2 - q)  with p=a/2   q=b
	//             =>         = -v/g + sqrt(v^2/g^2 + 2d/g)
	//            <=>         = -v/g + sqrt( (v^2 + 2dg)/g^2 )
	//            <=>         = -v/g + sqrt(v^2 + 2dg) / |g|
	// Now we use (g is negative!):  +1/|g| = +1/(-g) = -1/g
	//             =>         = (-v - sqrt(v^2 + 2dg)) / g
	//            <=>         = -(v + sqrt(v^2 + 2dg)) / g

	const float d = impactPos.y - weaponMuzzlePos.y;
	const float v = owner->speed.y;
	const float g = (weaponDef->myGravity == 0) ? mapInfo->map.gravity: -weaponDef->myGravity;

	const float tt = v*v + 2.f * d * g;

	return ((tt >= 0.0f)? ((-v - math::sqrt(tt)) / g) : 0.0f);
}


bool CBombDropper::TestTarget(const float3& pos, const SWeaponTarget& trg) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	// assume we can still drop bombs on *partially* submerged targets
	if (!dropTorpedoes && TargetUnderWater(pos, trg))
		return false;
	// assume we can drop torpedoes on any partially or fully submerged target
	if (dropTorpedoes && !TargetInWater(pos, trg))
		return false;

	return CWeapon::TestTarget(pos, trg);
}

bool CBombDropper::TestRange(const float3& tgtPos, const SWeaponTarget& trg) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	// bombs always fall down
	if (aimFromPos.y < tgtPos.y)
		return false;

	const float fallTime = GetPredictedImpactTime(tgtPos);
	// (in 64 bits: any int a burst may be set to)
	const float dropDist = float(std::max<std::int64_t>(1, std::int64_t(salvoSize) - 1)) * salvoDelay * owner->speed.Length2D() * 0.5f;

	// torpedoes especially should not be dropped if the
	// target position is already behind owner's position
	const float torpDist = torpMoveRange * (owner->frontdir.dot(tgtPos - aimFromPos) > 0.0f);

	return (tgtPos.SqDistance2D(aimFromPos + owner->speed * fallTime) < Square(dropDist + torpDist));
}


bool CBombDropper::CanFire(bool ignoreAngleGood, bool ignoreTargetType, bool ignoreRequestedDir) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	return CWeapon::CanFire(true, ignoreTargetType, true);
}


float3 CBombDropper::LaunchSpeed(const float3& aim) const
{
	// if owner is a hovering aircraft, use a fixed launching speed [?? WTF]
	if (dropTorpedoes && owner->unitDef->IsHoveringAirUnit())
		return aim * 5.0f;

	return owner->speed;
}

static constexpr int LIFE = 1000; // of a bomb, in frames

// What a bomb is given to make up for how the aircraft steers.
float3 CBombDropper::Sideways(const float3& srcPos, const float3& tgtPos, const float3& error) const
{
	float3 dif = (tgtPos - srcPos) * XZVector;
	float3 dir = owner->speed;

	dir = dir.SafeNormalize();
	dir += error;
	dir.y = std::min(0.0f, dir.y);
	dir = dir.SafeNormalize();

	dif -= (dir * dif.dot(dir));
	dif /= std::max(0.01f, GetPredictedImpactTime(tgtPos));

	if (dif.SqLength() > 1.0f) {
		dif /= dif.Length();
	}
	return dif;
}

bool CBombDropper::MeetsCover(const float3& srcPos, const float3& tgtPos) const
{
	thread_local std::vector<float3> path;
	path.clear();
	path.push_back(srcPos);
	// as UpdateWantedDir turns it once this is its target
	const float3 aim = onlyForward ? float3(owner->frontdir) : (tgtPos - aimFromPos).SafeNormalize();
	if (dropTorpedoes) {
		const int life = (ttl == 0) ? int((range / projectileSpeed) + 15 + GetPredictedImpactTime(tgtPos)) : ttl;
		CTorpedoProjectile::Foresee(path, LaunchSpeed(aim), tgtPos, life, tracking, *weaponDef);
		return solidCover.Blocks(path, CoverBit());
	}
	// It falls on from the aircraft to the target's height.
	constexpr int STEPS = 512;
	const float3 speed = LaunchSpeed(aim) + Sideways(srcPos, tgtPos, ZeroVector);
	const float gravity = (weaponDef->myGravity == 0) ? mapInfo->map.gravity : -weaponDef->myGravity;
	const int stride = (Fallen(srcPos, speed, gravity, STEPS).y > tgtPos.y) ? 2 : 1;
	for (int n = stride; n <= LIFE && path.back().y > tgtPos.y; n += stride)
		path.push_back(Fallen(srcPos, speed, gravity, n));
	return solidCover.Blocks(path, CoverBit());
}

void CBombDropper::FireImpl(const bool scriptCall)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (dropTorpedoes) {
		const float predict = GetPredictedImpactTime(currentTargetPos);
		ProjectileParams params = GetProjectileParams();
		params.pos = weaponMuzzlePos;
		params.end = currentTargetPos;
		params.speed = LaunchSpeed(wantedDir);
		params.ttl = (ttl == 0) ? ((range / projectileSpeed) + 15 + predict) : ttl;
		params.tracking = tracking;

		assert(weaponDef->projectileType == WEAPON_TORPEDO_PROJECTILE);
		WeaponProjectileFactory::LoadProjectile(params);
	} else {
		// fudge a bit better lateral aim to compensate for imprecise aircraft steering, with a random spray
		const float3 dif = Sideways(weaponMuzzlePos, currentTargetPos, gsRNG.NextVector() * SprayAngleExperience() + SalvoErrorExperience());

		ProjectileParams params = GetProjectileParams();
		params.pos = weaponMuzzlePos;
		params.end = currentTargetPos;
		params.speed = owner->speed + dif;
		params.ttl = LIFE;
		params.gravity = (weaponDef->myGravity == 0)? mapInfo->map.gravity: -weaponDef->myGravity;

		assert(weaponDef->projectileType == WEAPON_EXPLOSIVE_PROJECTILE);
		WeaponProjectileFactory::LoadProjectile(params);
	}
}

