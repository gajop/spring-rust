/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <memory>
#include <string>

#include <catch_amalgamated.hpp>

#include "System/FileSystem/FileFilter.h"

namespace {

std::unique_ptr<IFileFilter> Rules(const std::string& rules)
{
	std::unique_ptr<IFileFilter> filter(IFileFilter::Create());
	filter->AddRule(rules);
	return filter;
}

} // namespace

TEST_CASE("springignore.txt's rules: comments, anchored folders, names anywhere, single files")
{
	const auto rules = Rules("# docs\n/dist-docs\n__pycache__\n/WasmIntro/NativeIntro.dll\n/.git\n");

	CHECK(rules->Match(".git"));
	CHECK(rules->Match(".git/HEAD"));
	CHECK_FALSE(rules->Match("units/.git"));
	CHECK(rules->Match("dist-docs"));
	CHECK(rules->Match("dist-docs/index.html"));
	CHECK_FALSE(rules->Match("dist-docs-fx/index.html"));
	CHECK(rules->Match("tools/__pycache__/a.pyc"));
	CHECK(rules->Match("WasmIntro/NativeIntro.dll"));
	CHECK_FALSE(rules->Match("WasmIntro/shipgame-intro.wasm"));
	CHECK_FALSE(rules->Match("modinfo.lua"));
	CHECK_FALSE(rules->Match("# docs"));
}

TEST_CASE("A folder whose every path is matched need not be walked")
{
	const auto rules = Rules("/dist-docs\n__pycache__\n*.tmp\n/WasmIntro/NativeIntro.dll\n");

	CHECK(rules->MatchesTree("dist-docs"));
	CHECK(rules->MatchesTree("tools/__pycache__"));
	CHECK(rules->MatchesTree("scratch.tmp"));
	CHECK_FALSE(rules->MatchesTree("units"));
	CHECK_FALSE(rules->MatchesTree("dist"));
	// A rule for one file in a folder leaves the folder's other files.
	CHECK_FALSE(rules->MatchesTree("WasmIntro"));

	// A negation may bring back a path below a matched folder: every folder is walked.
	const auto negated = Rules("/docs\n!/docs/keep.txt\n");
	CHECK(negated->Match("docs/other.txt"));
	CHECK_FALSE(negated->Match("docs/keep.txt"));
	CHECK_FALSE(negated->MatchesTree("docs"));

	// A regex rule's match of a folder says nothing of the paths below it.
	const std::unique_ptr<IFileFilter> regex(IFileFilter::Create());
	regex->AddRuleRegex("\\.txt$");
	CHECK(regex->Match("notes.txt"));
	CHECK_FALSE(regex->MatchesTree("notes.txt"));

	// No rules (no springunlisted.txt): nothing is left out.
	const auto none = Rules("");
	CHECK_FALSE(none->Match("dist-docs/index.html"));
	CHECK_FALSE(none->MatchesTree("dist-docs"));
}
