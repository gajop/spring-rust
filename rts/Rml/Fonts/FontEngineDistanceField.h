/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <RmlUi/Core/FontEngineInterface.h>

#include <functional>
#include <memory>

namespace RmlGui {

// Makes a texture from a single-channel signed distance field: 128 at the edge, `spread` texels
// of distance on either side. The renderer draws geometry with it through its distance-field
// text program (RenderInterface_GL3_Recoil::GenerateDistanceFieldTexture).
using DistanceFieldTextureMaker =
	std::function<Rml::TextureHandle(Rml::Span<const Rml::byte> data, Rml::Vector2i dimensions, float spread)>;

// An RmlUi font engine that keeps one distance-field atlas per font face, at one size, and draws
// every size from it: text stays sharp when it is large, scaled or transformed, and an outline,
// glow, shadow or bevel is a second pass over the same atlas instead of a texture per effect and
// size. Selected by the RmlDistanceFieldText setting (RmlUi_Backend.cpp).
class FontEngineDistanceField final : public Rml::FontEngineInterface {
public:
	explicit FontEngineDistanceField(DistanceFieldTextureMaker make_texture);
	~FontEngineDistanceField() override;

	void Initialize() override;
	void Shutdown() override;

	bool LoadFontFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight) override;
	bool LoadFontFace(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family, Rml::Style::FontStyle style,
		Rml::Style::FontWeight weight, bool fallback_face) override;

	Rml::FontFaceHandle GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style, Rml::Style::FontWeight weight,
		int size) override;
	Rml::FontEffectsHandle PrepareFontEffects(Rml::FontFaceHandle handle, const Rml::FontEffectList& font_effects) override;
	const Rml::FontMetrics& GetFontMetrics(Rml::FontFaceHandle handle) override;
	int GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView string, const Rml::TextShapingContext& text_shaping_context,
		Rml::Character prior_character = Rml::Character::Null) override;
	int GenerateString(Rml::RenderManager& render_manager, Rml::FontFaceHandle face_handle, Rml::FontEffectsHandle font_effects_handle,
		Rml::StringView string, Rml::Vector2f position, Rml::ColourbPremultiplied colour, float opacity,
		const Rml::TextShapingContext& text_shaping_context, Rml::TexturedMeshList& mesh_list) override;
	int GetVersion(Rml::FontFaceHandle handle) override;
	void ReleaseFontResources() override;

	// Outline, glow, shadow and blur as distance-field passes, under their usual RCSS names, and
	// `bevel` / `engrave` (raised or cut letters lit from the top left). Call after Rml::Initialise.
	static void RegisterEffects();
	// `bevel` and `engrave` for the bitmap font engine, which draws nothing for them, so a
	// stylesheet that asks for them parses the same under either engine.
	static void RegisterEffectNames();

	struct Impl;

private:
	std::unique_ptr<Impl> impl;
};

} // namespace RmlGui
