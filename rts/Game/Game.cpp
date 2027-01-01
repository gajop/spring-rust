/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/FrameStageProfile.h"
#include "Rendering/FrameLimiter.h"
#include "Rendering/GL/myGL.h"

#include <Rml/Backends/RmlUi_Backend.h>
#include <RmlUi/Core.h>
#include "Game.h"
#include "VideoSubframes.h"
#include "Menu/LuaMenuController.h"

#include "Rendering/RenderProfile.h"
#include "System/GamePerformanceLog.h"
#include "Sim/Misc/QuadFieldStorage.h"
#include "Camera.h"
#include "CameraHandler.h"
#include "ChatMessage.h"
#include "CommandMessage.h"
#include "ConsoleHistory.h"
#include "GameHelper.h"
#include "GameSetup.h"
#include "GlobalUnsynced.h"
#include "LoadScreen.h"
#include "LoadingState.h"
#if !defined(HEADLESS) && !defined(NO_SOUND)
#include "System/Sound/OpenAL/EFX.h"
#endif
#include "WasmInterface/standalone/WasmStandaloneEnvironment.h"
#include "SelectedUnitsHandler.h"
#include "WaitCommandsAI.h"
#include "WordCompletion.h"
#include "IVideoCapturing.h"
#include "InMapDraw.h"
#include "InMapDrawModel.h"
#include "SyncedActionExecutor.h"
#include "SyncedGameCommands.h"
#include "UnsyncedActionExecutor.h"
#include "UnsyncedGameCommands.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/UI/PlayerRoster.h"
#include "Game/UI/PlayerRosterDrawer.h"
#include "Game/UI/UnitTracker.h"
#include "ExternalAI/AILibraryManager.h"
#include "ExternalAI/EngineOutHandler.h"
#include "ExternalAI/SkirmishAIHandler.h"
#include "Rendering/WorldDrawer.h"
#include "Rendering/Env/IWater.h"
#include "Rendering/Env/WaterRendering.h"
#include "Rendering/Env/MapRendering.h"
#include "Rendering/Fonts/CFontTexture.h"
#include "Rendering/Fonts/glFont.h"
#include "Rendering/CommandDrawer.h"
#include "Rendering/LineDrawer.h"
#include "Rendering/Env/NanoParticles/NanoParticleSystem.h"
#include "Rendering/BootScreen.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/DebugDrawerAI.h"
#include "Rendering/HUDDrawer.h"
#include "Rendering/IconHandler.h"
#include "Rendering/ModelsDataUploader.h"
#include "Rendering/Models/IModelParser.h"
#include "Rendering/ShadowHandler.h"
#include "Rendering/TeamHighlight.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/UniformConstants.h"
#include "Rendering/Map/InfoTexture/IInfoTextureHandler.h"
#include "Rendering/Textures/NamedTextures.h"
#include "Rendering/Textures/S3OTextureHandler.h"
#include "Rendering/Textures/TextureUploads.h"
#include "Lua/LuaGaia.h"
#include "Lua/LuaHandle.h"
#include "Lua/LuaDebugExtra.h"
#include "Lua/LuaInputReceiver.h"
#include "Lua/LuaMenu.h"
#include "Lua/LuaRules.h"
#include "Lua/LuaOpenGL.h"
#include "Lua/LuaParser.h"
#include "Lua/LuaSyncedRead.h"
#include "Lua/LuaUI.h"
#include "Map/MapDamage.h"
#include "Map/MapInfo.h"
#include "Map/ReadMap.h"
#include "Net/GameServer.h"
#include "Net/Protocol/NetProtocol.h"
#include "Sim/Ecs/Registry.h"
#include "Sim/Ecs/Helper.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/FeatureDefHandler.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Features/FeatureMemPool.h"
#include "Sim/Misc/CategoryHandler.h"
#include "Sim/Misc/CollisionMesh.h"
#include "Sim/Misc/DamageArrayHandler.h"
#include "Sim/Misc/YardmapStatusEffectsMap.h"
#include "Sim/Misc/GeometricObjects.h"
#include "Sim/Misc/GroundBlockingObjectMap.h"
#include "Sim/Misc/BuildingMaskMap.h"
#include "Sim/Misc/LosHandler.h"
#include "Sim/Misc/ModInfo.h"
#include "Sim/Misc/InterceptHandler.h"
#include "Sim/Misc/QuadField.h"
#include "Sim/Misc/SideParser.h"
#include "Sim/Misc/SmoothHeightMesh.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/Wind.h"
#include "Sim/Misc/ResourceHandler.h"
#include "Sim/MoveTypes/MoveDefHandler.h"
#include "Sim/MoveTypes/MoveTypeFactory.h"
#include "Sim/Path/IPathManager.h"
#include "Sim/Projectiles/ExplosionGenerator.h"
#include "Sim/Projectiles/Projectile.h"
#include "Sim/Projectiles/ProjectileHandler.h"
#include "Sim/Projectiles/ProjectileMemPool.h"
#include "Sim/Units/CommandAI/CommandAI.h"
#include "Sim/Units/Scripts/UnitScriptFactory.h"
#include "Sim/Units/Scripts/UnitScriptEngine.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Units/UnitDefHandler.h"
#include "Sim/Units/UnitMemPool.h"
#include "Sim/Weapons/WeaponDefHandler.h"
#include "Sim/Weapons/WeaponLoader.h"
#include "Sim/Weapons/WeaponMemPool.h"
#include "UI/CommandColors.h"
#include "UI/EndGameBox.h"
#include "UI/GameSetupDrawer.h"
#include "UI/GuiHandler.h"
#include "UI/InfoConsole.h"
#include "UI/KeyBindings.h"
#include "UI/MiniMap.h"
#include "UI/MouseHandler.h"
#include "UI/ResourceBar.h"
#include "UI/SelectionKeyHandler.h"
#include "UI/TooltipConsole.h"
#include "UI/ProfileDrawer.h"
#include "UI/Groups/GroupHandler.h"
#include "System/Config/ConfigHandler.h"
#include "System/BenchmarkCallins.h"
#include "System/creg/SerializeLuaState.h"
#include "System/EventHandler.h"
#include "System/Exceptions.h"
#include "System/FrameStall.h"
#include "System/Sync/FPUCheck.h"
#include "System/SafeUtil.h"
#include "System/SpringExitCode.h"
#include "System/SpringMath.h"
#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/GameOutputStreams.h"
#include "System/FileSystem/VFSModes.h"
#include "System/LoadSave/LoadSaveHandler.h"
#include "System/LoadSave/DemoRecorder.h"
#include "System/Log/FramePrefixer.h"
#include "System/Log/ILog.h"
#include "System/Platform/Misc.h"
#include "System/Platform/Watchdog.h"
#include "System/Platform/errorhandler.h"
#include "System/Sound/ISound.h"
#include "System/Sound/ISoundChannels.h"
#include "System/Sync/DumpState.h"
#include "System/TimeProfiler.h"
#include "System/LoadLock.h"

#include "System/Misc/TracyDefs.h"

#include "fmt/ranges.h"

#include "NativeInterface/NativeInterfaceSystem.h"
#include "System/MainDefines.h"
#include "System/MemoryOverride.hpp"
#include "NativeInterface/NativeModulePath.h"
#include "WasmInterface/standalone/WasmDefsParser.h"
#include "WasmSyncVerification.h"
#include "WasmCoreHost.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"
#include "Rendering/SnapshotWorldRenderer.h"
#include "Rendering/DrawClockTrace.h"
#include "System/SimRenderBridge.h"
#include "System/SimRenderBuildPlacement.h"
#include "System/SimRenderClock.h"
#include "System/SimRenderTiming.h"

#undef CreateDirectory

CONFIG(bool, GameEndOnConnectionLoss).defaultValue(true);
CONFIG(int, VideoCapturingSubframes).defaultValue(1).minimumValue(1).maximumValue(16).description("While recording video (SetVideoCapturingMode) with SimRenderOverlap, draws this many frames per simulation frame, the k-th at time offset k/N, before advancing: captures what drawn frames between simulation frames show. Live games only (not demo playback); the AVI writer (/createvideo) still declares its usual rate.");
// CONFIG(bool, LuaCollectGarbageOnSimFrame).defaultValue(true);

CONFIG(bool, ShowFPS).defaultValue(false).description("Displays current framerate.");
CONFIG(bool, ShowClock).defaultValue(true).headlessValue(false).description("Displays a clock on the top-right corner of the screen showing the elapsed time of the current game.");
CONFIG(bool, ShowSpeed).defaultValue(false).description("Displays current game speed.");
CONFIG(int, ShowPlayerInfo).defaultValue(1).headlessValue(0);
CONFIG(float, GuiOpacity).defaultValue(0.8f).minimumValue(0.0f).maximumValue(1.0f).description("Sets the opacity of the built-in Spring UI. Generally has no effect on LuaUI widgets. Can be set in-game using shift+, to decrease and shift+. to increase.");
CONFIG(std::string, InputTextGeo).defaultValue("");

CONFIG(int, HeadlessDrawRate).defaultValue(30).minimumValue(0).description("Headless engine only: draw frames a second at most (each runs the unsynced update, the interface and the draw callins), 0 for no limit. The headless engine renders nothing; between its draw frames the main thread waits for the next simulation frame instead of drawing again.");

CGame* game = nullptr;


CR_BIND(CGame, (std::string(""), std::string(""), nullptr))

CR_REG_METADATA(CGame, (
	CR_MEMBER(lastSimFrame),
	CR_IGNORED(lastNumQueuedSimFrames),
	CR_IGNORED(numDrawFrames),

	CR_IGNORED(frameStartTime),
	CR_IGNORED(lastSimFrameTime),
	CR_IGNORED(lastDrawFrameTime),
	CR_IGNORED(lastFrameTime),
	CR_IGNORED(lastReadNetTime),
	CR_IGNORED(lastNetPacketProcessTime),
	CR_IGNORED(lastReceivedNetPacketTime),
	CR_IGNORED(lastSimFrameNetPacketTime),
	CR_IGNORED(lastUnsyncedUpdateTime),
	CR_IGNORED(skipLastDrawTime),
	CR_IGNORED(renderFpsController),
	CR_IGNORED(lastHeadlessDrawTime),

	CR_IGNORED(updateDeltaSeconds),
	CR_MEMBER(totalGameTime),

	CR_IGNORED(chatSound),
	CR_MEMBER(hideInterface),

	// FIXME: atomic type deduction
	CR_IGNORED(loadDone),
	CR_IGNORED(leaveReason),
	CR_IGNORED(deferredLoad),
	CR_IGNORED(gameOver),
	CR_IGNORED(nativeInterfaceSystem),
	CR_IGNORED(nativeModuleSelection),
	CR_IGNORED(loadingScreen),
	CR_IGNORED(preparingSince),
	CR_IGNORED(preparingLogged),
	CR_IGNORED(readySince),
	CR_IGNORED(preparingFrames),

	CR_IGNORED(gameDrawMode),
	CR_MEMBER(showFPS),
	CR_MEMBER(showClock),
	CR_MEMBER(showSpeed),
	CR_IGNORED(defaultInterface),

	CR_IGNORED(playerTraffic),
	CR_MEMBER(noSpectatorChat),
	CR_MEMBER(gameID),

	CR_IGNORED(skipping),
	CR_MEMBER(playing),
	CR_IGNORED(paused),

	CR_IGNORED(msgProcTimeLeft),
	CR_IGNORED(consumeSpeedMult),

/*
	CR_IGNORED(skipStartFrame),
	CR_IGNORED(skipEndFrame),
	CR_IGNORED(skipTotalFrames),
	CR_IGNORED(skipSeconds),
	CR_IGNORED(skipSoundmute),
	CR_IGNORED(skipOldSpeed),
	CR_IGNORED(skipOldUserSpeed),
*/

	CR_MEMBER(speedControl),
	CR_IGNORED(headlessDrawRate),
	CR_MEMBER(luaGCControl),

	CR_IGNORED(jobDispatcher),
	CR_IGNORED(worldDrawer),
	CR_IGNORED(saveFileHandler),
	CR_IGNORED(gameInputReceiver),

	// Post Load
	CR_POSTLOAD(PostLoad)
))



/// Which of a simulation frame's draws a recording is at; each game starts its own.
static VideoSubframes videoSubframes;

CGame::CGame(const std::string& mapFileName, const std::string& modFileName, ILoadSaveHandler* saveFile)
	: frameStartTime(spring_gettime())
	, lastSimFrameTime(spring_gettime())
	, lastDrawFrameTime(spring_gettime())
	, lastFrameTime(spring_gettime())
	, lastReadNetTime(spring_gettime())
	, lastNetPacketProcessTime(spring_gettime())
	, lastReceivedNetPacketTime(spring_gettime())
	, lastSimFrameNetPacketTime(spring_gettime())
	, lastUnsyncedUpdateTime(spring_gettime())
	, skipLastDrawTime(spring_gettime())

	, saveFileHandler(saveFile)
{
	game = this;
	videoSubframes = {};

	memset(gameID, 0, sizeof(gameID));

	// set "Headless" in config overlay (not persisted)
	configHandler->Set("Headless", (SpringVersion::IsHeadless()) ? 1 : 0, true);

	showFPS   = configHandler->GetBool("ShowFPS");
	showClock = configHandler->GetBool("ShowClock");
	showSpeed = configHandler->GetBool("ShowSpeed");

	speedControl = configHandler->GetInt("SpeedControl");
	headlessDrawRate = configHandler->GetInt("HeadlessDrawRate");

	playerRoster.SetSortTypeByCode((PlayerRoster::SortType)configHandler->GetInt("ShowPlayerInfo"));

	CInputReceiver::guiAlpha = configHandler->GetFloat("GuiOpacity");

	ParseInputTextGeometry("default");
	ParseInputTextGeometry(configHandler->GetString("InputTextGeo"));

	// clear left-over receivers in case we reloaded
	gameCommandConsole.ResetState();

	envResHandler.ResetState();

	modInfo.Init(modFileName);
	nativeModuleSelection = SelectGameModules();

	// needed for LuaIntro (pushes LuaConstGame)
	assert(mapInfo == nullptr);
	mapInfo = new CMapInfo(mapFileName, gameSetup->mapName);

	if (!sideParser.Load())
		throw content_error(sideParser.GetErrorLog());


	// after this, other components are able to register chat action-executors
	SyncedGameCommands::CreateInstance();
	UnsyncedGameCommands::CreateInstance();

	// note: makes no sense to create this unless we have AI's
	// (events will just go into the void otherwise) but it is
	// unconditionally deref'ed in too many places
	CEngineOutHandler::Create();

	CResourceHandler::CreateInstance();
	CCategoryHandler::CreateInstance();
}

CGame::~CGame()
{
	// Quit while loading: the Intro's screen goes before the rendering it draws with.
	loadingScreen.reset();
	BootScreen::EndDraw();
	loading::SetPhase(loading::Phase::Started);
	recoil::return_freed_at_once(false);

	ENTER_SYNCED_CODE();
	LOG("[Game::%s][1]", __func__);

	helper->Kill();
	KillLua(true);
	KillMisc();
	KillRendering();
	RenderProfile::Reset();
	FrameLimiter::SetRest(false, {});
	KillInterface();
	KillSimulation();

	LOG("[Game::%s][2]", __func__);
	spring::SafeDelete(saveFileHandler); // ILoadSaveHandler, depends on vfsHandler via ~IArchive

	LOG("[Game::%s][3]", __func__);
	CCategoryHandler::RemoveInstance();
	CResourceHandler::FreeInstance();

	LEAVE_SYNCED_CODE();
}


void CGame::AddTimedJobs()
{
	RECOIL_DETAILED_TRACY_ZONE;
	{
		JobDispatcher::Job j;

		j.f = [this]() -> bool {
			if (!SimRenderBridge::IsRunning())
				CollectIdleGarbage(spring_gettime());

			CInputReceiver::CollectGarbage();
			return true;
		};

		j.freq = GAME_SPEED;
		j.time = (1000.0f / j.freq) * (1 - j.startDirect);
		j.name = "EventHandler::CollectGarbage";

		jobDispatcher.AddTimedJob(j);
	}

	{
		JobDispatcher::Job j;

		j.f = []() -> bool {
			CTimeProfiler::GetInstance().Update();
			return true;
		};

		j.freq = 1.0f;
		j.time = (1000.0f / j.freq) * (1 - j.startDirect);
		j.name = "Profiler::Update";

		jobDispatcher.AddTimedJob(j);
	}
}

// The engine's steps building the world, as the loading screen counts them (loading::SetWorldStep):
// map, definitions, simulation, rendering, simulation's second half, rendering's second half,
// interface, finalization, Lua, the game's modules, GamePreload, skirmish AIs, model upload.
static constexpr uint32_t WORLD_STEPS = 13;

void CGame::Load(const std::string& mapFileName)
{
	// NOTE:
	//   this is needed for LuaHandle::CallOut*UpdateCallIn
	//   the main-thread is NOT the same as the load-thread
	//   when LoadingMT=1 (!!!)
	Threading::SetGameLoadThread();
	Watchdog::RegisterThread(WDT_LOAD);

	ZoneScoped;

	std::vector<std::string> contentErrors;

	auto& globalQuit = gu->globalQuit;
	bool  forcedQuit = false;

	LuaParser baseDefsParser("gamedata/defs.lua", SPRING_VFS_MOD_BASE, SPRING_VFS_ZIP, {true}, {false});
	LuaParser nullDefsParser("return {UnitDefs = {}, FeatureDefs = {}, WeaponDefs = {}, ArmorDefs = {}, MoveDefs = {}}", SPRING_VFS_ZIP, 0, {true}, {true});

	std::string wasmDefsError;
	std::unique_ptr<LuaParser> wasmDefsParser(TryWasmDefsParser(wasmDefsError));
	if (!wasmDefsError.empty())
		LOG_L(L_WARNING, "[Game::%s] %s", __func__, wasmDefsError.c_str());

	LuaParser* defsParser = wasmDefsParser ? wasmDefsParser.get() : &baseDefsParser;

	try {
		LOG("[Game::%s][1] globalQuit=%d threaded=%d", __func__, globalQuit.load(), !Threading::IsMainThread());

		loading::SetWorldStep(0, WORLD_STEPS);
		LoadMap(mapFileName);
		loading::SetWorldStep(1, WORLD_STEPS);
		Watchdog::ClearTimer(WDT_LOAD);
		LoadDefs(defsParser);
		loading::SetWorldStep(2, WORLD_STEPS);
		Watchdog::ClearTimer(WDT_LOAD);
	} catch (const content_error& e) {
		contentErrors.emplace_back(e.what());
		LOG_L(L_ERROR, "[Game::%s][1] forced quit with exception \"%s\"", __func__, e.what());

		defsParser = &nullDefsParser;
		defsParser->Execute();

		// Skip later loading stages, which depend on the failed stage.
		// Cleanup routines must tolerate components that were never initialized.
		forcedQuit = true;
	}

	if (!forcedQuit) {
		try {
			LOG("[Game::%s][2] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			PreLoadSimulation(defsParser);
			loading::SetWorldStep(3, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
			PreLoadRendering();
			loading::SetWorldStep(4, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][2] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	if (!forcedQuit) {
		try {
			LOG("[Game::%s][3] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			PostLoadSimulation(defsParser);
			loading::SetWorldStep(5, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
			PostLoadRendering();
			loading::SetWorldStep(6, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][3] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}
	if (!forcedQuit) {
		try {
			LOG("[Game::%s][4] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			LoadInterface();
			loading::SetWorldStep(7, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][4] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	if (!forcedQuit) {
		try {
			LOG("[Game::%s][5] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			LoadFinalize();
			loading::SetWorldStep(8, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][5] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	if (!forcedQuit) {
		try {
			LOG("[Game::%s][6] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			LoadLua(saveFileHandler != nullptr, false);
			loading::SetWorldStep(9, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][6] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	// Native scoped callbacks can own thread-local and non-Send state. Join the
	// loader before initializing them so preload, play and shutdown share a thread.
	if (!forcedQuit && !Threading::IsMainThread() && !nativeModuleSelection.sources.empty()) {
		Watchdog::DeregisterThread(WDT_LOAD);
		deferredLoad = true;
		return;
	}
	FinishLoad(std::move(contentErrors), forcedQuit);
}

void CGame::FinishLoadOnMainThread()
{
	assert(Threading::IsMainThread() && deferredLoad);
	deferredLoad = false;
	Threading::SetGameLoadThread();
	Watchdog::RegisterThread(WDT_LOAD);
	FinishLoad({}, false);
}

void CGame::KeepLoadingScreen(std::unique_ptr<WasmStandaloneEnvironment> intro)
{
	loadingScreen = std::move(intro);
}

void CGame::BeginPreparing()
{
	if (gu->globalQuit)
		return;
	if (!leaveReason.empty()) {
		CLuaMenuController::ReloadIntoMenu(leaveReason);
		return;
	}
	loading::SetPhase(loading::Phase::Preparing);
	preparingSince = spring_gettime();
	preparingLogged = preparingSince;
	preparingFrames = 0;
	if (loadingScreen != nullptr)
		CLoadScreen::SuspendGameInput(true);
	LOG("[Game::%s] the world is built; the game prepares until it is ready to play", __func__);
}

void CGame::UpdateLoading()
{
	if (gameOver && loading::GetPhase() != loading::Phase::Started) {
		// The match ended before it began (kicked, lost the server): no start comes, so the
		// screen goes and the end of the game shows under the player's own input.
		recoil::return_freed_at_once(false);
		ReleaseLoadingScreen();
		return;
	}
	loading::Beat();
	clientNet->ReportLoading();
	switch (loading::GetPhase()) {
		case loading::Phase::Preparing: {
			preparingFrames += 1;
			const bool ready = nativeInterfaceSystem == nullptr ||
				nativeInterfaceSystem->LoadFrame(static_cast<std::uint32_t>(preparingFrames));
			const spring_time now = spring_gettime();
			if (!ready) {
				if (now - preparingLogged >= spring_secs(5)) {
					preparingLogged = now;
					LOG("[Game::%s] still preparing: %d loading frames, %.1f s", __func__, preparingFrames,
						(now - preparingSince).toSecsf());
				}
				return;
			}
			LOG("[Game::%s] ready to play after %d loading frames, %d ms", __func__, preparingFrames,
				static_cast<int>((now - preparingSince).toMilliSecsi()));
			// Loading is over: what it freed goes back to the system, still under the loading screen.
			recoil::return_freed_at_once(false);
			recoil::return_freed();
			LOG("[Game::%s] freed memory returned to the system in %d ms", __func__,
				static_cast<int>((spring_gettime() - now).toMilliSecsi()));
			loading::SetPhase(loading::Phase::Waiting);
			readySince = now;
			FinishedLoading();
			if (playing) {
				// A running save: the server's match goes on, no NETMSG_STARTPLAYING comes.
				loading::SetPhase(loading::Phase::Started);
				ReleaseLoadingScreen();
			} else if (!gu->spectating &&
				(gameSetup->startPosType == CGameSetup::StartPos_ChooseInGame || gameSetup->waitForReady)) {
				// The match waits for this player to act: choose a start position and ready up
				// (GameSetupDrawer), or, with WaitForReady, a game that sends ready from its own
				// draws. The screen goes now, the world and the game's draw callins run under it.
				ReleaseLoadingScreen();
			}
		} break;
		case loading::Phase::Waiting: {
			// Asked by a module, maybe by the screen itself: it goes here, outside its draw. An
			// intro that stopped can no longer ask, and its notice must not hide who is waited for.
			const bool asked = loading::TakeShowWorldRequest();
			if (loadingScreen != nullptr && (asked || !loadingScreen->StoppedReason().empty())) {
				LOG("[Game::%s] the world shows while the match waits for players", __func__);
				ReleaseLoadingScreen();
			}
		} break;
		case loading::Phase::Started: {
			// StartPlaying set it, inside the synced section: the screen goes here, outside.
			ReleaseLoadingScreen();
		} break;
		default: {
		} break;
	}
}

void CGame::ReleaseLoadingScreen()
{
	if (loadingScreen == nullptr)
		return;
	loadingScreen.reset();
	BootScreen::EndDraw();
	CLoadScreen::SuspendGameInput(false);
}

void CGame::DrawLoadingScreen()
{
	if (loadingScreen == nullptr || loading::GetPhase() == loading::Phase::Started)
		return;
	// The world, when a module asked for it this frame (its warm-up draws), is under the screen.
	loadingScreen->Update();
	// empty while an intro still runs
	if (!loadingScreen->StoppedReason().empty()) {
		CLoadScreen::DrawIntroStopped("");
		return;
	}
	ClearScreen();
	CLoadScreen::DrawWasmIntro(*loadingScreen);
}

void CGame::FinishedLoading()
{
	// Tells the server this client has loaded: the match starts once every client has.
	const CPlayer* p = playerHandler.Player(gu->myPlayerNum);

	clientNet->Send(CBaseNetProtocol::Get().SendPlayerName(gu->myPlayerNum, p->name));
	#ifdef SYNCCHECK
	clientNet->Send(CBaseNetProtocol::Get().SendPathCheckSum(gu->myPlayerNum, pathManager->GetPathCheckSum()));
	#endif
	mouse->ShowMouse();

	#if !defined(HEADLESS) && !defined(NO_SOUND)
	// NB: sound is initialized at this point, but EFX support is *not* guaranteed
	efx.CommitEffects(mapInfo->efxprops);
	#endif

	if (IsSavedGame())
		StartOverlapAfterLoad();
}

void CGame::FinishLoad(std::vector<std::string> contentErrors, bool forcedQuit)
{
	auto& globalQuit = gu->globalQuit;
	bool rejectedModuleAdmission = false;
	bool rejectedWasmModules = false;

	// Register native event clients before save-game loading or GamePreload so
	// native modules observe the same lifecycle boundary as Lua handles.
	if (!forcedQuit) {
		nativeInterfaceSystem = std::make_unique<NativeInterfaceSystem>();

		// Rules modules come from the game VFS and Gaia modules from the map VFS,
		// matching the corresponding Lua loader namespaces. Every manifest is
		// optional; if present, their declarations and module bytes are validated
		// before GamePreload so synced identity is fixed before simulation starts.
		// wasm/manifest.txt is the game's manifest outside the Lua folders: each of
		// its lines names its module's environment, so one file declares a game's
		// rules, UI and job modules alike. The LuaRules/ and LuaUI/ manifests are
		// still read, as before, for games that keep them there.
		std::string wasmError;
		if (!nativeInterfaceSystem->LoadNativeModules(nativeModuleSelection)) {
			LOG_L(L_ERROR, "The selected game's native simulation failed to load");
			rejectedModuleAdmission = true;
			forcedQuit = true;
		} else if (nativeInterfaceSystem->AllowsWasmManifests(nativeModuleSelection) &&
			(!nativeInterfaceSystem->LoadWasmManifest("wasm/manifest.txt", SPRING_VFS_MOD, wasmError) ||
			 !nativeInterfaceSystem->LoadWasmManifest("LuaRules/wasm/manifest.txt", SPRING_VFS_MOD, wasmError) ||
			 !nativeInterfaceSystem->LoadWasmManifest("LuaGaia/wasm/manifest.txt", SPRING_VFS_MAP, wasmError) ||
			 !nativeInterfaceSystem->LoadWasmManifest("LuaUI/wasm/manifest.txt", SPRING_VFS_MOD, wasmError))) {
			contentErrors.emplace_back(wasmError);
			nativeInterfaceSystem->UnloadAllWasmModules();
			rejectedWasmModules = true;
			forcedQuit = true;
		}
		if (!forcedQuit && !nativeInterfaceSystem->FinalizeModuleAdmission(nativeModuleSelection)) {
			LOG_L(L_ERROR, "The selected synced module backend is unavailable or conflicts with a Wasm provider");
			rejectedModuleAdmission = true;
			forcedQuit = true;
		}
		loading::SetWorldStep(10, WORLD_STEPS);
	}

	if (!forcedQuit) {
		try {
			LOG("[Game::%s][7] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			if (!globalQuit && saveFileHandler != nullptr) {
				loadscreen->SetLoadMessage("Loading Saved Game");
				{
					auto lock = CLoadLock::GetUniqueLock();
					saveFileHandler->LoadGame();
					Watchdog::ClearTimer(WDT_LOAD);
				}
				LoadLua(false, true);
				Watchdog::ClearTimer(WDT_LOAD);
			} else {
				ENTER_SYNCED_CODE();
				{
					auto lock = CLoadLock::GetUniqueLock();
					eventHandler.GamePreload();
					Watchdog::ClearTimer(WDT_LOAD);
					eventHandler.CollectGarbage(true);
					Watchdog::ClearTimer(WDT_LOAD);
				}
				LEAVE_SYNCED_CODE();
			}
			loading::SetWorldStep(11, WORLD_STEPS);
			// Update height bounds and pathing after pregame or a saved game load.
			{
				ENTER_SYNCED_CODE();
				//needed in case pre-game terraform changed the map
				readMap->UpdateHeightBounds();
				Watchdog::ClearTimer(WDT_LOAD);
				pathManager->PostFinalizeRefresh();
				Watchdog::ClearTimer(WDT_LOAD);
				LEAVE_SYNCED_CODE();
			}

			{
				char msgBuf[512];

				SNPRINTF(msgBuf, sizeof(msgBuf), "[Game::%s][lua{Rules,Gaia}={%p,%p}][locale=\"%s\"]", __func__, luaRules, luaGaia, setlocale(LC_ALL, nullptr));
				CLIENT_NETLOG(gu->myPlayerNum, LOG_LEVEL_INFO, msgBuf);
			}
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][7] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	if (!forcedQuit) {
		try {
			LOG("[Game::%s][8] globalQuit=%d forcedQuit=%d", __func__, globalQuit.load(), forcedQuit);

			LoadSkirmishAIs();
			loading::SetWorldStep(12, WORLD_STEPS);
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][8] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	if (!forcedQuit && !configHandler->GetBool("PreloadModels")) {
		// Without the preload of every model, the models the game queued while loading (its
		// match's roster, from its Lua or native modules) still go to the GPU now, on the
		// loading screen, rather than at their first sight in the game.
		try {
			loadscreen->SetLoadMessage("Uploading Models");
			modelLoader.UploadLoadedModels();
			Watchdog::ClearTimer(WDT_LOAD);
		} catch (const content_error& e) {
			contentErrors.emplace_back(e.what());
			LOG_L(L_ERROR, "[Game::%s][9] forced quit with exception \"%s\"", __func__, e.what());
			forcedQuit = true;
		}
	}

	loading::SetWorldStep(WORLD_STEPS, WORLD_STEPS);
	Watchdog::DeregisterThread(WDT_LOAD);
	AddTimedJobs();

	// The simulation is whole when its modules are refused, as it is for the destructor: a replay
	// leaves for the menu it was chosen in (BeginPreparing, once the loading screen is gone).
	if ((rejectedModuleAdmission || rejectedWasmModules) && gameSetup->hostDemo && luaMenuController != nullptr && luaMenuController->HasMenu()) {
		leaveReason = rejectedWasmModules ? contentErrors.back() : "";
		if (leaveReason.empty())
			leaveReason = "its game modules could not be loaded";
		LOG_L(L_ERROR, "[Game::%s] the replay cannot be played: %s", __func__, leaveReason.c_str());
		loadDone = true;
		return;
	}

	if (forcedQuit)
		// Module admission follows simulation setup. Its rejection can use the
		// normal simulation destructor, including jobs and unit scripts.
		spring::exitCode = rejectedModuleAdmission ? spring::EXIT_CODE_FAILURE : spring::EXIT_CODE_NOLOAD;

	if (!contentErrors.empty())
		ErrorMessageBox(fmt::format("Errors:\n{}", fmt::join(contentErrors, "\n")).c_str(), "Recoil: caught content_error(s)", MBF_OK | MBF_CRASH);

	loadDone = true;
	globalQuit = globalQuit | forcedQuit;
}


void CGame::LoadMap(const std::string& mapFileName)
{
	ENTER_SYNCED_CODE();

	{
		SCOPED_ONCE_TIMER("Game::LoadMap");
		loadscreen->SetLoadMessage("Parsing Map Information");

		waterRendering->Init();
		mapRendering->Init();

		// simulation components
		helper->Init();
		readMap = CReadMap::LoadMap(mapFileName);

		/* Uses half-size grid because it *incorrectly* assumes
		 * building positions are always snapped to the build grid. */
		static_assert(BUILD_GRID_RESOLUTION == 2);
		// a null map has no ground to build on or for objects to block, and no grids for either
		buildingMaskMap.Init(readMap->IsNullMap()? 0: mapDims.hmapx * mapDims.hmapy);
		groundBlockingObjectMap.Init(readMap->IsNullMap()? 0: mapDims.mapSquares);
		yardmapStatusEffectsMap.InitNewYardmapStatusEffectsMap(readMap->IsNullMap());
	}

	LEAVE_SYNCED_CODE();
}


void CGame::LoadDefs(LuaParser* defsParser)
{
	ENTER_SYNCED_CODE();

	{
		SCOPED_ONCE_TIMER("Game::LoadDefs (GameData)");
		loadscreen->SetLoadMessage("Loading GameData Definitions");

		defsParser->SetupLua(true, true);
		// customize the defs environment; LuaParser has no access to LuaSyncedRead
		#define LSR_ADDFUNC(f) defsParser->AddFunc(#f, LuaSyncedRead::f)
		defsParser->GetTable("Spring");

		LSR_ADDFUNC(GetModOptions);
		LSR_ADDFUNC(GetModOption);
		LSR_ADDFUNC(GetMapOptions);
		LSR_ADDFUNC(GetMapOption);
		LSR_ADDFUNC(GetTeamLuaAI);
		LSR_ADDFUNC(GetTeamList);
		LSR_ADDFUNC(GetGaiaTeamID);
		LSR_ADDFUNC(GetPlayerList);
		LSR_ADDFUNC(GetAllyTeamList);
		LSR_ADDFUNC(GetTeamInfo);
		LSR_ADDFUNC(GetAllyTeamInfo);
		LSR_ADDFUNC(GetAIInfo);
		LSR_ADDFUNC(GetTeamAllyTeamID);
		LSR_ADDFUNC(AreTeamsAllied);
		LSR_ADDFUNC(ArePlayersAllied);
		LSR_ADDFUNC(GetSideData);

		defsParser->EndTable();
		#undef LSR_ADDFUNC

		// run the parser
		if (!defsParser->Execute())
			throw content_error("Defs-Parser: " + defsParser->GetErrorLog());

		const LuaTable& root = defsParser->GetRoot();

		if (!root.IsValid())
			throw content_error("Error loading gamedata definitions");

		// bail now if any of these tables are invalid
		// makes searching for errors that much easier
		if (!root.SubTable("UnitDefs").IsValid())
			throw content_error("Error loading UnitDefs");

		if (!root.SubTable("FeatureDefs").IsValid())
			throw content_error("Error loading FeatureDefs");

		if (!root.SubTable("WeaponDefs").IsValid())
			throw content_error("Error loading WeaponDefs");

		if (!root.SubTable("ArmorDefs").IsValid())
			throw content_error("Error loading ArmorDefs");

		if (!root.SubTable("MoveDefs").IsValid())
			throw content_error("Error loading MoveDefs");

	}

	{
		loadscreen->SetLoadMessage("Loading Radar Icons");
		auto lock = CLoadLock::GetUniqueLock();
		icon::iconHandler.Init();
	}
	{
		SCOPED_ONCE_TIMER("Game::LoadDefs (Sound)");
		loadscreen->SetLoadMessage("Loading Sound Definitions");

		LuaParser soundDefsParser("gamedata/sounds.lua", SPRING_VFS_MOD_BASE, SPRING_VFS_MOD_BASE);
		soundDefsParser.GetTable("Spring");
		soundDefsParser.AddFunc("GetModOptions", LuaSyncedRead::GetModOptions);
		soundDefsParser.AddFunc("GetMapOptions", LuaSyncedRead::GetMapOptions);
		soundDefsParser.EndTable();

		sound->LoadSoundDefs(&soundDefsParser);
		chatSound = sound->GetDefSoundId("IncomingChat");
	}

	LEAVE_SYNCED_CODE();
}


void CGame::PreLoadSimulation(LuaParser* defsParser)
{
	ZoneScoped;
	ENTER_SYNCED_CODE();

	loadscreen->SetLoadMessage("Creating Smooth Height Mesh");
	smoothGround.Init(int2(mapDims.mapx, mapDims.mapy), modInfo.smoothMeshResDivider, modInfo.smoothMeshSmoothRadius);

	loadscreen->SetLoadMessage("Creating QuadField & CEGs");
	moveDefHandler.Init(defsParser);
	bool sparseQuads = false;
	if (readMap->IsNullMap()) {
		const size_t quadSize = modInfo.quadFieldQuadSizeInElmos;
		const size_t cells = (size_t(mapDims.mapx) * SQUARE_SIZE / quadSize) * (size_t(mapDims.mapy) * SQUARE_SIZE / quadSize);
		const size_t bytesPerCell = sizeof(CQuadField::Quad) + teamHandler.ActiveAllyTeams() * sizeof(std::vector<CUnit*>);
		sparseQuads = quadstorage::UseSparse(configHandler->GetInt("SparseMapQuadField"), cells, bytesPerCell);
	}
	quadField.Init(int2(mapDims.mapx, mapDims.mapy), modInfo.quadFieldQuadSizeInElmos, sparseQuads);
	damageArrayHandler.Init(defsParser);
	explGenHandler.Init();
}

void CGame::PostLoadSimulation(LuaParser* defsParser)
{
	ZoneScoped;
	CommonDefHandler::InitStatic();

	{
		SCOPED_ONCE_TIMER("Game::PostLoadSim (WeaponDefs)");
		loadscreen->SetLoadMessage("Loading Weapon Definitions");
		weaponDefHandler->Init(defsParser);
	}
	{
		SCOPED_ONCE_TIMER("Game::PostLoadSim (UnitDefs)");
		loadscreen->SetLoadMessage("Loading Unit Definitions");
		unitDefHandler->Init(defsParser);
	}
	{
		SCOPED_ONCE_TIMER("Game::PostLoadSim (FeatureDefs)");
		loadscreen->SetLoadMessage("Loading Feature Definitions");
		featureDefHandler->Init(defsParser);
	}

	CUnit::InitStatic();
	CCommandAI::InitCommandDescriptionCache();
	CUnitScriptFactory::InitStatic();
	CUnitScriptEngine::InitStatic();
	MoveTypeFactory::InitStatic();
	CWeaponLoader::InitStatic(unitDefHandler);

	unitHandler.Init();
	featureHandler.Init();
	projectileHandler.Init();

	// the pools are zero static storage, which becomes resident when written
	if (modInfo.prefaultObjectPools) {
		unitMemPool.prefault();
		featureMemPool.prefault();
		weaponMemPool.prefault();
		projMemPool.prefault();
	}
	NanoParticles::Init();
	CLosHandler::InitStatic();

	readMap->InitHeightMapDigestVectors(losHandler->los.size);

	// pre-load the PFS, gets finalized after Lua
	//
	// features loaded from the map (and any terrain changes
	// made by Lua while loading) would otherwise generate a
	// queue of pending PFS updates, which should be consumed
	// to avoid blocking regular updates from being processed
	// however, doing so was impossible without stalling the
	// loading thread for *minutes* in the worst-case scenario
	//
	// the only disadvantage is that LuaPathFinder can not be
	// used during Lua initialization anymore (not a concern)
	//
	// NOTE:
	//   the cache written to disk will reflect changes made by
	//   Lua which can vary each run with {mod,map}options, etc
	//   --> need a way to let Lua flush it or re-calculate map
	//   checksum (over heightmap + blockmap, not raw archive)
	mapDamage = IMapDamage::InitMapDamage();
	pathManager = IPathManager::GetInstance(modInfo.pathFinderSystem);
	moveDefHandler.PostSimInit();

	// load map-specific features
	loadscreen->SetLoadMessage("Initializing Map Features");
	featureDefHandler->LoadFeatureDefsFromMap();
	if (saveFileHandler == nullptr)
		featureHandler.LoadFeaturesFromMap();

	// must be called after features are all loaded
	unitDefHandler->SanitizeUnitDefs();

	envResHandler.LoadTidal(mapInfo->map.tidalStrength);
	envResHandler.LoadWind(mapInfo->atmosphere.minWind, mapInfo->atmosphere.maxWind);


	inMapDrawerModel = new CInMapDrawModel();
	inMapDrawer = new CInMapDraw();

	LEAVE_SYNCED_CODE();
}


void CGame::PreLoadRendering()
{
	ZoneScoped;
	auto lock = CLoadLock::GetUniqueLock();

	geometricObjects = new CGeometricObjects();

	// load components that need to exist before PostLoadSimulation
	modelUniformsStorage.Init();
	//transformsMemStorage.Init(); // Add?

	transformsUploader.Init();
	modelUniformsUploader.Init();
	worldDrawer.InitPre();
}

void CGame::PostLoadRendering() {
	ZoneScoped;
	worldDrawer.InitPost();
}


void CGame::LoadInterface()
{
	ZoneScoped;
	auto lock = CLoadLock::GetUniqueLock();

	camHandler->Init();
	mouse->ReloadCursors();

	selectedUnitsHandler.Init(playerHandler.ActivePlayers());

	// NB: these are also added to word-completion
	syncedGameCommands->AddDefaultActionExecutors();
	unsyncedGameCommands->AddDefaultActionExecutors();

	// interface components
	cmdColors.LoadConfigFromFile("cmdcolors.txt");

	keyBindings.Init();
	keyBindings.LoadDefaults();
	keyBindings.Load();

	{
		SCOPED_ONCE_TIMER("Game::LoadInterface (Console)");

		gameConsoleHistory.Init();
		gameTextInput.ClearInput();

		wordCompletion.Init();

		for (int pp = 0; pp < playerHandler.ActivePlayers(); pp++) {
			wordCompletion.AddWordRaw(playerHandler.Player(pp)->name, false, false, false);
		}

		// add the Skirmish AIs instance names to word completion (eg for chatting)
		for (const auto& ai: skirmishAIHandler.GetAllSkirmishAIs()) {
			wordCompletion.AddWordRaw(ai.second->name + " ", false, false, false);
		}
		// add the available Skirmish AI libraries to word completion, for /aicontrol
		for (const auto& aiLib: aiLibManager->GetSkirmishAIKeys()) {
			wordCompletion.AddWordRaw(aiLib.GetShortName() + " " + aiLib.GetVersion() + " ", false, false, false);
		}

		// add the available Lua AI implementations to word completion, for /aicontrol
		for (const std::string& sn: skirmishAIHandler.GetLuaAIImplShortNames()) {
			wordCompletion.AddWordRaw(sn + " ", false, false, false);
		}

		// register {Unit,Feature}Def names
		for (const auto& pair: unitDefHandler->GetUnitDefIDs()) {
			wordCompletion.AddWordRaw(pair.first + " ", false, true, false);
		}
		for (const auto& pair: featureDefHandler->GetFeatureDefIDs()) {
			wordCompletion.AddWordRaw(pair.first + " ", false, true, false);
		}

		// register /command's
		for (const auto& pair: syncedGameCommands->GetActionExecutors()) {
			wordCompletion.AddWordRaw("/" + pair.first + " ", true, false, false);
		}
		for (const auto& pair: unsyncedGameCommands->GetActionExecutors()) {
			wordCompletion.AddWordRaw("/" + pair.first + " ", true, false, false);
		}
		// legacy commands without executors
		for (const auto& pair: gameCommandConsole.GetCommandMap()) {
			wordCompletion.AddWordRaw("/" + pair.first + " ", true, false, false);
		}

		wordCompletion.Sort();
		wordCompletion.Filter();
	}

	tooltip = new CTooltipConsole();
	guihandler = new CGuiHandler();
	minimap = new CMiniMap();
	resourceBar = new CResourceBar();
	selectionKeys.Init();

	uiGroupHandlers.clear();
	uiGroupHandlers.reserve(teamHandler.ActiveTeams());

	for (int t = 0; t < teamHandler.ActiveTeams(); ++t) {
		uiGroupHandlers.emplace_back(t);
	}

	if (saveFileHandler == nullptr) {
		// note: disable is needed in case user reloads before StartPlaying
		GameSetupDrawer::Disable();
		GameSetupDrawer::Enable();
	}

}

void CGame::LoadLua(bool dryRun, bool onlyUnsynced)
{
	ZoneScoped;
	assert(!(dryRun && onlyUnsynced));
	// Game-owned Lua/native contexts are created during loading, before the
	// load screen hands control to the game controller. Switch ownership before
	// those contexts are registered so they cannot be classified as menu UI.
	// With LoadingMT=1 this is the loading thread: the switch deletes RmlUi's textures, so it takes
	// the GL context, and the main thread, which draws only while it holds the lock, waits.
	{
		auto lock = CLoadLock::GetUniqueLock();
		if (CLuaMenuController::GameBehindMenu())
			RmlGui::SetMenuPhase(false);
		else
			RmlGui::SetMenuActive(false);
	}
	// Lua components
	ENTER_SYNCED_CODE();
	CLuaHandle::SetDevMode(gameSetup->luaDevMode);
	LOG("[Game::%s] Lua developer mode %sabled", __func__, (CLuaHandle::GetDevMode()? "en": "dis"));

	const std::string prefix = (dryRun ? "Synced " : (onlyUnsynced ? "Unsynced " : ""));
	const std::string names[] = {"LuaRules", "LuaGaia"};

	CSplitLuaHandle* handles[] = {luaRules, luaGaia};
	decltype(&CLuaRules::LoadFreeHandler) loaders[] = {CLuaRules::LoadFreeHandler, CLuaGaia::LoadFreeHandler};
	decltype(&CLuaRules::FreeHandler) unloaders[] = {CLuaRules::FreeHandler, CLuaGaia::FreeHandler};

	for (int i = 0; i < 2; i++) {
		loadscreen->SetLoadMessage("Loading " + prefix + names[i]);

		if (onlyUnsynced && handles[i] != nullptr) {
			if (!handles[i]->InitUnsynced())
				unloaders[i]();
		} else {
			loaders[i](dryRun);
		}
	}

	LEAVE_SYNCED_CODE();

	if (!dryRun) {
		loadscreen->SetLoadMessage("Loading LuaUI");
		auto lock = CLoadLock::GetUniqueLock();
		CLuaUI::LoadFreeHandler();
	}
}

void CGame::LoadSkirmishAIs()
{
	if (gameSetup->hostDemo)
		return;
	// happens if LoadInterface was skipped or interrupted on forcedQuit
	// the AI callback code expects this to be non-empty on construction
	if (uiGroupHandlers.empty())
		return;

	// create Skirmish AI's if required
	const std::vector<uint8_t>& localAIs = skirmishAIHandler.GetSkirmishAIsByPlayer(gu->myPlayerNum);
	if (localAIs.empty() && !IsSavedGame())
		return;

	SCOPED_ONCE_TIMER("Game::LoadSkirmishAIs");
	loadscreen->SetLoadMessage("Loading Skirmish AIs");

	for (uint8_t localAI: localAIs)
		skirmishAIHandler.CreateLocalSkirmishAI(localAI, IsSavedGame());

	if (IsSavedGame()) {
		saveFileHandler->LoadAIData();

		for (uint8_t localAI: localAIs)
			skirmishAIHandler.PostLoadSkirmishAI(localAI);
	}
}

void CGame::LoadFinalize()
{
	ZoneScoped;
	{
		loadscreen->SetLoadMessage("[" + std::string(__func__) + "] finalizing PFS");

		ENTER_SYNCED_CODE();
		const std::uint64_t dt = pathManager->Finalize();
		const std::uint32_t cs = pathManager->GetPathCheckSum();
		LEAVE_SYNCED_CODE();

		loadscreen->SetLoadMessage(
			"[" + std::string(__func__) + "] finalized PFS " +
			"(" + IntToString(dt, "%ld") + "ms, checksum " + IntToString(cs, "%08x") + ")"
		);
	}

	lastReadNetTime = spring_gettime();
	lastSimFrameTime = lastReadNetTime;
	lastDrawFrameTime = lastReadNetTime;
	updateDeltaSeconds = 0.0f;
}


void CGame::PostLoad()
{
	RECOIL_DETAILED_TRACY_ZONE;
	GameSetupDrawer::Disable();

	Sim::systemUtils.NotifyPostLoad();

	if (gameServer != nullptr) {
		gameServer->PostLoad(gs->frameNum);
	}
}


void CGame::KillLua(bool dtor)
{
	RECOIL_DETAILED_TRACY_ZONE;
	SimRenderBridge::StopSimThread();
	// belongs here; destructs LuaIntro (which might access sound, etc)
	// if LoadingMT=1, a reload-request might be seen by SpringApp::Run
	// while the loading thread is still alive so this must go first
	assert((!dtor) || (loadscreen == nullptr));

	LOG("[Game::%s][0] dtor=%d loadscreen=%p", __func__, dtor, loadscreen);
	CLoadScreen::DeleteInstance();

	// Module shutdown restores UI state and releases sound/Rml resources. Do it
	// before their host services disappear, rather than in member destruction.
	if (nativeInterfaceSystem != nullptr)
		nativeInterfaceSystem->ShutdownModules();
	// Output streams a module left open end with the game; what was written is on disk already.
	if (const std::size_t closed = CloseGameOutputStreams(); closed > 0)
		LOG("[Game::%s] closed " _STPF_ " output stream(s) left open", __func__, closed);

	// kill LuaUI here, various handler pointers are invalid in ~GuiHandler
	LOG("[Game::%s][1] dtor=%d luaUI=%p", __func__, dtor, luaUI);
	CLuaUI::FreeHandler();

	ENTER_SYNCED_CODE();
	LOG("[Game::%s][2] dtor=%d luaGaia=%p", __func__, dtor, luaGaia);
	CLuaGaia::FreeHandler();

	LOG("[Game::%s][3] dtor=%d luaRules=%p", __func__, dtor, luaRules);
	CLuaRules::FreeHandler();
	spring::benchmark_callins::Flush();

	CSplitLuaHandle::ClearGameParams();
	LEAVE_SYNCED_CODE();


	LOG("[Game::%s][4] dtor=%d", __func__, dtor);
	LuaOpenGL::Free();

	LOG("[Game::%s][5] dtor=%d", __func__, dtor);
	creg::UnregisterAllCFunctions();
}

void CGame::KillMisc()
{
	RECOIL_DETAILED_TRACY_ZONE;
	LOG("[Game::%s][1]", __func__);
	CEndGameBox::Destroy();
	IVideoCapturing::FreeInstance();

	LOG("[Game::%s][2]", __func__);
	// delete this first since AI's might call back into sim-components in their dtors
	// this means the simulation *should not* assume the EOH still exists on game exit
	CEngineOutHandler::Destroy();

	LOG("[Game::%s][3]", __func__);
	// TODO move these to the end of this dtor, once all action-executors are registered by their respective engine sub-parts
	UnsyncedGameCommands::DestroyInstance(gu->globalReload);
	SyncedGameCommands::DestroyInstance(gu->globalReload);
}

void CGame::KillRendering()
{
	RECOIL_DETAILED_TRACY_ZONE;
	LOG("[Game::%s][1]", __func__);
	icon::iconHandler.Kill();
	spring::SafeDelete(geometricObjects);
	worldDrawer.Kill();

	modelUniformsStorage.Kill();
	//transformsMemStorage.Kill(); //Add?

	transformsUploader.Kill();
	modelUniformsUploader.Kill();
}

void CGame::KillInterface()
{
	RECOIL_DETAILED_TRACY_ZONE;
	LOG("[Game::%s][1]", __func__);
	ProfileDrawer::SetEnabled(false);
	camHandler->Kill();
	selectedUnitsHandler.Kill();
	spring::SafeDelete(guihandler);
	spring::SafeDelete(minimap);
	spring::SafeDelete(resourceBar);
	spring::SafeDelete(tooltip); // CTooltipConsole*

	LOG("[Game::%s][2]", __func__);
	// drop emulated input state (game-scoped, like the bindings below); no-fire
	// since the Lua handles are being destroyed
	LuaDebugExtra::ClearEmulatedInput(false);
	keyBindings.Kill();
	selectionKeys.Kill(); // CSelectionKeyHandler*
	spring::SafeDelete(inMapDrawerModel);
	spring::SafeDelete(inMapDrawer);
}

void CGame::KillSimulation()
{
	RECOIL_DETAILED_TRACY_ZONE;
	LOG("[Game::%s][1]", __func__);

	// a failed load leaves half-initialized objects behind, freeing them crashes
	if (spring::exitCode == spring::EXIT_CODE_NOLOAD && gu->globalQuit) {
		LOG_L(L_WARNING, "[Game::%s] simulation never finished loading, leaking it", __func__);
		return;
	}

	// Kill all teams that are still alive, in
	// case the game did not do so through Lua.
	//
	// must happen after Lua (cause CGame is already
	// null'ed and Died() causes a Lua event, which
	// could issue Lua code that tries to access it)
	for (int t = 0; t < teamHandler.ActiveTeams(); ++t) {
		teamHandler.Team(t)->Died(false);
	}

	LOG("[Game::%s][2]", __func__);
	unitHandler.DeleteScripts();

	featureHandler.Kill(); // depends on unitHandler (via ~CFeature)
	unitHandler.Kill();
	projectileHandler.Kill();
	NanoParticles::Kill();

	LOG("[Game::%s][3]", __func__);
	IPathManager::FreeInstance(pathManager);
	IMapDamage::FreeMapDamage(mapDamage);

	spring::SafeDelete(readMap);
	smoothGround.Kill();

	groundBlockingObjectMap.Kill();
	buildingMaskMap.Kill();

	CLosHandler::KillStatic(gu->globalReload);
	quadField.Kill();
	moveDefHandler.Kill();
	unitDefHandler->Kill();
	featureDefHandler->Kill();
	CollisionMesh::ClearCache();
	weaponDefHandler->Kill();
	damageArrayHandler.Kill();
	explGenHandler.Kill();
	spring::SafeDelete((mapInfo = const_cast<CMapInfo*>(mapInfo)));

	LOG("[Game::%s][4]", __func__);
	CCommandAI::KillCommandDescriptionCache();
	CUnitScriptEngine::KillStatic();
	CWeaponLoader::KillStatic();
	CommonDefHandler::KillStatic();

	Sim::ClearRegistry();
}





void CGame::ResizeEvent()
{
	LOG("[Game::%s][1]", __func__);

	{
		SCOPED_ONCE_TIMER("Game::ViewResize")

		if (minimap != nullptr)
			minimap->UpdateGeometry();

		//recreate water on resize (lazy but works)
		const auto wt = IWater::GetWater()->GetID();
		IWater::KillWater();
		IWater::SetWater(wt);
	}

	LOG("[Game::%s][2]", __func__);

	{
		SCOPED_ONCE_TIMER("EventHandler::ViewResize");

		gameTextInput.ViewResize();
		eventHandler.ViewResize();
	}
}

int CGame::KeyPressed(int keyCode, int scanCode, bool isRepeat)
{
	if (CLuaMenuController::GameBehindMenu()) {
		luaMenuController->KeyPressedInFrontOfGame(keyCode, scanCode, isRepeat);
		return 0;
	}
	// Under the loading screen keys reach no game binding or module, as while the world is built.
	if (loadingScreen != nullptr)
		return 0;
	gameInputReceiver.KeyPressed(keyCode, scanCode, isRepeat);
	return 0;
}

int CGame::KeyReleased(int keyCode, int scanCode)
{
	if (CLuaMenuController::GameBehindMenu()) {
		CGameInputReceiver::ReleaseCameraKey(keyCode, scanCode);
		luaMenuController->KeyReleasedInFrontOfGame(keyCode, scanCode);
		return 0;
	}
	if (loadingScreen != nullptr) {
		CGameInputReceiver::ReleaseCameraKey(keyCode, scanCode);
		return 0;
	}
	gameInputReceiver.KeyReleased(keyCode, scanCode);
	return 0;
}

CInputReceiver* CGame::GetInputReceiver()
{
	return &gameInputReceiver;
}

int CGame::KeyMapChanged()
{
	RECOIL_DETAILED_TRACY_ZONE;
	eventHandler.KeyMapChanged();

	return 0;
}

int CGame::TextInput(const std::string& utf8Text)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CLuaMenuController::GameBehindMenu()) {
		luaMenuController->TextInputInFrontOfGame(utf8Text);
		return 0;
	}
	if (loadingScreen != nullptr)
		return 0;
	if (RmlGui::ProcessTextInput(utf8Text))
		return 0;

	if (eventHandler.TextInput(utf8Text))
		return 0;

	return (gameTextInput.SetInputText(utf8Text));
}

int CGame::TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CLuaMenuController::GameBehindMenu()) {
		luaMenuController->TextEditingInFrontOfGame(utf8Text, start, length);
		return 0;
	}
	if (loadingScreen != nullptr)
		return 0;
	if (eventHandler.TextEditing(utf8Text, start, length))
		return 0;

	return (gameTextInput.SetEditText(utf8Text));
}


namespace {
	// The draw's place in game time (globalRendering->timeOffset); see SimRenderClock.h.
	SimRenderBridge::DrawClock drawClock;
	// Set by BeginOverlapRenderFrame for this frame's draw.
	bool overlapDrawClock = false;
	// For the trace: the newest published frame this draw knew of, and when it was published.
	int drawClockNewest = 0;
	double drawClockNewestMs = 0.0;
	bool drawClockHeld = false;

	double ToMs(spring_time time) { return time.toMicroSecs<double>() / 1000; }

	struct ScopedSyncedCode {
		ScopedSyncedCode() { ENTER_SYNCED_CODE(); }
		~ScopedSyncedCode() { LEAVE_SYNCED_CODE(); }
	};
}

void CGame::StepSimThreadOnce()
{
	RECOIL_DETAILED_TRACY_ZONE;
	good_fpu_control_registers("CGame::StepSimThreadOnce");
	if (nativeInterfaceSystem && nativeInterfaceSystem->HasPendingNativeFault())
		return;

	clientNet->FlushClientSends();
	clientNet->Update();
	const ScopedSyncedCode syncedCode;
	SimRenderBridge::ApplyLocalPerspective();
	SimRenderBridge::ApplySimulationActions(this);
	SimRenderBridge::ApplyInputStats();
	SimRenderBridge::ApplyBuildPlacementRequests();
	ClientReadNet(); // issues new SimFrame()s
	static spring_time lastIdleGarbageCollection = spring_notime;
	const spring_time now = spring_gettime();
	if ((now - lastIdleGarbageCollection).toMilliSecsf() >= 1000.0f / GAME_SPEED) {
		lastIdleGarbageCollection = now;
		CollectIdleGarbage(now);
	}

	if (!gameOver) {
		if (clientNet->NeedsReconnect())
			clientNet->AttemptReconnect(SpringVersion::GetSync(), Platform::GetPlatformStr());

		if (clientNet->CheckTimeout(0, gs->PreSimFrame()))
			GameEnd({}, true);
	}

}

void CGame::CollectIdleGarbage(spring_time now)
{
	// SimFrame normally handles GC. This also covers pauses and network stalls.
	const float sinceFrame = (now - lastSimFrameNetPacketTime).toMilliSecsf();
	if (luaGCControl == 1 || sinceFrame > 5000.0f / (GAME_SPEED * gs->speedFactor))
		eventHandler.CollectGarbage(false);
}

bool CGame::Update()
{
	RECOIL_DETAILED_TRACY_ZONE;
	good_fpu_control_registers("CGame::Update");

	if (losHandler != nullptr)
		losHandler->drawnFor = gu->myAllyTeam; // from the next render snapshot on
	jobDispatcher.Update();
	if (CLuaMenuController::GameBehindMenu())
		luaMenuController->UpdateInFrontOfGame();
	if (SimRenderBridge::IsRunning()) {
		SimRenderBridge::CheckSimThreadError();
		SendClientProcUsage();
		const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
		static const bool perfUnpaused = [] { const char* value = std::getenv("SPRING_PERF_UNPAUSED"); return value != nullptr && std::string_view(value)=="1"; }();
		static bool perfUnpauseRequested = false;
		if (!snapshot->paused) perfUnpauseRequested = false;
		if (perfUnpaused && snapshot->paused && !perfUnpauseRequested) {
			ActionPressed(Action("pause 0"), false);
			perfUnpauseRequested = true;
		}
		ApplyDeferredConfigWrites();
	} else {
		clientNet->Update();

		// When video recording do step by step simulation, so each simframe gets a corresponding videoframe
		// FIXME: SERVER ALREADY DOES THIS BY ITSELF
		if (playing && gameServer != nullptr && videoCapturing->AllowRecord())
			gameServer->CreateNewFrame(false, true);

		ENTER_SYNCED_CODE();
		SendClientProcUsage();
		// While preparing, the server's messages wait as they did while the world was built: this
		// client has not told it that it loaded (FinishedLoading), and a late joiner's queued
		// NETMSG_STARTPLAYING or frames would start the match under the modules' preparation.
		const bool startOverlap = loading::GetPhase() != loading::Phase::Preparing && ClientReadNet(); // issues new SimFrame()s
		static const bool perfUnpaused = [] { const char* value = std::getenv("SPRING_PERF_UNPAUSED"); return value != nullptr && std::string_view(value)=="1"; }();
		static bool perfUnpauseRequested = false;
		if (!gs->paused) perfUnpauseRequested = false;
		if (perfUnpaused && gs->paused && !perfUnpauseRequested) {
			ActionPressed(Action("pause 0"), false);
			perfUnpauseRequested = true;
		}

		if (!gameOver) {
			if (clientNet->NeedsReconnect())
				clientNet->AttemptReconnect(SpringVersion::GetSync(), Platform::GetPlatformStr());

			if (clientNet->CheckTimeout(0, gs->PreSimFrame()))
				GameEnd({}, true);
		}

		LEAVE_SYNCED_CODE();

		if (startOverlap)
			SimRenderBridge::StartSimThread(this);
	}

	UpdateLoading();

	if (nativeInterfaceSystem && nativeInterfaceSystem->HasPendingNativeFault()) {
		nativeInterfaceSystem->StopAfterNativeFault();
		return true;
	}

	{
		SLuaAllocError error = {};

		if (spring_lua_alloc_get_error(&error)) {
			// convert the "abc\ndef\n..." buffer into 0-terminated "abc", "def", ... chunks
			for (char *ptr = &error.msgBuf[0], *tmp = nullptr; (tmp = strstr(ptr, "\n")) != nullptr; ptr = tmp + 1) {
				*tmp = 0;

				LOG_L(L_FATAL, "%s", error.msgBuf);
				CLIENT_NETLOG(gu->myPlayerNum, LOG_LEVEL_FATAL, error.msgBuf);

				// force a restart if synced Lua died, simply reloading might not work
				gu->globalQuit = gu->globalQuit || (strstr(error.msgBuf, "[OOM] synced=1") != nullptr);
			}
		}
	}

	return true;
}


bool CGame::UpdateUnsynced(const spring_time currentTime)
{
	SCOPED_TIMER("Update");

	// timings and frame interpolation
	const spring_time deltaDrawFrameTime = currentTime - globalRendering->lastFrameStart;

	const float modGameDeltaTimeSecs = mix(deltaDrawFrameTime.toMilliSecsf() * 0.001f, 0.01f, skipping);
	const float unsyncedUpdateDeltaTime = (currentTime - lastUnsyncedUpdateTime).toSecsf();

	const auto* renderSnap = SimRenderBridge::RenderSnapshotPtr();
	const int curFrameNum = (renderSnap != nullptr) ? renderSnap->frameNum : gs->frameNum;
	const bool collectIntervals = SimRenderBridge::CollectIntervals() && curFrameNum >= 0;
	SimRenderBridge::TimingInterval updateWork("update", collectIntervals, true);
	const bool curPaused = (renderSnap != nullptr) ? renderSnap->paused : gs->paused;
	const float curSpeedFactor = (renderSnap != nullptr) ? renderSnap->speedFactor : gs->speedFactor;
	const bool curPreSim = (curFrameNum < 0);

	{
		// update game timings
		globalRendering->lastFrameStart = currentTime;
		globalRendering->lastFrameTime = deltaDrawFrameTime.toMilliSecsf();

		gu->avgFrameTime = mix(gu->avgFrameTime, deltaDrawFrameTime.toMilliSecsf(), 0.05f);
		gu->gameTime += modGameDeltaTimeSecs;
		gu->modGameTime += (modGameDeltaTimeSecs * curSpeedFactor * (1 - curPaused));

		totalGameTime += (modGameDeltaTimeSecs * (playing && !(renderSnap != nullptr ? renderSnap->gameOver : gameOver.load())));
		updateDeltaSeconds = modGameDeltaTimeSecs;
	}

	{
		// update sim-FPS counter once per second
		static int lsf = curFrameNum;
		static spring_time lsft = currentTime;

		// toSecsf throws away too much precision
		const float diffMilliSecs = (currentTime - lsft).toMilliSecsf();

		if (diffMilliSecs >= 1000.0f) {
			gu->simFPS.store((curFrameNum - lsf) / (diffMilliSecs * 0.001f), std::memory_order_relaxed);
			lsft = currentTime;
			lsf = curFrameNum;
		}
	}

	if (skipping) {
		// when fast-forwarding, maintain a draw-rate of 2Hz
		if (spring_tomsecs(currentTime - skipLastDrawTime) < 500.0f)
			return true;

		skipLastDrawTime = currentTime;

		DrawSkip();
		return true;
	}

	const bool newSimFrame = (lastSimFrame != curFrameNum);
	const float simFPS = gu->simFPS.load(std::memory_order_relaxed);
	numDrawFrames++;
	globalRendering->drawFrame = std::max(1U, globalRendering->drawFrame + 1);
	globalRendering->lastFrameStart = currentTime;
	// Update the interpolation coefficient (globalRendering->timeOffset): the draw clock
	// (SimRenderClock.h), or the video recorder's when it steps frame by frame.
	const bool serialDrawClock = (renderSnap == nullptr && !curPreSim && !videoCapturing->AllowRecord());
	if (renderSnap == nullptr) {
		drawClockNewest = curFrameNum;
		drawClockNewestMs = ToMs(lastFrameTime);
		drawClockHeld = false;
	}
	if (renderSnap != nullptr && overlapDrawClock) {
		// Set in BeginOverlapRenderFrame, before the snapshot was taken.
		globalRendering->weightedSpeedFactor = 0.001f * simFPS;
	} else if (serialDrawClock) {
		SimRenderBridge::DrawClock::Input in;
		in.nowMs = ToMs(currentTime);
		in.frame = curFrameNum;
		in.frameMs = ToMs(lastFrameTime);
		in.paused = curPaused;
		in.nominalPace = GAME_SPEED * curSpeedFactor * 0.001;
		globalRendering->weightedSpeedFactor = 0.001f * simFPS;
		globalRendering->lastTimeOffset = globalRendering->timeOffset;
		globalRendering->timeOffset = drawClock.Update(in).t;
	} else {
		globalRendering->timeOffset = videoCapturing->GetTimeOffset();
	}
	if (!overlapDrawClock && !serialDrawClock)
		drawClock.Reset();
	// A paused, stalled or not yet started simulation restarts its frame timer, so it does not
	// count as lagging (IsSimLagging) once it runs again.
	if (renderSnap == nullptr && (curPaused || IsSimLagging() || curPreSim || videoCapturing->AllowRecord())) {
		lastSimFrameTime = currentTime;
		lastFrameTime = currentTime;
	}

	if ((currentTime - frameStartTime).toMilliSecsf() >= 1000.0f) {
		globalRendering->FPS = (numDrawFrames * 1000.0f) / std::max(0.01f, (currentTime - frameStartTime).toMilliSecsf());

		// update draw-FPS counter once every second
		frameStartTime = currentTime;
		numDrawFrames = 0;

	}

	const bool forceUpdate = (unsyncedUpdateDeltaTime >= INV_GAME_SPEED);

	lastSimFrame = curFrameNum;

	// set camera
	camHandler->UpdateController(gu->myPlayerNum, gu->fpsMode);

	lineDrawer.UpdateLineStipple();

	icon::iconHandler.Update();
	CNamedTextures::Update();
	textureHandlerS3O.Update();
	// after both: they queue what is ready to be made
	TextureUploads::Update();

	// always update InfoTexture and SoundListener at <= 30Hz (even when paused)
	if (newSimFrame || forceUpdate) {
		lastUnsyncedUpdateTime = currentTime;

		// TODO: should be moved to WorldDrawer::Update
		infoTextureHandler->Update();
		// TODO call only when camera changed
		sound->UpdateListener(camera->GetPos(), camera->GetDir(), camera->GetUp());
	}
	SetDrawMode(gameNormalDraw); //TODO move to ::Draw()?

	if (luaUI != nullptr) {
		luaUI->CheckStack();
		luaUI->CheckAction();
	}
	if (luaGaia != nullptr)
		luaGaia->CheckStack();
	if (luaRules != nullptr)
		luaRules->CheckStack();

	if (gameTextInput.SendPromptInput()) {
		gameConsoleHistory.AddLine(gameTextInput.userInput);
		SendNetChat(gameTextInput.userInput);
		gameTextInput.ClearInput();
	}
	if (inMapDrawer->IsWantLabel() && gameTextInput.SendLabelInput())
		gameTextInput.ClearInput();

	infoConsole->PushNewLinesToEventHandler();
	infoConsole->Update();

	//infoConsole->Update() can in theory cause the need to update fonts, so update here
	CFontTexture::Update();

	mouse->Update();
	mouse->UpdateCursors();
	guihandler->Update();
	commandDrawer->Update();

	{
		SCOPED_TIMER("Update::EventHandler");
		SimRenderBridge::TimingInterval updateEvents("update-events", collectIntervals, true);
		eventHandler.Update();
		updateEvents.Finish(curFrameNum, globalRendering->drawFrame);
	}

	// Native modules can request a reload from any callback (including input).
	// Process it only after EventHandler has returned so a module never unloads
	// itself while its callback still has live stack frames.
	if (nativeInterfaceSystem)
		nativeInterfaceSystem->Update();

	if (unitTracker.Enabled())
		unitTracker.SetCam();

	camera->Update();
	// Update drawn unit/feature poses and unit icon state before ShadowHandler fits the
	// shadow frustum to visible 3D receivers, while keeping shadow-frustum draw flags in
	// worldDrawer.Update() after shadowHandler.Update().
	{
		SimRenderBridge::TimingInterval worldUpdate("update-world", collectIntervals, true);
		worldDrawer.UpdatePoses();
		if (DrawClockTrace::Enabled()) {
			auto& trace = DrawClockTrace::Units();
			trace.Begin();
			if (renderSnap != nullptr) {
				for (const auto& u: renderSnap->units)
					trace.Add(u.id, u.drawPos, u.pos - u.preFrameTra.t);
			} else {
				for (const CUnit* u: unitHandler.GetActiveUnits())
					trace.Add(u->id, u->drawPos, u->pos - u->preFrameTra.t);
			}
			trace.End();
		}
		shadowHandler.Update();
		worldDrawer.Update(newSimFrame);
		if (DrawClockTrace::Enabled()) {
			// One line per drawn frame: the clock, then moving weapon projectiles and units drawn
			// behind their previous draw along their motion (back), or not moved (frozen).
			static const double traceStartMs = ToMs(currentTime);
			const auto& shots = DrawClockTrace::Projectiles();
			const auto& units = DrawClockTrace::Units();
			LOG("[drawclock] draw=%u frame=%d newest=%d t=%.4f held=%d now=%.2f pub=%.2f dt=%.2f simfps=%.2f lag=%.3f overlap=%d"
				" pmov=%d pback=%d pbackel=%.1f pfroz=%d umov=%d uback=%d ufroz=%d",
				globalRendering->drawFrame, curFrameNum, drawClockNewest, globalRendering->timeOffset, int(drawClockHeld),
				ToMs(currentTime) - traceStartMs, drawClockNewestMs - traceStartMs, deltaDrawFrameTime.toMilliSecsf(), simFPS,
				drawClock.Lag(), int(renderSnap != nullptr),
				shots.moving, shots.back, shots.backElmos, shots.frozen, units.moving, units.back, units.frozen);
		}
		SimRenderBridge::TimingInterval uploads("update-model-uploads", collectIntervals, true);
		transformsUploader.Update();
		modelUniformsUploader.Update();
		uploads.Finish(curFrameNum, globalRendering->drawFrame);
		worldUpdate.Finish(curFrameNum, globalRendering->drawFrame);
	}

	mouse->UpdateCursorCameraDir(); // make sure mouse->dir is in sync with camera

	//Update per-drawFrame UBO
	UniformConstants::GetInstance().Update();

	eventHandler.DbgTimingInfo(TIMING_UNSYNCED, currentTime, spring_now());
	updateWork.Finish(curFrameNum, globalRendering->drawFrame);
	return false;
}


bool CGame::HeadlessDrawDue()
{
	if (headlessDrawRate <= 0)
		return true;

	const spring_time now = spring_gettime();

	if ((now - lastHeadlessDrawTime).toMilliSecsf() * headlessDrawRate >= 1000.0f) {
		lastHeadlessDrawTime = now;
		return true;
	}

	// nothing to draw and no frame waiting: sleep instead of spinning (the server thread
	// hands out frames every ServerSleepTime milliseconds)
	if (clientNet->GetNumWaitingServerPackets() == 0)
		spring_time::fromMicroSecs(250).sleep(true);

	return false;
}

void CGame::BeginOverlapRenderFrame()
{
	overlapDrawClock = false;
	if (!SimRenderBridge::IsRunning())
		return;
	SimRenderBridge::CheckSimThreadError();
	SimRenderBridge::TimingInterval apply("apply");
	// Observe the park before adopting the scene so its events are applied before saving.
	const bool saveReady = SimRenderBridge::SaveReady();
	bool gotNewSnapshot = false;
	static std::vector<SimRenderBridge::DeferredWasmEvent> deferredEvents;
	static std::vector<SimRenderBridge::DeferredRenderAction> deferredActions;
	// The draw clock decides whether a newer snapshot is taken now or waits for the draw to
	// reach it.
	const auto* adoptedSnap = SimRenderBridge::RenderSnapshotPtr();
	SimRenderBridge::PendingSnapshot pending;
	const bool hasPending = SimRenderBridge::PeekPendingSnapshot(pending);
	bool hold = false;
	overlapDrawClock = (adoptedSnap != nullptr && adoptedSnap->frameNum >= 0 && !videoCapturing->AllowRecord());
	if (adoptedSnap != nullptr) {
		drawClockNewest = hasPending ? pending.frameNum : adoptedSnap->frameNum;
		drawClockNewestMs = ToMs(hasPending ? pending.publishTime : adoptedSnap->publishTime);
	}
	if (overlapDrawClock) {
		SimRenderBridge::DrawClock::Input in;
		in.nowMs = ToMs(spring_gettime());
		in.frame = adoptedSnap->frameNum;
		in.frameMs = ToMs(adoptedSnap->publishTime);
		in.hasPending = hasPending;
		in.pendingFrame = pending.frameNum;
		in.pendingMs = ToMs(pending.publishTime);
		in.canHold = true;
		in.paused = hasPending ? pending.paused : adoptedSnap->paused;
		in.nominalPace = GAME_SPEED * adoptedSnap->speedFactor * 0.001;
		const auto out = drawClock.Update(in);
		hold = hasPending && !out.adopt;
		globalRendering->lastTimeOffset = globalRendering->timeOffset;
		globalRendering->timeOffset = out.t;
	}
	drawClockHeld = hold;
	SimRenderBridge::BeginRenderFrame(gotNewSnapshot, deferredEvents, deferredActions, hold);
	const auto* activeSnap = SimRenderBridge::RenderSnapshotPtr();
	// Update poses before replaying deferred events so handlers see valid draw positions/icon state.
	if (activeSnap != nullptr && gotNewSnapshot)
		SnapshotWorldRenderer::UpdatePoses(*activeSnap);
	auto* wasm = nativeInterfaceSystem == nullptr ? nullptr : nativeInterfaceSystem->GetWasmInterfaceSystem();
	std::span<const SimRenderBridge::DeferredWasmEvent> events(deferredEvents);
	for (const auto& act : deferredActions) {
		const auto next = std::ranges::lower_bound(events, act.sequence, {}, &SimRenderBridge::DeferredWasmEvent::sequence);
		if (wasm != nullptr)
			wasm->ReplayDeferredEvents({events.begin(), next});
		events = {next, events.end()};
		switch (act.kind) {
			case SimRenderBridge::DeferredRenderAction::Kind::CreateEndGameBox:
				CEndGameBox::Create(act.byteArgs);
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::ClearSelection:
				selectedUnitsHandler.ClearSelectedSnapshot();
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::RemoveSelectedUnit:
				selectedUnitsHandler.RemoveUnitSnapshot(act.intArg);
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::DestroyUnitRenderState:
				SimRenderBridge::OnRenderUnitDestroyed(act.intArg);
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::ClearUnitGroup:
				SimRenderBridge::RemoveRenderUnitFromGroup(act.intArg);
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::PossibleCommandChange:
				selectedUnitsHandler.possibleCommandsChanged |= (act.intArg < 0 ||
					selectedUnitsHandler.selectedUnits.find(act.intArg) != selectedUnitsHandler.selectedUnits.end());
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::PlayerStartSpectating: {
				gu->spectating = true;
				gu->spectatingFullView = true;
				gu->spectatingFullSelect = true;
				CLuaUI::UpdateTeams();
				selectedUnitsHandler.ClearSelectedSnapshot();
				unitTracker.Disable();
				break;
			}
			case SimRenderBridge::DeferredRenderAction::Kind::PlayerJoinTeam: {
				gu->myPlayingTeam = gu->myTeam = act.intArg;
				gu->myPlayingAllyTeam = gu->myAllyTeam = act.secondIntArg;
				gu->spectating = false;
				gu->spectatingFullView = false;
				gu->spectatingFullSelect = false;
				CLuaUI::UpdateTeams();
				selectedUnitsHandler.ClearSelectedSnapshot();
				unitTracker.Disable();
				break;
			}
			case SimRenderBridge::DeferredRenderAction::Kind::FpsControlStart:
				selectedUnitsHandler.ClearSelectedSnapshot();
				gu->fpsMode = true;
				if (mouse != nullptr) {
					mouse->wasLocked = mouse->locked;
					// behind the menu the pointer stays the menu's
					if (!mouse->locked && !CLuaMenuController::GameBehindMenu()) {
						mouse->locked = true;
						mouse->HideMouse();
					}
				}
				if (camHandler != nullptr) {
					camHandler->PushMode();
					camHandler->SetCameraMode(0);
				}
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::FpsControlStop:
				selectedUnitsHandler.ClearSelectedSnapshot();
				gu->fpsMode = false;
				if (camHandler != nullptr)
					camHandler->PopMode();
				if (mouse != nullptr && mouse->locked && !mouse->wasLocked) {
					mouse->locked = false;
					mouse->ShowMouse();
				}
				break;
			case SimRenderBridge::DeferredRenderAction::Kind::UpdateWordCompletion: {
				const std::string word(act.byteArgs.begin(), act.byteArgs.end());
				if (act.intArg != 0)
					wordCompletion.RemoveWord(word);
				else
					wordCompletion.AddWord(word, false, false, false);
				break;
			}
			case SimRenderBridge::DeferredRenderAction::Kind::MapPointNotification:
				inMapDrawer->NotifyPoint(act.position, std::string(act.byteArgs.begin(), act.byteArgs.end()));
				break;
		}
	}
	if (wasm != nullptr)
		wasm->ReplayDeferredEvents(events);
	deferredEvents.clear();
	deferredActions.clear();
	SimRenderBridge::PublishLocalPerspective();
	if (gotNewSnapshot && !skipping) {
		sound->NewFrame();
		for (auto& grouphandler : uiGroupHandlers)
			grouphandler.Update();
		renderFpsController.SendStateUpdate();
		CTeamHighlight::Update(activeSnap->frameNum);
	}
	if (gotNewSnapshot)
		apply.Finish(activeSnap->frameNum);
	if (saveReady)
		SimRenderBridge::WritePendingSaves();
}

bool CGame::Draw() {
#ifdef HEADLESS
	if (!HeadlessDrawDue())
		return false;
#endif
	const bool overlap = SimRenderBridge::IsRunning();

	const auto* activeSnap = SimRenderBridge::RenderSnapshotPtr();
	const int drawSimFrame = (activeSnap != nullptr) ? activeSnap->frameNum : gs->frameNum;
	const bool recording = videoCapturing->AllowRecord();
	// Recording that input started after this frame's draw clock was chosen: the recorder's offset.
	if (recording) {
		overlapDrawClock = false;
		FrameStall::SimPaused();
	}
	if (!recording || (activeSnap != nullptr && playing && gameServer != nullptr)) {
		// VideoCapturingSubframes: the same simulation frame is drawn N times, at time offsets
		// 0, 1/N, ..., before the next one is asked for.
		// Counted on its own sim frame, not lastSimFrame: recording that starts between two draws
		// of a frame still draws all its offsets from 0.
		const unsigned int starts = videoCapturing->RecordStarts();
		const VideoSubframes::Output next = videoSubframes.Next({
			.recording = recording,
			.starts = starts,
			.paused = activeSnap != nullptr && activeSnap->paused,
			.frame = drawSimFrame,
			.count = (recording && videoSubframes.Starting(starts)) ? configHandler->GetInt("VideoCapturingSubframes") : 1,
		});
		if (next.advance) {
			gameServer->AdvanceVideoFrame(drawSimFrame);
			return false;
		}
		if (next.setOffset)
			videoCapturing->SetTimeOffset(next.offset);
	}
	spring::game_perf::Frame perfFrame("draw", drawSimFrame);
	const spring_time currentTimePreUpdate = spring_gettime();

	if (UpdateUnsynced(currentTimePreUpdate))
		return false;

	RmlGui::Update();
	const spring_time currentTimePreDraw = spring_gettime();


	spring::frame_stage::Frame drawProfile(spring::frame_stage::Stage::Draw, globalRendering->drawFrame);
	SCOPED_SPECIAL_TIMER("Draw");
	SCOPED_GL_DEBUGGROUP("Draw");
	RenderProfile::Frame renderProfile(globalRendering->drawFrame, drawSimFrame);
	globalRendering->SetGLTimeStamp(CGlobalRendering::FRAME_REF_TIME_QUERY_IDX);

	SetDrawMode(gameNormalDraw);

	// Bind per-drawFrame UBO
	UniformConstants::GetInstance().Bind();

	// While the game prepares, the world is drawn only when a module asks for it this frame (its
	// warm-up draws, RequestWorldDraw): under the loading screen, which the other loading frames
	// draw alone, and behind the menu, whose documents are all the screen shows until the game
	// starts. A world drawn before the modules' warm-up would build their programs at that
	// draw instead of the ones they asked for ahead.
	const bool onRequest = loadingScreen != nullptr || CLuaMenuController::GameBehindMenu();
	const bool drawWorld = !onRequest || loading::GetPhase() == loading::Phase::Started ||
		loading::TakeWorldDrawRequest();

	if (drawWorld) {
		SCOPED_TIMER("Draw::DrawGenesis");
		RenderProfile::Scope renderProfile(RenderProfile::Pass::Genesis);
		eventHandler.DrawGenesis();
	}

	if (!globalRendering->active) {
		spring_sleep(spring_msecs(10));

		// return early if and only if less than 30K milliseconds have passed since last draw-frame
		// so we force render two frames per minute when minimized to clear batches and free memory
		// don't need to mess with globalRendering->active since only mouse-input code depends on it
		if ((currentTimePreDraw - lastDrawFrameTime).toSecsi() < 30)
			return false;
	}

	if (globalRendering->drawDebug && activeSnap == nullptr) {
		const float deltaFrameTime = (currentTimePreUpdate - lastSimFrameTime).toMilliSecsf();
		const float deltaNetPacketProcTime  = (currentTimePreUpdate - lastNetPacketProcessTime ).toMilliSecsf();
		const float deltaReceivedPacketTime = (currentTimePreUpdate - lastReceivedNetPacketTime).toMilliSecsf();
		const float deltaSimFramePacketTime = (currentTimePreUpdate - lastSimFrameNetPacketTime).toMilliSecsf();

		const float currTimeOffset = globalRendering->timeOffset;
		static float lastTimeOffset = globalRendering->timeOffset;
		static int lastGameFrame = gs->frameNum;

		static const char* minFmtStr = "assert(CTO >= 0.0f) failed (SF=%u : DF=%u : CTO=%f : WSF=%f : DT=%fms : DLNPPT=%fms | DLRPT=%fms | DSFPT=%fms : NP=%u)";
		static const char* maxFmtStr = "assert(CTO <= 1.3f) failed (SF=%u : DF=%u : CTO=%f : WSF=%f : DT=%fms : DLNPPT=%fms | DLRPT=%fms | DSFPT=%fms : NP=%u)";

		// CTO = MILLISECSF(CT - LSFT) * WSF = MILLISECSF(CT - LSFT) * (SFPS * 0.001)
		// AT 30Hz LHS (MILLISECSF(CT - LSFT)) SHOULD BE ~33ms, RHS SHOULD BE ~0.03
		assert(currTimeOffset >= 0.0f);

		if (currTimeOffset < 0.0f) LOG_L(L_DEBUG, minFmtStr, gs->frameNum, globalRendering->drawFrame, currTimeOffset, globalRendering->weightedSpeedFactor, deltaFrameTime, deltaNetPacketProcTime, deltaReceivedPacketTime, deltaSimFramePacketTime, clientNet->GetNumWaitingServerPackets());
		if (currTimeOffset > 1.3f) LOG_L(L_DEBUG, maxFmtStr, gs->frameNum, globalRendering->drawFrame, currTimeOffset, globalRendering->weightedSpeedFactor, deltaFrameTime, deltaNetPacketProcTime, deltaReceivedPacketTime, deltaSimFramePacketTime, clientNet->GetNumWaitingServerPackets());

		// test for monotonicity, normally should only fail
		// when SimFrame() advances time or if simframe rate
		// changes
		if (lastGameFrame == gs->frameNum && currTimeOffset < lastTimeOffset)
			LOG_L(L_DEBUG, "assert(CTO >= LTO) failed (SF=%u : DF=%u : CTO=%f : LTO=%f : WSF=%f : DT=%fms)", gs->frameNum, globalRendering->drawFrame, currTimeOffset, lastTimeOffset, globalRendering->weightedSpeedFactor, deltaFrameTime);

		lastTimeOffset = currTimeOffset;
		lastGameFrame = gs->frameNum;
	}

	//FIXME move both to UpdateUnsynced?
	CTeamHighlight::Enable(spring_tomsecs(currentTimePreDraw));
	if (drawWorld) {
		minimap->Update();

		// note: neither this call nor DrawWorld can be made conditional on minimap->GetMaximized()
		// minimap never covers entire screen when maximized unless map aspect-ratio matches screen
		// (unlikely);
		if (overlap) {
			worldDrawer.UpdateEnvironmentTextures();
			worldDrawer.CaptureWorldDraw();
		}
		worldDrawer.DrawShadows();
		if (!overlap)
			worldDrawer.UpdateEnvironmentTextures();

		// A Core-Wasm DrawGenesis callback may bind a render target for the
		// world pass. Keep it bound through worldDrawer.Draw(), then restore the
		// default target before screen effects run.
		const auto wasmWorldFBO = FBO::IsSupported() && nativeInterfaceSystem != nullptr ?
			nativeInterfaceSystem->WasmWorldFBO() : 0;
		if (wasmWorldFBO == 0)
			FBO::Unbind();
		camera->LoadViewport();

		worldDrawer.Draw(wasmWorldFBO);
		if (wasmWorldFBO != 0)
			FBO::Unbind();
		worldDrawer.ResetMVPMatrices();
	}

	if (drawWorld) {
		SCOPED_TIMER("Draw::Screen");
		RenderProfile::Scope renderProfile(RenderProfile::Pass::Screen);
		SCOPED_GL_DEBUGGROUP("Draw::Screen");
		if (CUnitDrawer::UseScreenIcons() && CUnitDrawer::DrawScreenIcons()) {
			RenderProfile::Scope renderProfile(RenderProfile::Pass::ScreenIcons);
			unitDrawer->DrawUnitIconsScreen();
		}

		{
			// The diagnostic drains prior passes before timing ScreenEffects, so
			// the capture can quantify the effect of GPU queueing on this interval.
			static const bool isolateScreenEffects = std::getenv("SPRING_PROFILE_ISOLATE_SCREEN_FX") != nullptr;
			if (isolateScreenEffects)
				glFinish();
			{
				RenderProfile::Scope renderProfile(RenderProfile::Pass::ScreenEffects);
				eventHandler.DrawScreenEffects();
			}
			if (isolateScreenEffects)
				glFinish();
		}

		{
			RenderProfile::Scope renderProfile(RenderProfile::Pass::Interface);
			if (activeSnap != nullptr) {
				if (const auto* player = activeSnap->FindPlayer(gu->myPlayerNum))
					hudDrawer->Draw(*activeSnap, *player);
			} else {
				hudDrawer->Draw(gu->GetMyPlayer()->fpsController.GetControllee());
			}
			debugDrawerAI->Draw();
			RmlGui::AwaitFrame();
			DrawInputReceivers();
			DrawInterfaceWidgets();
		}
		{
			RenderProfile::Scope renderProfile(RenderProfile::Pass::RmlUi);
			RmlGui::RenderFrame();
		}
		DrawInputText();
		mouse->DrawCursor();

		{
			RenderProfile::Scope renderProfile(RenderProfile::Pass::ScreenPost);
			eventHandler.DrawScreenPost();
		}
	} else if (loadingScreen == nullptr) {
		// Behind the menu: its documents are drawn with the world above, so without it here.
		luaMenuController->DrawWithoutGame();
	}

	DrawLoadingScreen();

	glEnable(GL_DEPTH_TEST);
	glLoadIdentity();

	if (videoCapturing->AllowRecord()) {
		videoCapturing->SetLastFrameTime(globalRendering->lastFrameTime = 1000.0f / GAME_SPEED);
		// does nothing unless StartCapturing has also been called via /createvideo (Windows-only)
		videoCapturing->RenderFrame();
	}

	SetDrawMode(gameNotDrawing);
	CTeamHighlight::Disable();

	const spring_time currentTimePostDraw = spring_gettime();
	const spring_time currentFrameDrawTime = currentTimePostDraw - currentTimePreDraw;
	gu->avgDrawFrameTime = mix(gu->avgDrawFrameTime, currentFrameDrawTime.toMilliSecsf(), 0.05f);
	if (overlap)
		SimRenderBridge::PublishRenderTiming(camera->GetPos(), gu->avgDrawFrameTime, gu->gameTime);

	eventHandler.DbgTimingInfo(TIMING_VIDEO, currentTimePreDraw, currentTimePostDraw);
	globalRendering->SetGLTimeStamp(CGlobalRendering::FRAME_END_TIME_QUERY_IDX);
	renderProfile.Finish();

	lastDrawFrameTime = currentTimePostDraw;

	return true;
}


void CGame::DrawInputReceivers()
{

	glEnable(GL_TEXTURE_2D);

	if (!hideInterface) {
		{
			SCOPED_TIMER("Draw::Screen::InputReceivers");
			CInputReceiver::DrawReceivers();
		}
		{
			// this has MANUAL ordering, draw it last (front-most)
			SCOPED_TIMER("Draw::Screen::DrawScreen");
			SCOPED_GL_DEBUGGROUP("Draw::Screen::DrawScreen");
			luaInputReceiver->Draw();
		}
	} else {
		SCOPED_TIMER("Draw::Screen::Minimap");
		SCOPED_GL_DEBUGGROUP("Draw::Screen::Minimap");

		if (globalRendering->dualScreenMode) {
			// minimap is on its own screen, so always draw it
			minimap->Draw();
		}
		// The menu in front of a game started behind it is not part of the game's interface:
		// `/hideinterface` hides the game's widgets, not the menu module's DrawScreen.
		if (CLuaMenuController::GameBehindMenu())
			luaMenuController->DrawScreenInFrontOfGame();
	}

	glEnable(GL_TEXTURE_2D);
}

void CGame::DrawInterfaceWidgets()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (hideInterface)
		return;

	smallFont->Begin();

	#define KEY_FONT_FLAGS (FONT_SCALE | FONT_CENTER | FONT_NORM)
	#define INF_FONT_FLAGS (FONT_RIGHT | FONT_SCALE | FONT_NORM | (FONT_OUTLINE * guihandler->GetOutlineFonts()))

	if (showClock) {
		static constexpr float4 white(0.9f, 0.9f, 0.9f, 1.0f);
		smallFont->SetColors(&white, NULL);

		const auto* snap = SimRenderBridge::RenderSnapshotPtr();
		const int seconds = (snap != nullptr ? snap->frameNum : gs->frameNum) / GAME_SPEED;
		if (seconds < 3600) {
			smallFont->glFormat(0.99f, 0.94f, 1.0f, INF_FONT_FLAGS, "%02i:%02i", seconds / 60, seconds % 60);
		} else {
			smallFont->glFormat(0.99f, 0.94f, 1.0f, INF_FONT_FLAGS, "%02i:%02i:%02i", seconds / 3600, (seconds / 60) % 60, seconds % 60);
		}
	}

	if (showFPS) {
		static constexpr float4 yellow(1.0f, 1.0f, 0.25f, 1.0f);
		smallFont->SetColors(&yellow,NULL);
		smallFont->glFormat(0.99f, 0.92f, 1.0f, INF_FONT_FLAGS, "%.0f", globalRendering->FPS);
	}

	if (showSpeed) {
		const auto* snap = SimRenderBridge::RenderSnapshotPtr();
		const float speed = snap != nullptr ? snap->speedFactor : gs->speedFactor;
		const float wanted = snap != nullptr ? snap->wantedSpeedFactor : gs->wantedSpeedFactor;
		const float4 speedcol(1.0f, speed < wanted * 0.99f ? 0.25f : 1.0f, 0.25f, 1.0f);
		smallFont->SetColors(&speedcol, NULL);
		smallFont->glFormat(0.99f, 0.90f, 1.0f, INF_FONT_FLAGS, "%2.2f", speed);
	}

	CPlayerRosterDrawer::Draw();
	smallFont->End();
}


void CGame::ParseInputTextGeometry(const string& geo)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (geo == "default") { // safety
		ParseInputTextGeometry("0.26 0.73 0.02 0.028");
		return;
	}

	float2 pos;
	float2 size;

	if (sscanf(geo.c_str(), "%f %f %f %f", &pos.x, &pos.y, &size.x, &size.y) == 4) {
		gameTextInput.SetPos(pos.x, pos.y);
		gameTextInput.SetSize(size.x, size.y);
		gameTextInput.ViewResize();

		configHandler->SetString("InputTextGeo", geo);
	}
}


void CGame::DrawInputText()
{
	RECOIL_DETAILED_TRACY_ZONE;
	gameTextInput.Draw();
}


bool CGame::StartPlaying()
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(!playing);
	playing = true;
	if (loading::GetPhase() == loading::Phase::Waiting)
		LOG("[Game::%s] the match begins %d ms after this client was ready", __func__,
			static_cast<int>((spring_gettime() - readySince).toMilliSecsi()));
	loading::SetPhase(loading::Phase::Started);

	{
		lastReadNetTime = spring_gettime();

		gu->startTime = gu->gameTime;
		gu->myTeam = gu->GetMyPlayer()->team;
		gu->myAllyTeam = teamHandler.AllyTeam(gu->myTeam);
	}

	GameSetupDrawer::Disable();
	CLuaUI::UpdateTeams();

	teamHandler.SetDefaultStartPositions(gameSetup);

	if (saveFileHandler == nullptr) {
		// CGameServer::StartGame does the same; the next frame is the setup's first
		if (gameSetup->startFrame > 0)
			gs->frameNum = gameSetup->startFrame - 1;

		eventHandler.GameStart();
	}

	return ShouldStartOverlap();
}

void CGame::StartOverlapAfterLoad()
{
	// A running save restores the server's frame and skips NETMSG_STARTPLAYING.
	if (playing && !gs->PreSimFrame() && ShouldStartOverlap())
		SimRenderBridge::StartSimThread(this);
}

bool CGame::ShouldStartOverlap() const
{
	if (!SimRenderBridge::IsEnabled())
		return false;
	if (luaUI != nullptr || luaRules != nullptr || luaGaia != nullptr) {
		LOG("SimRenderOverlap is unavailable while legacy Lua game handlers are loaded");
		return false;
	}
	if (nativeInterfaceSystem != nullptr && !nativeInterfaceSystem->SupportsOverlap()) {
		LOG("SimRenderOverlap requires scoped native libraries and transferable native synced state");
		return false;
	}
	if (nativeInterfaceSystem != nullptr) {
		auto* wasm = nativeInterfaceSystem->GetWasmInterfaceSystem();
		if (wasm != nullptr && wasm->HasCoreModules(WasmEnvironment::All)) {
			LOG("SimRenderOverlap is unavailable while a standalone Wasm game module is loaded");
			return false;
		}
	}

	return true;
}

static const char* const tracingSimFrameName = "SimFrame";

void CGame::SimFrame() {
	SimRenderBridge::TimingInterval simWork("sim", SimRenderBridge::CollectIntervals(), true);
	const ScopedSyncedCode syncedCode;
	ASSERT_SYNCED(gsRNG.GetGenState());

	DumpRNG(-1, -1);

	good_fpu_control_registers("CGame::SimFrame");

	FrameMarkStart(tracingSimFrameName);

	// note: starts at -1, first actual frame is 0
	gs->frameNum += 1;
	FrameStall::BeginSim(gs->frameNum, gs->paused ? 0.0f : gs->speedFactor); // paused: a single step
	if (SimRenderBridge::IsSimThread())
		log_framePrefixer_setConcurrentFrame(gs->frameNum);
	spring::game_perf::Frame perfFrame("sim", gs->frameNum);
	for (const auto& [frame, command]: spring::game_perf::Inputs()) {
		if (frame > gs->frameNum) break;
		if (frame == gs->frameNum) {
			if (command.starts_with(" local ")) ActionPressed(Action(command.substr(7)), false);
			else ActionReceived(Action(command), gu->myPlayerNum);
		}
	}
#ifdef SYNC_HISTORY
	CSyncChecker::NewGameFrame();
#endif
	WasmCoreHost::BeginSyncedJobsFrame(gs->frameNum);
	// The serial draw clock steers from when the newest frame began (SimRenderClock.h).
	lastFrameTime = spring_gettime();

	// clear allocator statistics periodically
	// note: allocator itself should do this (so that
	// stats are reliable when paused) but see LuaUser
	spring_lua_alloc_update_stats((gs->frameNum % GAME_SPEED) == 0);

	const bool overlapSim = SimRenderBridge::IsSimThread();
	if (!skipping) {
		waitCommandsAI.Update();
		geometricObjects->Update();
		if (!overlapSim)
			sound->NewFrame();
		eoh->Update();

		if (!overlapSim) {

			for (auto& grouphandler: uiGroupHandlers)
				grouphandler.Update();

			CPlayer* p = playerHandler.Player(gu->myPlayerNum);
			FPSUnitController& c = p->fpsController;

			c.SendStateUpdate(/*camera->GetMovState(), mouse->buttons*/);

			CTeamHighlight::Update(gs->frameNum);
		}
	}

	// everything from here is simulation
	{
		using spring::frame_stage::Frame;
		using spring::frame_stage::Measure;
		using spring::frame_stage::Stage;
		Frame simProfile(Stage::Sim, gs->frameNum);
		SCOPED_SPECIAL_TIMER("Sim");

		// Lua unit scripts change piece positions and orientations in eventHandler.GameFrame(gs->frameNum);
		// so we need to save the previous unit state before it happened
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::PreFrame);
			unitHandler.UpdatePreFrame();
			featureHandler.UpdatePreFrame();
		}

		{
			SCOPED_TIMER("Sim::GameFrame");
			spring::frame_stage::Measure measure(spring::frame_stage::Stage::GameFrame);

			// synced modules collect here every frame, whatever the local GC setting
			eventHandler.CollectSimulationGarbage();
			// keep garbage-collection rate tied to sim-speed
			// (fixed 30Hz gc is not enough while catching up)
			if (luaGCControl == 0)
				eventHandler.CollectGarbage(false);

			eventHandler.GameFrame(gs->frameNum);
		}
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::Jobs); WasmCoreHost::FlushSyncedJobs(); }

		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::MapAndTerrain);
			helper->Update();
			readMap->Update();
			smoothGround.UpdateSmoothMesh();
			mapDamage->Update();
		}
		unitHandler.Update();
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::Path); pathManager->Update(); }
		projectileHandler.Update();
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::NanoParticles); NanoParticles::system.Update(); }
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::Features); featureHandler.Update(); }
		{
			/* The default GAME_SPEED is 30, which doesn't divide 1000 well,
			 * so scripts will perceive 990ms per second. But this is fine,
			 * since doing "29th February" style of extra counting would be
			 * disruptive to sleeps that assume a constant tick length while
			 * not being otherwise perceptible since most animations don't
			 * run that long. */
			static constexpr int tickMs = 1000 / GAME_SPEED;

			SCOPED_TIMER("Sim::Script");
			spring::frame_stage::Measure measure(spring::frame_stage::Stage::Scripts);
			unitScriptEngine->Tick(tickMs);

			unitHandler.UpdatePostAnimation();
		}
		if (nativeInterfaceSystem != nullptr)
			nativeInterfaceSystem->Tick(gs->frameNum);
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::Environment); envResHandler.Update(); }
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::LosRadar); losHandler->Update(); }
		// dead ghosts have to be updated in sim, after los,
		// to make sure they represent the current knowledge correctly.
		// should probably be split from drawer
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::GhostsAndIntercept);
			CUnitDrawer::UpdateGhostedBuildings();
			interceptHandler.Update(false);
		}

		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::TeamsPlayers);
			teamHandler.GameFrame(gs->frameNum);
			playerHandler.GameFrame(gs->frameNum);
		}
		{ spring::frame_stage::Measure measure(spring::frame_stage::Stage::PostFrame);
			eventHandler.GameFramePost(gs->frameNum);
			WasmCoreHost::EndSyncedJobsFrame();
			WasmSyncVerification::EndFrame(gs->frameNum);
		}
	}

	if (spring::game_perf::Enabled()) {
		// Quantised state, in stable unit-ID order, is an equivalence diagnostic;
		// it never enters synced state or the network checksum.
		std::uint64_t digest = 14695981039346656037ull;
		auto mixDigest = [&](std::uint64_t value) { for (int b=0; b<8; ++b) { digest ^= (value >> (b*8)) & 255; digest *= 1099511628211ull; } };
		auto units = unitHandler.GetActiveUnits();
		std::sort(units.begin(), units.end(), [](const CUnit* a, const CUnit* b) { return a->id < b->id; });
		for (const CUnit* unit: units) {
			mixDigest(unit->id);
			for (const unsigned char c: unit->unitDef->name) mixDigest(c);
			mixDigest(unit->team);
			for (const float value: {unit->pos.x, unit->pos.y, unit->pos.z, float(unit->health)})
				mixDigest(std::isfinite(value) ? static_cast<std::uint64_t>(static_cast<std::int64_t>(std::clamp<double>(double(value)*1000.0, -9e18, 9e18))) : UINT64_MAX);
		}
		perfFrame.Finish(units.size(), projectileHandler.GetActiveProjectiles(true).size(), digest, featureHandler.GetActiveFeatureIDs().size(), projectileHandler.GetCurrentParticles());
	}
	if (spring::game_perf::StopFrame() >= 0 && gs->frameNum >= spring::game_perf::StopFrame())
		gu->globalQuit = true;
	lastSimFrameTime = spring_gettime();
	const float avgSimFrameTime = mix(gu->avgSimFrameTime.load(std::memory_order_relaxed), (lastSimFrameTime - lastFrameTime).toMilliSecsf(), 0.05f);
	gu->avgSimFrameTime.store(std::max(avgSimFrameTime, 0.01f), std::memory_order_relaxed);

	eventHandler.DbgTimingInfo(TIMING_SIM, lastFrameTime, lastSimFrameTime);

	FrameStall::EndSim(gs->frameNum);
	FrameMarkEnd(tracingSimFrameName);
	simWork.Finish(gs->frameNum);

	#ifdef HEADLESS
	{
		const float msecMaxSimFrameTime = 1000.0f / (GAME_SPEED * gs->wantedSpeedFactor);
		const float msecDifSimFrameTime = (lastSimFrameTime - lastFrameTime).toMilliSecsf();
		// multiply by 0.5 to give unsynced code some execution time (50% of our sleep-budget)
		const float msecSleepTime = (msecMaxSimFrameTime - msecDifSimFrameTime) * 0.5f;

		// The server paces live play. Do not delay queued reconnect or replay frames.
		if (msecSleepTime > 0.0f && clientNet->GetNumWaitingServerPackets() == 0) {
			spring_sleep(spring_msecs(msecSleepTime));
		}
	}
	#endif

	// useful for desync-debugging (enter instead of -1 start & end frame of the range you want to debug)
	DumpState(-1, -1, 1, std::nullopt);

	ASSERT_SYNCED(gsRNG.GetGenState());
}


void CGame::GameEnd(const std::vector<unsigned char>& winningAllyTeams, bool timeout)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (gameOver)
		return;

	if (timeout) {
		// client timed out, don't send anything (in theory the GAMEOVER
		// message should not be able to reach the server if connection
		// is lost, but in practice it can get through --> timeout check
		// needs work)
		if (!configHandler->GetBool("GameEndOnConnectionLoss")) {
			LOG_L(L_WARNING, "[%s] lost connection to server; continuing game", __func__);
			clientNet->InitLocalClient();
			return;
		}

		// Force the connection to close if it hasn't been already to avoid the chance of starting the game in an
		// desynced state.
		clientNet->Close();

		LOG_L(L_ERROR, "[%s] lost connection to server; terminating game", __func__);
	} else {
		// pass the winner info to the host in the case it's a dedicated server
		clientNet->Send(CBaseNetProtocol::Get().SendGameOver(gu->myPlayerNum, winningAllyTeams));
	}

	gameOver = true;
	eventHandler.GameOver(winningAllyTeams);

	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::DeferredRenderAction act;
		act.kind = SimRenderBridge::DeferredRenderAction::Kind::CreateEndGameBox;
		act.byteArgs = winningAllyTeams;
		SimRenderBridge::QueueDeferredRenderAction(std::move(act));
	} else {
		CEndGameBox::Create(winningAllyTeams);
	}
#ifdef    HEADLESS
	CTimeProfiler::GetInstance().PrintProfilingInfo();
#endif // HEADLESS

	CDemoRecorder* record = clientNet->GetDemoRecorder();

	if (!record->IsValid())
		return;

	// Write CPlayer::Statistics and CTeam::Statistics to demo
	// TODO: move this to a method in CTeamHandler
	const int numPlayers = playerHandler.ActivePlayers();
	const int numTeams = teamHandler.ActiveTeams() - int(gs->useLuaGaia);

	record->SetTime(gs->frameNum / GAME_SPEED, static_cast<int>(SimRenderBridge::IsSimThread() ? SimRenderBridge::PublishedGameTime() : gu->gameTime));
	record->InitializeStats(numPlayers, numTeams);
	// pass the list of winners
	record->SetWinningAllyTeams(winningAllyTeams);

	// tell everybody about our APM, it's the most important statistic
	if (!timeout)
		clientNet->Send(CBaseNetProtocol::Get().SendPlayerStat(gu->myPlayerNum, playerHandler.Player(gu->myPlayerNum)->currentStats));

	for (int i = 0; i < numPlayers; ++i) {
		record->SetPlayerStats(i, playerHandler.Player(i)->currentStats);
	}
	for (int i = 0; i < numTeams; ++i) {
		const CTeam* team = teamHandler.Team(i);
		record->SetTeamStats(i, team->statHistory);
		if (!timeout)
			clientNet->Send(CBaseNetProtocol::Get().SendTeamStat(team->teamNum, team->GetCurrentStats()));
	}
}

void CGame::SendNetChat(std::string message, int destination)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (message.empty())
		return;

	if (destination == -1) {
		// overwrite
		destination = ChatMessage::TO_EVERYONE;

		if ((message.length() >= 2) && (message[1] == ':')) {
			switch (tolower(message[0])) {
				case 'a': {
					destination = ChatMessage::TO_ALLIES;
					message = message.substr(2);
				} break;
				case 's': {
					destination = ChatMessage::TO_SPECTATORS;
					message = message.substr(2);
				} break;
				default: {
				} break;
			}
		}
	}

	ChatMessage buf(gu->myPlayerNum, destination, message);
	clientNet->Send(buf.Pack());
}


void CGame::HandleChatMsg(const ChatMessage& msg)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if ((msg.fromPlayer < 0) ||
		((msg.fromPlayer >= playerHandler.ActivePlayers()) &&
			(static_cast<unsigned int>(msg.fromPlayer) != SERVER_PLAYER))) {
		return;
	}

	const std::string& s = msg.msg;

	if (!s.empty()) {
		CPlayer* player = (msg.fromPlayer >= 0 && static_cast<unsigned int>(msg.fromPlayer) == SERVER_PLAYER) ? nullptr : playerHandler.Player(msg.fromPlayer);
		const bool myMsg = (msg.fromPlayer == gu->myPlayerNum);

		string label;
		if (!player) {
			label = "> ";
		} else if (player->spectator) {
			if (player->isFromDemo)
				// make clear that the message is from the replay
				label = "[" + player->name + " (replay)" + "] ";
			else
				// its from a spectator not from replay
				label = "[" + player->name + "] ";
		} else {
			// players are always from a replay (if its a replay and not a game)
			label = "<" + player->name + "> ";
		}

		/*
		- If you're spectating you always see all chat messages.
		- If you're playing you see:
		- TO_ALLIES-messages sent by allied players,
		- TO_SPECTATORS-messages sent by yourself,
		- TO_EVERYONE-messages from players,
		- TO_EVERYONE-messages from spectators only if noSpectatorChat is off!
		- private messages if they are for you ;)
		*/

		if (msg.destination == ChatMessage::TO_ALLIES && player) {
			const int msgAllyTeam = teamHandler.AllyTeam(player->team);
			const bool allied = teamHandler.Ally(msgAllyTeam, gu->myAllyTeam);
			if (gu->spectating || (allied && !player->spectator)) {
				LOG("%sAllies: %s", label.c_str(), s.c_str());
				Channels::UserInterface->PlaySample(chatSound, 5);
			}
		}
		else if (msg.destination == ChatMessage::TO_SPECTATORS) {
			if (gu->spectating || myMsg) {
				LOG("%sSpectators: %s", label.c_str(), s.c_str());
				Channels::UserInterface->PlaySample(chatSound, 5);
			}
		}
		else if (msg.destination == ChatMessage::TO_EVERYONE) {
			const bool specsOnly = noSpectatorChat && (player && player->spectator);
			if (gu->spectating || !specsOnly) {
				if (specsOnly) {
					LOG("%sSpectators: %s", label.c_str(), s.c_str());
				} else {
					LOG("%s%s", label.c_str(), s.c_str());
				}
				Channels::UserInterface->PlaySample(chatSound, 5);
			}
		}
		else if ((msg.destination < playerHandler.ActivePlayers()) && player)
		{	// player -> spectators and spectator -> player PMs should be forbidden
			// player <-> player and spectator <-> spectator are allowed
			// all replay whispers can be read when watching it
			if (player->isFromDemo) {
				LOG("%s whispered %s: %s", label.c_str(), playerHandler.Player(msg.destination)->name.c_str(), s.c_str());
			} else if (msg.destination == gu->myPlayerNum && player->spectator == gu->spectating) {
				LOG("%sPrivate: %s", label.c_str(), s.c_str());
				Channels::UserInterface->PlaySample(chatSound, 5);
			}
			else if (player->playerNum == gu->myPlayerNum)
			{
				LOG("You whispered %s: %s", playerHandler.Player(msg.destination)->name.c_str(), s.c_str());
			}
		}
	}

	eoh->SendChatMessage(msg.msg.c_str(), msg.fromPlayer);
}



void CGame::StartSkip(int toFrame) {
	RECOIL_DETAILED_TRACY_ZONE;
	#if 0 // FIXME: desyncs
	if (skipping)
		LOG_L(L_ERROR, "skipping appears to be busted (%i)", skipping);

	skipStartFrame = gs->frameNum;
	skipEndFrame = toFrame;

	if (skipEndFrame <= skipStartFrame) {
		LOG_L(L_WARNING, "Already passed %i (%i)", skipEndFrame / GAME_SPEED, skipEndFrame);
		return;
	}

	skipTotalFrames = skipEndFrame - skipStartFrame;
	skipSeconds = skipTotalFrames * INV_GAME_SPEED;

	skipSoundmute = sound->IsMuted();
	if (!skipSoundmute)
		sound->Mute(); // no sounds

	//FIXME not smart to change SYNCED values in demo playbacks etc.
	skipOldSpeed     = gs->speedFactor;
	skipOldUserSpeed = gs->wantedSpeedFactor;
	const float speed = 1.0f;
	gs->speedFactor     = speed;
	gs->wantedSpeedFactor = speed;

	skipLastDrawTime = spring_gettime();

	skipping = true;
	#endif
}

void CGame::EndSkip() {
	RECOIL_DETAILED_TRACY_ZONE;
	#if 0 // FIXME
	skipping = false;

	gu->gameTime    += skipSeconds;
	gu->modGameTime += skipSeconds;

	gs->speedFactor     = skipOldSpeed;
	gs->wantedSpeedFactor = skipOldUserSpeed;

	if (!skipSoundmute)
		sound->Mute(); // sounds back on

	LOG("Skipped %.1f seconds", skipSeconds);
	#endif
}



void CGame::DrawSkip(bool blackscreen) {
	RECOIL_DETAILED_TRACY_ZONE;
	#if 0
	const int framesLeft = (skipEndFrame - gs->frameNum);
	if (blackscreen) {
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
	}
	glColor3f(0.5f, 1.0f, 0.5f);
	font->glFormat(0.5f, 0.55f, 2.5f, FONT_CENTER | FONT_SCALE | FONT_NORM, "Skipping %.1f game seconds", skipSeconds);
	glColor3f(1.0f, 1.0f, 1.0f);
	font->glFormat(0.5f, 0.45f, 2.0f, FONT_CENTER | FONT_SCALE | FONT_NORM, "(%i frames left)", framesLeft);

	const float ff = (float)framesLeft / (float)skipTotalFrames;
	glDisable(GL_TEXTURE_2D);
	const float b = 0.004f; // border
	const float yn = 0.35f;
	const float yp = 0.38f;
	glColor3f(0.2f, 0.2f, 1.0f);
	glRectf(0.25f - b, yn - b, 0.75f + b, yp + b);
	glColor3f(0.25f + (0.75f * ff), 1.0f - (0.75f * ff), 0.0f);
	glRectf(0.5 - (0.25f * ff), yn, 0.5f + (0.25f * ff), yp);
	#endif
}



void CGame::ReloadCOB(const string& msg, int player)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (!gs->cheatEnabled) {
		LOG_L(L_WARNING, "[Game::%s] can only be used if cheating is enabled", __func__);
		return;
	}

	if (msg.empty()) {
		LOG_L(L_WARNING, "[Game::%s] missing UnitDef name", __func__);
		return;
	}

	const UnitDef* udef = unitDefHandler->GetUnitDefByName(msg);

	if (udef == nullptr) {
		LOG_L(L_WARNING, "[Game::%s] unknown UnitDef name: \"%s\"", __func__, msg.c_str());
		return;
	}

	unitScriptEngine->ReloadScripts(udef);
}


bool CGame::IsSimLagging(float maxLatency) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr())
		return !snapshot->paused && (spring_gettime() - snapshot->simTime).toMilliSecsf() > maxLatency / snapshot->speedFactor;

	const float deltaTime = spring_tomsecs(spring_gettime() - lastFrameTime);
	const float sfLatency = maxLatency / gs->speedFactor;

	return (!gs->paused && (deltaTime > sfLatency));
}


void CGame::Save(std::string&& fileName, std::string&& saveArgs)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (SimRenderBridge::IsRunning()) {
		SimRenderBridge::QueueSave(std::move(fileName), std::move(saveArgs));
		return;
	}
	globalSaveFileData.name = std::move(fileName);
	globalSaveFileData.args = std::move(saveArgs);
}




bool CGame::ProcessCommandText(const std::string& command) {
	RECOIL_DETAILED_TRACY_ZONE;
	if (command.size() <= 2)
		return false;

	if ((command[0] == '/') && (command[1] != '/')) {
		// strip the '/'
		ProcessAction(Action(command.substr(1)), false);
		return true;
	}

	return false;
}

bool CGame::ProcessAction(const Action& action, bool isRepeat)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (ActionPressed(action, isRepeat))
		return true;

	bool handled = false;
	// maybe a widget is interested?
	if (luaUI != nullptr && luaUI->GotChatMsg(action.rawline, false))
		handled = true;

	if (luaMenu != nullptr && luaMenu->GotChatMsg(action.rawline, false))
		handled = true;

	if (NativeInterfaceSystem::s_instance != nullptr && NativeInterfaceSystem::s_instance->GotChatMsg(action.rawline, 0))
		handled = true;

	return handled;
}

void CGame::ActionReceived(const Action& action, int playerID)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const ISyncedActionExecutor* executor = syncedGameCommands->GetActionExecutor(action.command);

	if (executor != nullptr) {
		// an executor for that action was found
		if (executor->ExecuteAction(SyncedAction(action, playerID)) && SimRenderBridge::IsSimThread())
			SimRenderBridge::MarkSimStateDirty();
		return;
	}

	if (!gs->PreSimFrame()) {
		eventHandler.SyncedActionFallback(action.rawline, playerID);
		//FIXME add unsynced one?
	}
}

bool CGame::ActionPressed(const Action& action, bool isRepeat)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (SimRenderBridge::IsRenderThread() &&
		(action.command == "aikill" || action.command == "aireload" || action.command == "aicontrol" ||
		 action.command == "ailist" || action.command == "savereplay" ||
		 action.command == "maxparticles" || action.command == "maxnanoparticles" || action.command == "clearmapmarks")) {
		SimRenderBridge::QueueSimulationAction(action.rawline);
		return true;
	}
	if (unsyncedGameCommands->ActionPressed(action, isRepeat))
		return true;

	if (CGameServer::IsServerCommand(action.command)) {
		CommandMessage pckt(action, gu->myPlayerNum);
		clientNet->Send(pckt.Pack());
		return true;
	}

	return (gameCommandConsole.ExecuteAction(action));
}

bool CGame::ActionReleased(const Action& action)
{
	return unsyncedGameCommands->ActionReleased(action);
}

const ActionList& CGame::GetLastActionList()
{
	return gameInputReceiver.lastActionList;
}
