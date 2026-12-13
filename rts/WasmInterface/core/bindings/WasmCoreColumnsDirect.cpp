/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

// Direct unit access for the spring:columns bindings in a synced module: each
// entry reads (or writes) the unit itself, looked up once, with the per-unit
// imports' synced semantics, rather than running their native call (lookup,
// visibility, per-call checks and result structs) per property.

#include "WasmCoreColumns.h"

#include <bit>
#include <cstdlib>
#include <utility>
#include <vector>

#include "Game/GameHelper.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "NativeInterface/api/RulesParamsBulk.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/MoveTypes/ScriptMoveType.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Units/CommandAI/CommandAI.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitChangeLog.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/Weapon.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"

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
				weapon->angleGood = (value != 0.0f);
			} else if (property == UnitColumn::WeaponReloadFrame) {
				weapon->reloadStatus = static_cast<int>(in.GetF32(0, i));
			} else {
				weapon->reloadTime = std::max(1, static_cast<int>(in.GetF32(0, i) * GAME_SPEED));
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
bool SameBits(const float3& a, const float3& b) { return SameBits(a.x, b.x) && SameBits(a.y, b.y) && SameBits(a.z, b.z); }

// The cache lines a fly-units or read-units entry touches, `ahead` entries before it: the first
// pass the unit, the second (its lines now near) its move type.
void Prefetch(std::int32_t unitID, int stage)
{
	const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(unitID));
	if (unit == nullptr)
		return;
	if (stage == 0) {
		__builtin_prefetch(&unit->pos);
#ifdef RECOIL_DENSE_UNIT_STATE
		// the slot's record (two lines), from the unit's address: naming the fields would load
		// their references
		const auto* record = reinterpret_cast<const char*>(&recoil::dense::unitRecords[recoil::dense::SlotOf(unit)]);
		__builtin_prefetch(record);
		__builtin_prefetch(record + sizeof(recoil::dense::UnitRecord) - 1);
		// and the references, each declared right after the member named (speed's after pos)
		const auto after = [](const auto& member) { return reinterpret_cast<const char*>(&member) + sizeof(member); };
		__builtin_prefetch(after(unit->ownAimPos));      // heading
		__builtin_prefetch(after(unit->hitModelPieces)); // frontdir, rightdir, updir
		__builtin_prefetch(after(unit->relAimPos));      // midPos, aimPos
#else
		__builtin_prefetch(&unit->speed);
		__builtin_prefetch(&unit->frontdir);
		__builtin_prefetch(&unit->rightdir);
		__builtin_prefetch(&unit->updir);
		__builtin_prefetch(&unit->midPos);
		__builtin_prefetch(&unit->aimPos);
		__builtin_prefetch(&unit->heading);
#endif
		__builtin_prefetch(&unit->moveType);
		__builtin_prefetch(&unit->isDead);
		__builtin_prefetch(&unit->allyteam);
		__builtin_prefetch(&unit->fireState);
		__builtin_prefetch(&unit->commandAI);
	} else if (unit->moveType != nullptr) {
		__builtin_prefetch(unit->moveType);
		__builtin_prefetch(&static_cast<const CScriptMoveType*>(unit->moveType)->velVec);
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
		if (math::fabsf(front.SqLength() - 1.0f) > float3::cmp_eps() ||
			math::fabsf(right.SqLength() - 1.0f) > float3::cmp_eps()) {
			all = false;
		} else {
#ifdef RECOIL_DENSE_UNIT_STATE
			unit->ForcedSpinDense(front, right);
#else
			unit->ForcedSpin(front, right);
#endif
			flags |= FLY_HEADING;
		}
	}
	if (velocity != nullptr) {
		auto* moveType = unit->UsingScriptMoveType()
			? static_cast<CScriptMoveType*>(unit->moveType)
			: dynamic_cast<CScriptMoveType*>(unit->moveType);
		if (moveType != nullptr) {
			const float3 v(velocity[0], velocity[1], velocity[2]);
			const float4& speed = unit->speed;
			if (SameBits(moveType->velVec, v) && SameBits(float3(speed.x, speed.y, speed.z), v) &&
				SameBits(speed.w, v.Length())) {
				// SetVelocity would store these same values
				flags |= FLY_VELOCITY_KEPT;
			} else {
				moveType->SetVelocity(v);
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
std::uint32_t ReadMirrored(const std::uint8_t* ids, std::uint32_t count, const UnitColumn* properties,
	const std::uint32_t* firstPlane, std::uint32_t requested, std::uint8_t* out, std::uint8_t* found,
	bool foundBytes)
{
	// velocity, middle and axes from the planes (the unit's slot, from its pointer); position
	// and life from the unit
	const auto& planes = recoil::dense::unitPlanes;
	const auto id = [&](std::uint32_t i) {
		std::int32_t value;
		std::memcpy(&value, ids + std::size_t(i) * 4, 4);
		return value;
	};
	std::uint32_t any = 0;
	for (std::uint32_t i = 0; i < count; ++i) {
		if (i + PREFETCH_UNIT < count)
			Prefetch(id(i + PREFETCH_UNIT), 0);
		const CUnit* unit = unitHandler.GetUnit(static_cast<unsigned int>(id(i)));
		const std::size_t slot = unit != nullptr ? recoil::dense::SlotOf(unit) : 0;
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
				at.I32(0, i, (unit != nullptr && !unit->isDead) ? 1 : 0);
			} else if (unit == nullptr) {
				continue;
			} else if (property == UnitColumn::Position) {
				vector(0, unit->pos);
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
	}
	if (recoil::dense::CheckEnabled())
		recoil::dense::Check(foundBytes ? "get-units" : "read-units");
	return any;
}
#endif

constexpr Direct kDirect{
	.active = Active,
	.find = Find,
	.read = Read,
	.write = Write,
	.rulesParamF32 = RulesParamF32,
	.fly = Fly,
	.prefetch = Prefetch,
	.nearestEnemies = NearestEnemies,
	.setRulesParamF32 = recoil::native::SetUnitsRulesParamF32,
	.changed = Changed,
	DENSE_UNIT_STATE_ONLY(.readMirrored = ReadMirrored,)
};

// `direct` is constant-initialised to nullptr, so this runs after it.
[[maybe_unused]] const bool installed = (direct = &kDirect, true);

} // namespace
} // namespace recoil::wasm::core::columns
