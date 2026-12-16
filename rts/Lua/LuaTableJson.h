/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <string>

class LuaTable;

/// What a definition table may take as JSON: far more than any game's tables, far less than memory.
inline constexpr std::size_t MAX_LUA_TABLE_JSON_BYTES = 64u << 20;

/**
 * A table as JSON: string keys an object, keys 1..n an array, other number keys as strings; a value
 * with no JSON form (a function, a number that is not finite) is null.
 *
 * False, and nothing useful in `json`, when the table is not valid, is nested deeper than
 * definitions are (a table that contains itself is) or takes more than `maxBytes`: subtables
 * shared many times over are written out each time, so a small file can ask for a huge text.
 */
bool LuaTableToJson(const LuaTable& root, std::string& json, std::size_t maxBytes = MAX_LUA_TABLE_JSON_BYTES);
