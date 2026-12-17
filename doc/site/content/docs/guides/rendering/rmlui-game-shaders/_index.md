+++
title = "Menu and interface graphics with RmlUi"
+++

A game's RmlUi documents (game interface or menu archive, Lua or Wasm) can draw with the game's
own GLSL, show a texture the game renders, use distance-field text and stay in front of a live
game. All of it is engine API: a game needs its archive files, nothing from another game.

A complete menu archive with game shaders, a render target and a live game behind it is
`test/wasm_api/data/menu_gfx_example` in the engine source (Rust module, RCSS, two shaders, a
runner that checks it). Copy it to start.

![The example menu: a curved screen filter over the page, a shader-drawn panel and a render target](example.jpg)

## Shaders in RCSS

```css
#panel { decorator: glsl("ui/shaders/panel.glsl" #1e3a5c #7fd0ff 6 1.5); }
body   { filter: glsl("ui/shaders/crt.glsl" #021a08 0.5 0.035 barrel 0.03 0.04 6dp); }
#glass { backdrop-filter: glsl("ui/shaders/frost.glsl" 0.8 12dp); }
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
colour to `finalColor`. A filter writes it at every fragment, transparent black where it draws
nothing: one it discards keeps what an earlier filter left there. Each program compiles once per
kind (decorator or filter) and source text, so files of the same text at two paths share one
program; the log shows `[RmlUi] glsl decorator 'path' compiled` with the first path, or an error
with it and the GL log. A missing file
is an RmlUi warning naming the path; the element then draws without the decorator or filter.

### Inputs

| Name | Decorator | Filter | Meaning |
|---|---|---|---|
| `RML_DECORATOR` / `RML_FILTER` | defined | defined | for one file used both ways |
| `u_time` | yes | yes | seconds since the interface started |
| `u_size` | yes | yes | the element's size, pixels |
| `u_pointer` | yes | yes | the pointer, pixels from the element's top-left (below; a decorator's also follows its element's `transform`) |
| `u_dp` | yes | yes | pixels per dp |
| `u_colors[4]`, `u_params[8]` | yes | yes | from the declaration |
| `fragColor` | yes | | `.a` is the element's opacity |
| `rml_local()` | yes | yes | this pixel from the element's top-left |
| `u_texture`, `rml_sample(px)` | | yes | what the element drew (a `backdrop-filter`: what is behind it), read at a screen pixel |
| `u_blurred`, `rml_sample_blurred(px)` | | yes | its blurred copy (needs the blur length) |
| `u_resolution` | | yes | the screen, pixels |
| `u_rect` | | yes | the element's border box before any `transform`: x, y, width, height from the screen's top-left |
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
A filter without `barrel` must not move its picture, or clicks miss what is seen. Only what is
inside the element is bent: a panel beside or over it is not. A filter that fails to compile bends
nothing. A `barrel` on a `backdrop-filter` bends the view behind the element, not the pointer:
clicks and hover there are as without it.

The pointer goes to the topmost element seen under it, in RmlUi's drawing order, that does not let
it through (`pointer-events: none`). An element with a `barrel` shows its content bent, and is hit
exactly where its picture is drawn: its border box, widened by an outer `box-shadow` and by the blur
of its filters (three times a `glsl` filter's blur length), less what is cut off around it. Content
that overflows further is neither drawn nor hit.

One case is out of reach. RmlUi is given a point of the flat, unbent layout, so an element that is
seen gets no clicks where another lies over it in the flat layout but is not seen there: a panel
beside the pointer that covers the bent point, or a control of a bent panel whose picture is
elsewhere. The pointer is then over the interface but over none of its elements, never over the
wrong one: a press there does nothing, and it, the moves until it is let go, its release and the
wheel go to no other context, to the menu module or to the map. (Where the context shows nothing,
they do.) A press or drag begun elsewhere waits while the pointer is there and goes on when it
leaves; let go there, it ends without a click and without a drop (`dragout` and `dragend`, no
`dragdrop`). Keep controls clear of the places others are bent from, or put them in one bent element.

`u_pointer` is bent by the barrels of the elements around the shader's; a decorator's also by its
own element's. In a decorator it is in the element's own coordinates, with the transforms of the
element and those around it taken back; where they leave nothing of it to see (scaled to nothing,
or edge-on) both axes are about -1000000. A filter works in screen pixels, its box and pointer
without transforms. With several `glsl` filters on one element clicks go through all their
barrels, but `u_pointer` in an earlier filter is not bent by the barrel of a later one.

A filter may read its own pixel and where its barrel points; one that reads further needs a blur
length that covers the distance, or it finds what an earlier frame left there.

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
(GL's rows run bottom-up). Changing `src` or `flip` takes effect in the frame it is changed in,
also from `DrawScreen`. Size the target from the element (`element_get_client_width/height`);
remake it when that changes: make the new one, point `src` at it and delete the old one, in any
order. An element never draws from a deleted `gfx` texture: it draws nothing until `src` names
one that exists. A Lua texture's name is not checked that way: `gl.DeleteTexture` frees its slot
for the next `gl.CreateTexture`, which the element may then draw. Point `src` at the new texture,
or clear it, before deleting the old one.

## gfx in a menu

Wasm `Menu` and `Intro` modules can call the `gfx` imports (textures, render targets, shaders,
buffers, VAOs, timer queries) outside a match. Outside a match the menu's `Update` gets the
seconds since the last call; use it to animate. `vfs.ReadLuaTable(path, mode)` runs a Lua
definition file the way the engine reads definitions and returns its table as JSON, so a menu
can read a game's unit or faction tables without starting it.

## Distance-field text

A game chooses, per font face as it loads it, whether its text is drawn from signed distance
fields: sharp at any size, scale or transform, with `font-effect` outline, glow, shadow and blur
as passes over the same glyphs. Faces it does not mark stay bitmaps (RmlUi's own engine). This is
how Unity's TextMesh Pro and Godot pick it too: the font asset carries its render mode, not the
element. RmlUi matches an element's font by family, style (italic needs an italic face) and the
nearest weight, the first loaded on a tie, among the faces the menu and the game loaded. The face
it finds is drawn from distance fields in the documents of whichever of the two asked for that face
so, and as a bitmap in the other's: a menu that asks for a distance-field face changes nothing in
the documents of a game that loads the same font as a bitmap, and the other way round. Loading a
bitmap face's file again for distance fields changes how that face is drawn in text matched after
that; text already shown keeps the bitmap until its font properties change (the engine loads its
own `fonts/FreeSansBold.otf` as a bitmap). A character that neither the face nor a fallback face has
is drawn as U+FFFD from one of them, else as an empty box, with its width, as RmlUi's bitmap engine
does.

```lua
RmlUi.LoadFontFace("ui/fonts/Cinzel-Bold.ttf", false, RmlUi.font_weight.Auto, 0, true) -- the last: distance field
```

```rust
use spring::rml_ui::RmlFontFaceOptions;
let path = "ui/fonts/Cinzel-Bold.ttf";
// Ok(false): not loaded (below); a bitmap face instead.
if !spring.rml_ui().load_font_face_with_options(path,
    RmlFontFaceOptions { distance_field: true, ..Default::default() })? {
    spring.rml_ui().load_font_face_with_options(path, RmlFontFaceOptions::default())?;
}
```

Two effects are added for distance-field faces:

```css
h1 { font-effect: bevel(0.06em #ffffff99 #00000099); }
h2 { font-effect: engrave(0.06em #ffffff99 #00000099); }
```

The arguments are width, light colour and shade colour (the values above are the defaults).

A game that never asks for a distance-field face gets RmlUi's own `font-effect`: what RmlUi
accepts and refuses, and so what an element inherits, is unchanged, and bevel and engrave are
unknown. The game uses distance-field text in its documents from the first `LoadFontFace` that asks
for a distance-field face, or for every face when the player sets `RmlDistanceFieldText=1`; load the
faces before the documents. The ask counts whether or not the face loads, so a stylesheet parses the
same with or without the text shader and under `RmlDistanceFieldText=2`. The menu and the game
behind it each decide for their own documents, for as long as what loaded the faces runs: a game
decides again for each match, a menu once, however often it closes and opens its contexts. Then:

- Bevel and engrave are accepted on every face and draw nothing on a bitmap face. They take their
  lengths in `px` or `em` (of the text's size); one with another unit (`dp`, `rem`, `vw`, ...) is
  not accepted, with a warning in the log.
- Outline, glow, shadow and blur are accepted and refused as RmlUi accepts them, and bitmap text
  draws them as RmlUi's own engine does (the number in pixels, also for `em`). Distance-field text
  reads `em` as the text's size, and leaves out an effect with a length in another unit than `px`
  or `em`, with a warning, drawing the rest of the list.
- RmlUi drops a whole `font-effect` declaration when one of its effects is not accepted. One
  exception: an effect RmlUi refuses only because it reads an `em` length as pixels
  (`outline(0.1em #fff)`, 0 px) is accepted for distance-field text; bitmap text then draws none
  of that declaration's effects, with a warning, and does not fall back to an inherited one.

A fallback face fills in missing glyphs for both kinds of face, distance-field text only if it has
outlines: a font of bitmaps alone serves bitmap faces.

A weight given with a variable font loads that named weight, `Auto` each one it has. A face loaded
again, as a game does for each match, is the one already there and takes no more memory. Loading a
distance-field face fails (an error in the log and `false`, or an error result) for a font without
outlines or without the weight, and where the driver does not compile the text shader; load it as
a bitmap face then.

The player's `RmlDistanceFieldText` setting overrides the game: `0` (default) as the game chose,
`1` every face from distance fields, `2` every face a bitmap. It is read when RmlUi starts.

## A live game behind the menu

A start script with `BehindMenu=1` starts a local game that the menu stays in front of: the
menu's documents draw over it and take all input, and the game keeps its own camera. A menu uses
it for an animated background (a skirmish between AIs, a scene). It counts only for a game this
process hosts for itself, from its own start script: a client, a replay and a saved game ignore it, a menu
without a module cannot use it, and the game's server never opens a port (as `OnlyLocal=1`).

What RmlUi does not use of the keyboard and the pointer goes to the menu's module (`KeyPress`,
`TextInput`, `MousePress`, ...), never to the game. While that game starts and loads,
the menu keeps drawing and taking input instead of a loading screen: its module's `Update` (with
its own clock), `DrawScreen` and `DrawScreenPost` and its documents run between loading steps,
so its frame rate follows how often loading lets the screen draw. Starting or reloading another
game, also in a new process, is refused until this one has loaded; retry it then. A module gets
an error result; `Spring.Reload`, `Spring.Restart` and `Spring.Start` return `false` and the reason.
(`Spring.Start` returns `false` in every case: only the reason tells a refusal.) Once it has loaded,
a reload or restart replaces it, and `Spring.Start` leaves it running beside the new process. With `LoadingMT=1`
the game's own loading screen is shown instead, and the menu's documents and module get no input
until it has loaded. When the menu starts an ordinary match from in front of the game, the presses
and drags of its documents end there, over no element (no click and no drop), and its module gets
the end of its own drags at (-1, -1).

With `SimRenderOverlap=1` the game simulates on a thread of its own while the menu draws, and the
menu's module has the calls of the menu environment then too. Two return a "not available" error
while the simulation runs: `SetTeamColor`, and the instance data and submissions of unit and
feature definitions (`InstanceDataFromUnitDefsVBO`, `AddUnitDefsToSubmissionVAO` and their feature
twins). Settings written then take effect at the game's next update, or when its simulation
thread stops, before a reload goes on to the next menu or game.

While the game is being set up, before loading starts, calls about the replay, the start script's
options, teams and players, team colours, the team scope (`CallAsTeam`), mapping an archive
(`UseArchive`, a native module's call: a Wasm module cannot import it), the list of AIs
(`GetAvailableAIs`) and the window's geometry return a "not available" error, and settings written
then take effect when the set-up is done. The list of mounted archives
(`GetLoadedArchives`) answers then, with the archives mapped so far.
Quitting or starting again in that time waits until the set-up is done, which can take seconds for a
large game read for the first time.
See [start script format]({{% ref "/articles/start-script-format" %}}).

The menu's documents and the game's each read their own archives: a stylesheet, template or image
at the same path is each one's own, also for a document that stays open and inserts a template
later. When a match ends, what RmlUi read from the game's files is let go.

What the menu's module made with the graphics API (textures, shaders, buffers, fonts, ...) stays
its own when a game starts or ends: the names keep working, so it is made once and released by
the module when it is done with it. The module also keeps its own game data directory
(`gameDataId` of the menu archive) whatever game runs.
