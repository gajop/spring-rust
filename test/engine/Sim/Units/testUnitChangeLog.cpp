/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <thread>
#include <vector>

#include "Sim/Units/IndexFlags.h"
#include "Sim/Units/UnitChangeLog.h"

namespace {

struct Read {
	CUnitChangeLog::Read status;
	std::vector<std::int32_t> units;
	std::vector<std::uint32_t> kinds;
	std::uint32_t count;
};

Read Collect(CUnitChangeLog& log, std::uint64_t& cursor, std::uint32_t mask, std::uint32_t capacity = 64)
{
	Read read{};
	read.units.resize(capacity);
	read.kinds.resize(capacity);
	std::uint64_t next = 0;
	read.status = log.Collect(cursor, mask, read.units.data(), read.kinds.data(), capacity, read.count, next);
	if (read.status != CUnitChangeLog::Read::Overflow) {
		read.units.resize(read.count);
		read.kinds.resize(read.count);
		cursor = next;
	}
	return read;
}

} // namespace

TEST_CASE("UnitChangeLog lists each changed unit once since a reader's cursor", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t cursor = 0;
	// the first read has no history
	CHECK(Collect(log, cursor, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
	CHECK(cursor == log.Head());

	log.Mark(5, CUnitChangeLog::Commands);
	log.Mark(7, CUnitChangeLog::Team);
	log.Mark(5, CUnitChangeLog::States);
	log.Mark(-1, CUnitChangeLog::All);
	const Read read = Collect(log, cursor, CUnitChangeLog::All);
	REQUIRE(read.status == CUnitChangeLog::Read::Ok);
	REQUIRE(read.units == std::vector<std::int32_t>{5, 7});
	CHECK(read.kinds[0] == (CUnitChangeLog::Commands | CUnitChangeLog::States));
	CHECK(read.kinds[1] == CUnitChangeLog::Team);

	// nothing since
	CHECK(Collect(log, cursor, CUnitChangeLog::All).units.empty());

	// a mask leaves other kinds out
	log.Mark(9, CUnitChangeLog::RulesParams);
	log.Mark(10, CUnitChangeLog::Commands);
	const Read masked = Collect(log, cursor, CUnitChangeLog::Commands);
	CHECK(masked.units == std::vector<std::int32_t>{10});
}

TEST_CASE("UnitChangeLog keeps a change made after a reader read the unit's last entry", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t a = log.Head();
	std::uint64_t b = log.Head();

	log.Mark(3, CUnitChangeLog::Commands);
	CHECK(Collect(log, a, CUnitChangeLog::All).units == std::vector<std::int32_t>{3});
	// unit 3 changes again after reader a read it: a sees it again, b sees it once
	log.Mark(3, CUnitChangeLog::States);
	const Read again = Collect(log, a, CUnitChangeLog::All);
	REQUIRE(again.units == std::vector<std::int32_t>{3});
	CHECK(again.kinds[0] == CUnitChangeLog::States);
	const Read late = Collect(log, b, CUnitChangeLog::All);
	REQUIRE(late.units == std::vector<std::int32_t>{3});
	CHECK(late.kinds[0] == (CUnitChangeLog::Commands | CUnitChangeLog::States));
}

TEST_CASE("UnitChangeLog reports overflow and lost history", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t cursor = log.Head();
	for (int unit = 0; unit < 10; ++unit)
		log.Mark(unit, CUnitChangeLog::Commands);
	const std::uint64_t before = cursor;
	const Read small = Collect(log, cursor, CUnitChangeLog::All, 4);
	CHECK(small.status == CUnitChangeLog::Read::Overflow);
	CHECK(small.count == 10);
	CHECK(cursor == before);
	CHECK(Collect(log, cursor, CUnitChangeLog::All, 16).count == 10);

	// more entries than the ring holds: lost; a reader then starts over from now
	std::uint64_t stale = cursor;
	for (std::uint32_t i = 0; i <= CUnitChangeLog::CAPACITY; ++i) {
		log.Mark(static_cast<int>(i % 7), CUnitChangeLog::Commands);
		// another reader keeps reading, so every mark needs an entry
		Collect(log, cursor, CUnitChangeLog::All, 16);
	}
	CHECK(Collect(log, stale, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
	CHECK(stale == log.Head());
	std::uint64_t ahead = log.Head() + 5;
	CHECK(Collect(log, ahead, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
}

TEST_CASE("UnitChangeLog keeps weapon states in a ring of its own, on one sequence", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t rare = log.Head();
	std::uint64_t weapons = log.Head();
	std::uint64_t both = log.Head();

	log.Mark(1, CUnitChangeLog::WeaponStates);
	log.Mark(2, CUnitChangeLog::Commands);
	log.Mark(1, CUnitChangeLog::Cloak);
	log.Mark(3, CUnitChangeLog::Lifecycle | CUnitChangeLog::WeaponStates);
	CHECK(Collect(log, rare, CUnitChangeLog::Commands | CUnitChangeLog::Lifecycle).units == std::vector<std::int32_t>{2, 3});
	CHECK(Collect(log, weapons, CUnitChangeLog::WeaponStates).units == std::vector<std::int32_t>{1, 3});
	const Read all = Collect(log, both, CUnitChangeLog::All);
	REQUIRE(all.units == std::vector<std::int32_t>{2, 1, 3});
	CHECK(all.kinds[0] == CUnitChangeLog::Commands);
	CHECK(all.kinds[1] == (CUnitChangeLog::Cloak | CUnitChangeLog::WeaponStates));
	CHECK(all.kinds[2] == (CUnitChangeLog::Lifecycle | CUnitChangeLog::WeaponStates));

	// a ring that overflows loses the history of its kinds only
	std::uint64_t stale = log.Head();
	std::uint64_t staleRare = log.Head();
	log.Mark(4, CUnitChangeLog::Team);
	for (std::uint32_t i = 0; i <= CUnitChangeLog::CAPACITY; ++i) {
		log.Mark(static_cast<int>(i % 7), CUnitChangeLog::WeaponStates);
		Collect(log, weapons, CUnitChangeLog::WeaponStates, 16);
	}
	CHECK(Collect(log, stale, CUnitChangeLog::WeaponStates).status == CUnitChangeLog::Read::Lost);
	CHECK(Collect(log, staleRare, CUnitChangeLog::Team).units == std::vector<std::int32_t>{4});
}

TEST_CASE("UnitChangeLog loses every earlier cursor when a savegame's world is restored", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	// a module asks before the save loads: an empty world, cursor 1
	std::uint64_t early = 0;
	CHECK(Collect(log, early, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
	REQUIRE(early == log.Head());
	// another reader read past a few marks
	log.Mark(3, CUnitChangeLog::Team);
	std::uint64_t late = early;
	CHECK(Collect(log, late, CUnitChangeLog::All).units == std::vector<std::int32_t>{3});
	std::uint64_t weapons = late;

	// the restored units come without marks; marks made while restoring are dropped too
	log.Mark(4, CUnitChangeLog::All);
	log.Restored();
	CHECK(log.Head() > late);
	for (std::uint64_t* cursor: {&early, &late}) {
		const std::uint64_t before = *cursor;
		CHECK(Collect(log, *cursor, CUnitChangeLog::Lifecycle).status == CUnitChangeLog::Read::Lost);
		CHECK(*cursor == log.Head());
		CHECK(*cursor != before);
	}
	CHECK(Collect(log, weapons, CUnitChangeLog::WeaponStates).status == CUnitChangeLog::Read::Lost);

	// after their lost read, the readers follow the restored world's marks
	CHECK(Collect(log, early, CUnitChangeLog::All).units.empty());
	log.Mark(7, CUnitChangeLog::Commands);
	log.Mark(8, CUnitChangeLog::WeaponStates);
	CHECK(Collect(log, early, CUnitChangeLog::All).units == std::vector<std::int32_t>{7, 8});
	CHECK(Collect(log, late, CUnitChangeLog::Commands).units == std::vector<std::int32_t>{7});
	CHECK(Collect(log, weapons, CUnitChangeLog::WeaponStates).units == std::vector<std::int32_t>{8});
}

TEST_CASE("UnitChangeLog's span bounds a read before it walks", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t cursor = log.Head();
	// a lost history walks nothing
	CHECK(log.Span(0, CUnitChangeLog::All) == 0);
	CHECK(log.Span(log.Head() + 1, CUnitChangeLog::All) == 0);
	// a history of other kinds only: a commands reader walks the entries of its ring, and pays
	// for them, though none match
	for (int unit = 0; unit < 50; ++unit)
		log.Mark(unit, CUnitChangeLog::Commands);
	CHECK(log.Span(cursor, CUnitChangeLog::Commands) >= 50);
	const Read read = Collect(log, cursor, CUnitChangeLog::Team);
	CHECK(read.status == CUnitChangeLog::Read::Ok);
	CHECK(read.units.empty());
	// nothing since: nothing to walk
	CHECK(log.Span(log.Head(), CUnitChangeLog::All) == 0);
}

TEST_CASE("UnitChangeLog's span is 0 for a cursor a ring has dropped", "[unit-change-log]")
{
	for (const std::uint32_t overrun : {CUnitChangeLog::WeaponStates, CUnitChangeLog::Commands}) {
		CUnitChangeLog log;
		log.Init();
		std::uint64_t old = 0;
		Collect(log, old, CUnitChangeLog::All);
		REQUIRE(old == log.Head());
		const std::uint32_t other = overrun == CUnitChangeLog::Commands ? CUnitChangeLog::WeaponStates
			: CUnitChangeLog::Commands;
		// one ring takes a ring's worth and one more, each unit its own entry
		for (int unit = 0; unit <= static_cast<int>(CUnitChangeLog::CAPACITY); ++unit)
			log.Mark(unit, overrun);
		// lost at once: nothing charged for the walk Collect will not do
		CHECK(log.Span(old, overrun) == 0);
		CHECK(log.Span(old, CUnitChangeLog::All) == 0);
		// a mask without the overrun ring is still a live read of that ring
		std::uint64_t cursor = old;
		CHECK(Collect(log, cursor, other).status == CUnitChangeLog::Read::Ok);
		cursor = old;
		CHECK(Collect(log, cursor, overrun).status == CUnitChangeLog::Read::Lost);
	}
	// a cursor from before a restore in place
	CUnitChangeLog log;
	log.Init();
	std::uint64_t old = 0;
	Collect(log, old, CUnitChangeLog::All);
	log.Mark(1, CUnitChangeLog::Commands);
	log.Restored();
	log.Mark(2, CUnitChangeLog::Commands);
	CHECK(log.Span(old, CUnitChangeLog::All) == 0);
	CHECK(Collect(log, old, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
}

TEST_CASE("UnitChangeLog: a denied read's cursor 0 never skips a later change", "[unit-change-log]")
{
	CUnitChangeLog log;
	log.Init();
	std::uint64_t synced = 0;
	Collect(log, synced, CUnitChangeLog::All);
	log.Mark(3, CUnitChangeLog::Commands);
	REQUIRE(Collect(log, synced, CUnitChangeLog::All).units == std::vector<std::int32_t>{3});

	// one reader, a synced read (consumed to the head), then a denied local one: the reserved
	// 0 (UnitsChanged), then one change, then a synced read again
	std::uint64_t cursor = synced;
	cursor = 0;
	log.Mark(4, CUnitChangeLog::States);
	// lost (read everything, which includes unit 4), and a cursor from the log
	CHECK(Collect(log, cursor, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
	log.Mark(5, CUnitChangeLog::States);
	CHECK(Collect(log, cursor, CUnitChangeLog::All).units == std::vector<std::int32_t>{5});

	// a restore in place of the change: lost as well
	cursor = 0;
	log.Restored();
	CHECK(Collect(log, cursor, CUnitChangeLog::All).status == CUnitChangeLog::Read::Lost);
	log.Mark(6, CUnitChangeLog::States);
	CHECK(Collect(log, cursor, CUnitChangeLog::All).units == std::vector<std::int32_t>{6});
}

TEST_CASE("IndexFlags: workers flag indices, the drain visits them once in index order", "[unit-change-log]")
{
	static CIndexFlags<300> flags;
	std::vector<std::size_t> seen;
	const auto drain = [&](std::size_t count) {
		seen.clear();
		flags.Drain(count, [&](std::size_t i) { seen.push_back(i); });
	};

	// an empty pass visits nothing
	drain(300);
	CHECK(seen.empty());

	// several workers, each its own range across word boundaries, two sharing a word
	const std::vector<std::vector<std::size_t>> chunks{{0, 63}, {64, 70, 127}, {128, 129}, {130, 299}};
	std::vector<std::thread> workers;
	for (const auto& chunk : chunks)
		workers.emplace_back([&chunk] { for (const std::size_t i : chunk) flags.Set(i); });
	for (std::thread& worker : workers)
		worker.join();

	drain(300);
	CHECK(seen == std::vector<std::size_t>{0, 63, 64, 70, 127, 128, 129, 130, 299});
	drain(300);
	CHECK(seen.empty());

	// a mark during the drain (a callback collecting at once) sees the earlier ones done
	CUnitChangeLog log;
	log.Init();
	std::uint64_t cursor = log.Head();
	flags.Set(5);
	flags.Set(9);
	flags.Drain(300, [&](std::size_t i) { log.Mark(static_cast<int>(i), CUnitChangeLog::WeaponStates); });
	const Read read = Collect(log, cursor, CUnitChangeLog::WeaponStates);
	CHECK(read.units == std::vector<std::int32_t>{5, 9});
}
