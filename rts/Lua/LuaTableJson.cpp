/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LuaTableJson.h"

#include <algorithm>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "LuaInclude.h"
#include "LuaParser.h"
#include "System/Log/ILog.h"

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
	std::string NumberText(lua_Number number);
	bool NamesDiffer(const std::vector<lua_Number>& numbers, const std::vector<std::string_view>& names);
	bool AppendValue(int depth);

	template<typename Key>
	bool AppendEntries(const std::vector<Key>& keys, bool named, bool& first, int depth);

private:
	lua_State* L;
	std::string& out;
	const std::size_t maxBytes;
	std::size_t owed = 0;
};

// The length of the UTF-8 character `text` starts with, 0 when it does not start with one (RFC 3629:
// no overlong forms, no surrogates, nothing above U+10FFFF).
std::size_t Utf8Length(std::string_view text)
{
	const auto byte = [&](std::size_t i) { return static_cast<unsigned char>(text[i]); };
	const unsigned char lead = byte(0);

	std::size_t length = 0;
	unsigned char low = 0x80, high = 0xbf; // of the second byte
	if (lead < 0x80) {
		return 1;
	} else if (lead >= 0xc2 && lead <= 0xdf) {
		length = 2;
	} else if (lead >= 0xe0 && lead <= 0xef) {
		length = 3;
		if (lead == 0xe0) low = 0xa0;
		if (lead == 0xed) high = 0x9f;
	} else if (lead >= 0xf0 && lead <= 0xf4) {
		length = 4;
		if (lead == 0xf0) low = 0x90;
		if (lead == 0xf4) high = 0x8f;
	}

	if (length == 0 || text.size() < length || byte(1) < low || byte(1) > high)
		return 0;
	for (std::size_t i = 2; i < length; ++i) {
		if (byte(i) < 0x80 || byte(i) > 0xbf)
			return 0;
	}
	return length;
}

bool TableWriter::AppendString(std::string_view text)
{
	constexpr char HEX[] = "0123456789abcdef";

	if (!Fits(text.size() + 2))
		return false;

	out += '"';
	for (std::size_t i = 0; i < text.size(); ++i) {
		const unsigned char c = text[i];
		switch (c) {
			case '"': out += "\\\""; break;
			case '\\': out += "\\\\"; break;
			case '\n': out += "\\n"; break;
			case '\r': out += "\\r"; break;
			case '\t': out += "\\t"; break;
			default:
				if (const std::size_t length = Utf8Length(text.substr(i)); c < 0x20 || length == 0) {
					out += "\\u00";
					out += HEX[c >> 4];
					out += HEX[c & 15];
				} else {
					out += text.substr(i, length);
					i += length - 1;
				}
		}
		// escapes are longer than what they stand for
		if (!Fits())
			return false;
	}
	out += '"';
	return Fits();
}

std::string TableWriter::NumberText(lua_Number number)
{
	lua_pushnumber(L, number);
	std::string text = lua_tostring(L, -1);
	lua_pop(L, 1);
	return text;
}

// The text a reader of the JSON gets.
std::string Decoded(std::string_view text)
{
	std::string decoded;
	decoded.reserve(text.size());
	for (std::size_t i = 0; i < text.size(); ) {
		if (const std::size_t length = Utf8Length(text.substr(i)); length != 0) {
			decoded += text.substr(i, length);
			i += length;
		} else {
			const unsigned char c = text[i++];
			decoded += static_cast<char>(0xc0 | (c >> 6));
			decoded += static_cast<char>(0x80 | (c & 0x3f));
		}
	}
	return decoded;
}

// Whether each key has a name of its own in JSON; a reader would keep one of two values silently.
// Both lists are sorted.
bool TableWriter::NamesDiffer(const std::vector<lua_Number>& numbers, const std::vector<std::string_view>& names)
{
	const auto same = [](const std::string& name) {
		LOG_L(L_WARNING, "[LuaTableToJson] two keys of a table are both \"%s\" in JSON", name.c_str());
		return false;
	};

	std::string previous;
	for (const lua_Number number: numbers) {
		std::string text = NumberText(number);
		if (text == previous || std::binary_search(names.begin(), names.end(), text))
			return same(text);
		previous = std::move(text);
	}

	// only names with bytes that are not text change
	std::vector<std::string> changed;
	for (const std::string_view name: names) {
		std::string decoded = Decoded(name);
		if (decoded == name)
			continue;
		if (std::binary_search(names.begin(), names.end(), decoded))
			return same(decoded);
		changed.push_back(std::move(decoded));
	}
	std::sort(changed.begin(), changed.end());
	const auto twice = std::adjacent_find(changed.begin(), changed.end());
	return twice == changed.end() || same(*twice);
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
				if (!AppendString(NumberText(key)))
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
			default: {
				// a boolean or table key has no JSON name, and dropping it would change the table
				LOG_L(L_WARNING, "[LuaTableToJson] a key of type %s has no JSON form; keys are strings and numbers", luaL_typename(L, -2));
				return false;
			}
		}
	}

	std::sort(numbers.begin(), numbers.end());
	std::sort(names.begin(), names.end());

	bool sequence = names.empty() && !numbers.empty();
	for (std::size_t i = 0; sequence && i < numbers.size(); ++i)
		sequence = (numbers[i] == static_cast<lua_Number>(i + 1));
	if (!sequence && !NamesDiffer(numbers, names))
		return false;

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
