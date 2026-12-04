/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/SimRenderBridge.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <variant>

#include "Game/Game.h"
#include "Game/GlobalUnsynced.h"
#include "Game/IVideoCapturing.h"
#include "Lua/LuaHandleSynced.h"
#include "Lua/LuaRulesParams.h"
#include "Net/Protocol/NetProtocol.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/LocalModel.hpp"
#include "Rendering/Models/LocalModelPiece.hpp"
#include "Rendering/Units/UnitDrawer.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/LosHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Projectiles/Projectile.h"
#include "Sim/Projectiles/ProjectileHandler.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/Weapon.h"
#include "Sim/Weapons/WeaponDef.h"
#include "System/Config/ConfigHandler.h"
#include "System/Log/ILog.h"
#include "System/Misc/TracyDefs.h"
#include "System/Sync/FPUCheck.h"
#include "System/Threading/SpringThreading.h"

CONFIG(bool, SimRenderOverlap).defaultValue(false).description(
	"Run single-threaded simulation on a dedicated thread overlapping with snapshot-backed rendering.");

namespace SimRenderBridge {

namespace {

thread_local bool g_isSimThread = false;
thread_local const RenderSnapshot* g_renderSnapshot = nullptr;

std::atomic<bool> g_running{false};
std::atomic<bool> g_stopRequested{false};
std::atomic<std::uint64_t> g_publishedSimFrames{0};
std::atomic<std::uint64_t> g_adoptedRenderFrames{0};
std::atomic<std::uint64_t> g_overlappedRenderFrames{0};

std::thread g_simThread;
std::mutex g_publishMutex;
std::condition_variable g_lockstepCv;
std::uint64_t g_completedRenderFrames = 0;
std::array<RenderSnapshot, 3> g_slots;
int g_simWriteIdx = 0;
int g_readyIdx = -1;
int g_renderReadIdx = 1;
int g_spareIdx = 2;

// Accumulated on the Sim thread during one SimFrame before Publish.
std::vector<DeferredWasmEvent> g_simFrameEvents;

// Render-thread-only tables (never touched by Sim thread).
spring::unordered_map<std::int32_t, LuaObjectMaterialData> g_unitMaterials;
spring::unordered_map<std::int32_t, LuaObjectMaterialData> g_featureMaterials;
spring::unordered_map<std::int32_t, bool> g_unitNoDraw;
spring::unordered_map<std::int32_t, bool> g_featureNoDraw;
spring::unordered_map<std::int32_t, bool> g_featureFade;
spring::unordered_map<std::int32_t, bool> g_projectileLuaDraw;
// [objId] -> [lodIdx][pieceIdx] -> GL display list ID or LocalModelPiece::HIDE_LOD_GEOMETRY
spring::unordered_map<std::int32_t, std::vector<std::vector<std::uint32_t>>> g_unitPieceLists;
spring::unordered_map<std::int32_t, std::vector<std::vector<std::uint32_t>>> g_featurePieceLists;

void CopyRulesParams(const LuaRulesParams::Params& src, std::vector<RulesParamSnap>& dst)
{
	for (const auto& [name, param] : src) {
		RulesParamSnap snap;
		snap.name = name;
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

void CaptureSnapshot(CGame* gamePtr, RenderSnapshot& out)
{
	RECOIL_DETAILED_TRACY_ZONE;

	out.frameNum = (gs != nullptr) ? gs->frameNum : 0;
	out.paused = (gs != nullptr) ? gs->paused : false;
	out.gameOver = (gamePtr != nullptr) ? gamePtr->IsGameOver() : false;
	out.speedFactor = (gs != nullptr) ? gs->speedFactor : 1.0f;
	out.wantedSpeedFactor = (gs != nullptr) ? gs->wantedSpeedFactor : 1.0f;
	out.simTime = spring_gettime();

	out.globalLos.fill(false);
	if (losHandler != nullptr) {
		const std::size_t limit = std::min<std::size_t>(out.globalLos.size(), MAX_TEAMS);
		for (std::size_t i = 0; i < limit; ++i)
			out.globalLos[i] = losHandler->GetGlobalLOS(static_cast<int>(i));
	}

	out.units.clear();
	out.pieces.clear();
	out.unitRulesParams.clear();
	out.featureRulesParams.clear();
	out.unitWeapons.clear();
	out.features.clear();
	out.projectiles.clear();
	out.gameRulesParams.clear();

	const auto& activeUnits = unitHandler.GetActiveUnits();
	out.units.reserve(activeUnits.size());
	int maxUnitId = -1;
	for (const CUnit* u : activeUnits) {
		if (u != nullptr && u->id > maxUnitId)
			maxUnitId = u->id;
	}
	out.unitIdToIdx.assign(static_cast<std::size_t>(maxUnitId + 1), -1);

	const int numAllyTeams = std::min(64, teamHandler.ActiveAllyTeams());

	for (const CUnit* u : activeUnits) {
		if (u == nullptr || u->id < 0)
			continue;

		const std::int32_t idx = static_cast<std::int32_t>(out.units.size());
		out.unitIdToIdx[u->id] = idx;

		UnitSnap us;
		us.id = u->id;
		us.unitDefId = (u->unitDef != nullptr) ? u->unitDef->id : -1;
		us.team = u->team;
		us.allyTeam = u->allyteam;
		us.neutral = u->neutral;
		us.isDead = u->isDead;
		us.noDraw = u->noDraw;
		us.isInVoid = u->IsInVoid();
		us.cloaked = u->isCloaked;
		us.beingBuilt = u->beingBuilt;
		us.crashing = u->IsCrashing();
		us.isStunned = u->IsStunned();
		us.luaDraw = u->luaDraw;
		us.fireState = u->fireState;
		us.moveState = u->moveState;

		us.pos = u->pos;
		us.oldPos = u->preFrameTra.t;
		us.speed = u->speed;
		us.midPos = u->midPos;
		us.relMidPos = u->relMidPos;
		us.aimPos = u->aimPos;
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

		std::uint64_t inLos = 0;
		std::uint64_t inRadar = 0;
		std::uint64_t prevLos = 0;
		for (int at = 0; at < numAllyTeams; ++at) {
			const std::uint8_t st = u->losStatus[at];
			if (st & LOS_INLOS)   inLos |= (1ull << at);
			if (st & LOS_INRADAR) inRadar |= (1ull << at);
			if (st & LOS_PREVLOS) prevLos |= (1ull << at);
		}
		us.inLosMask = inLos;
		us.inRadarMask = inRadar;
		us.prevLosMask = prevLos;

		us.model = u->model;
		us.unitDef = u->unitDef;
		us.paletteIndex = u->paletteIndex;
		us.currentIconIndex = u->currentIconIndex;
		us.iconRadius = u->iconRadius;

		us.pieceOffset = static_cast<std::uint32_t>(out.pieces.size());
		us.pieceCount = static_cast<std::uint32_t>(u->localModel.pieces.size());
		for (const auto& p : u->localModel.pieces) {
			PieceSnap ps;
			ps.modelSpaceMatrix = p.GetModelSpaceMatrix();
			p.GetEmitDirPos(ps.emitPos, ps.emitDir);
			ps.original = p.original;
			ps.scriptVisible = p.GetScriptVisible();
			out.pieces.push_back(ps);
		}

		us.rulesParamOffset = static_cast<std::uint32_t>(out.unitRulesParams.size());
		if (!u->modParams.empty())
			CopyRulesParams(u->modParams, out.unitRulesParams);
		us.rulesParamCount = static_cast<std::uint32_t>(out.unitRulesParams.size()) - us.rulesParamOffset;

		us.weaponOffset = static_cast<std::uint32_t>(out.unitWeapons.size());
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
			out.unitWeapons.push_back(ws);
		}

		out.units.push_back(us);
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
		fs.id = f->id;
		fs.featureDefId = (f->def != nullptr) ? f->def->id : -1;
		fs.team = f->team;
		fs.allyTeam = f->allyteam;
		fs.noDraw = f->noDraw;
		fs.isInVoid = f->IsInVoid();
		fs.noFade = !f->alphaFade;
		fs.drawAlpha = f->drawAlpha;
		fs.pos = f->pos;
		fs.speed = f->speed;
		fs.midPos = f->midPos;
		fs.relMidPos = f->relMidPos;
		fs.frontdir = f->frontdir;
		fs.updir = f->updir;
		fs.rightdir = f->rightdir;
		fs.preFrameTra = f->preFrameTra;
		fs.currTra = Transform{CQuaternion::MakeFrom(f->GetTransformMatrix(true)), f->pos};
		fs.radius = f->radius;
		fs.drawRadius = f->GetDrawRadius();

		std::uint64_t inLos = 0;
		for (int at = 0; at < numAllyTeams; ++at) {
			if (f->IsInLosForAllyTeam(at))
				inLos |= (1ull << at);
		}
		fs.inLosMask = inLos;

		fs.model = f->model;
		fs.featureDef = f->def;
		fs.paletteIndex = f->paletteIndex;

		fs.pieceOffset = static_cast<std::uint32_t>(out.pieces.size());
		fs.pieceCount = static_cast<std::uint32_t>(f->localModel.pieces.size());
		for (const auto& p : f->localModel.pieces) {
			PieceSnap ps;
			ps.modelSpaceMatrix = p.GetModelSpaceMatrix();
			p.GetEmitDirPos(ps.emitPos, ps.emitDir);
			ps.original = p.original;
			ps.scriptVisible = p.GetScriptVisible();
			out.pieces.push_back(ps);
		}

		fs.rulesParamOffset = static_cast<std::uint32_t>(out.featureRulesParams.size());
		if (!f->modParams.empty())
			CopyRulesParams(f->modParams, out.featureRulesParams);
		fs.rulesParamCount = static_cast<std::uint32_t>(out.featureRulesParams.size()) - fs.rulesParamOffset;

		out.features.push_back(fs);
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
			if (const auto* wp = dynamic_cast<const CWeaponProjectile*>(p)) {
				const WeaponDef* wd = wp->GetWeaponDef();
				ps.weaponDefId = (wd != nullptr) ? wd->id : -1;
				ps.intercepted = wp->IsBeingIntercepted();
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
		}

		out.projectiles.push_back(ps);
	}

	// Game rules params
	CopyRulesParams(CSplitLuaHandle::GetGameParams(), out.gameRulesParams);

	// LOS maps
	if (losHandler != nullptr) {
		CaptureLosType(losHandler->los, out.losMap);
		CaptureLosType(losHandler->airLos, out.airLosMap);
	}
}

void SimThreadMain(CGame* gamePtr)
{
	g_isSimThread = true;
	Threading::SetThreadName("SimThread");
	good_fpu_control_registers("SimThread");

	LOG("[SimRenderBridge] Dedicated Sim thread started");

	std::uint64_t lastLockstepSeq = 0;
	while (!g_stopRequested.load(std::memory_order_acquire) && !gu->globalQuit) {
		if (videoCapturing != nullptr && videoCapturing->AllowRecord()) {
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

		const int prevFrame = (gs != nullptr) ? gs->frameNum : -1;
		gamePtr->StepSimThreadOnce();
		const int currFrame = (gs != nullptr) ? gs->frameNum : -1;

		if (currFrame == prevFrame && !(videoCapturing != nullptr && videoCapturing->AllowRecord())) {
			// No sim frame arrived yet; yield briefly without spinning.
			std::this_thread::sleep_for(std::chrono::microseconds(250));
		}
	}

	g_isSimThread = false;
	LOG("[SimRenderBridge] Dedicated Sim thread stopped (published=%llu adopted=%llu overlapped=%llu)",
		static_cast<unsigned long long>(g_publishedSimFrames.load()),
		static_cast<unsigned long long>(g_adoptedRenderFrames.load()),
		static_cast<unsigned long long>(g_overlappedRenderFrames.load()));
}

} // namespace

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
	static const bool envOn = []() {
		const char* v = std::getenv("SPRING_SIM_RENDER_OVERLAP");
		return (v != nullptr && std::string_view(v) == "1");
	}();
	return envOn || (configHandler != nullptr && configHandler->GetBool("SimRenderOverlap"));
#endif
}

bool IsRunning()
{
	return g_running.load(std::memory_order_acquire);
}

bool IsSimThread()
{
	return g_isSimThread;
}

const RenderSnapshot* RenderSnapshotPtr()
{
	return g_renderSnapshot;
}

void StartSimThread(CGame* gamePtr)
{
	if (!IsEnabled() || gamePtr == nullptr || g_running.load())
		return;

	g_stopRequested.store(false, std::memory_order_release);
	g_publishedSimFrames.store(0);
	g_adoptedRenderFrames.store(0);
	g_overlappedRenderFrames.store(0);

	// Capture initial frame snapshot synchronously before the Sim thread begins mutating state.
	{
		std::lock_guard<std::mutex> lock(g_publishMutex);
		g_simWriteIdx = 0;
		g_readyIdx = -1;
		g_renderReadIdx = 1;
		g_spareIdx = 2;
		g_completedRenderFrames = 0;
		g_simFrameEvents.clear();
		for (auto& slot : g_slots)
			slot.events.clear();
		CaptureSnapshot(gamePtr, g_slots[g_renderReadIdx]);
		// Seed render-thread material & piece-LOD tables from any objects configured during GameStart.
		for (const CUnit* u : unitHandler.GetActiveUnits()) {
			const auto* lmd = (u != nullptr) ? u->GetLuaMaterialData() : nullptr;
			if (lmd != nullptr && lmd->Enabled())
				g_unitMaterials[u->id] = *lmd;
			if (u != nullptr) {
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
			if (lmd != nullptr && lmd->Enabled())
				g_featureMaterials[f->id] = *lmd;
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
		g_renderSnapshot = &g_slots[g_renderReadIdx];
	}

	g_running.store(true, std::memory_order_release);
	g_simThread = std::thread(SimThreadMain, gamePtr);
}

void StopSimThread()
{
	if (!g_running.load() && !g_simThread.joinable())
		return;

	g_stopRequested.store(true, std::memory_order_release);
	g_lockstepCv.notify_all();
	if (g_simThread.joinable())
		g_simThread.join();

	g_running.store(false, std::memory_order_release);
	g_renderSnapshot = nullptr;
	g_simFrameEvents.clear();
	for (auto& slot : g_slots)
		slot.events.clear();
	ClearRenderTables();
}

void CaptureAndPublishSimFrame(CGame* gamePtr)
{
	if (!g_running.load(std::memory_order_acquire))
		return;

	RenderSnapshot& dst = g_slots[g_simWriteIdx];
	CaptureSnapshot(gamePtr, dst);

	{
		std::lock_guard<std::mutex> lock(g_publishMutex);
		if (g_readyIdx != -1) {
			// Preserve unconsumed events from the older staging slot in exact chronological order.
			auto& older = g_slots[g_readyIdx].events;
			if (!older.empty()) {
				older.insert(older.end(),
					std::make_move_iterator(g_simFrameEvents.begin()),
					std::make_move_iterator(g_simFrameEvents.end()));
				dst.events = std::move(older);
				older.clear();
			} else {
				dst.events = std::move(g_simFrameEvents);
			}
			std::swap(g_readyIdx, g_simWriteIdx);
		} else {
			dst.events = std::move(g_simFrameEvents);
			g_readyIdx = g_simWriteIdx;
			g_simWriteIdx = g_spareIdx;
			g_spareIdx = -1;
		}
		g_simFrameEvents.clear();
	}

	g_publishedSimFrames.fetch_add(1, std::memory_order_relaxed);
}

void QueueDeferredWasmEvent(std::uint32_t callinOrdinal, const void* query, std::size_t querySize,
	const void* extra, std::size_t extraSize)
{
	DeferredWasmEvent ev;
	ev.callinOrdinal = callinOrdinal;
	ev.isSyncedMessage = false;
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

void QueueDeferredSyncedMessage(std::string_view message)
{
	DeferredWasmEvent ev;
	ev.isSyncedMessage = true;
	ev.extraBytes.resize(message.size());
	if (!message.empty())
		std::memcpy(ev.extraBytes.data(), message.data(), message.size());
	g_simFrameEvents.push_back(std::move(ev));
}

void BeginRenderFrame(bool& gotNewSnapshot, std::vector<DeferredWasmEvent>& outEvents)
{
	gotNewSnapshot = false;
	outEvents.clear();

	if (!g_running.load(std::memory_order_acquire)) {
		g_renderSnapshot = nullptr;
		return;
	}

	{
		std::lock_guard<std::mutex> lock(g_publishMutex);
		if (g_readyIdx != -1) {
			g_spareIdx = g_renderReadIdx;
			g_renderReadIdx = g_readyIdx;
			g_readyIdx = -1;
			outEvents = std::move(g_slots[g_renderReadIdx].events);
			g_slots[g_renderReadIdx].events.clear();
			gotNewSnapshot = true;
			g_adoptedRenderFrames.fetch_add(1, std::memory_order_relaxed);
		} else {
			g_overlappedRenderFrames.fetch_add(1, std::memory_order_relaxed);
		}
	}

	g_renderSnapshot = &g_slots[g_renderReadIdx];
}

void EndRenderFrame()
{
	if (!g_running.load(std::memory_order_acquire))
		return;
	{
		std::lock_guard<std::mutex> lock(g_publishMutex);
		++g_completedRenderFrames;
	}
	g_lockstepCv.notify_one();
}

LuaObjectMaterialData* GetOrCreateUnitMaterial(std::int32_t unitId)
{
	return &g_unitMaterials[unitId];
}

LuaObjectMaterialData* FindUnitMaterial(std::int32_t unitId)
{
	auto it = g_unitMaterials.find(unitId);
	return (it != g_unitMaterials.end()) ? &it->second : nullptr;
}

void EraseUnitMaterial(std::int32_t unitId)
{
	g_unitMaterials.erase(unitId);
}

LuaObjectMaterialData* GetOrCreateFeatureMaterial(std::int32_t featureId)
{
	return &g_featureMaterials[featureId];
}

LuaObjectMaterialData* FindFeatureMaterial(std::int32_t featureId)
{
	auto it = g_featureMaterials.find(featureId);
	return (it != g_featureMaterials.end()) ? &it->second : nullptr;
}

void EraseFeatureMaterial(std::int32_t featureId)
{
	g_featureMaterials.erase(featureId);
}

void SetRenderUnitNoDraw(std::int32_t unitId, bool noDraw) { g_unitNoDraw[unitId] = noDraw; }
bool GetRenderUnitNoDraw(std::int32_t unitId, bool fallback)
{
	auto it = g_unitNoDraw.find(unitId);
	return (it != g_unitNoDraw.end()) ? it->second : fallback;
}

void SetRenderFeatureNoDraw(std::int32_t featureId, bool noDraw) { g_featureNoDraw[featureId] = noDraw; }
bool GetRenderFeatureNoDraw(std::int32_t featureId, bool fallback)
{
	auto it = g_featureNoDraw.find(featureId);
	return (it != g_featureNoDraw.end()) ? it->second : fallback;
}

void SetRenderFeatureFade(std::int32_t featureId, bool allowFade) { g_featureFade[featureId] = allowFade; }
bool GetRenderFeatureFade(std::int32_t featureId, bool fallback)
{
	auto it = g_featureFade.find(featureId);
	return (it != g_featureFade.end()) ? it->second : fallback;
}

void SetRenderProjectileLuaDraw(std::int32_t projId, bool luaDraw) { g_projectileLuaDraw[projId] = luaDraw; }
bool GetRenderProjectileLuaDraw(std::int32_t projId, bool fallback)
{
	auto it = g_projectileLuaDraw.find(projId);
	return (it != g_projectileLuaDraw.end()) ? it->second : fallback;
}

void SetRenderUnitPieceList(std::int32_t unitId, std::uint32_t lodIdx, std::uint32_t pieceIdx, std::uint32_t glListId)
{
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

void OnRenderUnitDestroyed(std::int32_t unitId)
{
	g_unitMaterials.erase(unitId);
	g_unitNoDraw.erase(unitId);
	g_unitPieceLists.erase(unitId);
}

void OnRenderFeatureDestroyed(std::int32_t featureId)
{
	g_featureMaterials.erase(featureId);
	g_featureNoDraw.erase(featureId);
	g_featureFade.erase(featureId);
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
	g_featureNoDraw.clear();
	g_featureFade.clear();
	g_projectileLuaDraw.clear();
	g_unitPieceLists.clear();
	g_featurePieceLists.clear();
}

std::uint64_t GetPublishedSimFrames() { return g_publishedSimFrames.load(std::memory_order_relaxed); }
std::uint64_t GetAdoptedRenderFrames() { return g_adoptedRenderFrames.load(std::memory_order_relaxed); }
std::uint64_t GetOverlappedRenderFrames() { return g_overlappedRenderFrames.load(std::memory_order_relaxed); }

} // namespace SimRenderBridge
