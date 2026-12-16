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
// kinds; loading a bitmap face's file again as a distance-field face changes how that face is drawn
// (the engine loads its own font, fonts/FreeSansBold.otf, as a bitmap). Fallback faces go to both, so either kind of face finds missing glyphs.
//
// Until a game loads a distance-field face, RmlUi's own engine does everything, and the bitmap
// faces are only noted.
class FontEngineSelect final : public Rml::FontEngineInterface {
public:
	FontEngineSelect(FontRendering rendering, DistanceFieldTextureMaker make_texture);
	~FontEngineSelect() override;

	FontRendering Rendering() const { return rendering; }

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
	// A face the bitmap engine loaded, by its file or, without one, its data (which RmlUi has the
	// caller keep until it shuts down).
	struct BitmapFace {
		Rml::String file_name;
		Rml::Span<const Rml::byte> data;
		int face_index;
		FaceStyle match; // its family empty for a file, whose family and style are the font's
		bool fallback;
	};
	struct MatchedFace {
		FaceStyle match;
		bool distance_field;
		Rml::String file_name; // empty for a face loaded from data
		int face_index;
	};
	void AddBitmapFace(BitmapFace face);
	// Reads what RmlUi's engine matches the face by, and hands its glyphs on if it is a fallback.
	void ReadBitmapFace(const BitmapFace& face);

	// Every face in the order they were loaded, once one is a distance-field face; until then the
	// bitmap faces wait in `unread`.
	std::vector<MatchedFace> faces;
	std::vector<BitmapFace> unread;
	bool has_distance_field = false;

	FontRendering rendering;
	std::unique_ptr<Rml::FontEngineInterface> bitmap;
	std::unique_ptr<FontEngineDistanceField> distance_field;
};

} // namespace RmlGui
