/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _LOAD_SCREEN_H
#define _LOAD_SCREEN_H

#include <memory>
#include <string>

#include "GameController.h"
#include "System/LoadSave/LoadSaveHandler.h"
#include "System/GameLoadThread.h"
#include "System/Misc/SpringTime.h"
#include "System/Threading/SpringThreading.h"

class CglFont;
class WasmStandaloneEnvironment;

class CLoadScreen : public CGameController
{
public:
	void SetLoadMessage(const std::string& text, bool replaceLast = false);
	// Replaces the last line without logging it; for counts posted many times per step.
	void SetLoadProgress(const std::string& text);
	// Single-threaded loading: draws the screen from inside a long step at most every
	// PUMP_INTERVAL_MS and keeps the window responsive (see System/LoadingPump.h).
	bool Pump(bool draw);
	// With LoadingMT=1, from the loading thread: lets the main thread draw once, if this
	// thread holds the load lock (CLoadLock::YieldToDraw).
	void YieldToDraw();

	CLoadScreen(std::string&& mapFileName, std::string&& modFileName, ILoadSaveHandler* saveFile);
	~CLoadScreen();

	bool Init(); /// split from ctor; uses GetInstance()
	void Kill(); /// split from dtor

public:
	// singleton can potentially be null, but only when
	// accessed from Game::KillLua where we do not care
	static CLoadScreen* GetInstance() { return singleton; }
	/// The game behind the menu (CLuaMenuController::GameBehindMenu) is being set up or loaded,
	/// while the menu stays live: another start or reload is refused until it has loaded.
	static bool GameLoadingBehindMenu();

	/// Whether a thread sets up a game right now (CPreGame): it writes gameServer, gameSetup,
	/// clientNet's demo recorder, the player and team handlers, gs, the random generators and the
	/// VFS's archives, and reads the settings. A menu in front of the game runs meanwhile; an API it
	/// may call that touches any of these asks this first and is not available until the thread is
	/// done. Never true once the game loads.
	static bool GameSetupThreadRunning();

	/// Draws a Wasm Intro's loading screen: by this screen while the world loads, then by the game
	/// while it prepares and waits for the match to begin (CGame::DrawLoadingScreen).
	static void DrawWasmIntro(WasmStandaloneEnvironment& env);
	/// In place of an intro module that stopped on a fault: says so and that loading goes on,
	/// with the last loading message and the infolog's path.
	static void DrawIntroStopped(const std::string& message);
	/// While a loading screen is up, the game's interface takes no input.
	static void SuspendGameInput(bool suspend);

	static void CreateDeleteInstance(std::string&& mapFileName, std::string&& modFileName, ILoadSaveHandler* saveFile);
	static bool CreateInstance(std::string&& mapFileName, std::string&& modFileName, ILoadSaveHandler* saveFile);
	static void DeleteInstance();

	bool Draw() override;
	bool Update() override;

	void ResizeEvent() override;

	int KeyReleased(int keyCode, int scanCode) override;
	int KeyPressed(int keyCode, int scanCode, bool isRepeat) override;
	int TextInput(const std::string& utf8Text) override;
	int TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length) override;

	/// The pointer while a thread loads the game, from CMouseHandler (as window coordinates): LuaIntro
	/// gets it as it would from the event handler. IntroMousePress tells whether the intro took the
	/// press; CMouseHandler keeps track and sends only the moves and the releases of presses it took.
	bool IntroMousePress(int x, int y, int button);
	void IntroMouseRelease(int x, int y, int button);
	void IntroMouseMove(int x, int y, int dx, int dy, int button);
	void IntroMouseWheel(float delta);

	/// The menu draws and takes the input instead of this screen: single-threaded loading of a
	/// game started behind it.
	bool MenuInFront() const { return menuInFront; }

private:
	static CLoadScreen* singleton;

	ILoadSaveHandler* saveFile;

	std::vector< std::pair<std::string, bool> > loadMessages;

	std::string mapFileName;
	std::string modFileName;

	spring::recursive_mutex mutex;
	spring::thread netHeartbeatThread;
	CGameLoadThread gameLoadThread;

	bool mtLoading;
	bool drawing = false;

	spring_time lastDrawTime;
	// The longest stretch without a draw and the message shown through it, logged at the end.
	spring_time longestDrawGap;
	std::string lastMessage;
	bool introStoppedShown = false;
	std::string drawnMessage;
	std::string longestGapMessage;
	spring_time pumpTime;
	int pumpDraws = 0;
	bool menuInFront = false;
	// every draw and the first one's time, for the load's draw rate (logged by Kill)
	int draws = 0;
	spring_time firstDrawTime;
	spring_time slowestPump;
	// When the last draw inside a long step ended, and how long it and the one before took.
	spring_time lastPumpEnd;
	spring_time lastPump;
	spring_time pumpBefore;
	std::string slowestPumpMessage;
	int swapInterval = 0;

	std::unique_ptr<WasmStandaloneEnvironment> m_wasmEnv;

	void DeliverMessages();

	void InitWasmIntro();
	bool HasWasmIntro() const;
	/// The intro's module stopped on a fault and nothing took its place.
	bool IntroStopped() const;
	void DispatchWasmDrawLoadScreen();
	void DispatchWasmLoadProgress(const std::string& msg, bool replaceLastLine);
};


#define loadscreen CLoadScreen::GetInstance()


#endif // _LOAD_SCREEN_H
