/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

/*
 * This source file is derived from the source code of RmlUi, the HTML/CSS
 * Interface Middleware
 *
 * For the latest information, see http://github.com/mikke89/RmlUi
 *
 * Copyright (c) 2008-2010 CodePoint Ltd, Shift Technology Ltd
 * Copyright (c) 2019-2023 The RmlUi Team, and contributors
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
 * THE SOFTWARE.
 *
 */

#include <RmlUi/Core.h>
#include <RmlUi/Core/Profiling.h>
#include <RmlUi/Debugger.h>
#include <SDL.h>
#include <algorithm>
#include <cstdlib>
#include <functional>
#include <optional>
#include <tracy/Tracy.hpp>
#include <unordered_map>
#include <unordered_set>

#include "Game/Game.h"
#include "Game/UI/MouseHandler.h"
#include "NativeInterface/api/RmlUi.h"
#include "System/Log/ILog.h"
#include "Lua/LuaUI.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/GL/ActiveQueries.h"
#include "Rendering/GL/myGL.h"
#include "Rml/Components/ElementLuaTexture.h"
#include "Rml/RmlInputReceiver.h"
#include "Rml/SolLua/RmlSolLua.h"
#include "RmlUi_Backend.h"
#include "System/SimRenderBridge.h"

#include "RmlUi_GameShaders.h"
#include "RmlUi_PointerDispatch.h"

#include <cstdlib>
#include "Rml/SVG/SVGPlugin.h"

#ifndef HEADLESS
#include "RmlUi_Renderer_GL3_Recoil.h"
#else
#include "RmlUi_Renderer_Headless.h"
#endif

#include "RmlUi_SystemInterface.h"
#include "RmlUi_VFSFileInterface.h"
#ifndef HEADLESS
#include "Rml/Fonts/FontEngineSelect.h"
#include "Rendering/GL/FBO.h"
#endif
#include "System/Config/ConfigHandler.h"
#include "System/Input/InputHandler.h"
#include "System/Log/ILog.h"
#include "System/FileSystem/VFSModes.h"

CONFIG(int, RmlDistanceFieldText)
	.defaultValue(0)
	.minimumValue(0)
	.maximumValue(2)
	.description("How RmlUi text is drawn. 0: as the game chose for each font face (distance fields for faces it loads with "
		"distance_field, bitmaps for the rest); 1: every face from distance fields (one atlas per face draws every size, sharp when "
		"large, scaled or transformed; outline, glow, shadow, blur, bevel and engrave are passes over it); 2: every face a bitmap. "
		"Read when RmlUi starts.");

#define RML_DEBUG_HOST_CONTEXT_NAME "__debug_host_context__"

struct lua_State;

static void ForActiveContexts(RmlGui::ServeContext serve);

/**
  Global state used by this backend.
  Lifetime governed by the calls to Backend::Initialize() and
  Backend::Shutdown().

  Listens for Rml Create/Destroy Context events
 */
class BackendState : public Rml::Plugin {

public:
	int GetEventClasses() override
	{
		return EVT_BASIC;
	}

	void OnInitialise() override{};
	void OnShutdown() override{};

	void OnContextCreate(Rml::Context* context) override
	{
		RmlGui::OnContextCreate(context);
	};

	void OnContextDestroy(Rml::Context* context) override
	{
		RmlGui::OnContextDestroy(context);
	}

	RmlSystemInterface system_interface;
#ifndef HEADLESS
	RenderInterface_GL3_Recoil render_interface;
#else
	RenderInterface_Headless render_interface;
#endif
	VFSFileInterface file_interface;

	std::vector<Rml::Context*> contexts;
	std::unordered_map<Rml::Context*, Rml::String> contexts_to_remove;
	std::unordered_set<Rml::Context*> native_contexts;
	struct ContextOwner {
		void* owner = nullptr;
		bool menuPhase = false;
	};
	std::unordered_map<Rml::Context*, ContextOwner> context_owners;
	bool menu_active = true;
	void* current_context_owner = nullptr;
	bool current_context_menu_phase = false;

	Rml::Context* debug_host_context = nullptr;
	Rml::Context* debug_context = nullptr;
	Rml::Context* clicked_context = nullptr;
	Rml::Context* pointer_capture_context = nullptr;
	Rml::Context* pointer_capture_end_context = nullptr;
	enum class PointerCaptureEnd { None, Released, Cancelled } pointer_capture_end = PointerCaptureEnd::None;
	int pointer_capture_x = 0;
	int pointer_capture_y = 0;
	// Where RmlUi was pressed: the anchor seen through the context's filters when the capture began.
	std::optional<Rml::Vector2i> pointer_capture_point;
	int pointer_capture_delta_x = 0;
	int pointer_capture_delta_y = 0;
	RmlGui::PointerDispatch pointer{ForActiveContexts};

	InputHandler::HandlerTokenT inputCon;
	CRmlInputReceiver inputReceiver;

	bool initialized = false;
	// Between AwaitFrame and RenderFrame: the contexts modules asked to have drawn (DrawWithFrame).
	bool frame_awaited = false;
	std::vector<const Rml::Context*> asked_for;
	// SetMenuOverLoadingGame
	bool menu_over_loading_game = false;
	// SetInputSuspended
	bool input_suspended = false;
	int winX = 0;
	int winY = 0;

	lua_State* ls = nullptr;
	Rml::SolLua::SolLuaPlugin* luaPlugin = nullptr;
	Rml::ElementInstancer* default_document_element_instancer = nullptr;
	Rml::EventListenerInstancer* default_event_listener_instancer = nullptr;
	Rml::ElementInstancer* lua_document_element_instancer = nullptr;
	Rml::EventListenerInstancer* lua_event_listener_instancer = nullptr;

	RmlGui::SVG::DynamicSVGPlugin* svgPlugin;
	Rml::UniquePtr<Rml::ElementInstancerGeneric<RmlGui::ElementLuaTexture>> element_lua_texture_instancer;

	// Deferred element deletion: elements removed during event processing are kept alive here
	std::vector<Rml::ElementPtr> pending_deletes;

#ifndef HEADLESS
	// The font engine: each face to RmlUi's own bitmap engine or the distance-field engine.
	Rml::UniquePtr<RmlGui::FontEngineSelect> fonts;
#endif
};

static Rml::UniquePtr<BackendState> state;

static void SetAssetVfsModes(bool menuPhase)
{
	state->file_interface.SetDomain(menuPhase ? VFSFileInterface::MENU_DOMAIN : VFSFileInterface::GAME_DOMAIN);
}

/// Whether what is made or loaded now (a context, an asset) is the menu's: who makes it decides,
/// not what is on screen, for a game may run behind the menu.
static bool CurrentMenuPhase()
{
	// A module in its own scope is known. Outside one it is Lua, and RmlUi's Lua is the game's
	// LuaUI alone (InitializeLua), whatever is in front. With neither, the engine's own use
	// follows the active phase; a null owner with menuPhase=true is the explicit scope used
	// while updating a menu UI.
	if (state->current_context_owner != nullptr || state->ls != nullptr)
		return state->current_context_menu_phase;
	return state->current_context_menu_phase || state->menu_active;
}

bool RmlInitialized()
{
	return state && state->initialized;
}

// Deferred element deletion helper - called from Lua bindings
// Elements are kept alive until RmlGui::Update() clears them
void AddPendingDelete(Rml::ElementPtr element)
{
	if (RmlInitialized() && element)
		state->pending_deletes.push_back(std::move(element));
}

/// Native RmlUi contexts bypass widget `DrawScreen`, so they must observe the
/// engine's global UI toggle directly.  Keep this at the backend boundary so
/// every RmlUi user (Lua and native) follows `/hideinterface` consistently.
/// `/hideinterface` hides a game's interface; the menu in front of a game
/// started behind it (`GAME\BehindMenu`) is not part of it, nor is the menu drawn while such a
/// game loads (whose interface may start hidden).
static bool IsInterfaceHidden()
{
	return game != nullptr && game->hideInterface && !state->menu_active && !state->menu_over_loading_game;
}

static bool IsContextActive(const Rml::Context* context)
{
	if (context == nullptr)
		return false;

	const auto owner = state->context_owners.find(const_cast<Rml::Context*>(context));
	const bool isMenuContext = owner != state->context_owners.end() && owner->second.menuPhase;
	return (state->menu_active || state->menu_over_loading_game) ? isMenuContext : !isMenuContext;
}

class ScopedContextOwner
{
public:
	explicit ScopedContextOwner(Rml::Context* context)
		: previousOwner(RmlGui::GetCurrentContextOwner())
		, previousMenuPhase(RmlGui::IsCurrentContextMenuPhase())
	{
		RmlGui::SetCurrentContextOwner(
			RmlGui::GetContextOwner(context), RmlGui::IsMenuContext(context));
	}

	~ScopedContextOwner()
	{
		RmlGui::SetCurrentContextOwner(previousOwner, previousMenuPhase);
	}

private:
	void* previousOwner;
	bool previousMenuPhase;
};

static void CancelPointerCapture();
static void ForgetPresses();
static void SetWindowSize(int x, int y);

static bool CanProcessInput()
{
	if (!RmlInitialized()) {
		return false;
	}
	if (!IsInterfaceHidden()) {
		return true;
	}
	// A previously hovered Rml element must not remain an active input receiver
	// after the interface disappears.
	state->inputReceiver.setActive(false);
	// A capture only has meaning while RmlUi is receiving the pointer. Do not
	// retain one across /hideinterface and later redirect an unrelated move.
	CancelPointerCapture();
	ForgetPresses();
	return false;
}

static void SetWindowSize(int x, int y)
{
	if (state->winX == x && state->winY == y)
		return;

	state->render_interface.SetViewport(x, y);
	state->winX = x;
	state->winY = y;
	for (size_t i = 0; i < state->contexts.size(); ++i)
		state->contexts[i]->SetDimensions({x, y});
}

// Calls `serve` for every active context in its owner's scope, front to back, until it returns
// true. By index: what is served runs module code, which may create contexts or change their order.
static void ForActiveContexts(RmlGui::ServeContext serve)
{
	for (size_t i = 0; i < state->contexts.size(); ++i) {
		Rml::Context* context = state->contexts[i];
		if (!IsContextActive(context))
			continue;
		ScopedContextOwner ownerScope(context);
		if (serve(context))
			return;
	}
}

static void CancelPointerCapture()
{
	Rml::Context* context = state->pointer_capture_context;
	if (context == nullptr)
		return;

	// Clear first: mouseup listeners may inspect the capture state.
	state->pointer_capture_context = nullptr;
	// A new press, focus loss, or hidden interface interrupts a gesture. Do not
	// let the physical move that reached that new click become a late numeric
	// drag delta on the next application update.
	state->pointer_capture_delta_x = 0;
	state->pointer_capture_delta_y = 0;
	state->pointer_capture_end_context = context;
	state->pointer_capture_end = BackendState::PointerCaptureEnd::Cancelled;
	// Over nothing, so the release cannot click.
	ScopedContextOwner ownerScope(context);
	RmlGui::PointerDispatch::LetGoOverNothing(context, RmlSDLRecoil::GetKeyModifierState());
}

// The releases of what is held will not be seen: a press or drag ends here, over nothing.
static void ForgetPresses()
{
	Rml::Context* context = state->pointer.Forget();
	if (context == nullptr)
		return;
	ScopedContextOwner ownerScope(context);
	RmlGui::PointerDispatch::LetGoOverNothing(context, RmlSDLRecoil::GetKeyModifierState());
}

bool RmlGui::IsInitialized()
{
	return RmlInitialized();
}

bool RmlGui::Initialize()
{
	if (RmlInitialized())
		return true;

	LOG_L(L_INFO, "[RmlUi::%s] Beginning RmlUi Initialization", __func__);
	state = Rml::MakeUnique<BackendState>();
	SetAssetVfsModes(true);

	if (!((bool) state->render_interface)) {
		state.reset();
		LOG_L(L_ERROR, "[RmlGui::%s] Could not initialize render interface.", __func__);
		return false;
	}
	state->system_interface.Reset();

	auto winX = globalRendering->winSizeX;
	auto winY = globalRendering->winSizeY;

	Rml::SetFileInterface(&state->file_interface);
	Rml::SetSystemInterface(RmlGui::GetSystemInterface());
	Rml::SetRenderInterface(RmlGui::GetRenderInterface());
#ifndef HEADLESS
	{
		const auto rendering = static_cast<RmlGui::FontRendering>(std::clamp(configHandler->GetInt("RmlDistanceFieldText"), 0, 2));
		RmlGui::DistanceFieldTextureMaker make_texture;
		if (state->render_interface.CanDrawDistanceFields()) {
			make_texture = [](Rml::Span<const Rml::byte> data, Rml::Vector2i dimensions, float spread) {
				return state->render_interface.GenerateDistanceFieldTexture(data, dimensions, spread);
			};
		} else {
			LOG_L(L_ERROR, "[RmlUi::%s] No distance-field text: its shader did not compile. Fonts load as bitmaps.", __func__);
		}
		state->fonts = Rml::MakeUnique<RmlGui::FontEngineSelect>(rendering, std::move(make_texture));
		Rml::SetFontEngineInterface(state->fonts.get());
		static constexpr const char* NAMES[] = {"as each face was loaded", "every face from distance fields", "every face a bitmap"};
		LOG_L(L_INFO, "[RmlUi::%s] Text: %s (RmlDistanceFieldText=%d)", __func__, NAMES[int(rendering)], int(rendering));
	}
#endif

	state->render_interface.SetViewport(winX, winY);
	state->winX = winX;
	state->winY = winY;

	Rml::Initialise();
#ifndef HEADLESS
	state->fonts->RegisterEffects();
#endif
	state->default_document_element_instancer = Rml::Factory::GetElementInstancer("body");
	state->default_event_listener_instancer = Rml::Factory::GetEventListenerInstancer();

	Rml::LoadFontFace("fonts/FreeSansBold.otf", true);
	state->inputCon = input.AddHandler(&RmlGui::ProcessEvent);
	state->initialized = true;

	state->element_lua_texture_instancer = Rml::MakeUnique<Rml::ElementInstancerGeneric<ElementLuaTexture>>();
	Rml::Factory::RegisterElementInstancer("texture", state->element_lua_texture_instancer.get());

	state->svgPlugin = RmlGui::SVG::Initialise();
	Rml::RegisterPlugin(state->svgPlugin);
	Rml::RegisterPlugin(state.get());
	RmlGui::RegisterGameShaders();

	return true;
}

bool RmlGui::InitializeLua(lua_State* lua_state)
{
	if (!RmlInitialized()) {
		if (!RmlGui::Initialize())
			return false;
	} else if (state->ls != nullptr) {
		return false;
	}

	LOG_L(L_INFO, "[RmlGui::%s] Initializing RmlUi Lua Bindings", __func__);

	sol::state_view lua(lua_state);
	state->ls = lua_state;
	state->luaPlugin = Rml::SolLua::Initialise(&lua, "rmlDocumentId");
	state->lua_document_element_instancer = Rml::Factory::GetElementInstancer("body");
	state->lua_event_listener_instancer = Rml::Factory::GetEventListenerInstancer();
	state->luaPlugin->systemInterface = &state->system_interface;
	state->system_interface.SetTranslationTable(&state->luaPlugin->translationTable);
	SetAssetVfsModes(CurrentMenuPhase());
	return true;
}

bool RmlGui::RemoveLua()
{
	if (!RmlInitialized()) {
		return false;
	}

	if (state->ls == nullptr) {
		return false;
	}

	// debugger must be shut down before the reference to
	// Lua Plugin DocumentElementInstancer becomes a dangling pointer
	if (state->debug_host_context) {
		MarkContextForRemoval(state->debug_host_context);
		state->debug_host_context = nullptr;
		Update();
		Rml::Debugger::Shutdown();
		state->debug_context = nullptr;
	}

	state->luaPlugin->RemoveLuaItems();

	for (auto* context : state->contexts) {
		if (!state->native_contexts.contains(context))
			MarkContextForRemoval(context);
	}

	// Update to allow clean up of removed items.
	Update();

	// Native and Core-WASM contexts survive LuaUI teardown. Keep the global
	// factory on the safe defaults while the plugin is being destroyed.
	Rml::Factory::RegisterElementInstancer("body", state->default_document_element_instancer);
	Rml::Factory::RegisterEventListenerInstancer(state->default_event_listener_instancer);
	Rml::UnregisterPlugin(state->luaPlugin);
	state->system_interface.SetTranslationTable(nullptr);
	state->luaPlugin = nullptr;
	state->lua_document_element_instancer = nullptr;
	state->lua_event_listener_instancer = nullptr;
	state->ls = nullptr;
	SetAssetVfsModes(CurrentMenuPhase());

	return true;
}

void RmlGui::Shutdown()
{
	if (!RmlInitialized()) {
		return;
	}

	if (state->debug_host_context) {
		Rml::Debugger::Shutdown();
		state->debug_context = nullptr;
	}

	// note: during SpringApp shutdown, RmlGui::RemoveLua() was already called when LuaUI was shutdown
	RemoveLua();
	Rml::UnregisterPlugin(state->svgPlugin);
	Rml::UnregisterPlugin(state.get());

	// removes all contexts, interfaces must be alive at this point
	Rml::Shutdown();
	RmlGui::ReleaseGameShaders();

	// interfaces within can now be destroyed
	state.reset();
}

bool RmlGui::LoadFontFace(const std::string& file_path, bool fallback, Rml::Style::FontWeight weight, int face_index, bool distance_field)
{
	if (!RmlInitialized())
		return false;
#ifndef HEADLESS
	return state->fonts->LoadFace(file_path, face_index, fallback, weight, distance_field);
#else
	return Rml::LoadFontFace(file_path, fallback, weight, face_index);
#endif
}

void RmlGui::Reload()
{
	if (RmlInitialized()) {
		LOG_L(L_NOTICE, "[RmlGui::%s] reloading: ", __func__);
		RmlGui::Shutdown();
		return;
	}
	RmlGui::Initialize();
}

void RmlGui::ReleaseMatchCaches()
{
	if (!RmlInitialized())
		return;

	state->pending_deletes.clear();
	state->pending_deletes.shrink_to_fit();

	// The game's archives change with the match: what RmlUi read from them goes. The menu's goes too
	// unless one of its contexts stays, whose documents may still insert its templates.
	const bool menuStays = std::ranges::any_of(state->contexts, [](Rml::Context* context) {
		return RmlGui::IsMenuContext(context) && !state->contexts_to_remove.contains(context);
	});
	for (const int domain: {VFSFileInterface::GAME_DOMAIN, VFSFileInterface::MENU_DOMAIN}) {
		if (domain == VFSFileInterface::MENU_DOMAIN && menuStays)
			continue;
		Rml::Factory::ClearStyleSheetCache(domain);
		Rml::Factory::ClearTemplateCache(domain);
	}
#ifndef HEADLESS
	// Which faces are drawn from distance fields belongs to the environment that loaded them: the
	// game's ends with its match, the menu's (made once, with its faces) stays.
	state->fonts->ForgetDomain(VFSFileInterface::GAME_DOMAIN);
#endif
	Rml::ReleaseCompiledGeometry(&state->render_interface);
	Rml::ReleaseTextures(&state->render_interface);
	// Every context is updated again, each in its owner's scope: what the update inserts (a data
	// binding's markup, its templates and images) is read from that context's files.
	Rml::ReleaseFontResources([](Rml::Context& context) {
		ScopedContextOwner ownerScope(&context);
		context.Update();
	});
}

static void SwitchMenuPhase(bool active, bool inputPasses)
{
	if (!RmlInitialized())
		return;
	if (state->menu_active == active)
		return;

	// File textures leave the GPU at a phase boundary; each loads again,
	// from its own domain's files (VFSFileInterface), when next drawn.
	Rml::ReleaseTextures(&state->render_interface);
	state->menu_active = active;
	SetAssetVfsModes(CurrentMenuPhase());
	if (inputPasses) {
		state->inputReceiver.setActive(false);
		// what is held now is released to nobody (CMouseHandler::DropPresses)
		ForgetPresses();
	}
	if (state->pointer_capture_context != nullptr &&
		!IsContextActive(state->pointer_capture_context)) {
		CancelPointerCapture();
	}
}

void RmlGui::SetMenuActive(bool active) { SwitchMenuPhase(active, true); }
void RmlGui::SetMenuPhase(bool active) { SwitchMenuPhase(active, false); }

void RmlGui::EndPointerGestures()
{
	if (!RmlInitialized())
		return;
	CancelPointerCapture();
	state->pointer.Cancel();
	state->inputReceiver.setActive(false);
}

void RmlGui::SetMenuOverLoadingGame(bool over)
{
	if (!RmlInitialized())
		return;
	state->menu_over_loading_game = over;
}

void RmlGui::SetInputSuspended(bool suspended)
{
	if (!RmlInitialized() || state->input_suspended == suspended)
		return;

	if (suspended) {
		CancelPointerCapture();
		// a press or drag ends here, over no element: no click and no drop
		state->pointer.Cancel();
		state->inputReceiver.setActive(false);
		state->input_suspended = true;
		return;
	}

	state->input_suspended = false;
	// the window may have changed meanwhile
	SetWindowSize(globalRendering->winSizeX, globalRendering->winSizeY);
}

bool RmlGui::IsMenuActive()
{
	return RmlInitialized() && state->menu_active;
}

bool RmlGui::IsMenuOverLoadingGame()
{
	return RmlInitialized() && state->menu_over_loading_game;
}

void RmlGui::SetCurrentContextOwner(void* owner, bool menuPhase)
{
	if (!RmlInitialized() || SimRenderBridge::IsSimThread())
		return;
	state->current_context_owner = owner;
	state->current_context_menu_phase = menuPhase;
	if (state->luaPlugin != nullptr) {
		Rml::Factory::RegisterElementInstancer("body", owner == nullptr
			? state->lua_document_element_instancer
			: state->default_document_element_instancer);
		Rml::Factory::RegisterEventListenerInstancer(owner == nullptr
			? state->lua_event_listener_instancer
			: state->default_event_listener_instancer);
	}
	SetAssetVfsModes(CurrentMenuPhase());
}

void* RmlGui::GetCurrentContextOwner()
{
	return RmlInitialized() ? state->current_context_owner : nullptr;
}

bool RmlGui::IsCurrentContextMenuPhase()
{
	return RmlInitialized() && state->current_context_menu_phase;
}

void* RmlGui::GetContextOwner(const Rml::Context* context)
{
	if (!RmlInitialized() || context == nullptr)
		return nullptr;
	const auto owner = state->context_owners.find(const_cast<Rml::Context*>(context));
	return owner == state->context_owners.end() ? nullptr : owner->second.owner;
}

const char* RmlGui::GetAssetVfsModes()
{
	if (!RmlInitialized())
		return SPRING_VFS_RAW_FIRST;
	// The file interface's: RmlUi makes a texture's own domain current while it loads it.
	return state->file_interface.Modes();
}

void RmlGui::SetDebugContext(Rml::Context* context)
{
	if (!RmlInitialized()) {
		return;
	}

	if (state->debug_host_context == nullptr) {
		if (context == nullptr) {
			return;
		}

		state->debug_host_context = Rml::CreateContext(RML_DEBUG_HOST_CONTEXT_NAME, {0, 0});

		// TODO?: Make own Debugger UI that better suits our needs
		Rml::Debugger::Initialise(state->debug_host_context);
	}

	// the debugger shows with what it looks at
	if (context != nullptr)
		state->context_owners[state->debug_host_context].menuPhase = IsMenuContext(context);

	Rml::Debugger::SetContext(context);
	Rml::Debugger::SetVisible(context != nullptr);
	state->debug_context = context;
}

bool RmlGui::ClearDebugContext(Rml::Context* context)
{
	if (!RmlInitialized() || context == nullptr || context != state->debug_context) {
		return false;
	}

	Rml::Debugger::SetContext(nullptr);
	Rml::Debugger::SetVisible(false);
	state->debug_context = nullptr;
	return true;
}

bool RmlGui::AddTranslationString(const std::string& key, const std::string& translation)
{
	if (!RmlInitialized() || state->luaPlugin == nullptr) {
		return false;
	}

	return state->luaPlugin->translationTable.addTranslation(key, translation);
}

bool RmlGui::ClearTranslations()
{
	if (!RmlInitialized() || state->luaPlugin == nullptr) {
		return false;
	}

	state->luaPlugin->translationTable.clear();
	return true;
}

Rml::SystemInterface* RmlGui::GetSystemInterface()
{
	return &state->system_interface;
}

std::vector<std::string> RmlGui::GetDocumentPathRequests(const std::string& document_path)
{
	if (!RmlInitialized()) {
		return {};
	}

	return state->system_interface.GetDocumentPathRequests(document_path);
}

bool RmlGui::ClearDocumentPathRequests(const std::string& document_path)
{
	if (!RmlInitialized()) {
		return false;
	}

	state->system_interface.ClearDocumentPathRequests(document_path);
	return true;
}

Rml::RenderInterface* RmlGui::GetRenderInterface()
{
	return &state->render_interface;
}

bool RmlGui::IsMouseInteractingWith()
{
	if (!RmlInitialized() || IsInterfaceHidden()) {
		return false;
	}
	return state->inputReceiver.IsAbove();
}

const std::string& RmlGui::GetMouseCursor()
{
	if (!RmlInitialized()) {
		static std::string empty = "";
		return empty;
	}
	return state->system_interface.GetMouseCursor();
}

void RmlGui::SetMouseCursorAlias(std::string from, std::string to) {
	if (!RmlInitialized()) {
		return;
	}
	state->system_interface.mouseCursorAliases.insert_or_assign(from, to);
}

CInputReceiver* RmlGui::GetInputReceiver()
{
	if (!RmlInitialized() || IsInterfaceHidden()) {
		return nullptr;
	}
	return &state->inputReceiver;
}

void RmlGui::OnContextCreate(Rml::Context* context)
{
	context->SetDimensions({state->winX, state->winY});
	// Lua-created contexts do not pass through RegisterNativeContext(), but
	// they still need the same stable phase classification as native/Core
	// contexts. Only the explicit native/Core registration may attach a module
	// owner.
	state->context_owners.emplace(context, BackendState::ContextOwner{
		nullptr, CurrentMenuPhase()});
	if likely(state->debug_host_context || context->GetName() != RML_DEBUG_HOST_CONTEXT_NAME) {
		state->contexts.push_back(context);
	} else {
		state->contexts.insert(state->contexts.begin(), context);
	}
}

void RmlGui::OnContextDestroy(Rml::Context* context)
{
	NativeRmlUi::ForgetContext(context);
	state->pointer.Forget(context);
	state->native_contexts.erase(context);
	state->context_owners.erase(context);
	state->contexts_to_remove.erase(context);
	std::erase(state->asked_for, context);
	if (context == state->debug_context) {
		state->debug_context = nullptr;
	}
	if (context == state->clicked_context) {
		state->clicked_context = nullptr;
	}
	if (context == state->pointer_capture_context || context == state->pointer_capture_end_context) {
		state->pointer_capture_context = nullptr;
		state->pointer_capture_end_context = nullptr;
		state->pointer_capture_end = BackendState::PointerCaptureEnd::None;
		state->pointer_capture_delta_x = 0;
		state->pointer_capture_delta_y = 0;
	}
	state->contexts.erase(std::ranges::find(state->contexts, context));
}

void RmlGui::RegisterNativeContext(Rml::Context* context)
{
	if (!RmlInitialized() || context == nullptr)
		return;

	state->native_contexts.insert(context);
	state->context_owners.insert_or_assign(context, BackendState::ContextOwner{
		state->current_context_owner, state->current_context_menu_phase});
}

bool RmlGui::IsMenuContext(const Rml::Context* context)
{
	if (!RmlInitialized() || context == nullptr)
		return false;
	const auto owner = state->context_owners.find(const_cast<Rml::Context*>(context));
	return owner != state->context_owners.end() && owner->second.menuPhase;
}

bool RmlGui::PullContextToFront(Rml::Context* context)
{
	if (!RmlInitialized() || context == nullptr)
		return false;

	// Index zero renders last, and is therefore visually on top. Keep the
	// debug host reserved there when it exists.
	auto start = state->contexts.begin() + (state->debug_host_context ? 1 : 0);
	auto position = std::ranges::find(start, state->contexts.end(), context);
	if (position == state->contexts.end())
		return false;
	if (position != start)
		std::ranges::rotate(start, position, position + 1);
	return true;
}

bool RmlGui::SetPointerCapture(Rml::Context* context, int anchor_x, int anchor_y, bool active)
{
	if (!RmlInitialized() || context == nullptr)
		return false;
	if (!active) {
		if (state->pointer_capture_context != context)
			return false;
		state->pointer_capture_context = nullptr;
		state->pointer_capture_end_context = context;
		state->pointer_capture_end = BackendState::PointerCaptureEnd::Cancelled;
		state->pointer_capture_delta_x = 0;
		state->pointer_capture_delta_y = 0;
		return true;
	}
	if (std::ranges::find(state->contexts, context) == state->contexts.end())
		return false;
	state->pointer_capture_context = context;
	state->pointer_capture_end_context = nullptr;
	state->pointer_capture_end = BackendState::PointerCaptureEnd::None;
	state->pointer_capture_x = anchor_x;
	state->pointer_capture_y = anchor_y;
	state->pointer_capture_point = RmlGui::MapPointerThroughFilters(context, {anchor_x, anchor_y});
	state->pointer_capture_delta_x = 0;
	state->pointer_capture_delta_y = 0;
	return true;
}

bool RmlGui::TakePointerCaptureDelta(Rml::Context* context, int& delta_x, int& delta_y, int& status)
{
	delta_x = 0;
	delta_y = 0;
	status = 0;
	if (!RmlInitialized() || context == nullptr)
		return false;
	if (context == state->pointer_capture_context) {
		status = 1;
	} else if (context == state->pointer_capture_end_context) {
		status = 1 + static_cast<int>(state->pointer_capture_end);
	} else {
		return true;
	}

	delta_x = state->pointer_capture_delta_x;
	delta_y = state->pointer_capture_delta_y;
	state->pointer_capture_delta_x = 0;
	state->pointer_capture_delta_y = 0;
	if (context == state->pointer_capture_end_context) {
		state->pointer_capture_end_context = nullptr;
		state->pointer_capture_end = BackendState::PointerCaptureEnd::None;
	}
	return true;
}

Rml::Context* RmlGui::GetOrCreateContext(const std::string& name)
{
	if (!RmlInitialized()) {
		return nullptr;
	}

	Rml::Context* context = Rml::GetContext(name);
	if (context == nullptr) {
		context = Rml::CreateContext(name, {0, 0});
	} else {
		// can happen if name reused on the same frame
		state->contexts_to_remove.erase(context);
	}

	return context;
}

Rml::Context* RmlGui::GetContext(const std::string& name) {
	if (!RmlInitialized()) {
		return nullptr;
	}

	Rml::Context* context = Rml::GetContext(name);
	if (context != nullptr && !state->contexts_to_remove.contains(context)) {
		return context;
	}
	return nullptr;
}

void RmlGui::MarkContextForRemoval(Rml::Context *context) {
	if (!RmlInitialized() || context == nullptr) {
		return;
	}

	// A native module may call this with a stale raw handle after an immediate
	// reload teardown. Confirm ownership before reading the context name.
	if (std::ranges::find(state->contexts, context) == state->contexts.end()) {
		return;
	}

	// Keep the name while the context is known to be alive. The queue can be
	// drained after RmlUi has destroyed the context, so it must never read the
	// name back through the queued pointer.
	state->contexts_to_remove.insert_or_assign(context, context->GetName());
}

static void RemoveContextImmediatelyByName(const Rml::String& name, Rml::Context* expectedContext)
{
	if (!RmlInitialized()) {
		return;
	}

	Rml::Context* context = Rml::GetContext(name);
	if (context == nullptr || (expectedContext != nullptr && context != expectedContext)) {
		return;
	}

	RmlGui::ClearDebugContext(context);
	Rml::RemoveContext(name);
}

void RmlGui::RemoveContextImmediately(Rml::Context* context)
{
	if (!RmlInitialized() || context == nullptr) {
		return;
	}

	if (std::ranges::find(state->contexts, context) == state->contexts.end()) {
		state->contexts_to_remove.erase(context);
		return;
	}

	state->contexts_to_remove.erase(context);
	const Rml::String name = context->GetName();
	RemoveContextImmediatelyByName(name, context);
}

void RmlGui::Update()
{
	ZoneScopedN("RmlGui Update");
	if (!RmlInitialized()) {
		return;
	}
	if (IsInterfaceHidden())
		state->inputReceiver.setActive(false);

	ForActiveContexts([](Rml::Context* context) {
		context->Update();
		return false;
	});

	// move clicked context to top
	if (state->clicked_context) {
		// debug context is always to be at index 0 so it renders on top
		auto start = state->contexts.begin() + (state->debug_host_context ? 1 : 0);
		auto context_pos = std::ranges::find(start, state->contexts.end(), state->clicked_context);
		if (context_pos != start && context_pos != state->contexts.end()) {
			std::ranges::rotate(start, context_pos, context_pos + 1);
		}
		state->clicked_context = nullptr;
	}

	if unlikely(!state->contexts_to_remove.empty()) {
		auto contexts_to_remove = std::move(state->contexts_to_remove);
		state->contexts_to_remove.clear();
		for (const auto& [context, name] : contexts_to_remove) {
			RemoveContextImmediatelyByName(name, context);
		}
	}

	// Clear deferred element deletions - safe point outside event processing
	state->pending_deletes.clear();
}

void RmlGui::AwaitFrame()
{
	if (!RmlInitialized())
		return;
	state->frame_awaited = true;
	state->asked_for.clear();
}

bool RmlGui::DrawWithFrame(const Rml::Context* context)
{
	if (!RmlInitialized() || !state->frame_awaited || IsInterfaceHidden() || !IsContextActive(context))
		return false;
	if (std::ranges::find(state->contexts, context) == state->contexts.end())
		return false;
#ifndef HEADLESS
	// Into a texture of the module's own: not what RenderFrame draws.
	if (FBO::GetCurrentBoundFBO() != 0)
		return false;
#endif
	if (std::ranges::find(state->asked_for, context) == state->asked_for.end())
		state->asked_for.push_back(context);
	return true;
}

void RmlGui::RenderFrame()
{
	ZoneScopedN("RmlGui Draw");
	if (!RmlInitialized())
		return;
	state->frame_awaited = false;
	if (IsInterfaceHidden())
		return;

#ifndef HEADLESS
	if (state->contexts.empty())
		return;

	// `SPRING_RML_GPU_TIME=1`: the GPU's time for the interface's draw, its mean over 120
	// drawn frames logged (a diagnostic; read two frames late, so nothing waits).
	static const bool timed = [] {
		const char* value = std::getenv("SPRING_RML_GPU_TIME");
		return value != nullptr && value[0] == '1';
	}();
	static GLuint queries[3] = {0, 0, 0};
	static unsigned frame = 0;
	static double sumMs = 0.0;
	const bool measured = timed && GL::activeQueries.Begin(GL_TIME_ELAPSED);
	if (measured) {
		if (queries[0] == 0)
			glGenQueries(3, queries);
		glBeginQuery(GL_TIME_ELAPSED, queries[frame % 3]);
	}
	// For game shaders that follow the pointer, wherever its events went: where the engine has it, as
	// the contexts' input does.
	if (mouse != nullptr)
		state->render_interface.SetPointer(mouse->lastx, mouse->lasty);
	RmlGui::BeginFrame();
	// render back-to-front so that index 0 is atop index 1 and so on
	bool drawn = false;
	bool twice = false;
	for (size_t i = state->contexts.size(); i-- > 0; ) {
		if (i < state->contexts.size() && IsContextActive(state->contexts[i])) {
			const bool asked = std::ranges::find(state->asked_for, state->contexts[i]) != state->asked_for.end();
			// What a module asked for as well is laid over the screen differently: a layer of its own.
			if (drawn && asked != twice) {
				RmlGui::PresentFrame();
				RmlGui::BeginFrame();
			}
			drawn = true;
			twice = asked;
			if (twice)
				state->render_interface.LayTwice();
			ScopedContextOwner ownerScope(state->contexts[i]);
			state->contexts[i]->Render();
		}
	}
	RmlGui::PresentFrame();
	if (measured) {
		glEndQuery(GL_TIME_ELAPSED);
		GL::activeQueries.End(GL_TIME_ELAPSED);
		if (++frame > 2) {
			GLuint64 ns = 0;
			glGetQueryObjectui64v(queries[frame % 3], GL_QUERY_RESULT, &ns);
			sumMs += ns * 1e-6;
			if (frame % 120 == 0) {
				LOG("[rml-gpu] interface draw %.3f ms a frame on the GPU (mean of 120), its layer over %.1f%% of the screen in %d rectangles",
					sumMs / 120.0, 100.0 * state->render_interface.LastDamageShare(), state->render_interface.LastDamageRects());
				sumMs = 0.0;
			}
		}
	}
#endif
}

void RmlGui::BeginFrame()
{
	state->render_interface.BeginFrame();
}

void RmlGui::PresentFrame()
{
	state->render_interface.EndFrame();
	RMLUI_FrameMark;
}

/*
  Return true if the event was handled by rmlui
*/
bool RmlGui::ProcessMouseMove(int x, int y, int dx, int dy, int button)
{
	if (!CanProcessInput()) {
		return false;
	}
	if (Rml::Context* context = state->pointer_capture_context) {
		// Captured motion is application data, not an RmlUi drag. In particular,
		// do not send the physical position into RmlUi: it would transiently
		// hover crossed controls and create unrelated tooltips. Pinning here also
		// keeps each delta relative to the original press, like the Lua fields.
		state->pointer_capture_delta_x += dx;
		state->pointer_capture_delta_y += dy;
		if (mouse != nullptr)
			mouse->WarpMouse(state->pointer_capture_x, state->pointer_capture_y);
		state->inputReceiver.setActive(true);
		return true;
	}
	const bool result = state->pointer.Move({x, y}, RmlSDLRecoil::GetKeyModifierState());
	state->inputReceiver.setActive(result);
	return result;
}

/*
  Return true if the event was handled by rmlui
*/
bool RmlGui::ProcessMousePress(int x, int y, int button)
{
	if (!CanProcessInput()) {
		return false;
	}
	// A new button press means a prior captured gesture was interrupted (for
	// example after alt-tab or by a right click). End it before delivering the
	// new gesture so its application cannot remain in a dragging state.
	CancelPointerCapture();

	Rml::Context* taken = state->pointer.Press({x, y}, RmlSDLRecoil::ConvertMouseButton(button), RmlSDLRecoil::GetKeyModifierState());
	const bool result = taken != nullptr;
	if (result && state->debug_host_context && state->debug_host_context != taken)
		state->clicked_context = taken;
	state->inputReceiver.setActive(result);
	return result;
}

/*
  Return true if the event was handled by rmlui
*/
bool RmlGui::ProcessPointerCaptureRelease(int x, int y, int button)
{
	if (!CanProcessInput()) {
		return false;
	}
	Rml::Context* context = state->pointer_capture_context;
	if (context == nullptr) {
		return false;
	}
	if (button != SDL_BUTTON_LEFT)
		return false;
	ScopedContextOwner ownerScope(context);
	state->pointer_capture_context = nullptr;
	state->pointer_capture_end_context = context;
	state->pointer_capture_end = BackendState::PointerCaptureEnd::Released;
	const bool result = RmlGui::PointerDispatch::LetGoAt(context, state->pointer_capture_point,
		RmlSDLRecoil::ConvertMouseButton(button), RmlSDLRecoil::GetKeyModifierState());
	state->inputReceiver.setActive(result);
	// Pointer capture, not RmlUi's event return value, determines ownership.
	return true;
}

bool RmlGui::ProcessMouseRelease(int x, int y, int button)
{
	if (!CanProcessInput()) {
		return false;
	}
	if (ProcessPointerCaptureRelease(x, y, button)) {
		return true;
	}
	const bool result = state->pointer.Release({x, y}, RmlSDLRecoil::ConvertMouseButton(button), RmlSDLRecoil::GetKeyModifierState());
	state->inputReceiver.setActive(result);
	return result;
}

/*
  Return true if the event was handled by rmlui
*/
bool RmlGui::ProcessMouseWheel(float delta)
{
	if (!CanProcessInput()) {
		return false;
	}
	const bool result = state->pointer.Wheel(-delta, RmlSDLRecoil::GetKeyModifierState());
	state->inputReceiver.setActive(result);
	return result;
}

/*
  Return true if the event was handled by rmlui
*/
bool RmlGui::ProcessKeyPressed(int keyCode, int scanCode, bool isRepeat)
{
	if (!CanProcessInput()) {
		return false;
	}
	bool result = false;
	ForActiveContexts([&](Rml::Context* context) {
		auto kc = RmlSDLRecoil::ConvertKey(keyCode);
		result |= !RmlSDLRecoil::EventKeyDown(context, kc);
		return result;
	});
	return result;
}

bool RmlGui::ProcessKeyReleased(int keyCode, int scanCode)
{
	if (!CanProcessInput()) {
		return false;
	}
	bool result = false;
	ForActiveContexts([&](Rml::Context* context) {
		result |= !RmlSDLRecoil::EventKeyUp(context, RmlSDLRecoil::ConvertKey(keyCode));
		return result;
	});
	return result;
}

bool RmlGui::ProcessTextInput(const std::string& text)
{
	if (!CanProcessInput()) {
		return false;
	}
	bool result = false;
	ForActiveContexts([&](Rml::Context* context) {
		result |= !RmlSDLRecoil::EventTextInput(context, text);
		return result;
	});
	return result;
}

bool processContextEvent(Rml::Context* context, const SDL_Event& event)
{
	switch (event.type) {
		case SDL_MOUSEMOTION:
		case SDL_MOUSEBUTTONDOWN:
		case SDL_MOUSEBUTTONUP:
		case SDL_MOUSEWHEEL:
		case SDL_KEYDOWN:
		case SDL_KEYUP:
		case SDL_TEXTINPUT:
			return true;  // handled elsewhere

		case SDL_WINDOWEVENT: {
			// Window bookkeeping is performed once by ProcessEvent before it
			// filters inactive contexts.
		} break;

		default:
			break;
	}

	return RmlSDLRecoil::InputEventHandler(context, event);
}

bool RmlGui::ProcessEvent(const SDL_Event& event)
{
	if (!RmlInitialized() || state->input_suspended) {
		return false;
	}
	if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
		CancelPointerCapture();
		// their releases may come to another window
		ForgetPresses();
	}
	if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) {
		SetWindowSize(event.window.data1, event.window.data2);
	}

	bool result = false;
	ForActiveContexts([&](Rml::Context* context) {
		result |= !processContextEvent(context, event);
		return result;
	});
	return result;
}

lua_State* RmlGui::GetLuaState()
{
    if (!RmlInitialized())
    {
        return nullptr;
    }

    return state->ls;
}
