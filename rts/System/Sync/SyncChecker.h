/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef SYNCCHECKER_H
#define SYNCCHECKER_H

#include "System/SpringHash.h"
#include "System/SimRenderState.h"

#include <atomic>
#include <cassert>
#include <array>

static constexpr size_t MAX_SYNC_HISTORY = 2500000; // 10MB, ~= 10 seconds of typical midgame
static constexpr size_t MAX_SYNC_HISTORY_FRAMES = 1000;

/**
 * @brief sync checker class
 *
 * A Lightweight sync debugger that just keeps a running checksum over all
 * assignments to synced variables.
 */
class CSyncChecker {

	public:
		/**
		 * Whether one thread (doesn't have to be the current thread!!!) is currently processing a SimFrame.
		 */
		static bool InSyncedCode() {
			if (!SimRenderBridge::IsRunning())
				return inSyncedCode > 0;
			return SimRenderBridge::detail::renderSnapshot == nullptr &&
				std::atomic_ref(inSyncedCode).load(std::memory_order_relaxed) > 0;
		}
		static void EnterSyncedCode() {
			if (SimRenderBridge::IsRunning())
				std::atomic_ref(inSyncedCode).fetch_add(1, std::memory_order_relaxed);
			else
				++inSyncedCode;
		}
		static void LeaveSyncedCode() {
			if (SimRenderBridge::IsRunning()) {
				auto counter = std::atomic_ref(inSyncedCode);
				assert(counter.load(std::memory_order_relaxed) > 0);
				counter.fetch_sub(1, std::memory_order_relaxed);
			} else {
				assert(inSyncedCode > 0);
				--inSyncedCode;
			}
		}

		/**
		 * Keeps a running checksum over all assignments to synced variables.
		 */
		static unsigned GetChecksum() { return g_checksum; }
		/**
		 * The same running checksum over the engine's own synced state only,
		 * without what SyncMeta adds (the synced Wasm modules' identities,
		 * memory sizes and job digests). Two builds of a module, or runs with
		 * and without Wasm jobs, can be compared with it; GetChecksum differs
		 * between them from the first frame that mixes those in.
		 */
		static unsigned GetEngineChecksum() { return g_engineChecksum; }
		static unsigned GetPrevChecksum() { return g_prevChecksum; }
		static void SetPrevChecksum(unsigned v) { g_prevChecksum = v; }
		static void NewFrame();
		static void debugSyncCheckThreading();
		static void Sync(uint32_t val);
		static void Sync(const void* p, unsigned size);
		/** Mixed into GetChecksum only: metadata about the simulation, not its state. */
		static void SyncMeta(uint32_t val);
		static void SyncMeta(const void* p, unsigned size);
		#ifdef SYNC_HISTORY
		static std::tuple<unsigned, unsigned, unsigned*> GetFrameHistory(unsigned rewindFrames);
		static std::pair<unsigned, unsigned*> GetHistory() { return std::make_pair(nextHistoryIndex, logs.data()); };
		static void NewGameFrame();
		#endif // SYNC_HISTORY

	private:

		/**
		 * The sync checksum
		 */
		static unsigned g_checksum;

		/**
		 * The checksum without SyncMeta's contributions
		 */
		static unsigned g_engineChecksum;

		/**
		 * Final checksum of the previous simulation frame.
		 */
		static unsigned g_prevChecksum;

		/**
		 * @brief in synced code
		 *
		 * Whether one thread (doesn't have to current thread!!!) is currently processing a SimFrame.
		 */
		alignas(std::atomic_ref<int>::required_alignment) static int inSyncedCode;

#ifdef SYNC_HISTORY
		/**
		 * Sync hash logs
		 */
		static void LogHistory();

		static unsigned nextHistoryIndex;
		static unsigned nextFrameIndex;
		static std::array<unsigned, MAX_SYNC_HISTORY> logs;
		static std::array<unsigned, MAX_SYNC_HISTORY_FRAMES> logFrames;
#endif // SYNC_HISTORY
};

#endif // SYNCDEBUGGER_H
