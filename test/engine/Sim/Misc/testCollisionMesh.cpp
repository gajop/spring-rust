/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Sim/Misc/CollisionMesh.h"
#include "Sim/Misc/BoundsTree.h"
#include "Sim/Misc/SightShade.h"
#include "System/Misc/SpringTime.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <random>
#include <vector>

#include <catch_amalgamated.hpp>

InitSpringTime ist;

// a closed unit cube, 0..1 on each axis
static CollisionMesh Cube(float size = 1.0f)
{
	std::vector<float3> v = {
		{0,0,0}, {1,0,0}, {1,1,0}, {0,1,0},
		{0,0,1}, {1,0,1}, {1,1,1}, {0,1,1},
	};
	const std::vector<uint32_t> i = {
		0,1,2, 0,2,3,  4,6,5, 4,7,6,
		0,4,5, 0,5,1,  3,2,6, 3,6,7,
		0,3,7, 0,7,4,  1,5,6, 1,6,2,
	};
	for (auto& point: v)
		point *= size;
	return CollisionMesh::Build(v, i);
}

TEST_CASE("CollisionMesh")
{
	const CollisionMesh cube = Cube();
	CollisionMesh::Hit hit;

	CHECK(cube.NumTriangles() == 12);

	SECTION("a segment through the cube hits its near face") {
		REQUIRE(cube.Intersect({-1.0f, 0.5f, 0.5f}, {3.0f, 0.5f, 0.5f}, &hit));
		CHECK(hit.pos.x == Catch::Approx(0.0f).margin(1e-5f));
		CHECK(hit.t == Catch::Approx(0.25f).margin(1e-5f));
		CHECK(hit.normal.x == Catch::Approx(-1.0f).margin(1e-5f));
	}
	SECTION("a segment that stops short misses") {
		CHECK_FALSE(cube.Intersect({-1.0f, 0.5f, 0.5f}, {-0.1f, 0.5f, 0.5f}, &hit));
	}
	SECTION("a segment beside the cube misses") {
		CHECK_FALSE(cube.Intersect({-1.0f, 1.5f, 0.5f}, {3.0f, 1.5f, 0.5f}, &hit));
	}
	SECTION("a segment starting inside hits the face it leaves through") {
		REQUIRE(cube.Intersect({0.5f, 0.5f, 0.5f}, {0.5f, 0.5f, 3.0f}, &hit));
		CHECK(hit.pos.z == Catch::Approx(1.0f).margin(1e-5f));
	}
	SECTION("a segment along a face of a closed surface meets the sides across its way") {
		for (const float side: {0.0f, 1.0f}) {
			CHECK(cube.Intersect({-1.0f, side, 0.5f}, {2.0f, side, 0.5f}, nullptr, true));
			CHECK(cube.Intersect({0.5f, -1.0f, side}, {0.5f, 2.0f, side}, nullptr, true));
			CHECK(cube.Intersect({side, 0.5f, 2.0f}, {side, 0.5f, -1.0f}, nullptr, true));
		}
		CHECK_FALSE(cube.Intersect({-1.0f, 1.001f, 0.5f}, {2.0f, 1.001f, 0.5f}, nullptr, true));
	}
	SECTION("a segment along the upper side of an ordinary mesh's box misses, as it always has") {
		const CollisionMesh wall = CollisionMesh::Build({{0, 10, 0}, {0, 10, 10}, {0, 0, 0}}, {0, 1, 2});
		CHECK_FALSE(wall.Intersect({-10.0f, 10.0f, 5.0f}, {20.0f, 10.0f, 5.0f}, &hit));
	}
	SECTION("many triangles: the nearest of a stack of planes") {
		std::vector<float3> v;
		std::vector<uint32_t> i;
		for (int k = 0; k < 200; k++) {
			const float z = 10.0f + k;
			const uint32_t b = uint32_t(v.size());
			v.insert(v.end(), {{-1, -1, z}, {1, -1, z}, {1, 1, z}, {-1, 1, z}});
			i.insert(i.end(), {b, b + 1, b + 2, b, b + 2, b + 3});
		}
		const CollisionMesh planes = CollisionMesh::Build(v, i);
		REQUIRE(planes.Intersect({0.0f, 0.0f, 500.0f}, {0.0f, 0.0f, 0.0f}, &hit));
		CHECK(hit.pos.z == Catch::Approx(209.0f).margin(1e-3f));
		REQUIRE(planes.Intersect({0.2f, 0.3f, 0.0f}, {0.2f, 0.3f, 500.0f}, &hit));
		CHECK(hit.pos.z == Catch::Approx(10.0f).margin(1e-3f));
		CHECK(planes.Intersect({0.0f, 0.0f, 500.0f}, {0.0f, 0.0f, 0.0f}, nullptr));
		CHECK_FALSE(planes.Intersect({0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 9.0f}, nullptr));
	}

	SECTION("a random soup: the nearest hit of every triangle tested one by one") {
		std::uint32_t seed = 0x9e3779b9u;
		const auto next = [&seed]() {
			seed ^= seed << 13;
			seed ^= seed >> 17;
			seed ^= seed << 5;
			return float(seed % 100000u) / 100000.0f;
		};
		std::vector<float3> v;
		std::vector<uint32_t> i;
		for (int k = 0; k < 600; k++) {
			const float3 c(next() * 40.0f - 20.0f, next() * 10.0f - 5.0f, next() * 80.0f - 40.0f);
			const uint32_t b = uint32_t(v.size());
			for (int corner = 0; corner < 3; corner++)
				v.push_back(c + float3(next() * 6.0f - 3.0f, next() * 6.0f - 3.0f, next() * 6.0f - 3.0f));
			i.insert(i.end(), {b, b + 1, b + 2});
		}
		const CollisionMesh soup = CollisionMesh::Build(v, i);
		int hits = 0;
		for (int q = 0; q < 2000; q++) {
			const float3 p0(next() * 60.0f - 30.0f, next() * 20.0f - 10.0f, next() * 120.0f - 60.0f);
			const float3 p1(next() * 60.0f - 30.0f, next() * 20.0f - 10.0f, next() * 120.0f - 60.0f);
			// every triangle, as Intersect tests one
			const float3 dir = p1 - p0;
			float best = 1.0f;
			bool any = false;
			for (size_t t = 0; t + 2 < i.size(); t += 3) {
				const float3 a = v[i[t]];
				const float3 e1 = v[i[t + 1]] - a;
				const float3 e2 = v[i[t + 2]] - a;
				if (e1.cross(e2).SqLength() <= 0.0f)
					continue;
				const float3 pv = dir.cross(e2);
				const float det = e1.dot(pv);
				if (det > -1e-12f && det < 1e-12f)
					continue;
				const float invDet = 1.0f / det;
				const float3 tv = p0 - a;
				const float u = tv.dot(pv) * invDet;
				if (u < 0.0f || u > 1.0f)
					continue;
				const float3 qv = tv.cross(e1);
				const float w = dir.dot(qv) * invDet;
				if (w < 0.0f || (u + w) > 1.0f)
					continue;
				const float d = e2.dot(qv) * invDet;
				if (d < 0.0f || d > best)
					continue;
				best = d;
				any = true;
			}
			const bool found = soup.Intersect(p0, p1, &hit);
			REQUIRE(found == any);
			if (found) {
				CHECK(hit.t == best);
				hits++;
			}
		}
		CHECK(hits > 200);
	}
}

TEST_CASE("A sweep touches every box that one of its lines meets, near the origin and far from it")
{
	std::mt19937 rng(7);
	std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
	const auto point = [&](float size) { return float3(unit(rng), unit(rng), unit(rng)) * size; };
	unsigned met = 0;
	unsigned missed = 0;
	for (const float shift: {0.0f, 500000.0f}) {
		const float3 origin(shift, 0.0f, shift);
		for (int i = 0; i < 20000; ++i) {
			const float3 target = origin + point(5000.0f);
			const float3 center = origin + point(5000.0f);
			const float3 half = float3::fabs(point(i % 5 == 0 ? 0.0f : 900.0f));
			const float3 rock = origin + point(5000.0f);
			const float3 size = float3::fabs(point(800.0f));
			// Any point of any line, so the box round it is met by that line.
			const float3 eye = center + half * float3(unit(rng), unit(rng), unit(rng));
			const float3 at = target + (eye - target) * std::abs(unit(rng));
			const SightSweep sweep(target, center - half, center + half);
			REQUIRE(sweep.Touches(at - size, at + size));
			// Any other box: it may be refused only if sampled lines all miss it.
			if (sweep.Touches(rock - size, rock + size)) {
				++met;
				continue;
			}
			++missed;
			for (int line = 0; line < 8; ++line) {
				const float3 end = center + half * float3(unit(rng), unit(rng), unit(rng));
				for (int step = 0; step <= 16; ++step) {
					const float3 p = target + (end - target) * (step / 16.0f);
					const float3 away = float3::fabs(p - rock) - size;
					REQUIRE(std::max({away.x, away.y, away.z}) > 0.0f);
				}
			}
		}
	}
	REQUIRE(met > 100);
	REQUIRE(missed > 1000);
}

TEST_CASE("The tree finds the boxes a plain walk over all of them finds")
{
	std::mt19937 rng(11);
	std::uniform_real_distribution<float> unit(0.0f, 1.0f);
	const auto point = [&](float size) { return float3(unit(rng), unit(rng), unit(rng)) * size; };
	for (const unsigned count: {0u, 1u, 2u, 3u, 37u, 344u}) {
		std::vector<BoundsTree::Box> boxes;
		for (unsigned i = 0; i < count; ++i) {
			// Some share a middle, some reach everywhere.
			const float3 at = i % 7 == 0 ? float3(5000, 5000, 5000) : point(20000.0f);
			const float half = i % 50 == 49 ? 1e9f : 100.0f + 400.0f * unit(rng);
			boxes.push_back({at - float3(half, half, half), at + float3(half, half, half), i});
		}
		BoundsTree tree;
		tree.Build(std::vector<BoundsTree::Box>(boxes));
		for (int query = 0; query < 500; ++query) {
			const float3 low = point(20000.0f);
			const SightSweep sweep(point(20000.0f), low, low + point(query % 3 == 0 ? 0.0f : 3000.0f));
			const auto touches = [&](const float3& a, const float3& b) { return sweep.Touches(a, b); };
			std::vector<unsigned> expected, found;
			for (const auto& box: boxes) {
				if (touches(box.low, box.high))
					expected.push_back(box.item);
			}
			REQUIRE_FALSE(tree.Find(touches, [&](unsigned item) { found.push_back(item); return false; }));
			std::sort(found.begin(), found.end());
			REQUIRE(found == expected);
			REQUIRE(tree.Find(touches, [](unsigned) { return true; }) == !expected.empty());
		}
	}
}

namespace {
constexpr int SHADE_SIZE = 96;
constexpr int SHADE_RADIUS = 40;
constexpr float SHADE_SQUARE = 128.0f;

std::vector<float3> BoxCorners(const float3& low, const float3& high)
{
	const auto at = [&](int i) { return float3(i & 1 ? high.x : low.x, i & 2 ? high.y : low.y, i & 4 ? high.z : low.z); };
	std::vector<float3> corners;
	for (const auto& [a, b, c, d]: {std::array{0, 2, 3, 1}, {4, 5, 7, 6}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 4, 6, 2}, {1, 3, 7, 5}}) {
		for (int i: {a, b, c, a, c, d})
			corners.push_back(at(i));
	}
	return corners;
}

// Two arms and the wall that joins them, as one closed surface: the letter C, `z` thick.
std::vector<float3> HookCorners(float3 low, float3 high, float arm, bool wallAtLowX)
{
	std::vector<float2> ring = {{low.x, low.y}, {high.x, low.y}, {high.x, low.y + arm}, {low.x + arm, low.y + arm}, {low.x + arm, high.y - arm}, {high.x, high.y - arm}, {high.x, high.y}, {low.x, high.y}};
	std::vector<std::array<int, 3>> flat = {{0, 1, 2}, {0, 2, 3}, {0, 3, 4}, {0, 4, 7}, {4, 5, 7}, {5, 6, 7}};
	if (!wallAtLowX) {
		for (float2& p: ring)
			p.x = low.x + high.x - p.x;
	}
	std::vector<float3> corners;
	for (const auto& t: flat) {
		for (int i: {0, 1, 2})
			corners.emplace_back(ring[t[i]].x, ring[t[i]].y, high.z);
		for (int i: {2, 1, 0})
			corners.emplace_back(ring[t[i]].x, ring[t[i]].y, low.z);
	}
	for (size_t i = 0; i < ring.size(); ++i) {
		const float2 a = ring[i], b = ring[(i + 1) % ring.size()];
		for (const float3& p: {float3(a.x, a.y, low.z), float3(b.x, b.y, low.z), float3(b.x, b.y, high.z), float3(a.x, a.y, low.z), float3(b.x, b.y, high.z), float3(a.x, a.y, high.z)})
			corners.push_back(p);
	}
	return corners;
}

int Crossings(const std::vector<float3>& corners, const float3& from, const float3& to)
{
	int count = 0;
	const float3 along = to - from;
	for (size_t i = 0; i < corners.size(); i += 3) {
		const float3 ab = corners[i + 1] - corners[i];
		const float3 ac = corners[i + 2] - corners[i];
		const float3 h = along.cross(ac);
		const float det = ab.dot(h);
		if (det == 0.0f)
			continue;
		const float3 s = from - corners[i];
		const float3 q = s.cross(ab);
		const float u = s.dot(h) / det;
		const float v = along.dot(q) / det;
		const float t = ac.dot(q) / det;
		count += (u >= 0.0f && v >= 0.0f && u + v <= 1.0f && t > 0.0f && t < 1.0f);
	}
	return count;
}

struct Shadow {
	Shadow(const std::vector<float3>& corners, const SightLayers& cut, float3 eye): cut(cut)
	{
		const ShadeOutline outline = ShadeOutline::Fit(corners);
		SightShade::Solid solid;
		solid.Place(CMatrix44f(), &outline);
		static const SightShade::Fan fan(SHADE_RADIUS);
		static SightShade::Work work;
		x = eye.x / SHADE_SQUARE;
		z = eye.z / SHADE_SQUARE;
		map.Init(SHADE_SIZE, SHADE_SIZE);
		SightShade::Cast(eye, {x, z, SHADE_RADIUS, SHADE_SIZE, SHADE_SIZE, SHADE_SQUARE, nullptr}, cut, fan, {&solid}, work, shadows);
		map.Count(shadows, 1);
	}
	bool Hides(const float3& target) const
	{
		return map.Hiding(SightShadowMap::Cell(target.x / SHADE_SQUARE, target.z / SHADE_SQUARE, SHADE_SIZE), cut.Of(target.y)) != 0;
	}
	SightLayers cut;
	SightShadowMap map;
	std::vector<SightShadow> shadows;
	int x, z;
};
}

TEST_CASE("What lies within a closed mesh")
{
	const auto build = [](const std::vector<float3>& corners) {
		std::vector<uint32_t> order(corners.size());
		for (uint32_t i = 0; i < order.size(); ++i)
			order[i] = i;
		return CollisionMesh::Build(corners, order);
	};
	SECTION("a cube, also straight over and under its corners, sides and the seams across its faces") {
		const CollisionMesh cube = Cube(10.0f);
		for (int x = -2; x <= 12; ++x) {
			for (int y = -2; y <= 12; ++y) {
				for (int z = -2; z <= 12; ++z) {
					const auto within = [](int a) { return a > 0 && a < 10; };
					const auto beyond = [](int a) { return a < 0 || a > 10; };
					if (within(x) && within(y) && within(z))
						CHECK(cube.Contains(float3(x, y, z)));
					else if (beyond(x) || beyond(y) || beyond(z))
						CHECK_FALSE(cube.Contains(float3(x, y, z)));
				}
			}
		}
	}
	SECTION("the hollow of a hook is outside, and where two solids overlap is inside") {
		const CollisionMesh hook = build(HookCorners(float3(0, 0, 0), float3(100, 100, 100), 20.0f, true));
		CHECK(hook.Contains(float3(50, 10, 50)));
		CHECK(hook.Contains(float3(50, 90, 50)));
		CHECK(hook.Contains(float3(10, 50, 50)));
		CHECK_FALSE(hook.Contains(float3(50, 50, 50)));
		auto two = BoxCorners(float3(0, 0, 0), float3(10, 10, 10));
		const auto other = BoxCorners(float3(5, 5, 5), float3(15, 15, 15));
		two.insert(two.end(), other.begin(), other.end());
		const CollisionMesh both = build(two);
		for (const float at: {2.0f, 7.0f, 12.0f})
			CHECK(both.Contains(float3(at, at + 0.1f, at + 0.2f)));
		CHECK_FALSE(both.Contains(float3(2.0f, 12.0f, 2.0f)));
	}
	SECTION("an open surface has no inside") {
		CHECK_FALSE(build({{0, 5, 0}, {10, 5, 0}, {0, 5.5f, 10}, {0, 0, 0}, {10, 0, 0}, {0, 0.5f, 10}}).Contains(float3(2, 2, 2)));
	}
}

TEST_CASE("Shade on the sight map follows a solid's outline from beside, above and below")
{
	const SightLayers cut{-2048.0f, 100.0f};
	const float3 half(2100.0f, 1000.0f, 950.0f);
	const float3 middle(SHADE_SIZE * SHADE_SQUARE * 0.5f + 31.0f, 40.0f, SHADE_SIZE * SHADE_SQUARE * 0.5f - 57.0f);

	std::vector<float3> corners;
	const auto surface = [&](int i, int j) {
		const float up = math::PI * i / 40;
		const float round = math::PI * (j % 80) / 40;
		return middle + float3(std::sin(up) * std::cos(round), std::cos(up), std::sin(up) * std::sin(round)) * half;
	};
	for (int i = 0; i < 40; ++i) {
		for (int j = 0; j < 80; ++j) {
			for (const float3& p: {surface(i, j), surface(i, j + 1), surface(i + 1, j), surface(i + 1, j), surface(i, j + 1), surface(i + 1, j + 1)})
				corners.push_back(p);
		}
	}
	// Whether the line crosses the ellipsoid at `scale` times its size.
	const auto crosses = [&](const float3& a, const float3& b, float scale) {
		const float3 from = (a - middle) / (half * scale);
		const float3 along = (b - a) / (half * scale);
		const float t = std::clamp(-from.dot(along) / along.SqLength(), 0.0f, 1.0f);
		return (from + along * t).SqLength() < 1.0f;
	};
	size_t hidden = 0, missed = 0, invented = 0, asked = 0;
	const int places[][3] = {{20, 48, 25}, {48, 15, 32}, {75, 80, 18}, {30, 30, 45}, {48, 48, 50}, {52, 47, 12}, {40, 48, 52}};
	for (const auto& place: places) {
		const float3 eye((place[0] + 0.5f) * SHADE_SQUARE, cut.Middle(place[2]), (place[1] + 0.5f) * SHADE_SQUARE);
		REQUIRE_FALSE(crosses(eye, eye + float3(1.0f, 0.0f, 0.0f), 1.05f));
		Shadow shadow(corners, cut, eye);
		CHECK(shadow.map.Used() > 0);
		size_t many = 0;
		for (int x = 0; x < SHADE_SIZE; ++x) {
			for (int z = 0; z < SHADE_SIZE; ++z) {
				if (std::hypot(x - place[0], z - place[1]) > SHADE_RADIUS)
					continue;
				for (int layer = 0; layer < SightLayers::COUNT; ++layer) {
					const float3 target((x + 0.5f) * SHADE_SQUARE, cut.Middle(layer), (z + 0.5f) * SHADE_SQUARE);
					const int count = shadow.map.Hiding(SightShadowMap::Cell(x, z, SHADE_SIZE), layer);
					many += (count > 1);
					++asked;
					// Inside the solid nobody asks.
					if (crosses(target, target + float3(1.0f, 0.0f, 0.0f), 1.0f) || target == eye)
						continue;
					hidden += crosses(eye, target, 1.0f);
					missed += (count == 0 && crosses(eye, target, 0.88f));
					invented += (count != 0 && !crosses(eye, target, 1.08f));
				}
			}
		}
		CHECK(many == 0);
		shadow.map.Count(shadow.shadows, -1);
		CHECK(shadow.map.Used() == 0);
	}
	INFO(asked << " asked, " << hidden << " hidden, " << missed << " missed, " << invented << " invented");
	CHECK(missed * 50 < hidden);
	CHECK(invented * 200 < hidden);
}

TEST_CASE("Shade agrees with exact lines wherever the observer and the target are")
{
	const float3 low(3000.0f, -900.0f, 3000.0f);
	const float3 high(6000.0f, 900.0f, 5000.0f);
	const std::vector<std::vector<float3>> solids = {
		BoxCorners(low, high), HookCorners(low, high, 500.0f, true), HookCorners(low, high, 500.0f, false),
		// a wall thinner than the squares, and two solids apart from each other in one
		BoxCorners(float3(3000.0f, -900.0f, 4000.0f), float3(6000.0f, 900.0f, 4060.0f)),
		[&] { auto both = BoxCorners(low, float3(6000.0f, -300.0f, 5000.0f)); const auto other = BoxCorners(float3(3000.0f, 300.0f, 3000.0f), high); both.insert(both.end(), other.begin(), other.end()); return both; }(),
	// the thin wall again, now a small part of something large
		[&] { auto both = BoxCorners(float3(3000.0f, -900.0f, 4000.0f), float3(6000.0f, 900.0f, 4060.0f)); const auto other = BoxCorners(float3(7000.0f, -900.0f, 1000.0f), float3(10000.0f, 900.0f, 10000.0f)); both.insert(both.end(), other.begin(), other.end()); return both; }(),
	};
	std::mt19937 random(7);
	const auto number = [&](float from, float to) { return from + (to - from) * (random() % 100000) / 100000.0f; };
	for (size_t s = 0; s < solids.size(); ++s) {
		const auto& corners = solids[s];
		const SightLayers cut = SightLayers::Round(-900.0f, 900.0f);
		int asked = 0, lost = 0, extra = 0;
		for (int e = 0; e < 60; ++e) {
			const float3 eye((int(number(4, 70)) + 0.5f) * SHADE_SQUARE, cut.Snap(e % 4 == 0 ? number(-9000, 9000) : number(-2500, 2500)), (int(number(4, 60)) + 0.5f) * SHADE_SQUARE);
			if (Crossings(corners, eye, eye + float3(17.0f, 1e5f, 11.0f)) % 2 != 0)
				continue;
			const Shadow shadow(corners, cut, eye);
			for (int t = 0; t < 400; ++t) {
				const int layer = number(0, SightLayers::COUNT);
				const int x = number(0, SHADE_SIZE), z = number(0, SHADE_SIZE);
				const float3 target((x + 0.5f) * SHADE_SQUARE, cut.Middle(layer), (z + 0.5f) * SHADE_SQUARE);
				if (std::hypot(x - shadow.x, z - shadow.z) > SHADE_RADIUS || Crossings(corners, target, target + float3(17.0f, 1e6f, 11.0f)) % 2 != 0)
					continue;
				const bool blocked = Crossings(corners, eye, target) != 0;
				++asked;
				lost += (!blocked && shadow.Hides(target));
				extra += (blocked && !shadow.Hides(target));
			}
		}
		INFO("solid " << s << ": " << asked << " asked, " << lost << " wrongly hidden, " << extra << " wrongly shown");
		CHECK(asked > 5000);
		CHECK(lost * 100 < asked * 2);
		CHECK(extra * 100 < asked * 2);
	}
}

TEST_CASE("No line slips between two triangles of a closed mesh")
{
	std::mt19937 random(5);
	const auto number = [&](float from, float to) { return from + (to - from) * (random() % 100000) / 100000.0f; };
	for (int n = 0; n < 300; ++n) {
		const float3 low(number(-4000, 0), number(-900, 0), number(-1500, 0));
		const float3 high(number(1, 4000), number(1, 900), number(1, 1500));
		const auto corners = (n % 2 != 0) ? BoxCorners(low, high) : HookCorners(low, high, (high.y - low.y) * 0.2f, n % 4 != 0);
		std::vector<uint32_t> order(corners.size());
		for (uint32_t i = 0; i < order.size(); ++i)
			order[i] = i;
		const CollisionMesh mesh = CollisionMesh::Build(corners, order);
		const auto within = [&](const float3& p) { return Crossings(corners, p, p + float3(1711.0f, 1e5f, 1113.0f)) % 2 != 0; };
		for (size_t i = 0; i < corners.size(); ++i) {
			const float3& a = corners[i];
			const float3& b = corners[i % 3 == 2 ? i - 2 : i + 1];
			const float3 at = a + (b - a) * number(0.02f, 0.98f);
			const float3 way = float3(number(-1, 1), number(-1, 1), number(-1, 1)) * 60.0f;
			if (within(at + way) != within(at - way))
				CHECK(mesh.Intersect(at + way, at - way, nullptr, true));
		}
	}
}

TEST_CASE("A closed surface has no gap for a line at a flat angle")
{
	// Many thin triangles, as an asteroid's, and lines that end just within it.
	std::mt19937 random(7);
	std::uniform_real_distribution<float> part(0.0f, 1.0f);
	constexpr int RINGS = 24;
	const auto at = [](int i, int j) {
		const float up = 3.14159265f * i / RINGS;
		const float round = 3.14159265f * (j % (2 * RINGS)) / RINGS;
		const float size = 2000.0f + 150.0f * std::sin(5.0f * up) * std::cos(3.0f * round);
		if (i == 0 || i == RINGS)
			return float3(0.0f, i == 0 ? 2000.0f : -2000.0f, 0.0f);
		return float3(std::sin(up) * std::cos(round), std::cos(up), std::sin(up) * std::sin(round)) * size;
	};
	std::vector<float3> corners;
	for (int i = 0; i < RINGS; ++i) {
		for (int j = 0; j < 2 * RINGS; ++j) {
			if (i > 0)
				corners.insert(corners.end(), {at(i, j), at(i, j + 1), at(i + 1, j)});
			if (i + 1 < RINGS)
				corners.insert(corners.end(), {at(i + 1, j), at(i, j + 1), at(i + 1, j + 1)});
		}
	}
	std::vector<uint32_t> order(corners.size());
	for (uint32_t i = 0; i < order.size(); ++i)
		order[i] = i;
	const CollisionMesh mesh = CollisionMesh::Build(corners, order);
	int missed = 0, wrong = 0, compared = 0;
	for (int n = 0; n < 200000; ++n) {
		// through a side that two triangles share, at any angle
		const size_t t = 3 * size_t(part(random) * (corners.size() / 3 - 1));
		const float3 on = corners[t] + (corners[t + 1] - corners[t]) * part(random);
		const float3 along = float3(part(random) - 0.5f, part(random) - 0.5f, part(random) - 0.5f) * 1500.0f;
		const float3 from = on + along;
		const float3 to = on - along * 0.1f;
		if (mesh.Contains(from) == mesh.Contains(to))
			continue;
		CollisionMesh::Hit hit;
		missed += !mesh.Intersect(from, to, nullptr, true);
		if (!mesh.Intersect(from, to, &hit, true)) {
			++missed;
			continue;
		}
		if (n % 100 != 0)
			continue;
		// the nearest of every triangle tested one by one
		double nearest = 2.0;
		for (size_t c = 0; c < corners.size(); c += 3) {
			const double d[3] = {double(to.x) - from.x, double(to.y) - from.y, double(to.z) - from.z};
			const auto apart = [](const float3& p, const float3& q, int k) { return double(p[k]) - q[k]; };
			double e1[3], e2[3], s[3];
			for (int k = 0; k < 3; ++k) {
				e1[k] = apart(corners[c + 1], corners[c], k);
				e2[k] = apart(corners[c + 2], corners[c], k);
				s[k] = apart(from, corners[c], k);
			}
			const auto det = [](const double* a, const double* b, const double* c) {
				return a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0]) + a[2] * (b[0] * c[1] - b[1] * c[0]);
			};
			const double all = det(d, e2, e1);
			const double u = det(d, e2, s) / all, v = det(d, s, e1) / all, t = det(s, e1, e2) / all;
			if (u >= -1e-9 && v >= -1e-9 && u + v <= 1.0 + 1e-9 && t >= 0.0)
				nearest = std::min(nearest, t);
		}
		++compared;
		wrong += std::abs(nearest - hit.t) > 1e-4;
	}
	CHECK(missed == 0);
	CHECK(compared > 1000);
	CHECK(wrong == 0);
}

TEST_CASE("A line at a flat angle meets the near side of a closed surface, not the far one")
{
	// Slanted floor and roof. Taken from rounded edges, the two halves of the floor are not quite in
	// one plane, and the line slips between them.
	const float3 a(-1024.0f, -512.0f, 0.0f), b(0.1f, 0.2f, 0.0f), away(0.0f, 0.0f, 1024.0f), up(0.0f, 1024.0f, 0.0f);
	const std::vector<float3> v = {a, b, b + away, a + away, a + up, b + up, b + away + up, a + away + up};
	const std::vector<uint32_t> i = {0,1,2, 2,3,0, 4,6,5, 6,4,7, 0,4,5, 0,5,1, 3,2,6, 3,6,7, 0,3,7, 0,7,4, 1,5,6, 1,6,2};
	const CollisionMesh mesh = CollisionMesh::Build(v, i);
	const float y = -255.925f;
	const float3 from(-512.0f, y - 0.0625f, 256.0f);
	CollisionMesh::Hit hit;
	REQUIRE(mesh.Intersect(from, {-512.0f, y + 0.0625f, 768.0f}, &hit, true));
	CHECK(hit.pos.z == Catch::Approx(512.0f).margin(8.0f));
	REQUIRE(mesh.Intersect(from, {-512.0f, y + 0.1875f, 1280.0f}, &hit, true));
	CHECK(hit.pos.z == Catch::Approx(512.0f).margin(8.0f));
}

TEST_CASE("Meshes have no rim")
{
	const auto corners = BoxCorners(float3(0.0f, 0.0f, 0.0f), float3(1024.0f, 1024.0f, 1024.0f));
	std::vector<uint32_t> order(corners.size());
	for (uint32_t i = 0; i < order.size(); ++i)
		order[i] = i;
	const CollisionMesh mesh = CollisionMesh::Build(corners, order);
	const float3 from(-1.0f, -0.0078125f, 512.0f);
	const float3 to(1025.0f, -0.0078125f, 512.0f);
	for (const bool closed: {false, true}) {
		CHECK_FALSE(mesh.Intersect(from, to, nullptr, closed));
		CHECK(mesh.Intersect(from + UpVector, to + UpVector, nullptr, closed));
	}
}

TEST_CASE("The cells of a large map are counted apart")
{
	constexpr int SIZE = 65536;
	CHECK(SightShadowMap::Cell(SIZE - 1, SIZE - 1, SIZE) == 4294967295u);
	CHECK(SightShadowMap::Cell(128, 32768, SIZE) == 2147485696u);
}

static CollisionMesh BuildLoose(const std::vector<float3>& corners)
{
	std::vector<uint32_t> order(corners.size());
	for (uint32_t i = 0; i < order.size(); ++i)
		order[i] = i;
	return CollisionMesh::Build(corners, order);
}

TEST_CASE("The corners come in one order, however the tree is cut")
{
	const auto build = [](const std::vector<float>& widths) {
		std::vector<float3> corners;
		for (const float x: widths) {
			const float3 a(x, -512, 0), b(x, 512, 0), c(-2 * x, 0, 0), d(0, 0, 4096);
			for (const float3& p: {a, c, b, a, b, d, b, c, d, c, a, d})
				corners.push_back(p);
		}
		return BuildLoose(corners).GetCorners();
	};
	// The five that lie flat have one middle: any two of them can go to one side.
	CHECK(build({560, 480, 464, 544, 496}) == build({496, 464, 560, 544, 480}));
}

TEST_CASE("An open mesh is cut as it always was")
{
	// All with one middle. Which of them share a leaf decides whether the line, which runs along
	// the top of some, is let in to the one it crosses.
	const std::vector<float3> corners = {
		{0, 1, -1}, {0, 1, 1}, {0, -2, 0},
		{2, 0, -1}, {-2, 0, -1}, {0, 0, 2},
		{3, 0, -1}, {-3, 0, -1}, {0, 0, 2},
		{1, 2, 1}, {-1, 0, 0}, {0, -2, -1},
		{5, 0, -1}, {-5, 0, -1}, {0, 0, 2},
	};
	CollisionMesh::Hit hit;
	REQUIRE(BuildLoose(corners).Intersect({-10, 1, 0}, {20, 1, 0}, &hit));
	CHECK(hit.t == Catch::Approx(1.0f / 3.0f));
}

TEST_CASE("A path from face to face of a closed mesh meets it")
{
	const CollisionMesh box = BuildLoose(BoxCorners({0, 0, 0}, {10, 10, 10}));
	CollisionMesh::Hit hit;
	REQUIRE(box.Intersect({10, 5.5f, 6.20000029f}, {1.60000038f, 5.70000029f, 10}, &hit, true));
	CHECK(hit.t == 0.0f);
	REQUIRE(box.Intersect({10, 2.60000014f, 0.200000003f}, {0, 3.9000001f, 2.4000001f}, &hit, true));
	CHECK(hit.t == 0.0f);

	// Wherever a step ends, on a face or a hair to either side, that step or the next one meets it.
	std::mt19937 random(5);
	const auto number = [&](float low, float high) { return low + (high - low) * (random() % 1000003) / 1000003.0f; };
	int missed = 0;
	for (int i = 0; i < 100000; ++i) {
		const float3 on(number(0.1f, 9.9f), number(0.1f, 9.9f), std::nextafter(10.0f, (i % 3) * 10.0f));
		const float3 from(number(0.1f, 9.9f), number(0.1f, 9.9f), number(10.5f, 30.0f));
		const float3 to(number(0.1f, 9.9f), number(0.1f, 9.9f), number(0.1f, 9.5f));
		missed += !box.Intersect(from, on, nullptr, true) && !box.Intersect(on, to, nullptr, true);
	}
	CHECK(missed == 0);
}

TEST_CASE("A long line meets a closed mesh right at its edge")
{
	const CollisionMesh box = BuildLoose(BoxCorners({0, 0, 0}, {10, 10, 10}));
	CHECK(box.Intersect({-2625, -4363, 5}, {373, 631.38232421875f, 5}, nullptr, true));
	const CollisionMesh larger = BuildLoose(BoxCorners({0, 0, 0}, {16, 16, 16}));
	CHECK(larger.Intersect({-5986, -6908, 8}, {836, 983, 8}, nullptr, true));
	CHECK(larger.Intersect({836, 983, 8}, {-5986, -6908, 8}, nullptr, true));

	// Just inside an edge, from anywhere and however far.
	std::mt19937 random(11);
	const auto number = [&](double low, double high) { return low + (high - low) * (random() % 1000003) / 1000003.0; };
	int missed = 0;
	int tried = 0;
	for (int i = 0; i < 200000; ++i) {
		const double x = -number(10, 12000), y = -number(10, 12000), past = number(0.05, 1.0);
		// through a point this far inside the edge at (0, 16), and on
		const double inside = number(0.0005, 0.01);
		const double dx = inside - x, dy = 16 - inside - y;
		const float3 from(x, y, 8), to(x + dx * (1 + past), y + dy * (1 + past), 8);
		// where the rounded line passes x = 0
		const double at = (0.0 - from.x) / (double(to.x) - from.x);
		if (from.y + at * (double(to.y) - from.y) > 15.9999)
			continue;
		++tried;
		missed += !larger.Intersect(from, to, nullptr, true) || !larger.Intersect(to, from, nullptr, true);
	}
	CHECK(tried > 10000);
	CHECK(missed == 0);
}

TEST_CASE("The tip of a closed mesh is within it")
{
	const float3 a(-1024, -100, -100), b(-1024, 100, -100), c(-1024, 0, 100), d(0.1f, 0, 0);
	const CollisionMesh mesh = BuildLoose({a, b, c, a, d, b, b, d, c, c, d, a});
	CHECK(mesh.Contains({0.09999f, 0, 0}));
	CHECK(mesh.Intersect({0.09999f, 0, 0}, {-2000, 0, 0}, nullptr, true));
}

TEST_CASE("A rod thinner than the detail stays")
{
	auto corners = BoxCorners(float3(0.0f, -1024.0f, 4096.0f), float3(4096.0f, 1024.0f, 8192.0f));
	const auto rod = BoxCorners(float3(4000.0f, -60.0f, 6084.0f), float3(8192.0f, 60.0f, 6204.0f));
	corners.insert(corners.end(), rod.begin(), rod.end());
	const ShadeOutline outline = ShadeOutline::Fit(corners);
	CHECK(outline.Holds(float3(6216.0f, 5.0f, 6100.0f)));
	CHECK(outline.Holds(float3(8000.0f, 5.0f, 6100.0f)));
	CHECK_FALSE(outline.Holds(float3(6216.0f, 205.0f, 6100.0f)));
}

TEST_CASE("A beam thinner than the detail stays between two blocks that use its ends")
{
	auto corners = BoxCorners(float3(0.0f, -1024.0f, 4096.0f), float3(4096.0f, 60.0f, 6204.0f));
	for (const auto& part: {BoxCorners(float3(8192.0f, -1024.0f, 4096.0f), float3(10240.0f, 60.0f, 6204.0f)), BoxCorners(float3(4064.0f, -60.0f, 6084.0f), float3(8224.0f, 60.0f, 6204.0f))})
		corners.insert(corners.end(), part.begin(), part.end());
	const ShadeOutline outline = ShadeOutline::Fit(corners);
	CHECK(outline.Holds(float3(6216.0f, 5.0f, 6140.0f)));
	CHECK_FALSE(outline.Holds(float3(6216.0f, 5.0f, 5900.0f)));
}

TEST_CASE("Counts of squares take memory only where there are any")
{
	constexpr size_t SQUARES = size_t(2048) * 2048;
	SquareCounts counts, none;
	counts.Init(SQUARES);
	none.Init(SQUARES);
	const size_t empty = counts.Bytes();
	CHECK(empty < SQUARES / 16);
	CHECK(counts[SQUARES - 1] == 0);

	// Over three blocks, from within the first to within the last.
	counts.Add(200, 400, 2);
	counts.Add(300, -1);
	counts.Add(SQUARES - 1, 1);
	CHECK(counts[199] == 0);
	CHECK(counts[200] == 2);
	CHECK(counts[300] == 1);
	CHECK(counts[599] == 2);
	CHECK(counts[600] == 0);
	CHECK(counts[SQUARES - 1] == 1);
	CHECK(counts.Bytes() > empty);
	CHECK_FALSE(counts == none);

	counts.Add(300, 1);
	counts.Add(200, 400, -2);
	counts.Add(SQUARES - 1, -1);
	CHECK(counts.Bytes() == empty);
	CHECK(counts == none);
}

TEST_CASE("An observer within a solid")
{
	const float3 low(3000.0f, -900.0f, 3000.0f);
	const float3 high(6000.0f, 900.0f, 5000.0f);
	for (const bool open: {true, false}) {
		const auto corners = HookCorners(low, high, 500.0f, open);
		const ShadeOutline outline = ShadeOutline::Build(corners, 1.0f);
		for (int i = 0; i < 4000; ++i) {
			// also right over and under corners, sides and the seams across its faces
			const float3 p(2750.0f + 250.0f * (i % 15), -1150.0f + 100.0f * (i / 15 % 23), 2750.0f + 250.0f * (i / 345));
			const bool beyond = p.x < low.x || p.x > high.x || p.y < low.y || p.y > high.y || p.z < low.z || p.z > high.z;
			const bool on = p.x == low.x || p.x == high.x || p.z == low.z || p.z == high.z || std::abs(p.y) == 900.0f || std::abs(p.y) == 400.0f || p.x == (open ? 3500.0f : 5500.0f);
			const bool arm = std::abs(p.y) > 400.0f;
			const bool wall = open ? p.x < 3500.0f : p.x > 5500.0f;
			INFO("at " << p.x << " " << p.y << " " << p.z);
			if (beyond)
				CHECK_FALSE(outline.Holds(p));
			else if (!on)
				CHECK(outline.Holds(p) == (arm || wall));
		}
	}

	const auto box = BoxCorners(low, high);
	const ShadeOutline outline = ShadeOutline::Fit(box);
	SightShade::Solid solid;
	solid.Place(CMatrix44f(), &outline);
	const std::vector<const SightShade::Solid*> solids = {&solid};
	float3 eye(4544.0f, 32.0f, 4032.0f);
	CHECK_FALSE(SightShade::FindClear(eye, SHADE_SQUARE, 64.0f, solids));
	// Within, but by less than half a square: whoever stands there is in front of the wall, and
	// must not see through it.
	for (const float3& in: {float3(3032, 32, 4032), float3(5984, 32, 4032), float3(4544, 32, 3040), float3(4544, 890, 4032)}) {
		eye = in;
		REQUIRE(SightShade::FindClear(eye, SHADE_SQUARE, 64.0f, solids));
		CHECK_FALSE(outline.Holds(eye));
		CHECK(eye.SqDistance(in) <= SHADE_SQUARE * SHADE_SQUARE * 0.25f);
		const float3 across = float3(9000.0f, 0.0f, 8000.0f) - in;
		const float3 target(in.x == 4544.0f ? 4544.0f : across.x, in.y > 800.0f ? -1000.0f : 32.0f, in.z == 3040.0f ? 5400.0f : 4032.0f);
		CHECK(Shadow(box, SightLayers::Round(-900.0f, 900.0f), eye).Hides(target));
	}
	// The side of its cell is right on a face, which has no front seen from there.
	const auto flush = BoxCorners(float3(3000.0f, -900.0f, 3000.0f), float3(6016.0f, 900.0f, 5000.0f));
	const ShadeOutline flushOutline = ShadeOutline::Fit(flush);
	SightShade::Solid flushSolid;
	flushSolid.Place(CMatrix44f(), &flushOutline);
	eye = float3(5952.0f, 32.0f, 4032.0f);
	CHECK_FALSE(SightShade::FindClear(eye, 128.0f, 64.0f, {&flushSolid}));

	eye = float3(2900.0f, 32.0f, 4032.0f);
	CHECK(SightShade::FindClear(eye, SHADE_SQUARE, 64.0f, solids));
	CHECK(eye == float3(2900.0f, 32.0f, 4032.0f));

	std::vector<SightShadow> shadows;
	SightShade::HideAll({5, 5, 8, SHADE_SIZE, SHADE_SIZE, SHADE_SQUARE, nullptr}, shadows);
	SightShadowMap map, none;
	map.Init(SHADE_SIZE, SHADE_SIZE);
	none.Init(SHADE_SIZE, SHADE_SIZE);
	map.Count(shadows, 1);
	CHECK_FALSE(map == none);
	CHECK(map.Hiding(SightShadowMap::Cell(0, 13, SHADE_SIZE), 0) == 1);
	CHECK(map.Hiding(SightShadowMap::Cell(5, 5, SHADE_SIZE), SightLayers::COUNT - 1) == 1);
	CHECK(map.Hiding(SightShadowMap::Cell(14, 5, SHADE_SIZE), 3) == 0);
	map.Count(shadows, -1);
	CHECK(map == none);
}

TEST_CASE("Shade holds in the places that once went wrong")
{
	const SightLayers cut = SightLayers::Round(-512.0f, 512.0f);
	const float SQ = SHADE_SQUARE;
	{
		// right over a corner, over an edge, and over the middle
		const auto box = BoxCorners(float3(4160, -512, 4160), float3(5184, 512, 5184));
		for (const float3& eye: {float3(4160, 1056, 4160), float3(4672, 1056, 4160), float3(4672, 1056, 4672), float3(4672, -1056, 4672)}) {
			const Shadow shadow(box, cut, eye);
			CHECK_FALSE(shadow.Hides(float3(1200, -eye.y, 1200)));
			CHECK_FALSE(shadow.Hides(eye + float3(0, eye.y, 0)));
			CHECK(shadow.Hides(float3(4800, -eye.y, 4800)));
		}
		CHECK(Shadow(box, cut, float3(4672, 1056, 4672)).Hides(float3(4672, -1056, 4672)));
		CHECK(Shadow(box, cut, float3(4672, -1056, 4672)).Hides(float3(4672, 1056, 4672)));
	}
	{
		// far over and under everything solid
		const auto box = BoxCorners(float3(1024, -512, -512), float3(2048, 512, 512));
		const auto moved = [&] { auto b = box; for (auto& p: b) p += float3(0, 0, 40 * SQ); return b; }();
		const auto hides = [&](float3 eye, float3 target) { eye.z += 40 * SQ; target.z += 40 * SQ; return Shadow(moved, cut, eye).Hides(target); };
		CHECK_FALSE(hides(float3(64, 32, 64), float3(4672, 10016, 64)));
		CHECK_FALSE(hides(float3(64, 32, 64), float3(4672, -10016, 64)));
		CHECK(hides(float3(64, 10016, 64), float3(2624, -9056, 64)));
		CHECK(hides(float3(64, 32, 64), float3(3136, 32, 64)));
	}
	{
		// between two arms, to over and under them, out of the opening and through the wall
		const auto hook = HookCorners(float3(1024, -1024, 4096), float3(3072, 1024, 6144), 512.0f, false);
		CHECK(Shadow(hook, cut, float3(576, 32, 5184)).Hides(float3(3648, 32, 5184)));
		const Shadow within(hook, SightLayers::Round(-1024, 1024), float3(1600, 32, 5184));
		CHECK(within.Hides(float3(1600, 1500, 5184)));
		CHECK(within.Hides(float3(1600, -1500, 5184)));
		CHECK_FALSE(within.Hides(float3(320, 32, 5184)));
		CHECK(within.Hides(float3(3648, 32, 5184)));
	}
}

TEST_CASE("An outline is as coarse as it can be and no coarser")
{
	const auto plate = ShadeOutline::Fit(BoxCorners(float3(-1024, -1024, -32), float3(1024, 1024, 32)));
	CHECK(plate.Points().size() == 8);
	const auto hook = ShadeOutline::Fit(HookCorners(float3(-3000, -1000, -900), float3(3000, 1000, 900), 40.0f, true));
	CHECK(hook.Points().size() == 16);
}

TEST_CASE("Shades of solids one by one join to the shade of all")
{
	constexpr int SIZE = 40;
	for (uint32_t z = 0; z < SIZE; ++z) {
		for (uint32_t x = 0; x < SIZE; ++x)
			CHECK(SightShadowMap::Square(SightShadowMap::Cell(x, z, SIZE), SIZE) == int2(x, z));
	}
	const ShadeOutline shape = ShadeOutline::Build(BoxCorners(float3(-60, -40, -50), float3(60, 40, 50)), 1.0f);
	std::vector<SightShade::Solid> solids(4);
	const float3 places[] = {{150, 0, 200}, {420, 30, 260}, {300, -40, 480}, {330, 10, 460}};
	for (int i = 0; i < 4; ++i) {
		CMatrix44f where;
		where.Translate(places[i]);
		solids[i].Place(where, &shape);
	}
	const SightLayers cut(-100.0f, 8.0f);
	const SightShade::Fan fan(14);
	SightShade::Work work;
	std::vector<bool> covered(SIZE * SIZE);
	for (int i = 0; i < SIZE * SIZE; ++i)
		covered[i] = (i % SIZE - 19) * (i % SIZE - 19) + (i / SIZE - 20) * (i / SIZE - 20) <= 144;
	const float3 eye(19.5f * 16, 4.0f, 20.5f * 16);
	const SightShade::Reach reach = {19, 20, 12, SIZE, SIZE, 16.0f, &covered};
	std::vector<SightShadow> all, joined;
	SightShade::Cast(eye, reach, cut, fan, {&solids[0], &solids[1], &solids[2], &solids[3]}, work, all);
	std::vector<std::vector<SightShadow>> parts(4);
	std::vector<const std::vector<SightShadow>*> each;
	for (int i = 0; i < 4; ++i) {
		SightShade::Cast(eye, {19, 20, 14, SIZE, SIZE, 16.0f, nullptr}, cut, fan, {&solids[i]}, work, parts[i]);
		each.push_back(&parts[i]);
	}
	SightShade::Join(each, reach, work, joined);
	SightShadowMap one, other;
	one.Init(SIZE, SIZE);
	other.Init(SIZE, SIZE);
	one.Count(all, 1);
	other.Count(joined, 1);
	CHECK(all.size() > 20);
	CHECK(one == other);
}

TEST_CASE("The layers of the sight map take in every solid and far more")
{
	for (const float size: {10.0f, 900.0f, 4450.0f, 20000.0f}) {
		for (float bottom = -9000.0f; bottom < 9000.0f; bottom += 137.0f) {
			const auto layers = SightLayers::Round(bottom, bottom + size);
			const int first = layers.Of(bottom), last = layers.Of(bottom + size);
			CHECK(layers.Middle(first + 1) - layers.Middle(first) == layers.Height());
			CHECK(layers.Middle(last) - layers.Middle(last - 1) == layers.Height());
			CHECK(layers.Reaches(bottom - 10000.0f));
			CHECK(layers.Reaches(bottom + size + 10000.0f));
			for (float y = bottom - 9500.0f; y < bottom + size + 9500.0f; y += 97.0f) {
				const int layer = layers.Of(y);
				CHECK(layers.Of(layers.Middle(layer)) == layer);
				const int from = layers.From(y);
				CHECK((from == SightLayers::COUNT || layers.Middle(from) > y));
				CHECK((from == 0 || layers.Middle(from - 1) <= y));
			}
		}
	}
}

TEST_CASE("A mesh not built as closed keeps no exact corners, and is hit all the same")
{
	const CollisionMesh closed = Cube(8.0f);
	const std::vector<float3> all = closed.GetCorners();
	std::vector<uint32_t> order(all.size());
	for (uint32_t i = 0; i < order.size(); ++i)
		order[i] = i;
	const CollisionMesh open = CollisionMesh::Build(all, order, false);
	CHECK(open.GetCorners().empty());
	CHECK(open.NumTriangles() == closed.NumTriangles());
	CHECK_FALSE(open.Contains({4, 4, 4}));
	for (const bool asClosed: {false, true}) {
		CollisionMesh::Hit hit;
		REQUIRE(open.Intersect({4, 3, -8}, {4, 3, 8}, &hit, asClosed));
		CHECK(hit.t == Catch::Approx(0.5f));
	}
}
