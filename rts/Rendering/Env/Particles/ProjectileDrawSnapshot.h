/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <memory>
#include <vector>

#include "Rendering/Env/Particles/Classes/FlyingPiece.h"
#include "Rendering/GroundFlash.h"
#include "Rendering/Models/3DModel.hpp"
#include "Sim/Projectiles/Projectile.h"

struct ProjectileDrawSnapshot {
	static std::unique_ptr<CProjectile> CopyProjectile(const CProjectile& source, int frame);
	static std::unique_ptr<CGroundFlash> CopyFlash(const CGroundFlash& source, int frame);

	bool hasPerlinObjects = false;
	std::vector<std::unique_ptr<CProjectile>> projectileCopies;
	std::vector<CProjectile*> projectiles;
	std::array<std::vector<CProjectile*>, MODELTYPE_CNT> modelBins;
	std::array<std::vector<FlyingPiece>, MODELTYPE_CNT> flyingPieces;
	std::vector<std::unique_ptr<CGroundFlash>> flashes;
};
