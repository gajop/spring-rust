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
// The calls themselves are WasmCoreColumnsCore.cpp, which the native interface's
// ColumnsApi runs too; here the guest's memory is checked and viewed and the
// import's budget charged. A synced module (no visibility filter, no render
// snapshot) reads and writes the units directly (WasmCoreColumnsDirect.cpp), with
// the per-unit imports' synced results; elsewhere each entry runs the per-unit
// import's native call.
//
// `args` (an i32 column, or 0 to use `arg` for every entry) carries a
// property's argument: the ally team for in-los/in-radar, the weapon number
// (from 1) for weapon-target, or the queue scan limit past internal orders for
// current-command (<= 0 reads queue slot 0 verbatim). The result packs the number
// of entries found (or applied) with a status, as the other Core imports do.

#include "WasmCoreBindings.h"

#include <cstdint>
#include <cstring>
#include <span>
#include <string>

#include "WasmCoreColumns.h"
#include "WasmCoreGeneratedSupport.h"
#include "NativeInterface/NativeInterface.h"

namespace recoil::wasm::core {
#if defined(RECOIL_WASMTIME_AVAILABLE)
namespace {

using columns::MAX_ENTRIES;
using columns::UnitColumn;

using generated::ImportGuard;
using generated::Trap;

const std::uint8_t* Data(std::span<const std::uint8_t> column) { return column.empty() ? nullptr : column.data(); }
std::uint8_t* Data(std::span<std::uint8_t> column) { return column.empty() ? nullptr : column.data(); }

void Return(wasmtime_val_raw_t* slots, std::uint32_t value, Status status)
{
	slots[0].i64 = static_cast<std::int64_t>(PackU32(value, static_cast<std::int32_t>(status)));
}

void Return(wasmtime_val_raw_t* slots, columns::Outcome outcome)
{
	slots[0].i64 = static_cast<std::int64_t>(PackU32(outcome.count, outcome.status));
}

// The budget work of a parameter name, charged on its declared length before it is scanned
// or copied: one unit per 64 bytes.
std::uint64_t NameWork(std::size_t bytes) { return bytes / 64; }

// A charged name's bytes as a NUL-terminated string (valid until the next call on this
// thread), or nullptr where they hold a NUL: such a name names no parameter (as the native
// ColumnsApi refuses it).
const char* Name(std::span<const std::uint8_t> bytes)
{
	if (!bytes.empty() && std::memchr(bytes.data(), '\0', bytes.size()) != nullptr)
		return nullptr;
	thread_local std::string held;
	held.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	return held.c_str();
}

// The checks every columns import makes first; nullptr: the trap to return.
struct Entry {
	HostState* state = nullptr;
	ImportGuard guard;
	wasm_trap_t* trap = nullptr;

	Entry(void* environment, wasmtime_caller_t* caller, wasmtime_val_raw_t* slots, std::size_t slotCount,
		std::size_t expected, bool needsUnits)
		: state(static_cast<HostState*>(environment))
		, guard(state, 1)
	{
		if (state == nullptr || (needsUnits ? !columns::Available(state->native) : state->native == nullptr)) {
			trap = Trap("Column host binding is unavailable");
			return;
		}
		if (slots == nullptr || slotCount != expected) {
			trap = Trap("Column core ABI signature mismatch");
			return;
		}
		if (!guard.Ok()) {
			trap = Trap(guard.Error());
			return;
		}
		std::string memoryError;
		if (!generated::EnsureMemory(state, caller, memoryError))
			trap = Trap(memoryError);
	}
};

// The shared part of get-units and set-units.
wasm_trap_t* Column(void* environment, wasmtime_caller_t* caller, wasmtime_val_raw_t* slots,
	std::size_t slotCount, bool set)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 8, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const std::int32_t property = slots[0].i32;
	const auto idsPointer = static_cast<std::uint32_t>(slots[1].i32);
	const auto count = static_cast<std::uint32_t>(slots[2].i32);
	const auto argsPointer = static_cast<std::uint32_t>(slots[3].i32);
	const std::int32_t arg = slots[4].i32;
	const auto planesPointer = static_cast<std::uint32_t>(slots[5].i32);
	const auto planesBytes = static_cast<std::uint32_t>(slots[6].i32);
	const auto flagsPointer = static_cast<std::uint32_t>(slots[7].i32);

	const std::uint32_t components = columns::Components(property, set);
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
	if (!entry.guard.Charge(std::uint64_t(count) * (components + 2)))
		return Trap(entry.guard.Error());

	const auto column = static_cast<UnitColumn>(property);
	const std::uint32_t done = set
		? columns::SetUnits(*state->native, column, Data(ids), count, argsPointer != 0 ? Data(args) : nullptr, arg,
			Data(planes), flagsPointer != 0 ? Data(flags) : nullptr)
		: columns::GetUnits(*state->native, column, Data(ids), count, argsPointer != 0 ? Data(args) : nullptr, arg,
			Data(planes), flagsPointer != 0 ? Data(flags) : nullptr);
	Return(slots, done, Status::Ok);
	return nullptr;
}

wasm_trap_t* GetUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	return Column(environment, caller, slots, slotCount, false);
}

wasm_trap_t* SetUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	return Column(environment, caller, slots, slotCount, true);
}

// read-units(fields, ids, count, args, arg, out, out-bytes, found) -> i64
wasm_trap_t* ReadUnits(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 8, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const auto fields = static_cast<std::uint32_t>(slots[0].i32);
	const auto idsPointer = static_cast<std::uint32_t>(slots[1].i32);
	const auto count = static_cast<std::uint32_t>(slots[2].i32);
	const auto argsPointer = static_cast<std::uint32_t>(slots[3].i32);
	const std::int32_t arg = slots[4].i32;
	const auto outPointer = static_cast<std::uint32_t>(slots[5].i32);
	const auto outBytes = static_cast<std::uint32_t>(slots[6].i32);
	const auto foundPointer = static_cast<std::uint32_t>(slots[7].i32);

	columns::ReadPlan plan;
	if (count > MAX_ENTRIES || !columns::PlanRead(fields, argsPointer != 0, arg, plan)) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	const std::size_t needed = std::size_t(plan.planes) * count * 4;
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
	if (!entry.guard.Charge(std::uint64_t(count) * (plan.planes + 2)))
		return Trap(entry.guard.Error());

	Return(slots, columns::ReadUnits(*state->native, plan, Data(ids), count, argsPointer != 0 ? Data(args) : nullptr,
		arg, Data(out), foundPointer != 0 ? Data(found) : nullptr), Status::Ok);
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
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 5, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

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
	if (!entry.guard.Charge(std::uint64_t(count) * 11))
		return Trap(entry.guard.Error());

	// (a part given for no entries is still given: a pointer, not its view)
	static constexpr std::uint8_t none = 0;
	const std::uint8_t* directionPlanes = directionsPointer == 0 ? nullptr : count == 0 ? &none : directions.data();
	const std::uint8_t* velocityPlanes = velocitiesPointer == 0 ? nullptr : count == 0 ? &none : velocities.data();
	Return(slots, columns::FlyUnits(*state->native, Data(ids), count, directionPlanes, velocityPlanes,
		donePointer != 0 ? Data(done) : nullptr), Status::Ok);
	return nullptr;
}

// cus-operations(records, count, statuses) -> i64, synced only.
//
// `records`: `count` records of 10 words, each the arguments of one
// spring:cus operation call in its order (unit, instance, operation, piece,
// axis, target, value, then first, second, third as f32). Runs them in order,
// each as that call runs it. Two modes: `statuses` an i32 per record, the
// status that call returns (0 done), every record run; or 0, stopping at the
// first record that fails, none after it run. Returns how many completed (with
// no statuses, the index of the failed record).
wasm_trap_t* CusOperations(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 3, false);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const auto recordsPointer = static_cast<std::uint32_t>(slots[0].i32);
	const auto count = static_cast<std::uint32_t>(slots[1].i32);
	const auto statusesPointer = static_cast<std::uint32_t>(slots[2].i32);
	if (count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<const std::uint8_t> records;
	std::span<std::uint8_t> statuses;
	if (!state->memory.View(recordsPointer, std::size_t(count) * columns::CUS_RECORD_WORDS * 4, records) ||
		(statusesPointer != 0 && !state->memory.MutableView(statusesPointer, std::size_t(count) * 4, statuses))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (state->native->cus == nullptr || state->native->cus->Operation == nullptr) {
		Return(slots, 0, Status::NotAvailable);
		return nullptr;
	}
	// the single call's budget, per operation
	if (!entry.guard.Charge(std::uint64_t(count) * 3))
		return Trap(entry.guard.Error());
	Return(slots, columns::CusOperations(*state->native, Data(records), count,
		statusesPointer != 0 ? Data(statuses) : nullptr));
	return nullptr;
}

// units-changed(cursor, kinds, units, unit-kinds, capacity) -> i64
//
// `cursor`: a u64 in guest memory, read and advanced; 0 before the first call.
// Writes the distinct units with a `kinds` change since (CUnitChangeLog kinds)
// to `units` (i32) and, unless 0, what changed to `unit-kinds` (u32), at most
// `capacity`. Status InvalidState: the history is lost, treat every unit as
// changed; the cursor is as the public Lost contract says (spring-sdk
// `Changed::Lost`, rts/wasm/docs/columns_2026-10-31.md): the log's head where
// the log may be read (the first call, a new game or a loaded savegame, more
// changes than the log holds), 0 where it may not (an unsynced module, or one
// that does not see the live simulation unfiltered), so the next read is Lost
// too. Only a synced module reads the log, so local activity never changes what
// synced modules are told. BufferOverflow: more than `capacity` units, the
// count needed; the cursor is left as it was.
wasm_trap_t* UnitsChanged(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 5, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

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
	const bool synced = WasmEnvironmentMatrix::Policy(state->environment).synced;
	// charged for the log entries the read walks, before it walks them (a span of other
	// kinds costs the same as one that matches), and then for the units it copies out
	if (!entry.guard.Charge(columns::UnitsChangedSpan(cursor, kinds, synced) + 1))
		return Trap(entry.guard.Error());
	const columns::Outcome outcome = columns::UnitsChanged(cursor, kinds, Data(units), Data(unitKinds), capacity,
		synced);
	if (!entry.guard.Charge(outcome.count))
		return Trap(entry.guard.Error());
	std::memcpy(cursorBytes.data(), &cursor, 8);
	Return(slots, outcome);
	return nullptr;
}

wasm_trap_t* GetUnitsRulesParam(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 6, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const auto idsPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto count = static_cast<std::uint32_t>(slots[3].i32);
	const auto outPointer = static_cast<std::uint32_t>(slots[4].i32);
	const auto foundPointer = static_cast<std::uint32_t>(slots[5].i32);
	if (count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<const std::uint8_t> nameBytes, ids;
	std::span<std::uint8_t> out, found;
	if (!state->memory.View(static_cast<std::uint32_t>(slots[0].i32), static_cast<std::uint32_t>(slots[1].i32), nameBytes) ||
		!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.MutableView(outPointer, std::size_t(count) * 4, out) ||
		(foundPointer != 0 && !state->memory.MutableView(foundPointer, count, found))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	// the name's bytes are charged before anything copies or scans them
	if (!entry.guard.Charge(std::uint64_t(count) * 4 + NameWork(nameBytes.size())))
		return Trap(entry.guard.Error());
	const char* name = Name(nameBytes);
	if (name == nullptr) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	Return(slots, columns::GetUnitsRulesParam(*state->native, name, Data(ids), count, Data(out),
		foundPointer != 0 ? Data(found) : nullptr), Status::Ok);
	return nullptr;
}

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
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 5, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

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
	if (!entry.guard.Charge(std::uint64_t(count) * 20))
		return Trap(entry.guard.Error());
	Return(slots, columns::NearestEnemies(*state->native, Data(ids), count, Data(ranges), options, Data(out)),
		Status::Ok);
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
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 7, true);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const auto idsPointer = static_cast<std::uint32_t>(slots[2].i32);
	const auto count = static_cast<std::uint32_t>(slots[3].i32);
	const auto valuesPointer = static_cast<std::uint32_t>(slots[4].i32);
	const auto los = slots[5].i32;
	const auto donePointer = static_cast<std::uint32_t>(slots[6].i32);
	if (count > MAX_ENTRIES) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	std::span<const std::uint8_t> nameBytes, ids, values;
	std::span<std::uint8_t> done;
	if (!state->memory.View(static_cast<std::uint32_t>(slots[0].i32), static_cast<std::uint32_t>(slots[1].i32), nameBytes) ||
		!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.View(valuesPointer, std::size_t(count) * 4, values) ||
		(donePointer != 0 && !state->memory.MutableView(donePointer, count, done))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	// the name's bytes are charged before anything copies or scans them
	if (!entry.guard.Charge(std::uint64_t(count) * 6 + NameWork(nameBytes.size())))
		return Trap(entry.guard.Error());
	const char* name = Name(nameBytes);
	if (name == nullptr) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	Return(slots, columns::SetUnitsRulesParam(*state->native, name, Data(ids), count, Data(values), los,
		donePointer != 0 ? Data(done) : nullptr), Status::Ok);
	return nullptr;
}

// read-projectiles(fields, ids, count, out, out-bytes, found) -> i64
wasm_trap_t* ReadProjectiles(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 6, false);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const auto fields = static_cast<std::uint32_t>(slots[0].i32);
	const auto idsPointer = static_cast<std::uint32_t>(slots[1].i32);
	const auto count = static_cast<std::uint32_t>(slots[2].i32);
	const auto outPointer = static_cast<std::uint32_t>(slots[3].i32);
	const auto outBytes = static_cast<std::uint32_t>(slots[4].i32);
	const auto foundPointer = static_cast<std::uint32_t>(slots[5].i32);

	columns::ProjectileReadPlan plan;
	if (count > MAX_ENTRIES || !columns::PlanProjectiles(fields, plan)) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	const std::size_t needed = std::size_t(plan.planes) * count * 4;
	if (outBytes < needed) {
		Return(slots, static_cast<std::uint32_t>(needed), Status::BufferOverflow);
		return nullptr;
	}
	std::span<const std::uint8_t> ids;
	std::span<std::uint8_t> out, found;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.MutableView(outPointer, needed, out) ||
		(foundPointer != 0 && !state->memory.MutableView(foundPointer, std::size_t(count) * 4, found))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!entry.guard.Charge(std::uint64_t(count) * (plan.planes + 1)))
		return Trap(entry.guard.Error());

	Return(slots, columns::ReadProjectiles(*state->native, plan, Data(ids), count, Data(out),
		foundPointer != 0 ? Data(found) : nullptr), Status::Ok);
	return nullptr;
}

// read-features(fields, ids, count, out, out-bytes, found) -> i64
wasm_trap_t* ReadFeatures(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	static const unsigned hostId = spring::frame_stage::HostId(__func__);
	spring::frame_stage::nextHost = hostId;
	Entry entry(environment, caller, slots, slotCount, 6, false);
	if (entry.trap != nullptr)
		return entry.trap;
	HostState* state = entry.state;

	const auto fields = static_cast<std::uint32_t>(slots[0].i32);
	const auto idsPointer = static_cast<std::uint32_t>(slots[1].i32);
	const auto count = static_cast<std::uint32_t>(slots[2].i32);
	const auto outPointer = static_cast<std::uint32_t>(slots[3].i32);
	const auto outBytes = static_cast<std::uint32_t>(slots[4].i32);
	const auto foundPointer = static_cast<std::uint32_t>(slots[5].i32);

	columns::FeatureReadPlan plan;
	if (count > MAX_ENTRIES || !columns::PlanFeatures(fields, plan)) {
		Return(slots, 0, Status::InvalidArgument);
		return nullptr;
	}
	const std::size_t needed = std::size_t(plan.planes) * count * 4;
	if (outBytes < needed) {
		Return(slots, static_cast<std::uint32_t>(needed), Status::BufferOverflow);
		return nullptr;
	}
	std::span<const std::uint8_t> ids;
	std::span<std::uint8_t> out, found;
	if (!state->memory.View(idsPointer, std::size_t(count) * 4, ids) ||
		!state->memory.MutableView(outPointer, needed, out) ||
		(foundPointer != 0 && !state->memory.MutableView(foundPointer, std::size_t(count) * 4, found))) {
		Return(slots, 0, Status::OutOfBounds);
		return nullptr;
	}
	if (!entry.guard.Charge(std::uint64_t(count) * (plan.planes + 1)))
		return Trap(entry.guard.Error());

	Return(slots, columns::ReadFeatures(*state->native, plan, Data(ids), count, Data(out),
		foundPointer != 0 ? Data(found) : nullptr), Status::Ok);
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
		Define(linker, "cus-operations", 3, CusOperations, state, error) &&
		Define(linker, "read-projectiles", 6, ReadProjectiles, state, error) &&
		Define(linker, "read-features", 6, ReadFeatures, state, error);
}

#endif
} // namespace recoil::wasm::core
