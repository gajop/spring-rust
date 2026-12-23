/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef TORPEDO_PROJECTILE_H
#define TORPEDO_PROJECTILE_H

#include "WeaponProjectile.h"

#include <vector>

class CTorpedoProjectile : public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CTorpedoProjectile)
public:
	// creg only
	CTorpedoProjectile() { }
	CTorpedoProjectile(const ProjectileParams& params);

	void Update() override;
	void Draw() override;

	// What Draw() reads, captured for the renderer.
	struct DrawState {
		float3 dir;
		float texx;
		float texy;
		bool hasModel;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);

	int GetProjectilesCount() const override { return 8; }

	void SetIgnoreError(bool b) { ignoreError = b; }

	/// Adds to `path` where Update takes one from its last point, to a `goal` that stays there.
	static void Foresee(std::vector<float3>& path, const float3& launch, const float3& goal, int life, float turn, const WeaponDef& def);

private:
	float3 UpdateTargetingPos();
	float3 UpdateTargetingDir(const float3& targetObjVel);

private:
	bool ignoreError;

	float tracking;
	float maxSpeed;
	int nextBubble;

	float texx;
	float texy;
};


#endif /* TORPEDO_PROJECTILE_H */
