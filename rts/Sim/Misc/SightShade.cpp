/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SightShade.h"

#include <algorithm>
#include <bit>
#include <map>
#include <set>

namespace {
constexpr float OUTER_GROWTH = 1.5f;
constexpr size_t SPARE_TILES = 256;
}


//////////////////////////////////////////////////////////////////////
// SightLayers
//////////////////////////////////////////////////////////////////////

SightLayers SightLayers::Round(float bottom, float top)
{
	constexpr int SLACK = 4; // the lowest moves by so many at once, to stay where it is when solids drift
	const float height = std::max(4.0f, std::ceil((top - bottom) / ((EVEN - SLACK) * 16.0f))) * 16.0f;
	const float step = height * SLACK;
	return {std::floor((bottom + top) * 0.5f / step + 0.5f) * step - height * EVEN * 0.5f, height};
}

void SightLayers::Cut(float low_, float height_)
{
	low = low_;
	height = height_;
	perHeight = 1.0f / height;
	for (int i = 0; i <= EVEN; ++i)
		bottoms[OUTER + i] = low + height * i;
	float thick = height;
	for (int i = 1; i <= OUTER; ++i) {
		thick *= OUTER_GROWTH;
		bottoms[OUTER - i] = bottoms[OUTER - i + 1] - thick;
		bottoms[COUNT - OUTER + i] = bottoms[COUNT - OUTER + i - 1] + thick;
	}
	for (int i = 0; i < COUNT; ++i)
		middles[i] = (bottoms[i] + bottoms[i + 1]) * 0.5f;
}

int SightLayers::Of(float y) const
{
	const float even = (y - low) * perHeight;
	if (even >= 0.0f && even < EVEN)
		return OUTER + int(even);
	int layer = even < 0.0f ? OUTER - 1 : COUNT - OUTER;
	while (layer > 0 && y < bottoms[layer])
		--layer;
	while (layer < COUNT - 1 && y >= bottoms[layer + 1])
		++layer;
	return layer;
}

int SightLayers::FromOuter(float y) const
{
	if (y < low) {
		int layer = 0;
		while (layer < OUTER && middles[layer] <= y)
			++layer;
		return layer;
	}
	int layer = COUNT;
	while (layer > COUNT - OUTER && middles[layer - 1] > y)
		--layer;
	return layer;
}

float SightLayers::Snap(float y) const
{
	return (std::floor(y / height) + 0.5f) * height;
}


//////////////////////////////////////////////////////////////////////
// SightShadowMap
//////////////////////////////////////////////////////////////////////

void SquareCounts::Add(size_t start, size_t length, int amount)
{
	while (length > 0) {
		auto& block = blocks[start / SIZE];
		const size_t first = start % SIZE;
		const size_t here = std::min(length, SIZE - first);
		if (block == nullptr)
			block = std::make_unique<Block>();
		for (size_t i = first; i < first + here; ++i)
			block->counts[i] += amount;
		block->sum += int64_t(amount) * int64_t(here);
		if (block->sum == 0)
			block.reset();
		start += here;
		length -= here;
	}
}

size_t SquareCounts::Bytes() const
{
	const auto held = std::count_if(blocks.begin(), blocks.end(), [](const auto& block) { return block != nullptr; });
	return blocks.capacity() * sizeof(blocks[0]) + size_t(held) * sizeof(Block);
}

bool SquareCounts::operator==(const SquareCounts& other) const
{
	return std::equal(blocks.begin(), blocks.end(), other.blocks.begin(), other.blocks.end(), [](const auto& a, const auto& b) {
		return (a == nullptr) == (b == nullptr) && (a == nullptr || a->counts == b->counts);
	});
}

void SightShadowMap::Init(int sizeX, int sizeZ)
{
	tiles.clear();
	tiles.resize(size_t((sizeX + SIDE - 1) / SIDE) * ((sizeZ + SIDE - 1) / SIDE));
	spare.clear();
	used = 0;
}

void SightShadowMap::Count(const std::vector<SightShadow>& shadows, int amount)
{
	for (const SightShadow& shadow: shadows) {
		auto& tile = tiles[shadow.cell / (SIDE * SIDE)];
		if (tile == nullptr) {
			if (spare.empty()) {
				tile = std::make_unique<Tile>();
			} else {
				tile = std::move(spare.back());
				spare.pop_back();
			}
			++used;
		}
		uint16_t* steps = &tile->steps[size_t(shadow.cell % (SIDE * SIDE)) * SightLayers::COUNT];
		steps[shadow.first] += amount;
		if (shadow.past < SightLayers::COUNT)
			steps[shadow.past] -= amount;
		tile->shadows += amount;
		if (tile->shadows != 0)
			continue;
		// What was added has all been taken away, so it is all zero again.
		if (spare.size() < SPARE_TILES)
			spare.push_back(std::move(tile));
		tile.reset();
		--used;
	}
}

bool SightShadowMap::operator==(const SightShadowMap& other) const
{
	return tiles.size() == other.tiles.size() && std::equal(tiles.begin(), tiles.end(), other.tiles.begin(), [](const auto& a, const auto& b) {
		return (a == nullptr) == (b == nullptr) && (a == nullptr || (a->shadows == b->shadows && a->steps == b->steps));
	});
}

int SightShadowMap::Hiding(uint32_t cell, int layer) const
{
	const auto& tile = tiles[cell / (SIDE * SIDE)];
	if (tile == nullptr)
		return 0;
	const uint16_t* steps = &tile->steps[size_t(cell % (SIDE * SIDE)) * SightLayers::COUNT];
	uint16_t hiding = 0;
	for (int i = 0; i <= layer; ++i)
		hiding += steps[i];
	return hiding;
}


//////////////////////////////////////////////////////////////////////
// ShadeOutline
//////////////////////////////////////////////////////////////////////

ShadeOutline ShadeOutline::Build(const std::vector<float3>& corners, float detail)
{
	ShadeOutline outline;
	std::map<std::array<int, 3>, int> places;
	const auto place = [&](const float3& p) {
		const std::array<int, 3> key = {int(std::floor(p.x / detail + 0.5f)), int(std::floor(p.y / detail + 0.5f)), int(std::floor(p.z / detail + 0.5f))};
		const auto [it, added] = places.try_emplace(key, int(outline.points.size()));
		if (added)
			outline.points.push_back(p);
		return it->second;
	};
	// In a fixed order. What is thinner than the detail folds into a sheet, which hides as much:
	// its two faces both stay.
	std::map<std::array<int, 3>, int> wound;
	std::set<std::pair<int, int>> thin; // what is left of triangles with two corners in one place
	for (size_t i = 0; i + 2 < corners.size(); i += 3) {
		std::array<int, 3> c = {place(corners[i]), place(corners[i + 1]), place(corners[i + 2])};
		if (c[0] == c[1] || c[1] == c[2] || c[2] == c[0]) {
			const auto [low, high] = std::minmax_element(c.begin(), c.end());
			if (*low != *high)
				thin.emplace(*low, *high);
			continue;
		}
		std::rotate(c.begin(), std::min_element(c.begin(), c.end()), c.end());
		++wound[c];
	}
	// The triangles running along each side from the lower point to the higher, and those back.
	std::map<std::pair<int, int>, std::array<std::vector<int>, 2>> ends;
	for (const auto& [c, times]: wound) {
		for (int copy = 0; copy < times; ++copy) {
			const float3& at = outline.points[c[0]];
			const float3 normal = (outline.points[c[1]] - at).cross(outline.points[c[2]] - at);
			const int face = outline.faces.size();
			outline.faces.push_back(c);
			outline.offsets.push_back(normal.dot(at));
			for (int a = 0; a < 3; ++a) {
				outline.normals[a].push_back(normal[a]);
				const int from = c[a];
				const int to = c[(a + 1) % 3];
				ends[std::minmax(from, to)][from > to].push_back(face);
			}
		}
	}
	// A part that leaves points or lines and no triangle is gone: a rod, say, thinner than the detail.
	std::vector<bool> used(outline.points.size(), false);
	for (const auto& face: outline.faces) {
		for (int corner: face)
			used[corner] = true;
	}
	outline.whole = std::find(used.begin(), used.end(), false) == used.end()
		&& std::all_of(thin.begin(), thin.end(), [&](const auto& line) { return ends.contains(line); });
	const int none = outline.faces.size();
	for (const auto& [side, along]: ends) {
		for (size_t i = 0; i < std::max(along[0].size(), along[1].size()); ++i) {
			const int first = i < along[0].size() ? along[0][i] : none;
			const int second = i < along[1].size() ? along[1][i] : none;
			outline.sides.push_back({side.first, side.second, first, second});
		}
	}
	return outline;
}

ShadeOutline ShadeOutline::Fit(const std::vector<float3>& corners)
{
	float size = 0.0f;
	for (const float3& corner: corners)
		size = std::max(size, corner.Length());

	// What it covers, seen from all round.
	const auto covers = [](const auto& normals) {
		std::array<float, 13> areas = {};
		for (const float3& normal: normals) {
			int i = 0;
			for (const auto& [x, y, z]: {std::array{1, 0, 0}, {0, 1, 0}, {0, 0, 1}, {1, 1, 0}, {1, -1, 0}, {0, 1, 1}, {0, 1, -1}, {1, 0, 1}, {-1, 0, 1}, {1, 1, 1}, {-1, 1, 1}, {1, -1, 1}, {1, 1, -1}})
				areas[i++] += std::abs(normal.x * x + normal.y * y + normal.z * z);
		}
		return areas;
	};
	std::vector<float3> normals;
	for (size_t i = 0; i + 2 < corners.size(); i += 3)
		normals.push_back((corners[i + 1] - corners[i]).cross(corners[i + 2] - corners[i]));
	const auto whole = covers(normals);

	constexpr float KEPT = 0.9f;
	for (float detail = std::clamp(size / 16.0f, 1.0f, 256.0f); ; detail *= 0.5f) {
		ShadeOutline outline = Build(corners, detail);
		normals.clear();
		for (size_t i = 0; i < outline.faces.size(); ++i)
			normals.emplace_back(outline.normals[0][i], outline.normals[1][i], outline.normals[2][i]);
		const auto left = covers(normals);
		bool same = true;
		for (size_t i = 0; i < whole.size(); ++i)
			same &= left[i] >= whole[i] * KEPT;
		if ((same && outline.whole) || detail < 0.1f)
			return outline;
	}
}

size_t ShadeOutline::From(const float3& eye, std::vector<int8_t>& facing, std::vector<Edge>& found) const
{
	const size_t count = faces.size();
	constexpr size_t BLOCK = 16; // so many are worked out at once
	facing.resize(std::max(count + 1, (count + BLOCK - 1) / BLOCK * BLOCK));
	const float* x = normals[0].data();
	const float* y = normals[1].data();
	const float* z = normals[2].data();
	const float* offset = offsets.data();
	int8_t* face = facing.data();
	const float ex = eye.x, ey = eye.y, ez = eye.z;
	const auto toward = [&](size_t i) { return int8_t(2 * (x[i] * ex + y[i] * ey + z[i] * ez > offset[i]) - 1); };
	size_t done = 0;
	for (; done + BLOCK <= count; done += BLOCK) {
		int over[BLOCK];
		for (size_t i = 0; i < BLOCK; ++i)
			over[i] = x[done + i] * ex + y[done + i] * ey + z[done + i] * ez > offset[done + i];
		for (size_t i = 0; i < BLOCK; ++i)
			face[done + i] = int8_t(2 * over[i] - 1);
	}
	for (; done < count; ++done)
		face[done] = toward(done);
	facing[count] = 0; // the triangle that is not there
	// Every triangle covers something, whichever hand it shows. Turned to run left round as seen
	// from the eye, their sides cancel wherever the cover goes on, and close up where it does not.
	// Which way a side goes is hard to foresee, so no branch on it.
	if (found.size() < sides.size())
		found.resize(sides.size());
	Edge* edges = found.data();
	const Side* all = sides.data();
	size_t kept = 0;
	for (int i = 0, last = int(sides.size()); i < last; ++i) {
		edges[kept].a = i;
		kept += (face[all[i].first] != face[all[i].second]);
	}
	for (size_t i = 0; i < kept; ++i) {
		const Side& side = all[edges[i].a];
		edges[i] = {side.a, side.b, face[side.first] - face[side.second]};
	}
	return kept;
}

bool ShadeOutline::Holds(const float3& eye) const
{
	// The surface over the eye that faces up, less that which faces down. Looking down on a triangle,
	// its sides pass an even number of times to the right of a point outside it. Two that share a
	// side see it alike, so a point on one is in just one of them.
	int over = 0;
	for (size_t i = 0; i < faces.size(); ++i) {
		const auto& face = faces[i];
		bool in = false;
		for (int k = 0; k < 3; ++k) {
			const auto [first, second] = std::minmax(face[k], face[(k + 1) % 3]);
			const float3& a = points[first];
			const float3& b = points[second];
			if ((a.z <= eye.z) != (b.z <= eye.z))
				in ^= (a.x + (b.x - a.x) * ((eye.z - a.z) / (b.z - a.z)) > eye.x);
		}
		if (!in || normals[1][i] == 0.0f)
			continue;
		const bool up = normals[1][i] > 0.0f;
		const bool outside = normals[0][i] * eye.x + normals[1][i] * eye.y + normals[2][i] * eye.z > offsets[i];
		if (up != outside)
			over += up ? 1 : -1;
	}
	return over != 0; // whichever way round it is wound
}

bool ShadeOutline::Touches(const float3& eye, float gap) const
{
	for (size_t i = 0; i < faces.size(); ++i) {
		const float3 normal(normals[0][i], normals[1][i], normals[2][i]);
		if (std::abs(normal.dot(eye) - offsets[i]) > gap * normal.Length())
			continue;
		const float3& a = points[faces[i][0]];
		const float3& b = points[faces[i][1]];
		const float3& c = points[faces[i][2]];
		const float3 low = float3::min(a, float3::min(b, c));
		const float3 high = float3::max(a, float3::max(b, c));
		if (eye.x >= low.x - gap && eye.x <= high.x + gap && eye.y >= low.y - gap && eye.y <= high.y + gap && eye.z >= low.z - gap && eye.z <= high.z + gap)
			return true;
	}
	return false;
}

float ShadeOutline::Meets(const float3& eye, const float3& along) const
{
	float nearest = INFINITY;
	for (const auto& face: faces) {
		const float3& at = points[face[0]];
		const float3 ab = points[face[1]] - at;
		const float3 ac = points[face[2]] - at;
		const float3 h = along.cross(ac);
		const float det = ab.dot(h);
		if (det == 0.0f)
			continue;
		const float3 s = eye - at;
		const float u = s.dot(h) / det;
		const float3 q = s.cross(ab);
		const float v = along.dot(q) / det;
		const float t = ac.dot(q) / det;
		if (u >= 0.0f && v >= 0.0f && u + v <= 1.0f && t >= 0.0f)
			nearest = std::min(nearest, t);
	}
	return nearest;
}


//////////////////////////////////////////////////////////////////////
// SightShade
//////////////////////////////////////////////////////////////////////

void SightShade::Solid::Place(const CMatrix44f& where, const ShadeOutline* shape)
{
	outline = shape;
	toWorld = where;
	toModel = where.Invert();
	points.clear();
	low = float3(1e9f, 1e9f, 1e9f);
	high = -low;
	for (const float3& point: shape->Points()) {
		points.push_back(toWorld.Mul(point));
		low = float3::min(low, points.back());
		high = float3::max(high, points.back());
	}
}

SightShade::Fan::Fan(int radius): radius(radius), ways(std::max(4 * radius, 8))
{
	std::vector<std::vector<Step>> steps(ways);
	for (int z = -radius; z <= radius; ++z) {
		for (int x = -radius; x <= radius; ++x) {
			if (x == 0 && z == 0)
				continue;
			const float distance = math::sqrt(float(x * x + z * z));
			if (distance <= radius + 1)
				steps[Way(x, z)].push_back({x, z, distance});
		}
	}
	for (auto& way: steps) {
		std::stable_sort(way.begin(), way.end(), [](const Step& a, const Step& b) { return a.distance < b.distance; });
		starts.push_back(all.size());
		all.insert(all.end(), way.begin(), way.end());
	}
	starts.push_back(all.size());
	for (int w = 0; w < ways; ++w)
		directions.push_back(Direction(w));
}

float SightShade::Fan::Turn(float x, float z) const
{
	const float ax = std::abs(x);
	const float az = std::abs(z);
	// Straight over the observer any way will do, so long as it is always the same.
	if (ax == 0.0f && az == 0.0f)
		return 0.0f;
	float turn; // 0..8
	if (ax >= az)
		turn = x > 0.0f ? 1.0f + z / ax : 5.0f - z / ax;
	else
		turn = z > 0.0f ? 3.0f - x / az : 7.0f + x / az;
	return std::max(turn, 0.0f) * ways * 0.125f;
}

float3 SightShade::Fan::Direction(int way) const
{
	const float turn = (way + 0.5f) * 8.0f / ways;
	float3 d;
	if (turn < 2.0f)
		d = float3(1.0f, 0.0f, turn - 1.0f);
	else if (turn < 4.0f)
		d = float3(3.0f - turn, 0.0f, 1.0f);
	else if (turn < 6.0f)
		d = float3(-1.0f, 0.0f, 5.0f - turn);
	else
		d = float3(turn - 7.0f, 0.0f, -1.0f);
	return d / math::sqrt(d.x * d.x + d.z * d.z);
}

// Finds where an edge crosses the middle of the ways between its ends. An end shared by two edges
// always falls between the same two ways, so a closed outline stays closed.
void SightShade::Project(const float3& a, const float3& b, int turn, const Fan& fan, std::vector<Work::Crossing>& found)
{
	const bool ahead = a.x * b.z - a.z * b.x >= 0.0f;
	const float3& from = ahead ? a : b;
	const float3& to = ahead ? b : a;
	const int end = fan.After(to.x, to.z);
	const float3 along = to - from;
	for (int way = fan.After(from.x, from.z); way != end; way = (way + 1 == fan.ways) ? 0 : way + 1) {
		const float3& d = fan.directions[way];
		const float across = d.x * along.z - d.z * along.x;
		const float t = across != 0.0f ? std::clamp((d.z * from.x - d.x * from.z) / across, 0.0f, 1.0f) : 0.0f;
		const float3 p = from + along * t;
		// Right over the observer it is as good as straight up or down.
		const float distance = std::max(p.x * d.x + p.z * d.z, 1.0f);
		found.push_back({way, p.y / distance, distance, ahead ? turn : -turn});
	}
}

bool SightShade::FindClear(float3& eye, float square, float layer, const std::vector<const Solid*>& solids)
{
	// Right on the surface it would see into the solid.
	constexpr float GAP = 0.5f;
	const auto clear = [&](const float3& p) {
		return std::none_of(solids.begin(), solids.end(), [&](const Solid* solid) {
			if (p.x < solid->low.x - GAP || p.x > solid->high.x + GAP || p.y < solid->low.y - GAP || p.y > solid->high.y + GAP || p.z < solid->low.z - GAP || p.z > solid->high.z + GAP)
				return false;
			const float3 at = solid->toModel.Mul(p);
			return solid->outline->Holds(at) || solid->outline->Touches(at, GAP);
		});
	};
	if (clear(eye))
		return true;
	// The sides of its cell, then its edges, then its corners.
	for (int away = 1; away <= 3; ++away) {
		for (int i = 0; i < 27; ++i) {
			const int x = i % 3 - 1, y = i / 3 % 3 - 1, z = i / 9 - 1;
			if (std::abs(x) + std::abs(y) + std::abs(z) != away)
				continue;
			const float3 p = eye + float3(x * square, y * layer, z * square) * 0.5f;
			if (clear(p)) {
				eye = p;
				return true;
			}
		}
	}
	return false;
}

void SightShade::HideAll(const Reach& reach, std::vector<SightShadow>& shadows)
{
	shadows.clear();
	for (int z = std::max(reach.z - reach.radius, 0); z <= std::min(reach.z + reach.radius, reach.sizeZ - 1); ++z) {
		for (int x = std::max(reach.x - reach.radius, 0); x <= std::min(reach.x + reach.radius, reach.sizeX - 1); ++x) {
			if (reach.covered == nullptr || (*reach.covered)[size_t(z) * reach.sizeX + x])
				shadows.push_back({SightShadowMap::Cell(x, z, reach.sizeX), 0, SightLayers::COUNT});
		}
	}
}

void SightShade::Cast(const float3& eye, const Reach& reach, const SightLayers& cut, const Fan& fan,
	const std::vector<const Solid*>& solids, Work& work, std::vector<SightShadow>& shadows)
{
	shadows.clear();
	const int extent = reach.radius + 1;
	const int across = 2 * extent + 1;
	if (work.layers.size() < size_t(across) * across)
		work.layers.resize(size_t(across) * across, 0);
	work.touched.clear();

	const auto hide = [&](int x, int z, uint64_t layers) {
		const int sx = reach.x + x;
		const int sz = reach.z + z;
		if (layers == 0 || sx < 0 || sz < 0 || sx >= reach.sizeX || sz >= reach.sizeZ)
			return;
		if (reach.covered != nullptr && !(*reach.covered)[size_t(sz) * reach.sizeX + sx])
			return;
		const int place = (z + extent) * across + x + extent;
		if (work.layers[place] == 0)
			work.touched.push_back(place);
		work.layers[place] |= layers;
	};
	// Those with their middle between two heights.
	const auto between = [&](float low, float high) {
		const int first = cut.From(eye.y + low);
		const int past = cut.From(eye.y + high);
		return first < past ? (~uint64_t(0) >> (SightLayers::COUNT - (past - first))) << first : 0;
	};

	for (const Solid* solid: solids) {
		work.found.clear();
		const size_t edges = solid->outline->From(solid->toModel.Mul(eye), work.facing, work.edges);
		for (size_t i = 0; i < edges; ++i) {
			const auto& edge = work.edges[i];
			Project(solid->points[edge.a] - eye, solid->points[edge.b] - eye, edge.turn, fan, work.found);
		}
		if (work.found.empty())
			continue;

		// By way, and then going up.
		work.starts.assign(fan.ways + 1, 0);
		for (const auto& crossing: work.found)
			++work.starts[crossing.way + 1];
		for (int way = 0; way < fan.ways; ++way)
			work.starts[way + 1] += work.starts[way];
		work.crossings.resize(work.found.size());
		for (const auto& crossing: work.found)
			work.crossings[work.starts[crossing.way]++] = crossing;
		// Filling moved each start on to the next way's.
		for (int way = fan.ways; way > 0; --way)
			work.starts[way] = work.starts[way - 1];
		work.starts[0] = 0;
		const auto wayBegin = [&](int way) { return work.crossings.data() + work.starts[way]; };
		for (int way = 0; way < fan.ways; ++way) {
			auto* const begin = wayBegin(way);
			auto* const end = wayBegin(way + 1);
			for (auto* i = begin; i < end; ++i) {
				for (auto* j = i; j > begin && j->slope < (j - 1)->slope; --j)
					std::swap(*j, *(j - 1));
			}
		}

		// The surface straight under and over the observer. Going up, every way ends with as much
		// more or less of it than it began with. It never is less than nothing, which tells how
		// much there was where the solid reaches round the observer from below to above.
		int down = 0;
		int up = 0;
		if (eye.x >= solid->low.x && eye.x <= solid->high.x && eye.z >= solid->low.z && eye.z <= solid->high.z) {
			int net = 0;
			for (const auto* i = wayBegin(0); i < wayBegin(1); ++i)
				net += i->turn;
			int least = std::min(net, 0);
			if (eye.y > solid->low.y && eye.y < solid->high.y) {
				for (int way = 0; way < fan.ways; ++way) {
					int sum = 0;
					for (const auto* i = wayBegin(way); wayBegin(way + 1) - i > 1; ++i) {
						sum += i->turn;
						// Two crossings at one place can come in either order.
						const float gap = (i + 1)->slope - i->slope;
						if (gap > 0.01f && gap > 0.001f * std::abs(i->slope))
							least = std::min(least, sum);
					}
				}
			}
			down = -least;
			up = net - least;
		}
		const float middle = (solid->low.y + solid->high.y) * 0.5f - eye.y;
		const auto straight = [&](float sign) {
			const float3 start = solid->toModel.Mul(eye);
			const float met = solid->outline->Meets(start, solid->toModel.Mul(eye + UpVector * sign) - start);
			return std::isfinite(met) ? met * sign : middle;
		};
		const float under = down > 0 ? straight(-1.0f) : 0.0f;
		const float over = up > 0 ? straight(1.0f) : 0.0f;
		if (down > 0)
			hide(0, 0, between(-INFINITY, under));
		if (up > 0)
			hide(0, 0, between(over, INFINITY));

		for (int way = 0; way < fan.ways; ++way) {
			work.bands.clear();
			const auto shade = [&](const Work::Open& from, float highSlope, float highAt, float highY) {
				Work::Band band = {from.slope, from.distance, from.y, highSlope, highAt, highY, 0.0f};
				// Ridges on one side of a solid are as good as one surface: within a square of each other.
				for (size_t i = 0; i < work.bands.size(); ) {
					const Work::Band& other = work.bands[i];
					const auto [near, far] = std::minmax({band.lowAt, band.highAt, other.lowAt, other.highAt});
					if (far - near > reach.squareSize || other.lowSlope > band.highSlope || other.highSlope < band.lowSlope) {
						++i;
						continue;
					}
					if (other.lowSlope < band.lowSlope) {
						band.lowSlope = other.lowSlope;
						band.lowAt = other.lowAt;
						band.lowY = other.lowY;
					}
					if (other.highSlope > band.highSlope) {
						band.highSlope = other.highSlope;
						band.highAt = other.highAt;
						band.highY = other.highY;
					}
					work.bands[i] = work.bands.back();
					work.bands.pop_back();
					i = 0;
				}
				work.bands.push_back(band);
			};
			// Surface that ends is the one that began nearest to it.
			int missing = 0; // of what ended before it began, by rounding
			float farthest = 0.0f;
			float begun = INFINITY; // of what is joined to this
			work.joined.clear();
			work.open.clear();
			if (down > 0)
				work.open.push_back({-INFINITY, 0.0f, under, down});
			for (const auto* i = wayBegin(way); i < wayBegin(way + 1); ++i) {
				const float y = i->slope * i->distance;
				int count = std::abs(i->turn);
				farthest = std::max(farthest, i->distance);
				if (i->turn > 0) {
					const int late = std::min(count, missing);
					missing -= late;
					if (count > late)
						work.open.push_back({i->slope, i->distance, y, count - late});
					continue;
				}
				while (count > 0 && !work.open.empty()) {
					const auto nearest = std::min_element(work.open.begin(), work.open.end(), [&](const auto& a, const auto& b) {
						return std::abs(a.distance - i->distance) < std::abs(b.distance - i->distance);
					});
					shade(*nearest, i->slope, i->distance, y);
					const int done = std::min(count, nearest->count);
					count -= done;
					nearest->count -= done;
					if (nearest->count == 0) {
						begun = std::min(begun, nearest->slope);
						work.open.erase(nearest);
					}
				}
				missing += count;
				if (work.open.empty() && begun < INFINITY) {
					work.joined.emplace_back(begun, i->slope);
					begun = INFINITY;
				}
			}
			for (const auto& open: work.open) {
				if (up <= 0)
					break;
				shade(open, INFINITY, 0.0f, over);
				begun = std::min(begun, open.slope);
			}
			if (begun < INFINITY)
				work.joined.emplace_back(begun, up > 0 ? INFINITY : work.crossings[work.starts[way + 1] - 1].slope);
			if (work.bands.empty())
				continue;

			// One that lies wholly behind another adds nothing.
			for (size_t i = 0; i < work.bands.size(); ) {
				const Work::Band band = work.bands[i];
				const bool behind = std::any_of(work.bands.begin(), work.bands.end(), [&](const Work::Band& o) {
					return &o != &work.bands[i] && o.lowSlope <= band.lowSlope && o.highSlope >= band.highSlope && std::max(o.lowAt, o.highAt) <= std::min(band.lowAt, band.highAt);
				});
				if (behind) {
					work.bands[i] = work.bands.back();
					work.bands.pop_back();
				} else {
					++i;
				}
			}
			float nearest = INFINITY;
			for (Work::Band& band: work.bands) {
				band.rise = (band.lowAt != band.highAt) ? (band.highY - band.lowY) / (band.highAt - band.lowAt) : 0.0f;
				nearest = std::min({nearest, band.lowAt, band.highAt});
			}
			const auto* const end = fan.all.data() + fan.starts[way + 1];
			const auto* step = std::partition_point(fan.all.data() + fan.starts[way], end, [&](const auto& s) { return s.distance * reach.squareSize < nearest; });
			for (; step != end && step->distance <= extent && step->distance * reach.squareSize < farthest; ++step) {
				const float distance = step->distance * reach.squareSize;
				uint64_t layers = 0;
				for (const Work::Band& band: work.bands) {
					if (distance < band.lowAt && distance < band.highAt)
						continue;
					const float joined = band.lowY + band.rise * (distance - band.lowAt);
					layers |= between(distance >= band.lowAt ? band.lowSlope * distance : joined, distance >= band.highAt ? band.highSlope * distance : joined);
				}
				hide(step->x, step->z, layers);
			}
			// Behind all of it only the slopes count.
			for (; step != end && step->distance <= extent; ++step) {
				const float distance = step->distance * reach.squareSize;
				uint64_t layers = 0;
				for (const float2& slopes: work.joined)
					layers |= between(slopes.x * distance, slopes.y * distance);
				hide(step->x, step->z, layers);
			}
		}
	}
	Collect(reach, work, shadows);
}

// Takes the layers out of the work space, which is all zero after.
void SightShade::Collect(const Reach& reach, Work& work, std::vector<SightShadow>& shadows)
{
	const int extent = reach.radius + 1;
	const int across = 2 * extent + 1;
	shadows.clear();
	shadows.reserve(work.touched.size());
	for (const int place: work.touched) {
		const uint32_t cell = SightShadowMap::Cell(reach.x + place % across - extent, reach.z + place / across - extent, reach.sizeX);
		uint64_t left = work.layers[place];
		work.layers[place] = 0;
		while (left != 0) {
			const int first = std::countr_zero(left);
			const int past = first + std::countr_one(left >> first);
			shadows.push_back({cell, uint8_t(first), uint8_t(past)});
			left = (past == SightLayers::COUNT) ? 0 : left >> past << past;
		}
	}
}

void SightShade::Join(const std::vector<const std::vector<SightShadow>*>& parts, const Reach& reach, Work& work, std::vector<SightShadow>& shadows)
{
	const int extent = reach.radius + 1;
	const int across = 2 * extent + 1;
	if (work.layers.size() < size_t(across) * across)
		work.layers.resize(size_t(across) * across, 0);
	work.touched.clear();
	for (const auto* part: parts) {
		for (const SightShadow& shadow: *part) {
			const int2 square = SightShadowMap::Square(shadow.cell, reach.sizeX);
			const int x = square.x - reach.x + extent;
			const int z = square.y - reach.z + extent;
			if (x < 0 || z < 0 || x >= across || z >= across)
				continue;
			if (reach.covered != nullptr && !(*reach.covered)[size_t(square.y) * reach.sizeX + square.x])
				continue;
			uint64_t& layers = work.layers[z * across + x];
			if (layers == 0)
				work.touched.push_back(z * across + x);
			layers |= (~uint64_t(0) >> (SightLayers::COUNT - (shadow.past - shadow.first))) << shadow.first;
		}
	}
	Collect(reach, work, shadows);
}
