/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Columns: one property of many units in one call (`spring:columns`).
//
// A guest names a property and passes the unit IDs as an i32 column; the host
// fills (or applies) one plane of 4-byte values per component: all X values,
// then all Y values, and so on, so both sides can loop over plain arrays. Each
// entry runs the same native read or write as the matching per-unit import, so
// values, visibility and errors match it exactly; an entry the per-unit import
// would refuse is zeroed and marked 0 in the optional `found` byte column.
//
// get-units(property, ids, count, args, arg, out, out-bytes, found) -> i64
// set-units(property, ids, count, args, arg, values, values-bytes, done) -> i64   (synced only)
// get-units-rules-param(name, name-bytes, ids, count, out, found) -> i64
// read-units(fields, ids, count, args, arg, out, out-bytes, found) -> i64
// fly-units(ids, count, directions, velocities, done) -> i64                       (synced only)
// nearest-enemies(ids, count, ranges, options, out) -> i64                          (synced only)
// set-units-rules-param(name, name-bytes, ids, count, values, los, done) -> i64    (synced only)
// units-changed(cursor, kinds, units, unit-kinds, capacity) -> i64
//
// read-units reads several properties (`fields`: bit n for property n) of every
// unit in one pass, each unit looked up once; `out` holds each requested
// property's planes in increasing property order, `found` (optional) a u32 per
// entry with bit n set where property n was read. fly-units writes the heading
// (front and right, already unit length) and MoveCtrl velocity of every unit in
// one pass, skipping a velocity the unit already has. units-changed lists
// the units whose team, states, command queue, rules parameters or life changed
// since a cursor (CUnitChangeLog), so a guest re-reads only those.
//
// A synced module (no visibility filter, no render snapshot) reads and writes
// the units directly (WasmCoreColumnsDirect.cpp), with the per-unit imports'
// synced results; elsewhere each entry runs the per-unit import's native call.
//
// `args` (an i32 column, or 0 to use `arg` for every entry) carries a
// property's argument: the ally team for in-los/in-radar, the weapon number
// (from 1) for weapon-target, or the queue scan limit past internal orders for
// current-command (<= 0 reads queue slot 0 verbatim). The result packs the number
// of entries found (or applied) with a status, as the other Core imports do.

#include "WasmCoreBindings.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

#include "WasmCoreColumns.h"
#include "WasmCoreGeneratedSupport.h"
#include "WasmCoreGuestInput.h"
#include "NativeInterface/NativeInterface.h"

namespace recoil::wasm::core {
namespace columns {
const Direct* direct = nullptr;
}
#if defined(RECOIL_WASMTIME_AVAILABLE)
namespace {

using columns::LAST_PROPERTY;
using columns::Planes;
using columns::QUEUE_ENTRY_PARAMS;
using columns::QUEUE_ENTRY_VALUES;
using columns::QueueEntries;
using columns::UnitColumn;

// The direct unit access for this call, or nullptr: per-unit native calls.
const columns::Direct* DirectNow()
{
	return (columns::direct != nullptr && columns::direct->active()) ? columns::direct : nullptr;
}

using generated::ImportGuard;
using generated::Trap;

constexpr std::uint8_t InternalOrderOption = 1u << 3;

constexpr std::uint32_t MAX_ENTRIES = 1u << 20;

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

bool Failed(const Error* error) { return error != nullptr; }

// The planes a read of `property` fills with the call's `arg` (a property whose
// size depends on it takes the call's, never per-entry args).
std::uint32_t ReadComponents(std::int32_t property, std::int32_t arg)
{
	if (property == static_cast<std::int32_t>(UnitColumn::CommandQueue))
		return 1 + QUEUE_ENTRY_VALUES * QueueEntries(arg);
	return Components(property, false);
}

std::int32_t Load(std::span<const std::uint8_t> column, std::uint32_t i)
{
	std::int32_t value;
	std::memcpy(&value, column.data() + std::size_t(i) * 4, 4);
	return value;
}

// Reads entry `i` into the planes; false where the per-unit import errs.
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
bool ReadEntry(const columns::Direct* direct, const void* unit, const NativeInterface& native,
	UnitColumn property, std::int32_t unitID, std::int32_t arg, const Planes& out, std::uint32_t i)
{
	if (direct != nullptr) {
		const int read = direct->read(unit, property, arg, out, i);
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

bool Available(const HostState* state)
{
	const NativeInterface* native = state->native;
	return native != nullptr && native->unitsInfo != nullptr && native->unitsQuery != nullptr &&
		native->unitsCommands != nullptr && native->unitsWeapons != nullptr && native->los != nullptr &&
		native->moveCtrl != nullptr && native->syncedCtrl != nullptr &&
		native->syncedCtrl->unit != nullptr && native->rulesParams != nullptr;
}

void Return(wasmtime_val_raw_t* slots, std::uint32_t value, Status status)
{
	slots[0].i64 = static_cast<std::int64_t>(PackU32(value, static_cast<std::int32_t>(status)));
}

// The shared part of get-units and set-units: validate, then run `each` per entry.
template<typename Each>
wasm_trap_t* Column(void* environment, wasmtime_caller_t* caller, wasmtime_val_raw_t* slots,
	std::size_t slotCount, bool set, Each&& each)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 8)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const std::int32_t property = slots[0].i32;
	const auto idsPointer = static_cast<std::uint32_t>(slots[1].i32);
	const auto count = static_cast<std::uint32_t>(slots[2].i32);
	const auto argsPointer = static_cast<std::uint32_t>(slots[3].i32);
	const std::int32_t arg = slots[4].i32;
	const auto planesPointer = static_cast<std::uint32_t>(slots[5].i32);
	const auto planesBytes = static_cast<std::uint32_t>(slots[6].i32);
	const auto flagsPointer = static_cast<std::uint32_t>(slots[7].i32);

	const std::uint32_t components = Components(property, set);
	if (components == 0 || count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	const std::size_t needed = std::size_t(components) * count * 4;
	if (planesBytes < needed) {
		Return(slots, static_cast<std::uint32_t>(needed), Status::BufferOverflow);
		return nullptr;
	}
	std::span<const std::uint8_t> ids, args;
	std::span<std::uint8_t> planes, flags;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		(argsPointer != 0 && !state->memory.View(argsPointer, std::size_t(count) * 4, args)) ||
		!state->memory.MutableView(planesPointer, needed, planes) ||
		(flagsPointer != 0 && !state->memory.MutableView(flagsPointer, count, flags))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	// one per-unit import's work for every entry
	if (!guard.Charge(std::uint64_t(count) * (components + 2)))
		return Trap(guard.Error());

	const Planes columns{planes.data(), count};
	if (!set)
		std::memset(planes.data(), 0, needed);
	DENSE_UNIT_STATE_ONLY(
	// a mirrored property is read from the dense records, as read-units does
	if (const columns::Direct* direct = DirectNow(); !set && direct != nullptr &&
		(columns::MIRRORED_FIELDS & (1u << static_cast<std::uint32_t>(property))) != 0) {
		const auto column = static_cast<UnitColumn>(property);
		const std::uint32_t first = 0;
		const std::uint32_t mirrored = direct->readMirrored(ids.data(), count, &column, &first, 1, planes.data(),
			flags.empty() ? nullptr : flags.data(), true);
		Return(slots, mirrored, Status::Ok);
		return nullptr;
	}
	)
	std::uint32_t done = 0;
	const columns::Direct* direct = DirectNow();
	const auto argOf = [&](std::uint32_t i) { return args.empty() ? arg : Load(args, i); };
	for (std::uint32_t i = 0; i < count; ++i) {
		if (direct != nullptr) {
			for (int stage = 0; stage < 4; ++stage) {
				const std::uint32_t ahead = i + columns::PREFETCH_STAGES[stage];
				if (ahead < count)
					direct->prefetchEntry(static_cast<UnitColumn>(property), Load(ids, ahead), argOf(ahead), stage);
			}
		}
		const bool ok = each(*state->native, static_cast<UnitColumn>(property), Load(ids, i), argOf(i), columns, i);
		if (!flags.empty())
			flags[i] = ok ? 1 : 0;
		done += ok ? 1 : 0;
	}
	Return(slots, done, Status::Ok);
	return nullptr;
}

wasm_trap_t* GetUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	const columns::Direct* direct = DirectNow();
	return Column(environment, caller, slots, slotCount, false,
		[direct](const NativeInterface& native, UnitColumn property, std::int32_t unit, std::int32_t arg,
			const Planes& out, std::uint32_t i) {
			return ReadEntry(direct, direct != nullptr ? direct->find(unit) : nullptr, native, property, unit,
				arg, out, i);
		});
}

// read-units(fields, ids, count, args, arg, out, out-bytes, found) -> i64
wasm_trap_t* ReadUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 8)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const auto fields = static_cast<std::uint32_t>(slots[0].i32);
	const auto idsPointer = static_cast<std::uint32_t>(slots[1].i32);
	const auto count = static_cast<std::uint32_t>(slots[2].i32);
	const auto argsPointer = static_cast<std::uint32_t>(slots[3].i32);
	const std::int32_t arg = slots[4].i32;
	const auto outPointer = static_cast<std::uint32_t>(slots[5].i32);
	const auto outBytes = static_cast<std::uint32_t>(slots[6].i32);
	const auto foundPointer = static_cast<std::uint32_t>(slots[7].i32);

	// the requested properties in increasing order, and the first plane of each
	std::array<UnitColumn, LAST_PROPERTY> properties{};
	std::array<std::uint32_t, LAST_PROPERTY> firstPlane{};
	std::uint32_t requested = 0;
	std::uint32_t planes = 0;
	const std::uint32_t known = (2u << LAST_PROPERTY) - 2u;
	if ((fields & ~known) != 0 || count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	for (std::int32_t property = 1; property <= LAST_PROPERTY; ++property) {
		if ((fields & (1u << property)) == 0)
			continue;
		const std::uint32_t components = ReadComponents(property, arg);
		if (components == 0 || (argsPointer != 0 && property == static_cast<std::int32_t>(UnitColumn::CommandQueue))) {
			Return(slots, 0, Status::InvalidArgument);
			return nullptr;
		}
		properties[requested] = static_cast<UnitColumn>(property);
		firstPlane[requested] = planes;
		++requested;
		planes += components;
	}
	if (requested == 0) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	const std::size_t needed = std::size_t(planes) * count * 4;
	if (outBytes < needed) {
		Return(slots, static_cast<std::uint32_t>(needed), Status::BufferOverflow);
		return nullptr;
	}
	std::span<const std::uint8_t> ids, args;
	std::span<std::uint8_t> out, found;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		(argsPointer != 0 && !state->memory.View(argsPointer, std::size_t(count) * 4, args)) ||
		!state->memory.MutableView(outPointer, needed, out) ||
		(foundPointer != 0 && !state->memory.MutableView(foundPointer, std::size_t(count) * 4, found))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!guard.Charge(std::uint64_t(count) * (planes + 2)))
		return Trap(guard.Error());

	std::memset(out.data(), 0, needed);
	const NativeInterface& native = *state->native;
	const columns::Direct* direct = DirectNow();
	DENSE_UNIT_STATE_ONLY(
	if (direct != nullptr && (fields & ~columns::MIRRORED_FIELDS) == 0) {
		const std::uint32_t mirrored = direct->readMirrored(ids.data(), count, properties.data(), firstPlane.data(),
			requested, out.data(), found.empty() ? nullptr : found.data(), false);
		Return(slots, mirrored, Status::Ok);
		return nullptr;
	}
	)
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t unitID = Load(ids, i);
		const std::int32_t unitArg = args.empty() ? arg : Load(args, i);
		if (direct != nullptr && i + columns::PREFETCH_UNIT < count)
			direct->prefetch(Load(ids, i + columns::PREFETCH_UNIT), 0);
		const void* unit = direct != nullptr ? direct->find(unitID) : nullptr;
		std::uint32_t bits = 0;
		for (std::uint32_t r = 0; r < requested; ++r) {
			const Planes at{out.data() + std::size_t(firstPlane[r]) * count * 4, count};
			if (ReadEntry(direct, unit, native, properties[r], unitID, unitArg, at, i))
				bits |= 1u << static_cast<std::uint32_t>(properties[r]);
		}
		if (!found.empty())
			std::memcpy(found.data() + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	Return(slots, any, Status::Ok);
	return nullptr;
}

// fly-units(ids, count, directions, velocities, done) -> i64, synced only.
//
// `directions`: 6 planes (front xyz, right xyz) of unit vectors, or 0: each as
// set-unit-direction stores it once normalised, the caller having normalised
// it (a vector off unit length is refused). `velocities`: 3 planes, or 0:
// move-ctrl set-velocity, skipped where the unit already moves at exactly that
// velocity. `done`: a byte per entry, 1 heading written, 4 velocity written,
// 8 velocity already that. Returns how many units took every part given.
// Without the direct access every entry runs the per-unit setters, which
// normalise the heading again.
wasm_trap_t* FlyUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 5)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const auto idsPointer = static_cast<std::uint32_t>(slots[0].i32);
	const auto count = static_cast<std::uint32_t>(slots[1].i32);
	const auto directionsPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto velocitiesPointer = static_cast<std::uint32_t>(slots[3].i32);
	const auto donePointer = static_cast<std::uint32_t>(slots[4].i32);
	if (count > MAX_ENTRIES || (directionsPointer == 0 && velocitiesPointer == 0)) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<const std::uint8_t> ids, directions, velocities;
	std::span<std::uint8_t> done;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		(directionsPointer != 0 && !state->memory.View(directionsPointer, std::size_t(count) * 24, directions)) ||
		(velocitiesPointer != 0 && !state->memory.View(velocitiesPointer, std::size_t(count) * 12, velocities)) ||
		(donePointer != 0 && !state->memory.MutableView(donePointer, count, done))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!guard.Charge(std::uint64_t(count) * 11))
		return Trap(guard.Error());

	const Planes heading{const_cast<std::uint8_t*>(directions.data()), count};
	const Planes velocity{const_cast<std::uint8_t*>(velocities.data()), count};
	const columns::Direct* direct = DirectNow();
	DENSE_UNIT_STATE_ONLY(
	// the units in slot order, in one call
	if (direct != nullptr) {
		const std::uint32_t flown = direct->flyUnits(ids.data(), count, directions.empty() ? nullptr : directions.data(),
			velocities.empty() ? nullptr : velocities.data(), done.empty() ? nullptr : done.data());
		Return(slots, flown, Status::Ok);
		return nullptr;
	}
	)
	std::uint32_t applied = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		const std::int32_t unitID = Load(ids, i);
		if (direct != nullptr) {
			// the units lie apart in memory: start loading the ones a few entries on
			if (i + columns::PREFETCH_UNIT < count)
				direct->prefetch(Load(ids, i + columns::PREFETCH_UNIT), 0);
			if (i + columns::PREFETCH_POINTED < count)
				direct->prefetch(Load(ids, i + columns::PREFETCH_POINTED), 1);
		}
		std::array<float, 6> frontRight{};
		std::array<float, 3> speed{};
		if (!directions.empty()) {
			for (std::uint32_t c = 0; c < 6; ++c)
				frontRight[c] = heading.GetF32(c, i);
		}
		if (!velocities.empty()) {
			for (std::uint32_t c = 0; c < 3; ++c)
				speed[c] = velocity.GetF32(c, i);
		}
		bool all = true;
		std::uint8_t flags = 0;
		if (direct != nullptr) {
			flags = direct->fly(unitID, directions.empty() ? nullptr : frontRight.data(),
				velocities.empty() ? nullptr : speed.data(), all);
		} else {
			if (!directions.empty()) {
				SetUnitDirectionQuery query{};
				query.unitID = unitID;
				query.frontDir = {frontRight[0], frontRight[1], frontRight[2]};
				query.rightDir = {frontRight[3], frontRight[4], frontRight[5]};
				SetUnitDirectionResult result{};
				state->native->syncedCtrl->unit->SetUnitDirection(&query, &result);
				const bool ok = !Failed(result.error) && result.success;
				flags |= ok ? columns::FLY_HEADING : 0;
				all = all && ok;
			}
			if (!velocities.empty()) {
				MoveCtrlFloat3Query query{};
				query.unitID = unitID;
				query.value = {speed[0], speed[1], speed[2]};
				MoveCtrlResult result{};
				state->native->moveCtrl->SetVelocity(&query, &result);
				const bool ok = !Failed(result.error) && result.success;
				flags |= ok ? columns::FLY_VELOCITY : 0;
				all = all && ok;
			}
		}
		if (!done.empty())
			done[i] = flags;
		applied += all ? 1 : 0;
	}
	Return(slots, applied, Status::Ok);
	return nullptr;
}

// cus-operations(records, count, statuses) -> i64, synced only.
//
// `records`: `count` records of 10 words, each the arguments of one
// spring:cus operation call in its order (unit, instance, operation, piece,
// axis, target, value, then first, second, third as f32). Runs them in order,
// each as that call runs it. `statuses` (or 0): an i32 per record, the status
// that call returns (0 done). Returns how many completed.
wasm_trap_t* CusOperations(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr)
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 3)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const auto recordsPointer = static_cast<std::uint32_t>(slots[0].i32);
	const auto count = static_cast<std::uint32_t>(slots[1].i32);
	const auto statusesPointer = static_cast<std::uint32_t>(slots[2].i32);
	if (count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	constexpr std::size_t WORDS = 10;
	std::span<const std::uint8_t> records;
	std::span<std::uint8_t> statuses;
	if (!state->memory.View(recordsPointer, std::size_t(count) * WORDS * 4, records) ||
		(statusesPointer != 0 && !state->memory.MutableView(statusesPointer, std::size_t(count) * 4, statuses))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	const CusApi* cus = state->native->cus;
	if (cus == nullptr || cus->Operation == nullptr) {
		Return(slots, 0, Status::NotAvailable);
		return nullptr;
	}
	std::uint32_t completed = 0;
	const columns::Direct* direct = DirectNow();
	for (std::uint32_t i = 0; i < count; ++i) {
		// the single call's budget, per operation
		if (!guard.Charge(3))
			return Trap(guard.Error());
		for (int stage = 0; direct != nullptr && stage < 4; ++stage) {
			const std::uint32_t ahead = i + columns::PREFETCH_STAGES[stage];
			if (ahead < count) {
				std::int32_t unit;
				std::memcpy(&unit, records.data() + std::size_t(ahead) * WORDS * 4, 4);
				direct->prefetchScript(unit, stage);
			}
		}
		std::uint32_t word[WORDS];
		std::memcpy(word, records.data() + std::size_t(i) * WORDS * 4, sizeof(word));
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
		cus->Operation(&query, &result);
		const std::int32_t status = result.error != nullptr ? result.error->code
			: (result.completed != 0 ? 0 : static_cast<std::int32_t>(Status::OperationFailed));
		if (!statuses.empty())
			std::memcpy(statuses.data() + std::size_t(i) * 4, &status, 4);
		completed += status == 0 ? 1 : 0;
	}
	Return(slots, completed, Status::Ok);
	return nullptr;
}

// units-changed(cursor, kinds, units, unit-kinds, capacity) -> i64
//
// `cursor`: a u64 in guest memory, read and advanced; 0 before the first call.
// Writes the distinct units with a `kinds` change since (CUnitChangeLog kinds)
// to `units` (i32) and, unless 0, what changed to `unit-kinds` (u32), at most
// `capacity`. Status InvalidState: the history is gone (the first call, a new
// game, more changes than the log holds, or a module that does not see the
// live simulation unfiltered): treat every unit as changed; the cursor moved
// on. BufferOverflow: more than `capacity` units, the count needed; the cursor
// is left as it was.
wasm_trap_t* UnitsChanged(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 5)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const auto cursorPointer = static_cast<std::uint32_t>(slots[0].i32);
	const auto kinds = static_cast<std::uint32_t>(slots[1].i32);
	const auto unitsPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto kindsPointer = static_cast<std::uint32_t>(slots[3].i32);
	const auto capacity = static_cast<std::uint32_t>(slots[4].i32);
	if (capacity > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<std::uint8_t> cursorBytes, units, unitKinds;
	if (!state->memory.MutableView(cursorPointer, 8, cursorBytes) ||
		(capacity != 0 && !state->memory.MutableView(unitsPointer, std::size_t(capacity) * 4, units)) ||
		(capacity != 0 && kindsPointer != 0 &&
			!state->memory.MutableView(kindsPointer, std::size_t(capacity) * 4, unitKinds))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	std::uint64_t cursor;
	std::memcpy(&cursor, cursorBytes.data(), 8);

	// guest memory need not be aligned: collect here, then copy
	thread_local std::vector<std::int32_t> changedUnits;
	thread_local std::vector<std::uint32_t> changedKinds;
	changedUnits.resize(capacity);
	changedKinds.resize(capacity);
	std::uint32_t count = 0;
	std::uint64_t next = cursor + 1;
	const columns::Direct* direct = DirectNow();
	const int read = direct != nullptr
		? direct->changed(cursor, kinds, changedUnits.data(), changedKinds.data(), capacity, count, next)
		: 1;
	if (!guard.Charge(std::uint64_t(count) + 1))
		return Trap(guard.Error());
	std::memcpy(cursorBytes.data(), &next, 8);
	if (read == 1) {
		Return(slots, 0, Status::InvalidState);
		return nullptr;
	}
	if (read == 2) {
		Return(slots, count, Status::BufferOverflow);
		return nullptr;
	}
	if (count != 0) {
		std::memcpy(units.data(), changedUnits.data(), std::size_t(count) * 4);
		if (!unitKinds.empty())
			std::memcpy(unitKinds.data(), changedKinds.data(), std::size_t(count) * 4);
	}
	Return(slots, count, Status::Ok);
	return nullptr;
}

wasm_trap_t* SetUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	const columns::Direct* direct = DirectNow();
	return Column(environment, caller, slots, slotCount, true,
		[direct](const NativeInterface& native, UnitColumn property, std::int32_t unit, std::int32_t arg,
			const Planes& in, std::uint32_t i) {
			if (direct != nullptr) {
				const int written = direct->write(const_cast<void*>(direct->find(unit)), property, arg, in, i);
				if (written >= 0)
					return written == 1;
			}
			return WriteUnit(native, property, unit, arg, in, i);
		});
}

wasm_trap_t* GetUnitsRulesParam(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 6)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const auto idsPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto count = static_cast<std::uint32_t>(slots[3].i32);
	const auto outPointer = static_cast<std::uint32_t>(slots[4].i32);
	const auto foundPointer = static_cast<std::uint32_t>(slots[5].i32);
	if (count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	GuestCString<> name;
	std::span<const std::uint8_t> ids;
	std::span<std::uint8_t> out, found;
	if (!name.Read(state->memory, static_cast<std::uint32_t>(slots[0].i32), static_cast<std::uint32_t>(slots[1].i32)) ||
		!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.MutableView(outPointer, std::size_t(count) * 4, out) ||
		(foundPointer != 0 && !state->memory.MutableView(foundPointer, count, found))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!guard.Charge(std::uint64_t(count) * 4))
		return Trap(guard.Error());

	const Planes values{out.data(), count};
	std::uint32_t done = 0;
	if (const columns::Direct* direct = DirectNow()) {
		// get-unit-rules-param-f32 for a synced module, the key made once
		const std::string key(name.c_str());
		for (std::uint32_t i = 0; i < count; ++i) {
			const float* value = direct->rulesParamF32(direct->find(Load(ids, i)), key);
			values.F32(0, i, value != nullptr ? *value : 0.0f);
			if (!found.empty())
				found[i] = value != nullptr ? 1 : 0;
			done += value != nullptr ? 1 : 0;
		}
		Return(slots, done, Status::Ok);
		return nullptr;
	}
	for (std::uint32_t i = 0; i < count; ++i) {
		GetUnitRulesParamQuery query{};
		query.unitID = Load(ids, i);
		query.paramName = name.c_str();
		GetUnitRulesParamResult result{};
		state->native->rulesParams->GetUnitRulesParam(&query, &result);
		// as get-unit-rules-param-f32: a float parameter that exists
		const bool ok = !Failed(result.error) && result.exists && result.value.type == RULESPARAM_TYPE_FLOAT;
		values.F32(0, i, ok ? result.value.floatValue : 0.0f);
		if (!found.empty())
			found[i] = ok ? 1 : 0;
		done += ok ? 1 : 0;
	}
	Return(slots, done, Status::Ok);
	return nullptr;
}

bool Define(wasmtime_linker_t* linker, const char* name, std::size_t params,
	wasmtime_func_unchecked_callback_t callback, HostState* state, std::string& error)
{
	wasm_valkind_t kinds[8];
	for (std::size_t i = 0; i < params; ++i)
		kinds[i] = WASM_I32;
	const wasm_valkind_t results[] = {WASM_I64};
	auto* type = MakeFuncType(kinds, params, results, 1);
	auto* failure = DefineCoreImport(linker, "spring:columns", 14,
		name, std::char_traits<char>::length(name), type, callback, state);
	wasm_functype_delete(type);
	if (failure) {
		error = ErrorMessage(failure);
		return false;
	}
	return true;
}

} // namespace

// nearest-enemies(ids, count, ranges, options, out) -> i64, synced only.
//
// get-unit-nearest-enemy of every entry: `ranges` an f32 per entry, `options`
// bit 0 use LOS, bit 1 sphere distance, bit 2 check sight distance (as the
// per-unit query's options), `out` an i32 per entry, the enemy's ID or -1
// (none, or no such unit). Returns how many found one. The direct access
// answers the LOS cylinder query (options 1) for all entries from one pass
// over each side's visible enemies, with the per-unit query's results and tie
// order; any other query runs the per-unit native call per entry.
wasm_trap_t* NearestEnemies(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 5)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	const auto idsPointer = static_cast<std::uint32_t>(slots[0].i32);
	const auto count = static_cast<std::uint32_t>(slots[1].i32);
	const auto rangesPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto options = static_cast<std::uint32_t>(slots[3].i32);
	const auto outPointer = static_cast<std::uint32_t>(slots[4].i32);
	if (count > MAX_ENTRIES || options > 7) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<const std::uint8_t> ids, ranges;
	std::span<std::uint8_t> out;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.View(rangesPointer, std::size_t(count) * 4, ranges) ||
		!state->memory.MutableView(outPointer, std::size_t(count) * 4, out)) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!guard.Charge(std::uint64_t(count) * 20))
		return Trap(guard.Error());

	const columns::Direct* direct = DirectNow();
	if (direct != nullptr && options == 1) {
		static std::vector<std::int32_t> idValues, found;
		static std::vector<float> rangeValues;
		idValues.resize(count);
		rangeValues.resize(count);
		found.resize(count);
		std::memcpy(idValues.data(), ids.data(), std::size_t(count) * 4);
		std::memcpy(rangeValues.data(), ranges.data(), std::size_t(count) * 4);
		const std::uint32_t any = direct->nearestEnemies(idValues.data(), rangeValues.data(), count, found.data());
		std::memcpy(out.data(), found.data(), std::size_t(count) * 4);
		Return(slots, any, Status::Ok);
		return nullptr;
	}
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		float range;
		std::memcpy(&range, ranges.data() + std::size_t(i) * 4, 4);
		GetUnitNearestEnemyQuery query{};
		query.unitID = Load(ids, i);
		query.range = range;
		query.options.useLOS = (options & 1) != 0;
		query.options.sphereDistTest = (options & 2) != 0;
		query.options.checkSightDist = (options & 4) != 0;
		GetUnitNearestEnemyResult result{};
		state->native->unitsQuery->GetUnitNearestEnemy(&query, &result);
		const std::int32_t enemy = Failed(result.error) ? -1 : result.unitID;
		std::memcpy(out.data() + std::size_t(i) * 4, &enemy, 4);
		any += (enemy >= 0) ? 1 : 0;
	}
	Return(slots, any, Status::Ok);
	return nullptr;
}

// set-units-rules-param(name, name-bytes, ids, count, values, los, done) -> i64, synced only.
//
// set-unit-rules-param-f32 of every entry: the name once, `values` an f32 per
// entry, one `los` for all. `done` (or 0): a byte per entry, 1 where the unit
// took it. Returns how many took it. The direct access builds the name once and
// stores every entry as the per-unit import does (a value and LOS the unit
// already has publishes nothing); without it every entry runs the per-unit call.
wasm_trap_t* SetUnitsRulesParam(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || !Available(state))
		return Trap("Column host binding is unavailable");
	if (slots == nullptr || slotCount != 7)
		return Trap("Column core ABI signature mismatch");

	ImportGuard guard(state, 1);
	if (!guard.Ok())
		return Trap(guard.Error());
	std::string memoryError;
	if (!generated::EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);

	GuestCString<> name;
	if (!name.Read(state->memory, static_cast<std::uint32_t>(slots[0].i32),
			static_cast<std::uint32_t>(slots[1].i32))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	const auto idsPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto count = static_cast<std::uint32_t>(slots[3].i32);
	const auto valuesPointer = static_cast<std::uint32_t>(slots[4].i32);
	const auto los = slots[5].i32;
	const auto donePointer = static_cast<std::uint32_t>(slots[6].i32);
	if (count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<const std::uint8_t> ids, values;
	std::span<std::uint8_t> done;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.View(valuesPointer, std::size_t(count) * 4, values) ||
		(donePointer != 0 && !state->memory.MutableView(donePointer, count, done))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!guard.Charge(std::uint64_t(count) * 6))
		return Trap(guard.Error());

	const columns::Direct* direct = DirectNow();
	if (direct != nullptr) {
		static std::vector<std::int32_t> idValues;
		static std::vector<float> floatValues;
		static std::string key;
		idValues.resize(count);
		floatValues.resize(count);
		std::memcpy(idValues.data(), ids.data(), std::size_t(count) * 4);
		std::memcpy(floatValues.data(), values.data(), std::size_t(count) * 4);
		key.assign(name.c_str());
		const std::uint32_t applied = direct->setRulesParamF32(key, idValues.data(), floatValues.data(), count, los,
			done.empty() ? nullptr : done.data());
		Return(slots, applied, Status::Ok);
		return nullptr;
	}
	std::uint32_t applied = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		float value;
		std::memcpy(&value, values.data() + std::size_t(i) * 4, 4);
		SetUnitRulesParamQuery query{};
		query.unitID = Load(ids, i);
		query.paramName = name.c_str();
		query.value.type = RULESPARAM_TYPE_FLOAT;
		query.value.floatValue = value;
		query.los = los;
		SetUnitRulesParamResult result{};
		state->native->rulesParams->SetUnitRulesParam(&query, &result);
		const bool ok = !Failed(result.error) && result.success;
		if (!done.empty())
			done[i] = ok ? 1 : 0;
		applied += ok ? 1 : 0;
	}
	Return(slots, applied, Status::Ok);
	return nullptr;
}

bool RegisterColumnsImports(wasmtime_linker_t* linker, HostState* state, std::string& error)
{
	return Define(linker, "get-units", 8, GetUnits, state, error) &&
		Define(linker, "set-units", 8, SetUnits, state, error) &&
		Define(linker, "get-units-rules-param", 6, GetUnitsRulesParam, state, error) &&
		Define(linker, "read-units", 8, ReadUnits, state, error) &&
		Define(linker, "fly-units", 5, FlyUnits, state, error) &&
		Define(linker, "nearest-enemies", 5, NearestEnemies, state, error) &&
		Define(linker, "set-units-rules-param", 7, SetUnitsRulesParam, state, error) &&
		Define(linker, "units-changed", 5, UnitsChanged, state, error) &&
		Define(linker, "cus-operations", 3, CusOperations, state, error);
}

#endif
} // namespace recoil::wasm::core
