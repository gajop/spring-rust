/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef HEAT_CLOUD_PROJECTILE_H
#define HEAT_CLOUD_PROJECTILE_H

#include "Sim/Projectiles/Projectile.h"

struct AtlasedTexture;

class CHeatCloudProjectile : public CProjectile
{
	CR_DECLARE_DERIVED(CHeatCloudProjectile)
public:
	CHeatCloudProjectile();
	/// projectile starts at size 0 and ends at size \<size\>
	CHeatCloudProjectile(
		CUnit* owner,
		const float3& pos,
		const float3& speed,
		const float temperature,
		const float size
	);

	void Serialize(creg::ISerializer* s);

	void Draw() override;

	// What Draw() reads, captured for the renderer.
	struct DrawState {
		const AtlasedTexture* texture;
		float heat;
		float maxheat;
		float size;
		float sizeGrowth;
		float sizemod;
		float3 rotParams;
		int createFrame;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);
	void Update() override;

	void Init(const CUnit* owner, const float3& offset) override;

	int GetProjectilesCount() const override;

	static bool GetMemberInfo(SExpGenSpawnableMemberInfo& memberInfo);

private:
	float heat;
	float maxheat;
	float heatFalloff;
public:
	float size;
private:
	float sizeGrowth;
	float sizemod;
	float sizemodmod;

	AtlasedTexture* texture;
};

#endif /* HEAT_CLOUD_PROJECTILE_H */
