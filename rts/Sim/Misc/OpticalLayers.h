/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include "System/float3.h"

// Sparse, per-ally-team subdivision of observer positions. Every node has
// tight eye bounds. The altitude bands affect grouping only, never the ray.
// Empty space does not allocate cells, including on null maps.
class OpticalLayers {
public:
	struct Observer {
		int id;
		float3 eye;
	};
	struct Group {
		float3 center;
		float3 halfSize;
		unsigned begin, end;
		unsigned after; // first group outside this subtree, in traversal order

		// At a common fraction t of all target-to-eye segments their cross
		// section is an axis-aligned box. If its farthest corner lies inside
		// one certified solid sphere, every segment must be blocked. A miss
		// proves nothing. Shrink the sphere for roundoff on large maps.
		bool InsideShadow(const float3& target, const float3& origin, float radius) const {
			const float3 axis = center - target;
			const float lenSq = axis.SqLength();
			if (lenSq == 0.0f || radius <= 0.5f)
				return false;

			const float3 offset = origin - target;
			const float t = std::clamp(offset.dot(axis) / lenSq, 0.0f, 1.0f);
			const float3 farthest = float3::fabs(offset - axis * t) + halfSize * t;
			return farthest.SqLength() < (radius - 0.5f) * (radius - 0.5f);
		}
	};

	void Reset() {
		observers.clear();
		groups.clear();
		reach = 0.0f;
	}

	void Build() {
		groups.clear();
		if (!observers.empty())
			low = high = observers.front().eye;
		for (const Observer& observer: observers) {
			low = float3::min(low, observer.eye);
			high = float3::max(high, observer.eye);
		}
		if (observers.size() >= MIN_GROUP)
			Split(0, observers.size(), 0);
	}

	size_t ReservedBytes() const {
		return observers.capacity() * sizeof(Observer) + groups.capacity() * sizeof(Group);
	}

	std::vector<Observer> observers;
	std::vector<Group> groups;
	float3 low, high; // around every eye
	float reach = 0.0f;

private:
	// Limit rebuilds to a fixed number of linear partitions. A tight group
	// inside one bin remains a leaf even when it contains many observers.
	static constexpr unsigned MIN_GROUP = 8;
	static constexpr unsigned MAX_DEPTH = 12;
	static constexpr float PITCH[] = {128.0f, 64.0f, 128.0f};

	void Split(unsigned begin, unsigned end, unsigned depth) {
		float3 low = observers[begin].eye;
		float3 high = low;
		for (unsigned i = begin + 1; i < end; ++i) {
			low = float3::min(low, observers[i].eye);
			high = float3::max(high, observers[i].eye);
		}
		const unsigned index = groups.size();
		const float3 center = (high + low) * 0.5f;
		groups.push_back({center, float3::max(high - center, center - low), begin, end, index + 1});
		if (end - begin <= 3 || depth >= MAX_DEPTH)
			return;

		int axis = 0;
		float span = 0.0f;
		for (int a = 0; a < 3; ++a) {
			const float cells = (high[a] - low[a]) / PITCH[a];
			if (cells > span) {
				span = cells;
				axis = a;
			}
		}
		if (span < 1.0f)
			return;
		float plane = std::floor(center[axis] / PITCH[axis]) * PITCH[axis];
		if (plane <= low[axis])
			plane += PITCH[axis];
		unsigned mid = begin;
		for (unsigned i = begin; i < end; ++i) {
			if (observers[i].eye[axis] < plane) {
				if (mid != i)
					std::swap(observers[mid], observers[i]);
				++mid;
			}
		}
		if (mid == begin || mid == end)
			return;
		Split(begin, mid, depth + 1);
		Split(mid, end, depth + 1);
		groups[index].after = groups.size();
	}
};
