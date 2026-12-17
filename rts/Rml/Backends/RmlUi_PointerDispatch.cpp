/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "RmlUi_PointerDispatch.h"

#include "RmlUi_GameShaders.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>
#include <RmlUi/Core/Event.h>
#include <RmlUi/Core/EventListener.h>

namespace RmlGui {

namespace {

// Moves the context's pointer to what is seen at `at`, or takes it off the context.
bool PutPointer(Rml::Context* context, Rml::Vector2i at, int modifiers)
{
	const auto point = MapPointerThroughFilters(context, at);
	if (point)
		context->ProcessMouseMove(point->x, point->y, modifiers);
	else
		context->ProcessMouseLeave();
	return point.has_value();
}

// Whether something of a context that cannot have the pointer at `at` is seen there.
bool IsSeenAt(Rml::Context* context, Rml::Vector2i at)
{
	const Rml::Element* seen = ElementSeenAt(context, Rml::Vector2f(at));
	return seen != nullptr && seen != context->GetRootElement();
}

struct Swallow final : Rml::EventListener {
	void ProcessEvent(Rml::Event& event) override { event.StopImmediatePropagation(); }
};

// Lets go of the left button over no element. RmlUi has no call for it: without the pointer it
// clicks nothing, but drops what is dragged on the element it was last over, and then looks under
// the pointer again. The root hears those events first, and they end there; the dragged element gets
// its `dragend` and the one it was over its `dragout`. Returns whether something was pressed.
bool LetGoOverNothing(Rml::Context* context, int modifiers)
{
	using Rml::EventId;
	context->ProcessMouseLeave();
	Swallow swallow;
	Rml::Element* root = context->GetRootElement();
	const EventId swallowed[] = {EventId::Dragdrop, EventId::Mouseover, EventId::Mousemove, EventId::Mouseout};
	for (const EventId id: swallowed)
		root->AddEventListener(id, &swallow, true);
	const bool pressed = !context->ProcessMouseButtonUp(0, modifiers);
	context->ProcessMouseLeave();
	for (const EventId id: swallowed)
		root->RemoveEventListener(id, &swallow, true);
	return pressed;
}

} // namespace

bool PointerDispatch::Move(Rml::Vector2i at, int modifiers)
{
	position = at;
	if (nowhere_pressed != 0)
		return true;
	bool taken = false;
	contexts([&](Rml::Context* context) {
		const bool reached = PutPointer(context, at, modifiers);
		taken = context->IsMouseInteracting() || (!reached && IsSeenAt(context, at));
		return taken;
	});
	return taken;
}

Rml::Context* PointerDispatch::Press(Rml::Vector2i at, int button, int modifiers)
{
	position = at;
	nowhere_pressed &= ~(1u << button);
	Rml::Context* taken = nullptr;
	contexts([&](Rml::Context* context) {
		if (taken == nullptr) {
			if (PutPointer(context, at, modifiers)) {
				if (!context->ProcessMouseButtonDown(button, modifiers))
					taken = context;
			} else if (IsSeenAt(context, at)) {
				nowhere_pressed |= 1u << button;
				taken = context;
			}
		}
		if (taken != context) {
			if (Rml::Element* focus = context->GetFocusElement())
				focus->Blur();
		}
		return false;
	});
	return taken;
}

bool PointerDispatch::Release(Rml::Vector2i at, int button, int modifiers)
{
	if ((nowhere_pressed & (1u << button)) != 0) {
		nowhere_pressed &= ~(1u << button);
		Move(at, modifiers);
		return true;
	}
	position = at;
	bool taken = false;
	contexts([&](Rml::Context* context) {
		if (PutPointer(context, at, modifiers))
			taken = !context->ProcessMouseButtonUp(button, modifiers);
		else
			taken = (button == 0 ? LetGoOverNothing(context, modifiers) : !context->ProcessMouseButtonUp(button, modifiers)) ||
				IsSeenAt(context, at);
		return taken;
	});
	return taken;
}

bool PointerDispatch::Wheel(float delta, int modifiers)
{
	bool taken = false;
	contexts([&](Rml::Context* context) {
		taken = !context->ProcessMouseWheel(delta, modifiers) ||
			(!MapPointerThroughFilters(context, position) && IsSeenAt(context, position));
		return taken;
	});
	return taken;
}

void PointerDispatch::Cancel()
{
	Forget();
	contexts([](Rml::Context* context) {
		LetGoOverNothing(context, 0);
		return false;
	});
}

} // namespace RmlGui
