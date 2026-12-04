/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */


#include "UnitTracker.h"
#include "Game/Camera/FPSController.h"
#include "Game/CameraHandler.h"
#include "Game/Camera.h"
#include "Game/SelectedUnitsHandler.h"
#include "Game/GlobalUnsynced.h"
#include "Map/Ground.h"
#include "Rendering/GlobalRendering.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/LosHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "System/Config/ConfigHandler.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#include "System/SpringMath.h"

#include "System/Misc/TracyDefs.h"


CUnitTracker unitTracker;


const char* CUnitTracker::modeNames[TrackModeCount] = {
	"Single",
	"Average",
	"Extents"
};

bool IsInvalidUnitForSelection(int unitID) {
	RECOIL_DETAILED_TRACY_ZONE;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = snap->FindUnit(unitID);
		if (u == nullptr || u->isDead)
			return true;
		const int myAt = gu->myAllyTeam;
		const std::uint64_t myBit = (myAt >= 0 && myAt < 64) ? (1ull << myAt) : 0ull;
		const bool globalLos = (u->allyTeam >= 0 && static_cast<std::size_t>(u->allyTeam) < snap->globalLos.size()) && snap->globalLos[u->allyTeam];
		const bool canSeeAndSelect =
			(globalLos || (gu->spectating && gu->spectatingFullView) ||
			(((u->inLosMask | u->contraRadarMask) & myBit) != 0)) &&
			selectedUnitsHandler.CanISelectTeam(gu->GetMyPlayer(), u->team);
		return !canSeeAndSelect;
	}
	CUnit* u = unitHandler.GetUnit(unitID);
	if (!u)
		return true;

	const bool canSeeAndSelect =
		(losHandler->GetGlobalLOS(u->allyteam) ||
		(gu->spectating && gu->spectatingFullView) ||
		(u->losStatus[gu->myAllyTeam] & (LOS_INLOS | LOS_CONTRADAR)) != 0) &&
		selectedUnitsHandler.CanISelectTeam(gu->GetMyPlayer(), u->team);

	return !canSeeAndSelect;
};


void CUnitTracker::Disable()
{
	RECOIL_DETAILED_TRACY_ZONE;
	smoothedRight = RgtVector;
	enabled = false;
}


int CUnitTracker::GetMode() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	return trackMode;
}


void CUnitTracker::IncMode()
{
	RECOIL_DETAILED_TRACY_ZONE;
	trackMode = (trackMode + 1) % TrackModeCount;
	LOG("TrackMode: %s", modeNames[trackMode]);
}


void CUnitTracker::SetMode(int mode)
{
	RECOIL_DETAILED_TRACY_ZONE;
	trackMode = std::clamp(mode, 0, TrackModeCount - 1);
	LOG("TrackMode: %s", modeNames[trackMode]);
}


/******************************************************************************/

void CUnitTracker::TrackUnits(const std::vector<int>& unitIDs)
{
	RECOIL_DETAILED_TRACY_ZONE;
	trackedUnitIDs.clear();

	for (const int unitID: unitIDs) {
		if (!IsInvalidUnitForSelection(unitID))
			trackedUnitIDs.insert(unitID);
	}

	if (trackedUnitIDs.empty()) {
		Disable();
		return;
	}

	smoothedRight = RgtVector;
	trackUnit = *trackedUnitIDs.begin();
	enabled = true;
}

void CUnitTracker::Track(std::vector<int>&& unitIDs)
{
	RECOIL_DETAILED_TRACY_ZONE;
	std::erase_if(unitIDs, IsInvalidUnitForSelection);

	if (!unitIDs.empty())
		selectedUnitsHandler.ClearSelected();

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (int unitID : unitIDs) {
			if (const auto* u = snap->FindUnit(unitID); u != nullptr && !u->isDead)
				selectedUnitsHandler.AddUnitSnapshot(u->id, SimRenderBridge::GetRenderUnitNoSelect(u->id, u->noSelect));
		}
	} else {
		for (int unitID : unitIDs) {
			selectedUnitsHandler.AddUnit(unitHandler.GetUnit(unitID));
		}
	}

	const auto& su = selectedUnitsHandler.selectedUnits;

	CleanTrackGroup();

	if (trackedUnitIDs.empty()) {
		if (su.empty()) {
			Disable();
		} else {
			MakeTrackGroup();
			trackUnit = *trackedUnitIDs.begin();
			enabled = true;
		}

		return;
	}

	if (!su.empty())
		MakeTrackGroup();

	if (trackedUnitIDs.find(trackUnit) == trackedUnitIDs.end()) {
		trackUnit = *trackedUnitIDs.begin();
		enabled = true;
		return;
	}

	if (enabled) {
		if (trackMode != TrackSingle) {
			trackMode = TrackSingle;
			LOG("TrackMode: %s", modeNames[TrackSingle]);
		}
		NextUnit();
		return;
	}

	enabled = true;
}


void CUnitTracker::MakeTrackGroup()
{
	RECOIL_DETAILED_TRACY_ZONE;
	smoothedRight = RgtVector;
	trackedUnitIDs.clear();

	for (const int unitID: selectedUnitsHandler.selectedUnits) {
		trackedUnitIDs.insert(unitID);
	}
}

void CUnitTracker::CleanTrackGroup()
{
	RECOIL_DETAILED_TRACY_ZONE;
	invalidUnitIDs.clear();
	invalidUnitIDs.reserve(trackedUnitIDs.size());

	for (const int unitID: trackedUnitIDs) {
		if (IsInvalidUnitForSelection(unitID))
			invalidUnitIDs.push_back(unitID);
	}

	for (const int invalidUnitID : invalidUnitIDs) {
		trackedUnitIDs.erase(invalidUnitID);
	}

	if (trackedUnitIDs.empty()) {
		Disable();
		return;
	}

	// reset trackUnit if it was erased above
	if (trackedUnitIDs.find(trackUnit) != trackedUnitIDs.end())
		return;

	trackUnit = *trackedUnitIDs.begin();
}


void CUnitTracker::NextUnit()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (trackedUnitIDs.empty())
		return;

	auto it = trackedUnitIDs.find(trackUnit);

	if (it == trackedUnitIDs.end()) {
		trackUnit = *trackedUnitIDs.begin();
		return;
	}

	if ((++it) == trackedUnitIDs.end()) {
		trackUnit = *trackedUnitIDs.begin();
		Disable();
	} else {
		trackUnit = *it;
	}
}


CUnit* CUnitTracker::GetTrackUnit()
{
	RECOIL_DETAILED_TRACY_ZONE;
	CleanTrackGroup();

	if (trackedUnitIDs.empty()) {
		Disable();
		return nullptr;
	}

	return unitHandler.GetUnitUnsafe(trackUnit);
}


float3 CUnitTracker::CalcAveragePos() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	float3 p;

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		int count = 0;
		for (const int unitID : trackedUnitIDs) {
			if (const auto* u = snap->FindUnit(unitID); u != nullptr) {
				p += u->drawPos;
				++count;
			}
		}
		return (count > 0) ? (p / static_cast<float>(count)) : ZeroVector;
	}

	for (const int unitID: trackedUnitIDs) {
		p += unitHandler.GetUnitUnsafe(unitID)->drawPos;
	}

	return (p / trackedUnitIDs.size());
}


float3 CUnitTracker::CalcExtentsPos() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	float3 minPos(+1e9f, +1e9f, +1e9f);
	float3 maxPos(-1e9f, -1e9f, -1e9f);

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		bool any = false;
		for (const int unitID : trackedUnitIDs) {
			if (const auto* u = snap->FindUnit(unitID); u != nullptr) {
				minPos = float3::min(minPos, u->drawPos);
				maxPos = float3::max(maxPos, u->drawPos);
				any = true;
			}
		}
		return any ? ((minPos + maxPos) * 0.5f) : ZeroVector;
	}

	for (const int unitID: trackedUnitIDs) {
		const float3& p = unitHandler.GetUnitUnsafe(unitID)->drawPos;

		minPos = float3::min(minPos, p);
		maxPos = float3::max(maxPos, p);
	}

	return ((minPos + maxPos) * 0.5f);
}


/******************************************************************************/

void CUnitTracker::SetCam()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		CleanTrackGroup();
		if (trackedUnitIDs.empty()) {
			Disable();
			return;
		}
		const auto* u = snap->FindUnit(trackUnit);
		if (u == nullptr) {
			Disable();
			return;
		}
		if (lastFollowUnit != 0 && snap->FindUnit(lastFollowUnit) == nullptr) {
			timeOut = 1;
			lastFollowUnit = 0;
		} else {
			oldCamDir = camera->GetDir();
			oldCamPos = camera->GetPos();
		}
		if (timeOut > 0) {
			camera->SetDir(oldCamDir);
			camera->SetPos(oldCamPos);
			timeOut += 1;
			timeOut *= (timeOut <= 15);
			camHandler->UpdateTransition();
		} else {
			float3 pos;
			switch (trackMode) {
				case TrackAverage: pos = CalcAveragePos(); break;
				case TrackExtents: pos = CalcExtentsPos(); break;
				default: pos = u->drawMidPos; break;
			}
			camHandler->GetCurrentController().SetTrackingInfo(pos, u->radius * 2.7182818f);
			camHandler->UpdateTransition();
		}
		return;
	}
	CUnit* u = GetTrackUnit();

	if (u == nullptr) {
		Disable();
		return;
	}

	if (lastFollowUnit != 0 && unitHandler.GetUnitUnsafe(lastFollowUnit) == nullptr) {
		timeOut = 1;
		lastFollowUnit = 0;
	} else {
		oldCamDir = camera->GetDir();
		oldCamPos = camera->GetPos();
	}

	if (timeOut > 0) {
		// Transition between 2 targets
		camera->SetDir(oldCamDir);
		camera->SetPos(oldCamPos);

		if (camHandler->GetCurrentControllerNum() == CCameraHandler::CAMERA_MODE_FIRSTPERSON) {
			camHandler->GetCurrentController().SetDir(oldCamDir);
			camHandler->GetCurrentController().SetPos(oldCamPos);
		}

		timeOut += 1;
		timeOut *= (timeOut <= 15);

		camHandler->UpdateTransition();
	} else if (camHandler->GetCurrentControllerNum() != CCameraHandler::CAMERA_MODE_FIRSTPERSON) {
		// non-FPS camera modes  (immediate positional tracking)
		float3 pos;
		switch (trackMode) {
			case TrackAverage: {
				pos = CalcAveragePos();
			} break;
			case TrackExtents: {
				pos = CalcExtentsPos();
			} break;
			default: {
				pos = u->drawMidPos;
			} break;
		}

		camHandler->GetCurrentController().SetTrackingInfo(pos, u->radius * 2.7182818f);
		camHandler->UpdateTransition();
	} else {
		// FPS Camera
		const float offsetTime = gs->frameNum + globalRendering->timeOffset;
		const float deltaTime = offsetTime - lastUpdateTime;
		lastUpdateTime = offsetTime;

		const float3 modFrontVec = u->frontdir * u->radius * 3.0f;
		const float3 mixRightDir = mix<float3>(u->rightdir, RgtVector, 0.75f); // NB: will be 0 if u->r == -R
		      float3 modPlanePos = u->drawMidPos - modFrontVec;

		modPlanePos.y = std::max(modPlanePos.y, CGround::GetHeightReal(modPlanePos.x, modPlanePos.z, false) + (u->radius * 2.0f));

		trackPos += (modPlanePos - trackPos) * (1 - math::pow(0.95f, deltaTime));
		trackDir += (u->frontdir - trackDir) * (1 - math::pow(0.90f, deltaTime));
		smoothedRight = mix<float3>(smoothedRight, mixRightDir, deltaTime * 0.05f).SafeANormalize();

		const float3 wantedDir = (u->drawMidPos - camera->GetPos()).SafeANormalize();
		const float3 cameraDir = (wantedDir + trackDir.SafeANormalize()).SafeANormalize();

		camera->SetPos(trackPos);
		camera->SetDir(cameraDir);

		CFPSController& fpsCamera = static_cast<CFPSController&>(camHandler->GetCurrentController());
		fpsCamera.SetDir(camera->GetDir());
		fpsCamera.SetPos(camera->GetPos());

		camera->SetRotZ(std::atan2(smoothedRight.y, smoothedRight.Length2D()));

		oldCamDir = camera->GetDir();
		oldCamPos = camera->GetPos();
	}
}
