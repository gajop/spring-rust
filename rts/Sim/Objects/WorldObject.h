/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef WORLD_OBJECT_H
#define WORLD_OBJECT_H

#include "System/Object.h"
#include "System/float4.h"
#include "System/Transform.hpp"
#include "System/Threading/ThreadPool.h"
#include "System/SpringMath.h"
#include "Sim/Objects/DenseSlot.h"

struct S3DModel;

enum DrawFlags : uint8_t {
	SO_NODRAW_FLAG = 0, // must be 0
	SO_OPAQUE_FLAG = 1,
	SO_ALPHAF_FLAG = 2, //design oversight, should be split to alpha_below_water, alpha_above_water for better CPU side culling
	SO_REFLEC_FLAG = 4,
	SO_REFRAC_FLAG = 8,
	SO_SHOPAQ_FLAG = 16,
	SO_SHTRAN_FLAG = 32,
	SO_DRICON_FLAG = 128,
};

class CWorldObject: public CObject
{
public:
	CR_DECLARE(CWorldObject)

	CWorldObject() = default;
	CWorldObject(const float3& pos, const float3& spd): CWorldObject()
	{
		SetPosition(pos);
		SetVelocity(spd);
	}
#ifdef RECOIL_DENSE_UNIT_STATE
	// a unit: its dense fields in `slot` (Sim/Units/DenseUnitState.h)
	explicit CWorldObject(recoil::dense::Slot slot): denseSlot(slot.index) {}
	// a copy (a projectile's draw snapshot) keeps its position and speed in itself, never in
	// a slot; it copies every member, as the implicit copy did
	CWorldObject(const CWorldObject& o)
		: CObject(o), id(o.id), tempNum(o.tempNum), preFrameTra(o.preFrameTra)
		, pos(recoil::dense::Bind(-1, recoil::dense::Field::Pos, ownPos, o.pos))
		, speed(recoil::dense::Bind(-1, recoil::dense::Field::Speed, ownSpeed, o.speed))
		, buildeeRadius(o.buildeeRadius), radius(o.radius), height(o.height), sqRadius(o.sqRadius)
		, useAirLos(o.useAirLos), alwaysVisible(o.alwaysVisible), drawFlag(o.drawFlag)
		, previousDrawFlag(o.previousDrawFlag), model(o.model), drawRadius(o.drawRadius)
		, mtTempNum(o.mtTempNum)
	{}
	CWorldObject& operator=(const CWorldObject&) = delete;
	void SerializeDense(creg::ISerializer* s);
#endif

	virtual ~CWorldObject() {}

	// NOTE: used only by projectiles, SolidObject's override this!
	virtual float GetDrawRadius() const { return drawRadius; }
	virtual void  SetDrawRadius(float r) { drawRadius = r; }

	virtual void SetPosition(const float3& p) {   pos = p; }
	virtual void SetVelocity(const float3& v) { speed = v; }

	virtual void SetVelocityAndSpeed(const float3& v) {
		// set velocity first; do not assume f4::op=(f3) will not touch .w
		SetVelocity(v);
		SetSpeed(v);
	}

	// by default, SetVelocity does not set magnitude (for efficiency)
	// so SetSpeed must be explicitly called to update the w-component
	float SetSpeed(const float3& v) { return (speed.w = v.Length()); }
	float SetSpeed(const float s) { return (speed.w = s); }

	void SetRadiusAndHeight(float r, float h) {
		radius = r;
		height = h;
		sqRadius = r * r;
		drawRadius = r;
	}

	void SetRadiusAndHeight(const S3DModel* model);

	// extrapolated base-positions; used in unsynced code
	float3 GetDrawPos(float t) const { return mix(preFrameTra.t, pos, t); }
	float3 GetDrawPosOther(const float3& prevFramePos, const float3& currFramePos, float t) const { return preFrameTra.t + (currFramePos - prevFramePos) * t; }

	void ResetDrawFlag() { drawFlag = DrawFlags::SO_NODRAW_FLAG; }
	void SetDrawFlag(DrawFlags f) { drawFlag  =  f; }
	void AddDrawFlag(DrawFlags f) { drawFlag |=  f; }
	void DelDrawFlag(DrawFlags f) { drawFlag &= ~f; }
	bool HasDrawFlag(DrawFlags f) const { return (drawFlag & f) == f; }
	DrawFlags GetDrawFlag() const { return static_cast<DrawFlags>(drawFlag); }

	inline int GetMtTempNum() const { return mtTempNum[ThreadPool::GetThreadNum()]; }
	inline void SetMtTempNum(int value) { mtTempNum[ThreadPool::GetThreadNum()] = value; }

public:
#ifdef RECOIL_DENSE_UNIT_STATE
	// the dense records' slot (a unit), or -1: the fields below live in the object
	const int denseSlot = -1;
	recoil::dense::Own<float4> ownSpeed;
	recoil::dense::Own<float3> ownPos;
#endif
	int id = -1;
	int tempNum = 0;            ///< used to check if object has already been processed (in QuadField queries, etc)

	Transform preFrameTra;      ///< used for interpolation

#ifdef RECOIL_DENSE_UNIT_STATE
	float3& pos = recoil::dense::Bind(denseSlot, recoil::dense::Field::Pos, ownPos);
	float4& speed = recoil::dense::Bind(denseSlot, recoil::dense::Field::Speed, ownSpeed);
#else
	float3 pos;                 ///< position of the very bottom of the object
	float4 speed;               ///< current velocity vector (elmos/frame), .w = |velocity|
#endif

	float buildeeRadius = 0.f;	///< used for build, repair, reclaim, capture, resurrect
	float radius = 0.0f;        ///< used for collisions
	float height = 0.0f;        ///< The height of this object
	float sqRadius = 0.0f;

	bool useAirLos = false;     ///< if true, the object's visibility is checked against airLosMap[allyteam]
	bool alwaysVisible = false; ///< if true, object is drawn even if not in LOS

	uint8_t drawFlag = DrawFlags::SO_NODRAW_FLAG;
	uint8_t previousDrawFlag = DrawFlags::SO_NODRAW_FLAG;

	S3DModel* model = nullptr;
protected:
	float drawRadius = 0.0f;    ///< unsynced, used for projectile visibility culling
public:
	std::array<int, ThreadPool::MAX_THREADS> mtTempNum = {};
};

#endif /* WORLD_OBJECT_H */
