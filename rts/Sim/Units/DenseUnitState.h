/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef DENSE_UNIT_STATE_H
#define DENSE_UNIT_STATE_H

// Dense unit state: with the CMake option RECOIL_DENSE_UNIT_STATE (default
// ON) a unit keeps its position, velocity, heading, axes, relative and world
// middle and aim points, dead flag and script move type velocity in its slot's
// record of a static array (UnitRecord; unitPlanes.<field>[slot] names one
// field), instead of in the unit object. The records are the state:
// CWorldObject::pos and speed, the CSolidObject fields, CUnit::isDead and
// CScriptMoveType::velVec are references bound to the unit's slot when it or
// its script move type is constructed (Sim/Objects/DenseSlot.h).
//
// - A slot is the unit's page in unitMemPool, known from the object's address
//   when it is constructed (also on a savegame load) and fixed for its life.
//   A reader finds it from the unit pointer without touching the unit.
// - The records are static (zero until a unit takes a slot), sized MAX_UNITS
//   and never reallocated; a slot's
//   values are built by the unit's constructor before anything reads them, so
//   a reused slot holds the new unit's values, never the last one's.
// - A unit's own code (its move type's update on a worker thread included)
//   writes only its own slot, as it wrote only its own members.
// - fly-units syncs one hash per pass of up to 32 records it writes, in slot order, not
//   each value in the game's order: the same state, another checksum (and its own sync
//   version).
// - Savegames: CWorldObject, CSolidObject, CUnit and CScriptMoveType save the
//   values their references name (a creg serializer); features and projectiles
//   keep theirs inside the object, under the members' names.
//
// Without the option this header defines DENSE_UNIT_STATE_ONLY(...) as nothing
// and the engine is what it was.

#include "Sim/Objects/DenseSlot.h"

#ifdef RECOIL_DENSE_UNIT_STATE

#include <cstddef>
#include <cstdint>

#include "Sim/Misc/GlobalConstants.h"
#include "System/float4.h"
#include "System/Sync/SyncedFloat3.h"
#include "System/Sync/SyncedPrimitive.h"

class CUnit;

namespace recoil::dense {

// a T not constructed until a unit binds its slot
template<typename T> union Cell {
	T value;
	Cell() {}
	~Cell() {}
};

// One slot's fields together, 128 bytes on two whole cache lines: fly-units and the readers
// visit a unit's fields together (one array per field, visited in the game's order, cost a line
// per field and unit: fly-units 0.43 -> 0.54 ms a frame for 2,000 ships); they now walk the
// slots in order (WasmCoreColumnsDirect.cpp), the records forwards, and touch nothing of the
// unit object. `scriptVelocity` is the velocity of the unit's script move type (MoveCtrl) and
// `scriptMove` whether it has one: both are kept by CScriptMoveType, built inside the unit.
struct alignas(64) UnitRecord {
	Cell<float4> speed;
	Cell<float3> pos;
	Cell<float3> scriptVelocity;
	Cell<SyncedFloat3> front;
	Cell<SyncedFloat3> right;
	Cell<SyncedFloat3> up;
	Cell<SyncedFloat3> relMid;
	Cell<SyncedFloat3> relAim;
	Cell<SyncedFloat3> mid;
	Cell<SyncedFloat3> aim;
	Cell<SyncedSshort> heading;
	Cell<bool> dead;
	std::uint8_t scriptMove;
};
static_assert(sizeof(UnitRecord) == 128);

extern UnitRecord unitRecords[MAX_UNITS];

// one field of every slot: planes.<field>[slot]
template<typename T, Cell<T> UnitRecord::*Member> struct Plane {
	T& operator[](std::size_t slot) const { return (unitRecords[slot].*Member).value; }
};

struct UnitPlanes {
	Plane<float4, &UnitRecord::speed> speed;
	Plane<float3, &UnitRecord::pos> pos;
	Plane<float3, &UnitRecord::scriptVelocity> scriptVelocity;
	Plane<SyncedSshort, &UnitRecord::heading> heading;
	Plane<SyncedFloat3, &UnitRecord::front> front;
	Plane<SyncedFloat3, &UnitRecord::right> right;
	Plane<SyncedFloat3, &UnitRecord::up> up;
	Plane<SyncedFloat3, &UnitRecord::relMid> relMid;
	Plane<SyncedFloat3, &UnitRecord::relAim> relAim;
	Plane<SyncedFloat3, &UnitRecord::mid> mid;
	Plane<SyncedFloat3, &UnitRecord::aim> aim;
	Plane<bool, &UnitRecord::dead> dead;
};

inline constexpr UnitPlanes unitPlanes{};

// the slot a unit is constructed in (`unit` is its unitMemPool page)
Slot UnitSlot(const void* unit);
// the slot of a live unit, from its pointer only
std::size_t SlotOf(const CUnit* unit);

// CSolidObject::ForcedSpin(front, right)'s values for up to N units at once, from the given
// axes and each unit's position and relative middle and aim points: the up axis, heading and
// middle and aim points. Each lane runs the scalar code's expressions in its order (no fused
// or reordered arithmetic; the engine's FP flags), so every value is the scalar one bit for
// bit; written lane-wise over plain arrays so the compiler vectorises it.
struct SpinLanes {
	static constexpr std::size_t N = 32;
	float front[3][N], right[3][N], pos[3][N], relMid[3][N], relAim[3][N];
	float up[3][N], mid[3][N], aim[3][N];
	int heading[N];
	// whether the lane's up axis had a length Normalize scales (CSolidObject::ForcedSpinIfUsable)
	std::uint8_t usable[N];
};
void Spin(SpinLanes& lanes, std::size_t n);
// SPRING_DENSE_UNIT_CHECK=1: lane `j`'s values against the scalar code's; logs and counts any
// that differ, returns whether they all match
bool CheckSpin(const SpinLanes& lanes, std::size_t j, int unitID);

// SPRING_DENSE_UNIT_CHECK=1: every live unit's fields are its slot's; a deleted unit's slot
// is filled with 0xff bytes, and a unit added in it must have built every field again
bool CheckEnabled();
void Released(std::size_t slot);
// SPRING_DENSE_UNIT_CHECK=1: logs `[dense-check] <where> frame=.. units=.. hash=..` over every
// active unit's id, pos and dense fields (savegame round trip: "save" and "load" must match)
void LogStateHash(const char* where);
void Added(const CUnit* unit);
// logs any unit whose fields are not its slot's; returns how many
std::size_t Check(const char* where);

} // namespace recoil::dense

#endif // RECOIL_DENSE_UNIT_STATE

#endif // DENSE_UNIT_STATE_H
