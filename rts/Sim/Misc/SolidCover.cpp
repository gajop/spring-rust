/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SolidCover.h"

#include <algorithm>
#include <cmath>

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

// A box that holds every hit: the volume's sphere does, except for a piece tree, which can reach anywhere.
std::pair<float3, float3> RoomFor(const CFeature* feature, float slack)
{
	const CollisionVolume& volume = feature->collisionVolume;
	if (volume.DefaultToPieceTree())
		return {float3(-EVERYWHERE, -EVERYWHERE, -EVERYWHERE), float3(EVERYWHERE, EVERYWHERE, EVERYWHERE)};
	const float3 center = Middle(feature);
	const float reach = volume.GetBoundingRadius() + slack;
	return {center - float3(reach, reach, reach), center + float3(reach, reach, reach)};
}

// The mesh itself, where a feature has one: past the volume round it, which can only be larger.
bool Crosses(const CFeature* feature, const float3& from, const float3& to, CSolidCover::Hit* hit = nullptr)
{
	const float3 segment = to - from;
	const float lengthSquared = segment.SqLength();
	if (lengthSquared == 0.0f)
		return false;
	const CollisionVolume& volume = feature->collisionVolume;
	const CMatrix44f& transform = feature->GetTransformMatrixRef(true);
	if (!volume.DefaultToPieceTree()) {
		const float3 offset = Middle(feature) - from;
		const float t = std::clamp(offset.dot(segment) / lengthSquared, 0.0f, 1.0f);
		const float reach = volume.GetBoundingRadius() + SightSweep::MARGIN; // the exact tests decide
		if ((offset - segment * t).SqLength() > reach * reach)
			return false;
		if (volume.GetMesh() != nullptr) {
			if (volume.IgnoreHits() || feature->IsInVoid())
				return false;
			const CMatrix44f toModel = transform.InvertAffine();
			CollisionMesh::Hit met;
			if (!volume.GetMesh()->Intersect(toModel.Mul(from), toModel.Mul(to), hit != nullptr ? &met : nullptr, true))
				return false;
			if (hit != nullptr) {
				hit->inside = (met.t == 0.0f); // right on it
				hit->pos = hit->inside ? from : from + segment * met.t;
			}
			return true;
		}
	}
	CollisionQuery query;
	if (!CCollisionHandler::DetectHit(feature, transform, from, to, &query, true))
		return false;
	// Where the line would enter can be behind its start. It starts right on the side it leaves by
	// then, or is past the volume altogether.
	const auto behind = [&](const float3& pos) { return (pos - from).dot(segment) < 0.0f; };
	const bool leaves = !query.InsideHit() && behind(query.GetHitPos());
	if (leaves && (!query.AllHit() || behind(query.GetEgressPos())))
		return false;
	if (hit != nullptr) {
		hit->inside = query.InsideHit();
		hit->pos = (hit->inside || leaves) ? from : query.GetHitPos();
		hit->piece = query.GetHitPiece();
	}
	return true;
}

// A plain volume counts a line that starts inside it as crossing; a mesh is only its surface.
bool Holds(const CFeature* feature, const float3& pos)
{
	const CollisionVolume& volume = feature->collisionVolume;
	const CollisionMesh* mesh = volume.GetMesh();
	return mesh != nullptr && !volume.IgnoreHits() && !volume.DefaultToPieceTree() && !feature->IsInVoid()
		&& mesh->Contains(feature->GetTransformMatrixRef(true).InvertAffine().Mul(pos));
}

// What only stops shots hides nothing, nor does what no ray finds.
bool Hides(const CFeature* feature)
{
	return feature->def->occludesLos && feature->HasCollidableStateBit(CSolidObject::CSTATE_BIT_QUADMAPRAYS);
}

bool Meets(const CFeature* feature, unsigned bit)
{
	return bit == 0 ? Hides(feature) : feature->HasCollidableStateBit(bit);
}

void KeepNearest(CSolidCover::Hit& nearest, CFeature* feature, const float3& from, const float3& to)
{
	CSolidCover::Hit hit = {feature, from, true, 0.0f};
	if (!Holds(feature, from)) {
		hit.inside = false;
		if (!Crosses(feature, from, to, &hit))
			return;
		hit.distance = from.SqDistance(hit.pos);
		hit.inside |= (hit.distance == 0.0f);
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
	rooms.clear();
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
	const auto& marked = featureHandler.GetSolidCover();
	arranged = wanted;
	// One that drifts stays in its room for many frames.
	if (rocks == marked && std::equal(rocks.begin(), rocks.end(), rooms.begin(), rooms.end(), [](const CFeature* feature, const Room& room) {
		const auto [low, high] = RoomFor(feature, 0.0f);
		return low.x >= room.first.x && low.y >= room.first.y && low.z >= room.first.z
			&& high.x <= room.second.x && high.y <= room.second.y && high.z <= room.second.z;
	}))
		return;

	constexpr float SLACK = 32.0f;
	std::vector<BoundsTree::Box> boxes;
	boxes.reserve(marked.size());
	rooms.clear();
	rocks = marked;
	for (const CFeature* feature: rocks) {
		const auto& [low, high] = rooms.emplace_back(RoomFor(feature, SLACK));
		boxes.push_back({low, high, unsigned(boxes.size())});
	}
	tree.Build(std::move(boxes));
}

void CSolidCover::RefreshOutlines()
{
	const auto hides = [](const CFeature* feature) {
		return Hides(feature) && !feature->collisionVolume.IgnoreHits() && !feature->IsInVoid();
	};
	const auto placeOf = [](const CFeature* feature) {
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
		return Placed{feature->id, mesh, shape, Stepped(feature->GetTransformMatrixRef(true), reach)};
	};
	// Whether they hide can change without a word, and most of what does move hides nothing.
	const auto& marked = featureHandler.GetLosOccluders();
	const bool asked = (outlined != wanted);
	size_t kept = 0;
	const bool same = std::all_of(marked.begin(), marked.end(), [&](const CFeature* feature) {
		if (!hides(feature))
			return true;
		if (kept == placed.size())
			return false;
		const Placed& old = placed[kept++];
		return asked ? old == placeOf(feature) : old.feature == feature->id;
	});
	outlined = wanted;
	if (same && kept == placed.size())
		return;

	RECOIL_DETAILED_TRACY_ZONE;
	std::vector<SightShade::Solid> before = std::move(solids);
	const std::vector<Placed> former = std::move(placed);
	std::vector<bool> stays(before.size(), false);
	std::vector<BoundsTree::Box> changes;
	solids.clear();
	solids.reserve(marked.size());
	placed.clear();
	placed.reserve(marked.size());
	size_t next = 0; // both lists keep their order, apart from what came or went
	for (const CFeature* feature: marked) {
		if (!hides(feature))
			continue;

		const Placed place = placeOf(feature);
		const auto& [id, mesh, shape, transform] = place;

		const auto itself = [&](const Placed& p) { return p.feature == feature->id; };
		auto old = std::find_if(former.begin() + next, former.end(), itself);
		if (old == former.end())
			old = std::find_if(former.begin(), former.end(), itself);
		const bool found = (old != former.end());
		if (found)
			next = old - former.begin() + 1;
		const bool sameShape = found && old->mesh == mesh && old->shape == shape;
		placed.push_back(place);
		if (found && *old == place) {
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
			auto it = plain.find(id);
			if (it == plain.end() || !sameShape)
				it = plain.insert_or_assign(id, ShadeOutline::Fit(SurfaceCorners(shape.half, shape.offset, shape.type, shape.axis))).first;
			outline = &it->second;
		}
		SightShade::Solid& solid = solids.emplace_back();
		solid.Place(transform, outline);
		solid.serial = ++serials;
		changes.push_back({solid.low, solid.high, 0});
	}
	const auto isPlain = [](const Placed& p) { return p.mesh == nullptr; };
	if (plain.size() != size_t(std::count_if(placed.begin(), placed.end(), isPlain))) {
		std::erase_if(plain, [&](const auto& kept) {
			return std::none_of(placed.begin(), placed.end(), [&](const Placed& p) { return isPlain(p) && p.feature == kept.first; });
		});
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

// Visits the rocks near a line until `visit` returns true.
template<typename Visit>
bool CSolidCover::Find(const float3& from, const float3& to, const Visit& visit) const
{
	if (!Arranged()) {
		const auto& marked = featureHandler.GetSolidCover();
		return std::any_of(marked.begin(), marked.end(), visit);
	}
	const SightSweep line(from, to, to);
	return tree.Find([&](const float3& low, const float3& high) { return line.Touches(low, high); },
		[&](unsigned i) { return visit(rocks[i]); });
}

bool CSolidCover::Blocks(const float3& from, const float3& to, unsigned bit) const
{
	if ((to - from).SqLength() == 0.0f)
		return false;

	return Find(from, to, [&](const CFeature* feature) {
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
	// Most of a long flight is nowhere near a given rock.
	constexpr size_t PART = 16;
	thread_local std::vector<std::pair<float3, float3>> parts;
	parts.clear();
	for (size_t first = 0; first + 1 < path.size(); first += PART) {
		auto& [from, to] = parts.emplace_back(path[first], path[first]);
		for (size_t i = first + 1; i <= std::min(first + PART, path.size() - 1); ++i) {
			from = float3::min(from, path[i]);
			to = float3::max(to, path[i]);
		}
	}
	const auto blocks = [&](const CFeature* feature) {
		if (!Meets(feature, bit))
			return false;
		const bool anywhere = feature->collisionVolume.DefaultToPieceTree();
		const float3 center = Middle(feature);
		const float reach = feature->collisionVolume.GetBoundingRadius() + SightSweep::MARGIN;
		for (size_t part = 0; part < parts.size(); ++part) {
			const auto& [from, to] = parts[part];
			if (!anywhere && center.SqDistance(float3::max(from, float3::min(to, center))) > reach * reach)
				continue;
			for (size_t i = part * PART + 1; i <= std::min((part + 1) * PART, path.size() - 1); ++i) {
				if (Crosses(feature, path[i - 1], path[i]))
					return true;
			}
		}
		return bit != 0 && Holds(feature, path[0]);
	};
	if (!Arranged()) {
		const auto& marked = featureHandler.GetSolidCover();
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
	// Any step does to find what something that stands still is in; a short one, not to meet what is near it.
	constexpr float SHORT = 1.0f / 16.0f;
	const bool still = (to - from).SqLength() == 0.0f;
	const float3 end = still ? from + UpVector * SHORT : to;
	Find(from, end, [&](CFeature* feature) {
		if (Meets(feature, bit))
			KeepNearest(nearest, feature, from, end);
		return false;
	});
	return (still && !nearest.inside) ? Hit() : nearest;
}

float3 CSolidCover::Face(const float3& from, const float3& to, unsigned bit) const
{
	Hit nearest;
	Find(from, to, [&](CFeature* feature) {
		Hit back;
		// A plain volume says so of a line that starts in it.
		if (Meets(feature, bit) && (Holds(feature, to) || (Crosses(feature, to, from, &back) && back.inside)))
			KeepNearest(nearest, feature, from, to);
		return false;
	});
	if (nearest.feature == nullptr || nearest.inside)
		return to;
	constexpr float SHORT = 1.0f;
	return from + (to - from) * (std::max(0.0f, std::sqrt(nearest.distance) - SHORT) / from.distance(to));
}

bool CSolidCover::Beside(const float3& pos) const
{
	return std::any_of(solids.begin(), solids.end(), [&](const SightShade::Solid& solid) {
		return pos.x >= solid.low.x && pos.x <= solid.high.x && pos.y >= solid.low.y && pos.y <= solid.high.y && pos.z >= solid.low.z && pos.z <= solid.high.z;
	});
}

bool CSolidCover::Near(const float3& pos, float distance) const
{
	if (!Arranged()) {
		const auto& marked = featureHandler.GetSolidCover();
		return std::any_of(marked.begin(), marked.end(), [&](const CFeature* f) { return WithinReach(f, pos, distance); });
	}
	const float reach = distance + SightSweep::MARGIN;
	return tree.Find([&](const float3& low, const float3& high) {
			return low.x <= pos.x + reach && high.x >= pos.x - reach && low.z <= pos.z + reach && high.z >= pos.z - reach;
		}, [&](unsigned i) { return WithinReach(rocks[i], pos, distance); });
}
