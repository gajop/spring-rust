/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include "System/float3.h"

class CSolidObject;
struct LuaObjectMaterialData;

// Which models cast in the shadow pass, and at which level of detail. Each part is a config key,
// off by default, read once per shadow pass:
//
// - ShadowCasterLOD: a Lua-material model's level is chosen by the world length one shadow-map
//   texel covers (times LODScaleShadow), or by the length one screen pixel covers at the model
//   (times LODScale) where that is coarser: a silhouette finer than either is lost in the map or
//   on screen. Off: the shadow camera's own projected distance, which for an orthographic light
//   camera centred on the ground is zero or negative for anything above it (the finest level).
// - ShadowCasterMinTexels: a model whose diameter spans fewer texels than this does not cast.
// - ShadowCasterReceivers: a model casts only if it is in the player's view itself, or if its
//   shadow, swept away from the light, reaches a unit or feature in the player's view. For a
//   game where models are the only receivers: the map and anything else reading the shadow map
//   lose the shadows of models left out.
//
// SPRING_SHADOW_CASTER_STATS=1 logs, every 300 shadow passes, how many casters were left out
// and at which level the rest were drawn.
namespace ShadowCasters {
	// At the start of the shadow pass, before the model drawers: reads the keys and, with
	// ShadowCasterReceivers, gathers the units and features in the player's view.
	void Begin();
	void End();
	// Clears cached config sync state when drawers reinitialize LOD scales on a new match.
	void Reset();

	// Whether receiver-based culling is active and at least one 3D receiver is in view.
	bool ReceiversActive();
	bool HasReceivers();

	// Whether `obj` (flagged for the shadow pass) casts at all. `isIcon` marks a unit drawn
	// as a 2D tactical icon rather than a 3D model, so it receives no shadow itself.
	bool Wanted(const CSolidObject* obj, bool isIcon = false);
	bool WantedSnapshot(const float3& drawMidPos, float drawRadius, bool isIcon, bool inPlayerView);

	// With ShadowCasterLOD, the length per texel that chooses `obj`'s level; otherwise < 0.
	float LevelLength(const CSolidObject* obj, int objType);
	float LevelLengthSnapshot(const float3& pos, int objType);

	// The level an object at `pos` casts at, for that length: the shadow material's last at the
	// most. An object whose view material is past that level casts at the level it is drawn at, if
	// that level has a shadow material: the shadow then fits the mesh it falls on, and a small
	// object does not cast with thousands more triangles than it shows.
	unsigned int Level(const LuaObjectMaterialData& matData, const float3& pos, int objType, float length);

	// Counts the level a Lua-material caster was drawn at (stats only).
	void CountLevel(unsigned int level);
}
