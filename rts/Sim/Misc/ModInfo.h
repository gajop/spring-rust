/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <optional>
#include <string>
#include "Sim/Misc/Resource.h"
#include "System/Sync/SHA512.hpp"
#include "Sim/Path/PFSTypes.h"

class CModInfo
{
public:
	CModInfo() { ResetState(); }

	void ResetState();
	void Init(const std::string& modFileName);

	/**
	 * Complete archive checksum of the loaded game (including dependencies),
	 * computed on first use and kept until the next Init/ResetState. An
	 * all-zero digest (scanner unavailable, archive not found) is not kept.
	 */
	sha512::raw_digest GetArchiveChecksum() const;

	/**
	 * The archive file name.
	 * examples: "Supreme Annihilation U32 V1.0.sdz", "BA704.sd7", "133855d253e657e9406122f346cfe8f1.sdp"
	 */
	std::string filename;

	/**
	 * The human readable name (including version).
	 * The lower-case version of this is used for dependency checking.
	 * examples: "Supreme Annihilation U32 V1.0", "Balanced Annihilation V7.04", "Balanced Annihilation V7.11"
	 */
	std::string humanName;
	std::string humanNameVersioned;
	/**
	 * The short name (not including version).
	 * examples: "SA", "BA", "BA"
	 */
	std::string shortName;
	/**
	 * The version
	 * examples: "U32 V1.0", "7.04", "7.11"
	 */
	std::string version;
	std::string mutator;
	std::string description;
	/// Comma-separated, platform-neutral VFS path stems from the selected game's modinfo.lua.
	std::string nativeModule;
	std::string nativeSyncedModule;
	std::string nativeUnsyncedModules;

	// Movement behaviour
	bool allowAircraftToLeaveMap;    //< determines if gunships are allowed to leave map boundaries
	bool allowAircraftToHitGround;   //< determines if aircraft (both types) can collide with terrain
	bool allowPushingEnemyUnits;     //< determines if enemy (ground-)units can be pushed during collisions
	bool allowCrushingAlliedUnits;   //< determines if allied (ground-)units can be crushed during collisions
	bool allowUnitCollisionDamage;   //< determines if units take damage from (skidding) collisions
	bool allowUnitCollisionOverlap;  //< determines if unit footprints are allowed to semi-overlap during collisions
	bool allowSepAxisCollisionTest;  //< determines if (ground-)units perform collision-testing via the SAT
	bool allowGroundUnitGravity;     //< determines if (ground-)units experience gravity during regular movement
	bool allowHoverUnitStrafing;     //< determines if (hover-)units carry their momentum sideways when turning

	// relative to a unit's maxspeed (default: inf)
	float maxCollisionPushMultiplier;

	// rate in sim frames that a unit's position in the quad grid is updated (default: 3)
	// a lower number will increase CPU load, but increase accuracy of collision detection
	int unitQuadPositionUpdateRate;

	// rate in sim frames that ground/sea units update their unit collision avoidance vectors (default: 3)
	// a lower number will increase CPU load, but improve reaction time of collision avoidance
	int groundUnitCollisionAvoidanceUpdateRate;

	// Guard behaviour
	/// The distance that a guardee must move before the guard goal is recalculated
	float guardRecalculateThreshold;
	/// The distance that a guardian will stop at nearing a stopped guardee
	float guardStoppedProximityGoal;
	/// The extra distance a guardian will keep from a stopped guardee
	float guardStoppedExtraDistance;
	/// The distance the guardian is considered to be in guarding range and will match the velocity
	float guardMovingProximityGoal;
	/// A multiplier for the moving goal while guarding, smaller values will result in higher detail movement but more performance cost
	float guardMovingIntervalMultiplier;
	/// Limit for the intercept when a guardian is not in guarding range
	float guardInterceptionLimit;

	// Build behaviour
	/// Should constructions without builders decay?
	bool constructionDecay;
	/// How long until they start decaying?
	int constructionDecayTime;
	/// How fast do they decay?
	float constructionDecaySpeed;
	/// When units are created, issue a move command off of the factory pad.
	bool insertBuiltUnitMoveCommand;
	/// Whether queued build overlap checks use yardmaps after their rectangular broad phase.
	bool useYardmapsForQueuedBuildOverlap;

	// Damage behaviour
	/// unit pieces flying off (usually on death)
	float debrisDamage;

	/* FIXME: ideally things like debris / forest fire AoE would also
	 * be configurable, but it would be best to implement it as a fake
	 * weapon def as opposed to a loose collection of modrules. */

	// Reclaim behaviour
	/// 0 = 1 reclaimer per feature max, otherwise unlimited
	int multiReclaim;
	/// 0 = gradual reclaim, 1 = all reclaimed at end, otherwise reclaim in reclaimMethod chunks
	int reclaimMethod;
	/// 0 = Revert to wireframe and gradual reclaim, 1 = Subtract HP and give full metal at end, default 1
	int reclaimUnitMethod;
	/// How much resources should reclaiming a unit cost
	SResourcePack reclaimUnitCostFactor;
	/// How much resources should unit reclaim return
	SResourcePack reclaimUnitEfficiency;
	/// How much resources should reclaiming a feature cost
	SResourcePack reclaimFeatureCostFactor;
	/// Does wireframe reclaim drain health? default true
	bool reclaimUnitDrainHealth;
	/// Allow reclaiming enemies? default true
	bool reclaimAllowEnemies;
	/// Allow reclaiming allies? default true
	bool reclaimAllowAllies;

	// Repair behaviour
	/// How much resources should repair cost
	SResourcePack repairCostFactor;

	// Resurrect behaviour
	/// How much resources should resurrect cost
	SResourcePack resurrectCostFactor;

	// Capture behaviour
	/// How much resources should capture cost
	SResourcePack captureCostFactor;


	float unitExpMultiplier;
	float unitExpPowerScale;
	float unitExpHealthScale;
	float unitExpReloadScale;
	float unitExpGrade;


	// Paralyze behaviour
	/// time it takes for paralysis to decay by 100% in seconds
	float paralyzeDeclineRate;

	/// paralyze unit depending on maxHealth? if not depending on current health, default true
	bool paralyzeOnMaxHealth;


	// Transportation behaviour
	/// If false, every unit using a tank or kbot movedef gets `cantBeTransported = true` override in its unit def. Defaults to true.
	bool transportGround;
	/// If false, every unit using a hovercraft movedef gets `cantBeTransported = true` override in its unit def. Defaults to false.
	bool transportHover;
	/// If false, every unit using a ship movedef gets `cantBeTransported = true` override in its unit def. Defaults to false.
	bool transportShip;
	/// If false, every aircraft gets `cantBeTransported = true` override in its unit def. Defaults to false.
	bool transportAir;
	/// If false, transported units cannot be manually or automatically targeted
	bool targetableTransportedUnits;

	// Fire-on-dying-units behaviour
	/// Do units fire at enemies running Killed() script?
	bool fireAtKilled;
	/// Do units fire at crashing aircraft?
	bool fireAtCrashing;

	/// 0=no flanking bonus;  1=global coords, mobile;  2=unit coords, mobile;  3=unit coords, locked
	int flankingBonusModeDefault;

	// maximum damage bonus granted by flanking bonus. Can use a number less than 1 to reduce damage.
	float flankingBonusMaxDefault;

	// minimum damage bonus granted by flnaking bonus. Can use a number less than 1 to reduce damage.
	float flankingBonusMinDefault;

	// Sensor behaviour
	/// miplevel for los
	int losMipLevel;
	/// miplevel to use for airlos
	int airMipLevel;
	/// miplevel to use for radar, sonar, seismic, jammer, ...
	int radarMipLevel;
	/// How high over the ground the los and airlos info textures show what solid cover hides
	/// (FeatureDef occludesLos). 0: they show how far sensors reach, as if nothing hid anything.
	float losCoverHeight;

	/// when underwater, units are not in LOS unless also in sonar
	bool requireSonarUnderWater;
	/// when unit->alwaysVisible is true, it is visible even when cloaked
	bool alwaysVisibleOverridesCloaked;
	/// ignore enemies when checking decloak if they are further than their spherical sight range
	bool decloakRequiresLineOfSight;
	/// should _all_ allyteams share the same jammermap
	bool separateJammers;


	enum {
		FEATURELOS_NONE = 0,
		FEATURELOS_GAIAONLY,
		FEATURELOS_GAIAALLIED,
		FEATURELOS_ALL,
	};

	/// feature visibility style: 0 - no LOS for features, 1 - gaia features visible
	/// 2 - gaia/allied features visible, 3 - all features visible
	int featureVisibility;

	// PFS
	/// which pathfinder system (NOP, DEFAULT/legacy, or QT) the mod will use
	int pathFinderSystem;

	/// Minimum delay after unit has made progress to next waypoint before allowing repath
	int pfRepathDelayInFrames;

	/// Minimum wait time after the the last repath before a unit is permitted to request a new one.
	int pfRepathMaxRateInFrames;

	/// Point at which a region is considered bad for raw path tracing.
	float pfRawMoveSpeedThreshold;

	/// Limits how many nodes the QTPFS pathing system is permitted to search. A smaller number
	/// improves CPU performance, but a larger number will resolve longer paths better, without
	/// needing to refresh the path.
	int qtMaxNodesSearched;

	/// Limits how many nodes the QTPFS pathing system is permitted to search, like
	/// qtMaxNodesSearched, except that it calculated based off a relative to walkable nodes
	/// in the map. The larger of this and qtMaxNodesSearched will be used.
	float qtMaxNodesSearchedRelativeToMapOpenNodes;

	/// Minimum size, in elmos, an incomplete path has to be to allow the path to be refreshed.
	/// Once the path is smaller than this distance then the system assumes the path cannot be
	/// improved further. A larger number reduces CPU usage, but also increases the chance that
	/// a unit will become trapped in a complex terrain/base setup even if there's a route that
	/// would bring the unit nearer to the goal.
	float qtRefreshPathMinDist;

	float pfRawDistMult;
	float pfUpdateRateScale;

	bool enableSmoothMesh;

	/// If set, overrides the map's gravity (in elmo/s^2, same units as mapinfo `gravity`).
	std::optional<float> forcedMapGravityStrength;

	/// Reduce the resolution of the smooth mesh by the divider value. Increasing the value reduces
	/// the accuracy of the smooth mesh, but improves performance. Minimum 1, default 2.
	int smoothMeshResDivider;

	/// Radius in heightmap squares to use the smooth the mesh gradients. Increasing value
	/// increases the area that a given point uses to find the local highest point, and the
	/// distance of the slope. Default is 40.
	int smoothMeshSmoothRadius;

	int quadFieldQuadSizeInElmos;

	/// Ceiling in MiB on the linear memory of each Core Wasm module (the Lua
	/// counterpart, LuaAllocLimit, caps all Lua states together). Set with
	/// system.WasmMemoryLimit in gamedata/modrules.lua; default 512, allowed 1..4096.
	int wasmMemoryLimitMiB;
	/// Game-owned checksum cadence; diagnostics still log every frame.
	int wasmStateHashInterval;
	/// Wasm modules may use fixed-width SIMD (simd128): system.WasmSimd in
	/// gamedata/modrules.lua; default off. Relaxed SIMD is never enabled here.
	bool wasmSimd;
	static constexpr int WASM_MEMORY_LIMIT_MIB_DEFAULT = 512;
	static constexpr int WASM_MEMORY_LIMIT_MIB_MAX = 4096;

	/// Whether the unit, feature, weapon and projectile pools are written in full when the game
	/// loads, so that their memory is resident before objects need it (modrules
	/// system.prefaultObjectPools, default true). False: a pool page becomes resident when an
	/// object first uses it, so the pools cost memory in proportion to the objects a game has.
	bool prefaultObjectPools;

	bool nativeExcessSharing;
	bool allowTake;
	bool allowEnginePlayerlist;
	/// Whether the engine lays out and draws its own command panel (modrules
	/// system.allowEngineCommandPanel, default true). False: every available command stays
	/// usable through actions, hotkeys and the API, but the panel places no buttons, as when a
	/// LuaUI LayoutButtons returns an empty layout. For games that draw their own interface.
	bool allowEngineCommandPanel;
	/// Whether the engine draws its own pre-game panel while players load and ready up: the
	/// start state ("Waiting for players", "Choose start pos", the countdown), the player list
	/// and the start position selector's ready box (modrules system.allowEngineGameSetupPanel,
	/// default true). False draws none of it, as when a LuaUI GameSetup callin says it draws the
	/// panel itself; readiness and the start are unchanged. For games that draw their own.
	bool allowEngineGameSetupPanel;

	// how often to report wind speed/direction to wind gens
	int windChangeReportPeriod;

	// If true, players can select their start position by clicking the map
	bool useStartPositionSelecter;

private:
	mutable std::optional<sha512::raw_digest> archiveChecksum;
};

extern CModInfo modInfo;
