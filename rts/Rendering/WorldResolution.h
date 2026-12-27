/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

// The world drawn at a share of the view's size, into the render target a module binds in
// DrawGenesis; what is drawn over it (the interface) stays at the full size.
namespace WorldResolution {
	constexpr float MIN_SCALE = 0.25f;

	// From the next drawn frame (BeginFrame), so that a frame has one size throughout. 1: the
	// view's own size.
	void SetScale(float scale);
	float GetScale();
	void BeginFrame();

	// The world's pixels in one of the view's: below 1 inside a Scope, else 1.
	float PixelShare();

	// While it lives, the view has the world's size (GlobalRendering's viewSize and pixel, and the
	// camera's viewport). Does nothing when `active` is false or the frame's scale is 1.
	class Scope {
	public:
		explicit Scope(bool active);
		~Scope();
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;
	private:
		bool active;
		int viewPosX, viewPosY, viewSizeX, viewSizeY;
		float pixelX, pixelY;
		int viewport[4];
	};
}
