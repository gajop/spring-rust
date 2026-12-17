/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmCoreBindings.h"

#include <string_view>

namespace recoil::wasm::core {

#if defined(RECOIL_WASMTIME_AVAILABLE)
namespace {

bool CanImportOnRenderThread(std::string_view module, std::string_view name)
{
	// Render resources, snapshot-backed queries, and immutable definitions.
	// For mixed interfaces, explicitly admit the calls with safe draw paths.
	if (module == "spring:gfx")
		return name != "instance-data-from-unit-defs-vbo" && name != "instance-data-from-feature-defs-vbo" &&
			name != "add-unit-defs-to-submission-vao" && name != "add-feature-defs-to-submission-vao";
	if (module == "spring:columns")
		// units-changed: a module that is not synced (as one drawing is) never reaches the log,
		// it is told the history is lost (WasmCoreColumnsCore.cpp UnitsChanged)
		return name == "get-units" || name == "get-units-rules-param" || name == "read-units" ||
			name == "units-changed";
	if (module == "spring:fault")
		return true;
	if (module == "spring:config")
		return name != "set-log-section-filter-level";
	if (module == "spring:camera")
		return name.starts_with("get-") || name == "world-to-screen-coords" || name == "trace-screen-ray" ||
			name == "set-camera-state" || name == "set-camera-target";
	if (module == "spring:desync")
		return name == "get-timer" || name == "get-timer-micros" ||
			name == "try-get-timer" || name == "try-get-timer-micros" || name == "diff-timers";
	if (module == "spring:display")
		return name != "set-team-color";
	if (module == "spring:icons")
		return name == "add-unit-icon" || name == "free-unit-icon" || name == "get-icon-data";
	if (module == "spring:game")
		return name == "get-game-frame" || name == "get-game-map-info" ||
			name == "is-cheating-enabled" || name == "get-map-option" || name == "get-mod-option" ||
			name == "get-mod-options" || name == "get-global-los" || name == "get-gaia-team-id" ||
			name == "get-game-seconds" || name == "is-game-over";
	if (module == "spring:messages")
		return name == "log" || name == "echo" || name == "send-lua-rules-msg" || name == "send-commands" ||
			name == "get-console-buffer" || name == "is-user-writing";
	if (module == "spring:player")
		return name == "get-spectating-state" || name.starts_with("get-local-") ||
			name == "get-player-roster" || name == "get-player-statistics";
	if (module == "spring:profiling")
		return name == "get-timer" || name == "get-timer-micros" || name == "diff-timers" ||
			name == "get-frame-timer" || name == "get-draw-seconds" || name == "get-vid-mem-usage" ||
			name == "get-profiler-record-names" || name == "get-profiler-time-record" ||
			name == "get-render-profile-frame" || name == "set-render-profile-enabled";
	if (module == "spring:selection")
		return name == "get-selected-units" || name == "get-group-units" || name == "select-unit" ||
			name == "select-unit-array" || name == "set-unit-group";
	if (module == "spring:system-control")
		return name == "is-replay" || name == "get-menu-name" || name == "get-game-state" || name == "quit" ||
			name == "reload" || name == "get-replay-recording-file-path" || name == "request-start-position";
	if (module == "spring:teams")
		return name == "are-teams-allied" || name == "get-ally-team-list" || name == "get-player-list" ||
			name == "get-player-info" || name == "get-team-info" || name == "get-team-list" ||
			name == "get-team-ally-team-id" || name == "get-team-lua-ai";
	if (module == "spring:tracing")
		return name == "trace-ray-units" || name == "trace-ray-between-positions";
	if (module == "spring:terrain")
		return name == "get-ground-height" || name == "get-ground-heights" ||
			name == "get-ground-normal" || name == "get-height-map-size";
	if (module == "spring:unit-rendering")
		return name.starts_with("get-") || name.starts_with("is-") ||
			name == "set-unit-no-draw" || name == "set-unit-engine-draw-mask" || name == "set-unit-lua-draw";
	if (module == "spring:unsynced-read")
		return name == "get-game-seconds-interpolated" || name.starts_with("get-visible-") ||
			name == "is-unit-visible" || name == "is-unit-in-view" || name == "is-unit-icon" ||
			name == "is-unit-allied";
	if (module == "spring:units-info")
		return name == "get-unit-def-id" || name == "get-unit-team" ||
			name == "get-unit-position" || name == "get-unit-velocity" ||
			name == "get-unit-radius" || name == "get-unit-is-dead" ||
			name == "get-unit-health" || name == "get-unit-vectors" || name == "get-unit-position-columns" ||
			name == "get-unit-ally-team" || name == "get-unit-collision-volume-data" ||
			name == "get-unit-shield-state" || name == "get-unit-sensor-radius" || name == "get-unit-neutral" || name == "get-unit-states";
	if (module == "spring:units-pieces")
		return name == "get-unit-piece-map" || name == "get-unit-piece-position" ||
			name == "get-unit-piece-pos-dir" || name == "get-unit-piece-matrix" ||
			name == "get-feature-piece-map" || name == "get-feature-piece-matrix";
	if (module == "spring:units-query")
		return name == "get-all-units" || name == "get-render-units" ||
			name == "get-units-in-sphere" || name == "get-units-in-cylinder" || name == "get-team-units" || name == "valid-unit-id";
	if (module == "spring:units-weapons")
		return name == "get-unit-weapon-target" || name == "get-unit-weapon-vectors" ||
			name == "get-unit-weapon-count";
	if (module == "spring:units-commands")
		return name == "get-command-queue" || name == "get-unit-command-count" || name == "get-unit-current-command" ||
			name == "give-order" || name == "give-order-to-unit-array" || name == "give-order-to-unit-map";
	if (module == "spring:input")
		return name == "get-active-command" || name == "get-key-state" || name == "get-mod-key-state" ||
			name == "get-mouse-state" || name == "get-mouse-cursor" || name == "is-above-mini-map";
	if (module == "spring:unsynced-ctrl")
		return name == "set-auto-show-metal" || name == "load-cmd-colors-config" || name == "set-unit-def-icon" ||
			name == "set-feature-fade" || name == "set-projectile-lua-draw" || name == "set-unit-no-draw" ||
			name == "set-feature-no-draw" || name == "preload-unit-def-model" || name == "preload-feature-def-model" ||
			name == "upload-queued-models" || name == "set-active-command" || name == "set-draw-ground" ||
			name == "set-draw-sky" || name == "set-draw-water" || name == "set-atmosphere" ||
			name == "set-map-rendering-params" || name == "set-sky-box-texture" || name == "set-sun-direction" ||
			name == "set-sun-lighting" || name == "set-water-params" || name == "set-window-geometry" ||
			name == "set-video-capturing-mode" || name == "set-video-capturing-time-offset" ||
			name == "show-load-progress" || name == "stop-tracking-units" || name == "warp-mouse" ||
			// The mouse handler picks, swaps and draws cursors on the render thread.
			name == "set-mouse-cursor" || name == "assign-mouse-cursor" || name == "replace-mouse-cursor";
	if (module == "spring:utils")
		return name == "get-unit-def-dimensions" || name == "get-feature-def-dimensions" ||
			name == "test-build-order" || name == "pos2-build-pos";
	if (module == "spring:rules-params")
		return name.starts_with("get-");
	if (module == "spring:unit-defs")
		return name == "get-unit-def-name" || name == "get-unit-def-id-by-name" ||
			name == "get-unit-def-by-id" || name == "get-unit-def-custom-param" ||
			name == "get-unit-def-param-float" || name == "get-unit-def-costs" ||
			name == "get-unit-def-health" || name == "get-unit-def-human-name" || name == "get-unit-def-count" ||
			name == "get-unit-def-i-ds" || name == "get-unit-def-param-string";
	if (module == "spring:vfs")
		return name == "file-exists" || name == "get-file-size" || name == "get-file-absolute-path" ||
			name == "load-file" || name == "load-file-range" || name == "read-file-as-string" ||
			name == "set-map-square-texture" || name == "create-dir" ||
			// a LuaParser of its own (no world state, as on the loading threads) and thread-local output
			name == "read-lua-table";
	// These queries read loaded definitions and use thread-local output buffers.
	if (module == "spring:feature-defs" || module == "spring:weapon-defs")
		return true;

	return module == "spring:rml-ui" || module == "spring:platform" ||
		module == "spring:features" || module == "spring:projectiles" ||
		module == "spring:los" || module == "spring:object-rendering" ||
		module == "spring:encoding" || module == "spring:math-extra";
}

struct RenderThreadImport {
	HostState* host;
	wasmtime_func_unchecked_callback_t callback;
	std::string error;

	static wasm_trap_t* Call(void* environment, wasmtime_caller_t* caller,
		wasmtime_val_raw_t* slots, std::size_t count)
	{
		const auto& import = *static_cast<const RenderThreadImport*>(environment);
		if (SimRenderBridge::IsRenderThread())
			return wasmtime_trap_new(import.error.data(), import.error.size());
		return import.callback(import.host, caller, slots, count);
	}

	static void Delete(void* environment)
	{
		delete static_cast<RenderThreadImport*>(environment);
	}
};

} // namespace

wasmtime_error_t* DefineCoreImport(wasmtime_linker_t* linker,
	const char* moduleName, std::size_t moduleLength, const char* name, std::size_t nameLength,
	const wasm_functype_t* type, wasmtime_func_unchecked_callback_t callback, HostState* state)
{
	const std::string_view module(moduleName, moduleLength);
	const std::string_view function(name, nameLength);
	if (!state->restrictRenderAccess || CanImportOnRenderThread(module, function)) {
		return wasmtime_linker_define_func_unchecked(linker, moduleName, moduleLength,
			name, nameLength, type, callback, state, nullptr);
	}

	auto* import = new RenderThreadImport{state, callback,
		"SimRenderOverlap refused " + std::string(module) + "/" + std::string(function) +
			" on the render thread"};
	return wasmtime_linker_define_func_unchecked(linker, moduleName, moduleLength,
		name, nameLength, type, RenderThreadImport::Call, import, RenderThreadImport::Delete);
}

#endif

} // namespace recoil::wasm::core
