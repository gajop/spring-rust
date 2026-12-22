/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Lua/LuaParser.h"
#include "Lua/LuaTableJson.h"
#include "System/Log/Backend.h"

#include <catch_amalgamated.hpp>

#include <string>
#include <vector>

// Runs the chunk the way ReadLuaTable does and gives its table's JSON; "" when refused.
static std::string Json(const std::string& chunk, std::size_t maxBytes = MAX_LUA_TABLE_JSON_BYTES)
{
	LuaParser parser(chunk, "");
	INFO(chunk);
	REQUIRE(parser.Execute());
	std::string json;
	return LuaTableToJson(parser.GetRoot(), json, maxBytes) ? json : "";
}

TEST_CASE("Definition tables become JSON")
{
	CHECK(Json("return {}") == "{}");
	CHECK(Json("return {1, 2.5, 'x'}") == "[1,2.5,\"x\"]");
	CHECK(Json("return {Name = 'a\"b\\n'}") == "{\"name\":\"a\\\"b\\n\"}");
	CHECK(Json("return {[2] = true, [5] = false}") == "{\"2\":true,\"5\":false}");
	CHECK(Json("return {a = {b = {1}}}") == "{\"a\":{\"b\":[1]}}");
	CHECK(Json("return {1/0, -1/0, 0/0, print}") == "[null,null,null,null]");
	// the same table in two places is written in both
	CHECK(Json("local t = {x = 1}; return {t, t}") == "[{\"x\":1},{\"x\":1}]");
}

TEST_CASE("Keys are taken as they are")
{
	// a dot does not lead into a subtable
	CHECK(Json("return {['ui.icon'] = 'ok'}") == "{\"ui.icon\":\"ok\"}");
	CHECK(Json("return {['ui.icon'] = 'ok', ui = {icon = 'other'}}") == "{\"ui\":{\"icon\":\"other\"},\"ui.icon\":\"ok\"}");
	CHECK(Json("return {['.'] = 1, ['a.'] = 2, [''] = 3}") == "{\"\":3,\".\":1,\"a.\":2}");
	// names that look like numbers, and numbers that are not whole
	CHECK(Json("return {['1'] = 'name', [2] = 'number'}") == "{\"2\":\"number\",\"1\":\"name\"}");
	CHECK(Json("return {[1.5] = 'x', [1] = 'y'}") == "{\"1\":\"y\",\"1.5\":\"x\"}");
	CHECK(Json("return {[0] = 'x', [1] = 'y'}") == "{\"0\":\"x\",\"1\":\"y\"}");
	CHECK(Json("return {[-1] = 1, [10000000] = 2}") == "{\"-1\":1,\"10000000\":2}");
	// text goes on after a zero byte
	CHECK(Json("return {a = 'x\\0y', ['k\\0k'] = 1}") == "{\"a\":\"x\\u0000y\",\"k\\u0000k\":1}");
}

TEST_CASE("The JSON is valid UTF-8 whatever bytes the table holds")
{
	// one binary string leaves its neighbours alone, also inside the same text
	CHECK(Json("return {'Caf\\195\\169', '\\255\\255\\128\\1red'}") == "[\"Caf\xc3\xa9\",\"\\u00ff\\u00ff\\u0080\\u0001red\"]");
	CHECK(Json("return {'\\255Caf\\195\\169'}") == "[\"\\u00ffCaf\xc3\xa9\"]");
	CHECK(Json("return {['\\200k'] = 1, ['\\195\\169'] = 2}") == "{\"\xc3\xa9\":2,\"\\u00c8k\":1}");
	// two, three and four bytes, the last character there is
	CHECK(Json("return {'\\194\\128\\226\\130\\172\\244\\143\\191\\191'}") == "[\"\xc2\x80\xe2\x82\xac\xf4\x8f\xbf\xbf\"]");
	// cut short, overlong, a surrogate, past the last character
	CHECK(Json("return {'\\226\\130'}") == "[\"\\u00e2\\u0082\"]");
	CHECK(Json("return {'\\192\\128'}") == "[\"\\u00c0\\u0080\"]");
	CHECK(Json("return {'\\224\\159\\191'}") == "[\"\\u00e0\\u009f\\u00bf\"]");
	CHECK(Json("return {'\\237\\160\\128'}") == "[\"\\u00ed\\u00a0\\u0080\"]");
	CHECK(Json("return {'\\244\\144\\128\\128'}") == "[\"\\u00f4\\u0090\\u0080\\u0080\"]");
}

TEST_CASE("Two keys of one name in JSON are refused")
{
	CHECK(Json("return {['1'] = 'name', [1] = 'number'}") == "");
	CHECK(Json("return {a = {{['1.5'] = 1, [1.5] = 2}}}") == "");
	CHECK(Json("return {['01'] = 'name', [1] = 'number'}") == "{\"1\":\"number\",\"01\":\"name\"}");
	// a byte reads as the character of its number
	CHECK(Json("return {['\\233'] = 1, ['\\195\\169'] = 2}") == "");
	CHECK(Json("return {['\\233\\195\\169'] = 1, ['\\195\\169\\233'] = 2}") == "");
	CHECK(Json("return {['\\233'] = 1, ['\\234'] = 2}") == "{\"\\u00e9\":1,\"\\u00ea\":2}");
}

static std::vector<std::string> keyWarnings;

TEST_CASE("Keys that are not strings or numbers are refused, and the log names their type")
{
	const auto capture = [](int, const char*, const char* record) { keyWarnings.emplace_back(record); };
	const auto refused = [&](const std::string& chunk, const std::string& type) {
		keyWarnings.clear();
		log_backend_registerSink(capture);
		const std::string json = Json(chunk);
		log_backend_unregisterSink(capture);
		CHECK(json == "");
		REQUIRE(keyWarnings.size() == 1);
		CHECK(keyWarnings[0].find("a key of type " + type + " has no JSON form") != std::string::npos);
	};

	// (the log leaves out a record that repeats the one before)
	refused("return {[true] = 'enabled', [false] = 'disabled'}", "boolean");
	refused("return {a = {[{}] = 1}}", "table");
	// a boolean key does not leave the rest an array
	refused("return {'a', 'b', [true] = 'c'}", "boolean");
	refused("return {[print] = 1}", "function");
}

TEST_CASE("A file that returns no table is told from an empty one")
{
	const auto noTable = [](const std::string& chunk) {
		LuaParser parser(chunk, "");
		REQUIRE(parser.Execute());
		return parser.NoTable();
	};
	CHECK(noTable("return 42"));
	CHECK(noTable("return 'x'"));
	CHECK(noTable("local t = {}"));
	CHECK_FALSE(noTable("return {}"));
	CHECK_FALSE(noTable("return {1}"));
}

TEST_CASE("Metatables are not asked")
{
	CHECK(Json("return setmetatable({a = 1, b = {2}}, {__index = function() error('asked') end})") == "{\"a\":1,\"b\":[2]}");
	CHECK(Json("return {setmetatable({}, {__index = {a = 1}})}") == "[{}]");
}

TEST_CASE("The JSON budget holds while the text is written")
{
	// Lua shares one string between all of these; escaped it takes six times as much
	const std::string escapes = "local s = ('\\1'):rep(1000); local t = {}; for i = 1, 100 do t[i] = s end; return t";
	std::string json;
	LuaParser parser(escapes, "");
	REQUIRE(parser.Execute());
	CHECK_FALSE(LuaTableToJson(parser.GetRoot(), json, 2000));
	CHECK(json.size() < 2100);

	// a long name at every level, each refused before it is copied
	const std::string names = "local k = ('k'):rep(1000); local t = {}; for i = 1, 30 do t = {[k] = t, a = 1} end; return t";
	LuaParser named(names, "");
	REQUIRE(named.Execute());
	CHECK_FALSE(LuaTableToJson(named.GetRoot(), json, 5000));
	CHECK(json.size() <= 5000);

	// the budget counts what is written, to the byte
	for (const char* chunk: {"return {1, 2, 3}", "return {a = 1, bb = 'x'}", "return {{}, {}, {a = {}}}", "return {}", "return {[2] = 'y', n = {1}}"}) {
		const std::string whole = Json(chunk);
		CHECK(Json(chunk, whole.size()) == whole);
		CHECK(Json(chunk, whole.size() - 1) == "");
	}
}

TEST_CASE("A table that contains itself is refused, not followed for ever")
{
	CHECK(Json("local t = {}; t.me = t; return t") == "");
	CHECK(Json("local a, b = {}, {}; a.b = b; b.a = a; return {a}") == "");
}

TEST_CASE("Tables that share subtables many times over stay bounded")
{
	// 2^30 leaves from thirty tables
	const std::string shared = "local t = {1}; for i = 1, 30 do t = {a = t, b = t} end; return t";
	CHECK(Json(shared, 1 << 20) == "");
	CHECK(Json("local t = {1}; for i = 1, 3 do t = {a = t, b = t} end; return t", 1 << 20).size() > 0);
	// a refusal below the root reaches the caller as one: no half-written value
	CHECK(Json("return {a = ('x'):rep(100), b = 1}", 50) == "");
}

TEST_CASE("Deeply nested tables fail their own file, not the process")
{
	const auto nested = [](int depth) {
		return "local t = {}; for i = 2, " + std::to_string(depth) + " do t = {T = t} end; return t";
	};
	CHECK(Json(nested(32)) != "");
	CHECK(Json(nested(33)) == "");
	CHECK(Json(nested(1000)) == "");

	for (const int depth: {1001, 20000}) {
		LuaParser parser(nested(depth), "");
		CHECK_FALSE(parser.Execute());
		CHECK(parser.GetErrorLog().find("nested too deep") != std::string::npos);
	}
}

TEST_CASE("Keys of any kind pass the checks every definition file goes through")
{
	// the walk for NaNs names the keys on its way
	LuaParser parser("local t = {1}; return {[true] = {0/0}, [t] = {x = 0/0}, [t] = 0/0, [2] = {1/0}, Ok = {1}}", "");
	REQUIRE(parser.Execute());
	CHECK(parser.GetRoot().SubTable("ok").Get(1, 0) == 1);
}

static std::vector<std::string> warnings;

TEST_CASE("The check for NaNs names the place, and takes no memory for long names")
{
	const auto capture = [](int, const char*, const char* record) { warnings.emplace_back(record); };
	const auto warned = [&](const std::string& chunk) {
		warnings.clear();
		log_backend_registerSink(capture);
		LuaParser parser(chunk, "");
		const bool executed = parser.Execute();
		log_backend_unregisterSink(capture);
		CHECK(executed);
		return warnings;
	};

	const auto ends = [](const std::string& text, const std::string& end) {
		INFO(text);
		return text.size() >= end.size() && text.compare(text.size() - end.size(), end.size(), end) == 0;
	};

	auto records = warned("return {a = {[3] = {b = 1/0}}}");
	REQUIRE(records.size() == 1);
	CHECK(ends(records[0], ": a.3.b: Got Invalid NaN/Inf!"));

	records = warned("return {1/0}");
	REQUIRE(records.size() == 1);
	CHECK(ends(records[0], ": 1: Got Invalid NaN/Inf!"));

	records = warned("return {[true] = {0/0}}");
	REQUIRE(records.size() == 1);
	CHECK(ends(records[0], ": boolean.1: Got Invalid NaN/Inf!"));

	CHECK(warned("return {a = {b = 1}}").empty());

	// a hundred levels under the same name of one MiB: the paths would take 5 GiB
	const std::string deep = "local k = ('k'):rep(2^20); local t = {1/0}; for i = 1, 100 do t = {[k] = t} end; return t";
	records = warned(deep);
	REQUIRE(records.size() == 1);
	CHECK(records[0].find("kkkk") != std::string::npos);
	CHECK(records[0].size() < (1u << 16));
}
