/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "UnitChangeLog.h"

#include <algorithm>

CUnitChangeLog unitChangeLog;

void CUnitChangeLog::Init()
{
	for (Ring& ring: rings) {
		ring.entries.assign(CAPACITY, Entry{-1, 0, 0});
		ring.written = 0;
		ring.dropped = 0;
		ring.lastEntry.clear();
	}
	slot.clear();
	slotted.clear();
	head = 1;
	consumed = 0;
}

void CUnitChangeLog::Kill()
{
	Init();
}

void CUnitChangeLog::Restored()
{
	// no reader holds a cursor past `head`
	const std::uint64_t boundary = head + 1;
	Init();
	head = boundary;
	consumed = boundary;
	for (Ring& ring: rings)
		ring.dropped = boundary - 1;
}

void CUnitChangeLog::MarkSlow(int unitID, std::uint32_t kinds)
{
	for (int r = 0; r < RINGS; ++r) {
		if ((kinds & RING_KINDS[r]) != 0)
			MarkIn(r, unitID, kinds & RING_KINDS[r]);
	}
}

void CUnitChangeLog::MarkIn(int r, int unitID, std::uint32_t kinds)
{
	Ring& ring = rings[r];
	if (ring.entries.empty())
		ring.entries.assign(CAPACITY, Entry{-1, 0, 0});
	const auto index = static_cast<std::size_t>(unitID);
	if (ring.lastEntry.size() <= index)
		ring.lastEntry.resize(index + 1, 0);

	// widen the unit's last entry while no reader has read past it and the
	// ring still holds it; otherwise the change needs an entry of its own
	const std::uint64_t last = ring.lastEntry[index];
	if (last != 0 && ring.written - (last - 1) <= CAPACITY) {
		Entry& entry = ring.entries[(last - 1) & (CAPACITY - 1)];
		if (entry.seq >= consumed) {
			entry.kinds |= kinds;
			return;
		}
	}
	Entry& slotEntry = ring.entries[ring.written & (CAPACITY - 1)];
	if (ring.written >= CAPACITY)
		ring.dropped = slotEntry.seq;
	slotEntry = Entry{unitID, kinds, head};
	ring.lastEntry[index] = ++ring.written;
	++head;
}

bool CUnitChangeLog::LostAt(std::uint64_t cursor, std::uint32_t mask) const
{
	bool lost = (cursor == 0 || cursor > head);
	for (int r = 0; r < RINGS && !lost; ++r)
		lost = (mask & RING_KINDS[r]) != 0 && rings[r].dropped >= cursor;
	return lost;
}

std::uint64_t CUnitChangeLog::Span(std::uint64_t cursor, std::uint32_t mask) const
{
	if (LostAt(cursor, mask))
		return 0;
	// each walked entry has a sequence in [cursor, head), and a ring holds at most CAPACITY
	std::uint64_t held = 0;
	for (int r = 0; r < RINGS; ++r) {
		if ((mask & RING_KINDS[r]) != 0)
			held += std::min<std::uint64_t>(rings[r].written, CAPACITY);
	}
	return std::min(held, head - cursor);
}

CUnitChangeLog::Read CUnitChangeLog::Collect(std::uint64_t cursor, std::uint32_t mask, std::int32_t* units,
	std::uint32_t* kinds, std::uint32_t capacity, std::uint32_t& count, std::uint64_t& next)
{
	count = 0;
	next = head;
	if (LostAt(cursor, mask)) {
		consumed = std::max(consumed, head);
		return Read::Lost;
	}

	std::uint32_t distinct = 0;
	for (int r = 0; r < RINGS; ++r) {
		if ((mask & RING_KINDS[r]) == 0)
			continue;
		const Ring& ring = rings[r];
		// the first held entry at or after the cursor: sequences rise with the position.
		// Searched back from the newest entry in growing steps, then halving: a reader
		// that reads often looks only at the few newest entries, which are in cache.
		const std::uint64_t oldest = ring.written > CAPACITY ? ring.written - CAPACITY : 0;
		std::uint64_t lo = ring.written;
		std::uint64_t hi = ring.written;
		for (std::uint64_t step = 1; lo > oldest; step *= 2) {
			const std::uint64_t at = (lo - oldest > step) ? lo - step : oldest;
			if (ring.entries[at & (CAPACITY - 1)].seq < cursor) {
				hi = lo;
				lo = at + 1;
				break;
			}
			hi = at;
			lo = at;
		}
		while (lo < hi) {
			const std::uint64_t mid = lo + (hi - lo) / 2;
			if (ring.entries[mid & (CAPACITY - 1)].seq < cursor)
				lo = mid + 1;
			else
				hi = mid;
		}
		for (std::uint64_t pos = lo; pos < ring.written; ++pos) {
			const Entry& entry = ring.entries[pos & (CAPACITY - 1)];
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
