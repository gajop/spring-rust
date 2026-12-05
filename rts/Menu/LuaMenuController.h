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

private:
	void InitWasmMenu();
	void DispatchWasmActivateMenu(const std::string& msg);
	bool WasmAllowDraw();

	std::string menuArchive;
	bool preferredNative = false;
	spring_time lastDrawFrameTime;

	std::unique_ptr<WasmStandaloneEnvironment> m_wasmEnv;
};

extern CLuaMenuController* luaMenuController;

#endif //LUA_MENU_CONTROLLER
