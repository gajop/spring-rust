/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Sim/Misc/CollisionMesh.h"
#include "System/Misc/SpringTime.h"

#include <cstdint>
#include <vector>

#include <catch_amalgamated.hpp>

InitSpringTime ist;

// a closed unit cube, 0..1 on each axis
static CollisionMesh Cube()
{
	const std::vector<float3> v = {
		{0,0,0}, {1,0,0}, {1,1,0}, {0,1,0},
		{0,0,1}, {1,0,1}, {1,1,1}, {0,1,1},
	};
	const std::vector<uint32_t> i = {
		0,1,2, 0,2,3,  4,6,5, 4,7,6,
		0,4,5, 0,5,1,  3,2,6, 3,6,7,
		0,3,7, 0,7,4,  1,5,6, 1,6,2,
	};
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
