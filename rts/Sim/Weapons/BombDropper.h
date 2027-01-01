/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef BOMB_DROPPER_H
#define BOMB_DROPPER_H

#include "Weapon.h"

class CBombDropper: public CWeapon
{
	CR_DECLARE_DERIVED(CBombDropper)
public:
	CBombDropper(CUnit* owner = nullptr, const WeaponDef* def = nullptr, bool useTorps = false);

	float GetPredictedImpactTime(const float3& p) const override final;

private:
	bool CanFire(bool ignoreAngleGood, bool ignoreTargetType, bool ignoreRequestedDir) const override final;

	bool TestTarget(const float3& pos, const SWeaponTarget& trg) const override final;
	bool TestRange(const float3& tgtPos, const SWeaponTarget& trg) const override final;
	// TODO: requires sampling parabola from aimFromPos down to dropPos
	bool HaveFreeLineOfFire(const float3& srcPos, const float3& tgtPos, const SWeaponTarget& trg) const override final { return !Covered(srcPos, tgtPos, trg); }
	bool MeetsCover(const float3& srcPos, const float3& tgtPos) const override final;
	float3 LaunchSpeed(const float3& aim) const;
	float3 Sideways(const float3& srcPos, const float3& tgtPos, const float3& error) const;
	void FireImpl(const bool scriptCall) override final;

private:
	/// if we should drop torpedoes
	bool dropTorpedoes;
	/// range of bombs (torpedoes) after they hit ground/water
	float torpMoveRange;
	float tracking;
};

#endif /* BOMB_DROPPER_H */
