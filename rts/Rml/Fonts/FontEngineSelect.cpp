/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef HEADLESS

#include "FontEngineSelect.h"

// RmlUi's own (bitmap, FreeType) font engine; RmlUi makes it only when no engine is set.
#include "../../lib/RmlUi/Source/Core/FontEngineDefault/FontEngineInterfaceDefault.h"

#include <RmlUi/Core/FontMetrics.h>
#include <RmlUi/Core/StringUtilities.h>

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
}

bool FontEngineSelect::LoadFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight,
	bool distance_field_face)
{
	const bool sdf = distance_field && (!bitmap || distance_field_face);
	if (!sdf)
		return bitmap->LoadFontFace(file_name, face_index, fallback_face, weight) &&
			(!fallback_face || !distance_field || distance_field->LoadFallbackGlyphs(file_name, face_index));
	if (!distance_field->LoadFontFace(file_name, face_index, fallback_face, weight))
		return false;
	// A fallback face also fills in glyphs for the bitmap faces.
	return !fallback_face || !bitmap || bitmap->LoadFontFace(file_name, face_index, true, weight);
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
	return bitmap->LoadFontFace(data, face_index, family, style, weight, fallback_face) &&
		(!fallback_face || !distance_field || distance_field->LoadFallbackGlyphs(data, face_index, family, style, weight));
}

Rml::FontFaceHandle FontEngineSelect::GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
	Rml::Style::FontWeight weight, int size)
{
	if (distance_field) {
		if (const Rml::FontFaceHandle handle = distance_field->GetFontFaceHandle(family, style, weight, size); handle != 0)
			return handle | DISTANCE_FIELD_TAG;
	}
	return bitmap ? bitmap->GetFontFaceHandle(family, style, weight, size) : 0;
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
