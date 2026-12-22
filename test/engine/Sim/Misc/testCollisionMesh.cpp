/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Sim/Misc/CollisionMesh.h"
#include "Sim/Misc/BoundsTree.h"
#include "Sim/Misc/OpticalLayers.h"
#include "Sim/Misc/OpticalSlices.h"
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

TEST_CASE("Optical layers preserve every eye and only skip fully shadowed boxes") {
	OpticalLayers layers;
	for (int y = -6; y <= 6; ++y) {
		for (int x = -6; x <= 6; ++x)
			layers.observers.push_back({int(layers.observers.size()), {x * 130.0f, y * 90.0f, 3000.0f}});
	}
	layers.Build();
	REQUIRE(layers.groups.size() > 1);
	REQUIRE(layers.groups.front().after == layers.groups.size());
	std::vector<int> visited(layers.observers.size());
	unsigned culled = 0;
	for (unsigned i = 0; i < layers.groups.size(); ++i) {
		const auto& group = layers.groups[i];
		REQUIRE(group.after > i);
		REQUIRE(group.after <= layers.groups.size());
		if (group.after == i + 1) {
			for (unsigned j = group.begin; j < group.end; ++j)
				++visited.at(layers.observers[j].id);
		}
		for (int height = -10; height <= 10; ++height) {
			const float3 target(120, height * 200.0f, -3000);
			if (!group.InsideShadow(target, ZeroVector, 640.0f))
				continue;
			++culled;
			for (unsigned j = group.begin; j < group.end; ++j) {
				const float3 ray = layers.observers[j].eye - target;
				const float t = std::clamp(-target.dot(ray) / ray.SqLength(), 0.0f, 1.0f);
				REQUIRE((target + ray * t).SqLength() < 640.0f * 640.0f);
			}
		}
	}
	REQUIRE(culled > 0);
	for (int count: visited)
		REQUIRE(count == 1);
	const auto& root = layers.groups.front();
	REQUIRE_FALSE(root.InsideShadow({0, 0, -3000}, ZeroVector, 100.0f));
	REQUIRE_FALSE(root.InsideShadow(root.center, ZeroVector, 640.0f));
	layers.Reset();
	layers.Build();
	REQUIRE(layers.groups.empty());
}

TEST_CASE("Optical sections prove only complete shadows outside the inscribed sphere")
{
	const CollisionMesh cube = Cube(1000.0f);
	const OpticalSlices slices(cube, {500, 500, 500}, 450);
	const float3 half(40, 60, 100);
	CHECK(slices.Blocks({100, 850, -1000}, {100, 850, 2000}, half));
	CHECK_FALSE(slices.Blocks({100, 850, -1000}, {100, 850, -50}, half));
	CHECK_FALSE(slices.Blocks({100, 850, -1000}, {100, 850, 2000}, {600, 600, 100}));
	CHECK_FALSE(slices.Blocks({500, 500, 500}, {100, 850, 800}, half));
	unsigned skipped = 0;
	for (int axis = 0; axis < 3; ++axis) {
		for (int i = -10; i <= 20; ++i) {
			for (int j = -10; j <= 20; ++j) {
				float3 target(500, 500, 500);
				float3 center(500, 500, 500);
				target[axis] = (i % 2 == 0) ? -1000 : 2000;
				center[axis] = 1000 - target[axis];
				target[(axis + 1) % 3] = i * 100;
				center[(axis + 2) % 3] = j * 100;
				if (!slices.Blocks(target, center, half))
					continue;
				++skipped;
				for (int k = 0; k < 8; ++k) {
					const float3 corner((k&1) ? 40 : -40, (k&2) ? 60 : -60, (k&4) ? 100 : -100);
					REQUIRE(cube.Intersect(center + corner, target, nullptr));
				}
			}
		}
	}
	REQUIRE(skipped > 1000);
}

TEST_CASE("A reentrant edge remains visible through an optical slice")
{
	// L-shaped extrusion, missing its upper-right quarter.
	std::vector<float3> v;
	for (float z: {0.0f, 1000.0f}) {
		for (float3 p: {float3(0, 0, z), float3(1000, 0, z), float3(1000, 500, z),
		                float3(500, 500, z), float3(500, 1000, z), float3(0, 1000, z)})
			v.push_back(p);
	}
	std::vector<uint32_t> indices = {
		0, 3, 1, 1, 3, 2, 0, 5, 3, 3, 5, 4,
		6, 7, 9, 7, 8, 9, 6, 9, 11, 9, 10, 11,
	};
	for (unsigned i = 0; i < 6; ++i) {
		const unsigned j = (i + 1) % 6;
		indices.insert(indices.end(), {i, j, j + 6, i, j + 6, i + 6});
	}
	const auto shape = CollisionMesh::Build(v, indices);
	const OpticalSlices slices(shape, {250, 250, 500}, 200);
	const float3 half(60, 60, 60);
	CHECK(slices.Blocks({250, 800, -1000}, {250, 800, 2000}, half));
	CHECK(slices.Blocks({800, 250, -1000}, {800, 250, 2000}, half));
	CHECK_FALSE(slices.Blocks({800, 800, -1000}, {800, 800, 2000}, half));
	CHECK_FALSE(slices.Blocks({500, 800, -1000}, {500, 800, 2000}, half));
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
