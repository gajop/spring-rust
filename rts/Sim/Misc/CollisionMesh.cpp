/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "CollisionMesh.h"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <limits>

static std::atomic<uint64_t> numTests{0};

static constexpr uint32_t LEAF_TRIANGLES = 4;

CollisionMesh CollisionMesh::Build(const std::vector<float3>& vertices, const std::vector<uint32_t>& indices)
{
	CollisionMesh mesh;
	std::vector<float3> centres;

	mesh.triangles.reserve(indices.size() / 3);
	centres.reserve(indices.size() / 3);

	for (size_t i = 0; i + 2 < indices.size(); i += 3) {
		const float3& a = vertices[indices[i + 0]];
		const float3& b = vertices[indices[i + 1]];
		const float3& c = vertices[indices[i + 2]];
		const float3 e1 = b - a;
		const float3 e2 = c - a;

		// degenerate triangles can never be hit
		if (e1.cross(e2).SqLength() <= 0.0f)
			continue;

		mesh.triangles.push_back({a, e1, e2});
		centres.push_back((a + b + c) / 3.0f);
	}

	if (mesh.triangles.empty())
		return mesh;

	mesh.nodes.reserve(2 * mesh.triangles.size() / LEAF_TRIANGLES + 1);
	mesh.nodes.emplace_back();
	mesh.BuildNode(0, 0, uint32_t(mesh.triangles.size()), centres);
	mesh.mins = mesh.nodes[0].mins;
	mesh.maxs = mesh.nodes[0].maxs;
	return mesh;
}

void CollisionMesh::BuildNode(uint32_t node, uint32_t first, uint32_t count, std::vector<float3>& centres)
{
	float3 lo( 1e30f,  1e30f,  1e30f);
	float3 hi(-1e30f, -1e30f, -1e30f);
	float3 clo = lo;
	float3 chi = hi;

	for (uint32_t i = first; i < first + count; i++) {
		const Triangle& tri = triangles[i];
		const float3 b = tri.v0 + tri.e1;
		const float3 c = tri.v0 + tri.e2;
		lo = float3::min(lo, float3::min(tri.v0, float3::min(b, c)));
		hi = float3::max(hi, float3::max(tri.v0, float3::max(b, c)));
		clo = float3::min(clo, centres[i]);
		chi = float3::max(chi, centres[i]);
	}

	nodes[node].mins = lo;
	nodes[node].maxs = hi;

	if (count <= LEAF_TRIANGLES) {
		nodes[node].first = first;
		nodes[node].count = count;
		return;
	}

	// split the longest axis of the centres' box where the surface-area heuristic says (the
	// summed areas of the two halves' boxes, each weighed by its triangles, least over a few
	// planes), at its median where no plane parts them
	const float3 extent = chi - clo;
	const int axis = (extent.x >= extent.y && extent.x >= extent.z)? 0: ((extent.y >= extent.z)? 1: 2);
	std::vector<uint32_t> order(count);
	for (uint32_t i = 0; i < count; i++)
		order[i] = first + i;

	uint32_t half = 0;
	if (extent[axis] > 0.0f) {
		constexpr int BINS = 12;
		struct Bin { float3 lo = float3(1e30f, 1e30f, 1e30f); float3 hi = float3(-1e30f, -1e30f, -1e30f); uint32_t n = 0; };
		Bin bins[BINS];
		const float scale = BINS / extent[axis];
		const auto binOf = [&](uint32_t i) { return std::min(BINS - 1, int((centres[i][axis] - clo[axis]) * scale)); };
		const auto area = [](const float3& lo, const float3& hi) {
			const float3 d = hi - lo;
			return d.x * d.y + d.y * d.z + d.z * d.x;
		};
		for (uint32_t i = first; i < first + count; i++) {
			const Triangle& tri = triangles[i];
			Bin& bin = bins[binOf(i)];
			bin.lo = float3::min(bin.lo, float3::min(tri.v0, float3::min(tri.v0 + tri.e1, tri.v0 + tri.e2)));
			bin.hi = float3::max(bin.hi, float3::max(tri.v0, float3::max(tri.v0 + tri.e1, tri.v0 + tri.e2)));
			bin.n++;
		}
		float leftCost[BINS - 1];
		Bin acc;
		for (int k = 0; k < BINS - 1; k++) {
			acc.lo = float3::min(acc.lo, bins[k].lo);
			acc.hi = float3::max(acc.hi, bins[k].hi);
			acc.n += bins[k].n;
			leftCost[k] = (acc.n > 0)? area(acc.lo, acc.hi) * acc.n: 0.0f;
		}
		acc = Bin();
		float bestCost = 1e30f;
		int bestPlane = -1;
		for (int k = BINS - 1; k > 0; k--) {
			acc.lo = float3::min(acc.lo, bins[k].lo);
			acc.hi = float3::max(acc.hi, bins[k].hi);
			acc.n += bins[k].n;
			if (acc.n == 0 || acc.n == count)
				continue;
			const float cost = leftCost[k - 1] + area(acc.lo, acc.hi) * acc.n;
			if (cost < bestCost) {
				bestCost = cost;
				bestPlane = k;
			}
		}
		if (bestPlane > 0) {
			const auto mid = std::stable_partition(order.begin(), order.end(), [&](uint32_t i) { return binOf(i) < bestPlane; });
			half = uint32_t(mid - order.begin());
		}
	}
	if (half == 0 || half == count) {
		half = count / 2;
		std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
			// ties in stored order: which come first must not depend on the library
			return (centres[a][axis] < centres[b][axis] || (centres[a][axis] == centres[b][axis] && a < b));
		});
	}

	std::vector<Triangle> tris(count);
	std::vector<float3> cents(count);
	for (uint32_t i = 0; i < count; i++) {
		tris[i] = triangles[order[i]];
		cents[i] = centres[order[i]];
	}
	std::copy(tris.begin(), tris.end(), triangles.begin() + first);
	std::copy(cents.begin(), cents.end(), centres.begin() + first);

	// left child follows its parent; the right child's index is stored in the parent
	const uint32_t left = uint32_t(nodes.size());
	nodes.emplace_back();
	BuildNode(left, first, half, centres);

	const uint32_t right = uint32_t(nodes.size());
	nodes.emplace_back();
	BuildNode(right, first + half, count - half, centres);

	nodes[node].first = right;
	nodes[node].count = 0;
}

static inline bool SegmentHitsBox(const float3& origin, const float3& inv, float tmax, const float3& lo, const float3& hi, float* tnear)
{
	float t0 = 0.0f;
	float t1 = tmax;

	for (int a = 0; a < 3; a++) {
		if (inv[a] == 0.0f) {
			// along the slab
			if (origin[a] < lo[a] || origin[a] > hi[a])
				return false;
			continue;
		}
		float tl = (lo[a] - origin[a]) * inv[a];
		float th = (hi[a] - origin[a]) * inv[a];
		if (tl > th)
			std::swap(tl, th);
		if (tl > t0) t0 = tl;
		if (th < t1) t1 = th;
		if (t0 > t1)
			return false;
	}

	*tnear = t0;
	return true;
}

// The same test as for an open mesh, in doubles: in floats a line at a flat angle to a triangle
// comes out further past its rim than the hair allows for.
static bool MeetsClosed(const float3& p0, const float3& p1, const float3& v0, const float3& side1, const float3& side2, double hair, float best, float* t)
{
	struct D3 { double x, y, z; };
	const auto cross = [](const D3& a, const D3& b) { return D3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; };
	const auto dot = [](const D3& a, const D3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
	const auto minus = [](const float3& a, const float3& b) { return D3{double(a.x) - b.x, double(a.y) - b.y, double(a.z) - b.z}; };

	const D3 dir = minus(p1, p0);
	const D3 e1 = {side1.x, side1.y, side1.z};
	const D3 e2 = {side2.x, side2.y, side2.z};
	const D3 pv = cross(dir, e2);
	const double det = dot(e1, pv);
	if (det == 0.0)
		return false;

	const D3 tv = minus(p0, v0);
	const double u = dot(tv, pv) / det;
	if (!(u >= -hair && u <= 1.0 + hair))
		return false;
	const D3 qv = cross(tv, e1);
	const double v = dot(dir, qv) / det;
	if (!(v >= -hair && u + v <= 1.0 + hair))
		return false;
	const double at = dot(e2, qv) / det;
	if (!(at >= 0.0 && at <= best))
		return false;
	*t = float(at);
	return true;
}

bool CollisionMesh::Intersect(const float3& p0, const float3& p1, Hit* hit, bool closed) const
{
	// How far past its rim a triangle reaches, as part of its size, and past its box a node.
	const float hair = closed ? 1e-5f : 0.0f;
	const float3 size = float3::max(maxs, -mins);
	const float gap = hair * std::max({size.x, size.y, size.z, 0.0f});
	const float3 pad(gap, gap, gap);
	numTests.fetch_add(1, std::memory_order_relaxed);

	if (nodes.empty())
		return false;

	const float3 dir = p1 - p0;
	// 0 for none; what is too little to divide by is none
	constexpr float LEAST = 1e-20f;
	const float3 inv(
		(math::fabs(dir.x) > LEAST)? 1.0f / dir.x: 0.0f,
		(math::fabs(dir.y) > LEAST)? 1.0f / dir.y: 0.0f,
		(math::fabs(dir.z) > LEAST)? 1.0f / dir.z: 0.0f
	);

	float best = 1.0f;
	int bestTri = -1;

	// Nearer child first, and a box entered past the nearest hit so far is skipped: the
	// nearest hit is the same as a walk in stored order finds, with far fewer boxes and
	// triangles tested.
	struct Entry { uint32_t node; float tnear; };
	Entry stack[64];
	uint32_t depth = 0;

	float rootNear = 0.0f;
	if (!SegmentHitsBox(p0, inv, best, nodes[0].mins - pad, nodes[0].maxs + pad, &rootNear))
		return false;
	stack[depth++] = {0, rootNear};

	while (depth > 0) {
		const Entry entry = stack[--depth];
		if (entry.tnear > best)
			continue;
		const Node& node = nodes[entry.node];

		if (node.count == 0) {
			// left child is the next node, the right is stored
			const uint32_t left = entry.node + 1;
			const uint32_t right = node.first;
			float tl = 0.0f;
			float tr = 0.0f;
			const bool hitLeft = SegmentHitsBox(p0, inv, best, nodes[left].mins - pad, nodes[left].maxs + pad, &tl);
			const bool hitRight = SegmentHitsBox(p0, inv, best, nodes[right].mins - pad, nodes[right].maxs + pad, &tr);
			if (depth + 2 > 64)
				continue;
			if (hitLeft && hitRight) {
				// the nearer is pushed last, to be taken first
				if (tl <= tr) {
					stack[depth++] = {right, tr};
					stack[depth++] = {left, tl};
				} else {
					stack[depth++] = {left, tl};
					stack[depth++] = {right, tr};
				}
			} else if (hitLeft) {
				stack[depth++] = {left, tl};
			} else if (hitRight) {
				stack[depth++] = {right, tr};
			}
			continue;
		}

		for (uint32_t i = node.first; closed && i < node.first + node.count; i++) {
			const Triangle& tri = triangles[i];
			float t;
			if (!MeetsClosed(p0, p1, tri.v0, tri.e1, tri.e2, hair, best, &t))
				continue;
			if (hit == nullptr)
				return true;

			best = t;
			bestTri = int(i);
		}

		for (uint32_t i = node.first; !closed && i < node.first + node.count; i++) {
			// Moller-Trumbore, two-sided
			const Triangle& tri = triangles[i];
			const float3 pv = dir.cross(tri.e2);
			const float det = tri.e1.dot(pv);

			if (det > -1e-12f && det < 1e-12f)
				continue;

			const float invDet = 1.0f / det;
			const float3 tv = p0 - tri.v0;
			const float u = tv.dot(pv) * invDet;

			if (u < -hair || u > 1.0f + hair)
				continue;

			const float3 qv = tv.cross(tri.e1);
			const float v = dir.dot(qv) * invDet;

			if (v < -hair || (u + v) > 1.0f + hair)
				continue;

			const float t = tri.e2.dot(qv) * invDet;

			if (t < 0.0f || t > best)
				continue;
			if (hit == nullptr)
				return true;

			best = t;
			bestTri = int(i);
		}
	}

	if (bestTri < 0)
		return false;

	if (hit != nullptr) {
		const Triangle& tri = triangles[bestTri];
		float3 n = tri.e1.cross(tri.e2);
		if (n.dot(dir) > 0.0f)
			n = -n;

		hit->t = best;
		hit->pos = p0 + dir * best;
		hit->normal = n.SafeNormalize();
	}

	return true;
}

bool CollisionMesh::Contains(const float3& point) const
{
	if (nodes.empty())
		return false;
	for (int a = 0; a < 3; a++) {
		if (point[a] < mins[a] || point[a] > maxs[a])
			return false;
	}

	// Count the surface over the point, up through one side and down through the other. All of it
	// over and under together comes to nothing, unless rounding lost a triangle along a seam: then
	// a little to the side.
	const float aside = (maxs - mins).Length() * 1e-5f;
	float3 p = point;
	for (int attempt = 0; attempt < 4; attempt++, p.x += aside, p.z += aside * 0.5f) {
		int over = 0;
		int all = 0;
		uint32_t stack[64];
		uint32_t depth = 0;
		stack[depth++] = 0;
		while (depth > 0) {
			const uint32_t index = stack[--depth];
			const Node& node = nodes[index];
			if (p.x < node.mins.x || p.x > node.maxs.x || p.z < node.mins.z || p.z > node.maxs.z)
				continue;
			if (node.count == 0) {
				if (depth + 2 > 64)
					return false;
				stack[depth++] = node.first;
				stack[depth++] = index + 1;
				continue;
			}
			for (uint32_t i = node.first; i < node.first + node.count; i++) {
				const Triangle& tri = triangles[i];
				const float3 b = tri.v0 + tri.e1;
				const float3 c = tri.v0 + tri.e2;
				// Whether a side runs past the point on its +x side, and which way. Taken from
				// its lower end in both of its triangles, so they agree.
				const auto passes = [&p](const float3& from, const float3& to) {
					if ((from.z > p.z) == (to.z > p.z))
						return 0;
					const bool up = to.z > from.z;
					const float3& low = up? from: to;
					const float3& high = up? to: from;
					const float x = low.x + (high.x - low.x) * ((p.z - low.z) / (high.z - low.z));
					return (x > p.x)? (up? 1: -1): 0;
				};
				const int turn = passes(tri.v0, b) + passes(b, c) + passes(c, tri.v0);
				if (turn == 0)
					continue;
				all += turn;
				const float3 normal = tri.e1.cross(tri.e2);
				if (normal.y != 0.0f && tri.v0.y - (normal.x * (p.x - tri.v0.x) + normal.z * (p.z - tri.v0.z)) / normal.y > p.y)
					over += turn;
			}
		}
		if (all == 0)
			return over != 0;
	}
	return false;
}

uint64_t CollisionMesh::GetNumTests()
{
	return numTests.load(std::memory_order_relaxed);
}


std::vector<float3> CollisionMesh::GetCorners() const
{
	std::vector<float3> corners;
	corners.reserve(triangles.size() * 3);
	for (const Triangle& tri: triangles) {
		corners.push_back(tri.v0);
		corners.push_back(tri.v0 + tri.e1);
		corners.push_back(tri.v0 + tri.e2);
	}
	return corners;
}
