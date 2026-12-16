/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "Rml/Backends/RmlUi_Backend.h"
#include "System/SimRenderBridge.h"

/// Whether the menu's module (native or Wasm) made the API call being served. A live menu outlasts
/// the games it starts, so what belongs to it is told apart from what belongs to the game: the
/// data directory it writes to, the graphics objects it keeps. Every module entry names its owner
/// to RmlUi (RmlGui::SetCurrentContextOwner); the menu runs on the main thread alone.
inline bool CalledByMenuModule()
{
	return !SimRenderBridge::IsSimThread() && RmlGui::GetCurrentContextOwner() != nullptr && RmlGui::IsCurrentContextMenuPhase();
}
