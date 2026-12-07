/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

#include "System/float3.h"

class CProjectile;
struct S3DModel;
struct ProjectileDrawRecord;

// How the renderer draws one projectile class from its captured payload. A class
// without these is drawn from a copy of the whole object.
struct ProjectileDrawOps {
	// Alpha-pass geometry; the same function the class's Draw() runs.
	void (*draw)(const void* payload, const float3& drawPos, int frame);
	// Minimap line or point.
	void (*minimap)(const ProjectileDrawRecord& record, const void* payload);
};

// The part of a projectile the renderer's culling, sorting, model and minimap
// passes read, written by the simulation when it captures a render snapshot.
struct ProjectileDrawRecord {
	enum Flag : uint16_t {
		Synced        = 1 << 0,
		Weapon        = 1 << 1,
		Piece         = 1 << 2,
		LuaDraw       = 1 << 3,
		CastShadow    = 1 << 4,
		DrawSorted    = 1 << 5,
		MtDrawSafe    = 1 << 6,
		AlwaysVisible = 1 << 7,
		UseAirLos     = 1 << 8,
		// the model sits ahead of the position by 0.9 radius along dir (missiles)
		OffsetModel   = 1 << 9,
	};

	float3 prevPos; // where the tick started (preFrameTra.t)
	float3 pos;
	float3 speed;
	float3 dir;
	float radius = 0.0f;
	float drawRadius = 0.0f;
	float sortDistOffset = 0.0f;
	int id = -1;
	int drawOrder = 0;
	int allyTeam = -1;
	uint32_t team = -1u;
	uint32_t payload = 0; // byte offset into its capture job's arena
	uint16_t arena = 0;
	uint16_t flags = 0;
	const S3DModel* model = nullptr;
	const ProjectileDrawOps* ops = nullptr; // null: drawn from the object copy

	bool Has(Flag flag) const { return (flags & flag) != 0; }
};

// Written by a projectile's CaptureDraw on the capture job that owns the record.
class ProjectileDrawWriter {
public:
	ProjectileDrawWriter(ProjectileDrawRecord& record, std::vector<std::byte>& arena, uint16_t arenaIndex,
		std::unique_ptr<CProjectile>& copy, int frame)
		: record(record), arena(arena), arenaIndex(arenaIndex), copy(copy), frame(frame) {}

	template<typename Payload>
	void Write(const ProjectileDrawOps& ops, const Payload& payload)
	{
		static_assert(std::is_trivially_copyable_v<Payload> && std::is_trivially_destructible_v<Payload>);
		static_assert(alignof(Payload) <= alignof(std::max_align_t));
		constexpr std::size_t align = alignof(std::max_align_t);
		const std::size_t offset = (arena.size() + align - 1) & ~(align - 1);
		arena.resize(offset + sizeof(Payload));
		std::memcpy(arena.data() + offset, &payload, sizeof(Payload));
		record.ops = &ops;
		record.arena = arenaIndex;
		record.payload = static_cast<uint32_t>(offset);
	}

	// Projectile classes without a payload draw from a copy of the object.
	void Copy(std::unique_ptr<CProjectile> object) { copy = std::move(object); }
	int Frame() const { return frame; }

private:
	ProjectileDrawRecord& record;
	std::vector<std::byte>& arena;
	uint16_t arenaIndex;
	std::unique_ptr<CProjectile>& copy;
	int frame;
};
