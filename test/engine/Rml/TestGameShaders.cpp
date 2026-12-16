/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// The `glsl` decorator and filter (rts/Rml/Backends/RmlUi_GameShaders.h) without a GL context:
// what their RCSS declares and how a filter's barrel bends the pointer an element is hit-tested
// with. Whether the shaders compile and draw is checked in a running engine
// (test/wasm_api/data/menu_gfx_example).

#include <catch_amalgamated.hpp>

#include "Rml/Backends/RmlUi_GameShaders.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/RenderInterface.h>

#include <algorithm>
#include <cmath>
#include <cstring>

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

	// What the glsl filter handed the renderer, the last time one was compiled.
	Rml::CompiledFilterHandle CompileFilter(const Rml::String& name, const Rml::Dictionary& parameters) override
	{
		if (name == "glsl") {
			filters++;
			barrel = Rml::Get(parameters, "barrel", Rml::Vector2f(-1.0f));
			element = Rml::Get(parameters, "element", static_cast<void*>(nullptr));
			params[0] = Rml::Get(parameters, "param0", -1.0f);
			params[1] = Rml::Get(parameters, "param1", -1.0f);
			if (Rml::Get(parameters, "path", Rml::String()) == broken)
				return 0;
		}
		return 1;
	}
	void ReleaseFilter(Rml::CompiledFilterHandle) override {}
	Rml::LayerHandle PushLayer() override { return 1; }
	void CompositeLayers(Rml::LayerHandle, Rml::LayerHandle, Rml::BlendMode, Rml::Span<const Rml::CompiledFilterHandle>) override {}
	void PopLayer() override {}

	int filters = 0;
	Rml::Vector2f barrel;
	void* element = nullptr;
	float params[2] = {};
	// The shader file that does not compile.
	Rml::String broken;
};

// Every shader file the document names exists and holds a line of GLSL.
class ShaderFiles : public Rml::FileInterface
{
public:
	Rml::FileHandle Open(const Rml::String& path) override
	{
		opened = path;
		return 1;
	}
	void Close(Rml::FileHandle) override { offset = 0; }
	size_t Read(void* buffer, size_t size, Rml::FileHandle) override
	{
		const size_t n = std::min(size, source.size() - offset);
		std::memcpy(buffer, source.data() + offset, n);
		offset += n;
		return n;
	}
	bool Seek(Rml::FileHandle, long position, int origin) override
	{
		offset = origin == SEEK_END ? source.size() + position : origin == SEEK_CUR ? offset + position : position;
		return true;
	}
	size_t Tell(Rml::FileHandle) override { return offset; }

	Rml::String opened;

private:
	const Rml::String source = "void main() { finalColor = rml_sample(rml_barrel(rml_screen())); }\n";
	size_t offset = 0;
};

struct Fixture
{
	NullRenderInterface render;
	ShaderFiles files;
	Rml::Context* context = nullptr;
	Rml::ElementDocument* document = nullptr;

	Fixture()
	{
		Rml::SetRenderInterface(&render);
		Rml::SetFileInterface(&files);
		REQUIRE(Rml::Initialise());
		RmlGui::RegisterGameShaders();
		context = Rml::CreateContext("game-shaders", {1000, 500});
		REQUIRE(context != nullptr);
		document = context->CreateDocument();
		REQUIRE(document != nullptr);
		document->SetProperty("width", "1000px");
		document->SetProperty("height", "500px");
		document->Show();
	}

	~Fixture()
	{
		Rml::Shutdown();
		RmlGui::ReleaseGameShaders();
	}

	Rml::Element* Panel(const char* filter)
	{
		document->SetInnerRML(R"(<div id="panel"/>)");
		Rml::Element* panel = document->GetElementById("panel");
		panel->SetProperty("position", "absolute");
		panel->SetProperty("left", "100px");
		panel->SetProperty("top", "50px");
		panel->SetProperty("width", "400px");
		panel->SetProperty("height", "200px");
		panel->SetProperty("display", "block");
		panel->SetProperty("filter", filter);
		Frame();
		return panel;
	}

	// A document of `body` over those before it, its body covering the context and styled as given.
	Rml::ElementDocument* Page(const std::string& style, const std::string& body)
	{
		Rml::ElementDocument* page = context->LoadDocumentFromMemory(
			"<rml><head><style>body { width: 1000px; height: 500px; } div { display: block; position: absolute; } " + style +
			"</style></head><body>" + body + "</body></rml>");
		REQUIRE(page != nullptr);
		page->Show();
		return page;
	}

	// The element a click at the window point lands on.
	Rml::String Hit(Rml::Vector2f at)
	{
		const Rml::Element* element = context->GetElementAtPoint(RmlGui::MapPointerThroughFilters(context, at));
		return element != nullptr ? element->GetId() : Rml::String();
	}
	bool Straight(Rml::Vector2f at) { return RmlGui::MapPointerThroughFilters(context, at) == at; }

	void Frame()
	{
		context->Update();
		context->Render();
	}
};
}

TEST_CASE("BarrelSource keeps the middle and the middles of the edges, and bends the corners")
{
	const Rml::Vector2f size = {400.0f, 200.0f};
	const Rml::Vector2f k = {0.05f, 0.1f};
	auto near = [](Rml::Vector2f a, Rml::Vector2f b) {
		return std::abs(a.x - b.x) < 1e-3f && std::abs(a.y - b.y) < 1e-3f;
	};

	CHECK(near(RmlGui::BarrelSource({200, 100}, size, k), {200, 100}));
	CHECK(near(RmlGui::BarrelSource({0, 100}, size, k), {0, 100}));
	CHECK(near(RmlGui::BarrelSource({400, 100}, size, k), {400, 100}));
	CHECK(near(RmlGui::BarrelSource({200, 0}, size, k), {200, 0}));
	CHECK(near(RmlGui::BarrelSource({37, 151}, size, {0, 0}), {37, 151}));

	// k > 0: a point near a corner shows content further out (a curved screen's corners fall off).
	const Rml::Vector2f corner = RmlGui::BarrelSource({20, 10}, size, k);
	CHECK(corner.x < 20.0f);
	CHECK(corner.y < 10.0f);
	// c' = c (1 + k r^2) / (1 + k), c = (-0.9, -0.9), r^2 = 1.62.
	CHECK(corner.x == Catch::Approx((-0.9f * (1 + 0.05f * 1.62f) / 1.05f * 0.5f + 0.5f) * 400.0f));
	CHECK(corner.y == Catch::Approx((-0.9f * (1 + 0.1f * 1.62f) / 1.1f * 0.5f + 0.5f) * 200.0f));
}

TEST_CASE("A glsl filter reads its shader, colours, numbers and barrel, and bends the pointer over its element")
{
	Fixture fixture;

	Rml::Element* panel = fixture.Panel(R"(glsl("shaders/crt.glsl" #102030 0.25 0.5 barrel 0.05 0.1 4px))");
	CHECK(fixture.files.opened == "shaders/crt.glsl");
	REQUIRE(fixture.render.filters >= 1);
	CHECK(fixture.render.barrel.x == Catch::Approx(0.05f));
	CHECK(fixture.render.barrel.y == Catch::Approx(0.1f));
	CHECK(fixture.render.params[0] == Catch::Approx(0.25f));
	CHECK(fixture.render.params[1] == Catch::Approx(0.5f));
	CHECK(fixture.render.element == panel);

	// Inside the panel: the point whose content shows there; outside it: unchanged.
	const Rml::Vector2f at = {120.0f, 60.0f};
	const Rml::Vector2f bent = RmlGui::MapPointerThroughFilters(fixture.context, at);
	const Rml::Vector2f expected = Rml::Vector2f(100, 50) + RmlGui::BarrelSource(at - Rml::Vector2f(100, 50), {400, 200}, {0.05f, 0.1f});
	CHECK(bent.x == Catch::Approx(expected.x));
	CHECK(bent.y == Catch::Approx(expected.y));
	const Rml::Vector2f outside = RmlGui::MapPointerThroughFilters(fixture.context, {700.0f, 400.0f});
	CHECK(outside.x == 700.0f);
	CHECK(outside.y == 400.0f);

	// Another context is not bent by this one's filters.
	Rml::Context* other = Rml::CreateContext("game-shaders-other", {1000, 500});
	const Rml::Vector2f elsewhere = RmlGui::MapPointerThroughFilters(other, at);
	CHECK(elsewhere.x == at.x);
	CHECK(elsewhere.y == at.y);

	// The filter taken off: the pointer goes straight through.
	panel->SetProperty("filter", "none");
	fixture.Frame();
	const Rml::Vector2f straight = RmlGui::MapPointerThroughFilters(fixture.context, at);
	CHECK(straight.x == at.x);
	CHECK(straight.y == at.y);
}

TEST_CASE("A glsl filter without the barrel keyword does not bend the pointer")
{
	Fixture fixture;

	// Nine numbers: the ninth falls through to the barrel's own numbers, without the keyword.
	fixture.Panel(R"(glsl("shaders/plain.glsl" 1 2 3 4 5 6 7 8 9))");
	REQUIRE(fixture.render.filters >= 1);
	CHECK(fixture.render.barrel.x == 0.0f);
	CHECK(fixture.render.barrel.y == 0.0f);
	const Rml::Vector2f at = RmlGui::MapPointerThroughFilters(fixture.context, {120.0f, 60.0f});
	CHECK(at.x == 120.0f);
	CHECK(at.y == 60.0f);
}

TEST_CASE("A glsl decorator reads its shader and does not bend the pointer")
{
	Fixture fixture;

	// Decorators are instanced from the document's style sheet.
	Rml::ElementDocument* document = fixture.context->LoadDocumentFromMemory(R"(<rml><head><style>
		body { width: 1000px; height: 500px; }
		#panel { display: block; width: 100px; height: 100px; decorator: glsl("shaders/panel.glsl" #ff0000 #00ff00 2 3); }
		</style></head><body><div id="panel"/></body></rml>)");
	REQUIRE(document != nullptr);
	document->Show();
	fixture.Frame();
	CHECK(fixture.files.opened == "shaders/panel.glsl");
	const Rml::Vector2f at = RmlGui::MapPointerThroughFilters(fixture.context, {10.0f, 10.0f});
	CHECK(at.x == 10.0f);
	CHECK(at.y == 10.0f);
}

TEST_CASE("A glsl filter that did not compile does not bend the pointer")
{
	Fixture fixture;
	fixture.render.broken = "shaders/broken.glsl";
	Rml::Element* panel = fixture.Panel(R"(glsl("shaders/broken.glsl" barrel 0.15 0.15))");
	REQUIRE(fixture.render.filters >= 1);
	CHECK(fixture.Straight({120.0f, 60.0f}));

	// One that does, then the broken one again: what is drawn decides.
	panel->SetProperty("filter", R"(glsl("shaders/crt.glsl" barrel 0.15 0.15))");
	fixture.Frame();
	CHECK_FALSE(fixture.Straight({120.0f, 60.0f}));
	panel->SetProperty("filter", R"(glsl("shaders/broken.glsl" barrel 0.15 0.15))");
	fixture.Frame();
	CHECK(fixture.Straight({120.0f, 60.0f}));
}

TEST_CASE("A barrel bends clicks on its own picture only")
{
	Fixture fixture;
	const std::string barrel = R"(filter: glsl("shaders/crt.glsl" barrel 0.15 0.15);)";

	SECTION("a panel over a curved page is not bent; the page beside it is")
	{
		fixture.Page("body { " + barrel + " } #under { left: 0px; top: 0px; width: 500px; height: 500px; }", R"(<div id="under"/>)");
		// Its body lets clicks through beside the panel.
		fixture.Page("body { pointer-events: none; } #over { pointer-events: auto; left: 30px; top: 30px; width: 100px; height: 100px; }",
			R"(<div id="over"/>)");
		fixture.Frame();
		CHECK(fixture.Straight({50.0f, 50.0f}));
		CHECK(fixture.Hit({50.0f, 50.0f}) == "over");
		CHECK_FALSE(fixture.Straight({200.0f, 50.0f}));
		CHECK(fixture.Hit({200.0f, 50.0f}) == "under");
		// Just outside the panel, where the page's bend reaches under it: still the page.
		const Rml::Vector2f beside = {135.0f, 50.0f};
		CHECK(fixture.Hit(beside) == "under");
	}
	SECTION("of two filtered panels that overlap, the upper one bends")
	{
		fixture.Page("#a, #b { width: 400px; height: 200px; " + barrel + " } #a { left: 100px; top: 50px; } #b { left: 300px; top: 100px; }",
			R"(<div id="a"/><div id="b"/>)");
		fixture.Frame();
		const Rml::Vector2f both = {320.0f, 115.0f};
		const Rml::Vector2f bent = RmlGui::MapPointerThroughFilters(fixture.context, both);
		const Rml::Vector2f expected = Rml::Vector2f(300, 100) + RmlGui::BarrelSource(both - Rml::Vector2f(300, 100), {400, 200}, {0.15f, 0.15f});
		CHECK(bent.x == Catch::Approx(expected.x));
		CHECK(bent.y == Catch::Approx(expected.y));
	}
	SECTION("a filter inside a filtered page is reached through both, the page's first")
	{
		fixture.Page("body { " + barrel + " } #inner { left: 100px; top: 50px; width: 400px; height: 200px; " + barrel + " }",
			R"(<div id="inner"/>)");
		fixture.Frame();
		const Rml::Vector2f at = {160.0f, 100.0f};
		const Rml::Vector2f page = RmlGui::BarrelSource(at, {1000, 500}, {0.15f, 0.15f});
		const Rml::Vector2f inner = Rml::Vector2f(100, 50) + RmlGui::BarrelSource(page - Rml::Vector2f(100, 50), {400, 200}, {0.15f, 0.15f});
		const Rml::Vector2f bent = RmlGui::MapPointerThroughFilters(fixture.context, at);
		CHECK(bent.x == Catch::Approx(inner.x));
		CHECK(bent.y == Catch::Approx(inner.y));
	}
	SECTION("a page that lets clicks through still bends them onto its buttons")
	{
		fixture.Page("body { pointer-events: none; " + barrel + " } #button { pointer-events: auto; left: 40px; top: 40px; width: 160px; height: 56px; }",
			R"(<div id="button"/>)");
		fixture.Frame();
		// Near the corner the picture shows the button lower and further in than its box lies.
		CHECK(fixture.Hit({60.0f, 98.0f}) == "button");
		CHECK(fixture.Hit({42.0f, 42.0f}) != "button");
		// Beside it the page below has the pointer, and that one is not bent.
		CHECK(fixture.Straight({700.0f, 400.0f}));
	}
	SECTION("a panel that lets clicks through, over or under its siblings")
	{
		// A button whose place in the picture is clear of its box, and something to hit below it.
		const std::string style = "#glass { pointer-events: none; left: 0px; top: 0px; width: 1000px; height: 500px; " + barrel +
			" } #button { pointer-events: auto; left: 10px; top: 25px; width: 30px; height: 30px; } "
			"#other { left: 0px; top: 0px; width: 1000px; height: 500px; } ";
		const std::string glass = R"(<div id="glass"><div id="button"/></div>)", other = R"(<div id="other"/>)";
		const Rml::Vector2f shown = {50.0f, 50.0f}; // its content is from (24, 38)

		const auto Check = [&](const std::string& more, const std::string& body, const char* expected) {
			Rml::ElementDocument* page = fixture.Page(style + more, body);
			fixture.Frame();
			CAPTURE(more, body);
			CHECK(fixture.Hit(shown) == expected);
			CHECK(fixture.Straight({700.0f, 400.0f}));
			fixture.context->UnloadDocument(page);
			fixture.Frame();
		};
		Check("", other + glass, "button");
		Check("", glass + other, "other");
		Check("#glass { z-index: 1; }", glass + other, "button");
		Check("#other { z-index: 1; }", other + glass, "other");
		Check("#glass { z-index: -1; }", other + glass, "other");
		// Under what is not positioned a filter's element never lies.
		Check("#other { position: static; }", glass + other, "button");
		// Within a holder that is no stacking context of its own, and within one that is.
		Check("#holder { position: static; } #glass { z-index: 2; } #other { z-index: 1; }", R"(<div id="holder">)" + glass + "</div>" + other,
			"button");
		Check("#holder { z-index: 0; } #glass { z-index: 2; } #other { z-index: 1; }", R"(<div id="holder">)" + glass + "</div>" + other,
			"other");
		// Two of them: the upper one's button.
		Check("#other { pointer-events: none; " + barrel + " } #second { left: 10px; top: 25px; width: 30px; height: 30px; pointer-events: auto; }",
			glass + R"(<div id="other"><div id="second"/></div>)", "second");
		Check("#other { pointer-events: none; " + barrel + " } #second { left: 10px; top: 25px; width: 30px; height: 30px; pointer-events: auto; }",
			R"(<div id="other"><div id="second"/></div>)" + glass, "button");
	}
	SECTION("a barrel on a backdrop-filter bends what is behind, not the element")
	{
		fixture.Page(R"(#glass { left: 100px; top: 50px; width: 400px; height: 200px; backdrop-filter: glsl("shaders/crt.glsl" barrel 0.15 0.15); })",
			R"(<div id="glass"/>)");
		fixture.Frame();
		REQUIRE(fixture.render.filters >= 1);
		CHECK(fixture.Straight({120.0f, 60.0f}));
	}
}

TEST_CASE("The pointer a shader follows is bent by the pictures it is drawn into")
{
	Fixture fixture;
	fixture.Page(R"(body { filter: glsl("shaders/crt.glsl" barrel 0.15 0.15); } )"
		R"(#inner { left: 100px; top: 50px; width: 400px; height: 200px; filter: glsl("shaders/crt.glsl" barrel 0.1 0.1); } )"
		"#label { left: 10px; top: 10px; width: 50px; height: 50px; }",
		R"(<div id="inner"><div id="label"/></div><div id="plain"/>)");
	Rml::ElementDocument* page = fixture.context->GetDocument(fixture.context->GetNumDocuments() - 1);
	fixture.Frame();

	const Rml::Vector2f at = {160.0f, 100.0f};
	const Rml::Vector2f in_page = RmlGui::BarrelSource(at, {1000, 500}, {0.15f, 0.15f});
	const Rml::Vector2f in_inner = Rml::Vector2f(100, 50) + RmlGui::BarrelSource(in_page - Rml::Vector2f(100, 50), {400, 200}, {0.1f, 0.1f});
	const auto Near = [](Rml::Vector2f a, Rml::Vector2f b) { return std::abs(a.x - b.x) < 0.01f && std::abs(a.y - b.y) < 0.01f; };

	Rml::Element* inner = page->GetElementById("inner");
	CHECK(Near(RmlGui::PointerInside(page->GetElementById("plain"), true, at), in_page));
	CHECK(Near(RmlGui::PointerInside(page->GetElementById("label"), true, at), in_inner));
	// A decorator of the filtered element is in its picture; the filter's shader draws the picture.
	CHECK(Near(RmlGui::PointerInside(inner, true, at), in_inner));
	CHECK(Near(RmlGui::PointerInside(inner, false, at), in_page));
	CHECK(Near(RmlGui::PointerInside(page, false, at), at));
	// Another document over the same point.
	CHECK(Near(RmlGui::PointerInside(fixture.document, true, at), at));
}

TEST_CASE("The region a barrel reads holds every point it samples")
{
	const Rml::Vector2f origin = {100.0f, 50.0f};
	const Rml::Vector2f size = {400.0f, 200.0f};
	for (const Rml::Vector2f k: {Rml::Vector2f(0.15f, 0.15f), {0.02f, 0.3f}, {-0.3f, -0.3f}, {-0.9f, 0.5f}, {0.0f, 0.0f}}) {
		for (const Rml::Rectanglei region: {Rml::Rectanglei::FromPositionSize({100, 50}, {400, 200}), // the whole box
				 Rml::Rectanglei::FromPositionSize({100, 50}, {90, 40}),                                // clipped to a corner
				 Rml::Rectanglei::FromPositionSize({350, 60}, {100, 180}), Rml::Rectanglei::FromPositionSize({80, 30}, {440, 240})}) {
			const Rml::Rectanglei reads = RmlGui::BarrelReads(region, origin, size, k);
			CAPTURE(k.x, k.y, region.p0.x, region.p0.y, region.p1.x, region.p1.y);
			bool holds = reads.Join(region) == reads;
			for (int y = region.Top(); y < region.Bottom(); y++) {
				for (int x = region.Left(); x < region.Right(); x++) {
					const Rml::Vector2f from = origin + RmlGui::BarrelSource(Rml::Vector2f(x + 0.5f, y + 0.5f) - origin, size, k);
					holds = holds && from.x >= reads.Left() && from.x <= reads.Right() && from.y >= reads.Top() && from.y <= reads.Bottom();
				}
			}
			CHECK(holds);
		}
	}
	// No more than a corner's reach: the whole box under a slight bend grows by its corners' shift.
	const Rml::Rectanglei box = Rml::Rectanglei::FromPositionSize({100, 50}, {400, 200});
	const Rml::Rectanglei reads = RmlGui::BarrelReads(box, origin, size, {0.15f, 0.15f});
	CHECK(reads.Width() < 400 * 1.15f);
	CHECK(reads.Height() < 200 * 1.2f);
}
