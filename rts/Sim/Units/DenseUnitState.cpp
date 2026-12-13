/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "DenseUnitState.h"

#ifdef RECOIL_DENSE_UNIT_STATE

#include <cassert>
#include <cstdlib>
#include <cstdint>
#include <cstring>

#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Units/UnitMemPool.h"
#include "System/Log/ILog.h"

static_assert(UnitMemPool::NUM_PAGES() == MAX_UNITS, "one slot per unit memory page");

namespace recoil::dense {

UnitRecord unitRecords[MAX_UNITS];

void* FieldStorage(int slot, Field field)
{
	assert(slot >= 0 && slot < MAX_UNITS);
	switch (field) {
		case Field::Speed: return &unitPlanes.speed[slot];
		case Field::Heading: return &unitPlanes.heading[slot];
		case Field::Front: return &unitPlanes.front[slot];
		case Field::Right: return &unitPlanes.right[slot];
		case Field::Up: return &unitPlanes.up[slot];
		case Field::Mid: return &unitPlanes.mid[slot];
		case Field::Aim: return &unitPlanes.aim[slot];
		case Field::Count: break;
	}
	assert(false);
	return nullptr;
}

Slot UnitSlot(const void* unit)
{
	const std::size_t offset = unitMemPool.base_offset(unit);
	const std::size_t page = offset / UnitMemPool::PAGE_SIZE();
	// every unit is built in a page of unitMemPool (CR_BIND_DERIVED_POOL on load)
	assert(offset % UnitMemPool::PAGE_SIZE() == 0 && page < UnitMemPool::NUM_PAGES());
	if (offset % UnitMemPool::PAGE_SIZE() != 0 || page >= UnitMemPool::NUM_PAGES())
		return {};
	return {static_cast<int>(page)};
}

std::size_t SlotOf(const CUnit* unit)
{
	return unitMemPool.base_offset(unit) / UnitMemPool::PAGE_SIZE();
}

bool CheckEnabled()
{
	static const bool enabled = [] {
		const char* value = std::getenv("SPRING_DENSE_UNIT_CHECK");
		return value != nullptr && value[0] != '\0' && value[0] != '0';
	}();
	return enabled;
}

namespace {
std::uint64_t added = 0, reused = 0, reusedNextFrame = 0, unbuilt = 0;
int freedFrame[MAX_UNITS];

template<typename P> void Poison(const P& plane, std::size_t slot) { std::memset(static_cast<void*>(&plane[slot]), 0xff, sizeof(plane[slot])); }
template<typename P> bool Poisoned(const P& plane, std::size_t slot)
{
	const auto* bytes = reinterpret_cast<const unsigned char*>(&plane[slot]);
	for (std::size_t i = 0; i < sizeof(plane[slot]); ++i) {
		if (bytes[i] != 0xff)
			return false;
	}
	return true;
}
} // namespace

void Released(std::size_t slot)
{
	if (!CheckEnabled() || slot >= std::size_t(MAX_UNITS))
		return;
	freedFrame[slot] = gs->frameNum + 1; // 0: never freed
	const auto& p = unitPlanes;
	Poison(p.speed, slot); Poison(p.heading, slot); Poison(p.front, slot); Poison(p.right, slot);
	Poison(p.up, slot); Poison(p.mid, slot); Poison(p.aim, slot);
}

void Added(const CUnit* unit)
{
	if (!CheckEnabled())
		return;
	const std::size_t slot = SlotOf(unit);
	++added;
	if (freedFrame[slot] != 0) {
		++reused;
		// freed this frame or the last (deleted in one frame's unit update, taken by the next
		// frame's rules or the same frame's later callins)
		if (gs->frameNum + 1 - freedFrame[slot] <= 1)
			++reusedNextFrame;
	}
	const auto& p = unitPlanes;
	if (Poisoned(p.speed, slot) || Poisoned(p.heading, slot) || Poisoned(p.front, slot) || Poisoned(p.right, slot) ||
		Poisoned(p.up, slot) || Poisoned(p.mid, slot) || Poisoned(p.aim, slot)) {
		++unbuilt;
		LOG_L(L_WARNING, "[dense-check] frame=%d unit=%d slot=%u: a field still holds the deleted unit's poison",
			gs->frameNum, unit->id, unsigned(slot));
	}
}

void LogStateHash(const char* where)
{
	if (!CheckEnabled())
		return;
	std::uint64_t h = 1469598103934665603ull;
	const auto mix = [&h](const void* p, std::size_t n) {
		const auto* b = static_cast<const unsigned char*>(p);
		for (std::size_t i = 0; i < n; ++i)
			h = (h ^ b[i]) * 1099511628211ull;
	};
	const auto& units = unitHandler.GetActiveUnits();
	for (const CUnit* u: units) {
		mix(&u->id, sizeof(u->id));
		mix(&u->pos, sizeof(float3));
		mix(&u->speed, sizeof(float4));
		mix(&u->heading, sizeof(short));
		mix(&u->frontdir, sizeof(float3));
		mix(&u->rightdir, sizeof(float3));
		mix(&u->updir, sizeof(float3));
		mix(&u->midPos, sizeof(float3));
		mix(&u->aimPos, sizeof(float3));
	}
	LOG("[dense-check] %s frame=%d units=%u hash=%016llx", where, gs->frameNum, unsigned(units.size()),
		static_cast<unsigned long long>(h));
}

std::size_t Check(const char* where)
{
	static std::uint64_t checks = 0, units = 0, differences = 0;
	static int logged = 0;
	std::size_t found = 0;
	for (const CUnit* unit: unitHandler.GetActiveUnits()) {
		const std::size_t slot = SlotOf(unit);
		++units;
		const bool bound = slot < std::size_t(MAX_UNITS) &&
			&unit->speed == &unitPlanes.speed[slot] && &unit->heading == &unitPlanes.heading[slot] &&
			&unit->frontdir == &unitPlanes.front[slot] && &unit->rightdir == &unitPlanes.right[slot] &&
			&unit->updir == &unitPlanes.up[slot] && &unit->midPos == &unitPlanes.mid[slot] &&
			&unit->aimPos == &unitPlanes.aim[slot] && unitHandler.GetUnit(unit->id) == unit;
		if (bound)
			continue;
		++found;
		if (logged < 20) {
			++logged;
			LOG_L(L_WARNING, "[dense-check] %s frame=%d unit=%d slot=%u: its fields are not its slot's",
				where, gs->frameNum, unit->id, unsigned(slot));
		}
	}
	++checks;
	differences += found;
	static int reported = -1;
	if (gs->frameNum / 300 != reported) {
		reported = gs->frameNum / 300;
		LOG("[dense-check] frame=%d checks=%llu units=%llu differences=%llu added=%llu reused=%llu reused-within-a-frame=%llu unbuilt=%llu",
			gs->frameNum, static_cast<unsigned long long>(checks), static_cast<unsigned long long>(units),
			static_cast<unsigned long long>(differences), static_cast<unsigned long long>(added),
			static_cast<unsigned long long>(reused), static_cast<unsigned long long>(reusedNextFrame), static_cast<unsigned long long>(unbuilt));
	}
	return found;
}

} // namespace recoil::dense

#endif // RECOIL_DENSE_UNIT_STATE
