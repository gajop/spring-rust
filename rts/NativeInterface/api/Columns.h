#pragma once

#include <stdint.h>
#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Columns API (Native API 1.28)
//
// Properties of many units in one call: the native form of the Core Wasm
// `spring:columns` imports (rts/wasm/docs/columns_2026-10-31.md). Both run the
// same code (WasmCoreColumnsCore.cpp), so values, refusals, order, the dense
// unit state's slot walks and the change log are the same in either.
//
// Values cross as planes of 4-byte values: every entry's first component, then
// every entry's second, and so on. `property` numbers, `fields` bits, fly-units
// done flags, change kinds and nearest-enemy options are those of the Wasm
// imports. Pointers are borrowed for the call. A result's `error` is null on
// success, else InvalidArgument (a shape or argument the call refuses),
// BufferOverflow (`count` is how many values, or for units-changed units, the
// call needs) or InvalidState (units-changed: the history is lost; the cursor is
// as units-changed below says). NotAvailable: the engine is not running a game. PermissionDenied:
// a synced-only call (set-units, fly-units, set-units-rules-param,
// nearest-enemies, cus-operations; the Wasm imports a synced module alone may
// link) made outside a synced invocation, refused before it does anything. A
// synced invocation is a callin of a synced native module, or a synced callin
// (one the engine also sends synced Wasm worlds, made in the simulation's
// order) of a module loaded for every environment (All, a legacy DLL) while
// the simulation does not overlap rendering; units-changed answers likewise.
// An empty cus-operations call (count 0) does nothing and answers whether this
// callin may send them: the SDK asks it once per callin before it batches.
// ============================================================================

struct ColumnsResult {
	const Error* error;
	uint32_t count; // entries found, applied or listed (or what a BufferOverflow needs)
};

// get-units and set-units: one property (`property`, with its argument per
// entry in `args` or `arg` for all) of every unit in `ids`. get: `values`
// receives the planes and `flags` (or null) a byte per entry, 1 found. set:
// `values` holds the planes and `flags` (or null) receives 1 where applied.
struct ColumnsUnitsQuery {
	int32_t property;
	const int32_t* ids;
	uint32_t count;
	const int32_t* args;
	int32_t arg;
	uint32_t* values;
	uint32_t valueCount; // 4-byte values in `values`
	uint8_t* flags;
};

// read-units: every property in `fields` (bit n for property n) of every unit
// in `ids`, each property's planes in increasing property order; `found` (or
// null) a u32 per entry with bit n set where property n was read.
struct ColumnsReadUnitsQuery {
	uint32_t fields;
	const int32_t* ids;
	uint32_t count;
	const int32_t* args;
	int32_t arg;
	uint32_t* out;
	uint32_t outCount; // 4-byte values in `out`
	uint32_t* found;
};

// fly-units: `directions` 6 planes (front xyz, right xyz) of unit vectors and/or
// `velocities` 3 planes (MoveCtrl velocity), null for none; `done` (or null) a
// byte per entry: 1 heading written, 4 velocity written, 8 velocity already that.
// A heading off unit length or holding a NaN, and a non-finite velocity, are refused.
struct ColumnsFlyUnitsQuery {
	const int32_t* ids;
	uint32_t count;
	const float* directions;
	const float* velocities;
	uint8_t* done;
};

// get-units-rules-param: the float unit rules parameter `name` of every unit
// into `out` (0 where it has none), `found` (or null) a byte per entry. A name
// holding a NUL byte is InvalidArgument (here and in set-units-rules-param).
struct ColumnsGetRulesParamQuery {
	const char* name;
	uint32_t nameBytes;
	const int32_t* ids;
	uint32_t count;
	float* out;
	uint8_t* found;
};

// set-units-rules-param: set-unit-rules-param (float, `los`) of every entry;
// `done` (or null) a byte per entry, 1 where the unit took it.
struct ColumnsSetRulesParamQuery {
	const char* name;
	uint32_t nameBytes;
	const int32_t* ids;
	uint32_t count;
	const float* values;
	int32_t los;
	uint8_t* done;
};

// nearest-enemies: get-unit-nearest-enemy of every entry within its range;
// `options` 1 LOS, 2 sphere distance, 4 sight distance; `out` the enemy or -1.
struct ColumnsNearestEnemiesQuery {
	const int32_t* ids;
	uint32_t count;
	const float* ranges;
	uint32_t options;
	int32_t* out;
};

// units-changed: the distinct units with a change of a `kinds` kind since
// `*cursor` into `units` and, unless null, what changed into `unitKinds`, at
// most `capacity`; the cursor moves to the log's head. Start each match at 0:
// the log restarts each match, so a cursor kept from an earlier one is not
// detected. InvalidState (treat every unit as changed) in a synced invocation:
// the first call (cursor 0), more changes than the log keeps, or a savegame
// loaded in place (the engine moves the log past every earlier cursor); the
// cursor is set to the head, keep it. Outside a synced invocation (above):
// InvalidState, the log untouched and the cursor 0, so the next read in a synced
// invocation is InvalidState too. BufferOverflow: the cursor is kept.
struct ColumnsUnitsChangedQuery {
	uint64_t* cursor;
	uint32_t kinds;
	int32_t* units;
	uint32_t* unitKinds;
	uint32_t capacity;
};

// cus-operations: `count` records of 10 words (unit, instance, operation,
// piece, axis, target, value, then f32 first, second, third), each run as
// CusApi::Operation, in order; `statuses` an i32 per record, 0 done, every
// record run; null: stop at the first record that fails (none after it runs).
// `count` in the result: how many completed.
struct ColumnsCusOperationsQuery {
	const uint32_t* records;
	uint32_t count;
	int32_t* statuses;
};

// read-projectiles: every property in `fields` (bit n for ProjectileColumn n) of
// every projectile in `ids`, each property's planes in increasing property order;
// `found` (or null) a u32 per entry with bit n set where property n was read.
struct ColumnsReadProjectilesQuery {
	uint32_t fields;
	const int32_t* ids;
	uint32_t count;
	uint32_t* out;
	uint32_t outCount;
	uint32_t* found;
};

// read-features: every property in `fields` (bit n for FeatureColumn n) of every
// feature in `ids`, each property's planes in increasing property order; `found`
// (or null) a u32 per entry with bit n set where property n was read.
struct ColumnsReadFeaturesQuery {
	uint32_t fields;
	const int32_t* ids;
	uint32_t count;
	uint32_t* out;
	uint32_t outCount;
	uint32_t* found;
};

struct ColumnsApi {
	void (*GetUnits)(const ColumnsUnitsQuery* query, ColumnsResult* result);
	void (*SetUnits)(const ColumnsUnitsQuery* query, ColumnsResult* result);
	void (*ReadUnits)(const ColumnsReadUnitsQuery* query, ColumnsResult* result);
	void (*FlyUnits)(const ColumnsFlyUnitsQuery* query, ColumnsResult* result);
	void (*GetUnitsRulesParam)(const ColumnsGetRulesParamQuery* query, ColumnsResult* result);
	void (*SetUnitsRulesParam)(const ColumnsSetRulesParamQuery* query, ColumnsResult* result);
	void (*NearestEnemies)(const ColumnsNearestEnemiesQuery* query, ColumnsResult* result);
	void (*UnitsChanged)(const ColumnsUnitsChangedQuery* query, ColumnsResult* result);
	void (*CusOperations)(const ColumnsCusOperationsQuery* query, ColumnsResult* result);
	void (*ReadProjectiles)(const ColumnsReadProjectilesQuery* query, ColumnsResult* result);
	void (*ReadFeatures)(const ColumnsReadFeaturesQuery* query, ColumnsResult* result);
};

extern const ColumnsApi COLUMNS_API;

#ifdef __cplusplus
}
#endif
