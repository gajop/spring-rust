/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <map>
#include <utility>
#include <vector>

#include "Sim/Misc/BoundsTree.h"
#include "Sim/Misc/SightShade.h"
#include "System/Matrix44f.h"

class CFeature;
class CollisionMesh;
struct LocalModelPiece;

// The features marked solidCover, arranged so that a sightline or shot meets only those near it.
// They are solid: a shot that starts inside one has hit it. Those marked occludesLos as well hide
// what is behind them, unless rays pass them by (CSTATE_BIT_QUADMAPRAYS).
//
// Shots are checked as they are against units: on the step they are about to take. Where one then
// goes another way, the step it took is checked in the next frame, before anything else. A feature
// that moves over one has it inside then. So only what moves can let a shot through.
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
	/// Counts those calls.
	unsigned Changes() const { return wanted; }

	/// Whether a marked feature stands on the line.
	bool Blocks(const float3& from, const float3& to, unsigned bit = 0) const;
	/// The same for a path from point to point.
	bool Blocks(const std::vector<float3>& path, unsigned bit) const;
	struct Hit {
		CFeature* feature = nullptr; // null if nothing is
		float3 pos;
		bool inside = false; // the shot starts inside it
		float distance = 0.0f; // squared
		const LocalModelPiece* piece = nullptr; // the one that was struck, if it has a volume for each
	};
	/// The first one a shot meets. One that stands still meets what it is in.
	Hit FirstHit(const float3& from, const float3& to, unsigned bit) const;

	/// Where a shot at `to` meets the one that `to` is in, just short of it; `to` itself if it is in none.
	float3 Face(const float3& from, const float3& to, unsigned bit) const;

	/// Whether one comes within `distance` of `pos`, seen from above.
	bool Near(const float3& pos, float distance) const;

	/// The outline of every feature that hides what is behind it, as of the last RefreshOutlines.
	const std::vector<SightShade::Solid>& Solids() const { return solids; }
	/// Whether `pos` is in the box round one of those: at the solid, or in a hollow of it.
	bool Beside(const float3& pos) const;
	/// The boxes in which outlines came, went or moved the last time any did.
	const std::vector<BoundsTree::Box>& Moved() const { return moved; }
	/// Counts the times any did.
	unsigned Version() const { return version; }

private:
	bool Arranged() const { return wanted == arranged; }

	template<typename Visit>
	bool Find(const float3& from, const float3& to, const Visit& visit) const;

	using Room = std::pair<float3, float3>;
	std::vector<CFeature*> rocks;
	std::vector<Room> rooms; // what the tree takes each to fill, with some slack
	BoundsTree tree;
	// What a plain volume looks like.
	struct Shape {
		float3 half, offset;
		int type, axis;
		// to the bit: a change too small to tell would add up unseen
		bool operator==(const Shape& o) const { return half.same(o.half) && offset.same(o.offset) && type == o.type && axis == o.axis; }
	};
	struct Placed {
		int feature;
		const CollisionMesh* mesh;
		Shape shape;
		CMatrix44f transform;
		bool operator==(const Placed& o) const {
			return feature == o.feature && mesh == o.mesh && shape == o.shape && std::equal(transform.m, transform.m + 16, o.transform.m);
		}
	};
	std::vector<SightShade::Solid> solids;
	std::vector<Placed> placed; // where each solid stood
	std::vector<BoundsTree::Box> moved;
	std::map<const CollisionMesh*, ShadeOutline> outlines;
	std::map<int, ShadeOutline> plain; // of features without a mesh, by id
	unsigned version = 0;
	unsigned serials = 0;
	unsigned outlined = 0;
	unsigned wanted = 0;
	unsigned arranged = 0;
};

extern CSolidCover solidCover;
