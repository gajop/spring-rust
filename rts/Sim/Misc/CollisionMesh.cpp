/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "CollisionMesh.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <tuple>

static std::atomic<uint64_t> numTests{0};

static constexpr uint32_t LEAF_TRIANGLES = 4;

CollisionMesh CollisionMesh::Build(const std::vector<float3>& vertices, const std::vector<uint32_t>& indices, bool closed)
{
	CollisionMesh mesh;
	std::vector<float3> centres;

	mesh.triangles.reserve(indices.size() / 3);
	if (closed)
		mesh.corners.reserve(indices.size() / 3);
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
		if (closed)
			mesh.corners.push_back({a, b, c});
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
		std::nth_element(order.begin(), order.begin() + half, order.end(), [&](uint32_t a, uint32_t b) {
			return (centres[a][axis] < centres[b][axis]);
		});
	}

	std::vector<Triangle> tris(count);
	std::vector<std::array<float3, 3>> ends(corners.empty() ? 0 : count);
	std::vector<float3> cents(count);
	for (uint32_t i = 0; i < count; i++) {
		tris[i] = triangles[order[i]];
		if (!ends.empty())
			ends[i] = corners[order[i]];
		cents[i] = centres[order[i]];
	}
	std::copy(tris.begin(), tris.end(), triangles.begin() + first);
	if (!ends.empty())
		std::copy(ends.begin(), ends.end(), corners.begin() + first);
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
		float tl = (lo[a] - origin[a]) * inv[a];
		float th = (hi[a] - origin[a]) * inv[a];
		if (tl > th)
			std::swap(tl, th);
		// NaN from 0 * inf (a segment lying in a slab's plane) must not reject the box
		if (tl > t0) t0 = tl;
		if (th < t1) t1 = th;
		if (t0 > t1)
			return false;
	}

	*tnear = t0;
	return true;
}

// Which side of its three edges the line passes. An edge is run the other way in the triangle next to
// it, and gives exactly the opposite: so a line that leaves one enters the other, and never slips
// between them. Which side of the triangle an end of the segment is on depends on that end alone, so
// neither can a path slip through where one segment ends and the next begins. In doubles; floats
// would do for that, but not for how far along it is.
static bool MeetsClosed(const float3& p0, const float3& p1, const std::array<float3, 3>& corners, float best, float* t)
{
	struct D3 { double x, y, z; };
	const auto from = [&p0](const float3& p) { return D3{double(p.x) - p0.x, double(p.y) - p0.y, double(p.z) - p0.z}; };
	const auto dot = [](const D3& a, const D3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; };
	const D3 dir = from(p1);
	const D3 a = from(corners[0]);
	const D3 b = from(corners[1]);
	const D3 c = from(corners[2]);
	const auto side = [&](const D3& p, const D3& q) {
		return dot(dir, {p.y * q.z - p.z * q.y, p.z * q.x - p.x * q.z, p.x * q.y - p.y * q.x});
	};
	const double u = side(b, c);
	const double v = side(c, a);
	const double w = side(a, b);
	if ((u < 0.0 || v < 0.0 || w < 0.0) && (u > 0.0 || v > 0.0 || w > 0.0))
		return false;
	const D3 ab = {double(corners[1].x) - corners[0].x, double(corners[1].y) - corners[0].y, double(corners[1].z) - corners[0].z};
	const D3 ac = {double(corners[2].x) - corners[0].x, double(corners[2].y) - corners[0].y, double(corners[2].z) - corners[0].z};
	const D3 normal = {ab.y * ac.z - ab.z * ac.y, ab.z * ac.x - ab.x * ac.z, ab.x * ac.y - ab.y * ac.x};
	const auto over = [&](const float3& p) {
		return dot(normal, {double(p.x) - corners[0].x, double(p.y) - corners[0].y, double(p.z) - corners[0].z});
	};
	const double first = over(p0);
	const double last = over(p1);
	if ((first > 0.0 && last > 0.0) || (first < 0.0 && last < 0.0))
		return false;
	if (first == last) // it runs within the triangle's plane, and meets those round it
		return false;

	const double at = first / (first - last);
	if (at > best)
		return false;
	*t = float(at);
	return true;
}

float CollisionMesh::BoxGap() const
{
	const float3 size = float3::max(maxs, -mins);
	return 1e-5f * std::max({size.x, size.y, size.z, 0.0f});
}

bool CollisionMesh::Intersect(const float3& p0, const float3& p1, Hit* hit, bool closed) const
{
	numTests.fetch_add(1, std::memory_order_relaxed);

	if (nodes.empty())
		return false;
	closed = closed && !corners.empty();

	// The boxes are of rounded corners and tested in floats: a little larger, they miss nothing.
	float3 pad;
	if (closed) {
		const float3 far = float3::max(float3::fabs(p0), float3::fabs(p1));
		const float gap = BoxGap() + 1e-6f * std::max({far.x, far.y, far.z});
		pad = float3(gap, gap, gap);
	}

	const float3 dir = p1 - p0;
	const float3 inv(
		(dir.x != 0.0f)? 1.0f / dir.x: 1e30f,
		(dir.y != 0.0f)? 1.0f / dir.y: 1e30f,
		(dir.z != 0.0f)? 1.0f / dir.z: 1e30f
	);

	float best = 1.0f;
	int bestTri = -1;

	// Nearer child first, and a box entered past the nearest hit so far is skipped: the
	// nearest hit is the same as a walk in stored order finds, with far fewer boxes and
	// triangles tested.
	struct Entry { uint32_t node; float tnear; };
	Entry stack[64];
	uint32_t depth = 0;

	const auto hitsBox = [&](const Node& node, float* tnear) {
		return closed
			? SegmentHitsBox(p0, inv, best, node.mins - pad, node.maxs + pad, tnear)
			: SegmentHitsBox(p0, inv, best, node.mins, node.maxs, tnear);
	};

	float rootNear = 0.0f;
	if (!hitsBox(nodes[0], &rootNear))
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
			const bool hitLeft = hitsBox(nodes[left], &tl);
			const bool hitRight = hitsBox(nodes[right], &tr);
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
			float t;
			if (!MeetsClosed(p0, p1, corners[i], best, &t))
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

			if (u < 0.0f || u > 1.0f)
				continue;

			const float3 qv = tv.cross(tri.e1);
			const float v = dir.dot(qv) * invDet;

			if (v < 0.0f || (u + v) > 1.0f)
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
	if (corners.empty())
		return false;
	const float gap = BoxGap();
	for (int a = 0; a < 3; a++) {
		if (point[a] < mins[a] - gap || point[a] > maxs[a] + gap)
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
			if (p.x < node.mins.x - gap || p.x > node.maxs.x + gap || p.z < node.mins.z - gap || p.z > node.maxs.z + gap)
				continue;
			if (node.count == 0) {
				if (depth + 2 > 64)
					return false;
				stack[depth++] = node.first;
				stack[depth++] = index + 1;
				continue;
			}
			for (uint32_t i = node.first; i < node.first + node.count; i++) {
				const auto& [a, b, c] = corners[i];
				// Whether a side runs past the point on its +x side, and which way. Taken from
				// its lower end in both of its triangles, so they agree.
				const auto passes = [&p](const float3& from, const float3& to) {
					if ((from.z > p.z) == (to.z > p.z))
						return 0;
					const bool up = to.z > from.z;
					const float3& low = up? from: to;
					const float3& high = up? to: from;
					const double x = low.x + (double(high.x) - low.x) * ((double(p.z) - low.z) / (double(high.z) - low.z));
					return (x > p.x)? (up? 1: -1): 0;
				};
				const int turn = passes(a, b) + passes(b, c) + passes(c, a);
				if (turn == 0)
					continue;
				all += turn;
				// How high its plane is there, over the point.
				const double abx = double(b.x) - a.x, aby = double(b.y) - a.y, abz = double(b.z) - a.z;
				const double acx = double(c.x) - a.x, acy = double(c.y) - a.y, acz = double(c.z) - a.z;
				const double nx = aby * acz - abz * acy;
				const double ny = abz * acx - abx * acz;
				const double nz = abx * acy - aby * acx;
				if (ny != 0.0 && a.y - (nx * (double(p.x) - a.x) + nz * (double(p.z) - a.z)) / ny > p.y)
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
	std::vector<float3> all;
	all.reserve(corners.size() * 3);
	auto sorted = corners;
	std::sort(sorted.begin(), sorted.end(), [](const auto& a, const auto& b) {
		const auto tie = [](const std::array<float3, 3>& t) {
			return std::tie(t[0].x, t[0].y, t[0].z, t[1].x, t[1].y, t[1].z, t[2].x, t[2].y, t[2].z);
		};
		return tie(a) < tie(b);
	});
	for (const auto& triangle: sorted)
		all.insert(all.end(), triangle.begin(), triangle.end());
	return all;
}
