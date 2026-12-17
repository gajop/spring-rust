/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <RmlUi/Core/FontEngineInterface.h>

#include <functional>
#include <memory>
#include <vector>

namespace RmlGui {

// Makes a texture from a single-channel signed distance field: 128 at the edge, `spread` texels
// of distance on either side. The renderer draws geometry with it through its distance-field
// text program (RenderInterface_GL3_Recoil::GenerateDistanceFieldTexture).
using DistanceFieldTextureMaker =
	std::function<Rml::TextureHandle(Rml::Span<const Rml::byte> data, Rml::Vector2i dimensions, float spread)>;

// A face as RmlUi matches it to an element: its family in lower case, as RmlUi asks for it.
struct FaceStyle {
	Rml::String family;
	Rml::Style::FontStyle style = Rml::Style::FontStyle::Normal;
	Rml::Style::FontWeight weight = Rml::Style::FontWeight::Normal;
};

// How far a face is from what an element asks for, by RmlUi's own rule (FontFamily::GetFaceHandle):
// the family and the style must match, then the nearest weight wins and, of equals, the face loaded
// first. INT_MAX: no match.
int FaceDistance(const FaceStyle& face, const Rml::String& family, Rml::Style::FontStyle style, Rml::Style::FontWeight weight);

// A font file's bytes: read from the game's archives, or given by a caller that keeps them until
// RmlUi shuts down (as RmlUi's own engine asks). Both engines draw from the one copy.
struct FontFile {
	std::vector<Rml::byte> own;
	Rml::Span<const Rml::byte> bytes;
};

// A face found in a font file, and the weight of a variable font it is (its named instance; 0: the
// file is not variable).
struct FoundFace {
	FaceStyle match;
	int instance = 0;
};

// Draws text from one distance-field atlas per font face, at one size (in pages, when the
// characters used do not fit one texture). Every size comes from it: text stays sharp when it is
// large, scaled or transformed, and an outline, glow, shadow or bevel is a second pass over the
// same atlas instead of a texture per effect and size. FontEngineSelect hands it the faces a game
// loads as distance-field faces and chooses among them; the rest is as Rml::FontEngineInterface.
class FontEngineDistanceField final {
public:
	explicit FontEngineDistanceField(DistanceFieldTextureMaker make_texture);
	~FontEngineDistanceField();

	void Initialize();
	void Shutdown();

	// The faces RmlUi's own engine registers for a load with these arguments (FontProvider::LoadFontFace):
	// of a variable font each weight, or the one asked for; of any other the one face, under the weight
	// asked for or its own. `family` is empty for the font's own family and style. Reads the file's
	// header only. None when the file is no font or lacks the weight.
	std::vector<FoundFace> FindFaces(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family, Rml::Style::FontStyle style,
		Rml::Style::FontWeight weight) const;

	// The face to draw with, by its number; the same one when it was added before. -1 when it cannot
	// be drawn from distance fields (it has no outlines). `name` is for the log.
	int AddFace(std::shared_ptr<const FontFile> file, int face_index, int instance, const Rml::String& name);
	// Has the face fill in characters that others lack, after the fallback faces before it.
	void AddFallback(int face);

	Rml::FontFaceHandle GetFaceHandle(int face, int size);
	Rml::FontEffectsHandle PrepareFontEffects(Rml::FontFaceHandle handle, const Rml::FontEffectList& font_effects);
	const Rml::FontMetrics& GetFontMetrics(Rml::FontFaceHandle handle);
	int GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView string, const Rml::TextShapingContext& text_shaping_context,
		Rml::Character prior_character);
	int GenerateString(Rml::RenderManager& render_manager, Rml::FontFaceHandle face_handle, Rml::FontEffectsHandle font_effects_handle,
		Rml::StringView string, Rml::Vector2f position, Rml::ColourbPremultiplied colour, float opacity,
		const Rml::TextShapingContext& text_shaping_context, Rml::TexturedMeshList& mesh_list);
	int GetVersion(Rml::FontFaceHandle handle);
	void ReleaseFontResources();

	// Whether what is parsed now is for a game that uses distance-field text (FontEngineSelect::DistanceFieldText).
	// Until it does, a font-effect parses as RmlUi's own instancers parse it: `bevel` and `engrave`
	// are unknown, and what RmlUi refuses is refused, so inherited effects are as they were.
	using DistanceFieldText = std::function<bool()>;

	// Outline, glow, shadow and blur as distance-field passes, under their usual RCSS names, and
	// `bevel` / `engrave` (raised or cut letters lit from the top left). Call after Rml::Initialise.
	// Each effect also carries RmlUi's own effect of the same name, so faces the bitmap engine draws
	// keep their outlines and shadows.
	static void RegisterEffects(DistanceFieldText distance_field_text);
	// Whether bitmap text draws none of these effects: RmlUi's own instancer refused one of them
	// (its em length read as px), and so would have refused their declaration. Says so once.
	static bool RefusedForBitmapText(const Rml::FontEffectList& font_effects);
	// `bevel` and `engrave` for the bitmap font engine, which draws nothing for them, so a
	// stylesheet of a game that uses distance-field text parses the same under either engine.
	static void RegisterEffectNames(DistanceFieldText distance_field_text);

	struct Impl;

private:
	std::unique_ptr<Impl> impl;
};

} // namespace RmlGui
