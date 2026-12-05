/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmCoreBindings.h"

#include "System/BenchmarkCallins.h"
#include "System/SimRenderBridge.h"
#include "Sim/Units/Scripts/UnitScriptFactory.h"
#include "Sim/Units/Scripts/UnitScript.h"
#include "Sim/Units/Scripts/NativeUnitScript.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"

#include <array>
#include <bit>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>

namespace recoil::wasm::core {

#if defined(RECOIL_WASMTIME_AVAILABLE)
namespace {

wasm_trap_t* Trap(std::string_view message)
{
	return wasmtime_trap_new(message.data(), message.size());
}

std::int32_t NativeErrorCode(const Error* error)
{
	return error == nullptr ? 0 : error->code;
}

class ImportBudgetGuard {
public:
	ImportBudgetGuard(HostState* state, std::uint64_t work, std::string& error)
	{
		if (state == nullptr) {
			error = "core Wasm host state is null";
			return;
		}
		budget = state->budget;
		if (budget == nullptr) {
			entered = true;
			return;
		}
		const bool allowReentry = budget->CallbackDepth() != 0 &&
			budget->CallbackReentryAllowed();
		if (!budget->EnterImport(allowReentry)) {
			error = "Wasm import re-entry denied";
			return;
		}
		entered = true;
		if (!budget->ChargeHost(work)) {
			budget->LeaveImport();
			entered = false;
			error = "Wasm callout host-work budget exhausted";
		}
	}

	~ImportBudgetGuard()
	{
		if (entered && budget != nullptr)
			budget->LeaveImport();
	}

	bool Ok() const { return entered; }

private:
	WasmExecutionBudget* budget = nullptr;
	bool entered = false;
};

bool EnsureMemory(HostState* state, wasmtime_caller_t* caller, std::string& error)
{
	if (state == nullptr) {
		error = "core Wasm host state is null";
		return false;
	}
	if (state->memory.IsBound())
		return true;
	return state->memory.BindFromCaller(caller, error);
}

void EncodeF32LE(float value, std::uint8_t* output)
{
	static_assert(sizeof(float) == sizeof(std::uint32_t));
	const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
	output[0] = static_cast<std::uint8_t>(bits);
	output[1] = static_cast<std::uint8_t>(bits >> 8);
	output[2] = static_cast<std::uint8_t>(bits >> 16);
	output[3] = static_cast<std::uint8_t>(bits >> 24);
}

template<std::size_t N>
bool WriteF32s(Memory& memory, std::uint32_t output,
	const std::array<float, N>& values)
{
	std::array<std::uint8_t, N * 4> wire{};
	for (std::size_t index = 0; index < N; ++index)
		EncodeF32LE(values[index], wire.data() + index * 4);
	return memory.Write(output, wire.data(), wire.size());
}

wasm_trap_t* GetUnitDefID(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitDefID == nullptr)
		return Trap("GetUnitDefID host binding is unavailable");
	if (slots == nullptr || slotCount != 1)
		return Trap("GetUnitDefID core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 2, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	GetUnitDefIDQuery query{};
	query.unitID = slots[0].i32;
	GetUnitDefIDResult result{};
	state->native->unitsInfo->GetUnitDefID(&query, &result);
	slots[0].i64 = static_cast<std::int64_t>(PackI32(result.unitDefID, NativeErrorCode(result.error)));
	return nullptr;
}

wasm_trap_t* GetUnitTeam(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitTeam == nullptr)
		return Trap("GetUnitTeam host binding is unavailable");
	if (slots == nullptr || slotCount != 1)
		return Trap("GetUnitTeam core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 2, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	GetUnitTeamQuery query{};
	query.unitID = slots[0].i32;
	GetUnitTeamResult result{};
	state->native->unitsInfo->GetUnitTeam(&query, &result);
	slots[0].i64 = static_cast<std::int64_t>(PackI32(result.teamID, NativeErrorCode(result.error)));
	return nullptr;
}

wasm_trap_t* GetUnitIsDead(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitIsDead == nullptr)
		return Trap("GetUnitIsDead host binding is unavailable");
	if (slots == nullptr || slotCount != 1)
		return Trap("GetUnitIsDead core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 2, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	GetUnitIsDeadQuery query{};
	query.unitID = slots[0].i32;
	GetUnitIsDeadResult result{};
	state->native->unitsInfo->GetUnitIsDead(&query, &result);
	slots[0].i64 = static_cast<std::int64_t>(PackI32(result.isDead ? 1 : 0,
		NativeErrorCode(result.error)));
	return nullptr;
}

wasm_trap_t* GetUnitExperience(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitExperience == nullptr)
		return Trap("GetUnitExperience host binding is unavailable");
	if (slots == nullptr || slotCount != 1)
		return Trap("GetUnitExperience core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 2, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	GetUnitExperienceQuery query{};
	query.unitID = slots[0].i32;
	GetUnitExperienceResult result{};
	state->native->unitsInfo->GetUnitExperience(&query, &result);
	const std::int32_t bits = std::bit_cast<std::int32_t>(result.experience);
	slots[0].i64 = static_cast<std::int64_t>(PackI32(bits, NativeErrorCode(result.error)));
	return nullptr;
}

wasm_trap_t* GetUnitPosition(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitPosition == nullptr)
		return Trap("GetUnitPosition host binding is unavailable");
	if (slots == nullptr || slotCount != 3)
		return Trap("GetUnitPosition core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 4, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	std::string memoryError;
	if (!EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);
	const std::uint32_t flags = static_cast<std::uint32_t>(slots[1].i32);
	if ((flags & ~(POSITION_MID | POSITION_AIM)) != 0) {
		slots[0].i32 = static_cast<std::int32_t>(Status::InvalidArgument);
		return nullptr;
	}
	GetUnitPositionQuery query{};
	query.unitID = slots[0].i32;
	query.options.midPos = (flags & POSITION_MID) != 0;
	query.options.aimPos = (flags & POSITION_AIM) != 0;
	GetUnitPositionResult result{};
	state->native->unitsInfo->GetUnitPosition(&query, &result);
	const std::int32_t errorCode = NativeErrorCode(result.error);
	if (errorCode != 0) {
		slots[0].i32 = errorCode;
		return nullptr;
	}
	const std::uint32_t output = static_cast<std::uint32_t>(slots[2].i32);
	const std::array<float, 3> values = {
		result.position.x, result.position.y, result.position.z,
	};
	if (!WriteF32s(state->memory, output, values)) {
		slots[0].i32 = static_cast<std::int32_t>(Status::OutOfBounds);
		return nullptr;
	}
	slots[0].i32 = 0;
	return nullptr;
}

wasm_trap_t* GetUnitVelocity(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitVelocity == nullptr)
		return Trap("GetUnitVelocity host binding is unavailable");
	if (slots == nullptr || slotCount != 2)
		return Trap("GetUnitVelocity core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 3, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	std::string memoryError;
	if (!EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);
	GetUnitVelocityQuery query{};
	query.unitID = slots[0].i32;
	GetUnitVelocityResult result{};
	state->native->unitsInfo->GetUnitVelocity(&query, &result);
	const std::int32_t errorCode = NativeErrorCode(result.error);
	if (errorCode != 0) {
		slots[0].i32 = errorCode;
		return nullptr;
	}
	const std::array<float, 3> values = {
		result.velocity.x, result.velocity.y, result.velocity.z,
	};
	if (!WriteF32s(state->memory, static_cast<std::uint32_t>(slots[1].i32), values)) {
		slots[0].i32 = static_cast<std::int32_t>(Status::OutOfBounds);
		return nullptr;
	}
	slots[0].i32 = 0;
	return nullptr;
}

wasm_trap_t* GetUnitHealth(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || state->native == nullptr || state->native->unitsInfo == nullptr ||
		state->native->unitsInfo->GetUnitHealth == nullptr)
		return Trap("GetUnitHealth host binding is unavailable");
	if (slots == nullptr || slotCount != 2)
		return Trap("GetUnitHealth core ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 3, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	std::string memoryError;
	if (!EnsureMemory(state, caller, memoryError))
		return Trap(memoryError);
	GetUnitHealthQuery query{};
	query.unitID = slots[0].i32;
	GetUnitHealthResult result{};
	state->native->unitsInfo->GetUnitHealth(&query, &result);
	const std::int32_t errorCode = NativeErrorCode(result.error);
	if (errorCode != 0) {
		slots[0].i32 = errorCode;
		return nullptr;
	}
	const std::array<float, 5> values = {
		result.health.health,
		result.health.maxHealth,
		result.health.paralyzeDamage,
		result.health.captureProgress,
		result.health.buildProgress,
	};
	if (!WriteF32s(state->memory, static_cast<std::uint32_t>(slots[1].i32), values)) {
		slots[0].i32 = static_cast<std::int32_t>(Status::OutOfBounds);
		return nullptr;
	}
	slots[0].i32 = 0;
	return nullptr;
}

bool DefineUnchecked(wasmtime_linker_t* linker, const char* moduleName,
	const char* functionName, wasm_functype_t* type, wasmtime_func_unchecked_callback_t callback,
	HostState* state, std::string& error)
{
	wasmtime_error_t* defineError = DefineCoreImport(
		linker,
		moduleName, std::char_traits<char>::length(moduleName),
		functionName, std::char_traits<char>::length(functionName),
		type, callback, state);
	wasm_functype_delete(type);
	if (defineError == nullptr)
		return true;
	error = ErrorMessage(defineError);
	return false;
}

bool ResolveRaw(RawExport& target, wasmtime_context_t* context,
	const wasmtime_instance_t& instance, const char* name,
	std::span<const wasm_valkind_t> params,
	std::span<const wasm_valkind_t> results, std::string& error)
{
	return target.Resolve(context, instance, name, std::char_traits<char>::length(name),
		params, results, true, error);
}

wasm_trap_t* CusAttach(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || slots == nullptr || slotCount != 4)
		return Trap("CUS attach ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 5, budgetError);
	// The attach path is only entered from a synced guest. Keep the result
	// packed so invalid IDs become ordinary API errors instead of Wasm traps.
	const auto fail = [&slots](std::int32_t status) {
		slots[0].i64 = static_cast<std::int64_t>(PackI32(0, status));
	};
	if (!budgetGuard.Ok()) {
		fail(static_cast<std::int32_t>(Status::Internal));
		return nullptr;
	}
	if (state->cusBackend == nullptr) {
		fail(static_cast<std::int32_t>(Status::NotAvailable));
		return nullptr;
	}
	const int unitID = slots[0].i32;
	const std::uint32_t instanceID = static_cast<std::uint32_t>(slots[1].i32);
	const std::uint64_t capabilities =
		static_cast<std::uint64_t>(static_cast<std::uint32_t>(slots[2].i32)) |
		(static_cast<std::uint64_t>(static_cast<std::uint32_t>(slots[3].i32)) << 32);
	CUnit* unit = unitID >= 0 ? unitHandler.GetUnit(static_cast<unsigned int>(unitID)) : nullptr;
	if (unit == nullptr) {
		fail(static_cast<std::int32_t>(Status::InvalidId));
		return nullptr;
	}
	CUnitScript* script = CUnitScriptFactory::AttachCusScript(
		unit, state->cusBackend, instanceID, capabilities);
	if (script == nullptr) {
		fail(static_cast<std::int32_t>(Status::OperationFailed));
		return nullptr;
	}
	state->cusBackend->StartCreate(static_cast<CNativeUnitScript*>(script));
	slots[0].i64 = static_cast<std::int64_t>(PackI32(1, 0));
	return nullptr;
}

wasm_trap_t*CusOperation(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || slots == nullptr || slotCount != 10)
		return Trap("CUS operation ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 3, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	if (state->native == nullptr || state->native->cus == nullptr ||
		state->native->cus->Operation == nullptr) {
		slots[0].i64 = static_cast<std::int64_t>(PackI32(0,
			static_cast<std::int32_t>(Status::NotAvailable)));
		return nullptr;
	}
	CusOperationQuery query = {
		.unitID = slots[0].i32,
		.instanceID = static_cast<std::uint32_t>(slots[1].i32),
		.operation = static_cast<std::uint32_t>(slots[2].i32),
		.piece = slots[3].i32,
		.axis = slots[4].i32,
		.target = slots[5].i32,
		.value = slots[6].i32,
		.first = slots[7].f32,
		.second = slots[8].f32,
		.third = slots[9].f32,
	};
	CusOperationResult result{};
	state->native->cus->Operation(&query, &result);
	const std::int32_t status = result.error != nullptr ? result.error->code
		: (result.completed != 0 ? 0 : static_cast<std::int32_t>(Status::OperationFailed));
	slots[0].i64 = static_cast<std::int64_t>(PackI32(result.value, status));
	return nullptr;
}

wasm_trap_t* CusAnimationActive(void* environment, wasmtime_caller_t*,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || slots == nullptr || slotCount != 5)
		return Trap("CUS animation ABI signature mismatch");
	std::string budgetError;
	ImportBudgetGuard budgetGuard(state, 2, budgetError);
	if (!budgetGuard.Ok())
		return Trap(budgetError);
	if (state->native == nullptr || state->native->cus == nullptr ||
		state->native->cus->AnimationActive == nullptr) {
		slots[0].i64 = static_cast<std::int64_t>(PackI32(0,
			static_cast<std::int32_t>(Status::NotAvailable)));
		return nullptr;
	}
	const CusAnimationQuery query = {
		.unitID = slots[0].i32,
		.instanceID = static_cast<std::uint32_t>(slots[1].i32),
		.animation = static_cast<std::uint32_t>(slots[2].i32),
		.piece = slots[3].i32,
		.axis = slots[4].i32,
	};
	CusAnimationResult result{};
	state->native->cus->AnimationActive(&query, &result);
	const std::int32_t status = result.error != nullptr ? result.error->code : 0;
	slots[0].i64 = static_cast<std::int64_t>(PackI32(result.active != 0, status));
	return nullptr;
}

} // namespace

namespace {

bool CanImportOnRenderThread(std::string_view module, std::string_view name)
{
	// Render resources, snapshot-backed queries, and immutable definitions.
	// For mixed interfaces, explicitly admit the calls with safe draw paths.
	if (module == "spring:gfx")
		return name != "instance-data-from-unit-defs-vbo" && name != "instance-data-from-feature-defs-vbo" &&
			name != "add-unit-defs-to-submission-vao" && name != "add-feature-defs-to-submission-vao";
	if (module == "spring:columns")
		return name == "get-units" || name == "get-units-rules-param";
	if (module == "spring:config")
		return name != "set-log-section-filter-level";
	if (module == "spring:camera")
		return name.starts_with("get-") || name == "world-to-screen-coords" || name == "trace-screen-ray" ||
			name == "set-camera-state" || name == "set-camera-target";
	if (module == "spring:desync")
		return name == "get-timer" || name == "get-timer-micros" ||
			name == "try-get-timer" || name == "try-get-timer-micros" || name == "diff-timers";
	if (module == "spring:display")
		return name != "set-team-color";
	if (module == "spring:icons")
		return name == "add-unit-icon" || name == "free-unit-icon" || name == "get-icon-data";
	if (module == "spring:game")
		return name == "get-game-frame" || name == "get-game-map-info" ||
			name == "is-cheating-enabled" || name == "get-map-option" || name == "get-mod-option" ||
			name == "get-mod-options" || name == "get-global-los" || name == "get-gaia-team-id" ||
			name == "get-game-seconds" || name == "is-game-over";
	if (module == "spring:messages")
		return name == "log" || name == "echo" || name == "send-lua-rules-msg" || name == "send-commands" ||
			name == "get-console-buffer" || name == "is-user-writing";
	if (module == "spring:player")
		return name == "get-spectating-state" || name.starts_with("get-local-") ||
			name == "get-player-roster" || name == "get-player-statistics";
	if (module == "spring:profiling")
		return name == "get-timer" || name == "get-timer-micros" || name == "diff-timers" ||
			name == "get-frame-timer" || name == "get-draw-seconds" || name == "get-vid-mem-usage" ||
			name == "get-profiler-record-names" || name == "get-profiler-time-record" ||
			name == "get-render-profile-frame" || name == "set-render-profile-enabled";
	if (module == "spring:selection")
		return name == "get-selected-units" || name == "get-group-units" || name == "select-unit" ||
			name == "select-unit-array" || name == "set-unit-group";
	if (module == "spring:system-control")
		return name == "is-replay" || name == "get-menu-name" || name == "get-game-state" || name == "quit" ||
			name == "reload" || name == "get-replay-recording-file-path" || name == "request-start-position";
	if (module == "spring:teams")
		return name == "are-teams-allied" || name == "get-ally-team-list" || name == "get-player-list" ||
			name == "get-player-info" || name == "get-team-info" || name == "get-team-list" ||
			name == "get-team-ally-team-id" || name == "get-team-lua-ai";
	if (module == "spring:tracing")
		return name == "trace-ray-units" || name == "trace-ray-between-positions";
	if (module == "spring:terrain")
		return name == "get-ground-height" || name == "get-ground-heights" ||
			name == "get-ground-normal" || name == "get-height-map-size";
	if (module == "spring:unit-rendering")
		return name.starts_with("get-") || name.starts_with("is-") ||
			name == "set-unit-no-draw" || name == "set-unit-engine-draw-mask" || name == "set-unit-lua-draw";
	if (module == "spring:unsynced-read")
		return name == "get-game-seconds-interpolated" || name.starts_with("get-visible-") ||
			name == "is-unit-visible" || name == "is-unit-in-view" || name == "is-unit-icon" ||
			name == "is-unit-allied";
	if (module == "spring:units-info")
		return name == "get-unit-def-id" || name == "get-unit-team" ||
			name == "get-unit-position" || name == "get-unit-velocity" ||
			name == "get-unit-radius" || name == "get-unit-is-dead" ||
			name == "get-unit-health" || name == "get-unit-vectors" || name == "get-unit-position-columns" ||
			name == "get-unit-ally-team" || name == "get-unit-collision-volume-data" ||
			name == "get-unit-shield-state" || name == "get-unit-sensor-radius" || name == "get-unit-neutral" || name == "get-unit-states";
	if (module == "spring:units-pieces")
		return name == "get-unit-piece-map" || name == "get-unit-piece-position" ||
			name == "get-unit-piece-pos-dir" || name == "get-unit-piece-matrix" ||
			name == "get-feature-piece-map" || name == "get-feature-piece-matrix";
	if (module == "spring:units-query")
		return name == "get-all-units" || name == "get-render-units" ||
			name == "get-units-in-sphere" || name == "get-units-in-cylinder" || name == "get-team-units" || name == "valid-unit-id";
	if (module == "spring:units-weapons")
		return name == "get-unit-weapon-target" || name == "get-unit-weapon-vectors" ||
			name == "get-unit-weapon-count";
	if (module == "spring:units-commands")
		return name == "get-command-queue" || name == "get-unit-command-count" || name == "get-unit-current-command" ||
			name == "give-order" || name == "give-order-to-unit-array" || name == "give-order-to-unit-map";
	if (module == "spring:input")
		return name == "get-active-command" || name == "get-key-state" || name == "get-mod-key-state" ||
			name == "get-mouse-state" || name == "is-above-mini-map";
	if (module == "spring:unsynced-ctrl")
		return name == "set-auto-show-metal" || name == "load-cmd-colors-config" || name == "set-unit-def-icon" ||
			name == "set-feature-fade" || name == "set-projectile-lua-draw" || name == "set-unit-no-draw" ||
			name == "set-feature-no-draw" || name == "preload-unit-def-model" || name == "preload-feature-def-model" ||
			name == "upload-queued-models" || name == "set-active-command" || name == "set-draw-ground" ||
			name == "set-draw-sky" || name == "set-draw-water" || name == "set-atmosphere" ||
			name == "set-map-rendering-params" || name == "set-sky-box-texture" || name == "set-sun-direction" ||
			name == "set-sun-lighting" || name == "set-water-params" || name == "set-window-geometry" ||
			name == "set-video-capturing-mode" || name == "set-video-capturing-time-offset" ||
			name == "show-load-progress" || name == "stop-tracking-units" || name == "warp-mouse";
	if (module == "spring:utils")
		return name == "get-unit-def-dimensions" || name == "get-feature-def-dimensions" ||
			name == "test-build-order" || name == "pos2-build-pos";
	if (module == "spring:rules-params")
		return name.starts_with("get-");
	if (module == "spring:unit-defs")
		return name == "get-unit-def-name" || name == "get-unit-def-id-by-name" ||
			name == "get-unit-def-by-id" || name == "get-unit-def-custom-param" ||
			name == "get-unit-def-param-float" || name == "get-unit-def-costs" ||
			name == "get-unit-def-health" || name == "get-unit-def-human-name" || name == "get-unit-def-count" ||
			name == "get-unit-def-i-ds" || name == "get-unit-def-param-string";
	if (module == "spring:feature-defs")
		return name == "get-feature-def-name" || name == "get-feature-def-custom-param";
	if (module == "spring:vfs")
		return name == "file-exists" || name == "get-file-size" ||
			name == "load-file" || name == "load-file-range" || name == "read-file-as-string" ||
			name == "set-map-square-texture";
	if (module == "spring:weapon-defs")
		return name == "get-weapon-def-name";

	return module == "spring:rml-ui" || module == "spring:platform" ||
		module == "spring:features" || module == "spring:projectiles" ||
		module == "spring:los" || module == "spring:object-rendering" ||
		module == "spring:encoding" || module == "spring:math-extra";
}

struct RenderThreadImport {
	HostState* host;
	wasmtime_func_unchecked_callback_t callback;
	std::string error;

	static wasm_trap_t* Call(void* environment, wasmtime_caller_t* caller,
		wasmtime_val_raw_t* slots, std::size_t count)
	{
		const auto& import = *static_cast<const RenderThreadImport*>(environment);
		if (SimRenderBridge::IsRenderThread())
			return Trap(import.error);
		return import.callback(import.host, caller, slots, count);
	}

	static void Delete(void* environment)
	{
		delete static_cast<RenderThreadImport*>(environment);
	}
};

} // namespace

wasmtime_error_t* DefineCoreImport(wasmtime_linker_t* linker,
	const char* moduleName, std::size_t moduleLength, const char* name, std::size_t nameLength,
	const wasm_functype_t* type, wasmtime_func_unchecked_callback_t callback, HostState* state)
{
	const std::string_view module(moduleName, moduleLength);
	const std::string_view function(name, nameLength);
	if (!state->restrictRenderAccess || CanImportOnRenderThread(module, function)) {
		return wasmtime_linker_define_func_unchecked(linker, moduleName, moduleLength,
			name, nameLength, type, callback, state, nullptr);
	}

	auto* import = new RenderThreadImport{state, callback,
		"SimRenderOverlap refused " + std::string(module) + "/" + std::string(function) +
			" on the render thread"};
	return wasmtime_linker_define_func_unchecked(linker, moduleName, moduleLength,
		name, nameLength, type, RenderThreadImport::Call, import, RenderThreadImport::Delete);
}

bool RegisterFastImports(wasmtime_linker_t* linker, HostState* state, std::string& error)
{
	if (linker == nullptr || state == nullptr || state->native == nullptr) {
		error = "cannot register core Wasm imports without linker/host state/native API";
		return false;
	}

	const wasm_valkind_t i32ToI64Params[] = {WASM_I32};
	const wasm_valkind_t i64Result[] = {WASM_I64};
	if (!DefineUnchecked(linker, "spring:units-info", "get-unit-def-id",
			MakeFuncType(i32ToI64Params, 1, i64Result, 1), GetUnitDefID, state, error) ||
		!DefineUnchecked(linker, "spring:units-info", "get-unit-team",
			MakeFuncType(i32ToI64Params, 1, i64Result, 1), GetUnitTeam, state, error) ||
		!DefineUnchecked(linker, "spring:units-info", "get-unit-is-dead",
			MakeFuncType(i32ToI64Params, 1, i64Result, 1), GetUnitIsDead, state, error) ||
		!DefineUnchecked(linker, "spring:units-info", "get-unit-experience",
			MakeFuncType(i32ToI64Params, 1, i64Result, 1), GetUnitExperience, state, error))
		return false;

	{
		const wasm_valkind_t params[] = {WASM_I32, WASM_I32, WASM_I32};
		const wasm_valkind_t results[] = {WASM_I32};
		if (!DefineUnchecked(linker, "spring:units-info", "get-unit-position",
				MakeFuncType(params, 3, results, 1), GetUnitPosition, state, error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {WASM_I32, WASM_I32};
		const wasm_valkind_t results[] = {WASM_I32};
		if (!DefineUnchecked(linker, "spring:units-info", "get-unit-velocity",
				MakeFuncType(params, 2, results, 1), GetUnitVelocity, state, error) ||
			!DefineUnchecked(linker, "spring:units-info", "get-unit-health",
				MakeFuncType(params, 2, results, 1), GetUnitHealth, state, error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {WASM_I32, WASM_I32, WASM_I32, WASM_I32};
		const wasm_valkind_t results[] = {WASM_I64};
		if (!DefineUnchecked(linker, "spring:cus", "attach",
				MakeFuncType(params, 4, results, 1), CusAttach, state, error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {
			WASM_I32, WASM_I32, WASM_I32, WASM_I32, WASM_I32,
			WASM_I32, WASM_I32, WASM_F32, WASM_F32, WASM_F32,
		};
		const wasm_valkind_t results[] = {WASM_I64};
		if (!DefineUnchecked(linker, "spring:cus", "operation",
				MakeFuncType(params, 10, results, 1),CusOperation, state, error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {WASM_I32, WASM_I32, WASM_I32, WASM_I32, WASM_I32};
		const wasm_valkind_t results[] = {WASM_I64};
		if (!DefineUnchecked(linker, "spring:cus", "animation-active",
				MakeFuncType(params, 5, results, 1), CusAnimationActive, state, error))
			return false;
	}

	return true;
}

bool BindGuestMemory(HostState& state, wasmtime_context_t* context,
	const wasmtime_instance_t& instance, std::string& error)
{
	return state.memory.BindFromInstance(context, instance, error);
}

bool InstanceBindings::Bind(wasmtime_context_t* context, const wasmtime_instance_t& instance,
	std::string& error)
{
	if (!BindGuestMemory(host, context, instance, error))
		return false;

	constexpr char gameFrameName[] = "spring:callin/game-frame";
	if (!gameFrame.Resolve(context, instance, gameFrameName, sizeof(gameFrameName) - 1,
		true, error))
		return false;
	constexpr char gameFramePostName[] = "spring:callin/game-frame-post";
	if (!gameFramePost.Resolve(context, instance, gameFramePostName,
		sizeof(gameFramePostName) - 1, true, error))
		return false;
	{
		const wasm_valkind_t params[] = {WASM_F32};
		if (!ResolveRaw(update, context, instance, "spring:callin/update",
			std::span<const wasm_valkind_t>(params, 1), {}, error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {WASM_I32, WASM_I32, WASM_I32, WASM_I32};
		if (!ResolveRaw(unitCreated, context, instance, "spring:callin/unit-created",
			std::span<const wasm_valkind_t>(params, 4), {}, error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {
			WASM_I32, WASM_I32, WASM_I32, WASM_F32, WASM_I32,
			WASM_I32, WASM_I32, WASM_I32, WASM_I32, WASM_I32,
		};
		const wasm_valkind_t results[] = {WASM_I64};
		if (!ResolveRaw(unitPreDamaged, context, instance, "spring:callin/unit-pre-damaged",
			std::span<const wasm_valkind_t>(params, 10),
			std::span<const wasm_valkind_t>(results, 1), error))
			return false;
	}
	{
		const wasm_valkind_t params[] = {
			WASM_I32, WASM_I32, WASM_I32, WASM_I32,
			WASM_F32, WASM_F32, WASM_F32, WASM_I32,
		};
		const wasm_valkind_t results[] = {WASM_I32};
		if (!ResolveRaw(allowUnitCreation, context, instance,
			"spring:callin/allow-unit-creation",
			std::span<const wasm_valkind_t>(params, 8),
			std::span<const wasm_valkind_t>(results, 1), error))
			return false;
	}
	if (!ResolveRaw(drawWorld, context, instance, "spring:callin/draw-world", {}, {}, error))
		return false;
	return true;
}

#endif

} // namespace recoil::wasm::core
