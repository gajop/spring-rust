/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <vector>

#include "Rendering/Env/Decals/GroundDecal.h"

class CColorMap;

struct GroundDecalSnapshot {
	struct Plate {
		enum class Owner { Unit, Feature, Ghost };
		std::size_t index;
		Owner owner;
		int id;
	};

	struct Glow {
		std::size_t index;
		const CColorMap* colors;
	};

	std::vector<GroundDecal> decals;
	std::vector<Plate> plates;
	std::vector<Glow> glows;
};
