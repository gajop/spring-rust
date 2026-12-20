/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <memory>
#include <string>

#include <catch_amalgamated.hpp>

#include "System/FileSystem/FileFilter.h"

namespace {

std::unique_ptr<IFileFilter> ArchiveIgnore(const std::string& rules)
{
	return std::unique_ptr<IFileFilter>(IFileFilter::CreateArchiveIgnore(rules));
}

} // namespace

TEST_CASE("An archive's ignore rules leave out hidden top-level entries and springignore's")
{
	const auto ignore = ArchiveIgnore("# docs\n/dist-docs\n__pycache__\n/WasmIntro/NativeIntro.dll\n");

	CHECK(ignore->Match(".git"));
	CHECK(ignore->Match(".git/HEAD"));
	CHECK(ignore->Match(".gitignore"));
	CHECK_FALSE(ignore->Match("units/.hidden"));
	CHECK(ignore->Match("dist-docs"));
	CHECK(ignore->Match("dist-docs/index.html"));
	CHECK_FALSE(ignore->Match("dist-docs-fx/index.html"));
	CHECK(ignore->Match("tools/__pycache__/a.pyc"));
	CHECK(ignore->Match("WasmIntro/NativeIntro.dll"));
	CHECK_FALSE(ignore->Match("WasmIntro/shipgame-intro.wasm"));
	CHECK_FALSE(ignore->Match("modinfo.lua"));
	CHECK_FALSE(ignore->Match("springignore.txt"));
}

TEST_CASE("A folder whose every path is ignored need not be walked")
{
	const auto ignore = ArchiveIgnore("/dist-docs\n__pycache__\n*.tmp\n");

	CHECK(ignore->MatchesTree(".venv"));
	CHECK(ignore->MatchesTree("dist-docs"));
	CHECK(ignore->MatchesTree("tools/__pycache__"));
	CHECK(ignore->MatchesTree("scratch.tmp"));
	CHECK_FALSE(ignore->MatchesTree("units"));
	CHECK_FALSE(ignore->MatchesTree("dist"));

	// A negation may bring back a path below an ignored folder: every folder is walked.
	const auto negated = ArchiveIgnore("/docs\n!/docs/keep.txt\n");
	CHECK(negated->Match("docs/other.txt"));
	CHECK_FALSE(negated->Match("docs/keep.txt"));
	CHECK_FALSE(negated->MatchesTree("docs"));

	// A regex rule's match of a folder says nothing of the paths below it.
	const std::unique_ptr<IFileFilter> regex(IFileFilter::Create());
	regex->AddRuleRegex("\\.txt$");
	CHECK(regex->Match("notes.txt"));
	CHECK_FALSE(regex->MatchesTree("notes.txt"));
}
