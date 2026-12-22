/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "WasmInterface/core/host/WasmCoreValidation.h"
#include "NativeInterface/WasmSyncedContext.h"
#include "WasmInterface/runtime/WasmModuleManifest.h"
#include "wasm/generated/WasmCalloutRegistry.h"

// The WasmInterface unit-test target predates the production fast-Core path and
// does not yet compile WasmCoreValidation.cpp as a separate source. Include the
// implementation here so these policy tests exercise that exact validator.
// Normalize this into test/CMakeLists.txt when the test target is next edited
// from a normal checkout.
#include "WasmInterface/core/host/WasmCoreValidation.cpp"

namespace {

void AppendCoreLeb(std::vector<std::uint8_t>& bytes, std::uint64_t value)
{
	do {
		std::uint8_t byte = static_cast<std::uint8_t>(value & 0x7f);
		value >>= 7;
		if (value != 0)
			byte |= 0x80;
		bytes.push_back(byte);
	} while (value != 0);
}

void AppendCoreString(std::vector<std::uint8_t>& bytes, std::string_view value)
{
	AppendCoreLeb(bytes, value.size());
	bytes.insert(bytes.end(), value.begin(), value.end());
}

void AddCoreSection(std::vector<std::uint8_t>& module, std::uint8_t id,
	const std::vector<std::uint8_t>& payload)
{
	module.push_back(id);
	AppendCoreLeb(module, payload.size());
	module.insert(module.end(), payload.begin(), payload.end());
}

std::vector<std::uint8_t> CoreHeader()
{
	return {0x00, 'a', 's', 'm', 0x01, 0x00, 0x00, 0x00};
}

void AddCoreFunctionType(std::vector<std::uint8_t>& module,
	const std::vector<std::uint8_t>& params,
	const std::vector<std::uint8_t>& results)
{
	std::vector<std::uint8_t> payload;
	AppendCoreLeb(payload, 1);
	payload.push_back(0x60);
	AppendCoreLeb(payload, params.size());
	payload.insert(payload.end(), params.begin(), params.end());
	AppendCoreLeb(payload, results.size());
	payload.insert(payload.end(), results.begin(), results.end());
	AddCoreSection(module, 1, payload);
}

void AddCoreFunctionImport(std::vector<std::uint8_t>& module,
	std::string_view importModule, std::string_view name)
{
	std::vector<std::uint8_t> payload;
	AppendCoreLeb(payload, 1);
	AppendCoreString(payload, importModule);
	AppendCoreString(payload, name);
	payload.push_back(0); // function
	AppendCoreLeb(payload, 0); // type index
	AddCoreSection(module, 2, payload);
}

void AddCoreMemory(std::vector<std::uint8_t>& module, bool fixed, std::uint32_t pages = 1)
{
	std::vector<std::uint8_t> payload;
	AppendCoreLeb(payload, 1);
	if (fixed) {
		AppendCoreLeb(payload, 1); // has maximum
		AppendCoreLeb(payload, pages); // min pages
		AppendCoreLeb(payload, pages); // max pages
	} else {
		AppendCoreLeb(payload, 0); // no maximum
		AppendCoreLeb(payload, pages); // min pages
	}
	AddCoreSection(module, 5, payload);
}

void AddCoreMemoryExport(std::vector<std::uint8_t>& module)
{
	std::vector<std::uint8_t> payload;
	AppendCoreLeb(payload, 2);
	AppendCoreString(payload, "memory");
	payload.push_back(2); // memory
	AppendCoreLeb(payload, 0);
	AppendCoreString(payload, "SPRING_ENV_MASK");
	payload.push_back(0); // function
	AppendCoreLeb(payload, 0);
	AddCoreSection(module, 7, payload);
}

std::vector<std::uint8_t> MinimalCoreModule(bool fixedMemory, std::uint32_t memoryPages = 1)
{
	auto module = CoreHeader();
	AddCoreMemory(module, fixedMemory, memoryPages);
	AddCoreMemoryExport(module);
	return module;
}

} // namespace

TEST_CASE("Wasm module manifests parse deterministic declarations")
{
	const std::string text = R"(
# game-side declaration
	module(game-rules, LuaRules/wasm/game.wasm, rules-synced, 2)
	module(map-gaia, LuaGaia/wasm/map.wasm, gaia-unsynced, 0, 1.0.0)
      )";
	std::vector<WasmModuleDeclaration> declarations;
	std::string error;
	REQUIRE(WasmModuleManifest::Parse(text, declarations, error));
	REQUIRE(declarations.size() == 2);
	CHECK(declarations[0].name == "game-rules");
	CHECK(declarations[0].path == "LuaRules/wasm/game.wasm");
	CHECK(declarations[0].environment == WasmEnvironment::RulesSynced);
	CHECK(declarations[0].order == 2);
	CHECK(declarations[1].environment == WasmEnvironment::GaiaUnsynced);
	CHECK(declarations[0].interfaceVersion == "1.0.0");
	CHECK(declarations[1].interfaceVersion == "1.0.0");
}

TEST_CASE("All environment combines APIs without changing existing permissions")
{
	std::vector<WasmModuleDeclaration> declarations;
	std::string error;
	REQUIRE(WasmModuleManifest::Parse("module(editor, editor.wasm, all, 0)\n", declarations, error));
	REQUIRE(declarations.size() == 1);
	CHECK(declarations[0].environment == WasmEnvironment::All);
	CHECK(WasmEnvironmentMatrix::ApiMask(WasmEnvironment::All) == 127);
	CHECK_FALSE(WasmEnvironmentMatrix::Policy(WasmEnvironment::All).synced);
	CHECK(WasmEnvironmentMatrix::Policy(WasmEnvironment::All).permitsSimulationMutation);
	for (const auto& import: recoil::wasm::generated::kCallouts) {
		if (import.environmentMask != 0)
			CHECK(WasmEnvironmentMatrix::HasModule(WasmEnvironment::All, import.module));
	}
}

TEST_CASE("Wasm module manifests reject malformed and duplicate declarations")
{
	std::vector<WasmModuleDeclaration> declarations;
	std::string error;
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a, a.wasm, not-an-environment, 0)\n", declarations, error));
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a, a.wasm, rules-synced, 0)\nmodule(a, b.wasm, rules-synced, 1)\n",
		declarations, error));
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a, ../outside.wasm, rules-synced, 0)\n", declarations, error));
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a|unsafe, a.wasm, rules-synced, 0)\n", declarations, error));
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a, ./inside.wasm, rules-synced, 0)\n", declarations, error));
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a, a.wasm, rules-synced, 0, 1.0)\n", declarations, error));
	CHECK_FALSE(WasmModuleManifest::Parse(
		"module(a, a.wasm, rules-synced, 0, 1.0.0-alpha)\n", declarations, error));
	CHECK_FALSE(error.empty());
}

TEST_CASE("Wasm module manifests reject every host-path escape spelling")
{
	const std::vector<std::string> paths = {
		"/absolute.wasm",
		"\\absolute.wasm",
		"C:/absolute.wasm",
		"modules/../outside.wasm",
		"modules//inside.wasm",
		"modules/./inside.wasm",
		"modules\\inside.wasm",
	};
	for (const auto& path : paths) {
		std::vector<WasmModuleDeclaration> declarations;
		std::string error;
		CHECK_FALSE(WasmModuleManifest::Parse(
			"module(a, " + path + ", rules-synced, 0)\n", declarations, error));
		CHECK(error.find("outside the content archive") != std::string::npos);
	}
}

TEST_CASE("Wasm module manifests bound declaration count")
{
	std::string text;
	for (unsigned index = 0; index < 257; ++index)
		text += "module(module-" + std::to_string(index) +
			", modules/module.wasm, rules-synced, 0)\n";

	std::vector<WasmModuleDeclaration> declarations;
	std::string error;
	CHECK_FALSE(WasmModuleManifest::Parse(text, declarations, error));
	CHECK(error.find("more than 256") != std::string::npos);
}

TEST_CASE("Production Core ABI rejects ambient WASI even when legacy WASI is enabled")
{
	auto module = CoreHeader();
	AddCoreFunctionType(module, {}, {});
	AddCoreFunctionImport(module, "wasi_snapshot_preview1", "fd_write");
	AddCoreMemory(module, true);
	AddCoreMemoryExport(module);

	WasmRuntimeConfig config;
	config.allowWasi = true;
	const auto result = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK_FALSE(result.valid);
	CHECK(result.error.find("unknown or unavailable Core Wasm import") != std::string::npos);
}

TEST_CASE("Production Core ABI enforces import environment masks")
{
	auto module = CoreHeader();
	AddCoreFunctionType(module, {0x7f, 0x7f}, {0x7f}); // (name ptr, len) -> i32
	AddCoreFunctionImport(module, "spring:profiling", "get-timer");
	AddCoreMemory(module, true);
	AddCoreMemoryExport(module);

	WasmRuntimeConfig config;
	const auto synced = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK_FALSE(synced.valid);
	CHECK(synced.error.find("unknown or unavailable Core Wasm import") != std::string::npos);

	const auto unsynced = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesUnsynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK(unsynced.valid);
}

TEST_CASE("Production Core ABI keeps game data and output out of synced environments")
{
	WasmRuntimeConfig config;
	for (const auto& [name, params, result] : std::vector<std::tuple<std::string_view, std::vector<std::uint8_t>, std::uint8_t>>{
		{"game-data-write", {0x7f}, 0x7e},
		{"game-data-delete", {0x7f}, 0x7e},
		{"game-data-read", {0x7f, 0x7f}, 0x7f},
		{"game-data-list", {0x7f, 0x7f}, 0x7f},
		{"game-output-open", {0x7f, 0x7f}, 0x7e},
		{"game-output-write", {0x7f, 0x7f}, 0x7e},
		{"game-output-close", {0x7f}, 0x7e},
	}) {
		auto module = CoreHeader();
		AddCoreFunctionType(module, params, {result});
		AddCoreFunctionImport(module, "spring:vfs", name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);
		for (const WasmEnvironment synced : {WasmEnvironment::RulesSynced, WasmEnvironment::GaiaSynced}) {
			const auto refused = recoil::wasm::core::ValidateModule(module, synced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
			CHECK_FALSE(refused.valid);
			CHECK(refused.error.find("unknown or unavailable Core Wasm import") != std::string::npos);
		}
		for (const WasmEnvironment unsynced : {WasmEnvironment::RulesUnsynced, WasmEnvironment::UI}) {
			const auto taken = recoil::wasm::core::ValidateModule(module, unsynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
			CHECK(taken.valid);
		}
	}
}

TEST_CASE("Production Core ABI admits only reviewed synchronous callback imports in synced environments")
{
	WasmRuntimeConfig config;

	for (const auto& [importModule, name, params] : std::vector<std::tuple<std::string_view,
			std::string_view, std::vector<std::uint8_t>>>{
		{"spring:terrain-control", "set-height-map-func", {0x7f, 0x7f}},
		{"spring:terrain-control", "set-original-height-map-func", {0x7f, 0x7f}},
		{"spring:terrain-control", "set-smooth-mesh-func", {0x7f, 0x7f}},
		{"spring:system-control", "call-as-team", {0x7f, 0x7f, 0x7f}},
	}) {
		auto module = CoreHeader();
		AddCoreFunctionType(module, params, {0x7e}); // -> i64
		AddCoreFunctionImport(module, importModule, name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);

		const auto synced = recoil::wasm::core::ValidateModule(module,
			WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
		CHECK(synced.valid);

		const auto unsynced = recoil::wasm::core::ValidateModule(module,
			WasmEnvironment::RulesUnsynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
		CHECK_FALSE(unsynced.valid);
		CHECK(unsynced.error.find("unknown or unavailable Core Wasm import") != std::string::npos);
	}
}

TEST_CASE("Job imports validate both signatures in all environments")
{
	WasmRuntimeConfig config;
	for (const auto& [name, count]: std::vector<std::pair<std::string_view, int>>{{"submit", 4}, {"submit-to", 6}}) {
		auto module = CoreHeader();
		AddCoreFunctionType(module, std::vector<std::uint8_t>(count, 0x7f), {0x7e});
		AddCoreFunctionImport(module, "spring:jobs", name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);
		for (const auto environment: {WasmEnvironment::RulesSynced, WasmEnvironment::GaiaSynced,
			WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced, WasmEnvironment::UI,
			WasmEnvironment::Menu, WasmEnvironment::Intro, WasmEnvironment::All}) {
			const auto result = recoil::wasm::core::ValidateModule(module, environment,
				RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
			INFO(name << ": " << WasmEnvironmentMatrix::Name(environment));
			CHECK(result.valid);
			CHECK(WasmEnvironmentMatrix::HasModule(environment, "spring:jobs"));
		}
		module = CoreHeader();
		AddCoreFunctionType(module, std::vector<std::uint8_t>(count - 1, 0x7f), {0x7e});
		AddCoreFunctionImport(module, "spring:jobs", name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);
		CHECK_FALSE(recoil::wasm::core::ValidateModule(module, WasmEnvironment::RulesSynced,
			RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
	}
}

TEST_CASE("Render-target and shader imports validate in the menu and intro, unit draws do not")
{
	WasmRuntimeConfig config;
	const auto importing = [](std::string_view name, int params) {
		auto module = CoreHeader();
		AddCoreFunctionType(module, std::vector<std::uint8_t>(params, 0x7f), {0x7f});
		AddCoreFunctionImport(module, "spring:gfx", name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);
		return module;
	};
	for (const auto& [name, params]: std::vector<std::pair<std::string_view, int>>{
			{"render-to-texture", 4}, {"active-fbo", 5}, {"active-shader", 3}, {"begin-end", 3}}) {
		const auto module = importing(name, params);
		for (const auto environment: {WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced,
			WasmEnvironment::UI, WasmEnvironment::Menu, WasmEnvironment::Intro}) {
			INFO(name << ": " << WasmEnvironmentMatrix::Name(environment));
			CHECK(recoil::wasm::core::ValidateModule(module, environment,
				RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
		}
		CHECK_FALSE(recoil::wasm::core::ValidateModule(module, WasmEnvironment::RulesSynced,
			RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
	}
	const auto unit = importing("draw-func-at-unit", 4);
	CHECK(recoil::wasm::core::ValidateModule(unit, WasmEnvironment::UI,
		RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
	CHECK_FALSE(recoil::wasm::core::ValidateModule(unit, WasmEnvironment::Menu,
		RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
}

TEST_CASE("Local files are not for synced modules")
{
	WasmRuntimeConfig config;
	auto module = CoreHeader();
	AddCoreFunctionType(module, {0x7f, 0x7f}, {0x7f});
	AddCoreFunctionImport(module, "spring:vfs", "read-lua-table");
	AddCoreMemory(module, true);
	AddCoreMemoryExport(module);
	const auto valid = [&](WasmEnvironment environment) {
		return recoil::wasm::core::ValidateModule(module, environment,
			RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid;
	};
	for (const auto environment: {WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced,
		WasmEnvironment::UI, WasmEnvironment::Menu, WasmEnvironment::Intro}) {
		INFO(WasmEnvironmentMatrix::Name(environment));
		CHECK(valid(environment));
	}
	CHECK_FALSE(valid(WasmEnvironment::RulesSynced));
	CHECK_FALSE(valid(WasmEnvironment::GaiaSynced));
}

TEST_CASE("Checked desync timers validate full-width output-pointer signatures")
{
	WasmRuntimeConfig config;
	for (const auto name: {"try-get-timer", "try-get-timer-micros"}) {
		auto module = CoreHeader();
		AddCoreFunctionType(module, {0x7f}, {0x7f});
		AddCoreFunctionImport(module, "spring:desync", name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);
		for (const auto environment: {WasmEnvironment::RulesSynced, WasmEnvironment::GaiaSynced,
			WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced,
			WasmEnvironment::UI, WasmEnvironment::Menu, WasmEnvironment::Intro, WasmEnvironment::All}) {
			CHECK(recoil::wasm::core::ValidateModule(module, environment,
				RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
		}
		module = CoreHeader();
		AddCoreFunctionType(module, {}, {0x7e});
		AddCoreFunctionImport(module, "spring:desync", name);
		AddCoreMemory(module, true);
		AddCoreMemoryExport(module);
		CHECK_FALSE(recoil::wasm::core::ValidateModule(module, WasmEnvironment::RulesSynced,
			RECOIL_WASM_INTERFACE_VERSION_NUMBER, config).valid);
	}
}

TEST_CASE("Production Core ABI rejects start functions")
{
	auto module = MinimalCoreModule(true);
	AddCoreSection(module, 8, {0});

	WasmRuntimeConfig config;
	const auto result = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK_FALSE(result.valid);
	CHECK(result.error.find("does not allow a start function") != std::string::npos);
}

TEST_CASE("Production Core ABI requires fixed synced memory but permits unsynced growth")
{
	const auto growable = MinimalCoreModule(false);
	WasmRuntimeConfig config;

	const auto synced = recoil::wasm::core::ValidateModule(growable,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK_FALSE(synced.valid);
	CHECK(synced.error.find("synced Core Wasm memory must declare max == min") !=
		std::string::npos);

	const auto unsynced = recoil::wasm::core::ValidateModule(growable,
		WasmEnvironment::RulesUnsynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK(unsynced.valid);
}

TEST_CASE("Production Core ABI bounds module memory by the configured limit")
{
	const auto validate = [](std::uint32_t pages, const WasmRuntimeConfig& config) {
		return recoil::wasm::core::ValidateModule(MinimalCoreModule(true, pages),
			WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	};

	WasmRuntimeConfig config;
	CHECK(config.maxMemoryPages == 8192); // 512 MiB
	CHECK(validate(8192, config).valid);
	const auto tooLarge = validate(8193, config);
	CHECK_FALSE(tooLarge.valid);
	CHECK(tooLarge.error.find("exceeds the 512 MiB limit") != std::string::npos);

	config.maxMemoryPages = 2048; // modrules system.WasmMemoryLimit = 128
	CHECK(validate(2048, config).valid);
	CHECK_FALSE(validate(2049, config).valid);
}

TEST_CASE("Production Core ABI validates exact import signatures")
{
	// get-unit-def-id is (i32)->i64. Deliberately declare (i32)->i32.
	auto module = CoreHeader();
	AddCoreFunctionType(module, {0x7f}, {0x7f});
	AddCoreFunctionImport(module, "spring:units-info", "get-unit-def-id");
	AddCoreMemory(module, true);
	AddCoreMemoryExport(module);

	WasmRuntimeConfig config;
	const auto result = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	CHECK_FALSE(result.valid);
	CHECK(result.error.find("Core Wasm import signature mismatch") != std::string::npos);
}

TEST_CASE("Production Core ABI rejects an incompatible interface version")
{
	const auto module = MinimalCoreModule(true);
	WasmRuntimeConfig config;
	const auto result = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesSynced, "999.0.0", config);
	CHECK_FALSE(result.valid);
	CHECK(result.error.find("interface version") != std::string::npos);
}

TEST_CASE("Production Core ABI records validated module identity")
{
	const auto module = MinimalCoreModule(true);
	WasmRuntimeConfig config;
	const auto result = recoil::wasm::core::ValidateModule(module,
		WasmEnvironment::RulesSynced, RECOIL_WASM_INTERFACE_VERSION_NUMBER, config);
	REQUIRE(result.valid);
	CHECK(result.identity.byteSize == module.size());
	CHECK_FALSE(result.identity.sha512.empty());
	CHECK(result.imports.empty());
}

TEST_CASE("Synced Wasm player visibility excludes only local demo observers and restores nested worlds")
{
	using namespace WasmSyncedContext;
	CHECK_FALSE(Active());
	CHECK(PlayerVisible(true, false));
	{
		ScopedContext synced(true);
		CHECK(Active());
		CHECK_FALSE(PlayerVisible(true, false));
		CHECK(PlayerVisible(true, true));
		CHECK(PlayerVisible(false, false));
		{
			ScopedContext unsynced(false);
			CHECK_FALSE(Active());
			CHECK(PlayerVisible(true, false));
		}
		CHECK(Active());
		CHECK_FALSE(PlayerVisible(true, false));
	}
	CHECK_FALSE(Active());
	CHECK(PlayerVisible(true, false));
}
