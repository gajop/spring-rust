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
// They are solid: a shot that starts inside one has hit it.
//
// Refresh() arranges them again after one was made, removed, moved or reshaped. Until then every
// question goes through all of them, so an answer never depends on when Refresh ran.
//
// `bit` is the one of CSolidObject's CSTATE_BITs that features need to stop a shot of that kind. It is
// 0 for sightlines.
class CSolidCover {
public:
	void Clear();
	void Refresh();
	/// The same for the outlines. Only the sight maps read them, right after.
	void RefreshOutlines();
	/// A marked feature was made, removed, moved or reshaped.
	void Changed() { ++wanted; }

	/// Whether a marked feature stands on the line.
	bool Blocks(const float3& from, const float3& to, unsigned bit = 0) const;
	/// The same for a path from point to point.
	bool Blocks(const std::vector<float3>& path, unsigned bit) const;
	struct Hit {
		CFeature* feature = nullptr; // null if nothing is
		float3 pos;
		bool inside = false; // the shot starts inside it
		float distance = 0.0f; // squared
	};
	/// The first one a shot meets.
	Hit FirstHit(const float3& from, const float3& to, unsigned bit) const;

	/// Between these two calls shots and features move on, each in its own time.
	void StartStep();
	void EndStep();
	/// The first one a shot met that went from one place to the other in that step, wherever the
	/// features went meanwhile.
	Hit FirstHitInStep(const float3& from, const float3& to, unsigned bit) const;
	/// Whether any feature moved in that step.
	bool MovedInStep() const { return stride > 0.0f; }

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

	template<typename Visit>
	bool Find(const float3& from, const float3& to, float margin, const Visit& visit) const;

	std::vector<CFeature*> rocks;
	BoundsTree tree;
	struct Stood {
		int feature;
		CMatrix44f transform;
	};
	std::vector<Stood> stood;        // where all were when the step started
	std::vector<CMatrix44f> carries; // of each rock: takes a point along from there to where it is now
	float stride = 0.0f;             // the farthest any part of one came in the step
	// What a plain volume looks like.
	struct Shape {
		float3 half, offset;
		int type, axis;
		bool operator==(const Shape&) const = default;
	};
	struct Placed {
		int feature;
		const CollisionMesh* mesh;
		Shape shape;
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
