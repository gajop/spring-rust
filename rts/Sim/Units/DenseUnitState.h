/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef DENSE_UNIT_STATE_H
#define DENSE_UNIT_STATE_H

// A copy of every unit's moving state (position, mid position, velocity, the
// three axes) in one array indexed by unit id, so a reader of many units
// copies compact records instead of visiting each unit object.
//
// Compiled only with the CMake option RECOIL_DENSE_UNIT_STATE (default OFF);
// without it this header defines DENSE_UNIT_STATE_ONLY(...) as nothing and the
// engine is what it was.
//
// The members stay the state; this is a mirror of them:
// - CUnitHandler::UpdateUnits stores each unit after its update, with the unit
//   in cache, which covers the move types, collisions and slow updates;
// - the central writers (CSolidObject::Move, the direction setters,
//   UpdateMidAndAimPos, SetPosition / SetVelocity, a unit's death) mark the
//   unit, and a reader flushes the marked units before it reads;
// - SPRING_DENSE_UNIT_CHECK=1 compares every unit with its record at each
//   read and logs any difference (a writer that bypasses the marks).
//
// Unit ids are shuffled over [0, MAX_UNITS), so a reader's ids are scattered:
// one record per id (80 bytes, two cache lines) is fewer lines than one plane
// per component.

#ifdef RECOIL_DENSE_UNIT_STATE

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

class CUnit;

namespace recoil::dense {

struct UnitMotion {
	float pos[3];
	float midPos[3];
	float speed[3];
	float front[3];
	float up[3];
	float right[3];
	// 0 no unit, 1 alive, 2 dead (isDead) and not yet deleted
	std::int32_t state;
	// always 0: an 80-byte record, every one 16-byte aligned
	std::int32_t unused;
};
static_assert(sizeof(UnitMotion) == 80);

class UnitState {
public:
	static constexpr int MAX_LISTS = 32; // ThreadPool::MAX_THREADS

	void Init(std::size_t maxUnits);
	void Kill();

	// copy the unit now (its writers have run) and clear its mark
	void Store(const CUnit* unit);
	// a writer changed the unit: copy it at the next flush. Any thread.
	void Mark(int unitID);
	// the id holds no unit any more
	void Remove(int unitID);
	// copy every marked unit
	void Flush();
	// copy the unit if a writer changed it since its last copy (a read asks for just its units)
	void Refresh(std::size_t unitID);

	const UnitMotion* Records() const { return records.get(); }
	std::size_t Size() const { return size; }

	// every unit not marked against its record (a marked one is copied when read); returns the
	// differences (logs the first ones)
	std::size_t Check(const char* where) const;
	static bool CheckEnabled();

private:
	std::unique_ptr<UnitMotion[]> records;
	std::unique_ptr<std::atomic<std::uint8_t>[]> marks;
	std::array<std::vector<int>, MAX_LISTS> marked;
	std::size_t size = 0;
};

extern UnitState unitState;

} // namespace recoil::dense

#define DENSE_UNIT_STATE_ONLY(...) __VA_ARGS__

#else

#define DENSE_UNIT_STATE_ONLY(...)

#endif // RECOIL_DENSE_UNIT_STATE

#endif // DENSE_UNIT_STATE_H
