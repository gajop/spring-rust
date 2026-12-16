/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef HEADLESS

#include "FontEngineSelect.h"

// RmlUi's own (bitmap, FreeType) font engine; RmlUi makes it only when no engine is set.
#include "../../lib/RmlUi/Source/Core/FontEngineDefault/FontEngineInterfaceDefault.h"
#include "../../lib/RmlUi/Source/Core/FontEngineDefault/FreeTypeInterface.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/FontMetrics.h>
#include <RmlUi/Core/StringUtilities.h>

#include <limits>

namespace RmlGui {

namespace {

// Both engines' face handles are pointers, so the low bit is free: set on distance-field handles.
constexpr Rml::FontFaceHandle DISTANCE_FIELD_TAG = 1;

bool IsDistanceField(Rml::FontFaceHandle handle) { return (handle & DISTANCE_FIELD_TAG) != 0; }
Rml::FontFaceHandle Untag(Rml::FontFaceHandle handle) { return handle & ~DISTANCE_FIELD_TAG; }

} // namespace

FontEngineSelect::FontEngineSelect(FontRendering rendering, DistanceFieldTextureMaker make_texture)
	: rendering(rendering)
{
	if (rendering != FontRendering::DistanceField)
		bitmap = std::make_unique<Rml::FontEngineInterfaceDefault>();
	if (rendering != FontRendering::Bitmap)
		distance_field = std::make_unique<FontEngineDistanceField>(std::move(make_texture));
}

FontEngineSelect::~FontEngineSelect() = default;

void FontEngineSelect::Initialize()
{
	if (bitmap)
		bitmap->Initialize();
	if (distance_field)
		distance_field->Initialize();
}

void FontEngineSelect::Shutdown()
{
	if (bitmap)
		bitmap->Shutdown();
	if (distance_field)
		distance_field->Shutdown();
	faces.clear();
	unread.clear();
	has_distance_field = false;
}

bool FontEngineSelect::LoadFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight,
	bool distance_field_face)
{
	if (!bitmap)
		return distance_field->LoadFontFace(file_name, face_index, fallback_face, weight);

	if (!distance_field || !distance_field_face) {
		if (!bitmap->LoadFontFace(file_name, face_index, fallback_face, weight))
			return false;
		AddBitmapFace({file_name, {}, face_index, {"", Rml::Style::FontStyle::Normal, weight}, fallback_face});
		return true;
	}

	// The bitmap faces before it first, so both lists keep the order the faces were loaded in.
	for (const BitmapFace& face : unread)
		ReadBitmapFace(face);
	unread.clear();
	if (!distance_field->LoadFontFace(file_name, face_index, fallback_face, weight))
		return false;
	const FaceStyle& loaded = distance_field->LastFace();
	for (MatchedFace& face : faces) {
		if (face.file_name == file_name && face.face_index == face_index && FaceDistance(face.match, loaded.family, loaded.style, loaded.weight) == 0)
			face.distance_field = true;
	}
	faces.push_back({loaded, true, file_name, face_index});
	has_distance_field = true;
	// A fallback face also fills in glyphs for the bitmap faces.
	if (fallback_face)
		bitmap->LoadFontFace(file_name, face_index, true, weight);
	return true;
}

void FontEngineSelect::AddBitmapFace(BitmapFace face)
{
	if (!distance_field)
		return;
	if (has_distance_field)
		ReadBitmapFace(face);
	else
		unread.push_back(std::move(face));
}

void FontEngineSelect::ReadBitmapFace(const BitmapFace& face)
{
	Rml::String file;
	Rml::Span<const Rml::byte> data = face.data;
	if (!face.file_name.empty()) {
		if (!Rml::GetFileInterface()->LoadFile(face.file_name, file))
			return;
		data = {reinterpret_cast<const Rml::byte*>(file.data()), file.size()};
	}
	if (face.fallback)
		distance_field->LoadFallbackGlyphs(data, face.face_index);

	// As FontProvider::LoadFontFace registers it: a variable font once for each of its weights (or
	// the one asked for), any other with the weight asked for or the font's own.
	Rml::Vector<Rml::FaceVariation> variations;
	Rml::FreeType::GetFaceVariations(data, variations, face.face_index);
	const Rml::FontFaceHandleFreetype font = Rml::FreeType::LoadFace(data, face.file_name, face.face_index);
	if (!font)
		return;
	FaceStyle match = face.match;
	if (match.family.empty())
		Rml::FreeType::GetFaceStyle(font, &match.family, &match.style, nullptr);
	if (variations.empty() && match.weight == Rml::Style::FontWeight::Auto)
		Rml::FreeType::GetFaceStyle(font, nullptr, nullptr, &match.weight);
	Rml::FreeType::ReleaseFace(font);
	match.family = Rml::StringUtilities::ToLower(match.family);

	if (variations.empty())
		faces.push_back({match, false, face.file_name, face.face_index});
	for (const Rml::FaceVariation& variation : variations) {
		if (face.match.weight == Rml::Style::FontWeight::Auto || face.match.weight == variation.weight)
			faces.push_back({{match.family, match.style, variation.weight}, false, face.file_name, face.face_index});
	}
}

bool FontEngineSelect::LoadFontFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight)
{
	return LoadFace(file_name, face_index, fallback_face, weight, false);
}

bool FontEngineSelect::LoadFontFace(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family, Rml::Style::FontStyle style,
	Rml::Style::FontWeight weight, bool fallback_face)
{
	if (!bitmap)
		return distance_field->LoadFontFace(data, face_index, family, style, weight, fallback_face);
	if (!bitmap->LoadFontFace(data, face_index, family, style, weight, fallback_face))
		return false;
	AddBitmapFace({"", data, face_index, {family, style, weight}, fallback_face});
	return true;
}

Rml::FontFaceHandle FontEngineSelect::GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
	Rml::Style::FontWeight weight, int size)
{
	bool draw_distance_field = !bitmap;
	if (has_distance_field) {
		// The nearest face of all; the engine that holds it finds the same one among its own.
		int best = std::numeric_limits<int>::max();
		for (const MatchedFace& face : faces) {
			const int distance = FaceDistance(face.match, family, style, weight);
			if (distance < best) {
				best = distance;
				draw_distance_field = face.distance_field;
			}
		}
	}
	if (!draw_distance_field)
		return bitmap->GetFontFaceHandle(family, style, weight, size);
	const Rml::FontFaceHandle handle = distance_field->GetFontFaceHandle(family, style, weight, size);
	return handle != 0 ? (handle | DISTANCE_FIELD_TAG) : 0;
}

Rml::FontEffectsHandle FontEngineSelect::PrepareFontEffects(Rml::FontFaceHandle handle, const Rml::FontEffectList& font_effects)
{
	if (IsDistanceField(handle))
		return distance_field->PrepareFontEffects(Untag(handle), font_effects);
	return bitmap->PrepareFontEffects(handle, font_effects);
}

const Rml::FontMetrics& FontEngineSelect::GetFontMetrics(Rml::FontFaceHandle handle)
{
	if (IsDistanceField(handle))
		return distance_field->GetFontMetrics(Untag(handle));
	return bitmap->GetFontMetrics(handle);
}

int FontEngineSelect::GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView string, const Rml::TextShapingContext& text_shaping_context,
	Rml::Character prior_character)
{
	if (IsDistanceField(handle))
		return distance_field->GetStringWidth(Untag(handle), string, text_shaping_context, prior_character);
	return bitmap->GetStringWidth(handle, string, text_shaping_context, prior_character);
}

int FontEngineSelect::GenerateString(Rml::RenderManager& render_manager, Rml::FontFaceHandle face_handle,
	Rml::FontEffectsHandle font_effects_handle, Rml::StringView string, Rml::Vector2f position, Rml::ColourbPremultiplied colour,
	float opacity, const Rml::TextShapingContext& text_shaping_context, Rml::TexturedMeshList& mesh_list)
{
	if (IsDistanceField(face_handle))
		return distance_field->GenerateString(render_manager, Untag(face_handle), font_effects_handle, string, position, colour, opacity,
			text_shaping_context, mesh_list);
	return bitmap->GenerateString(render_manager, face_handle, font_effects_handle, string, position, colour, opacity,
		text_shaping_context, mesh_list);
}

int FontEngineSelect::GetVersion(Rml::FontFaceHandle handle)
{
	if (IsDistanceField(handle))
		return distance_field->GetVersion(Untag(handle));
	return bitmap->GetVersion(handle);
}

void FontEngineSelect::ReleaseFontResources()
{
	if (bitmap)
		bitmap->ReleaseFontResources();
	if (distance_field)
		distance_field->ReleaseFontResources();
}

void FontEngineSelect::RegisterEffects() const
{
	if (distance_field)
		FontEngineDistanceField::RegisterEffects();
	else
		FontEngineDistanceField::RegisterEffectNames();
}

} // namespace RmlGui

#endif // HEADLESS
