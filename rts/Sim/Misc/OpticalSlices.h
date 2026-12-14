/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <array>
#include <vector>

#include "Sim/Misc/CollisionMesh.h"

// A closed mesh with a known interior point can certify larger shadows than
// its inscribed sphere. Each slice stores a summed-area table of cells that
// are fully inside the solid. Any uncertainty falls back to ordinary rays.
class OpticalSlices {
	static constexpr int N = 192;
	static constexpr int STRIDE = N + 1;
	static_assert(N * N <= UINT16_MAX);
	struct Slice {
		float depth;
		std::array<uint16_t, STRIDE * STRIDE> sums;

		bool Contains(int x, int y, int r, int b) const {
			const int count = sums[b * STRIDE + r] - sums[y * STRIDE + r]
			                - sums[b * STRIDE + x] + sums[y * STRIDE + x];
			return count == (r - x) * (b - y);
		}
	};

public:
	OpticalSlices(const CollisionMesh& mesh, const float3& core, float radius)
		: source(&mesh), low(mesh.GetMins()), high(mesh.GetMaxs())
	{
		if (radius <= 0.5f || std::min({high.x - low.x, high.y - low.y, high.z - low.z}) <= 1.0f)
			return;

		scale = float3(N, N, N) / (high - low);
		for (int axis = 0; axis < 3; ++axis) {
			planes[axis].reserve(7);
			for (const float offset: {0.0f, -0.32f, 0.32f, -0.64f, 0.64f, -0.96f, 0.96f})
				BuildSlice(mesh, core, axis, core[axis] + offset * radius);
		}
	}

	size_t ReservedBytes() const {
		return sizeof(Slice) * (planes[0].capacity() + planes[1].capacity() + planes[2].capacity());
	}

	// All arguments are in model space. A target outside the model bounds
	// must cross the surface to reach the interior. Try the most transverse
	// family of planes. Extremal projected coordinates occur at box corners.
	bool Blocks(const float3& target, const float3& center, const float3& half) const {
		const float3 delta = center - target;
		const float3 span = float3::fabs(delta) - half;
		const int d = (span.x > span.y && span.x > span.z) ? 0 : (span.y > span.z ? 1 : 2);
		if (span[d] <= 1.0f || (target[d] >= low[d] - 0.5f && target[d] <= high[d] + 0.5f))
			return false;

		const int x = (d + 1) % 3;
		const int y = (d + 2) % 3;
		const float nearInv = 1.0f / span[d];
		const float farInv = 1.0f / (std::abs(delta[d]) + half[d]);
		const float3 a = (target - low) * scale;
		const float3 lo = (delta - half) * scale;
		const float3 hi = (delta + half) * scale;
		const float3 left = float3::min(lo * nearInv, lo * farInv);
		const float3 right = float3::max(hi * nearInv, hi * farInv);
		for (const auto& plane: planes[d]) {
			const float dist = std::abs(plane.depth - target[d]);
			if (dist >= span[d] - 0.5f || (plane.depth - target[d]) * delta[d] <= 0.0f)
				continue;
			const float3 p = a + left * dist - scale * 0.5f;
			const float3 q = a + right * dist + scale * 0.5f;
			if (p[x] >= 0 && p[y] >= 0 && q[x] < N && q[y] < N &&
			    plane.Contains(int(p[x]), int(p[y]), int(q[x]) + 1, int(q[y]) + 1))
				return true;
		}
		return false;
	}

	const CollisionMesh* const source;

private:
	// Exclude every cell touched by a triangle's plane intersection. Flood
	// from the certified core through edge neighbours only. This also handles
	// concavity, holes and separate components without assuming convexity.
	void BuildSlice(const CollisionMesh& mesh, const float3& core, int d, float depth) {
		const int x = (d + 1) % 3;
		const int y = (d + 2) % 3;
		std::array<uint8_t, N * N> cells{};
		const auto cell = [&](int axis, float v) {
			return std::clamp(int((v - low[axis]) * scale[axis]), 0, N - 1);
		};
		for (const auto& tri: mesh.triangles) {
			const float3 points[] = {tri.v0, tri.v0 + tri.e1, tri.v0 + tri.e2};
			float3 lower = high;
			float3 upper = low;
			for (int i = 0; i < 3; ++i) {
				const float3& a = points[i];
				const float3& b = points[(i + 1) % 3];
				if (std::abs(a[d] - depth) <= 0.01f) {
					lower = float3::min(lower, a);
					upper = float3::max(upper, a);
				}
				if ((a[d] < depth) == (b[d] < depth))
					continue;
				const float3 p = a + (b - a) * ((depth - a[d]) / (b[d] - a[d]));
				lower = float3::min(lower, p);
				upper = float3::max(upper, p);
			}
			if (lower[x] > upper[x])
				continue;
			const int l = cell(x, lower[x] - 0.5f), r = cell(x, upper[x] + 0.5f);
			const int t = cell(y, lower[y] - 0.5f), b = cell(y, upper[y] + 0.5f);
			for (int j = t; j <= b; ++j)
				std::fill_n(cells.begin() + j * N + l, r - l + 1, 1);
		}
		const int seed = cell(y, core[y]) * N + cell(x, core[x]);
		if (cells[seed] != 0)
			return;
		std::vector<int> queue;
		queue.reserve(N * N);
		queue.push_back(seed);
		cells[seed] = 2;
		for (size_t i = 0; i < queue.size(); ++i) {
			const int c = queue[i];
			if (c % N == 0 || c % N == N - 1 || c < N || c >= N * (N - 1))
				return; // open contour, no proof
			for (int n: {c - 1, c + 1, c - N, c + N}) {
				if (cells[n] != 0)
					continue;
				cells[n] = 2;
				queue.push_back(n);
			}
		}
		Slice& plane = planes[d].emplace_back();
		plane.depth = depth;
		for (int j = 0; j < N; ++j) {
			int line = 0;
			for (int i = 0; i < N; ++i) {
				line += (cells[j * N + i] == 2);
				plane.sums[(j + 1) * STRIDE + i + 1] = line + plane.sums[j * STRIDE + i + 1];
			}
		}
	}

	float3 low, high, scale;
	std::array<std::vector<Slice>, 3> planes;
};
