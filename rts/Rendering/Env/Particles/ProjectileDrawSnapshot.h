/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <memory>
#include <vector>

#include "Rendering/Env/Particles/Classes/FlyingPiece.h"
#include "Rendering/Env/Particles/ProjectileDrawRecord.h"
#include "Rendering/GroundFlash.h"
#include "Rendering/Models/3DModel.hpp"
#include "Sim/Projectiles/Projectile.h"

struct ProjectileDrawSnapshot {
	static std::unique_ptr<CProjectile> CopyProjectile(const CProjectile& source, int frame);
	static std::unique_ptr<CGroundFlash> CopyFlash(const CGroundFlash& source, int frame);

	const void* Payload(const ProjectileDrawRecord& record) const { return arenas[record.arena].data() + record.payload; }

	bool hasPerlinObjects = false;
	// one record per drawn projectile, in the drawer's projectile order
	std::vector<ProjectileDrawRecord> records;
	// payloads, one arena per capture job
	std::vector<std::vector<std::byte>> arenas;
	// object copies of the classes without a payload, by record; null for the rest
	std::vector<std::unique_ptr<CProjectile>> copies;
	// records with a model, by model type, in texture bin order
	std::array<std::vector<uint32_t>, MODELTYPE_CNT> modelBins;
	std::array<std::vector<FlyingPiece>, MODELTYPE_CNT> flyingPieces;
	std::vector<std::unique_ptr<CGroundFlash>> flashes;
};
