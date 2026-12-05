/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "System/SimRenderBridge.h"
#include "System/float3.h"

class CCamera;
class CMatrix44f;

namespace SnapshotWorldRenderer {

void UpdatePoses(const SimRenderBridge::RenderSnapshot& snap);
void CaptureLivePoses(const SimRenderBridge::RenderSnapshot& snap);
void CaptureModelPasses(const SimRenderBridge::RenderSnapshot& snap);

bool HasShadowReceivers(const SimRenderBridge::RenderSnapshot& snap);

bool ComputeShadowReceiverBounds(
	const SimRenderBridge::RenderSnapshot& snap,
	const CCamera* playerCam,
	const CMatrix44f& lightViewMat,
	float minRecvPixels,
	float& xMin, float& xMax,
	float& yMin, float& yMax,
	float& zMin, float& zMax);

void DrawShadowUnits(const SimRenderBridge::RenderSnapshot& snap);
void DrawShadowFeatures(const SimRenderBridge::RenderSnapshot& snap);

void DrawOpaqueUnits(const SimRenderBridge::RenderSnapshot& snap);
void DrawOpaqueFeatures(const SimRenderBridge::RenderSnapshot& snap);

void DrawAlphaUnits(const SimRenderBridge::RenderSnapshot& snap);
void DrawAlphaFeatures(const SimRenderBridge::RenderSnapshot& snap);

std::size_t ResolveUnitIconIndex(const SimRenderBridge::UnitSnap& u, int allyTeam, bool fullView);
void ClearCaches();

} // namespace SnapshotWorldRenderer
