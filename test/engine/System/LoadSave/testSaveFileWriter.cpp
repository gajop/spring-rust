/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/LoadSave/SaveFileWriter.h"
#include "../TempDirectory.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <thread>
#include <zlib.h>

#include <catch_amalgamated.hpp>

namespace {
	namespace fs = std::filesystem;

	std::string Contents(const fs::path& path)
	{
		gzFile file = gzopen(path.string().c_str(), "rb");
		REQUIRE(file != nullptr);
		std::string out;
		char buffer[256];
		int read = 0;
		while ((read = gzread(file, buffer, sizeof(buffer))) > 0)
			out.append(buffer, read);
		gzclose(file);
		return out;
	}

	// the files in `dir` but the save itself: what a job left behind
	int Leftovers(const fs::path& dir, const std::string& save)
	{
		int n = 0;
		for (const auto& entry: fs::directory_iterator(dir))
			n += entry.path().filename() != save;
		return n;
	}

	// zlib's calls, but the write fails
	SaveFileWriter::GzCalls FailingWrite()
	{
		SaveFileWriter::GzCalls calls = SaveFileWriter::ZlibCalls();
		calls.write = [](void*, const void*, unsigned) { return 0; };
		return calls;
	}

	// zlib's calls, but close fails after closing
	SaveFileWriter::GzCalls FailingClose()
	{
		SaveFileWriter::GzCalls calls = SaveFileWriter::ZlibCalls();
		calls.close = [](void* file) { SaveFileWriter::ZlibCalls().close(file); return Z_ERRNO; };
		return calls;
	}

	// zlib's calls, but close waits until the test lets it go
	std::atomic<bool> closing{false};
	std::atomic<bool> mayClose{false};
	SaveFileWriter::GzCalls SlowClose()
	{
		SaveFileWriter::GzCalls calls = SaveFileWriter::ZlibCalls();
		calls.close = [](void* file) {
			closing = true;
			while (!mayClose)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			return SaveFileWriter::ZlibCalls().close(file);
		};
		return calls;
	}

	// zlib's calls, but between a closing and the publish that follows another save to the
	// same name opens (and, `finishSecond`, writes and publishes)
	std::string secondPath;
	bool finishSecond = false;
	SaveFileWriter::Job second;
	bool secondFinished = false;
	SaveFileWriter::GzCalls CloseThenSecondSave()
	{
		SaveFileWriter::GzCalls calls = SaveFileWriter::ZlibCalls();
		calls.close = [](void* file) {
			const int closed = SaveFileWriter::ZlibCalls().close(file);
			second = SaveFileWriter::Open(secondPath, false);
			if (finishSecond)
				secondFinished = SaveFileWriter::Finish(second, "second save");
			return closed;
		};
		return calls;
	}
}

TEST_CASE("A finished save is published")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "a.ssf").string();
	const SaveFileWriter::Job job = SaveFileWriter::Open(path, false);
	REQUIRE(job.file != nullptr);
	CHECK(fs::exists(job.part));
	CHECK_FALSE(fs::exists(path));
	CHECK(SaveFileWriter::Finish(job, "complete save"));
	CHECK(Contents(path) == "complete save");
	CHECK(Leftovers(dir.Path(), "a.ssf") == 0);
}

TEST_CASE("Two jobs to one name write files of their own")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "a.ssf").string();
	const SaveFileWriter::Job a = SaveFileWriter::Open(path, false);
	const SaveFileWriter::Job b = SaveFileWriter::Open(path, false);
	REQUIRE(a.file != nullptr);
	REQUIRE(b.file != nullptr);
	CHECK(a.part != b.part);
	// an exclusive create refuses a name that exists
	CHECK(SaveFileWriter::ZlibCalls().open(a.part.c_str(), "wb5") == nullptr);
	CHECK(SaveFileWriter::Finish(a, "first"));
	// the second, not forced, finds a save there: refused, the first kept, its own part gone
	CHECK_FALSE(SaveFileWriter::Finish(b, "second"));
	CHECK(Contents(path) == "first");
	CHECK(Leftovers(dir.Path(), "a.ssf") == 0);
	// forced, it replaces it
	const SaveFileWriter::Job forced = SaveFileWriter::Open(path, true);
	CHECK(SaveFileWriter::Finish(forced, "forced"));
	CHECK(Contents(path) == "forced");
}

TEST_CASE("A second save opened between a close and its publish leaves the first whole")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "slot.ssf").string();
	secondPath = path;
	const SaveFileWriter::GzCalls calls = CloseThenSecondSave();

	SECTION("the second finishes after the first is published") {
		finishSecond = false;
		const SaveFileWriter::Job first = SaveFileWriter::Open(path, false, calls);
		REQUIRE(first.file != nullptr);
		CHECK(SaveFileWriter::Finish(first, "first save", calls));
		REQUIRE(second.file != nullptr);
		CHECK(Contents(path) == "first save");
		CHECK_FALSE(SaveFileWriter::Finish(second, "second save"));
		CHECK(Contents(path) == "first save");
	}
	SECTION("the second is published first") {
		finishSecond = true;
		const SaveFileWriter::Job first = SaveFileWriter::Open(path, false, calls);
		REQUIRE(first.file != nullptr);
		CHECK_FALSE(SaveFileWriter::Finish(first, "first save", calls));
		CHECK(secondFinished);
		CHECK(Contents(path) == "second save");
	}
	CHECK(Leftovers(dir.Path(), "slot.ssf") == 0);
}

TEST_CASE("A failed write or close leaves no save and the earlier one untouched")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "a.ssf").string();
	REQUIRE(SaveFileWriter::Finish(SaveFileWriter::Open(path, false), "earlier"));

	for (const SaveFileWriter::GzCalls& calls: {FailingWrite(), FailingClose()}) {
		const SaveFileWriter::Job job = SaveFileWriter::Open(path, true, calls);
		REQUIRE(job.file != nullptr);
		CHECK_FALSE(SaveFileWriter::Finish(job, "new save", calls));
		CHECK(Contents(path) == "earlier");
		CHECK(Leftovers(dir.Path(), "a.ssf") == 0);
	}

	const std::string fresh = (dir.Path() / "b.ssf").string();
	const SaveFileWriter::GzCalls failing = FailingWrite();
	CHECK_FALSE(SaveFileWriter::Finish(SaveFileWriter::Open(fresh, false, failing), "x", failing));
	CHECK_FALSE(fs::exists(fresh));
}

TEST_CASE("No save is visible until its close succeeded")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "slow.ssf").string();
	const SaveFileWriter::GzCalls calls = SlowClose();
	const SaveFileWriter::Job job = SaveFileWriter::Open(path, false, calls);
	REQUIRE(job.file != nullptr);
	auto done = std::async(std::launch::async, [&] { return SaveFileWriter::Finish(job, "slow save", calls); });
	while (!closing)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	// written and flushed, not yet closed: the save path still names nothing
	CHECK_FALSE(fs::exists(path));
	mayClose = true;
	CHECK(done.get());
	CHECK(Contents(path) == "slow save");
}

TEST_CASE("Publishing never replaces without being asked to")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const fs::path a = dir.Path() / "a", b = dir.Path() / "b";
	{ std::FILE* f = std::fopen(a.string().c_str(), "w"); REQUIRE(f != nullptr); std::fclose(f); }
	{ std::FILE* f = std::fopen(b.string().c_str(), "w"); REQUIRE(f != nullptr); std::fputs("kept", f); std::fclose(f); }
	std::string error;
	CHECK_FALSE(SaveFileWriter::PublishNoReplace(a.string(), b.string(), error));
	CHECK_FALSE(error.empty());
	CHECK(fs::file_size(b) == 4);
	CHECK(SaveFileWriter::PublishNoReplace(a.string(), (dir.Path() / "c").string(), error));
	CHECK_FALSE(fs::exists(a));
}

TEST_CASE("A save into a missing directory fails to open")
{
	spring::test::TempDirectory dir("save-file-writer-");
	CHECK(SaveFileWriter::Open((dir.Path() / "missing" / "a.ssf").string(), false).file == nullptr);
}
