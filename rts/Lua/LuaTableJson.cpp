/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LuaTableJson.h"

#include <algorithm>
#include <cstdio>
#include <vector>

#include "LuaParser.h"

namespace {

// Definition tables are a few levels deep.
constexpr int MAX_DEPTH = 32;

void AppendString(std::string& out, const std::string& text)
{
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
					char escaped[8];
					snprintf(escaped, sizeof(escaped), "\\u%04x", c);
					out += escaped;
				} else {
					out += static_cast<char>(c);
				}
		}
	}
	out += '"';
}

// Lua's own text for a number (%.14g) is valid JSON, except for the non-finite ones.
void AppendNumber(std::string& out, const std::string& text)
{
	const bool finite = !text.empty() && text.find_first_of("ni") == std::string::npos;
	out += finite ? text : "null";
}

bool AppendTable(std::string& out, const LuaTable& table, int depth, std::size_t maxBytes);

template<typename Key>
bool AppendValue(std::string& out, const LuaTable& table, const Key& key, int depth, std::size_t maxBytes)
{
	switch (table.GetType(key)) {
		case LuaTable::NUMBER: AppendNumber(out, table.Get(key, std::string())); break;
		case LuaTable::STRING: AppendString(out, table.Get(key, std::string())); break;
		case LuaTable::BOOLEAN: out += table.Get(key, false) ? "true" : "false"; break;
		case LuaTable::TABLE: return AppendTable(out, table.SubTable(key), depth + 1, maxBytes);
		default: out += "null"; break;
	}
	return out.size() <= maxBytes;
}

bool AppendTable(std::string& out, const LuaTable& table, int depth, std::size_t maxBytes)
{
	if (!table.IsValid() || depth > MAX_DEPTH)
		return false;
	std::vector<int> numbers;
	std::vector<std::string> names;
	table.GetKeys(numbers);
	table.GetKeys(names);
	std::sort(numbers.begin(), numbers.end());
	bool sequence = names.empty() && !numbers.empty();
	for (size_t i = 0; sequence && i < numbers.size(); ++i)
		sequence = (numbers[i] == static_cast<int>(i) + 1);
	bool first = true;
	if (sequence) {
		out += '[';
		for (const int key: numbers) {
			out += first ? "" : ",";
			first = false;
			if (!AppendValue(out, table, key, depth, maxBytes))
				return false;
		}
		out += ']';
		return out.size() <= maxBytes;
	}
	out += '{';
	for (const int key: numbers) {
		out += first ? "" : ",";
		first = false;
		AppendString(out, std::to_string(key));
		out += ':';
		if (!AppendValue(out, table, key, depth, maxBytes))
			return false;
	}
	for (const std::string& key: names) {
		out += first ? "" : ",";
		first = false;
		AppendString(out, key);
		out += ':';
		if (!AppendValue(out, table, key, depth, maxBytes))
			return false;
	}
	out += '}';
	return out.size() <= maxBytes;
}

} // namespace

bool LuaTableToJson(const LuaTable& root, std::string& json, std::size_t maxBytes)
{
	json.clear();
	return AppendTable(json, root, 1, maxBytes);
}
