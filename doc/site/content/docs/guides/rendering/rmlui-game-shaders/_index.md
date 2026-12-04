+++
title = "Menu and interface graphics with RmlUi"
+++

A game's RmlUi documents (game interface or menu archive, Lua or Wasm) can draw with the game's
own GLSL, show a texture the game renders, use distance-field text and stay in front of a live
game. All of it is engine API: a game needs its archive files, nothing from another game.

A complete menu archive that uses each part is `test/wasm_api/data/menu_gfx_example` in the
engine source (Rust module, RCSS, two shaders, a runner that checks it). Copy it to start.

![The example menu: a curved screen filter over the page, a shader-drawn panel and a render target](example.jpg)

## Shaders in RCSS

```css
#panel { decorator: glsl("ui/shaders/panel.glsl" #1e3a5c #7fd0ff 6 1.5); }
body   { filter: glsl("ui/shaders/crt.glsl" #021a08 0.5 0.035 barrel 0.03 0.04 6dp); }
#glass { backdrop-filter: glsl("ui/shaders/frost.glsl" 0.8 blur 12dp); }
```

| Part | Meaning |
|---|---|
| path | a file in the archives RmlUi reads, from their root (`ui/...` in a game, `<menu folder>/...` in a menu archive) |
| up to 4 colours | `u_colors[0..3]`, in order |
| up to 8 numbers | `u_params[0..7]`, in order |
| `barrel kx ky` | filter only: the shader bends the picture (below) |
| a length (`12dp`) | filter only: a blurred copy of the input as `u_blurred` |

A decorator also reads the element attribute `shader-params="a b c"`, which replaces the numbers
each frame without restyling (a value bar, a hover glow driven by script).

The file holds only the body of a fragment shader. The engine puts `#version 330`, the inputs
below and `#line 1` in front, so compile errors name the file's own lines. Write premultiplied
colour to `finalColor`. Each program compiles once per path and source; the log shows
`[RmlUi] glsl decorator 'path' compiled`, or an error with the path and the GL log. A missing file
is an RmlUi warning naming the path; the element then draws without the decorator or filter.

### Inputs

| Name | Decorator | Filter | Meaning |
|---|---|---|---|
| `RML_DECORATOR` / `RML_FILTER` | defined | defined | for one file used both ways |
| `u_time` | yes | yes | seconds since the interface started |
| `u_size` | yes | yes | the element's size, pixels |
| `u_pointer` | yes | yes | the pointer, pixels from the element's top-left (bent by enclosing barrel filters) |
| `u_dp` | yes | yes | pixels per dp |
| `u_colors[4]`, `u_params[8]` | yes | yes | from the declaration |
| `fragColor` | yes | | `.a` is the element's opacity |
| `rml_local()` | yes | yes | this pixel from the element's top-left |
| `u_texture`, `rml_sample(px)` | | yes | what the element drew (a `backdrop-filter`: what is behind it), read at a screen pixel |
| `u_blurred`, `rml_sample_blurred(px)` | | yes | its blurred copy (needs the blur length) |
| `u_resolution` | | yes | the screen, pixels |
| `u_rect` | | yes | the element's border box: x, y, width, height from the screen's top-left |
| `rml_screen()` | | yes | this pixel from the screen's top-left |
| `rml_uv(px)` | | yes | a screen pixel as texture coordinates |
| `u_barrel`, `rml_barrel(px)` | | yes | the declaration's `barrel`; the pixel to sample |

### Curved pictures and the pointer

A filter that moves its picture around (a CRT bulge) also moves where things appear to be. With
`barrel kx ky` the filter declares that bend: the shader samples at `rml_barrel(rml_screen())`,
and the engine hit-tests clicks and hover at the same bent point and gives shaders inside the
element that pointer. With `c` the point in -1..1 across the border box, the content shown at `c`
comes from `c (1 + k|c|²) / (1 + k)` per axis: edge middles stay put; with `k > 0` the
corners come from outside the box (a bulging screen). Nested barrel filters apply outermost first.
A filter without `barrel` must not move its picture, or clicks miss what is seen.

```glsl
void main() {
	vec2 src = rml_barrel(rml_screen());
	vec4 c = rml_sample(src);
	// ... grade, scanlines ...
	finalColor = c;
}
```

## A texture the game renders

`<texture src="NAME" flip="y"/>` shows a texture by the name `gl.CreateTexture` (Lua) or
`gfx.create_texture` (Wasm) returned. Make it with `fbo = true`, draw into it with
`gl.RenderToTexture` / `gfx.render_to_texture` before the document draws (`DrawScreen` in a Wasm
menu, which runs before RmlUi), and point `src` at it. `flip="y"` shows a render target upright
(GL's rows run bottom-up). Changing `src` or `flip` takes effect on the next frame. Size the
target from the element (`element_get_client_width/height`); remake it when that changes.

## gfx in a menu

Wasm `Menu` and `Intro` modules can call the `gfx` imports (textures, render targets, shaders,
buffers, VAOs, timer queries) outside a match. Outside a match the menu's `Update` gets the
seconds since the last call; use it to animate. `vfs.ReadLuaTable(path, mode)` runs a Lua
definition file the way the engine reads definitions and returns its table as JSON, so a menu
can read a game's unit or faction tables without starting it.

## Distance-field text

`RmlDistanceFieldText = 1` (springsettings) renders RmlUi text from signed distance fields: sharp
at any scale, and `font-effect` outline, glow, shadow and blur become distance-field passes.
Two effects are added, which need it:

```css
h1 { font-effect: bevel(0.06em #ffffff99 #00000099); }
h2 { font-effect: engrave(0.06em #ffffff99 #00000099); }
```

The arguments are width, light colour and shade colour (the values above are the defaults).
The setting is read when RmlUi starts and applies to every font; without it the effect names are
accepted and draw nothing.

## A live game behind the menu

A start script with `BehindMenu=1` starts a local game that the menu stays in front of: the
menu's documents draw over it and take all input, and the game keeps its own camera. A menu uses
it for an animated background (a skirmish replaying, a scene). While the game loads the menu does
not draw or take input, so start it before the menu is first shown or show a loading picture of
its own.
See [start script format]({{% ref "/articles/start-script-format" %}}).
