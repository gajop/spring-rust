/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

/**
 * Pointer positions as modules get them (Lua callins, native and Wasm modules): x from the view's
 * left, y from its bottom. The mouse handler has them from the screen's left and the top.
 */
namespace ModulePointer {
	struct Position {
		int x;
		int y;
	};

	constexpr Position FromRenderer(int x, int y, int viewPosX, int viewSizeY)
	{
		return {x - viewPosX, viewSizeY - y - 1};
	}
	constexpr Position ToRenderer(int x, int y, int viewPosX, int viewSizeY)
	{
		return {x + viewPosX, viewSizeY - y - 1};
	}
}
