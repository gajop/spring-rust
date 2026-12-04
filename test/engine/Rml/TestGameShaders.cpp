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
