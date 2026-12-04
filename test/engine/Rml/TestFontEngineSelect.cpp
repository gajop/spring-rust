/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Which font engine draws a face (rts/Rml/Fonts/FontEngineSelect.h): the game's choice per face,
// the player's RmlDistanceFieldText over it, and font effects for both kinds of face. No GL:
// textures are handles from a stub.

#include <catch_amalgamated.hpp>

#include "Rml/Fonts/FontEngineSelect.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FontEffect.h>
#include <RmlUi/Core/FontEffectInstancer.h>
#include <RmlUi/Core/FontGlyph.h>
#include <RmlUi/Core/FontMetrics.h>
#include <RmlUi/Core/PropertyDictionary.h>
#include <RmlUi/Core/PropertySpecification.h>
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/StringUtilities.h>
#include <RmlUi/Core/TextShapingContext.h>

#include <cstdlib>
#include <string>

namespace
{
class NullRenderInterface : public Rml::RenderInterface
{
public:
	Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>, Rml::Span<const int>) override { return 1; }
	void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f, Rml::TextureHandle) override {}
	void ReleaseGeometry(Rml::CompiledGeometryHandle) override {}
	Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String&) override
	{
		dimensions = {};
		return {};
	}
	Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return 1; }
	void ReleaseTexture(Rml::TextureHandle) override {}
	void EnableScissorRegion(bool) override {}
	void SetScissorRegion(Rml::Rectanglei) override {}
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

struct Fixture
{
	NullRenderInterface render;
	RmlGui::FontEngineSelect fonts;

	explicit Fixture(RmlGui::FontRendering rendering)
		: fonts(rendering, [](Rml::Span<const Rml::byte>, Rml::Vector2i, float) { return Rml::TextureHandle(1); })
	{
		Rml::SetRenderInterface(&render);
		Rml::SetFontEngineInterface(&fonts);
		REQUIRE(Rml::Initialise());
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

	int Width(Rml::FontFaceHandle handle) { return fonts.GetStringWidth(handle, "Ship Game", Rml::TextShapingContext{language}); }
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
		Rml::Vector2i origin = {0, 0}, dimensions = {10, 12};
		CHECK(Effect("outline")->GetGlyphMetrics(origin, dimensions, glyph));
		CHECK(dimensions == Rml::Vector2i(12, 14));
		CHECK_FALSE(Effect("bevel")->GetGlyphMetrics(origin, dimensions, glyph));
	}
	SECTION("bitmap only: RmlUi's own outline, bevel accepted and not drawn")
	{
		Fixture f(RmlGui::FontRendering::Bitmap);
		Rml::Vector2i origin = {0, 0}, dimensions = {10, 12};
		CHECK(Effect("outline")->GetGlyphMetrics(origin, dimensions, glyph));
		CHECK_FALSE(Effect("bevel")->GetGlyphMetrics(origin, dimensions, glyph));
	}
}
