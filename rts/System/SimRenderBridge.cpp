/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <optional>

#include "System/SimRenderBridge.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

#include "Game/Game.h"
#include "ExternalAI/SkirmishAIHandler.h"
#include "Game/GlobalUnsynced.h"
#include "Game/IVideoCapturing.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/SelectedUnitsHandler.h"
#include "Game/UI/Groups/Group.h"
#include "Game/UI/Groups/GroupHandler.h"
#include "Lua/LuaHandleSynced.h"
#include "Lua/LuaRulesParams.h"
#include "Map/Ground.h"
#include "Map/ReadMap.h"
#include "Net/Protocol/NetProtocol.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/LocalModel.hpp"
#include "Rendering/Models/LocalModelPiece.hpp"
#include "Rendering/SnapshotWorldRenderer.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/CollisionHandler.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/Wind.h"
#include "Sim/Misc/ModInfo.h"
#include "Sim/Misc/QuadField.h"
#include "Sim/Units/UnitDefHandler.h"
#include "Sim/Misc/LosHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Projectiles/Projectile.h"
#include "Sim/Projectiles/ProjectileHandler.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Units/CommandAI/Command.h"
#include "Sim/Units/CommandAI/CommandAI.h"
#include "Sim/Units/CommandAI/FactoryCAI.h"
#include "Sim/Units/CommandAI/MobileCAI.h"
#include "Sim/MoveTypes/HoverAirMoveType.h"
#include "Sim/MoveTypes/StrafeAirMoveType.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/Weapon.h"
#include "Sim/Weapons/WeaponDef.h"
#include "System/Config/ConfigHandler.h"
#include "System/GlobalConfig.h"
#include "System/Log/ILog.h"
#include "System/Misc/TracyDefs.h"
#include "System/Sync/FPUCheck.h"
#include "System/Sync/SyncChecker.h"
#include "NativeInterface/NativeInterfaceSystem.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"
#include "Rendering/GlobalRendering.h"
#include "System/Threading/SpringThreading.h"

CONFIG(bool, SimRenderOverlap).defaultValue(false).description(
	"Run single-threaded simulation on a dedicated thread overlapping with snapshot-backed rendering.");

namespace SimRenderBridge {

namespace {

using detail::running;
using detail::isSimThread;
using detail::renderSnapshot;

thread_local int g_replayFrame = -1;
thread_local const ProjectileEventSnap* g_replayProjectile = nullptr;

std::atomic<bool> g_stopRequested{false};
std::atomic<std::uint64_t> g_publishedSimFrames{0};
std::atomic<std::uint64_t> g_adoptedRenderFrames{0};
std::atomic<std::uint64_t> g_overlappedRenderFrames{0};
std::atomic<float> g_drawFPS{0.0f};
std::atomic<float> g_avgDrawFrameTime{0.001f};
std::atomic<float> g_gameTime{0.0f};

std::thread g_simThread;
std::mutex g_publishMutex;
std::recursive_mutex g_simStepMutex;
std::condition_variable g_lockstepCv;
bool g_simThreadExited = false; // guarded by g_publishMutex
std::uint64_t g_completedRenderFrames = 0;
std::uint64_t g_completedLockstepSteps = 0;
std::array<RenderSnapshot, 3> g_slots;
int g_simWriteIdx = 0;
int g_readyIdx = -1;
int g_renderReadIdx = 1;
int g_spareIdx = 2;

// Accumulated on the Sim thread between publishes.
std::vector<DeferredWasmEvent> g_simFrameEvents;
std::vector<DeferredRenderAction> g_simRenderActions;
std::vector<UnitSnap> g_simDyingUnits;
std::vector<FeatureSnap> g_simDyingFeatures;
bool g_simStateDirty = false;

std::mutex g_simErrorMutex;
std::string g_simThreadError;
std::atomic<bool> g_hasSimThreadError{false};

// Sim-thread-owned append-only string intern table for RulesParam names.
// std::deque never invalidates pointers/references on push_back, so string_views
// into g_internedParamKeys stay valid across all snapshot slots until StopSimThread().
std::optional<std::deque<std::string>> g_internedParamKeys;
spring::unordered_map<std::string, std::string_view> g_paramKeyMap;

// Render-thread-only tables (never touched by Sim thread).
// Use std::unique_ptr for LuaObjectMaterialData so pointers stay stable across rehashes.
spring::unordered_map<std::int32_t, std::unique_ptr<LuaObjectMaterialData>> g_unitMaterials;
spring::unordered_map<std::int32_t, std::unique_ptr<LuaObjectMaterialData>> g_featureMaterials;
spring::unordered_map<std::int32_t, bool> g_unitNoDraw;
spring::unordered_map<std::int32_t, bool> g_unitDrawIcon;
spring::unordered_map<std::int32_t, bool> g_unitNoSelect;
spring::unordered_map<std::int32_t, std::int32_t> g_unitGroup;
spring::unordered_map<std::int32_t, std::uint32_t> g_unitEngineDrawMask;
spring::unordered_map<std::int32_t, bool> g_unitLuaDraw;
spring::unordered_map<std::int32_t, bool> g_unitAlwaysUpdateMat;
spring::unordered_map<std::int32_t, bool> g_unitNoMinimap;
spring::unordered_map<std::int32_t, bool> g_unitNoGroup;
spring::unordered_map<std::int32_t, std::size_t> g_unitIcon;
spring::unordered_map<std::int32_t, std::uint16_t> g_unitPaletteIndex;
spring::unordered_map<std::int32_t, bool> g_featureNoDraw;
spring::unordered_map<std::int32_t, bool> g_featureNoSelect;
spring::unordered_map<std::int32_t, bool> g_featureLuaDraw;
spring::unordered_map<std::int32_t, std::uint32_t> g_featureEngineDrawMask;
spring::unordered_map<std::int32_t, bool> g_featureAlwaysUpdateMat;
spring::unordered_map<int, CMatrix44f> g_featureTransforms;
spring::unordered_map<int, CMatrix44f> g_dyingFeatureTransforms;
spring::unordered_map<std::int32_t, bool> g_featureFade;
spring::unordered_map<std::int32_t, std::uint16_t> g_featurePaletteIndex;
spring::unordered_map<std::int32_t, bool> g_projectileLuaDraw;
// [objId] -> [lodIdx][pieceIdx] -> GL display list ID or LocalModelPiece::HIDE_LOD_GEOMETRY
spring::unordered_map<std::int32_t, std::vector<std::vector<std::uint32_t>>> g_unitPieceLists;
spring::unordered_map<std::int32_t, std::vector<std::vector<std::uint32_t>>> g_featurePieceLists;

std::string_view InternParamKey(const std::string& key)
{
	auto it = g_paramKeyMap.find(key);
	if (it != g_paramKeyMap.end())
		return it->second;
	g_internedParamKeys->push_back(key);
	std::string_view sv(g_internedParamKeys->back());
	g_paramKeyMap.emplace(g_internedParamKeys->back(), sv);
	return sv;
}

void CopyRulesParams(const LuaRulesParams::Params& src, std::vector<RulesParamSnap>& dst)
{
	for (const auto& [name, param] : src) {
		RulesParamSnap snap;
		snap.name = InternParamKey(name);
		snap.los = param.los;
		if (const auto* f = std::get_if<float>(&param.value)) {
			snap.kind = 0;
			snap.numVal = *f;
		} else if (const auto* b = std::get_if<bool>(&param.value)) {
			snap.kind = 1;
			snap.boolVal = *b;
		} else if (const auto* s = std::get_if<std::string>(&param.value)) {
			snap.kind = 2;
			snap.strVal = *s;
		}
		dst.push_back(std::move(snap));
	}
}

void CopyCommandQueue(const CCommandQueue& q, std::vector<CommandSnap>& dstCmds, std::vector<float>& dstParams)
{
	for (const Command& c : q) {
		CommandSnap cs;
		cs.cmdID = c.GetID(false);
		cs.aiCmdID = c.GetID(true);
		cs.options = c.GetOpts();
		cs.tag = c.GetTag();
		cs.timeOut = c.GetTimeOut();
		cs.paramOffset = static_cast<std::uint32_t>(dstParams.size());
		cs.paramCount = c.GetNumParams();
		for (std::uint32_t pi = 0; pi < cs.paramCount; ++pi)
			dstParams.push_back(c.GetParam(pi));
		dstCmds.push_back(cs);
	}
}

void CaptureLosType(const ILosType& src, LosMapSnap& dst)
{
	dst.sizeX = src.size.x;
	dst.sizeY = src.size.y;
	dst.invGridSize = src.invDiv;
	const std::size_t n = src.losMaps.size();
	dst.allyMaps.resize(n);
	for (std::size_t i = 0; i < n; ++i) {
		const auto& m = src.losMaps[i].GetLosMap();
		dst.allyMaps[i].assign(m.begin(), m.end());
	}
}

void CaptureUnitSnap(const CUnit* u, int numAllyTeams, RenderSnapshot* arrays, UnitSnap& us)
{
	us.id = u->id;
	us.unitDefId = (u->unitDef != nullptr) ? u->unitDef->id : -1;
	us.decoyDefId = (u->unitDef != nullptr && u->unitDef->decoyDef != nullptr)
		? u->unitDef->decoyDef->id : us.unitDefId;
	us.team = u->team;
	us.allyTeam = u->allyteam;
	us.neutral = u->neutral;
	us.isDead = u->isDead;
	us.noDraw = u->noDraw;
	us.isInVoid = u->IsInVoid();
	us.cloaked = u->isCloaked;
	us.leavesGhost = u->leavesGhost;
	us.beingBuilt = u->beingBuilt;
	us.crashing = u->IsCrashing();
	us.isStunned = u->IsStunned();
	us.luaDraw = u->luaDraw;
	us.noSelect = u->noSelect;
	us.drawIcon = u->drawIcon;
	us.hasCommandAI = (u->commandAI != nullptr);
	us.isFactory = (u->unitDef != nullptr && u->unitDef->IsFactoryUnit());
	us.isBuilder = (u->unitDef != nullptr && u->unitDef->IsBuilderUnit());
	us.immobile = u->immobile;
	us.activated = u->activated;
	us.wantCloak = u->wantCloak;
	us.repeatOrders = (u->commandAI != nullptr) ? u->commandAI->repeatOrders : false;
	us.useHighTrajectory = u->useHighTrajectory;
	us.armoredState = u->armoredState;
	us.blocking = u->HasPhysicalStateBit(CSolidObject::PSTATE_BIT_BLOCKING);
	us.crushable = u->crushable;
	us.blockEnemyPushing = u->blockEnemyPushing;
	us.blockHeightChanges = u->blockHeightChanges;
	us.collidableState = u->collidableState;
	us.category = u->category;
	us.buildFacing = u->buildFacing;
	us.armoredMultiple = u->armoredMultiple;
	us.decloakDistance = u->decloakDistance;
	us.fireState = u->fireState;
	us.moveState = u->moveState;
	us.heading = u->heading;
	us.transporterId = (u->GetTransporter() != nullptr) ? u->GetTransporter()->id : -1;
	us.selfDCountdown = u->selfDCountdown;
	us.experience = u->experience;
	us.metalCost = u->cost.metal;
	us.energyCost = u->cost.energy;
	us.buildTime = u->buildTime;
	if (const auto* mobile = dynamic_cast<const CMobileCAI*>(u->commandAI))
		us.autoRepairLevel = mobile->repairBelowHealth;
	if (const auto* hover = dynamic_cast<const CHoverAirMoveType*>(u->moveType))
		us.autoLand = hover->autoLand;
	if (const auto* strafe = dynamic_cast<const CStrafeAirMoveType*>(u->moveType)) {
		us.autoLand = strafe->autoLand;
		us.loopbackAttack = strafe->loopbackAttack;
	}
	us.metalMake = u->resourcesMake.metal;
	us.metalUse = u->resourcesUse.metal;
	us.energyMake = u->resourcesMake.energy;
	us.energyUse = u->resourcesUse.energy;
	us.harvestMetal = u->harvestStorage.metal;
	us.harvestEnergy = u->harvestStorage.energy;
	us.stockpile = (u->stockpileWeapon != nullptr) ? u->stockpileWeapon->numStockpiled : 0;
	us.stockpileQueued = (u->stockpileWeapon != nullptr) ? u->stockpileWeapon->numStockpileQued : 0;
	us.maxRange = u->maxRange;

	us.pos = u->pos;
	us.oldPos = u->preFrameTra.t;
	us.speed = u->speed;
	us.midPos = u->midPos;
	us.relMidPos = u->relMidPos;
	us.modelMidOffset = u->GetObjectSpaceVec(WORLD_TO_OBJECT_SPACE * u->localModel.GetRelMidPos());
	us.aimPos = u->aimPos;
	us.posErrorVector = u->posErrorVector;
	us.frontdir = u->frontdir;
	us.updir = u->updir;
	us.rightdir = u->rightdir;
	us.preFrameTra = u->preFrameTra;
	us.currTra = Transform{CQuaternion::MakeFrom(u->GetTransformMatrix(true)), u->pos};

	us.radius = u->radius;
	us.drawRadius = u->GetDrawRadius();
	us.height = u->height;
	us.mass = u->mass;

	us.health = u->health;
	us.maxHealth = u->maxHealth;
	us.paralyzeDamage = u->paralyzeDamage;
	us.captureProgress = u->captureProgress;
	us.buildProgress = u->buildProgress;

	us.losRadius = static_cast<float>(u->losRadius);
	us.airLosRadius = static_cast<float>(u->airLosRadius);
	us.radarRadius = static_cast<float>(u->radarRadius);
	us.sonarRadius = static_cast<float>(u->sonarRadius);
	us.jammerRadius = static_cast<float>(u->jammerRadius);
	us.sonarJamRadius = static_cast<float>(u->sonarJamRadius);
	us.seismicRadius = static_cast<float>(u->seismicRadius);

	for (int at = 0; at < numAllyTeams; ++at) {
		const unsigned char st = u->losStatus[at];
		us.posErrorMask[at] = u->GetPosErrorBit(at);
		us.inLosMask[at] = (st & LOS_INLOS) != 0;
		us.inRadarMask[at] = (st & LOS_INRADAR) != 0;
		us.prevLosMask[at] = (st & LOS_PREVLOS) != 0;
		us.contraRadarMask[at] = (st & LOS_CONTRADAR) != 0;
	}

	us.model = u->model;
	us.unitDef = u->unitDef;
	us.selectionVolume = u->selectionVolume;
	us.collisionVolume = u->collisionVolume;
	us.alwaysUpdateMat = u->alwaysUpdateMat;
	us.engineDrawMask = u->engineDrawMask;
	us.noMinimap = u->noMinimap;
	us.noGroup = u->noGroup;
	us.paletteIndex = u->paletteIndex;
	us.currentIconIndex = u->currentIconIndex;
	us.customIconIndex = u->customIconIndex;
	us.iconRadius = u->iconRadius;
	us.drawPos = u->pos;
	us.drawMidPos = u->midPos;
	us.drawTransform = u->GetTransformMatrix(true);

	if (arrays != nullptr) {
		const auto& volume = us.collisionVolume;
		arrays->collisionReach = std::max(arrays->collisionReach,
			std::max(us.drawRadius, us.relMidPos.Length() + volume.GetOffsets().Length() + volume.GetBoundingRadius()));
		us.pieceOffset = static_cast<std::uint32_t>(arrays->pieces.size());
		us.pieceCount = static_cast<std::uint32_t>(u->localModel.pieces.size());
		const bool capturePieceVolumes = us.collisionVolume.DefaultToPieceTree() || us.selectionVolume.DefaultToPieceTree();
		us.pieceVolumeOffset = static_cast<std::uint32_t>(arrays->pieceVolumes.size());
		for (const auto& p : u->localModel.pieces) {
			if (capturePieceVolumes) {
				const auto& pieceVolume = *p.GetCollisionVolume();
				arrays->pieceVolumes.push_back(pieceVolume);
				if (!pieceVolume.IgnoreHits()) {
					const float reach = (p.GetModelSpaceMatrix() * pieceVolume.GetOffsets()).Length() + pieceVolume.GetBoundingRadius();
					arrays->collisionReach = std::max(arrays->collisionReach, reach);
				}
			}
			PieceSnap ps;
			ps.modelSpaceMatrix = p.GetModelSpaceMatrix();
			p.GetEmitDirPos(ps.emitPos, ps.emitDir);
			ps.original = p.original;
			ps.scriptVisible = p.GetScriptVisible();
			arrays->pieces.push_back(ps);
		}

		us.rulesParamOffset = static_cast<std::uint32_t>(arrays->unitRulesParams.size());
		if (!u->modParams.empty())
			CopyRulesParams(u->modParams, arrays->unitRulesParams);
		us.rulesParamCount = static_cast<std::uint32_t>(arrays->unitRulesParams.size()) - us.rulesParamOffset;

		us.weaponOffset = static_cast<std::uint32_t>(arrays->unitWeapons.size());
		us.weaponCount = static_cast<std::uint32_t>(u->weapons.size());
		for (const CWeapon* w : u->weapons) {
			WeaponSnap ws;
			if (w != nullptr) {
				const SWeaponTarget& tgt = w->GetCurrentTarget();
				ws.targetPos = w->GetCurrentTargetPos();
				switch (tgt.type) {
					case Target_Pos:
						ws.targetType = 1;
						break;
					case Target_Unit:
						ws.targetType = 2;
						ws.targetId = (tgt.unit != nullptr) ? tgt.unit->id : -1;
						break;
					case Target_Intercept:
						ws.targetType = 3;
						ws.targetId = (tgt.intercept != nullptr) ? tgt.intercept->id : -1;
						break;
					default:
						ws.targetType = 0;
						break;
				}
			}
			arrays->unitWeapons.push_back(ws);
		}

		us.commandOffset = static_cast<std::uint32_t>(arrays->unitCommands.size());
		if (u->commandAI != nullptr && !u->commandAI->commandQue.empty())
			CopyCommandQueue(u->commandAI->commandQue, arrays->unitCommands, arrays->unitCommandParams);
		us.commandCount = static_cast<std::uint32_t>(arrays->unitCommands.size()) - us.commandOffset;

		us.factoryCmdOffset = static_cast<std::uint32_t>(arrays->unitCommands.size());
		us.buildQueueOffset = static_cast<std::uint32_t>(arrays->factoryBuildQueues.size());
		if (us.isFactory && u->commandAI != nullptr) {
			if (const auto* factoryCAI = dynamic_cast<const CFactoryCAI*>(u->commandAI)) {
				if (!factoryCAI->newUnitCommands.empty())
					CopyCommandQueue(factoryCAI->newUnitCommands, arrays->unitCommands, arrays->unitCommandParams);
				for (const auto& [negDefId, numOrdered] : factoryCAI->buildOptions) {
					arrays->factoryBuildQueues.push_back({-negDefId, static_cast<std::uint32_t>(numOrdered)});
				}
			}
		}
		us.factoryCmdCount = static_cast<std::uint32_t>(arrays->unitCommands.size()) - us.factoryCmdOffset;
		us.buildQueueCount = static_cast<std::uint32_t>(arrays->factoryBuildQueues.size()) - us.buildQueueOffset;
	}
}

void CaptureFeatureSnap(const CFeature* f, int numAllyTeams, RenderSnapshot* arrays, FeatureSnap& fs)
{
	fs.id = f->id;
	fs.featureDefId = (f->def != nullptr) ? f->def->id : -1;
	fs.team = f->team;
	fs.allyTeam = f->allyteam;
	fs.noDraw = f->noDraw;
	fs.isInVoid = f->IsInVoid();
	fs.noFade = !f->alphaFade;
	fs.noSelect = f->noSelect;
	fs.blocking = f->HasPhysicalStateBit(CSolidObject::PSTATE_BIT_BLOCKING);
	fs.crushable = f->crushable;
	fs.blockEnemyPushing = f->blockEnemyPushing;
	fs.blockHeightChanges = f->blockHeightChanges;
	fs.collidableState = f->collidableState;
	fs.resurrectUnitDefId = (f->udef != nullptr) ? f->udef->id : -1;
	fs.drawAlpha = f->drawAlpha;
	fs.pos = f->pos;
	fs.speed = f->speed;
	fs.midPos = f->midPos;
	fs.relMidPos = f->relMidPos;
	fs.modelMidOffset = f->GetObjectSpaceVec(WORLD_TO_OBJECT_SPACE * f->localModel.GetRelMidPos());
	fs.frontdir = f->frontdir;
	fs.updir = f->updir;
	fs.rightdir = f->rightdir;
	fs.preFrameTra = f->preFrameTra;
	fs.currTra = Transform{CQuaternion::MakeFrom(f->GetTransformMatrix(true)), f->pos};
	fs.radius = f->radius;
	fs.drawRadius = f->GetDrawRadius();
	fs.health = f->health;
	fs.maxHealth = f->maxHealth;
	fs.reclaimLeft = f->reclaimLeft;
	fs.metal = f->resources.metal;
	fs.energy = f->resources.energy;
	fs.heading = f->heading;

	for (int at = 0; at < numAllyTeams; ++at)
		fs.inLosMask[at] = f->IsInLosForAllyTeam(at);

	fs.model = f->model;
	fs.featureDef = f->def;
	fs.selectionVolume = f->selectionVolume;
	fs.collisionVolume = f->collisionVolume;
	fs.alwaysUpdateMat = f->alwaysUpdateMat;
	fs.engineDrawMask = f->engineDrawMask;
	fs.luaDraw = f->luaDraw;
	fs.paletteIndex = f->paletteIndex;
	fs.drawPos = f->pos;
	fs.drawMidPos = f->midPos;
	fs.drawTransform = f->GetTransformMatrix(true);

	if (arrays != nullptr) {
		const auto& volume = fs.collisionVolume;
		arrays->collisionReach = std::max(arrays->collisionReach,
			std::max(fs.drawRadius, fs.relMidPos.Length() + volume.GetOffsets().Length() + volume.GetBoundingRadius()));
		fs.pieceOffset = static_cast<std::uint32_t>(arrays->pieces.size());
		fs.pieceCount = static_cast<std::uint32_t>(f->localModel.pieces.size());
		const bool capturePieceVolumes = fs.collisionVolume.DefaultToPieceTree() || fs.selectionVolume.DefaultToPieceTree();
		fs.pieceVolumeOffset = static_cast<std::uint32_t>(arrays->pieceVolumes.size());
		for (const auto& p : f->localModel.pieces) {
			if (capturePieceVolumes) {
				const auto& pieceVolume = *p.GetCollisionVolume();
				arrays->pieceVolumes.push_back(pieceVolume);
				if (!pieceVolume.IgnoreHits()) {
					const float reach = (p.GetModelSpaceMatrix() * pieceVolume.GetOffsets()).Length() + pieceVolume.GetBoundingRadius();
					arrays->collisionReach = std::max(arrays->collisionReach, reach);
				}
			}
			PieceSnap ps;
			ps.modelSpaceMatrix = p.GetModelSpaceMatrix();
			p.GetEmitDirPos(ps.emitPos, ps.emitDir);
			ps.original = p.original;
			ps.scriptVisible = p.GetScriptVisible();
			arrays->pieces.push_back(ps);
		}

		fs.rulesParamOffset = static_cast<std::uint32_t>(arrays->featureRulesParams.size());
		if (!f->modParams.empty())
			CopyRulesParams(f->modParams, arrays->featureRulesParams);
		fs.rulesParamCount = static_cast<std::uint32_t>(arrays->featureRulesParams.size()) - fs.rulesParamOffset;
	}
}

ProjectileSnap CaptureProjectileSnap(const CProjectile* p)
{
	ProjectileSnap ps;
	ps.id = p->id;
	ps.ownerId = p->GetOwnerID();
	ps.team = p->GetTeamID();
	ps.allyTeam = p->GetAllyteamID();
	ps.synced = p->synced;
	ps.weapon = p->weapon;
	ps.piece = p->piece;
	ps.luaDraw = p->luaDraw;
	ps.pos = p->pos;
	ps.oldPos = p->pos - p->speed;
	ps.speed = p->speed;
	ps.dir = p->dir;
	ps.mygravity = p->mygravity;

	if (p->weapon) {
		const auto* wp = static_cast<const CWeaponProjectile*>(p);
		const WeaponDef* wd = wp->GetWeaponDef();
		ps.weaponDefId = (wd != nullptr) ? wd->id : -1;
		ps.intercepted = wp->IsBeingIntercepted();
		ps.ttl = wp->GetTimeToLive();
		const CWorldObject* target = wp->GetTargetObject();
		if (target == nullptr) {
			ps.targetType = 'g';
			ps.targetPos = wp->GetTargetPos();
		} else if (dynamic_cast<const CUnit*>(target) != nullptr) {
			ps.targetType = 'u';
			ps.targetId = target->id;
		} else if (dynamic_cast<const CFeature*>(target) != nullptr) {
			ps.targetType = 'f';
			ps.targetId = target->id;
		} else if (dynamic_cast<const CWeaponProjectile*>(target) != nullptr) {
			ps.targetType = 'p';
			ps.targetId = target->id;
		}
	}
	return ps;
}

void CaptureSnapshot(CGame* gamePtr, RenderSnapshot& out)
{
	RECOIL_DETAILED_TRACY_ZONE;

	out.frameNum = (gs != nullptr) ? gs->frameNum : 0;
	out.paused = (gs != nullptr) ? gs->paused : false;
	out.gameOver = (gamePtr != nullptr) ? gamePtr->IsGameOver() : false;
#ifdef SYNCCHECK
	out.prevFrameChecksum = CSyncChecker::GetPrevChecksum();
#endif
	out.cheatEnabled = gs->cheatEnabled;
	out.godMode = gs->godMode;
	out.editDefsEnabled = gs->editDefsEnabled;
	out.noCost = unitDefHandler->GetNoCost();
	out.noHelperAIs = gs->noHelperAIs;
	out.tidal = envResHandler.GetCurrentTidalStrength();
	out.wind = envResHandler.GetCurrentWindVec();
	out.windStrength = envResHandler.GetCurrentWindStrength();
	out.speedFactor = (gs != nullptr) ? gs->speedFactor : 1.0f;
	out.wantedSpeedFactor = (gs != nullptr) ? gs->wantedSpeedFactor : 1.0f;
	out.simTime = spring_gettime();

	const int numAlliances = teamHandler.ActiveAllyTeams();
	out.alliances.resize(numAlliances);
	for (int allyTeam = 0; allyTeam < numAlliances; ++allyTeam)
		out.alliances[allyTeam] = teamHandler.GetAllyTeam(allyTeam).allies;

	out.collisionReach = 0.0f;
	out.globalLos.reset();
	out.allyRadarErrorSize.fill(0.0f);
	out.baseRadarErrorSize = (losHandler != nullptr) ? losHandler->GetBaseRadarErrorSize() : 0.0f;
	if (losHandler != nullptr) {
		out.baseRadarErrorMult = losHandler->GetBaseRadarErrorMult();
		for (int at = 0; at < numAlliances; ++at) {
			out.globalLos[at] = losHandler->GetGlobalLOS(at);
			out.allyRadarErrorSize[at] = losHandler->GetAllyTeamRadarErrorSize(at);
		}
	}

	out.units.clear();
	out.quadStride = quadField.GetNumQuadsX();
	out.unitQuads.clear();
	out.pieces.clear();
	out.pieceVolumes.clear();
	out.unitRulesParams.clear();
	out.featureRulesParams.clear();
	out.unitWeapons.clear();
	out.unitCommands.clear();
	out.commandDescriptions.clear();
	out.unitCommandDescIndices.clear();
	out.unitCommandParams.clear();
	out.factoryBuildQueues.clear();
	out.features.clear();
	out.projectiles.clear();
	out.teams.clear();
	out.teamRulesParams.clear();
	out.playerRulesParams.clear();
	out.gameRulesParams.clear();
	out.ClearLazyIndices();

	const auto& activeUnits = unitHandler.GetActiveUnits();
	out.units.reserve(activeUnits.size());
	int maxUnitId = -1;
	for (const CUnit* u : activeUnits) {
		if (u != nullptr && u->id > maxUnitId)
			maxUnitId = u->id;
	}
	out.unitIdToIdx.assign(static_cast<std::size_t>(maxUnitId + 1), -1);

	const int numAllyTeams = teamHandler.ActiveAllyTeams();
	// Descriptions are shared by CCommandAIs but their cache slots can be
	// recycled on the sim thread. Copy each distinct description once.
	static thread_local spring::unordered_map<const SCommandDescription*, std::uint32_t> descriptionIndices;
	descriptionIndices.clear();

	for (const CUnit* u : activeUnits) {
		if (u == nullptr || u->id < 0)
			continue;

		const std::int32_t idx = static_cast<std::int32_t>(out.units.size());
		out.unitIdToIdx[u->id] = idx;

		UnitSnap us;
		CaptureUnitSnap(u, numAllyTeams, &out, us);
		us.quadOffset = out.unitQuads.size();
		us.quadCount = u->quads.size();
		out.unitQuads.insert(out.unitQuads.end(), u->quads.begin(), u->quads.end());
		if (const auto* ai = u->commandAI; ai != nullptr) {
			us.commandPage = ai->lastSelectedCommandPage;
			us.commandDescOffset = out.unitCommandDescIndices.size();
			for (const auto* description : ai->GetPossibleCommands()) {
				const auto [it, added] = descriptionIndices.emplace(description, static_cast<std::uint32_t>(out.commandDescriptions.size()));
				if (added)
					out.commandDescriptions.push_back(*description);
				out.unitCommandDescIndices.push_back(it->second);
			}
			us.commandDescCount = out.unitCommandDescIndices.size() - us.commandDescOffset;
		}
		out.units.push_back(std::move(us));
	}

	// Teams
	const int numTeams = teamHandler.ActiveTeams();
	out.teams.resize(static_cast<std::size_t>(numTeams));
	for (int t = 0; t < numTeams; ++t) {
		const CTeam* team = teamHandler.Team(t);
		TeamSnap& ts = out.teams[t];
		ts.teamId = t;
		if (team != nullptr) {
			ts.allyTeam = teamHandler.AllyTeam(t);
			ts.isDead = team->isDead;
			ts.gaia = team->gaia;
			ts.metal = team->res.metal;
			ts.metalStorage = team->resStorage.metal;
			ts.metalPull = team->resPrevPull.metal;
			ts.metalIncome = team->resPrevIncome.metal;
			ts.metalExpense = team->resPrevExpense.metal;
			ts.metalShare = team->resShare.metal;
			ts.energy = team->res.energy;
			ts.energyStorage = team->resStorage.energy;
			ts.energyPull = team->resPrevPull.energy;
			ts.energyIncome = team->resPrevIncome.energy;
			ts.energyExpense = team->resPrevExpense.energy;
			ts.energyShare = team->resShare.energy;
			ts.unitCount = static_cast<std::uint32_t>(unitHandler.GetUnitsByTeam(t).size());
			ts.maxUnits = team->GetMaxUnits();
			ts.rulesParamOffset = static_cast<std::uint32_t>(out.teamRulesParams.size());
			if (!team->modParams.empty())
				CopyRulesParams(team->modParams, out.teamRulesParams);
			ts.rulesParamCount = static_cast<std::uint32_t>(out.teamRulesParams.size()) - ts.rulesParamOffset;
			ts.currentStats = team->GetCurrentStats();
			ts.startPos = team->GetStartPos();
			ts.hasValidStartPos = team->HasValidStartPos();
		}
	}

	// Players
	const int numPlayers = playerHandler.ActivePlayers();
	out.players.resize(static_cast<std::size_t>(numPlayers));
	for (int p = 0; p < numPlayers; ++p) {
		const CPlayer* player = playerHandler.Player(p);
		PlayerSnap& ps = out.players[p];
		ps.playerId = p;
		if (player != nullptr) {
			ps.name = player->name;
			ps.country = player->countryCode;
			ps.options.assign(player->GetAllValues().begin(), player->GetAllValues().end());
			ps.cpuUsage = player->cpuUsage;
			ps.ping = player->ping;
			ps.rank = player->rank;
			ps.desynced = player->desynced;
			ps.isFromDemo = player->isFromDemo;
			ps.hasSkirmishAIsInTeam = skirmishAIHandler.HasSkirmishAIsInTeam(player->team);
			ps.team = player->team;
			ps.active = player->active;
			ps.spectator = player->spectator;
			const CUnit* ctrl = player->fpsController.GetControllee();
			ps.controlledUnitId = (ctrl != nullptr) ? ctrl->id : -1;
			ps.rulesParamOffset = static_cast<std::uint32_t>(out.playerRulesParams.size());
			if (!player->modParams.empty())
				CopyRulesParams(player->modParams, out.playerRulesParams);
			ps.rulesParamCount = static_cast<std::uint32_t>(out.playerRulesParams.size()) - ps.rulesParamOffset;
		}
	}

	// Features
	const auto& activeFeatureIds = featureHandler.GetActiveFeatureIDs();
	out.features.reserve(activeFeatureIds.size());
	int maxFeatId = -1;
	for (int fid : activeFeatureIds) {
		if (fid > maxFeatId)
			maxFeatId = fid;
	}
	out.featureIdToIdx.assign(static_cast<std::size_t>(maxFeatId + 1), -1);

	for (int fid : activeFeatureIds) {
		const CFeature* f = featureHandler.GetFeature(fid);
		if (f == nullptr || f->id < 0)
			continue;

		const std::int32_t idx = static_cast<std::int32_t>(out.features.size());
		out.featureIdToIdx[f->id] = idx;

		FeatureSnap fs;
		CaptureFeatureSnap(f, numAllyTeams, &out, fs);
		out.features.push_back(std::move(fs));
	}

	// Synced Projectiles
	const auto& activeProjs = projectileHandler.GetActiveProjectiles(true);
	out.projectiles.reserve(activeProjs.size());
	int maxProjId = -1;
	for (const CProjectile* p : activeProjs) {
		if (p != nullptr && p->id > maxProjId)
			maxProjId = p->id;
	}
	out.projIdToIdx.assign(static_cast<std::size_t>(maxProjId + 1), -1);

	for (const CProjectile* p : activeProjs) {
		if (p == nullptr || p->id < 0)
			continue;
		const std::int32_t idx = static_cast<std::int32_t>(out.projectiles.size());
		out.projIdToIdx[p->id] = idx;

		out.projectiles.push_back(CaptureProjectileSnap(p));
	}

	// Game rules params
	CopyRulesParams(CSplitLuaHandle::GetGameParams(), out.gameRulesParams);

	// LOS / radar / jammer maps
	if (losHandler != nullptr) {
		CaptureLosType(losHandler->los, out.losMap);
		CaptureLosType(losHandler->airLos, out.airLosMap);
		CaptureLosType(losHandler->radar, out.radarMap);
		CaptureLosType(losHandler->jammer, out.jammerMap);
		CaptureLosType(losHandler->sonar, out.sonarMap);
		CaptureLosType(losHandler->sonarJammer, out.sonarJammerMap);
		out.separateJammers = modInfo.separateJammers;
	}
}

void SimThreadMain(CGame* gamePtr)
{
	isSimThread = true;
	Threading::SetThreadName("SimThread");
	good_fpu_control_registers("SimThread");

	LOG("[SimRenderBridge] Dedicated Sim thread started");

	try {
		std::uint64_t lastLockstepSeq = 0;
		bool prevPaused = (gs != nullptr) ? gs->paused : false;
		float prevSpeed = (gs != nullptr) ? gs->speedFactor : 1.0f;
		float prevWantedSpeed = (gs != nullptr) ? gs->wantedSpeedFactor : 1.0f;
		int idleSpins = 0;

		while (!g_stopRequested.load(std::memory_order_acquire) && !gu->globalQuit) {
			const bool recording = (videoCapturing != nullptr && videoCapturing->AllowRecord());
			if (recording) {
				std::unique_lock<std::mutex> lock(g_publishMutex);
				g_lockstepCv.wait_for(lock, std::chrono::milliseconds(2), [&] {
					return g_stopRequested.load(std::memory_order_acquire) || gu->globalQuit ||
						!videoCapturing->AllowRecord() ||
						(g_readyIdx == -1 && g_completedRenderFrames > lastLockstepSeq);
				});
				if (g_stopRequested.load(std::memory_order_acquire) || gu->globalQuit)
					break;
				if (videoCapturing->AllowRecord() && (g_readyIdx != -1 || g_completedRenderFrames <= lastLockstepSeq))
					continue;
				lastLockstepSeq = g_completedRenderFrames;
			}

			std::unique_lock stepLock(g_simStepMutex);
			const int prevFrame = (gs != nullptr) ? gs->frameNum : -1;
			gamePtr->StepSimThreadOnce();
			const int currFrame = (gs != nullptr) ? gs->frameNum : -1;
			const bool curPaused = (gs != nullptr) ? gs->paused : prevPaused;
			const float curSpeed = (gs != nullptr) ? gs->speedFactor : prevSpeed;
			const float curWantedSpeed = (gs != nullptr) ? gs->wantedSpeedFactor : prevWantedSpeed;

			const bool stateChanged = (currFrame != prevFrame) || g_simStateDirty ||
				!g_simFrameEvents.empty() || !g_simRenderActions.empty() ||
				!g_simDyingUnits.empty() || !g_simDyingFeatures.empty() ||
				curPaused != prevPaused || curSpeed != prevSpeed || curWantedSpeed != prevWantedSpeed;

			if (stateChanged) {
				g_simStateDirty = false;
				CaptureAndPublishSimFrame(gamePtr);
				idleSpins = 0;
			} else if (!recording) {
				stepLock.unlock();
				++idleSpins;
				const int sleepUs = curPaused ? 2000 : (idleSpins < 4 ? 500 : (idleSpins < 16 ? 1000 : 2000));
				std::this_thread::sleep_for(std::chrono::microseconds(sleepUs));
			}

			if (recording) {
				{
					std::lock_guard lock(g_publishMutex);
					g_completedLockstepSteps = lastLockstepSeq;
				}
				g_lockstepCv.notify_all();
			}

			prevPaused = curPaused;
			prevSpeed = curSpeed;
			prevWantedSpeed = curWantedSpeed;
		}
	} catch (const std::exception& ex) {
		LOG_L(L_FATAL, "[SimRenderBridge] Unhandled exception on SimThread: %s", ex.what());
		{
			std::lock_guard<std::mutex> lock(g_simErrorMutex);
			g_simThreadError = ex.what();
		}
		g_hasSimThreadError.store(true, std::memory_order_release);
	} catch (...) {
		LOG_L(L_FATAL, "[SimRenderBridge] Unknown exception on SimThread");
		{
			std::lock_guard<std::mutex> lock(g_simErrorMutex);
			g_simThreadError = "Unknown exception on SimThread";
		}
		g_hasSimThreadError.store(true, std::memory_order_release);
	}

	{
		std::lock_guard lock(g_publishMutex);
		g_simThreadExited = true;
	}
	g_lockstepCv.notify_all();

	isSimThread = false;
	LOG("[SimRenderBridge] Dedicated Sim thread stopped (published=%llu adopted=%llu overlapped=%llu)",
		static_cast<unsigned long long>(g_publishedSimFrames.load()),
		static_cast<unsigned long long>(g_adoptedRenderFrames.load()),
		static_cast<unsigned long long>(g_overlappedRenderFrames.load()));
}

} // namespace

bool RenderSnapshot::InRadar(const float3& pos, int allyTeam) const
{
	const bool underwater = pos.y < 0.0f;
	const auto& sensor = underwater ? sonarMap : radarMap;
	const auto& interference = underwater ? sonarJammerMap : jammerMap;
	return sensor.InSight(pos, allyTeam) && (separateJammers || !interference.InSight(pos, 0));
}

bool RenderSnapshot::InJammer(const float3& pos, int allyTeam) const
{
	return jammerMap.InSight(pos, separateJammers ? allyTeam : 0);
}

float3 RenderSnapshot::GetUnitErrorVector(const UnitSnap& u, int allyTeam) const
{
	if (allyTeam < 0 || allyTeam >= MAX_TEAMS)
		return u.posErrorVector * (baseRadarErrorSize * 2.0f);
	if (!u.posErrorMask.Contains(allyTeam))
		return ZeroVector;
	if (u.inLosMask.Contains(allyTeam) || teamHandler.Ally(allyTeam, u.allyTeam))
		return ZeroVector;
	if (u.prevLosMask.Contains(allyTeam) && u.leavesGhost)
		return ZeroVector;
	if (u.inRadarMask.Contains(allyTeam))
		return u.posErrorVector * allyRadarErrorSize[allyTeam];
	return u.posErrorVector * (baseRadarErrorSize * 2.0f);
}

void RenderSnapshot::EnsureUnitQuadCounts() const
{
	if (unitQuadCountsBuilt)
		return;
	unitQuadCounts.clear();
	for (const int quad : unitQuads)
		++unitQuadCounts[quad];
	unitQuadCountsBuilt = true;
}

void RenderSnapshot::EnsureTeamIndex() const
{
	if (teamIndexBuilt)
		return;
	teamIndexBuilt = true;
	const std::size_t nTeams = teams.size();
	unitsByTeam.resize(nTeams);
	for (auto& vec : unitsByTeam)
		vec.clear();
	for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(units.size()); ++i) {
		const int t = units[i].team;
		if (t >= 0 && static_cast<std::size_t>(t) < nTeams)
			unitsByTeam[t].push_back(i);
	}
}

void RenderSnapshot::EnsureSpatialGrid() const
{
	if (spatialGridBuilt)
		return;
	spatialGridBuilt = true;
	const float mapW = std::max(256.0f, static_cast<float>(mapDims.mapx * SQUARE_SIZE));
	const float mapH = std::max(256.0f, static_cast<float>(mapDims.mapy * SQUARE_SIZE));
	constexpr float kCellSize = 256.0f;
	spatialInvCellSize = 1.0f / kCellSize;
	spatialGridW = std::max(1, static_cast<int>(mapW * spatialInvCellSize) + 1);
	spatialGridH = std::max(1, static_cast<int>(mapH * spatialInvCellSize) + 1);
	const std::size_t nCells = static_cast<std::size_t>(spatialGridW) * static_cast<std::size_t>(spatialGridH);

	unitCellHeads.assign(nCells, -1);
	unitCellNext.assign(units.size(), -1);
	for (std::int32_t i = 0; i < static_cast<std::int32_t>(units.size()); ++i) {
		const int cx = SpatialCell(units[i].pos.x, spatialGridW);
		const int cz = SpatialCell(units[i].pos.z, spatialGridH);
		const int cell = cz * spatialGridW + cx;
		unitCellNext[i] = unitCellHeads[cell];
		unitCellHeads[cell] = i;
	}

	featureCellHeads.assign(nCells, -1);
	featureCellNext.assign(features.size(), -1);
	for (std::int32_t i = 0; i < static_cast<std::int32_t>(features.size()); ++i) {
		const int cx = SpatialCell(features[i].pos.x, spatialGridW);
		const int cz = SpatialCell(features[i].pos.z, spatialGridH);
		const int cell = cz * spatialGridW + cx;
		featureCellNext[i] = featureCellHeads[cell];
		featureCellHeads[cell] = i;
	}
}

bool LosMapSnap::InSight(const float3& p, int allyTeam) const
{
	if (allyTeam < 0 || static_cast<std::size_t>(allyTeam) >= allyMaps.size())
		return false;
	if (sizeX <= 0 || sizeY <= 0)
		return false;
	const int gx = std::clamp(static_cast<int>(p.x * invGridSize), 0, sizeX - 1);
	const int gz = std::clamp(static_cast<int>(p.z * invGridSize), 0, sizeY - 1);
	const auto& map = allyMaps[allyTeam];
	const std::size_t idx = static_cast<std::size_t>(gz) * static_cast<std::size_t>(sizeX) + static_cast<std::size_t>(gx);
	return (idx < map.size()) && (map[idx] != 0);
}

bool IsEnabled()
{
#ifdef HEADLESS
	return false;
#else
	const char* value = std::getenv("SPRING_SIM_RENDER_OVERLAP");
	if (value != nullptr && std::string_view(value) == "0")
		return false;
	if (value != nullptr && std::string_view(value) == "1")
		return true;
	return configHandler != nullptr && configHandler->GetBool("SimRenderOverlap");
#endif
}

std::unique_lock<std::recursive_mutex> LockSimThread()
{
	if (IsRunning() && !isSimThread)
		return std::unique_lock(g_simStepMutex);
	return {};
}

ScopedWasmEventReplay::ScopedWasmEventReplay(int frameNum, const ProjectileEventSnap* projectile)
	: previousFrame(std::exchange(g_replayFrame, frameNum))
	, previousProjectile(std::exchange(g_replayProjectile, projectile))
{}

ScopedWasmEventReplay::~ScopedWasmEventReplay()
{
	g_replayFrame = previousFrame;
	g_replayProjectile = previousProjectile;
}

int RenderGameFrame()
{
	if (const auto* snap = RenderSnapshotPtr())
		return g_replayFrame >= 0 ? g_replayFrame : snap->frameNum;
	return gs->frameNum;
}

const ProjectileEventSnap* GetReplayProjectileEvent(int projectileId)
{
	return IsRunning() && g_replayProjectile != nullptr && g_replayProjectile->projectile.id == projectileId
		? g_replayProjectile : nullptr;
}

static bool IntersectSnapVolume(
	const CollisionVolume& v,
	const float3& relMidPos,
	const CMatrix44f& m,
	const float3& start,
	const float3& dir,
	const float3& p1,
	float& outIngressDist,
	float& outEgressDist)
{
	CollisionQuery cq;
	if (v.IgnoreHits())
		return false;

	CMatrix44f mr = m;
	mr.Translate(relMidPos);
	mr.Translate(v.GetOffsets());

	const CMatrix44f mInv = mr.InvertAffine();
	const float3 pi0 = mInv.Mul(start);
	const float3 pi1 = mInv.Mul(p1);
	const float3 rmin = float3::min(pi0, pi1);
	const float3 rmax = float3::max(pi0, pi1);
	const float3 vmin = -v.GetHScales();
	const float3 vmax = v.GetHScales();
	if (rmax.x < vmin.x || rmin.x > vmax.x ||
	    rmax.y < vmin.y || rmin.y > vmax.y ||
	    rmax.z < vmin.z || rmin.z > vmax.z)
		return false;

	bool hit = false;
	switch (v.GetVolumeType()) {
		case CollisionVolume::COLVOL_TYPE_ELLIPSOID:
		case CollisionVolume::COLVOL_TYPE_SPHERE:
			hit = CCollisionHandler::IntersectEllipsoid(&v, pi0, pi1, &cq);
			break;
		case CollisionVolume::COLVOL_TYPE_CYLINDER:
			hit = CCollisionHandler::IntersectCylinder(&v, pi0, pi1, &cq);
			break;
		case CollisionVolume::COLVOL_TYPE_BOX:
			hit = CCollisionHandler::IntersectBox(&v, pi0, pi1, &cq);
			break;
		default:
			break;
	}
	if (!hit)
		return false;

	cq.SwapParams();
	if (v.GetMesh() != nullptr) {
		if (!CCollisionHandler::IntersectMesh(v.GetMesh(), m, start, p1, &cq))
			return false;
		outIngressDist = cq.GetIngressPosDist(start, dir);
		outEgressDist = cq.GetEgressPosDist(start, dir);
		return true;
	}

	const float3 worldIn = cq.IngressHit() ? mr.Mul(cq.GetIngressPos()) : start;
	const float3 worldOut = cq.EgressHit() ? mr.Mul(cq.GetEgressPos()) : worldIn;
	outIngressDist = std::max(0.0f, dir.dot(worldIn - start));
	outEgressDist = std::max(outIngressDist, dir.dot(worldOut - start));
	return true;
}

template <typename Object>
static bool IntersectObjectVolume(const RenderSnapshot& snap, const Object& object,
	const CollisionVolume& volume, const CMatrix44f& matrix, const float3& start,
	const float3& dir, const float3& end, float& ingress, float& egress)
{
	if (!volume.DefaultToPieceTree())
		return IntersectSnapVolume(volume, object.relMidPos, matrix, start, dir, end, ingress, egress);

	float closest = std::numeric_limits<float>::infinity();
	for (std::uint32_t i = 0; i < object.pieceCount; ++i) {
		const auto& piece = snap.pieces[object.pieceOffset + i];
		if (!piece.scriptVisible)
			continue;
		const auto& pieceVolume = snap.pieceVolumes[object.pieceVolumeOffset + i];
		float pieceIngress, pieceEgress;
		if (IntersectSnapVolume(pieceVolume, ZeroVector, matrix * piece.modelSpaceMatrix,
			start, dir, end, pieceIngress, pieceEgress) && pieceIngress < closest) {
			closest = pieceIngress;
			ingress = pieceIngress;
			egress = pieceEgress;
		}
	}
	return std::isfinite(closest);
}

bool IntersectSnapshotObject(const RenderSnapshot& snap, const UnitSnap& object,
	const float3& start, const float3& dir, const float3& end, float& distance)
{
	float egress;
	return IntersectObjectVolume(snap, object, object.collisionVolume, object.currTra.ToMatrix(),
		start, dir, end, distance, egress);
}

bool IntersectSnapshotObject(const RenderSnapshot& snap, const FeatureSnap& object,
	const float3& start, const float3& dir, const float3& end, float& distance)
{
	float egress;
	return IntersectObjectVolume(snap, object, object.collisionVolume, object.currTra.ToMatrix(),
		start, dir, end, distance, egress);
}

float GuiTraceRaySnapshot(
	const RenderSnapshot& snap,
	const float3& start,
	const float3& dir,
	float length,
	std::int32_t& outHitUnitId,
	std::int32_t& outHitFeatureId,
	bool useRadar,
	bool groundOnly,
	bool ignoreWater)
{
	outHitUnitId = -1;
	outHitFeatureId = -1;
	if (dir == ZeroVector)
		return -1.0f;

	const float guiRayLength = length;
	const float groundRayLength = CGround::LineGroundCol(start, dir, guiRayLength, false);
	const float waterRayLength = CGround::LinePlaneCol(start, dir, guiRayLength, CGround::GetWaterPlaneLevel());
	float minRayLength = ignoreWater ? groundRayLength : std::min(groundRayLength, waterRayLength);
	if (groundOnly)
		return minRayLength;

	const float rayLimit = minRayLength >= 0.0f ? minRayLength : (waterRayLength >= 0.0f ? waterRayLength : length);
	const float maxRayLength = std::min(rayLimit + globalConfig.selectThroughGround, length);
	float minIngressDist = maxRayLength;
	float minEgressDist = maxRayLength;
	bool hitFactory = false;
	const float3 p1 = start + dir * maxRayLength;

	const int myAllyTeam = (gu != nullptr) ? gu->myAllyTeam : 0;
	const bool myGlobalLos = snap.globalLos.Contains(myAllyTeam);
	const bool fullView = (gu != nullptr && gu->spectatingFullView) || myGlobalLos;

	for (const UnitSnap& u : snap.units) {
		if (u.isDead || u.isInVoid)
			continue;
		if (GetRenderUnitNoSelect(u.id, u.noSelect))
			continue;

		const bool unitIsEnemy = !teamHandler.Ally(u.allyTeam, myAllyTeam);
		const bool unitInSight = u.inLosMask.Contains(myAllyTeam);
		const bool unitOnRadar = useRadar && u.inRadarMask.Contains(myAllyTeam);
		if (unitIsEnemy && !unitInSight && !unitOnRadar && !fullView)
			continue;

		const float3 errVec = (!fullView && unitIsEnemy && !unitInSight) ? snap.GetUnitErrorVector(u, myAllyTeam) : ZeroVector;
		const float3 pickMidPos = u.midPos + errVec;
		const float3 pickPos = u.pos + errVec;

		// Quick bounding-sphere reject before affine matrix inversion.
		const float boundR = std::max(u.drawRadius, std::max(u.radius, u.isIcon ? u.drawIconRadius : u.iconRadius)) * 1.5f + 4.0f;
		const float3 toCenter = pickMidPos - start;
		const float proj = toCenter.dot(dir);
		if (proj < -boundR || proj > guiRayLength + boundR)
			continue;
		const float perpSq = toCenter.SqLength() - proj * proj;
		if (perpSq > boundR * boundR)
			continue;

		CollisionVolume cv = u.selectionVolume;
		const bool asIcon = u.isIcon || (!fullView && !unitInSight && unitOnRadar && unitIsEnemy);
		if (asIcon) {
			const float ir = (u.drawIconRadius > 0.0f) ? u.drawIconRadius : u.iconRadius;
			cv.InitSphere(std::max(ir, 1.0f));
		}

		const CMatrix44f mat(pickPos, u.rightdir, u.updir, u.frontdir);
		float ingressDist = 0.0f;
		float egressDist = 0.0f;
		if (IntersectObjectVolume(snap, u, cv, mat, start, dir, p1, ingressDist, egressDist)) {
			const bool factoryUnderCursor = u.isFactory;
			const bool factoryHitBeforeUnit = (hitFactory && ingressDist < minIngressDist) || (!hitFactory && egressDist < minIngressDist);
			const bool unitHitInsideFactory = (hitFactory && ingressDist < minEgressDist) || (!hitFactory && ingressDist < minIngressDist);
			if (outHitUnitId < 0 || (factoryUnderCursor && factoryHitBeforeUnit) || (!factoryUnderCursor && unitHitInsideFactory)) {
				hitFactory = factoryUnderCursor;
				minIngressDist = ingressDist;
				minEgressDist = egressDist;
				outHitUnitId = u.id;
				outHitFeatureId = -1;
			}
		}
	}

	for (const FeatureSnap& f : snap.features) {
		if (f.isInVoid || GetRenderFeatureNoSelect(f.id, f.noSelect))
			continue;
		if (!fullView && !f.inLosMask.Contains(myAllyTeam))
			continue;

		const float boundR = std::max(f.drawRadius, f.radius) * 1.5f + 4.0f;
		const float3 toCenter = f.midPos - start;
		const float proj = toCenter.dot(dir);
		if (proj < -boundR || proj > guiRayLength + boundR)
			continue;
		const float perpSq = toCenter.SqLength() - proj * proj;
		if (perpSq > boundR * boundR)
			continue;

		const CMatrix44f mat(f.pos, f.rightdir, f.updir, f.frontdir);
		float ingressDist = 0.0f;
		float egressDist = 0.0f;
		if (IntersectObjectVolume(snap, f, f.selectionVolume, mat, start, dir, p1, ingressDist, egressDist)) {
			if (ingressDist < (hitFactory ? minEgressDist : minIngressDist)) {
				hitFactory = false;
				outHitUnitId = -1;
				minIngressDist = ingressDist;
				outHitFeatureId = f.id;
			}
		}
	}

	if (outHitUnitId >= 0 || outHitFeatureId >= 0)
		return minIngressDist;
	return minRayLength;
}

static void ClearOverlapState()
{
	g_simStateDirty = false;
	renderSnapshot = nullptr;
	g_simFrameEvents.clear();
	g_simFrameEvents.shrink_to_fit();
	g_simRenderActions.clear();
	g_simRenderActions.shrink_to_fit();
	g_simDyingUnits.clear();
	g_simDyingUnits.shrink_to_fit();
	g_simDyingFeatures.clear();
	g_simDyingFeatures.shrink_to_fit();
	for (auto& slot : g_slots)
		slot = RenderSnapshot{};
	g_paramKeyMap.clear();
	g_internedParamKeys.reset();
	ClearRenderTables();
	SnapshotWorldRenderer::ClearCaches();
}

void StartSimThread(CGame* gamePtr)
{
	g_stopRequested.store(false, std::memory_order_release);
	g_publishedSimFrames.store(0);
	g_adoptedRenderFrames.store(0);
	g_overlappedRenderFrames.store(0);
	g_drawFPS.store(globalRendering->FPS, std::memory_order_relaxed);
	g_avgDrawFrameTime.store(gu->avgDrawFrameTime, std::memory_order_relaxed);
	PublishGameTime(gu->gameTime);

	try {
		// Keep the new thread parked at the step boundary until startup commits.
		std::lock_guard stepLock(g_simStepMutex);
		g_simWriteIdx = 0;
		g_readyIdx = -1;
		g_renderReadIdx = 1;
		g_spareIdx = 2;
		g_simThreadExited = false;
		g_completedRenderFrames = 0;
		g_completedLockstepSteps = 0;
		g_simFrameEvents.clear();
		for (auto& slot : g_slots)
			slot.events.clear();
		if (auto* native = NativeInterfaceSystem::s_instance) {
			if (auto* wasm = native->GetWasmInterfaceSystem())
				wasm->PrepareOverlap();
		}
		g_internedParamKeys.emplace();
		CaptureSnapshot(gamePtr, g_slots[g_renderReadIdx]);
		// Seed render-thread material, piece-LOD, and group tables from any objects configured during GameStart.
		for (const CUnit* u : unitHandler.GetActiveUnits()) {
			const auto* lmd = (u != nullptr) ? u->GetLuaMaterialData() : nullptr;
			if (lmd != nullptr && lmd->Enabled())
				g_unitMaterials[u->id] = std::make_unique<LuaObjectMaterialData>(*lmd);
			if (u != nullptr) {
				if (const CGroup* g = u->GetGroup(); g != nullptr)
					g_unitGroup[u->id] = g->id;
				for (std::size_t pi = 0; pi < u->localModel.pieces.size(); ++pi) {
					const auto& lists = u->localModel.pieces[pi].lodDispLists;
					for (std::size_t li = 0; li < lists.size(); ++li) {
						if (lists[li] != 0)
							SetRenderUnitPieceList(u->id, static_cast<std::uint32_t>(li), static_cast<std::uint32_t>(pi), lists[li]);
					}
				}
			}
		}
		for (int fid : featureHandler.GetActiveFeatureIDs()) {
			const CFeature* f = featureHandler.GetFeature(fid);
			const auto* lmd = (f != nullptr) ? f->GetLuaMaterialData() : nullptr;
			if (f != nullptr)
				SetRenderFeatureTransform(fid, f->GetTransformMatrixRef());
			if (lmd != nullptr && lmd->Enabled())
				g_featureMaterials[f->id] = std::make_unique<LuaObjectMaterialData>(*lmd);
			if (f != nullptr) {
				for (std::size_t pi = 0; pi < f->localModel.pieces.size(); ++pi) {
					const auto& lists = f->localModel.pieces[pi].lodDispLists;
					for (std::size_t li = 0; li < lists.size(); ++li) {
						if (lists[li] != 0)
							SetRenderFeaturePieceList(f->id, static_cast<std::uint32_t>(li), static_cast<std::uint32_t>(pi), lists[li]);
					}
				}
			}
		}

		g_simThread = std::thread([gamePtr] {
			{
				std::lock_guard startupLock(g_simStepMutex);
			}
			SimThreadMain(gamePtr);
		});
		// No allocation or other fallible work after changing live selection.
		selectedUnitsHandler.DetachDeathDependencesForOverlap();
		renderSnapshot = &g_slots[g_renderReadIdx];
		running.store(true, std::memory_order_release);
	} catch (const std::exception& ex) {
		ClearOverlapState();
		LOG("SimRenderOverlap initialization failed, using normal simulation: %s", ex.what());
	} catch (...) {
		ClearOverlapState();
		LOG("SimRenderOverlap initialization failed, using normal simulation");
	}
}

void StopSimThread()
{
	if (!running.load() && !g_simThread.joinable())
		return;

	{
		std::lock_guard lock(g_publishMutex);
		g_stopRequested.store(true, std::memory_order_release);
	}
	g_lockstepCv.notify_all();
	if (g_simThread.joinable())
		g_simThread.join();

	running.store(false, std::memory_order_release);
	g_hasSimThreadError.store(false, std::memory_order_release);
	g_simThreadError.clear();
	ClearOverlapState();
}

void PublishDrawTiming(float fps, float avgFrameTime)
{
	g_drawFPS.store(fps, std::memory_order_relaxed);
	g_avgDrawFrameTime.store(avgFrameTime, std::memory_order_relaxed);
}

float DrawFPS() { return g_drawFPS.load(std::memory_order_relaxed); }
float AverageDrawFrameTime() { return g_avgDrawFrameTime.load(std::memory_order_relaxed); }

void PublishGameTime(float gameTime)
{
	g_gameTime.store(gameTime, std::memory_order_relaxed);
}

float PublishedGameTime()
{
	return g_gameTime.load(std::memory_order_relaxed);
}

void CheckSimThreadError()
{
	if (!g_hasSimThreadError.load(std::memory_order_acquire))
		return;
	std::string msg;
	{
		std::lock_guard<std::mutex> lock(g_simErrorMutex);
		msg = std::move(g_simThreadError);
	}
	g_hasSimThreadError.store(false, std::memory_order_release);
	StopSimThread();
	throw std::runtime_error("SimThread error: " + msg);
}

void QueueDeferredRenderAction(DeferredRenderAction action)
{
	assert(isSimThread);
	g_simRenderActions.push_back(std::move(action));
}

void CaptureDyingUnit(const CUnit* unit)
{
	assert(isSimThread);
	if (unit == nullptr || unit->id < 0)
		return;
	const int numAllyTeams = teamHandler.ActiveAllyTeams();
	UnitSnap us;
	CaptureUnitSnap(unit, numAllyTeams, nullptr, us);
	g_simDyingUnits.push_back(std::move(us));
}

void CaptureDyingFeature(const CFeature* feature)
{
	assert(isSimThread);
	if (feature == nullptr || feature->id < 0)
		return;
	const int numAllyTeams = teamHandler.ActiveAllyTeams();
	FeatureSnap fs;
	CaptureFeatureSnap(feature, numAllyTeams, nullptr, fs);
	g_simDyingFeatures.push_back(std::move(fs));
}

void MarkSimStateDirty()
{
	assert(isSimThread);
	g_simStateDirty = true;
}

void CaptureAndPublishSimFrame(CGame* gamePtr)
{
	if (!running.load(std::memory_order_acquire))
		return;

	RenderSnapshot& dst = g_slots[g_simWriteIdx];
	CaptureSnapshot(gamePtr, dst);

	{
		std::lock_guard<std::mutex> lock(g_publishMutex);
		if (g_readyIdx != -1) {
			auto& olderSlot = g_slots[g_readyIdx];
			if (!olderSlot.events.empty()) {
				olderSlot.events.insert(olderSlot.events.end(),
					std::make_move_iterator(g_simFrameEvents.begin()),
					std::make_move_iterator(g_simFrameEvents.end()));
				dst.events = std::move(olderSlot.events);
				olderSlot.events.clear();
			} else {
				dst.events = std::move(g_simFrameEvents);
			}
			if (!olderSlot.renderActions.empty()) {
				olderSlot.renderActions.insert(olderSlot.renderActions.end(),
					std::make_move_iterator(g_simRenderActions.begin()),
					std::make_move_iterator(g_simRenderActions.end()));
				dst.renderActions = std::move(olderSlot.renderActions);
				olderSlot.renderActions.clear();
			} else {
				dst.renderActions = std::move(g_simRenderActions);
			}
			if (!olderSlot.dyingUnits.empty()) {
				olderSlot.dyingUnits.insert(olderSlot.dyingUnits.end(),
					std::make_move_iterator(g_simDyingUnits.begin()),
					std::make_move_iterator(g_simDyingUnits.end()));
				dst.dyingUnits = std::move(olderSlot.dyingUnits);
				olderSlot.dyingUnits.clear();
				olderSlot.dyingUnitIdToIdx.clear();
			} else {
				dst.dyingUnits = std::move(g_simDyingUnits);
			}
			if (!olderSlot.dyingFeatures.empty()) {
				olderSlot.dyingFeatures.insert(olderSlot.dyingFeatures.end(),
					std::make_move_iterator(g_simDyingFeatures.begin()),
					std::make_move_iterator(g_simDyingFeatures.end()));
				dst.dyingFeatures = std::move(olderSlot.dyingFeatures);
				olderSlot.dyingFeatures.clear();
				olderSlot.dyingFeatureIdToIdx.clear();
			} else {
				dst.dyingFeatures = std::move(g_simDyingFeatures);
			}
			dst.dyingUnitIdToIdx.clear();
			for (std::size_t i = 0; i < dst.dyingUnits.size(); ++i)
				dst.dyingUnitIdToIdx[dst.dyingUnits[i].id] = static_cast<std::int32_t>(i);
			dst.dyingFeatureIdToIdx.clear();
			for (std::size_t i = 0; i < dst.dyingFeatures.size(); ++i)
				dst.dyingFeatureIdToIdx[dst.dyingFeatures[i].id] = static_cast<std::int32_t>(i);
			std::swap(g_readyIdx, g_simWriteIdx);
		} else {
			dst.events = std::move(g_simFrameEvents);
			dst.renderActions = std::move(g_simRenderActions);
			dst.dyingUnits = std::move(g_simDyingUnits);
			dst.dyingFeatures = std::move(g_simDyingFeatures);
			dst.dyingUnitIdToIdx.clear();
			for (std::size_t i = 0; i < dst.dyingUnits.size(); ++i)
				dst.dyingUnitIdToIdx[dst.dyingUnits[i].id] = static_cast<std::int32_t>(i);
			dst.dyingFeatureIdToIdx.clear();
			for (std::size_t i = 0; i < dst.dyingFeatures.size(); ++i)
				dst.dyingFeatureIdToIdx[dst.dyingFeatures[i].id] = static_cast<std::int32_t>(i);
			g_readyIdx = g_simWriteIdx;
			g_simWriteIdx = g_spareIdx;
			g_spareIdx = -1;
		}
		g_simFrameEvents.clear();
		g_simRenderActions.clear();
		g_simDyingUnits.clear();
		g_simDyingFeatures.clear();
	}

	g_publishedSimFrames.fetch_add(1, std::memory_order_relaxed);
}

void QueueDeferredWasmEvent(std::uint32_t callinOrdinal, const void* query, std::size_t querySize,
	const void* extra, std::size_t extraSize)
{
	DeferredWasmEvent ev;
	ev.callinOrdinal = callinOrdinal;
	ev.frameNum = gs->frameNum;
	if (query != nullptr && querySize > 0) {
		ev.queryBytes.resize(querySize);
		std::memcpy(ev.queryBytes.data(), query, querySize);
	}
	if (extra != nullptr && extraSize > 0) {
		ev.extraBytes.resize(extraSize);
		std::memcpy(ev.extraBytes.data(), extra, extraSize);
	}
	g_simFrameEvents.push_back(std::move(ev));
}

void QueueDeferredProjectileEvent(std::uint32_t callinOrdinal, const void* query, std::size_t querySize, int projectileId)
{
	const CProjectile* p = projectileHandler.GetProjectileBySyncedID(projectileId);
	if (p == nullptr) {
		QueueDeferredWasmEvent(callinOrdinal, query, querySize);
		return;
	}

	static_assert(std::is_trivially_copyable_v<ProjectileEventSnap>);
	ProjectileEventSnap event;
	event.projectile = CaptureProjectileSnap(p);
	for (int at = 0; at < teamHandler.ActiveAllyTeams(); ++at)
		event.visible[at] = at == p->GetAllyteamID() || (losHandler != nullptr && losHandler->InLos(p->pos, at));
	QueueDeferredWasmEvent(callinOrdinal, query, querySize, &event, sizeof(event));
}

void QueueDeferredSyncedMessage(std::string_view message)
{
	DeferredWasmEvent ev;
	ev.isSyncedMessage = true;
	ev.frameNum = gs->frameNum;
	ev.extraBytes.resize(message.size());
	if (!message.empty())
		std::memcpy(ev.extraBytes.data(), message.data(), message.size());
	g_simFrameEvents.push_back(std::move(ev));
}

void BeginRenderFrame(bool& gotNewSnapshot, std::vector<DeferredWasmEvent>& outEvents,
	std::vector<DeferredRenderAction>& outActions)
{
	gotNewSnapshot = false;
	outEvents.clear();
	outActions.clear();

	if (!running.load(std::memory_order_acquire)) {
		renderSnapshot = nullptr;
		return;
	}

	{
		std::unique_lock lock(g_publishMutex);
		// Capture mode advances one sim step per rendered frame. Wait for
		// that step even if it completed without publishing (e.g. paused).
		g_lockstepCv.wait(lock, [] {
			return !videoCapturing->AllowRecord() || g_readyIdx != -1 || g_completedLockstepSteps >= g_completedRenderFrames ||
				g_stopRequested.load(std::memory_order_acquire) || g_simThreadExited;
		});
		if (g_readyIdx != -1) {
			g_spareIdx = g_renderReadIdx;
			g_renderReadIdx = g_readyIdx;
			g_readyIdx = -1;
			outEvents = std::move(g_slots[g_renderReadIdx].events);
			g_slots[g_renderReadIdx].events.clear();
			outActions = std::move(g_slots[g_renderReadIdx].renderActions);
			g_slots[g_renderReadIdx].renderActions.clear();
			gotNewSnapshot = true;
			g_adoptedRenderFrames.fetch_add(1, std::memory_order_relaxed);
		} else {
			g_overlappedRenderFrames.fetch_add(1, std::memory_order_relaxed);
		}
	}

	renderSnapshot = &g_slots[g_renderReadIdx];

	// Unconditionally prune dead unit IDs from selection and control groups on snapshot adoption,
	// even when no Wasm modules are loaded to replay UnitDestroyed events.
	if (gotNewSnapshot && renderSnapshot != nullptr) {
		std::vector<std::int32_t> deadSelected;
		for (int uid : selectedUnitsHandler.selectedUnits) {
			const auto* u = renderSnapshot->FindUnit(uid);
			if (u == nullptr || u->isDead)
				deadSelected.push_back(uid);
		}
		for (std::int32_t uid : deadSelected)
			selectedUnitsHandler.RemoveUnitSnapshot(uid);

		// Unconditionally clear render tables for EVERY dying unit/feature before replaying
		// deferred events so a recycled ID created in the same snapshot never inherits stale state.
		for (const auto& du : renderSnapshot->dyingUnits)
			OnRenderUnitDestroyed(du.id);
		g_dyingFeatureTransforms.clear();
		for (const auto& df : renderSnapshot->dyingFeatures) {
			if (const auto it = g_featureTransforms.find(df.id); it != g_featureTransforms.end())
				g_dyingFeatureTransforms.emplace(df.id, it->second);
			OnRenderFeatureDestroyed(df.id);
		}
	}
}

void EndRenderFrame()
{
	if (!running.load(std::memory_order_acquire))
		return;
	{
		std::lock_guard<std::mutex> lock(g_publishMutex);
		++g_completedRenderFrames;
	}
	g_lockstepCv.notify_all();
}

LuaObjectMaterialData* GetOrCreateUnitMaterial(std::int32_t unitId)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return nullptr;
	auto& slot = g_unitMaterials[unitId];
	if (!slot)
		slot = std::make_unique<LuaObjectMaterialData>();
	return slot.get();
}

LuaObjectMaterialData* FindUnitMaterial(std::int32_t unitId)
{
	auto it = g_unitMaterials.find(unitId);
	return (it != g_unitMaterials.end()) ? it->second.get() : nullptr;
}

void EraseUnitMaterial(std::int32_t unitId)
{
	g_unitMaterials.erase(unitId);
}

LuaObjectMaterialData* GetOrCreateFeatureMaterial(std::int32_t featureId)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return nullptr;
	auto& slot = g_featureMaterials[featureId];
	if (!slot)
		slot = std::make_unique<LuaObjectMaterialData>();
	return slot.get();
}

LuaObjectMaterialData* FindFeatureMaterial(std::int32_t featureId)
{
	auto it = g_featureMaterials.find(featureId);
	return (it != g_featureMaterials.end()) ? it->second.get() : nullptr;
}

void EraseFeatureMaterial(std::int32_t featureId)
{
	g_featureMaterials.erase(featureId);
}

void SetRenderUnitNoDraw(std::int32_t unitId, bool noDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitNoDraw[unitId] = noDraw;
}
bool GetRenderUnitNoDraw(std::int32_t unitId, bool fallback)
{
	auto it = g_unitNoDraw.find(unitId);
	return (it != g_unitNoDraw.end()) ? it->second : fallback;
}

void SetRenderFeatureNoDraw(std::int32_t featureId, bool noDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureNoDraw[featureId] = noDraw;
}
bool GetRenderFeatureNoDraw(std::int32_t featureId, bool fallback)
{
	auto it = g_featureNoDraw.find(featureId);
	return (it != g_featureNoDraw.end()) ? it->second : fallback;
}

void SetRenderFeatureNoSelect(std::int32_t featureId, bool noSelect)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureNoSelect[featureId] = noSelect;
}
bool GetRenderFeatureNoSelect(std::int32_t featureId, bool fallback)
{
	auto it = g_featureNoSelect.find(featureId);
	return (it != g_featureNoSelect.end()) ? it->second : fallback;
}

void SetRenderFeatureLuaDraw(std::int32_t featureId, bool luaDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureLuaDraw[featureId] = luaDraw;
}
bool GetRenderFeatureLuaDraw(std::int32_t featureId, bool fallback)
{
	auto it = g_featureLuaDraw.find(featureId);
	return (it != g_featureLuaDraw.end()) ? it->second : fallback;
}

void SetRenderFeatureEngineDrawMask(std::int32_t featureId, std::uint32_t mask)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureEngineDrawMask[featureId] = mask;
}
std::uint32_t GetRenderFeatureEngineDrawMask(std::int32_t featureId, std::uint32_t fallback)
{
	auto it = g_featureEngineDrawMask.find(featureId);
	return (it != g_featureEngineDrawMask.end()) ? it->second : fallback;
}

void SetRenderFeatureAlwaysUpdateMat(std::int32_t featureId, bool alwaysUpdate)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureAlwaysUpdateMat[featureId] = alwaysUpdate;
}
bool GetRenderFeatureAlwaysUpdateMat(std::int32_t featureId, bool fallback)
{
	auto it = g_featureAlwaysUpdateMat.find(featureId);
	return (it != g_featureAlwaysUpdateMat.end()) ? it->second : fallback;
}

void SetRenderFeatureTransform(int featureId, const CMatrix44f& transform)
{
	g_featureTransforms[featureId] = transform;
}

CMatrix44f GetRenderFeatureTransform(int featureId, bool dying)
{
	const auto& transforms = dying ? g_dyingFeatureTransforms : g_featureTransforms;
	const auto it = transforms.find(featureId);
	return it != transforms.end() ? it->second : CMatrix44f{};
}

void SetRenderFeatureFade(std::int32_t featureId, bool allowFade)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureFade[featureId] = allowFade;
}
bool GetRenderFeatureFade(std::int32_t featureId, bool fallback)
{
	auto it = g_featureFade.find(featureId);
	return (it != g_featureFade.end()) ? it->second : fallback;
}

void SetRenderProjectileLuaDraw(std::int32_t projId, bool luaDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindProjectile(projId) == nullptr)
		return;
	g_projectileLuaDraw[projId] = luaDraw;
}
bool GetRenderProjectileLuaDraw(std::int32_t projId, bool fallback)
{
	auto it = g_projectileLuaDraw.find(projId);
	return (it != g_projectileLuaDraw.end()) ? it->second : fallback;
}

static constexpr std::uint32_t kMaxPieceLods = 16;
static constexpr std::uint32_t kMaxPiecesPerModel = 1024;

void SetRenderUnitPieceList(std::int32_t unitId, std::uint32_t lodIdx, std::uint32_t pieceIdx, std::uint32_t glListId)
{
	if (lodIdx >= kMaxPieceLods || pieceIdx >= kMaxPiecesPerModel)
		return;
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	auto& lods = g_unitPieceLists[unitId];
	if (lods.size() <= lodIdx)
		lods.resize(lodIdx + 1);
	auto& pieces = lods[lodIdx];
	if (pieces.size() <= pieceIdx)
		pieces.resize(pieceIdx + 1, 0);
	pieces[pieceIdx] = glListId;
}

const std::vector<std::uint32_t>* GetRenderUnitPieceLists(std::int32_t unitId, std::uint32_t lodIdx)
{
	auto it = g_unitPieceLists.find(unitId);
	if (it == g_unitPieceLists.end() || lodIdx >= it->second.size())
		return nullptr;
	return &it->second[lodIdx];
}

void SetRenderFeaturePieceList(std::int32_t featureId, std::uint32_t lodIdx, std::uint32_t pieceIdx, std::uint32_t glListId)
{
	if (lodIdx >= kMaxPieceLods || pieceIdx >= kMaxPiecesPerModel)
		return;
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	auto& lods = g_featurePieceLists[featureId];
	if (lods.size() <= lodIdx)
		lods.resize(lodIdx + 1);
	auto& pieces = lods[lodIdx];
	if (pieces.size() <= pieceIdx)
		pieces.resize(pieceIdx + 1, 0);
	pieces[pieceIdx] = glListId;
}

const std::vector<std::uint32_t>* GetRenderFeaturePieceLists(std::int32_t featureId, std::uint32_t lodIdx)
{
	auto it = g_featurePieceLists.find(featureId);
	if (it == g_featurePieceLists.end() || lodIdx >= it->second.size())
		return nullptr;
	return &it->second[lodIdx];
}

void SetRenderUnitDrawIcon(std::int32_t unitId, bool drawIcon)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitDrawIcon[unitId] = drawIcon;
}

bool GetRenderUnitDrawIcon(std::int32_t unitId, bool fallback)
{
	auto it = g_unitDrawIcon.find(unitId);
	return (it != g_unitDrawIcon.end()) ? it->second : fallback;
}

void SetRenderUnitNoSelect(std::int32_t unitId, bool noSelect)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitNoSelect[unitId] = noSelect;
}

bool GetRenderUnitNoSelect(std::int32_t unitId, bool fallback)
{
	auto it = g_unitNoSelect.find(unitId);
	return (it != g_unitNoSelect.end()) ? it->second : fallback;
}

void SetRenderUnitGroup(std::int32_t unitId, std::int32_t groupId)
{
	if (groupId < 0)
		g_unitGroup.erase(unitId);
	else
		g_unitGroup[unitId] = groupId;
}

std::int32_t GetRenderUnitGroup(std::int32_t unitId)
{
	auto it = g_unitGroup.find(unitId);
	return (it != g_unitGroup.end()) ? it->second : -1;
}

void SetRenderUnitEngineDrawMask(std::int32_t unitId, std::uint32_t mask)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitEngineDrawMask[unitId] = mask;
}
std::uint32_t GetRenderUnitEngineDrawMask(std::int32_t unitId, std::uint32_t fallback)
{
	auto it = g_unitEngineDrawMask.find(unitId);
	return (it != g_unitEngineDrawMask.end()) ? it->second : fallback;
}

void SetRenderUnitLuaDraw(std::int32_t unitId, bool luaDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitLuaDraw[unitId] = luaDraw;
}
bool GetRenderUnitLuaDraw(std::int32_t unitId, bool fallback)
{
	auto it = g_unitLuaDraw.find(unitId);
	return (it != g_unitLuaDraw.end()) ? it->second : fallback;
}

void SetRenderUnitAlwaysUpdateMat(std::int32_t unitId, bool alwaysUpdate)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitAlwaysUpdateMat[unitId] = alwaysUpdate;
}
bool GetRenderUnitAlwaysUpdateMat(std::int32_t unitId, bool fallback)
{
	auto it = g_unitAlwaysUpdateMat.find(unitId);
	return (it != g_unitAlwaysUpdateMat.end()) ? it->second : fallback;
}

void SetRenderUnitNoMinimap(std::int32_t unitId, bool noMinimap)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitNoMinimap[unitId] = noMinimap;
}
bool GetRenderUnitNoMinimap(std::int32_t unitId, bool fallback)
{
	auto it = g_unitNoMinimap.find(unitId);
	return (it != g_unitNoMinimap.end()) ? it->second : fallback;
}

void SetRenderUnitNoGroup(std::int32_t unitId, bool noGroup)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitNoGroup[unitId] = noGroup;
}
bool GetRenderUnitNoGroup(std::int32_t unitId, bool fallback)
{
	auto it = g_unitNoGroup.find(unitId);
	return (it != g_unitNoGroup.end()) ? it->second : fallback;
}

void SetRenderUnitIcon(std::int32_t unitId, std::size_t iconIndex)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitIcon[unitId] = iconIndex;
}
std::size_t GetRenderUnitIcon(std::int32_t unitId, std::size_t fallback)
{
	auto it = g_unitIcon.find(unitId);
	return (it != g_unitIcon.end()) ? it->second : fallback;
}

void SetRenderUnitPaletteIndex(std::int32_t unitId, std::uint16_t paletteIndex)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitPaletteIndex[unitId] = paletteIndex;
}
std::uint16_t GetRenderUnitPaletteIndex(std::int32_t unitId, std::uint16_t fallback)
{
	auto it = g_unitPaletteIndex.find(unitId);
	return (it != g_unitPaletteIndex.end()) ? it->second : fallback;
}

void SetRenderFeaturePaletteIndex(std::int32_t featureId, std::uint16_t paletteIndex)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featurePaletteIndex[featureId] = paletteIndex;
}
std::uint16_t GetRenderFeaturePaletteIndex(std::int32_t featureId, std::uint16_t fallback)
{
	auto it = g_featurePaletteIndex.find(featureId);
	return (it != g_featurePaletteIndex.end()) ? it->second : fallback;
}

void RemoveRenderUnitFromGroup(std::int32_t unitId)
{
	const auto group = g_unitGroup.find(unitId);
	if (group == g_unitGroup.end())
		return;
	for (auto& handler : uiGroupHandlers) {
		if (!handler.HasGroup(group->second))
			continue;
		if (CGroup* existing = handler.GetGroup(group->second); existing != nullptr && existing->units.erase(unitId) != 0) {
			handler.PushGroupChange(group->second);
			break;
		}
	}
	g_unitGroup.erase(group);
}

void OnRenderUnitDestroyed(std::int32_t unitId)
{
	selectedUnitsHandler.RemoveUnitSnapshot(unitId);
	RemoveRenderUnitFromGroup(unitId);
	g_unitMaterials.erase(unitId);
	g_unitNoDraw.erase(unitId);
	g_unitDrawIcon.erase(unitId);
	g_unitNoSelect.erase(unitId);
	g_unitEngineDrawMask.erase(unitId);
	g_unitLuaDraw.erase(unitId);
	g_unitAlwaysUpdateMat.erase(unitId);
	g_unitNoMinimap.erase(unitId);
	g_unitNoGroup.erase(unitId);
	g_unitIcon.erase(unitId);
	g_unitPaletteIndex.erase(unitId);
	g_unitPieceLists.erase(unitId);
}

void OnRenderFeatureDestroyed(std::int32_t featureId)
{
	g_featureMaterials.erase(featureId);
	g_featureNoDraw.erase(featureId);
	g_featureNoSelect.erase(featureId);
	g_featureLuaDraw.erase(featureId);
	g_featureEngineDrawMask.erase(featureId);
	g_featureAlwaysUpdateMat.erase(featureId);
	g_featureTransforms.erase(featureId);
	g_featureFade.erase(featureId);
	g_featurePaletteIndex.erase(featureId);
	g_featurePieceLists.erase(featureId);
}

void OnRenderProjectileDestroyed(std::int32_t projId)
{
	g_projectileLuaDraw.erase(projId);
}

void ClearRenderTables()
{
	g_unitMaterials.clear();
	g_featureMaterials.clear();
	g_unitNoDraw.clear();
	g_unitDrawIcon.clear();
	g_unitNoSelect.clear();
	g_unitGroup.clear();
	g_unitEngineDrawMask.clear();
	g_unitLuaDraw.clear();
	g_unitAlwaysUpdateMat.clear();
	g_unitNoMinimap.clear();
	g_unitNoGroup.clear();
	g_unitIcon.clear();
	g_unitPaletteIndex.clear();
	g_featureNoDraw.clear();
	g_featureNoSelect.clear();
	g_featureLuaDraw.clear();
	g_featureEngineDrawMask.clear();
	g_featureAlwaysUpdateMat.clear();
	g_featureTransforms.clear();
	g_dyingFeatureTransforms.clear();
	g_featureFade.clear();
	g_featurePaletteIndex.clear();
	g_projectileLuaDraw.clear();
	g_unitPieceLists.clear();
	g_featurePieceLists.clear();
}

std::uint64_t GetPublishedSimFrames() { return g_publishedSimFrames.load(std::memory_order_relaxed); }
std::uint64_t GetAdoptedRenderFrames() { return g_adoptedRenderFrames.load(std::memory_order_relaxed); }
std::uint64_t GetOverlappedRenderFrames() { return g_overlappedRenderFrames.load(std::memory_order_relaxed); }

} // namespace SimRenderBridge
