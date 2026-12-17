/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "RmlUi_PointerDispatch.h"

#include "RmlUi_GameShaders.h"

#include <RmlUi/Core/Context.h>
#include <RmlUi/Core/Element.h>

#include <utility>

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

} // namespace

bool PointerDispatch::LetGoOverNothing(Rml::Context* context, int modifiers)
{
	context->ProcessMouseLeave();
	return !context->ProcessMouseButtonCancel(0, modifiers);
}

bool PointerDispatch::LetGoAt(Rml::Context* context, std::optional<Rml::Vector2i> at, int button, int modifiers)
{
	if (!at && button == 0)
		return LetGoOverNothing(context, modifiers);
	if (at)
		context->ProcessMouseMove(at->x, at->y, modifiers);
	else
		context->ProcessMouseLeave();
	return !context->ProcessMouseButtonUp(button, modifiers);
}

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
	if (button == 0)
		left_pressed_in = nullptr;
	Rml::Context* taken = nullptr;
	contexts([&](Rml::Context* context) {
		if (taken == nullptr) {
			if (PutPointer(context, at, modifiers)) {
				if (!context->ProcessMouseButtonDown(button, modifiers))
					taken = context;
				if (taken != nullptr && button == 0)
					left_pressed_in = context;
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
	const Rml::Context* pressed_in = button == 0 ? std::exchange(left_pressed_in, nullptr) : nullptr;
	contexts([&](Rml::Context* context) {
		if (context == pressed_in)
			pressed_in = nullptr; // told
		if (PutPointer(context, at, modifiers))
			taken = !context->ProcessMouseButtonUp(button, modifiers);
		else
			taken = (button == 0 ? LetGoOverNothing(context, modifiers) : !context->ProcessMouseButtonUp(button, modifiers)) ||
				IsSeenAt(context, at);
		return taken;
	});
	// One above it took the release: the press ends where it was, over nothing.
	if (pressed_in != nullptr) {
		contexts([&](Rml::Context* context) {
			if (context != pressed_in)
				return false;
			LetGoOverNothing(context, modifiers);
			return true;
		});
	}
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
