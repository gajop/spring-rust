/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>
#include <limits>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <wasmtime.h>

#include "NativeInterface/NativeInterface.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "NativeInterface/WeaponTargetsAnswer.h"
#include "System/SimRenderState.h"
#include "WasmCoreAbi.h"
#include "WasmCoreBindings.h"
#include "WasmCoreColumns.h"
#include "WasmResources.h"
#include "WasmCoreRegistry.h"
#include "generated/WasmCoreGeneratedRegistry.h"

#if !defined(RECOIL_WASM_CORE_GENERATED_REGISTRY)
#error "a menu module links the generated registry's imports too"
#endif

namespace WasmUiVisibility {
bool Active() { return false; }
ScopedContext::ScopedContext(bool) {}
ScopedContext::~ScopedContext() = default;
} // namespace WasmUiVisibility

namespace {

using recoil::wasm::core::HostState;
using recoil::wasm::core::RegisterColumnsImports;
using recoil::wasm::core::Status;
using recoil::wasm::core::UnpackI32Value;
using recoil::wasm::core::UnpackStatus;

constexpr std::int32_t COL_MASS = 22;
constexpr std::int32_t COL_CURRENT_COMMAND = 23;
constexpr std::int32_t COL_COMMAND_QUEUE = 24;
constexpr std::int32_t COL_PIECE_MATRIX = 26;
constexpr std::int32_t COL_WEAPON_RELOAD_FRAME = 27;
constexpr std::int32_t COL_WEAPON_RELOAD_TIME = 28;
constexpr std::uint8_t OPT_INTERNAL = 1u << 3;

const Error INVALID_UNIT{10, "invalid unit"};

struct MockState {
	std::array<CommandFFI, 4> queueStorage{};
	std::array<float, 5> paramsA{100.0f, 20.0f, 300.0f, 40.0f, 50.0f};
	std::array<float, 2> paramsB{42.0f, 99.0f};
};

MockState gMock;

struct FlyCall {
	std::int32_t unit;
	float values[6];
};
std::vector<FlyCall> gDirections;
std::vector<FlyCall> gVelocities;

void MockSetUnitDirection(const SetUnitDirectionQuery* query, SetUnitDirectionResult* result)
{
	result->error = query->unitID == 999 ? &INVALID_UNIT : nullptr;
	result->success = query->unitID != 999;
	gDirections.push_back({query->unitID, {query->frontDir.x, query->frontDir.y, query->frontDir.z,
		query->rightDir.x, query->rightDir.y, query->rightDir.z}});
}

void MockSetVelocity(const MoveCtrlFloat3Query* query, MoveCtrlResult* result)
{
	result->error = query->unitID == 999 ? &INVALID_UNIT : nullptr;
	result->success = query->unitID != 999;
	gVelocities.push_back({query->unitID, {query->value.x, query->value.y, query->value.z, 0, 0, 0}});
}

struct NearestCall {
	std::int32_t unit;
	float range;
	bool los;
};
std::vector<NearestCall> gNearest;

void MockGetUnitNearestEnemy(const GetUnitNearestEnemyQuery* query, GetUnitNearestEnemyResult* result)
{
	gNearest.push_back({query->unitID, query->range, query->options.useLOS});
	result->error = query->unitID == 999 ? &INVALID_UNIT : nullptr;
	result->unitID = query->unitID == 10 ? 20 : -1;
}

struct RulesCall {
	std::int32_t unit;
	std::string name;
	float value;
	std::int32_t los;
};
std::vector<RulesCall> gRules;

void MockSetUnitRulesParam(const SetUnitRulesParamQuery* query, SetUnitRulesParamResult* result)
{
	gRules.push_back({query->unitID, query->paramName, query->value.floatValue, query->los});
	result->error = query->unitID == 999 ? &INVALID_UNIT : nullptr;
	result->success = query->unitID != 999;
}

void MockGetUnitPieceMatrix(const GetUnitPieceMatrixQuery* query, GetUnitPieceMatrixResult* result)
{
	result->error = query->unitID == 999 || query->pieceNum < 1 ? &INVALID_UNIT : nullptr;
	for (int c = 0; c < 16; ++c)
		result->matrix.m[c] = float(query->unitID * 100 + query->pieceNum * 16 + c);
}

struct WeaponStateCall {
	std::int32_t unit;
	std::int32_t weapon;
	std::string key;
	float value;
};
std::vector<WeaponStateCall> gWeaponReads;
std::vector<WeaponStateCall> gWeaponWrites;

void MockGetUnitWeaponState(const GetUnitWeaponStateQuery* query, GetUnitWeaponStateResult* result)
{
	gWeaponReads.push_back({query->unitID, query->weaponNum, query->key, 0.0f});
	result->error = query->unitID == 999 || query->weaponNum < 1 ? &INVALID_UNIT : nullptr;
	result->state = {};
	result->state.reloadFrame = float(query->unitID * 10 + query->weaponNum);
	result->state.reloadTime = 0.5f * float(query->weaponNum);
}

void MockSetUnitWeaponState(const SetUnitWeaponStateQuery* query, SetUnitWeaponStateResult* result)
{
	gWeaponWrites.push_back({query->unitID, query->weaponNum, query->key, query->value});
	result->error = query->unitID == 999 ? &INVALID_UNIT : nullptr;
	result->success = query->unitID != 999;
}

std::vector<CusOperationQuery> gCusOperations;

void MockCusOperation(const CusOperationQuery* query, CusOperationResult* result)
{
	gCusOperations.push_back(*query);
	result->error = query->unitID == 999 ? &INVALID_UNIT : nullptr;
	result->value = 0;
	result->completed = query->unitID == 998 ? 0 : 1;
}

void MockGetUnitMass(const GetUnitMassQuery* query, GetUnitMassResult* result)
{
	result->error = nullptr;
	result->mass = 0.0f;
	switch (query->unitID) {
		case 10: result->mass = 1200.0f; return;
		case 11: result->mass = 6000.0f; return;
		case 12: result->mass = 350.5f; return;
		default: result->error = &INVALID_UNIT; return;
	}
}

void MockGetCommandQueue(const GetCommandQueueQuery* query, GetCommandQueueResult* result)
{
	result->error = nullptr;
	result->commands = nullptr;
	result->count = 0;

	if (query->unitID == 10) {
		// Front is an engine-internal order; second is a player move.
		gMock.queueStorage[0] = CommandFFI{20, OPT_INTERNAL, 11, 0, 0.0f, gMock.paramsB.data(), 1};
		gMock.queueStorage[1] = CommandFFI{10, 0, 77, 0, 0.0f, gMock.paramsA.data(), 3};
		result->count = std::min<std::uint32_t>(query->maxCommands, 2u);
		result->commands = gMock.queueStorage.data();
		return;
	}
	if (query->unitID == 11) {
		// Command with more than 3 params: planes hold leading 3 plus full paramCount.
		gMock.queueStorage[0] = CommandFFI{40, 16, 88, 0, 0.0f, gMock.paramsA.data(), 5};
		result->count = query->maxCommands > 0 ? 1u : 0u;
		result->commands = gMock.queueStorage.data();
		return;
	}
	if (query->unitID == 12) {
		// Valid unit with empty queue.
		return;
	}
	if (query->unitID == 13) {
		// Valid unit with CMD_STOP (cmdID = 0, no params).
		gMock.queueStorage[0] = CommandFFI{0, 0, 5, 0, 0.0f, nullptr, 0};
		result->count = query->maxCommands > 0 ? 1u : 0u;
		result->commands = gMock.queueStorage.data();
		return;
	}
	result->error = &INVALID_UNIT;
}

struct Fixture {
	UnitsInfoApi unitsInfo{};
	UnitsQueryApi unitsQuery{};
	UnitsCommandsApi unitsCommands{};
	UnitsWeaponsApi unitsWeapons{};
	LOSApi los{};
	MoveCtrlApi moveCtrl{};
	UnitControlApi unitControl{};
	SyncedCtrlApi syncedCtrl{};
	RulesParamsApi rulesParams{};
	UnitsPiecesApi unitsPieces{};
	CusApi cus{};
	NativeInterface native{};
	HostState state{};

	wasm_engine_t* engine = nullptr;
	wasmtime_store_t* store = nullptr;
	wasmtime_context_t* ctx = nullptr;
	wasmtime_module_t* module = nullptr;
	wasmtime_linker_t* linker = nullptr;
	wasmtime_instance_t instance{};
	wasmtime_memory_t memory{};
	wasmtime_func_t callGetUnits{};
	wasmtime_func_t callRead{};
	wasmtime_func_t callFly{};
	wasmtime_func_t callChanged{};
	wasmtime_func_t callNearest{};
	wasmtime_func_t callRules{};
	wasmtime_func_t callSetUnits{};
	wasmtime_func_t callCus{};

	// renderRestricted: the imports as SimRenderOverlap links them for a module that draws
	explicit Fixture(bool renderRestricted = false)
	{
		state.restrictRenderAccess = renderRestricted;
		unitsInfo.GetUnitMass = MockGetUnitMass;
		unitsCommands.GetCommandQueue = MockGetCommandQueue;
		unitControl.SetUnitDirection = MockSetUnitDirection;
		moveCtrl.SetVelocity = MockSetVelocity;
		syncedCtrl.unit = &unitControl;
		unitsQuery.GetUnitNearestEnemy = MockGetUnitNearestEnemy;
		rulesParams.SetUnitRulesParam = MockSetUnitRulesParam;
		unitsPieces.GetUnitPieceMatrix = MockGetUnitPieceMatrix;
		native.unitsPieces = &unitsPieces;
		unitsWeapons.GetUnitWeaponState = MockGetUnitWeaponState;
		unitControl.SetUnitWeaponState = MockSetUnitWeaponState;
		cus.Operation = MockCusOperation;
		native.cus = &cus;

		native.unitsInfo = &unitsInfo;
		native.unitsQuery = &unitsQuery;
		native.unitsCommands = &unitsCommands;
		native.unitsWeapons = &unitsWeapons;
		native.los = &los;
		native.moveCtrl = &moveCtrl;
		native.syncedCtrl = &syncedCtrl;
		native.rulesParams = &rulesParams;

		state.native = &native;
		state.environment = WasmEnvironment::RulesSynced;

		const std::string wat = R"(
			(module
				(import "spring:columns" "get-units"
					(func $get_units (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "read-units"
					(func $read_units (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "fly-units"
					(func $fly_units (param i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "units-changed"
					(func $units_changed (param i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "nearest-enemies"
					(func $nearest_enemies (param i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "set-units-rules-param"
					(func $set_units_rules_param (param i32 i32 i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "set-units"
					(func $set_units (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)))
				(import "spring:columns" "cus-operations"
					(func $cus_operations (param i32 i32 i32) (result i64)))
				(func (export "set") (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2 local.get 3
					local.get 4 local.get 5 local.get 6 local.get 7
					call $set_units)
				(func (export "cus") (param i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2
					call $cus_operations)
				(func (export "nearest") (param i32 i32 i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2 local.get 3 local.get 4
					call $nearest_enemies)
				(func (export "rules") (param i32 i32 i32 i32 i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2 local.get 3
					local.get 4 local.get 5 local.get 6
					call $set_units_rules_param)
				(memory (export "memory") 1)
				(func (export "read") (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2 local.get 3
					local.get 4 local.get 5 local.get 6 local.get 7
					call $read_units)
				(func (export "fly") (param i32 i32 i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2 local.get 3 local.get 4
					call $fly_units)
				(func (export "changed") (param i32 i32 i32 i32 i32) (result i64)
					local.get 0 local.get 1 local.get 2 local.get 3 local.get 4
					call $units_changed)
				(func (export "call") (param i32 i32 i32 i32 i32 i32 i32 i32) (result i64)
					local.get 0
					local.get 1
					local.get 2
					local.get 3
					local.get 4
					local.get 5
					local.get 6
					local.get 7
					call $get_units)
			)
		)";
		wasm_byte_vec_t wasmBytes{};
		REQUIRE(wasmtime_wat2wasm(wat.data(), wat.size(), &wasmBytes) == nullptr);

		engine = wasm_engine_new();
		REQUIRE(engine != nullptr);
		store = wasmtime_store_new(engine, nullptr, nullptr);
		ctx = wasmtime_store_context(store);
		REQUIRE(wasmtime_module_new(
			engine, reinterpret_cast<const std::uint8_t*>(wasmBytes.data), wasmBytes.size, &module) == nullptr);
		wasm_byte_vec_delete(&wasmBytes);

		linker = wasmtime_linker_new(engine);
		std::string error;
		REQUIRE(RegisterColumnsImports(linker, &state, error));

		wasm_trap_t* trap = nullptr;
		REQUIRE(wasmtime_linker_instantiate(linker, ctx, module, &instance, &trap) == nullptr);
		REQUIRE(trap == nullptr);

		wasmtime_extern_t ext{};
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "memory", 6, &ext));
		REQUIRE(ext.kind == WASMTIME_EXTERN_MEMORY);
		memory = ext.of.memory;

		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "call", 4, &ext));
		REQUIRE(ext.kind == WASMTIME_EXTERN_FUNC);
		callGetUnits = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "read", 4, &ext));
		callRead = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "fly", 3, &ext));
		callFly = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "changed", 7, &ext));
		callChanged = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "nearest", 7, &ext));
		callNearest = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "rules", 5, &ext));
		callRules = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "set", 3, &ext));
		callSetUnits = ext.of.func;
		REQUIRE(wasmtime_instance_export_get(ctx, &instance, "cus", 3, &ext));
		callCus = ext.of.func;
	}

	std::uint64_t Call(wasmtime_func_t& func, const std::vector<std::int32_t>& arguments)
	{
		std::vector<wasmtime_val_t> params(arguments.size());
		for (std::size_t i = 0; i < arguments.size(); ++i) {
			params[i].kind = WASMTIME_I32;
			params[i].of.i32 = arguments[i];
		}
		wasmtime_val_t results[1]{};
		wasm_trap_t* trap = nullptr;
		REQUIRE(wasmtime_func_call(ctx, &func, params.data(), params.size(), results, 1, &trap) == nullptr);
		REQUIRE(trap == nullptr);
		return static_cast<std::uint64_t>(results[0].of.i64);
	}

	void WriteF32s(std::uint32_t addr, const std::vector<float>& values)
	{
		if (!values.empty())
			std::memcpy(Mem() + addr, values.data(), values.size() * 4);
	}

	~Fixture()
	{
		if (linker) wasmtime_linker_delete(linker);
		if (module) wasmtime_module_delete(module);
		if (store) wasmtime_store_delete(store);
		if (engine) wasm_engine_delete(engine);
	}

	std::uint8_t* Mem() { return wasmtime_memory_data(ctx, &memory); }

	void WriteI32s(std::uint32_t addr, const std::vector<std::int32_t>& values)
	{
		if (!values.empty())
			std::memcpy(Mem() + addr, values.data(), values.size() * 4);
	}

	std::int32_t ReadI32(std::uint32_t addr)
	{
		std::int32_t v = 0;
		std::memcpy(&v, Mem() + addr, 4);
		return v;
	}

	float ReadF32(std::uint32_t addr)
	{
		float v = 0.0f;
		std::memcpy(&v, Mem() + addr, 4);
		return v;
	}

	std::uint64_t CallGetUnits(std::int32_t prop, std::uint32_t idsAddr, std::uint32_t count,
		std::uint32_t argsAddr, std::int32_t arg, std::uint32_t outAddr, std::uint32_t outBytes,
		std::uint32_t foundAddr)
	{
		wasmtime_val_t params[8]{};
		params[0].kind = WASMTIME_I32;
		params[0].of.i32 = prop;
		params[1].kind = WASMTIME_I32;
		params[1].of.i32 = static_cast<std::int32_t>(idsAddr);
		params[2].kind = WASMTIME_I32;
		params[2].of.i32 = static_cast<std::int32_t>(count);
		params[3].kind = WASMTIME_I32;
		params[3].of.i32 = static_cast<std::int32_t>(argsAddr);
		params[4].kind = WASMTIME_I32;
		params[4].of.i32 = arg;
		params[5].kind = WASMTIME_I32;
		params[5].of.i32 = static_cast<std::int32_t>(outAddr);
		params[6].kind = WASMTIME_I32;
		params[6].of.i32 = static_cast<std::int32_t>(outBytes);
		params[7].kind = WASMTIME_I32;
		params[7].of.i32 = static_cast<std::int32_t>(foundAddr);

		wasmtime_val_t results[1]{};
		wasm_trap_t* trap = nullptr;
		REQUIRE(wasmtime_func_call(ctx, &callGetUnits, params, 8, results, 1, &trap) == nullptr);
		REQUIRE(trap == nullptr);
		REQUIRE(results[0].kind == WASMTIME_I64);
		return static_cast<std::uint64_t>(results[0].of.i64);
	}
};

} // namespace

TEST_CASE("Wasm columns read unit mass and zero refused units", "[wasm][columns]")
{
	Fixture fx;
	const std::uint32_t idsAddr = 0x100;
	const std::uint32_t outAddr = 0x200;
	const std::uint32_t foundAddr = 0x300;
	fx.WriteI32s(idsAddr, {10, 999, 11, 12});

	const std::uint64_t packed = fx.CallGetUnits(COL_MASS, idsAddr, 4, 0, 0, outAddr, 16, foundAddr);
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	REQUIRE(UnpackI32Value(packed) == 3);

	CHECK(fx.ReadF32(outAddr + 0) == 1200.0f);
	CHECK(fx.ReadF32(outAddr + 4) == 0.0f);
	CHECK(fx.ReadF32(outAddr + 8) == 6000.0f);
	CHECK(fx.ReadF32(outAddr + 12) == 350.5f);
	CHECK(fx.Mem()[foundAddr + 0] == 1);
	CHECK(fx.Mem()[foundAddr + 1] == 0);
	CHECK(fx.Mem()[foundAddr + 2] == 1);
	CHECK(fx.Mem()[foundAddr + 3] == 1);
}

TEST_CASE("Wasm columns read current command with lookahead and leading parameter subset", "[wasm][columns]")
{
	Fixture fx;
	const std::uint32_t idsAddr = 0x100;
	const std::uint32_t argsAddr = 0x180;
	const std::uint32_t outAddr = 0x400;
	const std::uint32_t foundAddr = 0x800;
	// Units: 10 (internal + move), 11 (5-param cmd), 12 (empty queue), 13 (CMD_STOP), 999 (invalid)
	fx.WriteI32s(idsAddr, {10, 11, 12, 13, 999});

	SECTION("arg = 4 skips engine-internal orders")
	{
		const std::uint64_t packed = fx.CallGetUnits(
			COL_CURRENT_COMMAND, idsAddr, 5, 0, 4, outAddr, 5 * 8 * 4, foundAddr);
		REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
		REQUIRE(UnpackI32Value(packed) == 4);

		auto planeI32 = [&](std::uint32_t plane, std::uint32_t i) {
			return fx.ReadI32(outAddr + (plane * 5 + i) * 4);
		};
		auto planeF32 = [&](std::uint32_t plane, std::uint32_t i) {
			return fx.ReadF32(outAddr + (plane * 5 + i) * 4);
		};

		// Unit 10: skipped internal order, took move
		CHECK(fx.Mem()[foundAddr + 0] == 1);
		CHECK(planeI32(0, 0) == 1);
		CHECK(planeI32(1, 0) == 10);
		CHECK(planeI32(2, 0) == 0);
		CHECK(planeI32(3, 0) == 77);
		CHECK(planeI32(4, 0) == 3);
		CHECK(planeF32(5, 0) == 100.0f);
		CHECK(planeF32(6, 0) == 20.0f);
		CHECK(planeF32(7, 0) == 300.0f);

		// Unit 11: leading 3 parameters plus full count 5
		CHECK(fx.Mem()[foundAddr + 1] == 1);
		CHECK(planeI32(0, 1) == 1);
		CHECK(planeI32(1, 1) == 40);
		CHECK(planeI32(2, 1) == 16);
		CHECK(planeI32(3, 1) == 88);
		CHECK(planeI32(4, 1) == 5);
		CHECK(planeF32(5, 1) == 100.0f);
		CHECK(planeF32(6, 1) == 20.0f);
		CHECK(planeF32(7, 1) == 300.0f);

		// Unit 12: empty queue -> found=1, has_command=0
		CHECK(fx.Mem()[foundAddr + 2] == 1);
		CHECK(planeI32(0, 2) == 0);
		CHECK(planeI32(1, 2) == 0);
		CHECK(planeI32(4, 2) == 0);

		// Unit 13: CMD_STOP -> found=1, has_command=1, cmd_id=0
		CHECK(fx.Mem()[foundAddr + 3] == 1);
		CHECK(planeI32(0, 3) == 1);
		CHECK(planeI32(1, 3) == 0);
		CHECK(planeI32(3, 3) == 5);
		CHECK(planeI32(4, 3) == 0);

		// Unit 999: invalid -> found=0, zeroed
		CHECK(fx.Mem()[foundAddr + 4] == 0);
		CHECK(planeI32(0, 4) == 0);
	}

	SECTION("per-entry args allow slot-0 verbatim when <= 0")
	{
		fx.WriteI32s(idsAddr, {10, 10});
		fx.WriteI32s(argsAddr, {0, 4});
		const std::uint64_t packed = fx.CallGetUnits(
			COL_CURRENT_COMMAND, idsAddr, 2, argsAddr, 0, outAddr, 2 * 8 * 4, foundAddr);
		REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
		REQUIRE(UnpackI32Value(packed) == 2);
		CHECK(fx.ReadI32(outAddr + (1 * 2 + 0) * 4) == 20);
		CHECK(fx.ReadI32(outAddr + (2 * 2 + 0) * 4) == OPT_INTERNAL);
		CHECK(fx.ReadI32(outAddr + (1 * 2 + 1) * 4) == 10);
	}

	SECTION("buffer overflow and out of bounds return expected statuses")
	{
		const std::uint64_t overflow = fx.CallGetUnits(
			COL_CURRENT_COMMAND, idsAddr, 2, 0, 4, outAddr, 2 * 8 * 4 - 4, 0);
		CHECK(UnpackStatus(overflow) == static_cast<std::int32_t>(Status::BufferOverflow));
		CHECK(UnpackI32Value(overflow) == 2 * 8 * 4);

		const std::uint64_t oob = fx.CallGetUnits(
			COL_MASS, 0xFFF8, 4, 0, 0, outAddr, 16, 0);
		CHECK(UnpackStatus(oob) == static_cast<std::int32_t>(Status::OutOfBounds));
	}
}

TEST_CASE("Wasm read-units reads several properties of each unit in one call", "[wasm][columns]")
{
	Fixture fx;
	const std::uint32_t idsAddr = 0x100;
	const std::uint32_t outAddr = 0x400;
	const std::uint32_t foundAddr = 0x2000;
	fx.WriteI32s(idsAddr, {10, 999, 12});
	const std::int32_t fields = (1 << COL_MASS) | (1 << COL_COMMAND_QUEUE);
	// mass: 1 plane; queue with arg 2: 1 + 2 * 10 planes
	const std::uint32_t planes = 1 + 21;

	const std::uint64_t small = fx.Call(fx.callRead, {fields, 0x100, 3, 0, 2, 0x400, 4, 0});
	CHECK(UnpackStatus(small) == static_cast<std::int32_t>(Status::BufferOverflow));
	CHECK(UnpackI32Value(small) == static_cast<std::int32_t>(planes * 3 * 4));

	const std::uint64_t packed = fx.Call(fx.callRead,
		{fields, static_cast<std::int32_t>(idsAddr), 3, 0, 2, static_cast<std::int32_t>(outAddr),
			static_cast<std::int32_t>(planes * 3 * 4), static_cast<std::int32_t>(foundAddr)});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);

	auto i32 = [&](std::uint32_t plane, std::uint32_t i) { return fx.ReadI32(outAddr + (plane * 3 + i) * 4); };
	auto f32 = [&](std::uint32_t plane, std::uint32_t i) { return fx.ReadF32(outAddr + (plane * 3 + i) * 4); };
	CHECK(f32(0, 0) == 1200.0f);
	CHECK(f32(0, 2) == 350.5f);
	CHECK(fx.ReadI32(foundAddr + 0) == fields);
	CHECK(fx.ReadI32(foundAddr + 4) == 0);
	CHECK(fx.ReadI32(foundAddr + 8) == fields);

	// unit 10: the internal order then the move, as they are
	CHECK(i32(1, 0) == 2);
	CHECK(i32(2, 0) == 20);
	CHECK(i32(3, 0) == OPT_INTERNAL);
	CHECK(i32(4, 0) == 11);
	CHECK(i32(5, 0) == 1);
	CHECK(f32(6, 0) == 42.0f);
	CHECK(i32(12, 0) == 10);
	CHECK(i32(14, 0) == 77);
	CHECK(i32(15, 0) == 3);
	CHECK(f32(16, 0) == 100.0f);
	CHECK(f32(18, 0) == 300.0f);
	CHECK(f32(19, 0) == 0.0f);
	// unit 12: an empty queue
	CHECK(i32(1, 2) == 0);

	// a write-only property, an unknown one and per-entry args with the queue are refused
	CHECK(UnpackStatus(fx.Call(fx.callRead, {1 << 21, 0x100, 3, 0, 0, 0x400, 4096, 0})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
	CHECK(UnpackStatus(fx.Call(fx.callRead, {1 << 30, 0x100, 3, 0, 0, 0x400, 4096, 0})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
	CHECK(UnpackStatus(fx.Call(fx.callRead, {1 << COL_COMMAND_QUEUE, 0x100, 3, 0x180, 0, 0x400, 4096, 0})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
}

TEST_CASE("Wasm fly-units runs the per-unit setters without the engine's direct access", "[wasm][columns]")
{
	Fixture fx;
	gDirections.clear();
	gVelocities.clear();
	fx.WriteI32s(0x100, {10, 999});
	// planes: front x, y, z, right x, y, z
	fx.WriteF32s(0x200, {0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f});
	fx.WriteF32s(0x300, {3.0f, 4.0f, 0.5f, 0.5f, -1.0f, -1.0f});

	const std::uint64_t packed = fx.Call(fx.callFly, {0x100, 2, 0x200, 0x300, 0x400});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 1);
	CHECK(fx.Mem()[0x400] == (1 | 4));
	CHECK(fx.Mem()[0x401] == 0);
	REQUIRE(gDirections.size() == 2);
	CHECK(gDirections[0].unit == 10);
	CHECK(gDirections[0].values[2] == 1.0f);
	CHECK(gDirections[0].values[3] == 1.0f);
	REQUIRE(gVelocities.size() == 2);
	CHECK(gVelocities[0].values[0] == 3.0f);
	CHECK(gVelocities[0].values[1] == 0.5f);
	CHECK(gVelocities[0].values[2] == -1.0f);

	CHECK(UnpackStatus(fx.Call(fx.callFly, {0x100, 2, 0, 0, 0})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
}

TEST_CASE("Wasm units-changed reports a lost history without the engine's change log", "[wasm][columns]")
{
	Fixture fx;
	const std::uint64_t start = 0;
	std::memcpy(fx.Mem() + 0x100, &start, 8);
	const std::uint64_t packed = fx.Call(fx.callChanged, {0x100, 31, 0x200, 0x300, 16});
	CHECK(UnpackStatus(packed) == static_cast<std::int32_t>(Status::InvalidState));
	std::uint64_t cursor = 1;
	std::memcpy(&cursor, fx.Mem() + 0x100, 8);
	// 0, which no log issues: the next read starts afresh
	CHECK(cursor == 0);
}

TEST_CASE("Wasm nearest-enemies runs the per-unit query without the engine's direct access", "[wasm][columns]")
{
	Fixture fx;
	gNearest.clear();
	fx.WriteI32s(0x100, {10, 999, 11});
	fx.WriteF32s(0x200, {500.0f, 600.0f, 700.0f});
	const std::uint64_t packed = fx.Call(fx.callNearest, {0x100, 3, 0x200, 1, 0x300});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 1);
	CHECK(fx.ReadI32(0x300) == 20);
	CHECK(fx.ReadI32(0x304) == -1);
	CHECK(fx.ReadI32(0x308) == -1);
	REQUIRE(gNearest.size() == 3);
	CHECK(gNearest[2].unit == 11);
	CHECK(gNearest[2].range == 700.0f);
	CHECK(gNearest[2].los);

	CHECK(UnpackStatus(fx.Call(fx.callNearest, {0x100, 3, 0x200, 8, 0x300})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
}

TEST_CASE("Wasm set-units-rules-param runs the per-unit setter without the engine's direct access", "[wasm][columns]")
{
	Fixture fx;
	gRules.clear();
	const char name[] = "fleet_group";
	std::memcpy(fx.Mem() + 0x80, name, sizeof(name) - 1);
	fx.WriteI32s(0x100, {10, 999, 11});
	fx.WriteF32s(0x200, {1.0f, 2.0f, 3.5f});
	const std::uint64_t packed =
		fx.Call(fx.callRules, {0x80, std::int32_t(sizeof(name) - 1), 0x100, 3, 0x200, 4, 0x300});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);
	CHECK(fx.Mem()[0x300] == 1);
	CHECK(fx.Mem()[0x301] == 0);
	CHECK(fx.Mem()[0x302] == 1);
	REQUIRE(gRules.size() == 3);
	CHECK(gRules[2].unit == 11);
	CHECK(gRules[2].name == "fleet_group");
	CHECK(gRules[2].value == 3.5f);
	CHECK(gRules[2].los == 4);
}

TEST_CASE("Wasm columns read a piece matrix per entry", "[wasm][columns]")
{
	Fixture fx;
	fx.WriteI32s(0x100, {10, 999, 11});
	fx.WriteI32s(0x140, {2, 1, 3});
	const std::uint64_t packed = fx.CallGetUnits(COL_PIECE_MATRIX, 0x100, 3, 0x140, 0, 0x200, 3 * 16 * 4, 0x400);
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);
	CHECK(fx.Mem()[0x401] == 0);
	// planar: component c of entry i at (c * count + i)
	CHECK(fx.ReadF32(0x200 + (0 * 3 + 0) * 4) == 1032.0f);
	CHECK(fx.ReadF32(0x200 + (15 * 3 + 2) * 4) == 1100.0f + 48.0f + 15.0f);
}

TEST_CASE("Wasm columns read and write weapon reloads through the per-unit weapon state calls", "[wasm][columns]")
{
	Fixture fx;
	gWeaponReads.clear();
	gWeaponWrites.clear();
	fx.WriteI32s(0x100, {10, 999, 11});
	fx.WriteI32s(0x140, {2, 1, 3});
	std::uint64_t packed = fx.CallGetUnits(COL_WEAPON_RELOAD_FRAME, 0x100, 3, 0x140, 0, 0x200, 3 * 4, 0x400);
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);
	CHECK(fx.ReadF32(0x200) == 102.0f);
	CHECK(fx.Mem()[0x401] == 0);
	CHECK(fx.ReadF32(0x208) == 113.0f);
	REQUIRE(gWeaponReads.size() == 3);
	CHECK(gWeaponReads[0].key == "reloadFrame");
	CHECK(gWeaponReads[2].weapon == 3);

	packed = fx.CallGetUnits(COL_WEAPON_RELOAD_TIME, 0x100, 3, 0, 2, 0x200, 3 * 4, 0x400);
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(fx.ReadF32(0x208) == 1.0f);
	CHECK(gWeaponReads.back().key == "reloadTime");

	// set-units: the setter with each entry's weapon and value, in order
	fx.WriteF32s(0x200, {300.0f, 301.0f, 302.0f});
	packed = fx.Call(fx.callSetUnits, {COL_WEAPON_RELOAD_FRAME, 0x100, 3, 0x140, 0, 0x200, 3 * 4, 0x400});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);
	REQUIRE(gWeaponWrites.size() == 3);
	CHECK(gWeaponWrites[0].unit == 10);
	CHECK(gWeaponWrites[0].weapon == 2);
	CHECK(gWeaponWrites[0].key == "reloadFrame");
	CHECK(gWeaponWrites[2].value == 302.0f);
	packed = fx.Call(fx.callSetUnits, {COL_WEAPON_RELOAD_TIME, 0x100, 1, 0, 1, 0x200, 4, 0});
	CHECK(UnpackI32Value(packed) == 1);
	CHECK(gWeaponWrites.back().key == "reloadTime");
}

TEST_CASE("Wasm cus-operations runs each operation in order and reports each", "[wasm][columns]")
{
	Fixture fx;
	gCusOperations.clear();
	std::vector<std::int32_t> words;
	for (const std::int32_t unit : {10, 999, 998, 11}) {
		const float first = 1.5f, second = 2.5f, third = 3.5f;
		std::int32_t f[3];
		std::memcpy(&f[0], &first, 4);
		std::memcpy(&f[1], &second, 4);
		std::memcpy(&f[2], &third, 4);
		for (const std::int32_t word : {unit, 7, 2, 4, 1, 0, 0, f[0], f[1], f[2]})
			words.push_back(word);
	}
	fx.WriteI32s(0x100, words);
	const std::uint64_t packed = fx.Call(fx.callCus, {0x100, 4, 0x400});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);
	REQUIRE(gCusOperations.size() == 4);
	CHECK(gCusOperations[3].unitID == 11);
	CHECK(gCusOperations[0].instanceID == 7u);
	CHECK(gCusOperations[0].operation == 2u);
	CHECK(gCusOperations[0].piece == 4);
	CHECK(gCusOperations[0].first == 1.5f);
	CHECK(gCusOperations[0].third == 3.5f);
	CHECK(fx.ReadI32(0x400) == 0);
	CHECK(fx.ReadI32(0x404) == 10);
	CHECK(fx.ReadI32(0x408) != 0);
	CHECK(fx.ReadI32(0x40c) == 0);

	// without statuses: stops at the first failure (unit 999), nothing after it runs
	CHECK(UnpackI32Value(fx.Call(fx.callCus, {0x100, 1, 0})) == 1);
	gCusOperations.clear();
	CHECK(UnpackI32Value(fx.Call(fx.callCus, {0x100, 4, 0})) == 1);
	CHECK(gCusOperations.size() == 2);
}


namespace {

// The native interface's ColumnsApi through the fixture's per-unit tables, for the duration.
struct NativeHost {
	explicit NativeHost(Fixture& fx) { recoil::wasm::core::columns::SetNativeHost(&fx.native); }
	~NativeHost() { recoil::wasm::core::columns::SetNativeHost(nullptr); }
};

std::int32_t Code(const ColumnsResult& result) { return result.error == nullptr ? 0 : result.error->code; }

} // namespace

TEST_CASE("Native columns answer as the Wasm imports do: get-units, read-units, set-units", "[wasm][columns][native]")
{
	Fixture fx;
	{
		// no game: every call refuses
		ColumnsUnitsQuery query{};
		ColumnsResult result{};
		COLUMNS_API.GetUnits(&query, &result);
		CHECK(Code(result) == static_cast<std::int32_t>(Status::NotAvailable));
	}
	NativeHost host(fx);

	// mass, through the same per-unit call as the Wasm import, the same bytes out
	const std::vector<std::int32_t> ids{10, 999, 11, 12};
	fx.WriteI32s(0x100, ids);
	const std::uint64_t packed = fx.CallGetUnits(COL_MASS, 0x100, 4, 0, 0, 0x200, 16, 0x300);
	std::vector<std::uint32_t> values(4, 0xdeadbeef);
	std::vector<std::uint8_t> found(4, 7);
	ColumnsUnitsQuery get{COL_MASS, ids.data(), 4, nullptr, 0, values.data(), 4, found.data()};
	ColumnsResult result{};
	COLUMNS_API.GetUnits(&get, &result);
	REQUIRE(result.error == nullptr);
	CHECK(static_cast<std::int32_t>(result.count) == UnpackI32Value(packed));
	CHECK(std::memcmp(values.data(), fx.Mem() + 0x200, 16) == 0);
	CHECK(std::memcmp(found.data(), fx.Mem() + 0x300, 4) == 0);

	// too small: the values it needs
	get.valueCount = 3;
	COLUMNS_API.GetUnits(&get, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::BufferOverflow));
	CHECK(result.count == 4);
	get.property = 21; // set only
	get.valueCount = 64;
	COLUMNS_API.GetUnits(&get, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::InvalidArgument));

	// read-units: mass and two queue entries, the same planes and found bits
	const std::vector<std::int32_t> readIds{10, 999, 12};
	fx.WriteI32s(0x100, readIds);
	const std::int32_t fields = (1 << COL_MASS) | (1 << COL_COMMAND_QUEUE);
	const std::uint32_t planes = 1 + 21;
	const std::uint64_t read = fx.Call(fx.callRead,
		{fields, 0x100, 3, 0, 2, 0x400, static_cast<std::int32_t>(planes * 3 * 4), 0x2000});
	std::vector<std::uint32_t> out(planes * 3, 0xdeadbeef);
	std::vector<std::uint32_t> bits(3, 0xdeadbeef);
	ColumnsReadUnitsQuery readQuery{static_cast<std::uint32_t>(fields), readIds.data(), 3, nullptr, 2, out.data(),
		planes * 3, bits.data()};
	COLUMNS_API.ReadUnits(&readQuery, &result);
	REQUIRE(result.error == nullptr);
	CHECK(static_cast<std::int32_t>(result.count) == UnpackI32Value(read));
	CHECK(std::memcmp(out.data(), fx.Mem() + 0x400, planes * 3 * 4) == 0);
	CHECK(std::memcmp(bits.data(), fx.Mem() + 0x2000, 12) == 0);
	readQuery.outCount = 4;
	COLUMNS_API.ReadUnits(&readQuery, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::BufferOverflow));
	CHECK(result.count == planes * 3);

	// set-units: the setter with each entry's weapon and value, in order
	gWeaponWrites.clear();
	const std::vector<std::int32_t> weapons{2, 1, 3};
	const std::vector<float> frames{300.0f, 301.0f, 302.0f};
	std::vector<std::uint8_t> done(3, 7);
	const std::vector<std::int32_t> setIds{10, 999, 11};
	std::vector<std::uint32_t> frameBits(3);
	std::memcpy(frameBits.data(), frames.data(), 12);
	ColumnsUnitsQuery set{COL_WEAPON_RELOAD_FRAME, setIds.data(), 3, weapons.data(), 0, frameBits.data(), 3,
		done.data()};
	// a write: from a synced module's callin
	recoil::wasm::core::columns::NativeCallerScope synced(true);
	COLUMNS_API.SetUnits(&set, &result);
	REQUIRE(result.error == nullptr);
	CHECK(result.count == 2);
	CHECK(done == std::vector<std::uint8_t>{1, 0, 1});
	REQUIRE(gWeaponWrites.size() == 3);
	CHECK(gWeaponWrites[0].weapon == 2);
	CHECK(gWeaponWrites[2].value == 302.0f);
}

TEST_CASE("Native columns answer as the Wasm imports do: fly, rules params, nearest, changed, cus", "[wasm][columns][native]")
{
	Fixture fx;
	NativeHost host(fx);
	ColumnsResult result{};
	// the synced-only calls: from a synced module's callin
	recoil::wasm::core::columns::NativeCallerScope synced(true);

	gDirections.clear();
	gVelocities.clear();
	const std::vector<std::int32_t> ids{10, 999};
	const std::vector<float> directions{0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f};
	const std::vector<float> velocities{3.0f, 4.0f, 0.5f, 0.5f, -1.0f, -1.0f};
	std::vector<std::uint8_t> done(2, 7);
	ColumnsFlyUnitsQuery fly{ids.data(), 2, directions.data(), velocities.data(), done.data()};
	COLUMNS_API.FlyUnits(&fly, &result);
	REQUIRE(result.error == nullptr);
	CHECK(result.count == 1);
	CHECK(done == std::vector<std::uint8_t>{1 | 4, 0});
	REQUIRE(gDirections.size() == 2);
	CHECK(gDirections[0].values[2] == 1.0f);
	REQUIRE(gVelocities.size() == 2);
	CHECK(gVelocities[0].values[1] == 0.5f);
	fly.directions = nullptr;
	fly.velocities = nullptr;
	COLUMNS_API.FlyUnits(&fly, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::InvalidArgument));

	gRules.clear();
	const std::string name = "fleet_group";
	const std::vector<std::int32_t> ruleIds{10, 999, 11};
	const std::vector<float> ruleValues{1.0f, 2.0f, 3.5f};
	std::vector<std::uint8_t> ruleDone(3, 7);
	ColumnsSetRulesParamQuery rules{name.data(), static_cast<std::uint32_t>(name.size()), ruleIds.data(), 3,
		ruleValues.data(), 4, ruleDone.data()};
	COLUMNS_API.SetUnitsRulesParam(&rules, &result);
	REQUIRE(result.error == nullptr);
	CHECK(result.count == 2);
	CHECK(ruleDone == std::vector<std::uint8_t>{1, 0, 1});
	REQUIRE(gRules.size() == 3);
	CHECK(gRules[2].name == "fleet_group");
	CHECK(gRules[2].los == 4);

	gNearest.clear();
	const std::vector<std::int32_t> nearIds{10, 999, 11};
	const std::vector<float> ranges{500.0f, 600.0f, 700.0f};
	std::vector<std::int32_t> enemies(3, 7);
	ColumnsNearestEnemiesQuery nearest{nearIds.data(), 3, ranges.data(), 1, enemies.data()};
	COLUMNS_API.NearestEnemies(&nearest, &result);
	REQUIRE(result.error == nullptr);
	CHECK(result.count == 1);
	CHECK(enemies == std::vector<std::int32_t>{20, -1, -1});
	CHECK(gNearest.size() == 3);

	// without the engine's change log: the history is lost, the cursor the reserved 0
	std::uint64_t cursor = 9;
	std::vector<std::int32_t> changed(16);
	ColumnsUnitsChangedQuery changes{&cursor, 31, changed.data(), nullptr, 16};
	COLUMNS_API.UnitsChanged(&changes, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::InvalidState));
	CHECK(cursor == 0);

	gCusOperations.clear();
	std::vector<std::uint32_t> records;
	for (const std::int32_t unit : {10, 999, 998, 11}) {
		const float values[3] = {1.5f, 2.5f, 3.5f};
		std::uint32_t f[3];
		std::memcpy(f, values, sizeof(f));
		for (const std::uint32_t word : {std::uint32_t(unit), 7u, 2u, 4u, 1u, 0u, 0u, f[0], f[1], f[2]})
			records.push_back(word);
	}
	std::vector<std::int32_t> statuses(4, 7);
	ColumnsCusOperationsQuery cus{records.data(), 4, statuses.data()};
	COLUMNS_API.CusOperations(&cus, &result);
	REQUIRE(result.error == nullptr);
	CHECK(result.count == 2);
	REQUIRE(gCusOperations.size() == 4);
	CHECK(gCusOperations[0].third == 3.5f);
	CHECK(statuses[0] == 0);
	CHECK(statuses[1] == 10);
	CHECK(statuses[2] != 0);
	CHECK(statuses[3] == 0);

	// without statuses the batch stops at the first failure, as the scalar calls do
	for (const std::uint32_t failing : {0u, 1u}) {
		gCusOperations.clear();
		std::vector<std::uint32_t> stopping(records);
		stopping[0] = failing == 0 ? 999u : 10u;
		stopping[10] = failing == 0 ? 10u : 998u;
		stopping[20] = 11u;
		ColumnsCusOperationsQuery unstated{stopping.data(), 4, nullptr};
		COLUMNS_API.CusOperations(&unstated, &result);
		REQUIRE(result.error == nullptr);
		CHECK(result.count == failing);
		CHECK(gCusOperations.size() == failing + 1);
	}
}

TEST_CASE("Wasm and native fly-units refuse what the direct access refuses, without the setters", "[wasm][columns][native]")
{
	Fixture fx;
	NativeHost host(fx);
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float inf = std::numeric_limits<float>::infinity();
	// entries: a unit heading; front (0, 0, 2), off unit length (the setter would normalise it);
	// a NaN in the front; a unit heading with a velocity holding a NaN, then an infinity; a
	// velocity (1e30, 0, 0), finite but its speed is not; a valid neighbour after it; then front
	// and right both (0, 1, 0), and antiparallel, each of unit length (no up axis), their
	// velocities still set
	const std::vector<std::int32_t> ids{10, 11, 12, 13, 14, 15, 16, 17, 18};
	const std::vector<float> directions{
		0.0f, 0.0f, nan, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, // front x
		0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, // front y
		1.0f, 2.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, // front z
		1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.0f, 0.0f, // right x
		0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, -1.0f, // right y
		0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, // right z
	};
	const std::vector<float> velocities{
		1.0f, 1.0f, 1.0f, nan, 1.0f, 1e30f, 2.0f, 1.0f, 1.0f,
		0.0f, 0.0f, 0.0f, 0.0f, inf, 0.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
	};
	const auto expect = [&](const std::vector<std::uint8_t>& done) {
		CHECK(done == std::vector<std::uint8_t>{1 | 4, 4, 4, 1, 1, 1, 1 | 4, 4, 4});
		std::vector<std::int32_t> headed, moved;
		for (const FlyCall& call: gDirections)
			headed.push_back(call.unit);
		for (const FlyCall& call: gVelocities)
			moved.push_back(call.unit);
		CHECK(headed == std::vector<std::int32_t>{10, 13, 14, 15, 16});
		CHECK(moved == std::vector<std::int32_t>{10, 11, 12, 16, 17, 18});
	};

	gDirections.clear();
	gVelocities.clear();
	fx.WriteI32s(0x100, ids);
	fx.WriteF32s(0x200, directions);
	fx.WriteF32s(0x400, velocities);
	const std::uint64_t packed = fx.Call(fx.callFly, {0x100, 9, 0x200, 0x400, 0x600});
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 2);
	expect(std::vector<std::uint8_t>(fx.Mem() + 0x600, fx.Mem() + 0x609));

	gDirections.clear();
	gVelocities.clear();
	std::vector<std::uint8_t> done(9, 0xff);
	ColumnsFlyUnitsQuery fly{ids.data(), 9, directions.data(), velocities.data(), done.data()};
	ColumnsResult result{};
	recoil::wasm::core::columns::NativeCallerScope synced(true);
	COLUMNS_API.FlyUnits(&fly, &result);
	REQUIRE(result.error == nullptr);
	CHECK(result.count == 2);
	expect(done);
}

TEST_CASE("Wasm and native refuse a rules parameter name holding a NUL", "[wasm][columns][native]")
{
	Fixture fx;
	NativeHost host(fx);
	recoil::wasm::core::columns::NativeCallerScope synced(true);
	gRules.clear();
	const char name[] = "phase\0old";
	const std::int32_t bytes = sizeof(name) - 1;
	std::memcpy(fx.Mem() + 0x80, name, bytes);
	fx.WriteI32s(0x100, {10});
	fx.WriteF32s(0x200, {2.0f});
	CHECK(UnpackStatus(fx.Call(fx.callRules, {0x80, bytes, 0x100, 1, 0x200, 4, 0x300})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
	CHECK(gRules.empty());

	const std::int32_t id = 10;
	const float value = 2.0f;
	ColumnsSetRulesParamQuery rules{name, static_cast<std::uint32_t>(bytes), &id, 1, &value, 4, nullptr};
	ColumnsResult result{};
	COLUMNS_API.SetUnitsRulesParam(&rules, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::InvalidArgument));
	CHECK(gRules.empty());

	// the prefix alone is a name
	CHECK(UnpackStatus(fx.Call(fx.callRules, {0x80, 5, 0x100, 1, 0x200, 4, 0x300})) ==
		static_cast<std::int32_t>(Status::Ok));
	REQUIRE(gRules.size() == 1);
	CHECK(gRules[0].name == "phase");
}

TEST_CASE("Wasm rules parameter names are bounds checked before they are copied", "[wasm][columns]")
{
	Fixture fx;
	gRules.clear();
	fx.WriteI32s(0x100, {10});
	// a name far longer than the module's one page of memory, in a call of no entries
	for (const std::int32_t length : {0x7fffffff, -1, 0x10000}) {
		CHECK(UnpackStatus(fx.Call(fx.callRules, {0x80, length, 0x100, 0, 0x200, 4, 0})) ==
			static_cast<std::int32_t>(Status::OutOfBounds));
	}
	CHECK(gRules.empty());
	// a count over the limit is refused before the name is read at all
	CHECK(UnpackStatus(fx.Call(fx.callRules, {0x80, 0x7fffffff, 0x100, 0x7fffffff, 0x200, 4, 0})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
}

TEST_CASE("Wasm rules parameter names are charged on their length before they are scanned", "[wasm][columns]")
{
	Fixture fx;
	gRules.clear();
	WasmExecutionBudget budget(0, 100000, 1 << 20);
	fx.state.budget = &budget;
	// an in-bounds name of 0xC000 bytes ending in a NUL, in calls of no entries: refused, and
	// charged for its bytes (0xC000 / 64 units) on top of the import's base unit
	constexpr std::int32_t length = 0xC000;
	std::memset(fx.Mem() + 0x1000, 'a', length);
	fx.Mem()[0x1000 + length - 1] = 0;
	const std::uint64_t nameWork = length / 64;
	std::uint64_t before = budget.HostWork();
	CHECK(UnpackStatus(fx.Call(fx.callRules, {0x1000, length, 0x100, 0, 0x200, 4, 0})) ==
		static_cast<std::int32_t>(Status::InvalidArgument));
	CHECK(budget.HostWork() - before == 1 + nameWork);
	// a valid name with an output span out of memory: refused before anything is copied or charged
	fx.Mem()[0x1000 + length - 1] = 'a';
	before = budget.HostWork();
	CHECK(UnpackStatus(fx.Call(fx.callRules, {0x1000, length, 0x100, 1, 0x7fffff00, 4, 0})) ==
		static_cast<std::int32_t>(Status::OutOfBounds));
	CHECK(budget.HostWork() - before == 1);
	CHECK(gRules.empty());
	fx.state.budget = nullptr;
}

TEST_CASE("Wasm columns read no piece matrix from a host without the pieces table", "[wasm][columns]")
{
	Fixture fx;
	fx.native.unitsPieces = nullptr;
	fx.WriteI32s(0x100, {10, 11});
	fx.WriteI32s(0x140, {2, 1});
	const std::uint64_t packed = fx.CallGetUnits(COL_PIECE_MATRIX, 0x100, 2, 0x140, 0, 0x200, 2 * 16 * 4, 0x400);
	REQUIRE(UnpackStatus(packed) == static_cast<std::int32_t>(Status::Ok));
	CHECK(UnpackI32Value(packed) == 0);
	CHECK(fx.Mem()[0x400] == 0);
	CHECK(fx.Mem()[0x401] == 0);
}

namespace {

// a change log stand-in: whether, and how often, a call reached the log
int gChangedReads = 0;
bool FakeActive() { return true; }
int FakeChanged(std::uint64_t, std::uint32_t, std::int32_t*, std::uint32_t*, std::uint32_t, std::uint32_t& count,
	std::uint64_t& next)
{
	++gChangedReads;
	count = 0;
	next = 42;
	return 0;
}

struct FakeDirect {
	recoil::wasm::core::columns::Direct access{};
	FakeDirect()
	{
		access.active = FakeActive;
		access.changed = FakeChanged;
		recoil::wasm::core::columns::direct = &access;
		gChangedReads = 0;
	}
	~FakeDirect() { recoil::wasm::core::columns::direct = nullptr; }
};

} // namespace

TEST_CASE("Only synced callers read the change log; others are told it is lost", "[wasm][columns][native]")
{
	Fixture fx;
	NativeHost host(fx);
	FakeDirect log;
	const auto wasmRead = [&](WasmEnvironment environment) {
		fx.state.environment = environment;
		const std::uint64_t start = 7;
		std::memcpy(fx.Mem() + 0x100, &start, 8);
		const std::uint64_t packed = fx.Call(fx.callChanged, {0x100, 31, 0x200, 0x300, 16});
		std::uint64_t cursor = 0;
		std::memcpy(&cursor, fx.Mem() + 0x100, 8);
		return std::pair{UnpackStatus(packed), cursor};
	};
	CHECK(wasmRead(WasmEnvironment::RulesSynced) == std::pair{static_cast<std::int32_t>(Status::Ok), std::uint64_t(42)});
	CHECK(gChangedReads == 1);
	for (const WasmEnvironment unsynced : {WasmEnvironment::RulesUnsynced, WasmEnvironment::GaiaUnsynced}) {
		CHECK(wasmRead(unsynced) == std::pair{static_cast<std::int32_t>(Status::InvalidState), std::uint64_t(0)});
		CHECK(gChangedReads == 1);
	}

	std::uint64_t cursor = 7;
	std::vector<std::int32_t> changed(16);
	ColumnsUnitsChangedQuery changes{&cursor, 31, changed.data(), nullptr, 16};
	ColumnsResult result{};
	// outside a synced native module's callin
	COLUMNS_API.UnitsChanged(&changes, &result);
	CHECK(Code(result) == static_cast<std::int32_t>(Status::InvalidState));
	CHECK(cursor == 0);
	CHECK(gChangedReads == 1);
	cursor = 7;
	{
		recoil::wasm::core::columns::NativeCallerScope unsynced(false);
		COLUMNS_API.UnitsChanged(&changes, &result);
		CHECK(Code(result) == static_cast<std::int32_t>(Status::InvalidState));
		CHECK(gChangedReads == 1);
	}
	{
		recoil::wasm::core::columns::NativeCallerScope synced(true);
		COLUMNS_API.UnitsChanged(&changes, &result);
		CHECK(result.error == nullptr);
		CHECK(cursor == 42);
		CHECK(gChangedReads == 2);
		{
			// a nested unsynced callin restores the synced caller after it
			recoil::wasm::core::columns::NativeCallerScope nested(false);
			COLUMNS_API.UnitsChanged(&changes, &result);
			CHECK(gChangedReads == 2);
		}
		COLUMNS_API.UnitsChanged(&changes, &result);
		CHECK(gChangedReads == 3);
	}
}

TEST_CASE("Native synced-only columns calls refuse outside a synced callin", "[wasm][columns][native]")
{
	Fixture fx;
	NativeHost host(fx);
	const std::int32_t permissionDenied = native_error::PermissionDenied;
	const std::vector<std::int32_t> ids{10};
	const std::vector<std::int32_t> weapons{1};
	const std::vector<float> one{1.0f};
	std::vector<std::uint32_t> ready{1};
	const std::vector<float> front{0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 0.0f};
	std::vector<std::int32_t> out(1);
	std::vector<std::uint32_t> record(10, 0);
	record[0] = 10;
	// every synced-only call; returns the codes and whether a setter or query ran
	const auto calls = [&] {
		gWeaponWrites.clear();
		gDirections.clear();
		gRules.clear();
		gNearest.clear();
		gCusOperations.clear();
		std::vector<std::int32_t> codes;
		ColumnsResult result{};
		ColumnsUnitsQuery set{COL_WEAPON_RELOAD_FRAME, ids.data(), 1, weapons.data(), 0, ready.data(), 1, nullptr};
		COLUMNS_API.SetUnits(&set, &result);
		codes.push_back(Code(result));
		ColumnsFlyUnitsQuery fly{ids.data(), 1, front.data(), nullptr, nullptr};
		COLUMNS_API.FlyUnits(&fly, &result);
		codes.push_back(Code(result));
		ColumnsSetRulesParamQuery rules{"phase", 5, ids.data(), 1, one.data(), 0, nullptr};
		COLUMNS_API.SetUnitsRulesParam(&rules, &result);
		codes.push_back(Code(result));
		ColumnsNearestEnemiesQuery nearest{ids.data(), 1, one.data(), 1, out.data()};
		COLUMNS_API.NearestEnemies(&nearest, &result);
		codes.push_back(Code(result));
		ColumnsCusOperationsQuery cus{record.data(), 1, nullptr};
		COLUMNS_API.CusOperations(&cus, &result);
		codes.push_back(Code(result));
		const bool ran = !gWeaponWrites.empty() || !gDirections.empty() || !gRules.empty() || !gNearest.empty() ||
			!gCusOperations.empty();
		return std::pair{codes, ran};
	};
	const std::vector<std::int32_t> refused(5, permissionDenied);
	// outside any callin, and in an unsynced one: refused before anything runs
	CHECK(calls() == std::pair{refused, false});
	{
		recoil::wasm::core::columns::NativeCallerScope unsynced(false);
		CHECK(calls() == std::pair{refused, false});
	}
	{
		recoil::wasm::core::columns::NativeCallerScope synced(true);
		const auto [codes, ran] = calls();
		CHECK(codes == std::vector<std::int32_t>(5, 0));
		CHECK(ran);
		{
			// a nested unsynced callin is refused, and the synced caller is back after it
			recoil::wasm::core::columns::NativeCallerScope nested(false);
			CHECK(calls() == std::pair{refused, false});
		}
		CHECK(calls().first == std::vector<std::int32_t>(5, 0));
	}
}

TEST_CASE("units-changed answers a drawing module on the render thread without the change log", "[wasm][columns]")
{
	Fixture fx(true);
	FakeDirect log;
	fx.state.environment = WasmEnvironment::UI;
	// on the render thread: a render snapshot is installed while the simulation overlaps
	static const int snapshotStandIn = 0;
	SimRenderBridge::detail::running.store(true);
	SimRenderBridge::detail::renderSnapshot = reinterpret_cast<const SimRenderBridge::RenderSnapshot*>(&snapshotStandIn);
	REQUIRE(SimRenderBridge::IsRenderThread());
	const std::uint64_t start = 7;
	std::memcpy(fx.Mem() + 0x100, &start, 8);
	// the import is linked for the render thread: no trap, the history reported lost
	const std::uint64_t packed = fx.Call(fx.callChanged, {0x100, 31, 0x200, 0x300, 16});
	SimRenderBridge::detail::renderSnapshot = nullptr;
	SimRenderBridge::detail::running.store(false);
	CHECK(UnpackStatus(packed) == static_cast<std::int32_t>(Status::InvalidState));
	std::uint64_t cursor = 1;
	std::memcpy(&cursor, fx.Mem() + 0x100, 8);
	CHECK(cursor == 0);
	// and the synced readers' log was never asked
	CHECK(gChangedReads == 0);
}

TEST_CASE("Every import of the menu environment but the world reads may be called while the simulation runs beside drawing", "[wasm]")
{
	// A menu in front of a game with SimRenderOverlap=1 draws and takes input beside the simulation:
	// a call that cannot run then answers "not available" itself, the same for native modules.
	// The imports are those a menu module may link: the handwritten registry's (jobs, columns,
	// fault, desync, benchmark and older world reads) and the generated one's, looked up as
	// module validation looks them up.
	using namespace recoil::wasm::core;
	const std::uint32_t menu = WasmEnvironmentMatrix::ApiMask(WasmEnvironment::Menu);
	std::set<std::pair<std::string_view, std::string_view>> imports;
	for (const auto& import: kImports)
		imports.emplace(import.module, import.name);
	for (const auto& import: generated_registry::kImports)
		imports.emplace(import.module, import.name);
	// Except reads of the simulation's world: the handwritten registry lets every environment
	// import them, but the generated one, which the SDK follows (its Game capability), gives
	// a menu none of them. In front of an overlapping game they trap, as in a UI module.
	const auto worldRead = [menu](std::string_view module, std::string_view name) {
		const auto* generated = generated_registry::Find(module, name);
		return (generated == nullptr || (generated->environmentMask & menu) == 0) &&
			(module == "spring:units-info" || module == "spring:units-query" || module == "spring:units-commands" ||
			module == "spring:units-pieces" || module == "spring:terrain");
	};
	std::size_t count = 0;
	std::size_t jobs = 0;
	std::size_t worldReads = 0;
	std::string refused;
	for (const auto& [module, name]: imports) {
		const ImportLookup lookup = LookupImport(module, name);
		REQUIRE(lookup.found);
		if ((lookup.environmentMask & menu) == 0)
			continue;
		++count;
		jobs += module == "spring:jobs";
		if (CanImportOnRenderThread(module, name))
			continue;
		if (worldRead(module, name))
			++worldReads;
		else
			refused += std::string(module) + "/" + std::string(name) + " ";
	}
	INFO("refused: " << refused);
	CHECK(count > 500);
	CHECK(jobs == 7);
	CHECK(worldReads == 23);
	CHECK(refused.empty());
}

TEST_CASE("Drawing may ask where loading stands beside the simulation", "[wasm][overlap]")
{
	using namespace recoil::wasm::core;
	std::size_t count = 0;
	for (const auto& import: generated_registry::kImports) {
		if (std::string_view(import.module) != "spring:loading")
			continue;
		++count;
		INFO(import.name);
		CHECK(CanImportOnRenderThread(import.module, import.name));
	}
	CHECK(count >= 5);
}

TEST_CASE("Answering weapon targets while drawing leaves the simulation's search alone", "[wasm]")
{
	// the gate lets a module that draws call it: no trap
	CHECK(recoil::wasm::core::CanImportOnRenderThread("spring:system-control", "answer-weapon-targets"));

	// The simulation asks its rules about targets, as AllowWeaponTargets does, while the drawing
	// thread answers the same number of targets the other way round.
	constexpr std::size_t targets = 64;
	constexpr int rounds = 2000;
	std::atomic<bool> searching{false};
	std::atomic<bool> stop{false};
	std::atomic<int> drawAnswers{0};
	std::atomic<int> drawCalls{0};
	std::thread drawing([&] {
		const std::vector<std::uint8_t> refuse(targets, 0);
		const std::vector<float> wrong(targets, -1.0f);
		while (!stop.load()) {
			if (!searching.load())
				continue;
			drawAnswers += weapon_targets::Give(refuse.data(), targets, wrong.data(), targets);
			++drawCalls;
		}
	});
	int kept = 0;
	const std::vector<std::uint8_t> allow(targets, 1);
	const std::vector<float> right(targets, 2.0f);
	for (int round = 0; round < rounds; ++round) {
		std::vector<std::uint8_t> allowed(targets, 1);
		std::vector<float> priorities(targets, 1.0f);
		weapon_targets::Answer answer = {.allowed = allowed.data(), .priorities = priorities.data(), .count = targets};
		const weapon_targets::Scope scope(&answer);
		searching.store(true);
		// a whole draw-side call falls inside this search
		for (const int before = drawCalls.load(); drawCalls.load() < before + 2;)
			std::this_thread::yield();
		const bool untouched = !answer.answered && allowed == allow && priorities == std::vector<float>(targets, 1.0f);
		const bool taken = weapon_targets::Give(allow.data(), targets, right.data(), targets);
		kept += untouched && taken && answer.answered && allowed == allow && priorities == right;
	}
	stop.store(true);
	drawing.join();
	CHECK(kept == rounds);
	CHECK(drawAnswers.load() == 0);
	// and outside the callin it answers nothing on the simulation's thread either
	CHECK(!weapon_targets::Give(allow.data(), targets, right.data(), targets));
}
