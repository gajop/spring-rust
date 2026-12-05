/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _WORLD_DRAWER_H
#define _WORLD_DRAWER_H

class CWorldDrawer
{
public:
	void InitPre() const;
	void InitPost() const;
	void Kill();

	void UpdatePoses();
	void Update(bool newSimFrame);
	void Draw(unsigned int worldFBO = 0) const;

	void CaptureWorldDraw() const;
	void DrawShadows() const;
	void UpdateEnvironmentTextures() const;
	void ResetMVPMatrices() const;

private:
	void DrawOpaqueObjects() const;
	void DrawAlphaObjects() const;
	void DrawMiscObjects(bool overlapped) const;
	void DrawBelowWaterOverlay() const;

private:
	unsigned int numUpdates = 0;
	bool readMapDrawUpdated = false;
};

#endif // _WORLD_DRAWER_H
