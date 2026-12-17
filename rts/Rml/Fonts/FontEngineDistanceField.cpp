/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Drawn text only: the headless engine has no textures to draw it with, nor FreeType.
#ifndef HEADLESS

#include "FontEngineDistanceField.h"

#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FontEffect.h>
#include <RmlUi/Core/FontEffectInstancer.h>
#include <RmlUi/Core/FontMetrics.h>
#include <RmlUi/Core/Log.h>
#include <RmlUi/Core/MeshUtilities.h>
#include <RmlUi/Core/PropertyDefinition.h>
#include <RmlUi/Core/PropertyDictionary.h>
#include <RmlUi/Core/PropertySpecification.h>
#include <RmlUi/Core/StringUtilities.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H
#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace RmlGui {

namespace {

// Glyphs are stored as if drawn at this many pixels to the em. Every size is drawn from them.
constexpr int EM_TEXELS = 96;
// Distance kept on each side of an edge, in atlas texels: the widest outline or glow at EM_TEXELS.
constexpr int SPREAD = 16;
// The outline is rasterised this much finer for the distance transform.
constexpr int SUPERSAMPLE = 4;
constexpr int ATLAS_WIDTH = 1024;
constexpr int ATLAS_MAX_HEIGHT = 4096;

// ---------------------------------------------------------------------------------------------
// Effects

class DistanceFieldEffect final : public Rml::FontEffect {
public:
	enum class Kind { Outline, Glow, Shadow, Blur, Bevel, Engrave };

	// A length in px, or in em of the text's size.
	struct Length {
		float value = 0.0f;
		bool em = false;
		float Px(float size) const { return em ? value * size : value; }
		bool operator==(const Length&) const = default;
	};

	Kind kind = Kind::Outline;
	Length width, blur, offset_x, offset_y;
	Rml::Colourb shade;
	// False when a length is in a unit other than px or em: distance-field text leaves the effect out
	// (said once, `said`), bitmap text draws it as RmlUi's own engine does.
	bool distance_field = true;
	mutable bool said = false;
	// The same effect from RmlUi's own instancer, for faces the bitmap engine draws (FontEngineSelect):
	// it makes their effect glyph textures. None for bevel and engrave, which bitmap text does not draw.
	Rml::SharedPtr<Rml::FontEffect> bitmap;
	// RmlUi's own instancer refused it (`outline(0.1em)`: 0 px), so bitmap text draws none of the
	// declaration's effects, as when it refused the declaration (said once, `said_bitmap`).
	bool bitmap_refused = false;
	mutable bool said_bitmap = false;

	// Whether distance-field text looks the same with either.
	bool SameLook(const DistanceFieldEffect& other) const
	{
		return kind == other.kind && distance_field == other.distance_field && width == other.width && blur == other.blur &&
			offset_x == other.offset_x && offset_y == other.offset_y && shade == other.shade && GetColour() == other.GetColour() && GetLayer() == other.GetLayer();
	}

	bool HasUniqueTexture() const override { return bitmap && bitmap->HasUniqueTexture(); }
	bool GetGlyphMetrics(Rml::Vector2i& origin, Rml::Vector2i& dimensions, const Rml::FontGlyph& glyph) const override
	{
		return bitmap && bitmap->GetGlyphMetrics(origin, dimensions, glyph);
	}
	void GenerateGlyphTexture(Rml::byte* data, Rml::Vector2i dimensions, int stride, const Rml::FontGlyph& glyph) const override
	{
		if (bitmap)
			bitmap->GenerateGlyphTexture(data, dimensions, stride, glyph);
	}
};

// What a length's unit is to distance-field text: px (or a bare number), em of the text's size, or
// another unit (dp, rem, vw, ...), which it does not take.
enum class LengthUnit { Px, Em, Other };

LengthUnit ReadLength(const Rml::PropertyDictionary& properties, Rml::PropertyId id, DistanceFieldEffect::Length& length)
{
	const Rml::Property* property = properties.GetProperty(id);
	if (property == nullptr)
		return LengthUnit::Px;
	if (property->unit != Rml::Unit::PX && property->unit != Rml::Unit::EM && property->unit != Rml::Unit::NUMBER)
		return LengthUnit::Other;
	length = {property->Get<float>(), property->unit == Rml::Unit::EM};
	return length.em ? LengthUnit::Em : LengthUnit::Px;
}

class DistanceFieldEffectInstancer final : public Rml::FontEffectInstancer {
public:
	// RmlUi's own instancer of the same name, whose effects draw bitmap faces; null for bevel and engrave.
	Rml::FontEffectInstancer* bitmap_instancer = nullptr;
	// Whether the game uses distance-field text; until it does, parse as RmlUi's own instancers.
	FontEngineDistanceField::DistanceFieldText distance_field_text;

	explicit DistanceFieldEffectInstancer(DistanceFieldEffect::Kind kind) : kind(kind)
	{
		using Kind = DistanceFieldEffect::Kind;
		const auto RegisterProperty = [this](const char* name, const char* value, bool length) -> Rml::PropertyDefinition& {
			auto& definition = Rml::FontEffectInstancer::RegisterProperty(name, value, length);
			names.emplace_back(name, definition.GetId());
			return definition;
		};
		switch (kind) {
			case Kind::Outline:
			case Kind::Blur:
				id_width = RegisterProperty("width", "1px", true).AddParser("length").GetId();
				id_color = RegisterProperty("color", "white", false).AddParser("color").GetId();
				RegisterShorthand("font-effect", "width, color", Rml::ShorthandType::FallThrough);
				break;
			case Kind::Glow:
				id_width = RegisterProperty("width-outline", "1px", true).AddParser("length").GetId();
				id_blur = RegisterProperty("width-blur", "-1px", true).AddParser("length").GetId();
				id_offset_x = RegisterProperty("offset-x", "0px", true).AddParser("length").GetId();
				id_offset_y = RegisterProperty("offset-y", "0px", true).AddParser("length").GetId();
				id_color = RegisterProperty("color", "white", false).AddParser("color").GetId();
				RegisterShorthand("font-effect", "width-outline, width-blur, offset-x, offset-y, color", Rml::ShorthandType::FallThrough);
				break;
			case Kind::Shadow:
				id_offset_x = RegisterProperty("offset-x", "0px", true).AddParser("length").GetId();
				id_offset_y = RegisterProperty("offset-y", "0px", true).AddParser("length").GetId();
				id_color = RegisterProperty("color", "white", false).AddParser("color").GetId();
				RegisterShorthand("offset", "offset-x, offset-y", Rml::ShorthandType::FallThrough);
				RegisterShorthand("font-effect", "offset-x, offset-y, color", Rml::ShorthandType::FallThrough);
				break;
			case Kind::Bevel:
			case Kind::Engrave:
				id_width = RegisterProperty("width", "0.06em", true).AddParser("length").GetId();
				id_color = RegisterProperty("color", "#ffffff99", false).AddParser("color").GetId();
				id_shade = RegisterProperty("shade-color", "#00000099", false).AddParser("color").GetId();
				RegisterShorthand("font-effect", "width, color, shade-color", Rml::ShorthandType::FallThrough);
				break;
		}
	}

	Rml::SharedPtr<Rml::FontEffect> InstanceFontEffect(const Rml::String& name, const Rml::PropertyDictionary& properties) override
	{
		using Kind = DistanceFieldEffect::Kind;
		// A game that does not use distance-field text gets RmlUi's own parse: no bevel or engrave,
		// and what RmlUi's instancer refuses is refused (below).
		const bool extended = distance_field_text && distance_field_text();
		if (!extended && bitmap_instancer == nullptr)
			return nullptr;
		auto effect = Rml::MakeShared<DistanceFieldEffect>();
		effect->kind = kind;
		bool em = false, other = false;
		const std::pair<Rml::PropertyId, DistanceFieldEffect::Length*> lengths[] = {
			{id_width, &effect->width}, {id_blur, &effect->blur}, {id_offset_x, &effect->offset_x}, {id_offset_y, &effect->offset_y}};
		for (const auto& [id, length]: lengths) {
			const LengthUnit unit = ReadLength(properties, id, *length);
			em = em || unit == LengthUnit::Em;
			other = other || unit == LengthUnit::Other;
		}
		// Bevel and engrave are new: they take px or em only. RmlUi makes an effect once for each
		// declaration, so this is said once for it.
		if (other && (kind == Kind::Bevel || kind == Kind::Engrave)) {
			Rml::Log::Message(Rml::Log::LT_WARNING, "font-effect: %s takes its lengths in px or em; the effect is left out.", name.c_str());
			return nullptr;
		}
		effect->distance_field = !other;
		if (id_shade != Rml::PropertyId::Invalid)
			effect->shade = properties.GetProperty(id_shade)->Get<Rml::Colourb>();
		effect->SetColour(properties.GetProperty(id_color)->Get<Rml::Colourb>());
		const bool front = (kind == Kind::Bevel || kind == Kind::Engrave);
		effect->SetLayer(front ? Rml::FontEffect::Layer::Front : Rml::FontEffect::Layer::Back);
		if (bitmap_instancer != nullptr) {
			// The same values under the bitmap instancer's own property ids.
			const Rml::PropertySpecification& spec = bitmap_instancer->GetPropertySpecification();
			Rml::PropertyDictionary values;
			for (const auto& [property_name, id] : names) {
				const Rml::Property* value = properties.GetProperty(id);
				const Rml::PropertyDefinition* definition = spec.GetProperty(property_name);
				if (value != nullptr && definition != nullptr)
					values.SetProperty(definition->GetId(), *value);
			}
			spec.SetPropertyDefaults(values);
			effect->bitmap = bitmap_instancer->InstanceFontEffect(name, values);
			// The declaration is taken or refused as RmlUi's own instancer takes it (it reads an em
			// length's number as px), so bitmap text is as before. For a game that uses distance-field
			// text, one it refuses with em lengths only is taken, as distance-field text reads em as
			// the text's size; bitmap text then draws none of the declaration (FontEngineSelect).
			if (!effect->bitmap) {
				if (!extended || !em || other)
					return nullptr;
				effect->bitmap_refused = true;
			}
		}
		return effect;
	}

private:
	DistanceFieldEffect::Kind kind;
	std::vector<std::pair<Rml::String, Rml::PropertyId>> names;
	Rml::PropertyId id_width = Rml::PropertyId::Invalid;
	Rml::PropertyId id_blur = Rml::PropertyId::Invalid;
	Rml::PropertyId id_offset_x = Rml::PropertyId::Invalid;
	Rml::PropertyId id_offset_y = Rml::PropertyId::Invalid;
	Rml::PropertyId id_color = Rml::PropertyId::Invalid;
	Rml::PropertyId id_shade = Rml::PropertyId::Invalid;
};

// Made at each start of RmlUi, whose property parsers they hold pointers to; its Factory keeps raw
// pointers to them until it shuts down, after the font engine.
std::unique_ptr<DistanceFieldEffectInstancer> instancers[6];

void RegisterInstancer(const char* name, DistanceFieldEffect::Kind kind, const FontEngineDistanceField::DistanceFieldText& distance_field_text)
{
	auto& instancer = instancers[size_t(kind)];
	Rml::FontEffectInstancer* previous = Rml::Factory::GetFontEffectInstancer(name);
	if (!instancer || previous != instancer.get()) { // not since this start yet
		instancer = std::make_unique<DistanceFieldEffectInstancer>(kind);
		instancer->bitmap_instancer = previous;
		Rml::Factory::RegisterFontEffectInstancer(name, instancer.get());
	}
	instancer->distance_field_text = distance_field_text;
}

// ---------------------------------------------------------------------------------------------
// Distance transform (Felzenszwalb and Huttenlocher, "Distance Transforms of Sampled Functions",
// 2012): squared Euclidean distance to the nearest zero, in two separable passes.

constexpr float FAR = 1e20f;

void DistanceTransform1D(const float* f, int n, float* d, int* v, float* z)
{
	int k = 0;
	v[0] = 0;
	z[0] = -std::numeric_limits<float>::infinity();
	z[1] = std::numeric_limits<float>::infinity();
	for (int q = 1; q < n; ++q) {
		float s = ((f[q] + float(q * q)) - (f[v[k]] + float(v[k] * v[k]))) / float(2 * q - 2 * v[k]);
		while (s <= z[k]) {
			--k;
			s = ((f[q] + float(q * q)) - (f[v[k]] + float(v[k] * v[k]))) / float(2 * q - 2 * v[k]);
		}
		++k;
		v[k] = q;
		z[k] = s;
		z[k + 1] = std::numeric_limits<float>::infinity();
	}
	k = 0;
	for (int q = 0; q < n; ++q) {
		while (z[k + 1] < float(q))
			++k;
		const float dq = float(q - v[k]);
		d[q] = dq * dq + f[v[k]];
	}
}

void DistanceTransform2D(std::vector<float>& grid, int width, int height)
{
	const int n = std::max(width, height);
	std::vector<float> f(n), d(n), z(n + 1);
	std::vector<int> v(n);
	for (int x = 0; x < width; ++x) {
		for (int y = 0; y < height; ++y)
			f[y] = grid[y * width + x];
		DistanceTransform1D(f.data(), height, d.data(), v.data(), z.data());
		for (int y = 0; y < height; ++y)
			grid[y * width + x] = d[y];
	}
	for (int y = 0; y < height; ++y) {
		DistanceTransform1D(&grid[y * width], width, d.data(), v.data(), z.data());
		std::copy_n(d.data(), width, &grid[y * width]);
	}
}

int FloorDiv(int a, int b) { return (a >= 0) ? a / b : -((-a + b - 1) / b); }
int CeilDiv(int a, int b) { return -FloorDiv(-a, b); }

// ---------------------------------------------------------------------------------------------
// Faces, glyphs and atlases

// One texture of a face's atlas.
struct Page {
	std::vector<Rml::byte> texels;
	int height = 0;
	int shelf_x = 0, shelf_y = 0, shelf_height = 0;
	bool dirty = false; // glyphs were added since the texture was made
	int textured_height = 0; // the texture's; 0 without one
	Rml::CallbackTextureSource texture;

	bool Place(int width, int box_height, int& x, int& y)
	{
		if (shelf_x + width > ATLAS_WIDTH) {
			shelf_y += shelf_height + 1;
			shelf_x = 0;
			shelf_height = 0;
		}
		if (shelf_y + box_height > ATLAS_MAX_HEIGHT)
			return false;
		if (shelf_y + box_height > height) {
			height = std::max(256, height);
			while (shelf_y + box_height > height)
				height *= 2;
			texels.resize(size_t(ATLAS_WIDTH) * size_t(height), 0);
		}
		x = shelf_x;
		y = shelf_y;
		shelf_x += width + 1;
		shelf_height = std::max(shelf_height, box_height);
		return true;
	}
};

struct Glyph {
	bool missing = false; // the face cannot draw this character: another face may
	float advance = 0.0f; // font units
	// The stored box in atlas texels at EM_TEXELS, from the pen position (x right, y up).
	int left = 0, top = 0, width = 0, height = 0;
	Page* page = nullptr; // none for a glyph without ink (a space)
	int page_x = 0, page_y = 0;
};

struct Face {
	FT_Face ft = nullptr;
	std::shared_ptr<const FontFile> file; // FreeType reads from it
	int face_index = 0, instance = 0;
	Rml::String name;
	float units_per_em = 1000.0f;

	std::unordered_map<Rml::Character, Glyph> glyphs;
	std::vector<std::unique_ptr<Page>> pages;

	~Face()
	{
		if (ft != nullptr)
			FT_Done_Face(ft);
	}
};

struct Handle {
	Face* face = nullptr;
	int size = 0;
	Rml::FontMetrics metrics = {};
};

struct EffectConfiguration {
	Rml::FontEffectList effects;
};

// Equality over what each effect draws. (RmlUi's fingerprints leave out a length's unit: 1px, 1em.)
bool SameEffects(const Rml::FontEffectList& a, const Rml::FontEffectList& b)
{
	return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
		const auto* effect = dynamic_cast<const DistanceFieldEffect*>(x.get());
		const auto* other = dynamic_cast<const DistanceFieldEffect*>(y.get());
		return effect != nullptr && other != nullptr ? effect->SameLook(*other) : x == y;
	});
}

struct FaceCloser {
	void operator()(FT_Face face) const { FT_Done_Face(face); }
};
using OpenFace = std::unique_ptr<FT_FaceRec_, FaceCloser>;

// A face, and of a variable font its named instance. Null when FreeType cannot read it.
OpenFace Open(FT_Library library, Rml::Span<const Rml::byte> data, int face_index, int instance)
{
	FT_Face face = nullptr;
	if (library == nullptr || FT_New_Memory_Face(library, data.data(), FT_Long(data.size()), (instance << 16) | face_index, &face) != 0)
		return nullptr;
	return OpenFace(face);
}

Rml::Style::FontWeight FaceWeight(FT_Face face)
{
	const auto* os2 = static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(face, ft_sfnt_os2));
	if (os2 != nullptr && os2->usWeightClass != 0)
		return Rml::Style::FontWeight(os2->usWeightClass);
	return (face->style_flags & FT_STYLE_FLAG_BOLD) ? Rml::Style::FontWeight::Bold : Rml::Style::FontWeight::Normal;
}

} // namespace

int FaceDistance(const FaceStyle& face, const Rml::String& family, Rml::Style::FontStyle style, Rml::Style::FontWeight weight)
{
	if (face.style != style || face.family != family)
		return std::numeric_limits<int>::max();
	return std::abs(int(face.weight) - int(weight));
}

struct FontEngineDistanceField::Impl {
	DistanceFieldTextureMaker make_texture;
	FT_Library library = nullptr;
	std::vector<std::unique_ptr<Face>> faces;
	std::vector<Face*> fallbacks;
	std::map<std::pair<Face*, int>, std::unique_ptr<Handle>> handles;
	std::vector<std::unique_ptr<EffectConfiguration>> effect_configurations;
	int version = 1;

	~Impl() { Clear(); }

	void Clear()
	{
		handles.clear();
		effect_configurations.clear();
		fallbacks.clear();
		faces.clear();
		if (library != nullptr) {
			FT_Done_FreeType(library);
			library = nullptr;
		}
	}

	int AddFace(std::shared_ptr<const FontFile> file, int face_index, int instance, const Rml::String& name)
	{
		for (size_t i = 0; i < faces.size(); ++i) {
			if (faces[i]->file == file && faces[i]->face_index == face_index && faces[i]->instance == instance)
				return int(i);
		}
		OpenFace ft = Open(library, file->bytes, face_index, instance);
		if (!ft || !FT_IS_SCALABLE(ft.get()))
			return -1;
		FT_Select_Charmap(ft.get(), FT_ENCODING_UNICODE);
		auto face = std::make_unique<Face>();
		face->ft = ft.release();
		face->file = std::move(file);
		face->face_index = face_index;
		face->instance = instance;
		face->name = name;
		face->units_per_em = float(std::max<int>(face->ft->units_per_EM, 1));
		faces.push_back(std::move(face));
		return int(faces.size()) - 1;
	}

	// Room for a glyph's box on the face's last page, else on a new one; null when no page could hold it.
	Page* Place(Face& face, int width, int height, int& x, int& y)
	{
		if (width > ATLAS_WIDTH || height > ATLAS_MAX_HEIGHT)
			return nullptr;
		const int last_height = face.pages.empty() ? 0 : face.pages.back()->height;
		if (face.pages.empty() || !face.pages.back()->Place(width, height, x, y)) {
			face.pages.push_back(std::make_unique<Page>());
			face.pages.back()->Place(width, height, x, y);
		}
		Page& page = *face.pages.back();
		if (page.height != last_height)
			// With a full mip chain, a third more again on the GPU.
			Rml::Log::Message(Rml::Log::LT_INFO, "Distance-field atlas of '%s', page %d: %dx%d, %d KiB with mipmaps.", face.name.c_str(),
				int(face.pages.size()), ATLAS_WIDTH, page.height, int(page.texels.size() * 4 / 3 / 1024));
		return &page;
	}

	// The glyph for a character, its distance field drawn into the face's atlas on first use;
	// null if the face cannot draw the character.
	const Glyph* FindGlyph(Face& face, Rml::Character character)
	{
		auto it = face.glyphs.find(character);
		if (it == face.glyphs.end()) {
			Glyph glyph;
			glyph.missing = !MakeGlyph(face, character, glyph);
			it = face.glyphs.emplace(character, glyph).first;
		}
		return it->second.missing ? nullptr : &it->second;
	}

	bool MakeGlyph(Face& face, Rml::Character character, Glyph& glyph)
	{
		FT_Face ft = face.ft;
		const FT_UInt index = FT_Get_Char_Index(ft, FT_ULong(character));
		if (index == 0 || FT_Load_Glyph(ft, index, FT_LOAD_NO_SCALE) != 0)
			return false;
		glyph.advance = float(ft->glyph->metrics.horiAdvance);

		if (FT_Set_Pixel_Sizes(ft, 0, EM_TEXELS * SUPERSAMPLE) != 0 ||
			FT_Load_Glyph(ft, index, FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP) != 0 ||
			FT_Render_Glyph(ft->glyph, FT_RENDER_MODE_NORMAL) != 0)
			return false;
		// Before version 2.9 FreeType gives a variable font's unscaled advance in its default weight,
		// unless the font has an HVAR table. The scaled one, in 1/64 pixel, is always of the instance.
		if (face.instance != 0)
			glyph.advance = float(ft->glyph->metrics.horiAdvance) * face.units_per_em / float(64 * EM_TEXELS * SUPERSAMPLE);
		const FT_Bitmap& bitmap = ft->glyph->bitmap;
		if (bitmap.width == 0 || bitmap.rows == 0)
			return true;
		if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY)
			return false;
		if (!DrawGlyph(face, glyph, bitmap, ft->glyph->bitmap_left, ft->glyph->bitmap_top)) {
			Rml::Log::Message(Rml::Log::LT_WARNING, "Distance-field font '%s': character U+%04X is too large for an atlas.",
				face.name.c_str(), unsigned(character));
			return false;
		}
		return true;
	}

	bool DrawGlyph(Face& face, Glyph& glyph, const FT_Bitmap& bitmap, int bitmap_left, int bitmap_top)
	{
		const int bw = int(bitmap.width), bh = int(bitmap.rows);
		const int left = FloorDiv(bitmap_left, SUPERSAMPLE) - SPREAD;
		const int right = CeilDiv(bitmap_left + bw, SUPERSAMPLE) + SPREAD;
		const int top = CeilDiv(bitmap_top, SUPERSAMPLE) + SPREAD;
		const int bottom = FloorDiv(bitmap_top - bh, SUPERSAMPLE) - SPREAD;
		const int width = right - left, height = top - bottom;

		int page_x = 0, page_y = 0;
		Page* page = Place(face, width, height, page_x, page_y);
		if (page == nullptr)
			return false;

		// The fine grid covers the stored box; the bitmap sits in it at its own offset.
		const int fw = width * SUPERSAMPLE, fh = height * SUPERSAMPLE;
		const int ox = bitmap_left - left * SUPERSAMPLE, oy = top * SUPERSAMPLE - bitmap_top;
		std::vector<bool> inside(size_t(fw) * fh, false);
		for (int y = 0; y < bh; ++y) {
			const unsigned char* row = bitmap.buffer + std::ptrdiff_t(y) * bitmap.pitch;
			for (int x = 0; x < bw; ++x)
				inside[size_t(oy + y) * fw + (ox + x)] = row[x] >= 128;
		}
		std::vector<float> to_inside(inside.size()), to_outside(inside.size());
		for (size_t i = 0; i < inside.size(); ++i) {
			to_inside[i] = inside[i] ? 0.0f : FAR;
			to_outside[i] = inside[i] ? FAR : 0.0f;
		}
		DistanceTransform2D(to_inside, fw, fh);
		DistanceTransform2D(to_outside, fw, fh);
		auto signed_distance = [&](int x, int y) {
			const size_t i = size_t(y) * fw + x;
			return inside[i] ? std::sqrt(to_outside[i]) - 0.5f : -(std::sqrt(to_inside[i]) - 0.5f);
		};

		// Each stored texel: the mean of the four fine samples around its centre, in texels.
		const int c = SUPERSAMPLE / 2 - 1;
		for (int ty = 0; ty < height; ++ty) {
			for (int tx = 0; tx < width; ++tx) {
				const int fx = tx * SUPERSAMPLE + c, fy = ty * SUPERSAMPLE + c;
				const float mean = 0.25f * (signed_distance(fx, fy) + signed_distance(fx + 1, fy) + signed_distance(fx, fy + 1) +
					signed_distance(fx + 1, fy + 1));
				const float value = 128.0f + (mean / SUPERSAMPLE) * (127.0f / SPREAD);
				page->texels[size_t(page_y + ty) * ATLAS_WIDTH + (page_x + tx)] = Rml::byte(std::clamp(std::lround(value), 0L, 255L));
			}
		}

		glyph.left = left;
		glyph.top = top;
		glyph.width = width;
		glyph.height = height;
		glyph.page = page;
		glyph.page_x = page_x;
		glyph.page_y = page_y;
		page->dirty = true;
		return true;
	}

	// A character's glyph in the face, else in a fallback face.
	std::pair<Face*, const Glyph*> Find(Face& face, Rml::Character character)
	{
		if (const Glyph* glyph = FindGlyph(face, character))
			return {&face, glyph};
		for (Face* fallback : fallbacks) {
			if (fallback == &face)
				continue;
			if (const Glyph* glyph = FindGlyph(*fallback, character))
				return {fallback, glyph};
		}
		return {nullptr, nullptr};
	}

	// What draws a character: its glyph, else, as in RmlUi's bitmap engine, U+FFFD of a face, else an
	// empty box. Nothing for a control character.
	std::pair<Face*, const Glyph*> Resolve(Face& face, Rml::Character character)
	{
		const auto found = Find(face, character);
		const char32_t code = char32_t(character);
		if (found.second != nullptr || code < 0x20 || (code >= 0x7F && code <= 0x9F))
			return found;
		if (const auto replacement = Find(face, Rml::Character::Replacement); replacement.second != nullptr)
			return replacement;
		return {&face, &Box(face)};
	}

	// A box a third of an em wide and two thirds high on the baseline, as RmlUi's bitmap engine draws.
	const Glyph& Box(Face& face)
	{
		constexpr Rml::Character key = Rml::Character(0x110000); // past every character
		auto it = face.glyphs.find(key);
		if (it != face.glyphs.end())
			return it->second;
		Glyph glyph;
		glyph.advance = face.units_per_em * 13.0f / 30.0f;
		constexpr int em = EM_TEXELS * SUPERSAMPLE;
		constexpr int width = em / 3, height = em * 2 / 3, stroke = em / 16;
		std::vector<unsigned char> pixels(size_t(width) * height, 0);
		for (int y = 0; y < height; ++y) {
			for (int x = 0; x < width; ++x) {
				const bool edge = x < stroke || x >= width - stroke || y < stroke || y >= height - stroke;
				pixels[size_t(y) * width + x] = edge ? 255 : 0;
			}
		}
		FT_Bitmap bitmap{};
		bitmap.rows = height;
		bitmap.width = width;
		bitmap.pitch = width;
		bitmap.buffer = pixels.data();
		bitmap.num_grays = 256;
		bitmap.pixel_mode = FT_PIXEL_MODE_GRAY;
		DrawGlyph(face, glyph, bitmap, em / 20, height); // drawn without ink if the atlas is full
		return face.glyphs.emplace(key, glyph).first->second;
	}

	float Kerning(Face& face, Rml::Character left, Rml::Character right) const
	{
		if (left == Rml::Character::Null || !FT_HAS_KERNING(face.ft))
			return 0.0f;
		FT_Vector kerning;
		if (FT_Get_Kerning(face.ft, FT_Get_Char_Index(face.ft, FT_ULong(left)), FT_Get_Char_Index(face.ft, FT_ULong(right)), FT_KERNING_UNSCALED,
				&kerning) != 0)
			return 0.0f;
		return float(kerning.x);
	}

	// The texture of an atlas page, made again after glyphs were added. Meshes of `mesh_list` drawn
	// with the one it replaces (the earlier lines of an element) go over to it, their coordinates
	// rescaled where the page also grew. (The packed ones are 2n + a share of the height, 0 to 1.)
	Rml::Texture PageTexture(Page& page, Rml::RenderManager& render_manager, Rml::TexturedMeshList& mesh_list)
	{
		if (!page.dirty)
			return page.texture.GetTexture(render_manager);

		page.dirty = false;
		++version;
		Page* source = &page;
		auto make = make_texture;
		Rml::CallbackTextureSource texture([source, make](const Rml::CallbackTextureInterface& texture_interface) -> bool {
			const Rml::Vector2i dimensions(ATLAS_WIDTH, source->height);
			const Rml::TextureHandle handle = make(source->texels, dimensions, float(SPREAD));
			if (!handle)
				return false;
			texture_interface.SetTextureHandle(handle, dimensions);
			return true;
		});
		const Rml::Texture made = texture.GetTexture(render_manager);
		if (page.textured_height > 0) {
			const Rml::Texture replaced = page.texture.GetTexture(render_manager);
			const float shrink = float(page.textured_height) / float(page.height);
			for (Rml::TexturedMesh& mesh : mesh_list) {
				if (!(mesh.texture == replaced))
					continue;
				mesh.texture = made;
				if (page.textured_height == page.height)
					continue;
				for (Rml::Vertex& vertex : mesh.mesh.vertices) {
					const float code = 2.0f * std::floor(vertex.tex_coord.y * 0.5f);
					vertex.tex_coord.y = code + (vertex.tex_coord.y - code) * shrink;
				}
			}
		}
		page.texture = std::move(texture);
		page.textured_height = page.height;
		return made;
	}

	// Walks the string as the layout does: kerning, advances and letter spacing; calls `visit` with
	// each glyph's face, glyph and pen position. Returns the width in pixels.
	template<typename Visit>
	float Walk(Handle& handle, Rml::StringView string, const Rml::TextShapingContext& shaping, Rml::Character prior, Visit&& visit)
	{
		const bool kerning = shaping.font_kerning != Rml::Style::FontKerning::None;
		float pen = 0.0f;
		Face* prior_face = nullptr;
		for (auto it = Rml::StringIteratorU8(string); it; ++it) {
			const Rml::Character character = *it;
			auto [face, glyph] = Resolve(*handle.face, character);
			if (glyph == nullptr)
				continue;
			const float scale = float(handle.size) / face->units_per_em;
			if (kerning && (prior_face == face || prior_face == nullptr))
				pen += Kerning(*face, prior, character) * scale;
			visit(*face, *glyph, pen);
			pen += glyph->advance * scale + shaping.letter_spacing;
			prior = character;
			prior_face = face;
		}
		return std::max(pen, 0.0f);
	}
};

FontEngineDistanceField::FontEngineDistanceField(DistanceFieldTextureMaker make_texture) : impl(std::make_unique<Impl>())
{
	impl->make_texture = std::move(make_texture);
}

FontEngineDistanceField::~FontEngineDistanceField() = default;

void FontEngineDistanceField::Initialize()
{
	if (impl->library == nullptr && FT_Init_FreeType(&impl->library) != 0)
		Rml::Log::Message(Rml::Log::LT_ERROR, "Distance-field fonts: FreeType did not initialise.");
}

void FontEngineDistanceField::Shutdown()
{
	impl->Clear();
}

std::vector<FoundFace> FontEngineDistanceField::FindFaces(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family,
	Rml::Style::FontStyle style, Rml::Style::FontWeight weight) const
{
	using Rml::Style::FontWeight;
	OpenFace face = Open(impl->library, data, face_index, 0);
	if (!face)
		return {};

	std::vector<FoundFace> found;
	FT_MM_Var* variable = nullptr;
	if (FT_Get_MM_Var(face.get(), &variable) == 0) {
		// One instance for each weight: of several widths, the nearest to the regular one.
		FT_UInt weight_axis = 0, width_axis = 1;
		for (FT_UInt i = 0; i < variable->num_axis; ++i) {
			if (variable->axis[i].tag == FT_MAKE_TAG('w', 'g', 'h', 't'))
				weight_axis = i;
			else if (variable->axis[i].tag == FT_MAKE_TAG('w', 'd', 't', 'h'))
				width_axis = i;
		}
		struct Instance {
			int weight, width, number;
		};
		std::vector<Instance> instances;
		for (FT_UInt i = 0; i < variable->num_namedstyles; ++i) {
			const FT_Fixed* coords = variable->namedstyle[i].coords;
			const int instance_weight = weight_axis < variable->num_axis ? int(coords[weight_axis] / 0x10000) : 0;
			const int instance_width = width_axis < variable->num_axis ? int(coords[width_axis] / 0x10000) : 0;
			instances.push_back({instance_weight != 0 ? instance_weight : int(FontWeight::Normal), instance_width != 0 ? instance_width : 100, int(i) + 1});
		}
#if FREETYPE_MAJOR > 2 || (FREETYPE_MAJOR == 2 && FREETYPE_MINOR >= 9)
		FT_Done_MM_Var(impl->library, variable);
#else
		std::free(variable);
#endif
		std::stable_sort(instances.begin(), instances.end(), [](const Instance& a, const Instance& b) {
			const int a_off = std::abs(a.width - 100), b_off = std::abs(b.width - 100);
			return std::tie(a.weight, a_off, a.width) < std::tie(b.weight, b_off, b.width);
		});
		for (const Instance& instance : instances) {
			if ((weight == FontWeight::Auto || weight == FontWeight(instance.weight)) &&
				(found.empty() || found.back().match.weight != FontWeight(instance.weight)))
				found.push_back({{family, style, FontWeight(instance.weight)}, instance.number});
		}
		if (!instances.empty() && found.empty())
			return {}; // without the weight asked for
		if (!found.empty() && !(face = Open(impl->library, data, face_index, found.front().instance)))
			return {};
	}
	if (found.empty())
		found.push_back({{family, style, weight == FontWeight::Auto ? FaceWeight(face.get()) : weight}, 0});

	for (FoundFace& each : found) {
		if (family.empty()) {
			each.match.family = face->family_name != nullptr ? face->family_name : "";
			each.match.style = (face->style_flags & FT_STYLE_FLAG_ITALIC) ? Rml::Style::FontStyle::Italic : Rml::Style::FontStyle::Normal;
		}
		each.match.family = Rml::StringUtilities::ToLower(each.match.family);
	}
	return found;
}

int FontEngineDistanceField::AddFace(std::shared_ptr<const FontFile> file, int face_index, int instance, const Rml::String& name)
{
	return impl->AddFace(std::move(file), face_index, instance, name);
}

void FontEngineDistanceField::AddFallback(int face)
{
	Face* fallback = impl->faces[size_t(face)].get();
	if (std::find(impl->fallbacks.begin(), impl->fallbacks.end(), fallback) == impl->fallbacks.end())
		impl->fallbacks.push_back(fallback);
}

Rml::FontFaceHandle FontEngineDistanceField::GetFaceHandle(int face, int size)
{
	if (size <= 0)
		return 0;
	Face* best = impl->faces[size_t(face)].get();
	auto& slot = impl->handles[{best, size}];
	if (!slot) {
		slot = std::make_unique<Handle>();
		slot->face = best;
		slot->size = size;
		FT_Face ft = best->ft;
		const float scale = float(size) / best->units_per_em;
		Rml::FontMetrics& metrics = slot->metrics;
		metrics.size = size;
		metrics.ascent = float(ft->ascender) * scale;
		metrics.descent = -float(ft->descender) * scale;
		metrics.line_spacing = float(ft->height) * scale;
		metrics.underline_position = -float(ft->underline_position) * scale;
		metrics.underline_thickness = std::max(float(ft->underline_thickness) * scale, 1.0f);
		const auto* os2 = static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(ft, ft_sfnt_os2));
		if (os2 != nullptr && os2->version >= 2 && os2->sxHeight > 0)
			metrics.x_height = float(os2->sxHeight) * scale;
		else if (FT_Load_Char(ft, 'x', FT_LOAD_NO_SCALE) == 0)
			metrics.x_height = float(ft->glyph->metrics.height) * scale;
		else
			metrics.x_height = 0.5f * metrics.line_spacing;
		metrics.has_ellipsis = FT_Get_Char_Index(ft, 0x2026) != 0;
	}
	return reinterpret_cast<Rml::FontFaceHandle>(slot.get());
}

Rml::FontEffectsHandle FontEngineDistanceField::PrepareFontEffects(Rml::FontFaceHandle, const Rml::FontEffectList& font_effects)
{
	if (font_effects.empty())
		return 0;
	auto& configurations = impl->effect_configurations;
	for (size_t i = 0; i < configurations.size(); ++i) {
		if (SameEffects(configurations[i]->effects, font_effects))
			return Rml::FontEffectsHandle(i + 1);
	}
	auto configuration = std::make_unique<EffectConfiguration>();
	configuration->effects = font_effects;
	configurations.push_back(std::move(configuration));
	return Rml::FontEffectsHandle(configurations.size());
}

const Rml::FontMetrics& FontEngineDistanceField::GetFontMetrics(Rml::FontFaceHandle handle)
{
	return reinterpret_cast<Handle*>(handle)->metrics;
}

int FontEngineDistanceField::GetStringWidth(Rml::FontFaceHandle handle, Rml::StringView string,
	const Rml::TextShapingContext& text_shaping_context, Rml::Character prior_character)
{
	auto& face_handle = *reinterpret_cast<Handle*>(handle);
	return int(std::lround(impl->Walk(face_handle, string, text_shaping_context, prior_character, [](Face&, const Glyph&, float) {})));
}

int FontEngineDistanceField::GenerateString(Rml::RenderManager& render_manager, Rml::FontFaceHandle face_handle,
	Rml::FontEffectsHandle font_effects_handle, Rml::StringView string, Rml::Vector2f position, Rml::ColourbPremultiplied colour,
	float opacity, const Rml::TextShapingContext& text_shaping_context, Rml::TexturedMeshList& mesh_list)
{
	auto& handle = *reinterpret_cast<Handle*>(face_handle);

	struct Drawn {
		const Glyph* glyph;
		float pen;
		size_t atlas; // into `atlases`
	};
	struct Atlas {
		Page* page;
		size_t mesh; // in each pass's run of meshes
	};
	std::vector<Drawn> drawn;
	std::vector<Atlas> atlases;
	// Draws any new glyphs first, so every page is complete before its texture is taken.
	const float width = impl->Walk(handle, string, text_shaping_context, Rml::Character::Null, [&](Face&, const Glyph& glyph, float pen) {
		if (glyph.page == nullptr)
			return;
		size_t atlas = 0;
		while (atlas < atlases.size() && atlases[atlas].page != glyph.page)
			++atlas;
		if (atlas == atlases.size())
			atlases.push_back({glyph.page, 0});
		drawn.push_back({&glyph, pen, atlas});
	});

	// The passes over the string, back to front: kind and widths are packed into the texture
	// coordinates as the renderer's distance-field program reads them (RmlUi_Renderer_GL3_Recoil.cpp).
	struct Pass {
		int kind, a, b;
		Rml::Vector2f offset;
		Rml::ColourbPremultiplied colour;
	};
	std::vector<Pass> passes;

	const float size = float(handle.size);
	const float texels_per_px = float(EM_TEXELS) / size;
	auto texels = [&](float px, float limit) { return std::clamp(px * texels_per_px, 0.0f, limit); };

	using Kind = DistanceFieldEffect::Kind;
	auto effect_passes = [&](Rml::FontEffect::Layer layer) {
		if (font_effects_handle == 0)
			return;
		const auto& configuration = *impl->effect_configurations[size_t(font_effects_handle) - 1];
		for (const auto& base_effect : configuration.effects) {
			const auto* effect = dynamic_cast<const DistanceFieldEffect*>(base_effect.get());
			if (effect == nullptr || effect->GetLayer() != layer)
				continue;
			if (!effect->distance_field) {
				if (!std::exchange(effect->said, true))
					Rml::Log::Message(Rml::Log::LT_WARNING, "font-effect: distance-field text takes effect lengths in px or em; the effect is left out.");
				continue;
			}
			const Rml::ColourbPremultiplied effect_colour = effect->GetColour().ToPremultiplied(opacity);
			const Rml::Vector2f offset(effect->offset_x.Px(size), effect->offset_y.Px(size));
			// The widest band the packed coordinates hold, in atlas texels.
			const float reach = 63.0f / 4.0f;
			switch (effect->kind) {
				case Kind::Outline:
					passes.push_back({1, 0, int(std::lround(4.0f * texels(effect->width.Px(size), reach))), {}, effect_colour});
					break;
				case Kind::Glow: {
					const float grow = texels(effect->width.Px(size), 7.0f);
					const float blur_px = effect->blur.value < 0.0f ? effect->width.Px(size) : effect->blur.Px(size);
					passes.push_back({2, int(std::lround(grow)), int(std::lround(4.0f * texels(blur_px, reach - grow))), offset, effect_colour});
					break;
				}
				case Kind::Shadow:
					passes.push_back({0, 0, 0, offset, effect_colour});
					break;
				case Kind::Blur:
					passes.push_back({2, 0, int(std::lround(4.0f * texels(effect->width.Px(size), reach))), {}, effect_colour});
					break;
				case Kind::Bevel:
				case Kind::Engrave: {
					const int cut = effect->kind == Kind::Engrave ? 1 : 0;
					const int band = int(std::lround(4.0f * texels(effect->width.Px(size), reach)));
					passes.push_back({3, cut, band, {}, effect_colour});
					passes.push_back({4, cut, band, {}, effect->shade.ToPremultiplied(opacity)});
					break;
				}
			}
		}
	};
	effect_passes(Rml::FontEffect::Layer::Back);
	passes.push_back({0, 0, 0, {}, colour});
	effect_passes(Rml::FontEffect::Layer::Front);

	// RmlUi hands one list to every line of an element. As in its own engine the list holds a mesh per
	// pass and texture, a pass after the other, so one line's outline never covers another line's
	// letters. A page that first appears in a later line gets its mesh in every pass.
	for (Atlas& atlas : atlases) {
		const Rml::Texture texture = impl->PageTexture(*atlas.page, render_manager, mesh_list);
		const size_t run = mesh_list.size() / passes.size();
		while (atlas.mesh < run && !(mesh_list[atlas.mesh].texture == texture))
			++atlas.mesh;
		if (atlas.mesh == run) {
			for (size_t p = passes.size(); p > 0; --p) {
				const auto added = mesh_list.emplace(mesh_list.begin() + std::ptrdiff_t(p * run));
				added->texture = texture;
			}
		}
	}

	const size_t run = mesh_list.size() / passes.size();
	const float scale = size / float(EM_TEXELS);
	const Rml::Vector2f origin = position.Round();
	for (size_t p = 0; p < passes.size(); ++p) {
		const Pass& pass = passes[p];
		const float code_u = 2.0f * float(pass.kind + 8 * std::clamp(pass.a, 0, 7));
		const float code_v = 2.0f * float(std::clamp(pass.b, 0, 63));
		for (const auto& [glyph, pen, atlas] : drawn) {
			const Rml::Vector2f top_left(origin.x + pass.offset.x + pen + float(glyph->left) * scale,
				origin.y + pass.offset.y - float(glyph->top) * scale);
			const Rml::Vector2f dimensions(float(glyph->width) * scale, float(glyph->height) * scale);
			const float page_height = float(glyph->page->height);
			const Rml::Vector2f uv0(float(glyph->page_x) / ATLAS_WIDTH + code_u, float(glyph->page_y) / page_height + code_v);
			const Rml::Vector2f uv1(float(glyph->page_x + glyph->width) / ATLAS_WIDTH + code_u,
				float(glyph->page_y + glyph->height) / page_height + code_v);
			Rml::MeshUtilities::GenerateQuad(mesh_list[p * run + atlases[atlas].mesh].mesh, top_left, dimensions, pass.colour, uv0, uv1);
		}
	}
	return int(std::lround(width));
}

int FontEngineDistanceField::GetVersion(Rml::FontFaceHandle)
{
	return impl->version;
}

void FontEngineDistanceField::ReleaseFontResources()
{
	for (auto& face : impl->faces) {
		for (auto& page : face->pages) {
			page->texture = Rml::CallbackTextureSource();
			page->textured_height = 0;
			page->dirty = true;
		}
	}
	++impl->version;
}

bool FontEngineDistanceField::RefusedForBitmapText(const Rml::FontEffectList& font_effects)
{
	for (const auto& base_effect : font_effects) {
		const auto* effect = dynamic_cast<const DistanceFieldEffect*>(base_effect.get());
		if (effect != nullptr && effect->bitmap_refused) {
			if (!std::exchange(effect->said_bitmap, true))
				Rml::Log::Message(Rml::Log::LT_WARNING, "font-effect: bitmap text does not take this declaration's lengths in em; it is left out.");
			return true;
		}
	}
	return false;
}

void FontEngineDistanceField::RegisterEffects(DistanceFieldText distance_field_text)
{
	RegisterInstancer("outline", DistanceFieldEffect::Kind::Outline, distance_field_text);
	RegisterInstancer("glow", DistanceFieldEffect::Kind::Glow, distance_field_text);
	RegisterInstancer("shadow", DistanceFieldEffect::Kind::Shadow, distance_field_text);
	RegisterInstancer("blur", DistanceFieldEffect::Kind::Blur, distance_field_text);
	RegisterEffectNames(std::move(distance_field_text));
}

void FontEngineDistanceField::RegisterEffectNames(DistanceFieldText distance_field_text)
{
	RegisterInstancer("bevel", DistanceFieldEffect::Kind::Bevel, distance_field_text);
	RegisterInstancer("engrave", DistanceFieldEffect::Kind::Engrave, distance_field_text);
}

} // namespace RmlGui

#endif // HEADLESS
