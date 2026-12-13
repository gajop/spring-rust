/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "WorldObject.h"
#include "Rendering/Models/3DModel.hpp"
#include "System/Threading/ThreadPool.h"

#include "System/Misc/TracyDefs.h"
#ifdef RECOIL_DENSE_UNIT_STATE
#include "System/creg/ISerializer.h"
#endif


CR_BIND_DERIVED(CWorldObject, CObject, )
CR_REG_METADATA(CWorldObject, (
	CR_MEMBER(id),
	CR_MEMBER(tempNum),
	CR_MEMBER(mtTempNum),
	CR_MEMBER(radius),
	CR_MEMBER(buildeeRadius),
	CR_MEMBER(height),
	CR_MEMBER(sqRadius),
	CR_MEMBER(drawRadius),
	CR_MEMBER(drawFlag),
	CR_MEMBER(previousDrawFlag),
	CR_MEMBER(preFrameTra),
	// the projectile system needs to know that 'pos' and 'speed' are accessible by script
	CR_MEMBER_BEGINFLAG(CM_Config),
#ifdef RECOIL_DENSE_UNIT_STATE
		// a projectile's position and speed are its own storage: explosion generators set
		// them by these names
		CR_MEMBER_AS("pos", ownPos.value),
		CR_MEMBER_AS("speed", ownSpeed.value),
#else
		CR_MEMBER(pos),
		CR_MEMBER(speed),
#endif
		CR_MEMBER(useAirLos),
		CR_MEMBER(alwaysVisible),
	CR_MEMBER_ENDFLAG(CM_Config),
#ifdef RECOIL_DENSE_UNIT_STATE
	CR_IGNORED(denseSlot), // the object's address gives it again on load
	CR_IGNORED_REFERENCES("pos&, speed&", preFrameTra, 2),
	CR_SERIALIZER(SerializeDense),
#endif
	CR_IGNORED(model) //FIXME
))

#ifdef RECOIL_DENSE_UNIT_STATE
void CWorldObject::SerializeDense(creg::ISerializer* s)
{
	// a unit's position and speed are in its slot (the one it was built in again on load)
	if (denseSlot < 0)
		return;
	s->Serialize(&pos, sizeof(float3));
	s->Serialize(&speed, sizeof(float4));
}
#endif


void CWorldObject::SetRadiusAndHeight(const S3DModel* mdl)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// initial values; can be overridden by LSC::Set*RadiusAndHeight
	SetRadiusAndHeight(mdl->radius, mdl->height);

	// model->radius defaults to this, but can be badly overridden
	// we always want the (more reliable) auto-calculated DR value
	drawRadius = mdl->CalcDrawRadius();
}
