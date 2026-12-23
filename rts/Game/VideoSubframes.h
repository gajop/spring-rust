/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

/// While recording video with VideoCapturingSubframes = N: which of a simulation frame's N draws,
/// at time offsets 0, 1/N, ..., comes next.
class VideoSubframes {
public:
	struct Input {
		bool recording;
		/// Recordings started so far: one stopped and started again between two draws is a new one.
		unsigned int starts;
		bool paused;
		/// The simulation frame drawn.
		int frame;
		/// N, read only when a recording starts (`Starting`) and kept for it: a count changed part
		/// way would skip or repeat offsets.
		int count;
	};
	struct Output {
		/// All of this frame's draws are done: ask for the next instead of drawing.
		bool advance = false;
		/// The draw's time offset is to be set, to `offset`.
		bool setOffset = false;
		float offset = 0.0f;
	};

	/// Whether the next draw, recorded, is the first of a recording.
	bool Starting(unsigned int recordStarts) const { return !active || recordStarts != starts; }

	Output Next(const Input& in)
	{
		if (!in.recording) {
			active = false;
			return {};
		}
		const bool starting = Starting(in.starts);
		if (starting) {
			active = true;
			starts = in.starts;
			count = (in.count > 1) ? in.count : 1;
		}
		if (starting || in.frame != frame) {
			frame = in.frame;
			index = 0;
			// From 0, and at the start of any recording, paused or not: one sample a frame does
			// not keep the offset an earlier recording stopped at.
			return {false, starting || count > 1, 0.0f};
		}
		// Paused, the same draw over and over; it goes on from there.
		if (in.paused)
			return {};
		if (index + 1 >= count)
			return {true, false, 0.0f};
		index++;
		return {false, true, float(index) / float(count)};
	}

private:
	bool active = false;
	unsigned int starts = 0;
	int count = 1;
	int frame = -1;
	int index = 0;
};
