/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef BEAM_LASER_PROJECTILE_H
#define BEAM_LASER_PROJECTILE_H

#include "WeaponProjectile.h"
#include "System/Color.h"

class CBeamLaserProjectile: public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CBeamLaserProjectile)
public:
	// creg only
	CBeamLaserProjectile() { }

	CBeamLaserProjectile(const ProjectileParams& params);

	void Update() override;
	void Draw() override;

	// What Draw() reads, captured for the renderer.
	struct DrawState {
		const WeaponDef* weaponDef;
		float3 startPos;
		float3 targetPos;
		std::array<uint8_t, 4> coreColStart;
		std::array<uint8_t, 4> coreColEnd;
		std::array<uint8_t, 4> edgeColStart;
		std::array<uint8_t, 4> edgeColEnd;
		float thickness;
		float corethickness;
		float flaresize;
		float midtexx;
		std::array<bool, 4> validTextures;
		float3 animParams1;
		float3 animParams2;
		float3 animParams3;
		int createFrame;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);
	static void DrawOnMinimapFrom(const DrawState& state);
	void DrawOnMinimap() const override;

	int GetProjectilesCount() const override;

private:
	uint8_t coreColStart[4];
	uint8_t coreColEnd[4];
	uint8_t edgeColStart[4];
	uint8_t edgeColEnd[4];

	float thickness;
	float corethickness;
	float flaresize;
	float decay;
	float midtexx;
};

#endif // BEAM_LASER_PROJECTILE_H
