/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <RmlUi/Core/Decorator.h>
#include <RmlUi/Core/Filter.h>
#include <RmlUi/Core/ID.h>
#include <RmlUi/Core/Types.h>

#include <array>
#include <optional>

// A game's own GLSL fragment shaders on RmlUi elements, read from the game's (or menu's) archive:
//
//   decorator: glsl("panel.glsl" [colour x0-4] [number x0-8]);
//   filter: glsl("crt.glsl" [colour x0-4] [number x0-8] [barrel kx ky] [blur length]);
//   backdrop-filter: glsl(...);
//
// Game authors: doc/site/content/docs/guides/rendering/rmlui-game-shaders/_index.md.
//
// The file is a path in the archives RmlUi reads, from their root (`ui/shaders/panel.glsl` in a game,
// `<menu folder>/shaders/panel.glsl` in a menu archive). Colours come
// first, then numbers; the shader reads them as `u_colors[4]` and `u_params[8]`. A decorator also
// takes an element attribute `shader-params="a b c ..."` that replaces the numbers each frame
// without restyling the element. Uniforms and helpers each shader gets are in
// `RenderInterface_GL3_Recoil` (`game_shader_header_*`); a filter's optional blur length adds a
// blurred copy of its input as `u_blurred` (bloom, glow).
//
// `barrel kx ky` on a `filter` declares that the shader bends the element's picture: the content
// shown at a point comes from `BarrelSource` of that point (the shader calls `rml_barrel`, the
// same formula). The pointer the element's content is hit-tested with, and the `u_pointer` of
// shaders inside it, are bent the same way, so clicks land on what is seen. Only what is inside the
// element is in that picture: elements beside it or over it are not bent, and neither is anything
// by a shader that did not compile. (A `backdrop-filter` bends only the view behind the element.)
namespace RmlGui {

static constexpr int GameShaderColors = 4;
static constexpr int GameShaderParams = 8;

// Per-element values a decorator updates each frame and its compiled shader reads when drawn.
struct GameShaderLive {
	std::array<float, GameShaderParams> params = {};
	bool override_params = false;
};

class GameShaderDecoratorInstancer : public Rml::DecoratorInstancer {
public:
	GameShaderDecoratorInstancer();
	Rml::SharedPtr<Rml::Decorator> InstanceDecorator(const Rml::String& name, const Rml::PropertyDictionary& properties,
		const Rml::DecoratorInstancerInterface& instancer_interface) override;

private:
	Rml::PropertyId path_id;
	std::array<Rml::PropertyId, GameShaderColors> color_ids;
	std::array<Rml::PropertyId, GameShaderParams> param_ids;
};

class GameShaderFilterInstancer : public Rml::FilterInstancer {
public:
	GameShaderFilterInstancer();
	Rml::SharedPtr<Rml::Filter> InstanceFilter(const Rml::String& name, const Rml::PropertyDictionary& properties) override;
	// The declaration's `barrel kx ky`; false when it has none.
	bool Barrel(const Rml::PropertyDictionary& properties, Rml::Vector2f& k) const;

private:
	Rml::PropertyId path_id;
	Rml::PropertyId blur_id;
	Rml::PropertyId barrel_id;
	Rml::PropertyId barrel_x_id;
	Rml::PropertyId barrel_y_id;
	std::array<Rml::PropertyId, GameShaderColors> color_ids;
	std::array<Rml::PropertyId, GameShaderParams> param_ids;
};

// Radial (barrel) distortion of a box of `size`: the point, from the box's top-left, whose content
// shows at `local`. With c the point in -1..1 across the box, c' = c (1 + k |c|^2) / (1 + k) per
// axis: the middle of each edge stays on the edge and the corners fall outside (k > 0, a curved
// screen) or inside (k < 0). The filter header's `rml_barrel` is the same formula.
inline Rml::Vector2f BarrelSource(Rml::Vector2f local, Rml::Vector2f size, Rml::Vector2f k)
{
	if (size.x <= 0.0f || size.y <= 0.0f)
		return local;
	const Rml::Vector2f c = {local.x / size.x * 2.0f - 1.0f, local.y / size.y * 2.0f - 1.0f};
	const float r2 = c.x * c.x + c.y * c.y;
	const Rml::Vector2f bent = {c.x * (1.0f + k.x * r2) / (1.0f + k.x), c.y * (1.0f + k.y * r2) / (1.0f + k.y)};
	return {(bent.x * 0.5f + 0.5f) * size.x, (bent.y * 0.5f + 0.5f) * size.y};
}

// The window pixels a shader with barrel `k` on the box at `origin` reads to draw `region`.
Rml::Rectanglei BarrelReads(Rml::Rectanglei region, Rml::Vector2f origin, Rml::Vector2f size, Rml::Vector2f k);

// Says where the renderer drew an element's filtered picture, in the pixels the picture is drawn to:
// the whole of what RmlUi has it draw (the box with its outer shadow and what the filters add around
// it, less what is cut off; anywhere if that is no valid rectangle). The pointer finds a bent
// picture there and nowhere else.
void PictureDrawn(const Rml::Element* element, Rml::Rectanglei region);

// The element seen at a point of the window: the topmost one that takes the pointer, each filtered
// element showing its content bent by its barrels, where its picture is drawn.
Rml::Element* ElementSeenAt(const Rml::Context* context, Rml::Vector2f window_point);

// The point to hit-test `context` at for a pointer at `window_point`, so that RmlUi finds the
// element seen there. None where RmlUi cannot be led to it: it takes a
// point of the flat layout, and there something lies over the element that is not seen over it (or,
// with nothing seen, something lies). `PointerDispatch` (RmlUi_PointerDispatch.h) then keeps the
// pointer off the context. The point itself in a context without barrels.
std::optional<Rml::Vector2i> MapPointerThroughFilters(const Rml::Context* context, Rml::Vector2i window_point);

// The pointer as a shader drawn in `element` sees it: bent by the barrels of the elements around it
// and, if the shader draws into the element's own picture (all but its `filter` do), its own.
Rml::Vector2f PointerInside(const Rml::Element* element, bool in_own_picture, Rml::Vector2f window_point);

// The pointer as a decorator of `element` sees it, in the flat layout its box is in: bent as above,
// then taken back through the transforms of the element and those around it. POINTER_NOWHERE in both
// axes where they leave the element no area (edge-on, or scaled to nothing).
constexpr float POINTER_NOWHERE = -1.0e6f;
Rml::Vector2f PointerOn(const Rml::Element* element, Rml::Vector2f window_point);

// Registers `glsl` as a decorator and a filter; the instancers live until `ReleaseGameShaders`.
void RegisterGameShaders();
void ReleaseGameShaders();

} // namespace RmlGui
