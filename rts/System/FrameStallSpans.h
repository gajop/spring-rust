/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "System/Misc/SpringTime.h"
#include "System/StringUtil.h"

// What ran for long inside the frame a thread is timing (FrameStall.h).
namespace FrameStall {
	// The thread is inside a frame that is being timed.
	inline thread_local bool watching = false;
	// Also time module callins; the drawing thread only, the simulation calls too many of them.
	inline thread_local bool watchingCallins = false;

	inline constexpr float MIN_SPAN_MS = 5.0f;

	struct Span {
		std::string name;
		spring_time start;
		spring_time end;
	};
	// The thread's own list. In a function: MinGW gives an inline thread_local with a constructor one
	// initialiser in every object file, and the link fails.
	inline std::vector<Span>& Spans()
	{
		static thread_local std::vector<Span> spans;
		return spans;
	}

	// Something inside the frame ended; the caller checks `watching` and MIN_SPAN_MS.
	inline void AddSpan(std::string name, spring_time start, spring_time duration)
	{
		Spans().push_back({std::move(name), start, start + duration});
	}

	// Times one module's callin for as long as it lives, where they are timed.
	class CallinSpan {
	public:
		// `module` outlives this.
		CallinSpan(std::string_view callin, const std::string& module)
			: callin(callin), module(module), start(watchingCallins ? spring_gettime() : spring_notime) {}
		~CallinSpan()
		{
			if (!watchingCallins)
				return;
			const spring_time took = spring_gettime() - start;
			if (took.toMilliSecsf() >= MIN_SPAN_MS)
				AddSpan(std::string(callin) + " in " + module, start, took);
		}
		CallinSpan(const CallinSpan&) = delete;
		CallinSpan& operator=(const CallinSpan&) = delete;
	private:
		std::string_view callin;
		const std::string& module;
		spring_time start;
	};

	// Spans in time order with their milliseconds, inner ones in brackets:
	// "Draw 280 [Draw::World 270 [DrawWorld in look 268]], Misc::SwapBuffers 9".
	inline std::string Describe(std::vector<Span> spans)
	{
		// An outer span starts first; of two that start together the longer one is outside.
		std::stable_sort(spans.begin(), spans.end(), [](const Span& a, const Span& b) {
			return a.start < b.start || (a.start <= b.start && b.end < a.end);
		});
		struct Open {
			spring_time end;
			bool bracket = false;
		};
		std::vector<Open> open;
		std::string text;
		const auto close = [&] {
			if (open.back().bracket)
				text += "]";
			open.pop_back();
		};
		for (const Span& span: spans) {
			while (!open.empty() && open.back().end <= span.start)
				close();
			if (!open.empty() && !open.back().bracket) {
				open.back().bracket = true;
				text += " [";
			} else if (!text.empty()) {
				text += ", ";
			}
			text += span.name + " " + FloatToString((span.end - span.start).toMilliSecsf(), "%.0f");
			open.push_back({span.end});
		}
		while (!open.empty())
			close();
		return text.empty() ? "nothing the engine times" : text;
	}

	// How long a frame may take before it counts as a stall: `limitMs`, or several times what this
	// machine's frames usually take when that is longer. 0 turns the report off.
	inline float Threshold(float limitMs, float usualMs)
	{
		constexpr float TIMES_USUAL = 4.0f;
		return (limitMs <= 0.0f) ? 0.0f : std::max(limitMs, usualMs * TIMES_USUAL);
	}
}
