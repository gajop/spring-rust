/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

// Shared by the columns calls (WasmCoreColumnsCore.cpp), which the Core Wasm
// spring:columns bindings (WasmCoreColumnsBindings.cpp) and the native
// interface's ColumnsApi both run, and the engine's direct unit access for them
// (WasmCoreColumnsDirect.cpp).

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

#include "Sim/Units/DenseUnitState.h"

struct NativeInterface;

namespace recoil::wasm::core::columns {

// Property numbers are the ABI; never renumber them.
enum class UnitColumn : std::int32_t {
	Position = 1,      // f32 x3
	MidPosition = 2,   // f32 x3
	AimPosition = 3,   // f32 x3
	Velocity = 4,      // f32 x3
	Vectors = 5,       // f32 x9: front xyz, up xyz, right xyz
	AllyTeam = 6,      // i32
	Team = 7,          // i32
	DefId = 8,         // i32
	Alive = 9,         // i32 0/1: a valid unit not yet dead (always found)
	Cloaked = 10,      // i32 0/1
	Health = 11,       // f32 x2: health, max health
	Radius = 12,       // f32
	InLos = 13,        // i32 0/1, arg: ally team (always found; 0 where the per-unit import errs)
	InRadar = 14,      // i32 0/1, arg: ally team (as in-los)
	Stunned = 15,      // i32 0/1
	WeaponTarget = 16, // x5: type i32, unit i32, x y z f32; arg: weapon number from 1
	FireState = 17,    // i32
	MoveState = 18,    // i32
	MoveCtrlVelocity = 20, // set only, f32 x3: MoveCtrl.SetVelocity
	Direction = 21,        // set only, f32 x6: front xyz, right xyz (SetUnitDirection)
	Mass = 22,             // f32: GetUnitMass
	CurrentCommand = 23,   // x8: has i32, id i32, options i32, tag i32, paramCount i32, param0..2 f32
	// x(1 + 10 k), arg k: the first k (1..8, <= 0 reads 1) queue entries as they are:
	// count i32, then per entry id i32, options i32, tag i32, paramCount i32, param0..5 f32
	CommandQueue = 24,
	// set only, i32 0/1, arg: weapon number from 1 (SetUnitWeaponState "aimReady")
	WeaponAimReady = 25,
	// f32 x16, arg: piece number from 1: the piece's model-space matrix, column-major
	// (GetUnitPieceMatrix)
	PieceMatrix = 26,
	// f32, arg: weapon number from 1: get-unit-weapon-state's reloadFrame (the
	// frame the weapon comes off reload); set: SetUnitWeaponState "reloadFrame"
	WeaponReloadFrame = 27,
	// f32 seconds, arg: weapon number from 1: get-unit-weapon-state's
	// reloadTime; set: SetUnitWeaponState "reloadTime"
	WeaponReloadTime = 28,
};

constexpr std::int32_t LAST_PROPERTY = 28;

// Projectile property numbers are the ABI; never renumber them.
enum class ProjectileColumn : std::int32_t {
	Position = 1,     // f32 x3: GetProjectilePosition
	Velocity = 2,     // f32 x3: GetProjectileVelocity
	ViewPosition = 3, // f32 x3: GetProjectileViewPosition
	TimeToLive = 4,   // f32: GetProjectileTimeToLive
};
constexpr std::int32_t LAST_PROJECTILE_PROPERTY = 4;

// Feature property numbers are the ABI; never renumber them.
enum class FeatureColumn : std::int32_t {
	Valid = 1,     // i32 0/1: ValidFeatureID (always found)
	Position = 2,  // f32 x3: GetFeaturePosition
	Velocity = 3,  // f32 x3: GetFeatureVelocity
	Transform = 4, // f32 x16: GetFeatureTransformMatrix
};
constexpr std::int32_t LAST_FEATURE_PROPERTY = 4;

struct ReadPlan;
struct ProjectileReadPlan;
struct FeatureReadPlan;
constexpr std::uint32_t QUEUE_ENTRY_VALUES = 10;
constexpr std::uint32_t QUEUE_ENTRY_PARAMS = 6;
constexpr std::int32_t MAX_QUEUE_ENTRIES = 8;

inline std::uint32_t QueueEntries(std::int32_t arg)
{
	return static_cast<std::uint32_t>(std::clamp(arg, 1, MAX_QUEUE_ENTRIES));
}


// One plane per component, `count` 4-byte values each, in guest memory that
// need not be aligned.
struct Planes {
	std::uint8_t* base;
	std::uint32_t count;

	void F32(std::uint32_t plane, std::uint32_t i, float value) const
	{
		std::memcpy(base + (std::size_t(plane) * count + i) * 4, &value, 4);
	}
	void I32(std::uint32_t plane, std::uint32_t i, std::int32_t value) const
	{
		std::memcpy(base + (std::size_t(plane) * count + i) * 4, &value, 4);
	}
	std::int32_t GetI32(std::uint32_t plane, std::uint32_t i) const
	{
		std::int32_t value;
		std::memcpy(&value, base + (std::size_t(plane) * count + i) * 4, 4);
		return value;
	}
	float GetF32(std::uint32_t plane, std::uint32_t i) const
	{
		float value;
		std::memcpy(&value, base + (std::size_t(plane) * count + i) * 4, 4);
		return value;
	}
};

// Direct access to the simulation's units for a synced module, which sees
// every unit unfiltered: each entry reads or writes the unit itself, looked up
// once, rather than running the per-unit import's native call. Installed by
// the engine (WasmCoreColumnsDirect.cpp); without it (the binding tests) every
// entry runs the per-unit native call.
struct Direct {
	// Whether this call may read units directly: no visibility filter, no render snapshot.
	bool (*active)();
	// The unit with this ID, or nullptr.
	const void* (*find)(std::int32_t unitID);
	// Reads `property` of `unit` (may be nullptr) into `out` at entry `i`:
	// 1 read, 0 refused (as the per-unit import), -1 not read directly (run the native call).
	int (*read)(const void* unit, UnitColumn property, std::int32_t arg, const Planes& out, std::uint32_t i);
	// Writes `property` of `unit` (may be nullptr) from `in` at entry `i`, as set-units'
	// per-unit setter: 1 written, 0 refused, -1 not written directly (run the native call).
	int (*write)(void* unit, UnitColumn property, std::int32_t arg, const Planes& in, std::uint32_t i);
	// The float rules parameter `key` of `unit`, or nullptr.
	const float* (*rulesParamF32)(const void* unit, const std::string& key);
	// fly-units for one entry: `heading` is front xyz, right xyz (or nullptr),
	// `velocity` xyz (or nullptr). Returns the entry's done flags; `all` false
	// where a part given was refused.
	std::uint8_t (*fly)(std::int32_t unitID, const float* heading, const float* velocity, bool& all);
	// Start loading what an entry for this unit will touch (`stage` 0 the unit, 1 what it points to).
	void (*prefetch)(std::int32_t unitID, int stage);
	// Start loading what a get-units or set-units entry of `property` will touch: `stage` 0 the
	// unit's entry in the unit table, 1 the unit's lines the property reads or writes, 2 and 3
	// what those point to (a weapon's entry in the unit's list, then the weapon; a model
	// piece). The binding asks PREFETCH_STAGES entries ahead.
	void (*prefetchEntry)(UnitColumn property, std::int32_t unitID, std::int32_t arg, int stage);
	// The same for a cus-operations record: the unit's entry, its script pointer, the script.
	void (*prefetchScript)(std::int32_t unitID, int stage);
	// get-unit-nearest-enemy (LOS, cylinder) of every entry into `out` (-1 none);
	// returns how many found one.
	std::uint32_t (*nearestEnemies)(const std::int32_t* ids, const float* ranges, std::uint32_t count,
		std::int32_t* out);
	// set-unit-rules-param (float, `los`) of every entry: recoil::native::SetUnitsRulesParamF32.
	std::uint32_t (*setRulesParamF32)(const std::string& name, const std::int32_t* ids, const float* values,
		std::uint32_t count, std::int32_t los, std::uint8_t* done);
	// CUnitChangeLog::Collect; returns 0 Ok, 1 Lost, 2 Overflow.
	int (*changed)(std::uint64_t cursor, std::uint32_t mask, std::int32_t* units, std::uint32_t* kinds,
		std::uint32_t capacity, std::uint32_t& count, std::uint64_t& next);
	// CUnitChangeLog::Span: the entries `changed` would walk, at most.
	std::uint64_t (*changedSpan)(std::uint64_t cursor, std::uint32_t mask);
	// Render-snapshot bulk reads when SimRenderBridge::RenderSnapshotPtr() is active:
	// returns entry count when handled directly, or -1 to fall back to per-entry native calls.
	std::int64_t (*readUnitsSnap)(const ReadPlan& plan, const std::uint8_t* ids, std::uint32_t count,
		std::uint8_t* out, std::uint8_t* found);
	std::int64_t (*readProjectiles)(const ProjectileReadPlan& plan, const std::uint8_t* ids, std::uint32_t count,
		std::uint8_t* out, std::uint8_t* found);
	std::int64_t (*readFeatures)(const FeatureReadPlan& plan, const std::uint8_t* ids, std::uint32_t count,
		std::uint8_t* out, std::uint8_t* found);
	DENSE_UNIT_STATE_ONLY(
	// read-units of only the properties in MIRRORED_FIELDS, from the dense unit
	// planes (Sim/Units/DenseUnitState.h) where they hold them: the same values
	// and found bits. `ids` is the guest's i32 column, `properties` and
	// `firstPlane` the requested properties in order; returns how many entries
	// found any. `foundBytes`: a found byte per entry, as get-units writes,
	// instead of read-units' found bits.
	std::uint32_t (*readMirrored)(const std::uint8_t* ids, std::uint32_t count, const UnitColumn* properties,
		const std::uint32_t* firstPlane, std::uint32_t requested, std::uint8_t* out, std::uint8_t* found,
		bool foundBytes);
	// fly-units of every entry (`directions`: 6 planes or nullptr, `velocities`: 3 planes or
	// nullptr, `done`: a byte per entry or nullptr), the units in slot order: the same state as
	// `fly` per entry. Synced as one hash per nonempty lane pass of headings (its units' records
	// in slot order); under SYNCDEBUG or TRACE_SYNC, per unit through `fly`. Returns how many
	// entries took every part given.
	std::uint32_t (*flyUnits)(const std::uint8_t* ids, std::uint32_t count, const std::uint8_t* directions,
		const std::uint8_t* velocities, std::uint8_t* done);
	)
};

DENSE_UNIT_STATE_ONLY(
constexpr std::uint32_t MIRRORED_FIELDS = (1u << static_cast<std::uint32_t>(UnitColumn::Position)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::MidPosition)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Velocity)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Vectors)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Alive));
)

extern const Direct* direct;

// fly-units done flags
constexpr std::uint8_t FLY_HEADING = 1;
constexpr std::uint8_t FLY_VELOCITY = 4;
constexpr std::uint8_t FLY_VELOCITY_KEPT = 8;

// How many entries ahead the bulk imports prefetch.
constexpr std::uint32_t PREFETCH_UNIT = 8;
constexpr std::uint32_t PREFETCH_POINTED = 4;
// Direct::prefetchEntry's stages 0 to 3, this many entries ahead (an entry takes a few ns,
// a load from memory near 100).
constexpr std::uint32_t PREFETCH_STAGES[4] = {32, 24, 16, 8};

// The calls (WasmCoreColumnsCore.cpp). Arguments are checked by the caller (sizes,
// MAX_ENTRIES); pointers are host memory of any alignment, nullptr for an optional
// column not given. Per-unit calls go through `native` where the direct access is
// not active.

constexpr std::uint32_t MAX_ENTRIES = 1u << 20;
// cus-operations' words per record
constexpr std::size_t CUS_RECORD_WORDS = 10;

// A count and a status (the native error codes, which Core Wasm's Status shares).
struct Outcome {
	std::uint32_t count;
	std::int32_t status;
};

// The direct access for this call, or nullptr: per-unit native calls.
const Direct* DirectNow();
// Whether `native` has every table the per-unit calls use.
bool Available(const NativeInterface* native);
// Values per entry of `property` read (`set` false) or written; 0: refused.
std::uint32_t Components(std::int32_t property, bool set);
// The planes a read of `property` fills with the call's `arg`.
std::uint32_t ReadComponents(std::int32_t property, std::int32_t arg);

// read-units' properties in increasing order, the first plane of each and the planes in all.
struct ReadPlan {
	std::uint32_t fields = 0;
	std::array<UnitColumn, LAST_PROPERTY> properties{};
	std::array<std::uint32_t, LAST_PROPERTY> firstPlane{};
	std::uint32_t requested = 0;
	std::uint32_t planes = 0;
};
// false: a field the read refuses (unknown, set only, a command queue with per-entry args, none)
bool PlanRead(std::uint32_t fields, bool perEntryArgs, std::int32_t arg, ReadPlan& plan);

struct ProjectileReadPlan {
	std::uint32_t fields = 0;
	std::array<ProjectileColumn, LAST_PROJECTILE_PROPERTY> properties{};
	std::array<std::uint32_t, LAST_PROJECTILE_PROPERTY> firstPlane{};
	std::uint32_t requested = 0;
	std::uint32_t planes = 0;
};
bool PlanProjectiles(std::uint32_t fields, ProjectileReadPlan& plan);

struct FeatureReadPlan {
	std::uint32_t fields = 0;
	std::array<FeatureColumn, LAST_FEATURE_PROPERTY> properties{};
	std::array<std::uint32_t, LAST_FEATURE_PROPERTY> firstPlane{};
	std::uint32_t requested = 0;
	std::uint32_t planes = 0;
};
bool PlanFeatures(std::uint32_t fields, FeatureReadPlan& plan);

std::uint32_t ReadProjectiles(const NativeInterface& native, const ProjectileReadPlan& plan,
	const std::uint8_t* ids, std::uint32_t count, std::uint8_t* out, std::uint8_t* found);
std::uint32_t ReadFeatures(const NativeInterface& native, const FeatureReadPlan& plan,
	const std::uint8_t* ids, std::uint32_t count, std::uint8_t* out, std::uint8_t* found);

std::uint32_t GetUnits(const NativeInterface& native, UnitColumn property, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* args, std::int32_t arg, std::uint8_t* planes, std::uint8_t* found);
std::uint32_t SetUnits(const NativeInterface& native, UnitColumn property, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* args, std::int32_t arg, const std::uint8_t* values, std::uint8_t* done);
std::uint32_t ReadUnits(const NativeInterface& native, const ReadPlan& plan, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* args, std::int32_t arg, std::uint8_t* out, std::uint8_t* found);
std::uint32_t FlyUnits(const NativeInterface& native, const std::uint8_t* ids, std::uint32_t count,
	const std::uint8_t* directions, const std::uint8_t* velocities, std::uint8_t* done);
// NotAvailable without CusApi::Operation
Outcome CusOperations(const NativeInterface& native, const std::uint8_t* records, std::uint32_t count,
	std::uint8_t* statuses);
// Advances `cursor`; InvalidState: the history is gone; BufferOverflow: more than `capacity`
// units (the count), the cursor as it was. Only a `synced` caller reads the change log (a read
// is part of what synced readers see, CUnitChangeLog); any other is told the history is gone.
Outcome UnitsChanged(std::uint64_t& cursor, std::uint32_t kinds, std::uint8_t* units, std::uint8_t* unitKinds,
	std::uint32_t capacity, bool synced);
// The log entries UnitsChanged(cursor, kinds, synced) walks, at most: 0 where it reads none.
std::uint64_t UnitsChangedSpan(std::uint64_t cursor, std::uint32_t kinds, bool synced);
std::uint32_t GetUnitsRulesParam(const NativeInterface& native, const char* name, const std::uint8_t* ids,
	std::uint32_t count, std::uint8_t* out, std::uint8_t* found);
std::uint32_t NearestEnemies(const NativeInterface& native, const std::uint8_t* ids, std::uint32_t count,
	const std::uint8_t* ranges, std::uint32_t options, std::uint8_t* out);
std::uint32_t SetUnitsRulesParam(const NativeInterface& native, const char* name, const std::uint8_t* ids,
	std::uint32_t count, const std::uint8_t* values, std::int32_t los, std::uint8_t* done);

// The interface native modules' ColumnsApi (COLUMNS_API) runs its per-unit calls through;
// nullptr (no game): every call answers NotAvailable.
void SetNativeHost(const NativeInterface* native);

// Whether the native module whose callin runs on this thread is synced: its ColumnsApi
// units-changed reads the change log only then. NativeInterfaceEventClient opens one around
// each callin; outside any, a native caller is unsynced.
// Whether the native module whose callin runs on this thread is synced (NativeCallerScope).
// constinit: no initialisation wrapper, so the scope below is a load and two stores inline in
// every native callin.
inline constinit thread_local bool nativeSyncedCaller = false;

class NativeCallerScope {
public:
	explicit NativeCallerScope(bool synced): previous(nativeSyncedCaller) { nativeSyncedCaller = synced; }
	~NativeCallerScope() { nativeSyncedCaller = previous; }
	NativeCallerScope(const NativeCallerScope&) = delete;
	NativeCallerScope& operator=(const NativeCallerScope&) = delete;
private:
	bool previous;
};

// fly-units' heading: front and right as given, each of unit length (within float3's
// comparison epsilon) and finite, the per-unit setter's test without its normalisation;
// NaN fails it.
inline bool UnitLength(float x, float y, float z)
{
	const float d = (x * x + y * y + z * z) - 1.0f;
	// float3::cmp_eps(), and math::fabsf's comparison, written out for NaN to fail
	return d <= 1e-04f && d >= -1e-04f;
}
// and not parallel: ForcedSpin's up axis (right x front) of a length Normalize scales
// (float3::nrm_eps), CSolidObject::ForcedSpinIfUsable's test written out. The setter path
// only (a host call an entry), so refused entries make no call
inline bool HeadingGiven(const float* frontRight)
{
	const float fx = frontRight[0], fy = frontRight[1], fz = frontRight[2];
	const float rx = frontRight[3], ry = frontRight[4], rz = frontRight[5];
	const float ux = (ry * fz) - (rz * fy), uy = (rz * fx) - (rx * fz), uz = (rx * fy) - (ry * fx);
	return UnitLength(fx, fy, fz) && UnitLength(rx, ry, rz) && (ux * ux + uy * uy + uz * uz) > 1e-12f;
}
// fly-units' velocity: every component finite, and so the speed the setter derives from them
// (CWorldObject::SetVelocityAndSpeed: speed.w, float3::Length, the root of x*x + y*y + z*z,
// which a finite (1e30, 0, 0) makes infinite); anything else is refused
inline bool Finite(float value)
{
	// (bit_cast: a register move; the memcpy went through the stack)
	return (std::bit_cast<std::uint32_t>(value) & 0x7f800000u) != 0x7f800000u;
}
// One test per entry: the sum of squares is finite only where every component is (an infinite
// one squares to +inf, a NaN stays NaN) and the speed is (the sum is what its root is taken of).
inline bool FiniteVelocity(const float* xyz)
{
	return Finite(xyz[0] * xyz[0] + xyz[1] * xyz[1] + xyz[2] * xyz[2]);
}

} // namespace recoil::wasm::core::columns
