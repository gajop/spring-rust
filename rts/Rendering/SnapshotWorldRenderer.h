/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "System/SimRenderBridge.h"
#include "System/float3.h"

class CCamera;
class CMatrix44f;

namespace SnapshotWorldRenderer {

void UpdatePoses(const SimRenderBridge::RenderSnapshot& snap, bool force = false);
void CaptureModelPasses(const SimRenderBridge::RenderSnapshot& snap);

bool HasShadowReceivers(const SimRenderBridge::RenderSnapshot& snap);

void DrawShadowUnits(const SimRenderBridge::RenderSnapshot& snap);
void DrawShadowFeatures(const SimRenderBridge::RenderSnapshot& snap);

void DrawDeferredModels(const SimRenderBridge::RenderSnapshot& snap, LuaObjType type);
void DrawOpaqueUnits(const SimRenderBridge::RenderSnapshot& snap);
void DrawOpaqueFeatures(const SimRenderBridge::RenderSnapshot& snap);

void DrawAlphaUnits(const SimRenderBridge::RenderSnapshot& snap);
void DrawAlphaFeatures(const SimRenderBridge::RenderSnapshot& snap);

std::size_t ResolveUnitIconIndex(const SimRenderBridge::UnitSnap& u, int allyTeam, bool fullView);
void ClearCaches();

} // namespace SnapshotWorldRenderer
