/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <RmlUi/Core/Types.h>

#include <functional>

namespace RmlGui {

// Gives the mouse to the contexts that lie over each other, front to back, until one takes it. Each
// is hit-tested at the point its bent pictures lead to (MapPointerThroughFilters).
//
// Where something is seen that RmlUi cannot be led to, the mouse is over the interface and reaches
// nothing in it: the context has no pointer over it, and a press, the moves until it is let go and
// its release go no further, as does the wheel. Where nothing is seen it is the next context's.
//
// A press or drag begun elsewhere waits while the pointer is where a context cannot have it, and
// goes on when it is back. Let go there it ends over no element: no click and no drop.
class PointerDispatch {
public:
	// Calls its argument for each context that takes input, front to back, until it returns true.
	using Contexts = void (*)(const std::function<bool(Rml::Context*)>& serve);
	explicit PointerDispatch(Contexts contexts) : contexts(contexts) {}

	// Buttons and modifiers are RmlUi's. Each returns whether a context took the event.
	bool Move(Rml::Vector2i at, int modifiers);
	// The context that took it, or null; the others lose their focus.
	Rml::Context* Press(Rml::Vector2i at, int button, int modifiers);
	bool Release(Rml::Vector2i at, int button, int modifiers);
	bool Wheel(float delta, int modifiers);

	// Ends every press and drag over no element and takes the pointer off the contexts.
	void Cancel();
	// Forgets the presses that reached nothing, when their release will not be seen.
	void Forget() { nowhere_pressed = 0; }

private:
	Contexts contexts;
	// Where the pointer was last.
	Rml::Vector2i position;
	// A bit for each button pressed on what cannot be reached.
	unsigned nowhere_pressed = 0;
};

} // namespace RmlGui
