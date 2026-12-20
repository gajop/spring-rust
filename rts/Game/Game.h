/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _GAME_H
#define _GAME_H

#include <atomic>
#include <string>
#include <vector>
#include <memory>

#include "FPSUnitController.h"
#include "NativeInterface/NativeModulePath.h"

#include "GameController.h"
#include "GameJobDispatcher.h"
#include "GameInputReceiver.h"
#include "Game/UI/DefaultInterface.h"
#include "Rendering/WorldDrawer.h"
#include "System/UnorderedMap.hpp"
#include "System/creg/creg_cond.h"
#include "System/Misc/SpringTime.h"

class LuaParser;
class ILoadSaveHandler;
class ChatMessage;
class NativeInterfaceSystem;
class WasmStandaloneEnvironment;


class CGame : public CGameController
{
private:
	CR_DECLARE_STRUCT(CGame)

public:
	CGame(const std::string& mapFileName, const std::string& modName, ILoadSaveHandler* saveFile);
	virtual ~CGame();
	void KillLua(bool dtor);

public:
	enum GameDrawMode {
		gameNotDrawing     = 0,
		gameNormalDraw     = 1,
		gameShadowDraw     = 2,
		gameReflectionDraw = 3,
		gameRefractionDraw = 4,
		gameDeferredDraw   = 5,
	};

	struct PlayerTrafficInfo {
		int total = 0;

		spring::unordered_map<int, int> packets;
	};

public:
	void Load(const std::string& mapName);
	void StartOverlapAfterLoad();
	void BeginOverlapRenderFrame();

	/// show GameEnd-window, calculate mouse movement etc.
	void GameEnd(const std::vector<unsigned char>& winningAllyTeams, bool timeout = false);

private:
	void AddTimedJobs();

	void LoadMap(const std::string& mapName);
	void LoadDefs(LuaParser* defsParser);
	void PreLoadSimulation(LuaParser* defsParser);
	void PostLoadSimulation(LuaParser* defsParser);
	void PreLoadRendering();
	void PostLoadRendering();
	void LoadInterface();
	void LoadLua(bool onlySynced, bool onlyUnsynced);
	void LoadSkirmishAIs();
	void LoadFinalize();
	void PostLoad();

	void KillMisc();
	void KillRendering();
	void KillInterface();
	void KillSimulation();

public:
	bool IsDoneLoading() const { return loadDone; }
	bool HasDeferredLoad() const { return deferredLoad; }
	void FinishLoadOnMainThread();
	/// Loading goes on once the world is built: the game's modules prepare (LoadFrame) until all
	/// are ready, then this client tells the server it has loaded and waits for the others. A Wasm
	/// Intro's screen stays up through both, drawn over the world, until the match begins.
	void KeepLoadingScreen(std::unique_ptr<WasmStandaloneEnvironment> intro);
	void BeginPreparing();
	bool IsClientPaused() const { return paused; }
	bool IsSimLagging(float maxLatency = 500.0f) const;
	bool IsSavedGame() const { return (saveFileHandler != nullptr); }
	bool IsGameOver() const { return gameOver; }

	const spring::unordered_map<int, PlayerTrafficInfo>& GetPlayerTraffic() const {
		return playerTraffic;
	}
	void AddTraffic(int playerID, int packetCode, int length);

	/// Send a message to other players (allows prefixed messages with e.g. "a:...")
	void SendNetChat(std::string message, int destination = -1);

	bool ProcessCommandText(const std::string& command);
	bool ProcessAction(const Action& action, bool isRepeat = false);

	void ReloadCOB(const std::string& msg, int player);
	void ReloadCEGs(const std::string& tag);

	void StartSkip(int toFrame);
	void EndSkip();

	void ParseInputTextGeometry(const std::string& geo);

	void Save(std::string&& fileName, std::string&& saveArgs);

	void ResizeEvent() override;

	void SetDrawMode(GameDrawMode mode) { gameDrawMode = mode; }
	GameDrawMode GetDrawMode() const { return gameDrawMode; }

	bool ActionPressed(const Action& action, bool isRepeat);
	bool ActionReleased(const Action& action);

	const ActionList& GetLastActionList();
private:
	bool Draw() override;
	bool Update() override;
	bool UpdateUnsynced(const spring_time currentTime);
	void CollectIdleGarbage(spring_time now);
	/// headless: whether a draw frame is due (HeadlessDrawRate); otherwise waits briefly for the next simulation frame
	bool HeadlessDrawDue();

	void DrawSkip(bool blackscreen = true);
	void DrawInputReceivers();
	void DrawInputText();
	void DrawInterfaceWidgets();

	/// Format and display a chat message received over network
	void HandleChatMsg(const ChatMessage& msg);

	/// Called when a key is released by the user
	int KeyPressed(int keyCode, int scanCode, bool isRepeat) override;
	/// Called when the key is pressed by the user (can be called several times due to key repeat)
	int KeyReleased(int keyCode, int scanCode) override;

	CInputReceiver* GetInputReceiver() override;

	/// Called when the keymap changes (language or keyboard switch)
	int KeyMapChanged() override;
	///
	int TextInput(const std::string& utf8Text) override;
	int TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length) override;

	/// synced actions (received from server) go in here
	void ActionReceived(const Action& action, int playerID);

	uint32_t GetNumQueuedSimFrameMessages(uint32_t maxFrames) const;
	float GetNetMessageProcessingTimeLimit() const;

	void SendClientProcUsage();
	bool ClientReadNet();
	void UpdateNumQueuedSimFrames();
	void UpdateNetMessageProcessingTimeLeft();
	void SimFrame();
	bool StartPlaying();
	bool ShouldStartOverlap() const;

public:
	void StepSimThreadOnce();

	GameDrawMode gameDrawMode = gameNotDrawing;

	unsigned char gameID[16];

	int lastSimFrame = -1;
	/// While recording video with VideoCapturingSubframes > 1: which draw of the current
	/// simulation frame this is.
	int videoSubframe = 0;
	/// The simulation frame those draws are of.
	int videoSubframeFrame = -1;
	int lastNumQueuedSimFrames = -1;

	// number of Draw() calls per 1000ms
	unsigned int numDrawFrames = 0;

	spring_time frameStartTime;
	spring_time lastSimFrameTime;
	spring_time lastDrawFrameTime;
	spring_time lastFrameTime;
	spring_time lastReadNetTime; ///< time of previous ClientReadNet() call
	spring_time lastNetPacketProcessTime;
	spring_time lastReceivedNetPacketTime;
	spring_time lastSimFrameNetPacketTime;
	spring_time lastUnsyncedUpdateTime;
	spring_time skipLastDrawTime;
	spring_time lastHeadlessDrawTime;

	float updateDeltaSeconds = 0.0f;
	/// Time in seconds, stops at game end
	float totalGameTime = 0.0f;

	int chatSound = -1;

	bool hideInterface = false;
	bool showFPS = true;
	bool showClock = true;
	bool showSpeed = true;

	/// Parts of the built-in interface a game has hidden (not saved)
	CDefaultInterface defaultInterface;

	bool skipping = false;
	bool playing = false;
	bool paused = false; // unsynced

	/// Prevents spectator msgs from being seen by players
	bool noSpectatorChat = false;

	// to smooth out SimFrame calls
	float msgProcTimeLeft = 0.0f;  ///< How many SimFrame() calls we still may do.
	float consumeSpeedMult = 1.0f; ///< How fast we should eat NETMSG_NEWFRAMEs.
	FPSUnitController renderFpsController;


	#if 0
	int skipStartFrame = 0;
	int skipEndFrame = 0;
	int skipTotalFrames = 0;
	float skipSeconds = 0.0f;
	bool skipSoundmute = false;
	float skipOldSpeed = 0.0f;
	float skipOldUserSpeed = 0.0f;
	#endif


	/**
	 * @see CGameServer#speedControl
	 */
	int speedControl = -1;
	/// draw frames a second at most in the headless engine (HeadlessDrawRate), 0 for no limit
	int headlessDrawRate = 0;

	// 0 := 1/f rate, 1 := 30/s rate
	int luaGCControl = 0;

private:
	JobDispatcher jobDispatcher;

	CWorldDrawer worldDrawer;

	/// <playerID, <packetCode, total bytes> >
	spring::unordered_map<int, PlayerTrafficInfo> playerTraffic;

	/// for reloading the savefile
	ILoadSaveHandler* saveFileHandler;

	CGameInputReceiver gameInputReceiver;

	void FinishLoad(std::vector<std::string> contentErrors, bool forcedQuit);
	void UpdateLoading();
	void DrawLoadingScreen();
	/// The loading screen goes and the game takes input.
	void ReleaseLoadingScreen();
	void FinishedLoading();

	/// The Intro's screen while the game prepares and waits, see KeepLoadingScreen.
	std::unique_ptr<WasmStandaloneEnvironment> loadingScreen;
	spring_time preparingSince;
	spring_time preparingLogged;
	/// When this client was ready to play, for the wait for the others.
	spring_time readySince;
	int preparingFrames = 0;
	std::atomic<bool> loadDone = {false};
	std::atomic<bool> deferredLoad = {false};
	std::atomic<bool> gameOver = {false};

	// NativeInterfaceSystem - owned by Game, accessed globally via s_instance
	std::unique_ptr<NativeInterfaceSystem> nativeInterfaceSystem;
	NativeModuleSelection nativeModuleSelection;
};


extern CGame* game;

#endif // _GAME_H

