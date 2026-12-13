/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef DENSE_SLOT_H
#define DENSE_SLOT_H

// Where a world object keeps the fields that live in dense planes when the
// engine is built with RECOIL_DENSE_UNIT_STATE (Sim/Units/DenseUnitState.h).
//
// Each such field is a reference, bound when the object is constructed: a
// unit's to its slot in the planes, any other object's (feature, projectile)
// to storage inside the object. Code that names the field is unchanged; the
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

enum class Field : int { Speed, Heading, Front, Right, Up, Mid, Aim, Count };

// a unit's index in the planes (its unit memory page), or none
struct Slot {
	int index = -1;
};

// the slot's storage of `field`; the planes are static and never move
void* FieldStorage(int slot, Field field);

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
