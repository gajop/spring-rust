/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Which font engine draws a face (rts/Rml/Fonts/FontEngineSelect.h): the game's choice per face,
// the player's RmlDistanceFieldText over it, font effects for both kinds of face, and the geometry
// distance-field text hands RmlUi. No GL: the renderer stub keeps the vertices it is given.

#include <catch_amalgamated.hpp>

#include "Rml/Fonts/FontEngineSelect.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FontEffect.h>
#include <RmlUi/Core/FontEffectInstancer.h>
#include <RmlUi/Core/FontGlyph.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/FontMetrics.h>
#include <RmlUi/Core/Mesh.h>
#include <RmlUi/Core/PropertyDictionary.h>
#include <RmlUi/Core/PropertySpecification.h>
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/SystemInterface.h>
#include <RmlUi/Core/StringUtilities.h>
#include <RmlUi/Core/TextShapingContext.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#ifdef __GLIBC__
#include <malloc.h>
#endif

#include "RmlUi/Source/Core/FontEngineDefault/FreeTypeInterface.h"

namespace
{
// Keeps each textured draw's vertices, in draw order.
class RecordingRenderInterface : public Rml::RenderInterface
{
public:
	struct Draw
	{
		std::vector<Rml::Vertex> vertices;
		Rml::TextureHandle texture;
	};
	std::vector<Draw> draws;

	Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex> vertices, Rml::Span<const int>) override
	{
		geometry[++last] = std::vector<Rml::Vertex>(vertices.begin(), vertices.end());
		return last;
	}
	void RenderGeometry(Rml::CompiledGeometryHandle handle, Rml::Vector2f, Rml::TextureHandle texture) override
	{
		if (texture != 0)
			draws.push_back({geometry.at(handle), texture});
	}
	void ReleaseGeometry(Rml::CompiledGeometryHandle handle) override { geometry.erase(handle); }
	Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String&) override
	{
		dimensions = {};
		return {};
	}
	Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return 1; }
	void ReleaseTexture(Rml::TextureHandle) override {}
	void EnableScissorRegion(bool) override {}
	void SetScissorRegion(Rml::Rectanglei) override {}

private:
	std::map<Rml::CompiledGeometryHandle, std::vector<Rml::Vertex>> geometry;
	Rml::CompiledGeometryHandle last = 0;
};

// Keeps what RmlUi logs as a warning or an error.
class RecordingSystemInterface : public Rml::SystemInterface
{
public:
	bool LogMessage(Rml::Log::Type type, const Rml::String& message) override
	{
		if (type == Rml::Log::LT_ERROR || type == Rml::Log::LT_WARNING || type == Rml::Log::LT_ASSERT)
			problems.push_back(message);
		return true;
	}
	std::vector<Rml::String> problems;
};

// Files on disk, some under other paths, as one path names different files in the menu's archive and
// a game's.
class PathFiles : public Rml::FileInterface
{
public:
	std::map<Rml::String, Rml::String> at;
	int domain = 0; // the engine's: 0 the game's files, 1 the menu's (RmlUi_VFSFileInterface.h)

	Rml::FileHandle Open(const Rml::String& path) override
	{
		const auto moved = at.find(path);
		return Rml::FileHandle(std::fopen((moved != at.end() ? moved->second : path).c_str(), "rb"));
	}
	void Close(Rml::FileHandle file) override { std::fclose(reinterpret_cast<FILE*>(file)); }
	size_t Read(void* buffer, size_t size, Rml::FileHandle file) override { return std::fread(buffer, 1, size, reinterpret_cast<FILE*>(file)); }
	bool Seek(Rml::FileHandle file, long offset, int origin) override { return std::fseek(reinterpret_cast<FILE*>(file), offset, origin) == 0; }
	size_t Tell(Rml::FileHandle file) override { return size_t(std::ftell(reinterpret_cast<FILE*>(file))); }
	int GetDomain() override { return domain; }
	int SetDomain(int new_domain) override { return std::exchange(domain, new_domain); }
};

// Fonts in the engine's source tree: FreeSans (the engine's fallback) and RmlUi's Lato sample.
// RECOIL_SOURCE_DIR names the tree when the test runs outside the one it was built in (a
// container build).
std::string SourceFile(const char* relative)
{
	if (const char* root = std::getenv("RECOIL_SOURCE_DIR"); root != nullptr && *root != '\0')
		return std::string(root) + "/" + relative;
	std::string here = __FILE__;
	return here.substr(0, here.rfind("/test/engine/Rml/")) + "/" + relative;
}
const std::string FREE_SANS = SourceFile("cont/fonts/FreeSansBold.otf");
const std::string LATO = SourceFile("rts/lib/RmlUi/Samples/assets/LatoLatin-Regular.ttf");
const std::string LATO_ITALIC = SourceFile("rts/lib/RmlUi/Samples/assets/LatoLatin-Italic.ttf");
// One letter, A: 0.5em wide in weight 400 and 1em in 700 (make_variable_font.py).
const std::string VARIABLE = SourceFile("test/engine/Rml/variable.ttf");

struct Fixture
{
	RecordingRenderInterface render;
	RecordingSystemInterface system;
	PathFiles files;
	Rml::TextureHandle last_atlas = 100; // each distance-field texture made gets the next handle
	RmlGui::FontEngineSelect fonts;

	explicit Fixture(RmlGui::FontRendering rendering)
		: Fixture(rendering, [this](Rml::Span<const Rml::byte>, Rml::Vector2i, float) { return ++last_atlas; })
	{
	}
	// `effects`: the engine's font effects, else RmlUi's own alone (the parse of the engine before them).
	Fixture(RmlGui::FontRendering rendering, RmlGui::DistanceFieldTextureMaker make_texture, bool effects = true)
		: fonts(rendering, std::move(make_texture))
	{
		Rml::SetSystemInterface(&system);
		Rml::SetFileInterface(&files);
		Rml::SetRenderInterface(&render);
		Rml::SetFontEngineInterface(&fonts);
		REQUIRE(Rml::Initialise());
		if (effects)
			fonts.RegisterEffects();
	}
	~Fixture() { Rml::Shutdown(); }

	// A face handle of the family at 20 px, whether from distance fields (its low bit set). RmlUi
	// hands font engines the family in lower case.
	Rml::FontFaceHandle Handle(const char* family)
	{
		return fonts.GetFontFaceHandle(Rml::StringUtilities::ToLower(family), Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Auto, 20);
	}
	// The text-shaping context holds a reference to its language.
	const Rml::String language;
	static bool DistanceField(Rml::FontFaceHandle handle) { return (handle & 1) != 0; }

	Rml::FontFaceHandle Handle(const char* family, Rml::Style::FontStyle style, int weight)
	{
		return fonts.GetFontFaceHandle(family, style, Rml::Style::FontWeight(weight), 20);
	}

	// A document of one paragraph, drawn once; the draws and their textures are in `render`.
	void Show(const std::string& style, const std::string& text, const std::string& body_style = "")
	{
		if (Rml::GetContext("text") == nullptr)
			REQUIRE(Rml::CreateContext("text", {800, 600}) != nullptr);
		Rml::Context* context = Rml::GetContext("text");
		context->UnloadAllDocuments();
		Rml::ElementDocument* document = context->LoadDocumentFromMemory("<rml><head><style>body { width: 800px; height: 600px; " +
			body_style + " } p { display: block; color: #ffffff; font-family: LatoLatin; font-size: 20px; " + style +
			" }</style></head><body><p>" + text + "</p></body></rml>");
		REQUIRE(document != nullptr);
		document->Show();
		context->Update();
		render.draws.clear();
		context->Render();
	}
	int Quads() const
	{
		size_t vertices = 0;
		for (const auto& draw: render.draws)
			vertices += draw.vertices.size();
		return int(vertices / 4);
	}

	int Width(Rml::FontFaceHandle handle) { return fonts.GetStringWidth(handle, "Some Text", Rml::TextShapingContext{language}); }
};

// An effect from the instancer RCSS would use, with its defaults (outline: 1px white).
Rml::SharedPtr<Rml::FontEffect> Effect(const char* name)
{
	Rml::FontEffectInstancer* instancer = Rml::Factory::GetFontEffectInstancer(name);
	REQUIRE(instancer != nullptr);
	Rml::PropertyDictionary properties;
	instancer->GetPropertySpecification().SetPropertyDefaults(properties);
	return instancer->InstanceFontEffect(name, properties);
}
} // namespace

TEST_CASE("A game picks distance fields per face")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	REQUIRE(f.fonts.LoadFontFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto));

	const Rml::FontFaceHandle lato = f.Handle("LatoLatin");
	const Rml::FontFaceHandle sans = f.Handle("FreeSans");
	REQUIRE(lato != 0);
	REQUIRE(sans != 0);
	CHECK(Fixture::DistanceField(lato));
	// A fallback face also fills in the distance-field faces' glyphs, but its family stays a bitmap.
	CHECK_FALSE(Fixture::DistanceField(sans));

	CHECK(f.fonts.GetFontMetrics(lato).size == 20);
	CHECK(f.fonts.GetFontMetrics(sans).size == 20);
	CHECK(f.Width(lato) > 40);
	CHECK(f.Width(sans) > 40);
	CHECK(f.fonts.GetVersion(lato) > 0);
	CHECK(f.Handle("NoSuchFamily") == 0);
}

TEST_CASE("RmlDistanceFieldText=1 draws every face from distance fields")
{
	Fixture f(RmlGui::FontRendering::DistanceField);
	REQUIRE(f.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight::Auto));
	REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto, false));
	CHECK(Fixture::DistanceField(f.Handle("LatoLatin")));
	CHECK(Fixture::DistanceField(f.Handle("FreeSans")));
	CHECK(f.Width(f.Handle("LatoLatin")) > 40);
}

TEST_CASE("RmlDistanceFieldText=2 draws every face a bitmap")
{
	Fixture f(RmlGui::FontRendering::Bitmap);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	const Rml::FontFaceHandle lato = f.Handle("LatoLatin");
	REQUIRE(lato != 0);
	CHECK_FALSE(Fixture::DistanceField(lato));
	CHECK(f.Width(lato) > 40);
}

TEST_CASE("Font effects draw on both kinds of face")
{
	Rml::FontGlyph glyph;
	glyph.bitmap_dimensions = {10, 12};

	SECTION("per face: outline keeps RmlUi's bitmap outline; bevel has none")
	{
		Fixture f(RmlGui::FontRendering::PerFace);
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
		Rml::Vector2i origin = {0, 0}, dimensions = {10, 12};
		CHECK(Effect("outline")->GetGlyphMetrics(origin, dimensions, glyph));
		CHECK(dimensions == Rml::Vector2i(12, 14));
		CHECK_FALSE(Effect("bevel")->GetGlyphMetrics(origin, dimensions, glyph));
	}
	SECTION("bitmap only, for a game that asks for distance fields: RmlUi's own outline, bevel accepted and not drawn")
	{
		Fixture f(RmlGui::FontRendering::Bitmap);
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
		Rml::Vector2i origin = {0, 0}, dimensions = {10, 12};
		CHECK(Effect("outline")->GetGlyphMetrics(origin, dimensions, glyph));
		CHECK_FALSE(Effect("bevel")->GetGlyphMetrics(origin, dimensions, glyph));
	}
	SECTION("a game that does not: no bevel, as in RmlUi")
	{
		const auto rendering = GENERATE(RmlGui::FontRendering::PerFace, RmlGui::FontRendering::Bitmap);
		Fixture f(rendering);
		REQUIRE(f.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight::Auto));
		Rml::Vector2i origin = {0, 0}, dimensions = {10, 12};
		CHECK(Effect("outline")->GetGlyphMetrics(origin, dimensions, glyph));
		CHECK(Effect("bevel") == nullptr);
		CHECK(Effect("engrave") == nullptr);
	}
}

TEST_CASE("Distance-field text draws every line of an element")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));

	SECTION("wrapped")
	{
		f.Show("width: 60px;", "abcdef ghijkl mnopqr");
		CHECK(f.Quads() == 18);
		CHECK(f.render.draws.size() == 1); // one atlas, one draw
		std::set<int> rows;
		for (const Rml::Vertex& vertex: f.render.draws.at(0).vertices)
			rows.insert(int(vertex.position.y) / 24);
		CHECK(rows.size() >= 3);
	}
	SECTION("cut short with an ellipsis")
	{
		f.Show("width: 100px; overflow: hidden; text-overflow: ellipsis; white-space: pre;", "abcdefghijklmnopqrstuvwx\nabc");
		// "abc", and what fits of the first line with the one glyph of the ellipsis.
		CHECK(f.Quads() > 3 + 5);
		CHECK(f.Quads() < 3 + 24);
	}
	SECTION("each line's effects lie under every line's letters, as RmlUi's own engine draws them")
	{
		f.Show("width: 60px; font-effect: shadow(2px 2px #ff0000), outline(2px #00ff00);", "abcdef ghijkl");
		CHECK(f.Quads() == 3 * 12);
		std::vector<int> passes;
		for (const auto& draw: f.render.draws) {
			for (const Rml::Vertex& vertex: draw.vertices)
				passes.push_back(vertex.colour.green == 0 ? 0 : vertex.colour.red == 0 ? 1 : 2);
		}
		CHECK(std::is_sorted(passes.begin(), passes.end()));
	}
	SECTION("with a fallback face's glyphs, in their own atlas")
	{
		REQUIRE(f.fonts.LoadFontFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto));
		// Only FreeSans has the Cyrillic letters; the first line has none.
		f.Show("width: 60px; font-effect: outline(2px #00ff00);", "abcdef ab\xD0\x96\xD0\x94");
		CHECK(f.Quads() == 2 * 10);
		std::set<Rml::TextureHandle> atlases;
		std::vector<int> passes;
		for (const auto& draw: f.render.draws) {
			atlases.insert(draw.texture);
			for (const Rml::Vertex& vertex: draw.vertices)
				passes.push_back(vertex.colour.red == 0 ? 0 : 1);
		}
		CHECK(atlases.size() == 2);
		CHECK(std::is_sorted(passes.begin(), passes.end()));
	}
}

TEST_CASE("A line with new glyphs keeps the lines before it drawn from the atlas it remakes")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	Rml::Context* context = Rml::CreateContext("glyphs", {800, 600});
	REQUIRE(context != nullptr);
	const Rml::FontFaceHandle lato = f.Handle("LatoLatin");
	const Rml::TextShapingContext shaping{f.language};
	Rml::TexturedMeshList meshes;
	// Straight to the engine, without the measuring that draws an element's glyphs beforehand.
	f.fonts.GenerateString(context->GetRenderManager(), lato, 0, "ab", {0, 20}, {}, 1.0f, shaping, meshes);
	f.fonts.GenerateString(context->GetRenderManager(), lato, 0, "cd", {0, 40}, {}, 1.0f, shaping, meshes);
	REQUIRE(meshes.size() == 1);
	CHECK(meshes[0].mesh.vertices.size() == 4 * 4);
	CHECK(meshes[0].texture.GetDimensions().x == 1024); // a texture that is still there

	// The same rows of the atlas, also when a later line makes it taller.
	const auto Rows = [&] {
		std::vector<int> rows;
		const int height = meshes[0].texture.GetDimensions().y;
		for (size_t i = 0; i < 4 * 4; i++) {
			const float v = meshes[0].mesh.vertices[i].tex_coord.y;
			rows.push_back(int(std::lround((v - 2.0f * std::floor(v / 2.0f)) * float(height))));
		}
		return rows;
	};
	const int height = meshes[0].texture.GetDimensions().y;
	const std::vector<int> rows = Rows();
	f.fonts.GenerateString(context->GetRenderManager(), lato, 0, "efghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ", {0, 60}, {}, 1.0f,
		shaping, meshes);
	REQUIRE(meshes.size() == 1);
	CHECK(meshes[0].texture.GetDimensions().y > height);
	CHECK(Rows() == rows);
}

TEST_CASE("The face RmlUi would match draws the text, whichever engine it is in")
{
	using Style = Rml::Style::FontStyle;
	Fixture f(RmlGui::FontRendering::PerFace);
	const auto Regular = [&] { REQUIRE(f.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight(400))); };
	const auto BoldField = [&] { REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight(700), true)); };
	bool field_first = false;
	SECTION("the bitmap face loaded first")
	{
		Regular();
		BoldField();
	}
	SECTION("the distance-field face loaded first")
	{
		BoldField();
		Regular();
		field_first = true;
	}

	CHECK_FALSE(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 400)));
	CHECK_FALSE(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 100)));
	CHECK(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 700)));
	CHECK(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 900)));
	// As near to one as to the other: the first loaded.
	CHECK(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 550)) == field_first);

	// RmlUi never draws one style with a face of the other.
	CHECK(f.Handle("latolatin", Style::Italic, 700) == 0);
	REQUIRE(f.fonts.LoadFontFace(LATO_ITALIC, 0, false, Rml::Style::FontWeight::Auto));
	const Rml::FontFaceHandle italic = f.Handle("latolatin", Style::Italic, 700);
	CHECK(italic != 0);
	CHECK_FALSE(Fixture::DistanceField(italic));
	CHECK(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 700)));
}

TEST_CASE("A face loaded again as a distance-field face is drawn as one")
{
	// As the engine's own font, which it loads before any game does.
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFontFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto));
	CHECK_FALSE(Fixture::DistanceField(f.Handle("freesans", Rml::Style::FontStyle::Normal, 700)));
	REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, false, Rml::Style::FontWeight::Auto, true));
	CHECK(Fixture::DistanceField(f.Handle("freesans", Rml::Style::FontStyle::Normal, 700)));
}

TEST_CASE("With no distance-field face loaded, text is RmlUi's own")
{
	using Style = Rml::Style::FontStyle;
	const auto Matches = [](RmlGui::FontRendering rendering) {
		Fixture f(rendering);
		REQUIRE(f.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight::Auto));
		REQUIRE(f.fonts.LoadFontFace(LATO_ITALIC, 0, false, Rml::Style::FontWeight(600)));
		REQUIRE(f.fonts.LoadFontFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto));
		std::vector<int> widths;
		for (const char* family: {"latolatin", "freesans", "none"}) {
			for (const Style style: {Style::Normal, Style::Italic}) {
				for (const int weight: {0, 100, 400, 500, 700}) {
					const Rml::FontFaceHandle handle = f.Handle(family, style, weight);
					CHECK_FALSE(Fixture::DistanceField(handle));
					widths.push_back(handle != 0 ? f.Width(handle) : -1);
				}
			}
		}
		return widths;
	};
	CHECK(Matches(RmlGui::FontRendering::PerFace) == Matches(RmlGui::FontRendering::Bitmap));
}

namespace
{
// A bitmap-only face: one strike with the letter A.
const std::string STRIKE_FONT = R"(STARTFONT 2.1
FONT -test-Strike-Medium-R-Normal--16-160-75-75-C-80-ISO10646-1
SIZE 16 75 75
FONTBOUNDINGBOX 8 8 0 0
STARTPROPERTIES 7
FONT_ASCENT 12
FONT_DESCENT 4
FAMILY_NAME "Strike"
PIXEL_SIZE 16
CHARSET_REGISTRY "ISO10646"
CHARSET_ENCODING "1"
DEFAULT_CHAR 65
ENDPROPERTIES
CHARS 1
STARTCHAR A
ENCODING 65
SWIDTH 500 0
DWIDTH 8 0
BBX 8 8 0 0
BITMAP
18
24
42
42
7E
42
42
42
ENDCHAR
ENDFONT
)";
} // namespace

TEST_CASE("A bitmap-only fallback face loads as it does in RmlUi's own engine")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	const Rml::Span<const Rml::byte> data(reinterpret_cast<const Rml::byte*>(STRIKE_FONT.data()), STRIKE_FONT.size());
	const auto Load = [&] {
		return f.fonts.LoadFontFace(data, 0, "Strike", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Normal, true);
	};
	SECTION("in a game with bitmap faces only") { CHECK(Load()); }
	SECTION("beside a distance-field face, loaded before it")
	{
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
		CHECK(Load());
	}
	SECTION("beside a distance-field face, loaded after it")
	{
		CHECK(Load());
		CHECK(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	}
	const Rml::FontFaceHandle strike = f.Handle("Strike");
	REQUIRE(strike != 0);
	CHECK_FALSE(Fixture::DistanceField(strike));
	CHECK(f.fonts.GetStringWidth(strike, "A", Rml::TextShapingContext{f.language}) > 0);
	CHECK(f.system.problems.empty());
}

TEST_CASE("A character set larger than one atlas is drawn whole")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, false, Rml::Style::FontWeight::Auto, true));
	Rml::Context* context = Rml::CreateContext("glyphs", {800, 600});
	REQUIRE(context != nullptr);
	const Rml::FontFaceHandle sans = f.Handle("FreeSans");
	const Rml::TextShapingContext shaping{f.language};

	// Letters of Latin, Greek and Cyrillic; every one the font has is an inked glyph. One it lacks is
	// drawn as its U+FFFD, a character it has not got either.
	const int replaced = f.fonts.GetStringWidth(sans, "\xE7\x8C\xAB", shaping);
	std::string text;
	int letters = 0;
	for (const auto& [from, to]: {std::pair<int, int>{0xC0, 0x24F}, {0x391, 0x3A1}, {0x3A3, 0x3CE}, {0x400, 0x45F}}) {
		for (int c = from; c <= to; c++) {
			const Rml::String letter = Rml::StringUtilities::ToUTF8(Rml::Character(c));
			if (f.fonts.GetStringWidth(sans, letter, shaping) == replaced)
				continue; // not in the font, or as wide as its replacement
			text += letter;
			letters++;
		}
	}
	REQUIRE(letters > 450);

	const auto Draw = [&] {
		Rml::TexturedMeshList meshes;
		f.fonts.GenerateString(context->GetRenderManager(), sans, 0, text, {0, 20}, {}, 1.0f, shaping, meshes);
		size_t vertices = 0;
		for (const Rml::TexturedMesh& mesh: meshes) {
			vertices += mesh.mesh.vertices.size();
			CHECK(mesh.texture.GetDimensions().y <= 4096);
		}
		CHECK(meshes.size() > 1);
		return int(vertices / 4);
	};
	CHECK(Draw() == letters);
	f.fonts.ReleaseFontResources();
	CHECK(Draw() == letters);
	CHECK(f.system.problems.empty());
}

TEST_CASE("A face is matched by the font it was loaded from, not by what is at its path later")
{
	using Style = Rml::Style::FontStyle;
	Fixture f(RmlGui::FontRendering::PerFace);
	const char* path = "ui/fonts/text.ttf";

	SECTION("its family and weight")
	{
		f.files.at[path] = LATO; // the menu's
		REQUIRE(f.fonts.LoadFontFace(path, 0, false, Rml::Style::FontWeight(400)));
		f.files.at[path] = FREE_SANS; // a game's
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight(700), true));
		CHECK_FALSE(Fixture::DistanceField(f.Handle("latolatin", Style::Normal, 400)));
		CHECK(f.Handle("latolatin", Style::Normal, 400) != 0);
		CHECK(f.Handle("freesans", Style::Normal, 400) == 0);
	}
	SECTION("the characters it fills in")
	{
		f.files.at[path] = FREE_SANS;
		REQUIRE(f.fonts.LoadFontFace(path, 0, true, Rml::Style::FontWeight::Auto));
		f.files.at[path] = LATO;
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
		const Rml::FontFaceHandle lato = f.Handle("latolatin");
		REQUIRE(Fixture::DistanceField(lato));
		const Rml::TextShapingContext shaping{f.language};
		// Not FreeSans's U+FFFD, which stands for what no face has.
		CHECK(f.fonts.GetStringWidth(lato, "\xD0\x96", shaping) != f.fonts.GetStringWidth(lato, "\xE7\x8C\xAB", shaping));
	}
	SECTION("the same path again is another font")
	{
		f.files.at[path] = LATO;
		REQUIRE(f.fonts.LoadFace(path, 0, false, Rml::Style::FontWeight::Auto, true));
		f.files.at[path] = FREE_SANS;
		REQUIRE(f.fonts.LoadFace(path, 0, false, Rml::Style::FontWeight::Auto, true));
		CHECK(f.Handle("latolatin", Style::Normal, 400) != 0);
		CHECK(f.Handle("freesans", Style::Normal, 700) != 0);
	}
}

#ifdef __GLIBC__
namespace
{
// KiB the heap has handed out.
size_t Used()
{
#if __GLIBC_PREREQ(2, 33)
	const auto info = mallinfo2();
#else
	const auto info = mallinfo();
#endif
	return (size_t(info.uordblks) + size_t(info.hblkhd)) / 1024;
}
} // namespace

TEST_CASE("Loading the same fonts for each match takes no more memory")
{
	const auto rendering = GENERATE(RmlGui::FontRendering::PerFace, RmlGui::FontRendering::DistanceField, RmlGui::FontRendering::Bitmap);
	const bool drawable = GENERATE(true, false); // a renderer that can draw distance fields
	CAPTURE(int(rendering), drawable);
	Rml::TextureHandle last = 0;
	Fixture f(rendering, drawable ? RmlGui::DistanceFieldTextureMaker([&last](auto&&...) { return ++last; }) : RmlGui::DistanceFieldTextureMaker());
	const bool loads = drawable || rendering == RmlGui::FontRendering::Bitmap;
	const auto Match = [&] {
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true) == loads);
		REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto, true) == loads);
		REQUIRE(f.fonts.LoadFontFace(LATO_ITALIC, 0, false, Rml::Style::FontWeight::Auto));
		REQUIRE(f.fonts.LoadFontFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto));
		f.Show("font-family: FreeSans;", "match");
		f.fonts.ReleaseFontResources();
	};
	Match();
	Match();
	const size_t before = Used();
	for (int i = 0; i < 20; i++)
		Match();
	// The fonts are over 500 KiB together.
	CHECK(Used() < before + 200);
}

// Each face, distance-field ones too, goes to RmlUi's own engine, which first looks for the font's
// variations. A static font has none; the face opened to look is closed again.
TEST_CASE("Looking for the variations of a static font keeps no face open")
{
	std::vector<Rml::byte> font;
	{
		PathFiles disk;
		const Rml::FileHandle file = disk.Open(LATO);
		REQUIRE(file);
		font.resize(disk.Length(file));
		REQUIRE(disk.Read(font.data(), font.size(), file) == font.size());
		disk.Close(file);
	}
	Fixture f(RmlGui::FontRendering::PerFace); // RmlUi's engine starts FreeType
	const auto Look = [&] {
		Rml::Vector<Rml::FaceVariation> variations;
		REQUIRE(Rml::FreeType::GetFaceVariations({font.data(), font.size()}, variations, 0));
		CHECK(variations.empty());
	};
	Look();
	Look();
	const size_t before = Used();
	for (int i = 0; i < 100; i++)
		Look();
	CHECK(Used() < before + 50);
}
#endif

TEST_CASE("A face loaded again as a fallback face becomes one")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	REQUIRE(f.fonts.LoadFontFace(LATO_ITALIC, 0, false, Rml::Style::FontWeight::Auto));
	const bool distance_field = GENERATE(true, false);
	REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, false, Rml::Style::FontWeight::Auto, distance_field));
	const Rml::TextShapingContext shaping{f.language};
	const Rml::FontFaceHandle field = f.Handle("latolatin");
	// Ж as what no face has (U+732B): a box.
	CHECK(f.fonts.GetStringWidth(field, "\xD0\x96", shaping) == f.fonts.GetStringWidth(field, "\xE7\x8C\xAB", shaping));
	REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto, distance_field));
	CHECK(f.fonts.GetStringWidth(field, "\xD0\x96", shaping) != f.fonts.GetStringWidth(field, "\xE7\x8C\xAB", shaping));
	const Rml::FontFaceHandle bitmap = f.Handle("latolatin", Rml::Style::FontStyle::Italic, 400);
	CHECK_FALSE(Fixture::DistanceField(bitmap));
	CHECK(f.fonts.GetStringWidth(bitmap, "\xD0\x96", shaping) > 10);
}

TEST_CASE("A character no face has is drawn as RmlUi's bitmap engine draws it")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	Rml::Context* context = Rml::CreateContext("replaced", {800, 600});
	REQUIRE(context != nullptr);
	const Rml::FontFaceHandle lato = f.Handle("latolatin");
	REQUIRE(Fixture::DistanceField(lato));
	const Rml::TextShapingContext shaping{f.language};
	const auto Width = [&](const Rml::String& text) { return f.fonts.GetStringWidth(lato, text, shaping); };
	const auto Quads = [&](const Rml::String& text) {
		Rml::TexturedMeshList meshes;
		f.fonts.GenerateString(context->GetRenderManager(), lato, 0, text, {0, 20}, {}, 1.0f, shaping, meshes);
		size_t vertices = 0;
		for (const Rml::TexturedMesh& mesh: meshes)
			vertices += mesh.mesh.vertices.size();
		return int(vertices / 4);
	};
	const char* cat = "\xE7\x8C\xAB"; // U+732B, in neither Lato nor FreeSans

	SECTION("a box, a third of the size wide, with room beside it")
	{
		CHECK(Width(cat) == 9); // 20 / 3 + 2 in the bitmap engine
		CHECK(std::abs(Width("A\xE7\x8C\xAB" "B") - (Width("A") + Width(cat) + Width("B"))) <= 1);
		CHECK(Quads("A\xE7\x8C\xAB" "B") == 3);
		CHECK(Quads(cat) == 1);
	}
	SECTION("U+FFFD of a fallback face")
	{
		REQUIRE(f.fonts.LoadFace(FREE_SANS, 0, true, Rml::Style::FontWeight::Auto, true));
		CHECK(Width(cat) == Width("\xEF\xBF\xBD"));
		CHECK(Width(cat) != 9);
		CHECK(Quads(cat) == 1);
	}
	SECTION("not for a control character")
	{
		CHECK(Width("\x01") == 0);
		CHECK(Quads("A\x01" "B") == 2);
	}
	CHECK(f.system.problems.empty());
}

TEST_CASE("A font effect takes its lengths in px or em, and says so of others")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	f.Show("", "ab");
	const int plain = f.Quads();
	REQUIRE(plain == 2);
	for (const char* length: {"2px", "0.1em"}) {
		f.Show(std::string("font-effect: bevel(") + length + " #fff #000);", "ab");
		CHECK(f.Quads() == 3 * plain);
	}
	CHECK(f.system.problems.empty());
	for (const char* effect: {"bevel(2dp #fff #000)", "outline(1rem #fff)", "glow(1px 2vw 0px 0px #fff)"}) {
		f.system.problems.clear();
		f.Show(std::string("font-effect: ") + effect + ";", "ab ab");
		CAPTURE(effect);
		CHECK(f.Quads() == 4);
		const auto said = std::count_if(f.system.problems.begin(), f.system.problems.end(),
			[](const Rml::String& problem) { return problem.find("px or em") != Rml::String::npos; });
		CHECK(said == 1);
	}
}

namespace
{
// Who has asked for a distance-field face (FontEngineSelect::DistanceFieldText) before a game's
// document (domain 0) is read, or RmlUi's own effects alone, as the engine was before its own.
// The game's paragraph is in LatoLatin, which it loads as a bitmap face; the others ask for FreeSans,
// or for the same Lato file (SameFont): the menu before the game loads it, or the game in an earlier
// match.
enum class Asked { RmlUiOnly, Nobody, Menu, Game, GameThenMatchEnded, MenuSameFont, GameSameFontThenMatchEnded };

// What can draw distance-field text: the shader, no shader (it did not compile), or the player's
// RmlDistanceFieldText=2. A stylesheet parses the same under each.
enum class Renderer { Shader, NoShader, Bitmap };

// What a bitmap face draws of a paragraph and what is said.
std::pair<std::vector<std::vector<float>>, std::vector<Rml::String>> DrawnBitmap(Asked asked, const std::string& style,
	const std::string& body_style = "", Renderer renderer = Renderer::Shader)
{
	RmlGui::DistanceFieldTextureMaker shader = [](Rml::Span<const Rml::byte>, Rml::Vector2i, float) { return Rml::TextureHandle(101); };
	if (renderer == Renderer::NoShader)
		shader = nullptr;
	Fixture f(asked == Asked::RmlUiOnly || renderer == Renderer::Bitmap ? RmlGui::FontRendering::Bitmap : RmlGui::FontRendering::PerFace,
		std::move(shader), asked != Asked::RmlUiOnly);
	const auto Ask = [&](const std::string& font, int domain) {
		f.files.domain = domain;
		// Without the shader the face does not load; it was asked for all the same.
		CHECK(f.fonts.LoadFace(font, 0, false, Rml::Style::FontWeight::Auto, true) == (renderer != Renderer::NoShader));
		f.files.domain = 0;
		f.system.problems.clear();
	};
	if (asked == Asked::MenuSameFont)
		Ask(LATO, 1);
	if (asked == Asked::GameSameFontThenMatchEnded) {
		Ask(LATO, 0);
		f.fonts.ForgetDomain(0);
	}
	REQUIRE(f.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight::Auto));
	if (asked == Asked::Menu || asked == Asked::Game || asked == Asked::GameThenMatchEnded)
		Ask(FREE_SANS, asked == Asked::Menu ? 1 : 0);
	if (asked == Asked::GameThenMatchEnded)
		f.fonts.ForgetDomain(0);
	f.Show(style, "ab", body_style);
	std::vector<std::vector<float>> drawn;
	for (const auto& draw: f.render.draws) {
		for (const Rml::Vertex& vertex: draw.vertices)
			drawn.push_back({vertex.position.x, vertex.position.y, vertex.tex_coord.x, vertex.tex_coord.y, float(vertex.colour.red),
				float(vertex.colour.green), float(vertex.colour.blue), float(vertex.colour.alpha)});
	}
	return {drawn, f.system.problems};
}
} // namespace

TEST_CASE("Bitmap text takes and draws the effects RmlUi's own engine does, in any unit")
{
	for (const char* effects: {"shadow(2dp 2dp #000), outline(1px #fff)", "outline(1rem #fff)", "glow(1px 2vw 0px 0px #f00)",
			 "blur(2px #0f0), shadow(1px 1px #000)", "outline(0px #fff), shadow(1px 1px #000)", "shadow(0px 0px #000)",
			 "shadow(1em 2dp #000), outline(1px #fff)", "outline(2em #fff)", "glow(1em 0.5em 1em 0px #f00)", "glow(-1em 1dp 0px 0px #f00), shadow(1px 1px #000)"}) {
		CAPTURE(effects);
		const auto own = DrawnBitmap(Asked::RmlUiOnly, std::string("font-effect: ") + effects + ";");
		for (const Renderer renderer: {Renderer::Shader, Renderer::NoShader, Renderer::Bitmap}) {
			for (const Asked asked: {Asked::Nobody, Asked::Menu, Asked::Game, Asked::MenuSameFont, Asked::GameSameFontThenMatchEnded}) {
				CAPTURE(int(renderer), int(asked));
				CHECK(DrawnBitmap(asked, std::string("font-effect: ") + effects + ";", "", renderer) == own);
			}
		}
	}
	// Both effects of the mixed lists are drawn: letters, shadows and outlines.
	for (const char* effects: {"shadow(2dp 2dp #000), outline(1px #fff)", "shadow(1em 2dp #000), outline(1px #fff)"}) {
		CAPTURE(effects);
		const auto mixed = DrawnBitmap(Asked::RmlUiOnly, std::string("font-effect: ") + effects + ";");
		CHECK(mixed.first.size() == 3 * 2 * 4);
		CHECK(mixed.second.empty());
	}
	// An effect RmlUi's own instancer refuses with an em length (0.1 read as 0 px): bitmap text draws the
	// letters only, as RmlUi refused the declaration. A game that asked for distance-field text has the
	// declaration taken (distance-field text reads em as the text's size); bitmap text says so once.
	for (const char* effects: {"outline(0.1em #fff), shadow(1px 1px #000)", "shadow(1px 1px #000), blur(0.5em #0f0)",
			 "outline(0.1em #fff), shadow(2dp 2dp #000)"}) {
		CAPTURE(effects);
		const auto own = DrawnBitmap(Asked::RmlUiOnly, std::string("font-effect: ") + effects + ";");
		CHECK(own.first.size() == 2 * 4);
		CHECK_FALSE(own.second.empty());
		for (const Renderer renderer: {Renderer::Shader, Renderer::NoShader, Renderer::Bitmap}) {
			CAPTURE(int(renderer));
			for (const Asked asked: {Asked::Nobody, Asked::Menu, Asked::GameThenMatchEnded, Asked::MenuSameFont, Asked::GameSameFontThenMatchEnded}) {
				CAPTURE(int(asked));
				CHECK(DrawnBitmap(asked, std::string("font-effect: ") + effects + ";", "", renderer) == own);
			}
			const auto game = DrawnBitmap(Asked::Game, std::string("font-effect: ") + effects + ";", "", renderer);
			CHECK(game.first == own.first);
			REQUIRE(game.second.size() == 1);
			CHECK(game.second[0].find("bitmap text does not take") != Rml::String::npos);
		}
	}
}

TEST_CASE("A game that never asks for distance-field text inherits font effects as RmlUi does")
{
	// The paragraph's own declaration is refused by RmlUi (an em outline read as 0 px; bevel and
	// engrave unknown), so it inherits the shadow: letters and shadows.
	const std::string body = "font-effect: shadow(1px 1px #000);";
	for (const char* effects: {"outline(0.1em #fff)", "bevel(2px #fff #000)", "engrave(0.06em #fff #000)"}) {
		CAPTURE(effects);
		const std::string style = std::string("font-effect: ") + effects + ";";
		const auto own = DrawnBitmap(Asked::RmlUiOnly, style, body);
		CHECK(own.first.size() == 2 * 2 * 4);
		// Whatever draws distance-field text, or nothing does.
		for (const Renderer renderer: {Renderer::Shader, Renderer::NoShader, Renderer::Bitmap}) {
			CAPTURE(int(renderer));
			for (const Asked asked: {Asked::Nobody, Asked::Menu, Asked::GameThenMatchEnded, Asked::MenuSameFont, Asked::GameSameFontThenMatchEnded}) {
				CAPTURE(int(asked));
				CHECK(DrawnBitmap(asked, style, body, renderer).first == own.first);
			}
			// Once the game asks, the declaration is taken: bitmap text draws the letters alone.
			CHECK(DrawnBitmap(Asked::Game, style, body, renderer).first.size() == 2 * 4);
		}
	}
}

TEST_CASE("The same font in the menu and a game is drawn in each as each asked for it, match after match")
{
	// The menu asks for a face from distance fields; a game loads the same file as a bitmap.
	Fixture f(RmlGui::FontRendering::PerFace);
	constexpr int GAME = 0, MENU = 1;
	const auto Load = [&](int domain, bool distance_field) {
		f.files.domain = domain;
		REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, distance_field));
	};
	const auto DistanceField = [&](int domain) {
		f.files.domain = domain;
		const Rml::FontFaceHandle handle = f.Handle("LatoLatin");
		REQUIRE(handle != 0);
		return Fixture::DistanceField(handle);
	};
	const bool menu_first = GENERATE(true, false);
	CAPTURE(menu_first);
	if (menu_first)
		Load(MENU, true);
	Load(GAME, false);
	if (!menu_first)
		Load(MENU, true);
	CHECK(DistanceField(MENU));
	CHECK_FALSE(DistanceField(GAME));

	// The next match's game asks for it from distance fields; the menu's stays.
	f.fonts.ForgetDomain(GAME);
	Load(GAME, true);
	CHECK(DistanceField(GAME));
	CHECK(DistanceField(MENU));
	// And the one after loads it as a bitmap again.
	f.fonts.ForgetDomain(GAME);
	Load(GAME, false);
	CHECK_FALSE(DistanceField(GAME));
	CHECK(DistanceField(MENU));
	f.files.domain = GAME;
	CHECK_FALSE(f.fonts.DistanceFieldText());
	f.files.domain = MENU;
	CHECK(f.fonts.DistanceFieldText());
}

TEST_CASE("A menu that loads a font as a bitmap keeps it so when a game asks for it from distance fields")
{
	constexpr int GAME = 0, MENU = 1;
	Fixture g(RmlGui::FontRendering::PerFace);
	g.files.domain = MENU;
	REQUIRE(g.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight::Auto));
	g.files.domain = GAME;
	REQUIRE(g.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	CHECK(Fixture::DistanceField(g.Handle("LatoLatin")));
	g.files.domain = MENU;
	CHECK_FALSE(Fixture::DistanceField(g.Handle("LatoLatin")));
}

TEST_CASE("Distance-field text reads em effects as the text's size where bitmap text refuses them")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	f.Show("font-effect: outline(0.1em #fff), shadow(1px 1px #000);", "ab ab");
	CHECK(f.Quads() == 3 * 4); // the shadow, the outline and the letters
	CHECK(f.system.problems.empty());
}

TEST_CASE("Distance-field text leaves out an existing effect in another unit, and draws the rest of the list")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	const char* effects = GENERATE("shadow(2dp 2dp #000), outline(1px #fff)", "shadow(1em 2dp #000), outline(1px #fff)");
	CAPTURE(effects);
	f.Show(std::string("font-effect: ") + effects + ";", "ab ab");
	CHECK(f.Quads() == 2 * 4); // the outline and the letters
	const auto said = std::count_if(f.system.problems.begin(), f.system.problems.end(),
		[](const Rml::String& problem) { return problem.find("px or em") != Rml::String::npos; });
	CHECK(said == 1);
	CHECK(f.system.problems.size() == 1);
}

TEST_CASE("A variable font is drawn in the weight asked for")
{
	using Style = Rml::Style::FontStyle;
	const auto rendering = GENERATE(RmlGui::FontRendering::PerFace, RmlGui::FontRendering::DistanceField, RmlGui::FontRendering::Bitmap);
	Fixture f(rendering);
	const bool distance_field = rendering != RmlGui::FontRendering::Bitmap;
	const auto Width = [&](int weight) {
		const Rml::FontFaceHandle handle = f.Handle("variable", Style::Normal, weight);
		CHECK(Fixture::DistanceField(handle) == distance_field);
		return f.fonts.GetStringWidth(handle, "AAAA", Rml::TextShapingContext{f.language});
	};
	SECTION("one weight")
	{
		REQUIRE(f.fonts.LoadFace(VARIABLE, 0, false, Rml::Style::FontWeight(700), true));
		CHECK(Width(700) == 80);
		CHECK(Width(400) == 80); // the only one loaded
	}
	SECTION("each of its weights")
	{
		REQUIRE(f.fonts.LoadFace(VARIABLE, 0, false, Rml::Style::FontWeight::Auto, true));
		CHECK(Width(400) == 40);
		CHECK(Width(700) == 80);
	}
	SECTION("a weight it does not have")
	{
		CHECK_FALSE(f.fonts.LoadFace(VARIABLE, 0, false, Rml::Style::FontWeight(500), true));
		CHECK(f.Handle("variable", Style::Normal, 500) == 0);
	}
}

TEST_CASE("A variable font without a table of advances is spaced as it is drawn")
{
	std::vector<Rml::byte> font;
	{
		PathFiles disk;
		const Rml::FileHandle file = disk.Open(VARIABLE);
		REQUIRE(file);
		font.resize(disk.Length(file));
		REQUIRE(disk.Read(font.data(), font.size(), file) == font.size());
		disk.Close(file);
	}
	const std::string tag = "HVAR";
	const auto table = std::search(font.begin(), font.end(), tag.begin(), tag.end());
	REQUIRE(table != font.end());
	table[3] = 'S'; // a table nobody reads; they stay in order

	Fixture f(RmlGui::FontRendering::DistanceField);
	REQUIRE(f.fonts.LoadFontFace({font.data(), font.size()}, 0, "spaced", Rml::Style::FontStyle::Normal, Rml::Style::FontWeight::Auto, false));
	const Rml::TextShapingContext shaping{f.language};
	CHECK(f.fonts.GetStringWidth(f.Handle("spaced", Rml::Style::FontStyle::Normal, 400), "AAAA", shaping) == 40);
	CHECK(f.fonts.GetStringWidth(f.Handle("spaced", Rml::Style::FontStyle::Normal, 700), "AAAA", shaping) == 80);
}

TEST_CASE("A variable font's bitmap weights are matched beside a distance-field face")
{
	using Style = Rml::Style::FontStyle;
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFontFace(VARIABLE, 0, false, Rml::Style::FontWeight(400)));
	REQUIRE(f.fonts.LoadFace(VARIABLE, 0, false, Rml::Style::FontWeight(700), true));
	CHECK_FALSE(Fixture::DistanceField(f.Handle("variable", Style::Normal, 400)));
	CHECK(Fixture::DistanceField(f.Handle("variable", Style::Normal, 700)));
}

TEST_CASE("Effects of the same numbers in other units are other effects")
{
	Fixture f(RmlGui::FontRendering::PerFace);
	REQUIRE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	// How far right of the letter its shadow lies.
	const auto Shift = [&](const char* effect) {
		f.Show(std::string("font-effect: ") + effect + ";", "a");
		float letter = 0.0f, shadow = 0.0f;
		for (const auto& draw: f.render.draws) {
			for (const Rml::Vertex& vertex: draw.vertices)
				(vertex.colour.green == 0 ? shadow : letter) += vertex.position.x / 4.0f;
		}
		return shadow - letter;
	};
	CHECK(Shift("shadow(1px 1px #ff0000)") == Catch::Approx(1.0f));
	CHECK(Shift("shadow(1em 1em #ff0000)") == Catch::Approx(20.0f));
	CHECK(Shift("shadow(1px 1px #ff0000)") == Catch::Approx(1.0f));
}

TEST_CASE("Without a renderer for distance fields, bitmap text works and a distance-field face does not load")
{
	const auto rendering = GENERATE(RmlGui::FontRendering::PerFace, RmlGui::FontRendering::DistanceField);
	Fixture f(rendering, {});
	CHECK_FALSE(f.fonts.LoadFace(LATO, 0, false, Rml::Style::FontWeight::Auto, true));
	REQUIRE(f.fonts.LoadFontFace(LATO, 0, false, Rml::Style::FontWeight::Auto));
	CHECK_FALSE(Fixture::DistanceField(f.Handle("latolatin")));
	f.Show("font-effect: outline(2px #00ff00);", "abc");
	CHECK(f.Quads() == 6);
}
