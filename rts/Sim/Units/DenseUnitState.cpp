/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "DenseUnitState.h"

#ifdef RECOIL_DENSE_UNIT_STATE

#include <bit>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <cstring>

#include "Sim/Misc/GlobalSynced.h"
#include "Sim/MoveTypes/ScriptMoveType.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Units/UnitMemPool.h"
#include "System/Log/ILog.h"
#include "System/Quaternion.h"
#include "System/SpringMath.h"

static_assert(UnitMemPool::NUM_PAGES() == MAX_UNITS, "one slot per unit memory page");

namespace recoil::dense {

UnitRecord unitRecords[MAX_UNITS];

void* FieldStorage(int slot, Field field)
{
	assert(slot >= 0 && slot < MAX_UNITS);
	switch (field) {
		case Field::Speed: return &unitPlanes.speed[slot];
		case Field::Pos: return &unitPlanes.pos[slot];
		case Field::ScriptVelocity: return &unitPlanes.scriptVelocity[slot];
		case Field::Front: return &unitPlanes.front[slot];
		case Field::Right: return &unitPlanes.right[slot];
		case Field::Up: return &unitPlanes.up[slot];
		case Field::RelMid: return &unitPlanes.relMid[slot];
		case Field::RelAim: return &unitPlanes.relAim[slot];
		case Field::Mid: return &unitPlanes.mid[slot];
		case Field::Aim: return &unitPlanes.aim[slot];
		case Field::Heading: return &unitPlanes.heading[slot];
		case Field::Dead: return &unitPlanes.dead[slot];
		case Field::Count: break;
	}
	assert(false);
	return nullptr;
}

Slot UnitSlot(const void* unit)
{
	const std::size_t offset = unitMemPool.base_offset(unit);
	const std::size_t page = offset / UnitMemPool::PAGE_SIZE();
	// every unit is built in a page of unitMemPool (CR_BIND_DERIVED_POOL on load)
	assert(offset % UnitMemPool::PAGE_SIZE() == 0 && page < UnitMemPool::NUM_PAGES());
	if (offset % UnitMemPool::PAGE_SIZE() != 0 || page >= UnitMemPool::NUM_PAGES())
		return {};
	// a unit is built without a script move type (its own builds one later)
	unitRecords[page].scriptMove = 0;
	return {static_cast<int>(page)};
}

Slot SlotContaining(const void* object)
{
	// an object outside the pool (creg's own instances) lies past its end, or before its
	// start: then the unsigned offset (by address, base_offset) is past the end too
	const std::size_t offset = unitMemPool.base_offset(object);
	if (offset >= UnitMemPool::NUM_PAGES() * UnitMemPool::PAGE_SIZE())
		return {};
	return {static_cast<int>(offset / UnitMemPool::PAGE_SIZE())};
}

void ScriptMoveType(int slot, bool active)
{
	if (slot >= 0)
		unitRecords[slot].scriptMove = active ? 1 : 0;
}

std::size_t SlotOf(const CUnit* unit)
{
	return unitMemPool.base_offset(unit) / UnitMemPool::PAGE_SIZE();
}

bool CheckEnabled()
{
	static const bool enabled = [] {
		const char* value = std::getenv("SPRING_DENSE_UNIT_CHECK");
		return value != nullptr && value[0] != '\0' && value[0] != '0';
	}();
	return enabled;
}

namespace {
std::uint64_t added = 0, reused = 0, reusedNextFrame = 0, unbuilt = 0;
int freedFrame[MAX_UNITS];

template<typename P> void Poison(const P& plane, std::size_t slot) { std::memset(static_cast<void*>(&plane[slot]), 0xff, sizeof(plane[slot])); }
template<typename P> bool Poisoned(const P& plane, std::size_t slot)
{
	const auto* bytes = reinterpret_cast<const unsigned char*>(&plane[slot]);
	for (std::size_t i = 0; i < sizeof(plane[slot]); ++i) {
		if (bytes[i] != 0xff)
			return false;
	}
	return true;
}
} // namespace

namespace {
// math::isqrt (fastmath::isqrt2_nosse), its steps on one lane
inline float ISqrt(float x)
{
	const float xh = 0.5f * x;
	std::int32_t i = std::bit_cast<std::int32_t>(x);
	i = 0x5f375a86 - (i >> 1);
	x = std::bit_cast<float>(i);
	x = x * (1.5f - xh * (x * x));
	x = x * (1.5f - xh * (x * x));
	return x;
}

// `c ? a : b` on the bits: both sides are used whatever `c` is, so the compiler keeps both
// computed and selects lane by lane (a float operation under a condition would stay a branch:
// it may trap, with the engine's FP flags)
inline float Select(bool c, float a, float b)
{
	const std::uint32_t m = 0u - static_cast<std::uint32_t>(c);
	return std::bit_cast<float>((std::bit_cast<std::uint32_t>(a) & m) | (std::bit_cast<std::uint32_t>(b) & ~m));
}
} // namespace

void Spin(SpinLanes& lanes, std::size_t n)
{
	assert(n <= SpinLanes::N);
	auto& L = lanes;
	constexpr float headingScale = SPRING_MAX_HEADING * math::INVPI;
	// a branch is a Select here: both sides computed (a discarded one may be inf or NaN)
	for (std::size_t j = 0; j < n; ++j) {
		const float fx = L.front[0][j], fy = L.front[1][j], fz = L.front[2][j];
		const float rx = L.right[0][j], ry = L.right[1][j], rz = L.right[2][j];

		// up = (right.cross(front)).Normalize(), SafeNormalize
		float ux = (ry * fz) - (rz * fy);
		float uy = (rz * fx) - (rx * fz);
		float uz = (rx * fy) - (ry * fx);
		const float sql = (ux * ux + uy * uy + uz * uz);
		const float is = ISqrt(sql);
		const bool scale = sql > float3::nrm_eps();
		L.usable[j] = scale;
		ux = Select(scale, ux * is, ux);
		uy = Select(scale, uy * is, uy);
		uz = Select(scale, uz * is, uz);

		// SetHeadingFromDirection: quat(-up.z, 0, up.x, 1 + up.y).ANormalize(), fDir = quat * front
		float qx = -uz, qy = 0.0f, qz = ux, qr = 1.0f + uy;
		const float sqn = (qx * qx + qy * qy + qz * qz + qr * qr);
		const float iq = ISqrt(sqn);
		const bool keep = sqn < float3::nrm_eps();
		qx = Select(keep, qx, qx * iq);
		qy = Select(keep, qy, qy * iq);
		qz = Select(keep, qz, qz * iq);
		qr = Select(keep, qr, qr * iq);
		// CQuaternion::Rotate: 2 u.v u + (r r - u.u) v + 2 r (u x v)
		const float k = 2.0f * ((qx * fx) + (qy * fy) + (qz * fz));
		const float c = qr * qr - ((qx * qx) + (qy * qy) + (qz * qz));
		const float w = 2.0f * qr;
		const float dx = ((qx * k) + (fx * c)) + (((qy * fz) - (qz * fy)) * w);
		const float dz = ((qz * k) + (fz * c)) + (((qx * fy) - (qy * fx)) * w);

		// GetHeadingFromVector(dx, dz)
		const float safe_dz = dz + (std::copysign(SPRING_HEADING_EPSILON, dz));
		const float d = dx / safe_dz;
		const float dd = d * d;
		const float hFar = std::copysign(1.0f, d) * math::HALFPI - d / (dd + 0.28f);
		const float hNear = d / (1.0f + 0.28f * dd);
		float h = Select(std::fabs(d) > 1.0f, hFar, hNear);
		h += ((math::PI * ((dx > 0.0f) * 2.0f - 1.0f)) * (dz < 0.0f));
		const float hAxis = math::HALFPI * ((dx > 0.0f) * 2.0f - 1.0f);
		h = Select(std::fabs(dz) > SPRING_HEADING_EPSILON, h, hAxis);
		int ih = (int) (h * headingScale);
		ih += (ih == -SPRING_MAX_HEADING);
		ih -= (ih ==  SPRING_MAX_HEADING);
		ih %= SPRING_MAX_HEADING;
		L.heading[j] = ih;

		// UpdateMidAndAimPos: pos + front * rel.z + right * rel.x + up * rel.y
		const float px = L.pos[0][j], py = L.pos[1][j], pz = L.pos[2][j];
		L.mid[0][j] = ((px + (fx * L.relMid[2][j])) + (rx * L.relMid[0][j])) + (ux * L.relMid[1][j]);
		L.mid[1][j] = ((py + (fy * L.relMid[2][j])) + (ry * L.relMid[0][j])) + (uy * L.relMid[1][j]);
		L.mid[2][j] = ((pz + (fz * L.relMid[2][j])) + (rz * L.relMid[0][j])) + (uz * L.relMid[1][j]);
		L.aim[0][j] = ((px + (fx * L.relAim[2][j])) + (rx * L.relAim[0][j])) + (ux * L.relAim[1][j]);
		L.aim[1][j] = ((py + (fy * L.relAim[2][j])) + (ry * L.relAim[0][j])) + (uy * L.relAim[1][j]);
		L.aim[2][j] = ((pz + (fz * L.relAim[2][j])) + (rz * L.relAim[0][j])) + (uz * L.relAim[1][j]);
		L.up[0][j] = ux;
		L.up[1][j] = uy;
		L.up[2][j] = uz;
	}
}

bool CheckSpin(const SpinLanes& L, std::size_t j, int unitID)
{
	static std::uint64_t spins = 0, differ = 0;
	// the scalar code's expressions (CSolidObject::ForcedSpin, SetHeadingFromDirection,
	// UpdateMidAndAimPos), on float3 and CQuaternion
	const float3 front(L.front[0][j], L.front[1][j], L.front[2][j]);
	const float3 right(L.right[0][j], L.right[1][j], L.right[2][j]);
	const float3 pos(L.pos[0][j], L.pos[1][j], L.pos[2][j]);
	const float3 relMid(L.relMid[0][j], L.relMid[1][j], L.relMid[2][j]);
	const float3 relAim(L.relAim[0][j], L.relAim[1][j], L.relAim[2][j]);
	const float3 up = (right.cross(front)).Normalize();
	CQuaternion quat(-up.z, 0.0f, up.x, 1.0f + up.y);
	quat.ANormalize();
	const float3 fDir = quat * front;
	const short heading = GetHeadingFromVector(fDir.x, fDir.z);
	const float3 mid = (pos + (front * relMid.z) + (right * relMid.x) + (up * relMid.y));
	const float3 aim = (pos + (front * relAim.z) + (right * relAim.x) + (up * relAim.y));

	const auto same = [&](const float3& v, const float (&lane)[3][SpinLanes::N]) {
		return std::bit_cast<std::uint32_t>(v.x) == std::bit_cast<std::uint32_t>(lane[0][j]) &&
			std::bit_cast<std::uint32_t>(v.y) == std::bit_cast<std::uint32_t>(lane[1][j]) &&
			std::bit_cast<std::uint32_t>(v.z) == std::bit_cast<std::uint32_t>(lane[2][j]);
	};
	const bool match = same(up, L.up) && same(mid, L.mid) && same(aim, L.aim) && heading == static_cast<short>(L.heading[j]);
	++spins;
	if (!match && ++differ <= 20)
		LOG_L(L_WARNING, "[dense-check] frame=%d unit=%d: a lane's spin differs from the scalar code's", gs->frameNum, unitID);
	static int reported = -1;
	if (gs->frameNum / 300 != reported) {
		reported = gs->frameNum / 300;
		LOG("[dense-check] frame=%d spins=%llu spin-differences=%llu", gs->frameNum,
			static_cast<unsigned long long>(spins), static_cast<unsigned long long>(differ));
	}
	return match;
}

void Released(std::size_t slot)
{
	if (!CheckEnabled() || slot >= std::size_t(MAX_UNITS))
		return;
	freedFrame[slot] = gs->frameNum + 1; // 0: never freed
	const auto& p = unitPlanes;
	Poison(p.speed, slot); Poison(p.pos, slot); Poison(p.heading, slot); Poison(p.front, slot);
	Poison(p.right, slot); Poison(p.up, slot); Poison(p.relMid, slot); Poison(p.relAim, slot);
	Poison(p.mid, slot); Poison(p.aim, slot); Poison(p.dead, slot);
	// (the script move type's velocity is built by the next one, before anything reads it)
}

void Added(const CUnit* unit)
{
	if (!CheckEnabled())
		return;
	const std::size_t slot = SlotOf(unit);
	++added;
	if (freedFrame[slot] != 0) {
		++reused;
		// freed this frame or the last (deleted in one frame's unit update, taken by the next
		// frame's rules or the same frame's later callins)
		if (gs->frameNum + 1 - freedFrame[slot] <= 1)
			++reusedNextFrame;
	}
	const auto& p = unitPlanes;
	if (Poisoned(p.speed, slot) || Poisoned(p.pos, slot) || Poisoned(p.heading, slot) || Poisoned(p.front, slot) ||
		Poisoned(p.right, slot) || Poisoned(p.up, slot) || Poisoned(p.relMid, slot) || Poisoned(p.relAim, slot) ||
		Poisoned(p.mid, slot) || Poisoned(p.aim, slot) || Poisoned(p.dead, slot)) {
		++unbuilt;
		LOG_L(L_WARNING, "[dense-check] frame=%d unit=%d slot=%u: a field still holds the deleted unit's poison",
			gs->frameNum, unit->id, unsigned(slot));
	}
}

void LogStateHash(const char* where)
{
	if (!CheckEnabled())
		return;
	std::uint64_t h = 1469598103934665603ull;
	const auto mix = [&h](const void* p, std::size_t n) {
		const auto* b = static_cast<const unsigned char*>(p);
		for (std::size_t i = 0; i < n; ++i)
			h = (h ^ b[i]) * 1099511628211ull;
	};
	const auto& units = unitHandler.GetActiveUnits();
	for (const CUnit* u: units) {
		mix(&u->id, sizeof(u->id));
		mix(&u->pos, sizeof(float3));
		mix(&u->speed, sizeof(float4));
		mix(&u->heading, sizeof(short));
		mix(&u->frontdir, sizeof(float3));
		mix(&u->rightdir, sizeof(float3));
		mix(&u->updir, sizeof(float3));
		mix(&u->relMidPos, sizeof(float3));
		mix(&u->relAimPos, sizeof(float3));
		mix(&u->midPos, sizeof(float3));
		mix(&u->aimPos, sizeof(float3));
		mix(&u->isDead, sizeof(bool));
		if (const auto* mt = dynamic_cast<const CScriptMoveType*>(u->moveType))
			mix(&mt->velVec, sizeof(float3));
	}
	LOG("[dense-check] %s frame=%d units=%u hash=%016llx", where, gs->frameNum, unsigned(units.size()),
		static_cast<unsigned long long>(h));
}

std::size_t Check(const char* where)
{
	static std::uint64_t checks = 0, units = 0, differences = 0;
	static int logged = 0;
	std::size_t found = 0;
	for (const CUnit* unit: unitHandler.GetActiveUnits()) {
		const std::size_t slot = SlotOf(unit);
		++units;
		const auto* scriptMoveType = dynamic_cast<const CScriptMoveType*>(unit->moveType);
		const bool bound = slot < std::size_t(MAX_UNITS) &&
			&unit->speed == &unitPlanes.speed[slot] && &unit->pos == &unitPlanes.pos[slot] &&
			&unit->heading == &unitPlanes.heading[slot] && &unit->frontdir == &unitPlanes.front[slot] &&
			&unit->rightdir == &unitPlanes.right[slot] && &unit->updir == &unitPlanes.up[slot] &&
			&unit->relMidPos == &unitPlanes.relMid[slot] && &unit->relAimPos == &unitPlanes.relAim[slot] &&
			&unit->midPos == &unitPlanes.mid[slot] && &unit->aimPos == &unitPlanes.aim[slot] &&
			&unit->isDead == &unitPlanes.dead[slot] &&
			// the script move type: there exactly when the record says so, its velocity the slot's
			(unitRecords[slot].scriptMove != 0) == (scriptMoveType != nullptr) &&
			(scriptMoveType == nullptr || &scriptMoveType->velVec == &unitPlanes.scriptVelocity[slot]) &&
			unitHandler.GetUnit(unit->id) == unit;
		if (bound)
			continue;
		++found;
		if (logged < 20) {
			++logged;
			LOG_L(L_WARNING, "[dense-check] %s frame=%d unit=%d slot=%u: its fields are not its slot's",
				where, gs->frameNum, unit->id, unsigned(slot));
		}
	}
	++checks;
	differences += found;
	static int reported = -1;
	if (gs->frameNum / 300 != reported) {
		reported = gs->frameNum / 300;
		LOG("[dense-check] frame=%d checks=%llu units=%llu differences=%llu added=%llu reused=%llu reused-within-a-frame=%llu unbuilt=%llu",
			gs->frameNum, static_cast<unsigned long long>(checks), static_cast<unsigned long long>(units),
			static_cast<unsigned long long>(differences), static_cast<unsigned long long>(added),
			static_cast<unsigned long long>(reused), static_cast<unsigned long long>(reusedNextFrame), static_cast<unsigned long long>(unbuilt));
	}
	return found;
}

} // namespace recoil::dense

#endif // RECOIL_DENSE_UNIT_STATE
