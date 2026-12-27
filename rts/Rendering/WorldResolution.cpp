/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WorldResolution.h"

#include <algorithm>
#include <cmath>

#include "Game/Camera.h"
#include "Rendering/GlobalRendering.h"

namespace {
	float scale = 1.0f;
	float frameScale = 1.0f;
	float pixelShare = 1.0f;

	int Scaled(int size) { return std::max(1, static_cast<int>(std::lround(size * frameScale))); }
}

void WorldResolution::SetScale(float share) { scale = std::clamp(share, MIN_SCALE, 1.0f); }
float WorldResolution::GetScale() { return scale; }
void WorldResolution::BeginFrame() { frameScale = scale; }
float WorldResolution::PixelShare() { return pixelShare; }

WorldResolution::Scope::Scope(bool wanted)
	: active(wanted && frameScale < 1.0f)
{
	if (!active)
		return;

	viewPosX = globalRendering->viewPosX;
	viewPosY = globalRendering->viewPosY;
	viewSizeX = globalRendering->viewSizeX;
	viewSizeY = globalRendering->viewSizeY;
	pixelX = globalRendering->pixelX;
	pixelY = globalRendering->pixelY;
	std::copy_n(camera->viewport, 4, viewport);

	globalRendering->viewPosX = 0;
	globalRendering->viewPosY = 0;
	globalRendering->viewSizeX = Scaled(viewSizeX);
	globalRendering->viewSizeY = Scaled(viewSizeY);
	pixelShare = static_cast<float>(globalRendering->viewSizeY) / viewSizeY;
	globalRendering->pixelX = 1.0f / globalRendering->viewSizeX;
	globalRendering->pixelY = 1.0f / globalRendering->viewSizeY;
	camera->UpdateViewPort(0, 0, globalRendering->viewSizeX, globalRendering->viewSizeY);
}

WorldResolution::Scope::~Scope()
{
	if (!active)
		return;

	globalRendering->viewPosX = viewPosX;
	globalRendering->viewPosY = viewPosY;
	globalRendering->viewSizeX = viewSizeX;
	globalRendering->viewSizeY = viewSizeY;
	pixelShare = 1.0f;
	globalRendering->pixelX = pixelX;
	globalRendering->pixelY = pixelY;
	camera->UpdateViewPort(viewport[0], viewport[1], viewport[2], viewport[3]);
	globalRendering->LoadViewport();
}
