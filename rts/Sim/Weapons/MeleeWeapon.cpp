/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "MeleeWeapon.h"
#include "WeaponDef.h"
#include "Game/TraceRay.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/SolidCover.h"
#include "Sim/Units/Unit.h"

#include "System/Misc/TracyDefs.h"

CR_BIND_DERIVED(CMeleeWeapon, CWeapon, )
CR_REG_METADATA(CMeleeWeapon, )

void CMeleeWeapon::FireImpl(const bool scriptCall)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (currentTarget.type != Target_Unit)
		return;

	// where a shot would hit what stands between, a blow is lost: it lands where the unit is, not
	// where it was aimed
	if ((collisionFlags & Collision::NOFEATURES) == 0 && !featureHandler.GetLosOccluders().empty() && solidCover.Blocks(weaponMuzzlePos, currentTarget.unit->aimPos, CoverBit()))
		return;

	// the heavier the unit, the more impulse it does
	currentTarget.unit->DoDamage(*damages, wantedDir * owner->mass * damages->impulseFactor, owner, weaponDef->id, -1);
}
