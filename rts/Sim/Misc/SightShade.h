/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <map>
#include <vector>

#include "System/Matrix44f.h"
#include "System/float3.h"

// The surface of a solid, ready to give the edges that make up its outline from any point.
class ShadeOutline {
public:
	struct Edge { int a, b; }; // which of the points

	/// `corners`: three for each triangle, all wound the same way. Of the corners in one cube of
	/// `detail` across, only the first stays: a map square cannot show more.
	static ShadeOutline Build(const std::vector<float3>& corners, float detail) {
		ShadeOutline outline;
		std::map<std::array<int, 3>, int> places;
		const auto place = [&](const float3& p) {
			const std::array<int, 3> key = {int(std::floor(p.x / detail + 0.5f)), int(std::floor(p.y / detail + 0.5f)), int(std::floor(p.z / detail + 0.5f))};
			const auto [it, added] = places.try_emplace(key, int(outline.points.size()));
			if (added)
				outline.points.push_back(p);
			return it->second;
		};
		// What folds flat onto itself leaves nothing: count each triangle by the way it is wound.
		std::map<std::array<int, 3>, int> wound;
		for (size_t i = 0; i + 2 < corners.size(); i += 3) {
			std::array<int, 3> c = {place(corners[i]), place(corners[i + 1]), place(corners[i + 2])};
			if (c[0] == c[1] || c[1] == c[2] || c[2] == c[0])
				continue;
			std::rotate(c.begin(), std::min_element(c.begin(), c.end()), c.end());
			const bool back = c[1] > c[2];
			if (back)
				std::swap(c[1], c[2]);
			wound[c] += back ? -1 : 1;
		}
		std::map<std::pair<int, int>, std::vector<int>> sides;
		for (const auto& [corner, times]: wound) {
			if (times == 0)
				continue;
			std::array<int, 3> c = corner;
			if (times < 0)
				std::swap(c[1], c[2]);
			const float3& at = outline.points[c[0]];
			const float3 normal = (outline.points[c[1]] - at).cross(outline.points[c[2]] - at);
			const int face = outline.offsets.size();
			for (int a = 0; a < 3; ++a) {
				outline.normals[a].push_back(normal[a]);
				sides[std::minmax(c[a], c[(a + 1) % 3])].push_back(face);
			}
			outline.offsets.push_back(normal.dot(at));
		}
		for (const auto& [ends, faces]: sides) {
			// A side with a triangle on one hand only always counts.
			if (faces.size() % 2 == 1) {
				outline.edges.push_back({ends.first, ends.second, -1, -1});
				continue;
			}
			for (size_t i = 1; i < faces.size(); ++i)
				outline.edges.push_back({ends.first, ends.second, faces[i - 1], faces[i]});
		}
		return outline;
	}

	/// The edges between what faces `eye` and what does not: the first so many of `found`.
	/// The outline runs along these only.
	size_t From(const float3& eye, std::vector<uint8_t>& facing, std::vector<Edge>& found) const {
		const size_t count = offsets.size();
		facing.resize(count);
		const float* x = normals[0].data();
		const float* y = normals[1].data();
		const float* z = normals[2].data();
		for (size_t i = 0; i < count; ++i)
			facing[i] = (x[i] * eye.x + y[i] * eye.y + z[i] * eye.z > offsets[i]);
		// Which way a side goes is hard to foresee, so no branch on it.
		if (found.size() < edges.size())
			found.resize(edges.size());
		size_t kept = 0;
		for (const Side& side: edges) {
			found[kept] = {side.a, side.b};
			kept += (side.first < 0) || (facing[side.first] != facing[side.second]);
		}
		return kept;
	}

	const std::vector<float3>& Points() const { return points; }

private:
	struct Side { int a, b, first, second; };
	std::vector<float3> points;
	std::vector<Side> edges;
	std::array<std::vector<float>, 3> normals;
	std::vector<float> offsets;
};

// What solids hide from an observer, on the squares of a sight map with the height cut in layers.
//
// An observer looks from the middle of its square. Squares are taken by the way they lie from it,
// so a solid is projected once for each way instead of once for each square.
class SightShade {
public:
	static constexpr int LAYERS = 64;

	/// How the height is cut. What stands over or under all layers counts to the last one.
	struct Layers {
		float low = 0.0f; // where the lowest begins
		float height = 64.0f; // of each

		/// As thin as they can be and still reach well over and under everything solid.
		static Layers Round(float bottom, float top) {
			constexpr float ROOM = 512.0f;
			constexpr int SLACK = 4; // the lowest moves by so many at once, to stay where it is when solids drift
			Layers layers;
			layers.height = std::max(2.0f, std::ceil((top - bottom + 2.0f * ROOM) / ((LAYERS - SLACK) * 32.0f))) * 32.0f;
			const float step = layers.height * SLACK;
			layers.low = std::floor((bottom + top) * 0.5f / step + 0.5f) * step - layers.height * LAYERS * 0.5f;
			return layers;
		}
		int Of(float y) const { return int(std::clamp((y - low) / height, 0.0f, float(LAYERS - 1))); }
		/// The middle of the layer round `y`, wherever the lowest begins.
		float Middle(float y) const { return (std::floor(y / height) + 0.5f) * height; }
		bool operator==(const Layers&) const = default;
	};

	/// Layers of one square, one on top of the other, that are hidden.
	struct Shade {
		int square;
		uint8_t first, past;
	};
	struct Solid {
		float3 low, high; // round it, in the world
		CMatrix44f toModel; // without scale
		std::vector<float3> points; // of the outline, in the world
		const ShadeOutline* outline;

		void Place(const CMatrix44f& toWorld, const ShadeOutline* shape) {
			outline = shape;
			toModel = toWorld.InvertAffine();
			points.clear();
			low = float3(1e9f, 1e9f, 1e9f);
			high = -low;
			for (const float3& point: shape->Points()) {
				points.push_back(toWorld.Mul(point));
				low = float3::min(low, points.back());
				high = float3::max(high, points.back());
			}
		}
	};

	// The squares round an observer, by way and then by distance.
	class Fan {
	public:
		explicit Fan(int radius): ways(std::max(8 * radius, 8)), extent(radius + 1) {
			std::vector<std::vector<Step>> steps(ways);
			for (int z = -radius; z <= radius; ++z) {
				for (int x = -radius; x <= radius; ++x) {
					if (x == 0 && z == 0)
						continue;
					const float distance = math::sqrt(float(x * x + z * z));
					if (distance <= radius + 1)
						steps[Way(x, z)].push_back({x, z, distance});
				}
			}
			for (auto& way: steps) {
				std::stable_sort(way.begin(), way.end(), [](const Step& a, const Step& b) { return a.distance < b.distance; });
				starts.push_back(all.size());
				all.insert(all.end(), way.begin(), way.end());
			}
			starts.push_back(all.size());
			for (int w = 0; w < ways; ++w)
				directions.push_back(Direction(w));
		}

		struct Step { int x, z; float distance; };

		int Way(float x, float z) const { return std::clamp(int(Turn(x, z)), 0, ways - 1); }
		// The first way whose middle lies past this direction.
		int After(float x, float z) const {
			const int way = int(Turn(x, z) + 0.5f);
			return way >= ways ? 0 : way;
		}

		// Ways are counted round a square, not a circle: no trigonometry.
		float Turn(float x, float z) const {
			const float ax = std::abs(x);
			const float az = std::abs(z);
			float turn; // 0..8
			if (ax >= az)
				turn = x > 0.0f ? 1.0f + z / ax : 5.0f - z / ax;
			else
				turn = z > 0.0f ? 3.0f - x / az : 7.0f + x / az;
			return turn * ways * 0.125f;
		}

		int ways;
		int extent; // no square lies farther out on either axis
		std::vector<float3> directions; // of unit length, through the middle of each way
		std::vector<Step> all;
		std::vector<unsigned> starts;

	private:
		float3 Direction(int way) const {
			const float turn = (way + 0.5f) * 8.0f / ways;
			float3 d;
			if (turn < 2.0f)
				d = float3(1.0f, 0.0f, turn - 1.0f);
			else if (turn < 4.0f)
				d = float3(3.0f - turn, 0.0f, 1.0f);
			else if (turn < 6.0f)
				d = float3(-1.0f, 0.0f, 5.0f - turn);
			else
				d = float3(turn - 7.0f, 0.0f, -1.0f);
			return d / math::sqrt(d.x * d.x + d.z * d.z);
		}
	};

	// Scratch space of one thread.
	struct Work {
		// The slopes between which a solid is seen, and how far away its outline has them.
		struct Span { float low, high, lowAt, highAt; };
		std::vector<Span> spans;
		std::vector<uint64_t> layers; // of the squares round the observer; all zero between casts
		std::vector<int> touched;
		std::vector<uint8_t> facing;
		std::vector<ShadeOutline::Edge> edges;
	};

	/// Fills `shades` with what `solids` hide from `eye`, which stands in square (x, z) of a map of
	/// `sizeX` by `sizeZ` squares. `covers(square)`: whether the observer's sensor reaches it.
	template<typename Covers>
	static void Cast(const float3& eye, int x, int z, int sizeX, int sizeZ, float squareSize, const Layers& cut,
		const Fan& fan, const std::vector<const Solid*>& solids, const Covers& covers, Work& work, std::vector<Shade>& shades)
	{
		shades.clear();
		const int across = 2 * fan.extent + 1;
		if (work.layers.size() < size_t(across) * across)
			work.layers.resize(size_t(across) * across, 0);
		work.touched.clear();
		const float base = eye.y - cut.low;
		const float perLayer = 1.0f / cut.height;
		for (const Solid* solid: solids) {
			work.spans.assign(fan.ways, {INFINITY, -INFINITY, 0.0f, 0.0f});
			const size_t edges = solid->outline->From(solid->toModel.Mul(eye), work.facing, work.edges);
			for (size_t i = 0; i < edges; ++i)
				Project(solid->points[work.edges[i].a] - eye, solid->points[work.edges[i].b] - eye, fan, work.spans);

			// Seen all round, the solid is over or under the observer.
			const bool around = std::none_of(work.spans.begin(), work.spans.end(), [](const auto& s) { return s.low > s.high; });
			const float middle = (solid->low.y + solid->high.y) * 0.5f - eye.y;
			for (int way = 0; way < fan.ways; ++way) {
				auto span = work.spans[way];
				if (span.low > span.high)
					continue;
				float lowY = span.low * span.lowAt;
				float highY = span.high * span.highAt;
				if (around && middle < 0.0f) {
					span.low = -INFINITY;
					span.lowAt = 0.0f;
					lowY = middle;
				} else if (around) {
					span.high = INFINITY;
					span.highAt = 0.0f;
					highY = middle;
				}
				const float nearest = std::min(span.lowAt, span.highAt);
				// Between those two points of the outline, what lies behind the line joining them.
				const float rise = (span.lowAt != span.highAt) ? (highY - lowY) / (span.highAt - span.lowAt) : 0.0f;
				const auto* const end = fan.all.data() + fan.starts[way + 1];
				const auto* step = std::partition_point(fan.all.data() + fan.starts[way], end, [&](const auto& s) { return s.distance * squareSize < nearest; });
				for (; step != end; ++step) {
					const float distance = step->distance * squareSize;
					// The layers whose middle is hidden.
					const float joined = lowY + rise * (distance - span.lowAt);
					const float low = distance >= span.lowAt ? span.low * distance : joined;
					const float high = distance >= span.highAt ? span.high * distance : joined;
					// Counted up from the lowest layer: cutting off the fraction rounds up.
					const int first = int(std::clamp((low + base) * perLayer + 0.5f, 0.0f, float(LAYERS)));
					const int past = int(std::clamp((high + base) * perLayer + 0.5f, 0.0f, float(LAYERS)));
					if (first >= past)
						continue;
					const int sx = x + step->x;
					const int sz = z + step->z;
					if (sx < 0 || sz < 0 || sx >= sizeX || sz >= sizeZ || !covers(sz * sizeX + sx))
						continue;
					const int place = (step->z + fan.extent) * across + step->x + fan.extent;
					if (work.layers[place] == 0)
						work.touched.push_back(place);
					work.layers[place] |= (~uint64_t(0) >> (LAYERS - (past - first))) << first;
				}
			}
		}
		shades.reserve(work.touched.size());
		for (const int place: work.touched) {
			const int sx = x + place % across - fan.extent;
			const int sz = z + place / across - fan.extent;
			uint64_t left = work.layers[place];
			work.layers[place] = 0;
			while (left != 0) {
				const int first = std::countr_zero(left);
				const int past = first + std::countr_one(left >> first);
				shades.push_back({sz * sizeX + sx, uint8_t(first), uint8_t(past)});
				left = (past == LAYERS) ? 0 : left >> past << past;
			}
		}
	}

	/// How many observers have each layer hidden, held as the step from the layer under it, so a
	/// tall shade costs no more than a flat one. `counts`: LAYERS for each square.
	template<typename Counts>
	static void Count(const std::vector<Shade>& shades, int amount, Counts& counts) {
		for (const Shade& shade: shades) {
			auto* steps = &counts[size_t(shade.square) * LAYERS];
			steps[shade.first] += amount;
			if (shade.past < LAYERS)
				steps[shade.past] -= amount;
		}
	}
	template<typename Counts>
	static uint16_t Hiding(const Counts& counts, size_t square, int layer) {
		uint16_t hiding = 0;
		for (int i = 0; i <= layer; ++i)
			hiding += counts[square * LAYERS + i];
		return hiding;
	}

private:
	// Adds the slopes at which an edge is seen, along the middle of every way it crosses.
	static void Project(const float3& a, const float3& b, const Fan& fan, std::vector<Work::Span>& spans) {
		const float turn = a.x * b.z - a.z * b.x;
		const float3& from = turn >= 0.0f ? a : b;
		const float3& to = turn >= 0.0f ? b : a;
		int way = fan.After(from.x, from.z);
		const int end = fan.After(to.x, to.z);
		if (way == end)
			return;
		const float3 along = to - from;
		for (; way != end; way = (way + 1 == fan.ways) ? 0 : way + 1) {
			const float3& d = fan.directions[way];
			const float across = d.x * along.z - d.z * along.x;
			if (across == 0.0f)
				continue;
			const float t = std::clamp((d.z * from.x - d.x * from.z) / across, 0.0f, 1.0f);
			const float3 p = from + along * t;
			const float distance = p.x * d.x + p.z * d.z;
			if (distance <= 1.0f)
				continue;
			auto& span = spans[way];
			const float slope = p.y / distance;
			if (slope < span.low) {
				span.low = slope;
				span.lowAt = distance;
			}
			if (slope > span.high) {
				span.high = slope;
				span.highAt = distance;
			}
		}
	}
};
