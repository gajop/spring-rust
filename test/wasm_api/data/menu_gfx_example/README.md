# Menu graphics example

The smallest menu archive that uses the engine's menu graphics; copy it to start a game's menu.
Guide: [`doc/site/content/docs/guides/rendering/rmlui-game-shaders/_index.md`](../../../../doc/site/content/docs/guides/rendering/rmlui-game-shaders/_index.md).

| File | What it shows |
|---|---|
| `WasmMenu/menu.rcss` | a `glsl` decorator (two panels drawn by `shaders/panel.glsl` in their own colours), a `glsl` filter with `barrel` over the whole body (`shaders/screen.glsl`, a curved screen) and over one panel inside it, and effects on distance-field text |
| `WasmMenu/menu.rml` | `<texture flip="y">` that shows the module's render target |
| `src/lib.rs` | a Rust (spring-sdk) menu module: makes a render target the size of its element, draws into it every frame with its own shader, points the `<texture>` at it, loads its font for distance-field text, listens for clicks; the "Live game" button starts the game of `WasmMenu/live.txt`, a start script with `BehindMenu=1`, behind the menu |
| `LuaMenu/main.lua` | the host the engine needs for a menu archive; nothing else |

`run.py` builds the module, starts the engine with the archive as its menu on a private Xvfb
display and checks that both shaders compiled with no errors, that the render target is shown
upright, that the two panels have their own colours, and that a click where the curved picture
shows the corner button, outside its flat layout box, lands on it
(`RmlGui::MapPointerThroughFilters`). It then starts a small game behind the menu (the
archive itself has none, so it writes `WasmMenu/live.txt`) and checks that a second start is
refused while that loads, that the render target made before still draws, that the pointer reaches
the module and never the game, and that no port is opened. It needs Cargo with the
`wasm32-unknown-unknown` target, Xvfb, xdotool and Python Pillow.

```sh
python3 test/wasm_api/data/menu_gfx_example/run.py --output /path/to/new/dir \
    [--engine build-amd64-linux/install/spring]
```

The display's GL is the caller's: on Xvfb alone that is software (llvmpipe). For the GPU, run
it under VirtualGL's EGL back end (`LD_PRELOAD=libdlfaker.so:libvglfaker.so VGL_DISPLAY=egl`).
The output keeps `result.json`, the engine's output and log, and `write/menu-gfx-example.png`.
