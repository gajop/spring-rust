/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _FIRE_BALL_PROJECTILE_H
#define _FIRE_BALL_PROJECTILE_H

#include <algorithm>
#include "WeaponProjectile.h"

class CFireBallProjectile : public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CFireBallProjectile)
	CR_DECLARE_SUB(Spark)

public:
	// creg only
	CFireBallProjectile() { }
	CFireBallProjectile(const ProjectileParams& params);

	void Draw() override;

	void Update() override;
	void Collision() override;

	int GetProjectilesCount() const override;

private:
	void EmitSpark();
	void TickSparks();

private:
	struct Spark {
		CR_DECLARE_STRUCT(Spark)
		float3 pos;
		float3 speed;
		float size = 0.0f;
		int ttl = 0;
	};

	// one spark emitted per (checkCol) Update, each lives N frames
	Spark sparks[12];

	unsigned int numSparks = 0;

public:
	// What Draw() reads, captured for the renderer.
	struct DrawState {
		float3 pos;
		float3 speed;
		float radius;
		bool checkCol;
		unsigned int numSparks;
		std::array<Spark, 12> sparks;
		std::array<bool, 3> validTextures;
		float3 animParams1;
		float3 animParams2;
		int createFrame;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);
};

#endif // _FIRE_BALL_PROJECTILE_H
