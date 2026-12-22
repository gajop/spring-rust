/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Sim/Misc/CollisionMesh.h"
#include "Sim/Misc/BoundsTree.h"
#include "Sim/Misc/SightShade.h"
#include "System/Misc/SpringTime.h"

#include <algorithm>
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

TEST_CASE("Shade on the sight map follows a solid's outline from beside, above and below")
{
	constexpr int SIZE = 96;
	constexpr int RADIUS = 40;
	constexpr float SQUARE = 128.0f;
	const SightShade::Layers cut{-2048.0f, 64.0f};
	const float3 half(2100.0f, 1000.0f, 950.0f);
	const float3 middle(SIZE * SQUARE * 0.5f + 31.0f, 40.0f, SIZE * SQUARE * 0.5f - 57.0f);

	std::vector<float3> corners;
	const auto surface = [&](int i, int j) {
		const float up = math::PI * i / 40;
		const float round = math::PI * (j % 80) / 40;
		return float3(std::sin(up) * std::cos(round), std::cos(up), std::sin(up) * std::sin(round)) * half;
	};
	for (int i = 0; i < 40; ++i) {
		for (int j = 0; j < 80; ++j) {
			for (const float3& p: {surface(i, j), surface(i, j + 1), surface(i + 1, j), surface(i + 1, j), surface(i, j + 1), surface(i + 1, j + 1)})
				corners.push_back(p);
		}
	}
	const ShadeOutline outline = ShadeOutline::Build(corners, 1.0f);
	std::vector<uint8_t> facing;
	std::vector<ShadeOutline::Edge> edges;
	const size_t count = outline.From(float3(6000.0f, 700.0f, -2000.0f), facing, edges);
	CHECK(count > 40);
	CHECK(count < 400);
	SightShade::Solid solid;
	CMatrix44f toWorld;
	toWorld.Translate(middle);
	solid.Place(toWorld, &outline);

	// Whether the line crosses the ellipsoid at `scale` times its size.
	const auto crosses = [&](const float3& a, const float3& b, float scale) {
		const float3 from = (a - middle) / (half * scale);
		const float3 along = (b - a) / (half * scale);
		const float t = std::clamp(-from.dot(along) / along.SqLength(), 0.0f, 1.0f);
		return (from + along * t).SqLength() < 1.0f;
	};

	const SightShade::Fan fan(RADIUS);
	REQUIRE(fan.all.size() > size_t(3.1f * RADIUS * RADIUS));
	SightShade::Work work;
	std::vector<SightShade::Shade> shades;
	size_t hidden = 0, missed = 0, invented = 0, asked = 0;
	const int places[][3] = {{20, 48, 32}, {48, 15, 40}, {75, 80, 20}, {30, 30, 55}, {48, 48, 60}, {52, 47, 2}, {40, 48, 58}};
	for (const auto& place: places) {
		const auto at = [&](int x, int z, int layer) {
			return float3((x + 0.5f) * SQUARE, cut.low + (layer + 0.5f) * cut.height, (z + 0.5f) * SQUARE);
		};
		const float3 eye = at(place[0], place[1], place[2]);
		REQUIRE_FALSE(crosses(eye, eye + float3(1.0f, 0.0f, 0.0f), 1.05f));
		SightShade::Cast(eye, place[0], place[1], SIZE, SIZE, SQUARE, cut, fan, {&solid}, [](int) { return true; }, work, shades);
		std::vector<uint16_t> grid(SIZE * SIZE * SightShade::LAYERS, 0);
		SightShade::Count(shades, 1, grid);
		size_t here = 0, lost = 0, wrong = 0;
		for (const auto& step: fan.all) {
			const int x = place[0] + step.x;
			const int z = place[1] + step.z;
			if (x < 0 || z < 0 || x >= SIZE || z >= SIZE)
				continue;
			for (int layer = 0; layer < SightShade::LAYERS; ++layer) {
				const float3 target = at(x, z, layer);
				const int count = SightShade::Hiding(grid, z * SIZE + x, layer);
				const bool shaded = (count != 0);
				wrong += (count > 1);
				++asked;
				here += shaded;
				// Inside the solid nobody asks.
				if (crosses(target, target + float3(1.0f, 0.0f, 0.0f), 1.0f))
					continue;
				hidden += crosses(eye, target, 1.0f);
				lost += (!shaded && crosses(eye, target, 0.88f));
				missed += (!shaded && crosses(eye, target, 0.88f));
				invented += (shaded && !crosses(eye, target, 1.08f));
			}
		}
		INFO("eye " << place[0] << " " << place[1] << " " << place[2] << " missed " << lost);
		CHECK(here > 0);
		CHECK(wrong == 0);
		SightShade::Count(shades, -1, grid);
		CHECK(std::all_of(grid.begin(), grid.end(), [](uint16_t n) { return n == 0; }));
	}
	INFO(asked << " asked, " << hidden << " hidden, " << missed << " missed, " << invented << " invented");
	CHECK(missed * 50 < hidden);
	CHECK(invented * 200 < hidden);
}

TEST_CASE("The layers of the sight map reach over and under everything solid")
{
	for (const float size: {10.0f, 900.0f, 4450.0f, 20000.0f}) {
		for (float bottom = -9000.0f; bottom < 9000.0f; bottom += 137.0f) {
			const auto layers = SightShade::Layers::Round(bottom, bottom + size);
			CHECK(layers.low <= bottom - 400.0f);
			CHECK(layers.low + layers.height * SightShade::LAYERS >= bottom + size + 400.0f);
			CHECK(layers.height >= 64.0f);
			CHECK(layers.Middle(layers.low + 1.0f) == layers.low + layers.height * 0.5f);
		}
	}
}
