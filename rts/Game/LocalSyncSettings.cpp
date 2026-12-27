/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Net/SyncSettings.h"

#include <cstdlib>

#include "lib/streflop/streflop_cond.h"
#include "System/SyncedTiming.h"
#include "WasmInterface/runtime/WasmRuntime.h"

// A setting belongs here when two engines of the same version (SpringVersion::GetSync, compared
// when a client connects) can have it differently and then compute a match differently. How many
// threads one uses, or where it keeps compiled code, changes only how fast it is: not in here.
SyncSettings LocalSyncSettings()
{
	SyncSettings settings;

	settings["SPRING_WASM_NAN_CANONICALIZATION"] = WasmNanCanonicalizationSetting();
	settings["Wasmtime version"] = RECOIL_WASMTIME_VERSION;
	settings["SPRING_ENABLE_SYNCED_TIMERS"] = spring::synced_timing::IsEnabled() ? "on" : "off";

#ifdef NATIVE_API_TEST_HOOKS
	const char* mutant = std::getenv("SPRING_NATIVE_API_MUTANT");
	settings["SPRING_NATIVE_API_MUTANT"] = (mutant != nullptr && *mutant != '\0') ? mutant : "none";
#else
	settings["SPRING_NATIVE_API_MUTANT"] = "none";
#endif

#ifdef SYNCCHECK
	settings["sync checks in the build"] = "yes";
#else
	settings["sync checks in the build"] = "no";
#endif

	// SSE and NEON are the same IEEE arithmetic
#if defined(STREFLOP_SSE) || defined(STREFLOP_NEON)
	settings["floating point of the build"] = "IEEE";
#elif defined(STREFLOP_X87)
	settings["floating point of the build"] = "x87";
#elif defined(STREFLOP_SOFT)
	settings["floating point of the build"] = "software";
#else
	settings["floating point of the build"] = "the compiler's";
#endif

	return settings;
}
