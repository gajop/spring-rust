/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/LoadSave/SaveFileWriter.h"
#include "../TempDirectory.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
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
}

TEST_CASE("A finished save is renamed into place")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "a.ssf").string();
	void* file = SaveFileWriter::Open(path);
	REQUIRE(file != nullptr);
	CHECK(fs::exists(SaveFileWriter::PartPath(path)));
	CHECK_FALSE(fs::exists(path));
	CHECK(SaveFileWriter::Finish(file, "complete save", path));
	CHECK(Contents(path) == "complete save");
	CHECK_FALSE(fs::exists(SaveFileWriter::PartPath(path)));
}

TEST_CASE("A failed write or close leaves no save and the earlier one untouched")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "a.ssf").string();
	REQUIRE(SaveFileWriter::Finish(SaveFileWriter::Open(path), "earlier", path));

	for (const SaveFileWriter::GzCalls& calls: {FailingWrite(), FailingClose()}) {
		void* file = SaveFileWriter::Open(path, calls);
		REQUIRE(file != nullptr);
		CHECK_FALSE(SaveFileWriter::Finish(file, "new save", path, calls));
		CHECK(Contents(path) == "earlier");
		CHECK_FALSE(fs::exists(SaveFileWriter::PartPath(path)));
	}

	const std::string fresh = (dir.Path() / "b.ssf").string();
	const SaveFileWriter::GzCalls failing = FailingWrite();
	CHECK_FALSE(SaveFileWriter::Finish(SaveFileWriter::Open(fresh, failing), "x", fresh, failing));
	CHECK_FALSE(fs::exists(fresh));
}

TEST_CASE("No save is visible until its close succeeded")
{
	spring::test::TempDirectory dir("save-file-writer-");
	const std::string path = (dir.Path() / "slow.ssf").string();
	const SaveFileWriter::GzCalls calls = SlowClose();
	void* file = SaveFileWriter::Open(path, calls);
	REQUIRE(file != nullptr);
	auto done = std::async(std::launch::async, [&] { return SaveFileWriter::Finish(file, "slow save", path, calls); });
	while (!closing)
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	// written and flushed, not yet closed: the save path still names nothing
	CHECK_FALSE(fs::exists(path));
	mayClose = true;
	CHECK(done.get());
	CHECK(Contents(path) == "slow save");
}

TEST_CASE("A save into a missing directory fails to open")
{
	spring::test::TempDirectory dir("save-file-writer-");
	CHECK(SaveFileWriter::Open((dir.Path() / "missing" / "a.ssf").string()) == nullptr);
}
