/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "NativeInterface/WasmUiVisibility.h"
#include "Sim/Units/Scripts/NativeUnitScript.h"
#include "System/BenchmarkCallins.h"
#include "WasmCoreCallinId.h"
#include "WasmCoreDispatchPlan.h"
#include "WasmEnvironment.h"
#include "WasmRuntime.h"
#include "WasmInterface/jobs/WasmSyncedJobs.h"
#include "wasm/generated/WasmCallinRegistry.h"

struct NativeInterface;

// Native C++ host for the Spring Core-Wasm ABI. Each guest owns a separate
// Wasmtime store/linker/instance. Production dispatch keeps the host object
// behind a stable pointer owned by the static registry; vector reallocation
// moves unique_ptrs, not the pointed-to host.
class WasmCoreHost : public NativeUnitScriptBackend {
public:
	static bool Enabled();
	static bool Load(std::string moduleName, const std::vector<std::uint8_t>& moduleBytes,
		NativeInterface* nativeInterface, WasmEnvironment environment,
		const WasmRuntime& runtime, WasmModuleIdentity& identity, std::string& error);
	static void Unload(std::string_view moduleName);
	static void UnloadAll();
	static bool AnyActive();
	static bool AnyActive(WasmEnvironment environment);
	static bool HasModule(std::string_view moduleName);
	static bool SupportsOverlap(const WasmCoreHost* host);
	static bool ModuleFaulted(std::string_view moduleName);

	static WasmCoreCallin ResolveCallin(std::string_view name);

	// Resolve once and cache in WasmInterfaceSystem's CoreModuleRecord. The
	// pointer remains valid until that module is unloaded, at which point the
	// owning system removes the record as part of the same lifecycle operation.
	static WasmCoreHost* ModuleHandle(std::string_view moduleName)
	{
		return Find(moduleName);
	}
	// Diagnostic name for a resolved module handle; dispatch carries the handle
	// and only needs the name when reporting an error.
	static std::string_view ModuleName(const WasmCoreHost* host);
	bool IsMenuEnvironment() const { return environment == WasmEnvironment::Menu; }

	static bool ModuleHasCallin(const WasmCoreHost* host, WasmCoreCallin callin)
	{
		return host != nullptr && host->HasCallin(callin);
	}
	static bool ModuleHasCallin(std::string_view moduleName, WasmCoreCallin callin)
	{
		return ModuleHasCallin(Find(moduleName), callin);
	}
	static bool ModuleHasCallin(std::string_view moduleName, std::string_view name)
	{
		return ModuleHasCallin(moduleName, ResolveCallin(name));
	}

	// Budget-window boundaries already hold the cached module handle. Reset
	// through that pointer so a frame boundary never repeats the module-name
	// lookup on the steady-state path.
	static bool ResetBudget(WasmCoreHost* host, std::string& error)
	{
		if (host == nullptr) {
			error = "Core Wasm module handle is null";
			return false;
		}
		return host->ResetBudgetImpl(error);
	}

	// Plan invokers for callins that cannot be reduced to filling raw slots:
	// variable payloads serialize into guest scratch memory first, and
	// generated callins marshal through the generated binding table.
	bool InvokeAddConsoleLine(const void* query, void* result, std::string& error);
	bool InvokeCommandNotify(const void* query, void* result, std::string& error);
	bool InvokeGenerated(WasmCoreCallin callin, const void* query, void* result,
		std::string& error);

	// The steady-state hot path. `plan` was resolved when the module was loaded
	// and holds, in one cache line, everything reaching the guest requires.
	static bool Dispatch(const recoil::wasm::core::WasmCoreDispatchPlan* plan,
		const void* query, void* result, std::string& error);

	// Used by the out-of-line plan error paths, which must not see Backend.
	static std::string FaultReason(const WasmCoreHost* host);
	static void FaultHost(WasmCoreHost* host, std::string reason);
	// The module's own account of its fault, given through `spring:fault/abort`
	// just before it stops; empty when it gave none. The first account stands.
	static void SetAbortMessage(WasmCoreHost* host, std::string message);
	static std::string AbortMessage(const WasmCoreHost* host);

	// Resolved dispatch plan for one callin, or null when the guest does not
	// export it. Callers cache this; it is stable for the module's lifetime.
	// The module no longer receives `callin` (SystemControlApi::DropCurrentCallin): its plan
	// stays out of the subscriber lists from their next rebuild, which the dispatcher does
	// once no callin runs (TakeDroppedCallins: whether a synced or unsynced module dropped one
	// since the last call).
	static bool DropCallin(void* host, std::uint32_t callin);
	static bool TakeDroppedCallins(bool synced);
	static const recoil::wasm::core::WasmCoreDispatchPlan* ModulePlan(
		const WasmCoreHost* host, WasmCoreCallin callin);

	static bool DispatchModule(WasmCoreHost* host, WasmCoreCallin callin,
		const void* query, void* result, std::string& error);
	static bool DispatchModule(std::string_view moduleName, WasmCoreCallin callin,
		const void* query, void* result, std::string& error);
	static bool DispatchModule(std::string_view moduleName, std::string_view name,
		const void* query, void* result, std::string& error);

	static bool DispatchEnvironment(WasmEnvironment environment, std::string_view name,
		const void* query, void* result, std::string& error);

	// Legacy benchmark seam: fan out to every active Core guest irrespective of
	// environment. Keep this only for existing alternate-host benchmarks.
	static bool DispatchCallin(std::string_view name, const void* query, void* result,
		std::string& error);

	static bool FaultModule(std::string_view moduleName, std::string reason);

	// Faults are rare, so the sweep is flag-gated: a fault bumps this
	// counter and the next dispatch or Update() pays for the scan. Without a
	// pending fault the sweep must not touch the host registry at all.
	static std::size_t PendingFaults();
	static std::size_t RemoveFaulted();
	static std::size_t PendingUnsyncedFaults() { return PendingFaults(); }
	static std::size_t RemoveFaultedUnsynced() { return RemoveFaulted(); }

	static bool ResetBudget(std::string_view moduleName, std::string& error);
	static bool FuelRemaining(std::string_view moduleName, std::uint64_t& fuel,
		std::string& error);

	// End-of-frame verification runs on the simulation thread only. Guest
	// memories are never inspected by a worker or an unsynced callback.
	struct SyncState {
		std::string name;
		std::string identity;
		WasmEnvironment environment;
		std::uint64_t memoryBytes = 0;
		std::uint64_t memoryHash = 0;
		std::uint64_t jobsHash = 0;
		std::uint64_t stateBytes = 0;
		std::uint64_t stateHash = 0;
		bool faulted = false;
	};
	// Metadata mode never reads linear-memory bytes. Full scans are opt-in.
	static std::vector<SyncState> SyncedStates(bool hashMemory);
	static bool DumpSyncedState(std::string_view moduleName, const std::string& path);
	static bool DumpSyncedMemory(std::string_view moduleName, const std::string& path);
	// Explicit simulation boundaries, independent of whether a guest exports
	// GameFrame. Results precede all frame callbacks and share their budget.
	static void BeginSyncedJobsFrame(int frame);
	static void EndSyncedJobsFrame();
	// After GameFrame: next-frame jobs submitted so far start while the engine's own
	// simulation runs. Delivery stays at the next BeginSyncedJobsFrame.
	static void FlushSyncedJobs();
	static bool BeginUnsyncedJobsUpdate(WasmCoreHost* host, std::string& error);
	static void EndUnsyncedJobsUpdate(WasmCoreHost* host);
	// Drain and cancel before the engine stops/recreates its worker pool.
	static void ShutdownSyncedJobs();
	std::uint64_t SubmitJob(std::string exportName, std::span<const std::uint8_t> input,
		std::string_view workerModule, WasmJobInstanceMode mode, std::uint32_t delayTicks = 1);
	std::int32_t RunJobBatch(std::string exportName, std::vector<WasmJobBatchInput> inputs,
		std::vector<WasmJobResult>& results, std::string_view workerModule, WasmJobInstanceMode mode,
		std::optional<std::span<std::uint8_t>> destination = std::nullopt);
	void FailJobBatch(std::exception_ptr failure);

	// NativeUnitScriptBackend implementation for CUS instances owned by this
	// Core guest. The module-level scheduler is ticked after engine animation
	// interpolation, through CUnitScriptEngine.
	bool Invoke(std::uint32_t instanceId, NativeUnitScriptCall call,
		std::span<const float> floatArgs, std::span<const std::int32_t> intArgs,
		NativeUnitScriptCallResult& result) override;
	bool CallNamed(std::uint32_t instanceId, const char* functionName,
		std::span<const float> args, std::span<float> retValues,
		std::uint32_t& retCount, bool& found) override;
	void Detach(std::uint32_t instanceId) override;
	void Tick(std::uint32_t frame) override;
	void StartCreate(CNativeUnitScript* script) override;
	void Post(std::int32_t unitId, std::uint32_t instanceId, NativeUnitScriptCall call,
		std::span<const float> floatArgs, std::span<const std::int32_t> intArgs) override;

	~WasmCoreHost();
	WasmCoreHost(const WasmCoreHost&) = delete;
	WasmCoreHost& operator=(const WasmCoreHost&) = delete;

private:
	static void DeliverJobResults(std::span<const WasmSyncedJobs::Delivery> deliveries, int frame);
	// One result to its owner's job_result. The caller has made sure the owner is still loaded;
	// the registry is not locked for the guest's call.
	void DeliverJobResult(const WasmSyncedJobs::Delivery& delivery, int frame);
	// A result-less CUS call (Create included) waiting for the guest to return
	// and release its CUS state.
	struct PendingCusCall {
		std::int32_t unitId;
		std::uint32_t instanceId;
		NativeUnitScriptCall call;
		std::vector<float> floatArgs;
		std::vector<std::int32_t> intArgs;
		// The engine dropped this instance; `call` is unused.
		bool detach = false;
	};

	struct Backend;
	WasmCoreHost(std::string moduleName, WasmEnvironment environment,
		std::unique_ptr<Backend> backend);

	static WasmCoreHost* Find(std::string_view moduleName);
	static void RecountPendingFaults();
	static void RecountPendingUnsyncedFaults() { RecountPendingFaults(); }
	bool HasCallin(WasmCoreCallin callin) const;
	const recoil::wasm::core::WasmCoreDispatchPlan* PlanFor(WasmCoreCallin callin) const;
	void BuildDispatchPlans();
	bool Invoke(WasmCoreCallin callin, const void* query, void* result, std::string& error);
	bool ResetBudgetImpl(std::string& error);
	bool FuelRemainingImpl(std::uint64_t& fuel, std::string& error) const;
	void Fault(std::string reason);
	void FlushPendingCusCalls();
	void DropPendingCusCalls();
	bool GuestActive() const;
	void QueueCusCall(std::int32_t unitId, std::uint32_t instanceId, NativeUnitScriptCall call,
		std::span<const float> floatArgs, std::span<const std::int32_t> intArgs);
	bool CallCus(std::uint32_t instanceId, NativeUnitScriptCall call,
		std::span<const float> floatArgs, std::span<const std::int32_t> intArgs,
		NativeUnitScriptCallResult& result);
	bool CallCusGuest(std::uint32_t instanceId, NativeUnitScriptCall call,
		std::span<const float> floatArgs, std::span<const std::int32_t> intArgs,
		NativeUnitScriptCallResult& result);
	bool CallNamedGuest(std::uint32_t instanceId, const char* functionName,
		std::span<const float> args, std::span<float> retValues,
		std::uint32_t& retCount, bool& found);
	void TickGuest(std::uint32_t frame);
	void DetachGuest(std::uint32_t instanceId);

	std::string moduleName;
	WasmEnvironment environment;
	std::unique_ptr<Backend> backend;
	std::vector<PendingCusCall> pendingCusCalls;
	bool flushingCusCalls = false;
	// Callins the module dropped, by ordinal (DropCallin).
	std::vector<bool> droppedCallins;
	// Set when the last guest CUS call found the guest's CUS state in use.
	bool busyCusCall = false;
};
