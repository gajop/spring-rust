/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef MISSILE_PROJECTILE_H
#define MISSILE_PROJECTILE_H

#include "WeaponProjectile.h"

class CUnit;
class CSmokeTrailProjectile;


class CMissileProjectile : public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CMissileProjectile)
protected:
	void UpdateGroundBounce() override;
public:
	// creg only
	CMissileProjectile() { }

	CMissileProjectile(const ProjectileParams& params);

	void Collision(CUnit* unit) override;
	void Collision(CFeature* feature) override;
	void Collision() override;

	void Update() override;
	void Draw() override;

	// What Draw() reads, captured for the renderer.
	struct DrawState {
		const WeaponDef* weaponDef;
		float3 animParams1;
		int createFrame;
		float radius;
		bool texture1;
	};
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);

	int GetProjectilesCount() const override;

	int ShieldRepulse(const float3& shieldPos, float shieldForce, float shieldMaxSpeed) override;

	void SetIgnoreError(bool b) { ignoreError = b; }

	/// How far over its target one with a trajectoryHeight still aims.
	struct Climb {
		CR_DECLARE_STRUCT(Climb)
		Climb() = default;
		Climb(float dist, const WeaponDef& def);

		float height = 0.0f;
		float decay = 0.0f; // less every frame
		int time = 0;       // frames left of that
	};
	/// Turns it as it does every frame, but for wobble and dance. Launchers foresee its path by this.
	static void Steer(float3& dir, const float3& pos, float3 targetPos, const float3& targetVel, Climb& climb, const WeaponDef& def, float maxSpeed);

	// Stop target/launch-arc steering while preserving engine movement, acceleration,
	// collision and lifetime. Re-enabling does not replay an obsolete launch arc.
	void SetGuidanceEnabled(bool enabled) {
		guidanceEnabled = enabled;
		if (!enabled) {
			climb.height = 0.0f;
			climb.time = 0;
		}
	}

private:
	float3 UpdateTargeting();
	void UpdateWobble();
	void UpdateDance();

	bool ignoreError;
	bool guidanceEnabled = true;

	float maxSpeed;
	Climb climb;

	int age;
	int numParts;

	bool isDancing;
	bool isWobbling;

	int danceTime;
	int wobbleTime;

	float3 danceMove; // points towards center of the dance to keep the movement "coherent"
	float3 danceCenter;
	float3 wobbleDir;
	float3 wobbleDif;

	float3 oldSmoke;
	float3 oldDir;
	CSmokeTrailProjectile* smokeTrail;
private:
	inline float GetSmokeSize() const;
	inline float GetSmokeColor() const;
	inline int GetSmokeTime() const;
	inline int GetSmokePeriod() const;
};


#endif /* MISSILE_PROJECTILE_H */
