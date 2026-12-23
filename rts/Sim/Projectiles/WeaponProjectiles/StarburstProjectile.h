/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef STARBURST_PROJECTILE_H
#define STARBURST_PROJECTILE_H

#include "WeaponProjectile.h"


class CSmokeTrailProjectile;

class CStarburstProjectile : public CWeaponProjectile
{
	CR_DECLARE_DERIVED(CStarburstProjectile)
	CR_DECLARE_SUB(TracerPart)

public:
	// creg only
	CStarburstProjectile() { }

	CStarburstProjectile(const ProjectileParams& params);

	void Collision(CUnit* unit) override;
	void Collision(CFeature* feature) override;
	void Collision() override;
	void Update() override;
	void Draw() override;


	int GetProjectilesCount() const override;

	int ShieldRepulse(const float3& shieldPos, float shieldForce, float shieldMaxSpeed) override;

	void SetIgnoreError(bool b) { ignoreError = b; }

	/// What steers it. Launchers foresee its path by this.
	struct Flight {
		Flight() = default;
		Flight(const float3& dir, float speed, int ttl, int uptime, float tracking, float maxRange, float range, const WeaponDef& def);
		/// Turns and accelerates it for a frame; false once it is out of fuel.
		bool Steer(const float3& pos, const float3& targetPos, const WeaponDef& def);

		float3 dir;
		float speed = 0.0f;
		float maxSpeed = 0.0f;
		float distanceToTravel = 0.0f;
		float tracking = 0.0f;
		float maxGoodDif = 0.0f;
		int uptime = 0; // frames left of going up
		int ttl = 0;
		bool turnToTarget = true;
	};
private:
	void UpdateTargeting();
	void UpdateTrajectory();

	void InitTracerParts();
	void UpdateTracerPart();
	void UpdateSmokeTrail();

private:
	float3 aimError;
	float3 oldSmoke;
	float3 oldSmokeDir;

	float tracking = 0.0f;
	float maxGoodDif = 0.0f;
	float maxSpeed = 0.0f;
	float acceleration = 0.0f;
	float distanceToTravel = 0.0f;

	int uptime = 0;
	int trailAge = 0;
	int numParts = 0;
	int missileAge = 0;
	unsigned int curTracerPart = 0;

	bool ignoreError = false;
	bool turnToTarget = true;
	bool leaveSmokeTrail = false;

	static constexpr unsigned int NUM_TRACER_PARTS = 3;
	static constexpr unsigned int MAX_NUM_AGEMODS = 20;

	static constexpr float TRACER_PARTS_STEP = 2.0f;
private:
	inline float GetSmokeSize() const;
	inline float GetSmokeColor() const;
	inline int GetSmokeTime() const;
	inline int GetSmokePeriod() const;

private:
	struct TracerPart {
		CR_DECLARE_STRUCT(TracerPart)

		float3 pos;
		float3 dir;
		float speedf = 0.0f;
		float ageMods[MAX_NUM_AGEMODS] = {1.0f};
		unsigned int numAgeMods = 0;
	};

	TracerPart tracerParts[NUM_TRACER_PARTS];
	CSmokeTrailProjectile* smokeTrail = nullptr;

public:
	// What Draw() reads, captured for the renderer.
	struct DrawState {
		const WeaponDef* weaponDef;
		std::array<TracerPart, NUM_TRACER_PARTS> tracerParts;
		unsigned int curTracerPart;
		int missileAge;
		std::array<bool, 4> validTextures;
		float3 animParams1;
		float3 animParams3;
		int createFrame;
	};
	DrawState GetDrawState() const;
	void CaptureDraw(ProjectileDrawWriter& writer) const override;
	static void DrawFrom(const DrawState& state, const float3& drawPos, int frame);
};

#endif /* STARBURST_PROJECTILE_H */
