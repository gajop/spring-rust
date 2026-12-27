/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

// Included only in census builds. All measurements and previous-snapshot data
// belong to the snapshot writer, including during the initial synchronous capture.

#include <array>
#include <chrono>
#include <functional>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "Game/InMapDrawModel.h"
#include "Rendering/Env/Decals/GroundDecalSnapshot.h"
#include "Rendering/Env/Particles/ProjectileDrawSnapshot.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"

namespace SimRenderBridge::detail {

enum CensusStage {
	Header, MapDraw, WaitCommands, Nano, DefCosts, Alliances, ObjectLayout,
	Units, Features, Pieces, Weapons, Commands, Quads, Rules, Teams,
	TeamText, Players, PlayerText, Ghosts, Decals, ProjectileDraw, Projectiles,
	Los, AirLos, Radar, Jammer, Sonar, SonarJammer, CensusStageCount
};

class SnapshotCensus {
public:
	using Clock = std::chrono::steady_clock;
	using Duration = std::chrono::nanoseconds;

	struct GatherRow {
		Duration object{};
		Duration pieces{};
		Duration weapons{};
	};

	void Reset()
	{
		for (auto& row : previous)
			row.clear();
		for (auto& map : previousLos)
			map.clear();
		previousDecals.reset();
		previousMapDraw.reset();
		previousNano.reset();
	}

	void Start()
	{
		elapsed.fill({});
		rulesBytes = 0;
		begin = stamp = Clock::now();
		stage = Header;
	}

	void Next(CensusStage next)
	{
		const auto now = Clock::now();
		elapsed[stage] += now - stamp;
		stamp = now;
		stage = next;
	}

	// Take sub-intervals out of the enclosing ordered pass.
	void Attribute(CensusStage nested, Clock::time_point start)
	{
		const auto duration = Clock::now() - start;
		elapsed[nested] += duration;
		elapsed[stage] -= duration;
	}

	// Attribute the concurrent gather's wall time in proportion to time spent
	// in each kind of worker task. The residual setup is timed separately.
	void AttributeGather(int unitCount, Duration wall)
	{
		Duration work[CensusStageCount]{};
		for (std::size_t i = 0; i < gather.size(); ++i) {
			work[i < static_cast<std::size_t>(unitCount) ? Units : Features] += gather[i].object;
			work[Pieces] += gather[i].pieces;
			work[Weapons] += gather[i].weapons;
		}
		const auto total = work[Units] + work[Features] + work[Pieces] + work[Weapons];
		if (total.count() == 0)
			return;
		for (auto category : {Units, Features, Pieces, Weapons}) {
			const auto share = static_cast<double>(work[category].count()) / total.count();
			const auto attributed = Duration(static_cast<Duration::rep>(wall.count() * share));
			elapsed[category] += attributed;
			elapsed[stage] -= attributed;
		}
	}

	void Finish(const RenderSnapshot& snap, const CInMapDrawModel& mapDraw, bool wroteNano);
	std::vector<GatherRow> gather;
	std::size_t rulesBytes = 0;

private:
	struct Totals {
		std::size_t count = 0;
		std::size_t bytes = 0;
		std::size_t changed = 0;
	};

	using Fingerprints = spring::unordered_map<std::uint64_t, std::uint64_t>;
	std::array<Fingerprints, CensusStageCount> previous, current;
	std::array<std::vector<std::uint16_t>, 6> previousLos;
	std::shared_ptr<const GroundDecalSnapshot> previousDecals;
	std::shared_ptr<const InMapDrawSnapshot> previousMapDraw;
	std::optional<std::uint32_t> previousNano;
	std::array<Duration, CensusStageCount> elapsed{};
	std::array<Totals, CensusStageCount> totals{};
	Clock::time_point begin, stamp;
	CensusStage stage = Header;

	void Row(CensusStage category, std::uint64_t key, std::uint64_t fingerprint, std::size_t bytes)
	{
		current[category].emplace(key, fingerprint);
		auto& total = totals[category];
		++total.count;
		total.bytes += bytes;
		const auto it = previous[category].find(key);
		total.changed += it == previous[category].end() || it->second != fingerprint;
	}

	void Map(CensusStage category, const LosMapSnap& map)
	{
		auto& old = previousLos[category - Los];
		auto& total = totals[category];
		for (const auto& cells : map.allyMaps) {
			for (auto value : cells) {
				const auto i = total.count++;
				if (i == old.size()) {
					old.push_back(value);
					++total.changed;
				} else {
					total.changed += old[i] != value;
					old[i] = value;
				}
			}
		}
		total.changed += old.size() - total.count;
		old.resize(total.count);
		total.bytes = total.count * sizeof(std::uint16_t);
	}
};

template<typename T>
std::uint64_t CensusHash(const T& value)
{
	return std::hash<T>{}(value);
}

template<typename... T>
std::uint64_t CensusRow(const T&... fields)
{
	std::uint64_t value = 0;
	((value ^= CensusHash(fields) + 0x9e3779b97f4a7c15ULL + (value << 6) + (value >> 2)), ...);
	return value;
}

template<>
inline std::uint64_t CensusHash(const float3& value)
{
	return CensusRow(value.x, value.y, value.z);
}

template<>
inline std::uint64_t CensusHash(const float4& value)
{
	return CensusRow(value.x, value.y, value.z, value.w);
}

template<>
inline std::uint64_t CensusHash(const Transform& value)
{
	return CensusRow(value.r.x, value.r.y, value.r.z, value.r.r, value.t, value.s);
}

template<typename T>
std::size_t CensusBytes(const std::vector<T>& rows)
{
	return rows.size() * sizeof(T);
}

inline std::size_t CensusStringBytes(const std::string& value)
{
	return value.size() + 1;
}

inline std::pair<std::uint64_t, std::size_t> CensusOptions(const auto& options)
{
	std::uint64_t fingerprint = 0;
	auto bytes = CensusBytes(options);
	for (const auto& [key, value] : options) {
		fingerprint = CensusRow(fingerprint, key, value);
		bytes += CensusStringBytes(key) + CensusStringBytes(value);
	}
	return {fingerprint, bytes};
}

inline void SnapshotCensus::Finish(const RenderSnapshot& snap, const CInMapDrawModel& mapDraw, bool wroteNano)
{
	const auto end = Clock::now();
	elapsed[stage] += end - stamp;
	totals.fill({});

	// Rows describe logical payload, excluding allocator overhead and incidental
	// stores. For transform-heavy rows compare both interpolation endpoints.
	Row(Header, 0, CensusRow(snap.frameNum, snap.paused, snap.gameOver, snap.minHeight, snap.maxHeight,
		snap.cheatEnabled, snap.godMode, snap.wind, snap.windStrength, snap.speedFactor),
		reinterpret_cast<const char*>(&snap.alliances) - reinterpret_cast<const char*>(&snap));
	for (std::size_t i = 0; i < snap.alliances.size(); ++i)
		Row(Alliances, i, std::hash<std::vector<bool>>{}(snap.alliances[i]), (snap.alliances[i].size() + 7) / 8);
	for (std::size_t i = 0; i < snap.unitDefCosts.size(); ++i) {
		const auto& cost = snap.unitDefCosts[i];
		Row(DefCosts, i, CensusRow(cost.metalCost, cost.energyCost, cost.buildTime, cost.metalUpkeep, cost.energyUpkeep), sizeof(cost));
	}

	const auto pieces = [this, &snap](const auto& object, std::uint64_t key) {
		for (std::uint32_t i = 0; i < object.pieceCount; ++i) {
			const auto& piece = snap.pieces[object.pieceOffset + i];
			Row(Pieces, CensusRow(key, i), CensusRow(object.lifetime, piece.previousTransform,
				piece.currentTransform, piece.original, piece.scriptVisible), sizeof(piece));
		}
	};
	const auto rules = [this](std::span<const RulesParamSnap> params, std::uint64_t owner) {
		for (const auto& param : params)
			Row(Rules, CensusRow(owner, param.name), CensusRow(param.los, param.kind, param.numVal,
				param.boolVal, param.strVal), 0);
	};
	const auto ownerKey = [](int kind, int id) {
		return (static_cast<std::uint64_t>(kind) << 32) | static_cast<std::uint32_t>(id);
	};
	for (const auto& unit : snap.units) {
		Row(Units, unit.id, CensusRow(unit.lifetime, unit.preFrameTra, unit.currTra), sizeof(unit));
		pieces(unit, ownerKey(0, unit.id));
		rules(std::span(snap.unitRulesParams).subspan(unit.rulesParamOffset, unit.rulesParamCount), ownerKey(0, unit.id));
		for (std::uint32_t i = 0; i < unit.weaponCount; ++i) {
			const auto& weapon = snap.unitWeapons[unit.weaponOffset + i];
			Row(Weapons, CensusRow(unit.id, i), CensusRow(unit.lifetime, weapon.targetType, weapon.targetId,
				weapon.targetPos, weapon.aimFromPos, weapon.weaponMuzzlePos, weapon.weaponDir, weapon.interceptionCoverage, weapon.interceptorAvailable), sizeof(weapon));
		}
	}
	for (const auto& feature : snap.features) {
		Row(Features, feature.id, CensusRow(feature.lifetime, feature.preFrameTra, feature.currTra,
			feature.health, feature.reclaimLeft), sizeof(feature));
		pieces(feature, ownerKey(1, feature.id));
		rules(std::span(snap.featureRulesParams).subspan(feature.rulesParamOffset, feature.rulesParamCount), ownerKey(1, feature.id));
	}
	totals[Pieces].bytes += CensusBytes(snap.pieceVolumes);
	totals[Features].bytes += CensusBytes(snap.geothermalSpots);
	totals[ObjectLayout].bytes = CensusBytes(snap.unitIdToIdx) + CensusBytes(snap.featureIdToIdx);
	totals[ObjectLayout].count = snap.unitIdToIdx.size() + snap.featureIdToIdx.size();

	for (std::size_t i = 0; i < snap.unitCommands.size(); ++i) {
		const auto& command = snap.unitCommands[i];
		auto fingerprint = CensusRow(command.cmdID, command.aiCmdID, command.options, command.tag, command.timeOut);
		for (float param : std::span(snap.unitCommandParams).subspan(command.paramOffset, command.paramCount))
			fingerprint = CensusRow(fingerprint, param);
		Row(Commands, i, fingerprint, sizeof(command) + command.paramCount * sizeof(float));
	}
	for (std::size_t i = 0; i < snap.commandDescriptions.size(); ++i) {
		const auto& desc = snap.commandDescriptions[i];
		auto fingerprint = CensusRow(desc.id, desc.type, desc.queueing, desc.hidden, desc.disabled, desc.showUnique,
			desc.onlyTexture, desc.name, desc.action, desc.iconname, desc.mouseicon, desc.tooltip);
		auto bytes = sizeof(desc) + CensusBytes(desc.params) + CensusStringBytes(desc.name) +
			CensusStringBytes(desc.action) + CensusStringBytes(desc.iconname) + CensusStringBytes(desc.mouseicon) +
			CensusStringBytes(desc.tooltip);
		for (const auto& param : desc.params) {
			fingerprint = CensusRow(fingerprint, param);
			bytes += CensusStringBytes(param);
		}
		Row(Commands, (1ULL << 32) | i, fingerprint, bytes);
	}
	totals[Commands].bytes += CensusBytes(snap.unitCommandDescIndices) + CensusBytes(snap.factoryBuildQueues);

	for (int quad : snap.occupiedUnitQuads) {
		const auto [offset, count] = snap.unitQuadRanges[quad];
		std::uint64_t fingerprint = 0;
		for (auto index : std::span(snap.quadUnitIndices).subspan(offset, count))
			fingerprint = CensusRow(fingerprint, snap.units[index].id);
		Row(Quads, quad, fingerprint, sizeof(quad) + sizeof(snap.unitQuadRanges[quad]) + count * sizeof(std::uint32_t));
	}

	for (const auto& team : snap.teams) {
		const auto [options, optionsBytes] = CensusOptions(team.options);
		const auto text = CensusRow(team.side, team.controllerName, team.luaAI, options);
		Row(TeamText, team.teamId, text, optionsBytes + CensusStringBytes(team.side) +
			CensusStringBytes(team.controllerName) + CensusStringBytes(team.luaAI));
		Row(Teams, team.teamId, CensusRow(team.allyTeam, team.leader, team.isDead, team.gaia, team.hasAI, team.startPos,
			team.metal, team.metalStorage, team.metalPull, team.metalIncome, team.metalExpense, team.metalShare, team.metalSent,
			team.energy, team.energyStorage, team.energyPull, team.energyIncome, team.energyExpense, team.energyShare,
			team.energySent, team.unitCount, team.maxUnits, team.currentStats.frame, text),
			sizeof(team) + CensusBytes(team.finalStats));
		rules(std::span(snap.teamRulesParams).subspan(team.rulesParamOffset, team.rulesParamCount), ownerKey(2, team.teamId));
	}
	for (const auto& player : snap.players) {
		const auto [options, optionsBytes] = CensusOptions(player.options);
		const auto text = CensusRow(player.name, player.country, options);
		Row(PlayerText, player.playerId, text, optionsBytes + CensusStringBytes(player.name) + CensusStringBytes(player.country));
		Row(Players, player.playerId, CensusRow(player.team, player.spectator, player.active, player.cpuUsage, player.ping,
			player.rank, player.desynced, player.isFromDemo, player.controlledUnitId,
			static_cast<const std::bitset<MAX_TEAMS>&>(player.controlledTeams),
			player.currentStats.mousePixels, player.currentStats.mouseClicks, player.currentStats.keyPresses, text),
			sizeof(player));
		rules(std::span(snap.playerRulesParams).subspan(player.rulesParamOffset, player.rulesParamCount), ownerKey(3, player.playerId));
	}
	totals[Players].bytes += CensusBytes(snap.directControlWeapons);
	rules(snap.gameRulesParams, ownerKey(4, 0));
	totals[Rules].bytes = rulesBytes;

	for (const auto& projectile : snap.projectiles)
		Row(Projectiles, projectile.id, CensusRow(projectile.pos, projectile.oldPos, projectile.speed,
			projectile.ttl, projectile.targetType, projectile.targetId, projectile.targetPos), sizeof(projectile));
	totals[Projectiles].bytes += CensusBytes(snap.projIdToIdx);
	if (const auto& draw = snap.projectileDraw) {
		for (std::size_t i = 0; i < draw->records.size(); ++i) {
			const auto& record = draw->records[i];
			// An object copy counts its base class: a lower bound.
			Row(ProjectileDraw, i, CensusRow(record.id, record.pos, record.speed),
				sizeof(record) + sizeof(draw->copies[i]) + (draw->copies[i] != nullptr ? sizeof(CProjectile) : 0));
		}
		for (const auto& arena : draw->arenas)
			totals[ProjectileDraw].bytes += arena.size();
		for (const auto& bin : draw->modelBins)
			totals[ProjectileDraw].bytes += CensusBytes(bin);
		for (const auto& flying : draw->flyingPieces) {
			totals[ProjectileDraw].count += flying.size();
			totals[ProjectileDraw].bytes += CensusBytes(flying);
		}
		totals[ProjectileDraw].count += draw->flashes.size();
		totals[ProjectileDraw].bytes += CensusBytes(draw->flashes) + draw->flashes.size() * sizeof(CGroundFlash);
	}
	for (std::size_t ally = 0; ally < snap.ghostsByAllyTeam.size(); ++ally) {
		const auto& ghosts = snap.ghostsByAllyTeam[ally];
		for (std::size_t i = 0; i < ghosts.size(); ++i) {
			const auto& ghost = ghosts[i];
			Row(Ghosts, (static_cast<std::uint64_t>(ally) << 32) | i,
				CensusRow(ghost.unitId, ghost.model, ghost.pos, ghost.midPos, ghost.team, ghost.palette), sizeof(ghost));
		}
	}
	if (const auto& decals = snap.groundDecals) {
		auto& row = totals[Decals];
		row.count = decals->decals.size();
		if (decals != previousDecals) {
			row.bytes = CensusBytes(decals->decals) + CensusBytes(decals->plates) + CensusBytes(decals->glows);
			row.changed = row.count;
		}
	}
	previousDecals = snap.groundDecals;

	auto& nano = totals[Nano];
	nano.count = snap.nanoParticles.size();
	nano.bytes = wroteNano ? CensusBytes(snap.nanoParticles) : 0;
	nano.changed = snap.nanoParticleGeneration != previousNano ? nano.count : 0;
	previousNano = snap.nanoParticleGeneration;

	auto& marks = totals[MapDraw];
	const auto points = mapDraw.GetNumPoints();
	const auto lines = mapDraw.GetNumLines();
	marks.count = points + lines;
	if (snap.mapDraw != previousMapDraw) {
		marks.changed = marks.count;
		marks.bytes = points * sizeof(CInMapDrawModel::MapPoint) + lines * sizeof(CInMapDrawModel::MapLine);
	}
	previousMapDraw = snap.mapDraw;

	for (const auto& wait : snap.waitCommands) {
		auto fingerprint = CensusRow(wait.stateText);
		for (auto target : wait.targets)
			fingerprint = CensusRow(fingerprint, target);
		// a key is shared by its wait and the units' own timers that follow it
		const std::uint64_t row = (std::uint64_t(std::uint32_t(wait.unit)) << 32) | std::uint32_t(wait.key);
		Row(WaitCommands, row, fingerprint, sizeof(wait) + CensusStringBytes(wait.stateText) + CensusBytes(wait.targets));
	}

	Map(Los, snap.losMap);
	Map(AirLos, snap.airLosMap);
	Map(Radar, snap.radarMap);
	Map(Jammer, snap.jammerMap);
	Map(Sonar, snap.sonarMap);
	Map(SonarJammer, snap.sonarJammerMap);

	static constexpr std::array<std::string_view, CensusStageCount> names{
		"header", "map_draw", "wait_commands", "nano", "def_costs", "alliances", "object_layout",
		"units", "features", "pieces", "weapons", "commands", "quads", "rules", "teams",
		"team_text", "players", "player_text", "ghosts", "decals", "projectile_draw", "projectiles",
		"los", "air_los", "radar", "jammer", "sonar", "sonar_jammer"
	};
	std::string line;
	for (std::size_t i = 0; i < names.size(); ++i) {
		auto& result = totals[i];
		for (const auto& [key, fingerprint] : previous[i])
			result.changed += current[i].find(key) == current[i].end();
		previous[i].swap(current[i]);
		current[i].clear();
		fmt::format_to(std::back_inserter(line), " {}={}/{}/{}/{}", names[i], result.count, result.bytes,
			result.changed, elapsed[i].count());
	}
	LOG("[snapshot-census] frame=%d paused=%d wall_ns=%lld%s", snap.frameNum, static_cast<int>(snap.paused),
		static_cast<long long>(Duration(end - begin).count()), line.c_str());
}

}
