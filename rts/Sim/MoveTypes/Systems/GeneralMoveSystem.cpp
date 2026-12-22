/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// #undef NDEBUG

#include "GeneralMoveSystem.h"

#include "Sim/Ecs/Registry.h"
#include "Sim/MoveTypes/Components/MoveTypesComponents.h"
#include "Sim/MoveTypes/MoveMath/MoveMath.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"

#include "System/EventHandler.h"
#include "System/TimeProfiler.h"
#include "System/Threading/ThreadPool.h"
#include "Sim/Units/UnitDef.h"
#ifdef RECOIL_DENSE_UNIT_STATE
#include "Sim/Units/DenseUnitState.h"
#endif

#include "System/Misc/TracyDefs.h"

using namespace MoveTypes;

void GeneralMoveSystem::Init() {
    RECOIL_DETAILED_TRACY_ZONE;
    CMoveMath::InitRangeIsBlockedHashes();
    Sim::systemUtils.OnPostLoad().connect<&CMoveMath::InitRangeIsBlockedHashes>();
}

namespace {
// The units a few ahead of the one updating: its unit table entry, then its object's first
// lines (and its dense record), then its move type
constexpr std::ptrdiff_t ENTRY_AHEAD = 12, UNIT_AHEAD = 6, MOVE_TYPE_AHEAD = 3;

template<typename It>
void Prefetch(It at, std::ptrdiff_t left)
{
    if (left > ENTRY_AHEAD)
        unitHandler.PrefetchUnit(static_cast<unsigned int>(at[ENTRY_AHEAD].value));
    if (left > UNIT_AHEAD) {
        const CUnit* unit = unitHandler.GetUnit(at[UNIT_AHEAD].value);
        const auto* object = reinterpret_cast<const char*>(unit);
        __builtin_prefetch(object);
        __builtin_prefetch(object + 64);
        __builtin_prefetch(&unit->moveType);
#ifdef RECOIL_DENSE_UNIT_STATE
        const auto* record = reinterpret_cast<const char*>(&recoil::dense::unitRecords[recoil::dense::SlotOf(unit)]);
        __builtin_prefetch(record);
        __builtin_prefetch(record + 64);
#endif
    }
    if (left > MOVE_TYPE_AHEAD) {
        const auto* moveType = reinterpret_cast<const char*>(unitHandler.GetUnit(at[MOVE_TYPE_AHEAD].value)->moveType);
        __builtin_prefetch(moveType);
        __builtin_prefetch(moveType + 64);
        __builtin_prefetch(moveType + 128);
    }
}
}

void GeneralMoveSystem::Update() {
    RECOIL_DETAILED_TRACY_ZONE;
    auto& storage = Sim::registry.storage<GeneralMoveType>();
	{
        SCOPED_TIMER("Sim::Unit::MoveType::5::Update");
        // the view's walk (entt's view::each over this storage: removing the current unit's
        // component is safe), fetching the units a few ahead
        const auto len = static_cast<std::ptrdiff_t>(storage.size());
        for (auto last = storage.end(), first = last - len; first != last; ++first) {
            Prefetch(first, last - first);
            CUnit* unit = unitHandler.GetUnit(first->value);
            AMoveType* moveType = unit->moveType;

            #ifndef NDEBUG
            unit->SanityCheck();
            #endif

            if (moveType->Update())
                eventHandler.UnitMoved(unit);

            // this unit is not coming back, kill it now without any death
            // sequence (s.t. deathScriptFinished becomes true immediately)
            if (!unit->pos.IsInBounds() && (unit->speed.w > MAX_UNIT_SPEED))
                unit->ForcedKillUnit(nullptr, false, true, -CSolidObject::DAMAGE_KILLED_OOB);

            #ifndef NDEBUG
            unit->SanityCheck();
            #endif
        }
	}
}

void GeneralMoveSystem::Shutdown() {
    Sim::systemUtils.OnPostLoad().disconnect<&CMoveMath::InitRangeIsBlockedHashes>();
}
