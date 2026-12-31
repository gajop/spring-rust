/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef PREGAME_H
#define PREGAME_H

#include <atomic>
#include <string>
#include <memory>
#include <future>

#include "GameController.h"
#include "System/Misc/SpringTime.h"
#include "System/Sync/SHA512.hpp"

class ILoadSaveHandler;
class GameData;
class CGameSetup;
class ClientSetup;


namespace netcode {
	class RawPacket;
}

/**
 * @brief This controls the game start
 *
 * Before a game starts, this class does everything that needs to be done before.
 * It basically goes like this:
 * For servers:
 * 1. Find out which map, script and mod to use
 * 2. Start the server with this settings
 * 3. continue with "For clients"
 *
 * For Clients:
 * 1. Connect to the server
 * 2. Receive GameData from server
 * 3. Start the CGame with the information provided by server
 * */
class CPreGame : public CGameController
{
public:
	CPreGame(std::shared_ptr<ClientSetup> setup);
	virtual ~CPreGame();

	void LoadSetupScript(const std::string& script);
	void LoadDemoFile(const std::string& demo);
	void LoadSaveFile(const std::string& save);

	bool Draw() override;
	bool Update() override;

	int KeyPressed(int keyCode, int scanCode, bool isRepeat) override;
	int KeyReleased(int keyCode, int scanCode) override;
	int TextInput(const std::string& utf8Text) override;
	int TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length) override;

	using AsyncExecFuncType = void (CPreGame::*)(const std::string&);
	void AsyncExecute(AsyncExecFuncType execFunc, const std::string& argument);

	/// Whether a thread works on the set-up; see CLoadScreen::GameSetupThreadRunning. A flag of its
	/// own: the game's loading thread and the simulation ask too, while `pregame` is being deleted.
	static bool WorkerRunning() { return workerRunning.load(std::memory_order_relaxed); }

	/// Waits for that thread, if there is one, and drops its outcome. For the main thread, before
	/// anything the thread uses goes: every way out of the game, the menu or the process.
	void FinishWorker();
private:
	void AddMapArchivesToVFS(const CGameSetup* setup);
	void AddModArchivesToVFS(const CGameSetup* setup);

	void StartServer(const std::string& setupscript);
	void StartServerForDemo(const std::string& demoName);

	/// reads out map, mod and script from demos (with or without a gameSetupScript)
	void ReadDataFromDemo(const std::string& demoName);

	/// receive network traffic
	void UpdateClientNet();

	void GameDataReceived(std::shared_ptr<const netcode::RawPacket> packet);

	bool HasPendingAsyncTask();
	/// The end of the thread's work: throws what it threw.
	void TakeWorkerResult();
	/// Back to the menu, or out of the process without one.
	void LeaveRejectedSave();
	/// Out of a replay still being set up, back to the menu with the reason (empty: the viewer's
	/// own wish). False when it is no replay, or there is no menu.
	bool LeaveReplay(const std::string& reason);
private:
	/**
	@brief GameData we received from server

	We won't start until we received this (NULL until GameDataReceived)
	*/
	std::shared_ptr<GameData> gameData;
	std::shared_ptr<ClientSetup> clientSetup;

	std::future<void> pendingTask;
	inline static std::atomic<bool> workerRunning = false;

	std::string modFileName;
	ILoadSaveHandler* saveFileHandler;

	spring_time connectTimer;

	/// the game's seed, if its script has none
	unsigned gameSeed = 0;

	bool wantDemo;
	/// set by the thread: the save cannot be loaded
	bool saveRejected = false;
	/// set by the thread: what is set up is a replay
	bool playsReplay = false;
};

extern CPreGame* pregame;

#endif /* PREGAME_H */
