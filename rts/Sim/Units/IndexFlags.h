/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef INDEX_FLAGS_H
#define INDEX_FLAGS_H

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>

// Indices a parallel pass flags, one bit each in 64-index words. A worker writes only
// when it flags an index (the rare case), so an unflagged pass costs the workers
// nothing; after the join the sim thread drains the set bits in index order.
template<std::size_t N>
class CIndexFlags {
public:
	// any thread, during the pass
	void Set(std::size_t i) {
		words[i / 64].fetch_or(std::uint64_t(1) << (i % 64), std::memory_order_relaxed);
		if (!any.load(std::memory_order_relaxed))
			any.store(true, std::memory_order_relaxed);
	}

	// the joining thread, after the pass: f(i) for each set index below count, increasing,
	// and clears them; a pass with none set reads one flag
	template<typename F>
	void Drain(std::size_t count, F&& f) {
		if (!any.load(std::memory_order_relaxed))
			return;
		any.store(false, std::memory_order_relaxed);
		for (std::size_t w = 0, n = (count + 63) / 64; w < n; ++w) {
			std::uint64_t bits = words[w].load(std::memory_order_relaxed);
			if (bits == 0)
				continue;
			words[w].store(0, std::memory_order_relaxed);
			for (; bits != 0; bits &= bits - 1)
				f(w * 64 + std::size_t(std::countr_zero(bits)));
		}
	}

private:
	std::array<std::atomic<std::uint64_t>, (N + 63) / 64> words{};
	std::atomic<bool> any{false};
};

#endif
