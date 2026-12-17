// This file is part of the Spring engine (GPL v2 or later), see LICENSE.html

#ifndef RMLUI_ASSETCACHES_H
#define RMLUI_ASSETCACHES_H

#include <string>
#include <vector>

namespace RmlGui {

// RmlUi keeps the stylesheets and templates it read (and templates by name) under their paths, but
// one path names different files in the menu's archive and a game's: the file interface reads in the
// VFS modes of whoever loads (RmlUi_Backend.cpp, CurrentMenuPhase). While a menu runs over a live
// game, documents of both load in turn. Before a document is read, RmlUi's caches are emptied when
// files were read in other modes since they last were; a game alone, or a menu alone, never empties them.
class AssetCaches {
public:
	// A file was read in `modes`.
	void Read(const std::string& modes);
	// A document is about to be read in `modes` (Rml::Plugin::OnDocumentOpen): empties RmlUi's
	// stylesheet and template caches when they may hold another's files. Whether it did.
	bool DocumentOpens(const std::string& modes);
	// RmlUi's caches were emptied.
	void Emptied() { read.clear(); }

private:
	std::vector<std::string> read; // the modes files were read in since the caches were emptied; at most two
};

} // namespace RmlGui

#endif // RMLUI_ASSETCACHES_H
