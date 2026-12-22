/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SolidCover.h"

#include <algorithm>

#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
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
}

void CSolidCover::Clear()
{
	rocks.clear();
	tree.Build({});
	slices.clear();
	++wanted;
}

size_t CSolidCover::SliceBytes() const
{
	size_t bytes = 0;
	for (const auto& entry: slices)
		bytes += entry.second.ReservedBytes();
	return bytes;
}

CSolidCover::Rock CSolidCover::Describe(const CFeature* feature) const
{
	const CollisionVolume& volume = feature->collisionVolume;
	const FeatureDef& def = *feature->def;
	const CMatrix44f& transform = feature->GetTransformMatrixRef(true);

	Rock rock;
	rock.feature = feature;
	rock.toModel = transform.InvertAffine();
	// The volume's sphere holds every hit, except in a piece tree, which can reach anywhere.
	rock.low = float3(-EVERYWHERE, -EVERYWHERE, -EVERYWHERE);
	rock.high = -rock.low;
	if (!volume.DefaultToPieceTree()) {
		const float3 center = volume.GetWorldSpacePos(feature);
		const float radius = volume.GetBoundingRadius();
		rock.low = center - float3(radius, radius, radius);
		rock.high = center + float3(radius, radius, radius);
	}
	rock.core = transform.Mul(def.opticalCoreCenter);
	rock.coreRadius = def.opticalCoreRadius;
	rock.mesh = volume.DefaultToPieceTree() ? nullptr : volume.GetMesh();
	rock.slices = nullptr;
	const auto it = slices.find(def.id);
	if (it != slices.end() && it->second.source == rock.mesh)
		rock.slices = &it->second;
	return rock;
}

void CSolidCover::Refresh()
{
	if (Arranged())
		return;

	RECOIL_DETAILED_TRACY_ZONE;
	const auto& marked = featureHandler.GetLosOccluders();
	std::vector<BoundsTree::Box> boxes;
	boxes.reserve(marked.size());
	rocks.clear();
	for (const CFeature* feature: marked) {
		const FeatureDef& def = *feature->def;
		const CollisionVolume& volume = feature->collisionVolume;
		if (def.opticalCoreRadius > 0.5f && volume.GetMesh() != nullptr)
			slices.try_emplace(def.id, *volume.GetMesh(), def.opticalCoreCenter, def.opticalCoreRadius);

		rocks.push_back(Describe(feature));
		boxes.push_back({rocks.back().low, rocks.back().high, unsigned(rocks.size() - 1)});
	}
	tree.Build(std::move(boxes));
	arranged = wanted;
}

bool CSolidCover::Rock::Meshed() const
{
	return mesh != nullptr && !feature->collisionVolume.IgnoreHits() && !feature->IsInVoid();
}

bool CSolidCover::Rock::SurelyBlocks(const float3& worldTarget, const float3& eye) const
{
	if (!Meshed())
		return false;
	if (coreRadius > 0.0f) {
		const float3 segment = eye - worldTarget;
		const float3 offset = core - worldTarget;
		const float t = std::clamp(offset.dot(segment) / segment.SqLength(), 0.0f, 1.0f);
		if ((offset - segment * t).SqLength() < coreRadius * coreRadius)
			return true;
	}
	return slices != nullptr && slices->Blocks(target, toModel.Mul(eye), ZeroVector);
}

bool CSolidCover::Rock::Blocks(const float3& worldTarget, const float3& eye) const
{
	if (Meshed()) {
		const float3 end = toModel.Mul(eye);
		if (!SightSweep(target, end, end).Touches(mesh->GetMins(), mesh->GetMaxs()))
			return false;
	}
	return RockBlocks(feature, eye, worldTarget, false);
}

bool CSolidCover::RockBlocks(const CFeature* feature, const float3& from, const float3& to, bool weapon)
{
	if (weapon && !feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_QUADMAPRAYS))
		return false;

	const float3 segment = to - from;
	const float lengthSquared = segment.SqLength();
	const CollisionVolume& volume = feature->collisionVolume;
	const FeatureDef& def = *feature->def;
	const CMatrix44f& transform = feature->GetTransformMatrixRef(true);
	if (!weapon && def.opticalCoreRadius > 0.0f && volume.GetMesh() != nullptr &&
	    !volume.IgnoreHits() && !volume.DefaultToPieceTree() && !feature->IsInVoid()) {
		// A hit inside a certified solid core is enough. The edges still use the mesh.
		const float3 offset = transform.Mul(def.opticalCoreCenter) - from;
		const float t = std::clamp(offset.dot(segment) / lengthSquared, 0.0f, 1.0f);
		if ((offset - segment * t).SqLength() < def.opticalCoreRadius * def.opticalCoreRadius)
			return true;
	}
	if (!volume.DefaultToPieceTree()) {
		const float3 offset = volume.GetWorldSpacePos(feature) - from;
		const float t = std::clamp(offset.dot(segment) / lengthSquared, 0.0f, 1.0f);
		if ((offset - segment * t).SqLength() > volume.GetBoundingRadiusSq())
			return false;
	}
	return CCollisionHandler::DetectHit(feature, transform, from, to, nullptr, true);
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
		[&](unsigned i) { return RockBlocks(rocks[i].feature, from, to, weapon); });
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
		}, [&](unsigned i) { return WithinReach(rocks[i].feature, pos, distance); });
}

void CSolidCover::Gather(const float3& target, const float3& low, const float3& high, std::vector<Rock>& found) const
{
	if (!Arranged()) {
		for (const CFeature* feature: featureHandler.GetLosOccluders()) {
			found.push_back(Describe(feature));
			found.back().target = found.back().toModel.Mul(target);
		}
		return;
	}
	const SightSweep sweep(target, low, high);
	tree.Find([&](const float3& a, const float3& b) { return sweep.Touches(a, b); },
		[&](unsigned i) {
			found.push_back(rocks[i]);
			found.back().target = rocks[i].toModel.Mul(target);
			return false;
		});
}
