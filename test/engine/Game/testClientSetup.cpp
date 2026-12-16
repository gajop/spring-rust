/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Game/ClientSetup.h"
#include "System/Config/ConfigHandler.h"
#include "engine/System/TempDirectory.h"

#include <catch_amalgamated.hpp>

// As ClientSetup::LoadFromStartScript leaves it (the parser itself is Lua from the base content).
static ClientSetup Setup(bool isHost, bool behindMenu, const char* demoFile = "", const char* saveFile = "")
{
	ClientSetup setup;
	setup.isHost = isHost;
	setup.behindMenu = behindMenu;
	setup.demoFile = demoFile;
	setup.saveFile = saveFile;
	return setup;
}

TEST_CASE("Only a game this process hosts for itself runs behind the menu")
{
	const spring::test::TempDirectory dir("recoil-client-setup-");
	ConfigHandler::Instantiate((dir.Path() / "springsettings.cfg").string());

	CHECK_FALSE(ClientSetup().HostsBehindMenu());
	CHECK(Setup(true, true).HostsBehindMenu());
	CHECK(Setup(true, true, "", "a.ssf").HostsBehindMenu());
	CHECK_FALSE(Setup(true, false).HostsBehindMenu());
	// a client, whatever its own script says; the host's script has no say at all (CGameSetup)
	CHECK_FALSE(Setup(false, true).HostsBehindMenu());
	// a replay is hosted here (SpringApp::LoadDemoFile) and still is someone else's game
	CHECK_FALSE(Setup(true, true, "a.sdfz").HostsBehindMenu());

	ConfigHandler::Deallocate();
}
