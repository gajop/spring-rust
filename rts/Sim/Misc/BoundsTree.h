/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <vector>

#include "System/float3.h"

// The space swept by every line from one point to anywhere in a box. A box of no size is a line.
struct SightSweep {
	SightSweep(const float3& target, const float3& low, const float3& high)
		: from(target)
	{
		const float3 center = (low + high) * 0.5f;
		const float3 half = float3::max(high - center, center - low);
		for (int a = 0; a < 3; ++a) {
			// At fraction s of the way the lines fill center +- s * half on each axis, so a
			// box is touched while s * slope <= gap + reach on both sides of every axis.
			const float d = center[a] - target[a];
			slope[a][0] = d - half[a];
			slope[a][1] = -d - half[a];
			for (int side = 0; side < 2; ++side)
				inverse[a][side] = slope[a][side] != 0.0f ? 1.0f / slope[a][side] : 0.0f;
		}
	}

	/// Never false for a box one of the lines touches. MARGIN covers roundoff on the largest maps.
	bool Touches(const float3& low, const float3& high) const {
		float s0 = 0.0f;
		float s1 = 1.0f;
		for (int a = 0; a < 3; ++a) {
			const float limits[2] = {high[a] - from[a] + MARGIN, from[a] - low[a] + MARGIN};
			for (int side = 0; side < 2; ++side) {
				const float s = limits[side] * inverse[a][side];
				if (slope[a][side] > 0.0f)
					s1 = std::min(s1, s);
				else if (slope[a][side] < 0.0f)
					s0 = std::max(s0, s);
				else if (limits[side] < 0.0f)
					return false;
			}
		}
		// The division above can round either way.
		return s0 <= s1 + 1e-5f;
	}

	static constexpr float MARGIN = 1.0f;

	float3 from;
	float slope[3][2];
	float inverse[3][2];
};

// Boxes in a binary tree, for the few that one line or sweep can touch out of many.
class BoundsTree {
public:
	struct Box {
		float3 low, high;
		unsigned item;
	};

	void Build(std::vector<Box>&& source) {
		boxes = std::move(source);
		nodes.clear();
		if (!boxes.empty())
			Split(0, boxes.size());
	}

	/// Calls visit(item) for every box that `touches(low, high)` accepts, until one returns true.
	template<typename Touches, typename Visit>
	bool Find(const Touches& touches, const Visit& visit) const {
		for (unsigned i = 0; i < nodes.size();) {
			const Node& node = nodes[i];
			if (!touches(node.low, node.high)) {
				i = node.after;
				continue;
			}
			for (unsigned b = node.begin; b < node.end; ++b) {
				if ((node.end - node.begin == 1 || touches(boxes[b].low, boxes[b].high)) && visit(boxes[b].item))
					return true;
			}
			++i;
		}
		return false;
	}

private:
	struct Node {
		float3 low, high;
		unsigned begin, end; // its boxes; none in a node with children
		unsigned after;      // first node outside this subtree, in traversal order
	};
	static constexpr unsigned LEAF = 2;

	void Split(unsigned begin, unsigned end) {
		float3 low = boxes[begin].low;
		float3 high = boxes[begin].high;
		float3 first = low + high;
		float3 last = first;
		for (unsigned i = begin + 1; i < end; ++i) {
			low = float3::min(low, boxes[i].low);
			high = float3::max(high, boxes[i].high);
			first = float3::min(first, boxes[i].low + boxes[i].high);
			last = float3::max(last, boxes[i].low + boxes[i].high);
		}
		const unsigned index = nodes.size();
		nodes.push_back({low, high, begin, end, index + 1});
		if (end - begin <= LEAF)
			return;

		nodes[index].end = begin;
		const float3 spread = last - first;
		const int axis = (spread.x >= spread.y && spread.x >= spread.z) ? 0 : (spread.z >= spread.y ? 2 : 1);
		const unsigned mid = (begin + end) / 2;
		// Ties go by item, so every machine builds the same tree.
		std::nth_element(boxes.begin() + begin, boxes.begin() + mid, boxes.begin() + end, [axis](const Box& a, const Box& b) {
			const float ca = a.low[axis] + a.high[axis];
			const float cb = b.low[axis] + b.high[axis];
			return ca != cb ? ca < cb : a.item < b.item;
		});
		Split(begin, mid);
		Split(mid, end);
		nodes[index].after = nodes.size();
	}

	std::vector<Box> boxes;
	std::vector<Node> nodes;
};
