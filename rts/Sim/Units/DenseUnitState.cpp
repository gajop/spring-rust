/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "DenseUnitState.h"

#ifdef RECOIL_DENSE_UNIT_STATE

#include <cstdlib>
#include <cstring>

#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Objects/SolidObject.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "System/Log/ILog.h"
#include "System/Threading/ThreadPool.h"

static_assert(recoil::dense::UnitState::MAX_LISTS >= ThreadPool::MAX_THREADS);

namespace recoil::dense {

UnitState unitState;

namespace {
void Copy(float (&to)[3], const float3& v)
{
	to[0] = v.x;
	to[1] = v.y;
	to[2] = v.z;
}

std::int32_t StateOf(const CUnit* unit) { return unit == nullptr ? 0 : (unit->isDead ? 2 : 1); }
} // namespace

void UnitState::Init(std::size_t maxUnits)
{
	size = maxUnits;
	records = std::make_unique<UnitMotion[]>(size);
	std::memset(records.get(), 0, sizeof(UnitMotion) * size);
	marks = std::make_unique<std::atomic<std::uint8_t>[]>(size);
	for (std::size_t i = 0; i < size; ++i)
		marks[i].store(0, std::memory_order_relaxed);
	for (auto& list: marked)
		list.clear();
}

void UnitState::Kill()
{
	records.reset();
	marks.reset();
	size = 0;
	for (auto& list: marked)
		list = {};
}

void UnitState::Store(const CUnit* unit)
{
	const auto id = static_cast<std::size_t>(unit->id);
	if (id >= size)
		return;
	UnitMotion& r = records[id];
	Copy(r.pos, unit->pos);
	Copy(r.midPos, unit->midPos);
	Copy(r.speed, unit->speed);
	Copy(r.front, unit->frontdir);
	Copy(r.up, unit->updir);
	Copy(r.right, unit->rightdir);
	r.state = StateOf(unit);
	marks[id].store(0, std::memory_order_relaxed);
}

void UnitState::Mark(int unitID)
{
	const auto id = static_cast<std::size_t>(unitID);
	if (id >= size)
		return;
	// a unit is marked by each of its writers: the plain load keeps the later ones cheap
	if (marks[id].load(std::memory_order_relaxed) == 0 && marks[id].exchange(1, std::memory_order_relaxed) == 0)
		marked[ThreadPool::GetThreadNum()].push_back(unitID);
}

void UnitState::Remove(int unitID)
{
	const auto id = static_cast<std::size_t>(unitID);
	if (id >= size)
		return;
	std::memset(&records[id], 0, sizeof(UnitMotion));
	marks[id].store(0, std::memory_order_relaxed);
}

void UnitState::Flush()
{
	for (auto& list: marked) {
		for (const int id: list) {
			if (marks[id].load(std::memory_order_relaxed) == 0)
				continue; // stored since
			if (const CUnit* unit = unitHandler.GetUnit(id); unit != nullptr) {
				Store(unit);
			} else {
				Remove(id);
			}
		}
		list.clear();
	}
}

void UnitState::Refresh(std::size_t unitID)
{
	// the id stays in its marked list; Flush skips it (mark cleared) or copies it again
	if (unitID >= size || marks[unitID].load(std::memory_order_relaxed) == 0)
		return;
	if (const CUnit* unit = unitHandler.GetUnit(unitID); unit != nullptr) {
		Store(unit);
	} else {
		Remove(unitID);
	}
}

bool UnitState::CheckEnabled()
{
	static const bool enabled = [] {
		const char* value = std::getenv("SPRING_DENSE_UNIT_CHECK");
		return value != nullptr && value[0] != '\0' && value[0] != '0';
	}();
	return enabled;
}

std::size_t UnitState::Check(const char* where) const
{
	static std::uint64_t checks = 0, units = 0, differences = 0;
	static int logged = 0;
	std::size_t found = 0;
	for (std::size_t id = 0; id < size; ++id) {
		if (marks[id].load(std::memory_order_relaxed) != 0)
			continue;
		const CUnit* unit = unitHandler.GetUnit(id);
		const UnitMotion& r = records[id];
		UnitMotion want;
		std::memset(&want, 0, sizeof(want));
		if (unit != nullptr) {
			Copy(want.pos, unit->pos);
			Copy(want.midPos, unit->midPos);
			Copy(want.speed, unit->speed);
			Copy(want.front, unit->frontdir);
			Copy(want.up, unit->updir);
			Copy(want.right, unit->rightdir);
			++units;
		}
		want.state = StateOf(unit);
		if (std::memcmp(&want, &r, sizeof(want)) == 0)
			continue;
		++found;
		if (logged < 20) {
			++logged;
			LOG_L(L_WARNING, "[dense-check] %s frame=%d unit=%d state=%d/%d pos=(%f,%f,%f)/(%f,%f,%f) speed=(%f,%f,%f)/(%f,%f,%f)",
				where, gs->frameNum, int(id), want.state, r.state,
				want.pos[0], want.pos[1], want.pos[2], r.pos[0], r.pos[1], r.pos[2],
				want.speed[0], want.speed[1], want.speed[2], r.speed[0], r.speed[1], r.speed[2]);
		}
	}
	++checks;
	differences += found;
	static int reported = -1;
	if (gs->frameNum / 300 != reported) {
		reported = gs->frameNum / 300;
		LOG("[dense-check] frame=%d checks=%llu units=%llu differences=%llu", gs->frameNum,
			static_cast<unsigned long long>(checks), static_cast<unsigned long long>(units),
			static_cast<unsigned long long>(differences));
	}
	return found;
}

} // namespace recoil::dense

void CSolidObject::MarkDenseState() const
{
	if (id >= 0 && unitHandler.GetUnit(id) == this)
		recoil::dense::unitState.Mark(id);
}

#endif // RECOIL_DENSE_UNIT_STATE
