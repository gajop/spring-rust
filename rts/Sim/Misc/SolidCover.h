/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <map>
#include <vector>

#include "Sim/Misc/BoundsTree.h"
#include "Sim/Misc/OpticalSlices.h"
#include "System/Matrix44f.h"

class CFeature;

// The features marked occludesLos, arranged so that a sightline or shot meets only those near it.
//
// Refresh() arranges them again after one was made, removed, moved or reshaped. Until then every
// question goes through all of them, so an answer never depends on when Refresh ran.
class CSolidCover {
public:
	struct Rock {
		const CFeature* feature;
		CMatrix44f toModel;
		float3 low, high; // round it, in the world
		float3 target;    // the target it was gathered for, in model space
		float3 core;      // the certified solid sphere, in the world
		float coreRadius;
		const CollisionMesh* mesh;   // null: no proof for groups of sightlines
		const OpticalSlices* slices; // null: none

		/// The mesh bounds stand for it: nothing outside them can block.
		bool Meshed() const;
		/// Quick proof that the line from the target to `eye` is blocked. False proves nothing.
		bool SurelyBlocks(const float3& worldTarget, const float3& eye) const;
		/// Whether that line is blocked, by the mesh itself.
		bool Blocks(const float3& worldTarget, const float3& eye) const;
	};

	void Clear();
	void Refresh();
	/// A marked feature was made, removed, moved or reshaped.
	void Changed() { ++wanted; }

	/// Whether a marked feature stands on the line. `weapon`: only those that shots can hit.
	bool Blocks(const float3& from, const float3& to, bool weapon) const;
	/// Whether one comes within `distance` of `pos`, seen from above.
	bool Near(const float3& pos, float distance) const;
	/// Appends every rock that a line from `target` into the box can meet, ready for that target.
	void Gather(const float3& target, const float3& low, const float3& high, std::vector<Rock>& found) const;

	static bool RockBlocks(const CFeature* feature, const float3& from, const float3& to, bool weapon);
	size_t SliceBytes() const;

private:
	Rock Describe(const CFeature* feature) const;
	bool Arranged() const { return wanted == arranged; }

	std::vector<Rock> rocks;
	BoundsTree tree;
	std::map<int, OpticalSlices> slices; // by feature definition, for this match only
	unsigned wanted = 0;
	unsigned arranged = 0;
};

extern CSolidCover solidCover;
