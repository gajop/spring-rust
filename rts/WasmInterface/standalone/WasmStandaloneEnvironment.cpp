/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WasmStandaloneEnvironment.h"

#include <cctype>
#include <filesystem>
#include <fstream>
#include <string_view>

#include "NativeInterface/ApiCallRecord.h"
#include "NativeInterface/NativeInterface.h"
#include "NativeInterface/NativeModulePath.h"
#include "NativeInterface/NativeInterfaceEventClient.h"
#include "NativeInterface/api/RmlUi.h"
#include "Rml/Backends/RmlUi_Backend.h"
#include "WasmInterface/core/host/WasmCoreHost.h"
#include "WasmInterface/system/WasmInterfaceSystem.h"
#include "WasmInterface/runtime/WasmEnvironment.h"

#include "System/EventHandler.h"
#include "System/FileSystem/FileHandler.h"
#include "System/FileSystem/VFSModes.h"
#include "System/Log/ILog.h"
#include "System/Platform/SharedLib.h"

namespace fs = std::filesystem;

extern const DisplayApi DISPLAY_API;
extern const GameApi GAME_API;
extern const TeamsApi TEAMS_API;
extern const ConfigApi CONFIG_API;
extern const VFSApi VFS_API;
extern const GfxApi GFX_API;
extern const SoundApi SOUND_API;
extern const InputApi INPUT_API;
extern const PlatformApi PLATFORM_API;
extern const EncodingApi ENCODING_API;
extern const MathExtraApi MATH_EXTRA_API;
extern const UtilsApi UTILS_API;
extern const SystemControlApi SYSTEM_CONTROL_API;
extern const MemoryApi MEMORY_API;
extern const UnsyncedCtrlApi UNSYNCED_CTRL_API;
extern const UnsyncedReadApi UNSYNCED_READ_API;
extern const PlayerApi PLAYER_API;
extern const MessagesApi MESSAGES_API;
extern const ProfilingApi PROFILING_API;
extern const TracingApi TRACING_API;
extern const RmlUiApi RMLUI_API;
extern const LoadingApi LOADING_API;

namespace {

std::string PlatformLibraryPath(const std::string& pathStem)
{
	fs::path path(pathStem);
	if (path.has_extension())
		return path.generic_string();

	std::string filename = path.filename().string();

#if defined(_WIN32)
	filename += ".dll";
#elif defined(__APPLE__)
	filename = "lib" + filename + ".dylib";
#else
	filename = "lib" + filename + ".so";
#endif

	return (path.parent_path() / filename).generic_string();
}

void RemoveNativeRmlContext(uint64_t contextHandle)
{
	RmlGui::RemoveContextImmediately(
		reinterpret_cast<Rml::Context*>(static_cast<uintptr_t>(contextHandle)));
}

} // namespace


WasmStandaloneEnvironment::WasmStandaloneEnvironment() = default;

WasmStandaloneEnvironment::~WasmStandaloneEnvironment()
{
	RemoveEventClient();
	m_sharedLib.reset();
	m_wasmSystem.reset();
	m_nativeInterface.reset();
}

std::unique_ptr<WasmStandaloneEnvironment> WasmStandaloneEnvironment::Create()
{
	auto env = std::unique_ptr<WasmStandaloneEnvironment>(new WasmStandaloneEnvironment());

	env->m_nativeInterface = std::make_unique<NativeInterface>();
	*env->m_nativeInterface = {};

	env->m_nativeInterface->memory = &MEMORY_API;
	env->m_nativeInterface->display = &DISPLAY_API;
	// Intro can read the received start-script options before a game world exists.
	// The generated environment matrix still limits which Game calls it may use.
	env->m_nativeInterface->game = &GAME_API;
	// Intro's read-only team queries identify the local start-script Side.
	// The API's readiness checks still reject calls before teams exist.
	env->m_nativeInterface->teams = &TEAMS_API;
	env->m_nativeInterface->config = &CONFIG_API;
	env->m_nativeInterface->vfs = &VFS_API;
	env->m_nativeInterface->gfx = &GFX_API;
	env->m_nativeInterface->soundApi = &SOUND_API;
	env->m_nativeInterface->input = &INPUT_API;
	env->m_nativeInterface->platform = &PLATFORM_API;
	env->m_nativeInterface->encoding = &ENCODING_API;
	env->m_nativeInterface->mathExtra = &MATH_EXTRA_API;
	env->m_nativeInterface->utils = &UTILS_API;
	env->m_nativeInterface->systemControl = &SYSTEM_CONTROL_API;
	env->m_nativeInterface->unsyncedCtrl = &UNSYNCED_CTRL_API;
	env->m_nativeInterface->unsyncedRead = &UNSYNCED_READ_API;
	env->m_nativeInterface->player = &PLAYER_API;
	env->m_nativeInterface->messages = &MESSAGES_API;
	env->m_nativeInterface->profiling = &PROFILING_API;
	env->m_nativeInterface->loading = &LOADING_API;
	env->m_nativeInterface->tracing = &TRACING_API;
	env->m_nativeInterface->rmlUi = &RMLUI_API;
	recoil::api_calls::Record(*env->m_nativeInterface);

	// Menu and Intro are local rendering environments, outside the synced
	// world's modrules configuration. Accept fixed-width SIMD Rust builds.
	WasmRuntimeConfig runtimeConfig;
	runtimeConfig.allowSimd = true;
	env->m_wasmSystem = std::make_unique<WasmInterfaceSystem>(env->m_nativeInterface.get(), runtimeConfig);

	return env;
}

bool WasmStandaloneEnvironment::LoadManifest(const std::string& manifestPath)
{
	CFileHandler file(manifestPath, SPRING_VFS_RAW_FIRST);
	if (!file.FileExists()) {
		m_lastError += manifestPath + ": not found\n";
		return false;
	}

	std::string manifest;
	manifest.resize(file.FileSize());
	file.Read(manifest.data(), manifest.size());

	std::string error;
	if (!m_wasmSystem->LoadManifest(manifest,
			[](std::string_view path, std::vector<std::uint8_t>& bytes,
				std::string& providerError) {
				CFileHandler f(std::string(path), SPRING_VFS_RAW_FIRST);
				if (!f.FileExists()) {
					providerError = "file not found: " + std::string(path);
					return false;
				}
				bytes.resize(f.FileSize());
				f.Read(bytes.data(), bytes.size());
				return true;
			}, error)) {
		LOG_L(L_ERROR, "Failed to load manifest %s: %s", manifestPath.c_str(), error.c_str());
		m_lastError += manifestPath + ": " + error + "\n";
		return false;
	}

	LOG("Wasm manifest loaded from %s", manifestPath.c_str());
	return true;
}

bool WasmStandaloneEnvironment::TryLoadNativeDLL(const std::string& pathStem, bool intro)
{
	std::string resolvedPath = PlatformLibraryPath(pathStem);
	// Menu modules live in the menu archive. Extract from the active menu VFS
	// before falling back to a process-filesystem path for developer installs.
	CFileHandler source(resolvedPath, intro ? SPRING_VFS_MOD : SPRING_VFS_MENU_BASE);
	std::string bytes;
	if (source.FileExists()) {
		if (!source.LoadStringData(bytes)) {
			m_lastError += resolvedPath + ": could not read the archive member\n";
			return false;
		}
	} else {
		std::ifstream file(fs::path(resolvedPath), std::ios::binary);
		if (!file) {
			m_lastError += resolvedPath + ": not found\n";
			return false;
		}
		bytes.assign(std::istreambuf_iterator<char>(file), {});
	}
	auto lib = LoadNativeModuleImage(
		bytes, fs::path(resolvedPath).extension().string(), source.FileExists());
	if (!lib) {
		LOG_L(L_ERROR, "Failed to extract or load native module %s", resolvedPath.c_str());
		m_lastError += resolvedPath + ": could not extract or load the library\n";
		return false;
	}

	uint32_t* moduleVersion = static_cast<uint32_t*>(lib->FindAddress("NativeModuleApiVersion"));
	if (moduleVersion == nullptr) {
		LOG_L(L_ERROR, "Module does not export NativeModuleApiVersion - incompatible module");
		m_lastError += resolvedPath + ": not a native module\n";
		return false;
	}

	const uint32_t moduleMajor = moduleVersion[0];
	const uint32_t hostMajor = NATIVE_API_MAJOR(NATIVE_API_CURRENT_VERSION);
	if (moduleMajor != hostMajor) {
		LOG_L(L_ERROR, "Incompatible API version: module major %u, host major %u",
			moduleMajor, hostMajor);
		m_lastError += resolvedPath + ": built for another engine version\n";
		return false;
	}

	const uint32_t moduleMinor = moduleVersion[1];
	const uint32_t hostMinor = NATIVE_API_MINOR(NATIVE_API_CURRENT_VERSION);
	if (moduleMinor > hostMinor) {
		LOG_L(L_ERROR, "Incompatible API version: module minor %u > host minor %u",
			moduleMinor, hostMinor);
		m_lastError += resolvedPath + ": needs a newer engine\n";
		return false;
	}

	const auto expected = intro ? WasmEnvironment::Intro : WasmEnvironment::Menu;
	const auto* environment = static_cast<const uint32_t*>(lib->FindAddress("NativeModuleEnvironment"));
	if (environment != nullptr && *environment != WasmEnvironmentMatrix::ApiMask(expected)) {
		LOG_L(L_ERROR, "Native module environment %u is not %s", *environment, WasmEnvironmentMatrix::Name(expected));
		m_lastError += resolvedPath + ": wrong standalone module environment\n";
		return false;
	}

	auto candidate = std::make_unique<NativeInterfaceEventClient>(
		m_nativeInterface.get(), lib.get(), m_wasmSystem.get(), !intro, false, 23253,
		environment != nullptr ? WasmEnvironmentMatrix::Name(expected) : nullptr);
	candidate->LoadSymbols();
	candidate->Initialize();
	if (!candidate->IsInitialized()) {
		LOG_L(L_ERROR, "Native standalone module failed to initialize: %s", resolvedPath.c_str());
		m_lastError += resolvedPath + ": failed to initialize\n";
		NativeRmlUi::ClearOwnerContexts(candidate->ContextOwner(), RemoveNativeRmlContext);
		return false;
	}

	RemoveEventClient();
	m_sharedLib = std::move(lib);
	m_eventClient = std::move(candidate);
	m_nativeModuleLoaded = true;
	if (!intro)
		eventHandler.AddClient(m_eventClient.get());

	LOG("Successfully loaded native module %s", resolvedPath.c_str());
	return true;
}

void WasmStandaloneEnvironment::RestoreWasmAfterNativeFault(const std::string& manifestPath)
{
	if (!m_nativeModuleLoaded || !m_eventClient->HasNativeFault())
		return;
	const std::string reason = StoppedReason();
	RemoveEventClient();
	m_sharedLib.reset();
	if (LoadManifest(manifestPath))
		LOG("Loaded the Wasm intro after a native intro fault");
	else
		m_stoppedReason = reason;
}

void WasmStandaloneEnvironment::DrawNativeLoadScreen()
{
	if (m_nativeModuleLoaded)
		m_eventClient->DrawLoadScreen();
}

void WasmStandaloneEnvironment::NativeLoadProgress(const std::string& message, bool replaceLastLine)
{
	if (m_nativeModuleLoaded)
		m_eventClient->LoadProgress(message, replaceLastLine);
}

void WasmStandaloneEnvironment::EnsureEventClient()
{
	if (m_eventClient) {
		// SpringApp::Reload resets eventHandler, so re-register the menu client without reloading the native library.
		eventHandler.RemoveClient(m_eventClient.get());
		eventHandler.AddClient(m_eventClient.get());
		return;
	}

	m_eventClient = std::make_unique<NativeInterfaceEventClient>(
		m_nativeInterface.get(), nullptr, m_wasmSystem.get(), true);
	eventHandler.AddClient(m_eventClient.get());
}

void WasmStandaloneEnvironment::RemoveEventClient()
{
	if (!m_eventClient) {
		m_nativeModuleLoaded = false;
		return;
	}

	eventHandler.RemoveClient(m_eventClient.get());
	// Give a native menu its valid shutdown window first. Its shutdown hook may
	// still query or explicitly remove its contexts. Only then clear resources
	// the module left behind, while its callback code and module data remain
	// valid.
	if (m_sharedLib)
		m_eventClient->Shutdown();
	NativeRmlUi::ClearOwnerContexts(m_eventClient->ContextOwner(), RemoveNativeRmlContext);
	if (RmlGui::GetCurrentContextOwner() == m_eventClient->ContextOwner())
		RmlGui::SetCurrentContextOwner(nullptr, false);
	m_eventClient.reset();
	m_nativeModuleLoaded = false;
}

void WasmStandaloneEnvironment::ActivateMenu(const std::string& message)
{
	if (m_eventClient && m_nativeModuleLoaded)
		m_eventClient->ActivateMenu(message);
}

void WasmStandaloneEnvironment::ActivateGame()
{
	if (m_eventClient && m_nativeModuleLoaded)
		m_eventClient->ActivateGame();
}

void WasmStandaloneEnvironment::RetireStoppedNativeModule()
{
	if (!m_nativeModuleLoaded || !m_eventClient || !m_eventClient->HasNativeFault())
		return;
	m_stoppedReason = m_eventClient->NativeFault();
	RemoveEventClient();
}

void WasmStandaloneEnvironment::Update()
{
	// A native module that stopped is not called again: its documents would stay in front and take input.
	if (m_nativeModuleLoaded && m_eventClient && m_eventClient->HasNativeFault())
		NativeRmlUi::ClearOwnerContexts(m_eventClient->ContextOwner(), RemoveNativeRmlContext);
	if (!m_wasmSystem)
		return;
	m_wasmSystem->Update();
	CollectFaults();
}

void WasmStandaloneEnvironment::CollectFaults()
{
	for (const auto& fault : m_wasmSystem->TakeFaultReports()) {
		if (m_stoppedReason.empty())
			m_stoppedReason = fault.message.empty() ? fault.reason : fault.message;
	}
}

std::string WasmStandaloneEnvironment::StoppedReason()
{
	std::string reason;
	if (m_nativeModuleLoaded) {
		if (m_eventClient && m_eventClient->HasNativeFault())
			reason = m_eventClient->NativeFault();
	} else {
		// A module may have stopped since the last frame, or while no frame ran it.
		if (m_wasmSystem) {
			if (WasmCoreHost::PendingFaults() != 0)
				m_wasmSystem->Update();
			CollectFaults();
		}
		if (HasModules(WasmEnvironment::Menu) || HasModules(WasmEnvironment::Intro))
			return "";
		reason = m_stoppedReason;
	}
	// A trap without the module's own words is a backtrace that ends in its cause.
	constexpr std::string_view cause = "Caused by:";
	if (const auto at = reason.rfind(cause); at != std::string::npos)
		reason.erase(0, at + cause.size());
	std::string line;
	for (const char c : reason) {
		const bool space = std::isspace(static_cast<unsigned char>(c)) != 0;
		if (!space)
			line += c;
		else if (!line.empty() && line.back() != ' ')
			line += ' ';
	}
	constexpr std::size_t longest = 400;
	if (line.size() > longest) {
		line.resize(longest);
		while (!line.empty() && (static_cast<unsigned char>(line.back()) & 0xC0) == 0x80)
			line.pop_back();
		if (!line.empty() && (static_cast<unsigned char>(line.back()) & 0x80) != 0)
			line.pop_back();
		line += "...";
	}
	return line;
}

bool WasmStandaloneEnvironment::KeyPress(int keyCode, int scanCode, bool isRepeat)
{
	return m_eventClient && m_eventClient->KeyPress(keyCode, scanCode, isRepeat);
}

bool WasmStandaloneEnvironment::KeyRelease(int keyCode, int scanCode)
{
	return m_eventClient && m_eventClient->KeyRelease(keyCode, scanCode);
}

bool WasmStandaloneEnvironment::TextInput(const std::string& utf8Text)
{
	return m_eventClient && m_eventClient->TextInput(utf8Text);
}

bool WasmStandaloneEnvironment::TextEditing(const std::string& utf8Text, unsigned int start, unsigned int length)
{
	return m_eventClient && m_eventClient->TextEditing(utf8Text, start, length);
}

bool WasmStandaloneEnvironment::MousePress(int x, int y, int button)
{
	return m_eventClient && m_eventClient->MousePress(x, y, button);
}

void WasmStandaloneEnvironment::MouseRelease(int x, int y, int button)
{
	if (m_eventClient)
		m_eventClient->MouseRelease(x, y, button);
}

bool WasmStandaloneEnvironment::MouseMove(int x, int y, int dx, int dy, int button)
{
	return m_eventClient && m_eventClient->MouseMove(x, y, dx, dy, button);
}

bool WasmStandaloneEnvironment::MouseWheel(bool up, float value)
{
	return m_eventClient && m_eventClient->MouseWheel(up, value);
}

void WasmStandaloneEnvironment::DrawScreen()
{
	if (m_eventClient)
		m_eventClient->DrawScreen();
}

void WasmStandaloneEnvironment::UpdateCallin()
{
	if (m_eventClient)
		m_eventClient->Update();
}

void WasmStandaloneEnvironment::DrawScreenPost()
{
	if (m_eventClient)
		m_eventClient->DrawScreenPost();
}

bool WasmStandaloneEnvironment::HasModules(WasmEnvironment environment) const
{
	return m_wasmSystem && m_wasmSystem->HasModules(environment);
}

WasmInterfaceSystem* WasmStandaloneEnvironment::GetWasmSystem() const
{
	return m_wasmSystem.get();
}

NativeInterface* WasmStandaloneEnvironment::GetNativeInterface() const
{
	return m_nativeInterface.get();
}
