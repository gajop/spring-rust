/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <algorithm>
#include <cstddef>
#include <limits>

#include "Game/Camera.h"
#include "Game/CameraHandler.h"
#include "Map/ReadMap.h"
#include "Map/VisibleGridQuery.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/QuadField.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "System/Config/ConfigHandler.h"

namespace visibleobjects {

// The heights a set of objects reaches between, for the grid to look across: the terrain's own
// range misses objects flying above it when the camera looks past the ground under them.
struct HeightSpan {
	float low = std::numeric_limits<float>::max();
	float high = std::numeric_limits<float>::lowest();

	void Add(float y, float radius) {
		low = std::min(low, y - radius);
		high = std::max(high, y + radius);
	}
};

inline void CalcVisibilityLines(CCamera* cam, const HeightSpan& objects)
{
	cam->CalcFrustumLines(
		std::min(readMap->GetDrawMinHeight() - 100.0f, objects.low),
		std::max(readMap->GetDrawMaxHeight() + 100.0f, objects.high),
		SQUARE_SIZE
	);
}

// A completed grid collects the same candidate lists as GridVisibility. On
// budget exhaustion the caller must discard the partial lists and scan active
// objects instead. Both paths retain the query's existing per-object filters.
// `heights` returns the objects' HeightSpan; it is asked only when the grid is used.
// The active camera, which the per-object filters test against too: the culling camera is
// whichever was updated last, before DrawGenesis the one mirrored in the water plane.
template<typename Drawer, typename Heights>
bool CollectSpatial(Drawer& drawer, size_t population, Heights heights)
{
	constexpr int QUAD_SIZE = CQuadField::BASE_QUAD_SIZE / SQUARE_SIZE;
	if (!readMap->IsNullMap() || configHandler->GetInt("SparseMapVisibilityQuery") == 1) {
		CCamera* cam = CCamera::GetActive();
		CalcVisibilityLines(cam, heights());
		readMap->GridVisibility(cam, &drawer, 1e9, QUAD_SIZE);
		return true;
	}
	if (configHandler->GetInt("SparseMapVisibilityQuery") == 2)
		return false;

	// Small populations do not amortize even the row/frustum calculations.
	// Storage selection is independent of which query algorithm wins.
	const int width = mapDims.mapx / QUAD_SIZE;
	const int height = mapDims.mapy / QUAD_SIZE;
	if (population <= 256 || population <= size_t(height) / 2)
		return false;

	CCamera* cam = CCamera::GetActive();
	CalcVisibilityLines(cam, heights());

	// Mirror GridVisibility's maxDist=1e9, extraSize=0 row bounds. Ordinary
	// terrain maps keep that original implementation and incur no budgets.
	const int cx = cam->GetPos().x / (SQUARE_SIZE * QUAD_SIZE);
	const int cy = cam->GetPos().z / (SQUARE_SIZE * QUAD_SIZE);
	const int distance = int(1e9 / (SQUARE_SIZE * QUAD_SIZE)) + 1;
	const int sy = std::clamp(cy - distance, 0, height - 1);
	const int ey = std::clamp(cy + distance, 0, height - 1);
	const int left = std::clamp(cx - distance, 0, width - 1);
	const int right = std::clamp(cx + distance, 0, width - 1);
	return visiblegrid::CollectBounded({width, height, left, right, sy, ey}, QUAD_SIZE,
		cam->GetNegFrustumLines(), cam->GetPosFrustumLines(), drawer, population);
}

inline HeightSpan UnitHeights()
{
	HeightSpan span;
	for (const CUnit* unit: unitHandler.GetActiveUnits())
		span.Add(unit->drawMidPos.y, unit->GetDrawRadius());
	return span;
}

inline HeightSpan FeatureHeights()
{
	HeightSpan span;
	for (const int id: featureHandler.GetActiveFeatureIDs()) {
		if (const CFeature* feature = featureHandler.GetFeature(id); feature != nullptr)
			span.Add(feature->drawMidPos.y, feature->GetDrawRadius());
	}
	return span;
}

} // namespace visibleobjects
