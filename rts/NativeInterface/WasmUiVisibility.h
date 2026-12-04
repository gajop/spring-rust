/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <optional>

class CFeature;
class CProjectile;
class CUnit;
class float3;
struct UnitDef;

namespace SimRenderBridge {
struct UnitSnap;
struct FeatureSnap;
struct ProjectileSnap;
struct RenderSnapshot;
}

namespace WasmUiVisibility {

struct ContextState {
	bool active = false;
	bool fullRead = false;
	int readPlayer = -1;
	int readTeam = -1;
	int readAllyTeam = -1;
};

enum class UnitAccess : std::uint8_t {
	Visible,
	Typed,
	InLos,
	Ally,
};

bool Active();

// The context is deliberately thread-local. Wasm imports execute on the
// engine thread, and nested imports must restore the caller's perspective
// rather than inheriting a stale UI read context.
class ScopedContext {
public:
	explicit ScopedContext(bool enabled);
	~ScopedContext();

	ScopedContext(const ScopedContext&) = delete;
	ScopedContext& operator=(const ScopedContext&) = delete;

private:
	ContextState previous;
};

// Unlike ScopedContext(false), this leaves an existing perspective untouched
// when disabled. Core host imports use it so non-UI modules neither pay for a
// thread-local context swap nor accidentally widen a nested UI perspective.
// If an outer Core callin already installed the UI perspective, nested imports
// reuse it instead of saving/rebuilding the same thread-local state each time.
class ConditionalScopedContext {
public:
	explicit ConditionalScopedContext(bool enabled)
	{
		if (enabled && !Active())
			context.emplace(true);
	}

	ConditionalScopedContext(const ConditionalScopedContext&) = delete;
	ConditionalScopedContext& operator=(const ConditionalScopedContext&) = delete;

private:
	std::optional<ScopedContext> context;
};

bool FullRead();
int ReadPlayer();
int ReadTeam();
int ReadAllyTeam();

bool UnitPasses(const CUnit* unit, UnitAccess access);
bool IsUnitVisible(const CUnit* unit);
bool IsUnitInLos(const CUnit* unit);
bool IsUnitTyped(const CUnit* unit);
bool IsUnitAlly(const CUnit* unit);
const UnitDef* EffectiveUnitDef(const CUnit* unit);
// Lua's general object parsers use visible (LOS or radar) access. Callers
// must still state that policy explicitly so a newly added field cannot
// silently inherit a weaker visibility check.
const CUnit* FindUnit(int unitID, UnitAccess access);

bool IsFeatureVisible(const CFeature* feature);
const CFeature* FindFeature(int featureID);

bool IsProjectileVisible(const CProjectile* projectile);
const CProjectile* FindProjectile(int projectileID);
bool IsPositionVisible(const float3& position);

bool IsTeamVisible(int teamID);
bool IsAllyTeamVisible(int allyTeamID);
bool IsPlayerVisible(int playerID);

// LuaUI may only ask for its own LOS perspective unless it has full view.
bool IsLosPerspectiveAllowed(int allyTeamID);

// The current LuaUI perspective's rules-param mask for an object. The
// returned mask is the same mask used by LuaRulesParams::PushRulesParams.
int UnitRulesParamMask(const CUnit* unit);
int FeatureRulesParamMask(const CFeature* feature);
bool RulesParamVisible(int paramLos, int allowedMask);

// Snapshot-backed overloads for SimRenderOverlap mode (never touch live sim pointers).
bool IsUnitAlly(const SimRenderBridge::UnitSnap& unit);
bool IsUnitVisible(const SimRenderBridge::UnitSnap& unit);
bool IsUnitInLos(const SimRenderBridge::UnitSnap& unit);
bool IsUnitTyped(const SimRenderBridge::UnitSnap& unit);
bool UnitPasses(const SimRenderBridge::UnitSnap& unit, UnitAccess access);
const UnitDef* EffectiveUnitDef(const SimRenderBridge::UnitSnap& unit);
const SimRenderBridge::UnitSnap* FindUnitSnap(const SimRenderBridge::RenderSnapshot& snap, int unitID, UnitAccess access, bool includeDying = false);

bool IsFeatureVisible(const SimRenderBridge::FeatureSnap& feature);
const SimRenderBridge::FeatureSnap* FindFeatureSnap(const SimRenderBridge::RenderSnapshot& snap, int featureID, bool includeDying = false);

bool IsProjectileVisible(const SimRenderBridge::ProjectileSnap& projectile, const SimRenderBridge::RenderSnapshot& snap);
const SimRenderBridge::ProjectileSnap* FindProjectileSnap(const SimRenderBridge::RenderSnapshot& snap, int projectileID);

int UnitRulesParamMask(const SimRenderBridge::UnitSnap& unit, const SimRenderBridge::RenderSnapshot& snap);
int FeatureRulesParamMask(const SimRenderBridge::FeatureSnap& feature, const SimRenderBridge::RenderSnapshot& snap);
float3 EffectiveUnitErrorVector(const SimRenderBridge::UnitSnap& unit, const SimRenderBridge::RenderSnapshot& snap);

} // namespace WasmUiVisibility
