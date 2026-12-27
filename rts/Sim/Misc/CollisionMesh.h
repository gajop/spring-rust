/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef COLLISION_MESH_H
#define COLLISION_MESH_H

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "System/float3.h"

/**
 * A triangle mesh in a model's own space, tested by segment through a bounding-volume
 * hierarchy. Attached to a collision volume, it refines that volume: the volume stays the
 * broad phase (bounding sphere, then its box early-out), and only a segment that reaches the
 * volume is tested against the triangles, so most projectiles never pay for the mesh.
 *
 * One mesh is loaded per file and shared by every object that names it.
 *
 * File format (little-endian): "RCOLMSH1", uint32 vertexCount, uint32 triangleCount,
 * float32[3 * vertexCount] positions in model space, uint32[3 * triangleCount] indices.
 */
class CollisionMesh {
public:
	struct Hit {
		float t = 0.0f;   ///< fraction along the segment, 0 at its start and 1 at its end
		float3 pos;       ///< in model space
		float3 normal;    ///< in model space, facing the segment's start
	};

	/// `closed`: the surface is, and is tested as one (Intersect, Contains); that takes more memory.
	static const CollisionMesh* Load(const std::string& path, bool closed = false);
	/// Releases meshes after the match's objects and definitions are destroyed.
	static void ClearCache();
	/// Builds from vertices and indices; empty if the input holds no triangles.
	static CollisionMesh Build(const std::vector<float3>& vertices, const std::vector<uint32_t>& indices, bool closed = true);

	/// The first triangle the segment p0 -> p1 crosses, in model space. Of a `closed` surface no
	/// rounding opens a gap between two that share a side; that takes longer.
	bool Intersect(const float3& p0, const float3& p1, Hit* hit, bool closed = false) const;
	/// Whether a point of model space lies within it; right on the surface it can say either. Only a
	/// closed surface has an inside: every triangle's corners must run the same way round as seen
	/// from outside.
	bool Contains(const float3& point) const;

	size_t NumTriangles() const { return triangles.size(); }
	size_t NumNodes() const { return nodes.size(); }
	const float3& GetMins() const { return mins; }
	const float3& GetMaxs() const { return maxs; }
	const std::string& GetPath() const { return path; }
	/// The corners of every triangle, in an order that does not depend on how the tree was cut.
	std::vector<float3> GetCorners() const;

	/// Segment tests since start, for statistics.
	static uint64_t GetNumTests();

private:
	struct Triangle { float3 v0, e1, e2; };
	struct Node {
		float3 mins;
		float3 maxs;
		uint32_t first = 0; ///< first triangle (leaf) or right child (inner)
		uint32_t count = 0; ///< triangles in a leaf, 0 for an inner node
	};

	/// By how much the nodes' boxes can fall short of the corners in them.
	float BoxGap() const;
	void BuildNode(uint32_t node, uint32_t first, uint32_t count, std::vector<float3>& centres);

	std::vector<Triangle> triangles;
	std::vector<std::array<float3, 3>> corners; // the same, to the bit as they came; none if not built as closed
	std::vector<Node> nodes;
	float3 mins;
	float3 maxs;
	std::string path;
};

#endif
