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

bool WithinReach(const CFeature* feature, const float3& pos, float distance)
{
	const CollisionVolume& volume = feature->collisionVolume;
	if (volume.DefaultToPieceTree())
		return true;

	const float reach = distance + volume.GetBoundingRadius();
	return pos.SqDistance2D(volume.GetWorldSpacePos(feature)) <= reach * reach;
}

bool RockBlocks(const CFeature* feature, const float3& from, const float3& to, bool weapon)
{
	if (weapon && !feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_QUADMAPRAYS))
		return false;

	const float3 segment = to - from;
	const float lengthSquared = segment.SqLength();
	const CollisionVolume& volume = feature->collisionVolume;
	const CMatrix44f& transform = feature->GetTransformMatrixRef(true);
	if (!volume.DefaultToPieceTree()) {
		const float3 offset = volume.GetWorldSpacePos(feature) - from;
		const float t = std::clamp(offset.dot(segment) / lengthSquared, 0.0f, 1.0f);
		if ((offset - segment * t).SqLength() > volume.GetBoundingRadiusSq())
			return false;
	}
	return CCollisionHandler::DetectHit(feature, transform, from, to, nullptr, true);
}

// Whether no point within `reach` of the origin went far enough to show on a sight map. A solid
// that drifts is then outlined again now and then, not every frame.
bool StaysPut(const CMatrix44f& before, const CMatrix44f& now, float reach)
{
	float way = (now.GetPos() - before.GetPos()).Length();
	way += reach * ((now.GetX() - before.GetX()).Length() + (now.GetY() - before.GetY()).Length() + (now.GetZ() - before.GetZ()).Length());
	return way < 16.0f;
}

// The triangles of a plain volume, in model space.
std::vector<float3> SurfaceCorners(const CollisionVolume& volume)
{
	const float3& half = volume.GetHScales();
	const int type = volume.GetVolumeType();
	constexpr int STEPS = 12;
	const auto point = [&](int i, int j) {
		const float up = math::PI * i / STEPS;
		const float round = math::PI * (j % (2 * STEPS)) / STEPS;
		float3 p(math::sin(up) * math::cos(round), math::cos(up), math::sin(up) * math::sin(round));
		if (type == CollisionVolume::COLVOL_TYPE_BOX) {
			p /= std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)});
		} else if (type == CollisionVolume::COLVOL_TYPE_CYLINDER) {
			const int axis = volume.GetPrimaryAxis();
			float3 across = p;
			across[axis] = 0.0f;
			p /= std::max(std::abs(p[axis]), across.Length());
		}
		return p * half + volume.GetOffsets();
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
	for (const CFeature* feature: featureHandler.GetLosOccluders()) {
		// The volume's sphere holds every hit, except in a piece tree, which can reach anywhere.
		float3 low(-EVERYWHERE, -EVERYWHERE, -EVERYWHERE);
		float3 high = -low;
		const CollisionVolume& volume = feature->collisionVolume;
		if (!volume.DefaultToPieceTree()) {
			const float3 center = volume.GetWorldSpacePos(feature);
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
	// Those two can change without a word.
	const auto& marked = featureHandler.GetLosOccluders();
	const size_t hiding = std::count_if(marked.begin(), marked.end(), hides);
	if (outlined == wanted && hiding == placed.size())
		return;

	RECOIL_DETAILED_TRACY_ZONE;
	outlined = wanted;
	std::vector<SightShade::Solid> before = std::move(solids);
	const std::vector<Placed> stood = std::move(placed);
	std::vector<bool> stays(before.size(), false);
	std::vector<BoundsTree::Box> changes;
	solids.clear();
	placed.clear();
	size_t next = 0; // both lists keep their order, apart from what came or went
	for (const CFeature* feature: marked) {
		if (!hides(feature))
			continue;

		const CollisionVolume& volume = feature->collisionVolume;
		const CMatrix44f& transform = feature->GetTransformMatrixRef(true);
		const CollisionMesh* mesh = volume.GetMesh();
		const auto same = [&](const Placed& p) { return p.feature == feature->id; };
		auto old = std::find_if(stood.begin() + next, stood.end(), same);
		if (old == stood.end())
			old = std::find_if(stood.begin(), stood.begin() + next, same);
		if (old != stood.end())
			next = old - stood.begin() + 1;
		// A plain volume can change its size in place.
		if (mesh != nullptr && old != stood.end() && old->mesh == mesh && StaysPut(old->transform, transform, volume.GetBoundingRadius() + volume.GetOffsets().Length())) {
			stays[old - stood.begin()] = true;
			solids.push_back(std::move(before[old - stood.begin()]));
			placed.push_back(*old);
			continue;
		}

		// Finer than this would not show on a sight map; small solids keep their shape.
		const float detail = std::clamp(volume.GetBoundingRadius() / 16.0f, 1.0f, 128.0f);
		const ShadeOutline* outline;
		if (mesh == nullptr) {
			outline = &(plain[feature->id] = ShadeOutline::Build(SurfaceCorners(volume), detail));
		} else {
			auto it = outlines.find(mesh);
			if (it == outlines.end())
				it = outlines.emplace(mesh, ShadeOutline::Build(mesh->GetCorners(), detail)).first;
			outline = &it->second;
		}
		SightShade::Solid& solid = solids.emplace_back();
		solid.Place(transform, outline);
		placed.push_back({feature->id, mesh, transform});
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

bool CSolidCover::Blocks(const float3& from, const float3& to, bool weapon) const
{
	if ((to - from).SqLength() == 0.0f)
		return false;

	if (!Arranged()) {
		const auto& marked = featureHandler.GetLosOccluders();
		return std::any_of(marked.begin(), marked.end(), [&](const CFeature* f) { return RockBlocks(f, from, to, weapon); });
	}
	const SightSweep line(from, to, to);
	return tree.Find([&](const float3& low, const float3& high) { return line.Touches(low, high); },
		[&](unsigned i) { return RockBlocks(rocks[i], from, to, weapon); });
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
