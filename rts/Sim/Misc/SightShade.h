/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "Sim/Misc/SightLayers.h"
#include "System/Matrix44f.h"
#include "System/float3.h"
#include "System/type2.h"

// The surface of a solid, ready to give the edges that make up its outline from any point.
class ShadeOutline {
public:
	/// From point a to b. `turn`: how many layers of surface begin on its left less those that end.
	struct Edge { int a, b, turn; };

	/// `corners`: three for each triangle, all wound the same way. Of the corners in one cube of
	/// `detail` across, only the first stays: a map square cannot show more.
	static ShadeOutline Build(const std::vector<float3>& corners, float detail);
	/// As coarse as the solid's size allows without losing any part of what it covers.
	static ShadeOutline Fit(const std::vector<float3>& corners);

	/// The edges the outline runs along as seen from `eye`: the first so many of `found`.
	size_t From(const float3& eye, std::vector<int8_t>& facing, std::vector<Edge>& found) const;
	/// How many times `along` the surface is first met from `eye`; INFINITY if never.
	float Meets(const float3& eye, const float3& along) const;

	/// Whether `eye` is within the solid.
	bool Holds(const float3& eye) const;
	/// Whether the surface can come within `gap` of `eye`.
	bool Touches(const float3& eye, float gap) const;

	const std::vector<float3>& Points() const { return points; }

private:
	struct Side { int a, b, first, second; }; // the triangles that run along it, and back
	std::vector<float3> points;
	std::vector<Side> sides;
	std::vector<std::array<int, 3>> faces;
	std::array<std::vector<float>, 3> normals;
	std::vector<float> offsets;
	bool whole = true; // no part of it was too thin for the detail
};

// What solids hide from an observer, on the squares of a sight map with the height cut in layers.
//
// An observer looks from the middle of its square. Squares are taken by the way they lie from it,
// so a solid is projected once for each way instead of once for each square.
//
// Only the outline is looked at, not the surface within it: a hollow that nothing can be seen
// through counts as filled, and what is in there as hidden from whoever looks in.
//
// An observer that is itself within a solid sees nothing.
class SightShade {
public:
	struct Solid {
		float3 low, high; // round it, in the world
		CMatrix44f toModel;
		CMatrix44f toWorld;
		std::vector<float3> points; // of the outline, in the world
		unsigned serial = 0; // another whenever it is placed anew
		const ShadeOutline* outline;

		void Place(const CMatrix44f& where, const ShadeOutline* shape);
	};

	// The squares round an observer, by way and then by distance.
	class Fan {
	public:
		explicit Fan(int radius);
		size_t Bytes() const { return directions.capacity() * sizeof(directions[0]) + all.capacity() * sizeof(all[0]) + starts.capacity() * sizeof(starts[0]); }
		struct Step { int x, z; float distance; };

		int Way(float x, float z) const { return std::min(int(Turn(x, z)), ways - 1); }
		// The first way whose middle lies past this direction.
		int After(float x, float z) const {
			const int way = int(Turn(x, z) + 0.5f);
			return way >= ways ? 0 : way;
		}

		int radius;
		int ways;
		std::vector<float3> directions; // of unit length, through the middle of each way
		std::vector<Step> all; // but the observer's own square
		std::vector<unsigned> starts;

	private:
		// Ways are counted round a square, not a circle: no trigonometry.
		float Turn(float x, float z) const;
		float3 Direction(int way) const;
	};

	// Scratch space of one thread.
	struct Work {
		// Where the outline crosses the upright plane along the middle of a way.
		struct Crossing { int way; float slope, distance; int turn; };
		// Surface that has begun and not ended yet, going up.
		struct Open { float slope, distance, y; int count; };
		// What the surface between two such places hides. From one to the other it is taken to run straight.
		struct Band {
			float lowSlope, lowAt, lowY;
			float highSlope, highAt, highY;
			float rise;
		};
		std::vector<Crossing> found, crossings;
		std::vector<Band> bands;
		std::vector<float2> joined; // the slopes from which to which there is any surface
		std::vector<unsigned> starts;
		std::vector<Open> open;
		std::vector<uint64_t> layers; // of the squares round the observer; all zero between casts
		std::vector<int> touched;
		std::vector<int8_t> facing;
		std::vector<ShadeOutline::Edge> edges;
	};

	/// The part of a map an observer's sensor reaches, from square (x, z).
	struct Reach {
		int x, z, radius;
		int sizeX, sizeZ;
		float squareSize;
		const std::vector<bool>* covered; // by square; null for all within the radius
	};

	/// Where an observer looks from whose place is only known to be within half a `square` across and
	/// half a `layer` up or down of `eye`: there if it is clear of the solids, else at the nearest
	/// place in that reach that is. False if there is none.
	static bool FindClear(float3& eye, float square, float layer, const std::vector<const Solid*>& solids);
	/// Fills `shadows` with all there is in reach.
	static void HideAll(const Reach& reach, std::vector<SightShadow>& shadows);
	/// Fills `shadows` with what `solids` hide from `eye`, over the middle of the reach's square.
	/// The fan must be as large as the reach or larger.
	static void Cast(const float3& eye, const Reach& reach, const SightLayers& cut, const Fan& fan,
		const std::vector<const Solid*>& solids, Work& work, std::vector<SightShadow>& shadows);

	/// Fills `shadows` with what any of `parts` hides, of what is in reach.
	static void Join(const std::vector<const std::vector<SightShadow>*>& parts, const Reach& reach, Work& work, std::vector<SightShadow>& shadows);

private:
	static void Collect(const Reach& reach, Work& work, std::vector<SightShadow>& shadows);
	static void Project(const float3& a, const float3& b, int turn, const Fan& fan, std::vector<Work::Crossing>& found);
};
