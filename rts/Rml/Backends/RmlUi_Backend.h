/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

/*
 * This source file is derived from the source code of RmlUi, the HTML/CSS Interface Middleware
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

#ifndef RMLUI_BACKENDS_BACKEND_H
#define RMLUI_BACKENDS_BACKEND_H

#include "Rml/Rml_MathTypes_Conversions.h"
#include <RmlUi/Core.h>
#include <SDL.h>

#include "Game/UI/InputReceiver.h"
#include "lib/sol2/sol.hpp"

namespace RmlGui
{
	bool Initialize();
	bool InitializeLua(lua_State* lua_state);
	bool RemoveLua();
	bool IsInitialized();

	void Shutdown();
	void Reload();
	// A font face for RmlUi text, drawn from distance fields when `distance_field` unless the player's
	// RmlDistanceFieldText chose one way for every face (FontEngineSelect).
	bool LoadFontFace(const std::string& file_path, bool fallback, Rml::Style::FontWeight weight, int face_index, bool distance_field);
	/// A match ended: frees what RmlUi read from the game's files, and from the menu's when none of
	/// its contexts stays, and its geometry, textures and font resources.
	void ReleaseMatchCaches();
	void SetMenuActive(bool active);
	/// SetMenuActive for a game that loads behind the menu, which stays in front: the documents keep
	/// the presses and drags they have.
	void SetMenuPhase(bool active);
	/// Ends every press and drag of the documents that take input over no element (no click, no
	/// drop), and a pointer capture: the pointer passes to a match while the menu's contexts are
	/// still the active ones.
	void EndPointerGestures();
	/// While a game started behind the menu loads (single-threaded, from the loading screen's
	/// start to its end, and for each menu frame of the pregame), the menu's documents are the
	/// ones RmlUi updates, draws and gives input to, without switching the phase the loading
	/// game's own contexts and assets belong to (SetMenuActive).
	void SetMenuOverLoadingGame(bool over);
	bool IsMenuActive();
	bool IsMenuOverLoadingGame();
	/// No window event reaches any document while a loading thread runs (CLoadScreen): the thread
	/// makes the game's contexts and switches the phase. Pointer, keys and text stop before they
	/// come here (the active controller, CMouseHandler). Called while there is no such thread.
	void SetInputSuspended(bool suspended);
	void SetCurrentContextOwner(void* owner, bool menuPhase);
	void* GetCurrentContextOwner();
	bool IsCurrentContextMenuPhase();
	void* GetContextOwner(const Rml::Context* context);
	/// The VFS modes RmlUi's files are read in now (VFSFileInterface).
	const char* GetAssetVfsModes();

	Rml::SystemInterface* GetSystemInterface();
	std::vector<std::string> GetDocumentPathRequests(const std::string& document_path);
	bool ClearDocumentPathRequests(const std::string& document_path);
	Rml::RenderInterface* GetRenderInterface();

	bool ProcessEvent(const SDL_Event& event);

	bool ProcessKeyPressed(int keyCode, int scanCode, bool isRepeat);
	bool ProcessKeyReleased(int keyCode, int scanCode);
	bool ProcessTextInput(const std::string& text);
	bool ProcessMouseMove(int x, int y, int dx, int dy, int button);
	bool ProcessMousePress(int x, int y, int button);
	/// End an existing engine-owned pointer capture without dispatching an
	/// ordinary release to every RmlUi context. A capture owns its release even
	/// while another engine mode (such as map drawing) is active.
	bool ProcessPointerCaptureRelease(int x, int y, int button);
	bool ProcessMouseRelease(int x, int y, int button);
	bool ProcessMouseWheel(float delta);

	void SetDebugContext(Rml::Context* context);
	bool ClearDebugContext(Rml::Context* context);
	bool AddTranslationString(const std::string& key, const std::string& translation);
	bool ClearTranslations();

	bool IsMouseInteractingWith();
	const std::string& GetMouseCursor();
	void SetMouseCursorAlias(std::string from, std::string to);
	CInputReceiver* GetInputReceiver();
	lua_State* GetLuaState();

	void Update();
	void RenderFrame();
	// From here until RenderFrame, a module that draws a context itself (DrawWithFrame) draws one
	// this drawn frame's RenderFrame draws anyway.
	void AwaitFrame();
	// A module asks for `context` to be drawn now. True when RenderFrame is about to draw it: it then
	// draws the context once and lays it over the screen as if it had been drawn both times, so the
	// caller has nothing left to do. False when no such frame is coming, as with the interface hidden.
	bool DrawWithFrame(const Rml::Context* context);

	void OnContextCreate(Rml::Context* context);
	void OnContextDestroy(Rml::Context* context);
	void RegisterNativeContext(Rml::Context* context);
	bool IsMenuContext(const Rml::Context* context);
	// Contexts are independent UI planes. Hosts use this to explicitly promote
	// transient UI (tooltips, drag overlays, etc.) above other contexts.
	bool PullContextToFront(Rml::Context* context);
	// Captures relative mouse motion for a context. The physical pointer is
	// returned to the supplied anchor after every motion; callers consume the
	// accumulated delta explicitly, rather than making RmlUi synthesize a drag.
	bool SetPointerCapture(Rml::Context* context, int anchor_x, int anchor_y, bool active);
	bool TakePointerCaptureDelta(Rml::Context* context, int& delta_x, int& delta_y, int& status);
	
	Rml::Context* GetOrCreateContext(const std::string& name);
	Rml::Context* GetContext(const std::string& name);
	void MarkContextForRemoval(Rml::Context* context);
	// Remove a context immediately. Used by native-module teardown after the
	// module has stopped receiving events, before another module can reuse its
	// context name.
	void RemoveContextImmediately(Rml::Context* context);

	void BeginFrame();
	void PresentFrame();

}  // namespace RmlGui

#endif
