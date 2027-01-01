/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "StarburstLauncher.h"
#include "WeaponDef.h"
#include "Game/TraceRay.h"
#include "Map/Ground.h"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/SolidCover.h"
#include "Sim/Projectiles/WeaponProjectiles/StarburstProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectileFactory.h"
#include "Sim/Units/Unit.h"

#include "System/Misc/TracyDefs.h"

static constexpr float MUZZLE_RISE = 2.0f;

CR_BIND_DERIVED(CStarburstLauncher, CWeapon, )
CR_REG_METADATA(CStarburstLauncher, (
	CR_MEMBER(uptime),
	CR_MEMBER(tracking)
))

CStarburstLauncher::CStarburstLauncher(CUnit* owner, const WeaponDef* def): CWeapon(owner, def)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// null happens when loading
	if (def != nullptr) {
		tracking = weaponDef->turnrate * def->tracks;
		uptime = (def->uptime * GAME_SPEED);
	}
}


float3 CStarburstLauncher::LaunchDir() const
{
	return weaponDef->fixedLauncher ? weaponDir : UpVector;
}

// Projectile TTL (params.ttl) is ignored by the Starburst Projectile and it only uses the weapondef.
// I tried overriding the projectile TTL to 1 and it caused the starburst rocket to fly off into space
int CStarburstLauncher::LifeTime() const
{
	return (ttl > 0) ? ttl : weaponDef->flighttime;
}

float CStarburstLauncher::FuelRange() const
{
	return (ttl > 0 || weaponDef->fixedLauncher) ? MAX_PROJECTILE_RANGE : range;
}

void CStarburstLauncher::FireImpl(const bool scriptCall)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const float3 speed = LaunchDir() * weaponDef->startvelocity;
	const float3 aimError = (gsRNG.NextVector() * SprayAngleExperience() + SalvoErrorExperience());

	ProjectileParams params = GetProjectileParams();
	params.pos = weaponMuzzlePos + UpVector * MUZZLE_RISE;
	params.end = currentTargetPos;
	params.speed = speed;
	params.error = aimError;
	params.ttl = LifeTime();
	params.tracking = tracking;
	params.maxRange = FuelRange();

	WeaponProjectileFactory::LoadProjectile(params);
}

bool CStarburstLauncher::MeetsCover(const float3& srcPos, const float3& tgtPos) const
{
	// As CStarburstProjectile::Update flies it, to a target that stays there.
	constexpr int FRAMES = 4096;
	CStarburstProjectile::Flight flight(LaunchDir(), weaponDef->startvelocity, LifeTime(), -1, tracking, FuelRange(), range, *weaponDef);
	// it goes up for as long as it is to, whatever its time
	const int frames = std::clamp(std::max(flight.ttl, flight.uptime), 0, FRAMES);
	float3 pos = srcPos + UpVector * MUZZLE_RISE;
	if (!solidCover.Near(pos, std::max(flight.speed, weaponDef->projectilespeed) * frames))
		return false;

	float3 velocity = flight.dir * flight.speed;
	thread_local std::vector<float3> path;
	path.clear();
	path.push_back(pos);
	for (int frame = 0; frame < frames; ++frame) {
		const float3 ahead = pos + velocity;
		--flight.ttl;
		--flight.uptime;
		if (!flight.Steer(pos, tgtPos, *weaponDef))
			break;
		velocity = flight.dir * flight.speed;
		pos += velocity;
		AddStep(path, ahead, pos);
		// While it still climbs it only meets one that is right in its way.
		const float3& last = path.back();
		const bool there = pos.SqDistance(tgtPos) <= flight.speed * flight.speed
			&& (flight.uptime <= 0 || flight.dir.cross(tgtPos - last).SqLength() <= 1.0f);
		if (there) {
			path.push_back(tgtPos);
			break;
		}
		if (frame + 1 == FRAMES)
			path.push_back(tgtPos); // straight from here, for all one can tell
	}
	if (frames < FRAMES && !path.back().same(tgtPos))
		path.push_back(pos + velocity); // looked at before its last frame
	return solidCover.Blocks(path, CoverBit());
}

bool CStarburstLauncher::HaveFreeLineOfFire(const float3& srcPos, const float3& tgtPos, const SWeaponTarget& trg) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (Covered(srcPos, tgtPos, trg))
		return false;
	return (!TraceRay::TestCone(srcPos, LaunchDir(), 100.0f, 0.0f, owner->allyteam, avoidFlags, owner));
}

float CStarburstLauncher::GetRange2D(float boost, float ydiff) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	return boost + range + (ydiff * weaponDef->heightmod);
}
