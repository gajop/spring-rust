/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Messages.h"

#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#include "Game/GlobalUnsynced.h"
#include "Game/Game.h"
#include "Game/ChatMessage.h"
#include "Game/Players/PlayerHandler.h"
#include "Game/UI/GuiHandler.h"
#include "Game/UI/InfoConsole.h"
#include "Game/UI/TooltipConsole.h"
#include "Game/UI/MouseHandler.h"
#include "ExternalAI/EngineOutHandler.h"
#include "System/EventClient.h"
#include "NativeInterface/NativeInterfaceSystem.h"
#include "Lua/LuaHandle.h"
#include "Lua/LuaMenu.h"
#include "Lua/LuaRules.h"
#include "Lua/LuaUI.h"
#include "Sim/Misc/TeamHandler.h"
#include "Net/Protocol/BaseNetProtocol.h"
#include "Net/Protocol/NetProtocol.h"
#include "System/Net/PackPacket.h"
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

// Scratch buffer
static thread_local char scratchBuffer[1024];
static thread_local size_t bufferPos = 0;
static thread_local Error dynamicError;
static thread_local std::vector<std::string> consoleTextBuffer;
static thread_local std::vector<ConsoleEntry> consoleEntryBuffer;

// Static errors
static const Error NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "Message system not ready" };
static const Error INVALID_PLAYER_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid player" };
static const Error INVALID_LUA_UI_MODE_ERROR = { .code = native_error::InvalidArgument, .message = "Invalid LuaUI message mode" };
static const Error PACKET_ERROR = { .code = native_error::InvalidArgument, .message = "Lua message packet error" };
static const Error GUI_NOT_READY_ERROR = { .code = native_error::NotAvailable, .message = "GUI handler not ready" };

static void NativeEcho(const EchoQuery* query, EchoResult* result) {
	bufferPos = 0;
	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	std::string composed = query->message;
	if (query->rest != nullptr) {
		composed += " ";
		composed += query->rest;
	}

	LOG("%s", composed.c_str());
	result->error = nullptr;
	result->success = true;
}

static void NativeLog(const LogQuery* query, LogResult* result) {
	bufferPos = 0;
	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	if (query->section == nullptr || query->level < 0) {
		dynamicError = { .code = native_error::InvalidArgument, .message = "Invalid log section or level" };
		result->error = &dynamicError;
		result->success = false;
		return;
	}
	log_frontend_record(query->level, query->section, "%s", query->message);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendMessage(const SendMessageQuery* query, SendMessageResult* result) {
	bufferPos = 0;
	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	LOG("%s", query->message);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendMessageToPlayer(const SendMessageToPlayerQuery* query, SendMessageToPlayerResult* result) {
	bufferPos = 0;
	if (query->message == nullptr || gu == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	// Only display if it's for the local player
	if (query->playerID == gu->myPlayerNum) {
		LOG("%s", query->message);
	}

	result->error = nullptr;
	result->success = true;
}

static void NativeSendMessageToTeam(const SendMessageToTeamQuery* query, SendMessageToTeamResult* result) {
	bufferPos = 0;
	if (query->message == nullptr || gu == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	// Only display if it's for the local player's team
	if (query->teamID == gu->myTeam) {
		LOG("%s", query->message);
	}

	result->error = nullptr;
	result->success = true;
}

static void NativeSendMessageToAllyTeam(const SendMessageToAllyTeamQuery* query, SendMessageToAllyTeamResult* result) {
	bufferPos = 0;
	if (query->message == nullptr || gu == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	// Only display if it's for the local player's ally team
	if (query->allyTeamID == gu->myAllyTeam) {
		LOG("%s", query->message);
	}

	result->error = nullptr;
	result->success = true;
}

static void NativeSendMessageToSpectators(const SendMessageToSpectatorsQuery* query, SendMessageToSpectatorsResult* result) {
	bufferPos = 0;
	if (query->message == nullptr || gu == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	// Only display if local player is spectating
	if (gu->spectating) {
		LOG("%s", query->message);
	}

	result->error = nullptr;
	result->success = true;
}

static void NativeSendPublicChat(const SendPublicChatQuery* query, SendPublicChatResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (game == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->success = false;
		return;
	}

	game->SendNetChat(query->message, ChatMessage::TO_EVERYONE);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendAllyChat(const SendAllyChatQuery* query, SendAllyChatResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (game == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->success = false;
		return;
	}

	game->SendNetChat(query->message, ChatMessage::TO_ALLIES);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendSpectatorChat(const SendSpectatorChatQuery* query, SendSpectatorChatResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (game == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->success = false;
		return;
	}

	game->SendNetChat(query->message, ChatMessage::TO_SPECTATORS);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendPrivateChat(const SendPrivateChatQuery* query, SendPrivateChatResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (game == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->success = false;
		return;
	}
	if (!playerHandler.IsValidPlayer(query->playerID)) {
		result->error = &INVALID_PLAYER_ERROR;
		result->success = false;
		return;
	}

	game->SendNetChat(query->message, query->playerID);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendCommands(const SendCommandsQuery* query, SendCommandsResult* result) {
	bufferPos = 0;

	if (query->command == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (guihandler == nullptr) {
		result->error = &GUI_NOT_READY_ERROR;
		result->success = false;
		return;
	}

	std::vector<std::string> commands;
	for (const char* text: {query->command, query->rest}) {
		if (text == nullptr)
			continue;
		std::istringstream lines(text);
		for (std::string command; std::getline(lines, command);) {
			if (!command.empty() && command.back() == '\r')
				command.pop_back();
			if (command.empty())
				continue;
			if (command[0] != '@')
				command = "@@" + command;
			commands.push_back(std::move(command));
		}
	}

	guihandler->RunCustomCommands(commands, false);
	result->error = nullptr;
	result->success = true;
}

static void NativeSendLuaMenuMsg(const SendLuaMenuMsgQuery* query, SendLuaMenuMsgResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (luaMenu != nullptr && gu != nullptr) {
		luaMenu->RecvLuaMsg(query->message, gu->myPlayerNum);
	}

	result->error = nullptr;
	result->success = true;
}

static void NativeSendSkirmishAIMessage(const SendSkirmishAIMessageQuery* query, SendSkirmishAIMessageResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}
	if (eoh == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->success = false;
		return;
	}

	std::vector<const char*> outData;
	result->success = eoh->SendLuaMessages(query->aiID, query->message, outData);
	result->error = nullptr;
}

// Like Spring.SendLua*Msg, these go over the network: every client (the
// sender included) receives the message in NETMSG_LUAMSG, where the Lua
// handles and the synced Wasm environments get it on the same frame. Delivering
// locally would run synced handlers on the sending client only.
static bool SendLuaMsgPacket(std::uint16_t script, std::uint8_t mode, const char* message, const Error*& error) {
	if (clientNet == nullptr || gu == nullptr) {
		error = &NOT_READY_ERROR;
		return false;
	}

	const std::vector<std::uint8_t> data(message, message + std::strlen(message));
	try {
		clientNet->Send(CBaseNetProtocol::Get().SendLuaMsg(gu->myPlayerNum, script, mode, data));
	} catch (const netcode::PackPacketException& ex) {
		LOG_L(L_WARNING, "[%s] packet error: %s", __func__, ex.what());
		error = &PACKET_ERROR;
		return false;
	}
	error = nullptr;
	return true;
}

static void NativeSendLuaUIMsg(const SendLuaUIQuery* query, SendLuaUIResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	const char mode = (query->mode != nullptr) ? query->mode[0] : 0;
	if (mode != 0 && mode != 'a' && mode != 's') {
		result->error = &INVALID_LUA_UI_MODE_ERROR;
		result->success = false;
		return;
	}

	result->success = SendLuaMsgPacket(LUA_HANDLE_ORDER_UI, mode, query->message, result->error);
}

static void NativeSendLuaGaiaMsg(const SendLuaGaiaQuery* query, SendLuaGaiaResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	result->success = SendLuaMsgPacket(LUA_HANDLE_ORDER_GAIA, 0, query->message, result->error);
}

static void NativeSendLuaRulesMsg(const SendLuaRulesQuery* query, SendLuaRulesResult* result) {
	bufferPos = 0;

	if (query->message == nullptr) {
		result->error = nullptr;
		result->success = false;
		return;
	}

	result->success = SendLuaMsgPacket(LUA_HANDLE_ORDER_RULES, 0, query->message, result->error);
}

static void NativeSendToUnsynced(const SendToUnsyncedQuery* query, SendToUnsyncedResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->success = false;

	if (query->message == nullptr) {
		return;
	}
	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::QueueDeferredSyncedMessage(query->message);
		result->success = true;
		return;
	}
	bool delivered = false;
	if (luaRules != nullptr) {
		if (!luaRules->SendToUnsyncedMessage(query->message)) {
			result->error = &NOT_READY_ERROR;
			return;
		}
		delivered = true;
	} else if (NativeInterfaceSystem::s_instance != nullptr) {
		std::string error;
		if (!NativeInterfaceSystem::s_instance->DispatchWasmSyncedMessage(query->message, error)) {
			result->error = &NOT_READY_ERROR;
			return;
		}
		delivered = true;
	}
	if (!delivered) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	result->success = true;
}

static void NativeGetConsoleBuffer(const GetConsoleBufferQuery* query, GetConsoleBufferResult* result) {
	bufferPos = 0;

	if (infoConsole == nullptr) {
		result->error = nullptr;
		result->entries = nullptr;
		result->count = 0;
		return;
	}

	std::vector<CInfoConsole::RawLine> lines;
	infoConsole->GetRawLines(lines);

	const size_t lineCount = lines.size();
	size_t startLine = 0;

	if (query != nullptr && query->maxLines > 0) {
		startLine = lineCount - std::min(lineCount, size_t(query->maxLines));
	}

	consoleTextBuffer.clear();
	consoleEntryBuffer.clear();
	consoleTextBuffer.reserve(lineCount - startLine);
	consoleEntryBuffer.reserve(lineCount - startLine);

	for (size_t i = startLine; i < lineCount; ++i) {
		consoleTextBuffer.push_back(lines[i].text);
		consoleEntryBuffer.push_back({
			.text = consoleTextBuffer.back().c_str(),
			.priority = uint32_t(lines[i].level),
		});
	}

	result->error = nullptr;
	result->entries = consoleEntryBuffer.empty() ? nullptr : consoleEntryBuffer.data();
	result->count = uint32_t(consoleEntryBuffer.size());
}

static void NativeGetCurrentTooltip(const GetCurrentTooltipQuery* query, GetCurrentTooltipResult* result) {
	bufferPos = 0;

	if (mouse == nullptr) {
		result->error = nullptr;
		result->tooltip = "";
		return;
	}

	// Use scratch buffer for tooltip text
	static thread_local std::string tooltipText;
	tooltipText = mouse->GetCurrentTooltip();

	// Copy to scratch buffer if needed
	const size_t len = tooltipText.length() + 1;
	if (bufferPos + len <= sizeof(scratchBuffer)) {
		char* str = &scratchBuffer[bufferPos];
		memcpy(str, tooltipText.c_str(), len);
		bufferPos += len;
		result->tooltip = str;
	} else {
		result->tooltip = "";
	}

	result->error = nullptr;
}

static void NativeIsUserWriting(const IsUserWritingQuery* query, IsUserWritingResult* result) {
	bufferPos = 0;
	result->error = nullptr;
	result->writing = gameTextInput.userWriting;
}

} // namespace

const MessagesApi MESSAGES_API = {
	.Echo = NativeEcho,
	.Log = NativeLog,
	.SendMessage = NativeSendMessage,
	.SendMessageToPlayer = NativeSendMessageToPlayer,
	.SendMessageToTeam = NativeSendMessageToTeam,
	.SendMessageToAllyTeam = NativeSendMessageToAllyTeam,
	.SendMessageToSpectators = NativeSendMessageToSpectators,
	.SendPublicChat = NativeSendPublicChat,
	.SendAllyChat = NativeSendAllyChat,
	.SendSpectatorChat = NativeSendSpectatorChat,
	.SendPrivateChat = NativeSendPrivateChat,
	.SendCommands = NativeSendCommands,
	.SendLuaMenuMsg = NativeSendLuaMenuMsg,
	.SendSkirmishAIMessage = NativeSendSkirmishAIMessage,
	.SendLuaUIMsg = NativeSendLuaUIMsg,
	.SendLuaGaiaMsg = NativeSendLuaGaiaMsg,
	.SendLuaRulesMsg = NativeSendLuaRulesMsg,
	.SendToUnsynced = NativeSendToUnsynced,
	.GetConsoleBuffer = NativeGetConsoleBuffer,
	.GetCurrentTooltip = NativeGetCurrentTooltip,
	.IsUserWriting = NativeIsUserWriting,
};
