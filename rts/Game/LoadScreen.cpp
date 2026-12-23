/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <SDL.h>
#include <algorithm>
#include <functional>
#include <utility>

#include "Rendering/GL/myGL.h"
#include "LoadScreen.h"
#include "Game.h"
#include "GlobalUnsynced.h"
#include "LoadingState.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/UI/MouseHandler.h"
#include "ExternalAI/SkirmishAIHandler.h"
#include "Lua/LuaIntro.h"
#include "Lua/LuaMenu.h"
#include "Lua/LuaOpenGL.h"
#include "Menu/LuaMenuController.h"
#include "Game/PreGame.h"
#include "NativeInterface/api/Callins.h"
#include "NativeInterface/NativeModulePath.h"
#include "Rml/Backends/RmlUi_Backend.h"
#include "WasmInterface/core/host/WasmCoreCallinId.h"
#include "WasmInterface/runtime/WasmEnvironment.h"
#include "WasmInterface/standalone/WasmStandaloneEnvironment.h"
#include "Sim/Misc/ModInfo.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"
#include "Map/MapInfo.h"
#include "Rendering/Fonts/glFont.h"
#include "Rendering/BootScreen.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/Textures/NamedTextures.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Path/IPathManager.h"
#include "System/Config/ConfigHandler.h"
#include "System/Exceptions.h"
#include "System/Sync/FPUCheck.h"
#include "System/Log/ILog.h"
#include "System/LogOutput.h"
#include "Net/Protocol/NetProtocol.h"
#include "System/Misc/UnfreezeSpring.h"
#include "System/Matrix44f.h"
#include "System/SafeUtil.h"
#include "System/FileSystem/FileHandler.h"
#include "System/Platform/Watchdog.h"
#include "System/Platform/Threading.h"
#include "System/Sound/ISound.h"
#include "System/Sound/ISoundChannels.h"
#include "System/LoadLock.h"
#include "System/LoadingPump.h"
#include "System/MemoryOverride.hpp"

#if !defined(HEADLESS) && !defined(NO_SOUND)
#include "System/Sound/OpenAL/EFX.h"
#include "System/Sound/OpenAL/EFXPresets.h"
#endif

#include <vector>

#include "System/Misc/TracyDefs.h"

CONFIG(int, LoadingMT)
	.description("Experimental option to load the game in separate thread. Expect visual glitches, crashes and deadlocks")
	.defaultValue(0)
	.safemodeValue(0);


CLoadScreen* CLoadScreen::singleton = nullptr;

// A long step redraws PUMP_INTERVAL_MS after the last draw ended, so at up to 50 Hz, or where draws
// take longer than SLOW_DRAW_MS, after three times as long, at most SLOW_WAIT_MS.
static constexpr unsigned PUMP_INTERVAL_MS = 20;
static constexpr unsigned SLOW_DRAW_MS = 40;
static constexpr unsigned SLOW_WAIT_MS = 500;

static bool PumpLoadScreen(bool draw)
{
	loading::Beat();
	CLoadScreen* screen = CLoadScreen::GetInstance();
	return screen != nullptr && Threading::IsMainThread() && screen->Pump(draw);
}

static void PostLoadProgress(const char* text)
{
	CLoadScreen* screen = CLoadScreen::GetInstance();
	if (screen == nullptr || text == nullptr)
		return;

	loading::SetStep(text);
	screen->SetLoadProgress(text);
	if (Threading::IsMainThread())
		screen->Pump(true);
	else
		screen->YieldToDraw();
}

CLoadScreen::CLoadScreen(std::string&& _mapFileName, std::string&& _modFileName, ILoadSaveHandler* _saveFile)
	: saveFile(_saveFile)

	, mapFileName(std::move(_mapFileName))
	, modFileName(std::move(_modFileName))

	, mtLoading(true)
	, lastDrawTime(0)
{
}

// While a thread loads the game, the window's input is this screen's alone. Keys and text come here
// as to any active controller.
void CLoadScreen::SuspendGameInput(bool suspend)
{
	RmlGui::SetInputSuspended(suspend);
	if (mouse != nullptr)
		mouse->SetLoadingScreenOnly(suspend);
}

CLoadScreen::~CLoadScreen()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// Kill() must have been called first, such that the loading
	// thread can not access singleton while its dtor is running
	assert(!gameLoadThread.joinable());

	if (clientNet != nullptr)
		clientNet->KeepUpdating(false);
	if (netHeartbeatThread.joinable())
		netHeartbeatThread.join();

	// the loading thread is gone (Kill)
	SuspendGameInput(false);

	if (!gu->globalQuit) {
		activeController = game;
		if (CLuaMenuController::GameBehindMenu()) {
			// The menu stays in front of a game started behind it, and is not told a game
			// began: its documents keep drawing over the world and keep the input.
			RmlGui::SetMenuPhase(true);
		} else {
			RmlGui::SetMenuActive(false);

			if (luaMenu != nullptr)
				luaMenu->ActivateGame();
			if (luaMenuController != nullptr)
				luaMenuController->DispatchWasmActivateGame();
		}
	}

	if (activeController == this)
		activeController = nullptr;
}


bool CLoadScreen::Init()
{
	RECOIL_DETAILED_TRACY_ZONE;
	activeController = this;
	loading::Begin();

	// When calling this function, mod archives have to be loaded
	// and gu->myPlayerNum has to be set.
	skirmishAIHandler.LoadPreGame();


#ifdef HEADLESS
	mtLoading = false;
#else
	const int mtCfg = configHandler->GetInt("LoadingMT");
	// user override
	mtLoading = (mtCfg > 0);
#endif


	// Create a thread during the loading that pings the host/server, so it knows that this client is still alive/loading
	clientNet->KeepUpdating(true);

	netHeartbeatThread = spring::thread(Threading::CreateNewThread(std::bind(&CNetProtocol::UpdateLoop, clientNet)));
	try {
		game = new CGame(mapFileName, modFileName, saveFile);
	} catch (...) {
		// CGame publishes itself before parsing startup content. Its destructor is
		// not called when construction fails, so do not leave a dangling global.
		game = nullptr;
		throw;
	}

	CglFont::sync.SetThreadSafety(mtLoading);
	CLoadLock::SetThreadSafety(mtLoading);
	if (mtLoading) {
		SuspendGameInput(true);
		try {
			// create the game-loading thread; rebinds primary context to hidden window
			gameLoadThread = CGameLoadThread(std::bind(&CGame::Load, game, mapFileName));

			while (!Watchdog::HasThread(WDT_LOAD));
		} catch (const opengl_error& gle) {
			LOG_L(L_WARNING, "[LoadScreen::%s] offscreen GL context creation failed (error: \"%s\")", __func__, gle.what());

			mtLoading = false;
			SuspendGameInput(false);
			CglFont::sync.SetThreadSafety(false);
			CLoadLock::SetThreadSafety(false);
		}
	}

	// LuaIntro must be loaded and killed in the same thread (main)
	// and bound context (secondary) that CLoadScreen::Draw runs in
	//
	// note that it has access to gl.LoadFont (which creates a user
	// data wrapping a local font) but also to gl.*Text (which uses
	// the global font), the latter will cause problems in GL4
	{
		auto lock = CLoadLock::GetUniqueLock();
		InitWasmIntro();
		// A game-supplied Rust/Wasm loader replaces the default LuaIntro widgets.
		// Keep the existing Lua screen as the fallback for games without one.
		if (!HasWasmIntro())
			CLuaIntro::LoadFreeHandler();
#ifndef HEADLESS
		// A draw must not wait for the display. With single-threaded loading, each draw inside
		// a long step would hold up the loading for up to a refresh; with LoadingMT=1, a draw
		// holds the load lock, which the loading thread needs for its GL work. Restored once
		// loading ends.
		swapInterval = SDL_GL_GetSwapInterval();
		SDL_GL_SetSwapInterval(0);
#endif
	}

#ifndef HEADLESS
	// Long steps on the loading thread (model loading, Wasm compilation, a game's own preload)
	// post progress and, when that thread also draws, keep the screen drawing.
	LoadingPump::Install(PumpLoadScreen, PostLoadProgress);
#endif

	if (mtLoading)
		return true;

	// The menu's module and RmlUi are not safe beside a loading thread, so only here.
	menuInFront = CLuaMenuController::GameBehindMenu();
	if (menuInFront)
		RmlGui::SetMenuOverLoadingGame(true);

	LOG("[LoadScreen::%s] single-threaded", __func__);
	game->Load(mapFileName);
	return false;
}

void CLoadScreen::Kill()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (mtLoading && !gameLoadThread.joinable())
		return;

	LoadingPump::Install(nullptr, nullptr);
	if (mtLoading && pumpDraws > 0) {
		LOG("[LoadScreen::%s] the loading thread let the screen draw %d times inside long steps, waiting %dms, the longest %dms (during \"%s\")",
			__func__, pumpDraws, static_cast<int>(spring_tomsecs(pumpTime)),
			static_cast<int>(spring_tomsecs(slowestPump)), slowestPumpMessage.c_str());
	}
	if (!mtLoading && spring_tomsecs(longestDrawGap) > 0) {
		LOG("[LoadScreen::%s] longest time without a loading screen draw: %dms (during \"%s\"); %d draws inside long steps took %dms, the slowest %dms (during \"%s\")",
			__func__, static_cast<int>(spring_tomsecs(longestDrawGap)), longestGapMessage.c_str(), pumpDraws,
			static_cast<int>(spring_tomsecs(pumpTime)), static_cast<int>(spring_tomsecs(slowestPump)),
			slowestPumpMessage.c_str());
	}
	if (draws > 1) {
		const int span = static_cast<int>(spring_tomsecs(spring_gettime() - firstDrawTime));
		LOG("[LoadScreen::%s] %d draws in %dms (%s)", __func__, draws, span,
			menuInFront ? "the menu in front" : "the loading screen");
	}
	if (menuInFront)
		RmlGui::SetMenuOverLoadingGame(false);

	{
		// with the GL context, for what the intros delete
		auto lock = CLoadLock::GetUniqueLock();
		if (luaIntro != nullptr)
			luaIntro->Shutdown();

		CLuaIntro::FreeHandler();
		// The world is built, but loading goes on: the game prepares (LoadFrame) and then waits
		// for the other clients under the same screen, which the game draws on until the match
		// begins (CGame::DrawLoadingScreen).
		if (game != nullptr && !gu->globalQuit && !menuInFront && !CLuaMenuController::GameBehindMenu() && (HasWasmIntro() || IntroStopped()))
			game->KeepLoadingScreen(std::move(m_wasmEnv));
		else
			BootScreen::EndDraw();
		m_wasmEnv.reset();
	}

	// at this point, gameLoadThread running CGame::Load
	// has finished and deregistered itself from WatchDog
	gameLoadThread.join();

	CFontTexture::sync.SetThreadSafety(false);
	CLoadLock::SetThreadSafety(false);
	// set last time and forever
	globalRendering->MakeCurrentContext(false);
	globalRendering->ToggleMultisampling();
#ifndef HEADLESS
	SDL_GL_SetSwapInterval(swapInterval);
#endif
}


/******************************************************************************/

void CLoadScreen::CreateDeleteInstance(std::string&& mapFileName, std::string&& modFileName, ILoadSaveHandler* saveFile)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CreateInstance(std::move(mapFileName), std::move(modFileName), saveFile))
		return;

	// not mtLoading, Game::Load has completed and we can go
	DeleteInstance();
	game->BeginPreparing();
}

bool CLoadScreen::CreateInstance(std::string&& mapFileName, std::string&& modFileName, ILoadSaveHandler* saveFile)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(singleton == nullptr);
	// until the game is ready to play (CGame::UpdateLoading), before the loading thread starts
	recoil::return_freed_at_once(true);
	singleton = new CLoadScreen(std::move(mapFileName), std::move(modFileName), saveFile);

	// returns true when mtLoading, false otherwise
	return (singleton->Init());
}

void CLoadScreen::DeleteInstance()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (singleton == nullptr)
		return;

	singleton->Kill();
	spring::SafeDelete(singleton);
}


/******************************************************************************/

void CLoadScreen::ResizeEvent()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (luaIntro != nullptr)
		luaIntro->ViewResize();
}


int CLoadScreen::KeyPressed(int keyCode, int scanCode, bool isRepeat)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (menuInFront) {
		luaMenuController->KeyPressedInFrontOfGame(keyCode, scanCode, isRepeat);
		return 0;
	}
	if (luaIntro != nullptr)
		luaIntro->KeyPress(keyCode, scanCode, isRepeat);

	return 0;
}

int CLoadScreen::KeyReleased(int keyCode, int scanCode)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (menuInFront) {
		luaMenuController->KeyReleasedInFrontOfGame(keyCode, scanCode);
		return 0;
	}
	if (luaIntro != nullptr)
		luaIntro->KeyRelease(keyCode, scanCode);

	return 0;
}

int CLoadScreen::TextInput(const std::string& utf8Text)
{
	if (menuInFront)
		luaMenuController->TextInputInFrontOfGame(utf8Text);
	return 0;
}

int CLoadScreen::TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length)
{
	if (menuInFront)
		luaMenuController->TextEditingInFrontOfGame(utf8Text, start, length);
	return 0;
}


bool CLoadScreen::IntroMousePress(int x, int y, int button)
{
	return luaIntro != nullptr && luaIntro->MousePress(x, y, button);
}

void CLoadScreen::IntroMouseRelease(int x, int y, int button)
{
	if (luaIntro != nullptr)
		luaIntro->MouseRelease(x, y, button);
}

void CLoadScreen::IntroMouseMove(int x, int y, int dx, int dy, int button)
{
	if (luaIntro != nullptr)
		luaIntro->MouseMove(x, y, dx, dy, button);
}

void CLoadScreen::IntroMouseWheel(float delta)
{
	if (luaIntro != nullptr)
		luaIntro->MouseWheel(delta > 0.0f, delta);
}


void CLoadScreen::DeliverMessages()
{
	if (luaIntro == nullptr && !HasWasmIntro())
		return;

	decltype(loadMessages) messages;
	{
		std::lock_guard<spring::recursive_mutex> lck(mutex);
		messages.swap(loadMessages);
	}
	if (messages.empty())
		return;

	// An intro may make GL calls here as in its draw: with LoadingMT=1 the lock brings the context.
	// Not under the queue's mutex, which the loading thread takes while it holds the lock.
	auto lock = CLoadLock::GetUniqueLock();

	for (const auto& pair: messages) {
		good_fpu_control_registers(pair.first.c_str());
		if (luaIntro != nullptr)
			luaIntro->LoadProgress(pair.first, pair.second);
		DispatchWasmLoadProgress(pair.first, pair.second);
	}
}

bool CLoadScreen::Update()
{
	ZoneScoped;

	DeliverMessages();

	if (game->HasDeferredLoad()) {
		gameLoadThread.join();
		mtLoading = false;
		CFontTexture::sync.SetThreadSafety(false);
		CLoadLock::SetThreadSafety(false);
		globalRendering->MakeCurrentContext(false);
		game->FinishLoadOnMainThread();
	}

	if (game->IsDoneLoading()) {
		CLoadScreen::DeleteInstance();
		game->BeginPreparing();
		return true;
	}

	// without this call the window manager would think the window is unresponsive and thus ask for hard kill
	if (!mtLoading)
		spring::UnfreezeSpring(WDT_LOAD);

	// Limit FPS via sleep to not lock a singlethreaded CPU from loading the game. Here, before
	// the main loop takes the load lock for Draw: sleeping under it would keep the loading
	// thread from the GL context for most of every frame.
	if (mtLoading) {
		constexpr unsigned wantedFPS = 50;
		constexpr unsigned minFrameTime = 1000 / wantedFPS;

		const unsigned diffTime = spring_tomsecs(spring_gettime() - lastDrawTime);
		if (diffTime < minFrameTime)
			spring_sleep(spring_msecs(minFrameTime - diffTime));
	}

	return true;
}


bool CLoadScreen::GameLoadingBehindMenu()
{
	return CLuaMenuController::GameBehindMenu() && (singleton != nullptr || pregame != nullptr);
}

bool CLoadScreen::GameSetupThreadRunning()
{
	return CPreGame::WorkerRunning();
}

bool CLoadScreen::Draw()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (drawing)
		return true;

	// the frame rate is limited in Update, outside the load lock
	if (mtLoading) {
		lastDrawTime = spring_gettime();
	} else {
		const spring_time now = spring_gettime();
		std::lock_guard<spring::recursive_mutex> lck(mutex);
		if (spring_tomsecs(lastDrawTime) > 0 && now - lastDrawTime > longestDrawGap) {
			longestDrawGap = now - lastDrawTime;
			longestGapMessage = drawnMessage;
		}
		drawnMessage = lastMessage;
		lastDrawTime = now;
	}
	drawing = true;
	if (draws++ == 0)
		firstDrawTime = spring_gettime();

	globalRendering->drawFrame = std::max(1U, globalRendering->drawFrame + 1);
	// let LuaMenu keep the lobby connection alive
	if (luaMenu != nullptr)
		luaMenu->Update();

	if (menuInFront) {
		luaMenuController->FrameWhileGameLoads();
	} else {
		if (luaIntro != nullptr) {
			luaIntro->Update();
			luaIntro->DrawGenesis();
			ClearScreen();
			luaIntro->DrawLoadScreen();
		}
		// also once its module has stopped: this is what learns why
		if (m_wasmEnv != nullptr)
			m_wasmEnv->Update();
		if (HasWasmIntro()) {
			ClearScreen();
			DispatchWasmDrawLoadScreen();
		} else if (IntroStopped()) {
			if (!introStoppedShown) {
				introStoppedShown = true;
				LOG_L(L_WARNING, "[LoadScreen::%s] the loading screen's module stopped, showing the engine's notice", __func__);
			}
			std::string message;
			{
				std::lock_guard<spring::recursive_mutex> lck(mutex);
				message = lastMessage;
			}
			DrawIntroStopped(message);
		}
	}

	if (!mtLoading)
		globalRendering->SwapBuffers(true, false);

	drawing = false;
	return true;
}

bool CLoadScreen::Pump(bool draw)
{
	if (mtLoading || drawing)
		return false;
	if (!draw)
		return true;
	// Where every draw is slow (a software renderer), the loading keeps most of the time. One slow
	// draw among quick ones changes nothing.
	const spring_time cost = std::min(lastPump, pumpBefore);
	const spring_time wait = (cost > spring_msecs(SLOW_DRAW_MS)) ? std::min(cost * 3, spring_msecs(SLOW_WAIT_MS)) : spring_msecs(PUMP_INTERVAL_MS);
	if (spring_gettime() - std::max(lastDrawTime, lastPumpEnd) < wait)
		return true;

	const spring_time start = spring_gettime();
	spring::UnfreezeSpring(WDT_LOAD);
	// The window manager marks a window that stops reading its events as not responding.
	SDL_PumpEvents();
	DeliverMessages();
	Draw();
	lastPumpEnd = spring_gettime();
	const spring_time took = lastPumpEnd - start;
	pumpBefore = lastPump;
	lastPump = took;
	pumpTime += took;
	pumpDraws += 1;
	if (took > slowestPump) {
		slowestPump = took;
		std::lock_guard<spring::recursive_mutex> lck(mutex);
		slowestPumpMessage = drawnMessage;
	}
	return true;
}


void CLoadScreen::YieldToDraw()
{
	const spring_time start = spring_gettime();
	if (!CLoadLock::YieldToDraw())
		return;
	const spring_time took = spring_gettime() - start;
	std::lock_guard<spring::recursive_mutex> lck(mutex);
	pumpTime += took;
	pumpDraws += 1;
	if (took > slowestPump) {
		slowestPump = took;
		slowestPumpMessage = lastMessage;
	}
}


/******************************************************************************/
/******************************************************************************/

void CLoadScreen::SetLoadMessage(const std::string& text, bool replaceLast)
{
	RECOIL_DETAILED_TRACY_ZONE;
	spring::UnfreezeSpring(WDT_LOAD);
	loading::SetStep(text);

	{
		std::lock_guard<spring::recursive_mutex> lck(mutex);
		loadMessages.emplace_back(text, replaceLast);
		lastMessage = text;
	}

	LOG("[LoadScreen::%s] text=\"%s\"", __func__, text.c_str());
	LOG_CLEANUP();

	// be paranoid about FPU state for the loading thread since some
	// external library might reset it (main thread state is checked
	// in ::Update)
	good_fpu_control_registers(text.c_str());

	if (mtLoading)
		return;

	Update();
	Draw();
}


void CLoadScreen::SetLoadProgress(const std::string& text)
{
	std::lock_guard<spring::recursive_mutex> lck(mutex);

	// Only the newest count matters: drop one not yet delivered.
	if (!loadMessages.empty() && loadMessages.back().second)
		loadMessages.back().first = text;
	else
		loadMessages.emplace_back(text, true);
	lastMessage = text;
}


// --- Wasm intro support ---

void CLoadScreen::InitWasmIntro()
{
	m_wasmEnv = WasmStandaloneEnvironment::Create();
	if (!UseNativeUnsyncedModules() || !m_wasmEnv->TryLoadNativeDLL("WasmIntro/NativeIntro", true))
		m_wasmEnv->LoadManifest("WasmIntro/manifest.json");
}

bool CLoadScreen::HasWasmIntro() const
{
	return m_wasmEnv && (m_wasmEnv->HasNativeModule() || m_wasmEnv->HasModules(WasmEnvironment::Intro));
}

bool CLoadScreen::IntroStopped() const
{
	return m_wasmEnv != nullptr && !m_wasmEnv->StoppedReason().empty();
}

void CLoadScreen::DrawIntroStopped(const std::string& message)
{
	ClearScreen();
	if (font == nullptr)
		return;
	constexpr int options = FONT_CENTER | FONT_VCENTER | FONT_SCALE | FONT_NORM | FONT_BUFFERED;
	font->SetTextColor(1.0f, 1.0f, 1.0f, 1.0f);
	font->glPrint(0.5f, 0.56f, 1.4f, options, "The loading screen stopped. The match is still loading.");
	font->glPrint(0.5f, 0.50f, 1.0f, options, message);
	font->glPrint(0.5f, 0.44f, 0.8f, options, "Log: " + logOutput.GetFilePath());
	font->DrawBuffered();
}

void CLoadScreen::DispatchWasmDrawLoadScreen()
{
	if (!HasWasmIntro())
		return;
	DrawWasmIntro(*m_wasmEnv);
}

void CLoadScreen::DrawWasmIntro(WasmStandaloneEnvironment& env)
{
	// Establish the same screen state as LuaIntro, even when no Lua loader ran.
	LuaOpenGL::EnableDrawScreenCommon();
	env.DrawNativeLoadScreen();
	env.RestoreWasmAfterNativeFault("WasmIntro/manifest.json");
	SimpleCallinQuery query = {};
	bool handled = false;
	std::string error;
	if (!env.GetWasmSystem()->DispatchOwnCoreCallin(
			CoreCallinOf("DrawLoadScreen"), &query, false, nullptr, handled, error)) {
		if (!error.empty())
			LOG_L(L_ERROR, "WasmIntro DrawLoadScreen failed: %s", error.c_str());
	}
	LuaOpenGL::DisableDrawScreenCommon();
}

void CLoadScreen::DispatchWasmLoadProgress(const std::string& msg, bool replaceLastLine)
{
	if (!HasWasmIntro())
		return;
	m_wasmEnv->NativeLoadProgress(msg, replaceLastLine);
	m_wasmEnv->RestoreWasmAfterNativeFault("WasmIntro/manifest.json");
	LoadProgressQuery query = {
		.message = msg.c_str(),
		.messageLength = static_cast<uint32_t>(msg.size()),
		.replaceLastLine = static_cast<uint8_t>(replaceLastLine),
	};
	bool handled = false;
	std::string error;
	if (!m_wasmEnv->GetWasmSystem()->DispatchOwnCoreCallin(
			CoreCallinOf("LoadProgress"), &query, false, nullptr, handled, error)) {
		if (!error.empty())
			LOG_L(L_ERROR, "WasmIntro LoadProgress failed: %s", error.c_str());
	}
}
