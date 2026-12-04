/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef LUA_MENU_CONTROLLER
#define LUA_MENU_CONTROLLER

#include <memory>
#include "Game/GameController.h"
#include "System/Misc/SpringTime.h"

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
	/// Names the menu, why its modules did not load, and the infolog.
	std::string FailureMessage() const;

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

	bool HasWasmMenu() const;
	void ReloadWasmMenu();
	void DispatchWasmActivateGame();

	/// A game started with `GAME\BehindMenu=1` is running: the menu stays in front of it
	/// (see CGameSetup::behindMenu) and takes the window's input.
	static bool GameBehindMenu();
	/// The menu's per-frame work while a game runs behind it (the game controller is active).
	void UpdateInFrontOfGame();
	/// Input while a game runs behind the menu: RmlUi first, then the menu's module only.
	void KeyPressedInFrontOfGame(int keyCode, int scanCode, bool isRepeat);
	void KeyReleasedInFrontOfGame(int keyCode, int scanCode);
	void TextInputInFrontOfGame(const std::string& utf8Text);
	/// The menu module's DrawScreen while the game's interface is hidden (the game's own
	/// DrawScreen, which delivers it otherwise, is skipped then).
	void DrawScreenInFrontOfGame();

	/// The menu has a module to stay in front of a game that `GAME\BehindMenu=1` is loading.
	bool CanStayInFrontOfLoadingGame() const { return Valid() && HasWasmMenu(); }
	/// One menu frame while a game started behind the menu loads (the pregame and the loading
	/// screen call it instead of drawing their own screens): its module's Update and DrawScreen
	/// and its RmlUi documents, which also get the keyboard and mouse events queued since the
	/// last frame when `takeInput` (the loading screen; the pregame's main loop delivers them).
	/// Starting another game is refused until this one has loaded (CLoadScreen::GameLoadingBehindMenu).
	void FrameWhileGameLoads(bool takeInput);

private:
	void InitWasmMenu();
	void DispatchWasmActivateMenu(const std::string& msg);
	bool WasmAllowDraw();

	std::string menuArchive;
	spring_time lastDrawFrameTime;

	std::unique_ptr<WasmStandaloneEnvironment> m_wasmEnv;
};

extern CLuaMenuController* luaMenuController;

#endif //LUA_MENU_CONTROLLER
