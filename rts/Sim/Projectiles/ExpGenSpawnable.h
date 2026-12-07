/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef EXP_GEN_SPAWNABLE_H
#define EXP_GEN_SPAWNABLE_H

#include <memory>
#include <array>
#include <tuple>

#include "Sim/Objects/WorldObject.h"
#include "System/Threading/ThreadPool.h"
#include "Rendering/GL/RenderBuffersFwd.h"

struct SExpGenSpawnableMemberInfo;
class CUnit;

class CExpGenSpawnable : public CWorldObject
{
	CR_DECLARE_DERIVED(CExpGenSpawnable)
public:
	using AllocFunc = CExpGenSpawnable*(*)();
	using GetMemberInfoFunc = bool(*)(SExpGenSpawnableMemberInfo&);
	using SpawnableTuple = std::tuple<std::string, GetMemberInfoFunc, AllocFunc>;

	CExpGenSpawnable(const float3& pos, const float3& spd);

	~CExpGenSpawnable() override;
	virtual void Init(const CUnit* owner, const float3& offset);

	static bool GetSpawnableMemberInfo(const std::string& spawnableName, SExpGenSpawnableMemberInfo& memberInfo);
	static int GetSpawnableID(const std::string& spawnableName);

	static void InitSpawnables();

	//Memory handled in projectileHandler
	static CExpGenSpawnable* CreateSpawnable(int spawnableID);
	static TypedRenderBuffer<VA_TYPE_PROJ>& GetPrimaryRenderBuffer();

	// while set (per thread), AddEffectsQuad geometry lands in the given
	// buffer instead of the shared primary one; used by the multithreaded
	// alpha-pass fill in CProjectileDrawer. Pass nullptr to restore.
	static void SetGeomFillTarget(TypedRenderBuffer<VA_TYPE_PROJ>* target);
	void SetDrawCopyFrame(int frame) { drawCopy.frame = frame; }
protected:
	CExpGenSpawnable();
	bool IsDrawCopy() const { return drawCopy.isCopy; }
	int GetDrawFrame() const;

	//update in Draw() of CGroundFlash or CProjectile
	void UpdateRotation();
	virtual bool UpdateAnimParams() = 0;

	void UpdateAnimParamsImpl(const float3& ap, float& p) const;
	// Animation progress of a texture with params <ap> at a draw frame; for drawing captured state.
	static float AnimProgress(const float3& ap, int frame, int createFrame);
	// UpdateRotation's rotVal at a draw frame; for drawing captured state.
	static float RotationAt(const float3& rotParams, int frame, int createFrame);

	template <uint32_t texIdx>
	void AddEffectsQuad(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const;

	static void AddEffectsQuadImpl(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl, const float3& ap, const float& p);
	static void AddEffectsQuadImpl(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl);

	static bool GetMemberInfo(SExpGenSpawnableMemberInfo& memberInfo);

	// Texture animation of captured draw state: AddEffectsQuad for static draw functions.
	struct EffectAnim {
		std::array<float3, 4> params = {};
		std::array<float, 4> progress = {};

		// Sets texture <texIdx>'s params and its progress at a draw frame.
		void Set(uint32_t texIdx, const float3& ap, int frame, int createFrame) {
			params[texIdx - 1] = ap;
			progress[texIdx - 1] = AnimProgress(ap, frame, createFrame);
		}

		template <uint32_t texIdx>
		void AddEffectsQuad(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const {
			if constexpr (texIdx == 0)
				AddEffectsQuadImpl(pageNum, tl, tr, br, bl);
			else
				AddEffectsQuadImpl(pageNum, tl, tr, br, bl, params[texIdx - 1], progress[texIdx - 1]);
		}
	};

	// anim params for 4 textures (max) in an effect
	float3 animParams1 = { 1.0f, 1.0f, 30.0f }; // numX, numY, animLength, 
	float animProgress1 = 0.0f; // animProgress = (gf_dt % animLength) / animLength
	float3 animParams2 = { 1.0f, 1.0f, 30.0f }; // numX, numY, animLength, 
	float animProgress2 = 0.0f; // animProgress = (gf_dt % animLength) / animLength
	float3 animParams3 = { 1.0f, 1.0f, 30.0f }; // numX, numY, animLength, 
	float animProgress3 = 0.0f; // animProgress = (gf_dt % animLength) / animLength
	float3 animParams4 = { 1.0f, 1.0f, 30.0f }; // numX, numY, animLength, 
	float animProgress4 = 0.0f; // animProgress = (gf_dt % animLength) / animLength

	float3 rotParams = { 0.0f, 0.0f, 0.0f }; // speed, accel, startRot |deg/s, deg/s2, deg|

	float rotVal;
	float rotVel;

	int createFrame;

	static std::array<SpawnableTuple, 13> spawnables;

private:
	struct DrawCopy {
		DrawCopy() = default;
		DrawCopy(const DrawCopy&) : isCopy(true) {}
		int frame = 0;
		bool isCopy = false;
	} drawCopy;
};

template <>
inline void CExpGenSpawnable::AddEffectsQuad<0>(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const {
	// no animation
	AddEffectsQuadImpl(pageNum, tl, tr, br, bl);
}

template <>
inline void CExpGenSpawnable::AddEffectsQuad<1>(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const {
	AddEffectsQuadImpl(pageNum, tl, tr, br, bl, animParams1, animProgress1);
}

template <>
inline void CExpGenSpawnable::AddEffectsQuad<2>(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const {
	AddEffectsQuadImpl(pageNum, tl, tr, br, bl, animParams2, animProgress2);
}

template <>
inline void CExpGenSpawnable::AddEffectsQuad<3>(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const {
	AddEffectsQuadImpl(pageNum, tl, tr, br, bl, animParams3, animProgress3);
}

template <>
inline void CExpGenSpawnable::AddEffectsQuad<4>(uint32_t pageNum, const VA_TYPE_TC& tl, const VA_TYPE_TC& tr, const VA_TYPE_TC& br, const VA_TYPE_TC& bl) const {
	AddEffectsQuadImpl(pageNum, tl, tr, br, bl, animParams4, animProgress4);
}

#endif //EXP_GEN_SPAWNABLE_H
