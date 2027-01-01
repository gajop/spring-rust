/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/SimRenderState.h"
#include "LosHandler.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <vector>

#include "Game/GameSetup.h"
#include "Game/GlobalUnsynced.h"
#include "Sim/Misc/SightShade.h"
#include "Sim/Misc/SolidCover.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/ModInfo.h"
#include "Map/ReadMap.h"
#include "System/Log/ILog.h"
#include "System/SpringHash.h"
#include "System/creg/STL_Deque.h"
#include "System/EventHandler.h"
#include "System/SafeUtil.h"
#include "System/TimeProfiler.h"
#include "System/Threading/ThreadPool.h"

#include "System/Misc/TracyDefs.h"

#define USE_STAGGERED_UPDATES 0



CR_BIND(CLosHandler, )

// ILosTypes aren't creg'ed cause they repopulate themselves in case of loading a saved game
CR_REG_METADATA(CLosHandler,(
	CR_IGNORED(autoLinkEvents),
	CR_IGNORED(autoLinkedEvents),
	CR_IGNORED(name),
	CR_IGNORED(order),
	CR_IGNORED(synced_),

	CR_MEMBER(globalLOS),
	CR_IGNORED(audit),
	CR_MEMBER(airLosInUse),
	CR_IGNORED(auditCover),
	CR_IGNORED(logMemory),
	CR_IGNORED(drawnFor),
	CR_IGNORED(los),
	CR_IGNORED(airLos),
	CR_IGNORED(radar),
	CR_IGNORED(sonar),
	CR_IGNORED(seismic),
	CR_IGNORED(jammer),
	CR_IGNORED(sonarJammer),
	CR_MEMBER(baseRadarErrorSize),
	CR_MEMBER(baseRadarErrorMult),
	CR_MEMBER(radarErrorSizes),
	CR_IGNORED(losTypes)
))

bool ILosType::InstanceCovers(const SLosInstance& instance, const float3& pos) const
{
	int2 square = PosToSquare(pos);
	square.x = std::clamp(square.x, 0, size.x - 1);
	square.y = std::clamp(square.y, 0, size.y - 1);
	if (algoType == LOS_ALGO_CIRCLE)
		return CLosMap::CircleContains(instance.radius, square - instance.basePos);

	const int index = square.y * size.x + square.x;
	const auto end = std::upper_bound(instance.squares.begin(), instance.squares.end(), index,
		[](int idx, const SLosInstance::RLE& run) { return idx < run.start; });
	if (end == instance.squares.begin())
		return false;
	const auto& run = *std::prev(end);
	return index < run.start + int(run.length);
}



//////////////////////////////////////////////////////////////////////
// SLosInstance
//////////////////////////////////////////////////////////////////////

inline void SLosInstance::Init(int radius, int allyteam, int2 basePos, float baseHeight, float eyeHeight, int hashNum)
{
	this->allyteam = allyteam;
	this->radius = radius;
	this->basePos = basePos;
	this->baseHeight = baseHeight;
	this->eyeHeight = eyeHeight;
	this->refCount = 0;
	this->hashNum = hashNum;
	this->status = NONE;
	this->isCached = false;
	this->isQueuedForUpdate = false;
	this->isQueuedForTerraform = false;
}


//////////////////////////////////////////////////////////////////////
// ILosType
//////////////////////////////////////////////////////////////////////

std::atomic<size_t> ILosType::cacheFails{1};
std::atomic<size_t> ILosType::cacheHits{1};
std::atomic<size_t> ILosType::cacheRefs{1};

constexpr float CLosHandler::defBaseRadarErrorSize;
constexpr float CLosHandler::defBaseRadarErrorMult;
constexpr SLosInstance::RLE SLosInstance::EMPTY_RLE;


void ILosType::Init(const int mipLevel_, LosType type_)
{
	RECOIL_DETAILED_TRACY_ZONE;
	mipLevel = mipLevel_;
	mipDiv = SQUARE_SIZE * (1 << mipLevel);
	invDiv = 1.0f / mipDiv;
	size = {std::max(1, mapDims.mapx >> mipLevel), std::max(1, mapDims.mapy >> mipLevel)};

	type = type_;
	algoType = ((type == LOS_TYPE_LOS || type == LOS_TYPE_RADAR) ? LOS_ALGO_RAYCAST : LOS_ALGO_CIRCLE);

	freeIDs.reserve(4096);
	losMaps.resize(teamHandler.ActiveAllyTeams());

	// a null map has no height grids, and its LOS maps stay empty where nothing looks
	const bool nullMap = readMap->IsNullMap();
	const float* ctrHeightMap = nullMap? nullptr: readMap->GetCenterHeightMapSynced();
	const float* mipHeightMap = nullMap? nullptr: readMap->GetMIPHeightMapSynced(mipLevel_);

	for (CLosMap& losMap: losMaps) {
		losMap.Init(size, int2(mapDims.mapx, mapDims.mapy), ctrHeightMap, mipHeightMap, type == LOS_TYPE_LOS, nullMap);
	}
}

void ILosType::Kill()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// iterated in UpdateHeightMapSynced
	spring::clear_unordered_map(instanceHashes);

	// reuse inner vectors when reloading
	// losMaps.clear();
	for (CLosMap& losMap: losMaps) {
		losMap.Kill();
	}

	instances.clear();
	freeIDs.clear();

	delayedDeleteQue.clear();
	delayedTerraQue.clear();
	losUpdate.clear();
	losCache.clear();

	losRemove.clear();
	losAdd.clear();
	losDeleted.clear();
	losRecalc.clear();

	viewers.clear();
	shades.clear();
	unused.clear();
	ForgetParts();
	shadeCover.clear();
	shadeRim.clear();
	shadowMaps.clear();
	rimShadowMaps.clear();
	shown.clear();
	shownLayers.clear();
	shadeStep = 0;
	shadeRows.clear();
	layers = {};
	solidVersion = 0;

	// mark as invalid
	size = {0, 0};
}


float ILosType::GetRadius(const CUnit* unit) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	switch (type) {
		case LOS_TYPE_LOS:          return (unit->losRadius      / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_AIRLOS:       return (unit->airLosRadius   / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_RADAR:        return (unit->radarRadius    / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_SONAR:        return (unit->sonarRadius    / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_JAMMER:       return (unit->jammerRadius   / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_SEISMIC:      return (unit->seismicRadius  / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_SONAR_JAMMER: return (unit->sonarJamRadius / SQUARE_SIZE) >> mipLevel;
		case LOS_TYPE_COUNT:        break; //make the compiler happy
	}
	assert(false);
	return 0.0f;
}


float ILosType::GetHeight(const CUnit* unit) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (algoType == LOS_ALGO_CIRCLE)
		return 0.0f;

	const float emitHeight = (type == LOS_TYPE_LOS || type == LOS_TYPE_AIRLOS) ? unit->unitDef->losHeight : unit->unitDef->radarHeight;
	const float losHeight  = std::max(unit->midPos.y + emitHeight, 0.0f);
	const int bucketSize   = 1 << (mipLevel + 2);
	const float iLosHeight = (int(losHeight) / bucketSize + 0.5f) * bucketSize; // save losHeight in buckets
	return iLosHeight;
}


static float EyeOf(const CUnit* unit)
{
	return unit->midPos.y + unit->unitDef->losHeight;
}

float ILosType::GetEyeHeight(const CUnit* unit) const
{
	return Shaded() ? layers.Snap(EyeOf(unit)) : 0.0f;
}


bool ILosType::InClearSight(const float3& point, int allyTeam) const
{
	const bool covered = losMaps[allyTeam].At(PosToSquare(point)) != 0;
	if (!covered || !Shaded())
		return covered;
	if (!layers.Reaches(point.y))
		return SeenByLine(point, allyTeam);

	int2 square = PosToSquare(point);
	square.x = std::clamp(square.x, 0, size.x - 1);
	square.y = std::clamp(square.y, 0, size.y - 1);
	const int2 shaded = ShadeSquare(square);
	const size_t index = size_t(shaded.y) * shadeSize.x + shaded.x;
	const int covering = shadeCover[allyTeam][index];
	// Only an instance from before there were solids covers it.
	if (covering == 0)
		return SeenByLine(point, allyTeam);

	const uint32_t cell = SightShadowMap::Cell(shaded.x, shaded.y, shadeSize.x);
	const int layer = layers.Of(point.y);
	const int rim = shadeRim[allyTeam][index];
	const int whole = covering - rim;
	if (shadowMaps[allyTeam].Hiding(cell, layer) >= whole) {
		// Those on whose rim it is remain, and they can be too far away.
		const int hiding = rim > 0 ? rimShadowMaps[allyTeam].Hiding(cell, layer) : 0;
		if (hiding >= rim || ((whole > 0 || hiding > 0) && !SeenFromRim(point, shaded, layer, allyTeam)))
			return false;
	}
	return !beside[size_t(square.y) * size.x + square.x] || !solidCover.Beside(point) || SeenByLine(point, allyTeam);
}


bool ILosType::Shows(const float3& point, int allyTeam) const
{
	if (!InSight(point, allyTeam))
		return false;
	if (!Shaded() || !layers.Reaches(point.y))
		return true;
	const int2 at = PosToSquare(point);
	const int layer = layers.Of(point.y);
	for (const int2 by: {int2(0, 0), int2(-1, 0), int2(1, 0), int2(0, -1), int2(0, 1)}) {
		const int2 square = {std::clamp(at.x + by.x, 0, size.x - 1), std::clamp(at.y + by.y, 0, size.y - 1)};
		if (losMaps[allyTeam].At(square) == 0)
			continue;
		const int2 shaded = ShadeSquare(square);
		const size_t index = size_t(shaded.y) * shadeSize.x + shaded.x;
		const int covering = shadeCover[allyTeam][index];
		const int rim = shadeRim[allyTeam][index];
		const uint32_t cell = SightShadowMap::Cell(shaded.x, shaded.y, shadeSize.x);
		// Only an instance from before there were solids covers it where none is counted.
		if (covering == 0 || shadowMaps[allyTeam].Hiding(cell, layer) < covering - rim)
			return true;
		// Those on whose rim it is can be too far away.
		const float3 middle((square.x + 0.5f) * mipDiv, point.y, (square.y + 0.5f) * mipDiv);
		if (rim > 0 && rimShadowMaps[allyTeam].Hiding(cell, layer) < rim && SeenFromRim(middle, shaded, layer, allyTeam))
			return true;
	}
	return false;
}


bool ILosType::SeenFromRim(const float3& point, int2 shaded, int layer, int allyTeam) const
{
	const uint32_t cell = SightShadowMap::Cell(shaded.x, shaded.y, shadeSize.x);
	int2 square = PosToSquare(point);
	square.x = std::clamp(square.x, 0, size.x - 1);
	square.y = std::clamp(square.y, 0, size.y - 1);
	return std::any_of(viewers[allyTeam].begin(), viewers[allyTeam].end(), [&](const Viewer& viewer) {
		const int2 away = square - viewer.square;
		if (std::max(std::abs(away.x), std::abs(away.y)) > viewer.radius)
			return false;
		const SLosInstance& li = *viewer.instance;
		if (!InstanceCovers(li, point) || CoversWhole(li.radius, shaded - ShadeSquare(li.basePos)))
			return false;
		const auto& hidden = li.shade->rimShadows;
		auto at = std::lower_bound(hidden.begin(), hidden.end(), cell, [](const SightShadow& shadow, uint32_t cell) { return shadow.cell < cell; });
		for (; at != hidden.end() && at->cell == cell; ++at) {
			if (layer >= at->first && layer < at->past)
				return false;
		}
		return true;
	});
}


// The same by a line from every instance, until one sees it.
bool ILosType::SeenByLine(const float3& point, int allyTeam) const
{
	return std::any_of(instances.begin(), instances.end(), [&](const SLosInstance& li) {
		if (!li.counted || li.blind || li.allyteam != allyTeam || !InstanceCovers(li, point))
			return false;
		return !solidCover.Blocks(MiddleOf(li) + li.aside, point);
	});
}


bool ILosType::CountsHold() const
{
	std::map<const SLosShade*, int> users;
	for (const SLosInstance& li: instances) {
		if (li.counted && li.refCount == 0)
			return false;
		if ((li.shade != nullptr) != (Shaded() && li.counted && li.eyeHeight != 0.0f))
			return false;
		if (li.shade != nullptr)
			++users[li.shade];
	}
	if (users.size() != shades.size())
		return false;

	std::vector<SightShadowMap> maps(shadowMaps.size());
	std::vector<SightShadowMap> rimMaps(shadowMaps.size());
	for (auto* all: {&maps, &rimMaps}) {
		for (SightShadowMap& map: *all)
			map.Init(shadeSize.x, shadeSize.y);
	}
	std::vector<SquareCounts> cover(shadeCover.size());
	for (SquareCounts& counts: cover)
		counts.Init(size_t(shadeSize.x) * shadeSize.y);
	std::vector<SquareCounts> rim(shadeRim.size());
	for (SquareCounts& counts: rim)
		counts.Init(size_t(shadeSize.x) * shadeSize.y);
	std::vector<Shown> drawn(shown.size());
	for (Shown& map: drawn)
		map.Init(shownLayers.size());
	const auto count = [](SquareCounts& counts, const std::vector<SLosShade::Run>& runs) {
		for (const auto& run: runs)
			counts.Add(run.start, run.length, 1);
	};
	for (const auto& [key, shade]: shades) {
		const auto used = users.find(&shade);
		if (used == users.end() || used->second != shade.users)
			return false;
		maps[key.allyteam].Count(shade.shadows, 1);
		rimMaps[key.allyteam].Count(shade.rimShadows, 1);
		count(cover[key.allyteam], shade.covered);
		count(rim[key.allyteam], shade.rim);
		if (!drawn.empty())
			drawn[key.allyteam].Count(shade, shownLayers, 1);
	}
	return maps == shadowMaps && rimMaps == rimShadowMaps && cover == shadeCover && rim == shadeRim && drawn == shown;
}


// Goes on from match to match, so that no copy from an earlier one passes for this one's.
static std::atomic<uint64_t> lastStamp = 0;

void ILosType::CountShade(const SLosShade::Key& key, const SLosShade& shade, int amount)
{
	shadowMaps[key.allyteam].Count(shade.shadows, amount);
	rimShadowMaps[key.allyteam].Count(shade.rimShadows, amount);
	if (!shown.empty()) {
		shown[key.allyteam].Count(shade, shownLayers, amount);
		const uint64_t stamp = ++lastStamp;
		for (const auto& run: shade.covered)
			shownStamps[key.allyteam][run.start / shadeSize.x] = stamp;
	}
	const auto count = [amount](SquareCounts& counts, const std::vector<SLosShade::Run>& runs) {
		for (const auto& run: runs)
			counts.Add(run.start, run.length, amount);
	};
	count(shadeCover[key.allyteam], shade.covered);
	count(shadeRim[key.allyteam], shade.rim);
}

void ILosType::Shown::Count(const SLosShade& shade, const std::vector<uint8_t>& layers, int amount)
{
	const auto count = [&](SquareCounts& counts, const std::vector<SightShadow>& shadows) {
		for (const SightShadow& shadow: shadows) {
			if (const int layer = layers[shadow.cell]; layer >= shadow.first && layer < shadow.past)
				counts.Add(shadow.cell, amount);
		}
	};
	count(hiding, shade.shadows);
	count(rimHiding, shade.rimShadows);
}

// The layer that is drawn over each square, by the ground as it is now.
void ILosType::CutShown()
{
	shown.clear();
	shownLayers.clear();
	if (modInfo.losCoverHeight <= 0.0f)
		return;
	const size_t cells = SightShadowMap::Cells(shadeSize.x, shadeSize.y);
	const float square = float(mipDiv << shadeStep);
	shownLayers.assign(cells, 0);
	for (int z = 0; z < shadeSize.y; ++z) {
		for (int x = 0; x < shadeSize.x; ++x) {
			const float ground = CGround::GetApproximateHeight((x + 0.5f) * square, (z + 0.5f) * square, true);
			shownLayers[SightShadowMap::Cell(x, z, shadeSize.x)] = layers.Of(ground + modInfo.losCoverHeight);
		}
	}
	shown.resize(losMaps.size());
	for (Shown& map: shown)
		map.Init(cells);
	shownStamps.assign(losMaps.size(), std::vector<uint64_t>(shadeSize.y, ++lastStamp));
}

void ILosType::Hidden(int allyTeam, HiddenSquares& known) const
{
	if (shown.empty()) {
		known.squares.clear();
		return;
	}
	const auto& cover = shadeCover[allyTeam];
	const auto& rim = shadeRim[allyTeam];
	const auto& stamps = shownStamps[allyTeam];
	const Shown& map = shown[allyTeam];
	const size_t squares = size_t(shadeSize.x) * shadeSize.y;
	const uint64_t since = (known.allyTeam == allyTeam && known.squares.size() == squares) ? known.stamp : 0;
	known.allyTeam = allyTeam;
	known.step = shadeStep;
	known.stamp = lastStamp;
	known.squares.resize(squares);
	for (int z = 0; z < shadeSize.y; ++z) {
		if (stamps[z] <= since)
			continue;
		size_t index = size_t(z) * shadeSize.x;
		for (int x = 0; x < shadeSize.x; ++x, ++index) {
			const int covering = cover[index];
			known.squares[index] = 0;
			if (covering == 0)
				continue;
			const uint32_t cell = SightShadowMap::Cell(x, z, shadeSize.x);
			known.squares[index] = map.hiding[cell] >= covering - rim[index] && map.rimHiding[cell] >= rim[index];
		}
	}
}


// The fans of all sight maps. A larger one serves a smaller radius as well, so there are only a few
// sizes, however many radii units have.
static std::mutex fansMutex;
static std::map<int, std::shared_ptr<const SightShade::Fan>> fans;

static std::shared_ptr<const SightShade::Fan> FanFor(int radius)
{
	constexpr size_t MOST = 4u << 20; // squares kept in all, but for those of the last one
	const auto squares = [](int radius) { return size_t(4) * radius * radius; };

	const int step = std::max(1, int(std::bit_floor(unsigned(radius))) / 8);
	const int rounded = (radius + step - 1) / step * step;
	const std::lock_guard lock(fansMutex);
	auto& fan = fans[rounded];
	if (fan == nullptr) {
		size_t kept = 0;
		for (const auto& [other, _]: fans)
			kept += squares(other);
		// Whoever still uses one holds on to it.
		if (kept > MOST)
			fans.clear();
		return fans[rounded] = std::make_shared<const SightShade::Fan>(rounded);
	}
	return fan;
}


bool ILosType::SharesShades() const
{
	return algoType == LOS_ALGO_CIRCLE || readMap->IsNullMap();
}

int ILosType::ShadeStep(float narrowest) const
{
	// A solid this many squares across still has a shade close to the true one.
	constexpr float ACROSS = 6.0f;
	int step = 0;
	while (SharesShades() && step < 8 && ACROSS * (mipDiv << (step + 1)) <= narrowest)
		++step;
	return step;
}


SLosShade::Key ILosType::ShadeKey(const SLosInstance& li) const
{
	return {li.allyteam, li.radius, ShadeSquare(li.basePos), SharesShades() ? 0.0f : li.baseHeight, li.eyeHeight};
}


bool ILosType::CoversWhole(int radius, int2 away) const
{
	// The farthest that a square of the one can be to a square of the other.
	const auto farthest = [&](int away) { return (std::abs(away) << shadeStep) + (1 << shadeStep) - 1; };
	return CLosMap::CircleContains(radius, {farthest(away.x), farthest(away.y)});
}


// How far to each side a shade reaches in each row, from the observer's own row on.
const ILosType::ShadeRows& ILosType::RowsFor(int radius)
{
	const auto [at, isNew] = shadeRows.try_emplace(radius);
	ShadeRows& rows = at->second;
	if (!isNew)
		return rows;
	// The nearest that a square of the one can be to a square of the other.
	const int inner = (1 << shadeStep) - 1;
	const auto nearest = [&](int away) { return std::max((away << shadeStep) - inner, 0); };
	const int reach = (radius >> shadeStep) + 2;
	int covered = reach;
	int whole = reach;
	for (int z = 0; z <= reach; ++z) {
		while (covered >= 0 && !CLosMap::CircleContains(radius, {nearest(covered), nearest(z)}))
			--covered;
		while (whole >= 0 && !CoversWhole(radius, {whole, z}))
			--whole;
		rows.covered.push_back(covered);
		rows.whole.push_back(whole);
	}
	return rows;
}


void ILosType::Cover(const SLosInstance& li, const SLosShade::Key& key, SLosShade& shade)
{
	shade.covered.clear();
	shade.rim.clear();
	if (!SharesShades()) {
		for (const auto& run: li.squares) // the shade is of this instance alone
			shade.covered.push_back({size_t(run.start), run.length});
		return;
	}
	const ShadeRows& rows = RowsFor(key.radius);
	const int reach = int(rows.covered.size()) - 1;
	for (int z = std::max(key.place.y - reach, 0); z <= std::min(key.place.y + reach, shadeSize.y - 1); ++z) {
		const int covered = rows.covered[std::abs(z - key.place.y)];
		const int whole = rows.whole[std::abs(z - key.place.y)];
		const int first = std::max(key.place.x - covered, 0);
		const int last = std::min(key.place.x + covered, shadeSize.x - 1);
		if (covered < 0 || first > last)
			continue;
		const size_t row = size_t(z) * shadeSize.x;
		shade.covered.push_back({row + first, unsigned(last - first + 1)});
		if (shadeStep == 0)
			continue;
		const int from = std::max(key.place.x - whole, first);
		const int to = std::min(key.place.x + whole, last);
		if (whole < 0 || from > to) {
			shade.rim.push_back(shade.covered.back());
			continue;
		}
		if (from > first)
			shade.rim.push_back({row + first, unsigned(from - first)});
		if (to < last)
			shade.rim.push_back({row + to + 1, unsigned(last - to)});
	}
}


static constexpr size_t PARTS_MOST = 2u << 20; // shadows kept in each of the two lists of parts, some 16 MB

size_t ILosType::PartHash::operator()(const Part& part) const
{
	std::uint32_t hash = 0;
	for (const int value: {int(part.solid), part.x, part.z, part.step, part.radius})
		hash = spring::LiteHash(&value, sizeof(value), hash);
	return spring::LiteHash(&part.height, sizeof(part.height), hash);
}


// The farther a solid is, the less its shade changes with the place it is seen from: far ones are
// looked at from the middle of larger blocks, which more observers share and need longer to cross.
const std::vector<SightShadow>& ILosType::PartOf(size_t index, const SLosShade::Key& key, float distance, int radius)
{
	constexpr int MOST_STEPS = 2;
	const SightShade::Solid& solid = solidCover.Solids()[index];
	const float square = float(mipDiv << shadeStep);
	// At the end of the reach the edge of the shade is off by this much more than the eye is.
	const float past = std::max(radius * square - distance, 0.0f);
	int step = 0;
	while (step < MOST_STEPS && distance * 4.0f >= past * (2 << step) && distance >= square * (4 << step))
		++step;

	const auto middle = [&](int at) { return ((at >> step) << step) + ((1 << step) >> 1); };
	const float height = layers.Height() * (1 << step);
	const auto fan = FanFor(radius + (1 << step));
	const Part part = {solid.serial, middle(key.place.x), middle(key.place.y), step, fan->radius, (std::floor(key.eyeHeight / height) + 0.5f) * height};

	const auto found = parts.find(part);
	if (found != parts.end())
		return found->second;
	std::vector<SightShadow> shadows;
	if (const auto older = olderParts.find(part); older != olderParts.end()) {
		shadows = std::move(older->second);
		olderParts.erase(older);
	} else {
		thread_local SightShade::Work work;
		const float3 eye((part.x + 0.5f) * square, part.height, (part.z + 0.5f) * square);
		SightShade::Cast(eye, {part.x, part.z, fan->radius, shadeSize.x, shadeSize.y, square, nullptr}, layers, *fan, {&solid}, work, shadows);
		shadows.shrink_to_fit();
	}
	partShadows += shadows.size() + 16; // some for the entry itself
	return parts.emplace(part, std::move(shadows)).first->second;
}

ILosType::Memory ILosType::MemoryUsed() const
{
	const auto bytes = [](const auto& list) { return list.capacity() * sizeof(list[0]); };
	Memory used;
	for (const CLosMap& map: losMaps)
		used.sight += bytes(map.GetLosMap());
	for (const SLosInstance& li: instances)
		used.sight += sizeof(li) + bytes(li.squares);
	for (const auto* grids: {&shadeCover, &shadeRim}) {
		for (const auto& grid: *grids)
			used.grids += grid.Bytes();
	}
	for (const Shown& map: shown)
		used.grids += map.hiding.Bytes() + map.rimHiding.Bytes();
	for (const auto& stamps: shownStamps)
		used.grids += bytes(stamps);
	used.grids += bytes(shownLayers) + beside.capacity() / 8;
	for (const auto* maps: {&shadowMaps, &rimShadowMaps}) {
		for (const SightShadowMap& map: *maps)
			used.shadows += map.Bytes();
	}
	for (const auto& [_, shade]: shades)
		used.observers += sizeof(shade) + bytes(shade.covered) + bytes(shade.rim) + bytes(shade.shadows) + bytes(shade.rimShadows);
	for (const Parts* kept: {&parts, &olderParts}) {
		for (const auto& [_, shadows]: *kept)
			used.parts += sizeof(Part) + bytes(shadows);
	}
	return used;
}

void ILosType::ForgetParts()
{
	parts.clear();
	olderParts.clear();
	partShadows = 0;
}


void ILosType::Cast(const SLosShade::Key& key, SLosShade& shade)
{
	RECOIL_DETAILED_TRACY_ZONE;
	thread_local SightShade::Work work;
	thread_local std::vector<const SightShade::Solid*> near;
	thread_local std::vector<const std::vector<SightShadow>*> joined;
	thread_local std::vector<bool> covered;

	const float square = float(mipDiv << shadeStep);
	const float3 middle((key.place.x + 0.5f) * square, key.eyeHeight, (key.place.y + 0.5f) * square);
	const float reach = (key.radius + 2) * mipDiv + 2.0f * square;
	const auto distance = [&](const SightShade::Solid& solid) {
		const float dx = std::max({solid.low.x - middle.x, middle.x - solid.high.x, 0.0f});
		const float dz = std::max({solid.low.z - middle.z, middle.z - solid.high.z, 0.0f});
		return math::sqrt(dx * dx + dz * dz);
	};
	near.clear();
	for (const auto& solid: solidCover.Solids()) {
		if (distance(solid) <= reach)
			near.push_back(&solid);
	}
	shade.shadows.clear();
	shade.rimShadows.clear();
	if (near.empty())
		return;

	const float across = math::sqrt(float(shadeSize.x) * shadeSize.x + float(shadeSize.y) * shadeSize.y);
	const float outX = std::max({-key.place.x, key.place.x - shadeSize.x, 0});
	const float outZ = std::max({-key.place.y, key.place.y - shadeSize.y, 0});
	const int wide = shadeStep == 0 ? key.radius : (key.radius >> shadeStep) + 2;
	const int radius = int(std::min(float(wide), std::ceil(across + outX + outZ)));

	covered.resize(size_t(shadeSize.x) * shadeSize.y, false);
	const auto mark = [&](const std::vector<SLosShade::Run>& runs, bool on) {
		for (const auto& run: runs)
			std::fill_n(covered.begin() + run.start, run.length, on);
	};
	mark(shade.covered, true);
	const SightShade::Reach reached = {key.place.x, key.place.y, radius, shadeSize.x, shadeSize.y, square, &covered};
	float3 eye = middle;
	if (!SightShade::FindClear(eye, square, layers.Height(), near)) {
		SightShade::HideAll(reached, shade.shadows);
	} else if (!eye.same(middle)) {
		// A place of its own, that nobody else looks from.
		SightShade::Cast(eye, reached, layers, *FanFor(radius), near, work, shade.shadows);
	} else {
		if (partShadows > PARTS_MOST) {
			olderParts = std::move(parts);
			parts.clear();
			partShadows = 0;
		}
		joined.clear();
		for (const auto* solid: near)
			joined.push_back(&PartOf(solid - solidCover.Solids().data(), key, distance(*solid), radius));
		SightShade::Join(joined, reached, work, shade.shadows);
	}
	mark(shade.covered, false);

	if (shade.rim.empty())
		return;
	mark(shade.rim, true);
	const auto rim = std::stable_partition(shade.shadows.begin(), shade.shadows.end(), [&](const SightShadow& shadow) {
		const int2 at = SightShadowMap::Square(shadow.cell, shadeSize.x);
		return !covered[size_t(at.y) * shadeSize.x + at.x];
	});
	shade.rimShadows.assign(rim, shade.shadows.end());
	shade.shadows.erase(rim, shade.shadows.end());
	mark(shade.rim, false);
	std::stable_sort(shade.rimShadows.begin(), shade.rimShadows.end(), [](const SightShadow& a, const SightShadow& b) { return a.cell < b.cell; });
}


// Where the exact lines of an instance begin.
void ILosType::StepClear(SLosInstance* li) const
{
	thread_local std::vector<const SightShade::Solid*> round;
	const float3 middle = MiddleOf(*li);
	const float3 reach(mipDiv, layers.Height(), mipDiv);
	round.clear();
	for (const auto& solid: solidCover.Solids()) {
		const float3 low = solid.low - reach;
		const float3 high = solid.high + reach;
		if (middle.x >= low.x && middle.x <= high.x && middle.y >= low.y && middle.y <= high.y && middle.z >= low.z && middle.z <= high.z)
			round.push_back(&solid);
	}
	float3 eye = middle;
	li->blind = !SightShade::FindClear(eye, mipDiv, layers.Height(), round);
	li->aside = li->blind ? ZeroVector : eye - middle;
}


void ILosType::EnterShade(SLosInstance* li)
{
	// One that has no eye height yet is about to be left by its units for one that has.
	if (li->eyeHeight == 0.0f)
		return;
	StepClear(li);
	const SLosShade::Key key = ShadeKey(*li);
	const auto [at, isNew] = shades.try_emplace(key);
	SLosShade& shade = at->second;
	++shade.users;
	li->shade = &shade;
	if (!isNew)
		return;
	Cover(*li, key, shade);
	Cast(key, shade);
	CountShade(key, shade, 1);
}

// The shade stays until DropUnused, for whoever comes next.
void ILosType::LeaveShade(SLosInstance* li)
{
	if (li->shade == nullptr)
		return;
	if (--li->shade->users == 0)
		unused.push_back(ShadeKey(*li));
	li->shade = nullptr;
}

void ILosType::DropUnused()
{
	for (const SLosShade::Key& key: unused) {
		const auto at = shades.find(key);
		if (at == shades.end() || at->second.users != 0)
			continue;
		CountShade(key, at->second, -1);
		shades.erase(at);
	}
	unused.clear();
}


// Instances round a solid that came, went or moved look again at once.
void ILosType::UpdateSolids()
{
	if (type != LOS_TYPE_LOS && type != LOS_TYPE_AIRLOS)
		return;
	if (solidVersion == solidCover.Version())
		return;
	solidVersion = solidCover.Version();

	const auto& solids = solidCover.Solids();
	if (solids.empty() && !Shaded())
		return;

	RECOIL_DETAILED_TRACY_ZONE;
	const auto& moved = solidCover.Moved();
	const auto touched = [&](int2 place, float square, int radius) {
		const float x = (place.x + 0.5f) * square;
		const float z = (place.y + 0.5f) * square;
		const float reach = (radius + 2) * mipDiv + 2.0f * square;
		return std::any_of(moved.begin(), moved.end(), [&](const auto& box) {
			return x >= box.low.x - reach && x <= box.high.x + reach && z >= box.low.z - reach && z <= box.high.z + reach;
		});
	};

	if (solids.empty()) {
		for (SLosInstance& li: instances)
			li.shade = nullptr;
		viewers.clear();
		shades.clear();
		ForgetParts();
		shadeCover.clear();
		shadeRim.clear();
		shadowMaps.clear();
		rimShadowMaps.clear();
		shown.clear();
		return;
	}
	float narrowest = INFINITY;
	float bottom = solids[0].low.y;
	float top = solids[0].high.y;
	for (const auto& solid: solids) {
		bottom = std::min(bottom, solid.low.y);
		top = std::max(top, solid.high.y);
		narrowest = std::min({narrowest, solid.high.x - solid.low.x, solid.high.z - solid.low.z});
	}
	const int step = ShadeStep(narrowest);
	const SightLayers cut = SightLayers::Round(bottom, top);
	beside.assign(size_t(size.x) * size.y, false);
	for (const auto& solid: solids) {
		const int2 low = PosToSquare(solid.low);
		const int2 high = PosToSquare(solid.high);
		for (int z = std::max(low.y, 0); z <= std::min(high.y, size.y - 1); ++z) {
			for (int x = std::max(low.x, 0); x <= std::min(high.x, size.x - 1); ++x)
				beside[size_t(z) * size.x + x] = true;
		}
	}
	const bool all = !Shaded() || !(cut == layers) || step != shadeStep;
	layers = cut;

	if (!all) {
		std::set<unsigned> present;
		for (const auto& solid: solids)
			present.insert(solid.serial);
		for (Parts* kept: {&parts, &olderParts})
			std::erase_if(*kept, [&](const auto& part) { return !present.contains(part.first.solid); });
		for (SLosInstance& li: instances) {
			if (li.shade != nullptr && touched(li.basePos, mipDiv, li.radius))
				StepClear(&li);
		}
		for (auto& [key, shade]: shades) {
			if (!touched(key.place, float(mipDiv << shadeStep), key.radius))
				continue;
			CountShade(key, shade, -1);
			Cast(key, shade);
			CountShade(key, shade, 1);
		}
		return;
	}

	ExpireDelayed();
	ForgetParts();
	shadeRows.clear();
	shadeStep = step;
	shadeSize = {((size.x - 1) >> step) + 1, ((size.y - 1) >> step) + 1};
	shades.clear();
	for (auto* grids: {&shadeCover, &shadeRim}) {
		grids->resize(losMaps.size());
		for (SquareCounts& counts: *grids)
			counts.Init(size_t(shadeSize.x) * shadeSize.y);
	}
	shadowMaps.clear();
	rimShadowMaps.clear();
	shadowMaps.resize(losMaps.size());
	rimShadowMaps.resize(losMaps.size());
	for (auto* maps: {&shadowMaps, &rimShadowMaps}) {
		for (SightShadowMap& map: *maps)
			map.Init(shadeSize.x, shadeSize.y);
	}
	CutShown();
	for (SLosInstance& li: instances) {
		li.shade = nullptr;
		if (li.counted)
			EnterShade(&li);
	}
	RaiseDelayed();
	ListViewers();
}


void ILosType::ListViewers()
{
	for (auto& ally: viewers)
		ally.clear();
	if (!Shaded() || shadeStep == 0)
		return;
	viewers.resize(losMaps.size());
	for (const SLosInstance& li: instances) {
		if (li.shade != nullptr)
			viewers[li.allyteam].push_back({li.basePos, li.radius, &li});
	}
}


// What lost units still see they see from where they were, also behind what comes to stand there now.
void ILosType::RaiseDelayed()
{
	for (DelayedInstance& delayed: delayedDeleteQue) {
		SLosInstance* old = delayed.instance;
		const float eyeHeight = layers.Snap(delayed.eye);
		if (old->eyeHeight == eyeHeight)
			continue;
		delayed.instance = AcquireInstance(old->radius, old->allyteam, old->basePos, old->baseHeight, eyeHeight, old->hashNum);
		UnrefInstance(old);
	}
}


inline void ILosType::UpdateUnit(CUnit* unit, bool ignore)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// do not check if the unit is inside a transporter here
	// non-firebase transporters stun their cargo, so are already handled below
	// firebase transporters should not deprive sensor coverage from their cargo
	if (unit->isDead || unit->beingBuilt)
		return;

	// NOTE:
	//   when stunned, units can in principle still be given on/off commands
	//   this creates an exploit via Unit::Activate if a unit is a !firebase
	//   transported radar/jammer (it would leave a detached sensor coverage
	//   zone behind at its old position)
	const bool sightOnly = (type == LOS_TYPE_LOS) || (type == LOS_TYPE_AIRLOS);
	const bool noSensors = (!unit->activated || unit->IsStunned());
	if (!sightOnly && noSensors) {
		// block any type of radar/jammer coverage when deactivated
		RemoveUnit(unit);
		return;
	}

	SLosInstance* uli = unit->los[type];

	/* No point processing LoS, but units can still be cloaked
	 * or underwater, so the other sensors must still be handled.
	 * What a unit saw before is left as it was, but not without
	 * its shade: it outlasts the global sight, and the unit */
	if (sightOnly && losHandler->GetGlobalLOS(unit->allyteam) && (uli == nullptr || !Shaded()))
		return;

	#if (USE_STAGGERED_UPDATES == 1)
	if (ignore && uli != nullptr) {
		// make sure ILosType::Update will do nothing with this instance
		uli->status = SLosInstance::TLosStatus::NONE;
		return;
	}
	#endif

	const float3 losPos = unit->midPos;
	const float radius = GetRadius(unit);
	const float height = GetHeight(unit);
	const int2 baseLos = PosToSquare(losPos);
	const float eyeHeight = GetEyeHeight(unit);
	      int allyteam = unit->allyteam;

	// jammers share all the same map independent of the allyTeam
	if (type == LOS_TYPE_JAMMER || type == LOS_TYPE_SONAR_JAMMER)
		allyteam *= modInfo.separateJammers;

	if (radius <= 0.0f) {
		if (uli != nullptr) {
			unit->los[type] = nullptr;
			UnrefInstance(uli);
		}
		return;
	}

	const auto CanRefInstance = [&](SLosInstance* li) -> bool {
		return (li != nullptr
		    && (li->basePos    == baseLos)
		    && (li->baseHeight == height)
		    && (li->eyeHeight  == eyeHeight)
		    && (li->radius     == radius)
		    && (li->allyteam   == allyteam)
		);
	};

	// unchanged?
	if (CanRefInstance(uli))
		return;

	if (uli != nullptr) {
		unit->los[type] = nullptr;
		UnrefInstance(uli);
	}

	const int hash = GetHashNum(unit->allyteam, baseLos, radius);

	unit->los[type] = AcquireInstance(radius, allyteam, baseLos, height, eyeHeight, hash);
}


// Refers to an instance with these properties: one there is, or a new one.
SLosInstance* ILosType::AcquireInstance(int radius, int allyteam, int2 basePos, float baseHeight, float eyeHeight, int hash)
{
	auto vit = instanceHashes.find(hash);

	if (vit != instanceHashes.end()) {
		for (SLosInstance* li: vit->second) {
			if (li->basePos == basePos && li->baseHeight == baseHeight && li->eyeHeight == eyeHeight && li->radius == radius && li->allyteam == allyteam) {
				if (algoType == LOS_ALGO_RAYCAST)
					cacheHits.fetch_add(1, std::memory_order_relaxed);
				RefInstance(li);
				return li;
			}
		}
	}

	if (algoType == LOS_ALGO_RAYCAST)
		cacheFails.fetch_add(1, std::memory_order_relaxed);
	SLosInstance* li = CreateInstance();
	li->Init(radius, allyteam, basePos, baseHeight, eyeHeight, hash);
	li->refCount++;
	instanceHashes[hash].push_back(li);
	UpdateInstanceStatus(li, SLosInstance::TLosStatus::NEW);
	return li;
}


inline void ILosType::RemoveUnit(CUnit* unit, bool delayed)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (unit->los[type] == nullptr)
		return;

	if (delayed) {
		// Not where the unit is now: it can have been moved since the instance was made.
		const float eye = unit->los[type]->eyeHeight;
		DelayedUnrefInstance(unit->los[type], eye != 0.0f ? eye : EyeOf(unit));
	} else {
		UnrefInstance(unit->los[type]);
	}
	unit->los[type] = nullptr;
}


inline void ILosType::LosAdd(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(li);
	assert(teamHandler.IsValidAllyTeam(li->allyteam));

	if (algoType == LOS_ALGO_RAYCAST) {
		losMaps[li->allyteam].AddRaycast(li, 1);
	} else {
		losMaps[li->allyteam].AddCircle(li, 1);
	}
}


inline void ILosType::LosRemove(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (algoType == LOS_ALGO_RAYCAST) {
		losMaps[li->allyteam].AddRaycast(li, -1);
	} else {
		losMaps[li->allyteam].AddCircle(li, -1);
	}
}


inline void ILosType::RefInstance(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if ((++li->refCount) != 1)
		return;

	if (li->isCached) {
		// reactivate cached instance
		if (algoType == LOS_ALGO_RAYCAST)
			cacheRefs.fetch_add(1, std::memory_order_relaxed);
		auto it = std::find(losCache.begin(), losCache.end(), li);
		li->isCached = false;
		losCache.erase(it);
	}

	UpdateInstanceStatus(li, SLosInstance::TLosStatus::REACTIVATE);
}


void ILosType::UnrefInstance(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(li->refCount > 0);

	if ((--li->refCount) > 0)
		return;

	UpdateInstanceStatus(li, SLosInstance::TLosStatus::REMOVE);
}


inline void ILosType::DelayedUnrefInstance(SLosInstance* li, float eye)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DelayedInstance di;
	di.instance = li;
	di.timeoutTime = (gs->frameNum + (GAME_SPEED + (GAME_SPEED >> 1)));
	di.eye = eye;
	delayedDeleteQue.push_back(di);
}


inline void ILosType::AddInstanceToCache(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (li->status & SLosInstance::TLosStatus::RECALC) {
		assert(!li->isCached);
		DeleteInstance(li);
		return;
	}

	li->isCached = true;
	losCache.push_back(li);
}


inline SLosInstance* ILosType::CreateInstance()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (!freeIDs.empty()) {
		const int id = freeIDs.back();
		freeIDs.pop_back();
		return &instances[id];
	}

	instances.emplace_back(instances.size());
	return &instances.back();
}


inline void ILosType::DeleteInstance(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(li->refCount == 0);

	auto  pit = instanceHashes.find(li->hashNum); assert(pit != instanceHashes.end());
	auto& vec = pit->second;
	auto  vit = std::find(vec.begin(), vec.end(), li); assert(vit != vec.end());

	*vit = vec.back();
	vec.pop_back();

	// caller has to do that
	assert(!li->isCached);
	/*if (li->isCached) {
		auto it = std::find(losCache.begin(), losCache.end(), li);
		losCache.erase(it);
	}*/

	if (li->isQueuedForTerraform) {
		const auto pred = [&](const DelayedInstance& inst) { return (inst.instance == li); };
		const auto iter = std::find_if(delayedTerraQue.begin(), delayedTerraQue.end(), pred);

		if (iter != delayedTerraQue.end())
			delayedTerraQue.erase(iter);

		li->isQueuedForTerraform = false;
	}

	li->squares.clear();
	freeIDs.push_back(li->id);
}


inline void ILosType::UpdateInstanceStatus(SLosInstance* li, SLosInstance::TLosStatus status)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// queue for update
	if (status == SLosInstance::TLosStatus::RECALC) {
		if (!li->isQueuedForTerraform && !li->isQueuedForUpdate) {
			li->isQueuedForTerraform = true;

			DelayedInstance di;
			di.instance = li;
			di.timeoutTime = (gs->frameNum + 2 * GAME_SPEED);
			di.eye = 0.0f;
			delayedTerraQue.push_back(di);
		}
	} else {
		if (!li->isQueuedForUpdate) {
			li->isQueuedForUpdate = true;
			losUpdate.push_back(li);
		}
	}


	// mark the type of update needed
	assert((li->status & status) == 0 || status == SLosInstance::TLosStatus::RECALC);
	li->status |= status;


	// sanity checks (debug only)
	constexpr auto b = SLosInstance::TLosStatus::REACTIVATE | SLosInstance::TLosStatus::RECALC;
	assert((li->status & b) != b || (li->status & SLosInstance::TLosStatus::REMOVE));

	constexpr auto c = SLosInstance::TLosStatus::NEW | SLosInstance::TLosStatus::RECALC;
	assert((li->status & c) != c);

	constexpr auto d = SLosInstance::TLosStatus::NEW | SLosInstance::TLosStatus::REACTIVATE;
	assert((li->status & d) != d);

	constexpr auto e = SLosInstance::TLosStatus::NEW | SLosInstance::TLosStatus::REMOVE;
	assert((li->status & e) != e);

	if (li->status & SLosInstance::TLosStatus::RECALC)
		assert(li->refCount > 0 || (li->status & SLosInstance::TLosStatus::REMOVE));

	if (li->refCount == 0)
		assert(li->isCached || (li->status & SLosInstance::TLosStatus::REMOVE));

	if (status == SLosInstance::TLosStatus::REMOVE)
		assert(li->refCount == 0);
}


inline SLosInstance::TLosStatus ILosType::OptimizeInstanceUpdate(SLosInstance* li)
{
	RECOIL_DETAILED_TRACY_ZONE;
	constexpr auto a = SLosInstance::TLosStatus::REACTIVATE | SLosInstance::TLosStatus::REMOVE;
	if ((li->status & a) == a) {
		assert(li->refCount > 0);
		li->status &= ~a;
	}

	if (li->status & SLosInstance::TLosStatus::NEW) {
		assert(li->refCount > 0);
		return SLosInstance::TLosStatus::NEW;
	}
	if (li->status & SLosInstance::TLosStatus::REMOVE) {
		assert(li->refCount == 0);
		return SLosInstance::TLosStatus::REMOVE;
	}
	if (li->status & SLosInstance::TLosStatus::REACTIVATE) {
		assert(li->refCount > 0);
		return SLosInstance::TLosStatus::REACTIVATE;
	}
	if (li->status & SLosInstance::TLosStatus::RECALC) {
		assert(li->refCount > 0);
		return SLosInstance::TLosStatus::RECALC;
	}
	return SLosInstance::TLosStatus::NONE;
}


inline int ILosType::GetHashNum(const int allyteam, const int2 baseLos, const float radius) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	std::uint32_t hash = 0;
	hash = spring::LiteHash(&allyteam, sizeof(allyteam), hash);
	hash = spring::LiteHash(&baseLos,  sizeof(baseLos),  hash);
	hash = spring::LiteHash(&radius,   sizeof(radius),   hash);
	return hash;
}


void ILosType::ExpireDelayed()
{
	while (!delayedDeleteQue.empty() && delayedDeleteQue.front().timeoutTime < gs->frameNum) {
		UnrefInstance(delayedDeleteQue.front().instance);
		delayedDeleteQue.pop_front();
	}
}


void ILosType::Update()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// delayed delete
	ExpireDelayed();

	// relos after terraform is delayed
	while (!delayedTerraQue.empty() && delayedTerraQue.front().timeoutTime < gs->frameNum) {
		SLosInstance* li = delayedTerraQue.front().instance;
		li->isQueuedForTerraform = false;
		if (!li->isQueuedForUpdate)
			losUpdate.push_back(li);

		delayedTerraQue.pop_front();
	}

	// no updates? -> early exit
	if (losUpdate.empty())
		return;


	losRemove.clear();
	losRemove.reserve(losUpdate.size());
	losAdd.clear();
	losAdd.reserve(losUpdate.size());
	losDeleted.clear();
	losDeleted.reserve(losUpdate.size());

	if (algoType == LOS_ALGO_RAYCAST) {
		losRecalc.clear();
		losRecalc.reserve(losUpdate.size());
	}

	// filter the updates into their subparts
	for (SLosInstance* li: losUpdate) {
		const auto status = OptimizeInstanceUpdate(li);
		li->isQueuedForUpdate = false;

		switch (status) {
			case SLosInstance::TLosStatus::NEW: {
				if (algoType == LOS_ALGO_RAYCAST) losRecalc.push_back(li);
				losAdd.push_back(li);
			} break;
			case SLosInstance::TLosStatus::REACTIVATE: {
				losAdd.push_back(li);
			} break;
			case SLosInstance::TLosStatus::RECALC: {
				losRemove.push_back(li);
				if (algoType == LOS_ALGO_RAYCAST) losRecalc.push_back(li);
				losAdd.push_back(li);
			} break;
			case SLosInstance::TLosStatus::REMOVE: {
				losRemove.push_back(li);
				losDeleted.push_back(li);
			} break;
			case SLosInstance::TLosStatus::NONE: {
			} break;
			default: assert(false);
		}

		if (status == SLosInstance::TLosStatus::REMOVE) {
			// clear all bits except recalc
			// so the instance gets deleted right away in AddInstanceToCache()
			li->status &= SLosInstance::TLosStatus::RECALC;
		} else {
			li->status = SLosInstance::TLosStatus::NONE;
		}
	}

	// remove sight
	//FIXME multithread?
	for (SLosInstance* li: losRemove) {
		LosRemove(li);
		LeaveShade(li);
		li->counted = false;
	}
	// The ground has changed under one that looks again.
	if (!SharesShades())
		DropUnused();

	// raycast terrain
	if (algoType == LOS_ALGO_RAYCAST)  {
		for_mt(0, losRecalc.size(), [&](const int idx) {
			auto li = losRecalc[idx];
			assert(li->refCount > 0);
			li->squares.clear();
			losMaps[li->allyteam].PrepareRaycast(li);
		});
	}

	// add sight
	for (SLosInstance* li: losAdd) {
		assert(li->refCount > 0);
		LosAdd(li);
		if (Shaded())
			EnterShade(li);
		li->counted = true;
	}
	DropUnused();
	ListViewers();

	// delete / move to cache unused instances
	if (algoType == LOS_ALGO_RAYCAST) {
		while (!losCache.empty() && ((losCache.size() + losDeleted.size()) > CACHE_SIZE)) {
			SLosInstance* li = losCache.front();
			losCache.pop_front();
			li->isCached = false;
			DeleteInstance(li);
		}

		for (SLosInstance* li: losDeleted) {
			assert(li->refCount == 0);
			AddInstanceToCache(li);
		}
	} else {
		assert(losCache.empty());
		for (SLosInstance* li: losDeleted) {
			DeleteInstance(li);
		}
	}

	losUpdate.clear();
}


void ILosType::UpdateHeightMapSynced(SRectangle rect)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (algoType == LOS_ALGO_CIRCLE)
		return;

	auto CheckOverlap = [&](SLosInstance* li, SRectangle rect) -> bool {
		int2 pos = li->basePos * mipDiv;
		const int radius = li->radius * mipDiv;

		const int hw = rect.GetWidth() * (SQUARE_SIZE / 2);
		const int hh = rect.GetHeight() * (SQUARE_SIZE / 2);

		int2 circleDistance;
		circleDistance.x = std::abs(pos.x - rect.x1 * SQUARE_SIZE) - hw;
		circleDistance.y = std::abs(pos.y - rect.y1 * SQUARE_SIZE) - hh;

		if (circleDistance.x > radius) { return false; }
		if (circleDistance.y > radius) { return false; }
		if (circleDistance.x <= 0) { return true; }
		if (circleDistance.y <= 0) { return true; }

		return (Square(circleDistance.x) + Square(circleDistance.y)) <= Square(radius);
	};

	// delete unused instances that overlap with the changed rectangle
	for (auto it = losCache.begin(); it != losCache.end();) {
		SLosInstance* li = *it;
		if (li->refCount > 0 || !CheckOverlap(li, rect)) {
			++it;
			continue;
		}

		it = losCache.erase(it);
		li->isCached = false;
		DeleteInstance(li);
	}

	// relos used instances
	for (auto& p: instanceHashes) {
		for (SLosInstance* li: p.second) {
			if (li->status & SLosInstance::TLosStatus::RECALC)
				continue;
			if (!CheckOverlap(li, rect))
				continue;

			UpdateInstanceStatus(li, SLosInstance::TLosStatus::RECALC);
		}
	}
}




//////////////////////////////////////////////////////////////////////
// Construction/Destruction
//////////////////////////////////////////////////////////////////////

// CLosHandler is an EventClient, can not construct in global scope
alignas(CLosHandler) static std::byte losHandlerMem[sizeof(CLosHandler)];

CLosHandler* losHandler = nullptr;


void CLosHandler::InitStatic()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// reset globals
	ILosType::cacheFails.store(1, std::memory_order_relaxed);
	ILosType::cacheHits.store(1, std::memory_order_relaxed);
	ILosType::cacheRefs.store(1, std::memory_order_relaxed);

	if (losHandler == nullptr)
		losHandler = new (losHandlerMem) CLosHandler();

	losHandler->Init();
}

void CLosHandler::KillStatic(bool reload)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (losHandler == nullptr)
		return;

	losHandler->Kill();

	if (reload)
		return;

	spring::SafeDestruct(losHandler);
	memset(losHandlerMem, 0, sizeof(losHandlerMem));
}


void CLosHandler::Init()
{
	RECOIL_DETAILED_TRACY_ZONE;
	globalLOS.fill(false);
	drawnFor = gu->myAllyTeam;
	solidCover.Clear();
	audit = {};
	airLosInUse = false;
	auditCover = false;
	logMemory = false;
	if (gameSetup != nullptr) {
		const auto& options = CGameSetup::GetModOptions();
		const auto option = options.find("loscoveraudit");
		auditCover = (option != options.end() && option->second == "1");
		const auto memory = options.find("loscovermemory");
		logMemory = (memory != options.end() && memory->second == "1");
	}

	baseRadarErrorSize = defBaseRadarErrorSize;
	baseRadarErrorMult = defBaseRadarErrorMult;

	los.Init(modInfo.losMipLevel, ILosType::LOS_TYPE_LOS);
	airLos.Init(modInfo.airMipLevel, ILosType::LOS_TYPE_AIRLOS);
	radar.Init(modInfo.radarMipLevel, ILosType::LOS_TYPE_RADAR);
	sonar.Init(modInfo.radarMipLevel, ILosType::LOS_TYPE_SONAR);
	seismic.Init(modInfo.radarMipLevel, ILosType::LOS_TYPE_SEISMIC);
	jammer.Init(modInfo.radarMipLevel, ILosType::LOS_TYPE_JAMMER);
	sonarJammer.Init(modInfo.radarMipLevel, ILosType::LOS_TYPE_SONAR_JAMMER);

	radarErrorSizes.clear();
	radarErrorSizes.resize(teamHandler.ActiveAllyTeams(), defBaseRadarErrorSize);

	losTypes[0] = &los;
	losTypes[1] = &airLos;
	losTypes[2] = &radar;
	losTypes[3] = &sonar;
	losTypes[4] = &seismic;
	losTypes[5] = &jammer;
	losTypes[6] = &sonarJammer;

	eventHandler.AddClient(this);
}

void CLosHandler::Kill()
{
	RECOIL_DETAILED_TRACY_ZONE;
	solidCover.Clear();
	fans.clear();
	los.Kill();
	airLos.Kill();
	radar.Kill();
	sonar.Kill();
	seismic.Kill();
	jammer.Kill();
	sonarJammer.Kill();

	/*size_t memUsage = 0;
	for (ILosType* lt: losTypes) {
		memUsage += lt->instances.size() * sizeof(SLosInstance);
		for (SLosInstance& li: lt->instances) {
			memUsage += li.squares.capacity() * sizeof(SLosInstance::RLE);
		}
		memUsage += lt->losMaps.size() * sizeof(CLosMap);
		for (CLosMap& lm: lt->losMaps) {
			memUsage += lm.losmap.capacity() * sizeof(unsigned short);
		}
	}
	LOG_L(L_WARNING, "LosHandler MemUsage: ~%.1fMB", memUsage / (1024.f * 1024.f));*/

	const auto cacheHits = ILosType::cacheHits.load(std::memory_order_relaxed);
	const auto cacheFails = ILosType::cacheFails.load(std::memory_order_relaxed);
	const auto cacheRefs = ILosType::cacheRefs.load(std::memory_order_relaxed);
	LOG("[LosHandler::%s] raycast instance cache-{hits,misses}={%u,%u}; shared=%.0f%%; cached=%.0f%%",
		__func__, unsigned(cacheHits), unsigned(cacheFails),
		100.0f * float(cacheHits - cacheRefs) / (cacheHits + cacheFails),
		100.0f * float(cacheRefs) / (cacheHits + cacheFails)
	);

	losTypes.fill(nullptr);
}


void CLosHandler::SetGlobalLOS(const int allyTeamId, const bool newState)
{
	RECOIL_DETAILED_TRACY_ZONE;
	globalLOS[allyTeamId] = newState;

	if (globalLOS[allyTeamId])
		readMap->BecomeSpectator(); //update unsynced heightmap
}

void CLosHandler::UnitDestroyed(const CUnit* unit, const CUnit* attacker, int weaponDefID)
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (ILosType* lt: losTypes) {
		lt->RemoveUnit(const_cast<CUnit*>(unit), true);
	}
}


void CLosHandler::UnitTaken(const CUnit* unit, int oldTeam, int newTeam)
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (ILosType* lt: losTypes) {
		lt->RemoveUnit(const_cast<CUnit*>(unit));
	}
}


void CLosHandler::UnitReverseBuilt(const CUnit* unit)
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (ILosType* lt: losTypes) {
		lt->RemoveUnit(const_cast<CUnit*>(unit));
	}
}


void CLosHandler::UnitLoaded(const CUnit* unit, const CUnit* transport)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (!unit->IsStunned())
		return;

	for (ILosType* lt: losTypes) {
		lt->RemoveUnit(const_cast<CUnit*>(unit));
	}
}


void CLosHandler::Update()
{
	SCOPED_TIMER("Sim::Los");

	const std::vector<CUnit*>& activeUnits = unitHandler.GetActiveUnits();

	#if (USE_STAGGERED_UPDATES == 1)
	const size_t losBatchRate = UNIT_SLOWUPDATE_RATE;
	const size_t losBatchSize = std::max(size_t(1), activeUnits.size() / losBatchRate);
	const size_t losBatchMult = gs->frameNum % losBatchRate;
	const size_t minUnitIndex = losBatchSize * losBatchMult;
	const size_t maxUnitIndex = minUnitIndex + losBatchSize + (activeUnits.size() % losBatchRate) * (losBatchMult == (losBatchRate - 1));
	#endif

	solidCover.Refresh();
	solidCover.RefreshOutlines();
	// Shading a map no unit is judged by would only cost time. Once in use it stays so.
	if (!airLosInUse && !solidCover.Solids().empty())
		airLosInUse = std::any_of(activeUnits.begin(), activeUnits.end(), [](const CUnit* u) { return u->useAirLos; });
	for_mt(0, losTypes.size(), [&](const int idx) {
		ILosType* lt = losTypes[idx];
		if (lt != &airLos || airLosInUse)
			lt->UpdateSolids();

		#if (USE_STAGGERED_UPDATES == 1)
		// staggered
		for (size_t n = 0; n < activeUnits.size(); n++) {
			lt->UpdateUnit(activeUnits[n], n < minUnitIndex || n >= maxUnitIndex);
		}
		#else
		// all at once
		{
			ZoneScopedN("Sim::Los::UpdateLosTypeMT");
			for (CUnit* u : activeUnits) {
				lt->UpdateUnit(u, false);
			}
		}
		#endif

		lt->Update();
	});

	if (auditCover && !(los.CountsHold() && airLos.CountsHold()))
		LOG_L(L_ERROR, "[cover-audit] FAIL the shadow counts are not those of the observers");
	if (auditCover && audit.queries != 0) {
		LOG("[cover-audit] queries=%u lost=%u extra=%u air=%u", audit.queries, audit.lost, audit.extra, audit.air);
		audit = {};
	}
	if (logMemory && gs->frameNum % GAME_SPEED == 0) {
		ILosType::Memory all;
		for (const ILosType* lt: losTypes) {
			const ILosType::Memory one = lt->MemoryUsed();
			all.sight += one.sight;
			all.grids += one.grids;
			all.shadows += one.shadows;
			all.observers += one.observers;
			all.parts += one.parts;
		}
		size_t fanBytes = 0;
		for (const auto& [_, fan]: fans)
			fanBytes += fan->Bytes();
		LOG("[cover-memory] units=%u solids=%u sides=%u sight=%.2f grids=%.2f shadows=%.2f observers=%.2f parts=%.2f fans=%.2f MB",
			unsigned(activeUnits.size()), unsigned(solidCover.Solids().size()), unsigned(los.losMaps.size()),
			all.sight * 1e-6, all.grids * 1e-6, all.shadows * 1e-6, all.observers * 1e-6, all.parts * 1e-6, fanBytes * 1e-6);
	}
}

bool CLosHandler::OpticalSight(const CUnit* unit, int allyTeam, const ILosType& sight, bool testNext) const
{
	const float3 next = unit->pos + unit->speed;
	if (unit->allyteam == allyTeam || featureHandler.GetLosOccluders().empty())
		return sight.InSight(unit->pos, allyTeam) || (testNext && sight.InSight(next, allyTeam));

	// Over where it stands, at the height of its middle: that is one square, for the sensors and the shade.
	const float3 point(unit->pos.x, unit->midPos.y, unit->pos.z);
	// The first unit judged by air sight comes before that map is shaded.
	const bool seen = (&sight == &airLos && !airLosInUse) ? SightByLines(unit, allyTeam, sight, testNext)
		: sight.InClearSight(point, allyTeam) || (testNext && sight.InClearSight(point + unit->speed, allyTeam));
	if (auditCover) {
		const bool exact = SightByLines(unit, allyTeam, sight, testNext);
		++audit.queries;
		audit.air += (&sight == &airLos);
		audit.lost += (exact && !seen);
		audit.extra += (seen && !exact);
	}
	return seen;
}

// By a line from every observer: for the audit, and where there is no shade yet.
bool CLosHandler::SightByLines(const CUnit* unit, int allyTeam, const ILosType& sight, bool testNext) const
{
	const float3 point(unit->pos.x, unit->midPos.y, unit->pos.z);
	const auto sees = [&](const CUnit* observer, const float3& step) {
		const SLosInstance* instance = observer->los[sight.type];
		if (instance == nullptr || !sight.InstanceCovers(*instance, point + step))
			return false;
		return !solidCover.Blocks(observer->midPos + UpVector * observer->unitDef->losHeight, point + step);
	};
	const auto& units = unitHandler.GetActiveUnits();
	return std::any_of(units.begin(), units.end(), [&](const CUnit* observer) {
		if (observer->allyteam != allyTeam || observer->isDead || observer->beingBuilt)
			return false;
		return sees(observer, ZeroVector) || (testNext && sees(observer, unit->speed));
	});
}

// Cover hides from air sight only what is seen by it.
bool CLosHandler::InAirSight(const CUnit* unit, int allyTeam) const
{
	return unit->useAirLos ? OpticalSight(unit, allyTeam, airLos, false) : airLos.InSight(unit->pos, allyTeam);
}

void CLosHandler::UpdateHeightMapSynced(SRectangle rect)
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (ILosType* lt: losTypes) {
		ZoneScopedN("LosHandler::UpdateHeightMapSynced");
		lt->UpdateHeightMapSynced(rect);
	}
}


bool CLosHandler::InLos(const CUnit* unit, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	// NOTE: units are treated differently than world objects in two ways:
	//   1. they can be cloaked (has to be checked BEFORE all other cases)
	//   2. when underwater, they are only considered to be in LOS if they
	//      are also in radar ("sonar") coverage if requireSonarUnderWater
	//      is enabled --> underwater units can NOT BE SEEN AT ALL without
	//      active radar!
	if (modInfo.alwaysVisibleOverridesCloaked) {
		if (unit->alwaysVisible)
			return true;
		if (unit->isCloaked && unit->allyteam != allyTeam)
			return false;
	} else {
		if (unit->isCloaked && unit->allyteam != allyTeam)
			return false;
		if (unit->alwaysVisible)
			return true;
	}

	// isCloaked always overrides globalLOS
	if (globalLOS[allyTeam])
		return true;

	if (unit->useAirLos)
		return OpticalSight(unit, allyTeam, airLos, true);

	if (modInfo.requireSonarUnderWater) {
		if (unit->IsUnderWater() && !InRadar(unit, allyTeam)) {
			return false;
		}
	}

	return OpticalSight(unit, allyTeam, los, true);
}


bool CLosHandler::InAirLos(const CUnit* unit, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	// NOTE: units are treated differently than world objects in two ways:
	//   1. they can be cloaked (has to be checked BEFORE all other cases)
	//   2. when underwater, they are only considered to be in LOS if they
	//      are also in radar ("sonar") coverage if requireSonarUnderWater
	//      is enabled --> underwater units can NOT BE SEEN AT ALL without
	//      active radar!
	if (modInfo.alwaysVisibleOverridesCloaked) {
		if (unit->alwaysVisible)
			return true;
		if (unit->isCloaked && unit->allyteam != allyTeam)
			return false;
	} else {
		if (unit->isCloaked && unit->allyteam != allyTeam)
			return false;
		if (unit->alwaysVisible)
			return true;
	}

	// isCloaked always overrides globalLOS
	if (globalLOS[allyTeam])
		return true;

	if (modInfo.requireSonarUnderWater) {
		if (unit->IsUnderWater() && !InRadar(unit, allyTeam))
			return false;
	}

	return InAirSight(unit, allyTeam);
}


bool CLosHandler::InRadar(const float3 pos, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	// position is underwater, only sonar can see it
	// note: only check jammers when we have a common jammer map, else jammers only apply to objects!
	if (pos.y < 0.0f)
		return (sonar.InSight(pos, allyTeam) && !(!modInfo.separateJammers && sonarJammer.InSight(pos, 0)));

	return (radar.InSight(pos, allyTeam) && !(!modInfo.separateJammers && jammer.InSight(pos, 0)));
}


bool CLosHandler::InRadar(const CUnit* unit, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	// first attempt to discover with sonar:
	// unit is discoverable by sonar only if not sonarStealth or not sonarJammed
	if (unit->IsInWater()) {
		if ((!unit->sonarStealth || unit->beingBuilt) &&
		    sonar.InSight(unit->pos, allyTeam) &&
		    !InSonarJammer(unit, allyTeam))
			return true;
	}

	// unit is InWater and UnderWater, but was not previously caught by sonar, skip it
	if (unit->IsUnderWater())
		return false;

	// then attempt to discover with radar
	// unit is radar stealth, can't be discovered
	if (unit->stealth && !unit->beingBuilt)
		return false;
	// use radar jamming, not sonar jamming here
	return (radar.InSight(unit->pos, allyTeam) && !InJammer(unit, allyTeam));
}


bool CLosHandler::InJammer(const float3 pos, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	const int jammerAlly = modInfo.separateJammers ? allyTeam : 0;

	return jammer.InSight(pos, jammerAlly);
}

bool CLosHandler::InJammer(const CUnit* unit, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	if (allyTeam == unit->allyteam)
		return false;

	//TODO handle ingame alliances
	const int jammerAlly = modInfo.separateJammers ? unit->allyteam : 0;
	
	return jammer.InSight(unit->pos, jammerAlly);
}

bool CLosHandler::InSonarJammer(const float3 pos, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	const int jammerAlly = modInfo.separateJammers ? allyTeam : 0;

	return sonarJammer.InSight(pos, jammerAlly);
}

bool CLosHandler::InSonarJammer(const CUnit* unit, int allyTeam) const
{
	SimRenderBridge::CheckSimAccess();
	RECOIL_DETAILED_TRACY_ZONE;
	if (allyTeam == unit->allyteam)
		return false;
	
	//TODO handle ingame alliances
	const int jammerAlly = modInfo.separateJammers ? unit->allyteam : 0;

	return sonarJammer.InSight(unit->pos, jammerAlly);
}
