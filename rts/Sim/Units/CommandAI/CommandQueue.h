/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _COMMAND_QUEUE_H
#define _COMMAND_QUEUE_H

#include "System/SimRenderState.h"
#include <algorithm>
#include <deque>
#include <span>
#include <vector>
#include "Command.h"
#include "Sim/Units/UnitChangeLog.h"

/// A wrapper class for std::deque<Command> to keep track of commands
///
/// A unit's own queue reports every change to the unit change log
/// (CUnitChangeLog::Commands), so a reader caching queues re-reads only those.
/// Reading never reports: every accessor is const and hands out const commands
/// and iterators, whatever path reached the queue (rendering, UI, selection and
/// the movement workers read it). A command is changed in place only through the
/// Mutable* accessors and is inserted or removed through the members that change
/// the queue; each reports the change. Those run on the simulation thread only.
class CCommandQueue {

	friend class CCommandAI;
	friend class CFactoryCAI;

	// see CommandAI.cpp for further creg stuff for this class
	CR_DECLARE_STRUCT(CCommandQueue)

	public:
		enum QueueType {
			CommandQueueType,
			NewUnitQueueType,
			BuildQueueType
		};

		inline QueueType GetType() const { return queueType; }

	public:
		/// limit to a float's integer range
		static const int maxTagValue = (1 << 24); // 16777216

		typedef std::deque<Command> basis;

		typedef basis::size_type              size_type;
		typedef basis::iterator               iterator;
		typedef basis::const_iterator         const_iterator;
		typedef basis::reverse_iterator       reverse_iterator;
		typedef basis::const_reverse_iterator const_reverse_iterator;

		inline bool empty() const { SimRenderBridge::CheckSimAccess(); return queue.empty(); }

		inline size_type size() const { SimRenderBridge::CheckSimAccess(); return queue.size(); }

		inline void push_back(const Command& cmd);
		inline void push_front(const Command& cmd);

		void emplace_back(Command&& cmd) {
			Changed();
			queue.emplace_back(cmd);
			queue.back().SetTag(GetNextTag());
		}
		void emplace_front(Command&& cmd) {
			Changed();
			queue.emplace_front(cmd);
			queue.front().SetTag(GetNextTag());
		}

		inline iterator insert(const_iterator pos, const Command& cmd);

		inline void pop_back()
		{
			Changed();
			queue.pop_back();
		}
		inline void pop_front()
		{
			Changed();
			queue.pop_front();
		}

		inline iterator erase(const_iterator pos)
		{
			Changed();
			return queue.erase(pos);
		}
		inline iterator erase(const_iterator first, const_iterator last)
		{
			Changed();
			return queue.erase(first, last);
		}
		inline void clear()
		{
			Changed();
			queue.clear();
		}
		// erases the commands `pred` holds for; a change only where it erases one
		template<typename Pred> size_type erase_if(Pred&& pred)
		{
			if (std::find_if(queue.cbegin(), queue.cend(), pred) == queue.cend())
				return 0;
			Changed();
			return std::erase_if(queue, pred);
		}

		// reads: const, never a change
		inline const_iterator end()   const { SimRenderBridge::CheckSimAccess(); return queue.end(); }
		inline const_iterator begin() const { SimRenderBridge::CheckSimAccess(); return queue.begin(); }

		inline const_reverse_iterator rend()   const { SimRenderBridge::CheckSimAccess(); return queue.rend(); }
		inline const_reverse_iterator rbegin() const { SimRenderBridge::CheckSimAccess(); return queue.rbegin(); }

		inline const Command& back()  const { SimRenderBridge::CheckSimAccess(); return queue.back(); }
		inline const Command& front() const { SimRenderBridge::CheckSimAccess(); return queue.front(); }

		inline const Command& at(size_type i) const { SimRenderBridge::CheckSimAccess(); return queue.at(i); }

		inline const Command& operator[](size_type i) const { return queue[i]; }

		// a command to change in place: a change of the queue (simulation thread only)
		inline Command& MutableFront() { Changed(); return queue.front(); }
		inline Command& MutableBack() { Changed(); return queue.back(); }
		inline Command& MutableAt(size_type i) { Changed(); return queue.at(i); }
		inline Command& Mutable(const_iterator pos) { Changed(); return queue[static_cast<size_type>(pos - queue.cbegin())]; }

		// A command to change in place across code that can call back into readers (event
		// handlers, unit scripts, synced modules), as a command's execution does: a change when
		// taken and again when the edit ends. A reader that collects the change log in such a
		// callback consumes the first mark; a write after the callback is still before the
		// second, so the reader's next collection reports it. Mutable* alone serves a change
		// made at once.
		class CommandEdit {
		public:
			CommandEdit(CCommandQueue& q, Command& c): queue(q), command(c) {}
			~CommandEdit() { queue.Changed(); }
			CommandEdit(const CommandEdit&) = delete;
			CommandEdit& operator=(const CommandEdit&) = delete;
			Command& operator*() const { return command; }
		private:
			CCommandQueue& queue;
			Command& command;
		};
		[[nodiscard]] inline CommandEdit EditFront() { return CommandEdit(*this, MutableFront()); }
		[[nodiscard]] inline CommandEdit Edit(const_iterator pos) { return CommandEdit(*this, Mutable(pos)); }

		/// Tag the queued commands, first to last. False, and nothing changed, unless there is one
		/// tag a command, each in [1, maxTagValue) and no two the same. The next command pushed
		/// is tagged `nextTag`, or after the highest when that is 0.
		inline bool SetTags(std::span<const int> tags, int nextTag);
		/// The tag the next command pushed gets.
		int PeekNextTag() const { return (tagCounter + 1 >= maxTagValue) ? 1 : tagCounter + 1; }

	private:
		CCommandQueue() : queueType(CommandQueueType), tagCounter(0) {};
		CCommandQueue(const CCommandQueue&);
		CCommandQueue& operator=(const CCommandQueue&);

	private:
		inline int GetNextTag();
		inline void SetQueueType(QueueType type) { queueType = type; }
		inline void Changed() const { unitChangeLog.Mark(ownerUnitID, CUnitChangeLog::Commands); }

	private:
		std::deque<Command> queue;
		QueueType queueType;
		int tagCounter;
		/// the unit whose own commands these are (CCommandAI), -1 for none
		int ownerUnitID = -1;
};


inline int CCommandQueue::GetNextTag()
{
	return (tagCounter = PeekNextTag());
}


inline bool CCommandQueue::SetTags(std::span<const int> tags, int nextTag)
{
	if (tags.size() != queue.size() || nextTag < 0 || nextTag >= maxTagValue)
		return false;

	std::vector<int> sorted(tags.begin(), tags.end());
	std::sort(sorted.begin(), sorted.end());
	if (!sorted.empty() && (sorted.front() < 1 || sorted.back() >= maxTagValue))
		return false;
	if (std::adjacent_find(sorted.begin(), sorted.end()) != sorted.end())
		return false;

	Changed();
	for (size_type i = 0; i < tags.size(); i++)
		queue[i].SetTag(tags[i]);
	if (nextTag > 0)
		tagCounter = nextTag - 1;
	else if (!sorted.empty())
		tagCounter = sorted.back();
	return true;
}


inline void CCommandQueue::push_back(const Command& cmd)
{
	Changed();
	queue.push_back(cmd);
	queue.back().SetTag(GetNextTag());
}


inline void CCommandQueue::push_front(const Command& cmd)
{
	Changed();
	queue.push_front(cmd);
	queue.front().SetTag(GetNextTag());
}


inline CCommandQueue::iterator CCommandQueue::insert(const_iterator pos, const Command& cmd)
{
	Command tmpCmd = cmd;
	tmpCmd.SetTag(GetNextTag());
	Changed();
	return queue.insert(pos, tmpCmd);
}


#endif // _COMMAND_QUEUE_H
