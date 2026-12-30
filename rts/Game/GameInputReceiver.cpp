/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */


#include "GameInputReceiver.h"
#include "System/SimRenderBridge.h"

#include "Game/Game.h"
#include "Game/GlobalUnsynced.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/UI/KeyBindings.h"
#include "Game/UI/KeyCodes.h"
#include "Game/UI/KeySet.h"
#include "Game/UI/ScanCodes.h"
#include "Lua/LuaInputReceiver.h"
#include "NativeInterface/NativeInterfaceSystem.h"
#include "Lua/LuaMenu.h"
#include "Lua/LuaUI.h"
#include <Rml/Backends/RmlUi_Backend.h>


CGameInputReceiver::CGameInputReceiver()
: CInputReceiver(MANUAL)
{
}


CGameInputReceiver::~CGameInputReceiver() = default;

bool CGameInputReceiver::KeyPressed(int keyCode, int scanCode, bool isRepeat)
{
	const auto cancelNativePreDispatch = [] {
		if (NativeInterfaceSystem::s_instance != nullptr)
			NativeInterfaceSystem::s_instance->CancelKeyPressPreDispatch();
	};

	if (!game->IsGameOver() && !isRepeat)
		SimRenderBridge::RecordInputStats(1, 0, 0);

	const CKeySet kc(keyCode, CKeySet::KSKeyCode);
	const CKeySet ks(scanCode, CKeySet::KSScanCode);

	curKeyCodeChain.push_back(kc, spring_gettime(), isRepeat);
	curScanCodeChain.push_back(ks, spring_gettime(), isRepeat);

	lastActionList = keyBindings.GetActionList(curKeyCodeChain, curScanCodeChain);

	if (gameTextInput.ConsumePressedKey(keyCode, scanCode, isRepeat, lastActionList))
		return false;

	// Native modules own their modal input (for example Chonsole completion)
	// before RmlUi can use Tab to traverse unrelated editor controls. If they
	// decline it, the normal RmlUi/Lua/input-receiver path remains unchanged.
	if (NativeInterfaceSystem::s_instance != nullptr && NativeInterfaceSystem::s_instance->KeyPress(keyCode, scanCode, isRepeat))
		return false;

	if (RmlGui::ProcessKeyPressed(keyCode, scanCode, isRepeat)) {
		cancelNativePreDispatch();
		return false;
	}

	if (luaInputReceiver->KeyPressed(keyCode, scanCode, isRepeat)) {
		cancelNativePreDispatch();
		return false;
	}


	// try the input receivers
	for (CInputReceiver* recv: CInputReceiver::GetReceivers()) {
		if (recv != nullptr && recv->KeyPressed(keyCode, scanCode, isRepeat)) {
			cancelNativePreDispatch();
			return false;
		}
	}

	const bool handled = TryOnPressActions(isRepeat);
	cancelNativePreDispatch();
	return handled;
}

void CGameInputReceiver::ReleaseCameraKey(int keyCode, int scanCode)
{
	for (const Action& action: keyBindings.GetActionList(keyCode, scanCode)) {
		if (action.command.starts_with("move"))
			game->ActionReleased(action);
	}
}

bool CGameInputReceiver::KeyReleased(int keyCode, int scanCode)
{
	ReleaseCameraKey(keyCode, scanCode);

	const auto cancelNativePreDispatch = [] {
		if (NativeInterfaceSystem::s_instance != nullptr)
			NativeInterfaceSystem::s_instance->CancelKeyReleasePreDispatch();
	};

	if (NativeInterfaceSystem::s_instance != nullptr && NativeInterfaceSystem::s_instance->KeyRelease(keyCode, scanCode))
		return false;

	if (RmlGui::ProcessKeyReleased(keyCode, scanCode)) {
		cancelNativePreDispatch();
		return false;
	}

	if (gameTextInput.ConsumeReleasedKey(keyCode, scanCode)) {
		cancelNativePreDispatch();
		return false;
	}

	// update actionlist for lua consumer
	lastActionList = keyBindings.GetActionList(keyCode, scanCode);

	if (luaInputReceiver->KeyReleased(keyCode, scanCode)) {
		cancelNativePreDispatch();
		return false;
	}

	// try the input receivers
	for (CInputReceiver* recv: CInputReceiver::GetReceivers()) {
		if (recv != nullptr && recv->KeyReleased(keyCode, scanCode)) {
			cancelNativePreDispatch();
			return false;
		}
	}

	for (const Action& action: lastActionList) {
		if (game->ActionReleased(action)) {
			cancelNativePreDispatch();
			return false;
		}
	}

	cancelNativePreDispatch();
	return false;
}


bool CGameInputReceiver::MousePress(int x, int y, int button)
{
	int keyCode = CKeyCodes::GetMouseButtonSymbol(button);
	int scanCode = CScanCodes::GetMouseButtonSymbol(button);

	const CKeySet kc(keyCode, CKeySet::KSKeyCode);
	const CKeySet ks(scanCode, CKeySet::KSScanCode);
	bool isRepeat = false;

	const auto now = spring_gettime();
	curKeyCodeChain.push_back(kc, now, isRepeat);
	curScanCodeChain.push_back(ks, now, isRepeat);

	lastActionList = keyBindings.GetActionList(curKeyCodeChain, curScanCodeChain);

	return TryOnPressActions(isRepeat);
}

void CGameInputReceiver::MouseRelease(int x, int y, int button)
{
	int keyCode = CKeyCodes::GetMouseButtonSymbol(button);
	int scanCode = CScanCodes::GetMouseButtonSymbol(button);

	// update actionlist for lua consumer
	lastActionList = keyBindings.GetActionList(keyCode, scanCode);

	for (const Action& action: lastActionList) {
		if (game->ActionReleased(action))
			return;
	}

	return;
}

bool CGameInputReceiver::TryOnPressActions(bool isRepeat)
{
	// try our list of actions
	for (const Action& action: lastActionList) {
		if (game->ActionPressed(action, isRepeat)) {
			return true;
		}
	}

	// maybe a widget is interested?
	// allowing all listeners to process for backwards compatibility.
	bool handled = false;

	if (luaUI != nullptr) {
		for (const Action& action: lastActionList) {
			handled |= luaUI->GotChatMsg(action.rawline, false);
		}
	}

	if (luaMenu != nullptr) {
		for (const Action& action: lastActionList) {
			handled |= luaMenu->GotChatMsg(action.rawline, false);
		}
	}

	if (NativeInterfaceSystem::s_instance != nullptr) {
		for (const Action& action: lastActionList) {
			handled |= NativeInterfaceSystem::s_instance->GotChatMsg(action.rawline, 0);
		}
	}

	return handled;
}
