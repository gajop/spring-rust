/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _EMG_PROJECTILE_H
#define _EMG_PROJECTILE_H

#include "WeaponProjectile.h"

class CEmgProjectile : public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CEmgProjectile)
public:
	// creg only
	CEmgProjectile() { }

	CEmgProjectile(const ProjectileParams& params);

	void Update() override;
	void Draw() override;

	// What Draw() reads, captured for the renderer.
	struct DrawState {
		const WeaponDef* weaponDef;
		float3 color;
		float intensity;
		float drawRadius;
		std::array<bool, 2> validTextures;
		float3 animParams1;
		int createFrame;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);

	int GetProjectilesCount() const override;

	int ShieldRepulse(const float3& shieldPos, float shieldForce, float shieldMaxSpeed) override;

private:
	float intensity;
	float3 color;
};

#endif // _EMG_PROJECTILE_H
