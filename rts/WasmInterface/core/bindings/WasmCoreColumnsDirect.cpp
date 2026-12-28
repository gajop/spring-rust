/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Direct unit access for the spring:columns bindings in a synced module: each
// entry reads (or writes) the unit itself, looked up once, with the per-unit
// imports' synced semantics, rather than running their native call (lookup,
// visibility, per-call checks and result structs) per property.

#include "WasmCoreColumns.h"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <utility>
#include <vector>

#include "Game/GameHelper.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "NativeInterface/api/RulesParamsBulk.h"
#include "Rendering/GlobalRendering.h"
#include "Sim/Features/Feature.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/MoveTypes/ScriptMoveType.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Units/CommandAI/CommandAI.h"
#include "Sim/Units/Scripts/UnitScript.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitChangeLog.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/Weapon.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#ifdef RECOIL_DENSE_UNIT_STATE
#include <algorithm>
#include <array>
#include <type_traits>
#include <cstring>
#include "Sim/Units/DenseUnitState.h"
#include "System/SpringHash.h"
#include "System/Sync/SyncChecker.h"
#include "System/Threading/ThreadPool.h"
#endif

namespace recoil::wasm::core::columns {
namespace {

constexpr std::uint8_t InternalOrderOption = 1u << 3;

bool Active()
{
	return !WasmUiVisibility::Active() && SimRenderBridge::RenderSnapshotPtr() == nullptr;
}

const void* Find(std::int32_t unitID)
{
	// a negative ID wraps past MaxUnits: no unit
	return unitHandler.GetUnit(static_cast<unsigned int>(unitID));
}

int Read(const void* object, UnitColumn property, std::int32_t arg, const Planes& out, std::uint32_t i)
{
	const auto* unit = static_cast<const CUnit*>(object);
	if (property == UnitColumn::Alive) {
		out.I32(0, i, (unit != nullptr && !unit->isDead) ? 1 : 0);
		return 1;
	}
	if (unit == nullptr)
		return 0;
	const auto vector = [&](std::uint32_t first, const float3& v) {
		out.F32(first + 0, i, v.x);
		out.F32(first + 1, i, v.y);
		out.F32(first + 2, i, v.z);
	};
	switch (property) {
		case UnitColumn::Position: vector(0, unit->pos); return 1;
		case UnitColumn::MidPosition: vector(0, unit->midPos); return 1;
		case UnitColumn::AimPosition: vector(0, unit->aimPos); return 1;
		case UnitColumn::Velocity: vector(0, unit->speed); return 1;
		case UnitColumn::Vectors:
			vector(0, unit->frontdir);
			vector(3, unit->updir);
			vector(6, unit->rightdir);
			return 1;
		case UnitColumn::AllyTeam: out.I32(0, i, unit->allyteam); return 1;
		case UnitColumn::Team: out.I32(0, i, unit->team); return 1;
		case UnitColumn::DefId:
			if (unit->unitDef == nullptr) return 0;
			out.I32(0, i, unit->unitDef->id);
			return 1;
		case UnitColumn::Cloaked: out.I32(0, i, unit->IsCloaked() ? 1 : 0); return 1;
		case UnitColumn::Health:
			out.F32(0, i, unit->health);
			out.F32(1, i, unit->maxHealth);
			return 1;
		case UnitColumn::Radius: out.F32(0, i, unit->radius); return 1;
		case UnitColumn::Stunned: out.I32(0, i, unit->IsStunned() ? 1 : 0); return 1;
		case UnitColumn::PieceMatrix: {
			const LocalModel& model = unit->localModel;
			if (arg <= 0 || !model.HasPiece(arg - 1))
				return 0;
			const CMatrix44f& matrix = model.GetPiece(arg - 1)->GetModelSpaceMatrix();
			for (std::uint32_t c = 0; c < 16; ++c)
				out.F32(c, i, matrix.m[c]);
			return 1;
		}
		case UnitColumn::WeaponReloadFrame:
		case UnitColumn::WeaponReloadTime: {
			// as get-unit-weapon-state
			if (arg < 1 || static_cast<std::size_t>(arg) > unit->weapons.size())
				return 0;
			const CWeapon* weapon = unit->weapons[arg - 1];
			if (weapon == nullptr || weapon->weaponDef == nullptr)
				return 0;
			if (property == UnitColumn::WeaponReloadFrame) {
				const float reloadFrame = weapon->reloadStatus;
				out.F32(0, i, reloadFrame);
			} else {
				out.F32(0, i, weapon->reloadTime * INV_GAME_SPEED);
			}
			return 1;
		}
		case UnitColumn::WeaponTarget: {
			if (arg < 1 || static_cast<std::size_t>(arg) > unit->weapons.size())
				return 0;
			const CWeapon* weapon = unit->weapons[arg - 1];
			if (weapon == nullptr)
				return 0;
			const SWeaponTarget& target = weapon->GetCurrentTarget();
			std::int32_t type = 0;
			std::int32_t id = -1;
			bool place = true;
			switch (target.type) {
				case Target_Unit: type = 1; id = target.unit != nullptr ? target.unit->id : -1; break;
				case Target_Pos: type = 2; break;
				case Target_Intercept: type = 3; id = target.intercept != nullptr ? target.intercept->id : -1; break;
				default: place = false; break;
			}
			out.I32(0, i, type);
			out.I32(1, i, id);
			if (place)
				vector(2, weapon->GetCurrentTargetPos());
			return 1;
		}
		case UnitColumn::FireState:
			if (unit->unitDef == nullptr) return 0;
			out.I32(0, i, unit->fireState);
			return 1;
		case UnitColumn::MoveState:
			if (unit->unitDef == nullptr) return 0;
			out.I32(0, i, unit->moveState);
			return 1;
		case UnitColumn::Mass: out.F32(0, i, unit->mass); return 1;
		case UnitColumn::CurrentCommand: {
			if (unit->commandAI == nullptr) return 0;
			// const: a non-const access counts as a change (CUnitChangeLog::Commands)
			const CCommandQueue& queue = std::as_const(*unit->commandAI).commandQue;
			const std::size_t look = std::min<std::size_t>(queue.size(), arg > 0 ? static_cast<std::size_t>(arg) : 1u);
			for (std::size_t c = 0; c < look; ++c) {
				const Command& command = queue[c];
				if (arg > 0 && (command.GetOpts() & InternalOrderOption) != 0)
					continue;
				out.I32(0, i, 1);
				out.I32(1, i, command.GetID(false));
				out.I32(2, i, static_cast<std::int32_t>(command.GetOpts()));
				out.I32(3, i, static_cast<std::int32_t>(command.GetTag()));
				const std::uint32_t params = command.GetNumParams();
				out.I32(4, i, static_cast<std::int32_t>(params));
				for (std::uint32_t p = 0, n = std::min<std::uint32_t>(params, 3u); p < n; ++p)
					out.F32(5u + p, i, command.GetParam(p));
				break;
			}
			return 1;
		}
		case UnitColumn::CommandQueue: {
			if (unit->commandAI == nullptr) return 0;
			const CCommandQueue& queue = std::as_const(*unit->commandAI).commandQue;
			const std::uint32_t count = std::min<std::uint32_t>(static_cast<std::uint32_t>(queue.size()), QueueEntries(arg));
			out.I32(0, i, static_cast<std::int32_t>(count));
			for (std::uint32_t c = 0; c < count; ++c) {
				const Command& command = queue[c];
				const std::uint32_t first = 1 + c * QUEUE_ENTRY_VALUES;
				const std::uint32_t params = command.GetNumParams();
				out.I32(first + 0, i, command.GetID(false));
				out.I32(first + 1, i, static_cast<std::int32_t>(command.GetOpts()));
				out.I32(first + 2, i, static_cast<std::int32_t>(command.GetTag()));
				out.I32(first + 3, i, static_cast<std::int32_t>(params));
				for (std::uint32_t p = 0, n = std::min(params, QUEUE_ENTRY_PARAMS); p < n; ++p)
					out.F32(first + 4 + p, i, command.GetParam(p));
			}
			return 1;
		}
		default:
			// in-los, in-radar: the per-unit import's own test
			return -1;
	}
}


int Write(void* object, UnitColumn property, std::int32_t arg, const Planes& in, std::uint32_t i)
{
	auto* unit = static_cast<CUnit*>(object);
	switch (property) {
		// SetUnitWeaponState's checks and its "aimReady", "reloadFrame" and "reloadTime" keys
		case UnitColumn::WeaponAimReady:
		case UnitColumn::WeaponReloadFrame:
		case UnitColumn::WeaponReloadTime: {
			if (unit == nullptr || arg < 1 || static_cast<std::size_t>(arg) > unit->weapons.size())
				return 0;
			CWeapon* weapon = unit->weapons[arg - 1];
			if (property == UnitColumn::WeaponAimReady) {
				const float value = in.GetI32(0, i) != 0 ? 1.0f : 0.0f;
				weapon->SetAngleGood(value != 0.0f);
			} else if (property == UnitColumn::WeaponReloadFrame) {
				// a refused value leaves the frame as it was (the setter then neither stores
				// nor marks): the range test is the conversion's clamp, no branch of its own
				int frame = weapon->reloadStatus;
				const bool ok = CWeapon::ReloadFrameFrom(in.GetF32(0, i), frame);
				weapon->SetReloadStatus(frame);
				return ok ? 1 : 0;
			} else {
				int frames = weapon->reloadTime;
				const bool ok = CWeapon::ReloadTimeFrom(in.GetF32(0, i), frames);
				weapon->reloadTime = frames;
				return ok ? 1 : 0;
			}
			return 1;
		}
		default:
			return -1;
	}
}

const float* RulesParamF32(const void* object, const std::string& key)
{
	const auto* unit = static_cast<const CUnit*>(object);
	if (unit == nullptr || unit->modParams.empty())
		return nullptr;
	const auto it = unit->modParams.find(key);
	return it == unit->modParams.end() ? nullptr : std::get_if<float>(&it->second.value);
}

bool SameBits(float a, float b) { return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b); }

// fly-units' heading test: a unit-length axis as set-unit-direction tests it after normalising
// (written so that NaN, which that test lets through, is refused). UnitLength's two compares:
// math::fabsf is streflop's out-of-line __fabsf, a call per axis per entry.
bool UnitAxis(const float3& axis) { return UnitLength(axis.x, axis.y, axis.z); }
// (short-circuit: a changed velocity, the common case in flight, stops at its first differing
// component. GCC, round 16: changed path 17 instructions to the bitwise form's 36 (dense, the
// store included) and 2 to 20 (OFF); a kept velocity takes 6 more than bitwise, dense)
bool SameBits(const float3& a, const float3& b) { return SameBits(a.x, b.x) && SameBits(a.y, b.y) && SameBits(a.z, b.z); }

// The cache lines a fly-units or read-units entry touches, `ahead` entries before it: the first
// pass the unit, the second (its lines now near) its move type.
void Prefetch(std::int32_t unitID, int stage)
{
	const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(unitID));
	if (unit == nullptr)
		return;
	if (stage == 0) {
#ifdef RECOIL_DENSE_UNIT_STATE
		// the slot's record (two lines), from the unit's address: naming the fields would load
		// their references (the mirrored readers read the records only)
		const auto* record = reinterpret_cast<const char*>(&recoil::dense::unitRecords[recoil::dense::SlotOf(unit)]);
		__builtin_prefetch(record);
		__builtin_prefetch(record + sizeof(recoil::dense::UnitRecord) - 1);
#else
		__builtin_prefetch(&unit->pos);
		__builtin_prefetch(&unit->speed);
		__builtin_prefetch(&unit->frontdir);
		__builtin_prefetch(&unit->rightdir);
		__builtin_prefetch(&unit->updir);
		__builtin_prefetch(&unit->midPos);
		__builtin_prefetch(&unit->aimPos);
		__builtin_prefetch(&unit->heading);
		__builtin_prefetch(&unit->isDead);
#endif
		__builtin_prefetch(&unit->moveType);
		__builtin_prefetch(&unit->allyteam);
		__builtin_prefetch(&unit->fireState);
		__builtin_prefetch(&unit->commandAI);
	} else if (unit->moveType != nullptr) {
		__builtin_prefetch(unit->moveType);
		// (only a script move type has the velocity: no address of it in another kind)
		if (unit->UsingScriptMoveType())
			__builtin_prefetch(&static_cast<const CScriptMoveType*>(unit->moveType)->velVec);
	}
}

void PrefetchEntry(UnitColumn property, std::int32_t unitID, std::int32_t arg, int stage)
{
	if (stage == 0) {
		unitHandler.PrefetchUnit(static_cast<unsigned int>(unitID));
		return;
	}
	const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(unitID));
	if (unit == nullptr)
		return;
	switch (property) {
		case UnitColumn::WeaponAimReady:
		case UnitColumn::WeaponReloadFrame:
		case UnitColumn::WeaponReloadTime: {
			if (stage == 1) {
				__builtin_prefetch(&unit->weapons);
			} else if (arg < 1 || static_cast<std::size_t>(arg) > unit->weapons.size()) {
				return;
			} else if (stage == 2) {
				__builtin_prefetch(&unit->weapons[arg - 1]);
			} else {
				const CWeapon* weapon = unit->weapons[arg - 1];
				__builtin_prefetch(&weapon->weaponDef);
				__builtin_prefetch(property == UnitColumn::WeaponAimReady ? static_cast<const void*>(&weapon->angleGood)
					: property == UnitColumn::WeaponReloadFrame ? static_cast<const void*>(&weapon->reloadStatus)
					: static_cast<const void*>(&weapon->reloadTime));
			}
			return;
		}
		case UnitColumn::PieceMatrix: {
			const LocalModel& model = unit->localModel;
			if (stage == 1)
				__builtin_prefetch(&model);
			else if (stage == 2 && arg > 0 && model.HasPiece(static_cast<unsigned int>(arg - 1)))
				model.GetPiece(static_cast<unsigned int>(arg - 1))->PrefetchModelSpaceMatrix();
			return;
		}
		default:
			break;
	}
	if (stage != 1)
		return;
	switch (property) {
		case UnitColumn::Cloaked: __builtin_prefetch(&unit->isCloaked); return;
		case UnitColumn::InLos:
		case UnitColumn::InRadar:
			__builtin_prefetch(&unit->losStatus[std::clamp(arg, 0, static_cast<std::int32_t>(unit->losStatus.size()) - 1)]);
			return;
		case UnitColumn::AllyTeam: __builtin_prefetch(&unit->allyteam); return;
		case UnitColumn::Team: __builtin_prefetch(&unit->team); return;
		case UnitColumn::DefId: __builtin_prefetch(&unit->unitDef); return;
		case UnitColumn::Health: __builtin_prefetch(&unit->health); return;
		case UnitColumn::Radius: __builtin_prefetch(&unit->radius); return;
		case UnitColumn::FireState: __builtin_prefetch(&unit->fireState); return;
		case UnitColumn::MoveState: __builtin_prefetch(&unit->moveState); return;
		case UnitColumn::CurrentCommand:
		case UnitColumn::CommandQueue: __builtin_prefetch(&unit->commandAI); return;
		default:
#ifdef RECOIL_DENSE_UNIT_STATE
			// the record: a unit's position, axes and points (naming them would load the references)
			__builtin_prefetch(&recoil::dense::unitRecords[recoil::dense::SlotOf(unit)]);
			__builtin_prefetch(reinterpret_cast<const char*>(&recoil::dense::unitRecords[recoil::dense::SlotOf(unit)]) + 64);
#else
			__builtin_prefetch(&unit->pos);
#endif
			return;
	}
}

void PrefetchScript(std::int32_t unitID, int stage)
{
	if (stage == 0) {
		unitHandler.PrefetchUnit(static_cast<unsigned int>(unitID));
		return;
	}
	const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(unitID));
	if (unit == nullptr)
		return;
	if (stage == 1) {
		__builtin_prefetch(&unit->script);
	} else if (const CUnitScript* script = unit->script; stage == 2 && script != nullptr) {
		// its class (the virtual IsCusScript), instance and animations
		__builtin_prefetch(script);
		__builtin_prefetch(&script->GetLiveAnims());
	}
}

// set-unit-direction and move-ctrl set-velocity for one unit, as fly-units does them.
std::uint8_t Fly(std::int32_t unitID, const float* heading, const float* velocity, bool& all)
{
	CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(unitID));
	if (unit == nullptr) {
		all = false;
		return 0;
	}
	std::uint8_t flags = 0;
	if (heading != nullptr) {
		const float3 front(heading[0], heading[1], heading[2]);
		const float3 right(heading[3], heading[4], heading[5]);
		// the caller normalised them (set-unit-direction normalises first, then refuses these)
		// (ForcedSpin's work is all needed even for the axes the unit has: the middle and
		// aim points it re-derives drift from them as the unit moves)
		// (parallel axes: refused by the setter, nothing written)
		if ((UnitAxis(front) & UnitAxis(right)) && unit->ForcedSpinIfUsable(front, right)) {
			flags |= FLY_HEADING;
		} else {
			all = false;
		}
	}
	if (velocity != nullptr) {
		auto* moveType = unit->UsingScriptMoveType()
			? static_cast<CScriptMoveType*>(unit->moveType)
			: dynamic_cast<CScriptMoveType*>(unit->moveType);
		const float3 v(velocity[0], velocity[1], velocity[2]);
		// one squared length: the finiteness test (FiniteVelocity), the speed compared and the
		// speed stored (float3::Length is math::sqrt(SqLength()): the same bits)
		const float sq = v.SqLength();
		if (moveType != nullptr && Finite(sq)) {
			const float4& speed = unit->speed;
			const float length = math::sqrt(sq);
			if (SameBits(moveType->velVec, v) && SameBits(float3(speed.x, speed.y, speed.z), v) &&
				SameBits(speed.w, length)) {
				// SetVelocity would store these same values
				flags |= FLY_VELOCITY_KEPT;
			} else {
				moveType->SetVelocity(v, length);
				flags |= FLY_VELOCITY;
			}
		} else {
			all = false;
		}
	}
	return flags;
}

std::uint32_t NearestEnemies(const std::int32_t* ids, const float* ranges, std::uint32_t count, std::int32_t* out)
{
	static std::vector<const CUnit*> units;
	static std::vector<float> radii;
	static std::vector<std::uint32_t> at;
	static std::vector<CUnit*> closest;
	units.clear();
	radii.clear();
	at.clear();
	for (std::uint32_t i = 0; i < count; ++i) {
		out[i] = -1;
		if (const auto* unit = static_cast<const CUnit*>(Find(ids[i]))) {
			units.push_back(unit);
			radii.push_back(ranges[i]);
			at.push_back(i);
		}
	}
	closest.resize(units.size());
	CGameHelper::GetClosestEnemyUnits(units.data(), radii.data(), units.size(), closest.data());
	// SPRING_NEAREST_CHECK=1: every answer against the single query's (which draws query
	// generations, so this changes nothing the simulation sees)
	if (static const bool check = std::getenv("SPRING_NEAREST_CHECK") != nullptr; check) {
		static std::uint64_t asked = 0, differ = 0;
		for (std::size_t k = 0; k < units.size(); ++k) {
			const CUnit* single = CGameHelper::GetClosestEnemyUnit(units[k], units[k]->pos, radii[k], units[k]->allyteam);
			++asked;
			if (single != closest[k]) {
				++differ;
				LOG_L(L_WARNING, "[nearest-check] differ unit=%d range=%f bulk=%d single=%d", units[k]->id, radii[k],
					closest[k] != nullptr ? closest[k]->id : -1, single != nullptr ? single->id : -1);
			}
		}
		static int logged = -1;
		if (gs->frameNum / 300 != logged) {
			logged = gs->frameNum / 300;
			LOG("[nearest-check] frame=%d asked=%llu differ=%llu", gs->frameNum,
				static_cast<unsigned long long>(asked), static_cast<unsigned long long>(differ));
		}
	}
	std::uint32_t found = 0;
	for (std::size_t k = 0; k < closest.size(); ++k) {
		if (closest[k] != nullptr) {
			out[at[k]] = closest[k]->id;
			++found;
		}
	}
	return found;
}

// (WasmCoreColumnsCore.cpp's UnitsChanged calls it for synced callers only)
int Changed(std::uint64_t cursor, std::uint32_t mask, std::int32_t* units, std::uint32_t* kinds,
	std::uint32_t capacity, std::uint32_t& count, std::uint64_t& next)
{
	switch (unitChangeLog.Collect(cursor, mask, units, kinds, capacity, count, next)) {
		case CUnitChangeLog::Read::Ok: return 0;
		case CUnitChangeLog::Read::Lost: return 1;
		case CUnitChangeLog::Read::Overflow: return 2;
	}
	return 1;
}

#ifdef RECOIL_DENSE_UNIT_STATE
// A bulk call's units in slot order: each entry's slot marked in a bitmap with the entry,
// then visited in ascending slot order, which walks the records forwards whatever order the
// entries name them in (the walks read and write the records only, never the unit objects).
struct SlotWalk {
	std::uint64_t marked[(MAX_UNITS + 63) / 64] = {};
	std::uint32_t entry[MAX_UNITS];
	std::size_t lo = std::size(marked), hi = 0; // the words marked lie in [lo, hi)
	std::vector<std::uint32_t> order;           // the slots marked, ascending (Take)

	// false: the slot is marked already (the same unit twice)
	bool Add(std::size_t slot, std::uint32_t i)
	{
		const std::size_t word = slot >> 6;
		const std::uint64_t bit = std::uint64_t(1) << (slot & 63);
		if ((marked[word] & bit) != 0)
			return false;
		marked[word] |= bit;
		entry[slot] = i;
		lo = std::min(lo, word);
		hi = std::max(hi, word + 1);
		return true;
	}
	// the marked slots into `order`, ascending; clears the marks
	void Take()
	{
		order.clear();
		for (std::size_t word = lo; word < hi; ++word) {
			for (std::uint64_t bits = std::exchange(marked[word], 0); bits != 0; bits &= bits - 1)
				order.push_back(static_cast<std::uint32_t>(word * 64 + std::countr_zero(bits)));
		}
		lo = std::size(marked);
		hi = 0;
	}
};
SlotWalk slotWalk;

// The record the slot walk will touch SLOT_AHEAD slots on (its two cache lines)
constexpr std::size_t SLOT_AHEAD = 8;
// The unit table entry an entry's lookup reads, this many entries on
constexpr std::uint32_t LOOKUP_AHEAD = 16;
void PrefetchSlot(std::size_t slot)
{
	static_assert(sizeof(recoil::dense::UnitRecord) == 128 && alignof(recoil::dense::UnitRecord) == 64);
	const auto* record = reinterpret_cast<const char*>(&recoil::dense::unitRecords[slot]);
	__builtin_prefetch(record);
	__builtin_prefetch(record + 64);
}

constexpr std::uint8_t FLY_REFUSED = 0x80; // an entry's part given was refused

#if !defined(SYNCDEBUG) && !defined(TRACE_SYNC)
// fly-units' velocity for one entry: Fly's, on the slot's record. The record says whether the
// unit has a script move type and holds its velocity; CScriptMoveType::SetVelocity stores the
// velocity, then the unit's SetVelocityAndSpeed (CWorldObject's: speed.xyz, then speed.w).
static_assert(std::is_same_v<decltype(&CUnit::SetVelocityAndSpeed), void (CWorldObject::*)(const float3&)>,
	"fly-units does CWorldObject::SetVelocityAndSpeed's stores: a unit class overriding it changes them");
static_assert(std::is_same_v<decltype(&CUnit::SetVelocity), void (CWorldObject::*)(const float3&)>,
	"fly-units does CWorldObject::SetVelocity's store: a unit class overriding it changes it");
std::uint8_t FlyVelocity(std::size_t slot, const float3& v)
{
	auto& record = recoil::dense::unitRecords[slot];
	// one squared length for the finiteness test (FiniteVelocity's) and the speed
	// (float3::Length is math::sqrt(SqLength()): the same bits)
	const float sq = v.SqLength();
	if (record.scriptMove == 0 || !Finite(sq))
		return FLY_REFUSED;
	const float length = math::sqrt(sq);
	float3& velVec = record.scriptVelocity.value;
	float4& speed = record.speed.value;
	if (SameBits(velVec, v) && SameBits(float3(speed.x, speed.y, speed.z), v) && SameBits(speed.w, length))
		return FLY_VELOCITY_KEPT;
	velVec = v;
	speed = velVec;
	speed.w = length;
	return FLY_VELOCITY;
}

// The marked units of a fly-units call, in slot order: the velocities, then the headings in
// lanes of SpinLanes::N (CSolidObject::ForcedSpin's values, recoil::dense::Spin), stored in
// the records and synced one hash per nonempty lane pass of records, in slot order. The passes touch
// disjoint records and entries, so they run on the worker threads; each keeps its own lanes
// and hash, and the hashes go to the sync checker afterwards in pass order, the same values
// in the same order whatever the threads did.
struct FlyValues {
	std::int32_t id;
	float axes[9];
	std::int32_t heading;
	float points[6];
};
struct FlyPass {
	recoil::dense::SpinLanes lanes;
	std::uint32_t slot[recoil::dense::SpinLanes::N];
	FlyValues written[recoil::dense::SpinLanes::N];
	std::uint32_t used;
	std::uint32_t hash;
};

void FlyPassRun(FlyPass& pass, const std::uint32_t* order, std::size_t first, std::size_t n, std::size_t total,
	const std::uint8_t* ids, const Planes& heading, bool headings, const Planes& velocity, bool velocities,
	std::uint8_t* status)
{
	using recoil::dense::SpinLanes;
	auto& lanes = pass.lanes;
	std::size_t used = 0;
	for (std::size_t k = first; k < first + n; ++k) {
		if (k + SLOT_AHEAD < total)
			PrefetchSlot(order[k + SLOT_AHEAD]);
		const std::uint32_t slot = order[k];
		const std::uint32_t e = slotWalk.entry[slot];
		if (velocities)
			status[e] |= FlyVelocity(slot, float3(velocity.GetF32(0, e), velocity.GetF32(1, e), velocity.GetF32(2, e)));
		if (!headings)
			continue;
		const float3 front(heading.GetF32(0, e), heading.GetF32(1, e), heading.GetF32(2, e));
		const float3 right(heading.GetF32(3, e), heading.GetF32(4, e), heading.GetF32(5, e));
		// the caller normalised them (set-unit-direction normalises first, then refuses these);
		// a refused entry's lane is filled and not kept (`used` does not move): no branch
		const bool axes = UnitAxis(front) & UnitAxis(right);
		status[e] |= axes ? 0 : FLY_REFUSED;
		const auto& record = recoil::dense::unitRecords[slot];
		const float3 pos = record.pos.value;
		const float3 relMid = record.relMid.value;
		const float3 relAim = record.relAim.value;
		for (int c = 0; c < 3; ++c) {
			lanes.front[c][used] = front[c];
			lanes.right[c][used] = right[c];
			lanes.pos[c][used] = pos[c];
			lanes.relMid[c][used] = relMid[c];
			lanes.relAim[c][used] = relAim[c];
		}
		pass.slot[used] = slot;
		used += axes ? 1 : 0;
	}
	recoil::dense::Spin(lanes, used);
	// parallel axes have no up axis (Spin's own up length, as CSolidObject::ForcedSpinIfUsable
	// tests it): one test a pass; only where a lane had them, the pass again without those lanes
	std::uint8_t usable = 1;
	for (std::size_t j = 0; j < used; ++j)
		usable &= lanes.usable[j];
	if (usable == 0) [[unlikely]] {
		std::size_t kept = 0;
		for (std::size_t j = 0; j < used; ++j) {
			if (lanes.usable[j] == 0) {
				status[slotWalk.entry[pass.slot[j]]] |= FLY_REFUSED;
				continue;
			}
			for (int c = 0; c < 3; ++c) {
				lanes.front[c][kept] = lanes.front[c][j];
				lanes.right[c][kept] = lanes.right[c][j];
				lanes.pos[c][kept] = lanes.pos[c][j];
				lanes.relMid[c][kept] = lanes.relMid[c][j];
				lanes.relAim[c][kept] = lanes.relAim[c][j];
			}
			pass.slot[kept++] = pass.slot[j];
		}
		used = kept;
		recoil::dense::Spin(lanes, used);
	}
	for (std::size_t j = 0; j < used; ++j) {
		const std::uint32_t slot = pass.slot[j];
		const std::uint32_t e = slotWalk.entry[slot];
		auto& record = recoil::dense::unitRecords[slot];
		FlyValues& values = pass.written[j];
		std::memcpy(&values.id, ids + std::size_t(e) * 4, sizeof(values.id));
		for (int c = 0; c < 3; ++c) {
			values.axes[0 + c] = lanes.front[c][j];
			values.axes[3 + c] = lanes.right[c][j];
			values.axes[6 + c] = lanes.up[c][j];
			values.points[0 + c] = lanes.mid[c][j];
			values.points[3 + c] = lanes.aim[c][j];
		}
		values.heading = lanes.heading[j];
		const short h = static_cast<short>(lanes.heading[j]);
		static_assert(sizeof(SyncedFloat3) == sizeof(float3) && sizeof(SyncedSshort) == sizeof(short));
		std::memcpy(static_cast<void*>(&record.front.value), values.axes + 0, sizeof(float3));
		std::memcpy(static_cast<void*>(&record.right.value), values.axes + 3, sizeof(float3));
		std::memcpy(static_cast<void*>(&record.up.value), values.axes + 6, sizeof(float3));
		std::memcpy(static_cast<void*>(&record.heading.value), &h, sizeof(short));
		std::memcpy(static_cast<void*>(&record.mid.value), values.points + 0, sizeof(float3));
		std::memcpy(static_cast<void*>(&record.aim.value), values.points + 3, sizeof(float3));
		status[e] |= FLY_HEADING;
	}
	pass.used = static_cast<std::uint32_t>(used);
	// one value per nonempty lane pass (none for a pass that headed no unit), its records in
	// slot order: each unit and the 16 values ForcedSpin syncs
	static_assert(sizeof(FlyValues) == 68, "no padding in the hashed bytes");
	// (the void* overload by name: LiteHash(written, n) would hash the pointer, a
	// `const T&` with T the pointer type)
#ifdef SYNCCHECK
	pass.hash = (used != 0) ? spring::LiteHash(static_cast<const void*>(pass.written),
		static_cast<std::uint32_t>(used * sizeof(FlyValues))) : 0;
#endif
}

// Lane passes of a fly-units call one worker takes at a time; fewer than two such chunks run
// on the calling thread
constexpr int FLY_PASSES_PER_TASK = 4;

void FlySlots(const std::uint8_t* ids, const Planes& heading, bool headings, const Planes& velocity,
	bool velocities, std::uint8_t* status)
{
	using recoil::dense::SpinLanes;
	static std::vector<FlyPass> passes;
	slotWalk.Take();
	const std::vector<std::uint32_t>& order = slotWalk.order;
	const std::size_t count = (order.size() + SpinLanes::N - 1) / SpinLanes::N;
	if (passes.size() < count)
		passes.resize(count);
	const auto run = [&](int p) {
		const std::size_t first = std::size_t(p) * SpinLanes::N;
		FlyPassRun(passes[p], order.data(), first, std::min(SpinLanes::N, order.size() - first), order.size(), ids,
			heading, headings, velocity, velocities, status);
	};
	if (count >= std::size_t(2 * FLY_PASSES_PER_TASK)) {
		for_mt_chunk(0, static_cast<int>(count), run, FLY_PASSES_PER_TASK);
	} else {
		for (std::size_t p = 0; p < count; ++p)
			run(static_cast<int>(p));
	}
	for (std::size_t p = 0; p < count; ++p) {
		const FlyPass& pass = passes[p];
		if (recoil::dense::CheckEnabled()) {
			for (std::size_t j = 0; j < pass.used; ++j)
				recoil::dense::CheckSpin(pass.lanes, j, pass.written[j].id);
		}
#ifdef SYNCCHECK
		if (pass.used != 0)
			CSyncChecker::Sync(pass.hash);
#endif
	}
}

#endif

// fly-units, every entry: the units in slot order (FlySlots), an entry naming a unit again
// after the ones before it. Returns how many entries took every part given.
std::uint32_t FlyUnits(const std::uint8_t* ids, std::uint32_t count, const std::uint8_t* directions,
	const std::uint8_t* velocities, std::uint8_t* done)
{
	static std::vector<std::uint8_t> status;
	status.assign(count, 0);
	const auto id = [&](std::uint32_t i) {
		std::int32_t value;
		std::memcpy(&value, ids + std::size_t(i) * 4, 4);
		return value;
	};
	const Planes heading{const_cast<std::uint8_t*>(directions), count};
	const Planes velocity{const_cast<std::uint8_t*>(velocities), count};
#if defined(SYNCDEBUG) || defined(TRACE_SYNC)
	// those trace every synced store: one unit at a time, in the entries' order
	for (std::uint32_t i = 0; i < count; ++i) {
		std::array<float, 6> frontRight{};
		std::array<float, 3> speed{};
		for (std::uint32_t c = 0; directions != nullptr && c < 6; ++c)
			frontRight[c] = heading.GetF32(c, i);
		for (std::uint32_t c = 0; velocities != nullptr && c < 3; ++c)
			speed[c] = velocity.GetF32(c, i);
		bool all = true;
		status[i] = Fly(id(i), directions != nullptr ? frontRight.data() : nullptr,
			velocities != nullptr ? speed.data() : nullptr, all);
		status[i] |= all ? 0 : FLY_REFUSED;
	}
#else
	const auto flush = [&] { FlySlots(ids, heading, directions != nullptr, velocity, velocities != nullptr, status.data()); };
	for (std::uint32_t i = 0; i < count; ++i) {
		if (i + LOOKUP_AHEAD < count)
			unitHandler.PrefetchUnit(static_cast<unsigned int>(id(i + LOOKUP_AHEAD)));
		CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(id(i)));
		if (unit == nullptr) {
			status[i] = FLY_REFUSED;
			continue;
		}
		const std::size_t slot = recoil::dense::SlotOf(unit);
		if (!slotWalk.Add(slot, i)) {
			flush();
			slotWalk.Add(slot, i);
		}
	}
	flush();
#endif
	std::uint32_t applied = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		applied += (status[i] & FLY_REFUSED) == 0 ? 1 : 0;
		if (done != nullptr)
			done[i] = status[i] & ~FLY_REFUSED;
	}
	return applied;
}

std::uint32_t ReadMirrored(const std::uint8_t* ids, std::uint32_t count, const UnitColumn* properties,
	const std::uint32_t* firstPlane, std::uint32_t requested, std::uint8_t* out, std::uint8_t* found,
	bool foundBytes)
{
	// from the records; the units visited in slot order (SlotWalk), each entry written where it is
	const auto& planes = recoil::dense::unitPlanes;
	const auto id = [&](std::uint32_t i) {
		std::int32_t value;
		std::memcpy(&value, ids + std::size_t(i) * 4, 4);
		return value;
	};
	std::uint32_t any = 0;
	// (slot < 0: no such unit)
	const auto read = [&](std::uint32_t i, std::ptrdiff_t slot) {
		std::uint32_t bits = 0;
		for (std::uint32_t k = 0; k < requested; ++k) {
			const Planes at{out + std::size_t(firstPlane[k]) * count * 4, count};
			const auto vector = [&](std::uint32_t first, const float3& v) {
				at.F32(first + 0, i, v.x);
				at.F32(first + 1, i, v.y);
				at.F32(first + 2, i, v.z);
			};
			const UnitColumn property = properties[k];
			if (property == UnitColumn::Alive) {
				at.I32(0, i, (slot >= 0 && !planes.dead[slot]) ? 1 : 0);
			} else if (slot < 0) {
				continue;
			} else if (property == UnitColumn::Position) {
				vector(0, planes.pos[slot]);
			} else if (property == UnitColumn::MidPosition) {
				vector(0, planes.mid[slot]);
			} else if (property == UnitColumn::Velocity) {
				vector(0, planes.speed[slot]);
			} else { // Vectors
				vector(0, planes.front[slot]);
				vector(3, planes.up[slot]);
				vector(6, planes.right[slot]);
			}
			bits |= 1u << static_cast<std::uint32_t>(property);
		}
		if (found != nullptr && foundBytes)
			found[i] = (bits != 0) ? 1 : 0;
		else if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	};
	const auto flush = [&] {
		slotWalk.Take();
		const std::vector<std::uint32_t>& order = slotWalk.order;
		for (std::size_t k = 0; k < order.size(); ++k) {
			if (k + SLOT_AHEAD < order.size())
				PrefetchSlot(order[k + SLOT_AHEAD]);
			read(slotWalk.entry[order[k]], order[k]);
		}
	};
	for (std::uint32_t i = 0; i < count; ++i) {
		if (i + LOOKUP_AHEAD < count)
			unitHandler.PrefetchUnit(static_cast<unsigned int>(id(i + LOOKUP_AHEAD)));
		CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(id(i)));
		if (unit == nullptr) {
			read(i, -1);
			continue;
		}
		const std::size_t slot = recoil::dense::SlotOf(unit);
		if (!slotWalk.Add(slot, i)) {
			flush();
			slotWalk.Add(slot, i);
		}
	}
	flush();
	if (recoil::dense::CheckEnabled())
		recoil::dense::Check(foundBytes ? "get-units" : "read-units");
	return any;
}
#endif

constexpr std::uint32_t SNAP_UNIT_FIELDS =
	(1u << static_cast<std::uint32_t>(UnitColumn::Position)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::MidPosition)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::AimPosition)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Velocity)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Vectors)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::AllyTeam)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Team)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::DefId)) |
	(1u << static_cast<std::uint32_t>(UnitColumn::Radius));

std::int64_t ReadUnitsSnap(const ReadPlan& plan, const std::uint8_t* ids, std::uint32_t count,
	std::uint8_t* out, std::uint8_t* found)
{
	if (WasmUiVisibility::Active() || (plan.fields & ~SNAP_UNIT_FIELDS) != 0)
		return -1;
	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	if (snap == nullptr)
		return -1;
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		std::int32_t unitID;
		std::memcpy(&unitID, ids + std::size_t(i) * 4, 4);
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, unitID, WasmUiVisibility::UnitAccess::InLos, true);
		std::uint32_t bits = 0;
		if (u != nullptr) {
			for (std::uint32_t r = 0; r < plan.requested; ++r) {
				const Planes at{out + std::size_t(plan.firstPlane[r]) * count * 4, count};
				const auto vec = [&](std::uint32_t first, const float3& v) {
					at.F32(first + 0, i, v.x);
					at.F32(first + 1, i, v.y);
					at.F32(first + 2, i, v.z);
				};
				bool ok = true;
				switch (plan.properties[r]) {
					case UnitColumn::Position: vec(0, u->pos); break;
					case UnitColumn::MidPosition: vec(0, u->midPos); break;
					case UnitColumn::AimPosition: vec(0, u->aimPos); break;
					case UnitColumn::Velocity: vec(0, u->speed); break;
					case UnitColumn::Vectors:
						vec(0, u->frontdir);
						vec(3, u->updir);
						vec(6, u->rightdir);
						break;
					case UnitColumn::AllyTeam: at.I32(0, i, u->allyTeam); break;
					case UnitColumn::Team: at.I32(0, i, u->team); break;
					case UnitColumn::DefId:
						if (u->unitDefId < 0) { ok = false; }
						else { at.I32(0, i, u->unitDefId); }
						break;
					case UnitColumn::Radius: at.F32(0, i, u->radius); break;
					default: ok = false; break;
				}
				if (ok)
					bits |= 1u << static_cast<std::uint32_t>(plan.properties[r]);
			}
		}
		if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	return static_cast<std::int64_t>(any);
}

std::int64_t ReadProjectilesDirect(const ProjectileReadPlan& plan, const std::uint8_t* ids, std::uint32_t count,
	std::uint8_t* out, std::uint8_t* found)
{
	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	if (snap == nullptr)
		return -1;
	const bool wantView = (plan.fields & (1u << static_cast<std::uint32_t>(ProjectileColumn::ViewPosition))) != 0;
	if (wantView && globalRendering == nullptr)
		return -1;
	const float t = globalRendering != nullptr ? globalRendering->timeOffset : 0.0f;
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		std::int32_t id;
		std::memcpy(&id, ids + std::size_t(i) * 4, 4);
		const auto* p = WasmUiVisibility::FindProjectileSnap(*snap, id);
		std::uint32_t bits = 0;
		if (p != nullptr) {
			for (std::uint32_t r = 0; r < plan.requested; ++r) {
				const Planes at{out + std::size_t(plan.firstPlane[r]) * count * 4, count};
				switch (plan.properties[r]) {
					case ProjectileColumn::Position:
						at.F32(0, i, p->pos.x);
						at.F32(1, i, p->pos.y);
						at.F32(2, i, p->pos.z);
						break;
					case ProjectileColumn::Velocity:
						at.F32(0, i, p->speed.x);
						at.F32(1, i, p->speed.y);
						at.F32(2, i, p->speed.z);
						break;
					case ProjectileColumn::ViewPosition: {
						const float3 drawPos = mix(p->oldPos, p->pos, t);
						at.F32(0, i, drawPos.x);
						at.F32(1, i, drawPos.y);
						at.F32(2, i, drawPos.z);
						break;
					}
					case ProjectileColumn::TimeToLive:
						at.F32(0, i, static_cast<float>(p->ttl));
						break;
				}
				bits |= 1u << static_cast<std::uint32_t>(plan.properties[r]);
			}
		}
		if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	return static_cast<std::int64_t>(any);
}

std::int64_t ReadFeaturesDirect(const FeatureReadPlan& plan, const std::uint8_t* ids, std::uint32_t count,
	std::uint8_t* out, std::uint8_t* found)
{
	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	if (snap == nullptr)
		return -1;
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		std::int32_t id;
		std::memcpy(&id, ids + std::size_t(i) * 4, 4);
		const auto* live = WasmUiVisibility::FindFeatureSnap(*snap, id, false);
		const auto* f = live != nullptr ? live : WasmUiVisibility::FindFeatureSnap(*snap, id, true);
		std::uint32_t bits = 0;
		for (std::uint32_t r = 0; r < plan.requested; ++r) {
			const Planes at{out + std::size_t(plan.firstPlane[r]) * count * 4, count};
			if (plan.properties[r] == FeatureColumn::Valid) {
				at.I32(0, i, live != nullptr ? 1 : 0);
				bits |= 1u << static_cast<std::uint32_t>(FeatureColumn::Valid);
				continue;
			}
			if (f == nullptr)
				continue;
			switch (plan.properties[r]) {
				case FeatureColumn::Valid:
					break;
				case FeatureColumn::Position:
					at.F32(0, i, f->pos.x);
					at.F32(1, i, f->pos.y);
					at.F32(2, i, f->pos.z);
					break;
				case FeatureColumn::Velocity:
					at.F32(0, i, f->speed.x);
					at.F32(1, i, f->speed.y);
					at.F32(2, i, f->speed.z);
					break;
				case FeatureColumn::Transform: {
					const CMatrix44f m = SimRenderBridge::GetRenderFeatureTransform(f->id, live == nullptr);
					for (std::uint32_t c = 0; c < 16; ++c)
						at.F32(c, i, m[c]);
					break;
				}
			}
			bits |= 1u << static_cast<std::uint32_t>(plan.properties[r]);
		}
		if (found != nullptr)
			std::memcpy(found + std::size_t(i) * 4, &bits, 4);
		any += (bits != 0) ? 1 : 0;
	}
	return static_cast<std::int64_t>(any);
}

constexpr Direct kDirect{
	.active = Active,
	.find = Find,
	.read = Read,
	.write = Write,
	.rulesParamF32 = RulesParamF32,
	.fly = Fly,
	.prefetch = Prefetch,
	.prefetchEntry = PrefetchEntry,
	.prefetchScript = PrefetchScript,
	.nearestEnemies = NearestEnemies,
	.setRulesParamF32 = recoil::native::SetUnitsRulesParamF32,
	.changed = Changed,
	.changedSpan = [](std::uint64_t cursor, std::uint32_t mask) { return unitChangeLog.Span(cursor, mask); },
	.readUnitsSnap = ReadUnitsSnap,
	.readProjectiles = ReadProjectilesDirect,
	.readFeatures = ReadFeaturesDirect,
	DENSE_UNIT_STATE_ONLY(.readMirrored = ReadMirrored,)
	DENSE_UNIT_STATE_ONLY(.flyUnits = FlyUnits,)
};

// `direct` is constant-initialised to nullptr, so this runs after it.
[[maybe_unused]] const bool installed = (direct = &kDirect, true);

} // namespace
} // namespace recoil::wasm::core::columns
