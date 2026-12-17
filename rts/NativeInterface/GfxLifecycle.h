/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

// Engine-owned graphics handles can outlive their modules. Release them while
// the GL context is current, rather than during static C++ destruction.
// `keepMenuResources`: what the menu's module made stays, with the same names. It lives
// on across SpringApp::Reload and goes on drawing with them.
void CleanupNativeGfxResources(bool keepMenuResources);
void CleanupNativeObjectMaterials();
