/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// RmlUi's stylesheet and template caches when a menu's and a game's documents load in turn
// (rts/Rml/Backends/RmlUi_AssetCaches.h): one path names different files in each archive.

#include <catch_amalgamated.hpp>

#include "Rml/Backends/RmlUi_AssetCaches.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/FileInterface.h>
#include <RmlUi/Core/Plugin.h>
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

// Two archives by VFS modes, as the engine's file interface reads them (RmlUi_VFSFileInterface).
class ArchiveFiles : public Rml::FileInterface
{
public:
	std::string modes = "game";
	std::map<std::pair<std::string, Rml::String>, std::string> files;
	RmlGui::AssetCaches caches;

	Rml::FileHandle Open(const Rml::String& path) override
	{
		const auto file = files.find({modes, path});
		if (file == files.end())
			return 0;
		caches.Read(modes);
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

private:
	std::vector<std::pair<const std::string*, size_t>> open;
};

// As the backend's plugin (RmlUi_Backend.cpp, BackendState::OnDocumentOpen).
class DocumentOpens : public Rml::Plugin
{
public:
	explicit DocumentOpens(ArchiveFiles& files, bool on) : files(files), on(on) {}
	int GetEventClasses() override { return EVT_DOCUMENT; }
	void OnDocumentOpen(Rml::Context*, const Rml::String&) override
	{
		if (on)
			files.caches.DocumentOpens(files.modes);
	}

private:
	ArchiveFiles& files;
	bool on;
};

struct Fixture
{
	NullRenderInterface render;
	ArchiveFiles files;
	DocumentOpens plugin;
	Rml::Context* context = nullptr;

	explicit Fixture(bool on) : plugin(files, on)
	{
		Rml::SetFileInterface(&files);
		Rml::SetRenderInterface(&render);
		REQUIRE(Rml::Initialise());
		Rml::RegisterPlugin(&plugin);
		context = Rml::CreateContext("caches", {800, 600});
		REQUIRE(context != nullptr);
		for (const char* modes: {"menu", "game"}) {
			const std::string width = modes == std::string("menu") ? "100px" : "200px";
			files.files[{modes, "ui/theme.rcss"}] = "#box { display: block; width: " + width + "; }";
			files.files[{modes, "ui/window.rml"}] = std::string("<template name=\"window\" content=\"content\"><head></head><body>") +
				"<div id=\"" + modes + "-frame\"/><div id=\"content\"/></body></template>";
			files.files[{modes, std::string("ui/") + modes + ".rml"}] =
				"<rml><head><link type=\"text/rcss\" href=\"theme.rcss\"/><link type=\"text/template\" href=\"window.rml\"/></head>"
				"<body template=\"window\"><div id=\"box\"/></body></rml>";
		}
	}
	~Fixture() { Rml::Shutdown(); }

	Rml::ElementDocument* Load(const char* modes)
	{
		files.modes = modes;
		Rml::ElementDocument* document = context->LoadDocument(std::string("ui/") + modes + ".rml");
		REQUIRE(document != nullptr);
		document->Show();
		context->Update();
		return document;
	}
	static float Width(Rml::ElementDocument* document) { return document->GetElementById("box")->GetBox().GetSize().x; }
};
} // namespace

TEST_CASE("A menu's and a game's documents take their own stylesheet and template under the same path")
{
	Fixture f(true);
	// The game's HUD loads, then a menu panel, a game window and a menu panel again.
	for (const char* modes: {"game", "menu", "game", "menu", "menu"}) {
		CAPTURE(modes);
		Rml::ElementDocument* document = f.Load(modes);
		CHECK(Fixture::Width(document) == (modes == std::string("menu") ? 100.0f : 200.0f));
		CHECK(document->GetElementById(std::string(modes) + "-frame") != nullptr);
	}
}

TEST_CASE("Documents of one archive keep RmlUi's caches")
{
	Fixture f(true);
	f.Load("game");
	REQUIRE_FALSE(f.files.caches.DocumentOpens("game"));
	// A changed file is not read again: the cached stylesheet stays.
	f.files.files[{"game", "ui/theme.rcss"}] = "#box { display: block; width: 300px; }";
	CHECK(Fixture::Width(f.Load("game")) == 200.0f);
	f.files.caches.Emptied();
	CHECK_FALSE(f.files.caches.DocumentOpens("menu"));
}

TEST_CASE("Without the check the menu's panel takes the game's stylesheet")
{
	Fixture f(false);
	f.Load("game");
	CHECK(Fixture::Width(f.Load("menu")) == 200.0f);
}
