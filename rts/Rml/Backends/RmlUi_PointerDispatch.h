/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <RmlUi/Core/Types.h>

#include <optional>
#include <type_traits>
#include <utility>

namespace RmlGui {

// Gives the mouse to the contexts that lie over each other, front to back, until one takes it. Each
// is hit-tested at the point its bent pictures lead to (MapPointerThroughFilters).
//
// Where something is seen that RmlUi cannot be led to, the mouse is over the interface and reaches
// nothing in it: the context has no pointer over it, and a press, the moves until it is let go and
// its release go no further, as does the wheel. Where nothing is seen it is the next context's.
//
// A press or drag begun elsewhere waits while the pointer is where a context cannot have it, and
// goes on when it is back. Let go there it ends over no element: no click and no drop. So does a press
// in a context below one that takes its release.

// A call to something callable while it lives, without a copy or an allocation (a `function_ref`).
class ServeContext {
public:
	template<typename Serve, typename = std::enable_if_t<!std::is_same_v<std::decay_t<Serve>, ServeContext>>>
	ServeContext(Serve&& serve)
		: object(const_cast<void*>(static_cast<const void*>(&serve)))
		, call([](void* object, Rml::Context* context) -> bool { return (*static_cast<std::remove_reference_t<Serve>*>(object))(context); })
	{
	}
	bool operator()(Rml::Context* context) const { return call(object, context); }

private:
	void* object;
	bool (*call)(void*, Rml::Context*);
};

class PointerDispatch {
public:
	// Calls its argument for each context that takes input, front to back, until it returns true.
	using Contexts = void (*)(ServeContext serve);
	explicit PointerDispatch(Contexts contexts) : contexts(contexts) {}

	// Lets go of the left button over no element: no mouseup, no click and no drop; a drag gets its
	// dragout and dragend. Returns whether something in the context was pressed.
	static bool LetGoOverNothing(Rml::Context* context, int modifiers);
	// Lets go of a button at the point RmlUi has the pointer (MapPointerThroughFilters), or over
	// nothing without one. Returns whether the context took the release.
	static bool LetGoAt(Rml::Context* context, std::optional<Rml::Vector2i> at, int button, int modifiers);

	// Buttons and modifiers are RmlUi's. Each returns whether a context took the event.
	bool Move(Rml::Vector2i at, int modifiers);
	// The context that took it, or null; the others lose their focus.
	Rml::Context* Press(Rml::Vector2i at, int button, int modifiers);
	bool Release(Rml::Vector2i at, int button, int modifiers);
	bool Wheel(float delta, int modifiers);

	// Ends every press and drag over no element and takes the pointer off the contexts.
	void Cancel();
	// Forgets the presses that reached nothing and who has the left button, when their releases
	// will not be seen (the window lost focus, or the pointer passes to another owner).
	// Returns the context the left button was pressed in, for the caller to let go of it.
	Rml::Context* Forget()
	{
		nowhere_pressed = 0;
		return std::exchange(left_pressed_in, nullptr);
	}
	// When the context is gone.
	void Forget(const Rml::Context* context)
	{
		if (left_pressed_in == context)
			left_pressed_in = nullptr;
	}

private:
	Contexts contexts;
	// Where the pointer was last.
	Rml::Vector2i position;
	// A bit for each button pressed on what cannot be reached.
	unsigned nowhere_pressed = 0;
	// The context the left button was pressed in, until it is let go.
	Rml::Context* left_pressed_in = nullptr;
};

} // namespace RmlGui
