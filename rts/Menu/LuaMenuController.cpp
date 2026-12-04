/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LuaMenuController.h"

#include <SDL.h>

#include "Game/GlobalUnsynced.h"
#include "Game/UI/InfoConsole.h"
#include "Game/UI/MouseHandler.h"
#include "Game/UI/KeyCodes.h"
#include "Game/UI/ScanCodes.h"
#include "Rendering/GL/myGL.h"
#include "Lua/LuaInputReceiver.h"
#include "Game/Game.h"
#include "Game/GameSetup.h"
#include "Lua/LuaMenu.h"
#include "NativeInterface/api/Callins.h"
#include "Rml/Backends/RmlUi_Backend.h"
#include "System/Config/ConfigHandler.h"
#include "System/EventHandler.h"
#include "System/FileSystem/VFSHandler.h"
#include "System/SafeUtil.h"
#include "System/Log/ILog.h"
#include "System/LogOutput.h"
#include "WasmInterface/core/host/WasmCoreCallinId.h"
#include "WasmInterface/runtime/WasmEnvironment.h"
#include "WasmInterface/standalone/WasmStandaloneEnvironment.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"

#include "System/Misc/TracyDefs.h"

CONFIG(std::string, DefaultLuaMenu).defaultValue("").description("Sets the default menu to be used when spring is started.");

CONFIG(bool, RequireLuaMenu).defaultValue(false).description("When a menu archive is given (-menu or DefaultLuaMenu) and none of its menus load, stop with an error naming the cause instead of opening the engine's default menu.");

CLuaMenuController* luaMenuController = nullptr;
static std::string activeMenuArchive;

const std::string& CLuaMenuController::ActiveArchive() { return activeMenuArchive; }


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

	// LuaMenu might have failed to load, making the controller deadweight
	if (luaMenu == nullptr && !HasWasmMenu())
		return false;

	assert(Valid());
	activeController = luaMenuController;
	RmlGui::SetMenuActive(true);

	mouse->ShowMouse();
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

void CLuaMenuController::ResizeEvent()
{
	eventHandler.ViewResize();
}

bool CLuaMenuController::Update()
{
	ZoneScoped;

	// we should not become the active controller unless this holds (see ::Activate)
	assert(luaMenu != nullptr || HasWasmMenu());

	eventHandler.CollectGarbage(false);
	infoConsole->PushNewLinesToEventHandler();
	mouse->Update();
	mouse->UpdateCursors();
	eventHandler.Update();
	if (m_wasmEnv)
		m_wasmEnv->Update();
	RmlGui::Update();
	// calls IsAbove
	mouse->GetCurrentTooltip();

	return true;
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

bool CLuaMenuController::GameBehindMenu()
{
	return game != nullptr && gameSetup != nullptr && gameSetup->behindMenu &&
		luaMenuController != nullptr && luaMenuController->Valid() && luaMenuController->HasWasmMenu();
}

void CLuaMenuController::UpdateInFrontOfGame()
{
	// eventHandler.Update() (the game's) already delivers the menu module's Update callin;
	// the menu's own Wasm system still needs its frame (jobs, deferred work).
	if (m_wasmEnv)
		m_wasmEnv->Update();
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
	if (m_wasmEnv)
		m_wasmEnv->DrawScreen();
}

void CLuaMenuController::FrameWhileGameLoads(bool takeInput)
{
	if (m_wasmEnv == nullptr)
		return;

	// The menu's documents, not the loading game's, for this frame only: the game's contexts and
	// assets keep the phase they are loaded in (RmlGui::SetMenuOverLoadingGame).
	RmlGui::SetMenuOverLoadingGame(true);

	if (takeInput) {
		// Keyboard and mouse only; window and quit events stay queued for the main loop.
		SDL_PumpEvents();
		SDL_Event events[64];
		int count = 0;
		while ((count = SDL_PeepEvents(events, 64, SDL_GETEVENT, SDL_KEYDOWN, SDL_MOUSEWHEEL)) > 0) {
			for (int i = 0; i < count; ++i) {
				const SDL_Event& event = events[i];
				switch (event.type) {
					case SDL_KEYDOWN:
						KeyPressedInFrontOfGame(CKeyCodes::GetNormalizedSymbol(event.key.keysym.sym),
							CScanCodes::GetNormalizedSymbol(event.key.keysym.scancode), event.key.repeat != 0);
						break;
					case SDL_KEYUP:
						KeyReleasedInFrontOfGame(CKeyCodes::GetNormalizedSymbol(event.key.keysym.sym),
							CScanCodes::GetNormalizedSymbol(event.key.keysym.scancode));
						break;
					case SDL_TEXTINPUT:
						TextInputInFrontOfGame(event.text.text);
						break;
					case SDL_MOUSEMOTION: {
						const Uint32 held = event.motion.state;
						const int button = (held & SDL_BUTTON_LMASK) ? SDL_BUTTON_LEFT
							: (held & SDL_BUTTON_RMASK) ? SDL_BUTTON_RIGHT
							: (held & SDL_BUTTON_MMASK) ? SDL_BUTTON_MIDDLE : 0;
						RmlGui::ProcessMouseMove(event.motion.x, event.motion.y, event.motion.xrel, event.motion.yrel, button);
					} break;
					case SDL_MOUSEBUTTONDOWN:
						RmlGui::ProcessMousePress(event.button.x, event.button.y, event.button.button);
						break;
					case SDL_MOUSEBUTTONUP:
						RmlGui::ProcessMouseRelease(event.button.x, event.button.y, event.button.button);
						break;
					case SDL_MOUSEWHEEL:
						RmlGui::ProcessMouseWheel(float(event.wheel.y));
						break;
					default:
						break;
				}
			}
			if (count < 64)
				break;
		}
	}

	m_wasmEnv->Update();
	m_wasmEnv->UpdateCallin();
	RmlGui::Update();

	ClearScreen();
	m_wasmEnv->DrawScreen();
	RmlGui::RenderFrame();
	m_wasmEnv->DrawScreenPost();

	RmlGui::SetMenuOverLoadingGame(false);
}

void CLuaMenuController::TextInputInFrontOfGame(const std::string& utf8Text)
{
	if (RmlGui::ProcessTextInput(utf8Text))
		return;
	if (m_wasmEnv)
		m_wasmEnv->TextInput(utf8Text);
}


// --- Wasm menu support ---

void CLuaMenuController::InitWasmMenu()
{
	m_wasmEnv = WasmStandaloneEnvironment::Create();
	// Prefer the native menu when both package forms are present. Loading both
	// would dispatch every menu event twice and create duplicate Rml contexts.
	if (!m_wasmEnv->TryLoadNativeDLL("WasmMenu/NativeMenu"))
		m_wasmEnv->LoadManifest("WasmMenu/manifest.json");
	m_wasmEnv->EnsureEventClient();
}

void CLuaMenuController::ReloadWasmMenu()
{
	m_wasmEnv.reset();
	InitWasmMenu();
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
	if (!WasmInterfaceSystem::DispatchActiveCoreCallin(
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
	if (!WasmInterfaceSystem::DispatchActiveCoreCallin(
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
	if (!WasmInterfaceSystem::DispatchActiveCoreCallin(
			CoreCallinOf("AllowDraw"), &query, false, &result, handled, error)) {
		if (!error.empty())
			LOG_L(L_ERROR, "WasmMenu AllowDraw failed: %s", error.c_str());
		return true;
	}
	return result.value;
}
