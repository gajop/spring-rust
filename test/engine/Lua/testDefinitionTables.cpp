/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Lua/LuaParser.h"
#include "Lua/LuaTableJson.h"

#include <catch_amalgamated.hpp>

#include <string>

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
