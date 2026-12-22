/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <catch_amalgamated.hpp>

#include "NativeInterface/api/RmlUi.h"

#include <RmlUi/Core.h>
#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/ElementDocument.h>
#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/SystemInterface.h>

#include <cstdint>
#include <unordered_set>

namespace RmlGui {
void ForgetPendingContext(Rml::Context* context);
}

namespace {

class NullRenderInterface final : public Rml::RenderInterface
{
public:
	Rml::CompiledGeometryHandle CompileGeometry(Rml::Span<const Rml::Vertex>, Rml::Span<const int>) override { return {}; }
	void RenderGeometry(Rml::CompiledGeometryHandle, Rml::Vector2f, Rml::TextureHandle) override {}
	void ReleaseGeometry(Rml::CompiledGeometryHandle) override {}
	Rml::TextureHandle LoadTexture(Rml::Vector2i& dimensions, const Rml::String&) override
	{
		dimensions = {};
		return {};
	}
	Rml::TextureHandle GenerateTexture(Rml::Span<const Rml::byte>, Rml::Vector2i) override { return {}; }
	void ReleaseTexture(Rml::TextureHandle) override {}
	void EnableScissorRegion(bool) override {}
	void SetScissorRegion(Rml::Rectanglei) override {}
};

class SilentSystemInterface final : public Rml::SystemInterface
{
public:
	bool LogMessage(Rml::Log::Type, const Rml::String&) override { return true; }
};

SilentSystemInterface silentSystemInterface;

std::uint64_t ToHandle(const void* pointer)
{
	return reinterpret_cast<std::uint64_t>(pointer);
}

struct CallbackCounts {
	int eventDestroy = 0;
	int dataEventDestroy = 0;
};

void NativeEventCallback(void*) {}

void DestroyNativeEventCallback(void* userData)
{
	++static_cast<CallbackCounts*>(userData)->eventDestroy;
}

void NativeDataEventCallback(void*, const RmlDataEventArgs*) {}

void DestroyNativeDataEventCallback(void* userData)
{
	++static_cast<CallbackCounts*>(userData)->dataEventDestroy;
}

void RemoveContextImmediately(std::uint64_t handle)
{
	auto* context = reinterpret_cast<Rml::Context*>(static_cast<uintptr_t>(handle));
	if (context != nullptr) {
		RmlGui::ForgetPendingContext(context);
		Rml::RemoveContext(context->GetName());
	}
}

} // namespace

namespace RmlGui {

std::unordered_set<Rml::Context*> pendingContexts;

void SetMenuActive(bool);
void SetCurrentContextOwner(void* owner, bool menuPhase);
void* GetCurrentContextOwner();
bool IsCurrentContextMenuPhase();
void* GetContextOwner(const Rml::Context* context);
bool IsMenuContext(const Rml::Context* context);
void ResetTestContextState();
void ForgetPendingContext(Rml::Context* context) { pendingContexts.erase(context); }
void ResetPendingContextState() { pendingContexts.clear(); }

bool IsInitialized() { return true; }
Rml::Context* GetContext(const std::string& name)
{
	auto* context = Rml::GetContext(name);
	return context != nullptr && !pendingContexts.contains(context) ? context : nullptr;
}
Rml::Context* GetOrCreateContext(const std::string& name)
{
	if (auto* context = Rml::GetContext(name); context != nullptr) {
		pendingContexts.erase(context);
		return context;
	}
	return Rml::CreateContext(name, {1024, 768});
}
void MarkContextForRemoval(Rml::Context* context) { pendingContexts.insert(context); }
void SetDebugContext(Rml::Context*) {}
void ClearDebugContext(Rml::Context*) {}
void SetMouseCursorAlias(std::string, std::string) {}
void AddTranslationString(const std::string&, const std::string&) {}
void ClearTranslations() {}

} // namespace RmlGui

TEST_CASE("Native RmlUi callbacks are destroyed when a module context is removed")
{
	NullRenderInterface renderInterface;
	Rml::SetSystemInterface(&silentSystemInterface);
	Rml::SetRenderInterface(&renderInterface);
	REQUIRE(Rml::Initialise());

	RmlCreateContextQuery createQuery{.name = "native-callback-lifetime"};
	RmlCreateContextResult createResult{};
	RMLUI_API.CreateContext(&createQuery, &createResult);
	REQUIRE(createResult.error == nullptr);
	REQUIRE(createResult.success);
	REQUIRE(createResult.contextHandle != 0);

	auto* context = reinterpret_cast<Rml::Context*>(static_cast<uintptr_t>(createResult.contextHandle));
	auto* document = context->CreateDocument();
	REQUIRE(document != nullptr);
	document->SetInnerRML("<button id=callback-target>callback</button>");
	document->Show();
	context->Update();

	RmlContextHandleQuery rootQuery{.contextHandle = createResult.contextHandle};
	RmlContextGetElementResult rootResult{};
	RMLUI_API.ContextGetRootElement(&rootQuery, &rootResult);
	REQUIRE(rootResult.error == nullptr);
	REQUIRE(rootResult.exists);

	RmlElementGetByStringQuery targetQuery{
		.elementHandle = rootResult.elementHandle,
		.value = "callback-target",
	};
	RmlElementGetElementResult targetResult{};
	RMLUI_API.ElementGetElementById(&targetQuery, &targetResult);
	REQUIRE(targetResult.error == nullptr);
	REQUIRE(targetResult.exists);

	CallbackCounts counts;
	RmlContextEventListenerCallbackQuery contextListenerQuery{
		.contextHandle = createResult.contextHandle,
		.event = "click",
		.inCapturePhase = false,
		.callback = NativeEventCallback,
		.userData = &counts,
		.destroyCallback = DestroyNativeEventCallback,
	};
	RmlEventListenerCallbackResult contextListenerResult{};
	RMLUI_API.ContextAddEventListener(&contextListenerQuery, &contextListenerResult);
	REQUIRE(contextListenerResult.error == nullptr);
	REQUIRE(contextListenerResult.success);

	RmlEventListenerCallbackQuery elementListenerQuery{
		.elementHandle = targetResult.elementHandle,
		.event = "click",
		.inCapturePhase = false,
		.callback = NativeEventCallback,
		.userData = &counts,
		.destroyCallback = DestroyNativeEventCallback,
	};
	RmlEventListenerCallbackResult elementListenerResult{};
	RMLUI_API.ElementAddEventListener(&elementListenerQuery, &elementListenerResult);
	REQUIRE(elementListenerResult.error == nullptr);
	REQUIRE(elementListenerResult.success);

	RmlContextCreateDataModelQuery modelQuery{
		.contextHandle = createResult.contextHandle,
		.name = "callbacks",
	};
	RmlContextOpenDataModelResult modelResult{};
	RMLUI_API.ContextCreateDataModel(&modelQuery, &modelResult);
	REQUIRE(modelResult.error == nullptr);
	REQUIRE(modelResult.success);

	const std::uint8_t fieldTypes[] = {RML_FIELD_INT};
	RmlDataModelBindEventQuery dataEventQuery{
		.dataModelHandle = modelResult.dataModelHandle,
		.name = "on_callback",
		.callback = NativeDataEventCallback,
		.userData = &counts,
		.destroyCallback = DestroyNativeDataEventCallback,
		.fieldTypes = fieldTypes,
		.fieldCount = 1,
	};
	RmlDataModelBindEventResult dataEventResult{};
	RMLUI_API.DataModelBindEvent(&dataEventQuery, &dataEventResult);
	REQUIRE(dataEventResult.error == nullptr);
	REQUIRE(dataEventResult.success);
	CHECK(counts.eventDestroy == 0);
	CHECK(counts.dataEventDestroy == 0);

	NativeRmlUi::ClearAllContexts(RemoveContextImmediately);

	CHECK(Rml::GetContext("native-callback-lifetime") == nullptr);
	CHECK(counts.eventDestroy == 2);
	CHECK(counts.dataEventDestroy == 1);

	RmlContextEventListenerRemoveQuery staleContextListener{
		.contextHandle = createResult.contextHandle,
		.eventListenerHandle = contextListenerResult.eventListenerHandle,
		.event = "click",
		.inCapturePhase = false,
	};
	RmlElementBoolResult staleContextResult{};
	RMLUI_API.ContextRemoveEventListener(&staleContextListener, &staleContextResult);
	CHECK_FALSE(staleContextResult.success);

	RmlElementEventListenerRemoveQuery staleElementListener{
		.elementHandle = targetResult.elementHandle,
		.eventListenerHandle = elementListenerResult.eventListenerHandle,
		.event = "click",
		.inCapturePhase = false,
	};
	RmlElementBoolResult staleElementResult{};
	RMLUI_API.ElementRemoveEventListener(&staleElementListener, &staleElementResult);
	CHECK_FALSE(staleElementResult.success);

	RmlDataModelEventHandleQuery staleDataEvent{.eventHandle = dataEventResult.eventHandle};
	RmlElementBoolResult staleDataEventResult{};
	RMLUI_API.DataModelUnbindEvent(&staleDataEvent, &staleDataEventResult);
	CHECK_FALSE(staleDataEventResult.success);

	Rml::Shutdown();
}

TEST_CASE("Native RmlUi contexts are cleaned by their owning phase")
{
	NullRenderInterface renderInterface;
	Rml::SetSystemInterface(&silentSystemInterface);
	Rml::SetRenderInterface(&renderInterface);
	REQUIRE(Rml::Initialise());
	RmlGui::ResetTestContextState();

	RmlGui::SetMenuActive(true);
	RmlCreateContextQuery menuQuery{.name = "native-menu-context"};
	RmlCreateContextResult menuResult{};
	RMLUI_API.CreateContext(&menuQuery, &menuResult);
	REQUIRE(menuResult.error == nullptr);
	REQUIRE(menuResult.success);

	RmlGui::SetMenuActive(false);
	RmlCreateContextQuery gameQuery{.name = "native-game-context"};
	RmlCreateContextResult gameResult{};
	RMLUI_API.CreateContext(&gameQuery, &gameResult);
	REQUIRE(gameResult.error == nullptr);
	REQUIRE(gameResult.success);

	NativeRmlUi::ClearNonMenuContexts(RemoveContextImmediately);
	CHECK(Rml::GetContext("native-menu-context") != nullptr);
	CHECK(Rml::GetContext("native-game-context") == nullptr);

	NativeRmlUi::ClearMenuContexts(RemoveContextImmediately);
	CHECK(Rml::GetContext("native-menu-context") == nullptr);

	Rml::Shutdown();
	RmlGui::ResetTestContextState();
}

TEST_CASE("Native RmlUi contexts cannot be reused across module owners")
{
	NullRenderInterface renderInterface;
	Rml::SetSystemInterface(&silentSystemInterface);
	Rml::SetRenderInterface(&renderInterface);
	REQUIRE(Rml::Initialise());
	RmlGui::ResetTestContextState();

	int menuOwner = 0;
	int gameOwner = 0;
	RmlGui::SetCurrentContextOwner(&menuOwner, true);
	RmlCreateContextQuery createQuery{.name = "native-shared-context"};
	RmlCreateContextResult menuResult{};
	RMLUI_API.CreateContext(&createQuery, &menuResult);
	REQUIRE(menuResult.error == nullptr);
	REQUIRE(menuResult.success);
	REQUIRE(RmlGui::GetContextOwner(reinterpret_cast<Rml::Context*>(
		static_cast<uintptr_t>(menuResult.contextHandle))) == &menuOwner);

	RmlGui::SetCurrentContextOwner(&gameOwner, false);
	RmlCreateContextResult crossOwnerResult{};
	RMLUI_API.CreateContext(&createQuery, &crossOwnerResult);
	CHECK(crossOwnerResult.error != nullptr);
	CHECK_FALSE(crossOwnerResult.success);

	// Reusing a name within the same owner must preserve its original phase.
	RmlGui::SetCurrentContextOwner(&menuOwner, false);
	RmlCreateContextResult sameOwnerResult{};
	RMLUI_API.CreateContext(&createQuery, &sameOwnerResult);
	REQUIRE(sameOwnerResult.error == nullptr);
	REQUIRE(sameOwnerResult.success);
	CHECK(RmlGui::IsMenuContext(reinterpret_cast<Rml::Context*>(
		static_cast<uintptr_t>(sameOwnerResult.contextHandle))));

	NativeRmlUi::ClearOwnerContexts(&menuOwner, RemoveContextImmediately);
	CHECK(Rml::GetContext("native-shared-context") == nullptr);

	Rml::Shutdown();
	RmlGui::ResetTestContextState();
}

TEST_CASE("Native RmlUi pending contexts cannot be reclaimed by another owner")
{
	NullRenderInterface renderInterface;
	Rml::SetSystemInterface(&silentSystemInterface);
	Rml::SetRenderInterface(&renderInterface);
	REQUIRE(Rml::Initialise());
	RmlGui::ResetTestContextState();
	RmlGui::ResetPendingContextState();

	int firstOwner = 0;
	int secondOwner = 0;
	RmlGui::SetCurrentContextOwner(&firstOwner, true);
	RmlCreateContextQuery createQuery{.name = "native-pending-context"};
	RmlCreateContextResult firstResult{};
	RMLUI_API.CreateContext(&createQuery, &firstResult);
	REQUIRE(firstResult.success);

	RmlRemoveContextQuery removeQuery{.contextHandle = firstResult.contextHandle};
	RmlRemoveContextResult removeResult{};
	RMLUI_API.RemoveContext(&removeQuery, &removeResult);
	REQUIRE(removeResult.success);

	RmlGui::SetCurrentContextOwner(&secondOwner, false);
	RmlCreateContextResult secondResult{};
	RMLUI_API.CreateContext(&createQuery, &secondResult);
	CHECK_FALSE(secondResult.success);
	CHECK(secondResult.error != nullptr);

	RmlGui::SetCurrentContextOwner(&firstOwner, false);
	RmlCreateContextResult reuseResult{};
	RMLUI_API.CreateContext(&createQuery, &reuseResult);
	REQUIRE(reuseResult.success);
	CHECK(reuseResult.contextHandle == firstResult.contextHandle);
	CHECK(RmlGui::IsMenuContext(reinterpret_cast<Rml::Context*>(
		static_cast<uintptr_t>(reuseResult.contextHandle))));

	NativeRmlUi::ClearOwnerContexts(&firstOwner, RemoveContextImmediately);
	CHECK(Rml::GetContext("native-pending-context") == nullptr);

	Rml::Shutdown();
	RmlGui::ResetPendingContextState();
	RmlGui::ResetTestContextState();
}

namespace {

struct OwnerSeen {
	void* owner = nullptr;
	bool menuPhase = false;
	int calls = 0;
};

void RecordOwner(void* userData)
{
	auto* seen = static_cast<OwnerSeen*>(userData);
	seen->owner = RmlGui::GetCurrentContextOwner();
	seen->menuPhase = RmlGui::IsCurrentContextMenuPhase();
	++seen->calls;
}

} // namespace

TEST_CASE("Native RmlUi listeners run and are destroyed as the module that registered them")
{
	NullRenderInterface renderInterface;
	Rml::SetSystemInterface(&silentSystemInterface);
	Rml::SetRenderInterface(&renderInterface);
	REQUIRE(Rml::Initialise());
	RmlGui::ResetTestContextState();

	int menuModule = 0;
	RmlGui::SetCurrentContextOwner(&menuModule, true);
	RmlCreateContextQuery createQuery{.name = "native-listener-owner"};
	RmlCreateContextResult createResult{};
	RMLUI_API.CreateContext(&createQuery, &createResult);
	REQUIRE(createResult.success);
	auto* context = reinterpret_cast<Rml::Context*>(static_cast<uintptr_t>(createResult.contextHandle));
	auto* document = context->CreateDocument();
	REQUIRE(document != nullptr);
	document->SetInnerRML("<button id=owner-target>owner</button>");
	document->Show();
	context->Update();
	Rml::Element* target = document->GetElementById("owner-target");
	REQUIRE(target != nullptr);
	RmlContextHandleQuery rootQuery{.contextHandle = createResult.contextHandle};
	RmlContextGetElementResult rootResult{};
	RMLUI_API.ContextGetRootElement(&rootQuery, &rootResult);
	REQUIRE(rootResult.exists);
	RmlElementGetByStringQuery targetQuery{.elementHandle = rootResult.elementHandle, .value = "owner-target"};
	RmlElementGetElementResult targetResult{};
	RMLUI_API.ElementGetElementById(&targetQuery, &targetResult);
	REQUIRE(targetResult.exists);

	// on the context (its root, which has no document) and on an element of a document
	OwnerSeen onContext, onElement, contextDestroyed, elementDestroyed;
	RmlContextEventListenerCallbackQuery contextQuery{
		.contextHandle = createResult.contextHandle,
		.event = "click",
		.inCapturePhase = false,
		.callback = RecordOwner,
		.userData = &onContext,
		.destroyCallback = nullptr,
	};
	RmlEventListenerCallbackResult contextResult{};
	RMLUI_API.ContextAddEventListener(&contextQuery, &contextResult);
	REQUIRE(contextResult.success);
	RmlEventListenerCallbackQuery elementQuery{
		.elementHandle = targetResult.elementHandle,
		.event = "click",
		.inCapturePhase = false,
		.callback = RecordOwner,
		.userData = &onElement,
		.destroyCallback = nullptr,
	};
	RmlEventListenerCallbackResult elementResult{};
	RMLUI_API.ElementAddEventListener(&elementQuery, &elementResult);
	REQUIRE(elementResult.success);
	// a second pair whose destruction is recorded
	contextQuery.callback = NativeEventCallback;
	contextQuery.userData = &contextDestroyed;
	contextQuery.destroyCallback = RecordOwner;
	RMLUI_API.ContextAddEventListener(&contextQuery, &contextResult);
	REQUIRE(contextResult.success);
	elementQuery.callback = NativeEventCallback;
	elementQuery.userData = &elementDestroyed;
	elementQuery.destroyCallback = RecordOwner;
	RMLUI_API.ElementAddEventListener(&elementQuery, &elementResult);
	REQUIRE(elementResult.success);

	// the event comes from outside any module (the engine's input), and the cleanup too
	RmlGui::SetCurrentContextOwner(nullptr, false);
	target->DispatchEvent("click", Rml::Dictionary());
	CHECK(onElement.calls == 1);
	CHECK(onElement.owner == &menuModule);
	CHECK(onElement.menuPhase);
	CHECK(onContext.calls == 1);
	CHECK(onContext.owner == &menuModule);
	CHECK(onContext.menuPhase);
	CHECK(RmlGui::GetCurrentContextOwner() == nullptr);

	NativeRmlUi::ClearAllContexts(RemoveContextImmediately);
	CHECK(contextDestroyed.calls == 1);
	CHECK(contextDestroyed.owner == &menuModule);
	CHECK(contextDestroyed.menuPhase);
	CHECK(elementDestroyed.calls == 1);
	CHECK(elementDestroyed.owner == &menuModule);
	CHECK(elementDestroyed.menuPhase);

	Rml::Shutdown();
	RmlGui::ResetTestContextState();
}
