/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmInterfaceSystem.h"
#include "NativeInterface/CallinInterest.h"

#include "NativeInterface/NativeInterfaceSystem.h"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>

#include "NativeInterface/api/Callins.h"
#include "WasmCoreCallinPolicy.h"
#include "WasmCoreDispatchPlan.h"
#include "WasmCoreUiCallinFilter.h"
#include "WasmCoreHost.h"
#include "NativeInterface/api/RmlUi.h"
#include "Game/LoadingState.h"
#include "Sim/Units/Scripts/UnitScriptEngine.h"
#include "System/FrameStallSpans.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#include "System/Misc/SpringTime.h"
#include "wasm/generated/WasmCallinRegistry.h"

namespace {

using recoil::wasm::core::CallinName;
using recoil::wasm::core::CallinPolicy;
using recoil::wasm::core::CoreAggregation;
using recoil::wasm::core::CoreCallinPolicy;
using recoil::wasm::core::CoreResultKind;
using recoil::wasm::core::CORE_CALLIN_COUNT;

std::string& CoreStringResultStorage()
{
	// Native callin results expose const char*. Keep the final aggregate in
	// host-owned storage after returning from the guest; never expose a guest
	// linear-memory pointer through the native result record.
	thread_local std::string storage;
	return storage;
}

bool DispatchCoreModule(const recoil::wasm::core::WasmCoreDispatchPlan* plan,
	WasmCoreCallin callin, const void* query, void* result, std::string& error)
{
	const auto dispatchStage = spring::benchmark_callins::BeginStage(
		spring::benchmark_callins::Stage::ModuleDispatch);
	// While the game prepares the match, a long call is a stall of its loading screen: name it.
	const bool preparing = loading::GetPhase() == loading::Phase::Preparing;
	const bool watching = FrameStall::watchingCallins;
	const spring_time began = (preparing || watching) ? spring_gettime() : spring_notime;
	const bool dispatched = WasmCoreHost::Dispatch(plan, query, result, error);
	if (preparing) {
		constexpr int SLOW_MS = 50;
		const int took = static_cast<int>((spring_gettime() - began).toMilliSecsi());
		if (took >= SLOW_MS)
			LOG("[loading] %s in %s took %d ms: the loading screen was not drawn meanwhile",
				std::string(CallinName(callin)).c_str(),
				std::string(WasmCoreHost::ModuleName(recoil::wasm::core::PlanHost(plan))).c_str(), took);
	}
	if (watching) {
		const spring_time took = spring_gettime() - began;
		if (took.toMilliSecsf() >= FrameStall::MIN_SPAN_MS)
			FrameStall::AddSpan(std::string(CallinName(callin)) + " in " +
				std::string(WasmCoreHost::ModuleName(recoil::wasm::core::PlanHost(plan))), began, took);
	}
	if (dispatched) {
		spring::benchmark_callins::End(dispatchStage);
		if (recoil::wasm::core::IsCoreInputRejectedError(error)) {
			LOG_L(L_WARNING, "Core Wasm callin %s skipped in module %s: %s",
				std::string(CallinName(callin)).c_str(),
				std::string(WasmCoreHost::ModuleName(
					recoil::wasm::core::PlanHost(plan))).c_str(),
				error.substr(recoil::wasm::core::kCoreInputRejectedPrefix.size()).c_str());
			error.clear();
		}
		return true;
	}
	spring::benchmark_callins::End(dispatchStage);
	if (error.empty())
		return false;
	// Only the failure path pays for building a message.
	error = "Core Wasm callin " + std::string(CallinName(callin)) + " failed in module " +
		std::string(WasmCoreHost::ModuleName(
			recoil::wasm::core::PlanHost(plan))) + ": " + error;
	return false;
}

} // namespace

void WasmInterfaceSystem::CoreSubscriberIndex::Rebuild(
	const std::vector<CoreModuleRecord>& modules, bool renderOnly)
{
	plans.clear();
	routes.fill(CallinRoute{});

	// Group subscribers by (callin, environment) so a dispatch reads one
	// contiguous span and never re-tests the generated environment mask or the
	// per-module callin bitset.
	for (std::size_t ordinal = 1; ordinal < CORE_CALLIN_COUNT; ++ordinal) {
		const auto callin = static_cast<WasmCoreCallin>(ordinal);
		const CoreCallinPolicy& policy = CallinPolicy(callin);
		if (!policy.valid)
			continue;
		// Fold the compile-time policy into the routing line so no dispatch has
		// to read the policy tables at all.
		CallinRoute& route = routes[ordinal];
		const recoil::wasm::core::UiCallinPolicy& uiPolicy =
			recoil::wasm::core::UI_CALLIN_POLICIES[ordinal];
		route.valid = true;
		route.aggregation = policy.aggregation;
		route.resultKind = policy.resultKind;
		route.uiNeedsFilter = uiPolicy.handler != nullptr;
		route.uiContributesResult = uiPolicy.contributesResult;
		for (const WasmEnvironment environment : WasmEnvironmentMatrix::All()) {
			if (renderOnly && WasmEnvironmentMatrix::Policy(environment).synced)
				continue;
			const std::uint32_t bit = 1u << static_cast<std::uint32_t>(environment);
			if ((policy.environmentMask & WasmEnvironmentMatrix::ApiMask(environment)) == 0)
				continue;
			Range& range = route.perEnvironment[static_cast<std::size_t>(environment)];
			range.begin = static_cast<std::uint32_t>(plans.size());
			for (const CoreModuleRecord& module : modules) {
				if (module.descriptor.environment != environment)
					continue;
				WasmCoreHost* host = module.host != nullptr
					? module.host
					: WasmCoreHost::ModuleHandle(module.descriptor.name);
				if (host == nullptr || WasmCoreHost::ModuleFaulted(module.descriptor.name))
					continue;
				const auto* plan = WasmCoreHost::ModulePlan(host, callin);
				if (plan == nullptr)
					continue;
				plans.push_back(plan);
				++range.count;
			}
			if (range.count != 0)
				route.environmentMask |= bit;
		}
	}
}

const WasmInterfaceSystem::CoreSubscriberIndex::CallinRoute&
WasmInterfaceSystem::CoreSubscriberIndex::Route(WasmCoreCallin callin) const
{
	const std::size_t slot = static_cast<std::size_t>(callin);
	return routes[slot < routes.size() ? slot : 0u];
}

std::span<const recoil::wasm::core::WasmCoreDispatchPlan* const>
WasmInterfaceSystem::CoreSubscriberIndex::Plans(
	const CallinRoute& route, WasmEnvironment environment) const
{
	const Range& range = route.perEnvironment[static_cast<std::size_t>(environment)];
	return {plans.data() + range.begin, range.count};
}

const WasmInterfaceSystem::CoreSubscriberIndex& WasmInterfaceSystem::Subscribers()
{
	// A module that dropped a callin (DropCurrentCallin) leaves the lists once no callin runs on
	// this thread, so that no dispatch is walking them.
	const bool idle = callin_interest::Idle();
	if (SimRenderBridge::IsSimThread()) {
		if (idle && WasmCoreHost::TakeDroppedCallins(true))
			simSubscribers.Rebuild(simModules);
		return simSubscribers;
	}
	const bool renderOnly = SimRenderBridge::IsRunning();
	if (idle && WasmCoreHost::TakeDroppedCallins(false))
		coreSubscribersDirty = true;
	if (idle && !renderOnly && WasmCoreHost::TakeDroppedCallins(true))
		coreSubscribersDirty = true;
	if (coreSubscribersDirty || renderOnlySubscribers != renderOnly) {
		coreSubscribers.Rebuild(coreModules, renderOnly);
		renderOnlySubscribers = renderOnly;
		coreSubscribersDirty = false;
		if (renderOnly) {
			for (std::size_t i = 0; i < renderSubscribers.size(); ++i) {
				const auto& route = coreSubscribers.Route(static_cast<WasmCoreCallin>(i));
				renderSubscribers[i].store(route.environmentMask != 0, std::memory_order_relaxed);
			}
		}
	}
	return coreSubscribers;
}

bool WasmInterfaceSystem::PrepareOverlap()
{
	for (const CoreModuleRecord& module : coreModules) {
		if (!WasmCoreHost::SupportsOverlap(module.host))
			return false;
	}
	simModules.clear();
	for (const auto& module : coreModules) {
		if (WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced) {
			CoreModuleRecord copy;
			copy.descriptor.name = module.descriptor.name;
			copy.descriptor.environment = module.descriptor.environment;
			copy.descriptor.order = module.descriptor.order;
			copy.descriptor.archive = module.descriptor.archive;
			copy.descriptor.interfaceVersion = module.descriptor.interfaceVersion;
			copy.identity = module.identity;
			copy.host = module.host;
			simModules.push_back(std::move(copy));
		} else if (unitScriptEngine != nullptr) {
			// An overlapping unsynced module has no CUS transport and can be
			// unloaded on the render thread. Retire it from the sim tick list.
			unitScriptEngine->RemoveCusBackend(module.host);
		}
	}
	simSubscribers.Rebuild(simModules);
	coreSubscribers.Rebuild(coreModules, true);
	renderOnlySubscribers = true;
	coreSubscribersDirty = false;
	for (std::size_t i = 0; i < renderSubscribers.size(); ++i) {
		const auto& route = coreSubscribers.Route(static_cast<WasmCoreCallin>(i));
		renderSubscribers[i].store(route.environmentMask != 0, std::memory_order_relaxed);
	}
	return true;
}

void WasmInterfaceSystem::InvalidateSubscribers()
{
	coreSubscribersDirty = true;
	// Only the render thread rebuilds this dispatch index during overlap.
	if (SimRenderBridge::IsRunning())
		(void)Subscribers();
}

bool WasmInterfaceSystem::CoreSubscriberIndex::Covered(
	const recoil::wasm::core::WasmCoreDispatchPlan* plan, WasmEnvironment environment,
	WasmCoreCallin coveredBy) const
{
	if (coveredBy == WasmCoreCallin::Invalid)
		return false;
	for (const auto* other : Plans(Route(coveredBy), environment)) {
		if (other->host == plan->host)
			return true;
	}
	return false;
}

bool WasmInterfaceSystem::HasSubscribersNotCoveredBy(WasmCoreCallin callin, WasmCoreCallin coveredBy)
{
	const CoreSubscriberIndex& subscribers = Subscribers();
	const CoreSubscriberIndex::CallinRoute& route = subscribers.Route(callin);
	for (const WasmEnvironment environment : WasmEnvironmentMatrix::All()) {
		if ((route.environmentMask & (1u << static_cast<std::uint32_t>(environment))) == 0)
			continue;
		for (const auto* plan : subscribers.Plans(route, environment)) {
			if (!subscribers.Covered(plan, environment, coveredBy))
				return true;
		}
	}
	return false;
}

bool WasmInterfaceSystem::DispatchOwnCoreCallin(WasmCoreCallin callin,
	const void* query, bool synced, void* nativeResult, bool& handled,
	std::string& error, WasmCoreCallin coveredBy)
{
	handled = false;
	WasmInterfaceSystem* system = this;
	const bool onSimThread = SimRenderBridge::IsSimThread();
	auto& modules = onSimThread ? system->simModules : system->coreModules;
	if (modules.empty() && !onSimThread)
		return true;
	if (callin == WasmCoreCallin::Invalid)
		return true;

	// Budgets are frame-scoped rather than call-scoped. Reset every synced
	// instance at BeginSyncedJobsFrame (before result delivery) and every
	// unsynced/UI instance immediately before the Update boundary. GameFrame is
	// also broadcast to unsynced worlds below, so their budget must be reset at
	// the same boundary before that broadcast runs.
	if (synced && callin == WasmCoreCallin::GameFrame && !onSimThread) {
		if (!system->ResetBudgetWindow(false, error))
			return false;
	}
	// Each system pumps only its own modules, even when several UI/menu/gadget
	// systems coexist. Keep the window open through Update, then seal on every
	// return path; input/draw callbacks submit into the next window.
	struct UpdateJobsScope {
		std::span<CoreModuleRecord> modules;
		std::size_t begun = 0;
		~UpdateJobsScope() {
			for (std::size_t i = 0; i < begun; ++i)
				if (!WasmEnvironmentMatrix::Policy(modules[i].descriptor.environment).synced)
					WasmCoreHost::EndUnsyncedJobsUpdate(modules[i].host);
		}
	} updateJobs{modules};
	if (!onSimThread && !synced && (callin == WasmCoreCallin::Update || callin == CoreCallinOf("DrawLoadScreen"))) {
		for (CoreModuleRecord& module: modules) {
			if (WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced) {
				++updateJobs.begun;
				continue;
			}
			if (module.host == nullptr)
				module.host = WasmCoreHost::ModuleHandle(module.descriptor.name);
			if (!WasmCoreHost::BeginUnsyncedJobsUpdate(module.host, error))
				return false;
			++updateJobs.begun;
		}
	}

	const auto selectionStage = spring::benchmark_callins::BeginStage(
		spring::benchmark_callins::Stage::CoreSelection);

	// Which worlds this dispatch may reach is fixed by the callin id and the
	// loaded module set, so the common "nobody implements this" case costs one
	// mask test and never builds an invocation list or a UI perspective.
	static constexpr std::uint32_t syncedBits =
		(1u << static_cast<std::uint32_t>(WasmEnvironment::RulesSynced)) |
		(1u << static_cast<std::uint32_t>(WasmEnvironment::GaiaSynced));
	static constexpr std::uint32_t unsyncedBits =
		(1u << static_cast<std::uint32_t>(WasmEnvironment::RulesUnsynced)) |
		(1u << static_cast<std::uint32_t>(WasmEnvironment::GaiaUnsynced));
	static constexpr std::uint32_t uiBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::UI);
	static constexpr std::uint32_t menuBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::Menu);
	static constexpr std::uint32_t introBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::Intro);
	static constexpr std::uint32_t allBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::All);
	static constexpr std::uint32_t standaloneBits = uiBit | menuBit | introBit | allBit;

	// Synced-originated event callins are broadcasts. Lua sends their event
	// half to both the synced and unsynced gadget handles, in that order. The
	// Lua message bridges use the same boolean to select one side, so keep
	// those targeted. The generated environment mask still decides whether a
	// particular callin exists in either world.
	// CollectGarbage is targeted too: `synced` is the simulation's collection, for the synced
	// worlds alone; the local one (idle time, the GC setting) reaches the others.
	const bool syncedGarbage = synced && callin == CoreCallinOf("CollectGarbage");
	const bool broadcastSyncedEvent = synced &&
		callin != CoreCallinOf("HandleLuaCall") &&
		callin != CoreCallinOf("HandleLuaMsg") &&
		!syncedGarbage;

	const auto hasRenderSubscriber = [this](WasmCoreCallin id) {
		return renderSubscribers[static_cast<std::size_t>(id)].load(std::memory_order_relaxed) ||
			(nativeSystem != nullptr && nativeSystem->HasDeferredNativeSubscriber(id));
	};

	// On the dedicated Sim thread, queue unsynced-targeted HandleLuaMsg and the
	// unsynced + UI half of synced broadcast events for replay on the Render thread,
	// and dispatch ONLY synced worlds here.
	if (onSimThread && !synced) {
		const auto ordinal = static_cast<std::uint32_t>(callin);
		if (hasRenderSubscriber(callin) && query != nullptr) {
			if (callin == CoreCallinOf("HandleLuaMsg")) {
				const auto* q = static_cast<const HandleLuaMsgQuery*>(query);
				const std::size_t extraLen = q->data != nullptr && q->dataLength > 0 ? q->dataLength : 0;
				SimRenderBridge::QueueDeferredWasmEvent(ordinal, q, sizeof(*q), q->data, extraLen);
			} else if (callin == CoreCallinOf("Pong")) {
				SimRenderBridge::QueueDeferredWasmEvent(ordinal, query, sizeof(PongQuery));
			} else if (callin == CoreCallinOf("GameProgress")) {
				SimRenderBridge::QueueDeferredWasmEvent(ordinal, query, sizeof(GameProgressQuery));
			} else if (callin == CoreCallinOf("RenderUnitDestroyed")) {
				SimRenderBridge::QueueDeferredWasmEvent(ordinal, query, sizeof(RenderUnitDestroyedQuery));
				SimRenderBridge::CaptureDeferredEventObjects(static_cast<const RenderUnitDestroyedQuery*>(query)->unitID, -1, -1, -1);
			}
		}
		spring::benchmark_callins::End(selectionStage);
		return true;
	}

	const auto deferBroadcast = [&] {
		// (the simulation's collection, on the simulation thread, is the overlapping render
		// thread's collection too: replayed there for the other worlds, as before)
		if (!onSimThread || !(broadcastSyncedEvent || syncedGarbage))
			return;

		if (hasRenderSubscriber(callin) ||
			callin == CoreCallinOf("UnitDestroyed") ||
			callin == CoreCallinOf("FeatureDestroyed") ||
			callin == CoreCallinOf("ProjectileDestroyed"))
		{
			const auto queuePod = [&]<typename Query>(const Query* value) {
				SimRenderBridge::QueueDeferredWasmEvent(static_cast<std::uint32_t>(callin), value, sizeof(Query));
				int unit = -1, other = -1, attacker = -1, feature = -1;
				if constexpr (requires { value->unitID; }) unit = value->unitID;
				if constexpr (requires { value->unitID1; }) unit = value->unitID1;
				if constexpr (requires { value->otherUnitID; }) other = value->otherUnitID;
				if constexpr (requires { value->unitID2; }) other = value->unitID2;
				if constexpr (requires { value->builderID; }) other = value->builderID;
				if constexpr (requires { value->transportID; }) other = value->transportID;
				if constexpr (requires { value->factoryID; }) other = value->factoryID;
				if constexpr (requires { value->attackerID; }) attacker = value->attackerID;
				if constexpr (requires { value->featureID; }) feature = value->featureID;
				if (unit >= 0 || other >= 0 || attacker >= 0 || feature >= 0)
					SimRenderBridge::CaptureDeferredEventObjects(unit, other, attacker, feature);
			};
			if (callin == WasmCoreCallin::GameFrame)                  queuePod(static_cast<const GameFrameQuery*>(query));
			else if (callin == CoreCallinOf("GameFramePost"))         queuePod(static_cast<const GameFramePostQuery*>(query));
			else if (callin == CoreCallinOf("CollectGarbage"))        queuePod(static_cast<const CollectGarbageQuery*>(query));
			else if (callin == CoreCallinOf("GameID")) {
				const auto* q = static_cast<const GameIDQuery*>(query);
				SimRenderBridge::QueueDeferredWasmEvent(static_cast<std::uint32_t>(callin),
					q, sizeof(*q), q->gameID, q->numBytes);
			}
			else if (callin == CoreCallinOf("UnitCreated"))           queuePod(static_cast<const UnitCreatedQuery*>(query));
			else if (callin == CoreCallinOf("UnitDestroyed"))         queuePod(static_cast<const UnitDestroyedQuery*>(query));
			else if (callin == CoreCallinOf("UnitDamaged"))           queuePod(static_cast<const UnitDamagedQuery*>(query));
			else if (callin == CoreCallinOf("UnitFinished"))          queuePod(static_cast<const UnitFinishedQuery*>(query));
			else if (callin == CoreCallinOf("UnitFromFactory"))       queuePod(static_cast<const UnitFromFactoryQuery*>(query));
			else if (callin == CoreCallinOf("UnitCommand")) {
				const auto* q = static_cast<const UnitCommandQuery*>(query);
				SimRenderBridge::QueueDeferredWasmEvent(static_cast<std::uint32_t>(callin),
					q, sizeof(UnitCommandQuery),
					q->command.params, q->command.numParams * sizeof(float));
				SimRenderBridge::CaptureDeferredEventObjects(q->unitID, -1, -1, -1);
			}
			else if (callin == CoreCallinOf("UnitCmdDone")) {
				const auto* q = static_cast<const UnitCmdDoneQuery*>(query);
				SimRenderBridge::QueueDeferredWasmEvent(static_cast<std::uint32_t>(callin),
					q, sizeof(UnitCmdDoneQuery),
					q->command.params, q->command.numParams * sizeof(float));
				SimRenderBridge::CaptureDeferredEventObjects(q->unitID, -1, -1, -1);
			}
			else if (callin == CoreCallinOf("UnitGiven"))             queuePod(static_cast<const UnitGivenQuery*>(query));
			else if (callin == CoreCallinOf("UnitTaken"))             queuePod(static_cast<const UnitTakenQuery*>(query));
			else if (callin == CoreCallinOf("UnitIdle"))              queuePod(static_cast<const UnitIdleQuery*>(query));
			else if (callin == CoreCallinOf("UnitStunned"))           queuePod(static_cast<const UnitStunnedQuery*>(query));
			else if (callin == CoreCallinOf("UnitCloaked") || callin == CoreCallinOf("UnitDecloaked"))
				queuePod(static_cast<const UnitCloakEventQuery*>(query));
			else if (callin == CoreCallinOf("UnitLoaded"))            queuePod(static_cast<const UnitLoadedQuery*>(query));
			else if (callin == CoreCallinOf("UnitUnloaded"))          queuePod(static_cast<const UnitUnloadedQuery*>(query));
			else if (callin == CoreCallinOf("UnitExperience"))        queuePod(static_cast<const UnitExperienceQuery*>(query));
			else if (callin == CoreCallinOf("UnitReverseBuilt"))      queuePod(static_cast<const UnitReverseBuiltQuery*>(query));
			else if (callin == CoreCallinOf("UnitConstructionDecayed")) queuePod(static_cast<const UnitConstructionDecayedQuery*>(query));
			else if (callin == CoreCallinOf("UnitHarvestStorageFull")) queuePod(static_cast<const UnitHarvestStorageFullQuery*>(query));
			else if (callin == CoreCallinOf("StockpileChanged"))      queuePod(static_cast<const StockpileChangedQuery*>(query));
			else if (callin == CoreCallinOf("UnitMoved") || callin == CoreCallinOf("UnitMoveFailed") ||
				callin == CoreCallinOf("UnitArrivedAtGoal"))
				queuePod(static_cast<const UnitMoveEventQuery*>(query));
			else if (callin == CoreCallinOf("UnitEnteredAir") || callin == CoreCallinOf("UnitLeftAir") ||
				callin == CoreCallinOf("UnitEnteredWater") || callin == CoreCallinOf("UnitLeftWater") ||
				callin == CoreCallinOf("UnitEnteredUnderwater") || callin == CoreCallinOf("UnitLeftUnderwater"))
				queuePod(static_cast<const UnitMovementClassEventQuery*>(query));
			else if (callin == CoreCallinOf("UnitSeismicPing"))       queuePod(static_cast<const UnitSeismicPingQuery*>(query));
			else if (callin == CoreCallinOf("UnitUnitCollision"))     queuePod(static_cast<const UnitUnitCollisionQuery*>(query));
			else if (callin == CoreCallinOf("UnitFeatureCollision"))  queuePod(static_cast<const UnitFeatureCollisionQuery*>(query));
			else if (callin == CoreCallinOf("Explosion")) {
				const auto* q = static_cast<const ExplosionQuery*>(query);
				const float3 position{q->pos.x, q->pos.y, q->pos.z};
				SimRenderBridge::QueueDeferredProjectileEvent(static_cast<std::uint32_t>(callin), q, sizeof(*q), q->projectileID);
				SimRenderBridge::CaptureDeferredEventObjects(q->ownerID, -1, -1, -1, &position);
			}
			else if (callin == CoreCallinOf("UnitEnteredLos") || callin == CoreCallinOf("UnitLeftLos") ||
				callin == CoreCallinOf("UnitEnteredRadar") || callin == CoreCallinOf("UnitLeftRadar"))
				queuePod(static_cast<const UnitLosEventQuery*>(query));
			else if (callin == CoreCallinOf("FeatureCreated"))        queuePod(static_cast<const FeatureCreatedQuery*>(query));
			else if (callin == CoreCallinOf("FeatureDestroyed"))      queuePod(static_cast<const FeatureDestroyedQuery*>(query));
			else if (callin == CoreCallinOf("FeatureDamaged"))        queuePod(static_cast<const FeatureDamagedQuery*>(query));
			else if (callin == CoreCallinOf("FeatureMoved"))          queuePod(static_cast<const FeatureMovedQuery*>(query));
			else if (callin == CoreCallinOf("ProjectileCreated") || callin == CoreCallinOf("ProjectileDestroyed")) {
				const auto* q = static_cast<const ProjectileEventQuery*>(query);
				SimRenderBridge::QueueDeferredProjectileEvent(static_cast<std::uint32_t>(callin), q, sizeof(*q), q->projectileID);
				SimRenderBridge::CaptureDeferredEventObjects(q->ownerID, -1, -1, -1);
			}
			else if (callin == CoreCallinOf("TeamDied"))              queuePod(static_cast<const TeamDiedQuery*>(query));
			else if (callin == CoreCallinOf("TeamChanged"))           queuePod(static_cast<const TeamChangedQuery*>(query));
			else if (callin == CoreCallinOf("PlayerChanged"))         queuePod(static_cast<const PlayerChangedQuery*>(query));
			else if (callin == CoreCallinOf("PlayerAdded"))           queuePod(static_cast<const PlayerAddedQuery*>(query));
			else if (callin == CoreCallinOf("PlayerRemoved"))         queuePod(static_cast<const PlayerRemovedQuery*>(query));
			else if (callin == CoreCallinOf("GamePaused"))            queuePod(static_cast<const GamePausedQuery*>(query));
			else if (callin == CoreCallinOf("GameOver")) {
				const auto* q = static_cast<const GameOverEventQuery*>(query);
				SimRenderBridge::QueueDeferredWasmEvent(static_cast<std::uint32_t>(callin),
					q, sizeof(GameOverEventQuery),
					q->winningAllyTeams, q->count * sizeof(std::uint8_t));
			}
		}
	};

	const std::uint32_t eventBits = onSimThread
		? (synced ? syncedBits : 0u)
		: (broadcastSyncedEvent
			? (syncedBits | unsyncedBits)
			: (synced ? syncedBits : unsyncedBits));

	const CoreSubscriberIndex& subscribers = system->Subscribers();
	const CoreSubscriberIndex::CallinRoute& route = subscribers.Route(callin);
	const std::uint32_t allowedStandalone = (onSimThread || syncedGarbage) ? 0u : standaloneBits;
	const std::uint32_t reachable =
		route.environmentMask & (eventBits | allowedStandalone);
	if (reachable == 0) {
		deferBroadcast();
		spring::benchmark_callins::End(selectionStage);
		return true;
	}

	static constexpr std::array<WasmEnvironment, 2> syncedEnvironments{
		WasmEnvironment::RulesSynced, WasmEnvironment::GaiaSynced};
	static constexpr std::array<WasmEnvironment, 2> unsyncedEnvironments{
		WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced};
	static constexpr std::array<WasmEnvironment, 4> broadcastEnvironments{
		WasmEnvironment::RulesSynced, WasmEnvironment::GaiaSynced,
		WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced};
	const auto primary = (broadcastSyncedEvent && !onSimThread)
		? std::span<const WasmEnvironment>(broadcastEnvironments)
		: (synced
			? std::span<const WasmEnvironment>(syncedEnvironments)
			: std::span<const WasmEnvironment>(unsyncedEnvironments));

	// Callins that discard guest return values — every draw and frame event
	// among them — need no invocation list and no aggregation state. Run them
	// straight off the routing line already loaded above.
	if (route.aggregation == CoreAggregation::Ignore) {
		spring::benchmark_callins::End(selectionStage);
		const auto aggregationStage = spring::benchmark_callins::BeginStage(
			spring::benchmark_callins::Stage::CoreAggregation);
		bool success = system->DispatchIgnoredCallin(callin, route, query, reachable,
			primary, handled, error, coveredBy);
		deferBroadcast();
		spring::benchmark_callins::End(aggregationStage);
		if (WasmCoreHost::PendingFaults() != 0) {
			if (onSimThread)
				system->RemoveFaultedSyncedBackends();
			else if (!SimRenderBridge::IsRunning())
				system->RemoveFaultedModules();
		}
		return success;
	}

	std::array<CoreCallinInvocation, 8> invocations{};
	std::size_t invocationCount = 0;
	for (const WasmEnvironment environment : primary) {
		if ((reachable & (1u << static_cast<std::uint32_t>(environment))) != 0)
			invocations[invocationCount++] = {environment, query, true};
	}

	recoil::wasm::core::UiCallinFilter uiFilter;
	if ((reachable & uiBit) != 0) {
		bool includeUi = true;
		const void* uiQuery = query;
		if (route.uiNeedsFilter &&
			!uiFilter.Prepare(callin, query, includeUi, uiQuery, error))
			return false;
		if (includeUi) {
			invocations[invocationCount++] = {WasmEnvironment::UI, uiQuery,
				route.uiContributesResult};
		}
	}

	if ((reachable & menuBit) != 0)
		invocations[invocationCount++] = {WasmEnvironment::Menu, query, true};
	if ((reachable & introBit) != 0)
		invocations[invocationCount++] = {WasmEnvironment::Intro, query, true};

	if ((reachable & allBit) != 0)
		invocations[invocationCount++] = {WasmEnvironment::All, query, true};

	if (invocationCount == 0) {
		deferBroadcast();
		spring::benchmark_callins::End(selectionStage);
		return true;
	}

	spring::benchmark_callins::End(selectionStage);
	const auto aggregationStage = spring::benchmark_callins::BeginStage(
		spring::benchmark_callins::Stage::CoreAggregation);
	const bool success = system->DispatchCoreCallin(callin,
		std::span<const CoreCallinInvocation>(invocations.data(), invocationCount),
		nativeResult, handled, error, coveredBy);
	deferBroadcast();
	spring::benchmark_callins::End(aggregationStage);

	// Faults are rare. Only pay for the sweep when one actually happened.
	if (WasmCoreHost::PendingFaults() != 0) {
		if (onSimThread)
			system->RemoveFaultedSyncedBackends();
		else if (!SimRenderBridge::IsRunning())
			system->RemoveFaultedModules();
	}
	return success;
}

bool WasmInterfaceSystem::DispatchIgnoredCallin(WasmCoreCallin callin,
	const CoreSubscriberIndex::CallinRoute& route, const void* query,
	std::uint32_t reachable, std::span<const WasmEnvironment> primary,
	bool& handled, std::string& error, WasmCoreCallin coveredBy)
{
	const CoreSubscriberIndex& subscribers = Subscribers();
	const auto run = [&](WasmEnvironment environment, const void* environmentQuery) {
		for (const auto* plan : subscribers.Plans(route, environment)) {
			if (subscribers.Covered(plan, environment, coveredBy))
				continue;
			handled = true;
			if (!DispatchCoreModule(plan, callin, environmentQuery, nullptr, error))
				return false;
		}
		return true;
	};

	for (const WasmEnvironment environment : primary) {
		if ((reachable & (1u << static_cast<std::uint32_t>(environment))) == 0)
			continue;
		if (!run(environment, query))
			return false;
	}

	static constexpr std::uint32_t uiBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::UI);
	if ((reachable & uiBit) != 0) {
		if (!route.uiNeedsFilter) {
			if (!run(WasmEnvironment::UI, query))
				return false;
		} else {
			recoil::wasm::core::UiCallinFilter uiFilter;
			bool includeUi = true;
			const void* uiQuery = query;
			if (!uiFilter.Prepare(callin, query, includeUi, uiQuery, error))
				return false;
			if (includeUi && !run(WasmEnvironment::UI, uiQuery))
				return false;
		}
	}

	static constexpr std::uint32_t menuBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::Menu);
	static constexpr std::uint32_t introBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::Intro);
	if ((reachable & menuBit) != 0) {
		if (!run(WasmEnvironment::Menu, query))
			return false;
	}
	if ((reachable & introBit) != 0) {
		if (!run(WasmEnvironment::Intro, query))
			return false;
	}
	static constexpr std::uint32_t allBit =
		1u << static_cast<std::uint32_t>(WasmEnvironment::All);
	if ((reachable & allBit) != 0 && !run(WasmEnvironment::All, query))
		return false;
	return true;
}

bool WasmInterfaceSystem::ResetBudgetWindow(bool synced, std::string& error)
{
	auto& modules = SimRenderBridge::IsSimThread() ? simModules : coreModules;
	for (CoreModuleRecord& module : modules) {
		if (WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced != synced)
			continue;
		if (module.host == nullptr)
			module.host = WasmCoreHost::ModuleHandle(module.descriptor.name);
		std::string resetError;
		if (!WasmCoreHost::ResetBudget(module.host, resetError)) {
			error = "Core Wasm budget reset failed for module " + module.descriptor.name + ": " + resetError;
			WasmCoreHost::FaultModule(module.descriptor.name, error);
			return false;
		}
	}
	return true;
}

void WasmInterfaceSystem::RemoveFaultedSyncedBackends()
{
	if (unitScriptEngine == nullptr)
		return;
	for (const CoreModuleRecord& module : simModules) {
		if (WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced &&
			module.host != nullptr && unitScriptEngine->HasCusBackend(module.host) &&
			WasmCoreHost::ModuleFaulted(module.descriptor.name))
			unitScriptEngine->RemoveCusBackend(module.host);
	}
}

void WasmInterfaceSystem::RemoveFaultedModules()
{
	if (SimRenderBridge::IsSimThread())
		return;
	const bool overlapping = SimRenderBridge::IsRunning();
	const auto shouldRemove = [overlapping](const CoreModuleRecord& module) {
		// Faulted synced hosts stay inert until teardown. Their CUS backends
		// are retired on the worker at a synced dispatch boundary.
		return (!overlapping || !WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced) &&
			WasmCoreHost::ModuleFaulted(module.descriptor.name);
	};
	if (!overlapping && unitScriptEngine != nullptr) {
		for (const CoreModuleRecord& module : coreModules) {
			if (shouldRemove(module))
				unitScriptEngine->RemoveCusBackend(module.host);
		}
	}
	// Every fault is logged and reported once, whether the module is unloaded
	// now or, a synced one beside the simulation thread, stays inert.
	for (CoreModuleRecord& module : coreModules) {
		if (module.faultReported || !WasmCoreHost::ModuleFaulted(module.descriptor.name))
			continue;
		module.faultReported = true;
		ModuleFaultReport report;
		report.module = module.descriptor.name;
		report.environment = std::string(WasmEnvironmentMatrix::Name(module.descriptor.environment));
		report.synced = WasmEnvironmentMatrix::Policy(module.descriptor.environment).synced;
		report.reason = WasmCoreHost::FaultReason(module.host);
		report.message = WasmCoreHost::AbortMessage(module.host);
		LOG_L(L_WARNING, "Core Wasm module %s was deregistered due to fault: %s",
			report.module.c_str(), report.reason.c_str());
		if (report.reason.find("host-work budget exhausted") != std::string::npos) {
			LOG_L(L_WARNING, "Core Wasm module %s made more than %llu units of engine calls in one "
				"frame (one per call, plus the size of list and string arguments). Spread the "
				"work over frames, or raise the limit with the wasm_host_work_limit mod option.",
				report.module.c_str(),
				static_cast<unsigned long long>(runtime->Config().hostWorkLimit));
		}
		faultReports.push_back(std::move(report));
	}
	for (const CoreModuleRecord& module : coreModules) {
		if (shouldRemove(module) && module.host != nullptr)
			deferredRmlOwners.push_back(module.host);
	}
	bool removed = false;
	for (const CoreModuleRecord& module: coreModules) {
		if (!shouldRemove(module))
			continue;
		// Another system (notably Intro during threaded game loading) must not
		// delete this system's cached handles while it is using them.
		WasmCoreHost::Unload(module.descriptor.name);
		removed = true;
	}
	if (!removed)
		return;
	coreModules.erase(std::remove_if(coreModules.begin(), coreModules.end(),
		[](const CoreModuleRecord& module) {
			return !WasmCoreHost::HasModule(module.descriptor.name);
		}), coreModules.end());
	InvalidateSubscribers();
}

bool WasmInterfaceSystem::HasCoreModules(WasmEnvironment environment) const
{
	const auto& modules = SimRenderBridge::IsSimThread() ? simModules : coreModules;
	return std::any_of(modules.begin(), modules.end(),
		[environment](const CoreModuleRecord& module) {
			return module.descriptor.environment == environment;
		});
}

bool WasmInterfaceSystem::DispatchCoreCallin(WasmCoreCallin callin,
	std::span<const CoreCallinInvocation> invocations,
	void* nativeResult, bool& handled,
	std::string& error, WasmCoreCallin coveredBy)
{
	handled = false;
	const CoreCallinPolicy& policy = CallinPolicy(callin);
	if (!policy.valid) {
		error = "Core Wasm callin has no generated descriptor: " +
			std::string(CallinName(callin));
		return false;
	}
	const CoreAggregation aggregation = policy.aggregation;
	const CoreResultKind resultKind = policy.resultKind;
	if (aggregation == CoreAggregation::Unsupported || resultKind == CoreResultKind::Unsupported) {
		error = "native Core aggregation is not implemented for callin " +
			std::string(CallinName(callin)) + " (result " + policy.descriptor->result +
			", aggregation " + policy.descriptor->aggregation + ")";
		return false;
	}

	const CoreSubscriberIndex& subscribers = Subscribers();
	const CoreSubscriberIndex::CallinRoute& route = subscribers.Route(callin);

	// Most callins — every draw and frame event among them — discard guest
	// return values. Aggregation state for six result shapes is dead work
	// there, so that case never builds any.
	if (aggregation == CoreAggregation::Ignore) {
		for (const CoreCallinInvocation& invocation : invocations) {
			for (const auto* plan : subscribers.Plans(route, invocation.environment)) {
				if (subscribers.Covered(plan, invocation.environment, coveredBy))
					continue;
				handled = true;
				if (!DispatchCoreModule(plan, callin, invocation.query, nullptr, error))
					return false;
			}
		}
		return true;
	}

	bool haveResult = false;
	// An AND folds from true and an OR folds from false. The caller's result
	// struct is an out-parameter it initialized to false, not a seed, so it
	// must not become the identity: seeding an AND from it makes every module
	// result irrelevant and the callin always returns false. Lua folds these
	// from the identity too (ControlIterateDefTrue / ControlIterateDefFalse).
	const bool foldsFromIdentity = aggregation == CoreAggregation::AndFalse ||
		aggregation == CoreAggregation::OrTrue;
	BoolCallinResult boolDefault = {
		.error = nullptr,
		.value = aggregation == CoreAggregation::AndFalse,
	};
	if (nativeResult != nullptr && resultKind == CoreResultKind::Bool && !foldsFromIdentity)
		boolDefault = *static_cast<const BoolCallinResult*>(nativeResult);
	BoolCallinResult boolAggregate = boolDefault;

	IntCallinResult intDefault = {
		.error = nullptr,
		.value = 0,
	};
	if (nativeResult != nullptr && resultKind == CoreResultKind::Int)
		intDefault = *static_cast<const IntCallinResult*>(nativeResult);
	IntCallinResult intAggregate = intDefault;

	DamageCallinResult damageDefault = {
		.error = nullptr,
		.newDamage = 0.0f,
		.impulseMult = 1.0f,
	};
	if (nativeResult != nullptr && resultKind == CoreResultKind::Damage)
		damageDefault = *static_cast<const DamageCallinResult*>(nativeResult);
	DamageCallinResult damageAggregate = damageDefault;

	AllowUnitCreationResult creationDefault = {
		.error = nullptr,
		.allow = true,
		.dropOrder = true,
	};
	if (nativeResult != nullptr && resultKind == CoreResultKind::AllowUnitCreation)
		creationDefault = *static_cast<const AllowUnitCreationResult*>(nativeResult);
	AllowUnitCreationResult creationAggregate = creationDefault;

	std::string stringAggregate;

	for (const CoreCallinInvocation& invocation : invocations) {
		// The subscriber list already excludes modules whose world the callin does
		// not reach and modules that do not export it, so every entry here is a
		// guest that will actually run.
		for (const auto* plan : subscribers.Plans(route, invocation.environment)) {
			if (subscribers.Covered(plan, invocation.environment, coveredBy))
				continue;
			handled = true;
			if (resultKind == CoreResultKind::Bool &&
				(aggregation == CoreAggregation::OrTrue || aggregation == CoreAggregation::AndFalse)) {
				BoolCallinResult moduleResult = boolDefault;
				if (aggregation == CoreAggregation::OrTrue && nativeResult == nullptr)
					moduleResult.value = false;
				if (aggregation == CoreAggregation::AndFalse && nativeResult == nullptr)
					moduleResult.value = true;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						&moduleResult, error))
					return false;
				if (!invocation.contributesResult)
					continue;
				if (aggregation == CoreAggregation::OrTrue)
					boolAggregate.value = boolAggregate.value || moduleResult.value;
				else
					boolAggregate.value = boolAggregate.value && moduleResult.value;
				haveResult = true;
				continue;
			}

			if (resultKind == CoreResultKind::Bool && aggregation == CoreAggregation::First) {
				BoolCallinResult moduleResult = boolDefault;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						&moduleResult, error))
					return false;
				if (invocation.contributesResult && !haveResult) {
					boolAggregate = moduleResult;
					haveResult = true;
				}
				continue;
			}

			if (resultKind == CoreResultKind::Int && aggregation == CoreAggregation::First) {
				IntCallinResult moduleResult = intDefault;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						&moduleResult, error))
					return false;
				if (invocation.contributesResult && !haveResult) {
					intAggregate = moduleResult;
					haveResult = true;
				}
				continue;
			}

			if (resultKind == CoreResultKind::Damage && aggregation == CoreAggregation::First) {
				if (invocation.query == nullptr) {
					error = "Core damage callin dispatch received a null query";
					return false;
				}
				DamageCallinResult moduleResult = damageDefault;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						&moduleResult, error))
					return false;
				if (invocation.contributesResult && !haveResult) {
					damageAggregate = moduleResult;
					haveResult = true;
				}
				continue;
			}

			if (resultKind == CoreResultKind::AllowUnitCreation &&
				aggregation == CoreAggregation::First) {
				AllowUnitCreationResult moduleResult = creationDefault;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						&moduleResult, error))
					return false;
				if (invocation.contributesResult && !haveResult) {
					creationAggregate = moduleResult;
					haveResult = true;
				}
				continue;
			}

			if (resultKind == CoreResultKind::String &&
				aggregation == CoreAggregation::FirstNonEmpty) {
				StringCallinResult moduleResult = {
					.error = nullptr,
					.value = nullptr,
				};
				const bool mayContribute = invocation.contributesResult && !haveResult;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						mayContribute ? &moduleResult : nullptr, error))
					return false;
				if (mayContribute && moduleResult.value != nullptr && moduleResult.value[0] != '\0') {
					stringAggregate.assign(moduleResult.value);
					haveResult = true;
				}
				continue;
			}

			if (resultKind == CoreResultKind::OpaqueFirst && aggregation == CoreAggregation::First) {
				void* moduleResult = nullptr;
				const bool takeResult = invocation.contributesResult && !haveResult;
				if (takeResult)
					moduleResult = nativeResult;
				if (!DispatchCoreModule(plan, callin, invocation.query,
						moduleResult, error))
					return false;
				if (takeResult)
					haveResult = true;
				continue;
			}

			error = "Core Wasm callin policy combination is unsupported: " +
				std::string(CallinName(callin));
			return false;
		}
	}

	if (!handled || !haveResult)
		return true;

	if (resultKind == CoreResultKind::Bool) {
		if (nativeResult != nullptr)
			*static_cast<BoolCallinResult*>(nativeResult) = boolAggregate;
		return true;
	}

	if (resultKind == CoreResultKind::Int) {
		if (nativeResult != nullptr)
			*static_cast<IntCallinResult*>(nativeResult) = intAggregate;
		return true;
	}

	if (resultKind == CoreResultKind::Damage) {
		if (nativeResult != nullptr)
			*static_cast<DamageCallinResult*>(nativeResult) = damageAggregate;
		return true;
	}

	if (resultKind == CoreResultKind::AllowUnitCreation) {
		if (nativeResult != nullptr)
			*static_cast<AllowUnitCreationResult*>(nativeResult) = creationAggregate;
		return true;
	}

	if (resultKind == CoreResultKind::String) {
		std::string& storage = CoreStringResultStorage();
		storage = std::move(stringAggregate);
		if (nativeResult != nullptr) {
			auto* typedResult = static_cast<StringCallinResult*>(nativeResult);
			typedResult->error = nullptr;
			typedResult->value = storage.c_str();
		}
		return true;
	}

	// OpaqueFirst has already written the first contributing native result in place.
	return true;
}

void WasmInterfaceSystem::ReplayDeferredEvents(
	std::span<const SimRenderBridge::DeferredWasmEvent> events)
{
	if (events.empty())
		return;

	std::string error;
	for (const auto& ev : events) {
		const auto callin = static_cast<WasmCoreCallin>(ev.callinOrdinal);
		SimRenderBridge::ProjectileEventSnap projectile;
		const bool hasProjectile = !ev.isSyncedMessage && ev.extraBytes.size() == sizeof(projectile) &&
			(callin == CoreCallinOf("ProjectileCreated") || callin == CoreCallinOf("ProjectileDestroyed") || callin == CoreCallinOf("Explosion"));
		if (hasProjectile)
			std::memcpy(&projectile, ev.extraBytes.data(), sizeof(projectile));
		const SimRenderBridge::ScopedWasmEventReplay replay(ev, hasProjectile ? &projectile : nullptr);

		if (ev.isSyncedMessage) {
			std::string_view sv(
				reinterpret_cast<const char*>(ev.extraBytes.data()),
				ev.extraBytes.size());
			error.clear();
			const bool delivered = nativeSystem != nullptr
				? nativeSystem->DispatchWasmSyncedMessage(sv, error) : DispatchSyncedMessage(sv, error);
			if (!delivered && !error.empty()) {
				LOG_L(L_ERROR, "[SimRenderBridge] Replay RecvFromSynced failed: %s", error.c_str());
			}
			continue;
		}

		if (callin == WasmCoreCallin::GameFrame) {
			error.clear();
			(void)ResetBudgetWindow(false, error);
		}

		const void* queryPtr = ev.queryBytes.empty() ? nullptr : ev.queryBytes.data();
		GameIDQuery gameIdPatched{};
		GameOverEventQuery gameOverPatched{};
		HandleLuaMsgQuery luaMsgPatched{};
		UnitCommandQuery unitCmdPatched{};
		UnitCmdDoneQuery unitCmdDonePatched{};
		if (callin == CoreCallinOf("GameID") && ev.queryBytes.size() == sizeof(GameIDQuery)) {
			gameIdPatched.gameID = ev.extraBytes.empty() ? nullptr : ev.extraBytes.data();
			gameIdPatched.numBytes = static_cast<std::uint32_t>(ev.extraBytes.size());
			queryPtr = &gameIdPatched;
		} else if (callin == CoreCallinOf("GameOver") && ev.queryBytes.size() == sizeof(GameOverEventQuery)) {
			std::memcpy(&gameOverPatched, ev.queryBytes.data(), sizeof(GameOverEventQuery));
			gameOverPatched.winningAllyTeams = ev.extraBytes.empty() ? nullptr : ev.extraBytes.data();
			gameOverPatched.count = static_cast<std::uint32_t>(ev.extraBytes.size());
			queryPtr = &gameOverPatched;
		} else if (callin == CoreCallinOf("HandleLuaMsg") && ev.queryBytes.size() == sizeof(HandleLuaMsgQuery)) {
			std::memcpy(&luaMsgPatched, ev.queryBytes.data(), sizeof(HandleLuaMsgQuery));
			luaMsgPatched.data = ev.extraBytes.empty() ? nullptr : ev.extraBytes.data();
			luaMsgPatched.dataLength = static_cast<std::int32_t>(ev.extraBytes.size());
			queryPtr = &luaMsgPatched;
		} else if (callin == CoreCallinOf("UnitCommand") && ev.queryBytes.size() == sizeof(UnitCommandQuery)) {
			std::memcpy(&unitCmdPatched, ev.queryBytes.data(), sizeof(UnitCommandQuery));
			unitCmdPatched.command.params = ev.extraBytes.empty() ? nullptr
				: reinterpret_cast<const float*>(ev.extraBytes.data());
			unitCmdPatched.command.numParams = static_cast<std::uint32_t>(ev.extraBytes.size() / sizeof(float));
			queryPtr = &unitCmdPatched;
		} else if (callin == CoreCallinOf("UnitCmdDone") && ev.queryBytes.size() == sizeof(UnitCmdDoneQuery)) {
			std::memcpy(&unitCmdDonePatched, ev.queryBytes.data(), sizeof(UnitCmdDoneQuery));
			unitCmdDonePatched.command.params = ev.extraBytes.empty() ? nullptr
				: reinterpret_cast<const float*>(ev.extraBytes.data());
			unitCmdDonePatched.command.numParams = static_cast<std::uint32_t>(ev.extraBytes.size() / sizeof(float));
			queryPtr = &unitCmdDonePatched;
		}

		bool handled = false;
		error.clear();
		if (queryPtr != nullptr) {
			if (!DispatchOwnCoreCallin(callin, queryPtr, false, nullptr, handled, error) && !error.empty()) {
				LOG_L(L_ERROR, "[SimRenderBridge] Replay callin %u failed: %s",
					static_cast<unsigned>(ev.callinOrdinal), error.c_str());
			}
			if (nativeSystem != nullptr)
				nativeSystem->ReplayDeferredNativeCallin(callin, queryPtr);
		}

		if (callin == CoreCallinOf("ProjectileDestroyed") && ev.queryBytes.size() == sizeof(ProjectileEventQuery)) {
			ProjectileEventQuery q{};
			std::memcpy(&q, ev.queryBytes.data(), sizeof(q));
			SimRenderBridge::OnRenderProjectileDestroyed(q.projectileID);
		}
	}
}
