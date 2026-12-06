# Rust Intro loading screens

`CLoadScreen` loads `WasmIntro/manifest.json` in a standalone environment before the world
finishes loading. A module declares environment `intro` and exports `DrawLoadScreen` and
`LoadProgress`. When one loads, it replaces the default LuaIntro widgets; games with no Intro
module retain LuaIntro. The engine owns the draw loop and destroys Intro at the end of loading.
`DrawLoadScreen` receives the normal screen matrices, lighting and GL state, with that state
restored after dispatch. A Rust loader does not depend on Lua widgets setting it up first.

The standalone native interface includes `GameApi`. The generated availability matrix exposes
`Game.get_mod_option` to Intro, matching LuaIntro's single-option reader. The native option
readers require the received `gameSetup`, rather than the later game-world objects. This lets a
Rust loading screen choose its briefing from the current start script on a host or a client.

Single-threaded loading (`LoadingMT=0`, the default) draws the screen on the loading thread, at
each load message and, through `System/LoadingPump.h`, inside long steps: the model preload drain,
the geometry upload, Wasm compilation (on a helper thread while the loading thread draws) and a
module's own work that calls `UnsyncedCtrl.ShowLoadProgress`. Those draws come at most every 20 ms,
the multi-threaded loader's 50 Hz; they skip vsync and read the window's events, so the window
stays responsive. A progress line replaces the last message without logging it and reaches
`LoadProgress` like one; counts end in `done/total` (`Loading models 12/40`). At the end the
engine logs the longest stretch without a draw and what the pumped draws cost.

Multi-threaded loading (`LoadingMT=1`) draws on the main thread while `CGame::Load` runs on its
own. Both share one GL context, which a thread has only while it holds `CLoadLock`. A Wasm
module's initialization (`spring:module/initialize`, which may make shaders and textures) runs
under that lock, its compilation outside it. Inside a step that holds the lock,
`UnsyncedCtrl.ShowLoadProgress` lets the main thread draw once (`CLoadLock::YieldToDraw`, at most
every 20 ms), as the single-threaded pump does. The main thread waits for its next frame before
taking the lock, not while holding it, and loading draws skip vsync in both modes. At the end the
engine logs how often the loading thread let the screen draw and how long it waited.

Intro uses the standalone Wasm feature configuration, before the game's modrules are applied.
Standalone Menu and Intro accept fixed-width SIMD Rust builds; relaxed SIMD stays off.
Generic profiling timer imports are not available in the current Core
standalone surface; animation can follow draws (about 50 a second in either loading mode) while
progress follows `LoadProgress` messages.

Verification: regenerate and run `python3 rts/wasm/verify_codegen.py`, build `engine-legacy`,
then exercise a real game archive with a Rust Intro. Ship Game's `tools/intro_test.py` captures
the loading screen, checks current mode options and monotonic milestones, and waits for the HUD
after Intro shuts down. The dated game report holds its selected screenshots and provenance.

Implementation assistance: OpenAI Codex authored these Intro changes and the matching game
loader. Automated engine checks do not imply human visual acceptance.


## Backend choice

A game can declare `nativeSyncedModule` and `nativeUnsyncedModules` in modinfo. The values are content-relative library stems. The engine adds its platform's library prefix and extension and checks each library's exported environment. The unsynced list covers rules-unsynced and UI. A game using the existing `nativeModule` field keeps its existing loader behavior.

The host's `syncedmodulebackend` mod option selects the synced rules before admission. Demos retain this option in their match script. The local `UnsyncedModuleBackend` config selects rules-unsynced, UI and Intro. The standalone menu keeps its own backend for the life of the menu controller. Wasm manifests supply local scopes without a usable native provider. The scoped native modules initialize, receive callbacks and shut down on the main thread, after the background loader completes the world and interface setup.

An in-match native reload replaces each local module only after its candidate initializes. Synced modules stay loaded for the match. After a native in-game fault the engine stops advancing the simulation and shuts down native callbacks and unit-script work. A native Intro fault can switch to the Wasm Intro while loading continues.

On glibc, a library with registered thread-local destructors can remain mapped after close. A native module may export `NativeModuleImageReusable` if the same image can initialize again after shutdown. Its initialization and shutdown must reset match data, including any state outside the module instance, and must join work that uses the previous state. The loader can reuse one image for identical archive bytes when the marker is present.
