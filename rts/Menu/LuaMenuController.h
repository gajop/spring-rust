/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef LUA_MENU_CONTROLLER
#define LUA_MENU_CONTROLLER

#include <memory>
#include <utility>
#include "Game/GameController.h"
#include "System/Misc/SpringTime.h"

class ClientSetup;
class WasmStandaloneEnvironment;

class CLuaMenuController : public CGameController
{
public:
	CLuaMenuController(const std::string& menuName);
	~CLuaMenuController();

	// Reloads the archives but not LuaMenu
	bool Reset();
	bool Activate(const std::string& msg);

	static bool ActivateInstance(const std::string& msg);
	/// End the present game by a reload that opens the menu, which is told `msg` (ActivateMenu).
	/// False without a menu.
	static bool ReloadIntoMenu(const std::string& msg);
	static std::string TakeReturnMessage() { return std::exchange(returnMessage, {}); }
	/// Names the menu, why its modules did not load, and the infolog.
	std::string FailureMessage() const;
	/// After the menu's module stopped on a fault: names the menu, the reason and the infolog.
	/// Empty while it runs.
	std::string StoppedMessage() const;

	int KeyReleased(int keyCode, int scanCode) override;
	int KeyPressed(int keyCode, int scanCode, bool isRepeat) override;
	int TextInput(const std::string& utf8Text) override;
	int TextEditing(const std::string& utf8, unsigned int start, unsigned int length) override;

	bool Update() override;
	bool Draw() override;
	void ResizeEvent() override;

	bool Valid() const { return !menuArchive.empty(); }
	const std::string& GetMenuName() const { return menuArchive; }
	/// The menu archive, also while the controller constructs and its module first loads.
	static const std::string& ActiveArchive();
	/// The menu archive's `gameDataId`, read once: the menu's module keeps its own data directory
	/// whatever game is being set up, loaded or run, without touching that game's set-up.
	static const std::string& ActiveGameDataId();

	bool HasWasmMenu() const;
	/// Whether there is a menu to go back to.
	bool HasMenu() const;
	void DispatchWasmActivateGame();

	/// The menu stays in front of the game being set up, loaded or run and takes the window's
	/// input: the one answer for every phase. True only for a game this process hosts for
	/// itself (ClientSetup::HostsBehindMenu) while the menu has a module to show; false again
	/// when that game ends.
	static bool GameBehindMenu() { return gameBehindMenu; }
	/// Called as a game's set-up starts, from this process's own start script.
	static void DecideGameBehindMenu(const ClientSetup& setup);
	/// The menu's per-frame work while a game runs behind it (the game controller is active).
	void UpdateInFrontOfGame();
	/// Input while a game runs behind the menu: RmlUi first, then the menu's module only.
	void KeyPressedInFrontOfGame(int keyCode, int scanCode, bool isRepeat);
	void KeyReleasedInFrontOfGame(int keyCode, int scanCode);
	void TextInputInFrontOfGame(const std::string& utf8Text);
	void TextEditingInFrontOfGame(const std::string& utf8Text, unsigned int start, unsigned int length);
	/// The pointer events RmlUi left, for the menu's module only. True: the module took it (and
	/// after a press gets the moves and the release). Not called while a loading thread runs: the
	/// loading screen has the pointer then (CMouseHandler::SetLoadingScreenOnly).
	bool MousePressInFrontOfGame(int x, int y, int button);
	void MouseReleaseInFrontOfGame(int x, int y, int button);
	void MouseMoveInFrontOfGame(int x, int y, int dx, int dy, int button);
	bool MouseWheelInFrontOfGame(float delta);
	/// The menu module's DrawScreen while the game's interface is hidden (the game's own
	/// DrawScreen, which delivers it otherwise, is skipped then).
	void DrawScreenInFrontOfGame();

	/// One menu frame while a game started behind the menu loads (the pregame and the loading
	/// screen call it instead of drawing their own screens): its module's Update and DrawScreen,
	/// its RmlUi documents and the cursor. Their input comes through the usual handlers (the pregame's main
	/// loop, the loading screen's event pumps). Starting another game is refused until this one
	/// has loaded (CLoadScreen::GameLoadingBehindMenu).
	void FrameWhileGameLoads();
	/// The menu alone, for a frame in which the game behind it draws no world.
	void DrawWithoutGame();

private:
	void InitWasmMenu();
	/// Runs the menu's module system for a frame; when no menu is left after a fault, the program
	/// ends, since nothing else can show a way on (SpringApp::Run shows StoppedMessage).
	void UpdateWasmMenu();
	/// Ends the program when the menu's module stopped and no menu is left; whether it did.
	bool EndAfterMenuFault();
	void DispatchWasmActivateMenu(const std::string& msg);
	bool WasmAllowDraw();

	static inline std::string returnMessage;
	static inline bool gameBehindMenu = false;
	/// The menu was in front of the game that SpringApp::Reload ended: the presses it holds are its own.
	static inline bool menuWasInFront = false;

	std::string menuArchive;
	spring_time lastDrawFrameTime;

	std::unique_ptr<WasmStandaloneEnvironment> m_wasmEnv;
};

extern CLuaMenuController* luaMenuController;

#endif //LUA_MENU_CONTROLLER
