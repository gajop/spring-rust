/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef DENSE_UNIT_STATE_H
#define DENSE_UNIT_STATE_H

// Dense unit state: with the CMake option RECOIL_DENSE_UNIT_STATE (default
// OFF) a unit keeps its velocity, heading, axes and middle and aim points in
// planes, one array per field, instead of in the unit object. The planes are
// the state: CWorldObject::speed and the CSolidObject fields are references
// bound to the unit's slot when it is constructed (Sim/Objects/DenseSlot.h).
//
// - A slot is the unit's page in unitMemPool, known from the object's address
//   when it is constructed (also on a savegame load) and fixed for its life.
//   A reader finds it from the unit pointer without touching the unit.
// - The planes are static (zero until a unit takes a slot), sized MAX_UNITS
//   and never reallocated; a slot's
//   values are built by the unit's constructor before anything reads them, so
//   a reused slot holds the new unit's values, never the last one's.
// - A unit's own code (its move type's update on a worker thread included)
//   writes only its own slot, as it wrote only its own members.
// - Savegames: CWorldObject and CSolidObject save the values their references
//   name (a creg serializer); features and projectiles keep theirs inside the
//   object, under the members' names.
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

// MAX_UNITS values of T, not constructed until a unit binds its slot
template<typename T> struct Plane {
	union Cell {
		T value;
		Cell() {}
		~Cell() {}
	};
	Cell cells[MAX_UNITS];

	T& operator[](std::size_t slot) { return cells[slot].value; }
	const T& operator[](std::size_t slot) const { return cells[slot].value; }
};

struct UnitPlanes {
	Plane<float4> speed;
	Plane<SyncedSshort> heading;
	Plane<SyncedFloat3> front;
	Plane<SyncedFloat3> right;
	Plane<SyncedFloat3> up;
	Plane<SyncedFloat3> mid;
	Plane<SyncedFloat3> aim;
};

extern UnitPlanes unitPlanes;

// the slot a unit is constructed in (`unit` is its unitMemPool page)
Slot UnitSlot(const void* unit);
// the slot of a live unit, from its pointer only
std::size_t SlotOf(const CUnit* unit);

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
