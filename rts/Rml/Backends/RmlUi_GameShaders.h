/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <RmlUi/Core/Decorator.h>
#include <RmlUi/Core/Filter.h>
#include <RmlUi/Core/ID.h>

#include <array>

// A game's own GLSL fragment shaders on RmlUi elements, read from the game's (or menu's) archive:
//
//   decorator: glsl("panel.glsl" [colour x0-4] [number x0-8]);
//   filter: glsl("crt.glsl" [colour x0-4] [number x0-8] [blur length]);
//   backdrop-filter: glsl(...);
//
// The file is a path in the archives RmlUi reads, from their root (`ui/shaders/panel.glsl` in a game,
// `<menu folder>/shaders/panel.glsl` in a menu archive). Colours come
// first, then numbers; the shader reads them as `u_colors[4]` and `u_params[8]`. A decorator also
// takes an element attribute `shader-params="a b c ..."` that replaces the numbers each frame
// without restyling the element. Uniforms and helpers each shader gets are in
// `RenderInterface_GL3_Recoil` (`game_shader_header_*`); a filter's optional blur length adds a
// blurred copy of its input as `u_blurred` (bloom, glow).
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

private:
	Rml::PropertyId path_id;
	Rml::PropertyId blur_id;
	std::array<Rml::PropertyId, GameShaderColors> color_ids;
	std::array<Rml::PropertyId, GameShaderParams> param_ids;
};

// Registers `glsl` as a decorator and a filter; the instancers live until `ReleaseGameShaders`.
void RegisterGameShaders();
void ReleaseGameShaders();

} // namespace RmlGui
