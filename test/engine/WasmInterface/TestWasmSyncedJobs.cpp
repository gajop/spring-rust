/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <future>
#include <iostream>
#include <mutex>
#include <chrono>
#include <cstdlib>
#include <cfenv>
#if defined(__SSE__) || defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace {
// The C library's rounding modes, taken before the engine headers: on ARM64 streflop's
// FPUSettings.h replaces the FE_ macros with names in its own namespace.
constexpr int ROUND_NEAREST = FE_TONEAREST;
constexpr int ROUND_UP = FE_UPWARD;
constexpr int ROUND_DOWN = FE_DOWNWARD;
constexpr int ROUND_ZERO = FE_TOWARDZERO;
} // namespace
#include <filesystem>
#include <fstream>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "WasmInterface/jobs/WasmJobProgram.h"
#include "WasmInterface/jobs/WasmSyncedJobs.h"
#include "WasmInterface/jobs/WasmJobThreads.h"
#include "WasmCoreAbi.h"
#include "WasmCoreState.h"
#include "WasmRuntime.h"
#include "System/Misc/SpringTime.h"
#include "System/Threading/ThreadPool.h"

#if defined(RECOIL_WASM_TSAN_TEST) && defined(RECOIL_WASMTIME_AVAILABLE)
// Test-link interception keeps the production runtime/settings untouched.
// Rust's uninstrumented Rayon ownership transfers obscure native queue races
// from TSan. Synchronous compilation avoids those transfers. A lifecycle lock
// makes the uninstrumented VM allocator's reuse of unmapped addresses visible
// to TSan; guest execution, native queues/results, limits and fuel are unchanged.
// This does not instrument the Rust library or JIT-generated guest instructions.
static std::mutex tsanVmLifecycle;
extern "C" wasm_engine_t* __real_wasm_engine_new_with_config(wasm_config_t*);
extern "C" wasm_engine_t* __wrap_wasm_engine_new_with_config(wasm_config_t* config)
{
	wasmtime_config_parallel_compilation_set(config, false);
	return __real_wasm_engine_new_with_config(config);
}
extern "C" wasmtime_error_t* __real_wasmtime_linker_instantiate(const wasmtime_linker_t*,
	wasmtime_context_t*, const wasmtime_module_t*, wasmtime_instance_t*, wasm_trap_t**);
extern "C" wasmtime_error_t* __wrap_wasmtime_linker_instantiate(const wasmtime_linker_t* linker,
	wasmtime_context_t* context, const wasmtime_module_t* module, wasmtime_instance_t* instance, wasm_trap_t** trap)
{
	std::lock_guard lock(tsanVmLifecycle);
	return __real_wasmtime_linker_instantiate(linker, context, module, instance, trap);
}
extern "C" void __real_wasmtime_store_delete(wasmtime_store_t*);
extern "C" void __wrap_wasmtime_store_delete(wasmtime_store_t* store)
{
	std::lock_guard lock(tsanVmLifecycle);
	__real_wasmtime_store_delete(store);
}
#endif

#if !defined(RECOIL_WASM_TSAN_TEST) && !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_THREAD__)
// The n-th allocation on the arming thread fails, so a test can fail each allocation of a call in
// turn. The sanitizers have allocators of their own.
#define FAILING_ALLOCATIONS 1
namespace {
thread_local int allocationsUntilFailure = 0;
}
void* operator new(std::size_t size)
{
	if (allocationsUntilFailure > 0 && --allocationsUntilFailure == 0)
		throw std::bad_alloc();
	if (void* memory = std::malloc(size == 0 ? 1 : size))
		return memory;
	throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }
#endif

namespace {
InitSpringTime springTime;
struct Cores { Cores() { Threading::DetectCores(); } } cores;

// The fixture has SIMD functions, which a runtime validates only when a game opts in.
WasmRuntimeConfig FixtureConfig()
{
	WasmRuntimeConfig config;
	config.allowSimd = true;
	return config;
}

std::vector<std::uint8_t> ReadFixture()
{
	const char* fixture = std::getenv("WASM_JOB_FIXTURE");
	std::ifstream stream(fixture ? fixture : WASM_JOB_FIXTURE, std::ios::binary);
	REQUIRE(stream.good());
	const std::string wat((std::istreambuf_iterator<char>(stream)), {});
	wasm_byte_vec_t bytes;
	auto* error = wasmtime_wat2wasm(wat.data(), wat.size(), &bytes);
	REQUIRE(error == nullptr);
	std::vector<std::uint8_t> result(bytes.data, bytes.data + bytes.size);
	wasm_byte_vec_delete(&bytes);
	return result;
}

std::vector<std::uint8_t> Input(std::uint32_t seed, std::uint32_t work, std::size_t bytes = 16)
{
	std::vector<std::uint8_t> input(bytes, 99);
	for (int i = 0; i < 4; ++i) {
		input[i] = seed >> (8 * i);
		input[4 + i] = work >> (8 * i);
	}
	return input;
}

std::uint32_t Word(const std::vector<std::uint8_t>& bytes, std::size_t offset)
{
	return std::uint32_t(bytes[offset]) | (std::uint32_t(bytes[offset + 1]) << 8) |
		(std::uint32_t(bytes[offset + 2]) << 16) | (std::uint32_t(bytes[offset + 3]) << 24);
}

std::uint32_t Work(std::uint32_t seed, std::uint32_t count)
{
	while (count--) seed = seed * 1664525u + 1013904223u;
	return seed;
}

std::shared_ptr<WasmJobProgram> Program(WasmRuntime& runtime)
{
	std::string error;
	auto program = WasmJobProgram::Compile(runtime, ReadFixture(), error);
	INFO(error);
	REQUIRE(program);
	return program;
}

// The fixture as a module of its own: a custom section named `name` changes only its identity.
std::vector<std::uint8_t> FixtureNamed(char name)
{
	auto bytes = ReadFixture();
	bytes.insert(bytes.end(), {0, 2, 1, static_cast<std::uint8_t>(name)});
	return bytes;
}

struct StopThreads {
	bool priorMtSection = ThreadPool::IsInMultiThreadedSection();
	~StopThreads() {
		ThreadPool::SetInMultiThreadedSection(priorMtSection);
		// as SpringApp: the job threads stop once the queues have drained, then the pool changes
		WasmJobThreads::Stop();
		ThreadPool::SetThreadCount(1);
	}
};

// Holds every job thread inside a call of its own, so what is published to them stays queued.
struct HoldJobThreads {
	std::atomic<int> holding{0};
	std::atomic<bool> release{false};
	std::shared_ptr<WasmJobThreads::Group> group;
	explicit HoldJobThreads(int threads)
	{
		group = WasmJobThreads::Start(threads, [this](int) {
			holding.fetch_add(1);
			holding.notify_all();
			release.wait(false);
		});
		for (int held; (held = holding.load()) < threads;)
			holding.wait(held);
	}
	~HoldJobThreads()
	{
		release.store(true);
		release.notify_all();
		group->Wait();
	}
};
}

TEST_CASE("Wasm job allocation modes can change between submissions")
{
	StopThreads stop;
	ThreadPool::SetThreadCount(1);
	auto config = FixtureConfig();
	config.instructionFuel = 1000;
	std::shared_ptr<WasmJobProgram> program;
	{
		WasmRuntime runtime(config);
		program = Program(runtime);
	}

	const auto input = Input(7, 28);
	const auto run = [&](WasmJobInstanceMode mode, unsigned expectedCount) {
		const auto result = program->Run("warm-or-trap", input, nullptr, 16, mode);
		REQUIRE(result.status == WasmJobStatus::Ok);
		REQUIRE(result.bytes.size() == 16);
		CHECK(Word(result.bytes, 0) == Work(7, 28));
		CHECK(Word(result.bytes, 4) == expectedCount);
		CHECK(Word(result.bytes, 12) == expectedCount);
	};
	run(WasmJobInstanceMode::Reuse, 1);
	run(WasmJobInstanceMode::Pooled, 1);
	run(WasmJobInstanceMode::Fresh, 1);
	run(WasmJobInstanceMode::Pooled, 1);
	// Repeated calls exhaust a 1000-instruction budget unless fuel is reset.
	for (unsigned count = 2; count <= 6; ++count)
		run(WasmJobInstanceMode::Reuse, count);

	const auto trapped = program->Run("warm-or-trap", Input(0xffffffffu, 0),
		nullptr, 16, WasmJobInstanceMode::Reuse);
	CHECK(trapped.status == WasmJobStatus::Trapped);
	run(WasmJobInstanceMode::Reuse, 1);
}

TEST_CASE("Multi-frame synced jobs deliver at fixed frame + delayTicks without blocking earlier frames")
{
	StopThreads stop;
	std::shared_ptr<WasmJobProgram> program;
	{
		WasmRuntime runtime(FixtureConfig());
		program = Program(runtime);
	}
	int owner = 0;
	for (int threads: {1, 4}) {
		ThreadPool::SetThreadCount(threads);
		WasmSyncedJobs queue;
		queue.BeginFrame(0);
		// Invalid delays rejected deterministically.
		CHECK(queue.Submit(&owner, program, "work", Input(1, 5), WasmJobInstanceMode::Fresh, 0) == 0);
		CHECK(queue.Submit(&owner, program, "work", Input(1, 5), WasmJobInstanceMode::Fresh, WasmSyncedJobs::MAX_DELAY_TICKS + 1) == 0);

		// Frame 0: submit delay=5 (id 1), delay=1 (id 2), delay=3 (id 3).
		const auto id5 = queue.Submit(&owner, program, "work", Input(50, 200), WasmJobInstanceMode::Reuse, 5);
		const auto id1 = queue.Submit(&owner, program, "work", Input(10, 20), WasmJobInstanceMode::Pooled, 1);
		const auto id3 = queue.Submit(&owner, program, "work", Input(30, 60), WasmJobInstanceMode::Fresh, 3);
		REQUIRE(id5 == 1);
		REQUIRE(id1 == 2);
		REQUIRE(id3 == 3);
		queue.EndFrame();

		// Frame 1: only delay=1 (id 2) arrives; submit delay=2 (id 4) also due at frame 3.
		auto d1 = queue.BeginFrame(1);
		REQUIRE(d1.size() == 1);
		CHECK(d1[0].id == id1);
		CHECK(d1[0].submittedFrame == 0);
		CHECK(Word(d1[0].result.bytes, 0) == Work(10, 20));
		const auto id1_to_3 = queue.Submit(&owner, program, "work", Input(31, 40), WasmJobInstanceMode::Reuse, 2);
		REQUIRE(id1_to_3 == 4);
		queue.EndFrame();

		// Frame 2: nothing due; frame 0's delay=5 is still in flight.
		CHECK(queue.BeginFrame(2).empty());
		queue.EndFrame();

		// Frame 3: both frame-0 delay=3 (id 3) and frame-1 delay=2 (id 4) arrive in global id order.
		auto d3 = queue.BeginFrame(3);
		REQUIRE(d3.size() == 2);
		CHECK(d3[0].id == id3);
		CHECK(d3[0].submittedFrame == 0);
		CHECK(Word(d3[0].result.bytes, 0) == Work(30, 60));
		CHECK(d3[1].id == id1_to_3);
		CHECK(d3[1].submittedFrame == 1);
		CHECK(Word(d3[1].result.bytes, 0) == Work(31, 40));
		queue.EndFrame();

		// Frame 4: empty.
		CHECK(queue.BeginFrame(4).empty());
		queue.EndFrame();

		// Frame 5: frame-0 delay=5 (id 1) arrives.
		auto d5 = queue.BeginFrame(5);
		REQUIRE(d5.size() == 1);
		CHECK(d5[0].id == id5);
		CHECK(d5[0].submittedFrame == 0);
		CHECK(Word(d5[0].result.bytes, 0) == Work(50, 200));

		// CancelOwner drains in-flight multi-frame batches cleanly.
		REQUIRE(queue.Submit(&owner, program, "work", Input(99, 10), WasmJobInstanceMode::Reuse, 5) != 0);
		queue.EndFrame();
		queue.CancelOwner(&owner);
		for (int f = 6; f <= 10; ++f) {
			CHECK(queue.BeginFrame(f).empty());
			queue.EndFrame();
		}
	}

	// Local Update queues only allow delayTicks == 1.
	WasmSyncedJobs local(WasmSyncedJobs::Mode::Update);
	CHECK(local.Submit(&owner, program, "echo", Input(1, 0), WasmJobInstanceMode::Fresh, 2) == 0);
	CHECK(local.Submit(&owner, program, "echo", Input(1, 0), WasmJobInstanceMode::Fresh, 1) == 1);
}

TEST_CASE("Synchronous Wasm batches join ordered fresh jobs without consuming deferred delivery")
{
	StopThreads stop;
	std::shared_ptr<WasmJobProgram> program;
	{
		WasmRuntimeConfig config = FixtureConfig();
		config.instructionFuel = 100000000;
		WasmRuntime runtime(config);
		program = Program(runtime);
	} // source runtime can unload: the batch retains compiled code/engine
	int owner = 0;
	std::vector<std::vector<std::uint8_t>> expected;
	for (int threads: {1, 2, 4, 8}) {
		ThreadPool::SetThreadCount(threads);
		WasmSyncedJobs queue;
		std::vector<WasmJobResult> results;
		std::vector<WasmJobBatchInput> inputs;
		for (int i = 0; i < 24; ++i)
			inputs.push_back({Input(i, i == 0 ? 1000000 : 100 + i), 12});
		CHECK(queue.RunBatch(&owner, program, "work", inputs, results) == WasmSyncedJobs::BatchStatus::InvalidState);
		queue.BeginFrame(0);
		REQUIRE(queue.Submit(&owner, program, "work", Input(99, 20)) == 1);
		REQUIRE(queue.RunBatch(&owner, program, "work", inputs, results) == WasmSyncedJobs::BatchStatus::Ok);
		REQUIRE(results.size() == inputs.size());
		CHECK(queue.Accepting());
		for (int i = 0; i < results.size(); ++i) {
			REQUIRE(results[i].status == WasmJobStatus::Ok);
			REQUIRE(results[i].bytes.size() == 12);
			CHECK(Word(results[i].bytes, 0) == Work(i, i == 0 ? 1000000 : 100 + i));
			CHECK(Word(results[i].bytes, 4) == 1);
			if (threads == 1) expected.push_back(results[i].bytes);
			CHECK(results[i].bytes == expected[i]);
		}
		// Synchronous work neither allocates deferred IDs nor delivers callbacks.
		CHECK(queue.Submit(&owner, program, "work", Input(100, 20)) == 2);
		queue.EndFrame();
		auto deferred = queue.BeginFrame(1);
		REQUIRE(deferred.size() == 2);
		CHECK(deferred[0].id == 1);
		CHECK(deferred[1].id == 2);
		CHECK(Word(deferred[0].result.bytes, 0) == Work(99, 20));
		// Caller deletion after the barrier needs no retained input/result state.
		queue.CancelOwner(&owner);
		queue.EndFrame();
		CHECK(queue.BeginFrame(2).empty());
	}
}

TEST_CASE("Synchronous Wasm admission preflights every member and shares deterministic window quotas")
{
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	int owner = 0;
	WasmSyncedJobs queue;
	queue.BeginFrame(0);
	std::vector<WasmJobResult> results;
	const std::vector<WasmJobBatchInput> one{{Input(2, 0), 12}};
	const auto initial = queue.StateHash(&owner);
	CHECK(queue.RunBatch(nullptr, program, "work", one, results) == WasmSyncedJobs::BatchStatus::InvalidArgument);
	CHECK(queue.RunBatch(&owner, program, "work", {}, results) == WasmSyncedJobs::BatchStatus::InvalidArgument);
	auto malformed = one;
	malformed.push_back({{}, WasmJobBatch::MAX_BYTES + 1});
	CHECK(queue.RunBatch(&owner, program, "work", malformed, results) == WasmSyncedJobs::BatchStatus::InvalidArgument);
	CHECK(results.empty());
	CHECK(queue.StateHash(&owner) == initial);
	for (int i = 0; i < 255; ++i) REQUIRE(queue.Submit(&owner, program, "work", Input(i, 0)) != 0);
	const auto before = queue.StateHash(&owner);
	CHECK(queue.RunBatch(&owner, program, "work", {one[0], one[0]}, results) == WasmSyncedJobs::BatchStatus::BufferOverflow);
	CHECK(queue.StateHash(&owner) == before);
	REQUIRE(queue.RunBatch(&owner, program, "work", one, results) == WasmSyncedJobs::BatchStatus::Ok);
	CHECK(queue.Submit(&owner, program, "work", Input(0, 0)) == 0);
	CHECK(queue.RunBatch(&owner, program, "work", one, results) == WasmSyncedJobs::BatchStatus::BufferOverflow);
	queue.Reset();
	queue.BeginFrame(0);
	const auto large = Input(0, 0, WasmSyncedJobs::MAX_INPUT_BYTES);
	for (int i = 0; i < 15; ++i) REQUIRE(queue.Submit(&owner, program, "work", large) != 0);
	REQUIRE(queue.RunBatch(&owner, program, "echo", {{large, 0}}, results) == WasmSyncedJobs::BatchStatus::Ok);
	CHECK(results[0].status == WasmJobStatus::InputTooLarge); // fixture scratch is 64 KiB
	CHECK(queue.Submit(&owner, program, "work", Input(0, 0)) == 0);
	queue.Reset();
	queue.BeginFrame(0);
	std::vector<WasmJobBatchInput> outputQuota(16, {{}, WasmJobBatch::MAX_BYTES});
	REQUIRE(queue.RunBatch(&owner, program, "echo", outputQuota, results) == WasmSyncedJobs::BatchStatus::Ok);
	CHECK(queue.RunBatch(&owner, program, "echo", {{{}, 1}}, results) == WasmSyncedJobs::BatchStatus::BufferOverflow);
	queue.EndFrame();
	queue.BeginFrame(1);
	CHECK(queue.RunBatch(&owner, program, "work", one, results) == WasmSyncedJobs::BatchStatus::Ok);
}

TEST_CASE("Synchronous Wasm guest failures remain per-job results and output reservations precede copying")
{
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	WasmSyncedJobs queue;
	int owner = 0;
	queue.BeginFrame(0);
	std::vector<WasmJobResult> results;
	for (const auto& [name, status]: std::vector<std::pair<std::string, WasmJobStatus>>{
		{"trap", WasmJobStatus::Trapped}, {"host-call", WasmJobStatus::Trapped},
		{"missing", WasmJobStatus::InvalidExport}, {"bad-output", WasmJobStatus::InvalidOutput}}) {
		REQUIRE(queue.RunBatch(&owner, program, name, {{Input(1, 2), 12}, {Input(2, 3), 12}}, results) == WasmSyncedJobs::BatchStatus::Ok);
		REQUIRE(results.size() == 2);
		for (const auto& result: results) {
			CHECK(result.status == status);
			CHECK(result.bytes.empty());
		}
		CHECK(queue.Accepting()); // failures do not leave the running-batch flag set
	}
	REQUIRE(queue.RunBatch(&owner, program, "work", {{Input(1, 2), 11}, {Input(2, 3), 12}}, results) == WasmSyncedJobs::BatchStatus::Ok);
	CHECK(results[0].status == WasmJobStatus::InvalidOutput);
	CHECK(results[0].bytes.empty());
	CHECK(results[1].status == WasmJobStatus::Ok);
	CHECK(Word(results[1].bytes, 0) == Work(2, 3));
}

TEST_CASE("Buffered batch results stay inside each job's reserved range")
{
	StopThreads stop;
	ThreadPool::SetThreadCount(4);
	WasmRuntime runtime(FixtureConfig());
	const auto program = Program(runtime);
	WasmSyncedJobs queue;
	int owner = 0;
	queue.BeginFrame(0);
	const std::vector<WasmJobBatchInput> jobs{
		{{7, 8}, 5}, {{10, 11, 12}, 2}, {{}, 0}, {{41, 42}, 8},
	};
	std::array<std::uint8_t, 15> output;
	output.fill(99);
	std::vector<WasmJobResult> results;
	const auto mode = WasmJobInstanceMode::Reuse;
	CHECK(queue.RunBatch(&owner, program, "echo", jobs, results, mode,
		std::span{output}.first(14)) == WasmSyncedJobs::BatchStatus::InvalidArgument);
	CHECK(std::ranges::all_of(output, [](auto byte) { return byte == 99; }));
	REQUIRE(queue.RunBatch(&owner, program, "echo", jobs, results, mode, output) ==
		WasmSyncedJobs::BatchStatus::Ok);
	REQUIRE(results.size() == 4);
	CHECK(results[0].status == WasmJobStatus::Ok);
	CHECK(results[0].outputBytes == 2);
	CHECK(results[1].status == WasmJobStatus::InvalidOutput);
	CHECK(results[1].outputBytes == 0);
	CHECK(results[2].status == WasmJobStatus::Ok);
	CHECK(results[2].outputBytes == 0);
	CHECK(results[3].status == WasmJobStatus::Ok);
	CHECK(results[3].outputBytes == 2);
	CHECK(std::ranges::all_of(results, [](const auto& result) { return result.bytes.empty(); }));
	const std::array<std::uint8_t, 15> expected{7, 8, 99, 99, 99, 99, 99, 41, 42, 99, 99, 99, 99, 99, 99};
	CHECK(output == expected);
	queue.EndFrame();
}

TEST_CASE("Local synchronous Wasm quotas follow the Update window including between-callback submissions")
{
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	WasmSyncedJobs queue(WasmSyncedJobs::Mode::Update);
	int owner = 0;
	std::vector<WasmJobResult> results;
	const std::vector<WasmJobBatchInput> one{{{}, 0}};
	REQUIRE(queue.RunBatch(&owner, program, "echo", one, results) == WasmSyncedJobs::BatchStatus::Ok);
	queue.EndUpdate();
	std::vector<WasmJobBatchInput> full(WasmSyncedJobs::MAX_JOBS_PER_FRAME, {{}, 0});
	REQUIRE(queue.RunBatch(&owner, program, "echo", full, results) == WasmSyncedJobs::BatchStatus::Ok);
	CHECK(queue.BeginUpdate().empty());
	// Beginning Update does not reset work admitted since the prior EndUpdate.
	CHECK(queue.RunBatch(&owner, program, "echo", one, results) == WasmSyncedJobs::BatchStatus::BufferOverflow);
	queue.EndUpdate();
	REQUIRE(queue.RunBatch(&owner, program, "echo", one, results) == WasmSyncedJobs::BatchStatus::Ok);
	queue.Reset();
	CHECK(queue.Accepting());
}

TEST_CASE("Synchronous Wasm batch envelopes reject malformed descriptors before owning inputs")
{
	std::vector<std::uint8_t> wire;
	for (auto word: {1u, 2u, 2u, 3u}) WasmJobBatch::WriteWord(wire, word);
	wire.insert(wire.end(), {7, 8});
	WasmJobBatch::WriteWord(wire, 0);
	WasmJobBatch::WriteWord(wire, 0);
	std::vector<WasmJobBatchInput> inputs;
	std::size_t capacity = 0;
	REQUIRE(WasmJobBatch::Decode(wire, inputs, capacity));
	REQUIRE(inputs.size() == 2);
	CHECK(inputs[0].bytes == std::vector<std::uint8_t>{7, 8});
	CHECK(inputs[0].maxOutputBytes == 3);
	CHECK(capacity == 27);
	for (std::size_t len = 0; len < wire.size(); ++len) {
		capacity = 123;
		CHECK_FALSE(WasmJobBatch::Decode(std::span(wire).first(len), inputs, capacity));
		CHECK(inputs.size() == 2);
		CHECK(capacity == 123);
	}
	for (const auto& [offset, value]: std::vector<std::pair<int, std::uint32_t>>{{0,2}, {4,0}, {4,257}, {8,0xffffffff}, {12,0xffffffff}, {18,1}}) {
		INFO("offset=" << offset << " value=" << value);
		auto changed = wire;
		for (int i = 0; i < 4; ++i) changed[offset+i] = value >> (8*i);
		CHECK_FALSE(WasmJobBatch::Decode(changed, inputs, capacity));
	}
	wire.push_back(0);
	CHECK_FALSE(WasmJobBatch::Decode(wire, inputs, capacity));
	CHECK(inputs[0].bytes == std::vector<std::uint8_t>{7, 8}); // immutable copy
	const auto resultWire = WasmJobBatch::Encode(std::vector<WasmJobResult>{{WasmJobStatus::Ok, {10,11}, {}}, {WasmJobStatus::Trapped, {}, {}}});
	CHECK(resultWire == std::vector<std::uint8_t>{1,0,0,0, 2,0,0,0, 0,0,0,0, 2,0,0,0, 10,11, 2,0,0,0, 0,0,0,0});
}

TEST_CASE("Synchronous Wasm calls restore MT nesting and host failures survive the C ABI trap boundary")
{
	StopThreads stop;
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	int owner = 0;
	WasmSyncedJobs queue;
	queue.BeginFrame(0);
	std::vector<WasmJobResult> results;
	for (int threads: {1, 4}) {
		ThreadPool::SetThreadCount(threads);
		for (bool prior: {false, true}) {
			ThreadPool::SetInMultiThreadedSection(prior);
			REQUIRE(queue.RunBatch(&owner, program, "work", {{Input(1, 2), 12}}, results) == WasmSyncedJobs::BatchStatus::Ok);
			CHECK(bool(ThreadPool::IsInMultiThreadedSection()) == prior);
			REQUIRE(queue.RunBatch(&owner, program, "host-call", {{Input(1, 2), 12}}, results) == WasmSyncedJobs::BatchStatus::Ok);
			CHECK(results[0].status == WasmJobStatus::Trapped);
			CHECK(bool(ThreadPool::IsInMultiThreadedSection()) == prior);
		}
	}
	ThreadPool::SetInMultiThreadedSection(false);
	// Model a host allocation/runtime exception caught by an import callback.
	// It must not become a successful simulation frame with a missing module.
	queue.FailBatch(std::make_exception_ptr(std::runtime_error("test host failure")));
	CHECK_FALSE(queue.Accepting());
	CHECK(queue.Submit(&owner, program, "work", Input(1, 2)) == 0);
	CHECK_THROWS_WITH(queue.EndFrame(), "test host failure");
	CHECK_THROWS_WITH(queue.BeginFrame(1), "test host failure");
	queue.CancelOwner(&owner);
	CHECK_THROWS_WITH(queue.EndFrame(), "test host failure");
	queue.Reset();
	queue.BeginFrame(0);
	CHECK(queue.RunBatch(&owner, program, "work", {{Input(1, 2), 12}}, results) == WasmSyncedJobs::BatchStatus::Ok);
}

TEST_CASE("Wasm jobs have fresh memory/globals, fixed limits and no engine imports")
{
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 100000;
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	for (int i = 0; i < 2; ++i) {
		auto result = program->Run("work", Input(12, 100));
		REQUIRE(result.status == WasmJobStatus::Ok);
		REQUIRE(result.bytes.size() == 12);
		CHECK(Word(result.bytes, 0) == Work(12, 100));
		CHECK(Word(result.bytes, 4) == 1); // no globals carried between jobs
		CHECK(Word(result.bytes, 8) == 99);
	}
	const auto floats = program->Run("float-work", std::vector<std::uint8_t>{0,0,0,0,0,0,128,63});
	REQUIRE(floats.status == WasmJobStatus::Ok);
	CHECK(Word(floats.bytes, 0) == 0x7fc00000u); // canonical NaN, inherited runtime settings
	CHECK(Word(floats.bytes, 4) == 0x3faccccdu); // (1 * 1.25) + 0.1 in f32
	CHECK(program->Run("missing", Input(0, 0)).status == WasmJobStatus::InvalidExport);
	CHECK(program->Run("SPRING_ENV_MASK", Input(0, 0)).status == WasmJobStatus::InvalidExport);
	CHECK(program->Run("trap", Input(0, 0)).status == WasmJobStatus::Trapped);
	CHECK(program->Run("host-call", Input(0, 0)).status == WasmJobStatus::Trapped);
	CHECK(program->Run("bad-output", Input(0, 0)).status == WasmJobStatus::InvalidOutput);
	CHECK(program->Run("work", Input(0, 0, 65537)).status == WasmJobStatus::InputTooLarge);
	auto growth = program->Run("grow", Input(0, 0));
	REQUIRE(growth.status == WasmJobStatus::Ok);
	CHECK(Word(growth.bytes, 0) == 0xffffffffu);
}

TEST_CASE("Accepted Wasm job programs own their runtime engine after the source runtime is unloaded")
{
	std::shared_ptr<WasmJobProgram> program;
	{
		WasmRuntime runtime(FixtureConfig());
		program = Program(runtime);
	}
	const auto result = program->Run("work", Input(9, 10));
	REQUIRE(result.status == WasmJobStatus::Ok);
	CHECK(Word(result.bytes, 0) == Work(9, 10));
}

TEST_CASE("Wasm jobs have the configured deterministic fuel budget on every invocation")
{
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 1000;
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	for (int i = 0; i < 2; ++i) {
		CHECK(program->Run("loop", Input(0, 0)).status == WasmJobStatus::Trapped);
		CHECK(program->Run("work", Input(17, 5)).status == WasmJobStatus::Ok);
		CHECK(program->Run("work", Input(17, 100000)).status == WasmJobStatus::Trapped);
	}
}

TEST_CASE("Wasm job checksums retain the entire copied input without rescanning payloads")
{
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	int owner = 0;
	WasmSyncedJobs first, identical, different;
	first.BeginFrame(0);
	identical.BeginFrame(0);
	different.BeginFrame(0);
	std::vector<std::uint8_t> input(WasmSyncedJobs::MAX_INPUT_BYTES, 0);
	REQUIRE(first.Submit(&owner, program, "work", input) == 1);
	REQUIRE(identical.Submit(&owner, program, "work", input) == 1);
	const auto hash = first.StateHash(&owner);
	CHECK(identical.StateHash(&owner) == hash);
	input.back() = 1;
	REQUIRE(different.Submit(&owner, program, "work", input) == 1);
	CHECK(different.StateHash(&owner) != hash);
	CHECK(first.StateHash(&owner) == hash); // caller mutation cannot alter the digest
}

TEST_CASE("Wasm jobs merge globally in submission order at the next frame across thread counts")
{
	StopThreads stop;
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 100000000;
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	std::vector<std::vector<std::uint8_t>> expected;
	std::uint64_t expectedHash = 0;
	int owners[2]{};
	for (const int threads: {1, 2, 4}) {
		ThreadPool::SetThreadCount(threads);
		WasmSyncedJobs queue;
		CHECK(queue.Submit(owners, program, "work", Input(0, 0)) == 0);
		REQUIRE(queue.BeginFrame(0).empty());
		for (int i = 0; i < 24; ++i) {
			auto input = Input(i, i == 0 ? 1000000 : 100 + i);
			REQUIRE(queue.Submit(&owners[i % 2], program, "work", input) == i + 1);
			input[0] = 200; // the queue must own the input snapshot
		}
		const auto hash = queue.StateHash(&owners[0]);
		queue.EndFrame();
		CHECK(queue.StateHash(&owners[0]) == hash); // readiness is absent from state
		CHECK(queue.Submit(owners, program, "work", Input(0, 0)) == 0);
		if (threads == 1) expectedHash = hash;
		CHECK(hash == expectedHash);
		auto results = queue.BeginFrame(1);
		REQUIRE(results.size() == 24);
		for (int i = 0; i < 24; ++i) {
			CHECK(results[i].id == i + 1);
			CHECK(results[i].submittedFrame == 0);
			CHECK(results[i].owner == &owners[i % 2]);
			REQUIRE(results[i].result.status == WasmJobStatus::Ok);
			CHECK(Word(results[i].result.bytes, 0) == Work(i, i == 0 ? 1000000 : 100 + i));
			if (threads == 1) expected.push_back(results[i].result.bytes);
			CHECK(results[i].result.bytes == expected[i]);
		}
		queue.EndFrame();
		CHECK(queue.BeginFrame(2).empty());
	}
}

TEST_CASE("Flushed Wasm jobs start early but deliver and hash as one next-frame batch")
{
	StopThreads stop;
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 100000000;
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	int owner = 0;
	std::vector<std::vector<std::uint8_t>> expected;
	std::uint64_t expectedHash = 0;
	for (const int threads: {1, 4}) {
		for (const int flushes: {0, 1, 3}) {
			ThreadPool::SetThreadCount(threads);
			WasmSyncedJobs queue;
			REQUIRE(queue.BeginFrame(0).empty());
			for (int i = 0; i < 12; ++i) {
				REQUIRE(queue.Submit(&owner, program, "work", Input(i, 1000 + i)) == i + 1);
				if (flushes != 0 && i % (12 / flushes) == 12 / flushes - 1)
					queue.Flush();
			}
			queue.EndFrame();
			queue.Flush(); // a closed window has nothing to seal and stays closed
			CHECK(queue.Submit(&owner, program, "work", Input(0, 0)) == 0);
			const auto hash = queue.StateHash(&owner);
			if (expected.empty()) expectedHash = hash;
			CHECK(hash == expectedHash);
			auto results = queue.BeginFrame(1);
			REQUIRE(results.size() == 12);
			for (int i = 0; i < 12; ++i) {
				CHECK(results[i].id == i + 1);
				CHECK(results[i].submittedFrame == 0);
				REQUIRE(results[i].result.status == WasmJobStatus::Ok);
				if (expected.size() < 12) expected.push_back(results[i].result.bytes);
				CHECK(results[i].result.bytes == expected[i]);
			}
			queue.EndFrame();
			CHECK(queue.BeginFrame(2).empty());
		}
	}
}

TEST_CASE("Flushed Wasm jobs share the window's admission quota")
{
	WasmRuntimeConfig config = FixtureConfig();
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	int owner = 0;
	WasmSyncedJobs queue;
	REQUIRE(queue.BeginFrame(0).empty());
	for (std::size_t i = 0; i < WasmSyncedJobs::MAX_JOBS_PER_FRAME; ++i) {
		REQUIRE(queue.Submit(&owner, program, "work", Input(i, 1)) != 0);
		if (i % 64 == 63) queue.Flush();
	}
	CHECK(queue.Submit(&owner, program, "work", Input(0, 1)) == 0);
	queue.EndFrame();
	CHECK(queue.BeginFrame(1).size() == WasmSyncedJobs::MAX_JOBS_PER_FRAME);
}

TEST_CASE("Wasm job admission is bounded and teardown drains workers before removing an owner")
{
	StopThreads stop;
	ThreadPool::SetThreadCount(4);
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	int ownerA = 0, ownerB = 0;
	WasmSyncedJobs queue;
	queue.BeginFrame(0);
	CHECK(queue.Submit(&ownerA, program, "work", Input(1, 1000000)) == 1);
	CHECK(queue.Submit(&ownerB, program, "work", Input(2, 10)) == 2);
	queue.EndFrame();
	queue.CancelOwner(&ownerA);
	auto remaining = queue.BeginFrame(1);
	REQUIRE(remaining.size() == 1);
	CHECK(remaining[0].owner == &ownerB);
	CHECK(remaining[0].id == 2);
	for (std::size_t i = 0; i < WasmSyncedJobs::MAX_JOBS_PER_FRAME; ++i)
		REQUIRE(queue.Submit(&ownerB, program, "work", Input(i, 0)) != 0);
	CHECK(queue.Submit(&ownerB, program, "work", Input(0, 0)) == 0);
	queue.Reset();
	queue.BeginFrame(0);
	const auto large = Input(0, 0, WasmSyncedJobs::MAX_INPUT_BYTES);
	for (int i = 0; i < 16; ++i)
		REQUIRE(queue.Submit(&ownerA, program, "work", large) != 0);
	CHECK(queue.Submit(&ownerA, program, "work", Input(0, 0)) == 0);
	queue.Reset();
	queue.BeginFrame(0);
	CHECK(queue.Submit(&ownerA, program, "work", Input(0, 0, WasmSyncedJobs::MAX_INPUT_BYTES + 1)) == 0);
	CHECK(queue.Submit(&ownerA, program, std::string(257, 'x'), Input(0, 0)) == 0);
}

TEST_CASE("Wasm guest failures retain their IDs and ordered next-frame delivery")
{
	StopThreads stop;
	ThreadPool::SetThreadCount(4);
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 1000;
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	int owner = 0;
	WasmSyncedJobs queue;
	queue.BeginFrame(0);
	CHECK(queue.Submit(&owner, program, "loop", Input(0, 0)) == 1);
	CHECK(queue.Submit(&owner, program, "missing", Input(0, 0)) == 2);
	CHECK(queue.Submit(&owner, program, "work", Input(17, 5)) == 3);
	queue.EndFrame();
	CHECK_THROWS_AS(queue.BeginFrame(2), std::logic_error);
	auto results = queue.BeginFrame(1);
	REQUIRE(results.size() == 3);
	for (std::size_t i = 0; i < results.size(); ++i) CHECK(results[i].id == i + 1);
	CHECK(results[0].result.status == WasmJobStatus::Trapped);
	CHECK(results[0].result.bytes.empty());
	CHECK(results[1].result.status == WasmJobStatus::InvalidExport);
	CHECK(results[1].result.bytes.empty());
	REQUIRE(results[2].result.status == WasmJobStatus::Ok);
	CHECK(Word(results[2].result.bytes, 0) == Work(17, 5));
	// A result handler can submit the next batch; errors don't consume extra
	// IDs and don't prevent valid work from continuing at the fixed boundary.
	CHECK(queue.Submit(&owner, program, "work", Input(18, 5)) == 4);
	queue.EndFrame();
	results = queue.BeginFrame(2);
	REQUIRE(results.size() == 1);
	CHECK(results[0].id == 4);
	CHECK(results[0].submittedFrame == 1);
	REQUIRE(results[0].result.status == WasmJobStatus::Ok);
	CHECK(Word(results[0].result.bytes, 0) == Work(18, 5));
}

TEST_CASE("Wasm shutdown drains before pool recreation and resets IDs across cached task-group reuse")
{
	StopThreads stop;
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	int owner = 0;
	WasmSyncedJobs queue;
	// More than the engine's 256 pooled background groups: a reset that leaves
	// a group in use cannot hide behind allocating a different slot next time.
	for (int reload = 0; reload < 270; ++reload) {
		ThreadPool::SetThreadCount(4);
		REQUIRE(queue.BeginFrame(0).empty());
		for (int i = 0; i < 8; ++i)
			REQUIRE(queue.Submit(&owner, program, "work", Input(i, 1000)) == i + 1);
		queue.EndFrame();
		queue.Reset(); // SpringApp does this BEFORE stopping its thread pool.
		ThreadPool::SetThreadCount(1);
		REQUIRE(queue.BeginFrame(0).empty());
		REQUIRE(queue.Submit(&owner, program, "work", Input(19, 5)) == 1);
		queue.EndFrame();
		const auto results = queue.BeginFrame(1);
		REQUIRE(results.size() == 1);
		REQUIRE(results[0].result.status == WasmJobStatus::Ok);
		CHECK(Word(results[0].result.bytes, 0) == Work(19, 5));
		queue.Reset();
	}
}

// Only this local benchmark can obtain the runtime's native engine. The guest
TEST_CASE("Local job queues progress without simulation and isolate IDs and quotas")
{
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 1000000;
	WasmRuntime runtime(config);
	auto program = Program(runtime);
	StopThreads stop;
	using Workers = WasmSyncedJobs::Workers;
	for (const auto workers: {Workers::Pool, Workers::Own})
	for (const int threads: {1, 4}) {
		INFO("own threads " << (workers == Workers::Own) << ", pool threads " << threads);
		ThreadPool::SetThreadCount(threads);
		WasmSyncedJobs synced;
		synced.BeginFrame(0);
		const auto syncHash = synced.StateHash(nullptr);
		WasmSyncedJobs local(WasmSyncedJobs::Mode::Update);
		int owner = 0;
		REQUIRE(local.Submit(&owner, program, "work", Input(1, 100)) == 1); // initialization
		REQUIRE(local.BeginUpdate().empty());
		local.EndUpdate(workers);
		REQUIRE(local.Submit(&owner, program, "work", Input(2, 100)) == 2); // input/draw between updates
		auto results = local.BeginUpdate();
		REQUIRE(results.size() == 1);
		CHECK(results.front().id == 1);
		CHECK(Word(results.front().result.bytes, 0) == Work(1, 100));
		REQUIRE(local.Submit(&owner, program, "work", Input(3, 100)) == 3); // result callback
		REQUIRE(local.Submit(&owner, program, "work", Input(4, 100)) == 4); // Update callback
		std::vector<WasmJobBatchInput> batch;
		for (std::uint32_t i = 0; i < 16; ++i)
			batch.push_back({Input(10 + i, 1000), 12});
		std::vector<WasmJobResult> now;
		REQUIRE(local.RunBatch(&owner, program, "work", batch, now, WasmJobInstanceMode::Reuse, std::nullopt, workers) ==
			WasmSyncedJobs::BatchStatus::Ok);
		REQUIRE(now.size() == batch.size());
		for (std::uint32_t i = 0; i < now.size(); ++i)
			CHECK(Word(now[i].bytes, 0) == Work(10 + i, 1000));
		local.EndUpdate(workers);
		results = local.BeginUpdate();
		REQUIRE(results.size() == 3);
		for (std::size_t i = 0; i < results.size(); ++i) {
			CHECK(results[i].id == i + 2);
			CHECK(results[i].submittedFrame == 1);
			CHECK(Word(results[i].result.bytes, 0) == Work(i + 2, 100));
		}
		local.EndUpdate(workers);
		CHECK(synced.StateHash(nullptr) == syncHash);
		for (unsigned i = 0; i < WasmSyncedJobs::MAX_JOBS_PER_FRAME; ++i)
			REQUIRE(local.Submit(&owner, program, "work", Input(i, 0)) != 0);
		CHECK(local.Submit(&owner, program, "work", Input(0, 0)) == 0);
		CHECK(synced.Submit(&owner, program, "work", Input(0, 0)) == 1);
		local.Reset();
		CHECK(local.Submit(&owner, program, "work", Input(1, 0)) == 1);
		local.EndUpdate(workers);
		local.CancelOwner(&owner);
		CHECK(local.BeginUpdate().empty());
		CHECK_THROWS_AS(synced.BeginUpdate(), std::logic_error);
		CHECK_THROWS_AS(synced.EndUpdate(), std::logic_error);
	}
}

TEST_CASE("A module's jobs held open on threads of their own leave the simulation's next frame alone")
{
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	StopThreads stop;
	if (ThreadPool::GetMaxThreads() < 2) return;
	ThreadPool::SetThreadCount(2);
	int owner = 0;
	std::atomic<bool> holding{false}, release{false};
	const auto hold = [&](int) {
		holding.store(true);
		holding.notify_all();
		release.wait(false);
	};
	const auto letGo = [&] {
		release.store(true);
		release.notify_all();
	};
	// The simulation: a next-frame job, then the barrier at the next frame, on a thread of its own.
	WasmSyncedJobs synced;
	int frame = 0;
	const auto simulate = [&] {
		synced.BeginFrame(frame);
		REQUIRE(synced.Submit(&owner, program, "work", Input(frame, 100)) != 0);
		synced.EndFrame();
		++frame;
		return std::async(std::launch::async, [&] { return synced.BeginFrame(frame); });
	};
	const auto check = [&](std::vector<WasmSyncedJobs::Delivery> results) {
		REQUIRE(results.size() == 1);
		CHECK(Word(results.front().result.bytes, 0) == Work(frame - 1, 100));
		synced.EndFrame();
	};

	SECTION("in the thread pool, the barrier does not wait for a worker running a module's job") {
		auto menu = for_mt_background(0, 1, hold);
		REQUIRE(menu);
		holding.wait(false);
		auto barrier = simulate();
		const bool passed = barrier.wait_for(std::chrono::seconds(10)) == std::future_status::ready;
		letGo();
		CHECK(passed);
		check(barrier.get());
		wait_for_mt_background(menu);
	}
	SECTION("on threads of their own, the barrier does not wait for the module's job") {
		REQUIRE(ThreadPool::GetNumThreads() == 2);
		auto menu = WasmJobThreads::Start(1, hold);
		holding.wait(false);
		// the one job thread is held: no other may serve the module's queue below
		REQUIRE(WasmJobThreads::Threads() == 1);
		auto barrier = simulate();
		REQUIRE(barrier.wait_for(std::chrono::seconds(10)) == std::future_status::ready);
		check(barrier.get());
		// The module's own queue goes on as well: its thread is held, and the module's Update runs the
		// job itself.
		WasmSyncedJobs local(WasmSyncedJobs::Mode::Update);
		REQUIRE(local.Submit(&owner, program, "work", Input(7, 100)) == 1);
		local.EndUpdate(WasmSyncedJobs::Workers::Own);
		auto results = local.BeginUpdate();
		REQUIRE(results.size() == 1);
		CHECK(Word(results.front().result.bytes, 0) == Work(7, 100));
		CHECK_FALSE(menu->Finished());
		letGo();
		menu->Wait();
		CHECK(menu->Finished());
	}
}

TEST_CASE("The job threads follow the worker count from one reload to the next")
{
	StopThreads stop;
	if (ThreadPool::GetMaxThreads() < 4) return;
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	int owner = 0;
	// One window of a module's queue on the job threads.
	const auto window = [&](std::uint32_t seed) {
		WasmSyncedJobs local(WasmSyncedJobs::Mode::Update);
		for (std::uint32_t i = 0; i < 8; ++i)
			REQUIRE(local.Submit(&owner, program, "work", Input(seed + i, 1000)) == i + 1);
		local.EndUpdate(WasmSyncedJobs::Workers::Own);
		const auto results = local.BeginUpdate();
		REQUIRE(results.size() == 8);
		for (std::uint32_t i = 0; i < 8; ++i)
			CHECK(Word(results[i].result.bytes, 0) == Work(seed + i, 1000));
	};
	// The threads that run a group's calls: with none of their own, the waiter alone.
	const auto runners = [] {
		std::mutex mutex;
		std::set<std::thread::id> ran;
		WasmJobThreads::Start(64, [&](int) {
			std::this_thread::sleep_for(std::chrono::microseconds(200));
			std::lock_guard lock(mutex);
			ran.insert(std::this_thread::get_id());
		})->Wait();
		return ran;
	};
	// SpringApp::Reload: the queues drain, the job threads stop, the pool takes the new count.
	const auto reload = [](int threads) {
		WasmJobThreads::Stop();
		CHECK(WasmJobThreads::Threads() == 0);
		ThreadPool::SetThreadCount(threads);
	};

	reload(4);
	window(0);
	CHECK(WasmJobThreads::Threads() == 3);
	reload(1);
	window(100);
	CHECK(WasmJobThreads::Threads() == 0);
	CHECK(runners() == std::set{std::this_thread::get_id()});
	reload(2);
	window(200);
	CHECK(WasmJobThreads::Threads() == 1);
	CHECK(runners().size() <= 2);
}

#if defined(FAILING_ALLOCATIONS)
TEST_CASE("Calls that cannot all be published to the job threads are not published at all")
{
	StopThreads stop;
	if (ThreadPool::GetMaxThreads() < 4) return;
	ThreadPool::SetThreadCount(4);
	HoldJobThreads held(3);
	int failed = 0;
	// Each round leaves three entries of a finished group queued, so the rounds put the entries
	// at every place in the queue's blocks, its growth among them.
	for (int round = 0; round < 80; ++round) {
		INFO("round " << round);
		std::atomic<int> ran{0};
		for (int failAt = 1;; ++failAt) {
			INFO("allocation " << failAt);
			std::shared_ptr<WasmJobThreads::Group> group;
			allocationsUntilFailure = failAt;
			try {
				group = WasmJobThreads::Start(5, [&ran](int) { ran.fetch_add(1); });
			} catch (const std::bad_alloc&) {
			}
			allocationsUntilFailure = 0;
			if (group == nullptr) {
				++failed;
				REQUIRE(WasmJobThreads::QueuedUntaken() == 0);
				REQUIRE(ran.load() == 0);
				continue;
			}
			REQUIRE(WasmJobThreads::QueuedUntaken() == 3); // one per thread
			group->Wait();
			REQUIRE(ran.load() == 5);
			break;
		}
	}
	CHECK(failed >= 80);
}

TEST_CASE("A window whose handle cannot be kept is not sent to the job threads")
{
	StopThreads stop;
	if (ThreadPool::GetMaxThreads() < 4) return;
	ThreadPool::SetThreadCount(4);
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	HoldJobThreads held(3);
	int owner = 0;
	for (int failAt = 1;; ++failAt) {
		INFO("allocation " << failAt);
		WasmSyncedJobs local(WasmSyncedJobs::Mode::Update);
		for (std::uint32_t i = 0; i < 4; ++i)
			REQUIRE(local.Submit(&owner, program, "work", Input(i, 100)) == i + 1);
		bool sealed = true;
		allocationsUntilFailure = failAt;
		try {
			local.EndUpdate(WasmSyncedJobs::Workers::Own);
		} catch (const std::bad_alloc&) {
			sealed = false;
		}
		allocationsUntilFailure = 0;
		if (sealed) {
			// the threads are held: the module's next Update runs its window itself
			const auto results = local.BeginUpdate();
			REQUIRE(results.size() == 4);
			for (std::uint32_t i = 0; i < 4; ++i)
				CHECK(Word(results[i].result.bytes, 0) == Work(i, 100));
			CHECK(failAt > 2);
			break;
		}
		// As WasmCoreHost::EndUnsyncedJobsUpdate: the module is cancelled. Whatever reached the
		// threads has a handle the cancel waits on, so nothing is left for a thread to run later.
		local.CancelOwner(&owner);
		REQUIRE(WasmJobThreads::QueuedUntaken() == 0);
	}
}
#endif

// Test-only access for the benchmark and unprotected negative control. The guest
// never sees it. Both inline and isolated work use exactly this engine/config.
class WasmJobBenchmark {
public:
	static wasm_engine_t* Engine(const WasmRuntime& runtime)
	{
		return static_cast<wasm_engine_t*>(runtime.BackendEngine());
	}
};

TEST_CASE("Measure Wasm job setup, copies, dispatch and inline work", "[.benchmark]")
{
	using namespace recoil::wasm::core;
	using Clock = std::chrono::steady_clock;
	const auto ns = [](auto start) {
		return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
	};
	const auto median = [](std::vector<std::uint64_t> values) {
		std::sort(values.begin(), values.end());
		return values[values.size() / 2];
	};
	StopThreads stop;
	for (const std::uint64_t fuel: {0ull, 1000000000ull}) {
		WasmRuntimeConfig config = FixtureConfig();
		config.instructionFuel = fuel;
		WasmRuntime runtime(config);
		const auto compileStart = Clock::now();
		auto program = Program(runtime);
		const auto compileNs = ns(compileStart);
		auto* engine = WasmJobBenchmark::Engine(runtime);
		const auto bytes = ReadFixture();
		wasmtime_module_t* rawModule = nullptr;
		REQUIRE(wasmtime_module_new(engine, bytes.data(), bytes.size(), &rawModule) == nullptr);
		std::unique_ptr<wasmtime_module_t, decltype(&wasmtime_module_delete)> module(rawModule, wasmtime_module_delete);
		std::unique_ptr<wasmtime_store_t, decltype(&wasmtime_store_delete)> store(
			wasmtime_store_new(engine, nullptr, nullptr), wasmtime_store_delete);
		std::unique_ptr<wasmtime_linker_t, decltype(&wasmtime_linker_delete)> linker(wasmtime_linker_new(engine), wasmtime_linker_delete);
		REQUIRE(wasmtime_linker_define_unknown_imports_as_traps(linker.get(), module.get()) == nullptr);
		auto* context = wasmtime_store_context(store.get());
		if (fuel) REQUIRE(wasmtime_context_set_fuel(context, fuel) == nullptr);
		wasmtime_instance_t instance{};
		wasm_trap_t* trap = nullptr;
		REQUIRE(wasmtime_linker_instantiate(linker.get(), context, module.get(), &instance, &trap) == nullptr);
		REQUIRE(trap == nullptr);
		Memory memory;
		std::string error;
		REQUIRE(memory.BindFromInstance(context, instance, error));
		RawExport work, inlineBatch;
		const wasm_valkind_t params[] = {WASM_I32, WASM_I32};
		const wasm_valkind_t results[] = {WASM_I64};
		REQUIRE(work.Resolve(context, instance, "pure-work", 9, params, results, false, error));
		REQUIRE(inlineBatch.Resolve(context, instance, "inline-batch", 12, params, results, false, error));
		for (const std::uint32_t iterations: {0u, 1000u, 100000u}) {
			for (const std::size_t payload: {64u, 4096u, 65536u}) {
				constexpr int samples = 301;
				auto input = Input(7, iterations, payload);
				for (int i = 0; i < 4; ++i) input[8 + i] = samples >> (8 * i);
				std::array<wasmtime_val_raw_t, 2> slots{};
				REQUIRE(memory.Write(1024, input.data(), input.size()));
				if (fuel) REQUIRE(wasmtime_context_set_fuel(context, fuel) == nullptr);
				slots[0].i32 = 1024;
				slots[1].i32 = input.size();
				const auto inlineStart = Clock::now();
				REQUIRE(inlineBatch.Call(context, slots.data(), slots.size(), error));
				const auto inlineNs = ns(inlineStart) / samples;
				std::vector<std::uint8_t> inlineOutput(12);
				REQUIRE(memory.Read(32, inlineOutput.data(), inlineOutput.size()));
				REQUIRE(Word(inlineOutput, 0) == Work(7, iterations));
				std::vector<std::uint64_t> total, setup, inputCopy, dispatch, outputCopy;
				for (int i = 0; i < samples + 10; ++i) {
					WasmJobTiming timing;
					const auto start = Clock::now();
					const auto result = program->Run("pure-work", input, &timing);
					const auto totalNs = ns(start);
					REQUIRE(result.status == WasmJobStatus::Ok);
					REQUIRE(result.bytes == inlineOutput);
					if (i < 10) continue;
					total.push_back(totalNs);
					setup.push_back(timing.instantiateNs);
					inputCopy.push_back(timing.inputCopyNs);
					dispatch.push_back(timing.dispatchNs);
					outputCopy.push_back(timing.outputCopyNs);
				}
				std::cout << "WASM_JOB_BENCH {\"kind\":\"isolated\",\"fuel\":" << fuel
					<< ",\"iterations\":" << iterations << ",\"input_bytes\":" << payload
					<< ",\"output_bytes\":12,\"samples\":" << samples << ",\"compile_ns\":" << compileNs
					<< ",\"inline_ns\":" << inlineNs << ",\"total_ns\":" << median(total)
					<< ",\"instantiate_ns\":" << median(setup) << ",\"input_copy_ns\":" << median(inputCopy)
					<< ",\"dispatch_ns\":" << median(dispatch) << ",\"output_copy_ns\":" << median(outputCopy)
					<< "}\n";
			}
		}
		// Copy both ways at realistic buffer sizes, with no computation.
		for (const std::size_t payload: {64u, 4096u, 65536u}) {
			const auto input = Input(7, 0, payload);
			std::vector<std::uint64_t> inputCopy, outputCopy;
			for (int i = 0; i < 101; ++i) {
				WasmJobTiming timing;
				const auto result = program->Run("echo", input, &timing);
				REQUIRE(result.status == WasmJobStatus::Ok);
				REQUIRE(result.bytes == input);
				inputCopy.push_back(timing.inputCopyNs);
				outputCopy.push_back(timing.outputCopyNs);
			}
			std::cout << "WASM_JOB_BENCH {\"kind\":\"copies\",\"fuel\":" << fuel
				<< ",\"bytes_each_way\":" << payload << ",\"input_copy_ns\":" << median(inputCopy)
				<< ",\"output_copy_ns\":" << median(outputCopy) << "}\n";
		}
		for (const int threads: {1, 2, 4, 8}) {
			ThreadPool::SetThreadCount(threads);
			for (const std::uint32_t iterations: {0u, 1000u, 100000u}) {
				std::vector<std::uint64_t> admission, seal, barrier, total;
				for (int repeat = 0; repeat < 11; ++repeat) {
					WasmSyncedJobs queue;
					int owner = 0;
					const auto input = Input(7, iterations, 4096);
					queue.BeginFrame(0);
					const auto start = Clock::now();
					for (int i = 0; i < 64; ++i)
						REQUIRE(queue.Submit(&owner, program, "pure-work", input) != 0);
					const auto admitted = Clock::now();
					queue.EndFrame();
					const auto sealed = Clock::now();
					auto delivery = queue.BeginFrame(1);
					const auto finished = Clock::now();
					REQUIRE(delivery.size() == 64);
					for (const auto& item: delivery) REQUIRE(item.result.status == WasmJobStatus::Ok);
					const auto delta = [](auto a, auto b) { return std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count() / 64; };
					admission.push_back(delta(start, admitted));
					seal.push_back(delta(admitted, sealed));
					barrier.push_back(delta(sealed, finished));
					total.push_back(delta(start, finished));
				}
				std::cout << "WASM_JOB_BENCH {\"kind\":\"queue\",\"fuel\":" << fuel
					<< ",\"workers\":" << threads << ",\"iterations\":" << iterations
					<< ",\"jobs_per_batch\":64,\"input_bytes\":4096,\"admission_ns\":" << median(admission)
					<< ",\"seal_ns\":" << median(seal) << ",\"barrier_ns\":" << median(barrier)
					<< ",\"total_ns\":" << median(total) << "}\n";
			}
		}
	}
}

namespace {
struct RestoreFloatEnvironment {
	std::fenv_t saved;
#if defined(__SSE__) || defined(_M_X64)
	unsigned savedSse = _mm_getcsr();
#endif
	RestoreFloatEnvironment() { std::fegetenv(&saved); }
	~RestoreFloatEnvironment() {
		std::fesetenv(&saved);
#if defined(__SSE__) || defined(_M_X64)
		_mm_setcsr(savedSse);
#endif
	}
};

std::vector<std::uint8_t> FloatInput()
{
	const std::uint32_t words[] = {
		0x3f800000, 0x33800000, 0x00800000, 0x3f000000,
		0, 0x3ff00000, 0, 0x3ca00000, 0, 0x00100000, 0, 0x3fe00000,
	};
	std::vector<std::uint8_t> input;
	for (const auto word: words)
		for (unsigned byte = 0; byte < 4; ++byte) input.push_back(word >> (byte * 8));
	return input;
}
}

TEST_CASE("Wasm arithmetic cannot inherit caller rounding or denormal flushing", "[adversarial]")
{
	WasmRuntime runtime(FixtureConfig());
	auto program = Program(runtime);
	WasmJobResult baseline;
	WasmJobResult vectorBaseline;
	{
		RestoreFloatEnvironment restore;
		REQUIRE(std::fesetround(ROUND_NEAREST) == 0);
#if defined(__SSE__) || defined(_M_X64)
		_mm_setcsr(_mm_getcsr() & ~((1u << 15) | (1u << 6)));
#endif
		baseline = program->Run("adversarial-float", FloatInput());
		vectorBaseline = program->Run("adversarial-simd", FloatInput());
	}
	REQUIRE(baseline.status == WasmJobStatus::Ok);
	REQUIRE(baseline.bytes.size() == 24);
	CHECK(Word(baseline.bytes, 0) == 0x3f800000u);
	CHECK(Word(baseline.bytes, 4) == 0x00400000u);
	CHECK(Word(baseline.bytes, 12) == 0x3ff00000u);
	CHECK(Word(baseline.bytes, 20) == 0x00080000u);
	REQUIRE(vectorBaseline.status == WasmJobStatus::Ok);
	REQUIRE(vectorBaseline.bytes.size() == 24);
	CHECK(Word(vectorBaseline.bytes, 0) == 0x3f000000u);
	CHECK(Word(vectorBaseline.bytes, 4) == 0x33000000u);
	CHECK(Word(vectorBaseline.bytes, 8) == 0x00400000u);
	CHECK(Word(vectorBaseline.bytes, 12) == 0x3e800000u);
	CHECK(Word(vectorBaseline.bytes, 16) == 0x3f800000u);
	CHECK(Word(vectorBaseline.bytes, 20) == 0x4b800000u);
	for (int rounding: {ROUND_NEAREST, ROUND_UP, ROUND_DOWN, ROUND_ZERO}) {
		for (bool flush: {false, true}) {
			INFO("rounding=" << rounding << " flush=" << flush);
			WasmJobResult actual;
			bool retained = false;
			{
				RestoreFloatEnvironment restore;
				REQUIRE(std::fesetround(rounding) == 0);
#if defined(__SSE__) || defined(_M_X64)
				const auto flags = (1u << 15) | (1u << 6);
				_mm_setcsr(flush ? (_mm_getcsr() | flags) : (_mm_getcsr() & ~flags));
				const auto control = _mm_getcsr();
#endif
				actual = program->Run("adversarial-float", FloatInput());
				CHECK(program->Run("adversarial-simd", FloatInput()).bytes == vectorBaseline.bytes);
				CHECK(program->Run("trap", {}).status == WasmJobStatus::Trapped);
				// A trapped call must not poison the next invocation's controls.
				CHECK(program->Run("adversarial-float", FloatInput()).bytes == baseline.bytes);
				retained = std::fegetround() == rounding;
#if defined(__SSE__) || defined(_M_X64)
				// Ignore sticky arithmetic exception flags; preserve control bits.
				retained = retained && ((_mm_getcsr() & ~0x3fu) == (control & ~0x3fu));
#endif
			}
			CHECK(retained);
			REQUIRE(actual.status == WasmJobStatus::Ok);
			CHECK(actual.bytes == baseline.bytes);
		}
	}
}

TEST_CASE("Unprotected Wasmtime calls expose the adversarial floating-point inputs", "[adversarial]")
{
	// Negative control: call Wasmtime directly, deliberately bypassing Spring's
	// entry guard. This must disagree, proving that the fixture is sensitive to
	// the injected native controls rather than merely checking constant output.
	using namespace recoil::wasm::core;
	WasmRuntimeConfig config = FixtureConfig();
	config.instructionFuel = 100000;
	WasmRuntime runtime(config);
	auto* engine = WasmJobBenchmark::Engine(runtime);
	const auto bytes = ReadFixture();
	wasmtime_module_t* rawModule = nullptr;
	REQUIRE(wasmtime_module_new(engine, bytes.data(), bytes.size(), &rawModule) == nullptr);
	std::unique_ptr<wasmtime_module_t, decltype(&wasmtime_module_delete)> module(rawModule, wasmtime_module_delete);
	std::unique_ptr<wasmtime_store_t, decltype(&wasmtime_store_delete)> store(
		wasmtime_store_new(engine, nullptr, nullptr), wasmtime_store_delete);
	std::unique_ptr<wasmtime_linker_t, decltype(&wasmtime_linker_delete)> linker(wasmtime_linker_new(engine), wasmtime_linker_delete);
	REQUIRE(wasmtime_linker_define_unknown_imports_as_traps(linker.get(), module.get()) == nullptr);
	auto* context = wasmtime_store_context(store.get());
	REQUIRE(wasmtime_context_set_fuel(context, 100000) == nullptr);
	wasmtime_instance_t instance{};
	wasm_trap_t* trap = nullptr;
	REQUIRE(wasmtime_linker_instantiate(linker.get(), context, module.get(), &instance, &trap) == nullptr);
	REQUIRE(trap == nullptr);
	Memory memory;
	std::string error;
	REQUIRE(memory.BindFromInstance(context, instance, error));
	const auto input = FloatInput();
	REQUIRE(memory.Write(1024, input.data(), input.size()));
	wasmtime_extern_t exported;
	REQUIRE(wasmtime_instance_export_get(context, &instance, "adversarial-float", 17, &exported));
	REQUIRE(exported.kind == WASMTIME_EXTERN_FUNC);
	std::array<wasmtime_val_raw_t, 2> slots{};
	slots[0].i32 = 1024;
	slots[1].i32 = input.size();
	wasmtime_error_t* failure = nullptr;
	{
		RestoreFloatEnvironment restore;
		REQUIRE(std::fesetround(ROUND_UP) == 0);
#if defined(__SSE__) || defined(_M_X64)
		_mm_setcsr(_mm_getcsr() | (1u << 15) | (1u << 6));
#endif
		failure = wasmtime_func_call_unchecked(context, &exported.of.func, slots.data(), slots.size(), &trap);
	}
	REQUIRE(failure == nullptr);
	REQUIRE(trap == nullptr);
	std::vector<std::uint8_t> output(24);
	REQUIRE(memory.Read(32, output.data(), output.size()));
	CHECK(Word(output, 0) == 0x3f800001u); // upward rounding changed the tie
#if defined(__SSE__) || defined(_M_X64)
	CHECK(Word(output, 4) == 0u); // FTZ discarded a required subnormal
#endif
}

TEST_CASE("Synced inspection detects hidden globals and table changes without memory writes", "[adversarial]")
{
	using namespace recoil::wasm::core;
	const std::string wat = R"((module
		(memory (export "memory") 1 1)
		(global $counter (mut i32) (i32.const 0))
		(global (mut f32) (f32.const nan:0x123456))
		(global (mut f64) (f64.const -0))
		(global (mut v128) (v128.const i32x4 1 2 3 4))
		(global (mut externref) (ref.null extern))
		(table 2 2 funcref)
		(func $first (result i32) i32.const 11)
		(func $second (result i32) i32.const 22)
		(elem (i32.const 0) $first $second)
		(func $env (export "SPRING_ENV_MASK") (result i32) i32.const 1)
		(export "__spring_state_0_f0" (func $env))
		(func (export "mutate-global") global.get $counter i32.const 1 i32.add global.set $counter)
		(func (export "mutate-table") i32.const 0 ref.func $second table.set 0)
	))";
	wasm_byte_vec_t wasm;
	REQUIRE(wasmtime_wat2wasm(wat.data(), wat.size(), &wasm) == nullptr);
	const std::vector<std::uint8_t> original(wasm.data, wasm.data + wasm.size);
	wasm_byte_vec_delete(&wasm);
	WasmRuntime runtime(FixtureConfig());
	auto* engine = WasmJobBenchmark::Engine(runtime);
	REQUIRE(wasmtime_module_validate(engine, original.data(), original.size()) == nullptr);
	StateExports aliases;
	std::vector<std::uint8_t> compiled;
	std::string error;
	REQUIRE(StateExports::Prepare(original, compiled, aliases, error));
	CHECK(aliases.prefix == "__spring_state_1_");
	CHECK(aliases.globals == 5);
	CHECK(aliases.tables == 1);
	wasmtime_module_t* rawModule = nullptr;
	REQUIRE(wasmtime_module_new(engine, compiled.data(), compiled.size(), &rawModule) == nullptr);
	std::unique_ptr<wasmtime_module_t, decltype(&wasmtime_module_delete)> module(rawModule, wasmtime_module_delete);
	std::vector<std::vector<std::uint8_t>> expected;
	for (unsigned repeat = 0; repeat < 2; ++repeat) {
		std::unique_ptr<wasmtime_store_t, decltype(&wasmtime_store_delete)> store(
			wasmtime_store_new(engine, nullptr, nullptr), wasmtime_store_delete);
		std::unique_ptr<wasmtime_linker_t, decltype(&wasmtime_linker_delete)> linker(wasmtime_linker_new(engine), wasmtime_linker_delete);
		auto* context = wasmtime_store_context(store.get());
		wasmtime_instance_t instance{};
		wasm_trap_t* trap = nullptr;
		REQUIRE(wasmtime_linker_instantiate(linker.get(), context, module.get(), &instance, &trap) == nullptr);
		REQUIRE(trap == nullptr);
		StateInspector inspector;
		REQUIRE(inspector.Bind(context, instance, aliases, error));
		Memory memory;
		REQUIRE(memory.BindFromInstance(context, instance, error));
		std::vector<std::uint8_t> originalMemory(memory.Size()), currentMemory(memory.Size());
		REQUIRE(memory.Read(0, originalMemory.data(), originalMemory.size()));
		std::vector<std::uint8_t> previous;
		for (unsigned phase = 0; phase < 3; ++phase) {
			if (phase) {
				RawExport mutation;
				const std::string name = phase == 1 ? "mutate-global" : "mutate-table";
				REQUIRE(mutation.Resolve(context, instance, name.data(), name.size(), {}, {}, false, error));
				REQUIRE(mutation.Call(context, nullptr, 0, error));
			}
			std::vector<std::uint8_t> state;
			REQUIRE(inspector.Snapshot(state, error));
			if (phase) CHECK(state != previous);
			if (!repeat) expected.push_back(state);
			CHECK(state == expected[phase]); // no store IDs or native code addresses
			previous = state;
			REQUIRE(memory.Read(0, currentMemory.data(), currentMemory.size()));
			CHECK(currentMemory == originalMemory); // old memory-only checks miss both changes
		}
		// Opaque host references must fail inspection, never hash a pointer.
		wasmtime_extern_t external;
		const auto name = aliases.Name('g', 4);
		REQUIRE(wasmtime_instance_export_get(context, &instance, name.data(), name.size(), &external));
		wasmtime_val_t reference{};
		reference.kind = WASMTIME_EXTERNREF;
		REQUIRE(wasmtime_externref_new(context, nullptr, nullptr, &reference.of.externref));
		REQUIRE(wasmtime_global_set(context, &external.of.global, &reference) == nullptr);
		wasmtime_val_unroot(&reference);
		std::vector<std::uint8_t> unsupported;
		CHECK_FALSE(inspector.Snapshot(unsupported, error));
		CHECK(error.find("nonportable reference") != std::string::npos);
	}
}

TEST_CASE("Compiled code is used from the cache file it was just written to", "[compiled-cache]")
{
	namespace fs = std::filesystem;
	struct Directory {
		// one name in this build: Windows keeps a mapped file until the process ends, so the next run clears it
		fs::path path = fs::path(WASM_TEST_DIRECTORY) / "wasm-compiled-cache-test";
		Directory() { std::error_code ec; fs::remove_all(path, ec); fs::create_directories(path); }
		~Directory() { std::error_code ec; fs::remove_all(path, ec); }
	} directory;
	const auto compile = [](const fs::path& cache, char name) {
		auto config = FixtureConfig();
		config.compiledCacheDir = cache.string();
		WasmRuntime runtime(config);
		std::string error;
		auto program = WasmJobProgram::Compile(runtime, FixtureNamed(name), error);
		INFO(error);
		REQUIRE(program);
		return program;
	};
	const auto run = [](WasmJobProgram& program) {
		for (const auto mode: {WasmJobInstanceMode::Fresh, WasmJobInstanceMode::Reuse, WasmJobInstanceMode::Pooled}) {
			const auto result = program.Run("work", Input(7, 28), nullptr, 16, mode);
			INFO(result.diagnostic);
			REQUIRE(result.status == WasmJobStatus::Ok);
			CHECK(Word(result.bytes, 0) == Work(7, 28));
		}
	};

	SECTION("a file is written, mapped, and may go while the code runs")
	{
		auto program = compile(directory.path, 'a');
		std::vector<fs::path> files;
		for (const auto& entry: fs::directory_iterator(directory.path))
			files.push_back(entry.path());
		REQUIRE(files.size() == 1); // no temporary file left either
	#ifdef __linux__
		std::ifstream maps("/proc/self/maps");
		const std::string mapped((std::istreambuf_iterator<char>(maps)), {});
		CHECK(mapped.find(files.front().filename().string()) != std::string::npos);
		REQUIRE(fs::remove(files.front()));
	#endif
		run(*program);
		// the next load in this process: the code it kept, so no file is written again
		run(*compile(directory.path, 'a'));
	#ifdef __linux__
		CHECK(fs::is_empty(directory.path));
	#endif
	}
	SECTION("without a directory it can write, the code just compiled")
	{
		const fs::path file = directory.path / "file";
		std::ofstream(file) << "not a directory";
		run(*compile(file, 'b'));
	}
}

TEST_CASE("State export preparation rejects malformed and unbounded metadata", "[adversarial]")
{
	using namespace recoil::wasm::core;
	StateExports aliases;
	std::vector<std::uint8_t> output;
	std::string error;
	CHECK_FALSE(StateExports::Prepare({}, output, aliases, error));
	const std::vector<std::uint8_t> truncated = {0,97,115,109,1,0,0,0,7,99};
	CHECK_FALSE(StateExports::Prepare(truncated, output, aliases, error));
	const std::vector<std::uint8_t> oversized = {0,97,115,109,1,0,0,0,6,3,129,128,4};
	CHECK_FALSE(StateExports::Prepare(oversized, output, aliases, error));
}
