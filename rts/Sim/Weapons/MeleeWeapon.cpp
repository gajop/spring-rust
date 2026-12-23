/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "MeleeWeapon.h"
#include "WeaponDef.h"
#include "Game/TraceRay.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/CollisionHandler.h"
#include "Sim/Misc/SolidCover.h"
#include "Sim/Units/Unit.h"

#include "System/Misc/TracyDefs.h"

CR_BIND_DERIVED(CMeleeWeapon, CWeapon, )
CR_REG_METADATA(CMeleeWeapon, )

// A blow lands at once, where the unit is, not where it would be led to.
bool CMeleeWeapon::Misses(const float3& from, const CUnit* unit) const
{
	CollisionQuery query;
	const bool met = CCollisionHandler::DetectHit(unit, unit->GetTransformMatrix(true), from, unit->aimPos, &query, true);
	if (met && query.InsideHit())
		return false;
	return solidCover.Blocks(from, met ? query.GetHitPos() : float3(unit->aimPos), CoverBit());
}

bool CMeleeWeapon::HaveFreeLineOfFire(const float3& srcPos, const float3& tgtPos, const SWeaponTarget& trg) const
{
	if (!ChecksCover())
		return true;
	return (trg.type == Target_Unit) ? !Misses(srcPos, trg.unit) : !MeetsCover(srcPos, tgtPos);
}

void CMeleeWeapon::FireImpl(const bool scriptCall)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (currentTarget.type != Target_Unit)
		return;

	// where a shot would hit what stands between, a blow is lost
	if ((collisionFlags & Collision::NOFEATURES) == 0 && !featureHandler.GetLosOccluders().empty() && Misses(weaponMuzzlePos, currentTarget.unit))
		return;

	// the heavier the unit, the more impulse it does
	currentTarget.unit->DoDamage(*damages, wantedDir * owner->mass * damages->impulseFactor, owner, weaponDef->id, -1);
}
