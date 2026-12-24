/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <string>
#include <string_view>

struct NativeInterface;

// Which engine calls the game's modules made and how each ended, for a check that plays the game
// and wants to know what it reached: `SPRING_API_CALLS=FILE` writes it there as JSON at exit.
// A call of a Wasm module is its import, with the module's name, and every import the engine
// defines for it is listed, called or not; a call of a native module is the function in its API
// table, under the name of the import that does the same. Off, nothing is wrapped and no call pays.
namespace recoil::api_calls {

// The file to write, null when nothing is recorded.
const char* OutputPath();

// Makes every function `api` reaches record its calls. Leaves it alone when nothing is recorded.
void Record(NativeInterface& api);

struct Call;

// The record of one import of one Wasm module, kept until the process ends. `refused`: a module
// drawing beside the simulation may not call it (CanImportOnRenderThread).
Call* AddImport(std::string_view module, std::string_view importModule, std::string_view name, bool refused);

// A call of an import on this thread. What the API's functions answer meanwhile is the import's to
// deal with: it counts by the status it returns.
class ImportScope {
public:
	explicit ImportScope(Call* call);
	~ImportScope();
	ImportScope(const ImportScope&) = delete;
	ImportScope& operator=(const ImportScope&) = delete;
	void Trapped(std::string message);
	// The status the module gets, 0 when all went well (WasmCoreAbi.h).
	void Answered(int status);
	// An API function under it failed: the words for that status.
	void Failed(int code, const char* message);
private:
	Call* call;
	ImportScope* outer;
	int code = 0;
	std::string message;
};

// Writes the file. At exit, once no module runs.
void Write();

} // namespace recoil::api_calls
