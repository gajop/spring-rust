/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ApiCallRecord.h"

#include "NativeInterface.h"
#include "System/Log/ILog.h"
#include "wasm/generated/NativeApiSlots.h"

#include "json/json.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace recoil::api_calls {

struct Call {
	struct Failure {
		std::uint64_t count = 0;
		std::string message; // the first one's
	};

	std::string module; // empty: a native module's
	std::string api;
	std::string name;
	bool refused = false;
	std::atomic<std::uint64_t> calls{0};
	std::map<int, Failure> errors; // by the error's code
	Failure traps;
};

namespace {

std::mutex mutex;
std::deque<Call> calls; // stays put as it grows
thread_local ImportScope* current = nullptr;

Call* Add(std::string_view module, std::string_view api, std::string_view name, bool refused)
{
	const std::lock_guard lock(mutex);
	Call& call = calls.emplace_back();
	call.module = module;
	call.api = api;
	call.name = name;
	call.refused = refused;
	return &call;
}

void Count(Call::Failure& failure, std::string_view message)
{
	if (failure.count++ == 0)
		failure.message = message;
}

void Failed(Call& call, int code, std::string_view message)
{
	const std::lock_guard lock(mutex);
	Count(call.errors[code], message);
}

// One function of the API: what it is, and the record of the native modules' calls to it.
template<auto Member> struct Slot;
template<typename Table, typename Query, typename Result, void (*Table::*Member)(const Query*, Result*)>
struct Slot<Member> {
	static inline void (*function)(const Query*, Result*) = nullptr;
	static inline Call* record = nullptr;

	static void Invoke(const Query* query, Result* result)
	{
		ImportScope* const import = current;
		if (import == nullptr)
			record->calls.fetch_add(1, std::memory_order_relaxed);
		function(query, result);
		if constexpr (requires { result->error->code; }) {
			if (result->error == nullptr)
				return;
			const char* const message = result->error->message != nullptr ? result->error->message : "";
			if (import != nullptr)
				import->Failed(result->error->code, message);
			else
				Failed(*record, result->error->code, message);
		}
	}
};

struct Recorder {
	// The copies of the engine's tables this API points to instead.
	std::vector<std::shared_ptr<void>> tables;

	// The table `pointer` leads to, copied the first time. Null when the API lacks it.
	template<typename Table>
	Table* Own(const Table*& pointer)
	{
		if (pointer == nullptr)
			return nullptr;
		for (const auto& table : tables) {
			if (table.get() == pointer)
				return static_cast<Table*>(table.get());
		}
		auto table = std::make_shared<Table>(*pointer);
		pointer = table.get();
		tables.push_back(table);
		return table.get();
	}

	template<auto Member, typename Table>
	void Function(const char* api, const char* name, Table* table)
	{
		if (table == nullptr || table->*Member == nullptr)
			return;
		using Wrapped = Slot<Member>;
		// The menu's API and the match's share the engine's functions, and so the record.
		if (Wrapped::record == nullptr) {
			Wrapped::function = table->*Member;
			Wrapped::record = Add({}, api, name, false);
		}
		table->*Member = &Wrapped::Invoke;
	}
};

Json::Value ToJson(const Call::Failure& failure)
{
	Json::Value value(Json::objectValue);
	value["count"] = Json::UInt64(failure.count);
	value["message"] = failure.message;
	return value;
}

} // namespace

const char* OutputPath()
{
	static const char* const path = std::getenv("SPRING_API_CALLS");
	return path;
}

void Record(NativeInterface& api)
{
	if (OutputPath() == nullptr)
		return;
	// Kept for good: a module may still call its API while the engine takes the rest down.
	static std::vector<std::unique_ptr<Recorder>> recorders;
	auto& recorder = *recorders.emplace_back(std::make_unique<Recorder>());
	wasm::generated::VisitNativeApi(api, recorder);
	// The tables whose imports are written by hand, and the function without one.
	auto* const columns = recorder.Own(api.columns);
	recorder.Function<&ColumnsApi::GetUnits>("spring:columns", "get-units", columns);
	recorder.Function<&ColumnsApi::SetUnits>("spring:columns", "set-units", columns);
	recorder.Function<&ColumnsApi::ReadUnits>("spring:columns", "read-units", columns);
	recorder.Function<&ColumnsApi::FlyUnits>("spring:columns", "fly-units", columns);
	recorder.Function<&ColumnsApi::GetUnitsRulesParam>("spring:columns", "get-units-rules-param", columns);
	recorder.Function<&ColumnsApi::SetUnitsRulesParam>("spring:columns", "set-units-rules-param", columns);
	recorder.Function<&ColumnsApi::NearestEnemies>("spring:columns", "nearest-enemies", columns);
	recorder.Function<&ColumnsApi::UnitsChanged>("spring:columns", "units-changed", columns);
	recorder.Function<&ColumnsApi::CusOperations>("spring:columns", "cus-operations", columns);
	auto* const cus = recorder.Own(api.cus);
	recorder.Function<&CusApi::Attach>("spring:cus", "attach", cus);
	recorder.Function<&CusApi::Operation>("spring:cus", "operation", cus);
	recorder.Function<&CusApi::AnimationActive>("spring:cus", "animation-active", cus);
	recorder.Function<&LOSApi::GetClosestValidPosition>("spring:los", "get-closest-valid-position", recorder.Own(api.los));
}

Call* AddImport(std::string_view module, std::string_view importModule, std::string_view name, bool refused)
{
	return Add(module, importModule, name, refused);
}

ImportScope::ImportScope(Call* call): call(call), outer(current)
{
	call->calls.fetch_add(1, std::memory_order_relaxed);
	current = this;
}

ImportScope::~ImportScope()
{
	current = outer;
}

void ImportScope::Trapped(std::string message)
{
	const std::lock_guard lock(mutex);
	Count(call->traps, message);
}

void ImportScope::Answered(int status)
{
	if (status != 0)
		api_calls::Failed(*call, status, status == code ? message : std::string());
}

void ImportScope::Failed(int newCode, const char* newMessage)
{
	code = newCode;
	message = newMessage;
}

void Write()
{
	const char* const path = OutputPath();
	if (path == nullptr)
		return;

	Json::Value list(Json::arrayValue);
	{
		const std::lock_guard lock(mutex);
		for (const Call& call : calls) {
			const std::uint64_t count = call.calls.load(std::memory_order_relaxed);
			if (count == 0 && call.module.empty())
				continue;
			Json::Value value(Json::objectValue);
			value["module"] = call.module;
			value["api"] = call.api;
			value["name"] = call.name;
			value["calls"] = Json::UInt64(count);
			value["refused_while_drawing"] = call.refused;
			for (const auto& [code, failure] : call.errors)
				value["errors"][std::to_string(code)] = ToJson(failure);
			if (call.traps.count != 0)
				value["traps"] = ToJson(call.traps);
			list.append(std::move(value));
		}
	}
	std::ofstream file(path);
	Json::StreamWriterBuilder builder;
	builder["indentation"] = " ";
	file << Json::writeString(builder, list) << '\n';
	if (!file)
		LOG_L(L_ERROR, "[ApiCalls] could not write %s", path);
	else
		LOG("[ApiCalls] wrote %s", path);
}

} // namespace recoil::api_calls
