/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "UnitChangeLog.h"

#include <algorithm>

CUnitChangeLog unitChangeLog;

void CUnitChangeLog::Init()
{
	ring.assign(CAPACITY, Entry{-1, 0});
	lastEntry.clear();
	slot.clear();
	slotted.clear();
	head = 1;
	consumed = 0;
}

void CUnitChangeLog::Kill()
{
	Init();
}

void CUnitChangeLog::MarkSlow(int unitID, std::uint32_t kinds)
{
	if (ring.empty())
		ring.assign(CAPACITY, Entry{-1, 0});
	const auto index = static_cast<std::size_t>(unitID);
	if (lastEntry.size() <= index)
		lastEntry.resize(index + 1, 0);

	// widen the unit's last entry while no reader has read past it and the
	// ring still holds it; otherwise the change needs an entry of its own
	const std::uint64_t last = lastEntry[index];
	if (last != 0 && last >= consumed && head - last <= CAPACITY) {
		ring[last & (CAPACITY - 1)].kinds |= kinds;
		return;
	}
	ring[head & (CAPACITY - 1)] = Entry{unitID, kinds};
	lastEntry[index] = head;
	++head;
}

CUnitChangeLog::Read CUnitChangeLog::Collect(std::uint64_t cursor, std::uint32_t mask, std::int32_t* units,
	std::uint32_t* kinds, std::uint32_t capacity, std::uint32_t& count, std::uint64_t& next)
{
	count = 0;
	next = head;
	if (cursor == 0 || cursor > head || head - cursor > CAPACITY) {
		consumed = std::max(consumed, head);
		return Read::Lost;
	}

	std::uint32_t distinct = 0;
	for (std::uint64_t seq = cursor; seq < head; ++seq) {
		const Entry& entry = ring[seq & (CAPACITY - 1)];
		const std::uint32_t matched = entry.kinds & mask;
		if (matched == 0 || entry.unit < 0)
			continue;
		const auto index = static_cast<std::size_t>(entry.unit);
		if (slot.size() <= index)
			slot.resize(index + 1, 0);
		if (slot[index] != 0) {
			if (slot[index] <= capacity && kinds != nullptr)
				kinds[slot[index] - 1] |= matched;
			continue;
		}
		slot[index] = ++distinct;
		slotted.push_back(entry.unit);
		if (distinct <= capacity) {
			units[distinct - 1] = entry.unit;
			if (kinds != nullptr)
				kinds[distinct - 1] = matched;
		}
	}
	for (const std::int32_t unit: slotted)
		slot[static_cast<std::size_t>(unit)] = 0;
	slotted.clear();

	count = distinct;
	if (distinct > capacity) {
		next = cursor;
		return Read::Overflow;
	}
	consumed = std::max(consumed, head);
	return Read::Ok;
}
