/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmJobProgram.h"
#include "WasmJobProfile.h"
#include "WasmJobSnapshot.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>

#include "WasmCoreAbi.h"
#include "WasmCoreValidation.h"
#include "WasmNanSinks.h"
#include "WasmRuntime.h"
#include "System/Threading/ThreadPool.h"

struct WasmJobProgram::Backend {
	WasmRuntimeConfig config;
	std::string identity;
#if defined(RECOIL_WASMTIME_AVAILABLE)
	struct Instance {
		std::unique_ptr<wasmtime_store_t, decltype(&wasmtime_store_delete)> store{nullptr, wasmtime_store_delete};
		wasmtime_instance_t handle{};
		wasmtime_context_t* context = nullptr;
		recoil::wasm::core::Memory memory;
		recoil::wasm::core::RawExport buffer, capacity, work;
	};
	struct Slot {
		std::mutex mutex;
		Instance instance;
		std::string exportName;
	};
	struct Executable {
		wasm_engine_t* engine = nullptr;
		wasmtime_module_t* module = nullptr;
		wasmtime_module_t* snapshotReader = nullptr;
		wasmtime_sharedmemory_t* snapshot = nullptr;
		std::optional<std::uint32_t> privateMemoryPages;
		bool chargeSnapshotFuel = false;
		wasmtime_linker_t* linker = nullptr;
		wasmtime_instance_pre_t* pre = nullptr;

		static std::uint32_t SnapshotLength(const std::uint8_t* data)
		{
			return std::uint32_t(data[0]) | (std::uint32_t(data[1]) << 8) |
				(std::uint32_t(data[2]) << 16) | (std::uint32_t(data[3]) << 24);
		}

		void Link()
		{
			// Resolve imports once. Workers have no host capabilities.
			linker = wasmtime_linker_new(engine);
			if (!linker)
				return;
			auto* error = wasmtime_linker_define_unknown_imports_as_traps(linker, module);
			if (!error)
				error = wasmtime_linker_instantiate_pre(linker, module, &pre);
			if (error)
				wasmtime_error_delete(error);
		}

		static wasm_trap_t* CopySnapshot(void* environment, wasmtime_caller_t* caller,
			wasmtime_val_raw_t* args, std::size_t count)
		{
			const auto trap = [](std::string_view message) { return wasmtime_trap_new(message.data(), message.size()); };
			if (!caller || !args || count != 3)
				return trap("Invalid Wasm snapshot copy call");
			const auto& executable = *static_cast<const Executable*>(environment);
			const auto offset = static_cast<std::uint32_t>(args[0].i32);
			const auto output = static_cast<std::uint32_t>(args[1].i32);
			const auto bytes = static_cast<std::uint32_t>(args[2].i32);
			const auto* data = wasmtime_sharedmemory_data(executable.snapshot);
			const auto size = SnapshotLength(data);
			if (offset > size || bytes > size - offset)
				return trap("Wasm snapshot copy exceeds the published input");

			auto* context = wasmtime_caller_context(caller);
			if (executable.chargeSnapshotFuel) {
				std::uint64_t fuel = 0;
				if (auto* error = wasmtime_context_get_fuel(context, &fuel)) {
					wasmtime_error_delete(error);
					return trap("Wasm snapshot copy could not read the job fuel");
				}
				if (bytes > fuel)
					return trap("Wasm snapshot copy exhausted job fuel");
				if (auto* error = wasmtime_context_set_fuel(context, fuel - bytes)) {
					wasmtime_error_delete(error);
					return trap("Wasm snapshot copy could not charge job fuel");
				}
			}

			wasmtime_extern_t item{};
			if (!wasmtime_caller_export_get(caller, "memory", 6, &item))
				return trap("Wasm snapshot worker has no private memory");
			recoil::wasm::core::Memory memory;
			if (item.kind == WASMTIME_EXTERN_MEMORY)
				memory.Bind(context, item.of.memory);
			wasmtime_extern_delete(&item);
			if (!memory.Write(output, data + 4 + offset, bytes))
				return trap("Wasm snapshot copy exceeds the worker memory");
			return nullptr;
		}

		bool LinkSnapshotCopy(wasmtime_linker_t* linker, std::string& diagnostic) const
		{
			using namespace recoil::wasm::core;
			const wasm_valkind_t params[] = {WASM_I32, WASM_I32, WASM_I32};
			auto* type = MakeFuncType(params, 3, nullptr, 0);
			const auto moduleName = WasmJobSnapshot::MODULE;
			const auto name = WasmJobSnapshot::COPY_TO;
			auto* failure = wasmtime_linker_define_func_unchecked(linker, moduleName.data(), moduleName.size(),
				name.data(), name.size(), type, CopySnapshot, const_cast<Executable*>(this), nullptr);
			wasm_functype_delete(type);
			if (failure) {
				diagnostic = ErrorMessage(failure);
				return false;
			}
			return true;
		}

		bool LinkSnapshotReader(wasmtime_linker_t* linker, wasmtime_context_t* context, std::string& diagnostic) const
		{
			const wasmtime_extern_t import{WASMTIME_EXTERN_SHAREDMEMORY, {.sharedmemory = snapshot}};
			wasmtime_instance_t reader{};
			wasm_trap_t* trap = nullptr;
			if (auto* error = wasmtime_instance_new(context, snapshotReader, &import, 1, &reader, &trap)) {
				diagnostic = recoil::wasm::core::ErrorMessage(error);
				if (trap) wasm_trap_delete(trap);
				return false;
			}
			if (trap) {
				diagnostic = recoil::wasm::core::TrapMessage(trap);
				return false;
			}
			const auto moduleName = WasmJobSnapshot::MODULE;
			for (const auto name: {WasmJobSnapshot::LOAD_I32, WasmJobSnapshot::SIZE}) {
				wasmtime_extern_t function{};
				if (!wasmtime_instance_export_get(context, &reader, name.data(), name.size(), &function)) {
					diagnostic = "Missing engine snapshot reader export";
					return false;
				}
				if (auto* error = wasmtime_linker_define(linker, context, moduleName.data(), moduleName.size(),
						name.data(), name.size(), &function)) {
					diagnostic = recoil::wasm::core::ErrorMessage(error);
					return false;
				}
			}
			return true;
		}

		bool LinkSnapshotMemories(wasmtime_linker_t* linker, wasmtime_context_t* context, std::string& diagnostic) const
		{
			using namespace WasmJobSnapshot;
			const wasm_limits_t limits{*privateMemoryPages, *privateMemoryPages};
			auto* type = wasm_memorytype_new(&limits);
			wasmtime_extern_t local{WASMTIME_EXTERN_MEMORY, {}};
			auto* failure = wasmtime_memory_new(context, type, &local.of.memory);
			wasm_memorytype_delete(type);
			if (failure) {
				diagnostic = recoil::wasm::core::ErrorMessage(failure);
				return false;
			}
			const wasmtime_extern_t shared{WASMTIME_EXTERN_SHAREDMEMORY, {.sharedmemory = snapshot}};
			const auto define = [&](std::string_view name, const wasmtime_extern_t& item) {
				if (auto* error = wasmtime_linker_define(linker, context, MEMORY_MODULE.data(),
						MEMORY_MODULE.size(), name.data(), name.size(), &item)) {
					diagnostic = recoil::wasm::core::ErrorMessage(error);
					return false;
				}
				return true;
			};
			return define(PRIVATE, local) && define(SNAPSHOT, shared);
		}

		WasmJobStatus Instantiate(Instance& instance, const WasmRuntimeConfig& config, std::string& diagnostic) const
		{
			using namespace recoil::wasm::core;
			instance.store.reset(wasmtime_store_new(engine, nullptr, nullptr));
			if (!instance.store) {
				diagnostic = "Cannot create job store";
				return WasmJobStatus::RuntimeFailure;
			}
			wasmtime_store_limiter(instance.store.get(), static_cast<std::int64_t>(config.maxMemoryPages) * 65536,
				config.maxTableElements, snapshotReader ? 2 : 1, 1, 1);
			instance.context = wasmtime_store_context(instance.store.get());
			if (config.instructionFuel != 0) {
				if (auto* error = wasmtime_context_set_fuel(instance.context, config.instructionFuel)) {
					diagnostic = ErrorMessage(error);
					return WasmJobStatus::RuntimeFailure;
				}
			}
			wasm_trap_t* trap = nullptr;
			wasmtime_error_t* instantiateError = nullptr;
			if (pre != nullptr) {
				instantiateError = wasmtime_instance_pre_instantiate(pre, instance.context, &instance.handle, &trap);
			} else {
				std::unique_ptr<wasmtime_linker_t, decltype(&wasmtime_linker_delete)> localLinker(
					wasmtime_linker_new(engine), wasmtime_linker_delete);
				if (!localLinker) {
					diagnostic = "Cannot create job linker";
					return WasmJobStatus::RuntimeFailure;
				}
				if ((snapshotReader && !LinkSnapshotReader(localLinker.get(), instance.context, diagnostic)) ||
					(snapshot && !LinkSnapshotCopy(localLinker.get(), diagnostic)) ||
					(privateMemoryPages && !LinkSnapshotMemories(localLinker.get(), instance.context, diagnostic)))
					return WasmJobStatus::RuntimeFailure;
				if (auto* error = wasmtime_linker_define_unknown_imports_as_traps(localLinker.get(), module)) {
					diagnostic = ErrorMessage(error);
					return WasmJobStatus::RuntimeFailure;
				}
				instantiateError = wasmtime_linker_instantiate(localLinker.get(), instance.context, module, &instance.handle, &trap);
			}
			if (instantiateError) {
				diagnostic = ErrorMessage(instantiateError);
				if (trap)
					diagnostic += TrapMessage(trap);
				return WasmJobStatus::RuntimeFailure;
			}
			if (trap) {
				diagnostic = TrapMessage(trap);
				return WasmJobStatus::Trapped;
			}
			return WasmJobStatus::Ok;
		}

		~Executable()
		{
			if (pre) wasmtime_instance_pre_delete(pre);
			if (linker) wasmtime_linker_delete(linker);
			if (module) wasmtime_module_delete(module);
			if (snapshotReader) wasmtime_module_delete(snapshotReader);
			if (snapshot) wasmtime_sharedmemory_delete(snapshot);
			if (engine) wasm_engine_delete(engine);
		}
	};
	Executable fresh;
	std::mutex snapshotMutex;
	bool canonicalizeAll = false;
	std::once_flag pooledOnce;
	std::unique_ptr<Executable> pooled;
	std::once_flag reusableOnce;
	std::unique_ptr<std::array<Slot, ThreadPool::MAX_THREADS>> reusable;

	const Executable* Pooled()
	{
		std::call_once(pooledOnce, [&] {
			auto executable = std::make_unique<Executable>();
			executable->engine = static_cast<wasm_engine_t*>(WasmRuntime::NewPooledJobEngine(config, canonicalizeAll));
			if (!executable->engine)
				return;
			// Only deserialize this engine's own compiled code. Allocation policy
			// can change without recompiling or accepting an external artifact.
			wasm_byte_vec_t bytes{};
			if (auto* error = wasmtime_module_serialize(fresh.module, &bytes)) {
				wasmtime_error_delete(error);
				return;
			}
			auto* error = wasmtime_module_deserialize(executable->engine,
				reinterpret_cast<const std::uint8_t*>(bytes.data), bytes.size, &executable->module);
			wasm_byte_vec_delete(&bytes);
			if (error) {
				wasmtime_error_delete(error);
				return;
			}
			executable->Link();
			pooled = std::move(executable);
		});
		return pooled.get();
	}
#endif
};

WasmJobProgram::WasmJobProgram(std::unique_ptr<Backend> backend): backend(std::move(backend)) {}
WasmJobProgram::~WasmJobProgram() = default;
const std::string& WasmJobProgram::Identity() const { return backend->identity; }

std::shared_ptr<WasmJobProgram> WasmJobProgram::FromCompiled(const WasmRuntime& runtime, void* compiledModule, std::string identity, void* engine)
{
#if defined(RECOIL_WASMTIME_AVAILABLE)
	if (compiledModule == nullptr || !runtime.IsAvailable() || runtime.Config().allowThreads)
		return nullptr;
	auto* runtimeEngine = static_cast<wasm_engine_t*>(runtime.BackendEngine());
	auto* moduleEngine = engine != nullptr ? static_cast<wasm_engine_t*>(engine) : runtimeEngine;
	auto state = std::make_unique<Backend>();
	state->config = runtime.Config();
	state->fresh.engine = wasmtime_engine_clone(moduleEngine);
	state->canonicalizeAll = moduleEngine != runtimeEngine ||
		runtime.NanCanonicalization() == WasmNanCanonicalization::All;
	state->identity = std::move(identity) + "|" + runtime.ConfigurationIdentity() +
		(moduleEngine != runtimeEngine ? "|nan-canonicalization-fallback=all" : "");
	state->fresh.module = wasmtime_module_clone(static_cast<wasmtime_module_t*>(compiledModule));
	// Diagnostic baseline: resolving the imports separately for each job.
	const char* pre = std::getenv("SPRING_WASM_JOB_INSTANCE_PRE");
	if (pre == nullptr || std::string_view(pre) != "0")
		state->fresh.Link();
	return std::shared_ptr<WasmJobProgram>(new WasmJobProgram(std::move(state)));
#else
	return nullptr;
#endif
}

std::shared_ptr<WasmJobProgram> WasmJobProgram::Compile(const WasmRuntime& runtime,
	const std::vector<std::uint8_t>& bytes, std::string& error)
{
	if (!runtime.IsAvailable() || runtime.Config().allowThreads) {
		error = "Jobs require an available deterministic runtime without Wasm threads";
		return nullptr;
	}
	const auto validated = recoil::wasm::core::ValidateModule(bytes,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, runtime.Config());
	if (!validated.valid) {
		error = validated.error;
		return nullptr;
	}
#if defined(RECOIL_WASMTIME_AVAILABLE)
	// Jobs run synced kernels: the same NaN canonicalization as a synced module.
	std::shared_ptr<const std::vector<std::uint8_t>> rewritten;
	std::string note;
	bool fallback = false;
	void* engine = runtime.PrepareSyncedModule(bytes, validated.identity.sha512, rewritten, note, fallback);
	const auto& compileBytes = rewritten != nullptr ? *rewritten : bytes;
	bool reused = false;
	auto* module = static_cast<wasmtime_module_t*>(runtime.CompileModule(engine, compileBytes, error, reused));
	if (module == nullptr)
		return nullptr;
	auto program = FromCompiled(runtime, module, validated.identity.sha512, engine);
	wasmtime_module_delete(module);
	return program;
#else
	error = "Wasmtime is unavailable";
	return nullptr;
#endif
}

std::shared_ptr<WasmJobProgram> WasmJobProgram::CompileSnapshot(const WasmRuntime& runtime,
	const std::vector<std::uint8_t>& bytes, WasmEnvironment environment, std::string& error)
{
#if defined(RECOIL_WASMTIME_AVAILABLE) && defined(WASMTIME_FEATURE_THREADS) && defined(WASMTIME_FEATURE_WAT)
	using namespace recoil::wasm::core;
	if (!runtime.IsAvailable() || runtime.Config().allowThreads || !WasmEnvironmentMatrix::Policy(environment).synced) {
		error = "Snapshot jobs require the deterministic worker policy";
		return nullptr;
	}
	const auto validated = ValidateModule(bytes, environment,
		RECOIL_WASM_INTERFACE_VERSION_NUMBER, runtime.Config());
	if (!validated.valid) {
		error = validated.error;
		return nullptr;
	}
	if (!std::ranges::any_of(validated.imports, WasmJobSnapshot::IsReaderImport)) {
		error = "Snapshot worker must import the snapshot reader";
		return nullptr;
	}
	// Prove the worker itself declares no shared memory and contains no
	// thread instructions before compiling it beside the privileged reader.
	if (auto* failure = wasmtime_module_validate(static_cast<wasm_engine_t*>(runtime.BackendEngine()),
			bytes.data(), bytes.size())) {
		error = ErrorMessage(failure);
		return nullptr;
	}
	auto state = std::make_unique<Backend>();
	state->config = runtime.Config();
	state->identity = validated.identity.sha512 + "|" + runtime.ConfigurationIdentity() + "|snapshot-v1";
	state->canonicalizeAll = true;
	auto& executable = state->fresh;
	executable.chargeSnapshotFuel = state->config.instructionFuel != 0;
	executable.engine = static_cast<wasm_engine_t*>(WasmRuntime::NewSnapshotJobEngine(state->config));
	if (!executable.engine) {
		error = "Cannot create snapshot job engine";
		return nullptr;
	}
	const auto hasImport = [&](std::string_view name) {
		return std::ranges::find(validated.imports, name) != validated.imports.end();
	};
	std::vector<std::uint8_t> linked;
	const auto* worker = &bytes;
	if (hasImport(WasmJobSnapshot::ARRAY_IMPORT)) {
		std::uint32_t pages = 0;
		if (!recoil::wasm::LowerJobSnapshotLoads(bytes, linked, pages, error))
			return nullptr;
		executable.privateMemoryPages = pages;
		worker = &linked;
	}
	if (auto* failure = wasmtime_module_new(executable.engine, worker->data(), worker->size(), &executable.module)) {
		error = ErrorMessage(failure);
		return nullptr;
	}
	// The helper exposes the logical length and the checked sparse load.
	// Snapshot array loads are lowered separately into the worker's code.
	static constexpr std::string_view Reader = R"wat(
		(module
			(import "engine" "snapshot" (memory 17 17 shared))
			(func (export "size") (result i32) i32.const 0 i32.load)
			(func (export "load-i32") (param $offset i32) (result i32)
				local.get $offset
				i64.extend_i32_u
				i64.const 4
				i64.add
				i32.const 0
				i32.load
				i64.extend_i32_u
				i64.gt_u
				if unreachable end
				local.get $offset
				i32.load offset=4 align=1))
	)wat";
	static constexpr std::size_t Pages = WasmJobSnapshot::PAGES;
	static_assert(Pages == 17);
	if (hasImport(WasmJobSnapshot::LOAD_IMPORT) || hasImport(WasmJobSnapshot::SIZE_IMPORT)) {
		wasm_byte_vec_t readerBytes{};
		if (auto* failure = wasmtime_wat2wasm(Reader.data(), Reader.size(), &readerBytes)) {
			error = ErrorMessage(failure);
			return nullptr;
		}
		auto* compileError = wasmtime_module_new(executable.engine,
			reinterpret_cast<const std::uint8_t*>(readerBytes.data), readerBytes.size, &executable.snapshotReader);
		wasm_byte_vec_delete(&readerBytes);
		if (compileError) {
			error = ErrorMessage(compileError);
			return nullptr;
		}
	}
	wasm_memorytype_t* memoryType = nullptr;
	if (auto* failure = wasmtime_memorytype_new(Pages, true, Pages, false, true, 16, &memoryType)) {
		error = ErrorMessage(failure);
		return nullptr;
	}
	auto* memoryError = wasmtime_sharedmemory_new(executable.engine, memoryType, &executable.snapshot);
	wasm_memorytype_delete(memoryType);
	if (memoryError) {
		error = ErrorMessage(memoryError);
		return nullptr;
	}
	return std::shared_ptr<WasmJobProgram>(new WasmJobProgram(std::move(state)));
#else
	(void)runtime;
	(void)bytes;
	(void)environment;
	error = "Snapshot jobs require Wasmtime with shared memory and WAT support";
	return nullptr;
#endif
}

bool WasmJobProgram::UsesSnapshot() const
{
#if defined(RECOIL_WASMTIME_AVAILABLE)
	return backend->fresh.snapshot != nullptr;
#else
	return false;
#endif
}

WasmJobProgram::SnapshotLock WasmJobProgram::PublishSnapshot(std::span<const std::uint8_t> bytes) const
{
#if defined(RECOIL_WASMTIME_AVAILABLE)
	if (UsesSnapshot() && bytes.size() <= WasmJobSnapshot::MAX_BYTES) {
		ZoneScopedN("Wasm::Jobs::PublishSnapshot");
		SnapshotLock lock(backend->snapshotMutex);
		auto* storage = wasmtime_sharedmemory_data(backend->fresh.snapshot);
		if (backend->fresh.privateMemoryPages) {
			// Direct loads may reach the zero padding. Clear any tail from a
			// larger publication before dispatch so even raw reads see no old data.
			const auto previous = Backend::Executable::SnapshotLength(storage);
			if (bytes.size() < previous)
				std::fill(storage + 4 + bytes.size(), storage + 4 + previous, 0);
		}
		for (unsigned i = 0; i < 4; ++i)
			storage[i] = static_cast<std::uint8_t>(bytes.size() >> (8 * i));
		std::copy(bytes.begin(), bytes.end(), storage + 4);
		return lock;
	}
#else
	(void)bytes;
#endif
	throw std::logic_error("Invalid snapshot publication");
}

WasmJobResult WasmJobProgram::Run(std::string_view exportName,
	std::span<const std::uint8_t> input, WasmJobTiming* timing, std::size_t maxOutputBytes,
	WasmJobInstanceMode mode, const SnapshotLock* snapshot,
	std::optional<std::span<std::uint8_t>> destination) const
{
	WasmJobResult result;
#if defined(RECOIL_WASMTIME_AVAILABLE)
	using namespace recoil::wasm::core;
	using Clock = std::chrono::steady_clock;
	const auto now = [timing] { return timing ? Clock::now() : Clock::time_point{}; };
	const auto start = now();
	const auto elapsed = [](auto a, auto b) {
		return std::chrono::duration_cast<std::chrono::nanoseconds>(b - a).count();
	};
	const auto fail = [&result](WasmJobStatus status, std::string diagnostic) {
		result.status = status;
		result.diagnostic = std::move(diagnostic);
		return result;
	};
	if (UsesSnapshot() && (!snapshot || !snapshot->owns_lock() || snapshot->mutex() != &backend->snapshotMutex))
		return fail(WasmJobStatus::InvalidExport, "Snapshot worker requires a joined snapshot batch");
	WASM_JOB_PROFILE_START(stages);
	WASM_JOB_PROFILE_STAGE(stages, "Wasm::Jobs::Setup");
	Backend::Slot* cached = nullptr;
	std::unique_lock<std::mutex> lease;
	if (mode == WasmJobInstanceMode::Reuse) {
		std::call_once(backend->reusableOnce, [&] {
			backend->reusable = std::make_unique<std::array<Backend::Slot, ThreadPool::MAX_THREADS>>();
		});
		auto& slot = (*backend->reusable)[ThreadPool::GetThreadNum()];
		// Foreground and background workers may share an index. Contended jobs
		// use a private instance rather than waiting or sharing mutable state.
		lease = std::unique_lock(slot.mutex, std::try_to_lock);
		if (lease.owns_lock()) {
			cached = &slot;
			if (slot.exportName != exportName) {
				slot.instance = {};
				slot.exportName = exportName;
			}
		}
	}
	// On any failure the checked-out store is destroyed. Only a completed
	// job returns an instance to its slot, after copying the result bytes.
	auto instance = cached ? std::move(cached->instance) : Backend::Instance{};
	WASM_JOB_PROFILE_TEARDOWN(stages);
	std::string error;
	if (!instance.store) {
		const auto* pooled = mode == WasmJobInstanceMode::Pooled && !UsesSnapshot() ? backend->Pooled() : nullptr;
		auto status = pooled ? pooled->Instantiate(instance, backend->config, error)
			: backend->fresh.Instantiate(instance, backend->config, error);
		// Unsupported modules/platforms and local pool capacity fall back to the
		// ordinary allocator. Both allocators give Wasm the same initial state.
		if (pooled && status == WasmJobStatus::RuntimeFailure) {
			instance = {};
			error.clear();
			status = backend->fresh.Instantiate(instance, backend->config, error);
		}
		if (status != WasmJobStatus::Ok)
			return fail(status, std::move(error));
		const wasm_valkind_t i32[] = {WASM_I32};
		const wasm_valkind_t twoI32[] = {WASM_I32, WASM_I32};
		const wasm_valkind_t i64[] = {WASM_I64};
		if (!instance.memory.BindFromInstance(instance.context, instance.handle, error) ||
			!instance.buffer.Resolve(instance.context, instance.handle, "SPRING_JOB_INPUT_BUFFER", 23, {}, i32, false, error) ||
			!instance.capacity.Resolve(instance.context, instance.handle, "SPRING_JOB_INPUT_CAPACITY", 25, {}, i32, false, error) ||
			!instance.work.Resolve(instance.context, instance.handle, exportName.data(), exportName.size(), twoI32, i64, false, error))
			return fail(WasmJobStatus::InvalidExport, std::move(error));
	} else if (backend->config.instructionFuel != 0) {
		// Core validation forbids a Wasm start function, so there is no
		// instantiation fuel to carry over to the next call.
		if (auto* failure = wasmtime_context_set_fuel(instance.context, backend->config.instructionFuel))
			return fail(WasmJobStatus::RuntimeFailure, ErrorMessage(failure));
	}
	auto* context = instance.context;
	auto& memory = instance.memory;
	std::array<wasmtime_val_raw_t, 2> slots{};
	if (!instance.buffer.Call(context, slots.data(), 1, error))
		return fail(WasmJobStatus::Trapped, error);
	const auto inputPointer = static_cast<std::uint32_t>(slots[0].i32);
	if (!instance.capacity.Call(context, slots.data(), 1, error))
		return fail(WasmJobStatus::Trapped, error);
	const auto inputCapacity = static_cast<std::uint32_t>(slots[0].i32);
	if (input.size() > inputCapacity || !memory.Contains(inputPointer, input.size()))
		return fail(WasmJobStatus::InputTooLarge, "Input exceeds job scratch buffer");
	const auto instantiated = now();
	WASM_JOB_PROFILE_STAGE(stages, "Wasm::Jobs::InputCopy");
	if (!memory.Write(inputPointer, input.data(), input.size()))
		return fail(WasmJobStatus::InputTooLarge, "Cannot copy job input");
	const auto copied = now();
	slots[0].i32 = static_cast<std::int32_t>(inputPointer);
	slots[1].i32 = static_cast<std::int32_t>(input.size());
	WASM_JOB_PROFILE_STAGE(stages, "Wasm::Jobs::Execute");
	if (!instance.work.Call(context, slots.data(), slots.size(), error))
		return fail(WasmJobStatus::Trapped, error);
	const auto dispatched = now();
	WASM_JOB_PROFILE_STAGE(stages, "Wasm::Jobs::OutputCopy");
	const auto packed = static_cast<std::uint64_t>(slots[0].i64);
	const auto outputPointer = static_cast<std::uint32_t>(packed);
	const auto outputBytes = static_cast<std::uint32_t>(packed >> 32);
	if (outputBytes > maxOutputBytes || outputBytes > backend->config.resultBytesLimit || outputBytes > 1024u * 1024u ||
		!memory.Contains(outputPointer, outputBytes))
		return fail(WasmJobStatus::InvalidOutput, "Job output range or byte limit exceeded");
	if (destination && outputBytes > destination->size())
		return fail(WasmJobStatus::InvalidOutput, "Job output exceeds its caller buffer");
	if (!destination)
		result.bytes.resize(outputBytes);
	auto* output = destination ? destination->data() : result.bytes.data();
	if (!memory.Read(outputPointer, output, outputBytes))
		return fail(WasmJobStatus::InvalidOutput, "Cannot copy job result");
	result.outputBytes = outputBytes;
	if (cached)
		cached->instance = std::move(instance);
	const auto finished = now();
	if (timing) {
		timing->instantiateNs = elapsed(start, instantiated);
		timing->inputCopyNs = elapsed(instantiated, copied);
		timing->dispatchNs = elapsed(copied, dispatched);
		timing->outputCopyNs = elapsed(dispatched, finished);
	}
#else
	result.status = WasmJobStatus::RuntimeFailure;
	result.diagnostic = "Wasmtime is unavailable";
#endif
	return result;
}
