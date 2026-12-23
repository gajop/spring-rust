/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "TorpedoLauncher.h"

#include "WeaponDef.h"
#include "Map/Ground.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectileFactory.h"
#include "Sim/Misc/SolidCover.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/Unit.h"
#include "System/SpringMath.h"

#include "System/Misc/TracyDefs.h"

CR_BIND_DERIVED(CTorpedoLauncher, CWeapon, )
CR_REG_METADATA(CTorpedoLauncher,(
	CR_MEMBER(tracking)
))

CTorpedoLauncher::CTorpedoLauncher(CUnit* owner, const WeaponDef* def): CWeapon(owner, def)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// null happens when loading
	if (def != nullptr)
		tracking = weaponDef->turnrate * def->tracks;
}


bool CTorpedoLauncher::TestTarget(const float3& pos, const SWeaponTarget& trg) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	// by default we are a waterweapon, therefore:
	//   if muzzle is above water, target position is only allowed to be IN water
	//   if muzzle is below water, target position being valid depends on submissile
	//
	// NOTE:
	//   generally a TorpedoLauncher has its muzzle UNDER water and can *only* fire at
	//   targets IN water but depth-charge weapons break first part of this assumption
	//   (as do aircraft-based launchers)
	//
	//   this check used to be in the base-class but is really out of place there: any
	//   "normal" weapon with fireSubmersed = true should be able to fire out of water
	//   (regardless of submissile which applies only to TorpedoLaunchers) but was not
	//   able to, see #3951
	//
	// land- or air-based launchers cannot target anything not in water
	if (weaponMuzzlePos.y >  0.0f &&                           !TargetInWater(pos, trg))
		return false;
	// water-based launchers cannot target anything not in water unless submissile
	if (weaponMuzzlePos.y <= 0.0f && !weaponDef->submissile && !TargetInWater(pos, trg))
		return false;

	return (CWeapon::TestTarget(pos, trg));
}

float3 CTorpedoLauncher::LaunchDir(float3 targetDir) const
{
	if (weaponDef->fixedLauncher)
		return weaponDir;

	targetDir += (UpVector * std::max(0.0f, weaponDef->trajectoryHeight));
	return targetDir.Normalize();
}

bool CTorpedoLauncher::MeetsCover(const float3& srcPos, const float3& tgtPos) const
{
	const float3 targetVec = tgtPos - srcPos;
	const float dist = targetVec.Length();
	const float3 launchDir = LaunchDir(float3(targetVec).SafeNormalize());
	if (launchDir.dot(targetVec) >= dist * 0.9999f || tracking <= 0.0f)
		return solidCover.Blocks(srcPos, srcPos + launchDir * dist, CoverBit());

	// As CTorpedoProjectile::Update moves it: straight on over water, then turning by `tracking` a frame.
	constexpr int FRAMES = 4096;
	const float life = ttl > 0 ? float(ttl) : math::ceil(std::max(dist, range) / projectileSpeed + 25);
	float3 dir = launchDir;
	float3 pos = srcPos;
	float speed = weaponDef->startvelocity;

	thread_local std::vector<float3> path;
	path.clear();
	path.push_back(srcPos);
	for (int frame = 0, left = int(std::min(life, float(FRAMES))); frame < FRAMES && left > 0; ++frame) {
		if (!weaponDef->submissile && pos.y > 0.0f) {
			pos += dir * speed;
			path.push_back(pos);
			continue;
		}
		--left;
		speed += std::max(0.2f, tracking) * (speed < projectileSpeed);
		const float3 wanted = (tgtPos - pos).SafeNormalize();
		const float3 turn = wanted - dir;
		if (turn.SqLength() < tracking * tracking)
			dir = wanted;
		else
			dir = (dir + (turn - dir * turn.dot(dir)).SafeNormalize() * tracking).SafeNormalize();
		pos += dir * speed;
		path.push_back(pos);
		if (pos.SqDistance(tgtPos) <= speed * speed)
			break;
	}
	path.push_back(tgtPos);
	return solidCover.Blocks(path, CoverBit());
}

void CTorpedoLauncher::FireImpl(const bool scriptCall)
{
	RECOIL_DETAILED_TRACY_ZONE;
	float3 dir = currentTargetPos - weaponMuzzlePos;
	const float dist = dir.LengthNormalize();
	const float3 vel = LaunchDir(dir) * weaponDef->startvelocity;

	ProjectileParams params = GetProjectileParams();
	params.speed = vel;
	params.pos = weaponMuzzlePos;
	params.end = currentTargetPos;
	params.ttl = (ttl == 0)? math::ceil(std::max(dist, range) / projectileSpeed + 25): ttl;
	params.tracking = tracking;

	WeaponProjectileFactory::LoadProjectile(params);
}
