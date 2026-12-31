/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LuaMenuController.h"

#include "Game/GameSetup.h"
#include "Game/GlobalUnsynced.h"
#include "Game/UI/InfoConsole.h"
#include "Game/UI/MouseHandler.h"
#include "Lua/LuaInputReceiver.h"
#include "Game/Game.h"
#include "Game/ClientSetup.h"
#include "Game/LoadScreen.h"
#include "Lua/LuaMenu.h"
#include "Lua/LuaOpenGL.h"
#include "NativeInterface/api/Callins.h"
#include "Rml/Backends/RmlUi_Backend.h"
#include "System/Config/ConfigHandler.h"
#include "System/EventHandler.h"
#include "System/FileSystem/ArchiveScanner.h"
#include "System/FileSystem/VFSHandler.h"
#include "System/SafeUtil.h"
#include "System/Log/ILog.h"
#include "System/LogOutput.h"
#include "System/SpringExitCode.h"
#include "WasmInterface/core/host/WasmCoreCallinId.h"
#include "WasmInterface/runtime/WasmEnvironment.h"
#include "WasmInterface/standalone/WasmStandaloneEnvironment.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"

#include "System/Misc/TracyDefs.h"

#include <utility>

CONFIG(std::string, DefaultLuaMenu).defaultValue("").description("Sets the default menu to be used when spring is started.");

CONFIG(bool, RequireLuaMenu).defaultValue(false).description("When a menu archive is given (-menu or DefaultLuaMenu) and none of its menus load, stop with an error naming the cause instead of opening the engine's default menu.");

CLuaMenuController* luaMenuController = nullptr;
static std::string activeMenuArchive;
static std::string activeMenuGameDataId;

const std::string& CLuaMenuController::ActiveArchive() { return activeMenuArchive; }
const std::string& CLuaMenuController::ActiveGameDataId() { return activeMenuGameDataId; }


CLuaMenuController::CLuaMenuController(const std::string& menuName)
	: menuArchive(menuName)
	, lastDrawFrameTime(spring_gettime())
{
	if (!Valid())
		menuArchive = configHandler->GetString("DefaultLuaMenu");

	// create LuaMenu if necessary
	if (!Valid())
		return;

	activeMenuArchive = menuArchive;
	activeMenuGameDataId = archiveScanner->GetArchiveData(menuArchive).GetGameDataId();
	Reset();
	CLuaMenu::LoadFreeHandler();
}

CLuaMenuController::~CLuaMenuController()
{
	CLuaMenu::FreeHandler();
	m_wasmEnv.reset();
}


bool CLuaMenuController::Reset()
{
	// the game that ran is gone (SpringApp::Reload); the next one decides for itself
	menuWasInFront |= std::exchange(gameBehindMenu, false);

	if (!Valid()) {
		// if no LuaMenu, cursor will not be updated (again) until game exists so force a reset
		// calling ReloadCursors here is not possible since no archives are loaded at this point
		mouse->ResetCursor();
		return false;
	}

	LOG("[LuaMenuController::%s] using menu archive \"%s\"", __func__, menuArchive.c_str());

	// lock should not be needed here, but does no harm either
	vfsHandler->GrabLock();
	vfsHandler->SetName("LuaMenuVFS");
	vfsHandler->AddArchiveWithDeps(menuArchive, false);
	vfsHandler->SetName("SpringVFS");
	vfsHandler->FreeLock();

	mouse->ReloadCursors();
	if (m_wasmEnv == nullptr) {
		RmlGui::SetMenuActive(true);
		InitWasmMenu();
	} else {
		m_wasmEnv->EnsureEventClient();
	}
	return true;
}

bool CLuaMenuController::Activate(const std::string& msg)
{
	LOG("[LuaMenuController::%s(msg=\"%s\")] luaMenu=%p", __func__, msg.c_str(), luaMenu);

	RmlGui::SetMenuActive(true);

	// The menu's module may have stopped during the match, where its frame does not run.
	if (EndAfterMenuFault())
		return true;
	// LuaMenu might have failed to load, making the controller deadweight
	if (luaMenu == nullptr && !HasWasmMenu())
		return false;

	assert(Valid());
	activeController = luaMenuController;
	gameBehindMenu = false;
	menuWasInFront = false;
	RmlGui::SetMenuActive(true);

	mouse->Unlock();
	if (luaMenu != nullptr)
		luaMenu->ActivateMenu(msg);
	DispatchWasmActivateMenu(msg);
	return true;
}

bool CLuaMenuController::ActivateInstance(const std::string& msg)
{
	return (luaMenuController->Valid() && luaMenuController->Activate(msg));
}

std::string CLuaMenuController::FailureMessage() const
{
	std::string message = "The menu \"" + menuArchive + "\" did not load.\n\n";
	if (m_wasmEnv != nullptr)
		message += m_wasmEnv->LastError();
	message += "\nLog: " + logOutput.GetFilePath();
	return message;
}

std::string CLuaMenuController::StoppedMessage() const
{
	// A Lua menu beside the module goes on without it, but not in front of a game: there the module alone
	// draws and takes input.
	const std::string reason = (m_wasmEnv != nullptr && (luaMenu == nullptr || gameBehindMenu)) ? m_wasmEnv->StoppedReason() : "";
	if (reason.empty())
		return "";
	// what happened and what to do first, the technical part last
	return "The menu stopped working and the program closed. You can start it again.\n\nLog: " +
		logOutput.GetFilePath() + "\n\n" + menuArchive + ": " + reason;
}

void CLuaMenuController::ResizeEvent()
{
	eventHandler.ViewResize();
}

bool CLuaMenuController::Update()
{
	ZoneScoped;

	// The module may have stopped since the last frame's update, in its draw or an input event.
	if (EndAfterMenuFault())
		return false;
	// we should not become the active controller unless this holds (see ::Activate)
	assert(luaMenu != nullptr || HasWasmMenu());

	eventHandler.CollectGarbage(false);
	infoConsole->PushNewLinesToEventHandler();
	mouse->Update();
	mouse->UpdateCursors();
	eventHandler.Update();
	UpdateWasmMenu();
	RmlGui::Update();
	// calls IsAbove
	mouse->GetCurrentTooltip();

	// nothing to draw with a menu that stopped just now
	return !EndAfterMenuFault() && !gu->globalQuit;
}

bool CLuaMenuController::Draw()
{
	// we should not become the active controller unless this holds (see ::Activate)
	assert(luaMenu != nullptr || HasWasmMenu());

	// render if global rendering active + menu allows it, and at least once per 30s
	bool allowDraw = globalRendering->active;
	if (allowDraw) {
		if (luaMenu != nullptr)
			allowDraw = luaMenu->AllowDraw();
		allowDraw = allowDraw && WasmAllowDraw();
	}
	const bool forceDraw = ((spring_gettime() - lastDrawFrameTime).toSecsi() > 30);

	if (allowDraw || forceDraw) {
		globalRendering->drawFrame = std::max(1U, globalRendering->drawFrame + 1);
		ClearScreen();

		eventHandler.DrawGenesis();
		eventHandler.DrawScreen();
		RmlGui::RenderFrame();
		mouse->DrawCursor();
		eventHandler.DrawScreenPost();

		lastDrawFrameTime = spring_gettime();
		return true;
	}

	spring_msecs(10).sleep(true); // no draw needed, sleep a bit
	return false;
}


int CLuaMenuController::KeyReleased(int keyCode, int scanCode)
{
	if (RmlGui::ProcessKeyReleased(keyCode, scanCode))
		return 0;
	luaInputReceiver->KeyReleased(keyCode, scanCode);
	return 0;
}

int CLuaMenuController::KeyPressed(int keyCode, int scanCode, bool isRepeat)
{
	if (RmlGui::ProcessKeyPressed(keyCode, scanCode, isRepeat))
		return 0;
	luaInputReceiver->KeyPressed(keyCode, scanCode, isRepeat);
	return 0;
}

int CLuaMenuController::TextInput(const std::string& utf8Text)
{
	if (RmlGui::ProcessTextInput(utf8Text))
		return 0;
	eventHandler.TextInput(utf8Text);
	return 0;
}

int CLuaMenuController::TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length)
{
	eventHandler.TextEditing(utf8Text, start, length);
	return 0;
}


// --- A game behind the menu ---

void CLuaMenuController::DecideGameBehindMenu(const ClientSetup& setup)
{
	const bool wasInFront = std::exchange(menuWasInFront, false);
	gameBehindMenu = setup.HostsBehindMenu(
		luaMenuController != nullptr && luaMenuController->Valid() && luaMenuController->HasWasmMenu());

	// The menu is in front from here on, also after a match, which had hidden it; presses it holds
	// from in front of the last game stay its own.
	if (gameBehindMenu) {
		mouse->TakeForMenu(!RmlGui::IsMenuActive());
		RmlGui::SetMenuActive(true);
	} else {
		// a match takes over from the menu: what the menu holds is not a press in the match, and
		// its documents' drags end now, while they are the ones that take input
		if (wasInFront) {
			mouse->AbandonPresses(true);
			RmlGui::EndPointerGestures();
		}
		if (setup.behindMenu)
			LOG_L(L_WARNING, "[LuaMenuController::%s] BehindMenu ignored: it needs a new game hosted here (no client, replay or saved game) and a menu with a module", __func__);
	}
}

void CLuaMenuController::UpdateInFrontOfGame()
{
	// eventHandler.Update() (the game's) already delivers the menu module's Update callin;
	// the menu's own Wasm system still needs its frame (jobs, deferred work).
	UpdateWasmMenu();
}

void CLuaMenuController::KeyPressedInFrontOfGame(int keyCode, int scanCode, bool isRepeat)
{
	if (RmlGui::ProcessKeyPressed(keyCode, scanCode, isRepeat))
		return;
	if (m_wasmEnv)
		m_wasmEnv->KeyPress(keyCode, scanCode, isRepeat);
}

void CLuaMenuController::KeyReleasedInFrontOfGame(int keyCode, int scanCode)
{
	if (RmlGui::ProcessKeyReleased(keyCode, scanCode))
		return;
	if (m_wasmEnv)
		m_wasmEnv->KeyRelease(keyCode, scanCode);
}

void CLuaMenuController::DrawScreenInFrontOfGame()
{
	if (m_wasmEnv == nullptr)
		return;

	// the state eventHandler.DrawScreen gives its clients
	LuaOpenGL::EnableDrawScreen();
	m_wasmEnv->DrawScreen();
	LuaOpenGL::DisableDrawScreen();
}

void CLuaMenuController::FrameWhileGameLoads()
{
	if (m_wasmEnv == nullptr)
		return;

	// The menu's documents, not the loading game's: the game's contexts and assets keep the
	// phase they are loaded in (RmlGui::SetMenuOverLoadingGame). Input reaches the menu through
	// the usual handlers, from the loading screen's event pumps (spring::UnfreezeSpring).
	const bool over = RmlGui::IsMenuOverLoadingGame();
	RmlGui::SetMenuOverLoadingGame(true);

	mouse->Update();
	mouse->UpdateCursors();
	UpdateWasmMenu();
	m_wasmEnv->UpdateCallin();
	RmlGui::Update();

	DrawWithoutGame();

	RmlGui::SetMenuOverLoadingGame(over);
}

void CLuaMenuController::DrawWithoutGame()
{
	if (m_wasmEnv == nullptr)
		return;

	ClearScreen();
	DrawScreenInFrontOfGame();
	RmlGui::RenderFrame();
	mouse->DrawCursor();
	LuaOpenGL::EnableDrawScreenPost();
	m_wasmEnv->DrawScreenPost();
	LuaOpenGL::DisableDrawScreenPost();
}

void CLuaMenuController::TextInputInFrontOfGame(const std::string& utf8Text)
{
	if (RmlGui::ProcessTextInput(utf8Text))
		return;
	if (m_wasmEnv)
		m_wasmEnv->TextInput(utf8Text);
}

void CLuaMenuController::TextEditingInFrontOfGame(const std::string& utf8Text, unsigned int start, unsigned int length)
{
	if (m_wasmEnv)
		m_wasmEnv->TextEditing(utf8Text, start, length);
}

bool CLuaMenuController::MousePressInFrontOfGame(int x, int y, int button)
{
	return m_wasmEnv != nullptr && m_wasmEnv->MousePress(x, y, button);
}

void CLuaMenuController::MouseReleaseInFrontOfGame(int x, int y, int button)
{
	if (m_wasmEnv != nullptr)
		m_wasmEnv->MouseRelease(x, y, button);
}

void CLuaMenuController::MouseMoveInFrontOfGame(int x, int y, int dx, int dy, int button)
{
	if (m_wasmEnv != nullptr)
		m_wasmEnv->MouseMove(x, y, dx, dy, button);
}

bool CLuaMenuController::MouseWheelInFrontOfGame(float delta)
{
	return m_wasmEnv != nullptr && m_wasmEnv->MouseWheel(delta > 0.0f, delta);
}


// --- Wasm menu support ---

void CLuaMenuController::InitWasmMenu()
{
	m_wasmEnv = WasmStandaloneEnvironment::Create();
	if (!m_wasmEnv->TryLoadNativeDLL("WasmMenu/NativeMenu"))
		m_wasmEnv->LoadManifest("WasmMenu/manifest.json");
	m_wasmEnv->EnsureEventClient();
}

void CLuaMenuController::UpdateWasmMenu()
{
	if (m_wasmEnv == nullptr)
		return;
	m_wasmEnv->Update();
	// a Lua menu goes on without it, and gets the input
	if (luaMenu != nullptr && !gameBehindMenu)
		m_wasmEnv->RetireStoppedNativeModule();
	EndAfterMenuFault();
}

bool CLuaMenuController::EndAfterMenuFault()
{
	if (StoppedMessage().empty())
		return false;
	if (!gu->globalQuit) {
		LOG_L(L_ERROR, "Ending the program after a menu module fault");
		spring::exitCode = spring::EXIT_CODE_FAILURE;
		gu->globalQuit = true;
	}
	return true;
}

bool CLuaMenuController::ReloadIntoMenu(const std::string& msg)
{
	if (luaMenuController == nullptr || !luaMenuController->HasMenu())
		return false;

	returnMessage = msg;
	gameSetup->reloadScript.clear();
	gu->globalReload = true;
	return true;
}

bool CLuaMenuController::HasMenu() const
{
	return Valid() && (luaMenu != nullptr || HasWasmMenu());
}

bool CLuaMenuController::HasWasmMenu() const
{
	return m_wasmEnv && (m_wasmEnv->HasModules(WasmEnvironment::Menu) ||
		m_wasmEnv->HasNativeModule());
}

void CLuaMenuController::DispatchWasmActivateMenu(const std::string& msg)
{
	if (!m_wasmEnv)
		return;
	if (!m_wasmEnv->HasModules(WasmEnvironment::Menu)) {
		m_wasmEnv->ActivateMenu(msg);
		return;
	}
	ActivateMenuQuery query = {
		.message = msg.c_str(),
		.messageLength = static_cast<uint32_t>(msg.size()),
	};
	bool handled = false;
	std::string error;
	if (!m_wasmEnv->GetWasmSystem()->DispatchOwnCoreCallin(
			CoreCallinOf("ActivateMenu"), &query, false, nullptr, handled, error)) {
		if (!error.empty())
			LOG_L(L_ERROR, "WasmMenu ActivateMenu failed: %s", error.c_str());
	}
}

void CLuaMenuController::DispatchWasmActivateGame()
{
	if (!m_wasmEnv)
		return;
	if (!m_wasmEnv->HasModules(WasmEnvironment::Menu)) {
		m_wasmEnv->ActivateGame();
		return;
	}
	SimpleCallinQuery query = {};
	bool handled = false;
	std::string error;
	if (!m_wasmEnv->GetWasmSystem()->DispatchOwnCoreCallin(
			CoreCallinOf("ActivateGame"), &query, false, nullptr, handled, error)) {
		if (!error.empty())
			LOG_L(L_ERROR, "WasmMenu ActivateGame failed: %s", error.c_str());
	}
}

bool CLuaMenuController::WasmAllowDraw()
{
	if (!m_wasmEnv || !m_wasmEnv->HasModules(WasmEnvironment::Menu))
		return true;
	SimpleCallinQuery query = {};
	BoolCallinResult result = {.error = nullptr, .value = true};
	bool handled = false;
	std::string error;
	if (!m_wasmEnv->GetWasmSystem()->DispatchOwnCoreCallin(
			CoreCallinOf("AllowDraw"), &query, false, &result, handled, error)) {
		if (!error.empty())
			LOG_L(L_ERROR, "WasmMenu AllowDraw failed: %s", error.c_str());
		return true;
	}
	return result.value;
}
