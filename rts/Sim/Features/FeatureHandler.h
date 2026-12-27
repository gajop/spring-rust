/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef _FEATURE_HANDLER_H
#define _FEATURE_HANDLER_H

#include "System/SimRenderState.h"
#include <vector>

#include "System/SpringMath.h"
#include "System/float3.h"
#include "System/Misc/NonCopyable.h"
#include "System/creg/creg_cond.h"
#include "System/UnorderedSet.hpp"
#include "Sim/Misc/GlobalConstants.h"
#include "Sim/Misc/SimObjectIDPool.h"

class CSolidObject;
struct UnitDef;
class LuaTable;
struct FeatureDef;

struct FeatureLoadParams {
	const CSolidObject* parentObj = nullptr;
	const UnitDef* unitDef = nullptr;
	const FeatureDef* featureDef = nullptr;

	// not used if parentObj != nullptr
	float3 pos = ZeroVector;
	float3 speed = ZeroVector;

	int featureID = -1;
	int teamID = -1;
	int allyTeamID = -1;

	short int heading = 0;
	short int facing = FACING_SOUTH;

	int wreckLevels = 0;
	int smokeTime = 0;
};


class CFeature;
class CFeatureHandler : public spring::noncopyable
{
	CR_DECLARE_STRUCT(CFeatureHandler)

public:
	CFeatureHandler(): idPool(MAX_FEATURES) {}

	void Init();
	void Kill();

	CFeature* LoadFeature(const FeatureLoadParams& params);
	CFeature* CreateWreckage(const FeatureLoadParams& params);
	CFeature* GetFeature(unsigned int id) { SimRenderBridge::CheckSimAccess(); return ((id < features.size())? features[id]: nullptr); }

	void UpdatePreFrame();
	void Update();

	bool UpdateFeature(CFeature* feature);
	bool TryFreeFeatureID(int id);
	bool AddFeature(CFeature* feature);
	void DeleteFeature(CFeature* feature);

	void LoadFeaturesFromMap();

	void SetFeatureUpdateable(CFeature* feature);
	/// The feature's transform changed: its previous-frame transform is saved again next frame.
	void MarkRestless(CFeature* feature);
	void TerrainChanged(int x1, int y1, int x2, int y2);

	const spring::unordered_set<int>& GetActiveFeatureIDs() const { SimRenderBridge::CheckSimAccess(); return activeFeatureIDs; }
	const std::vector<CFeature*>& GetLosOccluders() const { SimRenderBridge::CheckSimAccess(); return losOccluders; }
	/// All that is solid to shots, those that hide units included.
	const std::vector<CFeature*>& GetSolidCover() const { SimRenderBridge::CheckSimAccess(); return solidCovers; }

private:
	bool CanAddFeature(int id) const {
		// do we want to be assigned a random ID and are any left in pool?
		if (id < 0)
			return !idPool.IsEmpty();
		// is this ID not already in use *and* has it been recycled by pool?
		if (id < features.size())
			return (features[id] == nullptr && idPool.HasID(id));
		// AddFeature will not make new room for us
		return false;
	}

	void InsertActiveFeature(CFeature* feature);

private:
	SimObjectIDPool idPool;

	spring::unordered_set<int> activeFeatureIDs;
	std::vector<int> deletedFeatureIDs;
	std::vector<CFeature*> features;
	std::vector<CFeature*> updateFeatures;
	std::vector<CFeature*> losOccluders;
	std::vector<CFeature*> solidCovers;
	/// Features whose transform changed since the last previous-frame save (by ID; not saved).
	std::vector<int> restlessIDs;
};

extern CFeatureHandler featureHandler;


#endif // _FEATURE_HANDLER_H
