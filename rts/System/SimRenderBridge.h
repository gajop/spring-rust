/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "System/SimRenderState.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bitset>
#include <cmath>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Game/Players/PlayerStatistics.h"
#include "Lua/LuaObjectMaterial.h"
#include "Rendering/Env/NanoParticles/NanoParticleDefs.h"
#include "Sim/Misc/CollisionVolume.h"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/SightLayers.h"
#include "Sim/Misc/TeamStatistics.h"
#include "Sim/Units/CommandAI/CommandDescription.h"
#include "System/Matrix44f.h"
#include "System/Misc/SpringTime.h"
#include "System/Transform.hpp"
#include "System/UnorderedMap.hpp"
#include "System/float3.h"

class CGame;
class CUnit;
class CFeature;
class Command;
struct S3DModel;
struct S3DModelPiece;
struct UnitDef;
struct FeatureDef;
struct WeaponDef;
struct GroundDecalSnapshot;
struct ProjectileDrawSnapshot;
struct InMapDrawSnapshot;
class WasmInterfaceSystem;

namespace SimRenderBridge {

struct AllyTeamMask : std::bitset<MAX_TEAMS> {
	bool Contains(int allyTeam) const
	{
		return allyTeam >= 0 && allyTeam < MAX_TEAMS && (*this)[allyTeam];
	}
};

struct LocalPerspective {
	int team = -1;
	int allyTeam = -1;
	bool spectating = false;
	bool fullView = false;
};

struct UnitSnap;
struct FeatureSnap;
struct RulesParamSnap;
struct WeaponSnap;

struct DeferredWasmEvent {
	std::uint32_t callinOrdinal = 0;
	std::uint64_t sequence = 0;
	bool isSyncedMessage = false;
	int frameNum = -1;
	LocalPerspective perspective;
	std::array<std::shared_ptr<const UnitSnap>, 3> units;
	// Each event unit's parameter and weapon ranges point into these arrays.
	std::vector<RulesParamSnap> unitRulesParams;
	std::vector<WeaponSnap> unitWeapons;
	std::array<AllyTeamMask, 3> inAirLos; // of each of the units, at that moment
	std::shared_ptr<const FeatureSnap> feature;
	std::optional<AllyTeamMask> positionVisible;
	float3 visiblePosition;
	std::vector<std::uint8_t> queryBytes;
	std::vector<std::uint8_t> extraBytes;
};

struct DeferredRenderAction {
	enum class Kind : std::uint8_t {
		CreateEndGameBox,
		ClearSelection,
		RemoveSelectedUnit,
		DestroyUnitRenderState,
		ClearUnitGroup,
		PossibleCommandChange,
		PlayerStartSpectating,
		PlayerJoinTeam,
		FpsControlStart,
		FpsControlStop,
		UpdateWordCompletion,
		MapPointNotification,
	};
	Kind kind = Kind::ClearSelection;
	std::uint64_t sequence = 0;
	std::int32_t intArg = 0;
	std::int32_t secondIntArg = 0;
	std::vector<unsigned char> byteArgs;
	float3 position = ZeroVector;
};

struct PieceSnap {
	Transform previousTransform;
	Transform currentTransform;
	const S3DModelPiece* original = nullptr;
	bool scriptVisible = true;

	CMatrix44f GetModelSpaceMatrix() const { return currentTransform.ToMatrix(); }
	float3 GetEmitPos() const;
	float3 GetEmitDir() const;
};

struct RulesParamSnap {
	std::string_view name; // points into interned deque; valid until StopSimThread()
	int los = 0;
	std::uint8_t kind = 0; // 0 = float, 1 = bool, 2 = string
	float numVal = 0.0f;
	bool boolVal = false;
	std::string strVal;
};

struct CommandSnap {
	std::int32_t cmdID = 0;
	std::int32_t aiCmdID = 0;
	std::uint8_t options = 0;
	std::uint32_t tag = 0;
	std::int32_t timeOut = 0;
	std::uint32_t paramOffset = 0;
	std::uint32_t paramCount = 0;
	Command Decode(std::span<const float> params) const;
};

struct BuildQueueSnap {
	std::int32_t unitDefID = 0;
	std::uint32_t numOrdered = 0;
};

struct WeaponSnap {
	std::uint8_t targetType = 0; // as UnitWeaponTarget: 0=none, 1=unit, 2=ground, 3=intercept
	std::int32_t targetId = -1;
	float3 targetPos = ZeroVector;
	float3 aimFromPos = ZeroVector;
	float3 weaponMuzzlePos = ZeroVector;
	float3 weaponDir = ZeroVector; // CWeapon::GetPointingDir
	float interceptionCoverage = 0.0f;
	bool interceptorAvailable = false;
};

struct UnitSnap {
	std::int32_t id = -1;
	std::int64_t lifetime = 0;
	std::int32_t unitDefId = -1;
	std::int32_t decoyDefId = -1;
	std::int32_t team = 0;
	std::int32_t allyTeam = 0;

	bool neutral = false;
	bool isDead = false;
	bool noDraw = false;
	bool isInVoid = false;
	bool isInWater = false;
	bool isUnderWater = false;
	int moveClass = -1;
	bool cloaked = false;
	bool leavesGhost = false;
	bool beingBuilt = false;
	bool crashing = false;
	bool isStunned = false;
	bool luaDraw = false;
	bool noSelect = false;
	bool noMinimap = false;
	bool noGroup = false;
	bool alwaysUpdateMat = false;
	std::uint8_t engineDrawMask = 0xFF;
	bool drawIcon = true;
	bool hasCommandAI = false;
	bool isFactory = false;
	bool isBuilder = false;
	bool immobile = false;
	bool activated = false;
	bool wantCloak = false;
	bool repeatOrders = false;
	bool autoLand = false;
	bool loopbackAttack = false;
	float autoRepairLevel = -1.0f;
	bool useHighTrajectory = false;
	bool armoredState = false;
	bool blocking = false;
	bool crushable = false;
	bool blockEnemyPushing = false;
	bool blockHeightChanges = false;
	std::uint32_t collidableState = 0;

	std::uint32_t category = 0;
	std::int32_t buildFacing = 0;
	std::int32_t fireState = 0;
	std::int32_t moveState = 0;
	std::int16_t heading = 0;
	std::int32_t transporterId = -1;
	std::int32_t selfDCountdown = 0;
	float armoredMultiple = 1.0f;
	float decloakDistance = 0.0f;
	float experience = 0.0f;
	float metalCost = 0.0f;
	float energyCost = 0.0f;
	float buildTime = 0.0f;
	float metalMake = 0.0f;
	float metalUse = 0.0f;
	float energyMake = 0.0f;
	float energyUse = 0.0f;
	float harvestMetal = 0.0f;
	float harvestEnergy = 0.0f;
	std::int32_t stockpile = 0;
	std::int32_t stockpileQueued = 0;
	float maxRange = 0.0f;

	float3 pos = ZeroVector;
	float3 oldPos = ZeroVector;
	float3 speed = ZeroVector;
	float speedMagnitude = 0.0f;
	float3 midPos = ZeroVector;
	float3 relMidPos = ZeroVector;
	float3 modelMidOffset = ZeroVector;
	float3 aimPos = ZeroVector;
	float3 posErrorVector = ZeroVector;
	AllyTeamMask posErrorMask;
	float3 frontdir = FwdVector;
	float3 updir = UpVector;
	float3 rightdir = RgtVector;
	Transform preFrameTra;
	Transform currTra;

	float radius = 0.0f;
	float drawRadius = 0.0f;
	float height = 0.0f;
	float mass = 0.0f;
	int2 footprint;
	int2 moveFootprint;

	float health = 0.0f;
	float maxHealth = 1.0f;
	float paralyzeDamage = 0.0f;
	float captureProgress = 0.0f;
	float buildProgress = 1.0f;

	float losRadius = 0.0f;
	float airLosRadius = 0.0f;
	float radarRadius = 0.0f;
	float sonarRadius = 0.0f;
	float jammerRadius = 0.0f;
	float sonarJamRadius = 0.0f;
	float seismicRadius = 0.0f;

	AllyTeamMask inLosMask;
	AllyTeamMask inRadarMask;
	AllyTeamMask prevLosMask;
	AllyTeamMask contraRadarMask;

	const S3DModel* model = nullptr;
	const UnitDef* unitDef = nullptr;
	CollisionVolume selectionVolume;
	CollisionVolume collisionVolume;
	std::uint32_t pieceVolumeOffset = 0;
	std::uint16_t paletteIndex = 0;
	std::size_t customIconIndex = static_cast<std::size_t>(-1);
	std::size_t currentIconIndex = 0;
	float iconRadius = 0.0f;

	std::uint32_t pieceOffset = 0;
	std::uint32_t pieceCount = 0;
	std::uint32_t rulesParamOffset = 0;
	std::uint32_t rulesParamCount = 0;
	std::uint32_t weaponOffset = 0;
	std::uint32_t weaponCount = 0;
	std::uint32_t commandOffset = 0;
	std::uint32_t commandCount = 0;
	std::optional<unsigned int> activeBuildCommandTag;
	std::uint32_t commandDescOffset = 0;
	std::uint32_t commandDescCount = 0;
	int commandPage = 0;
	std::uint32_t factoryCmdOffset = 0;
	std::uint32_t factoryCmdCount = 0;
	std::uint32_t buildQueueOffset = 0;
	std::uint32_t buildQueueCount = 0;

	// Render-thread-only mutable scratch updated during Draw()
	mutable float3 drawPos = ZeroVector;
	mutable float3 drawMidPos = ZeroVector;
	mutable CMatrix44f drawTransform;
	mutable uint32_t worldTransformOffset = ~0u;
	mutable uint32_t uniformOffset = ~0u;
	mutable uint32_t bindPoseOffset = ~0u;
	mutable bool isIcon = false;
	mutable float drawIconRadius = 0.0f;
	mutable std::uint8_t drawFlag = 0;
	mutable std::uint32_t currentLod = 0;
	mutable bool inView = false;
};

struct FeatureSnap {
	std::int32_t id = -1;
	std::int64_t lifetime = 0;
	std::int32_t featureDefId = -1;
	std::int32_t team = 0;
	std::int32_t allyTeam = 0;

	bool noDraw = false;
	bool isInVoid = false;
	bool isInWater = false;
	bool noFade = false;
	float minDrawPixels = 0.0f;
	bool noSelect = false;
	bool luaDraw = false;
	bool alwaysUpdateMat = false;
	std::uint8_t engineDrawMask = 0xFF;
	bool blocking = false;
	bool crushable = false;
	bool blockEnemyPushing = false;
	bool blockHeightChanges = false;
	std::uint32_t collidableState = 0;
	std::int32_t resurrectUnitDefId = -1;
	mutable float drawAlpha = 1.0f;

	float3 pos = ZeroVector;
	float3 speed = ZeroVector;
	float speedMagnitude = 0.0f;
	float3 midPos = ZeroVector;
	float3 relMidPos = ZeroVector;
	float3 modelMidOffset = ZeroVector;
	float3 frontdir = FwdVector;
	float3 updir = UpVector;
	float3 rightdir = RgtVector;
	Transform preFrameTra;
	Transform currTra;

	float radius = 0.0f;
	float drawRadius = 0.0f;
	float health = 0.0f;
	float maxHealth = 1.0f;
	float reclaimLeft = 1.0f;
	float metal = 0.0f;
	float energy = 0.0f;
	std::int16_t heading = 0;
	AllyTeamMask inLosMask;

	const S3DModel* model = nullptr;
	const FeatureDef* featureDef = nullptr;
	CollisionVolume selectionVolume;
	CollisionVolume collisionVolume;
	std::uint32_t pieceVolumeOffset = 0;
	std::uint16_t paletteIndex = 0;

	std::uint32_t pieceOffset = 0;
	std::uint32_t pieceCount = 0;
	std::uint32_t rulesParamOffset = 0;
	std::uint32_t rulesParamCount = 0;

	// Render-thread-only mutable scratch
	mutable float3 drawPos = ZeroVector;
	mutable float3 drawMidPos = ZeroVector;
	mutable CMatrix44f drawTransform;
	mutable uint32_t worldTransformOffset = ~0u;
	mutable uint32_t uniformOffset = ~0u;
	mutable uint32_t bindPoseOffset = ~0u;
	mutable std::uint8_t drawFlag = 0;
	mutable std::uint32_t currentLod = 0;
	mutable bool inView = false;
};

struct ProjectileSnap {
	std::int32_t id = -1;
	std::int32_t weaponDefId = -1;
	std::int32_t ownerId = -1;
	std::int32_t team = 0;
	std::int32_t allyTeam = 0;

	bool synced = true;
	bool weapon = false;
	bool piece = false;
	bool luaDraw = false;
	bool intercepted = false;
	bool alwaysVisible = false;
	bool useAirLos = false;
	bool ended = false; // goes with the next frame

	float drawRadius = 0.0f;
	float3 pos = ZeroVector;
	float3 oldPos = ZeroVector;
	float3 speed = ZeroVector;
	float3 dir = FwdVector;
	float mygravity = 0.0f;
	int ttl = 0;

	std::uint8_t targetType = 0; // 0=none, 'g', 'u', 'f', 'p'
	std::int32_t targetId = -1;
	float3 targetPos = ZeroVector;
};

struct GhostSnap {
	const S3DModel* model = nullptr;
	float3 pos = ZeroVector;
	float3 midPos = ZeroVector;
	float radius = 0.0f;
	std::size_t icon = 0;
	int unitId = -1; // negative for a dead ghost
	int facing = 0;
	std::uint8_t team = 0;
	std::uint16_t palette = 0;
};

struct LosMapSnap {
	int sizeX = 0;
	int sizeY = 0;
	float invGridSize = 0.0f;
	std::vector<std::vector<std::uint16_t>> allyMaps;
	HiddenSquares hidden; // of the ally team whose map is drawn

	bool InSight(const float3& p, int allyTeam) const;
	/// ILosType::Shows, by the map that is drawn; as InSight for other ally teams.
	bool Shows(const float3& p, int allyTeam) const;
};

struct ProjectileEventSnap {
	ProjectileSnap projectile;
	AllyTeamMask visible;
};

// Single-object queries during replay see the projectile as it was at the event,
// even if it was updated, deleted, or its ID reused before snapshot adoption.
class ScopedWasmEventReplay {
public:
	ScopedWasmEventReplay(const DeferredWasmEvent& event, const ProjectileEventSnap* projectile);
	~ScopedWasmEventReplay();

	ScopedWasmEventReplay(const ScopedWasmEventReplay&) = delete;
	ScopedWasmEventReplay& operator=(const ScopedWasmEventReplay&) = delete;

private:
	const DeferredWasmEvent* previousEvent;
	const ProjectileEventSnap* previousProjectile;
};

int RenderGameFrame();
const ProjectileEventSnap* GetReplayProjectileEvent(int projectileId);
const DeferredWasmEvent* GetReplayEvent();
LocalPerspective SimulationPerspective();
void PublishLocalPerspective();
void ApplyLocalPerspective();
void SetSimulationPerspective(LocalPerspective perspective);
void RecordInputStats(int keyPresses, int mouseClicks, int mousePixels);
void RecordCommandStats(int unitCommands);
void ApplyInputStats();

struct UnitDefCostsSnap {
	float metalCost;
	float energyCost;
	float buildTime;
	float metalUpkeep;
	float energyUpkeep;
};

struct TeamSnap {
	std::array<std::uint8_t, 4> color{};
	std::array<std::uint8_t, 4> origColor{};
	std::int32_t teamId = -1;
	std::int32_t allyTeam = 0;
	int leader = -1;
	std::string side;
	std::string controllerName;
	std::string luaAI;
	std::vector<std::pair<std::string, std::string>> options;
	bool isDead = false;
	bool gaia = false;
	bool hasAI = false;
	bool hasLeader = false;
	bool hasValidStartPos = false;
	float3 startPos = ZeroVector;
	float metal = 0.0f;
	float metalStorage = 0.0f;
	float metalPull = 0.0f;
	float metalIncome = 0.0f;
	float metalExpense = 0.0f;
	float metalShare = 0.0f;
	float metalSent = 0.0f;
	float energy = 0.0f;
	float energyStorage = 0.0f;
	float energyPull = 0.0f;
	float energyIncome = 0.0f;
	float energyExpense = 0.0f;
	float energyShare = 0.0f;
	float energySent = 0.0f;
	std::uint32_t unitCount = 0;
	std::uint32_t maxUnits = 0;
	std::uint32_t rulesParamOffset = 0;
	std::uint32_t rulesParamCount = 0;
	TeamStatistics currentStats{};
	std::vector<TeamStatistics> finalStats;
};

struct PlayerSnap {
	std::string name;
	std::string country;
	std::vector<std::pair<std::string, std::string>> options;
	float cpuUsage = 0.0f;
	int ping = 0;
	int rank = 0;
	bool desynced = false;
	bool isFromDemo = false;
	bool hasSkirmishAIsInTeam = false;
	std::int32_t playerId = -1;
	std::int32_t team = -1;
	std::int32_t controlledUnitId = -1;
	float3 directControlCameraPos = ZeroVector;
	bool directControlFreeFire = false;
	float directControlTargetDistance = 0.0f;
	bool active = false;
	bool spectator = false;
	AllyTeamMask controlledTeams;
	std::uint32_t rulesParamOffset = 0;
	std::uint32_t rulesParamCount = 0;
	PlayerStatistics currentStats;
};

struct WaitCommandSnap {
	// the key the queues' CMD_WAIT carries, and the unit of a unit's own timer (-1: shared)
	int key = 0;
	int unit = -1;
	std::string stateText;
	std::vector<int> targets;
};

struct DirectControlWeaponSnap {
	const WeaponDef* definition = nullptr;
	float3 aimFrom;
	float3 wantedDirection;
	float range = 0.0f;
	float reloadTime = 0.0f;
	float stockpileProgress = 0.0f;
	int reloadStatus = 0;
	int stockpiled = 0;
	int queued = 0;
	bool angleGood = false;
	bool onlyForward = false;
};

struct RenderSnapshot {
	int frameNum = 0;
	std::uint64_t publication = 0;
	unsigned prevFrameChecksum = 0;
	bool paused = false;
	bool gameOver = false;
	float minHeight = 0.0f;
	float maxHeight = 0.0f;
	bool cheatEnabled = false;
	int godMode = 0;
	bool editDefsEnabled = false;
	bool noCost = false;
	bool noHelperAIs = false;
	float tidal = 0.0f;
	float3 wind = ZeroVector;
	float windStrength = 0.0f;
	float speedFactor = 1.0f;
	float wantedSpeedFactor = 1.0f;
	float baseRadarErrorSize = 0.0f;
	float baseRadarErrorMult = 1.0f;
	float collisionReach = 0.0f;
	spring_time simTime = spring_notime;
	// When the simulation published this state: from then on it can be drawn.
	spring_time publishTime = spring_notime;
	AllyTeamMask globalLos;
	std::vector<std::vector<bool>> alliances;
	std::array<float, MAX_TEAMS> allyRadarErrorSize{};

	std::vector<UnitSnap> units;
	std::vector<std::int32_t> unitIdToIdx;
	int quadStride = 0;
	std::vector<std::pair<std::uint32_t, std::uint32_t>> unitQuadRanges;
	std::vector<int> occupiedUnitQuads;
	std::vector<std::uint32_t> quadUnitIndices;
	std::vector<UnitSnap> dyingUnits;
	spring::unordered_map<std::int32_t, std::int32_t> dyingUnitIdToIdx;

	std::vector<FeatureSnap> features;
	std::vector<std::int32_t> featureIdToIdx;
	struct GeothermalSpot {
		float3 pos;
		float radius;
	};
	std::vector<GeothermalSpot> geothermalSpots;
	std::vector<FeatureSnap> dyingFeatures;
	spring::unordered_map<std::int32_t, std::int32_t> dyingFeatureIdToIdx;

	std::vector<ProjectileSnap> projectiles;
	std::vector<std::int32_t> projIdToIdx;
	std::vector<NanoParticles::ParticleDrawState> nanoParticles;
	std::uint32_t nanoParticleGeneration = 0;
	std::vector<std::vector<GhostSnap>> ghostsByAllyTeam;
	std::shared_ptr<const GroundDecalSnapshot> groundDecals;
	std::shared_ptr<ProjectileDrawSnapshot> projectileDraw;

	std::vector<TeamSnap> teams;
	std::vector<UnitDefCostsSnap> unitDefCosts;
	std::vector<RulesParamSnap> teamRulesParams;
	std::vector<PlayerSnap> players;
	std::shared_ptr<const InMapDrawSnapshot> mapDraw;
	std::vector<WaitCommandSnap> waitCommands;
	std::vector<DirectControlWeaponSnap> directControlWeapons;
	bool directControlUsesHeading = false;
	std::vector<RulesParamSnap> playerRulesParams;

	std::vector<PieceSnap> pieces;
	std::vector<CollisionVolume> pieceVolumes;
	std::vector<RulesParamSnap> unitRulesParams;
	std::vector<RulesParamSnap> featureRulesParams;
	std::vector<WeaponSnap> unitWeapons;
	std::vector<CommandSnap> unitCommands;
	std::vector<SCommandDescription> commandDescriptions;
	std::vector<std::uint32_t> unitCommandDescIndices;
	std::vector<float> unitCommandParams;
	std::vector<BuildQueueSnap> factoryBuildQueues;
	std::vector<RulesParamSnap> gameRulesParams;

	LosMapSnap losMap;
	LosMapSnap airLosMap;
	std::vector<int2> coveredInAir; // units (x) solid cover hides from an ally team's (y) air sight
	LosMapSnap radarMap;
	LosMapSnap jammerMap;
	LosMapSnap sonarMap;
	LosMapSnap sonarJammerMap;
	bool separateJammers = false;

	bool InRadar(const float3& pos, int allyTeam) const;
	// its own side's shot, or one in sight as CLosHandler::InLos has it
	bool SeesProjectile(const ProjectileSnap& p, int allyTeam) const
	{
		if (p.allyTeam == allyTeam || p.alwaysVisible || globalLos.Contains(allyTeam))
			return true;
		const LosMapSnap& map = p.useAirLos ? airLosMap : losMap;
		return map.Shows(p.pos, allyTeam) || map.Shows(p.pos + p.speed, allyTeam);
	}
	bool InJammer(const float3& pos, int allyTeam) const;
	bool HasGeothermalSpot(const float3& pos, int footprintX, int footprintZ) const
	{
		const int extentX = (footprintX - 1) * (SQUARE_SIZE >> 1);
		const int extentZ = (footprintZ - 1) * (SQUARE_SIZE >> 1);
		const float searchRadius = std::max(footprintX, footprintZ) * 6;
		return std::ranges::any_of(geothermalSpots, [&](const GeothermalSpot& spot) {
			// The footprint lies inside the query circle in XZ. Match the
			// live QuadField's additional distance check in three dimensions.
			const float radius = searchRadius + spot.radius;
			return std::abs(pos.x - spot.pos.x) < extentX &&
				std::abs(pos.z - spot.pos.z) < extentZ &&
				pos.SqDistance(spot.pos) < radius * radius;
		});
	}

	// Lazy render-thread-only acceleration structures (built on first query, cleared in CaptureSnapshot).
	mutable bool teamIndexBuilt = false;
	mutable std::vector<std::vector<std::uint32_t>> unitsByTeam;

	mutable bool spatialGridBuilt = false;
	mutable float spatialInvCellSize = 1.0f / 256.0f;
	mutable int spatialGridW = 0;
	mutable int spatialGridH = 0;
	mutable std::vector<std::int32_t> unitCellHeads;
	mutable std::vector<std::int32_t> unitCellNext;
	mutable std::vector<std::int32_t> featureCellHeads;
	mutable std::vector<std::int32_t> featureCellNext;

	void ClearLazyIndices() const {
		teamIndexBuilt = false;
		spatialGridBuilt = false;
	}
	void EnsureTeamIndex() const;
	void EnsureSpatialGrid() const;

	std::span<const std::uint32_t> GetQuadUnitIndices(int quad) const {
		if (quad < 0 || static_cast<std::size_t>(quad) >= unitQuadRanges.size())
			return {};
		const auto [offset, count] = unitQuadRanges[quad];
		return std::span(quadUnitIndices).subspan(offset, count);
	}

	const std::vector<std::uint32_t>& GetTeamUnitIndices(int teamId) const {
		EnsureTeamIndex();
		static const std::vector<std::uint32_t> kEmpty;
		if (teamId < 0 || static_cast<std::size_t>(teamId) >= unitsByTeam.size())
			return kEmpty;
		return unitsByTeam[teamId];
	}

	int SpatialCell(float position, int count) const {
		if (!(position > 0.0f))
			return 0;
		return static_cast<int>(std::min(position * spatialInvCellSize, static_cast<float>(count - 1)));
	}

	template <typename Fn>
	void ForEachUnitInBox(float minX, float minZ, float maxX, float maxZ, Fn&& fn) const {
		EnsureSpatialGrid();
		if (spatialGridW <= 0 || spatialGridH <= 0)
			return;
		const int x0 = SpatialCell(minX, spatialGridW);
		const int x1 = SpatialCell(maxX, spatialGridW);
		const int z0 = SpatialCell(minZ, spatialGridH);
		const int z1 = SpatialCell(maxZ, spatialGridH);
		for (int cz = z0; cz <= z1; ++cz) {
			const int rowOff = cz * spatialGridW;
			for (int cx = x0; cx <= x1; ++cx) {
				for (std::int32_t idx = unitCellHeads[rowOff + cx]; idx >= 0; idx = unitCellNext[idx]) {
					fn(units[idx]);
				}
			}
		}
	}

	template <typename Fn>
	void ForEachFeatureInBox(float minX, float minZ, float maxX, float maxZ, Fn&& fn) const {
		EnsureSpatialGrid();
		if (spatialGridW <= 0 || spatialGridH <= 0)
			return;
		const int x0 = SpatialCell(minX, spatialGridW);
		const int x1 = SpatialCell(maxX, spatialGridW);
		const int z0 = SpatialCell(minZ, spatialGridH);
		const int z1 = SpatialCell(maxZ, spatialGridH);
		for (int cz = z0; cz <= z1; ++cz) {
			const int rowOff = cz * spatialGridW;
			for (int cx = x0; cx <= x1; ++cx) {
				for (std::int32_t idx = featureCellHeads[rowOff + cx]; idx >= 0; idx = featureCellNext[idx]) {
					fn(features[idx]);
				}
			}
		}
	}

	const PlayerSnap* FindPlayer(std::int32_t playerId) const {
		if (playerId < 0 || static_cast<std::size_t>(playerId) >= players.size())
			return nullptr;
		return &players[playerId];
	}

	const RulesParamSnap* FindPlayerRulesParam(const PlayerSnap& p, std::string_view name) const {
		const std::uint32_t end = p.rulesParamOffset + p.rulesParamCount;
		for (std::uint32_t i = p.rulesParamOffset; i < end; ++i) {
			if (playerRulesParams[i].name == name)
				return &playerRulesParams[i];
		}
		return nullptr;
	}

	const UnitSnap* FindUnit(std::int32_t id) const {
		if (const auto* event = GetReplayEvent(); event != nullptr) {
			for (const auto& unit : event->units) {
				if (unit != nullptr && unit->id == id)
					return unit.get();
			}
		}
		if (id < 0 || static_cast<std::size_t>(id) >= unitIdToIdx.size())
			return nullptr;
		const std::int32_t idx = unitIdToIdx[id];
		return (idx >= 0) ? &units[idx] : nullptr;
	}

	const UnitSnap* FindUnitOrDying(std::int32_t id) const {
		if (const UnitSnap* u = FindUnit(id))
			return u;
		auto it = dyingUnitIdToIdx.find(id);
		return (it != dyingUnitIdToIdx.end() && it->second >= 0 &&
			static_cast<std::size_t>(it->second) < dyingUnits.size())
			? &dyingUnits[it->second] : nullptr;
	}

	const FeatureSnap* FindFeature(std::int32_t id) const {
		if (const auto* event = GetReplayEvent(); event != nullptr && event->feature != nullptr && event->feature->id == id)
			return event->feature.get();
		if (id < 0 || static_cast<std::size_t>(id) >= featureIdToIdx.size())
			return nullptr;
		const std::int32_t idx = featureIdToIdx[id];
		return (idx >= 0) ? &features[idx] : nullptr;
	}

	const FeatureSnap* FindFeatureOrDying(std::int32_t id) const {
		if (const FeatureSnap* f = FindFeature(id))
			return f;
		auto it = dyingFeatureIdToIdx.find(id);
		return (it != dyingFeatureIdToIdx.end() && it->second >= 0 &&
			static_cast<std::size_t>(it->second) < dyingFeatures.size())
			? &dyingFeatures[it->second] : nullptr;
	}

	const TeamSnap* FindTeam(std::int32_t teamId) const {
		if (teamId < 0 || static_cast<std::size_t>(teamId) >= teams.size())
			return nullptr;
		return &teams[teamId];
	}

	float3 GetUnitErrorVector(const UnitSnap& u, int allyTeam) const;

	const ProjectileSnap* FindProjectile(std::int32_t id) const {
		if (id < 0 || static_cast<std::size_t>(id) >= projIdToIdx.size())
			return nullptr;
		const std::int32_t idx = projIdToIdx[id];
		return (idx >= 0) ? &projectiles[idx] : nullptr;
	}

	/// The event being replayed, if `unit` is one it captured.
	static const DeferredWasmEvent* EventOf(const UnitSnap& unit) {
		const auto* event = GetReplayEvent();
		if (event == nullptr)
			return nullptr;
		const bool captured = std::ranges::any_of(event->units, [&](const auto& other) { return other.get() == &unit; });
		return captured ? event : nullptr;
	}

	std::span<const RulesParamSnap> GetUnitRulesParams(const UnitSnap& unit) const {
		const auto* event = EventOf(unit);
		return std::span(event != nullptr ? event->unitRulesParams : unitRulesParams).subspan(unit.rulesParamOffset, unit.rulesParamCount);
	}

	bool InAirLos(const UnitSnap& unit, int allyTeam) const;

	std::span<const WeaponSnap> GetUnitWeapons(const UnitSnap& unit) const {
		const auto* event = EventOf(unit);
		return std::span(event != nullptr ? event->unitWeapons : unitWeapons).subspan(unit.weaponOffset, unit.weaponCount);
	}

	const RulesParamSnap* FindUnitRulesParam(const UnitSnap& unit, std::string_view name) const {
		for (const auto& param : GetUnitRulesParams(unit)) {
			if (param.name == name)
				return &param;
		}
		return nullptr;
	}

	const RulesParamSnap* FindGameRulesParam(std::string_view name) const {
		for (const auto& p : gameRulesParams) {
			if (p.name == name)
				return &p;
		}
		return nullptr;
	}
};

// Lifecycle & mode queries
bool IsEnabled();
// Render-thread snapshot-backed GUI raycast (replaces TraceRay::GuiTraceRay during overlap)
bool IntersectSnapshotObject(const RenderSnapshot& snap, const UnitSnap& object,
	const float3& start, const float3& dir, const float3& end, float& distance);
bool IntersectSnapshotObject(const RenderSnapshot& snap, const FeatureSnap& object,
	const float3& start, const float3& dir, const float3& end, float& distance);

float GuiTraceRaySnapshot(
	const RenderSnapshot& snap,
	const float3& start,
	const float3& dir,
	float length,
	std::int32_t& outHitUnitId,
	std::int32_t& outHitFeatureId,
	bool useRadar,
	bool groundOnly = false,
	bool ignoreWater = true);

// Start / stop the dedicated Sim thread (called from CGame on the main thread)
void StartSimThread(CGame* game);
void StopSimThread();

const float3& SimStepCameraPos();
void CheckSimThreadError();
void NotifySimWorker();
void QueueSimulationAction(std::string action);
void QueueWaitCommand(const Command& command);
void ApplySimulationActions(CGame* game);
void QueueParticleLimits(int particles, int nanoParticles);
void QueueSave(std::string path, std::string args);
bool SaveReady();
void WritePendingSaves();
void QueueWaterExplosion(const float3& pos, float strength, float size);
void RequestTerrainRefresh();
void PublishRenderTiming(const float3& cameraPosition, float drawTime, float gameTime);
float PublishedDrawTime();
float PublishedGameTime();
void PublishSimBoundary(CGame* game);

// Called on the Sim thread when a net command mutates sim state outside SimFrame (e.g. while paused)
void MarkSimStateDirty();
void QueuePlayerTelemetry(int playerId, float cpuUsage, std::uint32_t ping);

// Called on the Sim thread when WasmInterfaceSystem wants to defer an unsynced/UI event
void QueueDeferredWasmEvent(std::uint32_t callinOrdinal, const void* query, std::size_t querySize,
	const void* extra = nullptr, std::size_t extraSize = 0);
void QueueDeferredProjectileEvent(std::uint32_t callinOrdinal, const void* query, std::size_t querySize, int projectileId);
void QueueDeferredSyncedMessage(std::string_view message);
// Called on the Sim thread to defer Render/GL-thread-only side effects (CEndGameBox, selection clear, etc.)
void QueueDeferredRenderAction(DeferredRenderAction action);
// Called on the Sim thread right before a unit/feature is destroyed so deferred replay can query it
void CaptureDyingUnit(const CUnit* unit);
void CaptureDyingFeature(const CFeature* feature);
void CaptureDeferredEventObjects(int unit, int otherUnit, int attacker, int feature, const float3* position = nullptr);

// Called at the start of CGame::Draw() on the Render/Main thread. `hold`: keep drawing the
// adopted snapshot and leave a newer published one (and its events) waiting.
void BeginRenderFrame(bool& gotNewSnapshot, std::vector<DeferredWasmEvent>& outEvents,
	std::vector<DeferredRenderAction>& outActions, bool hold = false);

struct PendingSnapshot {
	int frameNum = 0;
	bool paused = false;
	spring_time publishTime = spring_notime;
};
// Render thread: the published snapshot not adopted yet, if any.
bool PeekPendingSnapshot(PendingSnapshot& out);


// Render-thread-owned material & render-flag state (never touched by Sim thread)
LuaObjectMaterialData* GetOrCreateUnitMaterial(std::int32_t unitId);
LuaObjectMaterialData* FindUnitMaterial(std::int32_t unitId);
void EraseUnitMaterial(std::int32_t unitId);

LuaObjectMaterialData* GetOrCreateFeatureMaterial(std::int32_t featureId);
LuaObjectMaterialData* FindFeatureMaterial(std::int32_t featureId);
void EraseFeatureMaterial(std::int32_t featureId);

void SetRenderUnitNoDraw(std::int32_t unitId, bool noDraw);
bool GetRenderUnitNoDraw(std::int32_t unitId, bool fallback);
void SetRenderFeatureNoDraw(std::int32_t featureId, bool noDraw);
bool GetRenderFeatureNoDraw(std::int32_t featureId, bool fallback);
void SetRenderFeatureNoSelect(std::int32_t featureId, bool noSelect);
bool GetRenderFeatureNoSelect(std::int32_t featureId, bool fallback);
void SetRenderFeatureLuaDraw(std::int32_t featureId, bool luaDraw);
bool GetRenderFeatureLuaDraw(std::int32_t featureId, bool fallback);
void SetRenderFeatureEngineDrawMask(std::int32_t featureId, std::uint32_t mask);
std::uint32_t GetRenderFeatureEngineDrawMask(std::int32_t featureId, std::uint32_t fallback);
void SetRenderFeatureAlwaysUpdateMat(std::int32_t featureId, bool alwaysUpdate);
bool GetRenderFeatureAlwaysUpdateMat(std::int32_t featureId, bool fallback);
void SetRenderFeatureTransform(int featureId, const CMatrix44f& transform);
CMatrix44f GetRenderFeatureTransform(int featureId, bool dying);
void SetRenderFeatureFade(std::int32_t featureId, bool allowFade);
bool GetRenderFeatureFade(std::int32_t featureId, bool fallback);
void SetRenderFeatureMinPixels(std::int32_t featureId, float minPixels);
float GetRenderFeatureMinPixels(std::int32_t featureId, float fallback);
void SetRenderProjectileLuaDraw(std::int32_t projId, bool luaDraw);
bool GetRenderProjectileLuaDraw(std::int32_t projId, bool fallback);

void SetRenderUnitDrawIcon(std::int32_t unitId, bool drawIcon);
bool GetRenderUnitDrawIcon(std::int32_t unitId, bool fallback);
void SetRenderUnitNoSelect(std::int32_t unitId, bool noSelect);
bool GetRenderUnitNoSelect(std::int32_t unitId, bool fallback);
void SetRenderUnitGroup(std::int32_t unitId, std::int32_t groupId);
void RemoveRenderUnitFromGroup(std::int32_t unitId);
std::int32_t GetRenderUnitGroup(std::int32_t unitId);
void SetRenderUnitEngineDrawMask(std::int32_t unitId, std::uint32_t mask);
std::uint32_t GetRenderUnitEngineDrawMask(std::int32_t unitId, std::uint32_t fallback);
void SetRenderUnitLuaDraw(std::int32_t unitId, bool luaDraw);
bool GetRenderUnitLuaDraw(std::int32_t unitId, bool fallback);
void SetRenderUnitAlwaysUpdateMat(std::int32_t unitId, bool alwaysUpdate);
bool GetRenderUnitAlwaysUpdateMat(std::int32_t unitId, bool fallback);
void SetRenderUnitNoMinimap(std::int32_t unitId, bool noMinimap);
bool GetRenderUnitNoMinimap(std::int32_t unitId, bool fallback);
void SetRenderUnitNoGroup(std::int32_t unitId, bool noGroup);
bool GetRenderUnitNoGroup(std::int32_t unitId, bool fallback);
void SetRenderUnitIcon(std::int32_t unitId, std::size_t iconIndex);
std::size_t GetRenderUnitIcon(std::int32_t unitId, std::size_t fallback);
void SetRenderUnitDefIcon(const UnitDef& definition, const char* name);
const std::string& GetRenderUnitDefIcon(const UnitDef& definition);
void SetRenderUnitPaletteIndex(std::int32_t unitId, std::uint16_t paletteIndex);
std::uint16_t GetRenderUnitPaletteIndex(std::int32_t unitId, std::uint16_t fallback);
void SetRenderFeaturePaletteIndex(std::int32_t featureId, std::uint16_t paletteIndex);
std::uint16_t GetRenderFeaturePaletteIndex(std::int32_t featureId, std::uint16_t fallback);

void SetRenderUnitPieceList(std::int32_t unitId, std::uint32_t lodIdx, std::uint32_t pieceIdx, std::uint32_t glListId);
const std::vector<std::uint32_t>* GetRenderUnitPieceLists(std::int32_t unitId, std::uint32_t lodIdx);
void SetRenderFeaturePieceList(std::int32_t featureId, std::uint32_t lodIdx, std::uint32_t pieceIdx, std::uint32_t glListId);
const std::vector<std::uint32_t>* GetRenderFeaturePieceLists(std::int32_t featureId, std::uint32_t lodIdx);
// An object's piece lists all back to none (its pieces drawn as the model's).
void ClearRenderUnitPieceLists(std::int32_t unitId);
void ClearRenderFeaturePieceLists(std::int32_t featureId);

// Clean up render-thread side-tables when units/features/projectiles are destroyed during event replay
void OnRenderUnitDestroyed(std::int32_t unitId);
void OnRenderFeatureDestroyed(std::int32_t featureId);
void OnRenderProjectileDestroyed(std::int32_t projId);
void ClearRenderTables();

// Stats for diagnostics / logging

} // namespace SimRenderBridge
