/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SolidCover.h"

#include <algorithm>

#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/CollisionHandler.h"
#include "Sim/Misc/CollisionMesh.h"
#include "Sim/Misc/CollisionVolume.h"
#include "System/Misc/TracyDefs.h"

CSolidCover solidCover;

namespace {
constexpr float EVERYWHERE = 1e9f;

// The middle of the volume, by the same matrix the exact tests use.
float3 Middle(const CFeature* feature)
{
	return feature->GetTransformMatrixRef(true).Mul(feature->relMidPos + feature->collisionVolume.GetOffsets());
}

bool WithinReach(const CFeature* feature, const float3& pos, float distance)
{
	const CollisionVolume& volume = feature->collisionVolume;
	if (volume.DefaultToPieceTree())
		return true;

	const float reach = distance + volume.GetBoundingRadius();
	return pos.SqDistance2D(Middle(feature)) <= reach * reach;
}

bool Crosses(const CFeature* feature, const float3& from, const float3& to, CollisionQuery* hit = nullptr)
{
	const float3 segment = to - from;
	const float lengthSquared = segment.SqLength();
	if (lengthSquared == 0.0f)
		return false;
	const CollisionVolume& volume = feature->collisionVolume;
	if (!volume.DefaultToPieceTree()) {
		const float3 offset = Middle(feature) - from;
		const float t = std::clamp(offset.dot(segment) / lengthSquared, 0.0f, 1.0f);
		if ((offset - segment * t).SqLength() > volume.GetBoundingRadiusSq())
			return false;
	}
	return CCollisionHandler::DetectHit(feature, feature->GetTransformMatrixRef(true), from, to, hit, true);
}

// A plain volume counts a line that starts inside it as crossing; a mesh is only its surface.
bool Holds(const CFeature* feature, const float3& pos)
{
	const CollisionVolume& volume = feature->collisionVolume;
	const CollisionMesh* mesh = volume.GetMesh();
	return mesh != nullptr && !volume.IgnoreHits() && !volume.DefaultToPieceTree() && !feature->IsInVoid()
		&& mesh->Contains(feature->GetTransformMatrixRef(true).InvertAffine().Mul(pos));
}

bool Meets(const CFeature* feature, unsigned bit)
{
	return bit == 0 || feature->HasCollidableStateBit(bit);
}

void KeepNearest(CSolidCover::Hit& nearest, CFeature* feature, const float3& from, const float3& to)
{
	CSolidCover::Hit hit = {feature, from, true, 0.0f};
	if (!Holds(feature, from)) {
		CollisionQuery query;
		if (!Crosses(feature, from, to, &query))
			return;
		if (!query.InsideHit())
			hit = {feature, query.GetHitPos(), false, from.SqDistance(query.GetHitPos())};
	}
	// Ties go by id: the order they come in differs with how they are arranged.
	if (nearest.feature == nullptr || hit.distance < nearest.distance || (hit.distance == nearest.distance && feature->id < nearest.feature->id))
		nearest = hit;
}

// Where something stands and how it is turned, to steps too small to show on a sight map: one that
// drifts is outlined again now and then, not every frame. It depends on nothing but `now`.
CMatrix44f Stepped(const CMatrix44f& now, float reach)
{
	constexpr float STEP = 8.0f;
	const float turns = std::ceil(std::max(reach, STEP) / STEP);
	CMatrix44f stepped;
	for (int i = 0; i < 16; ++i) {
		const float parts = (i < 12) ? turns : 1.0f / STEP;
		stepped.m[i] = (i % 4 == 3) ? now.m[i] : std::floor(now.m[i] * parts + 0.5f) / parts;
	}
	return stepped;
}

// The triangles of a plain volume, in model space.
std::vector<float3> SurfaceCorners(const float3& half, const float3& offset, int type, int axis)
{
	constexpr int STEPS = 12;
	const auto point = [&](int i, int j) {
		const float up = math::PI * i / STEPS;
		const float round = math::PI * (j % (2 * STEPS)) / STEPS;
		float3 p(math::sin(up) * math::cos(round), math::cos(up), math::sin(up) * math::sin(round));
		if (type == CollisionVolume::COLVOL_TYPE_BOX) {
			p /= std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)});
		} else if (type == CollisionVolume::COLVOL_TYPE_CYLINDER) {
			float3 across = p;
			across[axis] = 0.0f;
			p /= std::max(std::abs(p[axis]), across.Length());
		}
		return p * half + offset;
	};
	std::vector<float3> corners;
	for (int i = 0; i < STEPS; ++i) {
		for (int j = 0; j < 2 * STEPS; ++j) {
			for (const float3& p: {point(i, j), point(i, j + 1), point(i + 1, j), point(i + 1, j), point(i, j + 1), point(i + 1, j + 1)})
				corners.push_back(p);
		}
	}
	return corners;
}
}

void CSolidCover::Clear()
{
	rocks.clear();
	tree.Build({});
	solids.clear();
	placed.clear();
	moved.clear();
	outlines.clear();
	plain.clear();
	++version;
	++wanted;
}

void CSolidCover::Refresh()
{
	if (Arranged())
		return;

	RECOIL_DETAILED_TRACY_ZONE;
	std::vector<BoundsTree::Box> boxes;
	rocks.clear();
	for (CFeature* feature: featureHandler.GetLosOccluders()) {
		// The volume's sphere holds every hit, except in a piece tree, which can reach anywhere.
		float3 low(-EVERYWHERE, -EVERYWHERE, -EVERYWHERE);
		float3 high = -low;
		const CollisionVolume& volume = feature->collisionVolume;
		if (!volume.DefaultToPieceTree()) {
			const float3 center = Middle(feature);
			const float radius = volume.GetBoundingRadius();
			low = center - float3(radius, radius, radius);
			high = center + float3(radius, radius, radius);
		}
		boxes.push_back({low, high, unsigned(rocks.size())});
		rocks.push_back(feature);
	}
	tree.Build(std::move(boxes));
	arranged = wanted;
}

void CSolidCover::RefreshOutlines()
{
	const auto hides = [](const CFeature* feature) {
		return !feature->collisionVolume.IgnoreHits() && !feature->IsInVoid();
	};
	const auto& marked = featureHandler.GetLosOccluders();
	if (outlined == wanted) {
		// Those two can change without a word.
		size_t next = 0;
		const bool same = std::all_of(marked.begin(), marked.end(), [&](const CFeature* feature) {
			return !hides(feature) || (next < placed.size() && placed[next++].feature == feature->id);
		});
		if (same && next == placed.size())
			return;
	}

	RECOIL_DETAILED_TRACY_ZONE;
	outlined = wanted;
	std::vector<SightShade::Solid> before = std::move(solids);
	const std::vector<Placed> former = std::move(placed);
	std::vector<bool> stays(before.size(), false);
	std::vector<BoundsTree::Box> changes;
	solids.clear();
	placed.clear();
	size_t next = 0; // both lists keep their order, apart from what came or went
	for (const CFeature* feature: marked) {
		if (!hides(feature))
			continue;

		const CollisionVolume& volume = feature->collisionVolume;
		const CollisionMesh* mesh = volume.GetMesh();
		Shape shape = {};
		float reach;
		if (mesh != nullptr) {
			reach = float3::max(float3::fabs(mesh->GetMins()), float3::fabs(mesh->GetMaxs())).Length();
		} else {
			shape = {volume.GetHScales(), volume.GetOffsets() + feature->relMidPos, volume.GetVolumeType(), volume.GetPrimaryAxis()};
			reach = shape.half.Length() + shape.offset.Length();
		}
		const Placed place = {feature->id, mesh, shape, Stepped(feature->GetTransformMatrixRef(true), reach)};

		const auto same = [&](const Placed& p) { return p.feature == feature->id; };
		auto old = std::find_if(former.begin() + next, former.end(), same);
		if (old == former.end())
			old = std::find_if(former.begin(), former.begin() + next, same);
		const bool found = (old != former.end());
		if (found)
			next = old - former.begin() + 1;
		const bool sameShape = found && old->mesh == mesh && old->shape == shape;
		placed.push_back(place);
		if (sameShape && std::equal(old->transform.m, old->transform.m + 16, place.transform.m)) {
			stays[old - former.begin()] = true;
			solids.push_back(std::move(before[old - former.begin()]));
			continue;
		}

		const ShadeOutline* outline;
		if (mesh != nullptr) {
			auto it = outlines.find(mesh);
			if (it == outlines.end())
				it = outlines.emplace(mesh, ShadeOutline::Fit(mesh->GetCorners())).first;
			outline = &it->second;
		} else {
			auto it = plain.find(feature->id);
			if (it == plain.end() || !sameShape)
				it = plain.insert_or_assign(feature->id, ShadeOutline::Fit(SurfaceCorners(shape.half, shape.offset, shape.type, shape.axis))).first;
			outline = &it->second;
		}
		SightShade::Solid& solid = solids.emplace_back();
		solid.Place(place.transform, outline);
		changes.push_back({solid.low, solid.high, 0});
	}
	for (size_t i = 0; i < before.size(); ++i) {
		if (!stays[i])
			changes.push_back({before[i].low, before[i].high, 0});
	}
	if (changes.empty())
		return;
	moved = std::move(changes);
	++version;
}

// Visits the rocks near a line, with their place among them all, until `visit` returns true.
template<typename Visit>
bool CSolidCover::Find(const float3& from, const float3& to, float margin, const Visit& visit) const
{
	if (!Arranged()) {
		const auto& marked = featureHandler.GetLosOccluders();
		for (size_t i = 0; i < marked.size(); ++i) {
			if (visit(marked[i], i))
				return true;
		}
		return false;
	}
	const SightSweep line(from, to, to);
	const float3 wider(margin, margin, margin);
	return tree.Find([&](const float3& low, const float3& high) { return line.Touches(low - wider, high + wider); },
		[&](unsigned i) { return visit(rocks[i], i); });
}

bool CSolidCover::Blocks(const float3& from, const float3& to, unsigned bit) const
{
	if ((to - from).SqLength() == 0.0f)
		return false;

	return Find(from, to, 0.0f, [&](const CFeature* feature, size_t) {
		return Meets(feature, bit) && (Crosses(feature, from, to) || (bit != 0 && Holds(feature, from)));
	});
}

bool CSolidCover::Blocks(const std::vector<float3>& path, unsigned bit) const
{
	if (path.size() < 2)
		return false;

	float3 low = path[0];
	float3 high = path[0];
	for (const float3& pos: path) {
		low = float3::min(low, pos);
		high = float3::max(high, pos);
	}
	const auto blocks = [&](const CFeature* feature) {
		if (!Meets(feature, bit))
			return false;
		for (size_t i = 1; i < path.size(); ++i) {
			if (Crosses(feature, path[i - 1], path[i]))
				return true;
		}
		return bit != 0 && Holds(feature, path[0]);
	};
	if (!Arranged()) {
		const auto& marked = featureHandler.GetLosOccluders();
		return std::any_of(marked.begin(), marked.end(), blocks);
	}
	return tree.Find([&](const float3& from, const float3& to) {
			constexpr float MARGIN = SightSweep::MARGIN;
			return from.x <= high.x + MARGIN && to.x >= low.x - MARGIN && from.y <= high.y + MARGIN && to.y >= low.y - MARGIN
				&& from.z <= high.z + MARGIN && to.z >= low.z - MARGIN;
		}, [&](unsigned i) { return blocks(rocks[i]); });
}

CSolidCover::Hit CSolidCover::FirstHit(const float3& from, const float3& to, unsigned bit) const
{
	Hit nearest;
	Find(from, to, 0.0f, [&](CFeature* feature, size_t) {
		if (Meets(feature, bit))
			KeepNearest(nearest, feature, from, to);
		return false;
	});
	return nearest;
}

void CSolidCover::StartStep()
{
	stride = 0.0f;
	const auto& marked = featureHandler.GetLosOccluders();
	stood.resize(marked.size());
	for (size_t i = 0; i < marked.size(); ++i)
		stood[i] = {marked[i]->id, marked[i]->GetTransformMatrixRef(true)};
}

void CSolidCover::EndStep()
{
	Refresh();
	stride = 0.0f;
	carries.resize(rocks.size());
	size_t next = 0; // both lists keep their order, apart from what came or went
	for (size_t i = 0; i < rocks.size(); ++i) {
		const CFeature* rock = rocks[i];
		const CMatrix44f& now = rock->GetTransformMatrixRef(true);
		carries[i] = CMatrix44f();
		const auto same = [&](const Stood& s) { return s.feature == rock->id; };
		auto then = std::find_if(stood.begin() + next, stood.end(), same);
		if (then == stood.end())
			then = std::find_if(stood.begin(), stood.begin() + next, same);
		if (then == stood.end())
			continue;
		next = then - stood.begin() + 1;
		if (std::equal(now.m, now.m + 16, then->transform.m))
			continue;

		const float reach = (rock->relMidPos + rock->collisionVolume.GetOffsets()).Length() + rock->collisionVolume.GetBoundingRadius();
		float came = 0.0f;
		for (int column = 0; column < 4; ++column) {
			const float* a = &now.m[column * 4];
			const float* b = &then->transform.m[column * 4];
			came += float3(a[0] - b[0], a[1] - b[1], a[2] - b[2]).Length() * (column < 3 ? reach : 1.0f);
		}
		// Farther than its own size it did not move there, it was put there.
		if (came > reach)
			continue;
		carries[i] = now * then->transform.InvertAffine();
		stride = std::max(stride, came);
	}
}

CSolidCover::Hit CSolidCover::FirstHitInStep(const float3& from, const float3& to, unsigned bit) const
{
	// Something was made or moved since EndStep: that is a matter for the next step.
	if (!Arranged())
		return FirstHit(from, to, bit);

	Hit nearest;
	Find(from, to, stride, [&](CFeature* feature, size_t i) {
		if (Meets(feature, bit))
			KeepNearest(nearest, feature, stride > 0.0f ? carries[i].Mul(from) : from, to);
		return false;
	});
	return nearest;
}

bool CSolidCover::Near(const float3& pos, float distance) const
{
	if (!Arranged()) {
		const auto& marked = featureHandler.GetLosOccluders();
		return std::any_of(marked.begin(), marked.end(), [&](const CFeature* f) { return WithinReach(f, pos, distance); });
	}
	const float reach = distance + SightSweep::MARGIN;
	return tree.Find([&](const float3& low, const float3& high) {
			return low.x <= pos.x + reach && high.x >= pos.x - reach && low.z <= pos.z + reach && high.z >= pos.z - reach;
		}, [&](unsigned i) { return WithinReach(rocks[i], pos, distance); });
}
