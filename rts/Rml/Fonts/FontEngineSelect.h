/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "FontEngineDistanceField.h"

#include <RmlUi/Core/FontEngineInterface.h>

#include <memory>
#include <vector>

namespace RmlGui {

// Which font engine draws a face. A game picks per face when it loads it (RmlUi.LoadFontFace's
// `distance_field`, Wasm `load_font_face_with_options`), as a font asset picks its render mode in
// Unity TextMesh Pro or Godot; the player setting RmlDistanceFieldText overrides it.
enum class FontRendering {
	PerFace = 0, // the game's choice; faces it does not mark are bitmaps
	DistanceField = 1, // every face from distance fields
	Bitmap = 2, // every face a bitmap (RmlUi's own engine)
};

// The RmlUi font engine: hands each face to RmlUi's own bitmap engine or to the distance-field
// engine and routes every call for a face to the engine that holds it. An element's text is drawn
// with the face RmlUi would match to it among all of them, so one family may have faces of both
// kinds. Loading a bitmap face's file again as a distance-field face changes how that face is drawn
// (the engine loads its own font, fonts/FreeSansBold.otf, as a bitmap). Fallback faces go to both,
// so either kind of face finds missing glyphs.
//
// A font file is kept once, and a face loaded again (as a game does for each match) is the one
// already there. Until a game loads a distance-field face, RmlUi's own engine draws everything and
// chooses its faces itself.
class FontEngineSelect final : public Rml::FontEngineInterface {
public:
	// Without `make_texture` (the renderer cannot draw distance-field text) every face is a bitmap,
	// and loading one as a distance-field face fails.
	FontEngineSelect(FontRendering rendering, DistanceFieldTextureMaker make_texture);
	~FontEngineSelect() override;

	FontRendering Rendering() const { return rendering; }

	// Whether the game uses distance-field text in the current asset domain (the menu's or the game's
	// files, Rml::FileInterface::GetDomain): the player chose it for every face, or a distance-field
	// face was asked for there (LoadFace), whether or not it loaded, since the domain was last
	// forgotten. Until then font-effect declarations parse as RmlUi's own instancers parse them.
	bool DistanceFieldText() const;
	// The domain's match ended (RmlGui::ReleaseMatchCaches): it uses distance-field text again only
	// once it asks for a distance-field face.
	void ForgetDomain(int domain);

	// A face from a file, drawn from distance fields when `distance_field` (and the player has not
	// chosen otherwise).
	bool LoadFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight, bool distance_field);

	void Initialize() override;
	void Shutdown() override;

	// RmlUi's own load calls: a bitmap face unless the player chose distance fields for every face.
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

	// The font effects for this choice; call after Rml::Initialise.
	void RegisterEffects() const;

private:
	// A face text can be matched to, in the order they were loaded.
	struct LoadedFace {
		std::shared_ptr<const FontFile> file;
		int face_index;
		FoundFace found;
		int distance_field; // its number in that engine; -1: a bitmap
	};
	struct FallbackFace {
		std::shared_ptr<const FontFile> file;
		int face_index;
		FoundFace found;
		bool bitmap = false, distance_field = false; // handed to that engine
	};
	bool Load(std::shared_ptr<const FontFile> file, const Rml::String& source, int face_index, const Rml::String& family,
		Rml::Style::FontStyle style, Rml::Style::FontWeight weight, bool fallback_face, bool distance_field_face);
	// Hands a fallback face's glyphs to the engines that lack them, as far as they can use them.
	void Share(FallbackFace& fallback);

	std::vector<std::shared_ptr<const FontFile>> files;
	std::vector<LoadedFace> faces;
	std::vector<FallbackFace> fallbacks;
	bool has_distance_field = false;
	std::vector<int> distance_field_domains; // that asked for a distance-field face (DistanceFieldText)

	FontRendering rendering;
	bool draws_distance_fields;
	std::unique_ptr<Rml::FontEngineInterface> bitmap; // null when every face is a distance-field face
	std::unique_ptr<FontEngineDistanceField> distance_field; // also reads which faces a file has
};

} // namespace RmlGui
