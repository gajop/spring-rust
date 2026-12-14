/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef DENSE_SLOT_H
#define DENSE_SLOT_H

// Where a world object keeps the fields that live in dense records when the
// engine is built with RECOIL_DENSE_UNIT_STATE (Sim/Units/DenseUnitState.h).
//
// Each such field is a reference, bound when the object is constructed: a
// unit's to its slot's record, any other object's (feature, projectile)
// to storage inside the object. A unit's script move type (MoveCtrl), built
// inside the unit, binds its velocity to the same record. Code that names the field is unchanged; the
// value is built in place with the field's own initialiser, at the field's
// place in the member order, so a synced field feeds CSyncChecker the same
// values in the same order as the plain member does.
//
// Without the option this header defines DENSE_UNIT_STATE_ONLY(...) as nothing
// and the fields are the plain members they always were.

#ifdef RECOIL_DENSE_UNIT_STATE

#include <cstring>
#include <new>
#include <type_traits>
#include <utility>

namespace recoil::dense {

enum class Field : int { Speed, Pos, ScriptVelocity, Front, Right, Up, RelMid, RelAim, Mid, Aim, Heading, Dead, Count };

// a unit's index in the records (its unit memory page), or none
struct Slot {
	int index = -1;
};

// the slot's storage of `field`; the records are static and never move
void* FieldStorage(int slot, Field field);

// the slot of the unit whose memory page holds `object` (a unit's script move type, built
// inside the unit, also on a savegame load), or none
Slot SlotContaining(const void* object);
// a unit's script move type is built in, or removed from, the unit in `slot`
void ScriptMoveType(int slot, bool active);

// storage for a field inside the object (unused by units): T is built in it
// only when the object binds its field there; zeroed first, so a unit's unused
// storage, which creg saves under the field's name, is never uninitialised
template<typename T> union Own {
	T value;
	Own() { std::memset(static_cast<void*>(this), 0, sizeof(*this)); }
	~Own() {}
};

template<typename T, typename... Args>
T& Bind(int slot, Field field, Own<T>& own, Args&&... args)
{
	static_assert(std::is_trivially_destructible_v<T>, "a slot is reused without destroying its value");
	void* at = (slot >= 0) ? FieldStorage(slot, field) : static_cast<void*>(&own.value);
	return *::new (at) T(std::forward<Args>(args)...);
}

} // namespace recoil::dense

#define DENSE_UNIT_STATE_ONLY(...) __VA_ARGS__

#else

#define DENSE_UNIT_STATE_ONLY(...)

#endif // RECOIL_DENSE_UNIT_STATE

#endif // DENSE_SLOT_H
