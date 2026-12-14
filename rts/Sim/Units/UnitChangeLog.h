/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef UNIT_CHANGE_LOG_H
#define UNIT_CHANGE_LOG_H

#include <cstdint>
#include <vector>

// Which units changed what since a reader last asked, so a reader that caches
// rarely-changing unit state (team, states, command queue, rules parameters,
// weapon targets and states, cloak) reads only what changed
// instead of every unit every frame.
//
// A reactive-storage / observer design (EnTT's `observer`, flecs' monitors)
// rather than per-component change ticks (Bevy, Unity DOTS chunk versions):
// a reader's cost is proportional to the changes, not to the units, because
// units live scattered in memory and testing a per-unit version would cost a
// cache miss per unit.
//
// The log is a ring of (unit, kinds) entries numbered by a sequence. A reader
// keeps a cursor (the sequence it read up to) and asks for the distinct units
// changed since. A unit marked again before any reader has read past its last
// entry only widens that entry's kinds, so between two reads a unit has one
// entry however often it changes. Marks are conservative: a reader may be told
// of a change that left the value as it was, never miss one.
//
// Weapon states change for hundreds of units every frame in a fight; they have
// a ring of their own, numbered from the same sequence: a reader walks only the
// rings of the kinds it asks for, so they do not slow the readers of the rare
// kinds.
//
// Sim thread only, and only synced code marks and collects: a collection
// decides whether a later mark widens an entry or appends one, so it is part of
// what synced readers see. Unsynced readers are told the history is lost and
// change nothing (WasmCoreColumnsDirect.cpp).
class CUnitChangeLog {
public:
	enum Kind : std::uint32_t {
		// created, died (isDead) or deleted; a created unit is marked with every kind
		Lifecycle = 1u << 0,
		// team and ally team (CUnit::ChangeTeam)
		Team = 1u << 1,
		// fire state and move state
		States = 1u << 2,
		// the command queue: any change, including a command changed in place
		// (CCommandQueue's changing members and Mutable* accessors)
		Commands = 1u << 3,
		// unit rules parameters
		RulesParams = 1u << 4,
		// a weapon's target: its type, unit or projectile, and (not for a unit
		// target, whose position follows the unit) its position (CWeapon::NoteTarget)
		WeaponTargets = 1u << 5,
		// a weapon's aim-ready (angleGood) or reload frame (reloadStatus), by anything:
		// the engine's aiming and firing, unit scripts and every API (CWeapon::SetAngleGood,
		// CWeapon::SetReloadStatus)
		WeaponStates = 1u << 6,
		// isCloaked (CUnit::SlowUpdateCloak, CUnit::ScriptDecloak)
		Cloak = 1u << 7,
		All = (1u << 8) - 1,
	};

	// entries a ring holds
	static constexpr std::uint32_t CAPACITY = 1u << 17;
	// the kinds of each ring
	static constexpr int RINGS = 2;
	static constexpr std::uint32_t RING_KINDS[RINGS] = {All & ~WeaponStates, WeaponStates};

	void Init();
	void Kill();
	// After a savegame's world is restored, which builds its units without marks:
	// every cursor given out before is lost, so each reader starts over with the
	// world it now sees. The log empties and its sequence moves past every cursor
	// given out (all came from this log since Init, the same on every peer).
	void Restored();

	void Mark(int unitID, std::uint32_t kinds)
	{
		if (unitID < 0)
			return;
		MarkSlow(unitID, kinds);
	}

	// The sequence the next entry gets; a reader that has read everything up
	// to now has this as its cursor. Always >= 1, so cursor 0 means "never read".
	std::uint64_t Head() const { return head; }

	enum class Read { Ok, Lost, Overflow };

	// The distinct units with a `mask` kind changed in [cursor, Head()), into
	// `units`/`kinds` (at most `capacity`). Lost: `cursor` is 0, ahead of the
	// log or older than what the ring holds; the reader must treat every unit as
	// changed. Overflow: more than `capacity` units changed; `count` is how many,
	// and nothing is consumed. On Ok and Lost, `next` is the cursor for the next read.
	Read Collect(std::uint64_t cursor, std::uint32_t mask, std::int32_t* units, std::uint32_t* kinds,
		std::uint32_t capacity, std::uint32_t& count, std::uint64_t& next);

	// At least as many entries as Collect(cursor, mask) walks (O(rings)): what a caller with
	// a budget charges before it reads. 0 where Collect answers Lost at once (LostAt: cursor 0,
	// ahead of the log, or older than a selected ring holds). A conservative bound for a live
	// cursor: it counts every sequence since the cursor, those of unselected rings included.
	std::uint64_t Span(std::uint64_t cursor, std::uint32_t mask) const;

private:
	// whether Collect(cursor, mask) answers Lost without walking (O(rings))
	bool LostAt(std::uint64_t cursor, std::uint32_t mask) const;

	void MarkSlow(int unitID, std::uint32_t kinds);
	void MarkIn(int ring, int unitID, std::uint32_t kinds);

	struct Entry {
		std::int32_t unit;
		std::uint32_t kinds;
		std::uint64_t seq;
	};

	struct Ring {
		std::vector<Entry> entries;
		// entries ever written; the ring holds the last CAPACITY of them
		std::uint64_t written = 0;
		// the sequence of the latest entry the ring has overwritten, 0 for none
		std::uint64_t dropped = 0;
		// per unit ID: the position + 1 of its latest entry, 0 for none
		std::vector<std::uint64_t> lastEntry;
	};

	Ring rings[RINGS];
	// per unit ID, while collecting: the output slot + 1 in the current collection
	std::vector<std::uint32_t> slot;
	std::vector<std::int32_t> slotted;
	// the sequence the next entry gets: >= 1, so cursor 0 means "never read"
	std::uint64_t head = 1;
	// the highest cursor any reader has been given: entries below it have been
	// read by someone, so a later change needs an entry of its own
	std::uint64_t consumed = 0;
};

extern CUnitChangeLog unitChangeLog;

#endif
