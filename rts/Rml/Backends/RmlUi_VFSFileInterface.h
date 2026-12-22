// This file is part of the Spring engine (GPL v2 or later), see LICENSE.html

#ifndef RMLUI_VFSFILEINTERFACE_H
#define RMLUI_VFSFILEINTERFACE_H

#include "RmlUi/Core/FileInterface.h"
#include "RmlUi/Core/Types.h"

// Reads RmlUi's files in the VFS modes of an asset domain: the game's archives, or the menu's
// (RmlUi_Backend.cpp, CurrentMenuPhase). RmlUi keeps what it caches from files apart per domain
// (Rml::FileInterface::GetDomain), so one path may name a different file in the menu's archive
// and a game's, also while documents of both are open.
class VFSFileInterface : public Rml::FileInterface
{
public:
	static constexpr int GAME_DOMAIN = 0;
	static constexpr int MENU_DOMAIN = 1;

	Rml::FileHandle Open(const Rml::String& path) override;
	void Close(Rml::FileHandle file) override;
	size_t Read(void* buffer, size_t size, Rml::FileHandle file) override;
	bool Seek(Rml::FileHandle file, long offset, int origin) override;
	size_t Tell(Rml::FileHandle file) override;
	int GetDomain() override { return domain; }
	int SetDomain(int newDomain) override;
	// The VFS modes of the current domain.
	const char* Modes() const;

private:
	int domain = GAME_DOMAIN;
};
#endif  // RMLUI_VFSFILEINTERFACE_H
