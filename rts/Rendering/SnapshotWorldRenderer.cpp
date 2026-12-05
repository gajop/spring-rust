/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Rendering/SnapshotWorldRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <type_traits>
#include <vector>

#include "Game/Camera.h"
#include "Game/CameraHandler.h"
#include "Game/Game.h"
#include "Game/GameSetup.h"
#include "Game/GlobalUnsynced.h"
#include "Lua/LuaMaterial.h"
#include "Map/Ground.h"
#include "Map/ReadMap.h"
#include "Rendering/Common/ModelDrawerHelpers.h"
#include "Rendering/Common/ModelDrawerState.hpp"
#include "Rendering/Features/FeatureDrawer.h"
#include "Rendering/GL/RenderBuffers.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/IconHandler.h"
#include "Rendering/LuaObjectDrawer.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelMisc.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "Rendering/Models/3DModelVAO.hpp"
#include "Rendering/Models/LocalModelPiece.hpp"
#include "Rendering/Models/ModelsMemStorage.h"
#include "Rendering/ModelsDataUploader.h"
#include "Rendering/RenderProfile.h"
#include "Rendering/Shaders/Shader.h"
#include "Rendering/ShadowCasters.h"
#include "Rendering/ShadowHandler.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/Textures/S3OTextureHandler.h"
#include "Rendering/Units/UnitDrawerData.h"
#include "Rendering/Units/UnitIconProjection.h"
#include "Game/WorldDrawBounds.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "System/Color.h"
#include "System/EventHandler.h"
#include "System/Config/ConfigHandler.h"
#include "System/GamePerformanceLog.h"
#include "System/Misc/TracyDefs.h"
#include "System/UnorderedMap.hpp"

namespace SnapshotWorldRenderer {

namespace {

struct UnitDrawItem {
	const SimRenderBridge::UnitSnap* unit = nullptr;
	const LuaObjectLODMaterial* lodMat = nullptr;
};

struct FeatureDrawItem {
	const SimRenderBridge::FeatureSnap* feature = nullptr;
	const LuaObjectLODMaterial* lodMat = nullptr;
};

	// Module-level scratch buffers cleared in ClearCaches() on match teardown so rematch RSS returns cleanly.
	spring::unordered_map<const LuaMatBin*, std::vector<UnitDrawItem>> g_unitBinMap;
	std::vector<const LuaMatBin*> g_unitOrderedBins;
	std::vector<const SimRenderBridge::UnitSnap*> g_unitUnbinned;
	spring::unordered_map<const LuaMatBin*, std::vector<FeatureDrawItem>> g_featureBinMap;
	std::vector<const LuaMatBin*> g_featureOrderedBins;
	std::vector<const SimRenderBridge::FeatureSnap*> g_featureUnbinned;

	// Deduplication cache for UpdatePoses within the same render frame.
	const SimRenderBridge::RenderSnapshot* g_lastPosesSnap = nullptr;
	int g_lastPosesFrame = -1;
	float g_lastPosesTimeOffset = -1.0f;
	CMatrix44f g_lastPosesVP;

	// Cached config values updated via ConfigHandler::NotifyOnChange.
	bool g_cfgInit = false;
	bool g_cfgDepthPrepass = false;
	float g_cfgFeatureDrawDist = 6000.0f;
	float g_cfgFeatureFadeDist = 4500.0f;
	struct RenderCfgObserver {
		void ConfigNotify(const std::string& key, const std::string&) {
			if (configHandler == nullptr) return;
			if (key == "ModelDepthPrepass")
				g_cfgDepthPrepass = configHandler->GetBool("ModelDepthPrepass");
			else if (key == "FeatureDrawDistance")
				g_cfgFeatureDrawDist = std::max(0.0f, configHandler->GetFloat("FeatureDrawDistance"));
			else if (key == "FeatureFadeDistance")
				g_cfgFeatureFadeDist = std::max(0.0f, configHandler->GetFloat("FeatureFadeDistance"));
		}
	} g_renderCfgObserver;

	void EnsureRenderConfigCached() {
		if (g_cfgInit || configHandler == nullptr)
			return;
		g_cfgDepthPrepass = configHandler->GetBool("ModelDepthPrepass");
		g_cfgFeatureDrawDist = std::max(0.0f, configHandler->GetFloat("FeatureDrawDistance"));
		g_cfgFeatureFadeDist = std::max(0.0f, configHandler->GetFloat("FeatureFadeDistance"));
		configHandler->NotifyOnChange(&g_renderCfgObserver, {"ModelDepthPrepass", "FeatureDrawDistance", "FeatureFadeDistance"});
		g_cfgInit = true;
	}

GLuint GetSolidDepthPrepassProgram()
{
	static GLuint program = 0;
	static bool attempted = false;
	if (attempted)
		return program;
	attempted = true;

	const char* vsSrc =
		"#version 130\n"
		"void main() { gl_Position = gl_ModelViewProjectionMatrix * gl_Vertex; }\n";
	const char* fsSrc =
		"#version 130\n"
		"void main() {}\n";

	GLuint vs = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(vs, 1, &vsSrc, nullptr);
	glCompileShader(vs);
	GLint ok = 0;
	glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
	if (!ok) { glDeleteShader(vs); return 0; }

	GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(fs, 1, &fsSrc, nullptr);
	glCompileShader(fs);
	glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
	if (!ok) { glDeleteShader(vs); glDeleteShader(fs); return 0; }

	GLuint prog = glCreateProgram();
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glLinkProgram(prog);
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	glDeleteShader(vs);
	glDeleteShader(fs);
	if (!ok) { glDeleteProgram(prog); return 0; }

	program = prog;
	return program;
}

void DrawSnapshotPieces(
	const SimRenderBridge::RenderSnapshot& snap,
	std::int32_t objId,
	bool isFeature,
	std::uint32_t pieceOffset,
	std::uint32_t pieceCount,
	std::uint32_t lod)
{
	const auto* lodLists = isFeature
		? SimRenderBridge::GetRenderFeaturePieceLists(objId, lod)
		: SimRenderBridge::GetRenderUnitPieceLists(objId, lod);
	bool vboBound = false;
	const std::uint32_t end = pieceOffset + pieceCount;
	for (std::uint32_t i = pieceOffset; i < end; ++i) {
		const auto& p = snap.pieces[i];
		if (!p.scriptVisible || p.original == nullptr || !p.original->HasGeometryData())
			continue;
		const std::uint32_t localIdx = i - pieceOffset;
		const std::uint32_t list = (lodLists != nullptr && localIdx < lodLists->size()) ? (*lodLists)[localIdx] : 0u;
		if (list == LocalModelPiece::HIDE_LOD_GEOMETRY)
			continue;
		glPushMatrix();
		glMultMatrixf(p.modelSpaceMatrix);
		if (list == 0u) {
			if (!vboBound) {
				S3DModelHelpers::BindLegacyAttrVBOs();
				vboBound = true;
			}
			p.original->DrawElements();
		} else {
			if (vboBound) {
				S3DModelHelpers::UnbindLegacyAttrVBOs();
				vboBound = false;
			}
			RenderProfile::AddDisplayList(list);
			glCallList(list);
		}
		glPopMatrix();
	}
	if (vboBound)
		S3DModelHelpers::UnbindLegacyAttrVBOs();
}

template<typename Snapshot>
void DrawBatchedModels(const std::vector<const Snapshot*>& objects, const IModelDrawerState& state, bool shadow, bool alpha)
{
	constexpr bool feature = std::is_same_v<Snapshot, SimRenderBridge::FeatureSnap>;
	using Bin = std::pair<int, int>; // model type and texture
	static std::map<Bin, std::vector<const Snapshot*>> bins;
	for (auto& [key, bin] : bins)
		bin.clear();
	for (const auto* object : objects)
		bins[{object->model->type, object->model->textureType}].push_back(object);

	auto& vao = S3DModelVAO::GetInstance();
	vao.Bind();
	if (!shadow) {
		state.SetTeamColor(0, alpha ? IModelDrawerState::alphaValues.x : 1.0f);
		state.SetColorMultiplier();
	}

	for (const auto& [key, bin] : bins) {
		if (bin.empty())
			continue;
		const auto [type, texture] = key;
		CModelDrawerHelper::PushModelRenderState(type);
		if (shadow && feature) {
			const auto* textureInfo = textureHandlerS3O.GetTexture(texture);
			CModelDrawerHelper::modelDrawerHelpers[type]->BindShadowTex(textureInfo);
		} else {
			CModelDrawerHelper::BindModelTypeTexture(type, texture);
		}

		for (const auto* object : bin) {
			const uint16_t palette = [&] {
				if constexpr (feature)
					return SimRenderBridge::GetRenderFeaturePaletteIndex(object->id, object->paletteIndex);
				else
					return SimRenderBridge::GetRenderUnitPaletteIndex(object->id, object->paletteIndex);
			}();
			vao.AddSnapshotInstance(object->model, object->worldTransformOffset, object->uniformOffset,
				object->bindPoseOffset, palette, feature, object->id);
		}
		vao.Submit(GL_TRIANGLES, false);
		if (shadow)
			CModelDrawerHelper::modelDrawerHelpers[type]->UnbindShadowTex();
		CModelDrawerHelper::PopModelRenderState(type);
	}
	vao.Unbind();
}

void DrawUnitSnapshotItem(
	const SimRenderBridge::RenderSnapshot& snap,
	const SimRenderBridge::UnitSnap& u,
	const LuaObjectLODMaterial* lodMat,
	const LuaMaterial* mat,
	int& binTeam)
{
	if (SimRenderBridge::GetRenderUnitLuaDraw(u.id, u.luaDraw) && eventHandler.DrawUnitByID(u.id))
		return;

	const float unitAlpha = u.cloaked ? IModelDrawerState::alphaValues.x : 1.0f;
	if (mat != nullptr) {
		const LuaMatShader& sh = mat->shaders[0];
		if (u.team != binTeam || u.cloaked) {
			if (sh.IsCustomType()) {
				mat->ExecuteInstanceTeamColor(CModelDrawerHelper::GetTeamColor(u.team, unitAlpha), false);
			} else if (sh.IsEngineType()) {
				CUnitDrawer::SetTeamColor(u.team, unitAlpha);
			}
			binTeam = u.team;
		}
		if (sh.IsCustomType()) {
			mat->ExecuteInstanceUniforms(u.id, LUAOBJ_UNIT, false);
		}
	}

	const GLuint preList = (lodMat != nullptr) ? lodMat->preDisplayList : 0;
	const GLuint postList = (lodMat != nullptr) ? lodMat->postDisplayList : 0;

	glPushMatrix();
	glMultMatrixf(u.drawTransform);
	if (preList != 0) {
		RenderProfile::AddDisplayList(preList);
		glCallList(preList);
	}
	spring::game_perf::Count(spring::game_perf::Event::Drawn);
	const auto before = RenderProfile::ModelCommands();
	DrawSnapshotPieces(snap, u.id, false, u.pieceOffset, u.pieceCount, u.currentLod);
	if (RenderProfile::ModelCommands() != before)
		RenderProfile::AddModel(RenderProfile::ModelKind::Unit, u.id, u.currentLod);
	if (postList != 0) {
		RenderProfile::AddDisplayList(postList);
		glCallList(postList);
	}
	glPopMatrix();
}

void DrawFeatureSnapshotItem(
	const SimRenderBridge::RenderSnapshot& snap,
	const SimRenderBridge::FeatureSnap& f,
	const LuaObjectLODMaterial* lodMat,
	const LuaMaterial* mat,
	int& binTeam)
{
	if (SimRenderBridge::GetRenderFeatureLuaDraw(f.id, f.luaDraw) && eventHandler.DrawFeatureByID(f.id))
		return;

	if (mat != nullptr) {
		const LuaMatShader& sh = mat->shaders[0];
		if (f.team != binTeam) {
			if (sh.IsCustomType()) {
				mat->ExecuteInstanceTeamColor(CModelDrawerHelper::GetTeamColor(f.team, f.drawAlpha), false);
			} else if (sh.IsEngineType()) {
				CUnitDrawer::SetTeamColor(f.team, f.drawAlpha);
			}
			binTeam = f.team;
		}
		if (sh.IsCustomType()) {
			mat->ExecuteInstanceUniforms(f.id, LUAOBJ_FEATURE, false);
		}
	}

	const GLuint preList = (lodMat != nullptr) ? lodMat->preDisplayList : 0;
	const GLuint postList = (lodMat != nullptr) ? lodMat->postDisplayList : 0;

	glPushMatrix();
	glMultMatrixf(f.drawTransform);
	if (preList != 0) {
		RenderProfile::AddDisplayList(preList);
		glCallList(preList);
	}
	const auto before = RenderProfile::ModelCommands();
	DrawSnapshotPieces(snap, f.id, true, f.pieceOffset, f.pieceCount, f.currentLod);
	if (RenderProfile::ModelCommands() != before)
		RenderProfile::AddModel(RenderProfile::ModelKind::Feature, f.id, f.currentLod);
	if (postList != 0) {
		RenderProfile::AddDisplayList(postList);
		glCallList(postList);
	}
	glPopMatrix();
}

template<typename BinMap>
void DrawDepthPrepass(const SimRenderBridge::RenderSnapshot& snap, const std::vector<const LuaMatBin*>& bins,
	const BinMap& binMap, const LuaMaterial*& prevMat)
{
	using Item = typename BinMap::mapped_type::value_type;
	constexpr bool unit = std::is_same_v<Item, UnitDrawItem>;
	const auto getObject = [](const Item& item) {
		if constexpr (unit)
			return item.unit;
		else
			return item.feature;
	};
	RenderProfile::Scope depthProfile(unit ? RenderProfile::Pass::UnitDepth : RenderProfile::Pass::FeatureDepth,
		unit ? RenderProfile::Pass::OpaqueUnits : RenderProfile::Pass::OpaqueFeatures);
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	glEnable(GL_POLYGON_OFFSET_FILL);
	glPolygonOffset(1.0f, 1.0f);
	bool usingSolid = false;

	for (const LuaMatBin* bin : bins) {
		const LuaMatShader& sh = bin->shaders[0];
		if (!sh.IsCustomType() || sh.openglID == 0 || bin->HasDrawCall())
			continue;

		const GLint solidLoc = (bin->useCamera && bin->preList == 0 && bin->postList == 0)
			? glGetUniformLocation(sh.openglID, "recoilDepthPrepassSolid")
			: -1;
		if (solidLoc >= 0) {
			const GLuint zProg = GetSolidDepthPrepassProgram();
			if (zProg != 0) {
				if (!usingSolid) {
					if (prevMat != &LuaMaterial::defMat) {
						LuaMaterial::defMat.Execute(*prevMat, false);
						prevMat = &LuaMaterial::defMat;
					}
					glUseProgram(zProg);
					usingSolid = true;
				}
				if (bin->cullingMode != 0) {
					glEnable(GL_CULL_FACE);
					glCullFace(bin->cullingMode);
				} else {
					glDisable(GL_CULL_FACE);
				}
				int unusedTeam = -1;
				for (const auto& item : binMap.find(bin)->second) {
					const GLuint preList = (item.lodMat != nullptr) ? item.lodMat->preDisplayList : 0;
					const GLuint postList = (item.lodMat != nullptr) ? item.lodMat->postDisplayList : 0;
					const auto* object = getObject(item);
					const bool scriptedDraw = [&] {
						if constexpr (unit)
							return SimRenderBridge::GetRenderUnitLuaDraw(object->id, object->luaDraw);
						else
							return SimRenderBridge::GetRenderFeatureLuaDraw(object->id, object->luaDraw);
					}();
					const ScopedDepthIndices depthIndices(!scriptedDraw && preList == 0 && postList == 0);
					if constexpr (unit)
						DrawUnitSnapshotItem(snap, *object, item.lodMat, nullptr, unusedTeam);
					else
						DrawFeatureSnapshotItem(snap, *object, item.lodMat, nullptr, unusedTeam);
				}
				continue;
			}
		}

		const GLint loc = glGetUniformLocation(sh.openglID, "recoilDepthPrepass");
		if (loc < 0)
			continue;
		if (usingSolid) {
			glUseProgram(0);
			glDisable(GL_CULL_FACE);
			usingSolid = false;
		}
		bin->Execute(*prevMat, false);
		prevMat = bin;
		glUniform1f(loc, 1.0f);
		int binTeam = -1;
		for (const auto& item : binMap.find(bin)->second) {
			if constexpr (unit)
				DrawUnitSnapshotItem(snap, *item.unit, item.lodMat, bin, binTeam);
			else
				DrawFeatureSnapshotItem(snap, *item.feature, item.lodMat, bin, binTeam);
		}
		glUniform1f(loc, 0.0f);
	}
	if (usingSolid) {
		glUseProgram(0);
		glDisable(GL_CULL_FACE);
	}
	glPolygonOffset(0.0f, 0.0f);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

bool UnitVisibleToViewer(const SimRenderBridge::UnitSnap& u)
{
	if (gu->spectatingFullView)
		return true;
	const int at = gu->myAllyTeam;
	return u.inLosMask.Contains(at);
}

bool FeatureVisibleToViewer(const SimRenderBridge::FeatureSnap& f)
{
	if (gu->spectatingFullView)
		return true;
	const int at = gu->myAllyTeam;
	return f.inLosMask.Contains(at);
}

void DrawBinnedUnits(
	const SimRenderBridge::RenderSnapshot& snap,
	LuaMatType matType,
	bool shadowPass,
	bool alphaPass)
{
	const float lodScale = shadowPass
		? (LuaObjectDrawer::GetLODScaleShadow(LUAOBJ_UNIT) * camera->GetLPPScale())
		: (LuaObjectDrawer::GetLODScale(LUAOBJ_UNIT) * camera->GetLPPScale());

	auto& binMap = g_unitBinMap;
	auto& orderedBins = g_unitOrderedBins;
	auto& unbinned = g_unitUnbinned;
	for (auto& [k, v] : binMap)
		v.clear();
	orderedBins.clear();
	unbinned.clear();

	const auto* player = snap.FindPlayer(gu->myPlayerNum);
	const int controllee = player != nullptr ? player->controlledUnitId : -1;
	const std::uint32_t passMask = shadowPass ? (alphaPass ? DrawFlags::SO_SHTRAN_FLAG : DrawFlags::SO_SHOPAQ_FLAG) : (alphaPass ? DrawFlags::SO_ALPHAF_FLAG : DrawFlags::SO_OPAQUE_FLAG);

	for (const auto& u : snap.units) {
		if (u.model == nullptr || (u.drawFlag & passMask) == 0 ||
			SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw) ||
			(!alphaPass && !shadowPass && controllee == u.id))
			continue;
		if (shadowPass && !ShadowCasters::WantedSnapshot(u.drawMidPos, u.drawRadius, u.isIcon, u.inView))
			continue;

		LuaObjectMaterialData* matData = SimRenderBridge::FindUnitMaterial(u.id);
		if (matData != nullptr && matData->Enabled()) {
			const auto* objMat = matData->GetLuaMaterial(matType);
			const float shadowLen = shadowPass ? ShadowCasters::LevelLengthSnapshot(u.pos, LUAOBJ_UNIT) : -1.0f;
			const float lodLen = (shadowLen >= 0.0f) ? shadowLen : (camera->ProjectedDistance(u.pos) * lodScale);
			const unsigned int lod = matData->CalcLODForLength(lodLen, objMat->GetLastLOD());
			matData->SetCurrentLOD(lod);
			u.currentLod = lod;
			if (shadowPass)
				ShadowCasters::CountLevel(lod);
			const LuaObjectLODMaterial* lodMat = matData->GetLuaLODMaterial(matType);
			if (lodMat != nullptr && lodMat->IsActive()) {
				const LuaMatBin* bin = lodMat->matref.GetBin();
				if (bin != nullptr) {
					auto& vec = binMap[bin];
					if (vec.empty())
						orderedBins.push_back(bin);
					vec.push_back({&u, lodMat});
					continue;
				}
			}
		} else {
			u.currentLod = 0;
		}
		if ((SimRenderBridge::GetRenderUnitEngineDrawMask(u.id, u.engineDrawMask) & passMask) == passMask)
			unbinned.push_back(&u);
	}

	if (orderedBins.empty() && unbinned.empty())
		return;

	EnsureRenderConfigCached();

	std::sort(orderedBins.begin(), orderedBins.end(),
		[](const LuaMatBin* a, const LuaMatBin* b) {
			return (*static_cast<const LuaMaterial*>(a) < *static_cast<const LuaMaterial*>(b));
		});

	if (!unbinned.empty()) {
		const auto* state = CUnitDrawer::GetModelDrawerState();
		if (shadowPass && state != nullptr && !state->IsLegacy()) {
			auto* program = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL_GL4);
			if (program != nullptr && program->IsValid()) {
				program->Enable();
				DrawBatchedModels(unbinned, *state, true, false);
				program->Disable();
			}
		} else if (shadowPass) {
			Shader::IProgramObject* po = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL);
			if (po != nullptr && po->IsValid()) {
				glPolygonOffset(1.0f, 1.0f);
				glEnable(GL_POLYGON_OFFSET_FILL);
				po->Enable();
				int binTeam = -1;
				for (const auto* u : unbinned) {
					DrawUnitSnapshotItem(snap, *u, nullptr, nullptr, binTeam);
				}
				po->Disable();
				glDisable(GL_POLYGON_OFFSET_FILL);
			}
		} else if (unitDrawer != nullptr) {
			if (alphaPass)
				unitDrawer->SetupAlphaDrawing(false);
			else
				unitDrawer->SetupOpaqueDrawing(false);
			if (state != nullptr && !state->IsLegacy()) {
				DrawBatchedModels(unbinned, *state, false, alphaPass);
			} else {
				int binTeam = -1;
				for (const auto* u : unbinned) {
					if (u->model == nullptr)
						continue;
					CModelDrawerHelper::PushModelRenderState(u->model->type);
					CModelDrawerHelper::PushModelRenderState(u->model);
					const float alpha = u->cloaked ? IModelDrawerState::alphaValues.x : 1.0f;
					CUnitDrawer::SetTeamColor(u->team, alpha);
					DrawUnitSnapshotItem(snap, *u, nullptr, nullptr, binTeam);
					CModelDrawerHelper::PopModelRenderState(u->model);
					CModelDrawerHelper::PopModelRenderState(u->model->type);
				}
			}
			if (alphaPass)
				unitDrawer->ResetAlphaDrawing(false);
			else
				unitDrawer->ResetOpaqueDrawing(false);
		}
	}

	const LuaMaterial* prevMat = &LuaMaterial::defMat;

	if (!shadowPass && !alphaPass && g_cfgDepthPrepass)
		DrawDepthPrepass(snap, orderedBins, binMap, prevMat);
	// Main shading / shadow pass
	if (alphaPass && !shadowPass) {
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}
	for (const LuaMatBin* bin : orderedBins) {
		bin->Execute(*prevMat, false);
		prevMat = bin;
		int binTeam = -1;
		for (const auto& item : binMap[bin]) {
			DrawUnitSnapshotItem(snap, *item.unit, item.lodMat, bin, binTeam);
		}
	}

	if (prevMat != &LuaMaterial::defMat) {
		LuaMaterial::defMat.Execute(*prevMat, false);
		prevMat = &LuaMaterial::defMat;
	}
	if (alphaPass && !shadowPass)
		glDisable(GL_BLEND);

}

void DrawBinnedFeatures(
	const SimRenderBridge::RenderSnapshot& snap,
	LuaMatType matType,
	bool shadowPass,
	bool alphaPass)
{
	const float lodScale = shadowPass
		? (LuaObjectDrawer::GetLODScaleShadow(LUAOBJ_FEATURE) * camera->GetLPPScale())
		: (LuaObjectDrawer::GetLODScale(LUAOBJ_FEATURE) * camera->GetLPPScale());

	auto& binMap = g_featureBinMap;
	auto& orderedBins = g_featureOrderedBins;
	auto& unbinned = g_featureUnbinned;
	for (auto& [k, v] : binMap)
		v.clear();
	orderedBins.clear();
	unbinned.clear();

	const std::uint32_t passMask = shadowPass ? (alphaPass ? DrawFlags::SO_SHTRAN_FLAG : DrawFlags::SO_SHOPAQ_FLAG) : (alphaPass ? DrawFlags::SO_ALPHAF_FLAG : DrawFlags::SO_OPAQUE_FLAG);

	for (const auto& f : snap.features) {
		if (f.model == nullptr || (f.drawFlag & passMask) == 0 ||
			SimRenderBridge::GetRenderFeatureNoDraw(f.id, f.noDraw))
			continue;
		if (shadowPass && !ShadowCasters::WantedSnapshot(f.drawMidPos, f.drawRadius, false, f.inView && f.drawAlpha > 0.0f))
			continue;

		LuaObjectMaterialData* matData = SimRenderBridge::FindFeatureMaterial(f.id);
		if (matData != nullptr && matData->Enabled()) {
			const auto* objMat = matData->GetLuaMaterial(matType);
			const float shadowLen = shadowPass ? ShadowCasters::LevelLengthSnapshot(f.pos, LUAOBJ_FEATURE) : -1.0f;
			const float lodLen = (shadowLen >= 0.0f) ? shadowLen : (camera->ProjectedDistance(f.pos) * lodScale);
			const unsigned int lod = matData->CalcLODForLength(lodLen, objMat->GetLastLOD());
			matData->SetCurrentLOD(lod);
			f.currentLod = lod;
			if (shadowPass)
				ShadowCasters::CountLevel(lod);
			const LuaObjectLODMaterial* lodMat = matData->GetLuaLODMaterial(matType);
			if (lodMat != nullptr && lodMat->IsActive()) {
				const LuaMatBin* bin = lodMat->matref.GetBin();
				if (bin != nullptr) {
					auto& vec = binMap[bin];
					if (vec.empty())
						orderedBins.push_back(bin);
					vec.push_back({&f, lodMat});
					continue;
				}
			}
		} else {
			f.currentLod = 0;
		}
		if ((SimRenderBridge::GetRenderFeatureEngineDrawMask(f.id, f.engineDrawMask) & passMask) == passMask)
			unbinned.push_back(&f);
	}

	if (orderedBins.empty() && unbinned.empty())
		return;

	std::sort(orderedBins.begin(), orderedBins.end(),
		[](const LuaMatBin* a, const LuaMatBin* b) {
			return (*static_cast<const LuaMaterial*>(a) < *static_cast<const LuaMaterial*>(b));
		});

	if (!unbinned.empty()) {
		const auto* state = CFeatureDrawer::GetModelDrawerState();
		if (shadowPass && state != nullptr && !state->IsLegacy()) {
			auto* program = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL_GL4);
			if (program != nullptr && program->IsValid()) {
				program->Enable();
				DrawBatchedModels(unbinned, *state, true, false);
				program->Disable();
			}
		} else if (shadowPass) {
			Shader::IProgramObject* po = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL);
			if (po != nullptr && po->IsValid()) {
				glPolygonOffset(1.0f, 1.0f);
				glEnable(GL_POLYGON_OFFSET_FILL);
				po->Enable();
				int binTeam = -1;
				for (const auto* f : unbinned) {
					DrawFeatureSnapshotItem(snap, *f, nullptr, nullptr, binTeam);
				}
				po->Disable();
				glDisable(GL_POLYGON_OFFSET_FILL);
			}
		} else if (featureDrawer != nullptr) {
			if (alphaPass)
				featureDrawer->SetupAlphaDrawing(false);
			else
				featureDrawer->SetupOpaqueDrawing(false);
			if (state != nullptr && !state->IsLegacy()) {
				DrawBatchedModels(unbinned, *state, false, alphaPass);
			} else {
				int binTeam = -1;
				for (const auto* f : unbinned) {
					if (f->model == nullptr)
						continue;
					CModelDrawerHelper::PushModelRenderState(f->model->type);
					CModelDrawerHelper::PushModelRenderState(f->model);
					CUnitDrawer::SetTeamColor(f->team, f->drawAlpha);
					DrawFeatureSnapshotItem(snap, *f, nullptr, nullptr, binTeam);
					CModelDrawerHelper::PopModelRenderState(f->model);
					CModelDrawerHelper::PopModelRenderState(f->model->type);
				}
			}
			if (alphaPass)
				featureDrawer->ResetAlphaDrawing(false);
			else
				featureDrawer->ResetOpaqueDrawing(false);
		}
	}

	const LuaMaterial* prevMat = &LuaMaterial::defMat;
	if (!shadowPass && !alphaPass && g_cfgDepthPrepass)
		DrawDepthPrepass(snap, orderedBins, binMap, prevMat);
	if (alphaPass && !shadowPass) {
		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}
	for (const LuaMatBin* bin : orderedBins) {
		bin->Execute(*prevMat, false);
		prevMat = bin;
		int binTeam = -1;
		for (const auto& item : binMap[bin]) {
			DrawFeatureSnapshotItem(snap, *item.feature, item.lodMat, bin, binTeam);
		}
	}

	if (prevMat != &LuaMaterial::defMat) {
		LuaMaterial::defMat.Execute(*prevMat, false);
	}
	if (alphaPass && !shadowPass)
		glDisable(GL_BLEND);

}

} // namespace

void UpdatePoses(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;

	const float timeOffset = std::clamp(globalRendering->timeOffset, 0.0f, 1.3f);
	const CMatrix44f& vp = camera->GetViewProjectionMatrix();
	if (g_lastPosesSnap == &snap && g_lastPosesFrame == snap.frameNum &&
	    g_lastPosesTimeOffset == timeOffset &&
	    std::memcmp(g_lastPosesVP.m, vp.m, sizeof(vp.m)) == 0)
		return;
	g_lastPosesSnap = &snap;
	g_lastPosesFrame = snap.frameNum;
	g_lastPosesTimeOffset = timeOffset;
	g_lastPosesVP = vp;

	EnsureRenderConfigCached();

	// Mirror CUnitDrawerData::UpdatePoses icon scaling calculation.
	const float iconScale = CUnitDrawer::GetUnitIconScaleUI();
	const float iconFadeStart = CUnitDrawer::GetUnitIconFadeStart();
	const bool iconHideWithUI = CUnitDrawer::IconHideWithUI();
	constexpr float iconSizeMultGlobal = 0.005f; // matches CUnitDrawerData::iconSizeMult (1/200)
	const float iconSizeBase = std::max(1.0f, std::max(globalRendering->viewSizeX, globalRendering->viewSizeY) * iconSizeMultGlobal * iconScale);

	const float3 camPos = (camHandler->GetCurrentController()).GetPos();
	const float3 camDir = (camHandler->GetCurrentController()).GetDir();
	float dist = CGround::LineGroundCol(camPos, camDir * 150000.0f, false);
	if (dist < 0.0f)
		dist = std::max(0.0f, CGround::LinePlaneCol(camPos, camDir, 150000.0f, readMap->GetCurrAvgHeight()));
	const float iconZoomDist = dist;

	const UnitIconProjection iconProjection(camera->GetViewProjectionMatrix(), camera->GetRight(), camera->viewport[2]);
	const int myAllyTeam = gu->myAllyTeam;
	const bool fullView = gu->spectatingFullView;

	for (const auto& u : snap.units) {
		const Transform interp = Transform::Lerp(u.preFrameTra, u.currTra, timeOffset);
		u.drawPos = interp.t;
		u.drawTransform = interp.ToMatrix();
		u.drawMidPos = u.drawPos + u.modelMidOffset;
		u.inView = camera->InView(u.drawMidPos, u.drawRadius);

		const bool noDraw = SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw);
		const bool drawIcon = SimRenderBridge::GetRenderUnitDrawIcon(u.id, u.drawIcon);
		const std::size_t iconIdx = ResolveUnitIconIndex(u, myAllyTeam, fullView);
		if (!drawIcon || (game->hideInterface && iconHideWithUI) ||
			iconIdx == icon::INVALID_ICON_INDEX || u.health <= 0.0f || u.beingBuilt || noDraw || u.isInVoid)
		{
			u.isIcon = false;
			u.drawIconRadius = u.iconRadius;
			continue;
		}

		const auto& iconData = icon::iconHandler.GetIconData(iconIdx);
		float mult = iconData.GetSize();
		if (iconData.GetRadiusAdjust())
			mult *= (u.radius / iconData.GetRadiusScale());
		mult = mult * 0.75f + 0.25f;

		const float limit = (iconSizeBase * 0.5f) * mult;
		const float projectedRadius = std::max(iconProjection.GetProjectedRadius(u.pos, u.radius), 1e-4f);
		u.drawIconRadius = u.radius * ((limit * 0.9f) / projectedRadius);

		const bool inLos = fullView || u.inLosMask.Contains(myAllyTeam);
		const bool inRadar = u.inRadarMask.Contains(myAllyTeam);
		if (!inLos) {
			u.isIcon = inRadar;
		} else {
			u.isIcon = (iconZoomDist / mult > iconFadeStart) && (projectedRadius < limit * 0.9f);
		}
	}

	const float featureDrawDistance = g_cfgFeatureDrawDist;
	const float featureFadeDistance = std::min(g_cfgFeatureFadeDist, featureDrawDistance);
	const float3 playerCamPos = camera->GetPos();

	for (const auto& f : snap.features) {
		const Transform interp = Transform::Lerp(f.preFrameTra, f.currTra, timeOffset);
		f.drawPos = interp.t;
		f.drawTransform = interp.ToMatrix();
		f.drawMidPos = f.drawPos + f.modelMidOffset;
		f.inView = camera->InView(f.drawMidPos, f.drawRadius);

		const bool allowFade = SimRenderBridge::GetRenderFeatureFade(f.id, !f.noFade);
		if (!allowFade) {
			f.drawAlpha = 1.0f;
		} else {
			const float camDist = (f.drawPos - playerCamPos).Length();
			if (camDist > featureDrawDistance) {
				f.drawAlpha = 0.0f;
			} else if (camDist < featureFadeDistance) {
				f.drawAlpha = 1.0f;
			} else if (featureDrawDistance == featureFadeDistance) {
				f.drawAlpha = 0.0f;
			} else {
				f.drawAlpha = std::max(0.0f, 1.0f - (camDist - featureFadeDistance) / (featureDrawDistance - featureFadeDistance));
			}
		}
	}
}

void CaptureLivePoses(const SimRenderBridge::RenderSnapshot& snap)
{
	EnsureRenderConfigCached();
	// The worker is parked. Use the same per-view placement and icon
	// decision that the serial model drawers just produced.
	for (const auto& u : snap.units) {
		if (const auto* unit = unitHandler.GetUnit(u.id); unit != nullptr && unit->model != nullptr) {
			u.drawPos = unit->drawPos;
			u.drawMidPos = unit->drawMidPos;
			u.drawTransform = unit->GetTransformMatrix();
			u.inView = camera->InView(u.drawMidPos, u.drawRadius);
			u.isIcon = unit->GetIsIcon();
			u.drawIconRadius = unit->iconRadius;
		}
	}
	for (const auto& f : snap.features) {
		if (const auto* feature = featureHandler.GetFeature(f.id); feature != nullptr && feature->model != nullptr) {
			f.drawPos = feature->drawPos;
			f.drawMidPos = feature->drawMidPos;
			f.inView = camera->InView(f.drawMidPos, f.drawRadius);
			f.drawAlpha = feature->drawAlpha;
		}
	}
}

void CaptureModelPasses(const SimRenderBridge::RenderSnapshot& snap)
{
	const auto capture = [](const auto& snapshot, const auto* object) {
		snapshot.drawFlag = object->drawFlag;
#ifndef HEADLESS
		// These offsets refer to the completed GPU upload for this frame.
		// The worker can change the CPU-side allocations for the next upload.
		if ((snapshot.drawFlag & ~DrawFlags::SO_DRICON_FLAG) != 0) {
			snapshot.worldTransformOffset = transformsUploader.GetElemOffset(object);
			snapshot.uniformOffset = modelUniformsStorage.GetObjOffset(object);
			snapshot.bindPoseOffset = transformsUploader.GetElemOffset(object->model);
		}
#endif
	};

	for (const auto& u : snap.units) {
		if (const auto* unit = unitHandler.GetUnit(u.id); unit != nullptr && unit->model != nullptr)
			capture(u, unit);
	}
	for (const auto& f : snap.features) {
		if (const auto* feature = featureHandler.GetFeature(f.id); feature != nullptr && feature->model != nullptr) {
			capture(f, feature);
			f.drawTransform = feature->GetTransformMatrixRef();
			SimRenderBridge::SetRenderFeatureTransform(f.id, f.drawTransform);
		}
	}
}

bool HasShadowReceivers(const SimRenderBridge::RenderSnapshot& snap)
{
	for (const auto& u : snap.units) {
		if (SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw) || u.isInVoid || u.isIcon || !UnitVisibleToViewer(u))
			continue;
		if (u.inView)
			return true;
	}
	for (const auto& f : snap.features) {
		if (SimRenderBridge::GetRenderFeatureNoDraw(f.id, f.noDraw) || f.isInVoid || f.drawAlpha <= 0.0f || !FeatureVisibleToViewer(f))
			continue;
		if (f.inView)
			return true;
	}
	return false;
}

bool ComputeShadowReceiverBounds(
	const SimRenderBridge::RenderSnapshot& snap,
	const CCamera* playerCam,
	const CMatrix44f& lightViewMat,
	float minRecvPixels,
	float& xMin, float& xMax,
	float& yMin, float& yMax,
	float& zMin, float& zMax)
{
	const float3 xDir = lightViewMat.GetX();
	const float3 yDir = lightViewMat.GetY();
	const float3 zDir = lightViewMat.GetZ();
	const float camLpp = playerCam->GetLPPScale();

	bool any = false;
	auto addZ = [&](const float3& p, float r) {
		const float z = p.dot(zDir);
		zMin = std::min(zMin, z - r);
		zMax = std::max(zMax, z + r);
	};
	auto addReceiver = [&](const float3& p, float r) {
		if (!playerCam->InView(p, r))
			return;
		if (minRecvPixels > 0.0f) {
			const float pixel = std::max(playerCam->ProjectedDistance(p), 0.0f) * camLpp;
			if (2.0f * r < minRecvPixels * pixel)
				return;
		}
		const float x = p.dot(xDir);
		const float y = p.dot(yDir);
		xMin = std::min(xMin, x - r);
		xMax = std::max(xMax, x + r);
		yMin = std::min(yMin, y - r);
		yMax = std::max(yMax, y + r);
		any = true;
	};

	for (const auto& u : snap.units) {
		if (SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw) || u.isInVoid)
			continue;
		addZ(u.drawMidPos, u.drawRadius);
		if (u.isIcon || !UnitVisibleToViewer(u))
			continue;
		addReceiver(u.drawMidPos, u.drawRadius);
	}
	for (const auto& f : snap.features) {
		if (SimRenderBridge::GetRenderFeatureNoDraw(f.id, f.noDraw) || f.isInVoid || f.drawAlpha <= 0.0f)
			continue;
		addZ(f.drawMidPos, f.drawRadius);
		if (!FeatureVisibleToViewer(f))
			continue;
		addReceiver(f.drawMidPos, f.drawRadius);
	}
	return any;
}

void DrawShadowUnits(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DrawBinnedUnits(snap, LUAMAT_SHADOW, true, false);
}

void DrawShadowFeatures(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DrawBinnedFeatures(snap, LUAMAT_SHADOW, true, false);
}

void DrawOpaqueUnits(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CUnitDrawer::DrawForward())
		DrawBinnedUnits(snap, LUAMAT_OPAQUE, false, false);
}

void DrawOpaqueFeatures(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CFeatureDrawer::DrawForward())
		DrawBinnedFeatures(snap, LUAMAT_OPAQUE, false, false);
}

void DrawAlphaUnits(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DrawBinnedUnits(snap, LUAMAT_ALPHA, false, true);
	unitDrawer->DrawCapturedGhosts();
}

void DrawAlphaFeatures(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DrawBinnedFeatures(snap, LUAMAT_ALPHA, false, true);
}

std::size_t ResolveUnitIconIndex(const SimRenderBridge::UnitSnap& u, int allyTeam, bool fullView)
{
	const bool inRadar = u.inRadarMask.Contains(allyTeam);
	const bool previouslySeen = u.prevLosMask.Contains(allyTeam) && u.contraRadarMask.Contains(allyTeam);
	const bool ghost = gameSetup->ghostedBuildings && u.leavesGhost && u.prevLosMask.Contains(allyTeam);

	if (fullView || u.inLosMask.Contains(allyTeam) || (inRadar && previouslySeen) || ghost) {
		const auto overrideIcon = SimRenderBridge::GetRenderUnitIcon(u.id, u.customIconIndex);
		if (overrideIcon != icon::INVALID_ICON_INDEX)
			return overrideIcon;
		const auto* def = (!fullView && u.allyTeam != allyTeam && u.unitDef != nullptr && u.unitDef->decoyDef != nullptr)
			? u.unitDef->decoyDef : u.unitDef;
		return def != nullptr ? icon::iconHandler.GetIconIdxOrDefault(def->iconName) : icon::INVALID_ICON_INDEX;
	}
	return inRadar ? icon::iconHandler.GetDefaultIconIdx() : icon::INVALID_ICON_INDEX;

}

void ClearCaches()
{
	g_lastPosesSnap = nullptr;
	g_lastPosesFrame = -1;
	g_lastPosesTimeOffset = -1.0f;
	g_unitBinMap.clear();
	g_unitOrderedBins.clear();
	g_unitOrderedBins.shrink_to_fit();
	g_unitUnbinned.clear();
	g_unitUnbinned.shrink_to_fit();
	g_featureBinMap.clear();
	g_featureOrderedBins.clear();
	g_featureOrderedBins.shrink_to_fit();
	g_featureUnbinned.clear();
	g_featureUnbinned.shrink_to_fit();
}

} // namespace SnapshotWorldRenderer
