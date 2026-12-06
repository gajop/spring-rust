/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <algorithm>
#include <ranges>
#include <thread>

#include <catch_amalgamated.hpp>

#include "System/SimRenderMailbox.h"

TEST_CASE("Snapshot publication keeps the reader's slot and preserves event order")
{
	using Mailbox = SimRenderBridge::SnapshotMailbox<int, int>;
	Mailbox mailbox;
	Mailbox::EventQueue received;
	REQUIRE_FALSE(mailbox.Adopt(received));

	mailbox.ReadBuffer() = -1;
	const int& heldSnapshot = mailbox.ReadBuffer();
	constexpr int lastFrame = 1000;
	std::jthread producer([&] {
		for (int frame = 1; frame <= lastFrame; ++frame) {
			mailbox.WriteBuffer() = frame;
			Mailbox::EventQueue events{frame};
			mailbox.Publish(events);
		}
	});
	CHECK(heldSnapshot == -1);
	producer.join();
	CHECK(heldSnapshot == -1);

	REQUIRE(mailbox.Adopt(received));
	CHECK(mailbox.ReadBuffer() == lastFrame);
	CHECK(std::ranges::equal(received, std::views::iota(1, lastFrame + 1)));
	CHECK_FALSE(mailbox.Adopt(received));

	mailbox.Reset();
	received.clear();
	CHECK_FALSE(mailbox.Adopt(received));
	CHECK(mailbox.ReadBuffer() == 0);
}

TEST_CASE("Snapshot mailbox delivers notifications while retaining the reader's snapshot")
{
	using Mailbox = SimRenderBridge::SnapshotMailbox<int, int>;
	Mailbox mailbox;
	Mailbox::EventQueue received;
	Mailbox::EventQueue pauseNotice{1};
	mailbox.ReadBuffer() = 10;
	mailbox.PublishEvents(pauseNotice);
	CHECK_FALSE(mailbox.Adopt(received));
	CHECK(mailbox.ReadBuffer() == 10);
	CHECK(received == Mailbox::EventQueue{1});

	Mailbox::EventQueue before{2};
	Mailbox::EventQueue at{3};
	Mailbox::EventQueue after{4};
	mailbox.PublishEvents(before);
	mailbox.WriteBuffer() = 11;
	mailbox.Publish(at);
	mailbox.PublishEvents(after);
	CHECK(mailbox.Adopt(received));
	CHECK(mailbox.ReadBuffer() == 11);
	CHECK(received.size() == 4);
	CHECK(std::ranges::equal(received, std::views::iota(1, 5)));
}
