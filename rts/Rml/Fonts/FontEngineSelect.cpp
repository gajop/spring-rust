/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef HEADLESS

#include "FontEngineSelect.h"

// RmlUi's own (bitmap, FreeType) font engine; RmlUi makes it only when no engine is set.
#include "../../lib/RmlUi/Source/Core/FontEngineDefault/FontEngineInterfaceDefault.h"

#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/FontMetrics.h>
#include <RmlUi/Core/Log.h>

#include <algorithm>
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
	, draws_distance_fields(make_texture && rendering != FontRendering::Bitmap)
	, distance_field(std::make_unique<FontEngineDistanceField>(std::move(make_texture)))
{
	if (rendering != FontRendering::DistanceField || !draws_distance_fields)
		bitmap = std::make_unique<Rml::FontEngineInterfaceDefault>();
}

FontEngineSelect::~FontEngineSelect() = default;

void FontEngineSelect::Initialize()
{
	if (bitmap)
		bitmap->Initialize();
	distance_field->Initialize();
}

void FontEngineSelect::Shutdown()
{
	if (bitmap)
		bitmap->Shutdown();
	distance_field->Shutdown();
	faces.clear();
	fallbacks.clear();
	files.clear();
	has_distance_field = false;
	distance_field_domains.clear();
}

bool FontEngineSelect::DistanceFieldText() const
{
	if (rendering == FontRendering::DistanceField)
		return true;
	return std::ranges::find(distance_field_domains, Rml::GetFileInterface()->GetDomain()) != distance_field_domains.end();
}

void FontEngineSelect::ForgetDomain(int domain)
{
	std::erase(distance_field_domains, domain);
	for (LoadedFace& face : faces)
		std::erase(face.domains, domain);
}

bool FontEngineSelect::LoadFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight,
	bool distance_field_face)
{
	// The game uses distance-field text in this domain, whatever the player's setting or the driver
	// makes of the face: its stylesheets parse the same either way.
	const int domain = Rml::GetFileInterface()->GetDomain();
	if (distance_field_face && std::ranges::find(distance_field_domains, domain) == distance_field_domains.end())
		distance_field_domains.push_back(domain);

	if (distance_field_face && !draws_distance_fields) {
		if (rendering != FontRendering::Bitmap) {
			Rml::Log::Message(Rml::Log::LT_ERROR, "Font '%s' was not loaded: distance-field text is not available.", file_name.c_str());
			return false;
		}
		distance_field_face = false; // the player's choice
	}

	Rml::FileInterface* interface = Rml::GetFileInterface();
	const Rml::FileHandle handle = interface->Open(file_name);
	if (!handle) {
		Rml::Log::Message(Rml::Log::LT_ERROR, "Failed to load font face from %s, could not open file.", file_name.c_str());
		return false;
	}
	auto file = std::make_shared<FontFile>();
	file->own.resize(interface->Length(handle));
	file->own.resize(interface->Read(file->own.data(), file->own.size(), handle));
	interface->Close(handle);
	file->bytes = {file->own.data(), file->own.size()};
	return Load(std::move(file), file_name, face_index, "", Rml::Style::FontStyle::Normal, weight, fallback_face, distance_field_face || !bitmap,
		domain);
}

bool FontEngineSelect::LoadFontFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight)
{
	return LoadFace(file_name, face_index, fallback_face, weight, false);
}

bool FontEngineSelect::LoadFontFace(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family,
	Rml::Style::FontStyle style, Rml::Style::FontWeight weight, bool fallback_face)
{
	auto file = std::make_shared<FontFile>();
	file->bytes = data;
	return Load(std::move(file), "memory", face_index, family, style, weight, fallback_face, !bitmap, Rml::GetFileInterface()->GetDomain());
}

bool FontEngineSelect::Load(std::shared_ptr<const FontFile> file, const Rml::String& source, int face_index, const Rml::String& family,
	Rml::Style::FontStyle style, Rml::Style::FontWeight weight, bool fallback_face, bool distance_field_face, int domain)
{
	const std::vector<FoundFace> found = distance_field->FindFaces(file->bytes, face_index, family, style, weight);
	if (!found.empty()) {
		// By content: the menu's and a game's archive may hold different fonts under one path.
		const auto same = std::find_if(files.begin(), files.end(), [&file](const auto& known) {
			return std::equal(known->bytes.begin(), known->bytes.end(), file->bytes.begin(), file->bytes.end());
		});
		if (same != files.end())
			file = *same;
		else
			files.push_back(file);
	}
	const auto Known = [&](const FoundFace& face) -> LoadedFace* {
		for (LoadedFace& known : faces) {
			if (known.file == file && known.face_index == face_index && known.found.instance == face.instance &&
				FaceDistance(known.found.match, face.match.family, face.match.style, face.match.weight) == 0)
				return &known;
		}
		return nullptr;
	};

	if (distance_field_face) {
		if (found.empty()) {
			Rml::Log::Message(Rml::Log::LT_ERROR, "Failed to load font face from '%s': not a font, or not in weight %d.", source.c_str(), int(weight));
			return false;
		}
		for (const FoundFace& face : found) {
			LoadedFace* known = Known(face);
			if (known == nullptr || known->distance_field < 0) {
				const int number = distance_field->AddFace(file, face_index, face.instance, face.match.family);
				if (number < 0) {
					Rml::Log::Message(Rml::Log::LT_ERROR, "Failed to load font face from '%s': no outlines to make distance fields of.", source.c_str());
					return false;
				}
				Rml::Log::Message(Rml::Log::LT_INFO, "Distance-field font face '%s' (%s, weight %d)%s.", face.match.family.c_str(), source.c_str(),
					int(face.match.weight), fallback_face ? ", fallback" : "");
				if (known == nullptr)
					known = &faces.emplace_back(LoadedFace{file, face_index, face});
				known->distance_field = number;
			}
			if (std::ranges::find(known->domains, domain) == known->domains.end())
				known->domains.push_back(domain);
		}
		if (!has_distance_field) {
			has_distance_field = true;
			for (FallbackFace& fallback : fallbacks)
				Share(fallback);
		}
	}

	// Every face is a bitmap face too, in the same order: the domains that did not ask for it from
	// distance fields draw it so, and the bitmap engine matches text among the same faces.
	const auto InBitmap = [&](const FoundFace& face) {
		const LoadedFace* known = Known(face);
		return known != nullptr && known->bitmap;
	};
	bool fallback_in_bitmap = false;
	if (bitmap && (found.empty() || !std::all_of(found.begin(), found.end(), InBitmap))) {
		// RmlUi calls every font it is given the bytes of "memory".
		if (!file->own.empty())
			Rml::Log::Message(Rml::Log::LT_INFO, "Font file '%s':", source.c_str());
		if (!bitmap->LoadFontFace(file->bytes, face_index, family, style, weight, fallback_face))
			return false;
		if (found.empty())
			files.push_back(file); // it draws from these bytes
		fallback_in_bitmap = fallback_face;
		for (const FoundFace& face : found) {
			LoadedFace* known = Known(face);
			if (known == nullptr)
				known = &faces.emplace_back(LoadedFace{file, face_index, face});
			known->bitmap = true;
		}
	}

	// The first weight of a variable font has every character the others have.
	if (fallback_face && !found.empty()) {
		auto fallback = std::find_if(fallbacks.begin(), fallbacks.end(),
			[&](const FallbackFace& known) { return known.file == file && known.face_index == face_index; });
		if (fallback == fallbacks.end())
			fallback = fallbacks.insert(fallbacks.end(), {file, face_index, found.front()});
		fallback->bitmap = fallback->bitmap || fallback_in_bitmap;
		Share(*fallback);
	}
	return true;
}

void FontEngineSelect::Share(FallbackFace& fallback)
{
	const FaceStyle& match = fallback.found.match;
	if (bitmap && !fallback.bitmap) {
		fallback.bitmap = true;
		bitmap->LoadFontFace(fallback.file->bytes, fallback.face_index, match.family, match.style, match.weight, true);
	}
	if (has_distance_field && !fallback.distance_field) {
		fallback.distance_field = true;
		if (const int face = distance_field->AddFace(fallback.file, fallback.face_index, fallback.found.instance, match.family); face >= 0)
			distance_field->AddFallback(face);
	}
}

Rml::FontFaceHandle FontEngineSelect::GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
	Rml::Style::FontWeight weight, int size)
{
	if (!has_distance_field)
		return bitmap ? bitmap->GetFontFaceHandle(family, style, weight, size) : 0;

	// The nearest face of all; the bitmap engine, which has every face in the same order, finds the
	// same one. It is drawn from distance fields where the current domain asked for that (every face
	// when there is no bitmap engine).
	const LoadedFace* nearest = nullptr;
	int best = std::numeric_limits<int>::max();
	for (const LoadedFace& face : faces) {
		const int distance = FaceDistance(face.found.match, family, style, weight);
		if (distance < best) {
			best = distance;
			nearest = &face;
		}
	}
	const bool from_distance_field = nearest != nullptr && nearest->distance_field >= 0 &&
		(!bitmap || std::ranges::find(nearest->domains, Rml::GetFileInterface()->GetDomain()) != nearest->domains.end());
	if (!from_distance_field)
		return bitmap ? bitmap->GetFontFaceHandle(family, style, weight, size) : 0;
	const Rml::FontFaceHandle handle = distance_field->GetFaceHandle(nearest->distance_field, size);
	return handle != 0 ? (handle | DISTANCE_FIELD_TAG) : 0;
}

Rml::FontEffectsHandle FontEngineSelect::PrepareFontEffects(Rml::FontFaceHandle handle, const Rml::FontEffectList& font_effects)
{
	if (IsDistanceField(handle))
		return distance_field->PrepareFontEffects(Untag(handle), font_effects);
	if (FontEngineDistanceField::RefusedForBitmapText(font_effects))
		return 0;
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
	distance_field->ReleaseFontResources();
}

void FontEngineSelect::RegisterEffects() const
{
	FontEngineDistanceField::RegisterEffects([this] { return DistanceFieldText(); });
}

} // namespace RmlGui

#endif // HEADLESS
