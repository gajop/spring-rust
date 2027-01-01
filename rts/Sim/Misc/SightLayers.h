/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "System/type2.h"

/// How a sight map cuts the height: evenly from the lowest solid to the highest, and in ever
/// thicker layers far over and under them.
class SightLayers {
public:
	static constexpr int COUNT = 64;

	SightLayers() { Cut(0.0f, 64.0f); }
	/// `low`: where the even layers begin. `height`: of each of those.
	SightLayers(float low, float height) { Cut(low, height); }
	/// The thinnest even layers from `bottom` to `top`.
	static SightLayers Round(float bottom, float top);

	/// Whether `y` lies in a layer at all.
	bool Reaches(float y) const { return y >= bottoms[0] && y < bottoms[COUNT]; }
	/// The layer round `y`.
	int Of(float y) const;
	/// The first layer whose middle is over `y`; COUNT if none is.
	int From(float y) const {
		const float even = (y - low) * perHeight;
		// Counted up from the lowest even one: cutting off the fraction rounds up.
		if (even >= 0.0f && even < EVEN)
			return OUTER + int(even + 0.5f);
		return FromOuter(y);
	}
	float Middle(int layer) const { return middles[layer]; }
	/// `y` to the middle of an even layer, wherever the lowest begins and however far it goes on.
	float Snap(float y) const;
	float Height() const { return height; }

	bool operator==(const SightLayers& o) const { return low == o.low && height == o.height; }

private:
	static constexpr int OUTER = 10; // on either side
	static constexpr int EVEN = COUNT - 2 * OUTER;
	void Cut(float low, float height);
	int FromOuter(float y) const;

	float low, height, perHeight;
	std::array<float, COUNT + 1> bottoms;
	std::array<float, COUNT> middles;
};

/// Layers of one square, one on top of the other, that are hidden from an observer.
struct SightShadow {
	uint32_t cell; // SightShadowMap::Cell
	uint8_t first, past;
};

// What of a sight map an ally-team's own solid cover hides, for drawing: ILosType::Hidden keeps it up to date.
struct HiddenSquares {
	std::vector<uint8_t> squares; // 1 where hidden; empty if nothing is
	int step = 0; // they are this many times doubled
	int allyTeam = -1;
	uint64_t stamp = 0; // of the counts it was made from
};

/// A count for each square of a map. Takes memory only for the blocks that hold any.
class SquareCounts {
public:
	void Init(size_t squares) { blocks.clear(); blocks.resize((squares + SIZE - 1) / SIZE); }
	int operator[](size_t square) const {
		const auto& block = blocks[square / SIZE];
		return block == nullptr ? 0 : block->counts[square % SIZE];
	}
	/// `amount` more for each of `length` squares; never to less than none.
	void Add(size_t start, size_t length, int amount);
	void Add(size_t square, int amount) {
		auto& block = blocks[square / SIZE];
		if (block == nullptr)
			block = std::make_unique<Block>();
		block->counts[square % SIZE] += amount;
		if ((block->sum += amount) == 0)
			block.reset();
	}
	size_t Bytes() const;
	bool operator==(const SquareCounts& other) const;

private:
	static constexpr size_t SIZE = 256;
	struct Block {
		std::array<uint16_t, SIZE> counts = {};
		int64_t sum = 0;
	};
	std::vector<std::unique_ptr<Block>> blocks;
};

/// How many observers have each layer of each square hidden. Takes memory only round shadows.
class SightShadowMap {
public:
	void Init(int sizeX, int sizeZ);
	/// Of a square that is on the map.
	static uint32_t Cell(uint32_t x, uint32_t z, uint32_t sizeX) {
		const uint32_t across = (sizeX + SIDE - 1) / SIDE;
		return ((z / SIDE) * across + x / SIDE) * SIDE * SIDE + (z % SIDE) * SIDE + x % SIDE;
	}
	/// The square of a cell, on the same map.
	static int2 Square(uint32_t cell, uint32_t sizeX) {
		const uint32_t across = (sizeX + SIDE - 1) / SIDE;
		const uint32_t tile = cell / (SIDE * SIDE);
		const uint32_t in = cell % (SIDE * SIDE);
		return {int(tile % across * SIDE + in % SIDE), int(tile / across * SIDE + in / SIDE)};
	}
	/// How many cells such a map has.
	static size_t Cells(uint32_t sizeX, uint32_t sizeZ) {
		return size_t((sizeX + SIDE - 1) / SIDE) * ((sizeZ + SIDE - 1) / SIDE) * SIDE * SIDE;
	}
	void Count(const std::vector<SightShadow>& shadows, int amount);
	int Hiding(uint32_t cell, int layer) const;
	/// Blocks of squares that hold a shadow.
	size_t Used() const { return used; }
	size_t Bytes() const { return (used + spare.size()) * sizeof(Tile) + (tiles.capacity() + spare.capacity()) * sizeof(tiles[0]); }
	bool operator==(const SightShadowMap& other) const;

private:
	static constexpr uint32_t SIDE = 16;
	struct Tile {
		// Held as the step from the layer under it, so a tall shadow costs no more than a flat one.
		std::array<uint16_t, SIDE * SIDE * SightLayers::COUNT> steps = {};
		int shadows = 0;
	};
	std::vector<std::unique_ptr<Tile>> tiles;
	std::vector<std::unique_ptr<Tile>> spare; // all zero
	size_t used = 0;
};
