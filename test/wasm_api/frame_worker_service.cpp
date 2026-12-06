#include <wasmtime.h>
#include <wasmtime.hh>

#include <array>
#include <cstdint>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

namespace {

constexpr std::size_t MaxMessages = 16'384;

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

struct Tick {
	int frame;
	std::vector<std::uint32_t> messages;
	bool stop;
};

// The coordinator owns admission and publication. Between them, one worker
// has exclusive use of the service's store and sees only the sealed packet.
class Service {
public:
	Service(wasmtime::Engine& engine, const wasmtime::Module& module)
		: store(engine)
		, instance(wasmtime::Instance::create(store, module, {}).unwrap())
		, memory(std::get<wasmtime::Memory>(instance.get(store, "memory").value()))
		, runFrame(std::get<wasmtime::Func>(instance.get(store, "run_frame").value())
			.typed<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int64_t>(store).unwrap())
	{}

	~Service()
	{
		Join();
	}

	bool Admit(int frame, std::span<const std::uint32_t> messages, bool stop)
	{
		if (closed || tick || frame != nextFrame || messages.size() > MaxMessages)
			return false;
		tick = Tick{frame, {messages.begin(), messages.end()}, stop};
		return true;
	}

	std::shared_future<std::uint64_t> Dispatch(std::launch policy, std::shared_future<std::uint64_t> finishAfter = {})
	{
		Require(tick.has_value() && !result.valid(), "dispatch requires one new sealed tick");
		result = std::async(policy, [this, finishAfter] {
			const auto output = Invoke(*tick);
			if (finishAfter.valid())
				finishAfter.wait();
			return output;
		}).share();
		return result;
	}

	void Join() const
	{
		if (result.valid())
			result.wait();
	}

	std::optional<std::uint64_t> Publish(int frame)
	{
		if (!tick || frame != tick->frame + 1)
			return std::nullopt;
		const auto output = result.get();
		closed = tick->stop;
		nextFrame = frame;
		result = {};
		tick.reset();
		return output;
	}

private:
	std::uint64_t Invoke(const Tick& input)
	{
		auto bytes = memory.data(store);
		for (std::size_t word = 0; word < input.messages.size(); ++word) {
			for (unsigned byte = 0; byte < 4; ++byte)
				bytes[4 * word + byte] = static_cast<std::uint8_t>(input.messages[word] >> (8 * byte));
		}
		return static_cast<std::uint64_t>(runFrame.call(store, {
			input.frame, static_cast<std::int32_t>(input.messages.size()), input.stop,
		}).unwrap());
	}

	wasmtime::Store store;
	wasmtime::Instance instance;
	wasmtime::Memory memory;
	wasmtime::TypedFunc<std::tuple<std::int32_t, std::int32_t, std::int32_t>, std::int64_t> runFrame;
	int nextFrame = 0;
	bool closed = false;
	std::optional<Tick> tick;
	std::shared_future<std::uint64_t> result;
};

enum class Schedule { SerialAB, SerialBA, ConcurrentBA };
using Publication = std::tuple<int, int, std::uint32_t, std::uint32_t>;

std::vector<Publication> Run(wasmtime::Engine& engine, const wasmtime::Module& module, Schedule schedule)
{
	Service a(engine, module);
	Service b(engine, module);
	const std::array<Service*, 2> services{&a, &b};
	const std::array<std::array<std::vector<std::uint32_t>, 2>, 4> transcript{{
		{{{7, 2}, {3}}}, {{{}, {5, 4}}}, {{{9}, {6}}}, {{{}, {1, 0}}},
	}};
	const std::array<int, 2> stopFrame{2, 3};
	std::vector<Publication> outputs;
	Require(!a.Admit(1, {}, false), "accepted a future tick");
	Require(!a.Admit(0, std::vector<std::uint32_t>(MaxMessages + 1), false), "accepted an oversized packet");

	for (int frame = 0; frame < 4; ++frame) {
		for (int id = 0; id < 2; ++id) {
			auto incoming = transcript[frame][id];
			const bool accepted = services[id]->Admit(frame, incoming, frame == stopFrame[id]);
			Require(accepted == (frame <= stopFrame[id]), "active and closed services admitted incorrectly");
			Require(!services[id]->Admit(frame, {}, false), "accepted a second submission for a tick");
			incoming.assign(incoming.size(), 999);
		}

		if (schedule == Schedule::SerialAB) {
			if (frame <= stopFrame[0])
				a.Dispatch(std::launch::deferred).wait();
			b.Dispatch(std::launch::deferred).wait();
		} else if (schedule == Schedule::SerialBA || frame % 2 == 1) {
			b.Dispatch(std::launch::deferred).wait();
			if (frame <= stopFrame[0])
				a.Dispatch(std::launch::deferred).wait();
		} else {
			const auto second = b.Dispatch(std::launch::async);
			a.Dispatch(std::launch::async, second);
		}

		for (auto* service : services)
			Require(!service->Publish(frame), "result exposed before its publication frame");

		// Begin frame F+1. Wait for the whole batch before exposing any result.
		for (auto* service : services)
			service->Join();
		for (int id = 0; id < 2; ++id) {
			const auto output = services[id]->Publish(frame + 1);
			Require(output.has_value() == (frame <= stopFrame[id]), "active service missed its publication");
			Require(!services[id]->Publish(frame + 1), "published a result twice");
			if (output)
				outputs.emplace_back(frame + 1, id, *output >> 32, *output & 0xffffffff);
		}
	}
	return outputs;
}

} // namespace

int main(int argc, char** argv)
try {
	Require(argc == 2, "provide the fixture .wat file");
	std::ifstream fixture(argv[1]);
	Require(fixture.good(), "cannot open fixture");
	const std::string source{std::istreambuf_iterator<char>(fixture), {}};
	wasmtime::Engine engine;
	const auto module = wasmtime::Module::compile(engine, source).unwrap();
	const std::vector<Publication> expected{
		{1, 0, 2, 233}, {1, 1, 1, 3}, {2, 0, 0, 233}, {2, 1, 2, 3436},
		{3, 0, 1, 7698}, {3, 1, 1, 113394}, {4, 1, 2, 123486099},
	};
	const auto serial = Run(engine, module, Schedule::SerialAB);
	Require(serial == expected, "serial results differed from the transcript oracle");
	Require(Run(engine, module, Schedule::SerialBA) == serial, "reversing serial execution changed results");
	Require(Run(engine, module, Schedule::ConcurrentBA) == serial, "concurrent completion order changed results");
	std::cout << "Wasmtime " WASMTIME_VERSION "\npublish_frame service messages state\n";
	for (const auto& [frame, service, count, state] : serial)
		std::cout << frame << ' ' << service << ' ' << count << ' ' << state << '\n';
	std::cout << "PASS: identical serial AB, serial BA and reverse-completing concurrent traces\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << "FAIL: " << error.what() << '\n';
	return 1;
}
