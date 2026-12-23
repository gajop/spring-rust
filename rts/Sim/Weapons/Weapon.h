/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef WEAPON_H
#define WEAPON_H

#include <functional>
#include <vector>

#include "System/Object.h"
#include "Sim/Misc/DamageArray.h"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Projectiles/ProjectileParams.h"
#include "Sim/Weapons/WeaponFrames.h"
#include "Sim/Weapons/WeaponTarget.h"
#include "System/float3.h"

class CUnit;
class CWeaponProjectile;
struct WeaponDef;

struct WeaponVectorsState {
	float3 relAimFromPos;
	float3 relWeaponMuzzlePos;
	float3 aimFromPos;
	float3 weaponMuzzlePos;
	float3 weaponDir;
};

class CWeapon : public CObject
{
	CR_DECLARE_DERIVED(CWeapon)

public:
	CWeapon(CUnit* owner = nullptr, const WeaponDef* def = nullptr);
	virtual ~CWeapon();
	virtual void Init();

	void SetWeaponNum(int num) { weaponNum = num; }
	void DependentDied(CObject* o) override;
	virtual void SlowUpdate();
	virtual void Update();

public:
	bool Attack(const SWeaponTarget& newTarget);
	void SetAttackTarget(const SWeaponTarget& newTarget); //< does no validity checks!
	void DropCurrentTarget();
	void AimScriptFinished(bool retCode) { SetAngleGood(retCode); }
	// Every write of angleGood and reloadStatus: a change marks the owner's WeaponStates
	// change (CUnitChangeLog).
	void SetAngleGood(bool good);
	void SetReloadStatus(int frame);
	// A stunned frame: the reload one frame later (held at the last frame), without the change
	// log's mark, for a parallel pass whose caller marks; whether it changed.
	bool HoldReloadUnmarked();
	// The reload after a shot in frames, reloadTime / the owner's reloadSpeed truncated (as an
	// int: a delay an int cannot hold, or none, is INT_MAX), and the frame a shot fired now comes
	// off reload, held to an int's range.
	int ReloadDelay() const;
	int ReloadDeadline() const;
	// Move the last aim `frames` into the past (forceAim), held to an int's range.
	void ForceAim(int frames) { lastAimedFrame = WeaponFrames::ForcedAimFrame(lastAimedFrame, frames); }
	// An API's reload frame, and reload time in seconds as frames (at least 1), as ints:
	// false, `out` untouched, where the value is not finite or its int would be out of range.
	// Inline: the range test is the conversion's clamp (WeaponFrames::TruncateToInt), and a
	// caller holding the old value in `out` gets a select, no branch.
	static bool ReloadFrameFrom(float frame, int& out) {
		int value;
		const bool ok = WeaponFrames::TruncateToInt(frame, value);
		if (ok)
			out = value;
		return ok;
	}
	static bool ReloadTimeFrom(float seconds, int& frames) {
		int value;
		const bool ok = WeaponFrames::TruncateToInt(seconds * GAME_SPEED, value);
		if (ok)
			frames = std::max(1, value);
		return ok;
	}

	bool HaveTarget() const { return (currentTarget.type != Target_None); }
	bool HaveUnitTarget() const { return (currentTarget.type == Target_Unit); }
	bool HavePosTarget() const { return (currentTarget.type == Target_Pos); }
	bool HaveDeniedInterceptTarget() const;

	const SWeaponTarget& GetCurrentTarget() const { return currentTarget; }
	const float3& GetCurrentTargetPos() const { return currentTargetPos; }

	virtual const float3& GetAimFromPos(bool useMuzzle = false) const { return (useMuzzle? weaponMuzzlePos: aimFromPos); }

	bool HasIncomingProjectile(int projID) const { return (std::find(incomingProjectileIDs.begin(), incomingProjectileIDs.end(), projID) != incomingProjectileIDs.end()); }
	void AddIncomingProjectile(int projID) { incomingProjectileIDs.push_back(projID); }

public:
	/// test if the weapon is able to attack an enemy/mapspot just by its properties (no range check, no FreeLineOfFire check, ...)
	virtual bool TestTarget(const float3& pos, const SWeaponTarget& trg) const;
	/// test if the enemy/mapspot is in range/angle
	virtual bool TestRange(const float3& tgtPos, const SWeaponTarget& trg) const;
	/// test if something is blocking our LineOfFire
	virtual bool HaveFreeLineOfFire(const float3& srcPos, const float3& tgtPos, const SWeaponTarget& trg) const;
	/// test if solid cover would stop a shot on the way it flies; only asked if ChecksCover()
	virtual bool MeetsCover(const float3& srcPos, const float3& tgtPos) const;

	virtual bool CanFire(bool ignoreAngleGood, bool ignoreTargetType, bool ignoreRequestedDir) const;

	bool TryTarget(const SWeaponTarget& trg) const;
	bool TryTargetRotate(const CUnit* unit, bool userTarget, bool manualFire);
	bool TryTargetRotate(float3 tgtPos, bool userTarget, bool manualFire);
	bool TryTargetHeading(short heading, const SWeaponTarget& trg);

	bool WantOwnerRotation() const { return onlyForward; }
public:
	bool CheckTargetAngleConstraint(const float3& worldTargetDir, const float3& worldWeaponDir) const;
	float3 GetTargetBorderPos(const CUnit* targetUnit, const float3& rawTargetPos, const float3& rawTargetDir) const;

	void AdjustTargetPosToWater(float3& tgtPos, bool attackGround) const;
	float3 GetUnitPositionWithError(const CUnit* unit) const;
	float3 GetUnitLeadTargetPos(const CUnit* unit) const;
	float3 GetLeadTargetPos(const SWeaponTarget& target) const;

	float TargetWeight(const CUnit* unit) const;

	static float GetStaticRange2D(const CWeapon* w, const WeaponDef* wd, float modHeightDiff, float modProjGravity);
	static float GetLiveRange2D(const CWeapon* w, const WeaponDef* wd, float modHeightDiff, float modProjGravity) { return (w->GetRange2D(0.0f, modHeightDiff)); }

	virtual float GetRange2D(float boost, float ydiff) const;
	virtual void UpdateProjectileSpeed(const float val) { projectileSpeed = val; }
	virtual void UpdateRange(const float val) { range = val; }

	bool AutoTarget();
	void AimReady(const int value);
	void Fire(const bool scriptCall);

	float ExperienceErrorScale() const;
	float MoveErrorExperience() const;
	float AccuracyExperience() const { return (accuracyError * ExperienceErrorScale()); }
	bool ChecksCover() const;
	/// Whether solid cover stops a shot from here to there on the way it would fly.
	bool Covered(const float3& srcPos, const float3& tgtPos) const { return ChecksCover() && MeetsCover(srcPos, tgtPos); }
	/// The bit solid cover needs to stop its shots.
	virtual unsigned CoverBit() const;
	/// Whether solid cover stops the shot that is about to leave the muzzle.
	virtual bool ShotMeetsCover() { return MeetsCover(weaponMuzzlePos, currentTargetPos); }
	/// Where a gun that is fixed to an aircraft shoots: ahead, not quite at the target.
	float3 StraightAhead(const float3& srcPos, const float3& tgtPos) const;
	/// Where something thrown that only falls is after so many frames.
	static float3 Fallen(const float3& pos, const float3& speed, float gravity, float frames) {
		return pos + speed * frames + UpVector * (gravity * 0.5f * frames * (frames + 1.0f));
	}
	/// Adds a frame of a foreseen flight. Collisions also look straight ahead for a step.
	static void AddStep(std::vector<float3>& path, const float3& ahead, const float3& pos);
	float SprayAngleExperience() const { return (sprayAngle * ExperienceErrorScale()); }
	float3 SalvoErrorExperience() const { return (salvoError * ExperienceErrorScale()); }

	bool StopAttackingTargetIf(const std::function<bool(const SWeaponTarget&)>& pred);
	bool StopAttackingAllyTeam(const int ally);

	bool IsFastAutoRetargetingEnabled() const { return fastAutoRetargeting; }
	void UpdateWeaponErrorVector();
	void UpdateWeaponVectors();
	// Called when a unit script is (re)attached. The script may resolve its
	// pieces after Create returns, so a miss here is not reported; the
	// weapon's own later piece queries still warn.
	void RefreshWeaponPieces() { UpdateWeaponPieces(true, false); UpdateWeaponVectors(); }
protected:
	virtual void FireImpl(const bool scriptCall) {}
	virtual void UpdateWantedDir();
	virtual float GetPredictedImpactTime(const float3& p) const; //< how long time we predict it take for a projectile to reach target

	ProjectileParams GetProjectileParams();
	static bool TargetUnderWater(const float3& tgtPos, const SWeaponTarget&);
	static bool TargetInWater(const float3& tgtPos, const SWeaponTarget&);

	void UpdateWeaponPieces(const bool updateAimFrom = true, const bool warnMissing = true);
	float3 GetLeadVec(const CUnit* unit) const;
	float GetAccuratePredictedImpactTime(const float3& targetPos, const float3& targetSpeed) const;
	float GetSafeInterceptTime(const float3& targetPos, const float3& targetSpeed) const;

	float GetShapedWeaponRange(const float3& dir, float maxLength) const;
private:
	WeaponVectorsState SaveWeaponVectors() const;
	void LoadWeaponVectors(const WeaponVectorsState& wvs);

	void UpdateAim();
	void UpdateFire();
	bool UpdateStockpile();
	void UpdateSalvo();
	void ShotCancelled();
	void SalvoCancelled();

	void UpdateInterceptTarget();
	bool AllowWeaponAutoTarget() const;
	bool CobBlockShot() const;
	bool CheckAimingAngle() const;
	bool CanCallAimingScript(bool validAngle) const;
	bool CallAimingScript(bool waitForAim);
	void HoldIfTargetInvalid();

	bool TryTarget(const float3& tgtPos, const SWeaponTarget& trg, bool preFire = false) const;
public:
	CUnit* owner;
	CWeapon* slavedTo;                      // use this weapon to choose target

	const WeaponDef* weaponDef;

	const DynDamageArray* damages;

	int weaponNum;                          // ordering among owner's weapons

	int aimFromPiece;
	int muzzlePiece;

	int reaimTime;                          // time between successive reaims in ticks

	int reloadTime;                         // time between successive fires in ticks
	int reloadStatus;                       // next tick the weapon can fire again

	int salvoDelay;                         // delay between shots in a salvo
	int salvoSize;                          // number of shots in a salvo
	int projectilesPerShot;                 // number of projectiles per shot
	int nextSalvo;                          // when the next shot in the current salvo will fire
	int salvoLeft;                          // number of shots left in current salvo
	int salvoWindup;                        // delay before first shot (in frames)
	int ttl;                                // flight time for most projectile type weapons except for Starburst

	float range;
	float projectileSpeed;
	float accuracyError;                    // inaccuracy of whole salvo
	float sprayAngle;                       // inaccuracy of individual shots inside salvo
	float predictSpeedMod;                  // how the weapon predicts the speed of the units goes -> 1 when experience increases

	bool hasBlockShot;                      // set when the script has a BlockShot() function for this weapon
	bool hasTargetWeight;                   // set when there's a TargetWeight() function for this weapon
	bool angleGood;                         // set when script indicated ready to fire
	bool avoidTarget;                       // set when the script wants the weapon to pick a new target, reset once one has been chosen
	bool onlyForward;                       // can only fire in the forward direction of the unit (for aircraft mostly?)
	bool doTargetGroundPos;                 // (used for bombers) target the ground pos under the unit instead of the center aimPos
	bool noAutoTarget;
	bool alreadyWarnedAboutMissingPieces;

	unsigned int badTargetCategory;         // targets in this category get a lot lower targeting priority
	unsigned int onlyTargetCategory;        // only targets in this category can be targeted (default 0xffffffff)

	float buildPercent;                     // how far we have come on building current missile if stockpiling
	int numStockpiled;                      // how many missiles we have stockpiled
	int numStockpileQued;                   // how many weapons the user have added to our que

	int lastAimedFrame;                     // when the last AimWeapon script callin was performed
	int lastTargetRetry;                    // when we last recalculated target selection

	float maxForwardAngleDif;               // for onlyForward/!turret weapons, max. angle between owner->frontdir and (targetPos - owner->pos) (derived from UnitDefWeapon::maxAngleDif)
	float maxMainDirAngleDif;               // for !onlyForward/turret weapons, max. angle from <mainDir> the weapon can aim (derived from WeaponDef::tolerance)

	float heightBoostFactor;                // controls cannon range height boost. default: -1 -- automatically calculate a more or less sane value
	float autoTargetRangeBoost;

	unsigned int avoidFlags;
	unsigned int collisionFlags;

	float3 relAimFromPos;                   // aimFromPos relative to the unit
	float3 aimFromPos;                      // absolute weapon pos
	float3 relWeaponMuzzlePos;              // position of the firepoint
	float3 weaponMuzzlePos;
	float3 weaponDir;
	float3 mainDir;                         // main aiming-direction of weapon
	float3 wantedDir;                       // norm(currentTargetPos - weaponMuzzlePos)
	float3 lastRequestedDir;                // last angle we called the script with

	float3 salvoError;                      // error vector for the whole salvo
	float3 errorVector;
	float3 errorVectorAdd;

	float muzzleFlareSize;                  // size of muzzle flare if drawn

	float weaponAimAdjustPriority;
	bool fastAutoRetargeting;
	bool fastQueryPointUpdate;
	unsigned int accurateLeading;
	unsigned int burstControlWhenOutOfArc;

protected:
	// Marks the owner's WeaponTargets change (CUnitChangeLog) where the target
	// as get-unit-weapon-target reports it changed: its type, its unit or
	// projectile, or, but for a unit target, its position. Called after every
	// write of currentTarget or currentTargetPos.
	void NoteTarget();

	SWeaponTarget currentTarget;
	float3 currentTargetPos;

	// the target as NoteTarget last saw it; none on a new or restored weapon (not saved), so its
	// first NoteTarget marks: a reader that read the restored target hears of its first change
	WeaponFrames::NotedTarget notedTarget;

	// projectiles that are on the way to our interception zone
	// (eg. nuke toward a repulsor, or missile toward a shield)
	std::vector<int> incomingProjectileIDs;
};

#endif /* WEAPON_H */
