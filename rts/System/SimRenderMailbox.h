/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <list>
#include <mutex>
#include <utility>

namespace SimRenderBridge {

// One writer and one reader. Each keeps its own slot for as long as needed.
// Only the slot between them can be overwritten by an unconsumed publish.
template<typename Snapshot, typename Events, typename Mutex = std::mutex>
class SnapshotMailbox {
public:
	using EventQueue = std::list<Events>;

	Snapshot& WriteBuffer() { return slots[writeIndex]; }
	Snapshot& ReadBuffer() { return slots[readIndex]; }

	void Publish(EventQueue& events)
	{
		std::lock_guard lock(mutex);
		queuedEvents.splice(queuedEvents.end(), events);
		std::swap(publishedIndex, writeIndex);
		ready = true;
	}

	// Deliver render notifications without replacing an unchanged snapshot.
	void PublishEvents(EventQueue& events)
	{
		std::lock_guard lock(mutex);
		queuedEvents.splice(queuedEvents.end(), events);
	}

	// Calls `look` with the published snapshot the reader has not adopted yet, if there is
	// one. The writer swaps that slot out only under the lock.
	template<typename Look>
	bool PeekPublished(Look&& look)
	{
		std::lock_guard lock(mutex);
		if (!ready)
			return false;
		look(static_cast<const Snapshot&>(slots[publishedIndex]));
		return true;
	}

	bool Adopt(EventQueue& events)
	{
		std::lock_guard lock(mutex);
		events.splice(events.end(), queuedEvents);
		if (!ready)
			return false;

		std::swap(readIndex, publishedIndex);
		ready = false;
		return true;
	}

	// The caller must stop the writer and release all snapshot references.
	void Reset()
	{
		for (auto& slot : slots)
			slot = Snapshot{};
		queuedEvents.clear();
		ready = false;
		readIndex = 0;
		writeIndex = 1;
		publishedIndex = 2;
	}

private:
	std::array<Snapshot, 3> slots{};
	Mutex mutex;
	EventQueue queuedEvents;
	int readIndex = 0;
	int writeIndex = 1;
	int publishedIndex = 2;
	bool ready = false;
};

}
