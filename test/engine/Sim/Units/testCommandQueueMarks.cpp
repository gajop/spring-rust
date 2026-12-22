/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// A unit's command queue reports changes to the unit change log, and reading it
// never does: rendering, UI and the movement workers read queues through
// non-const paths, and a mark from them would be a local or racing write into
// the simulation's log.

#include <catch_amalgamated.hpp>

#include <atomic>
#include <cstdint>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "Sim/Units/CommandAI/CommandQueue.h"
#include "Sim/Units/UnitChangeLog.h"

// The queue's owner in the engine; here only to make queues (CCommandQueue's
// constructor is its friends').
class CCommandAI {
public:
	explicit CCommandAI(int unitID) { commandQue.ownerUnitID = unitID; }
	CCommandQueue commandQue;
};

namespace {

// a non-const queue reads as a const one: nothing here hands out a mutable command
static_assert(std::is_same_v<decltype(std::declval<CCommandQueue&>().front()), const Command&>);
static_assert(std::is_same_v<decltype(std::declval<CCommandQueue&>().back()), const Command&>);
static_assert(std::is_same_v<decltype(std::declval<CCommandQueue&>()[0]), const Command&>);
static_assert(std::is_same_v<decltype(std::declval<CCommandQueue&>().at(0)), const Command&>);
static_assert(std::is_same_v<decltype(std::declval<CCommandQueue&>().begin()), CCommandQueue::const_iterator>);
static_assert(std::is_same_v<decltype(std::declval<CCommandQueue&>().rbegin()), CCommandQueue::const_reverse_iterator>);

std::vector<std::int32_t> Changed(std::uint64_t& cursor)
{
	std::vector<std::int32_t> units(64);
	std::uint32_t count = 0;
	std::uint64_t next = 0;
	const auto read = unitChangeLog.Collect(cursor, CUnitChangeLog::Commands, units.data(), nullptr,
		static_cast<std::uint32_t>(units.size()), count, next);
	REQUIRE(read != CUnitChangeLog::Read::Overflow);
	cursor = next;
	units.resize(read == CUnitChangeLog::Read::Ok ? count : 0);
	return units;
}

// every read a caller can make of a queue it holds as non-const
float ReadAll(CCommandQueue& queue)
{
	float sum = 0.0f;
	if (!queue.empty()) {
		sum += queue.front().GetID() + queue.back().GetID() + queue[0].GetID() + queue.at(0).GetID();
		for (const Command& command: queue)
			sum += command.GetNumParams();
		for (auto it = queue.rbegin(); it != queue.rend(); ++it)
			sum += it->GetID();
	}
	return sum + static_cast<float>(queue.size());
}

} // namespace

TEST_CASE("CommandQueue reads never mark, changes do", "[unit-change-log][command-queue]")
{
	unitChangeLog.Init();
	CCommandAI owner(12);
	CCommandQueue& queue = owner.commandQue;
	std::uint64_t cursor = 0;
	Changed(cursor); // the first read: lost

	queue.push_back(Command(1, 0, float3(1.0f, 2.0f, 3.0f)));
	queue.push_back(Command(2));
	CHECK(Changed(cursor) == std::vector<std::int32_t>{12});

	// reads, however reached: nothing
	const std::uint64_t head = unitChangeLog.Head();
	CHECK(ReadAll(queue) != 0.0f);
	CHECK(ReadAll(const_cast<CCommandQueue&>(std::as_const(queue))) != 0.0f);
	CHECK(unitChangeLog.Head() == head);
	CHECK(Changed(cursor).empty());

	// a command changed in place
	queue.MutableFront().SetParam(0, 5.0f);
	CHECK(Changed(cursor) == std::vector<std::int32_t>{12});
	queue.Mutable(queue.begin() + 1) = Command(3);
	CHECK(Changed(cursor) == std::vector<std::int32_t>{12});

	// an erase that erases nothing is no change; one that does is
	CHECK(queue.erase_if([](const Command& c) { return c.GetID() == 99; }) == 0);
	CHECK(Changed(cursor).empty());
	CHECK(queue.erase_if([](const Command& c) { return c.GetID() == 3; }) == 1);
	CHECK(Changed(cursor) == std::vector<std::int32_t>{12});
	queue.erase(queue.begin());
	CHECK(Changed(cursor) == std::vector<std::int32_t>{12});
	CHECK(queue.empty());

	// a queue without an owner unit (a factory's new-unit orders) marks nothing
	CCommandAI none(-1);
	none.commandQue.push_back(Command(4));
	CHECK(Changed(cursor).empty());
}

TEST_CASE("CommandQueue edits mark when they end, after a callback that read the log", "[unit-change-log][command-queue]")
{
	unitChangeLog.Init();
	CCommandAI owner(13);
	CCommandQueue& queue = owner.commandQue;
	std::uint64_t cursor = 0;
	Changed(cursor);
	queue.push_back(Command(1, 0, float3(1.0f, 2.0f, 3.0f)));
	CHECK(Changed(cursor) == std::vector<std::int32_t>{13});

	{
		// MobileCAI's unload: the front taken for editing, a callback (a Lua or Wasm callin
		// during the command's execution) reads the log, then the command is written
		const auto edit = queue.EditFront();
		CHECK(Changed(cursor) == std::vector<std::int32_t>{13}); // marked at the start
		(*edit).SetPos(0, float3(4.0f, 5.0f, 6.0f));
	}
	// the write after the callback's read is reported: the edit marked again as it ended
	CHECK(Changed(cursor) == std::vector<std::int32_t>{13});
	CHECK(queue.front().GetPos(0) == float3(4.0f, 5.0f, 6.0f));

	{
		const auto edit = queue.Edit(queue.begin());
		Changed(cursor);
		(*edit).SetParam(1, 7.0f);
	}
	CHECK(Changed(cursor) == std::vector<std::int32_t>{13});
	CHECK(Changed(cursor).empty());
}

TEST_CASE("CommandQueue tags can be put back", "[command-queue]")
{
	unitChangeLog.Init();
	CCommandAI owner(13);
	CCommandQueue& queue = owner.commandQue;
	for (int i = 0; i < 3; ++i)
		queue.push_back(Command(10, 0, float3(1.0f, 0.0f, 0.0f)));
	const auto tags = [&] {
		std::vector<int> all;
		for (const Command& command: queue)
			all.push_back(command.GetTag());
		return all;
	};
	const std::vector<int> saved{7, 40, 9};
	REQUIRE(queue.SetTags(saved, 52));
	CHECK(tags() == saved);
	CHECK(queue.PeekNextTag() == 52);
	queue.push_back(Command(10, 0, float3(1.0f, 0.0f, 0.0f)));
	CHECK(queue.back().GetTag() == 52);

	// refused whole: too few, twice the same, out of range
	const std::vector<int> now = tags();
	CHECK_FALSE(queue.SetTags(saved, 0));
	CHECK_FALSE(queue.SetTags(std::vector<int>{1, 2, 2, 3}, 0));
	CHECK_FALSE(queue.SetTags(std::vector<int>{0, 1, 2, 3}, 0));
	CHECK_FALSE(queue.SetTags(std::vector<int>{1, 2, 3, CCommandQueue::maxTagValue}, 0));
	CHECK(tags() == now);

	// without a next tag the count follows the highest; an empty queue keeps its count
	REQUIRE(queue.SetTags(std::vector<int>{4, 3, 2, 1}, 0));
	CHECK(queue.PeekNextTag() == 5);
	queue.clear();
	REQUIRE(queue.SetTags({}, 0));
	CHECK(queue.PeekNextTag() == 5);
}

TEST_CASE("CommandQueue reads on worker threads leave the log alone", "[unit-change-log][command-queue]")
{
	// as GroundMoveSystem's workers read their units' queues: concurrent readers of
	// non-const queues write nothing (a ThreadSanitizer build of this test checks it too)
	unitChangeLog.Init();
	std::vector<std::unique_ptr<CCommandAI>> owners;
	for (int unit = 0; unit < 8; ++unit) {
		owners.push_back(std::make_unique<CCommandAI>(unit));
		owners.back()->commandQue.push_back(Command(10 + unit, 0, float3(1.0f, 0.0f, 0.0f)));
	}
	std::uint64_t cursor = 0;
	Changed(cursor);
	Changed(cursor);
	const std::uint64_t head = unitChangeLog.Head();

	std::atomic<int> sum{0};
	std::vector<std::thread> workers;
	for (int t = 0; t < 4; ++t) {
		workers.emplace_back([&] {
			float local = 0.0f;
			for (int pass = 0; pass < 2000; ++pass) {
				for (const std::unique_ptr<CCommandAI>& owner: owners)
					local += ReadAll(owner->commandQue);
			}
			sum += static_cast<int>(local != 0.0f);
		});
	}
	for (std::thread& worker: workers)
		worker.join();
	CHECK(sum == 4);
	CHECK(unitChangeLog.Head() == head);
	CHECK(Changed(cursor).empty());
}
