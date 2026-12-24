/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef BOOT_SCREEN_H
#define BOOT_SCREEN_H

struct SDL_Window;

/// A moving picture on the window from the moment it exists until something else is ready to be
/// shown: while the engine starts, and between the menu and a match's loading screen.
///
/// Drawn by its own thread, on its own window with its own GL context and display connection, so
/// nothing the main thread does (starting SDL, reading archives, compiling modules or shaders)
/// delays or stops it. The `BootScreen` setting names a directory on disk, read without the VFS,
/// which does not exist yet:
///   picture*.dds  optional; BC1 or BC7, top row first, uploaded as it is. Of several, each
///                 match, and the start, takes another by chance
///   boot.glsl     optional; a fragment shader's `main` (inputs in BootScreen.cpp)
/// Without the setting, or where there is no X11 with GLX, there is no such window and the calls
/// for it do nothing. A loading screen can draw the same picture, shader and time itself (Draw),
/// on every platform: where the window was up, it then goes without a fade, nothing to see.
namespace BootScreen {
	/// First thing after the settings are read: a window over the place the engine's will be.
	void Start();
	/// Until the first picture is shown (or a short limit): the driver starts one context at a
	/// time, and the engine's would hold the picture up.
	void WaitForPicture();
	/// Moves it inside the engine's window, now that there is one.
	void Attach(SDL_Window* window);
	/// Whether Show has something to show.
	bool Available();
	/// Another picture, for the match about to load. Not while one is shown.
	void Next();
	/// Shows it again, faded in over whatever the window shows. Main thread, with the GL context.
	void Show();
	/// Shown, and nothing else is ready yet.
	bool Active();
	/// The window's back buffer holds the first frame to show instead: fades to that. The engine
	/// draws on underneath meanwhile.
	void Finish();
	/// Right before each swap: takes the window away once the fade is over. Not earlier: what it
	/// covered was not kept by the display, so only a new frame can take its place.
	void Retire();
	/// Before the engine's window goes.
	void Kill();

	/// Draws the last chosen picture over the current viewport, `seconds` into its showing: where
	/// the window has no boot screen while a game connects, and under a loading screen. Main thread, with the GL context; leaves the GL state as it was.
	/// False, and nothing drawn, without pictures.
	bool Draw(float& seconds);
	/// Loading is over: lets go of what Draw made.
	void EndDraw();
}

#endif
