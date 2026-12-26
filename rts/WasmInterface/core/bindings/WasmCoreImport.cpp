/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmCoreBindings.h"

#include "NativeInterface/ApiCallRecord.h"

#include <string_view>

namespace recoil::wasm::core {

#if defined(RECOIL_WASMTIME_AVAILABLE)

bool CanImportOnRenderThread(std::string_view module, std::string_view name)
{
	// Render resources, snapshot-backed queries, and immutable definitions.
	// For mixed interfaces, explicitly admit the calls with safe draw paths.
	// The definitions' instance calls answer "not available" themselves while the simulation
	// overlaps: the simulation may load a definition's model then (Gfx.cpp).
	if (module == "spring:gfx")
		return true;
	if (module == "spring:columns")
		// units-changed: a module that is not synced (as one drawing is) never reaches the log,
		// it is told the history is lost (WasmCoreColumnsCore.cpp UnitsChanged)
		return name == "get-units" || name == "get-units-rules-param" || name == "read-units" ||
			name == "units-changed" || name == "read-projectiles" || name == "read-features";
	if (module == "spring:fault")
		return true;
	// A module that is not synced (as one drawing is) has a job queue of its own: submitted, sealed
	// and delivered on this thread, at its Update (WasmCoreHost.cpp SubmitJob, RunJobBatch). Its
	// workers run in the thread pool, which drawing already uses beside the simulation.
	if (module == "spring:jobs")
		return true;
	// Loading's phase and counts have a lock or are atomic (LoadingState.cpp), and the boot scene is
	// drawn by this thread. A match whose loading ran out of time starts with some of it left, so
	// drawing asks where loading stands beside the simulation.
	if (module == "spring:loading")
		return true;
	// They only check that the module's memory holds what it passes.
	if (module == "spring:benchmark")
		return true;
	// set-log-section-filter-level: the log filter has a lock of its own (DefaultFilter.cpp).
	if (module == "spring:config")
		return true;
	if (module == "spring:camera")
		return name.starts_with("get-") || name == "world-to-screen-coords" || name == "trace-screen-ray" ||
			name == "set-camera-state" || name == "set-camera-target";
	if (module == "spring:desync")
		return name == "get-timer" || name == "get-timer-micros" ||
			name == "try-get-timer" || name == "try-get-timer-micros" || name == "diff-timers";
	// set-team-color answers "not available" itself while the simulation overlaps.
	if (module == "spring:display")
		return true;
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
		return name == "get-spectating-state" || name == "get-spectating-full-view" || name.starts_with("get-local-") ||
			name == "get-player-roster" || name == "get-player-statistics";
	if (module == "spring:profiling")
		return name == "get-timer" || name == "get-timer-micros" || name == "diff-timers" ||
			name == "get-frame-timer" || name == "get-draw-seconds" || name == "get-vid-mem-usage" ||
			name == "get-profiler-record-names" || name == "get-profiler-time-record" ||
			name == "get-profiler-record-calls" ||
			name == "get-render-profile-frame" || name == "set-render-profile-enabled";
	if (module == "spring:selection")
		return name == "get-selected-units" || name == "get-group-units" || name == "select-unit" ||
			name == "select-unit-array" || name == "set-unit-group";
	// restart is reload's path; start answers "not available" itself where it would end the
	// overlapping game's server. drop-current-callin marks the calling module's own plan; this
	// thread rebuilds its subscriber lists once no callin runs on it (WasmCoreHost::DropCallin).
	// get-start-script: the setup text does not change once the game is set up.
	// answer-weapon-targets: the target search's lists belong to the thread that runs the callin
	// (weapon_targets::current); on this thread there are none, and it answers "not answered".
	// get-replay-length: under the server's own lock.
	if (module == "spring:system-control")
		return name == "is-replay" || name == "get-start-script" || name == "get-menu-name" || name == "get-game-state" || name == "quit" ||
			name == "reload" || name == "get-replay-length" || name == "get-replay-recording-file-path" || name == "request-start-position" ||
			name == "restart" || name == "start" || name == "get-game-name" || name == "get-replay-file-path" ||
			name == "drop-current-callin" || name == "answer-weapon-targets";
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
			name == "is-unit-allied" || name == "get-clipboard";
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
	// Key bindings, key names and the keyboard state are the main thread's, where drawing is.
	if (module == "spring:input")
		return name == "get-active-command" || name == "get-key-state" || name == "get-mod-key-state" ||
			name == "get-mouse-state" || name == "get-mouse-cursor" || name == "is-above-mini-map" ||
			name == "get-action-hot-keys" || name == "get-invert-queue-key" || name == "get-key-bindings" ||
			name == "get-key-code" || name == "get-key-from-scan-symbol" || name == "get-key-symbol" ||
			name == "get-pressed-keys" || name == "get-pressed-scans" || name == "get-scan-symbol";
	// Emulated input takes the path the window's input takes on this thread.
	if (module == "spring:debug-input")
		return true;
	// The sound system locks its own state (soundMutex); the simulation plays sounds through it too.
	if (module == "spring:sound")
		return name == "play-sound-file" || name == "load-sound-def" || name == "play-sound-stream" ||
			name == "stop-sound-stream" || name == "pause-sound-stream" || name == "set-sound-stream-volume" ||
			name == "get-sound-stream-time" || name == "get-sound-stream-play-time" || name == "get-sound-effect-params" || name == "set-sound-effect-params" ||
			name == "play-sound-loop" || name == "set-sound-loop" || name == "stop-sound-loop" ||
			name == "fade-to-sound-stream";
	if (module == "spring:unsynced-ctrl")
		return name == "set-auto-show-metal" || name == "load-cmd-colors-config" || name == "set-unit-def-icon" ||
			name == "set-feature-fade" || name == "set-feature-min-pixels" || name == "set-projectile-lua-draw" || name == "set-unit-no-draw" ||
			name == "set-feature-no-draw" || name == "set-feature-always-update-matrix" ||
			name == "set-unit-engine-draw-mask" || name == "set-feature-engine-draw-mask" ||
			name == "preload-unit-def-model" || name == "preload-feature-def-model" ||
			name == "upload-queued-models" || name == "set-active-command" || name == "set-draw-ground" ||
			name == "set-draw-sky" || name == "set-draw-water" || name == "set-atmosphere" ||
			name == "set-map-rendering-params" || name == "set-sky-box-texture" || name == "set-sun-direction" ||
			name == "set-sun-lighting" || name == "set-water-params" || name == "set-window-geometry" ||
			name == "set-video-capturing-mode" || name == "set-video-capturing-time-offset" ||
			name == "show-load-progress" || name == "stop-tracking-units" || name == "warp-mouse" ||
			// The mouse handler picks, swaps and draws cursors on the render thread.
			name == "set-mouse-cursor" || name == "assign-mouse-cursor" || name == "replace-mouse-cursor" ||
			// SDL's text input, clipboard and window are the main thread's
			name == "sdl-set-text-input-rect" || name == "sdl-start-text-input" || name == "sdl-stop-text-input" ||
			name == "set-clipboard" || name == "set-wm-caption" || name == "set-wm-icon";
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
	// The VFS and the archive scanner lock their own state (vfsMutex, scannerMutex); game data,
	// outputs and downloads are only ever used by modules that are not synced, on this thread;
	// read-lua-table has a LuaParser of its own (no world state, as on the loading threads).
	if (module == "spring:vfs")
		return name != "get-map-square-texture";
	// These queries read loaded definitions and use thread-local output buffers.
	if (module == "spring:feature-defs" || module == "spring:weapon-defs")
		return true;

	return module == "spring:rml-ui" || module == "spring:platform" ||
		module == "spring:features" || module == "spring:projectiles" ||
		module == "spring:los" || module == "spring:object-rendering" ||
		module == "spring:encoding" || module == "spring:math-extra";
}

namespace {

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

// An import whose calls are recorded (SPRING_API_CALLS), around the one above or the call itself.
struct RecordedImport {
	void* environment;
	wasmtime_func_unchecked_callback_t callback;
	void (*finalizer)(void*);
	api_calls::Call* call;
	// Where the status is in the result: the whole of an i32, the upper half of an i64 (PackU32).
	// The few that return a plain value (a timer) are recorded with what stands there.
	wasm_valkind_t result;

	static wasm_trap_t* Call(void* self, wasmtime_caller_t* caller, wasmtime_val_raw_t* slots, std::size_t count)
	{
		const auto& import = *static_cast<const RecordedImport*>(self);
		api_calls::ImportScope scope(import.call);
		wasm_trap_t* const trap = import.callback(import.environment, caller, slots, count);
		if (trap != nullptr) {
			wasm_message_t message{};
			wasm_trap_message(trap, &message);
			scope.Trapped(std::string(message.data, message.size));
			wasm_byte_vec_delete(&message);
		} else if (import.result == WASM_I32) {
			scope.Answered(slots[0].i32);
		} else if (import.result == WASM_I64) {
			scope.Answered(UnpackStatus(static_cast<std::uint64_t>(slots[0].i64)));
		}
		return trap;
	}

	static void Delete(void* self)
	{
		auto* import = static_cast<RecordedImport*>(self);
		if (import->finalizer != nullptr)
			import->finalizer(import->environment);
		delete import;
	}
};

} // namespace

wasmtime_error_t* DefineCoreImport(wasmtime_linker_t* linker,
	const char* moduleName, std::size_t moduleLength, const char* name, std::size_t nameLength,
	const wasm_functype_t* type, wasmtime_func_unchecked_callback_t callback, HostState* state)
{
	const std::string_view module(moduleName, moduleLength);
	const std::string_view function(name, nameLength);
	const bool refused = state->restrictRenderAccess && !CanImportOnRenderThread(module, function);
	void* environment = state;
	void (*finalizer)(void*) = nullptr;
	if (refused) {
		environment = new RenderThreadImport{state, callback,
			"SimRenderOverlap refused " + std::string(module) + "/" + std::string(function) +
				" on the render thread"};
		callback = RenderThreadImport::Call;
		finalizer = RenderThreadImport::Delete;
	}
	if (api_calls::OutputPath() != nullptr) {
		const wasm_valtype_vec_t* const results = wasm_functype_results(type);
		environment = new RecordedImport{environment, callback, finalizer,
			api_calls::AddImport(WasmEnvironmentMatrix::Name(state->environment), module, function, refused),
			results->size == 0 ? static_cast<wasm_valkind_t>(WASM_F32) : wasm_valtype_kind(results->data[0])};
		callback = RecordedImport::Call;
		finalizer = RecordedImport::Delete;
	}
	return wasmtime_linker_define_func_unchecked(linker, moduleName, moduleLength,
		name, nameLength, type, callback, environment, finalizer);
}

#endif

} // namespace recoil::wasm::core
