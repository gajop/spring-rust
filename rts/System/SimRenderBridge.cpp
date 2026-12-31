/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <optional>

#include "lib/streflop/streflop_cond.h"
#include "System/SimRenderBridge.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>

#include "Game/Action.h"
#include "Game/Camera.h"
#include "Game/Game.h"
#include "Game/InMapDrawModel.h"
#include "Game/WaitCommandsAI.h"
#include "Game/GameHelper.h"
#include "ExternalAI/SkirmishAIHandler.h"
#include "Game/GlobalUnsynced.h"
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
#include "Rendering/Env/IGroundDecalDrawer.h"
#include "Rendering/Env/NanoParticles/NanoParticleSystem.h"
#include "Rendering/Env/Particles/ProjectileDrawer.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "Rendering/Models/LocalModel.hpp"
#include "Rendering/Models/LocalModelPiece.hpp"
#include "Rendering/Models/IModelParser.h"
#include "Rendering/Models/ModelsLock.h"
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
#include "Sim/Units/CommandAI/BuilderCAI.h"
#include "Sim/Units/CommandAI/FactoryCAI.h"
#include "Sim/Units/CommandAI/MobileCAI.h"
#include "Sim/MoveTypes/HoverAirMoveType.h"
#include "Sim/MoveTypes/MoveDefHandler.h"
#include "Sim/MoveTypes/MoveMath/MoveMath.h"
#include "Sim/MoveTypes/StrafeAirMoveType.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/BuildInfo.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/Weapon.h"
#include "Sim/Weapons/WeaponDef.h"
#include "System/Config/ConfigHandler.h"
#include "System/GlobalConfig.h"
#include "System/LoadSave/LoadSaveHandler.h"
#include "System/Log/FramePrefixer.h"
#include "System/Log/ILog.h"
#include "System/Misc/TracyDefs.h"
#include "System/SimRenderBuildPlacement.h"
#include "Rendering/Env/IWater.h"
#include "System/SimRenderMailbox.h"
#include "System/SimRenderRulesParams.h"
#include "System/SimRenderTiming.h"
#include "System/Sync/FPUCheck.h"
#include "System/Sync/SyncChecker.h"
#include "System/Threading/ThreadPool.h"
#include "System/TimeProfiler.h"
#include "NativeInterface/NativeInterfaceSystem.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"
#include "Rendering/GlobalRendering.h"
#include "System/Threading/SpringThreading.h"

#ifdef RECOIL_SNAPSHOT_CENSUS
#include "System/SimRenderCensus.h"
#endif

CONFIG(bool, SimRenderOverlap).defaultValue(false).description(
	"Run simulation on a dedicated worker and draw from the latest completed snapshot.");

namespace SimRenderBridge {

namespace {

using detail::running;
using detail::isSimThread;
using detail::renderSnapshot;

#ifdef RECOIL_SNAPSHOT_CENSUS
using detail::SnapshotCensus;
SnapshotCensus g_snapshotCensus;

#define CENSUS_ONLY(...) if constexpr (MeasureSnapshot) { __VA_ARGS__; }
#define CENSUS_STAMP(name) [[maybe_unused]] const auto name = MeasureSnapshot ? SnapshotCensus::Clock::now() : SnapshotCensus::Clock::time_point{}
#define CENSUS_NEXT(name) CENSUS_ONLY(census->Next(detail::name))
#define CENSUS_ATTRIBUTE(name, stamp) CENSUS_ONLY(census->Attribute(detail::name, stamp))
#define CENSUS_TEMPLATE template<bool MeasureSnapshot>
#define CENSUS_PARAM , SnapshotCensus* census
#define CENSUS_ARGS <MeasureSnapshot>
#define CENSUS_ARG , census
#define CENSUS_MEASURES MeasureSnapshot
#else
#define CENSUS_ONLY(...)
#define CENSUS_STAMP(name)
#define CENSUS_NEXT(name)
#define CENSUS_ATTRIBUTE(name, stamp)
#define CENSUS_TEMPLATE
#define CENSUS_PARAM
#define CENSUS_ARGS
#define CENSUS_ARG
#define CENSUS_MEASURES false
#endif

thread_local const DeferredWasmEvent* g_replayEvent = nullptr;
thread_local const ProjectileEventSnap* g_replayProjectile = nullptr;
std::atomic<std::uint64_t> g_renderPerspective{0};
std::uint64_t g_seenPerspective = 0;
LocalPerspective g_simPerspective;
std::uint64_t g_nextEventSequence = 0;
#ifdef SIM_RENDER_OVERLAP_CHECKS
std::uint64_t g_nextRenderEventSequence = 0;
#endif
std::atomic<int> g_keyPresses{0};
std::atomic<int> g_mouseClicks{0};
std::atomic<int> g_mousePixels{0};
std::atomic<int> g_commands{0};
std::atomic<int> g_unitCommands{0};
std::atomic<bool> g_terrainRefreshRequested{false};

std::thread g_simThread;
HandoffMutex g_simMutex;
std::condition_variable_any g_simCv;
bool g_stopRequested = false;
std::atomic<bool> g_simThreadFailed{false};
std::exception_ptr g_simError;
std::vector<std::string> g_simulationActions;
struct WaitCommandRequest {
	Command command;
	std::vector<std::pair<int, std::int64_t>> selection;
	std::optional<std::pair<int, std::int64_t>> target;
};
std::vector<WaitCommandRequest> g_waitCommands;
std::optional<std::pair<int, int>> g_pendingParticleLimits;
std::vector<SaveFileData> g_pendingSaves;
std::atomic<bool> g_saveReady{false};
HandoffMutex g_cameraMutex;
float3 g_renderCameraPos;
float3 g_simCameraPos;
std::atomic<float> g_renderDrawTime{0.001f};
std::atomic<float> g_renderGameTime{0.0f};

std::uint64_t g_publishedSnapshots = 0;
std::uint64_t g_completedSteps = 0;

struct WaterExplosion {
	float3 pos;
	float strength;
	float size;
};

struct PlayerTelemetry {
	int playerId;
	float cpuUsage;
	std::uint32_t ping;
};

struct SnapshotEvents {
	std::vector<DeferredWasmEvent> events;
	std::vector<DeferredRenderAction> actions;
	std::vector<UnitSnap> dyingUnits;
	std::vector<FeatureSnap> dyingFeatures;
	std::vector<BuildPlacementReply> buildReplies;
	std::vector<CReadMap::TerrainUpdate> terrain;
	std::vector<WaterExplosion> waterExplosions;
	std::vector<PlayerTelemetry> playerTelemetry;
	std::uint64_t telemetryPublication = 0;
};

std::vector<WaterExplosion> g_simWaterExplosions;

SnapshotMailbox<RenderSnapshot, SnapshotEvents, HandoffMutex> g_snapshotMailbox;

// Accumulated on the Sim thread between publishes.
std::vector<DeferredWasmEvent> g_simFrameEvents;
std::vector<DeferredRenderAction> g_simRenderActions;
std::vector<UnitSnap> g_simDyingUnits;
std::vector<FeatureSnap> g_simDyingFeatures;
std::vector<BuildPlacementReply> g_simBuildReplies;
std::vector<PlayerTelemetry> g_simPlayerTelemetry;
bool g_simStateDirty = false;

using BuildPlacementKey = std::tuple<int, int, int, bool, float, float, float>;
struct BuildPlacementCacheEntry {
	std::shared_ptr<const BuildPlacementReply> reply;
	std::uint64_t pending = 0;
	int requestedFrame = -2;
	unsigned int lastUsed = 0;
};

HandoffMutex g_buildPlacementMutex;
std::optional<MovementOverlayRows> g_requestedMovementRows;
std::optional<MovementOverlayRows> g_pendingMovementRows;
std::vector<float> g_movementOverlaySpeeds;
std::map<BuildPlacementKey, BuildPlacementCacheEntry> g_buildPlacementCache;
std::map<std::uint64_t, BuildPlacementCacheEntry*> g_pendingBuildPlacement;
std::vector<BuildPlacementRequest> g_cursorBuildRequests;
std::vector<BuildPlacementRequest> g_overlayBuildRequests;
std::uint64_t g_nextBuildRequest = 1;

// Sim-thread-owned append-only string intern table for RulesParam names.
// std::deque never invalidates pointers/references on push_back, so string_views
// into g_internedParamKeys stay valid across all snapshot slots until StopSimThread().
std::optional<std::deque<std::string>> g_internedParamKeys;
spring::unordered_map<std::string, std::string_view> g_paramKeyMap;

// Each mailbox slot keeps its existing ranges across publishes. The writer
// owns this index, and the reader only needs the offset/count in the snapshot.
class RulesParamRanges {
public:
	struct SourceStamp {
		std::int64_t lifetime = 0;
		std::uint64_t revision = 0;
		bool operator==(const SourceStamp&) const = default;
	};

	void BeginCapture(std::vector<RulesParamSnap>& rows)
	{
		// Retire abandoned ranges in bulk. In a steady scene the row offsets
		// stay stable, even when an earlier object dies or changes its keys.
		if (rows.size() > usedRows + std::max(usedRows, std::size_t{1024})) {
			rows.clear();
			ranges.clear();
		}
		usedRows = 0;
	}

	std::pair<std::uint32_t, bool> PrepareRows(std::vector<RulesParamSnap>& rows, std::size_t ownerId,
		std::size_t count, std::optional<SourceStamp> source)
	{
		if (count == 0)
			return {0, false};

		if (ownerId >= ranges.size())
			ranges.resize(ownerId + 1);
		auto& range = ranges[ownerId];
		if (count > range.capacity) {
			range.offset = static_cast<std::uint32_t>(rows.size());
			range.capacity = static_cast<std::uint32_t>(count);
			rows.resize(rows.size() + count);
		}
		usedRows += count;
		if (source.has_value() && range.count == count && range.source == *source)
			return {range.offset, false};

		range.count = static_cast<std::uint32_t>(count);
		range.source = source.value_or(SourceStamp{});
		return {range.offset, true};
	}

private:
	struct Range {
		std::uint32_t offset = 0;
		std::uint32_t capacity = 0;
		std::uint32_t count = 0;
		SourceStamp source;
	};
	std::vector<Range> ranges;
	std::size_t usedRows = 0;
};

struct RulesParamLayout {
	RulesParamRanges units;
	RulesParamRanges features;
	RulesParamRanges players;
	RulesParamRanges teams;
};

spring::unordered_map<const RenderSnapshot*, RulesParamLayout> g_rulesParamLayouts;
std::array<std::vector<std::uint64_t>, 2> g_rulesParamRevisions;

std::uint64_t RulesParamRevision(RulesParamObject kind, std::size_t id)
{
	const auto& revisions = g_rulesParamRevisions[static_cast<std::size_t>(kind)];
	return (id < revisions.size()) ? revisions[id] : 0;
}

// Render-thread-only tables (never touched by Sim thread).
// Hot per-frame tables use dense ID-indexed vectors (O(1) array load, zero hashing) for
// typical engine IDs (< kDenseLimit), falling back to an overflow map for out-of-range IDs.
static constexpr std::int32_t kDenseLimit = 262144;

template<typename T>
struct DensePtrTable {
	std::vector<std::unique_ptr<T>> dense;
	spring::unordered_map<std::int32_t, std::unique_ptr<T>> overflow;

	std::unique_ptr<T>& operator[](std::int32_t id) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx >= dense.size())
				dense.resize(idx + 1);
			return dense[idx];
		}
		return overflow[id];
	}
	T* Find(std::int32_t id) const {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			return (idx < dense.size()) ? dense[idx].get() : nullptr;
		}
		if (overflow.empty())
			return nullptr;
		auto it = overflow.find(id);
		return (it != overflow.end()) ? it->second.get() : nullptr;
	}
	void Erase(std::int32_t id) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx < dense.size())
				dense[idx].reset();
		} else if (!overflow.empty()) {
			overflow.erase(id);
		}
	}
	void Clear() {
		dense.clear();
		dense.shrink_to_fit();
		overflow.clear();
	}
};

struct DensePieceLists {
	using Lods = std::vector<std::vector<std::uint32_t>>;
	std::vector<Lods> dense;
	spring::unordered_map<std::int32_t, Lods> overflow;

	Lods& GetOrCreate(std::int32_t id) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx >= dense.size())
				dense.resize(idx + 1);
			return dense[idx];
		}
		return overflow[id];
	}
	const std::vector<std::uint32_t>* FindLod(std::int32_t id, std::uint32_t lodIdx) const {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx >= dense.size() || lodIdx >= dense[idx].size())
				return nullptr;
			const auto& pieces = dense[idx][lodIdx];
			return pieces.empty() ? nullptr : &pieces;
		}
		if (overflow.empty())
			return nullptr;
		auto it = overflow.find(id);
		if (it == overflow.end() || lodIdx >= it->second.size())
			return nullptr;
		const auto& pieces = it->second[lodIdx];
		return pieces.empty() ? nullptr : &pieces;
	}
	void Erase(std::int32_t id) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx < dense.size())
				dense[idx].clear();
		} else if (!overflow.empty()) {
			overflow.erase(id);
		}
	}
	void Clear() {
		dense.clear();
		dense.shrink_to_fit();
		overflow.clear();
	}
};

struct DenseBoolTable {
	std::vector<std::uint8_t> dense; // 0 = unset, 1 = false, 2 = true
	spring::unordered_map<std::int32_t, bool> overflow;

	void Set(std::int32_t id, bool val) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx >= dense.size())
				dense.resize(idx + 1, 0);
			dense[idx] = val ? 2 : 1;
		} else {
			overflow[id] = val;
		}
	}
	bool Get(std::int32_t id, bool fallback) const {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx < dense.size() && dense[idx] != 0)
				return dense[idx] == 2;
			return fallback;
		}
		if (overflow.empty())
			return fallback;
		auto it = overflow.find(id);
		return (it != overflow.end()) ? it->second : fallback;
	}
	void Erase(std::int32_t id) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx < dense.size())
				dense[idx] = 0;
		} else if (!overflow.empty()) {
			overflow.erase(id);
		}
	}
	void Clear() {
		dense.clear();
		dense.shrink_to_fit();
		overflow.clear();
	}
};

struct DenseFloatTable {
	struct Slot { float value = 0.0f; bool set = false; };
	std::vector<Slot> dense;
	spring::unordered_map<std::int32_t, float> overflow;

	void Set(std::int32_t id, float val) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx >= dense.size())
				dense.resize(idx + 1);
			dense[idx] = {val, true};
		} else {
			overflow[id] = val;
		}
	}
	float Get(std::int32_t id, float fallback) const {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx < dense.size() && dense[idx].set)
				return dense[idx].value;
			return fallback;
		}
		if (overflow.empty())
			return fallback;
		auto it = overflow.find(id);
		return (it != overflow.end()) ? it->second : fallback;
	}
	void Erase(std::int32_t id) {
		if (id >= 0 && id < kDenseLimit) {
			const auto idx = static_cast<std::size_t>(id);
			if (idx < dense.size())
				dense[idx].set = false;
		} else if (!overflow.empty()) {
			overflow.erase(id);
		}
	}
	void Clear() {
		dense.clear();
		dense.shrink_to_fit();
		overflow.clear();
	}
};

DensePtrTable<LuaObjectMaterialData> g_unitMaterials;
DensePtrTable<LuaObjectMaterialData> g_featureMaterials;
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
spring::unordered_map<int, std::string> g_unitDefIcons;
spring::unordered_map<std::int32_t, std::uint16_t> g_unitPaletteIndex;
spring::unordered_map<std::int32_t, bool> g_featureNoDraw;
spring::unordered_map<std::int32_t, bool> g_featureNoSelect;
spring::unordered_map<std::int32_t, bool> g_featureLuaDraw;
spring::unordered_map<std::int32_t, std::uint32_t> g_featureEngineDrawMask;
spring::unordered_map<std::int32_t, bool> g_featureAlwaysUpdateMat;
spring::unordered_map<int, CMatrix44f> g_featureTransforms;
spring::unordered_map<int, CMatrix44f> g_dyingFeatureTransforms;
DenseBoolTable g_featureFade;
DenseFloatTable g_featureMinPixels;
spring::unordered_map<std::int32_t, std::uint16_t> g_featurePaletteIndex;
spring::unordered_map<std::int32_t, bool> g_projectileLuaDraw;
// [objId] -> [lodIdx][pieceIdx] -> GL display list ID or LocalModelPiece::HIDE_LOD_GEOMETRY
DensePieceLists g_unitPieceLists;
DensePieceLists g_featurePieceLists;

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

void AssignRulesParam(RulesParamSnap& snap, const std::string& name, const LuaRulesParams::Param& param)
{
	if (snap.name.data() == nullptr || snap.name != name)
		snap.name = InternParamKey(name);
	snap.los = param.los;
	if (const auto* s = std::get_if<std::string>(&param.value)) {
		snap.kind = 2;
		snap.numVal = 0.0f;
		snap.boolVal = false;
		if (snap.strVal != *s)
			snap.strVal = *s;
		return;
	}

	if (snap.kind == 2)
		snap.strVal = std::string{};
	if (const auto* b = std::get_if<bool>(&param.value)) {
		snap.kind = 1;
		snap.numVal = 0.0f;
		snap.boolVal = *b;
	} else {
		snap.kind = 0;
		const auto* f = std::get_if<float>(&param.value);
		snap.numVal = (f != nullptr) ? *f : 0.0f;
		snap.boolVal = false;
	}
}

void CopyRulesParams(const LuaRulesParams::Params& src, std::vector<RulesParamSnap>& dst)
{
	for (const auto& [name, param] : src)
		AssignRulesParam(dst.emplace_back(), name, param);
}

bool SameRulesParam(const RulesParamSnap& snap, const std::string& name, const LuaRulesParams::Param& param)
{
	if (snap.name.data() == nullptr || snap.name != name || snap.los != param.los)
		return false;

	if (const auto* f = std::get_if<float>(&param.value))
		return snap.kind == 0 && std::bit_cast<std::uint32_t>(snap.numVal) == std::bit_cast<std::uint32_t>(*f);
	if (const auto* b = std::get_if<bool>(&param.value))
		return snap.kind == 1 && snap.boolVal == *b;
	if (const auto* s = std::get_if<std::string>(&param.value))
		return snap.kind == 2 && snap.strVal == *s;
	return snap.kind == 0 && snap.numVal == 0.0f;
}

template<bool CountWrites>
std::size_t UpdateRulesParams(const LuaRulesParams::Params& src, std::span<RulesParamSnap> rows)
{
	std::size_t written = 0;
	std::size_t index = 0;
	for (const auto& [name, param] : src) {
		auto& row = rows[index++];
		if (SameRulesParam(row, name, param))
			continue;
		AssignRulesParam(row, name, param);
		if constexpr (CountWrites) {
			written += sizeof(row);
			if (row.kind == 2)
				written += row.strVal.size() + 1;
		}
	}
	return written;
}

template<bool CountWrites, typename Snap>
std::size_t CaptureRulesParams(const LuaRulesParams::Params& src, std::vector<RulesParamSnap>& rows,
	RulesParamRanges& ranges, std::size_t ownerId, Snap& snap, std::optional<RulesParamRanges::SourceStamp> stamp = {})
{
	const auto [offset, needsUpdate] = ranges.PrepareRows(rows, ownerId, src.size(), stamp);
	snap.rulesParamOffset = offset;
	snap.rulesParamCount = static_cast<std::uint32_t>(src.size());
	if (!needsUpdate)
		return 0;
	return UpdateRulesParams<CountWrites>(src, std::span(rows).subspan(snap.rulesParamOffset, snap.rulesParamCount));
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
	if (const int drawn = losHandler->drawnFor; drawn >= 0 && drawn < int(n))
		src.Hidden(drawn, dst.hidden);
}

template <typename Object, typename Snap>
void SizePieceSnapshot(const Object& object, Snap& snap, std::size_t& pieces, std::size_t& volumes)
{
	snap.pieceOffset = pieces;
	snap.pieceCount = object.localModel.pieces.size();
	snap.pieceVolumeOffset = volumes;
	pieces += snap.pieceCount;
	if (object.collisionVolume.DefaultToPieceTree() || object.selectionVolume.DefaultToPieceTree())
		volumes += snap.pieceCount;
}

template <typename Object, typename Snap>
float CapturePieces(const Object& object, const Snap& snap, std::span<PieceSnap> pieces,
	std::span<CollisionVolume> volumes)
{
	const auto& volume = snap.collisionVolume;
	float reach = std::max(snap.drawRadius,
		snap.relMidPos.Length() + volume.GetOffsets().Length() + volume.GetBoundingRadius());
	const bool captureVolumes = volume.DefaultToPieceTree() || snap.selectionVolume.DefaultToPieceTree();
	for (std::size_t i = 0; i < snap.pieceCount; ++i) {
		const auto& piece = object.localModel.pieces[i];
		auto& dst = pieces[snap.pieceOffset + i];
		dst.currentTransform = piece.GetModelSpaceTransform();
		dst.previousTransform = piece.GetEffectivePrevModelSpaceTransform();
		dst.original = piece.original;
		dst.scriptVisible = piece.GetScriptVisible();

		if (captureVolumes) {
			const auto& pieceVolume = *piece.GetCollisionVolume();
			volumes[snap.pieceVolumeOffset + i] = pieceVolume;
			if (!pieceVolume.IgnoreHits()) {
				const float pieceReach = (piece.GetModelSpaceMatrix() * pieceVolume.GetOffsets()).Length() + pieceVolume.GetBoundingRadius();
				reach = std::max(reach, pieceReach);
			}
		}
	}
	return reach;
}

void CaptureUnitSnap(const CUnit* u, int numAllyTeams, UnitSnap& us)
{
	us.id = u->id;
	us.lifetime = u->GetSyncID();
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
	us.speedMagnitude = u->speed.w;
	us.midPos = u->midPos;
	us.relMidPos = u->relMidPos;
	us.modelMidOffset = u->GetObjectSpaceVec(WORLD_TO_OBJECT_SPACE * u->localModel.GetRelMidPos());
	us.aimPos = u->aimPos;
	us.posErrorVector = u->posErrorVector;
	us.frontdir = u->frontdir;
	us.updir = u->updir;
	us.rightdir = u->rightdir;
	us.preFrameTra = u->preFrameTra;
	us.drawTransform = u->GetTransformMatrix(true);
	us.currTra = Transform::FromMatrix(us.drawTransform);

	us.radius = u->radius;
	us.drawRadius = u->GetDrawRadius();
	us.height = u->height;
	us.mass = u->mass;
	us.footprint = {u->xsize, u->zsize};
	us.moveFootprint = u->moveDef == nullptr ? us.footprint : int2{u->moveDef->xsize, u->moveDef->zsize};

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
	us.isInWater = u->IsInWater();
	us.isUnderWater = u->IsUnderWater();
	us.moveClass = u->moveDef != nullptr ? int(u->moveDef->speedModClass) : -1;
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
}

void CaptureWeapons(const CUnit* u, std::span<WeaponSnap> weapons)
{
	for (std::size_t i = 0; i < u->weapons.size(); ++i) {
		const auto* w = u->weapons[i];
		WeaponSnap ws;
		if (w != nullptr) {
			const auto* definition = w->weaponDef;
			if (w->range > 300.0f && definition->interceptor) {
				ws.interceptionCoverage = definition->coverageRange;
				ws.interceptorAvailable = w->numStockpiled || !definition->stockpile;
			}
			const SWeaponTarget& tgt = w->GetCurrentTarget();
			ws.targetPos = w->GetCurrentTargetPos();
			ws.aimFromPos = w->aimFromPos;
			ws.weaponMuzzlePos = w->weaponMuzzlePos;
			ws.weaponDir = w->GetPointingDir();
			switch (tgt.type) {
				case Target_Pos:
					ws.targetType = 2;
					break;
				case Target_Unit:
					ws.targetType = 1;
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
		weapons[i] = ws;
	}
}

void CaptureUnitCommands(const CUnit* u, RenderSnapshot& out, UnitSnap& us)
{
	us.commandOffset = static_cast<std::uint32_t>(out.unitCommands.size());
	if (u->commandAI != nullptr && !u->commandAI->commandQue.empty())
		CopyCommandQueue(u->commandAI->commandQue, out.unitCommands, out.unitCommandParams);
	if (const auto* builder = dynamic_cast<const CBuilderCAI*>(u->commandAI)) {
		unsigned int tag;
		if (builder->GetCurrentBuildCommandTag(tag))
			us.activeBuildCommandTag = tag;
	}
	us.commandCount = static_cast<std::uint32_t>(out.unitCommands.size()) - us.commandOffset;

	us.factoryCmdOffset = static_cast<std::uint32_t>(out.unitCommands.size());
	us.buildQueueOffset = static_cast<std::uint32_t>(out.factoryBuildQueues.size());
	if (us.isFactory && u->commandAI != nullptr) {
		if (const auto* factoryCAI = dynamic_cast<const CFactoryCAI*>(u->commandAI)) {
			if (!factoryCAI->newUnitCommands.empty())
				CopyCommandQueue(factoryCAI->newUnitCommands, out.unitCommands, out.unitCommandParams);
			for (const auto& [negDefId, numOrdered] : factoryCAI->buildOptions) {
				out.factoryBuildQueues.push_back({-negDefId, static_cast<std::uint32_t>(numOrdered)});
			}
		}
	}
	us.factoryCmdCount = static_cast<std::uint32_t>(out.unitCommands.size()) - us.factoryCmdOffset;
	us.buildQueueCount = static_cast<std::uint32_t>(out.factoryBuildQueues.size()) - us.buildQueueOffset;
}

void CaptureFeatureSnap(const CFeature* f, int numAllyTeams, FeatureSnap& fs)
{
	fs.id = f->id;
	fs.lifetime = f->GetSyncID();
	fs.featureDefId = (f->def != nullptr) ? f->def->id : -1;
	fs.team = f->team;
	fs.allyTeam = f->allyteam;
	fs.noDraw = f->noDraw;
	fs.isInVoid = f->IsInVoid();
	fs.noFade = !f->alphaFade;
	fs.minDrawPixels = f->minDrawPixels;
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
	fs.speedMagnitude = f->speed.w;
	fs.midPos = f->midPos;
	fs.relMidPos = f->relMidPos;
	fs.modelMidOffset = f->GetObjectSpaceVec(WORLD_TO_OBJECT_SPACE * f->localModel.GetRelMidPos());
	fs.frontdir = f->frontdir;
	fs.updir = f->updir;
	fs.rightdir = f->rightdir;
	fs.preFrameTra = f->preFrameTra;
	fs.drawTransform = f->GetTransformMatrix(true);
	fs.currTra = Transform::FromMatrix(fs.drawTransform);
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
	fs.isInWater = f->IsInWater();
	fs.featureDef = f->def;
	fs.selectionVolume = f->selectionVolume;
	fs.collisionVolume = f->collisionVolume;
	fs.alwaysUpdateMat = f->alwaysUpdateMat;
	fs.engineDrawMask = f->engineDrawMask;
	fs.luaDraw = f->luaDraw;
	fs.paletteIndex = f->paletteIndex;
	fs.drawPos = f->pos;
	fs.drawMidPos = f->midPos;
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
	ps.alwaysVisible = p->alwaysVisible;
	ps.useAirLos = p->useAirLos;
	ps.ended = p->deleteMe;
	ps.drawRadius = p->GetDrawRadius();
	ps.pos = p->pos;
	ps.oldPos = p->preFrameTra.t; // where the drawer interpolates from (CProjectile::GetDrawPos)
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

CENSUS_TEMPLATE
void CaptureObjects(RenderSnapshot& out, int numAllyTeams, RulesParamLayout& rulesLayout CENSUS_PARAM)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// Establish the snapshot's order and offsets before dispatching. A job
	// only reads its own live objects and writes its own slices of the slot.
	static thread_local std::vector<const CUnit*> units;
	static thread_local std::vector<const CFeature*> features;
	static thread_local std::vector<float> collisionReach;
	units.clear();
	features.clear();
	std::size_t pieceCount = 0;
	std::size_t volumeCount = 0;
	std::size_t weaponCount = 0;

	const auto& activeUnits = unitHandler.GetActiveUnits();
	out.units.reserve(activeUnits.size());
	int maxUnitId = -1;
	for (const CUnit* unit : activeUnits) {
		if (unit == nullptr || unit->id < 0)
			continue;
		units.push_back(unit);
		auto& snap = out.units.emplace_back();
		SizePieceSnapshot(*unit, snap, pieceCount, volumeCount);
		snap.weaponOffset = weaponCount;
		snap.weaponCount = unit->weapons.size();
		weaponCount += snap.weaponCount;
		maxUnitId = std::max(maxUnitId, unit->id);
	}

	const auto& activeFeatureIds = featureHandler.GetActiveFeatureIDs();
	out.features.reserve(activeFeatureIds.size());
	int maxFeatureId = -1;
	for (int id : activeFeatureIds) {
		const CFeature* feature = featureHandler.GetFeature(id);
		if (feature == nullptr || feature->id < 0)
			continue;
		features.push_back(feature);
		SizePieceSnapshot(*feature, out.features.emplace_back(), pieceCount, volumeCount);
		maxFeatureId = std::max(maxFeatureId, feature->id);
		if (feature->def->geoThermal)
			out.geothermalSpots.push_back({feature->pos, feature->radius});
	}

	out.unitIdToIdx.assign(maxUnitId + 1, -1);
	out.featureIdToIdx.assign(maxFeatureId + 1, -1);
	out.pieces.resize(pieceCount);
	out.pieceVolumes.resize(volumeCount);
	out.unitWeapons.resize(weaponCount);
	const int unitCount = units.size();
	const int objectCount = unitCount + features.size();
	collisionReach.resize(objectCount);
	CENSUS_ONLY(census->gather.resize(objectCount));
	CENSUS_STAMP(gatherStart);
	for_mt_chunk(0, objectCount, [&, &unitSources = units, &featureSources = features, &reaches = collisionReach](int i) {
		CENSUS_STAMP(objectStart);
		if (i < unitCount) {
			const CUnit* unit = unitSources[i];
			auto& snap = out.units[i];
			CaptureUnitSnap(unit, numAllyTeams, snap);
			CENSUS_STAMP(pieceStart);
			reaches[i] = CapturePieces(*unit, snap, out.pieces, out.pieceVolumes);
			CENSUS_STAMP(weaponStart);
			CaptureWeapons(unit, std::span(out.unitWeapons).subspan(snap.weaponOffset, snap.weaponCount));
			out.unitIdToIdx[snap.id] = i;
			CENSUS_ONLY(census->gather[i] = {pieceStart - objectStart, weaponStart - pieceStart, SnapshotCensus::Clock::now() - weaponStart});
		} else {
			const int index = i - unitCount;
			const CFeature* feature = featureSources[index];
			auto& snap = out.features[index];
			CaptureFeatureSnap(feature, numAllyTeams, snap);
			CENSUS_STAMP(pieceStart);
			reaches[i] = CapturePieces(*feature, snap, out.pieces, out.pieceVolumes);
			out.featureIdToIdx[snap.id] = index;
			CENSUS_ONLY(census->gather[i] = {pieceStart - objectStart, SnapshotCensus::Clock::now() - pieceStart, {}});
		}
	}, 64);
	CENSUS_ONLY(census->AttributeGather(unitCount, SnapshotCensus::Clock::now() - gatherStart));
	if (!collisionReach.empty())
		out.collisionReach = *std::max_element(collisionReach.begin(), collisionReach.end());

	// Rules-param name interning and command description deduplication share
	// state across objects, so retain their single ordered pass.
	CENSUS_NEXT(Commands);
	static thread_local spring::unordered_map<const SCommandDescription*, std::uint32_t> descriptionIndices;
	struct CommandList {
		const std::vector<const SCommandDescription*>* source = nullptr;
		std::uint32_t offset = 0;
	};
	static thread_local std::vector<CommandList> commandLists;
	descriptionIndices.clear();
	commandLists.assign(out.unitDefCosts.size(), {});
	for (std::size_t i = 0; i < units.size(); ++i) {
		const CUnit* unit = units[i];
		auto& snap = out.units[i];
		CENSUS_STAMP(rulesStart);
		const RulesParamRanges::SourceStamp stamp{snap.lifetime, RulesParamRevision(RulesParamObject::Unit, snap.id)};
		[[maybe_unused]] const auto written = CaptureRulesParams<CENSUS_MEASURES>(
			unit->modParams, out.unitRulesParams, rulesLayout.units, snap.id, snap, stamp);
		CENSUS_ATTRIBUTE(Rules, rulesStart);
		CENSUS_ONLY(census->rulesBytes += written);
		CaptureUnitCommands(unit, out, snap);
		if (const auto* ai = unit->commandAI; ai != nullptr) {
			snap.commandPage = ai->lastSelectedCommandPage;
			const auto& descriptions = ai->GetPossibleCommands();
			snap.commandDescCount = descriptions.size();
			auto* cached = snap.unitDefId >= 0 && static_cast<std::size_t>(snap.unitDefId) < commandLists.size()
				? &commandLists[snap.unitDefId] : nullptr;
			if (cached != nullptr && cached->source != nullptr && *cached->source == descriptions) {
				snap.commandDescOffset = cached->offset;
				continue;
			}
			snap.commandDescOffset = out.unitCommandDescIndices.size();
			if (cached != nullptr)
				*cached = {&descriptions, snap.commandDescOffset};
			for (const auto* description : descriptions) {
				const auto [it, added] = descriptionIndices.emplace(description, out.commandDescriptions.size());
				if (added)
					out.commandDescriptions.push_back(*description);
				out.unitCommandDescIndices.push_back(it->second);
			}
		}
	}
	CENSUS_NEXT(Rules);
	for (std::size_t i = 0; i < features.size(); ++i) {
		auto& snap = out.features[i];
		const RulesParamRanges::SourceStamp stamp{snap.lifetime, RulesParamRevision(RulesParamObject::Feature, snap.id)};
		[[maybe_unused]] const auto written = CaptureRulesParams<CENSUS_MEASURES>(
			features[i]->modParams, out.featureRulesParams, rulesLayout.features, snap.id, snap, stamp);
		CENSUS_ONLY(census->rulesBytes += written);
	}

	CENSUS_NEXT(Quads);
	for (const int quad : out.occupiedUnitQuads)
		out.unitQuadRanges[quad] = {};
	out.occupiedUnitQuads.clear();
	out.unitQuadRanges.resize(static_cast<std::size_t>(out.quadStride) * quadField.GetNumQuadsZ());
	for (const CUnit* unit : units) {
		for (const int quad : unit->quads) {
			auto& count = out.unitQuadRanges[quad].second;
			if (count == 0) {
				count = 1; // Marked occupied until the exact count is written below.
				out.occupiedUnitQuads.push_back(quad);
			}
		}
	}
	// Preserve the simulation's traversal order within each occupied quad.
	for (const int quad : out.occupiedUnitQuads) {
		const auto offset = static_cast<std::uint32_t>(out.quadUnitIndices.size());
		for (const auto* unit : quadField.GetQuad(quad).units) {
			if (unit->id < 0 || unit->id > maxUnitId)
				continue;
			const auto index = out.unitIdToIdx[unit->id];
			if (index >= 0)
				out.quadUnitIndices.push_back(index);
		}
		out.unitQuadRanges[quad] = {offset, static_cast<std::uint32_t>(out.quadUnitIndices.size() - offset)};
	}
}

CENSUS_TEMPLATE
void CaptureSnapshotImpl(CGame* gamePtr, RenderSnapshot& out CENSUS_PARAM)
{
	RECOIL_DETAILED_TRACY_ZONE;

	CENSUS_ONLY(census->Start());
	out.frameNum = (gs != nullptr) ? gs->frameNum : 0;
	out.paused = (gs != nullptr) ? gs->paused : false;
	out.gameOver = (gamePtr != nullptr) ? gamePtr->IsGameOver() : false;
	CENSUS_NEXT(MapDraw);
	out.mapDraw = inMapDrawerModel->CaptureDrawData();
	CENSUS_NEXT(WaitCommands);
	waitCommandsAI.CaptureDrawData(out);
	CENSUS_NEXT(Header);
	out.minHeight = readMap->GetCurrMinHeight();
	out.maxHeight = readMap->GetCurrMaxHeight();
	CENSUS_NEXT(Nano);
	const auto nanoGeneration = NanoParticles::system.GetGeneration();
	const bool wroteNano = out.nanoParticleGeneration != nanoGeneration;
	if (wroteNano) {
		const auto& particles = NanoParticles::system.GetParticles();
		out.nanoParticles.assign(particles.begin(), particles.end());
		out.nanoParticleGeneration = nanoGeneration;
	}
	CENSUS_NEXT(Header);
#ifdef SYNCCHECK
	out.prevFrameChecksum = CSyncChecker::GetPrevChecksum();
#endif
	out.cheatEnabled = gs->cheatEnabled;
	out.godMode = gs->godMode;
	out.editDefsEnabled = gs->editDefsEnabled;
	out.noCost = unitDefHandler->GetNoCost();
	CENSUS_NEXT(DefCosts);
	const auto& defs = unitDefHandler->GetUnitDefsVec();
	out.unitDefCosts.resize(defs.size());
	for (std::size_t i = 0; i < defs.size(); ++i) {
		const auto& def = defs[i];
		out.unitDefCosts[i] = {def.cost.metal, def.cost.energy, def.buildTime, def.upkeep.metal, def.upkeep.energy};
	}
	CENSUS_NEXT(Header);
	out.noHelperAIs = gs->noHelperAIs;
	out.tidal = envResHandler.GetCurrentTidalStrength();
	out.wind = envResHandler.GetCurrentWindVec();
	out.windStrength = envResHandler.GetCurrentWindStrength();
	out.speedFactor = (gs != nullptr) ? gs->speedFactor : 1.0f;
	out.wantedSpeedFactor = (gs != nullptr) ? gs->wantedSpeedFactor : 1.0f;
	out.simTime = (gamePtr != nullptr) ? gamePtr->lastFrameTime : spring_gettime();

	const int numAlliances = teamHandler.ActiveAllyTeams();
	CENSUS_NEXT(Alliances);
	out.alliances.resize(numAlliances);
	for (int allyTeam = 0; allyTeam < numAlliances; ++allyTeam)
		out.alliances[allyTeam] = teamHandler.GetAllyTeam(allyTeam).allies;

	CENSUS_NEXT(Header);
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
	out.quadUnitIndices.clear();
	out.unitCommands.clear();
	out.commandDescriptions.clear();
	out.unitCommandDescIndices.clear();
	out.unitCommandParams.clear();
	out.factoryBuildQueues.clear();
	out.features.clear();
	out.geothermalSpots.clear();
	out.projectiles.clear();
	out.ClearLazyIndices();

	CENSUS_NEXT(Rules);
	auto& rulesLayout = g_rulesParamLayouts[&out];
	rulesLayout.units.BeginCapture(out.unitRulesParams);
	rulesLayout.features.BeginCapture(out.featureRulesParams);
	rulesLayout.teams.BeginCapture(out.teamRulesParams);
	rulesLayout.players.BeginCapture(out.playerRulesParams);

	CENSUS_NEXT(ObjectLayout);
	CaptureObjects CENSUS_ARGS(out, numAlliances, rulesLayout CENSUS_ARG);

	// Teams
	CENSUS_NEXT(Teams);
	const int numTeams = teamHandler.ActiveTeams();
	out.teams.resize(static_cast<std::size_t>(numTeams));
	for (int t = 0; t < numTeams; ++t) {
		const CTeam* team = teamHandler.Team(t);
		TeamSnap& ts = out.teams[t];
		ts.teamId = t;
		if (team != nullptr) {
			std::copy_n(team->color, ts.color.size(), ts.color.begin());
			std::copy_n(team->origColor, ts.origColor.size(), ts.origColor.begin());
			ts.allyTeam = teamHandler.AllyTeam(t);
			ts.isDead = team->isDead;
			ts.gaia = team->gaia;
			ts.hasAI = skirmishAIHandler.HasSkirmishAIsInTeam(t);
			ts.hasLeader = team->HasLeader();
			ts.leader = team->GetLeader();
			CENSUS_STAMP(textStart);
			ts.side = team->GetSideName();
			ts.controllerName = team->GetControllerName();
			ts.options.assign(team->GetAllValues().begin(), team->GetAllValues().end());
			ts.luaAI.clear();
			for (const auto id : skirmishAIHandler.GetSkirmishAIsInTeam(t)) {
				const auto* ai = skirmishAIHandler.GetSkirmishAI(id);
				if (ai != nullptr && ai->isLuaAI) {
					ts.luaAI = ai->shortName;
					break;
				}
			}
			CENSUS_ATTRIBUTE(TeamText, textStart);
			ts.metal = team->res.metal;
			ts.metalStorage = team->resStorage.metal;
			ts.metalPull = team->resPrevPull.metal;
			ts.metalIncome = team->resPrevIncome.metal;
			ts.metalExpense = team->resPrevExpense.metal;
			ts.metalShare = team->resShare.metal;
			ts.metalSent = team->resSent.metal;
			ts.energy = team->res.energy;
			ts.energyStorage = team->resStorage.energy;
			ts.energyPull = team->resPrevPull.energy;
			ts.energyIncome = team->resPrevIncome.energy;
			ts.energyExpense = team->resPrevExpense.energy;
			ts.energyShare = team->resShare.energy;
			ts.energySent = team->resSent.energy;
			ts.unitCount = static_cast<std::uint32_t>(unitHandler.GetUnitsByTeam(t).size());
			ts.maxUnits = team->GetMaxUnits();
			CENSUS_STAMP(rulesStart);
			[[maybe_unused]] const auto written = CaptureRulesParams<CENSUS_MEASURES>(
				team->modParams, out.teamRulesParams, rulesLayout.teams, t, ts);
			CENSUS_ATTRIBUTE(Rules, rulesStart);
			CENSUS_ONLY(census->rulesBytes += written);
			ts.currentStats = team->GetCurrentStats();
			if (out.gameOver)
				ts.finalStats = team->statHistory;
			ts.startPos = team->GetStartPos();
			ts.hasValidStartPos = team->HasValidStartPos();
		}
	}

	// Players
	CENSUS_NEXT(Players);
	const int numPlayers = playerHandler.ActivePlayers();
	out.directControlWeapons.clear();
	out.directControlUsesHeading = false;
	out.players.resize(static_cast<std::size_t>(numPlayers));
	for (int p = 0; p < numPlayers; ++p) {
		const CPlayer* player = playerHandler.Player(p);
		PlayerSnap& ps = out.players[p];
		ps.playerId = p;
		if (player != nullptr) {
			CENSUS_STAMP(textStart);
			ps.name = player->name;
			ps.country = player->countryCode;
			ps.options.assign(player->GetAllValues().begin(), player->GetAllValues().end());
			CENSUS_ATTRIBUTE(PlayerText, textStart);
			ps.cpuUsage = player->cpuUsage;
			ps.ping = player->ping;
			ps.rank = player->rank;
			ps.desynced = player->desynced;
			ps.isFromDemo = player->isFromDemo;
			ps.hasSkirmishAIsInTeam = skirmishAIHandler.HasSkirmishAIsInTeam(player->team);
			ps.team = player->team;
			ps.active = player->active;
			ps.spectator = player->spectator;
			ps.currentStats = player->currentStats;
			ps.controlledTeams.reset();
			for (int team = 0; team < teamHandler.ActiveTeams(); ++team)
				ps.controlledTeams[team] = player->CanControlTeam(team);
			const CUnit* ctrl = player->fpsController.GetControllee();
			ps.controlledUnitId = (ctrl != nullptr) ? ctrl->id : -1;
			ps.directControlCameraPos = ctrl != nullptr ? player->fpsController.oldDCpos : ZeroVector;
			ps.directControlFreeFire = player->fpsController.mouse2;
			ps.directControlTargetDistance = player->fpsController.targetDist;
			if (p == gu->myPlayerNum && ctrl != nullptr) {
				out.directControlUsesHeading = ctrl->moveType->UseHeading();
				for (const auto* weapon : ctrl->weapons) {
					auto& state = out.directControlWeapons.emplace_back();
					if (weapon == nullptr)
						continue;
					state = {weapon->weaponDef, weapon->aimFromPos, weapon->wantedDir, weapon->range,
						weapon->reloadTime / ctrl->reloadSpeed, weapon->buildPercent, weapon->reloadStatus,
						weapon->numStockpiled, weapon->numStockpileQued, weapon->angleGood, weapon->onlyForward};
				}
			}
			CENSUS_STAMP(rulesStart);
			[[maybe_unused]] const auto written = CaptureRulesParams<CENSUS_MEASURES>(
				player->modParams, out.playerRulesParams, rulesLayout.players, p, ps);
			CENSUS_ATTRIBUTE(Rules, rulesStart);
			CENSUS_ONLY(census->rulesBytes += written);
		}
	}

	CENSUS_NEXT(Ghosts);
	CUnitDrawer::CaptureGhostState(out);
	CENSUS_NEXT(Decals);
	out.groundDecals = groundDecals->CaptureDrawState();
	CENSUS_NEXT(ProjectileDraw);
	projectileDrawer->CaptureDrawState(out);

	// Synced Projectiles
	CENSUS_NEXT(Projectiles);
	// Fix the row order first; each job then writes its own rows and ID slots.
	static thread_local std::vector<const CProjectile*> syncedProjectiles;
	syncedProjectiles.clear();
	int maxProjId = -1;
	for (const CProjectile* p : projectileHandler.GetActiveProjectiles(true)) {
		if (p == nullptr || p->id < 0)
			continue;
		syncedProjectiles.push_back(p);
		maxProjId = std::max(maxProjId, p->id);
	}
	out.projIdToIdx.assign(static_cast<std::size_t>(maxProjId + 1), -1);
	out.projectiles.resize(syncedProjectiles.size());
	for_mt_chunk(0, syncedProjectiles.size(), [&out, &sources = syncedProjectiles](int index) {
		const CProjectile* p = sources[index];
		out.projIdToIdx[p->id] = index;
		out.projectiles[index] = CaptureProjectileSnap(p);
	}, 256);

	// Game rules params
	CENSUS_NEXT(Rules);
	const auto& gameRulesParams = CSplitLuaHandle::GetGameParams();
	out.gameRulesParams.resize(gameRulesParams.size());
	[[maybe_unused]] const auto written = UpdateRulesParams<CENSUS_MEASURES>(gameRulesParams, out.gameRulesParams);
	CENSUS_ONLY(census->rulesBytes += written);

	// LOS / radar / jammer maps
	if (losHandler != nullptr) {
		CENSUS_NEXT(Los);
		CaptureLosType(losHandler->los, out.losMap);
		CENSUS_NEXT(AirLos);
		CaptureLosType(losHandler->airLos, out.airLosMap);
		out.coveredInAir.clear();
		if (!featureHandler.GetLosOccluders().empty()) {
			for (const CUnit* unit: unitHandler.GetActiveUnits()) {
				for (int at = 0; unit->useAirLos && at < teamHandler.ActiveAllyTeams(); ++at) {
					if (losHandler->CoveredInAir(unit, at))
						out.coveredInAir.emplace_back(unit->id, at);
				}
			}
		}
		CENSUS_NEXT(Radar);
		CaptureLosType(losHandler->radar, out.radarMap);
		CENSUS_NEXT(Jammer);
		CaptureLosType(losHandler->jammer, out.jammerMap);
		CENSUS_NEXT(Sonar);
		CaptureLosType(losHandler->sonar, out.sonarMap);
		CENSUS_NEXT(SonarJammer);
		CaptureLosType(losHandler->sonarJammer, out.sonarJammerMap);
		out.separateJammers = modInfo.separateJammers;
	}
	CENSUS_ONLY(census->Finish(out, *inMapDrawerModel, wroteNano));
}

void CaptureSnapshot(CGame* gamePtr, RenderSnapshot& out)
{
#ifdef RECOIL_SNAPSHOT_CENSUS
	static const bool enabled = std::getenv("SPRING_SNAPSHOT_CENSUS") != nullptr;
	if (enabled)
		return CaptureSnapshotImpl<true>(gamePtr, out, &g_snapshotCensus);
	CaptureSnapshotImpl<false>(gamePtr, out, nullptr);
#else
	CaptureSnapshotImpl(gamePtr, out);
#endif
}

#undef CENSUS_ONLY
#undef CENSUS_STAMP
#undef CENSUS_NEXT
#undef CENSUS_ATTRIBUTE
#undef CENSUS_TEMPLATE
#undef CENSUS_PARAM
#undef CENSUS_ARGS
#undef CENSUS_ARG
#undef CENSUS_MEASURES

void PublishSnapshot(CGame* gamePtr)
{
	SCOPED_SPECIAL_TIMER("Sim::PublishSnapshot");
	TimingInterval timing("publish", CollectIntervals(), true);
	auto& snapshot = g_snapshotMailbox.WriteBuffer();
	TimingInterval capture("capture", timing.Active(), true);
	CaptureSnapshot(gamePtr, snapshot);
	capture.Finish(gs->frameNum);
	// The new snapshot contains all player telemetry up to this boundary.
	g_simPlayerTelemetry.clear();
	snapshot.publication = g_publishedSnapshots + 1;

	decltype(g_snapshotMailbox)::EventQueue events;
	std::vector<CReadMap::TerrainUpdate> terrain;
	readMap->TakeTerrainUpdates(terrain);
	if (!g_simFrameEvents.empty() || !g_simRenderActions.empty() ||
		!g_simDyingUnits.empty() || !g_simDyingFeatures.empty() || !g_simBuildReplies.empty() || !terrain.empty() || !g_simWaterExplosions.empty()) {
		auto& batch = events.emplace_back();
		batch.events.swap(g_simFrameEvents);
		batch.actions.swap(g_simRenderActions);
		batch.dyingUnits.swap(g_simDyingUnits);
		batch.dyingFeatures.swap(g_simDyingFeatures);
		batch.buildReplies.swap(g_simBuildReplies);
		batch.terrain.swap(terrain);
		batch.waterExplosions.swap(g_simWaterExplosions);
	}

	snapshot.publishTime = spring_gettime();
	g_snapshotMailbox.Publish(events);
	++g_publishedSnapshots;
	timing.Finish(gs->frameNum);
}

void PublishPlayerTelemetry()
{
	decltype(g_snapshotMailbox)::EventQueue events;
	auto& batch = events.emplace_back();
	batch.telemetryPublication = g_publishedSnapshots;
	batch.playerTelemetry.swap(g_simPlayerTelemetry);
	g_snapshotMailbox.PublishEvents(events);
}

void SimThreadMain(CGame* gamePtr)
{
	isSimThread = true;
	Threading::SetThreadName("SimThread");
	// A new thread on Windows starts with the system's float mode, not its parent's as on Linux.
	streflop::streflop_init<streflop::Simple>();
	good_fpu_control_registers("SimThread");

	std::unique_lock lock(g_simMutex);
	g_simCv.wait(lock, [] { return g_stopRequested || IsRunning(); });
	LOG("[SimRenderBridge] Dedicated Sim thread started");
	while (!g_stopRequested) {
		if (!g_pendingSaves.empty()) {
			g_saveReady.store(true, std::memory_order_release);
			g_simCv.wait(lock, [] { return g_stopRequested || !g_saveReady.load(std::memory_order_relaxed); });
			continue;
		}
		lock.unlock();
		const int previousFrame = gs->frameNum;
		try {
			const bool previousPause = gs->paused;
			const float previousSpeed = gs->speedFactor;
			const float previousWantedSpeed = gs->wantedSpeedFactor;
			{
				std::lock_guard cameraLock(g_cameraMutex);
				g_simCameraPos = g_renderCameraPos;
			}
			gamePtr->StepSimThreadOnce();

			if (g_simStateDirty || gs->paused != previousPause ||
				gs->speedFactor != previousSpeed || gs->wantedSpeedFactor != previousWantedSpeed ||
				!g_simFrameEvents.empty() || !g_simRenderActions.empty() ||
				!g_simDyingUnits.empty() || !g_simDyingFeatures.empty()) {
				PublishSimBoundary(gamePtr);
			} else if (!g_simPlayerTelemetry.empty()) {
				PublishPlayerTelemetry();
			}
			++g_completedSteps;
		} catch (...) {
			lock.lock();
			g_simError = std::current_exception();
			g_simThreadFailed.store(true, std::memory_order_release);
			break;
		}
		lock.lock();
		if (!g_stopRequested && g_pendingSaves.empty() && gs->frameNum == previousFrame)
			g_simCv.wait_for(lock, std::chrono::milliseconds(1));
	}
	isSimThread = false;
	LOG("[SimRenderBridge] Dedicated Sim thread stopped (polls=%llu published=%llu)",
		static_cast<unsigned long long>(g_completedSteps),
		static_cast<unsigned long long>(g_publishedSnapshots));
}

} // namespace

void RulesParamsChanged(RulesParamObject kind, int id)
{
	CheckSimAccess();
	auto& revisions = g_rulesParamRevisions[static_cast<std::size_t>(kind)];
	const auto index = static_cast<std::size_t>(id);
	if (index >= revisions.size())
		revisions.resize(index + 1);
	++revisions[index];
	MarkSimStateDirty();
}

bool RenderSnapshot::InRadar(const float3& pos, int allyTeam) const
{
	const bool underwater = pos.y < 0.0f;
	const auto& sensor = underwater ? sonarMap : radarMap;
	const auto& interference = underwater ? sonarJammerMap : jammerMap;
	return sensor.InSight(pos, allyTeam) && (separateJammers || !interference.InSight(pos, 0));
}

float3 PieceSnap::GetEmitPos() const
{
	return original != nullptr ? currentTransform * original->GetEmitPos() * WORLD_TO_OBJECT_SPACE : ZeroVector;
}

float3 PieceSnap::GetEmitDir() const
{
	return original != nullptr ? currentTransform * float4(original->GetEmitDir(), 0.0f) * WORLD_TO_OBJECT_SPACE : FwdVector;
}

Command CommandSnap::Decode(std::span<const float> params) const
{
	Command command(cmdID, options);
	command.SetTag(tag);
	command.SetTimeOut(timeOut);
	for (float value : params.subspan(paramOffset, paramCount))
		command.PushParam(value);
	return command;
}

bool RenderSnapshot::InJammer(const float3& pos, int allyTeam) const
{
	return jammerMap.InSight(pos, separateJammers ? allyTeam : 0);
}

bool RenderSnapshot::InAirLos(const UnitSnap& unit, int allyTeam) const
{
	if (const auto* event = EventOf(unit); event != nullptr) {
		for (std::size_t i = 0; i < event->units.size(); ++i) {
			if (event->units[i].get() == &unit)
				return event->inAirLos[i].Contains(allyTeam);
		}
	}
	if (globalLos.Contains(allyTeam))
		return true;
	return airLosMap.InSight(unit.pos, allyTeam)
		&& std::ranges::find(coveredInAir, int2(unit.id, allyTeam)) == coveredInAir.end();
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

bool LosMapSnap::Shows(const float3& p, int allyTeam) const
{
	if (!InSight(p, allyTeam))
		return false;
	if (hidden.allyTeam != allyTeam || hidden.squares.empty())
		return true;
	const int across = ((sizeX - 1) >> hidden.step) + 1;
	const int down = ((sizeY - 1) >> hidden.step) + 1;
	const int atX = std::clamp(static_cast<int>(p.x * invGridSize), 0, sizeX - 1) >> hidden.step;
	const int atZ = std::clamp(static_cast<int>(p.z * invGridSize), 0, sizeY - 1) >> hidden.step;
	for (const auto [byX, byZ]: {std::pair(0, 0), std::pair(-1, 0), std::pair(1, 0), std::pair(0, -1), std::pair(0, 1)}) {
		const int x = atX + byX;
		const int z = atZ + byZ;
		if (x < 0 || z < 0 || x >= across || z >= down || hidden.squares[static_cast<std::size_t>(z) * across + x] != 0)
			continue;
		const float middle = 0.5f * (1 << hidden.step);
		if ((byX == 0 && byZ == 0) || InSight(float3((x << hidden.step) + middle, 0.0f, (z << hidden.step) + middle) / invGridSize, allyTeam))
			return true;
	}
	return false;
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

ScopedWasmEventReplay::ScopedWasmEventReplay(const DeferredWasmEvent& event, const ProjectileEventSnap* projectile)
	: previousEvent(std::exchange(g_replayEvent, &event))
	, previousProjectile(std::exchange(g_replayProjectile, projectile))
{}

ScopedWasmEventReplay::~ScopedWasmEventReplay()
{
	g_replayEvent = previousEvent;
	g_replayProjectile = previousProjectile;
}

int RenderGameFrame()
{
	if (const auto* snap = RenderSnapshotPtr())
		return g_replayEvent != nullptr ? g_replayEvent->frameNum : snap->frameNum;
	return gs->frameNum;
}

const DeferredWasmEvent* GetReplayEvent()
{
	return g_replayEvent;
}

LocalPerspective SimulationPerspective()
{
	if (IsSimulationContext())
		return g_simPerspective;
	return {gu->myTeam, gu->myAllyTeam, gu->spectating, gu->spectatingFullView};
}

void PublishLocalPerspective()
{
	const auto view = SimulationPerspective();
	const auto bits = std::uint64_t(std::uint16_t(view.team)) | (std::uint64_t(std::uint16_t(view.allyTeam)) << 16) |
		(std::uint64_t(view.spectating) << 32) | (std::uint64_t(view.fullView) << 33);
	g_renderPerspective.store(bits, std::memory_order_relaxed);
}

void ApplyLocalPerspective()
{
	const bool refreshTerrain = g_terrainRefreshRequested.exchange(false, std::memory_order_acq_rel);
	const auto bits = g_renderPerspective.load(std::memory_order_relaxed);
	if (bits != g_seenPerspective) {
		g_seenPerspective = bits;
		g_simPerspective = {std::int16_t(bits), std::int16_t(bits >> 16), bool(bits & (1ULL << 32)), bool(bits & (1ULL << 33))};
	}
	if (refreshTerrain)
		readMap->BecomeSpectator();
}

void SetSimulationPerspective(LocalPerspective perspective)
{
	g_simPerspective = perspective;
}

void RecordInputStats(int keyPresses, int mouseClicks, int mousePixels)
{
	if (IsRunning()) {
		if (keyPresses != 0) g_keyPresses.fetch_add(keyPresses, std::memory_order_relaxed);
		if (mouseClicks != 0) g_mouseClicks.fetch_add(mouseClicks, std::memory_order_relaxed);
		if (mousePixels != 0) g_mousePixels.fetch_add(mousePixels, std::memory_order_relaxed);
		return;
	}
	auto& stats = playerHandler.Player(gu->myPlayerNum)->currentStats;
	stats.keyPresses += keyPresses;
	stats.mouseClicks += mouseClicks;
	stats.mousePixels += mousePixels;
}

void RecordCommandStats(int unitCommands)
{
	if (IsRenderThread()) {
		g_commands.fetch_add(1, std::memory_order_relaxed);
		g_unitCommands.fetch_add(unitCommands, std::memory_order_relaxed);
		return;
	}
	auto& stats = playerHandler.Player(gu->myPlayerNum)->currentStats;
	stats.numCommands++;
	stats.unitCommands += unitCommands;
}

void ApplyInputStats()
{
	auto& stats = playerHandler.Player(gu->myPlayerNum)->currentStats;
	stats.keyPresses += g_keyPresses.exchange(0, std::memory_order_relaxed);
	stats.mouseClicks += g_mouseClicks.exchange(0, std::memory_order_relaxed);
	stats.mousePixels += g_mousePixels.exchange(0, std::memory_order_relaxed);
	stats.numCommands += g_commands.exchange(0, std::memory_order_relaxed);
	stats.unitCommands += g_unitCommands.exchange(0, std::memory_order_relaxed);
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
		if (IntersectSnapVolume(pieceVolume, ZeroVector, matrix * piece.GetModelSpaceMatrix(),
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
	// Traces use the simulation basis directly, as CUnit::GetTransformMatrix(true) does.
	const CMatrix44f matrix(object.pos, -object.rightdir, object.updir, object.frontdir);
	return IntersectObjectVolume(snap, object, object.collisionVolume, matrix,
		start, dir, end, distance, egress);
}

bool IntersectSnapshotObject(const RenderSnapshot& snap, const FeatureSnap& object,
	const float3& start, const float3& dir, const float3& end, float& distance)
{
	float egress;
	const CMatrix44f matrix(object.pos, -object.rightdir, object.updir, object.frontdir);
	return IntersectObjectVolume(snap, object, object.collisionVolume, matrix,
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

		const CMatrix44f mat(pickPos, -u.rightdir, u.updir, u.frontdir);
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
		const float3 toCenter = f.pos + f.modelMidOffset - start;
		const float proj = toCenter.dot(dir);
		if (proj < -boundR || proj > guiRayLength + boundR)
			continue;
		const float perpSq = toCenter.SqLength() - proj * proj;
		if (perpSq > boundR * boundR)
			continue;

		const CMatrix44f mat(f.pos, -f.rightdir, f.updir, f.frontdir);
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
	g_simBuildReplies.clear();
	g_simPlayerTelemetry.clear();
	g_simWaterExplosions.clear();
	g_terrainRefreshRequested.store(false, std::memory_order_relaxed);
	g_pendingBuildPlacement.clear();
	g_buildPlacementCache.clear();
	g_cursorBuildRequests.clear();
	g_overlayBuildRequests.clear();
	g_requestedMovementRows.reset();
	g_pendingMovementRows.reset();
	g_movementOverlaySpeeds.clear();
	g_nextBuildRequest = 1;
	g_nextEventSequence = 0;
#ifdef SIM_RENDER_OVERLAP_CHECKS
	g_nextRenderEventSequence = 0;
#endif
	g_keyPresses = 0;
	g_mouseClicks = 0;
	g_mousePixels = 0;
	g_commands = 0;
	g_unitCommands = 0;
	g_snapshotMailbox.Reset();
	g_rulesParamLayouts.clear();
	for (auto& revisions : g_rulesParamRevisions)
		revisions.clear();
#ifdef RECOIL_SNAPSHOT_CENSUS
	g_snapshotCensus.Reset();
#endif
	g_paramKeyMap.clear();
	g_internedParamKeys.reset();
	ClearRenderTables();
	SnapshotWorldRenderer::ClearCaches();
	if (readMap != nullptr)
		readMap->StopTerrainOverlap();
}

void StartSimThread(CGame* gamePtr)
{
	g_stopRequested = false;
	g_simThreadFailed.store(false, std::memory_order_relaxed);
	g_completedSteps = 0;
	g_publishedSnapshots = 0;

	try {
		g_simFrameEvents.clear();
		if (auto* native = NativeInterfaceSystem::s_instance) {
			if (auto* wasm = native->GetWasmInterfaceSystem(); wasm != nullptr && !wasm->PrepareOverlap()) {
				LOG("SimRenderOverlap is unavailable for the match's loaded Wasm modules");
				return;
			}
			native->PrepareDeferredNativeCallins();
		}
		g_internedParamKeys.emplace();
		g_simPerspective = SimulationPerspective();
		PublishLocalPerspective();
		g_seenPerspective = g_renderPerspective.load(std::memory_order_relaxed);
		// PreloadModels may have disabled this lock after loading. First-use upload requests
		// and the model cache are shared again as soon as the simulation runs concurrently.
		CModelsLock::SetThreadSafety(true);
		readMap->StartTerrainOverlap();
		CaptureSnapshot(gamePtr, g_snapshotMailbox.ReadBuffer());
		g_snapshotMailbox.ReadBuffer().publishTime = spring_gettime();
		// Allocate the render tables before transferring ownership of GameStart materials.
		std::vector<std::pair<LuaObjectMaterialData*, LuaObjectMaterialData*>> materialTransfers;
		const auto prepareMaterialTransfer = [&materialTransfers](auto& materials, CSolidObject& object) {
			auto* material = object.GetLuaMaterialData();
			if (!material->Enabled())
				return;
			auto& renderMaterial = materials[object.id];
			renderMaterial = std::make_unique<LuaObjectMaterialData>();
			materialTransfers.emplace_back(material, renderMaterial.get());
		};
		for (CUnit* u : unitHandler.GetActiveUnits()) {
			if (u != nullptr) {
				prepareMaterialTransfer(g_unitMaterials, *u);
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
			CFeature* f = featureHandler.GetFeature(fid);
			if (f != nullptr) {
				SetRenderFeatureTransform(fid, f->GetTransformMatrixRef());
				prepareMaterialTransfer(g_featureMaterials, *f);
				for (std::size_t pi = 0; pi < f->localModel.pieces.size(); ++pi) {
					const auto& lists = f->localModel.pieces[pi].lodDispLists;
					for (std::size_t li = 0; li < lists.size(); ++li) {
						if (lists[li] != 0)
							SetRenderFeaturePieceList(f->id, static_cast<std::uint32_t>(li), static_cast<std::uint32_t>(pi), lists[li]);
					}
				}
			}
		}

		PublishRenderTiming(camera->GetPos(), gu->avgDrawFrameTime, gu->gameTime);
		g_simThread = std::thread(SimThreadMain, gamePtr);
		// The worker still waits. Move material references entirely to render
		// ownership before simulation can destroy a live object.
		static_assert(std::is_nothrow_swappable_v<LuaObjectMaterialData>);
		for (const auto& [liveMaterial, renderMaterial] : materialTransfers)
			std::swap(*liveMaterial, *renderMaterial);
		// No allocation or other fallible work after changing live objects.
		selectedUnitsHandler.DetachDeathDependencesForOverlap();
		renderSnapshot = &g_snapshotMailbox.ReadBuffer();
		log_framePrefixer_setConcurrentFrame(gs->frameNum);
		{
			std::lock_guard lock(g_simMutex);
			running.store(true, std::memory_order_release);
		}
		g_simCv.notify_one();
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
	if (!g_simThread.joinable())
		return;

	{
		std::lock_guard lock(g_simMutex);
		g_stopRequested = true;
	}
	g_simCv.notify_one();
	g_simThread.join();

	running.store(false, std::memory_order_release);
	// What draw callbacks wrote takes effect before anything after the overlap writes or reads it:
	// a reload goes on to the next menu or game, which would read the old value or, at its set-up's
	// end, overwrite a newer one with it.
	ApplyDeferredConfigWrites();
	clientNet->FlushClientSends();
	log_framePrefixer_clearConcurrentFrame();
	g_simError = nullptr;
	g_simulationActions.clear();
	g_waitCommands.clear();
	g_pendingParticleLimits.reset();
	g_pendingSaves.clear();
	g_saveReady.store(false, std::memory_order_relaxed);
	ClearOverlapState();
}

void PublishRenderTiming(const float3& cameraPosition, float drawTime, float time)
{
	{
		std::lock_guard lock(g_cameraMutex);
		g_renderCameraPos = cameraPosition;
	}
	g_renderDrawTime.store(drawTime, std::memory_order_relaxed);
	g_renderGameTime.store(time, std::memory_order_relaxed);
}

float PublishedDrawTime() { return g_renderDrawTime.load(std::memory_order_relaxed); }
float PublishedGameTime() { return g_renderGameTime.load(std::memory_order_relaxed); }

const float3& SimStepCameraPos()
{
	assert(IsSimThread());
	return g_simCameraPos;
}

void NotifySimWorker()
{
	g_simCv.notify_one();
}

void QueueSimulationAction(std::string action)
{
	{
		std::lock_guard lock(g_simMutex);
		g_simulationActions.push_back(std::move(action));
	}
	NotifySimWorker();
}

void QueueWaitCommand(const Command& command)
{
	const auto* snapshot = RenderSnapshotPtr();
	if (snapshot == nullptr)
		return;
	WaitCommandRequest request;
	request.command = command;
	for (const int id : selectedUnitsHandler.selectedUnits) {
		if (const auto* unit = snapshot->FindUnit(id))
			request.selection.emplace_back(id, unit->lifetime);
	}
	if (command.GetID() == CMD_DEATHWAIT && command.GetNumParams() == 1) {
		const auto* target = snapshot->FindUnit(static_cast<int>(command.GetParam(0)));
		if (target == nullptr)
			return;
		request.target.emplace(target->id, target->lifetime);
	}
	{
		std::lock_guard lock(g_simMutex);
		g_waitCommands.push_back(std::move(request));
	}
	NotifySimWorker();
}

void ApplySimulationActions(CGame* gamePtr)
{
	std::vector<std::string> actions;
	std::vector<WaitCommandRequest> waits;
	std::optional<std::pair<int, int>> particleLimits;
	{
		std::lock_guard lock(g_simMutex);
		actions.swap(g_simulationActions);
		waits.swap(g_waitCommands);
		particleLimits.swap(g_pendingParticleLimits);
	}
	if (particleLimits) {
		projectileHandler.SetMaxParticles(particleLimits->first);
		projectileHandler.SetMaxNanoParticles(particleLimits->second);
	}
	for (const auto& action : actions)
		gamePtr->ActionPressed(Action(action), false);
	const auto stillExists = [](const auto& identity) {
		const auto* unit = unitHandler.GetUnit(identity.first);
		return unit != nullptr && !unit->isDead && unit->GetSyncID() == identity.second;
	};
	for (const auto& wait : waits) {
		if (wait.target.has_value() && !stillExists(*wait.target))
			continue;
		CWaitCommandsAI::CUnitSet selection;
		for (const auto& identity : wait.selection) {
			if (stillExists(identity))
				selection.insert(identity.first);
		}
		if (!selection.empty())
			waitCommandsAI.AddQueuedWait(wait.command, selection);
		g_simStateDirty = true;
	}
}

void QueueParticleLimits(int particles, int nanoParticles)
{
	{
		std::lock_guard lock(g_simMutex);
		g_pendingParticleLimits.emplace(particles, nanoParticles);
	}
	NotifySimWorker();
}

void QueueSave(std::string path, std::string args)
{
	{
		std::lock_guard lock(g_simMutex);
		g_pendingSaves.push_back({std::move(path), std::move(args)});
	}
	NotifySimWorker();
}

bool SaveReady()
{
	return g_saveReady.load(std::memory_order_acquire);
}

void WritePendingSaves()
{
	assert(SaveReady() && IsRenderThread());
	// The worker is at a frame boundary. The save includes main-thread
	// state such as groups as well as the live simulation.
	std::vector<SaveFileData> saves;
	{
		std::lock_guard lock(g_simMutex);
		saves.swap(g_pendingSaves);
	}
	struct ResumeWorker {
		~ResumeWorker()
		{
			detail::serializingSave = false;
			{
				std::lock_guard lock(g_simMutex);
				g_saveReady.store(false, std::memory_order_relaxed);
			}
			g_simCv.notify_one();
		}
	} resumeWorker;
	detail::serializingSave = true;
	TimingInterval timing("save");
	for (auto& save : saves)
		ILoadSaveHandler::CreateSave(std::move(save));
	timing.Finish(gs->frameNum);
}

void QueueWaterExplosion(const float3& pos, float strength, float size)
{
	g_simWaterExplosions.push_back({pos, strength, size});
	g_simStateDirty = true;
}

void RequestTerrainRefresh()
{
	PublishLocalPerspective();
	g_terrainRefreshRequested.store(true, std::memory_order_release);
	NotifySimWorker();
}

void PublishSimBoundary(CGame* gamePtr)
{
	g_simStateDirty = false;
	PublishSnapshot(gamePtr);
}

void CheckSimThreadError()
{
	if (!g_simThreadFailed.load(std::memory_order_acquire))
		return;
	const auto error = g_simError;
	StopSimThread();
	std::rethrow_exception(error);
}

void QueueDeferredRenderAction(DeferredRenderAction action)
{
	assert(isSimThread);
	action.sequence = g_nextEventSequence++;
	g_simRenderActions.push_back(std::move(action));
}

void CaptureDyingUnit(const CUnit* unit)
{
	assert(isSimThread);
	if (unit == nullptr || unit->id < 0)
		return;
	const int numAllyTeams = teamHandler.ActiveAllyTeams();
	UnitSnap us;
	CaptureUnitSnap(unit, numAllyTeams, us);
	g_simDyingUnits.push_back(std::move(us));
}

void CaptureDyingFeature(const CFeature* feature)
{
	assert(isSimThread);
	if (feature == nullptr || feature->id < 0)
		return;
	const int numAllyTeams = teamHandler.ActiveAllyTeams();
	FeatureSnap fs;
	CaptureFeatureSnap(feature, numAllyTeams, fs);
	g_simDyingFeatures.push_back(std::move(fs));
}

void MarkSimStateDirty()
{
	assert(isSimThread);
	g_simStateDirty = true;
}

void QueuePlayerTelemetry(int playerId, float cpuUsage, std::uint32_t ping)
{
	assert(isSimThread);
	g_simPlayerTelemetry.push_back({playerId, cpuUsage, ping});
}

void QueueDeferredWasmEvent(std::uint32_t callinOrdinal, const void* query, std::size_t querySize,
	const void* extra, std::size_t extraSize)
{
	DeferredWasmEvent ev;
	ev.callinOrdinal = callinOrdinal;
	ev.sequence = g_nextEventSequence++;
	ev.frameNum = gs->frameNum;
	ev.perspective = SimulationPerspective();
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

void CaptureDeferredEventObjects(int unitId, int otherUnitId, int attackerId, int featureId, const float3* position)
{
	auto& event = g_simFrameEvents.back();
	const int allyTeams = teamHandler.ActiveAllyTeams();
	const std::array unitIds{unitId, otherUnitId, attackerId};
	for (std::size_t i = 0; i < unitIds.size(); ++i) {
		if (unitIds[i] < 0)
			continue;
		if (const auto* unit = unitHandler.GetUnit(unitIds[i]); unit != nullptr) {
			auto captured = std::make_shared<UnitSnap>();
			CaptureUnitSnap(unit, allyTeams, *captured);
			captured->rulesParamOffset = static_cast<std::uint32_t>(event.unitRulesParams.size());
			CopyRulesParams(unit->modParams, event.unitRulesParams);
			captured->rulesParamCount = static_cast<std::uint32_t>(event.unitRulesParams.size()) - captured->rulesParamOffset;
			captured->weaponOffset = static_cast<std::uint32_t>(event.unitWeapons.size());
			captured->weaponCount = static_cast<std::uint32_t>(unit->weapons.size());
			event.unitWeapons.resize(captured->weaponOffset + captured->weaponCount);
			CaptureWeapons(unit, std::span(event.unitWeapons).subspan(captured->weaponOffset));
			for (int at = 0; losHandler != nullptr && at < allyTeams; ++at)
				event.inAirLos[i].set(at, losHandler->InAirLos(unit, at));
			event.units[i] = std::move(captured);
		}
	}
	if (featureId >= 0) {
		if (const auto* feature = featureHandler.GetFeature(featureId); feature != nullptr) {
			auto captured = std::make_shared<FeatureSnap>();
			CaptureFeatureSnap(feature, allyTeams, *captured);
			event.feature = std::move(captured);
		}
	}
	if (position != nullptr) {
		event.visiblePosition = *position;
		auto& visible = event.positionVisible.emplace();
		for (int allyTeam = 0; allyTeam < allyTeams; ++allyTeam)
			visible[allyTeam] = losHandler->InLos(*position, allyTeam) || losHandler->InAirLos(*position, allyTeam);
	}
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
		event.visible[at] = at == p->GetAllyteamID() || (losHandler != nullptr && losHandler->InLos(p, at));
	QueueDeferredWasmEvent(callinOrdinal, query, querySize, &event, sizeof(event));
}

void QueueDeferredSyncedMessage(std::string_view message)
{
	DeferredWasmEvent ev;
	ev.sequence = g_nextEventSequence++;
	ev.perspective = SimulationPerspective();
	ev.isSyncedMessage = true;
	ev.frameNum = gs->frameNum;
	ev.extraBytes.resize(message.size());
	if (!message.empty())
		std::memcpy(ev.extraBytes.data(), message.data(), message.size());
	g_simFrameEvents.push_back(std::move(ev));
}

bool PeekPendingSnapshot(PendingSnapshot& out)
{
	if (!running.load(std::memory_order_acquire))
		return false;
	return g_snapshotMailbox.PeekPublished([&out](const RenderSnapshot& snapshot) {
		out.frameNum = snapshot.frameNum;
		out.paused = snapshot.paused;
		out.publishTime = snapshot.publishTime;
	});
}

void BeginRenderFrame(bool& gotNewSnapshot, std::vector<DeferredWasmEvent>& outEvents,
	std::vector<DeferredRenderAction>& outActions, bool hold)
{
	gotNewSnapshot = false;
	outEvents.clear();
	outActions.clear();

	if (!running.load(std::memory_order_acquire)) {
		renderSnapshot = nullptr;
		return;
	}

	decltype(g_snapshotMailbox)::EventQueue events;
	gotNewSnapshot = !hold && g_snapshotMailbox.Adopt(events);
	auto& snapshot = g_snapshotMailbox.ReadBuffer();
	renderSnapshot = &snapshot;
	// Adopt first so every model referenced by this publication has already requested its upload.
	modelLoader.UploadRequestedModels();
	for (const auto& batch : events) {
		if (batch.telemetryPublication != snapshot.publication)
			continue;
		for (const auto& update : batch.playerTelemetry) {
			if (static_cast<std::size_t>(update.playerId) >= snapshot.players.size())
				continue;
			auto& player = snapshot.players[update.playerId];
			player.cpuUsage = update.cpuUsage;
			player.ping = update.ping;
		}
	}

	// Unconditionally prune dead unit IDs from selection and control groups on snapshot adoption,
	// even when no Wasm modules are loaded to replay UnitDestroyed events.
	if (gotNewSnapshot) {
		snapshot.dyingUnits.clear();
		snapshot.dyingFeatures.clear();
		snapshot.dyingUnitIdToIdx.clear();
		snapshot.dyingFeatureIdToIdx.clear();
		{
			std::lock_guard lock(g_buildPlacementMutex);
			for (auto& batch : events) {
				for (auto& reply : batch.buildReplies) {
					const auto found = g_pendingBuildPlacement.find(reply.serial);
					if (found == g_pendingBuildPlacement.end())
						continue;
					found->second->reply = std::make_shared<BuildPlacementReply>(std::move(reply));
					found->second->pending = 0;
					g_pendingBuildPlacement.erase(found);
				}
			}
			if ((globalRendering->drawFrame % 60) == 0) {
				std::erase_if(g_buildPlacementCache, [](const auto& item) {
					return item.second.pending == 0 && globalRendering->drawFrame - item.second.lastUsed > 120;
				});
			}
		}
		for (auto& batch : events) {
			readMap->QueueTerrainUpdates(batch.terrain);
			if (const auto& water = IWater::GetWater(); water != nullptr) {
				for (const auto& splash : batch.waterExplosions)
					water->AddExplosion(splash.pos, splash.strength, splash.size);
			}
			const auto append = [](auto& dst, auto& src) {
				if (dst.empty()) {
					dst.swap(src);
				} else {
					dst.insert(dst.end(), std::make_move_iterator(src.begin()), std::make_move_iterator(src.end()));
				}
			};
			append(outEvents, batch.events);
			append(outActions, batch.actions);
			append(snapshot.dyingUnits, batch.dyingUnits);
			append(snapshot.dyingFeatures, batch.dyingFeatures);
		}
#ifdef SIM_RENDER_OVERLAP_CHECKS
		// Wasm callbacks and native actions share one sequence, even across skipped snapshots.
		auto wasm = outEvents.begin();
		auto action = outActions.begin();
		while (wasm != outEvents.end() || action != outActions.end()) {
			const auto sequence = action == outActions.end() ||
				(wasm != outEvents.end() && wasm->sequence < action->sequence)
				? (wasm++)->sequence
				: (action++)->sequence;
			if (sequence != g_nextRenderEventSequence) {
				LOG_L(L_FATAL, "[SimRenderBridge] expected event %llu, received %llu",
					static_cast<unsigned long long>(g_nextRenderEventSequence),
					static_cast<unsigned long long>(sequence));
				std::abort();
			}
			++g_nextRenderEventSequence;
		}
#endif
		for (std::size_t i = 0; i < snapshot.dyingUnits.size(); ++i)
			snapshot.dyingUnitIdToIdx[snapshot.dyingUnits[i].id] = static_cast<std::int32_t>(i);
		for (std::size_t i = 0; i < snapshot.dyingFeatures.size(); ++i)
			snapshot.dyingFeatureIdToIdx[snapshot.dyingFeatures[i].id] = static_cast<std::int32_t>(i);

		std::vector<std::int32_t> deadSelected;
		for (int uid : selectedUnitsHandler.selectedUnits) {
			const auto* u = renderSnapshot->FindUnit(uid);
			if (u == nullptr || u->isDead)
				deadSelected.push_back(uid);
		}
		for (std::int32_t uid : deadSelected)
			selectedUnitsHandler.RemoveUnitSnapshot(uid);

		// Features are removed at destruction. Dying units retain their
		// materials until the unit handler finishes their death sequence.
		g_dyingFeatureTransforms.clear();
		for (const auto& df : renderSnapshot->dyingFeatures) {
			if (const auto it = g_featureTransforms.find(df.id); it != g_featureTransforms.end())
				g_dyingFeatureTransforms.emplace(df.id, it->second);
			OnRenderFeatureDestroyed(df.id);
		}
	}
}

std::shared_ptr<const BuildPlacementReply> QueryBuildPlacement(const RenderSnapshot& snapshot, const BuildInfo& build, int allyTeam, bool nativeQuery, bool prioritize)
{
	const float3& pos = build.pos;
	if (!std::isfinite(pos.y) || !(std::abs(pos.x) <= float(mapDims.mapx * SQUARE_SIZE + 1024)) ||
		!(std::abs(pos.z) <= float(mapDims.mapy * SQUARE_SIZE + 1024)))
		return nullptr;

	const BuildPlacementKey key{build.def->id, build.buildFacing, allyTeam, nativeQuery, pos.x, pos.y, pos.z};
	{
		std::lock_guard lock(g_buildPlacementMutex);
		if (const auto found = g_buildPlacementCache.find(key); found != g_buildPlacementCache.end()) {
			auto& entry = found->second;
			entry.lastUsed = globalRendering->drawFrame;
			if (entry.pending != 0 || entry.requestedFrame == snapshot.frameNum)
				return entry.reply;
		}
		if (!prioritize && g_overlayBuildRequests.size() >= 512)
			return nullptr;
	}

	BuildPlacementRequest request;
	request.unitDefId = build.def->id;
	request.facing = build.buildFacing;
	request.allyTeam = allyTeam;
	request.position = pos;
	request.nativeQuery = nativeQuery;
	if (!nativeQuery) {
		const int xsize = build.GetXSize();
		const int zsize = build.GetZSize();
		const int x1 = int(pos.x / SQUARE_SIZE) - (xsize >> 1);
		const int z1 = int(pos.z / SQUARE_SIZE) - (zsize >> 1);
		const auto* moveDef = build.def->pathType == -1U ? nullptr : moveDefHandler.GetMoveDefByPathType(build.def->pathType);
		request.height = CGameHelper::GetBuildHeight(pos, build.def, false);
		request.allowedTerrain.resize(xsize * zsize);
		for (int z = 0; z < zsize; ++z) {
			for (int x = 0; x < xsize; ++x) {
				const int sqx = x1 + x;
				const int sqz = z1 + z;
				if (sqx < 0 || sqx >= mapDims.mapx || sqz < 0 || sqz >= mapDims.mapy)
					continue;
				request.allowedTerrain[z * xsize + x] = CGameHelper::CheckTerrainConstraints(build.def, moveDef, request.height,
					CGround::GetApproximateHeightUnsafe(sqx, sqz, false), CGround::GetSlope(sqx * SQUARE_SIZE, sqz * SQUARE_SIZE, false));
			}
		}
	}

	std::lock_guard lock(g_buildPlacementMutex);
	auto& queue = prioritize ? g_cursorBuildRequests : g_overlayBuildRequests;
	if (!prioritize && queue.size() >= 512)
		return nullptr;
	auto& entry = g_buildPlacementCache[key];
	entry.lastUsed = globalRendering->drawFrame;
	if (entry.pending == 0 && entry.requestedFrame != snapshot.frameNum) {
		request.serial = g_nextBuildRequest++;
		entry.pending = request.serial;
		entry.requestedFrame = snapshot.frameNum;
		g_pendingBuildPlacement.emplace(request.serial, &entry);
		queue.push_back(std::move(request));
	}
	return entry.reply;
}

bool QueryMovementOverlay(const MovementOverlayRows& rows, std::vector<float>& speeds)
{
	{
		std::lock_guard lock(g_buildPlacementMutex);
		if (g_requestedMovementRows == rows) {
			if (g_movementOverlaySpeeds.empty())
				return false;
			speeds.swap(g_movementOverlaySpeeds);
			g_movementOverlaySpeeds.clear();
			g_requestedMovementRows.reset();
			return true;
		}
		g_requestedMovementRows = rows;
		g_pendingMovementRows = rows;
		g_movementOverlaySpeeds.clear();
	}
	NotifySimWorker();
	return false;
}

void ApplyBuildPlacementRequests()
{
	std::vector<BuildPlacementRequest> cursorRequests;
	std::vector<BuildPlacementRequest> overlayRequests;
	std::optional<MovementOverlayRows> movementRows;
	{
		std::lock_guard lock(g_buildPlacementMutex);
		cursorRequests.swap(g_cursorBuildRequests);
		overlayRequests.swap(g_overlayBuildRequests);
		movementRows.swap(g_pendingMovementRows);
	}
	const auto evaluate = [](const BuildPlacementRequest& request) {
		const auto* definition = unitDefHandler->GetUnitDefByID(request.unitDefId);
		BuildInfo build(definition, request.position, request.facing);
		if (request.nativeQuery)
			build.pos = CGameHelper::Pos2BuildPos(build, true);
		auto& reply = g_simBuildReplies.emplace_back();
		reply.serial = request.serial;
		CFeature* feature = nullptr;
		reply.status = CGameHelper::TestUnitBuildSquare(build, feature, request.allyTeam, request.nativeQuery,
			request.nativeQuery ? nullptr : &reply.cells, nullptr, 0, nullptr, &request);
		reply.featureId = feature == nullptr ? -1 : feature->id;
	};
	for (const auto& request : cursorRequests)
		evaluate(request);
	for (const auto& request : overlayRequests)
		evaluate(request);
	g_simStateDirty |= !g_simBuildReplies.empty();

	if (!movementRows)
		return;
	const auto& rows = *movementRows;
	const auto* moveDef = moveDefHandler.GetMoveDefByPathType(rows.pathType);
	const bool fullView = rows.fullView || losHandler->GetGlobalLOS(rows.allyTeam);
	std::vector<float> speeds((rows.endRow - rows.firstRow) * mapDims.hmapx);
	for_mt(rows.firstRow, rows.endRow, [&](const int row) {
		const int thread = ThreadPool::GetThreadNum();
		for (int x = 0; x < mapDims.hmapx; ++x) {
			const float3 pos = float3(x << 1, 0.0f, row << 1) * SQUARE_SIZE;
			const bool visible = fullView || losHandler->InLos(pos, rows.allyTeam);
			speeds[(row - rows.firstRow) * mapDims.hmapx + x] = CMoveMath::GetMovementOverlaySpeed(*moveDef, x << 1, row << 1, visible, thread);
		}
	});
	std::lock_guard lock(g_buildPlacementMutex);
	if (g_requestedMovementRows == rows)
		g_movementOverlaySpeeds.swap(speeds);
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
	return g_unitMaterials.Find(unitId);
}

void EraseUnitMaterial(std::int32_t unitId)
{
	g_unitMaterials.Erase(unitId);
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
	return g_featureMaterials.Find(featureId);
}

void EraseFeatureMaterial(std::int32_t featureId)
{
	g_featureMaterials.Erase(featureId);
}

void SetRenderUnitNoDraw(std::int32_t unitId, bool noDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitNoDraw[unitId] = noDraw;
}
bool GetRenderUnitNoDraw(std::int32_t unitId, bool fallback)
{
	if (g_unitNoDraw.empty())
		return fallback;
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
	if (g_featureNoDraw.empty())
		return fallback;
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
	if (g_featureNoSelect.empty())
		return fallback;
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
	if (g_featureLuaDraw.empty())
		return fallback;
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
	if (g_featureEngineDrawMask.empty())
		return fallback;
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
	if (g_featureAlwaysUpdateMat.empty())
		return fallback;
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
	if (transforms.empty())
		return CMatrix44f{};
	const auto it = transforms.find(featureId);
	return it != transforms.end() ? it->second : CMatrix44f{};
}

void SetRenderFeatureFade(std::int32_t featureId, bool allowFade)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureFade.Set(featureId, allowFade);
}
bool GetRenderFeatureFade(std::int32_t featureId, bool fallback)
{
	return g_featureFade.Get(featureId, fallback);
}

void SetRenderFeatureMinPixels(std::int32_t featureId, float minPixels)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	g_featureMinPixels.Set(featureId, minPixels);
}
float GetRenderFeatureMinPixels(std::int32_t featureId, float fallback)
{
	return g_featureMinPixels.Get(featureId, fallback);
}

void SetRenderProjectileLuaDraw(std::int32_t projId, bool luaDraw)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindProjectile(projId) == nullptr)
		return;
	g_projectileLuaDraw[projId] = luaDraw;
}
bool GetRenderProjectileLuaDraw(std::int32_t projId, bool fallback)
{
	if (g_projectileLuaDraw.empty())
		return fallback;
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
	auto& lods = g_unitPieceLists.GetOrCreate(unitId);
	if (lods.size() <= lodIdx)
		lods.resize(lodIdx + 1);
	auto& pieces = lods[lodIdx];
	if (pieces.size() <= pieceIdx)
		pieces.resize(pieceIdx + 1, 0);
	pieces[pieceIdx] = glListId;
}

void ClearRenderUnitPieceLists(std::int32_t unitId)
{
	g_unitPieceLists.Erase(unitId);
}

void ClearRenderFeaturePieceLists(std::int32_t featureId)
{
	g_featurePieceLists.Erase(featureId);
}

const std::vector<std::uint32_t>* GetRenderUnitPieceLists(std::int32_t unitId, std::uint32_t lodIdx)
{
	return g_unitPieceLists.FindLod(unitId, lodIdx);
}

void SetRenderFeaturePieceList(std::int32_t featureId, std::uint32_t lodIdx, std::uint32_t pieceIdx, std::uint32_t glListId)
{
	if (lodIdx >= kMaxPieceLods || pieceIdx >= kMaxPiecesPerModel)
		return;
	if (renderSnapshot != nullptr && renderSnapshot->FindFeature(featureId) == nullptr)
		return;
	auto& lods = g_featurePieceLists.GetOrCreate(featureId);
	if (lods.size() <= lodIdx)
		lods.resize(lodIdx + 1);
	auto& pieces = lods[lodIdx];
	if (pieces.size() <= pieceIdx)
		pieces.resize(pieceIdx + 1, 0);
	pieces[pieceIdx] = glListId;
}

const std::vector<std::uint32_t>* GetRenderFeaturePieceLists(std::int32_t featureId, std::uint32_t lodIdx)
{
	return g_featurePieceLists.FindLod(featureId, lodIdx);
}

void SetRenderUnitDrawIcon(std::int32_t unitId, bool drawIcon)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitDrawIcon[unitId] = drawIcon;
}

bool GetRenderUnitDrawIcon(std::int32_t unitId, bool fallback)
{
	if (g_unitDrawIcon.empty())
		return fallback;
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
	if (g_unitNoSelect.empty())
		return fallback;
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
	if (g_unitGroup.empty())
		return -1;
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
	if (g_unitEngineDrawMask.empty())
		return fallback;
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
	if (g_unitLuaDraw.empty())
		return fallback;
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
	if (g_unitAlwaysUpdateMat.empty())
		return fallback;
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
	if (g_unitNoMinimap.empty())
		return fallback;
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
	if (g_unitNoGroup.empty())
		return fallback;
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
	if (g_unitIcon.empty())
		return fallback;
	auto it = g_unitIcon.find(unitId);
	return (it != g_unitIcon.end()) ? it->second : fallback;
}

void SetRenderUnitDefIcon(const UnitDef& definition, const char* name)
{
	g_unitDefIcons[definition.id] = name;
}

const std::string& GetRenderUnitDefIcon(const UnitDef& definition)
{
	if (g_unitDefIcons.empty())
		return definition.iconName;
	const auto it = g_unitDefIcons.find(definition.id);
	return it != g_unitDefIcons.end() ? it->second : definition.iconName;
}

void SetRenderUnitPaletteIndex(std::int32_t unitId, std::uint16_t paletteIndex)
{
	if (renderSnapshot != nullptr && renderSnapshot->FindUnit(unitId) == nullptr)
		return;
	g_unitPaletteIndex[unitId] = paletteIndex;
}
std::uint16_t GetRenderUnitPaletteIndex(std::int32_t unitId, std::uint16_t fallback)
{
	if (g_unitPaletteIndex.empty())
		return fallback;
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
	if (g_featurePaletteIndex.empty())
		return fallback;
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
	g_unitMaterials.Erase(unitId);
	if (!g_unitNoDraw.empty()) g_unitNoDraw.erase(unitId);
	if (!g_unitDrawIcon.empty()) g_unitDrawIcon.erase(unitId);
	if (!g_unitNoSelect.empty()) g_unitNoSelect.erase(unitId);
	if (!g_unitEngineDrawMask.empty()) g_unitEngineDrawMask.erase(unitId);
	if (!g_unitLuaDraw.empty()) g_unitLuaDraw.erase(unitId);
	if (!g_unitAlwaysUpdateMat.empty()) g_unitAlwaysUpdateMat.erase(unitId);
	if (!g_unitNoMinimap.empty()) g_unitNoMinimap.erase(unitId);
	if (!g_unitNoGroup.empty()) g_unitNoGroup.erase(unitId);
	if (!g_unitIcon.empty()) g_unitIcon.erase(unitId);
	if (!g_unitPaletteIndex.empty()) g_unitPaletteIndex.erase(unitId);
	g_unitPieceLists.Erase(unitId);
}

void OnRenderFeatureDestroyed(std::int32_t featureId)
{
	g_featureMaterials.Erase(featureId);
	if (!g_featureNoDraw.empty()) g_featureNoDraw.erase(featureId);
	if (!g_featureNoSelect.empty()) g_featureNoSelect.erase(featureId);
	if (!g_featureLuaDraw.empty()) g_featureLuaDraw.erase(featureId);
	if (!g_featureEngineDrawMask.empty()) g_featureEngineDrawMask.erase(featureId);
	if (!g_featureAlwaysUpdateMat.empty()) g_featureAlwaysUpdateMat.erase(featureId);
	if (!g_featureTransforms.empty()) g_featureTransforms.erase(featureId);
	g_featureFade.Erase(featureId);
	g_featureMinPixels.Erase(featureId);
	if (!g_featurePaletteIndex.empty()) g_featurePaletteIndex.erase(featureId);
	g_featurePieceLists.Erase(featureId);
}

void OnRenderProjectileDestroyed(std::int32_t projId)
{
	if (!g_projectileLuaDraw.empty()) g_projectileLuaDraw.erase(projId);
}

void ClearRenderTables()
{
	g_unitMaterials.Clear();
	g_featureMaterials.Clear();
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
	g_unitDefIcons.clear();
	g_unitPaletteIndex.clear();
	g_featureNoDraw.clear();
	g_featureNoSelect.clear();
	g_featureLuaDraw.clear();
	g_featureEngineDrawMask.clear();
	g_featureAlwaysUpdateMat.clear();
	g_featureTransforms.clear();
	g_dyingFeatureTransforms.clear();
	g_featureFade.Clear();
	g_featureMinPixels.Clear();
	g_featurePaletteIndex.clear();
	g_projectileLuaDraw.clear();
	g_unitPieceLists.Clear();
	g_featurePieceLists.Clear();
}


} // namespace SimRenderBridge
