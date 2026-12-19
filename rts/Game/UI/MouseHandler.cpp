 /* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <utility>

#include "MouseHandler.h"

#include "CommandColors.h"
#include "InputReceiver.h"
#include "GuiHandler.h"
#include "MiniMap.h"
#include "MouseCursor.h"
#include "TooltipConsole.h"
#include "Game/CameraHandler.h"
#include "Game/Camera.h"
#include "Game/Game.h"
#include "Game/GlobalUnsynced.h"
#include "Game/InMapDraw.h"
#include "Game/SelectedUnitsHandler.h"
#include "Game/TraceRay.h"
#include "Game/Camera/CameraController.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/UI/ModulePointer.h"
#include "Game/UI/UnitTracker.h"
#include "Lua/LuaInputReceiver.h"
#include "Game/LoadScreen.h"
#include "Menu/LuaMenuController.h"
#include "Map/Ground.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/Fonts/glFont.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/GL/RenderBuffers.h"
#include "Rendering/GL/SubState.h"
#include "Rendering/Textures/Bitmap.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Game/UI/Groups/Group.h"
#include "System/Config/ConfigHandler.h"
#include "System/SimRenderBridge.h"
#include "System/EventHandler.h"
#include "System/Exceptions.h"
#include "System/FastMath.h"
#include "System/SpringMath.h"
#include "System/SafeUtil.h"
#include "System/StringUtil.h"
#include "System/Input/KeyInput.h"
#include "System/Input/MouseInput.h"
#include "Rml/Backends/RmlUi_Backend.h"

#include "System/Misc/TracyDefs.h"

#include <algorithm>

// can't be up there since those contain conflicting definitions
#include <SDL_mouse.h>
#include <SDL_events.h>
#include <SDL_keycode.h>

using namespace GL::State;


CONFIG(bool, HardwareCursor).defaultValue(false).description("Sets hardware mouse cursor rendering. If you have a low framerate, your mouse cursor will seem \"laggy\". Setting hardware cursor will render the mouse cursor separately from spring and the mouse will behave normally. Note, not all GPU drivers support it in fullscreen mode!");
CONFIG(bool, InvertMouse).defaultValue(false);
CONFIG(bool, MouseRelativeModeWarp).defaultValue(true);
CONFIG(bool, MiniMapMouseWheel).defaultValue(false).description("Whether MiniMap responds to MouseWheel events");

CONFIG(float, CrossSize).defaultValue(12.0f);
CONFIG(float, CrossAlpha).defaultValue(0.5f);
CONFIG(float, CrossMoveScale).defaultValue(1.0f);

CONFIG(float, DoubleClickTime).defaultValue(200.0f).description("Double click time in milliseconds.");
CONFIG(float, ScrollWheelSpeed).defaultValue(-25.0f).minimumValue(-255.f).maximumValue(255.f);

CONFIG(float, MouseDragScrollThreshold).defaultValue(0.3f);
CONFIG(int, MouseDragSelectionThreshold).defaultValue(4).description("Distance in pixels which the mouse must be dragged to trigger a selection box.");
CONFIG(int, MouseDragCircleCommandThreshold).defaultValue(4).description("Distance in pixels which the mouse must be dragged to trigger a circular area command.");
CONFIG(int, MouseDragBoxCommandThreshold).defaultValue(16).description("Distance in pixels which the mouse must be dragged to trigger a rectangular area command.");
CONFIG(int, MouseDragFrontCommandThreshold).defaultValue(30).description("Distance in pixels which the mouse must be dragged to trigger a formation front command.");

//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

CMouseHandler* mouse = nullptr;

static CInputReceiver*& activeReceiver = CInputReceiver::GetActiveReceiverRef();


CMouseHandler::CMouseHandler()
{
	const int2 viewMouseCenter = GetViewMouseCenter();

	lastx = viewMouseCenter.x;
	lasty = viewMouseCenter.y;

	UpdateCursorCameraDir();

	hardwareCursor = configHandler->GetBool("HardwareCursor");

	ConfigUpdate();

	configHandler->NotifyOnChange(this, {
		"MiniMapMouseWheel",
		"MouseDragScrollThreshold",
		"MouseDragSelectionThreshold",
		"MouseDragBoxCommandThreshold",
		"MouseDragCircleCommandThreshold",
		"MouseDragFrontCommandThreshold",
		"InvertMouse",
		"ScrollWheelSpeed",
		"CrossSize",
		"CrossAlpha",
		"CrossMoveScale",
		"DoubleClickTime",
	});
}

CMouseHandler::~CMouseHandler()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (hwHideCursor)
		SDL_ShowCursor(SDL_ENABLE);

	configHandler->RemoveObserver(this);
}


void CMouseHandler::InitStatic()
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(mouse == nullptr);
	assert(mouseInput == nullptr);

	mouseInput = IMouseInput::GetInstance(configHandler->GetBool("MouseRelativeModeWarp"));
	mouse = new CMouseHandler();
}

void CMouseHandler::KillStatic()
{
	RECOIL_DETAILED_TRACY_ZONE;
	spring::SafeDelete(mouse);
	IMouseInput::FreeInstance(mouseInput);
}


void CMouseHandler::ReloadCursors()
{
	RECOIL_DETAILED_TRACY_ZONE;
	const CMouseCursor::HotSpot mCenter  = CMouseCursor::Center;
	const CMouseCursor::HotSpot mTopLeft = CMouseCursor::TopLeft;

	activeCursorIdx = -1;

	loadedCursors.clear();
	loadedCursors.reserve(32);
	// null-cursor; always lives at index 0
	loadedCursors.emplace_back();

	cursorCommandMap.clear();
	cursorCommandMap.reserve(32);
	cursorFileMap.clear();
	cursorFileMap.reserve(32);
	activeCursorName.clear();
	queuedCursorName.clear();

	cursorCommandMap["none"] = loadedCursors.size() - 1;
	cursorFileMap["null"] = loadedCursors.size() - 1;

	AssignMouseCursor("",             "cursornormal",     mTopLeft, false);

	AssignMouseCursor("Area attack",  "cursorareaattack", mCenter,  false);
	AssignMouseCursor("Area attack",  "cursorattack",     mCenter,  false); // backup

	AssignMouseCursor("Attack",       "cursorattack",     mCenter,  false);
	AssignMouseCursor("AttackBad",    "cursorattackbad",  mCenter,  false);
	AssignMouseCursor("AttackBad",    "cursorattack",     mCenter,  false); // backup
	AssignMouseCursor("BuildBad",     "cursorbuildbad",   mCenter,  false);
	AssignMouseCursor("BuildGood",    "cursorbuildgood",  mCenter,  false);
	AssignMouseCursor("Capture",      "cursorcapture",    mCenter,  false);
	AssignMouseCursor("Centroid",     "cursorcentroid",   mCenter,  false);

	AssignMouseCursor("DeathWait",    "cursordwatch",     mCenter,  false);
	AssignMouseCursor("DeathWait",    "cursorwait",       mCenter,  false); // backup

	AssignMouseCursor("ManualFire",   "cursormanfire",    mCenter,  false);
	AssignMouseCursor("ManualFire",   "cursordgun",       mCenter,  false); // backup (backward compatibility)
	AssignMouseCursor("ManualFire",   "cursorattack",     mCenter,  false); // backup

	AssignMouseCursor("Fight",        "cursorfight",      mCenter,  false);
	AssignMouseCursor("Fight",        "cursorattack",     mCenter,  false); // backup

	AssignMouseCursor("GatherWait",   "cursorgather",     mCenter,  false);
	AssignMouseCursor("GatherWait",   "cursorwait",       mCenter,  false); // backup

	AssignMouseCursor("Guard",        "cursordefend",     mCenter,  false);
	AssignMouseCursor("Load units",   "cursorpickup",     mCenter,  false);
	AssignMouseCursor("Move",         "cursormove",       mCenter,  false);
	AssignMouseCursor("Patrol",       "cursorpatrol",     mCenter,  false);
	AssignMouseCursor("Reclaim",      "cursorreclamate",  mCenter,  false);
	AssignMouseCursor("Repair",       "cursorrepair",     mCenter,  false);

	AssignMouseCursor("Resurrect",    "cursorrevive",     mCenter,  false);
	AssignMouseCursor("Resurrect",    "cursorrepair",     mCenter,  false); // backup

	AssignMouseCursor("Restore",      "cursorrestore",    mCenter,  false);
	AssignMouseCursor("Restore",      "cursorrepair",     mCenter,  false); // backup

	AssignMouseCursor("SelfD",        "cursorselfd",      mCenter,  false);

	AssignMouseCursor("SquadWait",    "cursornumber",     mCenter,  false);
	AssignMouseCursor("SquadWait",    "cursorwait",       mCenter,  false); // backup

	AssignMouseCursor("TimeWait",     "cursortime",       mCenter,  false);
	AssignMouseCursor("TimeWait",     "cursorwait",       mCenter,  false); // backup

	AssignMouseCursor("Unload units", "cursorunload",     mCenter,  false);
	AssignMouseCursor("Wait",         "cursorwait",       mCenter,  false);

	// the default cursor must exist
	const auto defCursorIt = cursorCommandMap.find("");

	if (defCursorIt == cursorCommandMap.end()) {
		throw content_error(
			"Unable to load default cursor. Check that you have the required\n"
			"content packages installed in your Spring \"base/\" directory.\n");
	}

	activeCursorIdx = defCursorIt->second;
}

void CMouseHandler::WindowEnter()
{
	RECOIL_DETAILED_TRACY_ZONE;
	offscreen = false;
	mouseOverUI = false;
}

void CMouseHandler::WindowLeave()
{
	RECOIL_DETAILED_TRACY_ZONE;
	offscreen = true;
	mouseOverUI = false;

	const int2 viewMouseCenter = GetViewMouseCenter();

	lastx = viewMouseCenter.x;
	lasty = viewMouseCenter.y;
}


/******************************************************************************/

void CMouseHandler::MouseMove(int x, int y, int dx, int dy)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// FIXME: don't update if locked?
	lastx = x;
	// Origin for mousecursor on internal coordinates is top border of view screen
	lasty = y - globalRendering->viewWindowOffsetY;

	if (loadingScreenOnly) {
		// of the intro's own button: the last press may be one it refused
		// After loading, while the game prepares under the same screen, nobody takes the input.
		if (CLoadScreen* screen = CLoadScreen::GetInstance(); screen != nullptr && heldButtons.AnyTaken())
			screen->IntroMouseMove(x, lasty, dx, dy, heldButtons.DragButton(activeButtonIdx));
		return;
	}

	UpdateCursorCameraDir();

	// switching to MMB-mode while user is moving mouse can generate
	// a spurious event in the opposite direction (if cursor happens
	// to pass the center pixel) which would cause a camera position
	// jump, so always ignore one SDL_MOUSEMOTION after entering it
	dx *= (1 - ignoreMove);
	dy *= (1 - ignoreMove);
	lastMoveX = dx;
	lastMoveY = dy;

	ignoreMove = false;

	// calculating deltas (scroll{x,y} = last{x,y} - screenCenter.{x,y})
	// is not required when using relative motion mode, can add directly
	scrollx += (dx * hideCursor);
	scrolly += (dy * hideCursor);

	if (locked) {
		camHandler->GetCurrentController().MouseMove(float3(dx, dy, invertMouse ? -1.0f : 1.0f));
		return;
	}

	const int movedPixels = (int)fastmath::sqrt_sse(float(dx*dx + dy*dy));
	buttons[SDL_BUTTON_LEFT ].movement += movedPixels;
	buttons[SDL_BUTTON_RIGHT].movement += movedPixels;

	if (game != nullptr && !game->IsGameOver())
		SimRenderBridge::RecordInputStats(0, 0, movedPixels);

	/* Only want to give a mouse event to RmlUI if the mouse isn't currently performing a drag.
	 * Otherwise box selections get stuck when the mouse goes over an Rml element.
	 * Flags that ButtonPressed() checks are not set when clicking on Rml element. */
	if (!ButtonPressed()) {
		mouseOverUI = RmlGui::ProcessMouseMove(x, lasty, dx, dy, activeButtonIdx);
		if (mouseOverUI)
			return;
	} else {
		mouseOverUI = false;
	}
	// a game behind the menu takes no pointer input: what the menu's documents leave is its module's
	if (CLuaMenuController::GameBehindMenu()) {
		if (activeReceiver != nullptr)
			luaMenuController->MouseMoveInFrontOfGame(x, lasty, dx, dy, activeButtonIdx);
		return;
	}

	if (activeReceiver != nullptr)
		activeReceiver->MouseMove(x, lasty, dx, dy, activeButtonIdx);

	if (inMapDrawer != nullptr && inMapDrawer->IsDrawMode())
		inMapDrawer->MouseMove(x, lasty, dx, dy, activeButtonIdx);

	if (heldButtons.IsTaken(SDL_BUTTON_MIDDLE) && (activeReceiver == nullptr)) {
		camHandler->GetCurrentController().MouseMove(float3(dx, dy, invertMouse ? -1.0f : 1.0f));
		if (!camHandler->GetActiveCamera()->GetMovState()[CCamera::MOVE_STATE_RTT]) {
			unitTracker.Disable();
		}
		return;
	}
}


void CMouseHandler::SetButtonEmulated(int button, bool pressed)
{
	if (button < 1 || button > NUM_BUTTONS)
		return;

	const bool physicalDown = (SDL_GetMouseState(nullptr, nullptr) & SDL_BUTTON(button)) != 0;
	const bool wasDown = physicalDown || buttons[button].emulated;

	buttons[button].emulated = pressed;

	// fire only on an effective (physical-or-emulated) edge, so a real press
	// underneath an emulated one doesn't produce a duplicate event
	if (pressed && !wasDown) {
		MousePress(lastx, lasty, button);
	} else if (!pressed && wasDown && !physicalDown) {
		MouseRelease(lastx, lasty, button);
	}
}


void CMouseHandler::ClearEmulatedButtons()
{
	for (int button = 1; button <= NUM_BUTTONS; ++button)
		buttons[button].emulated = false;
}


void CMouseHandler::MousePress(int x, int y, int button)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (button > NUM_BUTTONS)
		return;

	// Origin for mousecursor on internal coordinates is lower border of view screen
	y = y - globalRendering->viewWindowOffsetY;

	if (loadingScreenOnly) {
		activeButtonIdx = button;
		buttons[button].pressed = true;
		// the intro's press, or nobody's; abandoned either way when the load ends
		CLoadScreen* screen = CLoadScreen::GetInstance();
		const bool taken = screen != nullptr && screen->IntroMousePress(x, y, button);
		heldButtons.Set(button, taken ? HeldButtons::Press::Taken : HeldButtons::Press::Stray);
		return;
	}

	if (game != nullptr && !game->IsGameOver())
		SimRenderBridge::RecordInputStats(0, 1, 0);

	if (RmlGui::ProcessMousePress(x, y, button)) {
		if (!heldButtons.IsTaken(button))
			heldButtons.Set(button, HeldButtons::Press::RmlUi);
		mouseOverUI = true;
		return;
	}
	mouseOverUI = false;

	const int previousButtonIdx = std::exchange(activeButtonIdx, button);
	ButtonPressEvt& bp = buttons[activeButtonIdx];
	bp.chorded  = (buttons[SDL_BUTTON_LEFT].pressed || buttons[SDL_BUTTON_RIGHT].pressed);
	bp.pressed  = true;
	bp.time     = gu->gameTime;
	bp.x        = x;
	bp.y        = y;
	bp.camPos   = camera->GetPos();
	bp.dir      = (dir = GetCursorCameraDir(x, y));
	bp.movement = 0;

	heldButtons.Set(button, HeldButtons::Press::Taken);

	if (CLuaMenuController::GameBehindMenu()) {
		if (luaMenuController->MousePressInFrontOfGame(x, y, button)) {
			// the module's until the last button is up: no selection box, and RmlUi leaves the drag alone
			activeReceiver = luaInputReceiver;
		} else {
			heldButtons.Set(button, HeldButtons::Press::Stray);
			// the module's drag with another button goes on as that button's
			if (heldButtons.AnyTaken())
				activeButtonIdx = heldButtons.DragButton(previousButtonIdx);
		}
		return;
	}

	const bool isXButton = (button == SDL_BUTTON_X1 || button == SDL_BUTTON_X2);
	if (isXButton) {

		// 1. Lua first
		if (luaInputReceiver->MousePress(x, y, button)) {
			return;
		}

		// 2. GameInputReceiver via the same path as mouse buttons
		auto activeControllerReceiver = (activeController == nullptr) ? nullptr : activeController->GetInputReceiver();
		if (activeControllerReceiver && activeControllerReceiver->MousePress(x, y, button)) {
			// NOTE: X‑buttons bypass ownership so they can be pressed/released without stealing or confusing activeReceiver
			return;
		}
		return;
	}


	if (activeReceiver != nullptr && activeReceiver->MousePress(x, y, button))
		return;

	if (inMapDrawer != nullptr && inMapDrawer->IsDrawMode()) {
		inMapDrawer->MousePress(x, y, button);
		return;
	}

	if (button == SDL_BUTTON_MIDDLE && locked)
		return;

	if (luaInputReceiver->MousePress(x, y, button)) {
		if (activeReceiver == nullptr)
			activeReceiver = luaInputReceiver;
		return;
	}

	if (game != nullptr && !game->hideInterface) {
		for (CInputReceiver* recv: CInputReceiver::GetReceivers()) {
			if (recv != nullptr && recv->MousePress(x, y, button)) {
				if (activeReceiver == nullptr)
					activeReceiver = recv;

				return;
			}
		}

	}

	auto activeControllerReceiver = (activeController == nullptr) ? nullptr : activeController->GetInputReceiver();
	if (button >= ACTION_BUTTON_MIN && activeControllerReceiver && activeControllerReceiver->MousePress(x, y, button)) {
		activeReceiver = activeControllerReceiver;
		return;
	}

	if (game != nullptr && !game->hideInterface) {
		// skip guihandler in this case
		return;
	}

	if (guihandler != nullptr && guihandler->MousePress(x, y, button)) {
		if (activeReceiver == nullptr)
			activeReceiver = guihandler; // for default (rmb) commands
	}
}

/**
 * GetSelectionBoxVertices
 *  returns the vertices of the SelectionBox in (cam->right, cam->up)-space
 */
bool CMouseHandler::GetSelectionBoxVertices(float3& bl, float3& br, float3& tl, float3& tr) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (activeReceiver != nullptr)
		return false;

	if (RmlGui::IsMouseInteractingWith()) {
		return false;
	}

	if (gu->fpsMode)
		return false;

	if (inMapDrawer != nullptr && inMapDrawer->IsDrawMode())
		return false;

	const ButtonPressEvt& bp = buttons[SDL_BUTTON_LEFT];

	if (!heldButtons.IsTaken(SDL_BUTTON_LEFT))
		return false;
	if (bp.chorded)
		return false;
	if (bp.movement <= dragSelectionThreshold)
		return false;

	float2 topRight, bttmLeft;

	GetSelectionBoxCoeff(bp.camPos, bp.dir, camera->GetPos(), dir, topRight, bttmLeft);

	// do not let the rectangle verts be clipped
	const float dirScale = camera->GetNearPlaneDist() * 2.0f;

	const float3 xmin   = camera->GetRight() * bttmLeft.x;
	const float3 xmax   = camera->GetRight() * topRight.x;
	const float3 ymin   = camera->GetUp()    * bttmLeft.y;
	const float3 ymax   = camera->GetUp()    * topRight.y;

	bl = camera->GetPos() + (xmin + ymin + camera->GetForward()) * dirScale;
	tr = camera->GetPos() + (xmax + ymax + camera->GetForward()) * dirScale;
	br = camera->GetPos() + (xmax + ymin + camera->GetForward()) * dirScale;
	tl = camera->GetPos() + (xmin + ymax + camera->GetForward()) * dirScale;

	return true;
}
/**
 * GetSelectionBoxCoeff
 *  returns the topright & bottomleft corner positions of the SelectionBox in (cam->right, cam->up)-space
 */
void CMouseHandler::GetSelectionBoxCoeff(
	const float3& pos1,
	const float3& dir1,
	const float3& pos2,
	const float3& dir2,
	float2& topright,
	float2& bttmleft
) {
	const float maxDist = camera->GetFarPlaneDist() * 1.4f;

	float pos1Dist = CGround::LineGroundCol(pos1, pos1 + dir1 * maxDist, false);
	float pos2Dist = CGround::LineGroundCol(pos2, pos2 + dir2 * maxDist, false);

	if (pos1Dist < 0.0f)
		pos1Dist = maxDist;
	if (pos2Dist < 0.0f)
		pos2Dist = maxDist;

	const float3 gpos1 = pos1 + dir1 * pos1Dist;
	const float3 gpos2 = pos2 + dir2 * pos2Dist;

	const float3 cdir1 = (gpos1 - camera->GetPos()).ANormalize();
	const float3 cdir2 = (gpos2 - camera->GetPos()).ANormalize();

	float cdir1_fw = cdir1.dot(camera->GetDir());
	float cdir2_fw = cdir2.dot(camera->GetDir());

	// prevent DivByZero
	cdir1_fw = std::max(std::fabs(cdir1_fw), 0.001f) * std::copysign(1.0f, cdir1_fw);
	cdir2_fw = std::max(std::fabs(cdir2_fw), 0.001f) * std::copysign(1.0f, cdir2_fw);

	// one corner of the rectangle
	topright.x = cdir1.dot(camera->GetRight()) / cdir1_fw;
	topright.y = cdir1.dot(camera->GetUp())    / cdir1_fw;

	// opposite corner
	bttmleft.x = cdir2.dot(camera->GetRight()) / cdir2_fw;
	bttmleft.y = cdir2.dot(camera->GetUp())    / cdir2_fw;

	// sort coeff so topright really is the topright corner
	if (topright.x < bttmleft.x) std::swap(topright.x, bttmleft.x);
	if (topright.y < bttmleft.y) std::swap(topright.y, bttmleft.y);
}


void CMouseHandler::MouseRelease(int x, int y, int button)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (loadingScreenOnly) {
		if (button > NUM_BUTTONS)
			return;
		buttons[button].pressed = false;
		// only the intro's own presses: not one held into the load, not one it refused
		CLoadScreen* screen = CLoadScreen::GetInstance();
		if (heldButtons.Up(button) == HeldButtons::Press::Taken && screen != nullptr)
			screen->IntroMouseRelease(x, y - globalRendering->viewWindowOffsetY, button);
		return;
	}

	const CUnit *_lastClicked = lastClicked;
	lastClicked = nullptr;
	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	const int previousSnapshotUnit = snap != nullptr ? std::exchange(lastClickedUnitId, -1) : -1;

	if (button > NUM_BUTTONS)
		return;

	// Origin for mousecursor on internal coordinates is lower border of view screen
	y = y - globalRendering->viewWindowOffsetY;

	dir = GetCursorCameraDir(x, y);

	// RmlUi must not steal the release of a map-owned gesture merely because
	// the pointer crossed a panel. Keep the ownership bit from before clearing
	// the button state below; RmlUi-owned presses return from MousePress before
	// that state is set.
	const HeldButtons::Press press = heldButtons.Up(button);
	const HeldButtons::Release release = HeldButtons::ReleaseOf(press);
	buttons[button].pressed = false;

	// A captured RmlUi gesture owns its release regardless of the engine mode
	// active underneath it. In particular, map drawing must not swallow the
	// release that ends a native numeric-field drag.
	if (release.rmlUiCapture && RmlGui::ProcessPointerCaptureRelease(x, y, button)) {
		return;
	}

	if (!release.others) {
		if (release.rmlUi)
			RmlGui::ProcessMouseRelease(x, y, button);
		return;
	}

	const bool behindMenu = CLuaMenuController::GameBehindMenu();

	// A document's press: RmlUi hears of its release before map drawing, which never saw the press.
	if (release.rmlUiFirst && RmlGui::ProcessMouseRelease(x, y, button)) {
		return;
	}

	if (!behindMenu && inMapDrawer != nullptr && inMapDrawer->IsDrawMode()) {
		inMapDrawer->MouseRelease(x, y, button);
		return;
	}

	if (release.rmlUi && !release.rmlUiFirst && RmlGui::ProcessMouseRelease(x, y, button)) {
		return;
	}
	if (behindMenu) {
		if (press == HeldButtons::Press::Taken)
			luaMenuController->MouseReleaseInFrontOfGame(x, y, button);
		activeButtonIdx = heldButtons.DragButton(activeButtonIdx);
		if (!ButtonPressed())
			activeReceiver = nullptr;
		return;
	}

	const bool isXButton = (button == SDL_BUTTON_X1 || button == SDL_BUTTON_X2);
	if (isXButton) {

		// 1. Lua first
		luaInputReceiver->MouseRelease(x, y, button);

		// 2. GameInputReceiver via the same path as mouse buttons
		auto activeControllerReceiver = (activeController == nullptr) ? nullptr : activeController->GetInputReceiver();
		if (activeControllerReceiver) {
			activeControllerReceiver->MouseRelease(x, y, button);
		}

		// 3. Skip ownership funnel
		return;
	}

	if (activeReceiver != nullptr) {
		activeReceiver->MouseRelease(x, y, button);

		if (!buttons[SDL_BUTTON_LEFT].pressed && !buttons[SDL_BUTTON_MIDDLE].pressed && !buttons[SDL_BUTTON_RIGHT].pressed)
			activeReceiver = nullptr;

		return;
	}

	if (button >= ACTION_BUTTON_MIN && activeController != nullptr && activeController->MouseRelease(x, y, button)) {
		return;
	}

	// Switch camera mode on a middle click that wasn't a middle mouse drag scroll.
	// the latter is determined by the time the mouse was held down:
	// switch (dragScrollThreshold)
	//   <= means a camera mode switch
	//    > means a drag scroll
	if (button == SDL_BUTTON_MIDDLE) {
		if (buttons[SDL_BUTTON_MIDDLE].time > (gu->gameTime - dragScrollThreshold))
			ToggleMiddleClickScroll();
		return;
	}

	if (gu->fpsMode)
		return;
	// outside game, neither guiHandler nor quadField exist and TraceRay would crash
	if (guihandler == nullptr)
		return;

	if ((button == SDL_BUTTON_LEFT) && !buttons[button].chorded) {
		ButtonPressEvt& bp = buttons[SDL_BUTTON_LEFT];

		if (!KeyInput::GetKeyModState(KMOD_SHIFT) && !KeyInput::GetKeyModState(KMOD_CTRL) && selectedUnitsHandler.GetBoxSelectionHandledByEngine())
			selectedUnitsHandler.ClearSelected();

		if (bp.movement > dragSelectionThreshold && selectedUnitsHandler.GetBoxSelectionHandledByEngine()) {
			// select box
			float2 topright;
			float2 bttmleft;

			GetSelectionBoxCoeff(bp.camPos, bp.dir, camera->GetPos(), dir, topright, bttmleft);

			// GetSelectionBoxCoeff returns us the corner pos, but we want to do a inview frustum check.
			// To do so we need the frustum planes (= plane normal + plane offset).
			float3 norm1 =  camera->GetUp();
			float3 norm2 = -camera->GetUp();
			float3 norm3 =  camera->GetRight();
			float3 norm4 = -camera->GetRight();

			#define signf(x) ((x > 0.0f) ? 1.0f : -1.0f)
			if (topright.y != 0.0f) norm1 = (camera->GetDir() * signf(-topright.y)) + (camera->GetUp()    / math::fabs(topright.y));
			if (bttmleft.y != 0.0f) norm2 = (camera->GetDir() * signf( bttmleft.y)) - (camera->GetUp()    / math::fabs(bttmleft.y));
			if (topright.x != 0.0f) norm3 = (camera->GetDir() * signf(-topright.x)) + (camera->GetRight() / math::fabs(topright.x));
			if (bttmleft.x != 0.0f) norm4 = (camera->GetDir() * signf( bttmleft.x)) - (camera->GetRight() / math::fabs(bttmleft.x));

			const float4 plane1(norm1, -(norm1.dot(camera->GetPos())));
			const float4 plane2(norm2, -(norm2.dot(camera->GetPos())));
			const float4 plane3(norm3, -(norm3.dot(camera->GetPos())));
			const float4 plane4(norm4, -(norm4.dot(camera->GetPos())));

			selectedUnitsHandler.HandleUnitBoxSelection(plane1, plane2, plane3, plane4);
		} else if (snap != nullptr) {
			std::int32_t hitUnitId = -1;
			std::int32_t hitFeatureId = -1;
			SimRenderBridge::GuiTraceRaySnapshot(
				*snap, camera->GetPos(), dir, camera->GetFarPlaneDist() * 1.4f, hitUnitId, hitFeatureId, false, false, true);
			lastClickedUnitId = hitUnitId;

			const bool selectType = (bp.lastRelease >= (gu->gameTime - doubleClickTime) && hitUnitId >= 0 && hitUnitId == previousSnapshotUnit);
			selectedUnitsHandler.HandleSingleUnitClickSelectionSnapshot(hitUnitId, true, selectType);
		} else {
			const CUnit* unit = nullptr;
			const CFeature* feature = nullptr;

			TraceRay::GuiTraceRay(camera->GetPos(), dir, camera->GetFarPlaneDist() * 1.4f, nullptr, unit, feature, false);
			lastClicked = unit;

			const bool selectType = (bp.lastRelease >= (gu->gameTime - doubleClickTime) && unit == _lastClicked);

			selectedUnitsHandler.HandleSingleUnitClickSelection(const_cast<CUnit*>(unit), true, selectType);
		}

		bp.lastRelease = gu->gameTime;
	}
}

void CMouseHandler::DropPresses()
{
	heldButtons.Abandon();
	for (ButtonPressEvt& button: buttons)
		button.pressed = false;
	activeReceiver = nullptr;
}

void CMouseHandler::SetLoadingScreenOnly(bool only)
{
	if (loadingScreenOnly == only)
		return;

	if (only) {
		AbandonPresses(CLuaMenuController::GameBehindMenu());
		if (locked)
			Unlock();
	} else {
		// the loading screen's own presses
		DropPresses();
	}
	loadingScreenOnly = only;
}

void CMouseHandler::AbandonPresses(bool menuInFront)
{
	// Who takes part in a drag hears of its end, as when the window loses the focus: outside
	// the window, so that it is no click.
	for (int button = 1; button <= NUM_BUTTONS; ++button) {
		if (!heldButtons.IsTaken(button) || activeReceiver == nullptr)
			continue;
		if (menuInFront) {
			// the module's (-1, -1), as its MouseRelease turns renderer positions into its own
			const auto outside = ModulePointer::ToRenderer(-1, -1, globalRendering->viewPosX, globalRendering->viewSizeY);
			luaMenuController->MouseReleaseInFrontOfGame(outside.x, outside.y, button);
		} else
			activeReceiver->MouseRelease(-1, -1, button);
	}
	DropPresses();
}

void CMouseHandler::TakeForMenu(bool fromMatch)
{
	if (fromMatch)
		DropPresses();

	// the match's, which may have set them for its own scene
	cursorScale = 1.0f;
	mouseOverUI = false;
	lastClicked = nullptr;
	lastClickedUnitId = -1;

	Unlock();
}

void CMouseHandler::Unlock()
{
	locked = false;
	wasLocked = false;
	mmbScroll = false;
	ignoreMove = false;
	ShowMouse();
}

void CMouseHandler::MouseWheel(float delta)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (loadingScreenOnly) {
		if (CLoadScreen* screen = CLoadScreen::GetInstance())
			screen->IntroMouseWheel(delta);
		return;
	}
	if (RmlGui::ProcessMouseWheel(delta)) {
		return;
	}
	if (CLuaMenuController::GameBehindMenu()) {
		luaMenuController->MouseWheelInFrontOfGame(delta);
		return;
	}

	if (eventHandler.MouseWheel(delta > 0.0f, delta))
		return;

	if (miniMapMouseWheel && (minimap != nullptr) && minimap->IsInside(mouse->lastx, mouse->lasty)) {
		minimap->MouseWheel(delta > 0.0f, delta);
		return;
	}

	camHandler->GetCurrentController().MouseWheelMove(delta * scrollWheelSpeed);
}


void CMouseHandler::DrawSelectionBox() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	float3 btLeft, btRight, tpLeft, tpRight;

	if (!GetSelectionBoxVertices(btLeft, btRight, tpLeft, tpRight))
		return;

	auto& rb = RenderBuffer::GetTypedRenderBuffer<VA_TYPE_C>();
	auto& sh = rb.GetShader();

	rb.AddVertices({
		{btLeft , cmdColors.mouseBox},
		{btRight, cmdColors.mouseBox},
		{tpRight, cmdColors.mouseBox},
		{tpLeft , cmdColors.mouseBox},
	});

	auto state = GL::SubState(
		DepthTest(GL_FALSE),
		Blending(GL_TRUE),
		BlendFunc((GLenum)cmdColors.MouseBoxBlendSrc(), (GLenum)cmdColors.MouseBoxBlendDst()),
		LineWidth(cmdColors.MouseBoxLineWidth()));

	sh.Enable();

	rb.DrawArrays(GL_LINE_LOOP);

	sh.Disable();
}

int2 CMouseHandler::GetViewMouseCenter() const
{
	return {
		globalRendering->viewPosX + (globalRendering->viewSizeX >> 1),
		                            (globalRendering->viewSizeY >> 1)
	};
}

float3 CMouseHandler::GetCursorCameraDir(int x, int y) const { return (hideCursor? camera->GetDir() : camera->CalcPixelDir(x, y)); }
float3 CMouseHandler::GetWorldMapPos() const
{
	const float3 cameraPos = camera->GetPos();
	const float3 cursorVec = dir * camera->GetFarPlaneDist() * 1.4f;

	const float dist = CGround::LineGroundCol(cameraPos, cameraPos + cursorVec, false);

	if (dist < 0.0f)
		return -OnesVector;

	return ((cameraPos + dir * dist).cClampInBounds());
}

// CALLINFO:
// LuaUnsyncedRead::GetCurrentTooltip
// CTooltipConsole::Draw --> CMouseHandler::GetCurrentTooltip
std::string CMouseHandler::GetCurrentTooltip() const
{
	if (!offscreen) {
		std::string s;

		if (luaInputReceiver->IsAbove(lastx, lasty)) {
			s = luaInputReceiver->GetTooltip(lastx, lasty);

			if (!s.empty())
				return s;
		}

		for (CInputReceiver* recv: CInputReceiver::GetReceivers()) {
			if (recv == nullptr)
				continue;
			if (!recv->IsAbove(lastx, lasty))
				continue;

			s = recv->GetTooltip(lastx, lasty);

			if (!s.empty())
				return s;
		}
	}

	// outside game, neither guiHandler nor quadField exist and TraceRay would crash
	if (guihandler == nullptr)
		return "";

	const std::string& buildTip = guihandler->GetBuildTooltip();

	if (!buildTip.empty())
		return buildTip;

	const float range = camera->GetFarPlaneDist() * 1.4f;
	float dist = 0.0f;

	const CUnit* unit = nullptr;
	const CFeature* feature = nullptr;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		std::int32_t hitUnitId = -1;
		std::int32_t hitFeatureId = -1;
		dist = SimRenderBridge::GuiTraceRaySnapshot(*snap, camera->GetPos(), dir, range, hitUnitId, hitFeatureId, true, false, true);
		if (hitUnitId >= 0) {
			if (const auto* u = snap->FindUnit(hitUnitId); u != nullptr && u->unitDef != nullptr) {
				const int allyTeam = gu->myAllyTeam;
				const bool enemy = !gu->spectatingFullView && u->allyTeam != allyTeam;
				if (enemy && !u->inLosMask.Contains(allyTeam) &&
					!(u->prevLosMask.Contains(allyTeam) && u->contraRadarMask.Contains(allyTeam)))
					return "Enemy unit";

				const UnitDef* definition = enemy && u->unitDef->decoyDef != nullptr
					? u->unitDef->decoyDef : u->unitDef;
				return definition->humanName;
			}
		}
		if (hitFeatureId >= 0) {
			if (const auto* f = snap->FindFeature(hitFeatureId); f != nullptr && f->featureDef != nullptr)
				return f->featureDef->description;
		}
	} else {
		dist = TraceRay::GuiTraceRay(camera->GetPos(), dir, range, nullptr, unit, feature, true, false, true);

		if (unit    != nullptr) return CTooltipConsole::MakeUnitString(unit);
		if (feature != nullptr) return CTooltipConsole::MakeFeatureString(feature);
	}

	const string selTip = selectedUnitsHandler.GetTooltip();

	if (!selTip.empty())
		return selTip;

	if (dist <= range)
		return CTooltipConsole::MakeGroundString(camera->GetPos() + (dir * dist));

	return "";
}


void CMouseHandler::Update()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// Rml is very polite about asking for changes to the cursor
	// so let's make sure it's not ignored!
	if (RmlGui::IsMouseInteractingWith())
		// if the cursor string is empty, then Rml is cedeing control of it
		if (auto& rmlCursor = RmlGui::GetMouseCursor(); !rmlCursor.empty())
			queuedCursorName = rmlCursor;

	SetCursor(queuedCursorName, rebindCursorAfterWarp);
	rebindCursorAfterWarp = false;

	if (!hideCursor) {
		mouse->UpdateCursorCameraDir();

		return;
	}

	const int2 viewMouseCenter = GetViewMouseCenter();

	// smoothly decay scroll{x,y} to zero s.t the cursor arrows
	// indicate magnitude and direction of mouse movement while
	// MMB-scrolling
	scrollx *= 0.9f;
	scrolly *= 0.9f;
	lastx = viewMouseCenter.x;
	lasty = viewMouseCenter.y;

	UpdateCursorCameraDir();

	if (!globalRendering->active)
		return;

	mouseInput->SetPos(viewMouseCenter);
}


void CMouseHandler::WarpMouse(int x, int y)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (locked)
		return;

	lastx = x + globalRendering->viewPosX;
	lasty = y;

	// WarpPos temporarily hides the SDL cursor on Wayland. Rebind the hardware
	// cursor during the next update, after SDL has processed the warp.
	rebindCursorAfterWarp |= mouseInput->SetWarpPos({lastx, lasty});
}


void CMouseHandler::ShowMouse()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (!hideCursor)
		return;

	hideCursor = false;

	SDL_SetRelativeMouseMode(SDL_FALSE);

	// don't use SDL_ShowCursor here since it would cause flickering with hwCursor
	// (by switching between default cursor and later the real one, e.g. `attack`)
	// instead update state and cursor at the same time
	ToggleHwCursor(hardwareCursor);


}

void CMouseHandler::HideMouse()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (hideCursor)
		return;

	hideCursor = true;
	hwHideCursor = true;

	SDL_ShowCursor(SDL_DISABLE);
	// signal that we are only interested in relative motion events when MMB-scrolling
	// this way the mouse position will never change so it is also unnecessary to call
	// SDL_WarpMouseInWindow and handle the associated wart of filtering motion events
	// technically supersedes SDL_ShowCursor as well
	SDL_SetRelativeMouseMode(SDL_TRUE);

	const int2 viewMouseCenter = GetViewMouseCenter();

	scrollx = 0.0f;
	scrolly = 0.0f;
	lastx = viewMouseCenter.x;
	lasty = viewMouseCenter.y;

	mouseInput->SetWMMouseCursor(nullptr);
	mouseInput->SetPos(viewMouseCenter);
}


void CMouseHandler::ToggleMiddleClickScroll()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// the pointer is the menu's: a game behind it cannot take it away
	if (CLuaMenuController::GameBehindMenu())
		return;

	locked = !locked;
	mmbScroll = !mmbScroll;
	ignoreMove = mmbScroll;

	if (locked) {
		HideMouse();
	} else {
		ShowMouse();

		const int2 cursorPos = GetViewMouseCenter();
		lastx = cursorPos.x;
		lasty = cursorPos.y;
		mouseInput->SetWarpPos(cursorPos);
		UpdateCursorCameraDir();
	}
}


void CMouseHandler::ToggleHwCursor(bool enable)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if ((hardwareCursor = enable)) {
		hwHideCursor = true;
	} else {
		mouseInput->SetWMMouseCursor(nullptr);
		SDL_ShowCursor(SDL_DISABLE);
	}

	// force hardware cursor rebinding, otherwise we get a standard b&w cursor
	activeCursorName = "none";
}


/******************************************************************************/

void CMouseHandler::ChangeCursor(const std::string& cmdName, const float scale)
{
	RECOIL_DETAILED_TRACY_ZONE;
	queuedCursorName = cmdName;
	cursorScale = scale;
}


void CMouseHandler::SetCursor(const std::string& cmdName, const bool forceRebind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if ((activeCursorName == cmdName) && !forceRebind)
		return;

	const auto it = cursorCommandMap.find(activeCursorName = cmdName);

	if (it != cursorCommandMap.end()) {
		activeCursorIdx = it->second;
	} else {
		activeCursorIdx = cursorCommandMap[""];
	}

	if (!hardwareCursor || hideCursor)
		return;

	if ((hwHideCursor = !loadedCursors[activeCursorIdx].IsHWValid())) {
		SDL_ShowCursor(SDL_DISABLE);
		mouseInput->SetWMMouseCursor(nullptr);
	} else {
		loadedCursors[activeCursorIdx].BindHwCursor(); // calls SDL_ShowCursor(SDL_ENABLE);
	}
}


void CMouseHandler::UpdateCursors()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// we update all cursors (for the command queue icons)
	for (const auto& element: cursorFileMap) {
		loadedCursors[element.second].Update();
	}
}


void CMouseHandler::UpdateCursorCameraDir()
{
	RECOIL_DETAILED_TRACY_ZONE;
	dir = GetCursorCameraDir(lastx, lasty);
}


void CMouseHandler::DrawScrollCursor(TypedRenderBuffer<VA_TYPE_C>& rb) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	const float scaleL = math::fabs(std::min(0.0f, scrollx)) * crossMoveScale + 1.0f;
	const float scaleT = math::fabs(std::min(0.0f, scrolly)) * crossMoveScale + 1.0f;
	const float scaleR = math::fabs(std::max(0.0f, scrollx)) * crossMoveScale + 1.0f;
	const float scaleB = math::fabs(std::max(0.0f, scrolly)) * crossMoveScale + 1.0f;

	rb.AddVertex({{ 0.00f * scaleT,  1.00f * scaleT, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.33f * scaleT,  0.66f * scaleT, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{-0.33f * scaleT,  0.66f * scaleT, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{ 0.00f * scaleB, -1.00f * scaleB, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.33f * scaleB, -0.66f * scaleB, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{-0.33f * scaleB, -0.66f * scaleB, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{-1.00f * scaleL,  0.00f * scaleL, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{-0.66f * scaleL,  0.33f * scaleL, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{-0.66f * scaleL, -0.33f * scaleL, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{ 1.00f * scaleR,  0.00f * scaleR, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.66f * scaleR,  0.33f * scaleR, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.66f * scaleR, -0.33f * scaleR, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{-0.33f * scaleT,  0.66f * scaleT, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.33f * scaleT,  0.66f * scaleT, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{ 0.00f         ,  0.00f         , 0.0f}, {0.2f, 0.2f, 0.2f,       0.0f}});

	rb.AddVertex({{-0.33f * scaleB, -0.66f * scaleB, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.33f * scaleB, -0.66f * scaleB, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{ 0.00f         ,  0.00f,          0.0f}, {0.2f, 0.2f, 0.2f,       0.0f}});

	rb.AddVertex({{-0.66f * scaleL,  0.33f * scaleL, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{-0.66f * scaleL, -0.33f * scaleL, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{ 0.00f         ,  0.00f         , 0.0f}, {0.2f, 0.2f, 0.2f,       0.0f}});

	rb.AddVertex({{ 0.66f * scaleR, -0.33f * scaleR, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});
	rb.AddVertex({{ 0.66f * scaleR,  0.33f * scaleR, 0.0f}, {1.0f, 1.0f, 1.0f, crossAlpha}});

	rb.AddVertex({{ 0.00f         ,  0.00f         , 0.0f}, {0.2f, 0.2f, 0.2f,       0.0f}});

	// center dot
	rb.AddVertex({{-crossSize * 0.03f,  crossSize * 0.03f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.2f * crossAlpha}});
	rb.AddVertex({{-crossSize * 0.03f, -crossSize * 0.03f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.2f * crossAlpha}});
	rb.AddVertex({{ crossSize * 0.03f, -crossSize * 0.03f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.2f * crossAlpha}});

	rb.AddVertex({{ crossSize * 0.03f, -crossSize * 0.03f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.2f * crossAlpha}});
	rb.AddVertex({{ crossSize * 0.03f,  crossSize * 0.03f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.2f * crossAlpha}});
	rb.AddVertex({{-crossSize * 0.03f,  crossSize * 0.03f, 0.0f}, {1.0f, 1.0f, 1.0f, 1.2f * crossAlpha}});

	rb.DrawArrays(GL_TRIANGLES);
}


void CMouseHandler::DrawFPSCursor(TypedRenderBuffer<VA_TYPE_C>& rb) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	constexpr int stepNumHalf = 2;

	const float wingHalf = math::PI * 0.111111f;
	const float step = wingHalf / stepNumHalf;

	for (float angle = 0.0f; angle < math::TWOPI; angle += (math::TWOPI * 0.333333f)) {
		for (int i = -stepNumHalf; i < stepNumHalf; i++) {
			rb.AddVertex({{0.1f * fastmath::sin(angle                 ), 0.1f * fastmath::cos(angle                 ), 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}});
			rb.AddVertex({{0.8f * fastmath::sin(angle + (i    ) * step), 0.8f * fastmath::cos(angle + (i    ) * step), 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}});
			rb.AddVertex({{0.8f * fastmath::sin(angle + (i + 1) * step), 0.8f * fastmath::cos(angle + (i + 1) * step), 0.0f}, {1.0f, 1.0f, 1.0f, 0.5f}});
		}
	}

	rb.Submit(GL_TRIANGLES);
}


void CMouseHandler::DrawCursor()
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(activeCursorIdx != -1);

	// not for a game behind the menu: it takes no commands, and may be half loaded
	if (guihandler != nullptr && !CLuaMenuController::GameBehindMenu())
		guihandler->DrawCentroidCursor();

	if (locked) {
		// draw procedural cursor if center-locked
		if (crossSize > 0.0f) {
			const float xscale = crossSize * globalRendering->pixelX;
			const float yscale = crossSize * globalRendering->pixelY;

			glPushMatrix();
			glTranslatef(0.5f - globalRendering->pixelX * 0.5f, 0.5f - globalRendering->pixelY * 0.5f, 0.0f);
			glScalef(xscale, yscale, 1.0f);

			auto& rb = RenderBuffer::GetTypedRenderBuffer<VA_TYPE_C>();
			auto& sh = rb.GetShader();

			sh.Enable();

			if (gu->fpsMode) {
				DrawFPSCursor(rb);
			} else {
				DrawScrollCursor(rb);
			}

			sh.Disable();

			glPopMatrix();
		}

		return;
	}

	if (hideCursor)
		return;

	if (hardwareCursor && loadedCursors[activeCursorIdx].IsHWValid()) {
		loadedCursors[activeCursorIdx].UpdateHwCursor();
		return;
	}

	// draw the 'software' cursor
	if (cursorScale >= 0.0f) {
		loadedCursors[activeCursorIdx].Draw(lastx, lasty, cursorScale);
		return;
	}

	// hovered minimap, show default cursor and draw `special` cursor scaled-down bottom right of the default one
	const size_t normalCursorIndex = cursorFileMap["cursornormal"];

	if (normalCursorIndex == 0) {
		loadedCursors[activeCursorIdx].Draw(lastx, lasty, -cursorScale);
		return;
	}

	CMouseCursor& normalCursor = loadedCursors[normalCursorIndex];
	normalCursor.Draw(lastx, lasty, 1.0f);

	if (activeCursorIdx == normalCursorIndex)
		return;

	loadedCursors[activeCursorIdx].Draw(lastx + normalCursor.GetMaxSizeX(), lasty + normalCursor.GetMaxSizeY(), -cursorScale);
}


bool CMouseHandler::AssignMouseCursor(
	const std::string& cmdName,
	const std::string& fileName,
	CMouseCursor::HotSpot hotSpot,
	bool overwrite
) {
	RECOIL_DETAILED_TRACY_ZONE;
	const auto  cmdIt = cursorCommandMap.find(cmdName);
	const auto fileIt = cursorFileMap.find(fileName);

	const bool haveCmd  = ( cmdIt != cursorCommandMap.end());
	const bool haveFile = (fileIt != cursorFileMap.end());

	// already assigned a cursor for this command
	if (haveCmd && !overwrite)
		return false;

	// cursor is already loaded but not assigned, reuse it
	if (haveFile) {
		cursorCommandMap[cmdName] = fileIt->second;
		return true;
	}

	const size_t numLoadedCursors = loadedCursors.size();
	const size_t commandCursorIdx = haveCmd? cmdIt->second: numLoadedCursors + 1;

	// assign the new cursor and remap indices
	loadedCursors.emplace_back(fileName, hotSpot);

	// a loaded cursor can be invalid, but if so the command will not be mapped to it
	// allows Lua code to replace the cursor by a valid one later and do reassignment
	// cursorCommandMap[cmdName] = (loadedCursors[numLoadedCursors].IsValid())? numLoadedCursors: commandCursorIdx;
	cursorFileMap[fileName] = numLoadedCursors;

	if (loadedCursors[numLoadedCursors].IsValid())
		cursorCommandMap[cmdName] = numLoadedCursors;

	// switch to the null-cursor if our active one is being (re)assigned
	if (activeCursorIdx == commandCursorIdx)
		SetCursor("none", true);

	return (loadedCursors[numLoadedCursors].IsValid());
}

bool CMouseHandler::ReplaceMouseCursor(
	const string& oldName,
	const string& newName,
	CMouseCursor::HotSpot hotSpot
) {
	RECOIL_DETAILED_TRACY_ZONE;
	const auto fileIt = cursorFileMap.find(oldName);

	if (fileIt == cursorFileMap.end())
		return false;

	const auto* loadedCursor = loadedCursors.data() + fileIt->second;

	if (newName == loadedCursor->GetName() && hotSpot == loadedCursor->GetHotSpot()) //same
		return true;

	CMouseCursor newCursor = CMouseCursor(newName, hotSpot);

	// a replacement that loaded no frames draws nothing, so this silently turns
	// a working cursor invisible. Whether the engine should refuse it is a
	// behaviour question, since content may rely on it to hide the cursor.
	if (!newCursor.IsValid())
		LOG_L(L_WARNING, "[MouseHandler::%s] replacement \"%s\" for \"%s\" has no frames, the cursor will draw nothing", __func__, newName.c_str(), oldName.c_str());

	// replace here so SetCursor() operates with new CMouseCursor() object
	// hold on the destruction of old CMouseCursor() in this place. Otherwise bad things will happen.
	std::swap(loadedCursors.at(fileIt->second), newCursor);

	// update current cursor if necessary
	if (activeCursorIdx == fileIt->second)
		SetCursor(activeCursorName, true);

	newCursor = {}; //now it's safe to kill old cursor
	return (loadedCursors[activeCursorIdx].IsValid());
}


/******************************************************************************/

void CMouseHandler::ConfigNotify(const std::string& key, const std::string& value)
{
	RECOIL_DETAILED_TRACY_ZONE;
	ConfigUpdate();
}

void CMouseHandler::ConfigUpdate()
{
	RECOIL_DETAILED_TRACY_ZONE;
	dragScrollThreshold = configHandler->GetFloat("MouseDragScrollThreshold");
	dragSelectionThreshold = configHandler->GetInt("MouseDragSelectionThreshold");
	dragBoxCommandThreshold = configHandler->GetInt("MouseDragBoxCommandThreshold");
	dragCircleCommandThreshold = configHandler->GetInt("MouseDragCircleCommandThreshold");
	dragFrontCommandThreshold = configHandler->GetInt("MouseDragFrontCommandThreshold");
	invertMouse = configHandler->GetBool("InvertMouse");
	miniMapMouseWheel = configHandler->GetBool("MiniMapMouseWheel");
	scrollWheelSpeed = configHandler->GetFloat("ScrollWheelSpeed");

	crossSize = configHandler->GetFloat("CrossSize");
	crossAlpha = configHandler->GetFloat("CrossAlpha");
	crossMoveScale = configHandler->GetFloat("CrossMoveScale") * 0.005f;

	doubleClickTime = configHandler->GetFloat("DoubleClickTime") / 1000.0f;
}
