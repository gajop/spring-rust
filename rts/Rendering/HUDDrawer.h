/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef HUD_DRAWER_HDR
#define HUD_DRAWER_HDR

class CUnit;
namespace SimRenderBridge { struct PlayerSnap; struct RenderSnapshot; }
struct HUDDrawer {
public:
	HUDDrawer(): draw(true) {}
	void Draw(const CUnit*);
	void Draw(const SimRenderBridge::RenderSnapshot&, const SimRenderBridge::PlayerSnap&);

	void SetDraw(bool b) { draw = b; }
	bool GetDraw() const { return draw; }

	static HUDDrawer* GetInstance();

private:
	void PushMatrices();
	void PopMatrices();

	void DrawModel(const CUnit*);
	void DrawUnitDirectionArrow(bool useHeading, int heading);
	void DrawCameraDirectionArrow(bool useHeading);
	void DrawWeaponStates(const CUnit*);
	void DrawTargetReticle(const CUnit*);

	bool draw;
};

#define hudDrawer (HUDDrawer::GetInstance())

#endif
