/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef MOUSEHANDLER_H
#define MOUSEHANDLER_H

#include <string>
#include <vector>

#include "Rendering/GL/RenderBuffersFwd.h"
#include "System/float3.h"
#include "System/type2.h"
#include "System/UnorderedMap.hpp"
#include "HeldButtons.h"
#include "MouseCursor.h"

static const int NUM_BUTTONS = 10;
static const int ACTION_BUTTON_MIN = 2;

class CInputReceiver;
class CCameraController;
class CUnit;

class CMouseHandler
{
public:
	CMouseHandler();
	~CMouseHandler();

	static void InitStatic();
	static void KillStatic();

	void ChangeCursor(const std::string& cmdName, const float scale = 1.0f);
	void ReloadCursors();
	void ResetCursor() {
		ChangeCursor("");
		Update();
	}

	void Update();
	void UpdateCursors();
	void UpdateCursorCameraDir();

	void HideMouse();
	void ShowMouse();
	void ToggleMiddleClickScroll(); /// lock+hide
	void CancelButtonMovement(int button) { buttons[button].movement = 0; }
	void WarpMouse(int x, int y);

	void DrawSelectionBox() const; /// draw mousebox (selection box)
	void DrawCursor();

	void MouseRelease(int x, int y, int button);
	void MousePress(int x, int y, int button);
	void MouseMove(int x, int y, int dx, int dy);
	void MouseWheel(float delta);

	// input emulation (debug.emulateMouse*): a button held independent of hardware.
	// SetButtonEmulated fires the press/release itself, on the physical-or-emulated edge
	void SetButtonEmulated(int button, bool pressed);
	// drop all emulated flags without firing an event (game teardown)
	void ClearEmulatedButtons();
	// bounds-guarded: the SDL-event gate calls this with a raw Uint8 button that
	// can exceed NUM_BUTTONS on multi-button mice
	bool IsButtonEmulated(int button) const { return (button >= 1 && button <= NUM_BUTTONS) && buttons[button].emulated; }
	void WindowLeave();
	void WindowEnter();

	bool AssignMouseCursor(const std::string& cmdName,
	                       const std::string& fileName,
	                       CMouseCursor::HotSpot hotSpot,
	                       bool overwrite);
	bool ReplaceMouseCursor(const std::string& oldName,
	                        const std::string& newName,
	                        CMouseCursor::HotSpot hotSpot);

	const CMouseCursor* FindCursor(const std::string& cursorName) const {
		const auto it = cursorCommandMap.find(cursorName);

		if (it != cursorCommandMap.end())
			return &loadedCursors[it->second];

		return nullptr;
	}

	float3 GetCursorCameraDir(int x, int y) const;
	float3 GetWorldMapPos() const;

	std::string GetCurrentTooltip() const;

	const std::string& GetCurrentCursor() const { return queuedCursorName; }
	float GetCurrentCursorScale() const { return cursorScale; }

	void ToggleHwCursor(bool enable);

	/// @see ConfigHandler::ConfigNotifyCallback
	void ConfigNotify(const std::string& key, const std::string& value);
	void ConfigUpdate();

	bool GetSelectionBoxVertices(float3& bl, float3& br, float3& tl, float3& tr) const;

	/// Whether a receiver holds a press, so that the pointer is in a drag.
	bool ButtonPressed() const { return heldButtons.AnyTaken(); }

	/// While a thread loads the game (LoadingMT=1), only the loading screen gets pointer events:
	/// every other receiver shares state with that thread. Set just before the thread starts and
	/// cleared once it is gone; buttons held across either end are released to nobody.
	void SetLoadingScreenOnly(bool only);
	/// The menu in front of a game that starts now has the pointer. `fromMatch`: a match had it, and
	/// buttons still held are the match's; else they are the menu's own.
	void TakeForMenu(bool fromMatch);
	/// Someone else has the pointer from here on: who takes part in a drag hears of its end, and
	/// buttons still held are released to nobody. `menuInFront`: the drags are the menu module's.
	void AbandonPresses(bool menuInFront);
	/// Ends a camera lock (middle click scrolling, direct control) and shows the pointer.
	void Unlock();
	/// True while the last motion was consumed by an engine UI context.
	/// Camera edge scrolling must not treat UI coordinates as map input.
	bool IsMouseOverUI() const { return mouseOverUI; }

private:
	void DropPresses();
	int2 GetViewMouseCenter() const;
	void SetCursor(const std::string& cmdName, const bool forceRebind = false);

	void DrawScrollCursor(TypedRenderBuffer<VA_TYPE_C>& rb) const;
	void DrawFPSCursor(TypedRenderBuffer<VA_TYPE_C>& rb) const;

	static void GetSelectionBoxCoeff(
		const float3& pos1,
		const float3& dir1,
		const float3& pos2,
		const float3& dir2,
		float2& topright,
		float2& bttmleft
	);

public:
	int lastx = -1;
	int lasty = -1;
	int lastMoveX = 0; // Last delivered motion event, after ignoreMove filtering.
	int lastMoveY = 0;
	int activeButtonIdx = -1;
	int activeCursorIdx = -1;

	/// true if movement is locked, i.e. during MMB-scroll or in FPS-mode
	bool locked = false;
	/// stores if mouse was locked before going into FPS-mode,
	/// so we can restore it when we return to normal control
	bool wasLocked = false;
	bool offscreen = false;
	bool mouseOverUI = false;
	bool mmbScroll = false;

private:
	/// the presses `buttons` holds, by owner
	HeldButtons heldButtons;
	/// SetLoadingScreenOnly
	bool loadingScreenOnly = false;

	bool hideCursor = true;
	bool hwHideCursor = true;
	bool hardwareCursor = false;
	bool invertMouse = false;
	bool ignoreMove = false;
	bool rebindCursorAfterWarp = false;

	float cursorScale = 1.0f;

	float scrollx = 0.0f;
	float scrolly = 0.0f;

public:
	/// locked mouse indicator size
	float crossSize = 0.0f;
	float crossAlpha = 0.0f;
	float crossMoveScale = 0.0f;

	float doubleClickTime = 0.0f;
	float scrollWheelSpeed = 0.0f;
	float dragScrollThreshold = 0.0f;

	bool miniMapMouseWheel = false;

	int dragSelectionThreshold = 0;
	int dragBoxCommandThreshold = 0;
	int dragCircleCommandThreshold = 0;
	int dragFrontCommandThreshold = 0;


	struct ButtonPressEvt {
		bool pressed = false;
		bool emulated = false;
		bool chorded = false;
		int x = 0;
		int y = 0;
		float3 camPos;
		float3 dir;
		float time = 0.0f;
		float lastRelease = -20.0f;
		int movement = 0;
	};

	ButtonPressEvt buttons[NUM_BUTTONS + 1]; /// One-bottomed.
	float3 dir;

private:
	std::string queuedCursorName; /// cursor changes are delayed until Update
	std::string activeCursorName; /// current cursor name

	std::vector<CMouseCursor> loadedCursors;
	spring::unordered_map<std::string, size_t> cursorFileMap;
	spring::unordered_map<std::string, size_t> cursorCommandMap;

	const CUnit* lastClicked = nullptr;
	int lastClickedUnitId = -1;
};

extern CMouseHandler* mouse;

#endif /* MOUSEHANDLER_H */
