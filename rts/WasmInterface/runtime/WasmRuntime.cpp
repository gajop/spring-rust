/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmRuntime.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <span>
#include <utility>

#include "System/Sync/SHA512.hpp"
#include "WasmNanSinks.h"
#include "wasm/generated/WasmCalloutRegistry.h"

#if defined(RECOIL_WASMTIME_AVAILABLE)
#include <wasmtime.h>
#endif

namespace {
	struct Reader {
		const std::vector<std::uint8_t>& bytes;
		std::size_t offset = 0;

		bool ReadByte(std::uint8_t& value)
		{
			if (offset >= bytes.size())
				return false;
			value = bytes[offset++];
			return true;
		}

		bool ReadLeb(std::uint64_t& value)
		{
			value = 0;
			for (unsigned shift = 0; shift < 64; shift += 7) {
				std::uint8_t byte = 0;
				if (!ReadByte(byte))
					return false;
				if (shift == 63 && byte > 1)
					return false;
				value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
				if ((byte & 0x80) == 0)
					return true;
			}
			return false;
		}

		bool ReadString(std::string& value)
		{
			std::uint64_t length = 0;
			if (!ReadLeb(length) || length > bytes.size() - offset)
				return false;
			value.assign(reinterpret_cast<const char*>(bytes.data() + offset), static_cast<std::size_t>(length));
			offset += static_cast<std::size_t>(length);
			return true;
		}
	};

	bool SkipLimits(Reader& reader, const WasmRuntimeConfig& config, bool memory, std::string& error)
	{
		std::uint64_t flags = 0;
		std::uint64_t minimum = 0;
		std::uint64_t maximum = 0;
		if (!reader.ReadLeb(flags) || !reader.ReadLeb(minimum)) {
			error = "truncated Wasm limits";
			return false;
		}
		if ((flags & ~0x03u) != 0) {
			error = "unsupported Wasm memory/table limit flags";
			return false;
		}
		if ((flags & 0x02) != 0 && !config.allowThreads) {
			error = "shared memory/threads are not allowed";
			return false;
		}
		if ((flags & 0x01) != 0) {
			if (!reader.ReadLeb(maximum)) {
				error = "truncated Wasm maximum";
				return false;
			}
			if (maximum < minimum) {
				error = "Wasm maximum is smaller than its minimum";
				return false;
			}
		}
		const auto limit = memory ? config.maxMemoryPages : config.maxTableElements;
		if (minimum > limit || ((flags & 0x01) != 0 && maximum > limit)) {
			error = "Wasm memory/table limit exceeds configured maximum";
			return false;
		}
		return true;
	}

	bool SkipImportDescription(Reader& reader, std::uint8_t kind,
		const WasmRuntimeConfig& config, std::string& error)
	{
		std::uint64_t ignored = 0;
		switch (kind) {
			case 0: // function
				return reader.ReadLeb(ignored);
			case 1: { // table
				std::uint8_t elementType = 0;
				return reader.ReadByte(elementType) && SkipLimits(reader, config, false, error);
			}
			case 2: // memory
				return SkipLimits(reader, config, true, error);
			case 3: { // global
				std::uint8_t valueType = 0;
				std::uint8_t mutability = 0;
				return reader.ReadByte(valueType) && reader.ReadByte(mutability);
			}
			case 4: { // exception tag
				std::uint8_t attribute = 0;
				return reader.ReadByte(attribute) && reader.ReadLeb(ignored);
			}
			default:
				error = "unknown Wasm import kind";
				return false;
		}
	}

	bool IsDeniedImport(std::string_view module, const WasmRuntimeConfig& config)
	{
		if (module == "wasi_snapshot_preview1" || module.starts_with("wasi"))
			return !config.allowWasi;
		const bool springImport = module == "spring" || module.starts_with("spring.");
		const bool recoilImport = module == "recoil" || module.starts_with("recoil.");
		return !(springImport || recoilImport);
	}

	bool IsAllowedCoreImport(std::string_view module, std::string_view field,
		std::uint8_t kind)
	{
		// Core Wasm is retained for the tiny compatibility/host-scalar path.  It
		// has exactly one registered host function; all other core imports must
		// fail validation before Wasmtime instantiation rather than becoming
		// linker traps after untrusted code has entered the runtime.
		return kind == 0 && module == "spring" && field == "add-i32";
	}

	std::string HashModule(const std::vector<std::uint8_t>& bytes)
	{
		sha512::raw_digest digest{};
		sha512::calc_digest(bytes, digest);
		return sha512::dump_digest(digest);
	}

	bool HasComponentVersion(const std::vector<std::uint8_t>& bytes)
	{
		return bytes.size() >= 8 && bytes[4] == 0x0d && bytes[5] == 0x00 &&
			bytes[6] == 0x01 && bytes[7] == 0x00;
	}

	struct ComponentBinaryReader {
		std::span<const std::uint8_t> bytes;
		std::size_t offset = 0;

		bool ReadByte(std::uint8_t& value)
		{
			if (offset >= bytes.size())
				return false;
			value = bytes[offset++];
			return true;
		}

		bool ReadLeb(std::uint64_t& value)
		{
			value = 0;
			for (unsigned shift = 0; shift < 64; shift += 7) {
				std::uint8_t byte = 0;
				if (!ReadByte(byte))
					return false;
				if (shift == 63 && byte > 1)
					return false;
				value |= static_cast<std::uint64_t>(byte & 0x7f) << shift;
				if ((byte & 0x80) == 0)
					return true;
			}
			return false;
		}
	};

	bool ValidateComponentBinaryNesting(std::span<const std::uint8_t> bytes,
		std::uint32_t maximum, std::string& error)
	{
		std::vector<std::pair<std::span<const std::uint8_t>, std::uint32_t>> pending;
		pending.emplace_back(bytes, 0);
		while (!pending.empty()) {
			const auto [component, depth] = pending.back();
			pending.pop_back();
			if (component.size() < 8 || component[0] != 0x00 || component[1] != 'a' ||
				component[2] != 's' || component[3] != 'm' || component[4] != 0x0d ||
				component[5] != 0x00 || component[6] != 0x01 || component[7] != 0x00) {
				error = "invalid nested Wasm Component Model binary";
				return false;
			}

			ComponentBinaryReader reader{component, 8};
			while (reader.offset < component.size()) {
				std::uint8_t sectionID = 0;
				std::uint64_t sectionSize = 0;
				if (!reader.ReadByte(sectionID) || !reader.ReadLeb(sectionSize) ||
					sectionSize > component.size() - reader.offset) {
					error = "invalid nested Wasm Component Model section";
					return false;
				}
				const auto payload = component.subspan(reader.offset,
					static_cast<std::size_t>(sectionSize));
				reader.offset += static_cast<std::size_t>(sectionSize);
				if (sectionID != 4)
					continue;
				if (depth >= maximum) {
					error = "Wasm Component Model nesting exceeds configured maximum";
					return false;
				}
				pending.emplace_back(payload, depth + 1);
			}
		}
		return true;
	}

#if defined(RECOIL_WASMTIME_AVAILABLE)
	std::string WasmtimeErrorMessage(wasmtime_error_t* error)
	{
		if (error == nullptr)
			return {};
		wasm_name_t message;
		wasmtime_error_message(error, &message);
		std::string result(message.data, message.size);
		wasm_name_delete(&message);
		wasmtime_error_delete(error);
		return result;
	}

	bool IsAllowedComponentImport(std::string_view name, const WasmRuntimeConfig& config)
	{
		if (name.starts_with(RECOIL_WASM_INTERFACE_PREFIX)) {
			const std::size_t version = name.rfind('@');
			return version != std::string_view::npos &&
				name.substr(version) == RECOIL_WASM_INTERFACE_VERSION &&
				version > RECOIL_WASM_INTERFACE_PREFIX.size() &&
				name.find('/', RECOIL_WASM_INTERFACE_PREFIX.size()) == std::string_view::npos;
		}
		return config.allowWasi && name.starts_with("wasi:");
	}

	std::string ComponentImportModule(std::string_view importName)
	{
		const std::size_t slash = importName.find_last_of('/');
		std::string module(importName.substr(slash == std::string_view::npos ? 0 : slash + 1));
		const std::size_t version = module.find('@');
		if (version != std::string::npos)
			module.resize(version);
	for (char& character : module) {
		if (character == '-')
			character = '_';
	}
	return std::string(recoil::wasm::generated::CanonicalModule(module));
}

	std::string ComponentImportFunction(std::string_view moduleName,
		std::string_view importName)
	{
		// WIT uses kebab-case, while the NativeInterface keeps its historical
		// spelling, including initialisms such as COB and ID.  Resolving through
		// the generated inventory preserves that canonical native spelling
		// instead of guessing it with a lossy Pascal-case conversion.
		for (const auto& descriptor : recoil::wasm::generated::kCallouts) {
			if (descriptor.module != moduleName)
				continue;
			std::string witName;
			witName.reserve(std::char_traits<char>::length(descriptor.name) + 4);
			for (std::size_t index = 0; descriptor.name[index] != '\0'; ++index) {
				const unsigned char character = static_cast<unsigned char>(descriptor.name[index]);
				const bool uppercase = std::isupper(character) != 0;
				const bool previousUppercase = index > 0 &&
					std::isupper(static_cast<unsigned char>(descriptor.name[index - 1])) != 0;
				const bool nextLowercase = descriptor.name[index + 1] != '\0' &&
					std::islower(static_cast<unsigned char>(descriptor.name[index + 1])) != 0;
				if (uppercase && index != 0 && (!previousUppercase || nextLowercase))
					witName.push_back('-');
				witName.push_back(static_cast<char>(std::tolower(character)));
			}
			if (witName == importName)
				return descriptor.name;
		}

		std::string function;
		bool uppercase = true;
		for (const char character : importName) {
			if (character == '-' || character == '_') {
				uppercase = true;
				continue;
			}
			if (uppercase) {
				function.push_back(static_cast<char>(std::toupper(
					static_cast<unsigned char>(character))));
				uppercase = false;
			} else {
				function.push_back(character);
			}
		}
		return function;
	}

	bool IsKnownComponentModule(std::string_view moduleName)
	{
		for (const auto& descriptor : recoil::wasm::generated::kCallouts) {
			if (moduleName == descriptor.module)
				return true;
		}
		return false;
	}

	const recoil::wasm::generated::CalloutDescriptor* FindComponentCallout(
		std::string_view moduleName, std::string_view functionName)
	{
		for (const auto& descriptor : recoil::wasm::generated::kCallouts) {
			if (moduleName == descriptor.module && functionName == descriptor.name)
				return &descriptor;
		}
		return nullptr;
	}

	bool ValidateComponentInterface(const wasmtime_component_item_t& item,
		std::string_view moduleName, WasmEnvironment environment,
		const WasmRuntimeConfig& config, wasm_engine_t* engine, std::string& error)
	{
		if (item.kind != WASMTIME_COMPONENT_ITEM_COMPONENT_INSTANCE ||
			item.of.component_instance == nullptr) {
			error = "Spring Component Model import is not an interface instance: " +
				std::string(moduleName);
			return false;
		}
		const auto* instanceType = item.of.component_instance;
		const std::size_t functionCount =
			wasmtime_component_instance_type_export_count(instanceType, engine);
		if (functionCount > config.maxImports) {
			error = "Spring Component Model interface function count exceeds configured maximum: " +
				std::string(moduleName);
			return false;
		}
		for (std::size_t index = 0; index < functionCount; ++index) {
			const char* name = nullptr;
			std::size_t nameLength = 0;
			wasmtime_component_item_t child{};
			if (!wasmtime_component_instance_type_export_nth(instanceType, engine, index, &name,
				&nameLength, &child)) {
				error = "Spring Component Model interface function reflection failed: " +
					std::string(moduleName);
				return false;
			}
			// Component interfaces also export their named records, enums,
			// variants, and resources.  Those are part of the type contract, not
			// callable host capabilities; only component functions can dispatch
			// into NativeInterface and therefore need callout inventory checks.
			if (child.kind != WASMTIME_COMPONENT_ITEM_COMPONENT_FUNC) {
				wasmtime_component_item_delete(&child);
				continue;
			}
			const std::string functionName = ComponentImportFunction(moduleName,
				{name, nameLength});
			const auto* descriptor = FindComponentCallout(moduleName, functionName);
#if defined(UNIT_TEST)
			if (descriptor == nullptr && config.allowUnregisteredComponentFunctionsForTesting) {
				wasmtime_component_item_delete(&child);
				continue;
			}
#endif
			if (descriptor == nullptr) {
				wasmtime_component_item_delete(&child);
				error = "Spring Component Model import names an unknown function: " +
					std::string(moduleName) + "." + functionName;
				return false;
			}
			const std::uint32_t environmentBit = WasmEnvironmentMatrix::ApiMask(environment);
			if ((descriptor->environmentMask & environmentBit) == 0) {
				wasmtime_component_item_delete(&child);
				error = "Spring Component Model import function is unavailable in environment " +
					std::string(WasmEnvironmentMatrix::Name(environment)) + ": " +
					std::string(moduleName) + "." + functionName;
				return false;
			}
			wasmtime_component_item_delete(&child);
		}
		return true;
	}

	bool ValidateComponentItemNesting(const wasmtime_component_item_t& item,
		wasm_engine_t* engine, std::uint32_t maximum, std::uint32_t depth,
		std::string& error);

	bool ValidateComponentTypeNesting(const wasmtime_component_type_t* type,
		wasm_engine_t* engine, std::uint32_t maximum, std::uint32_t depth,
		std::string& error)
	{
		const std::size_t importCount = wasmtime_component_type_import_count(type, engine);
		for (std::size_t index = 0; index < importCount; ++index) {
			const char* name = nullptr;
			std::size_t nameLength = 0;
			wasmtime_component_item_t item{};
			if (!wasmtime_component_type_import_nth(type, engine, index, &name, &nameLength, &item)) {
				error = "Wasm Component Model nested import reflection failed";
				return false;
			}
			(void)name;
			(void)nameLength;
			const bool valid = ValidateComponentItemNesting(item, engine, maximum, depth, error);
			wasmtime_component_item_delete(&item);
			if (!valid)
				return false;
		}
		const std::size_t exportCount = wasmtime_component_type_export_count(type, engine);
		for (std::size_t index = 0; index < exportCount; ++index) {
			const char* name = nullptr;
			std::size_t nameLength = 0;
			wasmtime_component_item_t item{};
			if (!wasmtime_component_type_export_nth(type, engine, index, &name, &nameLength, &item)) {
				error = "Wasm Component Model nested export reflection failed";
				return false;
			}
			(void)name;
			(void)nameLength;
			const bool valid = ValidateComponentItemNesting(item, engine, maximum, depth, error);
			wasmtime_component_item_delete(&item);
			if (!valid)
				return false;
		}
		return true;
	}

	bool ValidateComponentInstanceNesting(const wasmtime_component_instance_type_t* type,
		wasm_engine_t* engine, std::uint32_t maximum, std::uint32_t depth,
		std::string& error)
	{
		const std::size_t exportCount = wasmtime_component_instance_type_export_count(type, engine);
		for (std::size_t index = 0; index < exportCount; ++index) {
			const char* name = nullptr;
			std::size_t nameLength = 0;
			wasmtime_component_item_t item{};
			if (!wasmtime_component_instance_type_export_nth(type, engine, index,
				&name, &nameLength, &item)) {
				error = "Wasm Component Model nested instance reflection failed";
				return false;
			}
			(void)name;
			(void)nameLength;
			const bool valid = ValidateComponentItemNesting(item, engine, maximum, depth, error);
			wasmtime_component_item_delete(&item);
			if (!valid)
				return false;
		}
		return true;
	}

	bool ValidateComponentItemNesting(const wasmtime_component_item_t& item,
		wasm_engine_t* engine, std::uint32_t maximum, std::uint32_t depth,
		std::string& error)
	{
		if (item.kind != WASMTIME_COMPONENT_ITEM_COMPONENT &&
			item.kind != WASMTIME_COMPONENT_ITEM_COMPONENT_INSTANCE)
			return true;
		if (depth >= maximum) {
			error = "Wasm Component Model nesting exceeds configured maximum";
			return false;
		}
		if (item.kind == WASMTIME_COMPONENT_ITEM_COMPONENT)
			return ValidateComponentTypeNesting(item.of.component, engine, maximum, depth + 1, error);
		return ValidateComponentInstanceNesting(item.of.component_instance, engine,
			maximum, depth + 1, error);
	}

	bool ValidateComponentImports(const std::vector<std::uint8_t>& bytes,
		const WasmRuntimeConfig& config, WasmEnvironment environment, wasm_engine_t* engine,
		std::vector<std::string>& imports, std::string& error)
	{
		wasmtime_component_t* component = nullptr;
		if (wasmtime_error_t* compileError = wasmtime_component_new(engine, bytes.data(),
			bytes.size(), &component); compileError != nullptr) {
			error = "invalid Wasm Component Model binary: " + WasmtimeErrorMessage(compileError);
			return false;
		}
		if (!ValidateComponentBinaryNesting(bytes, config.maxComponentNesting, error)) {
			wasmtime_component_delete(component);
			return false;
		}
		auto* type = wasmtime_component_type(component);
		if (type == nullptr) {
			wasmtime_component_delete(component);
			error = "Wasm Component Model type reflection failed";
			return false;
		}
		const std::size_t importCount = wasmtime_component_type_import_count(type, engine);
		if (importCount > config.maxImports) {
			wasmtime_component_type_delete(type);
			wasmtime_component_delete(component);
			error = "Wasm Component Model import count exceeds configured maximum";
			return false;
		}
		const std::size_t exportCount = wasmtime_component_type_export_count(type, engine);
		if (exportCount > config.maxExports) {
			wasmtime_component_type_delete(type);
			wasmtime_component_delete(component);
			error = "Wasm Component Model export count exceeds configured maximum";
			return false;
		}
		if (!ValidateComponentTypeNesting(type, engine, config.maxComponentNesting, 0, error)) {
			wasmtime_component_type_delete(type);
			wasmtime_component_delete(component);
			return false;
		}
		for (std::size_t index = 0; index < importCount; ++index) {
			const char* name = nullptr;
			std::size_t nameLength = 0;
			wasmtime_component_item_t item{};
			if (!wasmtime_component_type_import_nth(type, engine, index, &name, &nameLength,
				&item)) {
				wasmtime_component_type_delete(type);
				wasmtime_component_delete(component);
				error = "Wasm Component Model import reflection failed";
				return false;
			}
			const std::string importName(name, nameLength);
			if (!IsAllowedComponentImport(importName, config)) {
				wasmtime_component_item_delete(&item);
				wasmtime_component_type_delete(type);
				wasmtime_component_delete(component);
				error = "Wasm Component Model import is outside the Spring capability boundary: " +
					importName;
				return false;
			}
			if (importName.starts_with(RECOIL_WASM_INTERFACE_PREFIX)) {
				const std::string moduleName = ComponentImportModule(importName);
				if (!IsKnownComponentModule(moduleName)) {
					wasmtime_component_item_delete(&item);
					wasmtime_component_type_delete(type);
					wasmtime_component_delete(component);
					error = "Wasm Component Model import names an unknown Spring module: " +
						moduleName;
					return false;
				}
				if (!WasmEnvironmentMatrix::HasModule(environment, moduleName)) {
					wasmtime_component_item_delete(&item);
					wasmtime_component_type_delete(type);
					wasmtime_component_delete(component);
					error = "Wasm Component Model import is unavailable in environment " +
						std::string(WasmEnvironmentMatrix::Name(environment)) + ": " + moduleName;
					return false;
				}
				if (!ValidateComponentInterface(item, moduleName, environment, config, engine, error)) {
					wasmtime_component_item_delete(&item);
					wasmtime_component_type_delete(type);
					wasmtime_component_delete(component);
					return false;
				}
			}
			wasmtime_component_item_delete(&item);
			imports.push_back(importName);
		}
		wasmtime_component_type_delete(type);
		wasmtime_component_delete(component);
		return true;
	}
#endif
}

struct WasmRuntime::BackendState {
#if defined(RECOIL_WASMTIME_AVAILABLE)
	// Handles on the process's shared engines (`SharedEngine`); each key names its configuration.
	wasm_engine_t* engine = nullptr;
	std::string engineKey;
	// Sinks mode compiles a module the rewrite does not model with this one.
	std::once_flag canonicalizingOnce;
	wasm_engine_t* canonicalizingEngine = nullptr;
	std::string canonicalizingKey;

	~BackendState()
	{
		if (engine != nullptr)
			wasm_engine_delete(engine);
		if (canonicalizingEngine != nullptr)
			wasm_engine_delete(canonicalizingEngine);
	}
#endif
};

namespace {
WasmNanCanonicalization NanCanonicalizationFromEnvironment()
{
	const char* value = std::getenv("SPRING_WASM_NAN_CANONICALIZATION");
	if (value == nullptr)
		return WasmNanCanonicalization::Sinks;
	const std::string_view mode(value);
	if (mode == "all" || mode == "1")
		return WasmNanCanonicalization::All;
	if (mode == "none" || mode == "0")
		return WasmNanCanonicalization::None;
	return WasmNanCanonicalization::Sinks;
}

std::string NanCanonicalizationName(WasmNanCanonicalization mode)
{
	switch (mode) {
		case WasmNanCanonicalization::Sinks: return recoil::wasm::NAN_SINKS_VERSION;
		case WasmNanCanonicalization::All: return "all";
		default: return "none";
	}
}

#if defined(RECOIL_WASMTIME_AVAILABLE)
wasm_engine_t* NewEngine(const WasmRuntimeConfig& config, bool canonicalizeAll, bool pooledJobs = false)
{
	wasm_config_t* wasmtimeConfig = wasm_config_new();
	if (wasmtimeConfig == nullptr)
		return nullptr;
	// Diagnostic-only opt-in: preserve JIT names and unwind metadata for perf.
	const char* profiling = std::getenv("SPRING_WASM_JITDUMP");
	if (profiling != nullptr && std::string_view(profiling) == "1") {
		wasmtime_config_profiler_set(wasmtimeConfig, WASMTIME_PROFILING_STRATEGY_JITDUMP);
		wasmtime_config_debug_info_set(wasmtimeConfig, true);
	}
	wasmtime_config_consume_fuel_set(wasmtimeConfig, config.instructionFuel != 0);
#if defined(__SANITIZE_THREAD__) && defined(WASMTIME_FEATURE_PARALLEL_COMPILATION)
	// The prebuilt Rust compiler transfers allocations through uninstrumented Rayon atomics.
	wasmtime_config_parallel_compilation_set(wasmtimeConfig, false);
#endif
	wasmtime_config_wasm_component_model_set(wasmtimeConfig, true);
	// Component canonical lowering can execute guest realloc while a host
	// import is active. Keep Wasmtime's native trap handler explicit here:
	// relying on the backend default lets a guest `unreachable` escape as
	// SIGILL on some C-API builds instead of becoming a call error.
	wasmtime_config_signals_based_traps_set(wasmtimeConfig, true);
	wasmtime_config_wasm_threads_set(wasmtimeConfig, config.allowThreads);
	wasmtime_config_shared_memory_set(wasmtimeConfig, config.allowThreads);
	// Explicit rather than Wasmtime's default: SIMD is a per-game choice.
	wasmtime_config_wasm_simd_set(wasmtimeConfig, config.allowSimd || config.allowRelaxedSimd);
	wasmtime_config_wasm_relaxed_simd_set(wasmtimeConfig, config.allowRelaxedSimd);
	wasmtime_config_wasm_relaxed_simd_deterministic_set(wasmtimeConfig, true);
	// Canonical NaN bits keep synced state the same on every architecture: on
	// every float result here, or only where they become visible (Sinks mode,
	// which rewrites synced modules before they are compiled).
	wasmtime_config_cranelift_nan_canonicalization_set(wasmtimeConfig, canonicalizeAll);
	wasmtime_config_wasm_multi_value_set(wasmtimeConfig, true);
	wasmtime_config_wasm_bulk_memory_set(wasmtimeConfig, true);
#if defined(WASMTIME_FEATURE_POOLING_ALLOCATOR)
	if (pooledJobs) {
		// Slots bound concurrent instances, not the number of jobs in a batch.
		// The native pool is capped at 32 threads including the caller.
		constexpr std::uint32_t slots = 64;
		auto* pool = wasmtime_pooling_allocation_config_new();
		wasmtime_pooling_allocation_config_total_core_instances_set(pool, slots);
		wasmtime_pooling_allocation_config_total_memories_set(pool, slots);
		wasmtime_pooling_allocation_config_total_tables_set(pool, slots);
		wasmtime_pooling_allocation_config_total_stacks_set(pool, 0);
		wasmtime_pooling_allocation_config_total_component_instances_set(pool, 0);
		wasmtime_pooling_allocation_config_max_memory_size_set(pool, std::size_t(config.maxMemoryPages) * 65536);
		wasmtime_pooling_allocation_config_table_elements_set(pool, config.maxTableElements);
		wasmtime_pooling_allocation_strategy_set(wasmtimeConfig, pool);
		wasmtime_pooling_allocation_config_delete(pool);
	}
#else
	(void)pooledJobs;
#endif
	return wasm_engine_new_with_config(wasmtimeConfig);
}

// What `NewEngine` configures from: engines with equal keys compile the same code.
std::string EngineKey(const WasmRuntimeConfig& config, bool canonicalizeAll)
{
	const char* profiling = std::getenv("SPRING_WASM_JITDUMP");
	return std::string("fuel=") + (config.instructionFuel != 0 ? "1" : "0") +
		";threads=" + (config.allowThreads ? "1" : "0") +
		";simd=" + (config.allowSimd || config.allowRelaxedSimd ? "1" : "0") +
		";relaxed-simd=" + (config.allowRelaxedSimd ? "1" : "0") +
		";nan-all=" + (canonicalizeAll ? "1" : "0") +
		";jitdump=" + (profiling != nullptr && std::string_view(profiling) == "1" ? "1" : "0");
}

// Engines and compiled modules outlive a match. A reload (a rematch from the menu, the next
// match of a batch) makes a new runtime with the same configuration and loads the same modules
// again: it shares the engine that compiled them and reuses their code instead of compiling it
// again, which takes seconds for a large module. Wasmtime engines and compiled modules are
// immutable and thread-safe; every load still makes its own store and instance, so no state
// carries from one match to the next. `SPRING_WASM_KEEP_COMPILED=0` compiles every load.
struct SharedCompilation {
	std::mutex mutex;
	std::map<std::string, wasm_engine_t*> engines;
	struct Module {
		std::string engineKey;
		// The bytes' hash, or the source the caller named them by.
		std::string hash;
		std::string note;
		wasmtime_module_t* module = nullptr;
		std::uint64_t used = 0;
	};
	std::vector<Module> modules;
	std::uint64_t clock = 0;
};

// The modules of one game (rules, its jobs, interface, look, loader) and a few more.
constexpr std::size_t KEPT_MODULES = 8;

// The key of an engine that shares no compiled code.
const std::string EMPTY_KEY;

bool KeepCompiled()
{
	const char* value = std::getenv("SPRING_WASM_KEEP_COMPILED");
	return value == nullptr || std::string_view(value) != "0";
}

// Compiled code kept on disk between runs, in WasmRuntimeConfig::compiledCacheDir: a run that
// loads a module an earlier run compiled maps that code instead of compiling it again (seconds
// for a large module, every launch). A file is named for what compiled it (the engine's
// configuration key, Wasmtime's version and the bytes' hash) and holds Wasmtime's own
// serialized module, which Wasmtime checks against the engine that maps it. Files end in .so:
// Lua may not write one (LuaIO::SafeWritePath) and Wasm modules write only their own output
// directory, so nothing a game runs can put code there. Written to a temporary file and renamed;
// the least recently used are deleted past DISK_CACHE_BYTES. `SPRING_WASM_DISK_CACHE=0` keeps none.
constexpr std::uintmax_t DISK_CACHE_BYTES = std::uintmax_t(512) << 20;

std::string DiskCachePath(const std::string& dir, const std::string& build, const std::string& engineKey,
	const std::string& hash)
{
	const char* value = std::getenv("SPRING_WASM_DISK_CACHE");
	if (dir.empty() || (value != nullptr && std::string_view(value) == "0"))
		return {};
	const std::string key = engineKey + ";wasmtime=" WASMTIME_VERSION ";build=" + build + ";" + hash;
	sha512::raw_digest digest{};
	sha512::calc_digest(std::vector<std::uint8_t>(key.begin(), key.end()), digest);
	return (std::filesystem::path(dir) / (sha512::dump_digest(digest).substr(0, 40) + ".so")).string();
}

// What the caller noted with a module's code (CompileModule's `note`), beside it: its name ends
// in .so as well, so nothing a game runs may write it.
std::string NotePath(const std::string& path)
{
	return path.substr(0, path.size() - 3) + ".note.so";
}

wasmtime_module_t* LoadCompiled(wasm_engine_t* engine, const std::string& path, std::string& note)
{
	std::error_code ec;
	if (path.empty() || !std::filesystem::is_regular_file(path, ec))
		return nullptr;
	note.clear();
	if (std::ifstream in(NotePath(path), std::ios::binary); in.is_open()) {
		note.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
		if (in.bad())
			return nullptr;
		std::filesystem::last_write_time(NotePath(path), std::filesystem::file_time_type::clock::now(), ec);
	}
	wasmtime_module_t* module = nullptr;
	if (wasmtime_error_t* failure = wasmtime_module_deserialize_file(engine, path.c_str(), &module)) {
		// Not this engine's (another Wasmtime build): compiled again and written over.
		wasmtime_error_delete(failure);
		return nullptr;
	}
	// The least recently used go first.
	std::filesystem::last_write_time(path, std::filesystem::file_time_type::clock::now(), ec);
	return module;
}

void TrimCompiled(const std::filesystem::path& dir)
{
	std::error_code ec;
	std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> files;
	std::uintmax_t total = 0;
	for (const auto& entry : std::filesystem::directory_iterator(dir, ec)) {
		if (!entry.is_regular_file(ec) || entry.path().extension() != ".so")
			continue;
		total += entry.file_size(ec);
		files.emplace_back(entry.last_write_time(ec), entry.path());
	}
	std::sort(files.begin(), files.end());
	for (const auto& [time, file] : files) {
		if (total <= DISK_CACHE_BYTES)
			break;
		const auto size = std::filesystem::file_size(file, ec);
		if (std::filesystem::remove(file, ec))
			total -= std::min(total, size);
	}
}

// `contents` written to `path` through a temporary file renamed over it.
bool WriteWhole(const std::string& path, const char* data, std::size_t size)
{
	static std::atomic<std::uint32_t> written{0};
	const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
	// Its last extension .so too: nothing a game runs may write it before the rename either.
	const std::string temporary = path + "." + std::to_string(stamp) + "-" +
		std::to_string(written++) + ".so";
	bool ok = false;
	{
		std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
		out.write(data, static_cast<std::streamsize>(size));
		ok = out.good();
	}
	std::error_code ec;
	if (ok)
		std::filesystem::rename(temporary, path, ec);
	if (!ok || ec)
		std::filesystem::remove(temporary, ec);
	return ok && !ec;
}

// Whether `path` now holds the module's code.
bool StoreCompiled(wasmtime_module_t* module, const std::string& path, const std::string& note)
{
	if (path.empty())
		return false;
	std::error_code ec;
	// The note first: code found without its note is not used.
	if (note.empty())
		std::filesystem::remove(NotePath(path), ec);
	else if (!WriteWhole(NotePath(path), note.data(), note.size()))
		return false;
	wasm_byte_vec_t blob;
	if (wasmtime_error_t* failure = wasmtime_module_serialize(module, &blob)) {
		wasmtime_error_delete(failure);
		return false;
	}
	const bool stored = WriteWhole(path, reinterpret_cast<const char*>(blob.data), blob.size);
	wasm_byte_vec_delete(&blob);
	TrimCompiled(std::filesystem::path(path).parent_path());
	return stored;
}

SharedCompilation& Shared()
{
	// Never destroyed: engines may still be referenced while statics are torn down at exit.
	static auto* shared = new SharedCompilation();
	return *shared;
}

// A handle on the shared engine for `key`, made on first use; the caller deletes the handle.
wasm_engine_t* SharedEngine(const std::string& key, const WasmRuntimeConfig& config, bool canonicalizeAll)
{
	if (!KeepCompiled())
		return NewEngine(config, canonicalizeAll);
	auto& shared = Shared();
	std::lock_guard<std::mutex> lock(shared.mutex);
	auto it = shared.engines.find(key);
	if (it == shared.engines.end()) {
		wasm_engine_t* engine = NewEngine(config, canonicalizeAll);
		if (engine == nullptr)
			return nullptr;
		it = shared.engines.emplace(key, engine).first;
	}
	return wasmtime_engine_clone(it->second);
}

struct CachedRewrite {
	bool ok = false;
	// Held by whoever compiles them, not here: a module's host asks for kept code
	// (WasmRuntime::FindCompiled) before it needs the bytes again.
	std::weak_ptr<const std::vector<std::uint8_t>> bytes;
	std::string error;
	recoil::wasm::NanSinkStats stats;
	double milliseconds = 0;
};
#endif
}

WasmRuntime::WasmRuntime(WasmRuntimeConfig config)
	: config(std::move(config))
	, nanCanonicalization(NanCanonicalizationFromEnvironment())
{
#if defined(RECOIL_WASMTIME_AVAILABLE)
	backendState = std::make_unique<BackendState>();
	const bool canonicalizeAll = nanCanonicalization == WasmNanCanonicalization::All;
	backendState->engineKey = EngineKey(this->config, canonicalizeAll);
	backendState->engine = SharedEngine(backendState->engineKey, this->config, canonicalizeAll);
	if (backendState->engine != nullptr)
		backend = WasmRuntimeBackend::WasmtimeComponentModel;
	else
		backendState.reset();
#else
	// The policy-only fallback is retained for source builds that deliberately
	// disable external runtime dependencies. It never executes guest code.
	backend = WasmRuntimeBackend::Unavailable;
#endif
}

void* WasmRuntime::NewPooledJobEngine(const WasmRuntimeConfig& config, bool canonicalizeAll)
{
#if defined(RECOIL_WASMTIME_AVAILABLE) && defined(WASMTIME_FEATURE_POOLING_ALLOCATOR)
	if (sizeof(void*) >= 8)
		return NewEngine(config, canonicalizeAll, true);
#endif
	return nullptr;
}

void* WasmRuntime::PrepareSyncedModule(const std::vector<std::uint8_t>& original,
	const std::string& sha512, std::shared_ptr<const std::vector<std::uint8_t>>& rewritten,
	std::string& note, bool& fallback) const
{
	rewritten.reset();
	fallback = false;
#if defined(RECOIL_WASMTIME_AVAILABLE)
	if (backendState == nullptr)
		return nullptr;
	if (nanCanonicalization != WasmNanCanonicalization::Sinks)
		return backendState->engine;
	// The rewrite is a pure function of the bytes: a load finds it here while an earlier one
	// still holds the bytes, and a module the rewrite does not model is not tried twice.
	static std::mutex cacheMutex;
	static std::map<std::string, std::shared_ptr<const CachedRewrite>> cache;
	std::shared_ptr<const CachedRewrite> entry;
	{
		std::lock_guard<std::mutex> lock(cacheMutex);
		if (const auto it = cache.find(sha512); it != cache.end()) {
			rewritten = it->second->bytes.lock();
			if (rewritten != nullptr || !it->second->ok)
				entry = it->second;
		}
	}
	if (entry == nullptr) {
		auto fresh = std::make_shared<CachedRewrite>();
		std::vector<std::uint8_t> bytes;
		const auto start = std::chrono::steady_clock::now();
		fresh->ok = recoil::wasm::CanonicalizeNanAtSinks(original, bytes, &fresh->stats, fresh->error);
		fresh->milliseconds = std::chrono::duration<double, std::milli>(
			std::chrono::steady_clock::now() - start).count();
		if (fresh->ok) {
			rewritten = std::make_shared<const std::vector<std::uint8_t>>(std::move(bytes));
			fresh->bytes = rewritten;
		}
		entry = fresh;
		std::lock_guard<std::mutex> lock(cacheMutex);
		if (cache.size() >= 16)
			cache.clear();
		cache.insert_or_assign(sha512, entry);
	}
	if (entry->ok) {
		char text[160];
		std::snprintf(text, sizeof(text), "NaN canonicalization at sinks (%s): %u checks for %u float "
			"results, rewritten in %.1f ms", recoil::wasm::NAN_SINKS_VERSION, entry->stats.Inserted(),
			entry->stats.arithmeticSites, entry->milliseconds);
		note = text;
		return backendState->engine;
	}
	fallback = true;
	note = "NaN canonicalization on every float operation for this module (the sink rewrite does "
		"not model it: " + entry->error + ")";
	std::call_once(backendState->canonicalizingOnce, [this] {
		backendState->canonicalizingKey = EngineKey(config, true);
		backendState->canonicalizingEngine = SharedEngine(backendState->canonicalizingKey, config, true);
	});
	return backendState->canonicalizingEngine;
#else
	(void)original;
	(void)sha512;
	(void)note;
	return nullptr;
#endif
}

WasmRuntime::~WasmRuntime() = default;

void* WasmRuntime::CompileModule(void* engine, const std::vector<std::uint8_t>& bytes,
	std::string& error, WasmCompiledFrom& from) const
{
	return CompileModule(engine, bytes, HashModule(bytes), {}, error, from);
}

void* WasmRuntime::FindCompiled(void* engine, const std::string& source, std::string& note,
	WasmCompiledFrom& from) const
{
	from = WasmCompiledFrom::Compiled;
	note.clear();
#if defined(RECOIL_WASMTIME_AVAILABLE)
	if (backendState == nullptr || engine == nullptr || !KeepCompiled())
		return nullptr;
	const std::string& engineKey = engine == backendState->engine ? backendState->engineKey :
		engine == backendState->canonicalizingEngine ? backendState->canonicalizingKey : EMPTY_KEY;
	if (engineKey.empty())
		return nullptr;
	auto& shared = Shared();
	{
		std::lock_guard<std::mutex> lock(shared.mutex);
		for (auto& kept : shared.modules) {
			if (kept.engineKey == engineKey && kept.hash == source) {
				kept.used = ++shared.clock;
				from = WasmCompiledFrom::Process;
				note = kept.note;
				return wasmtime_module_clone(kept.module);
			}
		}
	}
	const std::string cached = DiskCachePath(config.compiledCacheDir, config.compiledCacheBuild, engineKey, source);
	wasmtime_module_t* module = LoadCompiled(static_cast<wasm_engine_t*>(engine), cached, note);
	if (module == nullptr)
		return nullptr;
	from = WasmCompiledFrom::Disk;
	std::lock_guard<std::mutex> lock(shared.mutex);
	if (shared.modules.size() >= KEPT_MODULES) {
		const auto oldest = std::min_element(shared.modules.begin(), shared.modules.end(),
			[](const auto& a, const auto& b) { return a.used < b.used; });
		wasmtime_module_delete(oldest->module);
		shared.modules.erase(oldest);
	}
	shared.modules.push_back({engineKey, source, note, wasmtime_module_clone(module), ++shared.clock});
	return module;
#else
	(void)engine;
	(void)source;
	return nullptr;
#endif
}

void* WasmRuntime::CompileModule(void* engine, const std::vector<std::uint8_t>& bytes,
	const std::string& source, const std::string& note, std::string& error, WasmCompiledFrom& from) const
{
	from = WasmCompiledFrom::Compiled;
#if defined(RECOIL_WASMTIME_AVAILABLE)
	const auto compile = [&]() -> wasmtime_module_t* {
		wasmtime_module_t* module = nullptr;
		if (wasmtime_error_t* failure = wasmtime_module_new(static_cast<wasm_engine_t*>(engine),
				bytes.data(), bytes.size(), &module)) {
			error = WasmtimeErrorMessage(failure);
			return nullptr;
		}
		return module;
	};
	if (backendState == nullptr || engine == nullptr || !KeepCompiled())
		return compile();
	const std::string& engineKey = engine == backendState->engine ? backendState->engineKey :
		engine == backendState->canonicalizingEngine ? backendState->canonicalizingKey : EMPTY_KEY;
	if (engineKey.empty())
		return compile();
	std::string keptNote;
	if (void* kept = FindCompiled(engine, source, keptNote, from); kept != nullptr) {
		if (keptNote == note)
			return kept;
		// Kept with another note (an older file): compiled again and written over.
		wasmtime_module_delete(static_cast<wasmtime_module_t*>(kept));
		from = WasmCompiledFrom::Compiled;
	}
	wasmtime_module_t* module = compile();
	if (module == nullptr)
		return nullptr;
	// Freshly compiled code is private memory, 100 MiB for a game's modules, and the process keeps
	// it for the next match. The file just written holds the same code: mapped, as an earlier run's
	// is, only the pages that run are resident, and the system can drop them.
	const std::string stored = DiskCachePath(config.compiledCacheDir, config.compiledCacheBuild, engineKey, source);
	if (StoreCompiled(module, stored, note)) {
		std::string storedNote;
		wasmtime_module_t* mapped = LoadCompiled(static_cast<wasm_engine_t*>(engine), stored, storedNote);
		if (mapped != nullptr && storedNote == note)
			std::swap(module, mapped);
		if (mapped != nullptr)
			wasmtime_module_delete(mapped);
	}
	auto& shared = Shared();
	std::lock_guard<std::mutex> lock(shared.mutex);
	for (auto it = shared.modules.begin(); it != shared.modules.end(); ++it) {
		if (it->engineKey == engineKey && it->hash == source) {
			wasmtime_module_delete(it->module);
			shared.modules.erase(it);
			break;
		}
	}
	if (shared.modules.size() >= KEPT_MODULES) {
		const auto oldest = std::min_element(shared.modules.begin(), shared.modules.end(),
			[](const auto& a, const auto& b) { return a.used < b.used; });
		wasmtime_module_delete(oldest->module);
		shared.modules.erase(oldest);
	}
	shared.modules.push_back({engineKey, source, note, wasmtime_module_clone(module), ++shared.clock});
	return module;
#else
	(void)engine;
	(void)bytes;
	(void)source;
	(void)note;
	error = "Wasmtime is unavailable";
	return nullptr;
#endif
}

void* WasmRuntime::BackendEngine() const
{
#if defined(RECOIL_WASMTIME_AVAILABLE)
	return backendState != nullptr ? backendState->engine : nullptr;
#else
	return nullptr;
#endif
}

WasmValidationResult WasmRuntime::ValidateModule(const std::vector<std::uint8_t>& bytes,
	WasmEnvironment environment, std::string_view requestedWorld,
	std::string_view requestedInterfaceVersion) const
{
	WasmValidationResult result;
	result.identity.byteSize = bytes.size();
	result.identity.sha512 = HashModule(bytes);

	if (bytes.size() > config.maxModuleBytes) {
		result.error = "Wasm module exceeds configured byte limit";
		return result;
	}
	if (!WasmEnvironmentMatrix::IsRuntimeEnabled(environment)) {
		result.error = "requested Wasm execution environment is disabled";
		return result;
	}
	if (requestedWorld != WasmEnvironmentMatrix::Name(environment)) {
		result.error = "module world does not match its execution environment";
		return result;
	}
	if (requestedInterfaceVersion != RECOIL_WASM_INTERFACE_VERSION_NUMBER) {
		result.error = "unsupported Wasm interface version: " +
			std::string(requestedInterfaceVersion) +
			" (host supports " + std::string(RECOIL_WASM_INTERFACE_VERSION_NUMBER) + ")";
		return result;
	}
	if (bytes.size() < 8 || bytes[0] != 0x00 || bytes[1] != 'a' || bytes[2] != 's' || bytes[3] != 'm') {
		result.error = "invalid Wasm magic";
		return result;
	}
	if (!(bytes[4] == 0x01 && bytes[5] == 0x00 && bytes[6] == 0x00 && bytes[7] == 0x00) &&
		!HasComponentVersion(bytes)) {
		result.error = "unsupported Wasm core/component version";
		return result;
	}
	if (HasComponentVersion(bytes)) {
#if defined(RECOIL_WASMTIME_AVAILABLE)
		if (backendState == nullptr || backendState->engine == nullptr) {
			result.error = "Wasmtime Component Model backend is unavailable";
			return result;
		}
		if (!ValidateComponentImports(bytes, config, environment, backendState->engine, result.imports,
			result.error))
			return result;
#else
		result.error = "Wasmtime Component Model backend is unavailable";
		return result;
#endif
		result.valid = true;
		return result;
	}

	Reader moduleReader{bytes, 8};
	std::uint32_t sectionCount = 0;
	while (moduleReader.offset < bytes.size()) {
		if (++sectionCount > config.maxSections) {
			result.error = "Wasm module has too many sections";
			return result;
		}
		std::uint8_t sectionID = 0;
		std::uint64_t sectionSize = 0;
		if (!moduleReader.ReadByte(sectionID) || !moduleReader.ReadLeb(sectionSize) ||
			sectionSize > bytes.size() - moduleReader.offset) {
			result.error = "truncated Wasm section";
			return result;
		}
		const std::size_t sectionEnd = moduleReader.offset + static_cast<std::size_t>(sectionSize);
		Reader section{bytes, moduleReader.offset};
		if (sectionID == 0) {
			std::string customName;
			if (!section.ReadString(customName)) {
				result.error = "invalid Wasm custom section";
				return result;
			}
		} else if (sectionID == 2) {
			std::uint64_t importCount = 0;
			if (!section.ReadLeb(importCount) || importCount > config.maxImports) {
				result.error = "Wasm import count exceeds configured maximum";
				return result;
			}
			for (std::uint64_t index = 0; index < importCount; ++index) {
				std::string moduleName;
				std::string fieldName;
				std::uint8_t kind = 0;
				if (!section.ReadString(moduleName) || !section.ReadString(fieldName) ||
					!section.ReadByte(kind)) {
					result.error = "truncated Wasm import";
					return result;
				}
				if (IsDeniedImport(moduleName, config)) {
					result.error = "Wasm import is outside the Spring capability boundary: " + moduleName;
					return result;
				}
				if (!IsAllowedCoreImport(moduleName, fieldName, kind)) {
					result.error = "unknown or unsupported Wasm core import: " + moduleName + "." +
						fieldName;
					return result;
				}
				result.imports.push_back(moduleName + "." + fieldName);
				if (!SkipImportDescription(section, kind, config, result.error))
					return result;
			}
		} else if (sectionID == 4) {
			std::uint64_t tableCount = 0;
			if (!section.ReadLeb(tableCount)) {
				result.error = "truncated Wasm table section";
				return result;
			}
			for (std::uint64_t index = 0; index < tableCount; ++index) {
				std::uint8_t elementType = 0;
				if (!section.ReadByte(elementType) ||
					!SkipLimits(section, config, false, result.error))
					return result;
			}
		} else if (sectionID == 5) {
			std::uint64_t memoryCount = 0;
			if (!section.ReadLeb(memoryCount) || memoryCount > config.maxMemoryPages || memoryCount > 1) {
				result.error = "Wasm memory count exceeds configured policy";
				return result;
			}
			for (std::uint64_t index = 0; index < memoryCount; ++index) {
				if (!SkipLimits(section, config, true, result.error))
					return result;
			}
		} else if (sectionID == 7) {
			std::uint64_t exportCount = 0;
			if (!section.ReadLeb(exportCount) || exportCount > config.maxExports) {
				result.error = "Wasm export count exceeds configured maximum";
				return result;
			}
		}
		if (section.offset > sectionEnd) {
			result.error = "Wasm section parser overflow";
			return result;
		}
		moduleReader.offset = sectionEnd;
	}

	result.valid = true;
	return result;
}

bool WasmRuntime::CanDeserializeAot(std::string_view moduleHash,
	std::string_view runtimeConfigHash) const
{
	// The configuration flag is reserved for the future authenticated cache
	// implementation.  Accepting a hash pair alone would still permit an
	// unauthenticated native-code artifact to enter the process.
	(void)moduleHash;
	(void)runtimeConfigHash;
	return false;
}

std::string WasmNanCanonicalizationSetting()
{
	return NanCanonicalizationName(NanCanonicalizationFromEnvironment());
}

std::string WasmRuntime::ConfigurationIdentity() const
{
	return "wasmtime=" + std::string(RECOIL_WASMTIME_VERSION) +
		";component-model=1" +
		";module-bytes=" + std::to_string(config.maxModuleBytes) +
		";memory-pages=" + std::to_string(config.maxMemoryPages) +
		";table-elements=" + std::to_string(config.maxTableElements) +
		";resources=" + std::to_string(config.maxResources) +
		";imports=" + std::to_string(config.maxImports) +
		";exports=" + std::to_string(config.maxExports) +
		";sections=" + std::to_string(config.maxSections) +
		";component-nesting=" + std::to_string(config.maxComponentNesting) +
		";value-nodes=" + std::to_string(config.maxValueNodes) +
		";fuel=" + std::to_string(config.instructionFuel) +
		";host-work=" + std::to_string(config.hostWorkLimit) +
		";result-bytes=" + std::to_string(config.resultBytesLimit) +
		";threads=" + std::to_string(config.allowThreads ? 1 : 0) +
		";simd=" + std::to_string(config.allowSimd ? 1 : 0) +
		";relaxed-simd=" + std::to_string(config.allowRelaxedSimd ? 1 : 0) +
		";nan-canonicalization=" + NanCanonicalizationName(nanCanonicalization) +
		";wasi=" + std::to_string(config.allowWasi ? 1 : 0) +
		";aot=" + std::to_string(config.allowAotDeserialization ? 1 : 0)
#if defined(UNIT_TEST)
		+ ";test-component-functions=" + std::to_string(
			config.allowUnregisteredComponentFunctionsForTesting ? 1 : 0)
#endif
		;
}
