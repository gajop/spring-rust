/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstdint>
#include <string>

namespace recoil::native {

// set-unit-rules-param (float `values[i]`, `los`) of every unit in `ids`, each
// entry stored exactly as SetUnitRulesParam stores it, the name built once.
// A value and LOS the unit already has changes nothing and is not published
// again. `done` (or nullptr): a byte per entry, 1 where the unit took it.
// Returns how many took it; 0 with nothing done where the game is not ready.
std::uint32_t SetUnitsRulesParamF32(const std::string& name, const std::int32_t* ids, const float* values,
	std::uint32_t count, std::int32_t los, std::uint8_t* done);

} // namespace recoil::native
