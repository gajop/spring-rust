/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// The `glsl` decorator and filter (rts/Rml/Backends/RmlUi_GameShaders.h) without a GL context:
// what their RCSS declares and how a filter's barrel bends the pointer an element is hit-tested
// with. Whether the shaders compile and draw is checked in a running engine
// (test/wasm_api/data/menu_gfx_example).

#include <catch_amalgamated.hpp>

#include "Rml/Backends/RmlUi_GameShaders.h"
#include "Rml/Backends/RmlUi_PointerDispatch.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/RenderInterface.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <string>
#include <utility>
#include <vector>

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
	void EnableScissorRegion(bool enable) override
	{
		if (!enable)
			scissor = Rml::Rectanglei::MakeInvalid();
	}
	void SetScissorRegion(Rml::Rectanglei region) override { scissor = region; }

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
			if (!Rml::Get(parameters, "backdrop", false))
				bent[++last_bent] = static_cast<Rml::Element*>(element);
			return last_bent + 1;
		}
		return 1;
	}
	void ReleaseFilter(Rml::CompiledFilterHandle filter) override { bent.erase(filter - 1); }
	Rml::LayerHandle PushLayer() override
	{
		layers++;
		return 1;
	}
	// As the engine's: a bent picture is drawn within the scissor.
	void CompositeLayers(Rml::LayerHandle, Rml::LayerHandle, Rml::BlendMode, Rml::Span<const Rml::CompiledFilterHandle> handles) override
	{
		composites++;
		for (const Rml::CompiledFilterHandle handle: handles) {
			if (const auto element = bent.find(handle - 1); element != bent.end())
				RmlGui::PictureDrawn(element->second, scissor);
		}
	}
	void PopLayer() override {}

	Rml::Rectanglei scissor = Rml::Rectanglei::MakeInvalid();
	// The elements of the compiled glsl filters (not backdrop), each by its handle less 1.
	std::map<Rml::CompiledFilterHandle, Rml::Element*> bent;
	Rml::CompiledFilterHandle last_bent = 0;
	int filters = 0;
	int composites = 0;
	int layers = 0;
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
		const auto point = RmlGui::MapPointerThroughFilters(context, Rml::Vector2i(at));
		const Rml::Element* element = point ? context->GetElementAtPoint(Rml::Vector2f(*point)) : nullptr;
		return element != nullptr ? element->GetId() : Rml::String();
	}
	// The point it is hit-tested at; far outside when it is not.
	Rml::Vector2f Mapped(Rml::Vector2f at) { return Rml::Vector2f(RmlGui::MapPointerThroughFilters(context, Rml::Vector2i(at)).value_or(Rml::Vector2i(-9999))); }
	bool Straight(Rml::Vector2f at) { return Mapped(at) == at; }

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
	const Rml::Vector2f bent = fixture.Mapped(at);
	const Rml::Vector2f expected = Rml::Vector2f(100, 50) + RmlGui::BarrelSource(at - Rml::Vector2f(100, 50), {400, 200}, {0.05f, 0.1f});
	CHECK(bent.x == std::round(expected.x));
	CHECK(bent.y == std::round(expected.y));
	const Rml::Vector2f outside = fixture.Mapped({700.0f, 400.0f});
	CHECK(outside.x == 700.0f);
	CHECK(outside.y == 400.0f);

	// Another context is not bent by this one's filters.
	Rml::Context* other = Rml::CreateContext("game-shaders-other", {1000, 500});
	CHECK(RmlGui::MapPointerThroughFilters(other, Rml::Vector2i(at)) == Rml::Vector2i(at));

	// The filter taken off: the pointer goes straight through.
	panel->SetProperty("filter", "none");
	fixture.Frame();
	const Rml::Vector2f straight = fixture.Mapped(at);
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
	const Rml::Vector2f at = fixture.Mapped({120.0f, 60.0f});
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
	const Rml::Vector2f at = fixture.Mapped({10.0f, 10.0f});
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

TEST_CASE("A backdrop filter that did not compile leaves the backdrop as it is")
{
	Fixture fixture;
	fixture.render.broken = "shaders/broken.glsl";
	Rml::Element* panel = fixture.Panel("none");
	// The layers composited in a frame with the panel's backdrop filters.
	const auto Composites = [&](const char* backdrop) {
		panel->SetProperty("backdrop-filter", backdrop);
		fixture.Frame();
		fixture.render.composites = 0;
		fixture.Frame();
		return fixture.render.composites;
	};
	const int none = Composites("none");
	CHECK(Composites(R"(glsl("shaders/broken.glsl"))") == none);
	// Its siblings that did compile are drawn.
	CHECK(Composites(R"(glsl("shaders/crt.glsl"))") == none + 2);
	CHECK(Composites(R"(glsl("shaders/broken.glsl") glsl("shaders/crt.glsl"))") == none + 2);
}

TEST_CASE("An element whose filters did not compile is drawn as without them")
{
	Fixture fixture;
	fixture.render.broken = "shaders/broken.glsl";
	Rml::Element* panel = fixture.Panel("none");
	// The layers pushed and composited in a frame with the panel's filters: none clips what overflows it
	// (a dropdown), which a click still reaches.
	const auto Drawn = [&](const char* filter) {
		panel->SetProperty("filter", filter);
		fixture.Frame();
		fixture.render.composites = 0;
		fixture.render.layers = 0;
		fixture.Frame();
		return std::pair{fixture.render.layers, fixture.render.composites};
	};
	const auto none = Drawn("none");
	CHECK(Drawn(R"(glsl("shaders/broken.glsl"))") == none);
	CHECK(Drawn(R"(glsl("shaders/broken.glsl") glsl("shaders/broken.glsl" barrel 0.1 0.1))") == none);
	// Its siblings that did compile are drawn, in a layer of its own.
	const auto drawn = std::pair{none.first + 1, none.second + 1};
	CHECK(Drawn(R"(glsl("shaders/crt.glsl"))") == drawn);
	CHECK(Drawn(R"(glsl("shaders/broken.glsl") glsl("shaders/crt.glsl"))") == drawn);
	CHECK(Drawn(R"(glsl("shaders/broken.glsl"))") == none);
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
		CHECK_FALSE(fixture.Straight({200.0f, 30.0f}));
		CHECK(fixture.Hit({200.0f, 30.0f}) == "under");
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
		const Rml::Vector2f bent = fixture.Mapped(both);
		const Rml::Vector2f expected = Rml::Vector2f(300, 100) + RmlGui::BarrelSource(both - Rml::Vector2f(300, 100), {400, 200}, {0.15f, 0.15f});
		CHECK(bent.x == std::round(expected.x));
		CHECK(bent.y == std::round(expected.y));
	}
	SECTION("a filter inside a filtered page is reached through both, the page's first")
	{
		fixture.Page("body { " + barrel + " } #inner { left: 100px; top: 50px; width: 400px; height: 200px; " + barrel + " }",
			R"(<div id="inner"/>)");
		fixture.Frame();
		const Rml::Vector2f at = {160.0f, 100.0f};
		const Rml::Vector2f page = RmlGui::BarrelSource(at, {1000, 500}, {0.15f, 0.15f});
		const Rml::Vector2f inner = Rml::Vector2f(100, 50) + RmlGui::BarrelSource(page - Rml::Vector2f(100, 50), {400, 200}, {0.15f, 0.15f});
		const Rml::Vector2f bent = fixture.Mapped(at);
		CHECK(bent.x == std::round(inner.x));
		CHECK(bent.y == std::round(inner.y));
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
	SECTION("what a panel does not show where it would lie flat is not hit")
	{
		// The button lies flat over `shown`, where its panel shows what is at (24, 38): nothing.
		const Rml::Vector2f shown = {50.0f, 50.0f};
		const std::string style = "#glass { pointer-events: none; left: 0px; top: 0px; width: 1000px; height: 500px; " + barrel +
			" } #button { pointer-events: auto; left: 40px; top: 44px; width: 30px; height: 30px; } "
			"#a { left: 40px; top: 40px; width: 30px; height: 30px; } #b { left: 10px; top: 25px; width: 25px; height: 30px; } ";
		fixture.Page(style, R"(<div id="a"/><div id="b"/><div id="glass"><div id="button"/></div>)");
		fixture.Frame();
		// `a` is seen, and RmlUi cannot be led to it; neither `b` nor the button may take it.
		CHECK(fixture.Hit(shown) == "");
		CHECK(fixture.Hit({42.0f, 41.0f}) == "a"); // clear of the button
		CHECK(fixture.Hit({15.0f, 30.0f}) == "b");
	}
	SECTION("what overflows a bent panel is not drawn and not hit")
	{
		fixture.Page("#panel { left: 100px; top: 100px; width: 200px; height: 100px; " + barrel + " } #far { left: 250px; top: 20px; width: 100px; height: 50px; } "
			"#under { left: 0px; top: 0px; width: 1000px; height: 500px; }",
			R"(<div id="under"/><div id="panel"><div id="far"/></div>)");
		fixture.Frame();
		CHECK(fixture.Hit({295.0f, 150.0f}) == "panel");
		CHECK(fixture.Hit({470.0f, 150.0f}) == "under");
		// `under` is seen here too, but RmlUi would find what is not.
		CHECK(fixture.Hit({420.0f, 150.0f}) == "");
	}
	SECTION("what overflows a bent panel is hit where the picture still shows it")
	{
		const auto Seen = [&](Rml::Vector2f at) {
			const Rml::Element* element = RmlGui::ElementSeenAt(fixture.context, at);
			return element != nullptr ? element->GetId() : Rml::String();
		};
		// The panel ends at x = 300; its child lies beyond it, up to 345.
		const auto Show = [&](const std::string& style) {
			fixture.Page("#panel { left: 100px; top: 100px; width: 200px; height: 100px; " + style + " } #near { left: 205px; top: 0px; width: 40px; height: 100px; } "
				"#under { left: 0px; top: 0px; width: 1000px; height: 500px; }",
				R"(<div id="under"/><div id="panel"><div id="near"/></div>)");
			fixture.Frame();
		};
		Show(barrel);
		CHECK(Seen({318.0f, 150.0f}) == "under");
		// A blur reaches three times its length.
		Show(R"(filter: glsl("shaders/crt.glsl" barrel 0.15 0.15 10px);)");
		CHECK(Seen({318.0f, 150.0f}) == "near");
		CHECK(fixture.Hit({318.0f, 150.0f}) == "near");
		CHECK(Seen({330.0f, 150.0f}) == "near");
		CHECK(Seen({331.0f, 150.0f}) == "under");
		Show(barrel + " box-shadow: #000 0px 0px 0px 20px;");
		CHECK(Seen({320.0f, 150.0f}) == "near");
		CHECK(Seen({321.0f, 150.0f}) == "under");
		// Any filter beside it, before or after.
		Show(R"(filter: glsl("shaders/crt.glsl" barrel 0.15 0.15) blur(4px);)");
		CHECK(Seen({312.0f, 150.0f}) == "near");
		CHECK(Seen({313.0f, 150.0f}) == "under");
	}
	SECTION("a bent panel is cut off where it is drawn")
	{
		fixture.Page("#under { left: 0px; top: 0px; width: 1000px; height: 500px; } "
			"#window { left: 100px; top: 100px; width: 30px; height: 100px; overflow: hidden; } "
			"#panel { position: relative; width: 300px; height: 100px; " + barrel + " }",
			R"(<div id="under"/><div id="window"><div id="panel"/></div>)");
		fixture.Frame();
		CHECK(fixture.Hit({120.0f, 110.0f}) == "panel");
		// Its picture here would come from within the window.
		CHECK(fixture.Hit({132.0f, 104.0f}) == "under");
	}
	SECTION("a modal document takes the pointer from the bent ones over it")
	{
		Rml::ElementDocument* dialog = fixture.Page("body { width: 300px; height: 300px; } #ok { left: 40px; top: 40px; width: 60px; height: 60px; }", R"(<div id="ok"/>)");
		fixture.Page("body { " + barrel + " } #over { left: 0px; top: 0px; width: 1000px; height: 500px; }", R"(<div id="over"/>)");
		fixture.Frame();
		CHECK(fixture.Hit({60.0f, 60.0f}) == "over");
		dialog->Show(Rml::ModalFlag::Modal);
		fixture.Frame();
		CHECK(fixture.Hit({60.0f, 60.0f}) == "ok");
		CHECK(fixture.Hit({600.0f, 60.0f}) != "over");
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

namespace
{
// The contexts the mouse is given to, front to back.
std::vector<Rml::Context*> over_each_other;
void EachContext(RmlGui::ServeContext serve)
{
	for (Rml::Context* context: over_each_other) {
		if (serve(context))
			return;
	}
}

// "type:id" of the mouse and drag events that reach a context.
// A module's listener on the context (Context::AddEventListener), in the bubble or capture phase.
struct EventLog : Rml::EventListener {
	// With `root`, also what the context's root is the target of, as "type:root".
	explicit EventLog(Rml::Context* context, bool capture = false, bool root = false) : root(root)
	{
		for (const char* type: {"mousedown", "mouseup", "click", "dblclick", "mousemove", "mouseover", "mousescroll", "dragstart", "dragover", "dragout", "dragdrop", "dragend"})
			context->AddEventListener(type, this, capture);
	}
	// The context's root, under every document, is no element of them.
	void ProcessEvent(Rml::Event& event) override
	{
		Rml::Element* target = event.GetTargetElement();
		if (target->GetParentNode() != nullptr)
			events.push_back(event.GetType() + ":" + target->GetId());
		else if (root)
			events.push_back(event.GetType() + ":root");
	}
	bool Heard(const std::string& type) const
	{
		return std::any_of(events.begin(), events.end(), [&](const std::string& event) { return event.rfind(type + ":", 0) == 0; });
	}
	const bool root;
	std::vector<std::string> Take() { return std::exchange(events, {}); }
	bool Has(const std::string& event) const { return std::find(events.begin(), events.end(), event) != events.end(); }

	std::vector<std::string> events;
};

// A bent page over another context. At `unreachable` it shows `a`, over which its button lies flat.
// Either has a thing to drag and a slot to drop it in.
struct TwoContexts : Fixture {
	const Rml::Vector2i unreachable = {50, 50}, beside = {700, 400}, slot_at = {300, 300}, thing_at = {200, 300};
	const Rml::Vector2i lower_thing_at = {600, 400}, lower_slot_at = {800, 400};
	Rml::Context* below = nullptr;
	Rml::ElementDocument* page = nullptr;
	RmlGui::PointerDispatch pointer{EachContext};
	std::optional<EventLog> front_log, front_capture_log, below_log;

	TwoContexts()
	{
		document->SetProperty("pointer-events", "none");
		page = Page("body { pointer-events: none; } div { pointer-events: auto; } "
			"#glass { pointer-events: none; left: 0px; top: 0px; width: 1000px; height: 500px; filter: glsl(\"shaders/crt.glsl\" barrel 0.15 0.15); } "
			"#button { left: 40px; top: 44px; width: 30px; height: 30px; } #a { left: 40px; top: 40px; width: 30px; height: 30px; } "
			"#thing { left: 190px; top: 290px; width: 20px; height: 20px; drag: drag-drop; } #slot { left: 290px; top: 290px; width: 40px; height: 40px; }",
			R"(<div id="a"/><div id="thing"/><div id="slot"/><div id="glass"><div id="button"/></div>)");
		below = Rml::CreateContext("game-shaders-below", {1000, 500});
		Rml::ElementDocument* other = below->LoadDocumentFromMemory(
			"<rml><head><style>body { width: 1000px; height: 500px; } div { display: block; position: absolute; } "
			"#lower-thing { left: 590px; top: 390px; width: 20px; height: 20px; drag: drag-drop; } "
			"#lower-slot { left: 790px; top: 390px; width: 40px; height: 40px; }</style></head>"
			"<body id=\"below\"><div id=\"lower-thing\"/><div id=\"lower-slot\"/></body></rml>");
		other->Show();
		Frame();
		below->Update();
		over_each_other = {context, below};
		front_log.emplace(context);
		front_capture_log.emplace(context, true);
		below_log.emplace(below);
		REQUIRE_FALSE(RmlGui::MapPointerThroughFilters(context, unreachable));
		REQUIRE(RmlGui::ElementSeenAt(context, Rml::Vector2f(unreachable))->GetId() == "a");
	}
	~TwoContexts() { over_each_other.clear(); }
};
using Events = std::vector<std::string>;
}

TEST_CASE("A press on what is seen but cannot be reached goes no further")
{
	TwoContexts both;

	CHECK(both.pointer.Move(both.unreachable, 0));
	for (const int button: {0, 1}) {
		CHECK(both.pointer.Press(both.unreachable, button, 0) == both.context);
		CHECK(both.pointer.Move(both.beside, 0));
		CHECK(both.pointer.Release(both.beside, button, 0));
	}
	CHECK(both.front_log->Take() == Events{});
	both.below_log->Take(); // the pointer is over it again after the release
	CHECK(both.pointer.Move(both.unreachable, 0));
	CHECK(both.pointer.Wheel(1.0f, 0));
	CHECK(both.below_log->Take() == Events{});

	// Where the front one shows nothing, the press is the next one's, wherever it is let go.
	CHECK(both.pointer.Press(both.beside, 0, 0) == both.below);
	CHECK(both.below_log->Has("mousedown:below"));
	CHECK(both.pointer.Release(both.beside, 0, 0));
	CHECK(both.below_log->Has("click:below"));
	CHECK_FALSE(both.front_log->Has("mousedown:a"));

	// Its release never came: a press anew is not held by it.
	CHECK(both.pointer.Press(both.unreachable, 0, 0) == both.context);
	both.below_log->Take();
	CHECK(both.pointer.Press(both.beside, 0, 0) == both.below);
	CHECK(both.pointer.Release(both.beside, 0, 0));
	CHECK(both.below_log->Has("click:below"));
}

TEST_CASE("A press and its moves over what cannot be reached tell the other context nothing")
{
	TwoContexts both;
	both.pointer.Press(both.unreachable, 0, 0);
	both.pointer.Move(both.beside, 0);
	CHECK(both.below_log->Take() == Events{});
	both.pointer.Release(both.unreachable, 0, 0);
	CHECK(both.below_log->Take() == Events{});
	CHECK(both.front_log->Take() == Events{});
}

TEST_CASE("A drag ends without a drop where no element has the pointer")
{
	TwoContexts both;
	const auto StartDrag = [&] {
		both.pointer.Press(both.thing_at, 0, 0);
		both.pointer.Move(both.slot_at, 0);
		REQUIRE(both.front_log->Has("dragover:slot"));
		both.front_log->Take();
	};
	const auto Hovered = [&](const char* id) { return both.page->GetElementById(id)->IsPseudoClassSet("hover"); };
	StartDrag();
	both.front_capture_log->Take();

	SECTION("let go over what cannot be reached")
	{
		CHECK(both.pointer.Move(both.unreachable, 0));
		CHECK(both.front_log->Take() == Events{});
		CHECK(both.pointer.Release(both.unreachable, 0, 0));
		CHECK(both.front_log->Take() == Events{"dragout:slot", "dragend:thing"});
		CHECK(both.front_capture_log->Take() == Events{"dragout:slot", "dragend:thing"});
		CHECK_FALSE(Hovered("slot"));
		CHECK_FALSE(Hovered("thing"));
	}
	SECTION("it goes on when the pointer is back")
	{
		both.pointer.Move(both.unreachable, 0);
		both.pointer.Move(both.slot_at, 0);
		both.pointer.Release(both.slot_at, 0, 0);
		CHECK(both.front_log->Has("dragdrop:slot"));
		CHECK(both.front_capture_log->Has("dragdrop:slot"));
	}
	SECTION("input suspended")
	{
		both.pointer.Cancel();
		CHECK(both.front_log->Take() == Events{"dragout:slot", "dragend:thing"});
		CHECK(both.front_capture_log->Take() == Events{"dragout:slot", "dragend:thing"});
		CHECK_FALSE(Hovered("slot"));
		CHECK_FALSE(both.context->IsMouseInteracting());
		both.Frame();
		CHECK_FALSE(Hovered("slot"));
		both.pointer.Release(both.slot_at, 0, 0);
		CHECK_FALSE(both.front_log->Has("dragdrop:slot"));
		// And the next one is whole.
		StartDrag();
		both.pointer.Release(both.slot_at, 0, 0);
		CHECK(both.front_log->Has("dragdrop:slot"));
	}
	SECTION("let go over what cannot be reached after the page let it through: no drop on the root either")
	{
		// Listeners on the context in both phases, the bubble one first, the root among their targets.
		EventLog bubble(both.context, false, true), capture(both.context, true, true);
		CHECK(both.pointer.Move(both.beside, 0));
		// Dragged over the root itself, which a drop would target.
		REQUIRE(bubble.Has("dragout:slot"));
		REQUIRE(both.context->GetElementAtPoint(Rml::Vector2f(both.beside)) == both.context->GetRootElement());
		CHECK(both.pointer.Move(both.unreachable, 0));
		CHECK(both.pointer.Release(both.unreachable, 0, 0));
		CHECK_FALSE(bubble.Heard("dragdrop"));
		CHECK_FALSE(capture.Heard("dragdrop"));
		CHECK(bubble.Has("dragend:thing"));
		CHECK_FALSE(both.context->IsMouseInteracting());
	}
	SECTION("a press that is no drag yet")
	{
		both.pointer.Release(both.slot_at, 0, 0);
		both.pointer.Press(both.slot_at, 0, 0);
		both.front_log->Take();
		both.pointer.Cancel();
		CHECK(both.front_log->Take() == Events{});
	}
}

TEST_CASE("A press ended without a release is no half of a double-click")
{
	TwoContexts both;
	const auto PressAndRelease = [&](Rml::Vector2i at) {
		both.pointer.Move(at, 0);
		both.pointer.Press(at, 0, 0);
		both.pointer.Move(at, 0);
		both.pointer.Release(at, 0, 0);
	};
	SECTION("let go over what cannot be reached, then pressed again where it was")
	{
		both.pointer.Move(both.slot_at, 0);
		CHECK(both.pointer.Press(both.slot_at, 0, 0) == both.context);
		CHECK(both.pointer.Move(both.unreachable, 0));
		CHECK(both.pointer.Release(both.unreachable, 0, 0));
		PressAndRelease(both.slot_at);
		CHECK(both.front_log->Has("click:slot"));
		CHECK_FALSE(both.front_log->Heard("dblclick"));
	}
	SECTION("input suspended, then pressed again where it was")
	{
		both.pointer.Move(both.slot_at, 0);
		both.pointer.Press(both.slot_at, 0, 0);
		both.pointer.Cancel();
		PressAndRelease(both.slot_at);
		CHECK_FALSE(both.front_log->Heard("dblclick"));
	}
	SECTION("two whole clicks are one")
	{
		PressAndRelease(both.slot_at);
		PressAndRelease(both.slot_at);
		CHECK(both.front_log->Has("dblclick:slot"));
	}
}

TEST_CASE("A drag in a context below ends without a drop when one above takes its release")
{
	TwoContexts both;
	CHECK(both.pointer.Press(both.lower_thing_at, 0, 0) == both.below);
	both.pointer.Move(both.lower_slot_at, 0);
	REQUIRE(both.below_log->Has("dragover:lower-slot"));
	both.below_log->Take();

	SECTION("let go over what cannot be reached in the one above")
	{
		CHECK(both.pointer.Move(both.unreachable, 0));
		CHECK(both.pointer.Release(both.unreachable, 0, 0));
		CHECK(both.below_log->Take() == Events{"dragout:lower-slot", "dragend:lower-thing"});
		CHECK_FALSE(both.below->IsMouseInteracting());
		// It is over: moving back over the slot drags nothing.
		both.pointer.Move(both.lower_slot_at, 0);
		CHECK_FALSE(both.below_log->Has("dragover:lower-slot"));
	}
	SECTION("let go where it is still its own")
	{
		CHECK(both.pointer.Release(both.lower_slot_at, 0, 0));
		CHECK(both.below_log->Has("dragdrop:lower-slot"));
	}
	SECTION("its context is gone")
	{
		both.pointer.Forget(both.below);
		CHECK(both.pointer.Release(both.unreachable, 0, 0));
		CHECK(both.below_log->Take() == Events{});
	}
}

TEST_CASE("A captured press is let go where RmlUi was pressed, not at the anchor the pointer is held at")
{
	Fixture fixture;
	// As in "a panel that lets clicks through": the button is seen at (50, 50), its content is from (24, 38).
	fixture.Page("#glass { pointer-events: none; left: 0px; top: 0px; width: 1000px; height: 500px; filter: glsl(\"shaders/crt.glsl\" barrel 0.15 0.15); } "
		"#button { pointer-events: auto; left: 10px; top: 25px; width: 30px; height: 30px; } "
		"#other { left: 0px; top: 0px; width: 1000px; height: 500px; }",
		R"(<div id="other"/><div id="glass"><div id="button"/></div>)");
	fixture.Frame();
	const Rml::Vector2i shown = {50, 50};
	REQUIRE(fixture.Hit(Rml::Vector2f(shown)) == "button");
	REQUIRE(fixture.context->GetElementAtPoint(Rml::Vector2f(shown))->GetId() == "other");
	over_each_other = {fixture.context};
	RmlGui::PointerDispatch pointer{EachContext};
	EventLog log(fixture.context);

	// As the backend: the press, then SetPointerCapture with the physical anchor, then its release.
	REQUIRE(pointer.Press(shown, 0, 0) == fixture.context);
	REQUIRE(log.Has("mousedown:button"));
	const auto pressed = RmlGui::MapPointerThroughFilters(fixture.context, shown);
	REQUIRE(pressed);
	log.Take();

	SECTION("released")
	{
		CHECK(RmlGui::PointerDispatch::LetGoAt(fixture.context, pressed, 0, 0));
		CHECK(log.Has("mouseup:button"));
		CHECK(log.Has("click:button"));
		CHECK_FALSE(log.Has("mouseup:other"));
	}
	SECTION("at the anchor itself, as it was: what lies flat there gets the release")
	{
		CHECK(RmlGui::PointerDispatch::LetGoAt(fixture.context, shown, 0, 0));
		CHECK(log.Has("mouseup:other"));
		CHECK_FALSE(log.Has("click:button"));
	}
	SECTION("cancelled: over nothing, no click")
	{
		CHECK(RmlGui::PointerDispatch::LetGoOverNothing(fixture.context, 0));
		CHECK_FALSE(log.Heard("mouseup"));
		CHECK_FALSE(log.Heard("click"));
		CHECK_FALSE(fixture.context->IsMouseInteracting());
	}
	SECTION("an anchor that reaches nothing ends over nothing")
	{
		CHECK(RmlGui::PointerDispatch::LetGoAt(fixture.context, std::nullopt, 0, 0));
		CHECK_FALSE(log.Heard("mouseup"));
		CHECK_FALSE(log.Heard("click"));
	}
	over_each_other.clear();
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

TEST_CASE("The pointer a decorator follows is in its element's own coordinates")
{
	Fixture fixture;
	fixture.Page("#half { left: 100px; top: 50px; width: 200px; height: 100px; transform-origin: 0 0; transform: scale(2); } "
		"#child { left: 20px; top: 10px; width: 50px; height: 50px; } "
		"#turned { left: 600px; top: 100px; width: 100px; height: 100px; transform: rotate(90deg); } "
		"#deep { left: 600px; top: 300px; width: 100px; height: 100px; perspective: 500px; } "
		"#tilted { left: 0px; top: 0px; width: 100px; height: 100px; transform: rotateY(40deg); } "
		"#flat { left: 400px; top: 300px; width: 100px; height: 100px; transform: scale(0); } "
		R"(#bent { left: 0px; top: 250px; width: 400px; height: 200px; filter: glsl("shaders/crt.glsl" barrel 0.15 0.15); } )"
		"#in-bent { left: 10px; top: 10px; width: 100px; height: 50px; transform-origin: 0 0; transform: scale(2); }",
		R"(<div id="half"><div id="child"/></div><div id="turned"/><div id="deep"><div id="tilted"/></div><div id="flat"/>)"
		R"(<div id="bent"><div id="in-bent"/></div>)");
	Rml::ElementDocument* page = fixture.context->GetDocument(fixture.context->GetNumDocuments() - 1);
	fixture.Frame();
	const auto Local = [&](const char* id, Rml::Vector2f at) {
		Rml::Element* element = page->GetElementById(id);
		return RmlGui::PointerOn(element, at) - element->GetAbsoluteOffset(Rml::BoxArea::Border);
	};
	const auto Near = [](Rml::Vector2f a, Rml::Vector2f b) { return std::abs(a.x - b.x) < 0.05f && std::abs(a.y - b.y) < 0.05f; };

	CHECK(Near(Local("half", {200, 150}), {50, 50}));
	CHECK(Near(Local("child", {200, 150}), {30, 40}));
	// A quarter turn clockwise about its middle: what was at the left of the top edge is at its right.
	CHECK(Near(Local("turned", {690, 110}), {10, 10}));
	CHECK(Near(Local("turned", {690, 180}), {80, 10}));
	// Its middle is on the axis it turns around; nearer the viewer, more is seen of it per unit.
	CHECK(Near(Local("tilted", {650, 350}), {50, 50}));
	CHECK(Local("tilted", {670, 350}).x > 50 + 20);
	// Through the bent picture first.
	const Rml::Vector2f bent = RmlGui::BarrelSource({60, 40}, {400, 200}, {0.15f, 0.15f});
	CHECK(Near(Local("in-bent", {60, 290}), (bent - Rml::Vector2f(10, 10)) * 0.5f));
	// Nothing of it to be over.
	CHECK(RmlGui::PointerOn(page->GetElementById("flat"), {450, 350}) == Rml::Vector2f(RmlGui::POINTER_NOWHERE));
}

namespace
{
// Boxes in boxes, and what is seen of them found as a painter would: each picture drawn back to
// front, a bent one looked up point by point. It shares nothing with the engine but BarrelSource.
struct Box {
	std::string id;
	float x = 0, y = 0, w = 0, h = 0; // in the window
	bool through = false;             // pointer-events: none
	bool bent = false;
	float k = 0;
	std::optional<int> z;
	std::vector<Box> children;

	bool Stacks() const { return bent || z.has_value(); }

	// What is drawn in this stacking context, back to front; boxes without one of their own draw theirs in it.
	void Collect(std::vector<const Box*>& out) const
	{
		for (const Box& child: children) {
			out.push_back(&child);
			if (!child.Stacks())
				child.Collect(out);
		}
	}

	const Box* Own(Rml::Vector2f p) const { return !through && p.x >= x && p.x <= x + w && p.y >= y && p.y <= y + h ? this : nullptr; }

	// What this stacking context's drawing shows at a point of it.
	const Box* Paint(Rml::Vector2f p) const
	{
		const Box* shown = Own(p);
		std::vector<const Box*> parts;
		Collect(parts);
		for (int pass = -2; pass <= 2; pass++) {
			for (const Box* part: parts) {
				if (part->z.value_or(0) != pass)
					continue;
				const Box* over = part->Stacks() ? part->Picture(p) : part->Own(p);
				if (over != nullptr)
					shown = over;
			}
		}
		return shown;
	}
	const Box* Picture(Rml::Vector2f p) const
	{
		if (!bent)
			return Paint(p);
		if (p.x < x || p.x > x + w || p.y < y || p.y > y + h)
			return nullptr;
		return Paint(Rml::Vector2f(x, y) + RmlGui::BarrelSource(p - Rml::Vector2f(x, y), {w, h}, {k, k}));
	}

	std::string Rml(Rml::Vector2f parent, std::string& style) const
	{
		style += "#" + id + " { left: " + std::to_string(x - parent.x) + "px; top: " + std::to_string(y - parent.y) + "px; width: " +
			std::to_string(w) + "px; height: " + std::to_string(h) + "px; pointer-events: " + (through ? "none" : "auto") + ";";
		if (z)
			style += " z-index: " + std::to_string(*z) + ";";
		if (bent)
			style += " filter: glsl(\"shaders/crt.glsl\" barrel " + std::to_string(k) + " " + std::to_string(k) + ");";
		style += " } ";
		std::string inner;
		for (const Box& child: children)
			inner += child.Rml({x, y}, style);
		return "<div id=\"" + id + "\">" + inner + "</div>";
	}
};

struct Dice {
	std::mt19937 engine;
	int Roll(int from, int to) { return from + int(engine() % unsigned(to - from + 1)); }
};

Box Arrangement(Dice& dice, int depth, int& count)
{
	Box box;
	box.id = "n" + std::to_string(count++);
	box.x = float(dice.Roll(0, 60) * 5);
	box.y = float(dice.Roll(0, 40) * 5);
	box.w = float(dice.Roll(8, 60) * 5);
	box.h = float(dice.Roll(8, 40) * 5);
	box.through = dice.Roll(0, 2) == 0;
	box.bent = dice.Roll(0, 2) == 0;
	box.k = 0.1f * float(dice.Roll(-4, 8));
	if (dice.Roll(0, 2) == 0)
		box.z = dice.Roll(-2, 2);
	for (int i = depth > 0 ? dice.Roll(0, 3) : 0; i > 0; i--)
		box.children.push_back(Arrangement(dice, depth - 1, count));
	return box;
}
}

TEST_CASE("A click lands on what is seen there, or on nothing")
{
	Fixture fixture;
	fixture.document->SetProperty("pointer-events", "none");
	Dice dice{std::mt19937(7)};
	int wrong = 0, missed = 0, misjudged = 0, points = 0, bent_points = 0, given_up = 0;
	for (int round = 0; round < 400; round++) {
		Box page;
		page.id = "page";
		page.w = 1000;
		page.h = 500;
		page.z = 0;
		page.through = dice.Roll(0, 1) == 0;
		int count = 0;
		for (int i = dice.Roll(2, 4); i > 0; i--)
			page.children.push_back(Arrangement(dice, 2, count));
		std::string style;
		const std::string body = page.Rml({0, 0}, style);
		Rml::ElementDocument* document = fixture.Page("body { pointer-events: none; } " + style, body);
		fixture.Frame();

		for (int i = 0; i < 150; i++) {
			const Rml::Vector2i at = {dice.Roll(0, 560), dice.Roll(0, 400)};
			const Box* expected = page.Paint(Rml::Vector2f(at));
			const auto point = RmlGui::MapPointerThroughFilters(fixture.context, at);
			const Rml::Element* hit = point ? fixture.context->GetElementAtPoint(Rml::Vector2f(*point)) : nullptr;
			const std::string seen = expected != nullptr ? expected->id : "", got = hit != nullptr ? hit->GetId() : "";
			points++;
			const Rml::Element* element = RmlGui::ElementSeenAt(fixture.context, Rml::Vector2f(at));
			misjudged += (element != nullptr && element->GetId() != "game-shaders" ? element->GetId() : "") != seen;
			bent_points += point && *point != at;
			if (got == seen || (got == "game-shaders" && seen.empty()))
				continue;
			// Within a pixel of an edge the neighbour may have it: points are whole.
			bool edge = false;
			for (const Rml::Vector2f by: {Rml::Vector2f(-1, -1), {0, -1}, {1, -1}, {-1, 0}, {1, 0}, {-1, 1}, {0, 1}, {1, 1}}) {
				for (const float reach: {0.35f, 0.7f, 1.4f}) {
					const Box* near = page.Paint(Rml::Vector2f(at) + by * reach);
					edge = edge || (near != nullptr ? near->id : "") == got;
				}
			}
			if (point && edge)
				continue;
			if (!point) {
				// Rightly given up only where the flat layout leads elsewhere at the point itself too.
				missed++;
				const Rml::Element* flat = fixture.context->GetElementAtPoint(Rml::Vector2f(at));
				given_up += flat != nullptr && flat->GetId() == seen;
				continue;
			}
			wrong++;
			UNSCOPED_INFO("round " << round << " at " << at.x << "," << at.y << ": got '" << got << "', seen '" << seen << "'\n" << style << body);
		}
		fixture.context->UnloadDocument(document);
		fixture.Frame();
	}
	CAPTURE(points, bent_points, missed);
	CHECK(wrong == 0);
	CHECK(given_up == 0);
	CHECK(misjudged == 0); // also where RmlUi cannot be led to it
	CHECK(bent_points > points / 20);
	CHECK(missed < points / 10);
}

TEST_CASE("What lies over what is as RmlUi has it, whatever the layout")
{
	// With a barrel of nothing, the engine's own walk must find what RmlUi's hit test does.
	Fixture fixture;
	fixture.document->SetProperty("pointer-events", "none");
	const std::string here = __FILE__;
	const char* root = std::getenv("RECOIL_SOURCE_DIR");
	std::ifstream file((root != nullptr && *root != '\0' ? std::string(root) : here.substr(0, here.rfind("/test/engine/Rml/"))) +
		"/rts/lib/RmlUi/Samples/assets/LatoLatin-Regular.ttf", std::ios::binary);
	const std::string font{std::istreambuf_iterator<char>(file), {}};
	REQUIRE(Rml::LoadFontFace({reinterpret_cast<const Rml::byte*>(font.data()), font.size()}, "Lato", Rml::Style::FontStyle::Normal));
	Dice dice{std::mt19937(11)};
	const char* displays[] = {"block", "inline-block", "inline", "flex", "flow-root", "table", "inline-flex"};
	int differ = 0, points = 0;
	for (int round = 0; round < 300; round++) {
		std::string style;
		int count = 0;
		const auto Make = [&](const auto& make, int depth, const char* display) -> std::string {
			const std::string id = "n" + std::to_string(count++);
			const std::string shown = display != nullptr ? display : displays[dice.Roll(0, 6)];
			style += "#" + id + " { display: " + shown + "; margin: " + std::to_string(dice.Roll(-90, 20)) + "px; position: " +
				(dice.Roll(0, 5) == 0 ? "relative" : "static") + ";";
			if (shown != "inline" && display == nullptr)
				style += " width: " + std::to_string(dice.Roll(40, 400)) + "px; height: " + std::to_string(dice.Roll(30, 200)) + "px;";
			if (display == nullptr && dice.Roll(0, 2) == 0)
				style += " float: left;";
			if (dice.Roll(0, 5) == 0)
				style += " z-index: " + std::to_string(dice.Roll(-1, 1)) + ";";
			if (dice.Roll(0, 4) == 0)
				style += " pointer-events: none;";
			if (display == nullptr && shown != "table" && dice.Roll(0, 6) == 0)
				style += " overflow: auto;";
			style += " } ";
			std::string inner = "text ";
			if (shown == "table") {
				inner.clear();
				for (int row = 0; row < 2; row++) {
					inner += make(make, depth, "table-row");
				}
			} else if (shown == "table-row") {
				inner = make(make, depth, "table-cell") + make(make, depth, "table-cell");
			} else if (depth > 0) {
				for (int i = dice.Roll(0, 3); i > 0; i--)
					inner += make(make, depth - 1, nullptr) + " more ";
			}
			return "<div id=\"" + id + "\">" + inner + "</div>";
		};
		std::string body;
		for (int i = 0; i < 3; i++)
			body += Make(Make, 2, nullptr);
		Rml::ElementDocument* document = fixture.context->LoadDocumentFromMemory(
			"<rml><head><style>body { width: 1000px; height: 500px; font-family: Lato; font-size: 20px; } " + style +
			"#nothing { position: absolute; left: 990px; top: 490px; width: 10px; height: 10px; filter: glsl(\"shaders/crt.glsl\" barrel 0 0); }"
			"</style></head><body>" + body + "<div id=\"nothing\"/></body></rml>");
		REQUIRE(document != nullptr);
		document->Show();
		fixture.Frame();
		for (int i = 0; i < 100; i++) {
			const Rml::Vector2i at = {dice.Roll(0, 600), dice.Roll(0, 480)};
			points++;
			if (RmlGui::ElementSeenAt(fixture.context, Rml::Vector2f(at)) != fixture.context->GetElementAtPoint(Rml::Vector2f(at)) ||
				RmlGui::MapPointerThroughFilters(fixture.context, at) != at) {
				differ++;
				UNSCOPED_INFO("round " << round << " at " << at.x << "," << at.y << "\n" << style << body);
			}
		}
		fixture.context->UnloadDocument(document);
		fixture.Frame();
	}
	CAPTURE(points);
	CHECK(differ == 0);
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
