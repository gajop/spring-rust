/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// `spring:fault/abort(text, length)`: a module stops itself and says why.
//
// A guest that hits an unrecoverable error (a Rust panic, an assertion) would
// otherwise reach the engine as a bare `unreachable` trap, which says nothing
// about the cause. Calling this instead traps at once, and the engine keeps the
// text as the module's own account of its fault: it is reported with the
// fault (the ModuleFault callin's `message`) and in the trap's reason. This is
// the guest-side abort that other Wasm hosts give their guests too
// (AssemblyScript's `env.abort`, Emscripten's `abort`).
//
// Available in every environment. It feeds nothing back into the guest or the
// simulation: the module is stopped by the same trap either way, on every peer
// of a synced match alike.

#include "WasmCoreBindings.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "WasmCoreGeneratedSupport.h"
#include "WasmCoreHost.h"

namespace recoil::wasm::core {

#if defined(RECOIL_WASMTIME_AVAILABLE)
namespace {

using generated::Trap;

// Longer text is cut, at a UTF-8 character boundary.
constexpr std::size_t MAX_MESSAGE_BYTES = 4096;
// The trap's reason carries the message's first line, this long at most.
constexpr std::size_t MAX_REASON_BYTES = 240;

std::size_t Utf8Boundary(std::string_view text, std::size_t limit)
{
	if (text.size() <= limit)
		return text.size();
	std::size_t end = limit;
	while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xC0u) == 0x80u)
		--end;
	return end;
}

wasm_trap_t* Abort(void* environment, wasmtime_caller_t* caller,
	wasmtime_val_raw_t* slots, std::size_t slotCount)
{
	auto* state = static_cast<HostState*>(environment);
	if (state == nullptr || slots == nullptr || slotCount != 2)
		return Trap("fault abort Core ABI signature mismatch");
	// No budget charge: the module stops here whatever its budget.
	std::string message;
	std::string memoryError;
	const auto pointer = static_cast<std::uint32_t>(slots[0].i32);
	const auto length = static_cast<std::uint32_t>(slots[1].i32);
	std::span<const std::uint8_t> view;
	const std::size_t wanted = std::min<std::size_t>(length, MAX_MESSAGE_BYTES + 4);
	if (generated::EnsureMemory(state, caller, memoryError) &&
		state->memory.View(pointer, wanted, view)) {
		const std::string_view text(reinterpret_cast<const char*>(view.data()), view.size());
		message.assign(text.substr(0, Utf8Boundary(text, MAX_MESSAGE_BYTES)));
		if (message.size() < length)
			message += "...";
	}
	if (state->host != nullptr)
		::WasmCoreHost::SetAbortMessage(state->host, message);
	const std::string_view firstLine = std::string_view(message).substr(0, message.find('\n'));
	std::string reason = "module aborted";
	if (!firstLine.empty()) {
		reason += ": ";
		reason += firstLine.substr(0, Utf8Boundary(firstLine, MAX_REASON_BYTES));
	}
	return Trap(reason);
}

} // namespace

bool RegisterFaultImports(wasmtime_linker_t* linker, HostState* state, std::string& error)
{
	if (linker == nullptr || state == nullptr) {
		error = "cannot register fault Core imports without linker/host";
		return false;
	}
	const wasm_valkind_t twoI32[] = {WASM_I32, WASM_I32};
	auto* type = MakeFuncType(twoI32, 2, nullptr, 0);
	wasmtime_error_t* defineError = DefineCoreImport(linker, "spring:fault", 12,
		"abort", 5, type, Abort, state);
	wasm_functype_delete(type);
	if (defineError == nullptr)
		return true;
	error = ErrorMessage(defineError);
	return false;
}

#endif

} // namespace recoil::wasm::core
