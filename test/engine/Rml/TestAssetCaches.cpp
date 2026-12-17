/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// RmlUi's caches of what it read from files, kept per file domain (Rml::FileInterface::GetDomain):
// one path names different files in the menu's archive and a game's (RmlUi_VFSFileInterface.h),
// and documents of both are open while a menu runs over a live game.

#include <catch_amalgamated.hpp>

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/Factory.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/RenderInterface.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace
{
constexpr int GAME = 0;
constexpr int MENU = 1;

// Two archives by domain, as the engine's file interface reads them (RmlUi_VFSFileInterface).
class ArchiveFiles : public Rml::FileInterface
{
public:
	int domain = GAME;
	std::map<std::pair<int, Rml::String>, std::string> files;

	Rml::FileHandle Open(const Rml::String& path) override
	{
		const auto file = files.find({domain, path});
		if (file == files.end())
			return 0;
		open.push_back({&file->second, 0});
		return Rml::FileHandle(open.size());
	}
	void Close(Rml::FileHandle) override {}
	size_t Read(void* buffer, size_t size, Rml::FileHandle handle) override
	{
		auto& [text, at] = open[handle - 1];
		size = std::min(size, text->size() - at);
		std::memcpy(buffer, text->data() + at, size);
		at += size;
		return size;
	}
	bool Seek(Rml::FileHandle handle, long offset, int origin) override
	{
		auto& [text, at] = open[handle - 1];
		const long base = origin == SEEK_SET ? 0 : origin == SEEK_CUR ? long(at) : long(text->size());
		at = size_t(base + offset);
		return true;
	}
	size_t Tell(Rml::FileHandle handle) override { return open[handle - 1].second; }
	int GetDomain() override { return domain; }
	int SetDomain(int new_domain) override { return std::exchange(domain, new_domain); }

private:
	std::vector<std::pair<const std::string*, size_t>> open;
};

// Images by domain, loaded in the file interface's current domain as the engine's renderer loads
// them (RenderInterface_GL3_Recoil::LoadTexture, RmlGui::GetAssetVfsModes).
class ImageRenderInterface : public Rml::RenderInterface
{
public:
	explicit ImageRenderInterface(ArchiveFiles& files) : files(files) {}
	std::map<std::pair<int, Rml::String>, Rml::Vector2i> images;
	std::vector<std::pair<int, Rml::String>> loads;

	Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>, Rml::Span<const int>) override { return 1; }
	void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f, Rml::TextureHandle) override {}
	void ReleaseGeometry(Rml::CompiledGeometryHandle) override {}
	Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String& source) override
	{
		loads.push_back({files.domain, source});
		const auto image = images.find({files.domain, source});
		if (image == images.end())
			return {};
		dimensions = image->second;
		return Rml::TextureHandle(loads.size());
	}
	Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return 1; }
	void ReleaseTexture(Rml::TextureHandle) override {}
	void EnableScissorRegion(bool) override {}
	void SetScissorRegion(Rml::Rectanglei) override {}

private:
	ArchiveFiles& files;
};

struct Fixture
{
	ArchiveFiles files;
	ImageRenderInterface render{files};
	Rml::Context* context = nullptr;

	Fixture()
	{
		Rml::SetFileInterface(&files);
		Rml::SetRenderInterface(&render);
		REQUIRE(Rml::Initialise());
		context = Rml::CreateContext("caches", {800, 600});
		REQUIRE(context != nullptr);
		for (const int domain: {MENU, GAME}) {
			const std::string name = domain == MENU ? "menu" : "game";
			const std::string width = domain == MENU ? "100px" : "200px";
			files.files[{domain, "ui/theme.rcss"}] = "#box { display: block; width: " + width + "; }";
			files.files[{domain, "ui/window.rml"}] = "<template name=\"window\" content=\"content\"><head></head><body>"
				"<div id=\"" + name + "-frame\"/><div id=\"content\"/></body></template>";
			files.files[{domain, "ui/" + name + ".rml"}] =
				"<rml><head><link type=\"text/rcss\" href=\"theme.rcss\"/><link type=\"text/template\" href=\"window.rml\"/></head>"
				"<body template=\"window\"><div id=\"box\"/><img id=\"logo\" src=\"logo.png\"/></body></rml>";
			render.images[{domain, "ui/logo.png"}] = domain == MENU ? Rml::Vector2i{32, 16} : Rml::Vector2i{64, 48};
		}
	}
	~Fixture() { Rml::Shutdown(); }

	// The domain's document, shown or left hidden, read and laid out in that domain.
	Rml::ElementDocument* Load(int domain, bool show = true)
	{
		files.domain = domain;
		Rml::ElementDocument* document = context->LoadDocument(domain == MENU ? "ui/menu.rml" : "ui/game.rml");
		REQUIRE(document != nullptr);
		if (show)
			document->Show();
		context->Update();
		return document;
	}
	static float Width(Rml::ElementDocument* document, const char* id) { return document->GetElementById(id)->GetBox().GetSize().x; }
};
} // namespace

TEST_CASE("A menu's and a game's documents take their own stylesheet, template and image under the same path")
{
	Fixture f;
	// The game's HUD loads, then a menu panel, a game window and a menu panel again.
	for (const int domain: {GAME, MENU, GAME, MENU, MENU}) {
		CAPTURE(domain);
		Rml::ElementDocument* document = f.Load(domain);
		CHECK(Fixture::Width(document, "box") == (domain == MENU ? 100.0f : 200.0f));
		CHECK(Fixture::Width(document, "logo") == (domain == MENU ? 32.0f : 64.0f));
		CHECK(document->GetElementById(domain == MENU ? "menu-frame" : "game-frame") != nullptr);
	}
}

TEST_CASE("A hidden game document laid out first does not give the menu its image")
{
	Fixture f;
	// Laid out while it loads (ElementImage asks the texture for its size), never drawn.
	Rml::ElementDocument* hud = f.Load(GAME, false);
	Rml::ElementDocument* panel = f.Load(MENU);
	f.context->Render();
	CHECK(Fixture::Width(panel, "logo") == 32.0f);
	hud->Show();
	f.files.domain = GAME;
	f.context->Update();
	CHECK(Fixture::Width(hud, "logo") == 64.0f);
	const std::vector<std::pair<int, Rml::String>> loads{{GAME, "ui/logo.png"}, {MENU, "ui/logo.png"}};
	CHECK(f.render.loads == loads);
}

TEST_CASE("A texture is loaded from the domain it was registered in, whichever is current then")
{
	Fixture f;
	Rml::ElementDocument* panel = f.Load(MENU);
	// Registered while the menu's files are current (an image added to a document in a context), laid
	// out and drawn while the game's are (as a game's Lua may reach any context).
	f.files.domain = MENU;
	panel->GetElementById("box")->SetInnerRML("<img id=\"late\" src=\"late.png\"/>");
	f.render.images[{MENU, "ui/late.png"}] = {24, 24};
	f.render.images[{GAME, "ui/late.png"}] = {96, 96};
	f.render.loads.clear();
	f.files.domain = GAME;
	f.context->Update();
	f.context->Render();
	CHECK(Fixture::Width(panel, "late") == 24.0f);
	const std::vector<std::pair<int, Rml::String>> loads{{MENU, "ui/late.png"}};
	CHECK(f.render.loads == loads);
	CHECK(f.files.domain == GAME);
}

TEST_CASE("An open menu document inserts its own template after a game's documents loaded")
{
	Fixture f;
	Rml::ElementDocument* panel = f.Load(MENU);
	f.Load(GAME);
	// A match ended: the game's caches go (RmlGui::ReleaseMatchCaches), the menu's documents stay.
	const bool match_ended = GENERATE(false, true);
	CAPTURE(match_ended);
	if (match_ended) {
		Rml::Factory::ClearStyleSheetCache(GAME);
		Rml::Factory::ClearTemplateCache(GAME);
	}
	f.files.domain = MENU;
	Rml::Element* box = panel->GetElementById("box");
	box->SetInnerRML("<template src=\"window\"/>");
	REQUIRE(box->GetNumChildren() > 0);
	CHECK(box->GetChild(0)->GetId() == "menu-frame");
	// And the game's documents theirs.
	f.files.domain = GAME;
	Rml::Element* frame = f.Load(GAME)->GetElementById("box");
	frame->SetInnerRML("<template src=\"window\"/>");
	REQUIRE(frame->GetNumChildren() > 0);
	CHECK(frame->GetChild(0)->GetId() == "game-frame");
}

TEST_CASE("Documents of one domain keep RmlUi's caches")
{
	Fixture f;
	f.Load(GAME);
	// A changed file is not read again: the cached stylesheet stays, also after the menu's are emptied.
	f.files.files[{GAME, "ui/theme.rcss"}] = "#box { display: block; width: 300px; }";
	Rml::Factory::ClearStyleSheetCache(MENU);
	CHECK(Fixture::Width(f.Load(GAME), "box") == 200.0f);
	Rml::Factory::ClearStyleSheetCache(GAME);
	CHECK(Fixture::Width(f.Load(GAME), "box") == 300.0f);
}

TEST_CASE("A hidden menu's binding changed during a match inserts the menu's template when the match ends")
{
	// The menu's document binds markup (data-rml); the menu is hidden during the match, so its
	// context is not updated and the change waits. At the match end the game's caches go and
	// RmlUi updates every context as it releases its fonts (RmlGui::ReleaseMatchCaches), each in its
	// own files' domain, the game's current.
	Fixture f;
	Rml::Context* menu = Rml::CreateContext("menu", {800, 600});
	REQUIRE(menu != nullptr);
	Rml::String markup;
	Rml::DataModelConstructor constructor = menu->CreateDataModel("dialog");
	REQUIRE(constructor.Bind("markup", &markup));
	Rml::DataModelHandle model = constructor.GetModelHandle();
	f.files.files[{MENU, "ui/bound.rml"}] = "<rml><head><link type=\"text/template\" href=\"window.rml\"/></head>"
		"<body data-model=\"dialog\"><div id=\"dialog\" data-rml=\"markup\"/></body></rml>";
	f.files.domain = MENU;
	Rml::ElementDocument* bound = menu->LoadDocument("ui/bound.rml");
	REQUIRE(bound != nullptr);
	bound->Show();
	menu->Update();
	f.Load(GAME);

	markup = "<template src=\"window\"/>";
	model.DirtyVariable("markup");
	Rml::Factory::ClearStyleSheetCache(GAME);
	Rml::Factory::ClearTemplateCache(GAME);
	const std::map<Rml::Context*, int> domains{{menu, MENU}, {f.context, GAME}};
	Rml::ReleaseFontResources([&](Rml::Context& context) {
		const int previous = f.files.SetDomain(domains.at(&context));
		context.Update();
		f.files.SetDomain(previous);
	});
	CHECK(f.files.domain == GAME);
	Rml::Element* dialog = bound->GetElementById("dialog");
	REQUIRE(dialog->GetNumChildren() > 0);
	CHECK(dialog->GetChild(0)->GetId() == "menu-frame");
}
