/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Drawn text only: the headless engine has no textures to draw it with, nor FreeType.
#ifndef HEADLESS

#include "FontEngineDistanceField.h"

#include <RmlUi/Core/CallbackTexture.h>
#include <RmlUi/Core/Core.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FileInterface.h>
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
#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <unordered_map>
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
	};

	Kind kind = Kind::Outline;
	Length width, blur, offset_x, offset_y;
	Rml::Colourb shade;
	// The same effect from RmlUi's own instancer, for faces the bitmap engine draws (FontEngineSelect):
	// it makes their effect glyph textures. None for bevel and engrave, which bitmap text does not draw.
	Rml::SharedPtr<Rml::FontEffect> bitmap;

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

DistanceFieldEffect::Length ReadLength(const Rml::PropertyDictionary& properties, Rml::PropertyId id)
{
	const Rml::Property* property = properties.GetProperty(id);
	if (property == nullptr)
		return {};
	return {property->Get<float>(), property->unit == Rml::Unit::EM};
}

class DistanceFieldEffectInstancer final : public Rml::FontEffectInstancer {
public:
	// RmlUi's own instancer of the same name, whose effects draw bitmap faces; null for bevel and engrave.
	Rml::FontEffectInstancer* bitmap_instancer = nullptr;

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
		auto effect = Rml::MakeShared<DistanceFieldEffect>();
		effect->kind = kind;
		if (id_width != Rml::PropertyId::Invalid)
			effect->width = ReadLength(properties, id_width);
		if (id_blur != Rml::PropertyId::Invalid)
			effect->blur = ReadLength(properties, id_blur);
		if (id_offset_x != Rml::PropertyId::Invalid)
			effect->offset_x = ReadLength(properties, id_offset_x);
		if (id_offset_y != Rml::PropertyId::Invalid)
			effect->offset_y = ReadLength(properties, id_offset_y);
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

void RegisterInstancer(const char* name, DistanceFieldEffect::Kind kind)
{
	auto& instancer = instancers[size_t(kind)];
	Rml::FontEffectInstancer* previous = Rml::Factory::GetFontEffectInstancer(name);
	if (instancer && previous == instancer.get())
		return; // since this start already
	instancer = std::make_unique<DistanceFieldEffectInstancer>(kind);
	instancer->bitmap_instancer = previous;
	Rml::Factory::RegisterFontEffectInstancer(name, instancer.get());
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
	bool textured = false;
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
	std::vector<Rml::byte> data;
	FaceStyle match;
	bool fallback = false;
	// Only a source of glyphs other faces lack: its family is the bitmap engine's (FontEngineSelect).
	bool glyphs_only = false;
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
	std::vector<size_t> fingerprints;
};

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
	std::map<std::pair<Face*, int>, std::unique_ptr<Handle>> handles;
	std::vector<std::unique_ptr<EffectConfiguration>> effect_configurations;
	int version = 1;

	~Impl() { Clear(); }

	void Clear()
	{
		handles.clear();
		effect_configurations.clear();
		faces.clear();
		if (library != nullptr) {
			FT_Done_FreeType(library);
			library = nullptr;
		}
	}

	bool AddFace(std::vector<Rml::byte> bytes, int face_index, const Rml::String& family, Rml::Style::FontStyle style,
		Rml::Style::FontWeight weight, bool fallback, const Rml::String& source, bool glyphs_only = false)
	{
		if (library == nullptr && FT_Init_FreeType(&library) != 0) {
			Rml::Log::Message(Rml::Log::LT_ERROR, "Distance-field fonts: FreeType did not initialise.");
			return false;
		}
		auto face = std::make_unique<Face>();
		face->data = std::move(bytes);
		if (FT_New_Memory_Face(library, face->data.data(), FT_Long(face->data.size()), face_index, &face->ft) != 0) {
			Rml::Log::Message(Rml::Log::LT_ERROR, "Distance-field fonts: could not load font face '%s'.", source.c_str());
			face->ft = nullptr;
			return false;
		}
		if (!FT_IS_SCALABLE(face->ft)) {
			if (!glyphs_only)
				Rml::Log::Message(Rml::Log::LT_ERROR, "Distance-field fonts: '%s' has no outlines.", source.c_str());
			return false;
		}
		FT_Select_Charmap(face->ft, FT_ENCODING_UNICODE);
		face->match.family = Rml::StringUtilities::ToLower(family.empty() ? Rml::String(face->ft->family_name ? face->ft->family_name : "") : family);
		const bool italic = (face->ft->style_flags & FT_STYLE_FLAG_ITALIC) != 0;
		face->match.style = family.empty() ? (italic ? Rml::Style::FontStyle::Italic : Rml::Style::FontStyle::Normal) : style;
		face->match.weight = (weight == Rml::Style::FontWeight::Auto) ? FaceWeight(face->ft) : weight;
		face->fallback = fallback;
		face->glyphs_only = glyphs_only;
		face->units_per_em = float(std::max<int>(face->ft->units_per_EM, 1));
		Rml::Log::Message(Rml::Log::LT_INFO, "Distance-field font face '%s' (%s, weight %d)%s.", face->match.family.c_str(), source.c_str(),
			int(face->match.weight), glyphs_only ? ", fallback glyphs only" : (fallback ? ", fallback" : ""));
		faces.push_back(std::move(face));
		return true;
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
			Rml::Log::Message(Rml::Log::LT_INFO, "Distance-field atlas of '%s', page %d: %dx%d, %d KiB with mipmaps.", face.match.family.c_str(),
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
		const FT_Bitmap& bitmap = ft->glyph->bitmap;
		if (bitmap.width == 0 || bitmap.rows == 0)
			return true;
		if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY)
			return false;
		if (!DrawGlyph(face, glyph, bitmap, ft->glyph->bitmap_left, ft->glyph->bitmap_top)) {
			Rml::Log::Message(Rml::Log::LT_WARNING, "Distance-field font '%s': character U+%04X is too large for an atlas.",
				face.match.family.c_str(), unsigned(character));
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
	std::pair<Face*, const Glyph*> Resolve(Face& face, Rml::Character character)
	{
		if (const Glyph* glyph = FindGlyph(face, character))
			return {&face, glyph};
		for (auto& fallback : faces) {
			if (!fallback->fallback || fallback.get() == &face)
				continue;
			if (const Glyph* glyph = FindGlyph(*fallback, character))
				return {fallback.get(), glyph};
		}
		return {nullptr, nullptr};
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
	// with the one it replaces (the earlier lines of an element) go over to it. Where the page also
	// grew, their coordinates are for its old height until the new version has RmlUi generate them
	// again, next frame; text measured before it is generated, as RmlUi's is, does not get here.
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
		if (page.textured) {
			const Rml::Texture replaced = page.texture.GetTexture(render_manager);
			for (Rml::TexturedMesh& mesh : mesh_list) {
				if (mesh.texture == replaced)
					mesh.texture = made;
			}
		}
		page.texture = std::move(texture);
		page.textured = true;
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

const FaceStyle& FontEngineDistanceField::LastFace() const
{
	return impl->faces.back()->match;
}

void FontEngineDistanceField::LoadFallbackGlyphs(Rml::Span<const Rml::byte> data, int face_index)
{
	impl->AddFace(std::vector<Rml::byte>(data.begin(), data.end()), face_index, "", Rml::Style::FontStyle::Normal,
		Rml::Style::FontWeight::Auto, true, "fallback", true);
}

bool FontEngineDistanceField::LoadFontFace(const Rml::String& file_name, int face_index, bool fallback_face, Rml::Style::FontWeight weight)
{
	Rml::FileInterface* files = Rml::GetFileInterface();
	Rml::FileHandle file = files->Open(file_name);
	if (!file) {
		Rml::Log::Message(Rml::Log::LT_ERROR, "Distance-field fonts: could not open '%s'.", file_name.c_str());
		return false;
	}
	std::vector<Rml::byte> bytes(files->Length(file));
	const size_t read = files->Read(bytes.data(), bytes.size(), file);
	files->Close(file);
	if (read != bytes.size())
		return false;
	return impl->AddFace(std::move(bytes), face_index, "", Rml::Style::FontStyle::Normal, weight, fallback_face, file_name);
}

bool FontEngineDistanceField::LoadFontFace(Rml::Span<const Rml::byte> data, int face_index, const Rml::String& family,
	Rml::Style::FontStyle style, Rml::Style::FontWeight weight, bool fallback_face)
{
	return impl->AddFace(std::vector<Rml::byte>(data.begin(), data.end()), face_index, family, style, weight, fallback_face, family);
}

Rml::FontFaceHandle FontEngineDistanceField::GetFontFaceHandle(const Rml::String& family, Rml::Style::FontStyle style,
	Rml::Style::FontWeight weight, int size)
{
	Face* best = nullptr;
	int best_distance = std::numeric_limits<int>::max();
	for (auto& face : impl->faces) {
		if (face->glyphs_only)
			continue;
		const int distance = FaceDistance(face->match, family, style, weight);
		if (distance < best_distance) {
			best = face.get();
			best_distance = distance;
		}
	}
	if (best == nullptr || size <= 0)
		return 0;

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
	std::vector<size_t> fingerprints;
	for (const auto& effect : font_effects)
		fingerprints.push_back(effect->GetFingerprint());
	auto& configurations = impl->effect_configurations;
	for (size_t i = 0; i < configurations.size(); ++i) {
		if (configurations[i]->fingerprints == fingerprints)
			return Rml::FontEffectsHandle(i + 1);
	}
	auto configuration = std::make_unique<EffectConfiguration>();
	configuration->effects = font_effects;
	configuration->fingerprints = std::move(fingerprints);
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
			page->textured = false;
			page->dirty = true;
		}
	}
	++impl->version;
}

void FontEngineDistanceField::RegisterEffects()
{
	RegisterInstancer("outline", DistanceFieldEffect::Kind::Outline);
	RegisterInstancer("glow", DistanceFieldEffect::Kind::Glow);
	RegisterInstancer("shadow", DistanceFieldEffect::Kind::Shadow);
	RegisterInstancer("blur", DistanceFieldEffect::Kind::Blur);
	RegisterEffectNames();
}

void FontEngineDistanceField::RegisterEffectNames()
{
	RegisterInstancer("bevel", DistanceFieldEffect::Kind::Bevel);
	RegisterInstancer("engrave", DistanceFieldEffect::Kind::Engrave);
}

} // namespace RmlGui

#endif // HEADLESS
