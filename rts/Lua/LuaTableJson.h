/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <string>

class LuaTable;

/// What a definition table may take as JSON: far more than any game's tables, far less than memory.
inline constexpr std::size_t MAX_LUA_TABLE_JSON_BYTES = 64u << 20;

/**
 * A table as JSON: string keys an object, keys 1..n an array, other number keys as strings; keys of
 * other types (true, a table) are refused, the log names the type. A value
 * with no JSON form (a function, a number that is not finite) is null. Reads what the table holds:
 * a key may have any characters, and metatables are not asked. Lua text is bytes: what is valid
 * UTF-8 stays as it is, each other byte is written as the escape of its number, \u0080 to \u00ff, so
 * the JSON is valid whatever the table holds and one binary string does not touch its neighbours.
 *
 * False, and nothing useful in `json`, when the table is not valid, is nested deeper than
 * definitions are (a table that contains itself is), has two keys of one name in JSON (1 and "1",
 * or a byte string and the text it reads as; the log names it) or takes more than `maxBytes`: subtables
 * shared many times over are written out each time, so a small file can ask for a huge text. The
 * memory this takes is in proportion to `maxBytes` too, also when the table is refused.
 */
bool LuaTableToJson(const LuaTable& root, std::string& json, std::size_t maxBytes = MAX_LUA_TABLE_JSON_BYTES);
