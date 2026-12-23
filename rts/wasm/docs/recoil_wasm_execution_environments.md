# Recoil Wasm Execution Environments

## Purpose

Define the Spring role of each Wasm instance.

This is separate from sandboxing. A Wasm module can have powerful Spring simulation APIs while still having no filesystem/network/process access.

## In-game environments

The initial model follows the existing Lua roles.

| Wasm environment | Synced | Baseline |
| --- | --- | --- |
| Rules synced | Yes | LuaRules synced half |
| Rules unsynced | No | LuaRules unsynced half |
| Gaia synced | Yes | LuaGaia synced half |
| Gaia unsynced | No | LuaGaia unsynced half |
| UI | No | LuaUI, with local-player visibility semantics |

The first implementation stage covered the four Rules/Gaia environments.
Phase 8 then enables the UI environment with its role-specific restricted-read
and LOS semantics before the Phase 9 parity gate.

Out of scope:

- LuaMenu;
- LuaIntro;
- LuaParser/definition parsing.

## Why synced and unsynced are separate instances

Native modules currently combine synced and unsynced behavior in one native binary. Wasm should not copy that state model.

For Wasm:

- synced and unsynced environments use separate stores/memories;
- mutable guest state is not shared between them;
- unsynced local state cannot influence a future synced decision;
- imports/exports are statically shaped for the environment.

Communication between synced and unsynced sides, when needed, should happen through explicit engine-mediated channels with defined deterministic semantics.

This is both simpler and safer for lockstep execution than dynamically checking every call against a mixed synced/unsynced module.

## Spring API availability

Environment determines which Spring interfaces are present.

Examples conceptually:

- synced Rules/Gaia: synced simulation read/control and synced callins;
- unsynced Rules/Gaia: unsynced/local/draw APIs and relevant read APIs;
- UI: widget/UI APIs with LuaUI-equivalent visibility semantics.

The exact matrix should be derived from the existing Lua loaders rather than invented from scratch.

For map-shipped game logic, LuaGaia is the precedent: map content already has a powerful synced gadget role and an unsynced draw role. Wasm should preserve that Spring-level functionality while removing generic host-OS authority.

## LuaUI

LuaUI is the one in-game role whose read semantics differ materially from Rules/Gaia.

Do not implement the UI environment by reusing full-read gadget adapters.

Before enabling it:

1. reuse the engine/Lua visibility helpers for ally/visible/typed distinctions;
2. preserve degraded/fuzzed values where LuaUI/Lua read semantics require them;
3. extend the parity fixture to multiple ally teams and LOS/radar states;
4. pass Lua ↔ Wasm parity for those cases.

The UI world is now runtime-enabled through LuaUI/wasm/manifest.txt.
Its host dispatch uses an owned, visibility-filtered payload and a LuaUI
visibility context; the generated UI parity component exercises the widget
surface. The final scripted runtime result remains a Phase 9 verification
gate, rather than an original-design deferral.

## Module discovery

The engine needs a general Wasm module discovery mechanism rather than the current one-native-module shape.

It must determine:

- which game/map/archive declares a Wasm module;
- module bytes and content hash;
- target execution environment;
- module order;
- lifecycle/reload behavior.

For the first implementation, reuse existing game/map loading conventions where possible:

- Rules-style module from the game side;
- Gaia-style module from the map side.

Later, multiple modules may be declared by several participating archives.

### Manifests a match reads

Each manifest line is `module(name, path, environment, order, version)`; the line, not the
manifest's folder, picks the environment, and `path` is the module's path in the same archive.
At load (`CGame::Load`, before `GamePreload`) the engine reads, each optional:

| Manifest | VFS | For |
|---|---|---|
| `wasm/manifest.txt` | game | A game's modules of any environment (rules, UI, job workers) outside the Lua folders |
| `LuaRules/wasm/manifest.txt` | game | Rules modules, as before |
| `LuaGaia/wasm/manifest.txt` | map | Gaia modules |
| `LuaUI/wasm/manifest.txt` | game | UI modules, as before |

The menu and loading screen keep their own folders (`WasmMenu/`, `WasmIntro/`).

### A game without Lua entry files

A game whose modules do all its work needs no `LuaRules/main.lua`, `LuaRules/draw.lua` or
`LuaUI/main.lua`: without them the engine runs no Lua handle, and Wasm messages between the
synced and unsynced rules go directly (`SendToUnsynced` without `luaRules`). Two things LuaUI
used to be needed for have engine equivalents usable by any game:

- **The engine's command panel.** Modrules `system.allowEngineCommandPanel = false` lays the panel
  out as a custom layout that places no buttons: every command stays usable through actions,
  hotkeys and the API, and nothing is drawn, exactly as a LuaUI `LayoutButtons` returning an empty
  layout did (`CGuiHandler::LayoutIcons`). Default true.
- **Chat commands.** The `GotChatMsg` callin (environment `ui`, `or-true`) receives a typed chat
  command (without its slash) or a bound action the engine did not handle itself, where LuaUI's and
  LuaMenu's `GotChatMsg` receive it (`CGame::ProcessAction`, `CGameInputReceiver`). True marks it handled.
- **The pre-game panel.** Modrules `system.allowEngineGameSetupPanel = false` draws none of the
  engine's pre-game state text ("Waiting for players", "Choose start pos", the countdown), player
  list or ready box, as when a LuaUI `GameSetup` returns true (`GameSetupDrawer::Draw`). Default true.

### Starting when every player is ready

A game that loads more after the engine's loading screen (populating the map in `GamePreload`,
then drawing its first view to warm models, textures and shaders) can hold the start until every
client has finished: the start script's `[GAME] WaitForReady=1` makes a player with a fixed or
before-game start position (`StartPosType` 0, 1, 3) ready only once its client sends ready, and
the server starts the match when every playing player is, as with `StartPosType=2`. A `ui` module
sends it with `system_control().request_start_position(pos, true)`; the position is ignored and
the script's stays. Spectators, AI teams and replays are not waited for; a host can `/forcestart`.
Without the key nothing changes. While players wait, the world is drawn and the `ui` module's
draw callins run, so a game draws its own loading cover over it.

## Multiple modules

Each Wasm module instance is independent.

For synced environments, peers must agree on:

- the exact Wasm module bytes/hash;
- the execution environment;
- deterministic instance order;
- runtime/config version.

Callin fan-out uses that order.

## Module faults

A module that traps, runs past a limit (the host-work budget) or stops itself is faulted: the
engine stops dispatching to it and unloads it. A synced module faulted while the simulation runs
on its own thread (`SimRenderOverlap`) stays loaded but inert until the match ends. Either way the
engine logs `Core Wasm module <name> was deregistered due to fault: <reason>` once.

- `spring:fault/abort(text, length)`, every environment: the module stops at once and the engine
  keeps the text (at most 4 KiB, cut at a UTF-8 character) as the fault's own account; the
  reason reads `<callin>: ... module aborted: <first line>`. `spring-addons`' panic hook passes
  the panic (`panicked at <file>:<line>:<column>:\n<message>`) when built with
  `--cfg spring_fault_abort`; an engine without the import refuses a module that imports it.
- `ModuleFault` callin (rules-unsynced, gaia-unsynced, ui; native modules too): `name`,
  `environment`, `reason`, `message` (the module's account, empty when it gave none) and
  `synced`. Sent once per fault, on the main thread at the next `Update`, to the modules still
  running, with `SimRenderOverlap` on or off.
- `SPRING_EXIT_ON_SYNCED_FAULT=1` (environment variable, for runs nobody watches): after the
  `ModuleFault` callins of a synced fault, the engine logs
  `Ending the run after a synced module fault ...` with the module, its reason and its message,
  and quits with a failing exit code.
- The menu and the intro run outside a match, so no module is left to tell the player:
  - when a menu module (native or Wasm) faults and no other menu is left, the program ends with a
    failing exit code: at once in the menu, after a match when it faulted during one. Once the
    window is gone, a message box names the menu, the module's account and the infolog
    (`SPRING_NO_MESSAGEBOX=1` writes it to stderr instead);
  - a native intro that faults is replaced by the Wasm one. When no intro is left, the engine
    draws a plain notice with the last loading message and the infolog's path in its place, the
    load goes on and the match begins as usual.

## Callin applicability

The canonical callin inventory declares the environments that receive each callin.

This replaces a large amount of ad hoc runtime checking.

Boolean/result callins also need explicit aggregation rules when multiple modules receive the same event. There is no safe universal rule for all callins.

## Native versus Wasm source experience

The Rust application API should remain as similar as practical.

Differences belong mainly in build/configuration:

- native target versus Wasm target;
- selected execution environment;
- module packaging.

The same gameplay code should not need to understand NativeInterface query/result structs or WIT transport mechanics.

Proposal for one Rust SDK with per-environment crates: [Rust SDK: one crate, per-environment surfaces](recoil_rust_sdk_unification.md).
