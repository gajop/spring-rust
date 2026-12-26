/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// A server's sockets and connections against peers that send what no honest one does.
// Everything here talks to 127.0.0.1 alone.

#include "Net/Protocol/BaseNetProtocol.h"
#include "System/GlobalConfig.h"
#include "System/Misc/SpringTime.h"
#include "System/Net/Socket.h"
#include "System/Net/UDPConnection.h"
#include "System/Net/UDPListener.h"

#include <catch_amalgamated.hpp>

using namespace netcode;
using asio::ip::udp;

namespace {
	constexpr int PORT = 11311;

	// the engine does this when it starts; connections tell their age by it
	const struct Clock {
		Clock() { spring_clock::PushTickRate(true); spring_time::setstarttime(spring_time::gettime(true)); }
		~Clock() { spring_clock::PopTickRate(); }
	} startedClock;

	udp::endpoint Loopback(int port) { return {asio::ip::make_address("127.0.0.1"), static_cast<unsigned short>(port)}; }

	ChunkPtr MakeChunk(int number, std::vector<std::uint8_t> data)
	{
		ChunkPtr chunk(new Chunk);
		chunk->chunkNumber = number;
		chunk->chunkSize = data.size();
		chunk->data = std::move(data);
		return chunk;
	}

	Packet MakePacket(int ack, std::vector<ChunkPtr> chunks)
	{
		Packet packet(ack, 0);
		packet.chunks = std::move(chunks);
		packet.checksum = packet.GetChecksum();
		return packet;
	}

	std::vector<std::uint8_t> Bytes(const CBaseNetProtocol::PacketType& packet) { return {packet->data, packet->data + packet->length}; }

	// A program that puts any datagram it likes on the wire.
	struct Peer {
		udp::socket socket{netservice, udp::endpoint(udp::v4(), 0)};

		void Send(const std::vector<std::uint8_t>& bytes) { socket.send_to(asio::buffer(bytes), Loopback(PORT)); }
		void Send(Packet packet)
		{
			std::vector<std::uint8_t> bytes;
			packet.Serialize(bytes);
			Send(bytes);
		}
		void Hello() { Send(MakePacket(-1, {MakeChunk(0, Bytes(CBaseNetProtocol::Get().SendKeyFrame(1)))})); }
	};

	struct Server {
		UDPListener listener{PORT, "127.0.0.1"};

		Server() { listener.SetAcceptingConnections(true); }

		template<typename Pred> bool UpdateUntil(Pred pred, int milliSecs = 2000)
		{
			const spring_time end = spring_gettime() + spring_msecs(milliSecs);
			while (spring_gettime() < end) {
				listener.Update();
				if (pred())
					return true;
				spring_msecs(1).sleep();
			}
			return false;
		}
		std::shared_ptr<UDPConnection> Accept()
		{
			REQUIRE(UpdateUntil([&] { return listener.HasIncomingConnections(); }));
			auto connection = listener.AcceptConnection();
			connection->Unmute();
			return connection;
		}
	};

	// One end alone; what it sends goes to a port of this machine that nobody reads.
	udp::socket& Sink()
	{
		static udp::socket sink(netservice, Loopback(0));
		static const bool nonBlocking = (sink.non_blocking(true), true);
		return (static_cast<void>(nonBlocking), sink);
	}

	std::shared_ptr<UDPConnection> LoneConnection()
	{
		udp::socket& sink = Sink();
		// what earlier tests left there
		std::vector<std::uint8_t> buffer;
		udp::endpoint from;
		for (std::size_t size = 0; ReceiveDatagram(sink, buffer, from, size); ) {}

		static auto socket = std::make_shared<udp::socket>(netservice, udp::endpoint(udp::v4(), 0));
		auto connection = std::make_shared<UDPConnection>(socket, sink.local_endpoint());
		connection->Unmute();
		connection->SendData(CBaseNetProtocol::Get().SendKeyFrame(0));
		connection->Flush(true);
		return connection;
	}

	// From a peer that has got the first chunk it was sent: one that acknowledges none starts anew.
	// Whether the connection asks its peer (the sink) for chunk 0, one that came too far ahead being the only sign of it.
	bool WaitForNaks(UDPConnection& connection)
	{
		std::vector<std::uint8_t> buffer;
		udp::endpoint from;
		std::size_t size = 0;
		for (int i = 0; i < 2000; ++i) {
			connection.Update();
			while (ReceiveDatagram(Sink(), buffer, from, size)) {
				if (size >= Packet::headerSize && static_cast<std::int8_t>(buffer[4]) != 0)
					return true;
			}
			spring_msecs(1).sleep();
		}
		return false;
	}

	void Receive(UDPConnection& connection, std::vector<ChunkPtr> chunks)
	{
		Packet packet = MakePacket(0, std::move(chunks));
		connection.ProcessRawPacket(packet);
	}
}

TEST_CASE("A server hears its clients behind empty, short and random datagrams")
{
	Server server;
	Peer noise;
	Peer honest;

	for (int i = 0; i < 50; ++i) {
		noise.Send(std::vector<std::uint8_t>{});
		noise.Send(std::vector<std::uint8_t>(i % 7, 0xFF));
		noise.Send(std::vector<std::uint8_t>(1400, i));
	}
	honest.Hello();

	const auto connection = server.Accept();
	REQUIRE(connection->HasIncomingData());
	CHECK(connection->GetData()->data[0] == NETMSG_KEYFRAME);
	CHECK_FALSE(server.listener.HasIncomingConnections());
}

TEST_CASE("Strangers in a flood wait in a line of limited length")
{
	Server server;
	std::vector<Peer> peers(UDPListener::MAX_WAITING + 40);

	for (Peer& peer: peers)
		peer.Hello();

	server.UpdateUntil([] { return false; }, 100);

	size_t numWaiting = 0;
	for (; server.listener.HasIncomingConnections(); ++numWaiting)
		server.listener.RejectConnection();
	CHECK(numWaiting == UDPListener::MAX_WAITING);

	// and once they are answered there is room again
	Peer late;
	late.Hello();
	CHECK(server.UpdateUntil([&] { return server.listener.HasIncomingConnections(); }));
}

TEST_CASE("Chunks far ahead are not kept, nor lost for an honest sender")
{
	const auto connection = LoneConnection();
	const auto frame = Bytes(CBaseNetProtocol::Get().SendKeyFrame(7));

	Receive(*connection, {MakeChunk(INT32_MAX, frame), MakeChunk(UDPConnection::MAX_CHUNKS_AHEAD + 100, frame), MakeChunk(-5, frame), MakeChunk(INT32_MIN, frame)});
	CHECK_FALSE(connection->HasIncomingData());
	connection->Unmute();
	connection->Update(); // asks for what is missing, without a list of two thousand million
	CHECK(WaitForNaks(*connection));
	Receive(*connection, {MakeChunk(1, frame)});
	CHECK_FALSE(connection->HasIncomingData());
	Receive(*connection, {MakeChunk(0, frame)});
	CHECK(connection->GetPacketQueueSize() == 2);
	// a chunk again changes nothing
	Receive(*connection, {MakeChunk(0, frame), MakeChunk(1, frame)});
	CHECK(connection->GetPacketQueueSize() == 2);
	CHECK(connection->GetFailure().empty());
}

TEST_CASE("A stream of garbage ends its connection")
{
	const auto connection = LoneConnection();

	for (int i = 0; i < 10; ++i)
		Receive(*connection, {MakeChunk(i, std::vector<std::uint8_t>(200, 0xFF))});

	CHECK_FALSE(connection->GetFailure().empty());
	CHECK(connection->CheckTimeout());
	CHECK_FALSE(connection->HasIncomingData());

	// nothing more is taken from it
	Receive(*connection, {MakeChunk(10, Bytes(CBaseNetProtocol::Get().SendKeyFrame(7)))});
	CHECK_FALSE(connection->HasIncomingData());
}

TEST_CASE("A corrupted or impossible packet costs only itself")
{
	const auto connection = LoneConnection();
	const auto frame = Bytes(CBaseNetProtocol::Get().SendKeyFrame(7));

	Packet corrupted = MakePacket(-1, {MakeChunk(0, frame)});
	corrupted.checksum ^= 1;
	connection->ProcessRawPacket(corrupted);
	CHECK_FALSE(connection->HasIncomingData());

	// acknowledges what was never sent
	Packet liar = MakePacket(1000, {MakeChunk(0, frame)});
	connection->ProcessRawPacket(liar);
	CHECK_FALSE(connection->HasIncomingData());
	liar = MakePacket(INT32_MIN, {MakeChunk(0, frame)});
	connection->ProcessRawPacket(liar);
	CHECK_FALSE(connection->HasIncomingData());

	Receive(*connection, {MakeChunk(0, frame)});
	CHECK(connection->HasIncomingData());
	CHECK(connection->GetFailure().empty());
}

TEST_CASE("Requests to send again are only followed for what was sent")
{
	const auto connection = LoneConnection();
	connection->Unmute();
	for (int i = 0; i < 20; ++i) {
		connection->SendData(CBaseNetProtocol::Get().SendKeyFrame(i));
		connection->Flush(true);
	}

	for (const std::vector<std::uint8_t>& naks: std::vector<std::vector<std::uint8_t>>{{5, 4, 3}, {0, 0, 0}, {255, 0, 255}, {200}, {}}) {
		for (const int count: {int(naks.size()), 127, -128, -1}) {
			for (const int ack: {-1, 3, 18, 19}) {
				Packet packet(ack, count);
				packet.naks = naks;
				packet.checksum = packet.GetChecksum();
				connection->ProcessRawPacket(packet);
				connection->Update();
			}
		}
	}
	CHECK(connection->GetFailure().empty());
}

TEST_CASE("A long message in one-byte chunks arrives whole and in good time")
{
	const auto connection = LoneConnection();
	const std::vector<std::uint8_t> message = Bytes(CBaseNetProtocol::Get().SendLuaMsg(0, 0, 0, std::vector<std::uint8_t>(60000, 0xAB)));
	const spring_time start = spring_gettime();

	for (size_t i = 0; i < message.size(); ) {
		std::vector<ChunkPtr> chunks;
		for (int n = 0; n < 1000 && i < message.size(); ++n, ++i)
			chunks.push_back(MakeChunk(i, {message[i]}));
		Receive(*connection, std::move(chunks));
	}

	REQUIRE(connection->GetPacketQueueSize() == 1);
	CHECK(Bytes(connection->GetData()) == message);
	CHECK((spring_gettime() - start).toMilliSecsf() < 5000.0f); // copied again for each chunk it takes far longer
}

TEST_CASE("A peer that never acknowledges holds only so much, and is gone after the timeout")
{
	const int timeout = std::exchange(globalConfig.networkTimeout, 1);
	const int bandwidth = std::exchange(globalConfig.linkOutgoingBandwidth, 0);
	const auto connection = LoneConnection();
	connection->Unmute();

	const auto big = CBaseNetProtocol::Get().SendLuaMsg(0, 0, 0, std::vector<std::uint8_t>(50000, 1));
	for (int i = 0; i < 200; ++i) {
		connection->SendData(big);
		connection->Flush(true);
	}

	// of the ten megabytes, only what may be underway went out (the messages wait as they are)
	CHECK(connection->GetSentChunks() <= UDPConnection::MAX_CHUNKS_UNDERWAY + 50000 / 254 + 2);

	const auto frame = Bytes(CBaseNetProtocol::Get().SendKeyFrame(7));
	const spring_time end = spring_gettime() + spring_msecs(3000);
	bool gone = false;
	for (int i = 0; !gone && spring_gettime() < end; ++i) {
		Receive(*connection, {MakeChunk(i, frame)}); // it still talks
		connection->Update();
		gone = connection->CheckTimeout();
		spring_msecs(20).sleep();
	}
	CHECK(gone);
	CHECK(connection->GetFailure().empty());

	globalConfig.networkTimeout = timeout;
	globalConfig.linkOutgoingBandwidth = bandwidth;
}

TEST_CASE("Two honest ends exchange long messages over a real socket")
{
	Server server;
	const int bandwidth = std::exchange(globalConfig.linkOutgoingBandwidth, 0);

	UDPConnection client(0, "127.0.0.1", PORT);
	client.Unmute();
	client.SendData(CBaseNetProtocol::Get().SendKeyFrame(1));
	client.Flush(true);
	const auto connection = server.Accept();
	connection->GetData();

	constexpr int COUNT = 40;
	for (int i = 0; i < COUNT; ++i)
		connection->SendData(CBaseNetProtocol::Get().SendLuaMsg(0, i, 0, std::vector<std::uint8_t>(5000, i)));

	int numReceived = 0;
	CHECK(server.UpdateUntil([&] {
		client.Update();
		while (const auto packet = client.GetData()) {
			CHECK(packet->length == 5007);
			CHECK(packet->data[4] == numReceived);
			++numReceived;
		}
		return numReceived == COUNT;
	}, 10000));
	CHECK(client.GetFailure().empty());
	CHECK(connection->GetFailure().empty());

	globalConfig.linkOutgoingBandwidth = bandwidth;
}

TEST_CASE("A connection attempt of several chunks gets through though its first datagram is lost")
{
	Server server;

	// a relay that loses the first datagram
	udp::socket relay(netservice, Loopback(0));
	relay.non_blocking(true);
	udp::socket onward(netservice, Loopback(0));
	UDPConnection client(0, "127.0.0.1", relay.local_endpoint().port());
	client.Unmute();
	client.SendData(CBaseNetProtocol::Get().SendAttemptConnect("Ann", std::string(32, 'p'), "1", "Linux", std::string(300, 's'), 0));
	client.Flush(true);

	std::vector<std::uint8_t> buffer;
	udp::endpoint from;
	std::size_t size = 0;
	int numHeard = 0;
	CHECK(server.UpdateUntil([&] {
		client.Update();
		while (ReceiveDatagram(relay, buffer, from, size)) {
			if (++numHeard > 1)
				onward.send_to(asio::buffer(buffer.data(), size), Loopback(PORT));
		}
		return server.listener.HasIncomingConnections();
	}, 5000));

	const auto connection = server.Accept();
	const auto attempt = connection->GetData();
	REQUIRE(attempt != nullptr);
	CHECK(attempt->data[0] == NETMSG_ATTEMPTCONNECT);
}
