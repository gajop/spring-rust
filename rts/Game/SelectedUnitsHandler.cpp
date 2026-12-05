/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SelectedUnitsHandler.h"
#include "SelectedUnitsAI.h"
#include "Camera.h"
#include "GlobalUnsynced.h"
#include "WaitCommandsAI.h"
#include "Game/Players/Player.h"
#include "Game/Players/PlayerHandler.h"
#include "UI/CommandColors.h"
#include "UI/GuiHandler.h"
#include "UI/TooltipConsole.h"
#include "ExternalAI/EngineOutHandler.h"
#include "ExternalAI/SkirmishAIHandler.h"
#include "Rendering/CommandDrawer.h"
#include "Rendering/LineDrawer.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/GL/RenderBuffers.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/MoveTypes/MoveDefHandler.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Units/UnitToolTipMap.hpp"
#include "Sim/Units/CommandAI/BuilderCAI.h"
#include "Sim/Units/CommandAI/CommandAI.h"
#include "Game/UI/Groups/GroupHandler.h"
#include "Game/UI/Groups/Group.h"
#include "System/Config/ConfigHandler.h"
#include "System/Color.h"
#include "System/EventHandler.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#include "System/StringUtil.h"
#include "Net/Protocol/NetProtocol.h"
#include "System/Net/PackPacket.h"
#include "System/FileSystem/SimpleParser.h"
#include "System/Input/KeyInput.h"
#include "System/Sound/ISound.h"
#include "System/Sound/ISoundChannels.h"

#include <SDL_mouse.h>
#include <SDL_keycode.h>

#include "System/Misc/TracyDefs.h"



CONFIG(bool, BuildIconsFirst).defaultValue(false);
CONFIG(bool, AutoAddBuiltUnitsToFactoryGroup).deprecated(true);
CONFIG(bool, AutoAddBuiltUnitsToSelectedGroup).deprecated(true);

CSelectedUnitsHandler selectedUnitsHandler;



void CSelectedUnitsHandler::Init(unsigned numPlayers)
{
	RECOIL_DETAILED_TRACY_ZONE;
	soundMultiselID = sound->GetDefSoundId("MultiSelect");
	buildIconsFirst = configHandler->GetBool("BuildIconsFirst");

	configHandler->NotifyOnChange(this, {"BuildIconsFirst"});

	netSelected.resize(numPlayers);
}

void CSelectedUnitsHandler::Kill()
{
	RECOIL_DETAILED_TRACY_ZONE;
	configHandler->RemoveObserver(this);
}

void CSelectedUnitsHandler::ConfigNotify(const std::string& key, const std::string& value)
{
	RECOIL_DETAILED_TRACY_ZONE;
	buildIconsFirst = configHandler->GetBool("BuildIconsFirst");
	possibleCommandsChanged = true;
}


bool CSelectedUnitsHandler::IsUnitSelected(const CUnit* unit) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	return (unit != nullptr && selectedUnits.find(unit->id) != selectedUnits.end());
}

bool CSelectedUnitsHandler::IsUnitSelected(const int unitID) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr)
		return (selectedUnits.find(unitID) != selectedUnits.end());
	return (IsUnitSelected(unitHandler.GetUnit(unitID)));
}


void CSelectedUnitsHandler::ToggleBuildIconsFirst()
{
	RECOIL_DETAILED_TRACY_ZONE;
	buildIconsFirst = !buildIconsFirst;
	possibleCommandsChanged = true;
}


CSelectedUnitsHandler::AvailableCommandsStruct CSelectedUnitsHandler::GetAvailableCommands()
{
	RECOIL_DETAILED_TRACY_ZONE;
	possibleCommandsChanged = false;

	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	int commandPage = 1000;
	const auto forEachCommand = [&](const auto& visit) {
		for (const int unitID : selectedUnits) {
			if (snap != nullptr) {
				const auto* u = snap->FindUnit(unitID);
				if (u == nullptr || u->isDead)
					continue;
				commandPage = std::min(commandPage, u->commandPage);
				for (std::uint32_t i = 0; i < u->commandDescCount; ++i)
					visit(snap->commandDescriptions[snap->unitCommandDescIndices[u->commandDescOffset + i]]);
				continue;
			}

			const auto* u = unitHandler.GetUnit(unitID);
			const auto* ai = u->commandAI;
			commandPage = std::min(commandPage, ai->lastSelectedCommandPage);
			for (const auto* description : ai->GetPossibleCommands())
				visit(*description);
		}
	};

	spring::unordered_map<int, bool> available;
	forEachCommand([&](const SCommandDescription& description) {
		available[description.id] = !description.showUnique || selectedUnits.size() == 1;
	});

	AvailableCommandsStruct result;
	for (const bool buildFirst : {buildIconsFirst, !buildIconsFirst}) {
		forEachCommand([&](const SCommandDescription& description) {
			if ((description.id < 0) != buildFirst || !available[description.id])
				return;
			result.commands.push_back(description);
			available[description.id] = false;
		});
	}
	result.commandPage = commandPage;
	return result;
}


void CSelectedUnitsHandler::GiveCommand(const Command& c, bool fromUser)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (gu->spectating && (SimRenderBridge::RenderSnapshotPtr() ? SimRenderBridge::RenderSnapshotPtr()->godMode : gs->godMode) == 0)
		return;
	if (selectedUnits.empty())
		return;

	const int cmdID = c.GetID();

	if (fromUser) {
		// add some statistics
		CPlayer* myPlayer = playerHandler.Player(gu->myPlayerNum);
		PlayerStatistics* myPlayerStats = &myPlayer->currentStats;

		myPlayerStats->numCommands++;

		if (selectedGroup != -1) {
			myPlayerStats->unitCommands += uiGroupHandlers[gu->myTeam].GetGroupSize(selectedGroup);
		} else {
			myPlayerStats->unitCommands += selectedUnits.size();
		}
	}

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		if (cmdID == CMD_GROUPCLEAR) {
			for (const int unitID : selectedUnits) {
				const int oldGid = SimRenderBridge::GetRenderUnitGroup(unitID);
				if (oldGid >= 0 && gu != nullptr && gu->myTeam >= 0 &&
					static_cast<std::size_t>(gu->myTeam) < uiGroupHandlers.size()) {
					if (CGroup* g = uiGroupHandlers[gu->myTeam].GetGroup(oldGid); g != nullptr) {
						g->units.erase(unitID);
						uiGroupHandlers[gu->myTeam].PushGroupChange(oldGid);
					}
					SimRenderBridge::SetRenderUnitGroup(unitID, -1);
					possibleCommandsChanged = true;
				}
			}
			return;
		}
		if (cmdID == CMD_GROUPSELECT) {
			const int gid = SimRenderBridge::GetRenderUnitGroup(*selectedUnits.begin());
			if (gid >= 0)
				SelectGroup(gid);
			return;
		}
		if (cmdID == CMD_GROUPADD) {
			int targetGid = -1;
			for (const int unitID : selectedUnits) {
				const int gid = SimRenderBridge::GetRenderUnitGroup(unitID);
				if (gid >= 0) {
					targetGid = gid;
					possibleCommandsChanged = true;
					break;
				}
			}
			if (targetGid >= 0 && gu != nullptr && gu->myTeam >= 0 &&
				static_cast<std::size_t>(gu->myTeam) < uiGroupHandlers.size()) {
				CGroup* g = uiGroupHandlers[gu->myTeam].GetGroup(targetGid);
				if (g != nullptr) {
					for (const int unitID : selectedUnits) {
						if (SimRenderBridge::GetRenderUnitGroup(unitID) >= 0)
							continue;
						const auto* u = snap->FindUnit(unitID);
						if (u == nullptr || u->team != gu->myTeam || SimRenderBridge::GetRenderUnitNoGroup(u->id, u->noGroup))
							continue;
						g->units.insert(unitID);
						SimRenderBridge::SetRenderUnitGroup(unitID, targetGid);
					}
					uiGroupHandlers[gu->myTeam].PushGroupChange(targetGid);
					SelectGroup(targetGid);
				}
			}
			return;
		}
		if (cmdID == CMD_TIMEWAIT)   { waitCommandsAI.AddTimeWait(c);   return; }
		if (cmdID == CMD_DEATHWAIT)  { waitCommandsAI.AddDeathWait(c);  return; }
		if (cmdID == CMD_SQUADWAIT)  { waitCommandsAI.AddSquadWait(c);  return; }
		if (cmdID == CMD_GATHERWAIT) { waitCommandsAI.AddGatherWait(c); return; }

		SendCommand(c);
		if (!selectedUnits.empty()) {
			if (const auto* u = snap->FindUnit(*selectedUnits.begin()); u != nullptr && u->unitDef != nullptr)
				Channels::UnitReply->PlayRandomSample(u->unitDef->sounds.ok, u->pos, u->speed);
		}
		return;
	}

	if (cmdID == CMD_GROUPCLEAR) {
		for (const int unitID: selectedUnits) {
			CUnit* u = unitHandler.GetUnit(unitID);

			if (u->GetGroup() != nullptr) {
				u->SetGroup(nullptr);
				possibleCommandsChanged = true;
			}
		}
		return;
	}

	if (cmdID == CMD_GROUPSELECT) {
		const CUnit* u = unitHandler.GetUnit(*selectedUnits.begin());
		const CGroup* g = u->GetGroup();

		SelectGroup(g->id);
		return;
	}

	if (cmdID == CMD_GROUPADD) {
		const CGroup* group = nullptr;

		for (const int unitID: selectedUnits) {
			const CUnit* u = unitHandler.GetUnit(unitID);
			const CGroup* g = u->GetGroup();

			if (g != nullptr) {
				group = g;
				possibleCommandsChanged = true;
				break;
			}
		}
		if (group != nullptr) {
			for (const int unitID: selectedUnits) {
				CUnit* u = unitHandler.GetUnit(unitID);
				CGroup* g = nullptr;

				if (u == nullptr) {
					assert(false);
					continue;
				}

				if ((g = u->GetGroup()) != nullptr)
					continue;

				// change group, but do not call SUH::AddUnit while iterating
				// (the unit's id is already present in selectedUnits anyway)
				u->SetGroup(const_cast<CGroup*>(group), false);
			}

			SelectGroup(group->id);
		}

		return;
	}

	if (cmdID == CMD_TIMEWAIT) {
		waitCommandsAI.AddTimeWait(c);
		return;
	}

	if (cmdID == CMD_DEATHWAIT) {
		waitCommandsAI.AddDeathWait(c);
		return;
	}

	if (cmdID == CMD_SQUADWAIT) {
		waitCommandsAI.AddSquadWait(c);
		return;
	}

	if (cmdID == CMD_GATHERWAIT) {
		waitCommandsAI.AddGatherWait(c);
		return;
	}

	SendCommand(c);

	if (!selectedUnits.empty()) {
		const CUnit* u = unitHandler.GetUnit(*selectedUnits.begin());
		const UnitDef* ud = u->unitDef;
		Channels::UnitReply->PlayRandomSample(ud->sounds.ok, u);
	}
}

bool CSelectedUnitsHandler::CanISelectTeam(const CPlayer* myPlayer, int teamID)
{
	RECOIL_DETAILED_TRACY_ZONE;
	/* Not redundant with the check below, because
	 * spectators cannot control the team they view. */
	if (gu->myTeam == teamID)
		return true;

	/* Not redundant with the check above, because
	 * players can control other teams with godmode.
	 * Also, ideally this would be a feature (#567). */
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* player = snapshot->FindPlayer(gu->myPlayerNum);
		if (player != nullptr && player->controlledTeams.Contains(teamID))
			return true;
	} else if (myPlayer->CanControlTeam(teamID)) {
		return true;
	}

	if (gu->spectatingFullSelect)
		return true;

	return false;
}

void CSelectedUnitsHandler::HandleUnitBoxSelection(const float4& planeRight, const float4& planeLeft, const float4& planeTop, const float4& planeBottom)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		int numUnits = 0;
		const SimRenderBridge::UnitSnap* lastUnit = nullptr;
		int minTeam = gu->myTeam;
		int maxTeam = gu->myTeam;
		if (gu->spectatingFullSelect || snap->godMode != 0) {
			minTeam = 0;
			maxTeam = static_cast<int>(snap->teams.size()) - 1;
		}
		for (const auto& u : snap->units) {
			if (u.team < minTeam || u.team > maxTeam || !CanISelectTeam(nullptr, u.team))
				continue;
			const float4 vec(u.midPos, 1.0f);
			if (vec.dot4(planeRight) >= 0.0f || vec.dot4(planeLeft) >= 0.0f ||
				vec.dot4(planeTop) >= 0.0f || vec.dot4(planeBottom) >= 0.0f)
				continue;
			if (KeyInput::GetKeyModState(KMOD_CTRL) && (selectedUnits.find(u.id) != selectedUnits.end())) {
				RemoveUnitSnapshot(u.id);
				continue;
			}
			const bool noSel = SimRenderBridge::GetRenderUnitNoSelect(u.id, u.noSelect);
			AddUnitSnapshot(u.id, noSel);
			if (!noSel) {
				lastUnit = &u;
				numUnits++;
			}
		}
		if (numUnits == 1 && lastUnit != nullptr && lastUnit->unitDef != nullptr) {
			Channels::UnitReply->PlayRandomSample(lastUnit->unitDef->sounds.select, lastUnit->pos, lastUnit->speed);
		} else if (numUnits > 1) {
			Channels::UserInterface->PlaySample(soundMultiselID);
		}
		return;
	}
	CUnit* unit = nullptr;
	const CPlayer* myPlayer = gu->GetMyPlayer();

	int numUnits = 0;
	int minTeam = gu->myTeam;
	int maxTeam = gu->myTeam;

	// any team's units can be *selected*; whether they can
	// be given orders depends on our ability to play god
	if (gu->spectatingFullSelect || gs->godMode != 0) {
		minTeam = 0;
		maxTeam = teamHandler.ActiveTeams() - 1;
	}

	for (int team = minTeam; team <= maxTeam; team++) {
		if (!CanISelectTeam(myPlayer, team))
			continue;

		for (CUnit* u: unitHandler.GetUnitsByTeam(team)) {
			const float4 vec(u->midPos, 1.0f);

			if (vec.dot4(planeRight) >= 0.0f)
				continue;
			if (vec.dot4(planeLeft) >= 0.0f)
				continue;
			if (vec.dot4(planeTop) >= 0.0f)
				continue;
			if (vec.dot4(planeBottom) >= 0.0f)
				continue;

			if (KeyInput::GetKeyModState(KMOD_CTRL) && (selectedUnits.find(u->id) != selectedUnits.end())) {
				RemoveUnit(u);
				continue;
			}

			AddUnit(unit = u);
			numUnits++;
		}
	}

	switch (numUnits) {
		case 0: {
		} break;
		case 1: {
			Channels::UnitReply->PlayRandomSample(unit->unitDef->sounds.select, unit);
		} break;
		default: {
			Channels::UserInterface->PlaySample(soundMultiselID);
		} break;
	}
}


void CSelectedUnitsHandler::HandleSingleUnitClickSelection(CUnit* unit, bool doInViewTest, bool selectType)
{
	RECOIL_DETAILED_TRACY_ZONE;
	//FIXME make modular?
	if (unit == nullptr)
		return;

	const CPlayer* myPlayer = gu->GetMyPlayer();
	if (!CanISelectTeam(myPlayer, unit->team))
		return;

	if (!selectType) {
		if (KeyInput::GetKeyModState(KMOD_CTRL) && (selectedUnits.find(unit->id) != selectedUnits.end())) {
			RemoveUnit(unit);
		} else {
			AddUnit(unit);
		}
	} else {

		// double click, select all units of same type (on screen, unless CTRL is pressed)
		int minTeam = gu->myTeam;
		int maxTeam = gu->myTeam;

		if (gu->spectatingFullSelect || gs->godMode != 0) {
			minTeam = 0;
			maxTeam = teamHandler.ActiveTeams() - 1;
		}

		for (int team = minTeam; team <= maxTeam; team++) {
			if (!CanISelectTeam(myPlayer, team))
				continue;

			for (CUnit* u: unitHandler.GetUnitsByTeam(team)) {
				if (u->unitDef->id != unit->unitDef->id)
					continue;

				if (!doInViewTest || KeyInput::GetKeyModState(KMOD_CTRL) || camera->InView((u)->midPos))
					AddUnit(u);
			}
		}
	}

	Channels::UnitReply->PlayRandomSample(unit->unitDef->sounds.select, unit);
}

int CSelectedUnitsHandler::GetDefaultCmdSnapshot(int hitUnitID, int hitFeatureID)
{
	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	if (snap == nullptr || selectedUnits.empty())
		return CMD_STOP;

	const SimRenderBridge::UnitSnap* snapTargetUnit = (hitUnitID >= 0) ? snap->FindUnit(hitUnitID) : nullptr;
	if (snapTargetUnit != nullptr && snapTargetUnit->isDead)
		snapTargetUnit = nullptr;
	const SimRenderBridge::FeatureSnap* snapTargetFeature = (hitFeatureID >= 0) ? snap->FindFeature(hitFeatureID) : nullptr;
	const bool snapTargetIsEnemy = (snapTargetUnit != nullptr) && !teamHandler.Ally(gu->myAllyTeam, snapTargetUnit->allyTeam);

	auto isBetterLeaderSnap = [&](const UnitDef* newDef, const UnitDef* oldDef) -> bool {
		if (snapTargetUnit != nullptr) {
			if (snapTargetIsEnemy) {
				const bool newCanDamage = newDef->CanDamage();
				const bool oldCanDamage = oldDef->CanDamage();
				if ( newCanDamage && !oldCanDamage) return true;
				if (!newCanDamage &&  oldCanDamage) return false;
				if (snapTargetUnit->unitDef != nullptr && !snapTargetUnit->unitDef->CanDamage()) {
					if ( newDef->canReclaim && !oldDef->canReclaim) return true;
					if (!newDef->canReclaim &&  oldDef->canReclaim) return false;
				}
			} else {
				if (snapTargetUnit->health < snapTargetUnit->maxHealth) {
					if ( newDef->canRepair && !oldDef->canRepair) return true;
					if (!newDef->canRepair &&  oldDef->canRepair) return false;
				}
				const bool newCanLoad = (newDef->transportCapacity > 0);
				const bool oldCanLoad = (oldDef->transportCapacity > 0);
				if ( newCanLoad && !oldCanLoad) return true;
				if (!newCanLoad &&  oldCanLoad) return false;
				if ( newDef->canGuard && !oldDef->canGuard) return true;
				if (!newDef->canGuard &&  oldDef->canGuard) return false;
			}
		} else if (snapTargetFeature != nullptr) {
			if (snapTargetFeature->resurrectUnitDefId >= 0) {
				if ( newDef->canResurrect && !oldDef->canResurrect) return true;
				if (!newDef->canResurrect &&  oldDef->canResurrect) return false;
			}
			if ( newDef->canReclaim && !oldDef->canReclaim) return true;
			if (!newDef->canReclaim &&  oldDef->canReclaim) return false;
		}
		return (newDef->speed > oldDef->speed);
	};

	const SimRenderBridge::UnitSnap* leaderUnit = nullptr;
	const UnitDef* leaderDef = nullptr;
	for (const int unitID : selectedUnits) {
		const auto* testUnit = snap->FindUnit(unitID);
		if (testUnit == nullptr || testUnit->isDead || testUnit->unitDef == nullptr)
			continue;
		const UnitDef* testDef = testUnit->unitDef;
		if (leaderDef == nullptr || (testDef != leaderDef && isBetterLeaderSnap(testDef, leaderDef))) {
			leaderDef = testDef;
			leaderUnit = testUnit;
		}
	}

	int cmd = CMD_STOP;
	if (leaderUnit != nullptr && leaderDef != nullptr) {
		if (leaderUnit->isFactory) {
			if (snapTargetUnit != nullptr && !snapTargetIsEnemy && leaderDef->canGuard)
				cmd = CMD_GUARD;
			else
				cmd = CMD_MOVE;
		} else if (leaderUnit->isBuilder) {
			if (snapTargetUnit != nullptr) {
				if (snapTargetIsEnemy) {
					if (leaderDef->canAttack && leaderUnit->maxRange > 0.0f)
						cmd = CMD_ATTACK;
					else if (leaderDef->canReclaim && snapTargetUnit->unitDef != nullptr && snapTargetUnit->unitDef->reclaimable)
						cmd = CMD_RECLAIM;
					else
						cmd = leaderDef->canmove ? CMD_MOVE : CMD_STOP;
				} else {
					const bool canRepair = leaderDef->canRepair && snapTargetUnit->health < snapTargetUnit->maxHealth;
					const bool canAssist = leaderDef->canAssist && (snapTargetUnit->beingBuilt || snapTargetUnit->isFactory);
					if (canAssist || canRepair)
						cmd = CMD_REPAIR;
					else if (leaderDef->canGuard)
						cmd = CMD_GUARD;
					else
						cmd = leaderDef->canmove ? CMD_MOVE : CMD_STOP;
				}
			} else if (snapTargetFeature != nullptr) {
				if (leaderDef->canResurrect && snapTargetFeature->resurrectUnitDefId >= 0)
					cmd = CMD_RESURRECT;
				else if (leaderDef->canReclaim && snapTargetFeature->featureDef != nullptr && snapTargetFeature->featureDef->reclaimable)
					cmd = CMD_RECLAIM;
				else
					cmd = leaderDef->canmove ? CMD_MOVE : CMD_STOP;
			} else {
				cmd = leaderDef->canmove ? CMD_MOVE : CMD_STOP;
			}
		} else if (leaderDef->IsAirUnit() || leaderDef->canmove) {
			if (snapTargetUnit != nullptr) {
				if (snapTargetIsEnemy) {
					if (leaderDef->canAttack)
						cmd = CMD_ATTACK;
					else
						cmd = CMD_MOVE;
				} else {
					if (leaderDef->canGuard)
						cmd = CMD_GUARD;
					else
						cmd = CMD_MOVE;
				}
			} else {
				cmd = CMD_MOVE;
			}
		} else {
			// Immobile non-factory/non-builder (CCommandAI)
			if (snapTargetUnit != nullptr && snapTargetIsEnemy &&
				(leaderDef->canAttack && (leaderUnit->maxRange > 0.0f || leaderDef->canManualFire))) {
				cmd = CMD_ATTACK;
			} else {
				cmd = CMD_STOP;
			}
		}
	}

	eventHandler.DefaultCommandByID(
		(snapTargetUnit != nullptr) ? snapTargetUnit->id : -1,
		(snapTargetFeature != nullptr) ? snapTargetFeature->id : -1,
		cmd);
	return cmd;
}

void CSelectedUnitsHandler::HandleSingleUnitClickSelectionSnapshot(int unitID, bool doInViewTest, bool selectType)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto* snap = SimRenderBridge::RenderSnapshotPtr();
	if (snap == nullptr || unitID < 0)
		return;
	const auto* unit = snap->FindUnit(unitID);
	if (unit == nullptr || unit->isDead)
		return;

	if (!CanISelectTeam(nullptr, unit->team))
		return;

	if (!selectType) {
		if (KeyInput::GetKeyModState(KMOD_CTRL) && (selectedUnits.find(unit->id) != selectedUnits.end())) {
			RemoveUnitSnapshot(unit->id);
		} else {
			AddUnitSnapshot(unit->id, SimRenderBridge::GetRenderUnitNoSelect(unit->id, unit->noSelect));
		}
	} else {
		for (const auto& u : snap->units) {
			if (u.isDead || u.unitDefId != unit->unitDefId)
				continue;
			if (!CanISelectTeam(nullptr, u.team))
				continue;
			if (!doInViewTest || KeyInput::GetKeyModState(KMOD_CTRL) || camera->InView(u.midPos))
				AddUnitSnapshot(u.id, SimRenderBridge::GetRenderUnitNoSelect(u.id, u.noSelect));
		}
	}

	if (unit->unitDef != nullptr)
		Channels::UnitReply->PlayRandomSample(unit->unitDef->sounds.select, unit->pos, unit->speed);
}



void CSelectedUnitsHandler::AddUnit(CUnit* unit)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (unit == nullptr)
		return;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		if (const auto* u = snap->FindUnit(unit->id))
			AddUnitSnapshot(u->id, SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect));
		return;
	}
	// if unit is being transported, we should not be able to select it
	const CUnit* trans = unit->GetTransporter();

	if (trans != nullptr && trans->unitDef->IsTransportUnit() && !trans->unitDef->isFirePlatform)
		return;

	if (unit->noSelect)
		return;

	if (selectedUnits.insert(unit->id).second) {
		AddDeathDependence(unit, DEPENDENCE_SELECTED);

		selectionChanged = true;
		possibleCommandsChanged = true;

		const CGroup* g = unit->GetGroup();

		if (g == nullptr || g->id != selectedGroup)
			selectedGroup = -1;

		unit->isSelected = true;
	}
}


void CSelectedUnitsHandler::RemoveUnit(CUnit* unit)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (unit == nullptr)
		return;
	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::DeferredRenderAction act;
		act.kind = SimRenderBridge::DeferredRenderAction::Kind::RemoveSelectedUnit;
		act.intArg = unit->id;
		SimRenderBridge::QueueDeferredRenderAction(std::move(act));
		return;
	}
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		RemoveUnitSnapshot(unit->id);
		return;
	}
	if (selectedUnits.erase(unit->id)) {
		DeleteDeathDependence(unit, DEPENDENCE_SELECTED);

		selectionChanged = true;
		possibleCommandsChanged = true;
		selectedGroup = -1;
		unit->isSelected = false;
	}
	assert(!unit->isSelected);
}


void CSelectedUnitsHandler::AddUnitSnapshot(int unitID, bool noSelect)
{
	if (noSelect)
		return;
	if (selectedUnits.insert(unitID).second) {
		selectionChanged = true;
		possibleCommandsChanged = true;
		const int g = SimRenderBridge::GetRenderUnitGroup(unitID);
		if (g < 0 || g != selectedGroup)
			selectedGroup = -1;
	}
}

void CSelectedUnitsHandler::RemoveUnitSnapshot(int unitID)
{
	if (selectedUnits.erase(unitID)) {
		selectionChanged = true;
		possibleCommandsChanged = true;
		selectedGroup = -1;
	}
}

void CSelectedUnitsHandler::ClearSelectedSnapshot()
{
	if (selectedUnits.empty())
		return;
	selectedUnits.clear();
	selectionChanged = true;
	possibleCommandsChanged = true;
	selectedGroup = -1;
}

void CSelectedUnitsHandler::DetachDeathDependencesForOverlap()
{
	for (const int unitID : selectedUnits) {
		if (CUnit* u = unitHandler.GetUnit(unitID); u != nullptr) {
			DeleteDeathDependence(u, DEPENDENCE_SELECTED);
		}
	}
}

void CSelectedUnitsHandler::ClearSelected()
{
	RECOIL_DETAILED_TRACY_ZONE;

	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::DeferredRenderAction act;
		act.kind = SimRenderBridge::DeferredRenderAction::Kind::ClearSelection;
		SimRenderBridge::QueueDeferredRenderAction(std::move(act));
		return;
	}
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		ClearSelectedSnapshot();
		return;
	}

	if (selectedUnits.empty()) {
		return;
	}

	for (const int unitID: selectedUnits) {
		CUnit* u = unitHandler.GetUnit(unitID);

		// not possible unless ::RemoveUnit is not called when it should
		if (u == nullptr) {
			assert(false);
			continue;
		}

		u->isSelected = false;
		DeleteDeathDependence(u, DEPENDENCE_SELECTED);
	}

	selectedUnits.clear();
	selectionChanged = true;
	possibleCommandsChanged = true;
	selectedGroup = -1;
}


void CSelectedUnitsHandler::SetGroup(CGroup* group, bool autoSelect)
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (const int unitID: selectedUnits) {
		CUnit* u = unitHandler.GetUnit(unitID);

		if (u == nullptr)
			continue;

		u->SetGroup(group, autoSelect);
	}
}


void CSelectedUnitsHandler::SelectGroup(int num)
{
	RECOIL_DETAILED_TRACY_ZONE;
	ClearSelected();
	selectedGroup = num;
	CGroup* group = uiGroupHandlers[gu->myTeam].GetGroup(num);
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		if (group != nullptr) {
			for (const int unitID : group->units) {
				if (const auto* u = snap->FindUnit(unitID); u != nullptr) {
					const bool noSel = SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect);
					if (!noSel)
						selectedUnits.insert(u->id);
				}
			}
		}
		if (!selectedUnits.empty()) {
			selectionChanged = true;
			possibleCommandsChanged = true;
		}
		return;
	}

	for (const int unitID: group->units) {
		CUnit* u = unitHandler.GetUnit(unitID);

		if (!u->noSelect) {
			u->isSelected = true;
			selectedUnits.insert(u->id);
			AddDeathDependence(u, DEPENDENCE_SELECTED);
		}
	}

	if (!selectedUnits.empty()) {
		// if ClearSelected changed anything then it already set these.
		selectionChanged = true;
		possibleCommandsChanged = true;
	}
}


void CSelectedUnitsHandler::SelectUnits(const std::string& line)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (const std::string& arg : CSimpleParser::Tokenize(line, 0)) {
			if (arg == "clear") {
				ClearSelectedSnapshot();
			} else if ((arg[0] == '+') || (arg[0] == '-')) {
				char* endPtr;
				const char* startPtr = arg.c_str() + 1;
				const int unitIndex = strtol(startPtr, &endPtr, 10);
				if (endPtr == startPtr)
					continue;
				const auto* u = snap->FindUnit(unitIndex);
				if (u == nullptr || u->isDead)
					continue;
				if (!gu->spectatingFullSelect && (u->team != gu->myTeam))
					continue;
				if (arg[0] == '+') {
					AddUnitSnapshot(u->id, SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect));
				} else {
					RemoveUnitSnapshot(u->id);
				}
			}
		}
		return;
	}
	for (const std::string& arg : CSimpleParser::Tokenize(line, 0)) {
		if (arg == "clear") {
			selectedUnitsHandler.ClearSelected();
		} else if ((arg[0] == '+') || (arg[0] == '-')) {
			char* endPtr;
			const char* startPtr = arg.c_str() + 1;
			const int unitIndex = strtol(startPtr, &endPtr, 10);
			if (endPtr == startPtr)
				continue; // bad number

			if ((unitIndex < 0) || (static_cast<unsigned int>(unitIndex) >= unitHandler.MaxUnits()))
				continue; // bad index

			CUnit* unit = unitHandler.GetUnit(unitIndex);
			if (unit == nullptr)
				continue;

			if (!gu->spectatingFullSelect && (unit->team != gu->myTeam))
				continue; // not mine to select

			// perform the selection
			if (arg[0] == '+') {
				AddUnit(unit);
			} else {
				RemoveUnit(unit);
			}
		}
	}
}


void CSelectedUnitsHandler::SelectCycle(const std::string& command)
{
	RECOIL_DETAILED_TRACY_ZONE;
	static spring::unordered_set<int> unitIDs;
	static int lastID = -1;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		if (command == "restore") {
			ClearSelectedSnapshot();
			for (const int unitID : unitIDs) {
				if (const auto* u = snap->FindUnit(unitID); u != nullptr && !u->isDead)
					AddUnitSnapshot(u->id, SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect));
			}
			return;
		}
		if (selectedUnits.size() >= 2) {
			unitIDs.clear();
			for (const int unitID : selectedUnits) {
				if (const auto* u = snap->FindUnit(unitID); u != nullptr && !u->isDead)
					unitIDs.insert(u->id);
			}
			ClearSelectedSnapshot();
			if (!unitIDs.empty()) {
				lastID = *unitIDs.begin();
				if (const auto* u = snap->FindUnit(lastID); u != nullptr)
					AddUnitSnapshot(u->id, SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect));
			}
			return;
		}
		spring::unordered_set<int> tmpSet;
		for (const int unitID : unitIDs) {
			if (const auto* u = snap->FindUnit(unitID); u != nullptr && !u->isDead)
				tmpSet.insert(unitID);
		}
		unitIDs = std::move(tmpSet);
		if (lastID >= 0 && snap->FindUnit(lastID) == nullptr)
			lastID = -1;
		ClearSelectedSnapshot();
		if (unitIDs.empty())
			return;
		auto fit = unitIDs.find(lastID);
		if (fit == unitIDs.end() || (++fit) == unitIDs.end())
			lastID = *unitIDs.begin();
		else
			lastID = *fit;
		if (const auto* u = snap->FindUnit(lastID); u != nullptr)
			AddUnitSnapshot(u->id, SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect));
		return;
	}

	if (command == "restore") {
		ClearSelected();

		for (const int unitID: unitIDs) {
			CUnit* unit = unitHandler.GetUnit(unitID);

			if (unit == nullptr)
				continue;

			AddUnit(unit);
		}

		return;
	}

	if (selectedUnits.size() >= 2) {
		// assign the cycle units
		unitIDs.clear();

		for (const int unitID: selectedUnits) {
			const CUnit* u = unitHandler.GetUnit(unitID);
			unitIDs.insert(u->id);
		}

		ClearSelected();
		AddUnit(unitHandler.GetUnit(lastID = *unitIDs.begin()));
		return;
	}

	// clean the list
	spring::unordered_set<int> tmpSet;
	for (const int unitID: unitIDs) {
		if (unitHandler.GetUnit(unitID) == nullptr)
			continue;
		tmpSet.insert(unitID);
	}

	unitIDs = std::move(tmpSet);

	if ((lastID >= 0) && (unitHandler.GetUnit(lastID) == nullptr))
		lastID = -1;

	// selectedUnits size is 0 or 1
	ClearSelected();

	if (unitIDs.empty())
		return;

	auto fit = unitIDs.find(lastID);

	if (fit == unitIDs.end()) {
		AddUnit(unitHandler.GetUnit(lastID = *unitIDs.begin()));
		return;
	}

	if ((++fit) != unitIDs.end()) {
		AddUnit(unitHandler.GetUnit(lastID = *fit));
		return;
	}

	AddUnit(unitHandler.GetUnit(lastID = *unitIDs.begin()));
}


namespace {
struct SelectionFootprint {
	float3 pos;
	int unitX;
	int unitZ;
	int moveX;
	int moveZ;
};

std::vector<SelectionFootprint> snapshotSelection;

SelectionFootprint GetSelectionFootprint(const CUnit& unit)
{
	const int x = (unit.xsize * SQUARE_SIZE) >> 1;
	const int z = (unit.zsize * SQUARE_SIZE) >> 1;
	return {unit.drawPos, x, z,
		unit.moveDef != nullptr ? (unit.moveDef->xsize * SQUARE_SIZE) >> 1 : x,
		unit.moveDef != nullptr ? (unit.moveDef->zsize * SQUARE_SIZE) >> 1 : z};
}
}

void CSelectedUnitsHandler::CaptureDraw()
{
	snapshotSelection.clear();
	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	assert(snapshot != nullptr);
	const auto* unitSet = &selectedUnits;
	if (selectedGroup != -1) {
		if (const auto* group = uiGroupHandlers[gu->myTeam].GetGroup(selectedGroup))
			unitSet = &group->units;
	}
	for (int id : *unitSet) {
		if (const auto* unit = snapshot->FindUnit(id); unit != nullptr && !unit->isIcon && !unit->isDead) {
			constexpr int halfSquare = SQUARE_SIZE / 2;
			snapshotSelection.push_back({unit->drawPos, unit->footprint.x * halfSquare, unit->footprint.y * halfSquare,
				unit->moveFootprint.x * halfSquare, unit->moveFootprint.y * halfSquare});
		}
	}
}

void CSelectedUnitsHandler::Draw()
{
	RECOIL_DETAILED_TRACY_ZONE;
	glDisable(GL_TEXTURE_2D);
	glDepthMask(false);
	glDisable(GL_DEPTH_TEST);
	glEnable(GL_BLEND); // for line smoothing
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
	glLineWidth(cmdColors.UnitBoxLineWidth());

	SColor color1(cmdColors.unitBox);
	SColor color2(cmdColors.unitBox);
	color2.r = 255 - color2.r;
	color2.g = 255 - color2.g;
	color2.b = 255 - color2.b;

	if (color1.a > 0) {
		auto& rb = RenderBuffer::GetTypedRenderBuffer<VA_TYPE_C>();
		const auto emit = [&](const SelectionFootprint& footprint) {
			const auto addBox = [&](int x, int z, SColor color) {
				const float3& pos = footprint.pos;
				rb.AddQuadLines(
					{pos + float3(x, 0, z), color},
					{pos + float3(-x, 0, z), color},
					{pos + float3(-x, 0, -z), color},
					{pos + float3(x, 0, -z), color}
				);
			};
			addBox(footprint.unitX, footprint.unitZ, color1);
			if (globalRendering->drawDebug && (footprint.unitX != footprint.moveX || footprint.unitZ != footprint.moveZ))
				addBox(footprint.moveX, footprint.moveZ, color2);
		};
		if (SimRenderBridge::IsDrawingWorld()) {
			for (const auto& footprint : snapshotSelection)
				emit(footprint);
		} else {
			const auto* unitSet = &selectedUnits;
			if (selectedGroup != -1)
				unitSet = &uiGroupHandlers[gu->myTeam].GetGroup(selectedGroup)->units;
			for (int id : *unitSet) {
				const auto* unit = unitHandler.GetUnit(id);
				if (unit != nullptr && !unit->GetIsIcon() && IsUnitSelected(unit))
					emit(GetSelectionFootprint(*unit));
			}
		}

		auto& shader = rb.GetShader();
		shader.Enable();
		//shader.SetUniformMatrix4x4("transformMatrix", false, camera->GetViewProjectionMatrix().m);
		//glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadMatrixf(camera->GetViewMatrix());
		//glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadMatrixf(camera->GetProjectionMatrix());

		rb.DrawElements(GL_LINES);

		///*glMatrixMode(GL_PROJECTION);*/ glPopMatrix();
		//glMatrixMode(GL_MODELVIEW);      glPopMatrix();

		shader.Disable();
	}

	glLineWidth(1.0f);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(true);
	glEnable(GL_TEXTURE_2D);
}


void CSelectedUnitsHandler::DependentDied(CObject* o)
{
	RECOIL_DETAILED_TRACY_ZONE;
	selectedUnits.erase(static_cast<CUnit*>(o)->id);

	selectionChanged = true;
	possibleCommandsChanged = true;
}


// handles NETMSG_SELECT's
void CSelectedUnitsHandler::NetSelect(std::vector<int>& s, int playerId)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unsigned(playerId) < netSelected.size());
	netSelected[playerId] = s;
}

// handles NETMSG_COMMAND's
void CSelectedUnitsHandler::NetOrder(Command& c, int playerId)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unsigned(playerId) < netSelected.size());

	if (netSelected[playerId].empty())
		return;

	selectedUnitsAI.GiveCommandNet(c, playerId);
	eoh->PlayerCommandGiven(netSelected[playerId], c, playerId);
}

void CSelectedUnitsHandler::ClearNetSelect(int playerId)
{
	RECOIL_DETAILED_TRACY_ZONE;
	netSelected[playerId].clear();
}

// handles NETMSG_AICOMMAND{S}'s sent by AICallback / LuaUnsyncedCtrl (!)
void CSelectedUnitsHandler::AINetOrder(int unitID, int aiTeamID, int playerID, const Command& c)
{
	RECOIL_DETAILED_TRACY_ZONE;
	CUnit* unit = unitHandler.GetUnit(unitID);

	if (unit == nullptr)
		return;

	const CPlayer* player = playerHandler.Player(playerID);

	if (player == nullptr)
		return;

	// no warning; will result in false bug reports due to latency between
	// time of giving valid orders on units which then change team through
	// e.g. LuaRules
	// AI's are hosted by players, but do not have any Player representation
	// themselves and should not be automatically controllable by their host
	// on the other hand they should always be able to control their OWN team
	if ((aiTeamID == MAX_TEAMS && !player->CanControlTeam(unit->team)) || (aiTeamID != MAX_TEAMS && aiTeamID != unit->team))
		return;

	// always pulled from net, synced command by definition
	// (fromSynced determines whether CMD_UNLOAD_UNITS uses
	// synced or unsynced randomized position sampling, etc)
	unit->commandAI->GiveCommand(c, playerID, true, false);
}


/******************************************************************************/
//
//  GetDefaultCmd() and friends
//

static bool targetIsEnemy = false;
static const CUnit* targetUnit = nullptr;
static const CFeature* targetFeature = nullptr;


static inline bool IsBetterLeader(const UnitDef* newDef, const UnitDef* oldDef)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// There is a lot more that could be done here to make better
	// selections, but the users may prefer simplicity over smarts.

	if (targetUnit != nullptr) {
		if (targetIsEnemy) {
			const bool newCanDamage = newDef->CanDamage();
			const bool oldCanDamage = oldDef->CanDamage();

			if ( newCanDamage && !oldCanDamage)
				return true;
			if (!newCanDamage &&  oldCanDamage)
				return false;
			if (!targetUnit->unitDef->CanDamage()) {
				if ( newDef->canReclaim && !oldDef->canReclaim)
					return true;
				if (!newDef->canReclaim &&  oldDef->canReclaim)
					return false;
			}
		} else { // targetIsAlly
			if (targetUnit->health < targetUnit->maxHealth) {
				if ( newDef->canRepair && !oldDef->canRepair)
					return true;
				if (!newDef->canRepair &&  oldDef->canRepair)
					return false;
			}

			const bool newCanLoad = (newDef->transportCapacity > 0);
			const bool oldCanLoad = (oldDef->transportCapacity > 0);

			if ( newCanLoad && !oldCanLoad)
				return true;
			if (!newCanLoad &&  oldCanLoad)
				return false;
			if ( newDef->canGuard && !oldDef->canGuard)
				return true;
			if (!newDef->canGuard &&  oldDef->canGuard)
				return false;
		}
	}
	else if (targetFeature != nullptr) {
		if (targetFeature->udef != nullptr) {
			if ( newDef->canResurrect && !oldDef->canResurrect)
				return true;
			if (!newDef->canResurrect &&  oldDef->canResurrect)
				return false;
		}
		if ( newDef->canReclaim && !oldDef->canReclaim)
			return true;
		if (!newDef->canReclaim &&  oldDef->canReclaim)
			return false;
	}

	return (newDef->speed > oldDef->speed); // CMD_MOVE?
}


// CALLINFO:
// DrawMapStuff --> CGuiHandler::GetDefaultCommand --> GetDefaultCmd
// CMouseHandler::DrawCursor --> DrawCentroidCursor --> CGuiHandler::GetDefaultCommand --> GetDefaultCmd
// LuaUnsyncedRead::GetDefaultCommand --> CGuiHandler::GetDefaultCommand --> GetDefaultCmd
int CSelectedUnitsHandler::GetDefaultCmd(const CUnit* unit, const CFeature* feature)
{
	RECOIL_DETAILED_TRACY_ZONE;
	// return the default if there are no units selected
	if (selectedUnits.empty() || SimRenderBridge::RenderSnapshotPtr() != nullptr)
		return CMD_STOP;

	// setup the locals for IsBetterLeader()
	targetUnit = unit;
	targetFeature = feature;

	if (targetUnit != nullptr)
		targetIsEnemy = !teamHandler.Ally(gu->myAllyTeam, targetUnit->allyteam);

	// find the best leader to pick the command
	const CUnit* leaderUnit = unitHandler.GetUnit(*selectedUnits.begin());
	const UnitDef* leaderDef = leaderUnit->unitDef;

	for (const int unitID: selectedUnits) {
		const CUnit* testUnit = unitHandler.GetUnit(unitID);
		const UnitDef* testDef = testUnit->unitDef;

		if (testDef == leaderDef)
			continue;

		if (!IsBetterLeader(testDef, leaderDef))
			continue;

		leaderDef = testDef;
		leaderUnit = testUnit;
	}

	int cmd = leaderUnit->commandAI->GetDefaultCmd(unit, feature);
	eventHandler.DefaultCommand(unit, feature, cmd);
	return cmd;
}


/******************************************************************************/

void CSelectedUnitsHandler::PossibleCommandChange(CUnit* sender)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (SimRenderBridge::IsSimThread()) {
		SimRenderBridge::DeferredRenderAction act;
		act.kind = SimRenderBridge::DeferredRenderAction::Kind::PossibleCommandChange;
		act.intArg = (sender != nullptr) ? sender->id : -1;
		SimRenderBridge::QueueDeferredRenderAction(std::move(act));
		return;
	}
	possibleCommandsChanged |= (sender == nullptr || selectedUnits.find(sender->id) != selectedUnits.end());
}

// CALLINFO:
// CGame::Draw --> DrawCommands
// CMiniMap::DrawForReal --> DrawCommands
void CSelectedUnitsHandler::DrawCommands()
{
	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	const bool capture = commandDrawer->IsCapturing();
	lineDrawer.Configure(cmdColors.UseColorRestarts(),
	                     cmdColors.UseRestartColor(),
	                     cmdColors.restart,
	                     cmdColors.RestartAlpha());
	lineDrawer.SetupLineStipple();

	if (!capture) {
		glDisable(GL_TEXTURE_2D);
		glDisable(GL_DEPTH_TEST);
		glEnable(GL_BLEND);
		glBlendFunc((GLenum) cmdColors.QueuedBlendSrc(), (GLenum) cmdColors.QueuedBlendDst());
		glLineWidth(cmdColors.QueuedLineWidth());
	}

	if (snapshot != nullptr) {
		const auto* unitSet = &selectedUnits;
		if (selectedGroup != -1) {
			if (const auto* group = uiGroupHandlers[gu->myTeam].GetGroup(selectedGroup))
				unitSet = &group->units;
		}
		for (int id : *unitSet) {
			if (const auto* unit = snapshot->FindUnit(id))
				commandDrawer->Draw(*snapshot, *unit);
		}
	} else if (selectedGroup != -1) {
		const auto& groupHandler = uiGroupHandlers[gu->myTeam];
		const auto& groupUnits = groupHandler.GetGroup(selectedGroup)->units;

		for (const int unitID: groupUnits) {
			if (const auto* unit = unitHandler.GetUnit(unitID); unit != nullptr && unit->commandAI != nullptr)
				commandDrawer->Draw(unit->commandAI);
		}
	} else {
		for (const int unitID: selectedUnits) {
			if (const auto* unit = unitHandler.GetUnit(unitID); unit != nullptr && unit->commandAI != nullptr)
				commandDrawer->Draw(unit->commandAI);
		}
	}

	// draw the commands from AIs
	waitCommandsAI.DrawCommands();

	if (!capture) {
		glLineWidth(1.0f);
		glEnable(GL_DEPTH_TEST);
	}
}


// CALLINFO:
// CTooltipConsole::Draw --> CMouseHandler::GetCurrentTooltip
// LuaUnsyncedRead::GetCurrentTooltip --> CMouseHandler::GetCurrentTooltip
// CMouseHandler::GetCurrentTooltip --> CMiniMap::GetToolTip --> GetTooltip
// CMouseHandler::GetCurrentTooltip --> GetTooltip
std::string CSelectedUnitsHandler::GetTooltip()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr)
		return {};
	std::string s;

	{
		if (selectedUnits.empty())
			return s;

		const CUnit* unit = unitHandler.GetUnit(*selectedUnits.begin());
		const CTeam* team = nullptr;

		// show the player name instead of unit name if it has FBI tag showPlayerName
		if (unit->unitDef->showPlayerName) {
			team = teamHandler.Team(unit->team);
			s = team->GetControllerName();
		} else {
			s = unitToolTipMap.Get(unit->id);
		}
	}

	const std::string custom = eventHandler.WorldTooltip(nullptr, nullptr, nullptr);
	if (!custom.empty())
		return custom;

	{
		#define NO_TEAM -32
		#define MULTI_TEAM -64
		int ctrlTeam = NO_TEAM;

		SUnitStats stats;

		for (const int unitID: selectedUnits) {
			const CUnit* unit = unitHandler.GetUnit(unitID);
			stats.AddUnit(unit, false);

			if (ctrlTeam == NO_TEAM) {
				ctrlTeam = unit->team;
			} else if (ctrlTeam != unit->team) {
				ctrlTeam = MULTI_TEAM;
			}
		}

		s += CTooltipConsole::MakeUnitStatsString(stats);

		const char* ctrlName = "";

		if (ctrlTeam == MULTI_TEAM) {
			ctrlName = "(Multiple teams)";
		} else if (ctrlTeam != NO_TEAM) {
			ctrlName = teamHandler.Team(ctrlTeam)->GetControllerName();
		}

		s += "\n\xff\xff\xff\xff";
		s += ctrlName;
		return s;
	}
}


void CSelectedUnitsHandler::SetCommandPage(int page)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr)
		return;
	for (const int unitID: selectedUnits) {
		CUnit* u = unitHandler.GetUnit(unitID);
		CCommandAI* c = u->commandAI;
		c->lastSelectedCommandPage = page;
	}
}



void CSelectedUnitsHandler::SendCommand(const Command& c)
{
	RECOIL_DETAILED_TRACY_ZONE;
	SendSelect();
	clientNet->Send(CBaseNetProtocol::Get().SendCommand(gu->myPlayerNum, c.GetID(), c.GetTimeOut(), c.GetOpts(), c.GetNumParams(), c.GetParams()));
}

void CSelectedUnitsHandler::SendSelect()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (selectionChanged) {
		// send new selection; first gather unit IDs
		selectedUnitIDs.clear();
		selectedUnitIDs.resize(selectedUnits.size(), 0);

		std::copy(selectedUnits.begin(), selectedUnits.end(), selectedUnitIDs.begin());

		clientNet->Send(CBaseNetProtocol::Get().SendSelect(gu->myPlayerNum, selectedUnitIDs));
		selectionChanged = false;
	}
}


// despite the NETMSG_AICOMMANDS packet-id, this only services LuaUnsyncedCtrl
void CSelectedUnitsHandler::SendCommandsToUnits(const std::vector<int>& unitIDs, const std::vector<Command>& commands, bool pairwise)
{
	// do not waste bandwidth (units can be selected
	// by any spectator, but not given orders without
	// god-mode)
	// note: clients verify this every NETMSG_SELECT
	if (gu->spectating && (SimRenderBridge::RenderSnapshotPtr() ? SimRenderBridge::RenderSnapshotPtr()->godMode : gs->godMode) == 0)
		return;

	const unsigned unitIDCount  = unitIDs.size();
	const unsigned commandCount = commands.size();

	if ((unitIDCount == 0) || (commandCount == 0))
		return;

	uint32_t totalParams = 0;

	// if all commands share the same ID / options / number of parameters,
	// insert only these values into the packet to save a bit of bandwidth
	int32_t refCmdID = commands[0].GetID();
	uint8_t refCmdOpts = commands[0].GetOpts();
	int32_t refCmdSize = commands[0].GetNumParams();

	for (unsigned int c = 0; c < commandCount; c++) {
		totalParams += commands[c].GetNumParams();

		if (refCmdID != 0 && refCmdID != commands[c].GetID())
			refCmdID = 0;
		if (refCmdOpts != 0xFF && refCmdOpts != commands[c].GetOpts())
			refCmdOpts = 0xFF;
		if (refCmdSize != 0xFFFF && refCmdSize != commands[c].GetNumParams())
			refCmdSize = 0xFFFF;
	}

	unsigned int optBytesPerCmd = 0;
	unsigned int totalPacketLen = 0;

	// optional data per command (cmdID, cmdOpts, #cmdParams)
	optBytesPerCmd += (sizeof(uint32_t) * (refCmdID   == 0     ));
	optBytesPerCmd += (sizeof(uint8_t ) * (refCmdOpts == 0xFF  ));
	optBytesPerCmd += (sizeof(uint16_t) * (refCmdSize == 0xFFFF));

	// msg type, msg size
	totalPacketLen += (sizeof(uint8_t) + sizeof(static_cast<uint16_t>(totalPacketLen)));
	// player ID, AI ID, pairwise
	totalPacketLen += (sizeof(uint8_t) * 3);
	totalPacketLen += (
		sizeof(static_cast<uint32_t>(refCmdID  )) +
		sizeof(static_cast<uint8_t >(refCmdOpts)) +
		sizeof(static_cast<uint16_t>(refCmdSize))
	);

	totalPacketLen += sizeof(static_cast<uint16_t>(unitIDCount));
	totalPacketLen += (unitIDCount * sizeof(uint16_t));

	totalPacketLen += sizeof(static_cast<uint16_t>(commandCount));
	totalPacketLen += (commandCount * optBytesPerCmd);
	totalPacketLen += (totalParams * sizeof(float)); // params are floats

	if (totalPacketLen > 8192) {
		LOG_L(L_WARNING, "[%s] discarded oversized (len=%i) NETMSG_AICOMMANDS packet", __func__, totalPacketLen);
		return; // do not send oversized packets
	}

	netcode::PackPacket* packet = new netcode::PackPacket(totalPacketLen);
	*packet << static_cast<uint8_t >(NETMSG_AICOMMANDS)
	        << static_cast<uint16_t>(totalPacketLen)

	        << static_cast<uint8_t>(gu->myPlayerNum)
	        << static_cast<uint8_t>(MAX_AIS)
	        // << static_cast<uint8_t>(MAX_TEAMS)

	        << static_cast<uint8_t >(pairwise)
	        << static_cast<uint32_t>(refCmdID)
	        << static_cast<uint8_t >(refCmdOpts)
	        << static_cast<uint16_t>(refCmdSize);

	// NOTE: does not check for invalid unitIDs
	*packet << static_cast<uint16_t>(unitIDCount);
	for (const int unitID: unitIDs) {
		*packet << static_cast<int16_t>(unitID);
	}

	*packet << static_cast<uint16_t>(commandCount);

	for (unsigned int i = 0; i < commandCount; ++i) {
		const Command& cmd = commands[i];

		if (refCmdID == 0)
			*packet << static_cast<uint32_t>(cmd.GetID());
		if (refCmdOpts == 0xFF)
			*packet << static_cast<uint8_t>(cmd.GetOpts());
		if (refCmdSize == 0xFFFF)
			*packet << static_cast<uint16_t>(cmd.GetNumParams());

		for (unsigned int j = 0, n = cmd.GetNumParams(); j < n; j++) {
			*packet << cmd.GetParam(j);
		}
	}

	clientNet->Send(std::shared_ptr<netcode::RawPacket>(packet));
}
