# Menu match return

A Wasm menu (spring-sdk) that stays loaded through two ordinary matches, hidden while each runs,
and changes its documents meanwhile, as a game's menu does. `run.py` builds it, runs the engine with
it as the menu on a private Xvfb display, with the RmlUi transition fixture's small game (it returns
to the menu after ten simulation frames), and checks the log:

| Match | What the menu does | Checked after it |
|---|---|---|
| 1 | keeps its context; at `ActivateGame` its `data-rml` binding gets `<template src="dialog"/>` | the template, the menu's, was inserted when the match's fonts were released (`RmlGui::ReleaseMatchCaches` updates each context in its owner's file domain) |
| 2 | removes its only context at `ActivateGame` and makes it again at `ActivateMenu`; its fonts were loaded once, at its start, the title's as a distance-field face | `font-effect: bevel` parses: the menu's distance-field choice lasts as long as the menu, not its contexts |

No `Failed to find template`, `could not be instanced` or `Error` line may appear, and the engine
must then quit by itself with exit code 0 (the menu logs `done` before it asks to quit).

```sh
python3 test/wasm_api/data/menu_match_return/run.py --output /path/to/new/dir \
    [--engine build-amd64-linux/install/spring]
```

The display's GL is the caller's, as for `menu_gfx_example`: VirtualGL's EGL back end for the GPU.
It needs Cargo with the `wasm32-unknown-unknown` target and Xvfb. The output keeps `result.json`
and the engine's output.
