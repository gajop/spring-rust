/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// The columns calls themselves, shared by the Core Wasm `spring:columns` imports
// (WasmCoreColumnsBindings.cpp: guest memory checked and viewed, the import's
// budget charged) and the native interface's ColumnsApi (COLUMNS_API below: a
// native module's own memory), so both run the same code on host pointers.
//
// A synced caller (no visibility filter, no render snapshot) reads and writes
// the units directly (WasmCoreColumnsDirect.cpp); elsewhere, and where no
// direct access is installed (the binding tests), every entry runs the per-unit
// native call. Pointers need not be aligned: values are copied in and out.

#include "WasmCoreColumns.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "NativeInterface/NativeInterface.h"
#include "Sim/Misc/GlobalConstants.h"
#include "WasmCoreAbi.h"

namespace recoil::wasm::core::columns {

const Direct* direct = nullptr;

namespace {

constexpr std::uint8_t InternalOrderOption = 1u << 3;

bool Failed(const Error* error) { return error != nullptr; }

std::int32_t Load(const std::uint8_t* column, std::uint32_t i)
{
	std::int32_t value;
	std::memcpy(&value, column + std::size_t(i) * 4, 4);
	return value;
}

float LoadF32(const std::uint8_t* column, std::uint32_t i)
{
	float value;
	std::memcpy(&value, column + std::size_t(i) * 4, 4);
	return value;
}

// Reads entry `i` into the planes; false where the per-unit call errs.
bool ReadUnit(const NativeInterface& native, UnitColumn property, std::int32_t unit,
	std::int32_t arg, const Planes& out, std::uint32_t i)
{
	switch (property) {
		case UnitColumn::Position:
		case UnitColumn::MidPosition:
		case UnitColumn::AimPosition: {
			GetUnitPositionQuery query{};
			query.unitID = unit;
			query.options.midPos = property == UnitColumn::MidPosition;
			query.options.aimPos = property == UnitColumn::AimPosition;
			GetUnitPositionResult result{};
			native.unitsInfo->GetUnitPosition(&query, &result);
			if (Failed(result.error)) return false;
			out.F32(0, i, result.position.x);
			out.F32(1, i, result.position.y);
			out.F32(2, i, result.position.z);
			return true;
		}
		case UnitColumn::Velocity: {
			GetUnitVelocityQuery query{unit};
			GetUnitVelocityResult result{};
			native.unitsInfo->GetUnitVelocity(&query, &result);
			if (Failed(result.error)) return false;
			out.F32(0, i, result.velocity.x);
			out.F32(1, i, result.velocity.y);
			out.F32(2, i, result.velocity.z);
			return true;
		}
		case UnitColumn::Vectors: {
			GetUnitVectorsQuery query{unit};
			GetUnitVectorsResult result{};
			native.unitsInfo->GetUnitVectors(&query, &result);
			if (Failed(result.error)) return false;
			const Float3 axes[3] = {result.vectors.frontDir, result.vectors.upDir, result.vectors.rightDir};
			for (std::uint32_t a = 0; a < 3; ++a) {
				out.F32(a * 3 + 0, i, axes[a].x);
				out.F32(a * 3 + 1, i, axes[a].y);
				out.F32(a * 3 + 2, i, axes[a].z);
			}
			return true;
		}
		case UnitColumn::AllyTeam: {
			GetUnitAllyTeamQuery query{unit};
			GetUnitAllyTeamResult result{};
			native.unitsInfo->GetUnitAllyTeam(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, result.allyTeamID);
			return true;
		}
		case UnitColumn::Team: {
			GetUnitTeamQuery query{unit};
			GetUnitTeamResult result{};
			native.unitsInfo->GetUnitTeam(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, result.teamID);
			return true;
		}
		case UnitColumn::DefId: {
			GetUnitDefIDQuery query{unit};
			GetUnitDefIDResult result{};
			native.unitsInfo->GetUnitDefID(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, result.unitDefID);
			return true;
		}
		case UnitColumn::Alive: {
			// valid-unit-id and not get-unit-is-dead, as a guest asks with both
			ValidUnitIDQuery validQuery{unit};
			ValidUnitIDResult valid{};
			native.unitsQuery->ValidUnitID(&validQuery, &valid);
			bool alive = !Failed(valid.error) && valid.valid;
			if (alive) {
				GetUnitIsDeadQuery deadQuery{unit};
				GetUnitIsDeadResult dead{};
				native.unitsInfo->GetUnitIsDead(&deadQuery, &dead);
				alive = !Failed(dead.error) && !dead.isDead;
			}
			out.I32(0, i, alive ? 1 : 0);
			return true;
		}
		case UnitColumn::Cloaked: {
			GetUnitIsCloakedQuery query{unit};
			GetUnitIsCloakedResult result{};
			native.unitsInfo->GetUnitIsCloaked(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, result.isCloaked ? 1 : 0);
			return true;
		}
		case UnitColumn::Health: {
			GetUnitHealthQuery query{unit};
			GetUnitHealthResult result{};
			native.unitsInfo->GetUnitHealth(&query, &result);
			if (Failed(result.error)) return false;
			out.F32(0, i, result.health.health);
			out.F32(1, i, result.health.maxHealth);
			return true;
		}
		case UnitColumn::Radius: {
			GetUnitRadiusQuery query{unit};
			GetUnitRadiusResult result{};
			native.unitsInfo->GetUnitRadius(&query, &result);
			if (Failed(result.error)) return false;
			out.F32(0, i, result.radius);
			return true;
		}
		case UnitColumn::InLos: {
			IsUnitInLosQuery query{unit, arg};
			IsUnitInLosResult result{};
			native.los->IsUnitInLos(&query, &result);
			out.I32(0, i, (!Failed(result.error) && result.inLos) ? 1 : 0);
			return !Failed(result.error);
		}
		case UnitColumn::InRadar: {
			IsUnitInRadarQuery query{unit, arg};
			IsUnitInRadarResult result{};
			native.los->IsUnitInRadar(&query, &result);
			out.I32(0, i, (!Failed(result.error) && result.inRadar) ? 1 : 0);
			return !Failed(result.error);
		}
		case UnitColumn::Stunned: {
			GetUnitIsStunnedQuery query{unit};
			GetUnitIsStunnedResult result{};
			native.unitsInfo->GetUnitIsStunned(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, result.isStunned ? 1 : 0);
			return true;
		}
		case UnitColumn::PieceMatrix: {
			// (a host without the pieces table reads none)
			if (native.unitsPieces == nullptr || native.unitsPieces->GetUnitPieceMatrix == nullptr)
				return false;
			GetUnitPieceMatrixQuery query{unit, arg};
			GetUnitPieceMatrixResult result{};
			native.unitsPieces->GetUnitPieceMatrix(&query, &result);
			if (Failed(result.error)) return false;
			for (std::uint32_t c = 0; c < 16; ++c)
				out.F32(c, i, result.matrix.m[c]);
			return true;
		}
		case UnitColumn::WeaponReloadFrame:
		case UnitColumn::WeaponReloadTime: {
			const bool frame = property == UnitColumn::WeaponReloadFrame;
			GetUnitWeaponStateQuery query{unit, arg, frame ? "reloadFrame" : "reloadTime"};
			GetUnitWeaponStateResult result{};
			native.unitsWeapons->GetUnitWeaponState(&query, &result);
			if (Failed(result.error)) return false;
			out.F32(0, i, frame ? result.state.reloadFrame : result.state.reloadTime);
			return true;
		}
		case UnitColumn::WeaponTarget: {
			GetUnitWeaponTargetQuery query{unit, arg};
			GetUnitWeaponTargetResult result{};
			native.unitsWeapons->GetUnitWeaponTarget(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, result.target.targetType);
			out.I32(1, i, result.target.targetID);
			out.F32(2, i, result.target.targetPos.x);
			out.F32(3, i, result.target.targetPos.y);
			out.F32(4, i, result.target.targetPos.z);
			return true;
		}
		case UnitColumn::FireState:
		case UnitColumn::MoveState: {
			GetUnitStatesQuery query{};
			query.unitID = unit;
			GetUnitStatesResult result{};
			native.unitsInfo->GetUnitStates(&query, &result);
			if (Failed(result.error)) return false;
			out.I32(0, i, property == UnitColumn::FireState ? result.states.fireState : result.states.moveState);
			return true;
		}
		case UnitColumn::Mass: {
			GetUnitMassQuery query{unit};
			GetUnitMassResult result{};
			native.unitsInfo->GetUnitMass(&query, &result);
			if (Failed(result.error)) return false;
			out.F32(0, i, result.mass);
			return true;
		}
		case UnitColumn::CurrentCommand: {
			const std::uint32_t maxCommands = arg > 0 ? static_cast<std::uint32_t>(arg) : 1u;
			GetCommandQueueQuery query{unit, maxCommands};
			GetCommandQueueResult result{};
			native.unitsCommands->GetCommandQueue(&query, &result);
			if (Failed(result.error)) return false;
			const CommandFFI* chosen = nullptr;
			if (result.commands != nullptr) {
				for (std::uint32_t c = 0; c < result.count; ++c) {
					if (arg <= 0 || (result.commands[c].options & InternalOrderOption) == 0) {
						chosen = &result.commands[c];
						break;
					}
				}
			}
			if (chosen == nullptr)
				return true;
			out.I32(0, i, 1);
			out.I32(1, i, chosen->cmdID);
			out.I32(2, i, static_cast<std::int32_t>(chosen->options));
			out.I32(3, i, chosen->tag);
			out.I32(4, i, static_cast<std::int32_t>(chosen->paramCount));
			if (chosen->params != nullptr) {
				const std::uint32_t limit = std::min<std::uint32_t>(chosen->paramCount, 3u);
				for (std::uint32_t p = 0; p < limit; ++p)
					out.F32(5u + p, i, chosen->params[p]);
			}
			return true;
		}
		case UnitColumn::CommandQueue: {
			const std::uint32_t entries = QueueEntries(arg);
			GetCommandQueueQuery query{unit, entries};
			GetCommandQueueResult result{};
			native.unitsCommands->GetCommandQueue(&query, &result);
			if (Failed(result.error)) return false;
			const std::uint32_t count = result.commands == nullptr ? 0u : std::min(result.count, entries);
			out.I32(0, i, static_cast<std::int32_t>(count));
			for (std::uint32_t c = 0; c < count; ++c) {
				const CommandFFI& command = result.commands[c];
				const std::uint32_t first = 1 + c * QUEUE_ENTRY_VALUES;
				out.I32(first + 0, i, command.cmdID);
				out.I32(first + 1, i, static_cast<std::int32_t>(command.options));
				out.I32(first + 2, i, command.tag);
				out.I32(first + 3, i, static_cast<std::int32_t>(command.paramCount));
				if (command.params != nullptr) {
					const std::uint32_t limit = std::min<std::uint32_t>(command.paramCount, QUEUE_ENTRY_PARAMS);
					for (std::uint32_t p = 0; p < limit; ++p)
						out.F32(first + 4 + p, i, command.params[p]);
				}
			}
			return true;
		}
		default:
			return false;
	}
}

// ReadUnit through the direct access where it reads the property itself.
bool ReadEntry(const Direct* access, const void* unit, const NativeInterface& native,
	UnitColumn property, std::int32_t unitID, std::int32_t arg, const Planes& out, std::uint32_t i)
{
	if (access != nullptr) {
		const int read = access->read(unit, property, arg, out, i);
		if (read >= 0)
			return read == 1;
	}
	return ReadUnit(native, property, unitID, arg, out, i);
}

bool WriteUnit(const NativeInterface& native, UnitColumn property, std::int32_t unit,
	std::int32_t arg, const Planes& in, std::uint32_t i)
{
	switch (property) {
		case UnitColumn::WeaponAimReady: {
			SetUnitWeaponStateQuery query{unit, arg, "aimReady", in.GetI32(0, i) != 0 ? 1.0f : 0.0f};
			SetUnitWeaponStateResult result{};
			native.syncedCtrl->unit->SetUnitWeaponState(&query, &result);
			return !Failed(result.error) && result.success;
		}
		case UnitColumn::WeaponReloadFrame:
		case UnitColumn::WeaponReloadTime: {
			const bool frame = property == UnitColumn::WeaponReloadFrame;
			SetUnitWeaponStateQuery query{unit, arg, frame ? "reloadFrame" : "reloadTime", in.GetF32(0, i)};
			SetUnitWeaponStateResult result{};
			native.syncedCtrl->unit->SetUnitWeaponState(&query, &result);
			return !Failed(result.error) && result.success;
		}
		case UnitColumn::MoveCtrlVelocity: {
			MoveCtrlFloat3Query query{};
			query.unitID = unit;
			query.value = {in.GetF32(0, i), in.GetF32(1, i), in.GetF32(2, i)};
			MoveCtrlResult result{};
			native.moveCtrl->SetVelocity(&query, &result);
			return !Failed(result.error) && result.success;
		}
		case UnitColumn::Direction: {
			SetUnitDirectionQuery query{};
			query.unitID = unit;
			query.frontDir = {in.GetF32(0, i), in.GetF32(1, i), in.GetF32(2, i)};
			query.rightDir = {in.GetF32(3, i), in.GetF32(4, i), in.GetF32(5, i)};
			SetUnitDirectionResult result{};
			native.syncedCtrl->unit->SetUnitDirection(&query, &result);
			return !Failed(result.error) && result.success;
		}
		default:
			return false;
	}
}

// The shared walk of get-units and set-units: `each` per entry, prefetching ahead.
template<typename Each>
std::uint32_t Column(UnitColumn property, const std::uint8_t* ids, std::uint32_t count,
	const std::uint8_t* args, std::int32_t arg, std::uint8_t* flags, Each&& each)
{
	std::uint32_t done = 0;
	const Direct* access = DirectNow();
	const auto argOf = [&](std::uint32_t i) { return args == nullptr ? arg : Load(args, i); };
	for (std::uint32_t i = 0; i < count; ++i) {
		if (access != nullptr) {
			for (int stage = 0; stage < 4; ++stage) {
				const std::uint32_t ahead = i + PREFETCH_STAGES[stage];
				if (ahead < count)
					access->prefetchEntry(property, Load(ids, ahead), argOf(ahead), stage);
			}
		}
		const bool ok = each(property, Load(ids, i), argOf(i), i);
		if (flags != nullptr)
			flags[i] = ok ? 1 : 0;
		done += ok ? 1 : 0;
	}
	return done;
}

} // namespace

const Direct* DirectNow()
{
	return (direct != nullptr && direct->active()) ? direct : nullptr;
}

bool Available(const NativeInterface* native)
{
	return native != nullptr && native->unitsInfo != nullptr && native->unitsQuery != nullptr &&
		native->unitsCommands != nullptr && native->unitsWeapons != nullptr && native->los != nullptr &&
		native->moveCtrl != nullptr && native->syncedCtrl != nullptr &&
		native->syncedCtrl->unit != nullptr && native->rulesParams != nullptr;
}

std::uint32_t Components(std::int32_t property, bool set)
{
	switch (static_cast<UnitColumn>(property)) {
		case UnitColumn::Position:
		case UnitColumn::MidPosition:
		case UnitColumn::AimPosition:
		case UnitColumn::Velocity: return set ? 0 : 3;
		case UnitColumn::Vectors: return set ? 0 : 9;
		case UnitColumn::AllyTeam:
		case UnitColumn::Team:
		case UnitColumn::DefId:
		case UnitColumn::Alive:
		case UnitColumn::Cloaked:
		case UnitColumn::Radius:
		case UnitColumn::InLos:
		case UnitColumn::InRadar:
		case UnitColumn::Stunned:
		case UnitColumn::FireState:
		case UnitColumn::MoveState:
		case UnitColumn::Mass: return set ? 0 : 1;
		case UnitColumn::Health: return set ? 0 : 2;
		case UnitColumn::WeaponTarget: return set ? 0 : 5;
		case UnitColumn::CurrentCommand: return set ? 0 : 8;
		case UnitColumn::CommandQueue: return 0; // depends on its argument: ReadComponents
		case UnitColumn::MoveCtrlVelocity: return set ? 3 : 0;
		case UnitColumn::Direction: return set ? 6 : 0;
		case UnitColumn::WeaponAimReady: return set ? 1 : 0;
		case UnitColumn::PieceMatrix: return set ? 0 : 16;
		case UnitColumn::WeaponReloadFrame:
		case UnitColumn::WeaponReloadTime: return 1;
	}
	return 0;
}

std::uint32_t ReadComponents(std::int32_t property, std::int32_t arg)
{
	if (property == static_cast<std::int32_t>(UnitColumn::CommandQueue))
		return 1 + QUEUE_ENTRY_VALUES * QueueEntries(arg);
	return Components(property, false);
}

bool PlanRead(std::uint32_t fields, bool perEntryArgs, std::int32_t arg, ReadPlan& plan)
{
	plan.requested = 0;
	plan.planes = 0;
	const std::uint32_t known = (2u << LAST_PROPERTY) - 2u;
	if ((fields & ~known) != 0)
		return false;
	for (std::int32_t property = 1; property <= LAST_PROPERTY; ++property) {
		if ((fields & (1u << property)) == 0)
			continue;
		const std::uint32_t components = ReadComponents(property, arg);
		if (components == 0 || (perEntryArgs && property == static_cast<std::int32_t>(UnitColumn::CommandQueue)))
			return false;
		plan.properties[plan.requested] = static_cast<UnitColumn>(property);
		plan.firstPlane[plan.requested] = plan.planes;
		++plan.requested;
		plan.planes += components;
	}
	plan.fields = fields;
	return plan.requested != 0;
}

std::uint32_t GetUnits(const NativeInterface& native, UnitColumn property, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* args, std::int32_t arg, std::uint8_t* planes, std::uint8_t* found)
{
	if (count != 0)
		std::memset(planes, 0, std::size_t(Components(static_cast<std::int32_t>(property), false)) * count * 4);
	const Direct* access = DirectNow();
	DENSE_UNIT_STATE_ONLY(
	// a mirrored property is read from the dense records, as read-units does
	if (access != nullptr && (MIRRORED_FIELDS & (1u << static_cast<std::uint32_t>(property))) != 0) {
		const std::uint32_t first = 0;
		return access->readMirrored(ids, count, &property, &first, 1, planes, found, true);
	}
	)
	const Planes out{planes, count};
	return Column(property, ids, count, args, arg, found,
		[&](UnitColumn column, std::int32_t unit, std::int32_t entryArg, std::uint32_t i) {
			return ReadEntry(access, access != nullptr ? access->find(unit) : nullptr, native, column, unit,
				entryArg, out, i);
		});
}

std::uint32_t SetUnits(const NativeInterface& native, UnitColumn property, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* args, std::int32_t arg, const std::uint8_t* values, std::uint8_t* done)
{
	const Direct* access = DirectNow();
	const Planes in{const_cast<std::uint8_t*>(values), count};
	return Column(property, ids, count, args, arg, done,
		[&](UnitColumn column, std::int32_t unit, std::int32_t entryArg, std::uint32_t i) {
			if (access != nullptr) {
				const int written = access->write(const_cast<void*>(access->find(unit)), column, entryArg, in, i);
				if (written >= 0)
					return written == 1;
			}
			return WriteUnit(native, column, unit, entryArg, in, i);
		});
}

std::uint32_t ReadUnits(const NativeInterface& native, const ReadPlan& plan, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* args, std::int32_t arg, std::uint8_t* out, std::uint8_t* found)
{
	if (count != 0)
		std::memset(out, 0, std::size_t(plan.planes) * count * 4);
	const Direct* access = DirectNow();
	if (access == nullptr && direct != nullptr && direct->readUnitsSnap != nullptr) {
		const std::int64_t done = direct->readUnitsSnap(plan, ids, count, out, found);
		if (done >= 0)
			return static_cast<std::uint32_t>(done);
	}
	DENSE_UNIT_STATE_ONLY(
	if (access != nullptr && (plan.fields & ~MIRRORED_FIELDS) == 0)
		return access->readMirrored(ids, count, plan.properties.data(), plan.firstPlane.data(), plan.requested, out,
			found, false);
	)
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t unitID = Load(ids, i);
		const std::int32_t unitArg = args == nullptr ? arg : Load(args, i);
		if (access != nullptr && i + PREFETCH_UNIT < count)
			access->prefetch(Load(ids, i + PREFETCH_UNIT), 0);
		const void* unit = access != nullptr ? access->find(unitID) : nullptr;
		std::uint32_t bits = 0;
		for (std::uint32_t r = 0; r < plan.requested; ++r) {
			const Planes at{out + std::size_t(plan.firstPlane[r]) * count * 4, count};
			if (ReadEntry(access, unit, native, plan.properties[r], unitID, unitArg, at, i))
				bits |= 1u << static_cast<std::uint32_t>(plan.properties[r]);
		}
		if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	return any;
}

std::uint32_t ProjectileComponents(std::int32_t property)
{
	switch (static_cast<ProjectileColumn>(property)) {
		case ProjectileColumn::Position:
		case ProjectileColumn::Velocity:
		case ProjectileColumn::ViewPosition:
			return 3;
		case ProjectileColumn::TimeToLive:
			return 1;
	}
	return 0;
}

std::uint32_t FeatureComponents(std::int32_t property)
{
	switch (static_cast<FeatureColumn>(property)) {
		case FeatureColumn::Valid:
			return 1;
		case FeatureColumn::Position:
		case FeatureColumn::Velocity:
			return 3;
		case FeatureColumn::Transform:
			return 16;
	}
	return 0;
}

bool PlanProjectiles(std::uint32_t fields, ProjectileReadPlan& plan)
{
	plan.requested = 0;
	plan.planes = 0;
	const std::uint32_t known = (2u << LAST_PROJECTILE_PROPERTY) - 2u;
	if ((fields & ~known) != 0)
		return false;
	for (std::int32_t property = 1; property <= LAST_PROJECTILE_PROPERTY; ++property) {
		if ((fields & (1u << property)) == 0)
			continue;
		const std::uint32_t components = ProjectileComponents(property);
		if (components == 0)
			return false;
		plan.properties[plan.requested] = static_cast<ProjectileColumn>(property);
		plan.firstPlane[plan.requested] = plan.planes;
		++plan.requested;
		plan.planes += components;
	}
	plan.fields = fields;
	return plan.requested != 0;
}

bool PlanFeatures(std::uint32_t fields, FeatureReadPlan& plan)
{
	plan.requested = 0;
	plan.planes = 0;
	const std::uint32_t known = (2u << LAST_FEATURE_PROPERTY) - 2u;
	if ((fields & ~known) != 0)
		return false;
	for (std::int32_t property = 1; property <= LAST_FEATURE_PROPERTY; ++property) {
		if ((fields & (1u << property)) == 0)
			continue;
		const std::uint32_t components = FeatureComponents(property);
		if (components == 0)
			return false;
		plan.properties[plan.requested] = static_cast<FeatureColumn>(property);
		plan.firstPlane[plan.requested] = plan.planes;
		++plan.requested;
		plan.planes += components;
	}
	plan.fields = fields;
	return plan.requested != 0;
}

std::uint32_t ReadProjectiles(const NativeInterface& native, const ProjectileReadPlan& plan,
	const std::uint8_t* ids, std::uint32_t count, std::uint8_t* out, std::uint8_t* found)
{
	if (count != 0)
		std::memset(out, 0, std::size_t(plan.planes) * count * 4);
	if (direct != nullptr && direct->readProjectiles != nullptr) {
		const std::int64_t done = direct->readProjectiles(plan, ids, count, out, found);
		if (done >= 0)
			return static_cast<std::uint32_t>(done);
	}
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t id = Load(ids, i);
		std::uint32_t bits = 0;
		for (std::uint32_t r = 0; r < plan.requested; ++r) {
			const Planes at{out + std::size_t(plan.firstPlane[r]) * count * 4, count};
			bool ok = false;
			switch (plan.properties[r]) {
				case ProjectileColumn::Position: {
					if (native.projectiles != nullptr && native.projectiles->GetProjectilePosition != nullptr) {
						GetProjectilePositionQuery q{id};
						GetProjectilePositionResult res{};
						native.projectiles->GetProjectilePosition(&q, &res);
						if (!Failed(res.error)) {
							at.F32(0, i, res.position.x);
							at.F32(1, i, res.position.y);
							at.F32(2, i, res.position.z);
							ok = true;
						}
					}
					break;
				}
				case ProjectileColumn::Velocity: {
					if (native.projectiles != nullptr && native.projectiles->GetProjectileVelocity != nullptr) {
						GetProjectileVelocityQuery q{id};
						GetProjectileVelocityResult res{};
						native.projectiles->GetProjectileVelocity(&q, &res);
						if (!Failed(res.error)) {
							at.F32(0, i, res.velocity.x);
							at.F32(1, i, res.velocity.y);
							at.F32(2, i, res.velocity.z);
							ok = true;
						}
					}
					break;
				}
				case ProjectileColumn::ViewPosition: {
					if (native.unsyncedRead != nullptr && native.unsyncedRead->unitRendering != nullptr &&
						native.unsyncedRead->unitRendering->GetProjectileViewPosition != nullptr) {
						GetProjectileViewPositionQuery q{id};
						GetProjectileViewPositionResult res{};
						native.unsyncedRead->unitRendering->GetProjectileViewPosition(&q, &res);
						if (!Failed(res.error)) {
							at.F32(0, i, res.position.x);
							at.F32(1, i, res.position.y);
							at.F32(2, i, res.position.z);
							ok = true;
						}
					}
					break;
				}
				case ProjectileColumn::TimeToLive: {
					if (native.projectiles != nullptr && native.projectiles->GetProjectileTimeToLive != nullptr) {
						GetProjectileTimeToLiveQuery q{id};
						GetProjectileTimeToLiveResult res{};
						native.projectiles->GetProjectileTimeToLive(&q, &res);
						if (!Failed(res.error)) {
							at.F32(0, i, res.ttl);
							ok = true;
						}
					}
					break;
				}
			}
			if (ok)
				bits |= 1u << static_cast<std::uint32_t>(plan.properties[r]);
		}
		if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	return any;
}

std::uint32_t ReadFeatures(const NativeInterface& native, const FeatureReadPlan& plan,
	const std::uint8_t* ids, std::uint32_t count, std::uint8_t* out, std::uint8_t* found)
{
	if (count != 0)
		std::memset(out, 0, std::size_t(plan.planes) * count * 4);
	if (direct != nullptr && direct->readFeatures != nullptr) {
		const std::int64_t done = direct->readFeatures(plan, ids, count, out, found);
		if (done >= 0)
			return static_cast<std::uint32_t>(done);
	}
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t id = Load(ids, i);
		std::uint32_t bits = 0;
		for (std::uint32_t r = 0; r < plan.requested; ++r) {
			const Planes at{out + std::size_t(plan.firstPlane[r]) * count * 4, count};
			bool ok = false;
			switch (plan.properties[r]) {
				case FeatureColumn::Valid: {
					bool valid = false;
					if (native.features != nullptr && native.features->ValidFeatureID != nullptr) {
						ValidFeatureIDQuery q{id};
						ValidFeatureIDResult res{};
						native.features->ValidFeatureID(&q, &res);
						valid = !Failed(res.error) && res.valid;
					}
					at.I32(0, i, valid ? 1 : 0);
					ok = true;
					break;
				}
				case FeatureColumn::Position: {
					if (native.features != nullptr && native.features->GetFeaturePosition != nullptr) {
						GetFeaturePositionQuery q{id};
						GetFeaturePositionResult res{};
						native.features->GetFeaturePosition(&q, &res);
						if (!Failed(res.error)) {
							at.F32(0, i, res.position.x);
							at.F32(1, i, res.position.y);
							at.F32(2, i, res.position.z);
							ok = true;
						}
					}
					break;
				}
				case FeatureColumn::Velocity: {
					if (native.features != nullptr && native.features->GetFeatureVelocity != nullptr) {
						GetFeatureVelocityQuery q{id};
						GetFeatureVelocityResult res{};
						native.features->GetFeatureVelocity(&q, &res);
						if (!Failed(res.error)) {
							at.F32(0, i, res.velocity.x);
							at.F32(1, i, res.velocity.y);
							at.F32(2, i, res.velocity.z);
							ok = true;
						}
					}
					break;
				}
				case FeatureColumn::Transform: {
					if (native.features != nullptr && native.features->GetFeatureTransformMatrix != nullptr) {
						GetFeatureTransformMatrixQuery q{id};
						GetFeatureTransformMatrixResult res{};
						native.features->GetFeatureTransformMatrix(&q, &res);
						if (!Failed(res.error)) {
							for (std::uint32_t c = 0; c < 16; ++c)
								at.F32(c, i, res.matrix.values[c]);
							ok = true;
						}
					}
					break;
				}
			}
			if (ok)
				bits |= 1u << static_cast<std::uint32_t>(plan.properties[r]);
		}
		if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	return any;
}

std::uint32_t FlyUnits(const NativeInterface& native, const std::uint8_t* ids, std::uint32_t count,
	const std::uint8_t* directions, const std::uint8_t* velocities, std::uint8_t* done)
{
	const Planes heading{const_cast<std::uint8_t*>(directions), count};
	const Planes velocity{const_cast<std::uint8_t*>(velocities), count};
	const Direct* access = DirectNow();
	DENSE_UNIT_STATE_ONLY(
	// the units in slot order, in one call
	if (access != nullptr)
		return access->flyUnits(ids, count, directions, velocities, done);
	)
	std::uint32_t applied = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t unitID = Load(ids, i);
		if (access != nullptr) {
			// the units lie apart in memory: start loading the ones a few entries on
			if (i + PREFETCH_UNIT < count)
				access->prefetch(Load(ids, i + PREFETCH_UNIT), 0);
			// (the move type's lines: only a velocity reads them)
			if (velocities != nullptr && i + PREFETCH_POINTED < count)
				access->prefetch(Load(ids, i + PREFETCH_POINTED), 1);
		}
		std::array<float, 6> frontRight{};
		std::array<float, 3> speed{};
		if (directions != nullptr) {
			for (std::uint32_t c = 0; c < 6; ++c)
				frontRight[c] = heading.GetF32(c, i);
		}
		if (velocities != nullptr) {
			for (std::uint32_t c = 0; c < 3; ++c)
				speed[c] = velocity.GetF32(c, i);
		}
		bool all = true;
		std::uint8_t flags = 0;
		if (access != nullptr) {
			flags = access->fly(unitID, directions == nullptr ? nullptr : frontRight.data(),
				velocities == nullptr ? nullptr : speed.data(), all);
		} else {
			// the direct access's input tests: set-unit-direction would normalise the axes
			// first, and the MoveCtrl setter takes any velocity. A kept velocity is not
			// known here: every velocity the setter takes is written (4, never 8).
			if (directions != nullptr && !HeadingGiven(frontRight.data())) {
				all = false;
			} else if (directions != nullptr) {
				SetUnitDirectionQuery query{};
				query.unitID = unitID;
				query.frontDir = {frontRight[0], frontRight[1], frontRight[2]};
				query.rightDir = {frontRight[3], frontRight[4], frontRight[5]};
				SetUnitDirectionResult result{};
				native.syncedCtrl->unit->SetUnitDirection(&query, &result);
				const bool ok = !Failed(result.error) && result.success;
				flags |= ok ? FLY_HEADING : 0;
				all = all && ok;
			}
			if (velocities != nullptr && !FiniteVelocity(speed.data())) {
				all = false;
			} else if (velocities != nullptr) {
				MoveCtrlFloat3Query query{};
				query.unitID = unitID;
				query.value = {speed[0], speed[1], speed[2]};
				MoveCtrlResult result{};
				native.moveCtrl->SetVelocity(&query, &result);
				const bool ok = !Failed(result.error) && result.success;
				flags |= ok ? FLY_VELOCITY : 0;
				all = all && ok;
			}
		}
		if (done != nullptr)
			done[i] = flags;
		applied += all ? 1 : 0;
	}
	return applied;
}

namespace {
// one CUS record's status: 0, or the error code (OperationFailed where nothing completed)
std::int32_t CusOperation(const CusApi& cus, const Direct* access, const std::uint8_t* records,
	std::uint32_t count, std::uint32_t i)
{
	for (int stage = 0; access != nullptr && stage < 4; ++stage) {
		const std::uint32_t ahead = i + PREFETCH_STAGES[stage];
		if (ahead < count)
			access->prefetchScript(Load(records + std::size_t(ahead) * CUS_RECORD_WORDS * 4, 0), stage);
	}
	std::uint32_t word[CUS_RECORD_WORDS];
	std::memcpy(word, records + std::size_t(i) * CUS_RECORD_WORDS * 4, sizeof(word));
	CusOperationQuery query{};
	query.unitID = static_cast<std::int32_t>(word[0]);
	query.instanceID = word[1];
	query.operation = word[2];
	query.piece = static_cast<std::int32_t>(word[3]);
	query.axis = static_cast<std::int32_t>(word[4]);
	query.target = static_cast<std::int32_t>(word[5]);
	query.value = static_cast<std::int32_t>(word[6]);
	std::memcpy(&query.first, &word[7], 4);
	std::memcpy(&query.second, &word[8], 4);
	std::memcpy(&query.third, &word[9], 4);
	CusOperationResult result{};
	cus.Operation(&query, &result);
	return result.error != nullptr ? result.error->code
		: (result.completed != 0 ? 0 : static_cast<std::int32_t>(Status::OperationFailed));
}
}

Outcome CusOperations(const NativeInterface& native, const std::uint8_t* records, std::uint32_t count,
	std::uint8_t* statuses)
{
	const CusApi* cus = native.cus;
	if (cus == nullptr || cus->Operation == nullptr)
		return {0, static_cast<std::int32_t>(Status::NotAvailable)};
	const Direct* access = DirectNow();
	// the loop is chosen once a batch. No statuses: stop at the first failure, whose index
	// is the count of completed records (the flush's common case, nothing else kept)
	if (statuses == nullptr) {
		std::uint32_t i = 0;
		while (i < count && CusOperation(*cus, access, records, count, i) == 0)
			++i;
		return {i, static_cast<std::int32_t>(Status::Ok)};
	}
	std::uint32_t completed = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t status = CusOperation(*cus, access, records, count, i);
		std::memcpy(statuses + std::size_t(i) * 4, &status, 4);
		completed += status == 0 ? 1 : 0;
	}
	return {completed, static_cast<std::int32_t>(Status::Ok)};
}

Outcome UnitsChanged(std::uint64_t& cursor, std::uint32_t kinds, std::uint8_t* units, std::uint8_t* unitKinds,
	std::uint32_t capacity, bool synced)
{
	// an unsynced caller leaves the log untouched: its reads would change how later marks
	// merge, which synced readers see; told so before any work. Its cursor is 0, which no
	// log issues: the next read that may read the log starts afresh (Lost), and so sees
	// every change after it (a made-up cursor could equal a later head and skip a change)
	const Direct* access = synced ? DirectNow() : nullptr;
	if (access == nullptr) {
		cursor = 0;
		return {0, static_cast<std::int32_t>(Status::InvalidState)};
	}
	// the caller's arrays need not be aligned: collect here, then copy. No more distinct
	// units than unit IDs: room for that many at most, grown once, never shrunk
	const std::uint32_t room = std::min<std::uint32_t>(capacity, MAX_UNITS);
	thread_local std::vector<std::int32_t> changedUnits;
	thread_local std::vector<std::uint32_t> changedKinds;
	if (changedUnits.size() < room) {
		changedUnits.resize(room);
		changedKinds.resize(room);
	}
	std::uint32_t count = 0;
	std::uint64_t next = cursor + 1;
	const int read = access->changed(cursor, kinds, changedUnits.data(), changedKinds.data(), room, count, next);
	cursor = next;
	if (read == 1)
		return {0, static_cast<std::int32_t>(Status::InvalidState)};
	if (read == 2)
		return {count, static_cast<std::int32_t>(Status::BufferOverflow)};
	if (count != 0) {
		std::memcpy(units, changedUnits.data(), std::size_t(count) * 4);
		if (unitKinds != nullptr)
			std::memcpy(unitKinds, changedKinds.data(), std::size_t(count) * 4);
	}
	return {count, static_cast<std::int32_t>(Status::Ok)};
}

std::uint64_t UnitsChangedSpan(std::uint64_t cursor, std::uint32_t kinds, bool synced)
{
	const Direct* access = synced ? DirectNow() : nullptr;
	return (access != nullptr && access->changedSpan != nullptr) ? access->changedSpan(cursor, kinds) : 0;
}

std::uint32_t GetUnitsRulesParam(const NativeInterface& native, const char* name, const std::uint8_t* ids,
	std::uint32_t count, std::uint8_t* out, std::uint8_t* found)
{
	const Planes values{out, count};
	std::uint32_t done = 0;
	if (const Direct* access = DirectNow()) {
		// get-unit-rules-param-f32 for a synced caller, the key made once
		const std::string key(name);
		for (std::uint32_t i = 0; i < count; ++i) {
			const float* value = access->rulesParamF32(access->find(Load(ids, i)), key);
			values.F32(0, i, value != nullptr ? *value : 0.0f);
			if (found != nullptr)
				found[i] = value != nullptr ? 1 : 0;
			done += value != nullptr ? 1 : 0;
		}
		return done;
	}
	for (std::uint32_t i = 0; i < count; ++i) {
		GetUnitRulesParamQuery query{};
		query.unitID = Load(ids, i);
		query.paramName = name;
		GetUnitRulesParamResult result{};
		native.rulesParams->GetUnitRulesParam(&query, &result);
		// as get-unit-rules-param-f32: a float parameter that exists
		const bool ok = !Failed(result.error) && result.exists && result.value.type == RULESPARAM_TYPE_FLOAT;
		values.F32(0, i, ok ? result.value.floatValue : 0.0f);
		if (found != nullptr)
			found[i] = ok ? 1 : 0;
		done += ok ? 1 : 0;
	}
	return done;
}

std::uint32_t NearestEnemies(const NativeInterface& native, const std::uint8_t* ids, std::uint32_t count,
	const std::uint8_t* ranges, std::uint32_t options, std::uint8_t* out)
{
	const Direct* access = DirectNow();
	if (access != nullptr && options == 1 && count != 0) {
		static std::vector<std::int32_t> idValues, found;
		static std::vector<float> rangeValues;
		idValues.resize(count);
		rangeValues.resize(count);
		found.resize(count);
		std::memcpy(idValues.data(), ids, std::size_t(count) * 4);
		std::memcpy(rangeValues.data(), ranges, std::size_t(count) * 4);
		const std::uint32_t any = access->nearestEnemies(idValues.data(), rangeValues.data(), count, found.data());
		std::memcpy(out, found.data(), std::size_t(count) * 4);
		return any;
	}
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		GetUnitNearestEnemyQuery query{};
		query.unitID = Load(ids, i);
		query.range = LoadF32(ranges, i);
		query.options.useLOS = (options & 1) != 0;
		query.options.sphereDistTest = (options & 2) != 0;
		query.options.checkSightDist = (options & 4) != 0;
		GetUnitNearestEnemyResult result{};
		native.unitsQuery->GetUnitNearestEnemy(&query, &result);
		const std::int32_t enemy = Failed(result.error) ? -1 : result.unitID;
		std::memcpy(out + std::size_t(i) * 4, &enemy, 4);
		any += (enemy >= 0) ? 1 : 0;
	}
	return any;
}

std::uint32_t SetUnitsRulesParam(const NativeInterface& native, const char* name, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* values, std::int32_t los, std::uint8_t* done)
{
	if (count == 0)
		return 0;
	if (const Direct* access = DirectNow()) {
		static std::vector<std::int32_t> idValues;
		static std::vector<float> floatValues;
		static std::string key;
		idValues.resize(count);
		floatValues.resize(count);
		std::memcpy(idValues.data(), ids, std::size_t(count) * 4);
		std::memcpy(floatValues.data(), values, std::size_t(count) * 4);
		key.assign(name);
		return access->setRulesParamF32(key, idValues.data(), floatValues.data(), count, los, done);
	}
	std::uint32_t applied = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		SetUnitRulesParamQuery query{};
		query.unitID = Load(ids, i);
		query.paramName = name;
		query.value.type = RULESPARAM_TYPE_FLOAT;
		query.value.floatValue = LoadF32(values, i);
		query.los = los;
		SetUnitRulesParamResult result{};
		native.rulesParams->SetUnitRulesParam(&query, &result);
		const bool ok = !Failed(result.error) && result.success;
		if (done != nullptr)
			done[i] = ok ? 1 : 0;
		applied += ok ? 1 : 0;
	}
	return applied;
}


// The native interface's ColumnsApi: the same calls on a native module's memory.
namespace {

const NativeInterface* nativeHost = nullptr;

const Error INVALID_ARGUMENT{native_error::InvalidArgument, "Invalid columns argument"};
const Error BUFFER_OVERFLOW{native_error::BufferOverflow, "Columns buffer too small"};
const Error HISTORY_LOST{native_error::InvalidState, "Unit change history lost"};
const Error NOT_AVAILABLE{native_error::NotAvailable, "Columns unavailable"};
const Error OPERATION_FAILED{native_error::OperationFailed, "Columns call failed"};
const Error SYNCED_ONLY{native_error::PermissionDenied, "Columns call needs a synced callin"};

void Answer(ColumnsResult* result, std::uint32_t count, const Error* error = nullptr)
{
	result->error = error;
	result->count = count;
}

void Answer(ColumnsResult* result, Outcome outcome)
{
	const Error* error = nullptr;
	switch (static_cast<Status>(outcome.status)) {
		case Status::Ok: break;
		case Status::InvalidArgument: error = &INVALID_ARGUMENT; break;
		case Status::BufferOverflow: error = &BUFFER_OVERFLOW; break;
		case Status::InvalidState: error = &HISTORY_LOST; break;
		case Status::NotAvailable: error = &NOT_AVAILABLE; break;
		default: error = &OPERATION_FAILED; break;
	}
	Answer(result, outcome.count, error);
}

// The interface for the per-unit calls, or nullptr (no game).
const NativeInterface* Host()
{
	return Available(nativeHost) ? nativeHost : nullptr;
}

const std::uint8_t* Bytes(const void* pointer) { return static_cast<const std::uint8_t*>(pointer); }
std::uint8_t* Bytes(void* pointer) { return static_cast<std::uint8_t*>(pointer); }

// `name` as a NUL-terminated string, or nullptr where it holds a NUL
const char* Name(const char* name, std::uint32_t bytes)
{
	thread_local std::string held;
	if (bytes != 0 && name == nullptr)
		return nullptr;
	held.assign(name == nullptr ? "" : name, bytes);
	return held.find('\0') == std::string::npos ? held.c_str() : nullptr;
}

void NativeColumn(const ColumnsUnitsQuery* query, ColumnsResult* result, bool set)
{
	const NativeInterface* native = Host();
	if (native == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	if (set && !nativeSyncedCaller)
		return Answer(result, 0, &SYNCED_ONLY);
	const std::uint32_t components = Components(query->property, set);
	if (components == 0 || query->count > MAX_ENTRIES || (query->count != 0 && query->ids == nullptr))
		return Answer(result, 0, &INVALID_ARGUMENT);
	const std::uint32_t needed = components * query->count;
	if (query->valueCount < needed || (needed != 0 && query->values == nullptr))
		return Answer(result, needed, &BUFFER_OVERFLOW);
	const auto property = static_cast<UnitColumn>(query->property);
	const std::uint32_t count = set
		? SetUnits(*native, property, Bytes(query->ids), query->count, Bytes(query->args), query->arg,
			Bytes(query->values), query->flags)
		: GetUnits(*native, property, Bytes(query->ids), query->count, Bytes(query->args), query->arg,
			Bytes(query->values), query->flags);
	Answer(result, count);
}

void NativeGetUnits(const ColumnsUnitsQuery* query, ColumnsResult* result) { NativeColumn(query, result, false); }
void NativeSetUnits(const ColumnsUnitsQuery* query, ColumnsResult* result) { NativeColumn(query, result, true); }

void NativeReadUnits(const ColumnsReadUnitsQuery* query, ColumnsResult* result)
{
	const NativeInterface* native = Host();
	if (native == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	ReadPlan plan;
	if (query->count > MAX_ENTRIES || (query->count != 0 && query->ids == nullptr) ||
		!PlanRead(query->fields, query->args != nullptr, query->arg, plan))
		return Answer(result, 0, &INVALID_ARGUMENT);
	const std::uint32_t needed = plan.planes * query->count;
	if (query->outCount < needed || (needed != 0 && query->out == nullptr))
		return Answer(result, needed, &BUFFER_OVERFLOW);
	Answer(result, ReadUnits(*native, plan, Bytes(query->ids), query->count, Bytes(query->args), query->arg,
		Bytes(query->out), reinterpret_cast<std::uint8_t*>(query->found)));
}

void NativeFlyUnits(const ColumnsFlyUnitsQuery* query, ColumnsResult* result)
{
	const NativeInterface* native = Host();
	if (native == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	if (!nativeSyncedCaller)
		return Answer(result, 0, &SYNCED_ONLY);
	if (query->count > MAX_ENTRIES || (query->directions == nullptr && query->velocities == nullptr) ||
		(query->count != 0 && query->ids == nullptr))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, FlyUnits(*native, Bytes(query->ids), query->count, Bytes(query->directions),
		Bytes(query->velocities), query->done));
}

void NativeGetUnitsRulesParam(const ColumnsGetRulesParamQuery* query, ColumnsResult* result)
{
	const NativeInterface* native = Host();
	if (native == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	const char* name = Name(query->name, query->nameBytes);
	if (name == nullptr || query->count > MAX_ENTRIES ||
		(query->count != 0 && (query->ids == nullptr || query->out == nullptr)))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, GetUnitsRulesParam(*native, name, Bytes(query->ids), query->count, Bytes(query->out),
		query->found));
}

void NativeSetUnitsRulesParam(const ColumnsSetRulesParamQuery* query, ColumnsResult* result)
{
	const NativeInterface* native = Host();
	if (native == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	if (!nativeSyncedCaller)
		return Answer(result, 0, &SYNCED_ONLY);
	const char* name = Name(query->name, query->nameBytes);
	if (name == nullptr || query->count > MAX_ENTRIES ||
		(query->count != 0 && (query->ids == nullptr || query->values == nullptr)))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, SetUnitsRulesParam(*native, name, Bytes(query->ids), query->count, Bytes(query->values),
		query->los, query->done));
}

void NativeNearestEnemies(const ColumnsNearestEnemiesQuery* query, ColumnsResult* result)
{
	const NativeInterface* native = Host();
	if (native == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	if (!nativeSyncedCaller)
		return Answer(result, 0, &SYNCED_ONLY);
	if (query->count > MAX_ENTRIES || query->options > 7 ||
		(query->count != 0 && (query->ids == nullptr || query->ranges == nullptr || query->out == nullptr)))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, NearestEnemies(*native, Bytes(query->ids), query->count, Bytes(query->ranges), query->options,
		Bytes(query->out)));
}

void NativeUnitsChanged(const ColumnsUnitsChangedQuery* query, ColumnsResult* result)
{
	if (Host() == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	if (query->cursor == nullptr || query->capacity > MAX_ENTRIES ||
		(query->capacity != 0 && query->units == nullptr))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, UnitsChanged(*query->cursor, query->kinds, Bytes(query->units), Bytes(query->unitKinds),
		query->capacity, nativeSyncedCaller));
}

void NativeCusOperations(const ColumnsCusOperationsQuery* query, ColumnsResult* result)
{
	if (nativeHost == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	if (!nativeSyncedCaller)
		return Answer(result, 0, &SYNCED_ONLY);
	if (query->count > MAX_ENTRIES || (query->count != 0 && query->records == nullptr))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, CusOperations(*nativeHost, Bytes(query->records), query->count, Bytes(query->statuses)));
}

void NativeReadProjectiles(const ColumnsReadProjectilesQuery* query, ColumnsResult* result)
{
	if (nativeHost == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	ProjectileReadPlan plan;
	if (query->count > MAX_ENTRIES || !PlanProjectiles(query->fields, plan))
		return Answer(result, 0, &INVALID_ARGUMENT);
	const std::uint64_t needed = std::uint64_t(plan.planes) * query->count;
	if (query->outCount < needed)
		return Answer(result, static_cast<std::uint32_t>(needed), &BUFFER_OVERFLOW);
	if (query->count != 0 && (query->ids == nullptr || query->out == nullptr))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, ReadProjectiles(*nativeHost, plan, Bytes(query->ids), query->count,
		Bytes(query->out), Bytes(query->found)));
}

void NativeReadFeatures(const ColumnsReadFeaturesQuery* query, ColumnsResult* result)
{
	if (nativeHost == nullptr)
		return Answer(result, 0, &NOT_AVAILABLE);
	FeatureReadPlan plan;
	if (query->count > MAX_ENTRIES || !PlanFeatures(query->fields, plan))
		return Answer(result, 0, &INVALID_ARGUMENT);
	const std::uint64_t needed = std::uint64_t(plan.planes) * query->count;
	if (query->outCount < needed)
		return Answer(result, static_cast<std::uint32_t>(needed), &BUFFER_OVERFLOW);
	if (query->count != 0 && (query->ids == nullptr || query->out == nullptr))
		return Answer(result, 0, &INVALID_ARGUMENT);
	Answer(result, ReadFeatures(*nativeHost, plan, Bytes(query->ids), query->count,
		Bytes(query->out), Bytes(query->found)));
}

} // namespace

void SetNativeHost(const NativeInterface* native)
{
	nativeHost = native;
}

} // namespace recoil::wasm::core::columns

const ColumnsApi COLUMNS_API = {
	.GetUnits = recoil::wasm::core::columns::NativeGetUnits,
	.SetUnits = recoil::wasm::core::columns::NativeSetUnits,
	.ReadUnits = recoil::wasm::core::columns::NativeReadUnits,
	.FlyUnits = recoil::wasm::core::columns::NativeFlyUnits,
	.GetUnitsRulesParam = recoil::wasm::core::columns::NativeGetUnitsRulesParam,
	.SetUnitsRulesParam = recoil::wasm::core::columns::NativeSetUnitsRulesParam,
	.NearestEnemies = recoil::wasm::core::columns::NativeNearestEnemies,
	.UnitsChanged = recoil::wasm::core::columns::NativeUnitsChanged,
	.CusOperations = recoil::wasm::core::columns::NativeCusOperations,
	.ReadProjectiles = recoil::wasm::core::columns::NativeReadProjectiles,
	.ReadFeatures = recoil::wasm::core::columns::NativeReadFeatures,
};
