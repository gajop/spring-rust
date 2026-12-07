/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

namespace SimRenderBridge {

enum class RulesParamObject { Unit, Feature };

// The overlap native setters call this after changing a live object's rules.
void RulesParamsChanged(RulesParamObject kind, int id);

}
