/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LuaTableJson.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <vector>

#include "LuaInclude.h"
#include "LuaParser.h"

namespace {

// Definition tables are a few levels deep.
constexpr int MAX_DEPTH = 32;

// Walks the tables on the Lua stack with raw accesses only: a key is looked up as it is, whatever
// characters it has, and no metamethod runs.
class TableWriter {
public:
	TableWriter(lua_State* L, std::string& out, std::size_t maxBytes): L(L), out(out), maxBytes(maxBytes) {}

	// writes the table at the top of the stack
	bool AppendTable(int depth);

private:
	// Whether `more` bytes can follow. `owed` is what the entries listed and not yet written take
	// at the least, so listing the keys of a table stays within the budget too.
	bool Fits(std::size_t more = 0) const { return out.size() + owed + more <= maxBytes; }

	// The least an entry takes: its key as it is, and one character of value. The enclosing pair of
	// brackets stands for the comma the last entry does not have.
	static constexpr std::size_t LeastBytes(lua_Number) { return 2; } // 0,
	static constexpr std::size_t LeastBytes(std::string_view name) { return name.size() + 5; } // "":0,

	void PushKey(lua_Number key) { lua_pushnumber(L, key); }
	void PushKey(std::string_view key) { lua_pushlstring(L, key.data(), key.size()); }

	template<typename Key>
	bool List(std::vector<Key>& keys, const Key& key)
	{
		owed += LeastBytes(key);
		keys.push_back(key);
		return Fits();
	}

	bool AppendString(std::string_view text);
	bool AppendNumberKey(lua_Number key);
	bool AppendValue(int depth);

	template<typename Key>
	bool AppendEntries(const std::vector<Key>& keys, bool named, bool& first, int depth);

private:
	lua_State* L;
	std::string& out;
	const std::size_t maxBytes;
	std::size_t owed = 0;
};

bool TableWriter::AppendString(std::string_view text)
{
	constexpr char HEX[] = "0123456789abcdef";

	if (!Fits(text.size() + 2))
		return false;

	out += '"';
	for (const unsigned char c: text) {
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (c < 0x20) {
					out += "\\u00";
					out += HEX[c >> 4];
					out += HEX[c & 15];
				} else {
					out += static_cast<char>(c);
				}
		}
		// escapes are longer than what they stand for
		if (!Fits())
			return false;
	}
	out += '"';
	return Fits();
}

bool TableWriter::AppendNumberKey(lua_Number key)
{
	lua_pushnumber(L, key);
	const bool written = AppendString(lua_tostring(L, -1));
	lua_pop(L, 1);
	return written;
}

// Writes the value at the top of the stack.
bool TableWriter::AppendValue(int depth)
{
	switch (lua_type(L, -1)) {
		case LUA_TNUMBER: {
			// Lua's own text for a number is valid JSON, except for "inf" and "nan". The value
			// on the stack is a copy, so converting it in place leaves the table alone.
			const char* text = lua_tostring(L, -1);
			out += (std::strpbrk(text, "ni") == nullptr) ? text : "null";
		} break;
		case LUA_TSTRING: {
			std::size_t size = 0;
			const char* text = lua_tolstring(L, -1, &size);
			return AppendString({text, size});
		}
		case LUA_TBOOLEAN: out += lua_toboolean(L, -1) ? "true" : "false"; break;
		case LUA_TTABLE: return AppendTable(depth + 1);
		default: out += "null"; break;
	}
	return Fits();
}

template<typename Key>
bool TableWriter::AppendEntries(const std::vector<Key>& keys, bool named, bool& first, int depth)
{
	for (const Key& key: keys) {
		owed -= LeastBytes(key);
		out += first ? "" : ",";
		first = false;

		if (named) {
			if constexpr (std::is_same_v<Key, lua_Number>) {
				if (!AppendNumberKey(key))
					return false;
			} else {
				if (!AppendString(key))
					return false;
			}
			out += ':';
		}

		PushKey(key);
		lua_rawget(L, -2);
		if (!AppendValue(depth))
			return false;
		lua_pop(L, 1);
	}
	return true;
}

bool TableWriter::AppendTable(int depth)
{
	// a key and a value, and a number as text
	if (depth > MAX_DEPTH || !Fits(2) || lua_checkstack(L, 4) == 0)
		return false;

	// The names are Lua's own strings, which the table keeps alive.
	std::vector<lua_Number> numbers;
	std::vector<std::string_view> names;

	for (lua_pushnil(L); lua_next(L, -2) != 0; lua_pop(L, 1)) {
		switch (lua_type(L, -2)) {
			case LUA_TNUMBER: {
				if (!List(numbers, lua_tonumber(L, -2)))
					return false;
			} break;
			case LUA_TSTRING: {
				std::size_t size = 0;
				const char* text = lua_tolstring(L, -2, &size);
				if (!List(names, std::string_view(text, size)))
					return false;
			} break;
			default: break;
		}
	}

	std::sort(numbers.begin(), numbers.end());
	std::sort(names.begin(), names.end());

	bool sequence = names.empty() && !numbers.empty();
	for (std::size_t i = 0; sequence && i < numbers.size(); ++i)
		sequence = (numbers[i] == static_cast<lua_Number>(i + 1));

	bool first = true;
	out += sequence ? '[' : '{';
	if (!AppendEntries(numbers, !sequence, first, depth) || !AppendEntries(names, true, first, depth))
		return false;
	out += sequence ? ']' : '}';
	return Fits();
}

} // namespace

bool LuaTableToJson(const LuaTable& root, std::string& json, std::size_t maxBytes)
{
	json.clear();
	if (!root.PushTable())
		return false;

	const int top = lua_gettop(root.L);
	const bool written = TableWriter(root.L, json, maxBytes).AppendTable(1);
	lua_settop(root.L, top);
	return written;
}
