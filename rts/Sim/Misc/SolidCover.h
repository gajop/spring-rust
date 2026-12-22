/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <map>
#include <vector>

#include "Sim/Misc/BoundsTree.h"
#include "Sim/Misc/SightShade.h"
#include "System/Matrix44f.h"

class CFeature;
class CollisionMesh;

// The features marked occludesLos, arranged so that a sightline or shot meets only those near it.
//
// Refresh() arranges them again after one was made, removed, moved or reshaped. Until then every
// question goes through all of them, so an answer never depends on when Refresh ran.
class CSolidCover {
public:
	void Clear();
	void Refresh();
	/// The same for the outlines. Only the sight maps read them, right after.
	void RefreshOutlines();
	/// A marked feature was made, removed, moved or reshaped.
	void Changed() { ++wanted; }

	/// Whether a marked feature stands on the line. `weapon`: only those that shots can hit.
	bool Blocks(const float3& from, const float3& to, bool weapon) const;
	/// Whether one comes within `distance` of `pos`, seen from above.
	bool Near(const float3& pos, float distance) const;

	/// The outline of every feature that hides what is behind it, as of the last RefreshOutlines.
	const std::vector<SightShade::Solid>& Solids() const { return solids; }
	/// The boxes in which outlines came, went or moved the last time any did.
	const std::vector<BoundsTree::Box>& Moved() const { return moved; }
	/// Counts the times any did.
	unsigned Version() const { return version; }


private:
	bool Arranged() const { return wanted == arranged; }

	std::vector<const CFeature*> rocks;
	BoundsTree tree;
	struct Placed {
		int feature;
		const CollisionMesh* mesh;
		CMatrix44f transform;
	};
	std::vector<SightShade::Solid> solids;
	std::vector<Placed> placed; // where each solid stood
	std::vector<BoundsTree::Box> moved;
	std::map<const CollisionMesh*, ShadeOutline> outlines;
	std::map<int, ShadeOutline> plain; // of features without a mesh, by id
	unsigned version = 0;
	unsigned outlined = 0;
	unsigned wanted = 0;
	unsigned arranged = 0;
};

extern CSolidCover solidCover;
