/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <vector>

#include "System/Color.h"
#include "System/UnorderedSet.hpp"

namespace SimRenderBridge { struct RenderSnapshot; struct UnitSnap; }
#include "System/float3.h"

struct Command;
class CCommandAI;
class CAirCAI;
class CBuilderCAI;
class CFactoryCAI;
class CMobileCAI;
class CUnit;

struct CommandDrawer {
public:
	static CommandDrawer* GetInstance();

	// clear the set after WorldDrawer and MiniMap have both used it
	void Update() { luaQueuedUnitSet.clear(); }

	void Draw(const CCommandAI*, int queueDrawDepth = -1) const;
	void Draw(const SimRenderBridge::RenderSnapshot&, const SimRenderBridge::UnitSnap&, int queueDrawDepth = -1) const;
	void DrawLuaQueuedUnitSetCommands() const;
	void BeginCapture();
	void EndCapture();
	bool IsCapturing() const { return capture; }
	void DrawCapturedCircles() const;
	void DrawQuedBuildingSquares(
		const CBuilderCAI*,
		const spring::unordered_set<unsigned int>& cancelledCommandTags,
		const float* overlapColor
	) const;
	void DrawQueuedBuildingSquares(const SimRenderBridge::RenderSnapshot&, const SimRenderBridge::UnitSnap&,
		const spring::unordered_set<unsigned int>& cancelledCommandTags, const float* overlapColor) const;

	void AddLuaQueuedUnit(const CUnit* unit, int queueDrawDepth = 0);

private:
	void DrawCommands(const CCommandAI*, int queueDrawDepth) const;
	void DrawAirCAICommands(const CAirCAI*, int queueDrawDepth) const;
	void DrawBuilderCAICommands(const CBuilderCAI*, int queueDrawDepth) const;
	void DrawFactoryCAICommands(const CFactoryCAI*, int queueDrawDepth) const;
	void DrawMobileCAICommands(const CMobileCAI*, int queueDrawDepth) const;

	void DrawWaitIcon(const Command&, int unitID) const;
	void DrawDefaultCommand(const Command&, const CUnit*) const;

private:
	void DrawCommandCircle(const float3& center, float radius, const SColor& color, uint32_t resolution) const;
	struct CommandCircle {
		float3 center;
		float radius;
		SColor color;
		uint32_t resolution;
	};
	mutable std::vector<CommandCircle> circles;
	bool capture = false;
	spring::unordered_set<std::pair<int, int>> luaQueuedUnitSet; //unitID, queueDepth (if > 0)
	static constexpr uint32_t cmdCircleResolution = 100;
};

#define commandDrawer (CommandDrawer::GetInstance())
