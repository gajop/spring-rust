/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef LOS_HANDLER_H
#define LOS_HANDLER_H

#include "System/SimRenderState.h"
#include <atomic>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>
#include <deque>

#include "Map/Ground.h"
#include "Sim/Misc/LosMap.h"
#include "Sim/Misc/SightLayers.h"
#include "Sim/Objects/WorldObject.h"
#include "Sim/Units/Unit.h"
#include "System/type2.h"
#include "System/Rectangle.h"
#include "System/EventClient.h"
#include "System/UnorderedMap.hpp"


/**
 * LoS Instance
 *
 * The main goal of this object is to store the squares on the LOS map that
 * have been incremented (CLosHandler::LosAdd) when the unit last moved.
 * (CLosHandler::MoveUnit)
 *
 * These squares must be remembered because 1) ray-casting against the terrain
 * is not particularly fast and more importantly 2) the terrain may have changed
 * between the LosAdd and the moment we want to undo the LosAdd.
 *
 * LosInstances may be shared between multiple units. Reference counting is
 * used to track how many units currently use one instance.
 *
 * An instance will be shared iff the other unit is in the same square
 * (basePos, baseSquare) on the LOS map, has the same radius, is in the
 * same ally-team and has the same height. Where solid cover stands, the height
 * of its eye must be in the same layer too (SightLayers).
 */
struct SLosShade;
struct SLosInstance
{
	SLosInstance(int id)
		: id(id)
		, allyteam(-1)
		, radius(-1)
		, basePos()
		, baseHeight(-1)
		, eyeHeight(0.0f)
		, refCount(0)
		, hashNum(-1)
		, status(NONE)
		, isCached(false)
		, isQueuedForUpdate(false)
		, isQueuedForTerraform(false)
	{}
	void Init(int radius, int allyteam, int2 basePos, float baseHeight, float eyeHeight, int hashNum);

public:
	// hash properties
	int id;
	int allyteam;
	int radius;
	int2 basePos;
	float baseHeight;
	float eyeHeight; // the middle of a layer; 0 where nothing is solid

	// working data
	int refCount;
	struct RLE { int start; unsigned length; };
	static constexpr RLE EMPTY_RLE = RLE{0,0};
	std::vector<RLE> squares;
	SLosShade* shade = nullptr; // what solid cover hides from it, while it counts
	float3 aside; // from the middle of its square and layer, if that is within solid cover
	bool blind = false; // for there is nothing but solid cover there
	bool counted = false;

	// helpers
	int hashNum;
	enum TLosStatus {
		NONE       =  0,
		NEW        =  1,
		REACTIVATE =  2,
		RECALC     =  4,
		REMOVE     =  8,
	};
	int status;

	bool isCached;
	bool isQueuedForUpdate;
	bool isQueuedForTerraform;
};


/**
 * What solid cover hides from the instances that look from about the same place. Shades have
 * squares of their own, larger than those of the LOS map where that maps them well enough: there
 * are fewer to fill, and a unit needs a new shade less often.
 */
struct SLosShade
{
	struct Key {
		int allyteam, radius;
		int2 place; // on the squares of the shades
		float baseHeight; // 0 where the ground hides nothing
		float eyeHeight;
		auto Tie() const { return std::tie(allyteam, radius, place.x, place.y, baseHeight, eyeHeight); }
		bool operator<(const Key& o) const { return Tie() < o.Tie(); }
	};
	int users = 0; // instances that count
	struct Run { size_t start; unsigned length; }; // a fine map can have more squares than an int counts
	std::vector<Run> covered; // the squares any of them can cover
	std::vector<Run> rim; // those of them that not all of them cover whole
	std::vector<SightShadow> shadows; // but for those on the rim
	std::vector<SightShadow> rimShadows; // by cell
};




/**
 * All different types of LOS are implemented using ILosType, which is a
 * 2d array essentially containing a reference count. That is to say, each
 * position on the map counts how many LosInstances "can see" that square.
 * Units may share their "presence" on the LOS map through sharing a single
 * LosInstance.
 *
 * To quickly find LosInstances that can be shared CLosHandler implements a
 * hash table (instanceHashes). Additionally, LosInstances that reach a refCount
 * of 0 are not immediately deleted, but up to 500 of those are stored, in case
 * they can be reused for a future unit.
 *
 * LOS is not removed immediately when a unit gets killed. Instead,
 * DelayedFreeInstance is called. This keeps the LosInstance (including the
 * actual sight) alive until 1.5 game seconds after the unit got killed.
 */
class ILosType
{
public:
	// the Interface
	int2 PosToSquare(const float3 pos) const { return int2(pos.x * invDiv, pos.z * invDiv); }

	inline bool InSight(const float3 pos, int allyTeam) const {
		assert(allyTeam < losMaps.size());
		return (losMaps[allyTeam].At(PosToSquare(pos)) != 0);
	}
	/// The same for what is no unit, such as a shot or an explosion: not where solid cover hides it. A square
	/// beside one in clear sight still counts, so what goes off on the near face of a rock does show.
	bool Shows(const float3& pos, int allyTeam) const;
	bool InstanceCovers(const SLosInstance& instance, const float3& pos) const;
	/// For the audit: whether the counts are what they would be if all were counted afresh.
	bool CountsHold() const;
	/// Bytes: what the map itself takes with its observers, and what solid cover adds to it.
	struct Memory {
		size_t sight = 0; // the map and its observers, solid cover or not; as much as it can become
		size_t grids = 0; // where anybody looks, and some two bytes for each square of the map
		size_t shadows = 0; // where there is a shadow
		size_t observers = 0; // the shadows of each
		size_t parts = 0; // kept for the next observer; never more than PARTS_MOST twice
	};
	Memory MemoryUsed() const;
	/// For drawing: the squares of an ally-team's map on which solid cover hides all that is as high as
	/// ModInfo's losCoverHeight. None if that is unset. Only rows that changed since `known` was
	/// last brought up to date are looked at.
	void Hidden(int allyTeam, HiddenSquares& known) const;

	/// Whether an instance covers `point` and no solid cover hides it from there. Answers for the
	/// middle of the point's square and layer, so within one square of the truth; right beside a
	/// solid by an exact line, as the shade does not tell how deep its hollows are.
	bool InClearSight(const float3& point, int allyTeam) const;

public:
	enum LosAlgoType { LOS_ALGO_RAYCAST, LOS_ALGO_CIRCLE };
	enum LosType {
		LOS_TYPE_LOS,
		LOS_TYPE_AIRLOS,
		LOS_TYPE_RADAR,
		LOS_TYPE_SONAR,
		LOS_TYPE_JAMMER,
		LOS_TYPE_SEISMIC,
		LOS_TYPE_SONAR_JAMMER,
		LOS_TYPE_COUNT
	};

	void Init(const int mipLevel, LosType type);
	void Kill();

public:
	void Update();
	void UpdateHeightMapSynced(SRectangle rect);
	void UpdateSolids();
	void RemoveUnit(CUnit* unit, bool delayed = false);
	void UpdateUnit(CUnit* unit, bool ignore = false);

private:
	//void PostLoad();

	void LosAdd(SLosInstance* instance);
	void LosRemove(SLosInstance* instance);

	void RefInstance(SLosInstance* instance);
	void UnrefInstance(SLosInstance* instance);
	void DelayedUnrefInstance(SLosInstance* instance, float eye);
	void AddInstanceToCache(SLosInstance* instance);

	void UpdateInstanceStatus(SLosInstance* instance, SLosInstance::TLosStatus status);
	static SLosInstance::TLosStatus OptimizeInstanceUpdate(SLosInstance* instance);

	SLosInstance* CreateInstance();
	void DeleteInstance(SLosInstance* instance);

private:
	int GetHashNum(const int allyteam, const int2 baseLos, const float radius) const;

	float GetRadius(const CUnit* unit) const;
	float GetHeight(const CUnit* unit) const;

	bool Shaded() const { return !shadowMaps.empty(); }
	bool SeenByLine(const float3& point, int allyTeam) const;
	bool SeenFromRim(const float3& point, int2 shaded, int layer, int allyTeam) const;
	/// Whether all that share a shade cover the whole of a square of the shades, so far from theirs.
	bool CoversWhole(int radius, int2 away) const;
	/// Whether shades can have larger squares than the map: not where the ground shapes what is covered.
	bool SharesShades() const;
	int ShadeStep(float narrowest) const;
	int2 ShadeSquare(int2 square) const { return {square.x >> shadeStep, square.y >> shadeStep}; }
	SLosShade::Key ShadeKey(const SLosInstance& li) const;
	void EnterShade(SLosInstance* li);
	void LeaveShade(SLosInstance* li);
	void DropUnused();
	void ListViewers();
	void Cover(const SLosInstance& li, const SLosShade::Key& key, SLosShade& shade);
	struct ShadeRows { std::vector<int> covered, whole; }; // -1 for none
	const ShadeRows& RowsFor(int radius);
	void Cast(const SLosShade::Key& key, SLosShade& shade);
	const std::vector<SightShadow>& PartOf(size_t solid, const SLosShade::Key& key, float distance, int radius);
	void ForgetParts();
	void StepClear(SLosInstance* li) const;
	/// The middle of its square and layer, whichever units share it.
	float3 MiddleOf(const SLosInstance& li) const { return {(li.basePos.x + 0.5f) * mipDiv, li.eyeHeight, (li.basePos.y + 0.5f) * mipDiv}; }
	float GetEyeHeight(const CUnit* unit) const;
	void CountShade(const SLosShade::Key& key, const SLosShade& shade, int amount);
	void CutShown();
	void ExpireDelayed();
	void RaiseDelayed();
	SLosInstance* AcquireInstance(int radius, int allyteam, int2 basePos, float baseHeight, float eyeHeight, int hash);

public:
	int   mipLevel = 0;
	int   mipDiv = 0;

	float invDiv = 0.0f;
	int2  size;

	LosType type = LOS_TYPE_LOS;
	LosAlgoType algoType = LOS_ALGO_RAYCAST;

	static std::atomic<size_t> cacheFails;
	static std::atomic<size_t> cacheHits;
	static std::atomic<size_t> cacheRefs;

	spring::unordered_map<int, std::vector<SLosInstance*> > instanceHashes;

	std::vector<CLosMap> losMaps;
	std::deque<SLosInstance> instances;
	std::vector<int> freeIDs;

private:
	struct DelayedInstance {
		SLosInstance* instance;
		int timeoutTime;
		float eye; // the height the instance looked from
	};

	std::deque<DelayedInstance> delayedDeleteQue;
	std::deque<DelayedInstance> delayedTerraQue;
	std::deque<SLosInstance*> losUpdate;
	std::deque<SLosInstance*> losCache;

	// For each square of the shades and layer, how many of the shades that cover it have it hidden.
	// Seen is what fewer of them than cover the square have hidden. Empty without solid cover.
	std::vector<SightShadowMap> shadowMaps;
	std::vector<SquareCounts> shadeCover; // how many cover each square, by ally-team
	// The same for the rims alone, of which only the instances can tell who covers what.
	std::vector<SightShadowMap> rimShadowMaps;
	std::vector<SquareCounts> shadeRim;
	// The two shadow maps in the one layer that is drawn, by cell. Empty if none is.
	struct Shown {
		SquareCounts hiding, rimHiding;
		void Init(size_t cells) { hiding.Init(cells); rimHiding.Init(cells); }
		bool operator==(const Shown& o) const = default;
		void Count(const SLosShade& shade, const std::vector<uint8_t>& layers, int amount);
	};
	std::vector<Shown> shown;
	std::vector<uint8_t> shownLayers;
	std::vector<std::vector<uint64_t>> shownStamps; // of the last change in each row, by ally-team
	// Close together in memory: who looks from where, by ally-team, while shades have rims.
	struct Viewer { int2 square; int radius; const SLosInstance* instance; };
	std::vector<std::vector<Viewer>> viewers;
	std::map<SLosShade::Key, SLosShade> shades;
	std::vector<SLosShade::Key> unused; // may have lost their last user
	// What one solid hides from one place, kept for whoever looks from about there again. What is
	// in here changes what it costs, never what anyone sees.
	struct Part {
		unsigned solid; // SightShade::Solid::serial
		int x, z, step, radius;
		float height;
		bool operator==(const Part& o) const = default;
	};
	struct PartHash { size_t operator()(const Part& part) const; };
	using Parts = std::unordered_map<Part, std::vector<SightShadow>, PartHash>;
	Parts parts, olderParts; // those asked for since the last time there were too many, and the rest
	size_t partShadows = 0; // in `parts`
	std::map<int, ShadeRows> shadeRows; // by radius, for this shadeStep
	int shadeStep = 0; // a square of the shades is this many times doubled
	int2 shadeSize;
	SightLayers layers;
	std::vector<bool> beside; // the squares on which solids stand
	unsigned solidVersion = 0;

	std::vector<SLosInstance*> losRemove;
	std::vector<SLosInstance*> losAdd;
	std::vector<SLosInstance*> losDeleted;
	std::vector<SLosInstance*> losRecalc;

	static constexpr int CACHE_SIZE = 4096;
};




/**
 * Handles line of sight (LOS) updates for all units and all ally-teams.
 *
 * Helper class to access the different types of LoS.
 */
class CLosHandler : public CEventClient
{
	CR_DECLARE_STRUCT(CLosHandler)
public:
	CLosHandler(): CEventClient("[CLosHandler]", 271993, true) {}

	static void InitStatic();
	static void KillStatic(bool reload);

	void Init();
	void Kill();

	/// The ally-team whose maps are drawn; render snapshots hold what is hidden from that one only.
	std::atomic<int> drawnFor = -1;

	// the Interface
	bool InLos(const CUnit* unit, int allyTeam) const;
	bool InLos(const CWorldObject* obj, int allyTeam) const {
		SimRenderBridge::CheckSimAccess();
		if (obj->alwaysVisible || globalLOS[allyTeam])
			return true;
		if (obj->useAirLos)
			return (InAirLos(obj->pos, allyTeam) || InAirLos(obj->pos + obj->speed, allyTeam));

		// test visibility at two positions, mostly for long beam-projectiles
		//   slow-moving objects will be visible no earlier or later than before on average
		//   fast-moving objects will be visible at most one SU before they otherwise would
		return (los.Shows(obj->pos, allyTeam) || los.Shows(obj->pos + obj->speed, allyTeam));
	}
	bool InLos(const float3 pos, int allyTeam) const {
		SimRenderBridge::CheckSimAccess();
		if (globalLOS[allyTeam])
			return true;
		return los.Shows(pos, allyTeam);
	}
	/// Whether it is within reach of sight, solid cover or not: scenery does not hide itself.
	bool InReach(const float3 pos, int allyTeam) const {
		SimRenderBridge::CheckSimAccess();
		return globalLOS[allyTeam] || los.InSight(pos, allyTeam);
	}


	bool InAirLos(const CUnit* unit, int allyTeam) const;
	/// Whether air sight covers a unit that solid cover hides from it. For the render snapshot.
	bool CoveredInAir(const CUnit* unit, int allyTeam) const {
		return unit->allyteam != allyTeam && airLos.InSight(unit->pos, allyTeam) && !InAirLos(unit, allyTeam);
	}
	bool InAirLos(const CWorldObject* obj, int allyTeam) const {
		SimRenderBridge::CheckSimAccess();
		if (obj->alwaysVisible || globalLOS[allyTeam])
			return true;

		return airLos.Shows(obj->pos, allyTeam);
	}
	bool InAirLos(const float3 pos, int allyTeam) const {
		SimRenderBridge::CheckSimAccess();
		if (globalLOS[allyTeam])
			return true;
		return airLos.Shows(pos, allyTeam);
	}


	bool InRadar(const float3 pos, int allyTeam) const;
	bool InRadar(const CUnit* unit, int allyTeam) const;


	// returns whether a square is being radar-jammed
	// (even when the square is not in radar-coverage)
	bool InJammer(const float3 pos, int allyTeam) const;
	bool InJammer(const CUnit* unit, int allyTeam) const;

	// returns whether a square is being sonar-jammed
	// (even when the square is not in sonar-coverage)
	bool InSonarJammer(const float3 pos, int allyTeam) const;
	bool InSonarJammer(const CUnit* unit, int allyTeam) const;


	bool InSeismicDistance(const CUnit* unit, int allyTeam) const {
		SimRenderBridge::CheckSimAccess();
		return seismic.InSight(unit->pos, allyTeam);
	}

public:
	// default operations for targeting-facilities
	void IncreaseAllyTeamRadarErrorSize(int allyTeam) { radarErrorSizes[allyTeam] *= baseRadarErrorMult; }
	void DecreaseAllyTeamRadarErrorSize(int allyTeam) { radarErrorSizes[allyTeam] /= baseRadarErrorMult; }

	// API functions
	void SetAllyTeamRadarErrorSize(int allyTeam, float size) { radarErrorSizes[allyTeam] = size; }
	float GetAllyTeamRadarErrorSize(int allyTeam) const { SimRenderBridge::CheckSimAccess(); return radarErrorSizes[allyTeam]; }

	void SetBaseRadarErrorSize(float size) { baseRadarErrorSize = size; }
	void SetBaseRadarErrorMult(float mult) { baseRadarErrorMult = mult; }
	float GetBaseRadarErrorSize() const { return baseRadarErrorSize; }
	float GetBaseRadarErrorMult() const { return baseRadarErrorMult; }

	void FlipGlobalLOS(const int allyTeamId) { SetGlobalLOS(allyTeamId, !globalLOS[allyTeamId]); }
	void SetGlobalLOS(const int allyTeamId, const bool newState);
	bool GetGlobalLOS(const int allyTeamId) const { SimRenderBridge::CheckSimAccess(); return globalLOS[allyTeamId]; }

public:
	// CEventClient interface
	bool WantsEvent(const std::string& eventName) override {
		return (eventName == "UnitDestroyed") || (eventName == "UnitReverseBuilt") || (eventName == "UnitTaken") || (eventName == "UnitLoaded");
	}
	bool GetFullRead() const override { return true; }
	int  GetReadAllyTeam() const override { return AllAccessTeam; }

	void UnitDestroyed(const CUnit* unit, const CUnit* attacker, int weaponDefID) override;
	void UnitTaken(const CUnit* unit, int oldTeam, int newTeam) override;
	void UnitLoaded(const CUnit* unit, const CUnit* transport) override;
	void UnitReverseBuilt(const CUnit* unit) override;

public:
	void Update() override;
	void UpdateHeightMapSynced(SRectangle rect);

public:
	ILosType los;
	ILosType airLos;
	ILosType radar;
	ILosType sonar;
	ILosType seismic;
	ILosType jammer;
	ILosType sonarJammer;
private:
	/**
	* @brief global line-of-sight
	*
	* Whether everything on the map is visible at all times to a given ALLYteam
	* There can never be more allyteams than teams, hence the size is MAX_TEAMS
	*/

	std::array<bool, MAX_TEAMS> globalLOS;
private:
	bool OpticalSight(const CUnit* unit, int allyTeam, const ILosType& sight, bool testNext) const;
	bool InAirSight(const CUnit* unit, int allyTeam) const;
	/// The same by a line from every observer. For maps without shades, and to check the shades.
	bool SightByLines(const CUnit* unit, int allyTeam, const ILosType& sight, bool testNext) const;
	bool airLosInUse = false; // some unit has been judged by airLos in this match
	// Only enabled by the synced test option. Counts cannot affect visibility.
	struct Audit {
		unsigned queries = 0, air = 0;
		unsigned lost = 0, extra = 0; // ships the sight map hides or shows against the lines
	};
	mutable Audit audit;
	bool auditCover = false;
	bool logMemory = false; // once a second

	static constexpr float defBaseRadarErrorSize = 96.0f;
	static constexpr float defBaseRadarErrorMult =  2.0f;

	float baseRadarErrorSize = 0.0f;
	float baseRadarErrorMult = 0.0f;

	std::vector<float> radarErrorSizes;
	std::array<ILosType*, 7> losTypes;
};


extern CLosHandler* losHandler;

#endif /* LOS_HANDLER_H */
