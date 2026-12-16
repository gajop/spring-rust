/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef CLIENT_SETUP_H
#define CLIENT_SETUP_H

#include <string>


class ClientSetup
{
public:
	ClientSetup();

	void LoadFromStartScript(const std::string& setup);
	void SanityCheck();

	std::string myPlayerName;
	std::string myPasswd;
	std::string saveFile;
	std::string demoFile;

	//! if this client is not the server player, the IP address we connect to
	//! if this client is the server player, the IP address that other players connect to
	std::string hostIP;

	//! if this client is not the server player, the port which we connect over
	//! if this client is the server player, the port over which we accept incoming connections
	int hostPort;

	bool isHost;

	//! `GAME\BehindMenu=1`: a local game that runs behind the menu, as its backdrop. The menu stays
	//! in front, also while the game loads: its RmlUi contexts draw over the world and take all
	//! input, the game's own contexts stay hidden and the camera is the game's to set. Reloading
	//! into another script (a match) ends it as any reload does.
	//! Read from this process's own start script alone; see HostsBehindMenu.
	bool behindMenu = false;

	//! The one condition under which behindMenu counts: this process hosts the game itself. A
	//! client or a replay cannot be put behind the menu, and the server it starts is local only.
	bool HostsBehindMenu() const { return behindMenu && isHost && demoFile.empty(); }

	std::string showServerName;
};

#endif // CLIENT_SETUP_H
