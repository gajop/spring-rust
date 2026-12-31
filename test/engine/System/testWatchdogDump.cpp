/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// The hang detector's dump of a thread that ends before or while the dump is written.

#include "System/Config/ConfigHandler.h"
#include "System/Log/ILog.h"
#include "System/Log/LogSinkHandler.h"
#include "System/Misc/SpringTime.h"
#include "System/Platform/Threading.h"
#include "System/Platform/Watchdog.h"
#include "engine/System/TempDirectory.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>

#include <catch_amalgamated.hpp>

static InitSpringTime initSpringTime;

namespace {
	struct LogText final : ILogSink {
		LogText() { logSinkHandler.AddSink(this); }
		~LogText() { logSinkHandler.RemoveSink(this); }

		void RecordLogMessage(int, const std::string&, const std::string& message) override
		{
			std::lock_guard lock(mutex);
			text += message + '\n';
		}
		std::string Get()
		{
			std::lock_guard lock(mutex);
			return text;
		}

		std::mutex mutex;
		std::string text;
	};

	template<typename Condition>
	bool WaitFor(Condition&& condition)
	{
		for (int i = 0; i < 3000 && !condition(); ++i)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		return condition();
	}

	// without a timer of its own: the main thread's starts the dump
	void RegisterLoadThread()
	{
		Threading::SetGameLoadThread();
		Watchdog::RegisterThread(WDT_LOAD);
		Watchdog::ClearTimer(WDT_LOAD, true);
	}

	// A watchdog that takes one second for a hang, with an addr2line that is slow to answer, as
	// the real one is on the engine's debug information. It leaves `Translating` when it starts.
	struct SlowDump {
		SlowDump()
			: dir("recoil-watchdog-dump-")
			, path(std::getenv("PATH"))
		{
			const std::filesystem::path tool = dir.Path() / "addr2line";
			std::ofstream(tool) << "#!/bin/sh\n[ \"$1\" = --help ] && exit 0\n: > '" << Translating().string()
				<< "'\nsleep 2\nPATH='" << path << "' exec addr2line \"$@\"\n";
			std::filesystem::permissions(tool, std::filesystem::perms::owner_all);
			setenv("PATH", (dir.Path().string() + ":" + path).c_str(), 1);

			const std::filesystem::path config = dir.Path() / "springsettings.cfg";
			std::ofstream(config) << "HangTimeout = 1\n";
			ConfigHandler::Instantiate(config.string());

			Threading::SetMainThread();
			Watchdog::Install();
		}
		~SlowDump()
		{
			Finish();
			ConfigHandler::Deallocate();
			setenv("PATH", path.c_str(), 1);
		}

		// from here on the main thread hangs, and the dump holds it and the load thread
		void Hang()
		{
			REQUIRE(WaitFor([] { return Watchdog::HasThread(WDT_LOAD); }));
			Watchdog::RegisterThread(WDT_MAIN, true);
			hanging = true;
		}

		std::filesystem::path Translating() const { return dir.Path() / "translating"; }

		// waits for the dump under way
		void Finish()
		{
			if (!installed)
				return;
			installed = false;
			if (hanging)
				Watchdog::DeregisterThread(WDT_MAIN);
			Watchdog::Uninstall();
		}

		spring::test::TempDirectory dir;
		std::string path;
		bool installed = true;
		bool hanging = false;
	};
}

TEST_CASE("A thread that ends while the dump is written")
{
	LogText log;
	SlowDump dump;

	std::atomic<bool> quit{false};
	std::thread load([&] {
		RegisterLoadThread();
		while (!quit)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		Watchdog::DeregisterThread(WDT_LOAD);
	});

	dump.Hang();
	const bool translating = WaitFor([&] { return std::filesystem::exists(dump.Translating()); });
	const auto handle = load.native_handle();
	quit = true;
	load.join();

	// a thread the watchdog knows nothing of, with the ended one's handle: the C library reuses it
	quit = false;
	std::thread successor([&] {
		while (!quit)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
	});
	const bool sameHandle = successor.native_handle() == handle;
	dump.Finish();
	quit = true;
	successor.join();

	INFO(log.Get());
	REQUIRE(translating);
	CHECK(sameHandle);
	// its stack was taken at the hang, with the main thread's
	const std::string text = log.Get();
	const std::size_t mainTrace = text.find("Suspended-thread Stacktrace (main)");
	const std::size_t loadTrace = text.find("Suspended-thread Stacktrace (load)");
	REQUIRE(mainTrace != std::string::npos);
	REQUIRE(loadTrace != std::string::npos);
	CHECK(text.find("testWatchdogDump.cpp", mainTrace) < loadTrace);
	CHECK(text.find("testWatchdogDump.cpp", loadTrace) != std::string::npos);
}

TEST_CASE("A thread that ended before the dump")
{
	LogText log;
	SlowDump dump;

	// still registered: the watchdog has no other way to know
	std::thread([] {
		RegisterLoadThread();
	}).join();
	dump.Hang();

	const bool translating = WaitFor([&] { return std::filesystem::exists(dump.Translating()); });
	dump.Finish();
	Watchdog::DeregisterThread(WDT_LOAD);

	INFO(log.Get());
	REQUIRE(translating);
	CHECK(log.Get().find("Suspended-thread Stacktrace (main)") != std::string::npos);
	CHECK(log.Get().find("no stacktrace of thread load") != std::string::npos);
}

TEST_CASE("Nothing is a hang during a pause")
{
	LogText log;
	SlowDump dump;
	std::thread([] { RegisterLoadThread(); }).join();

	{
		const Watchdog::ScopedPause outer;
		{
			const Watchdog::ScopedPause inner;
			dump.Hang();
		}
		// the end of one of two does not end the pause
		std::this_thread::sleep_for(std::chrono::seconds(4));
		CHECK(log.Get().find("Hang detection triggered") == std::string::npos);
	}

	const bool translating = WaitFor([&] { return std::filesystem::exists(dump.Translating()); });
	dump.Finish();
	Watchdog::DeregisterThread(WDT_LOAD);

	INFO(log.Get());
	CHECK(translating);
}
