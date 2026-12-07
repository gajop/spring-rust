/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef LIGHTNING_PROJECTILE_H
#define LIGHTNING_PROJECTILE_H

#include "WeaponProjectile.h"

class CWeapon;

class CLightningProjectile : public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CLightningProjectile)
public:
	// creg only
	CLightningProjectile() { }

	CLightningProjectile(const ProjectileParams& params);

	void Update() override;
	void Draw() override;

	void DrawOnMinimap() const override;

	int GetProjectilesCount() const override;

private:
	float3 color;

	static constexpr int displacements_size = 10;
	float displacements1[displacements_size];
	float displacements2[displacements_size];

public:
	// What Draw() reads, captured for the renderer.
	struct DrawState {
		const WeaponDef* weaponDef;
		float3 color;
		float3 startPos;
		float3 targetPos;
		std::array<float, displacements_size> displacements1;
		std::array<float, displacements_size> displacements2;
		std::array<bool, 2> validTextures;
		float3 animParams1;
		int createFrame;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);
	static void DrawOnMinimapFrom(const DrawState& state);
};

#endif /* LIGHTNING_PROJECTILE_H */
