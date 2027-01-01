/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "Rendering/SnapshotWorldRenderer.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <type_traits>
#include <unordered_map>
#include <utility>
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
#include "Rendering/Env/IWater.h"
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
#include "Rendering/Models/ModelPieceBatch.h"
#include "Rendering/Models/ModelsMemStorage.h"
#include "Rendering/ModelsDataUploader.h"
#include "Rendering/RenderProfile.h"
#include "Rendering/Shaders/Shader.h"
#include "Rendering/Shaders/ShaderHandler.h"
#include "Rendering/ShadowCasters.h"
#include "Rendering/ShadowHandler.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/Textures/S3OTextureHandler.h"
#include "Rendering/Units/UnitDrawerData.h"
#include "Rendering/Units/UnitIconProjection.h"
#include "Game/WorldDrawBounds.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/Feature.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/Unit.h"
#include "System/Color.h"
#include "System/EventHandler.h"
#include "System/Config/ConfigHandler.h"
#include "System/GamePerformanceLog.h"
#include "System/Misc/TracyDefs.h"
#include "System/Threading/ThreadPool.h"
#include "System/UnorderedMap.hpp"

CONFIG(bool, SnapshotOpt)
	.defaultValue(true)
	.description("Enable snapshot world renderer fast paths (skip GL4 unbinned uploads for custom-material models, identity piece transform fast path, cached depth-prepass uniform locations).");

extern "C" bool GetNativeGfxShaderProgram(uint32_t id, uint32_t* glID);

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

#ifndef HEADLESS
	struct ModelUpload {
		ModelUpload(const S3DModel* model, std::int64_t lifetime)
			: model(model), lifetime(lifetime), transforms((model->numPieces + 1) * 2), uniforms(modelUniformsStorage.Allocate()) {}
		~ModelUpload() { modelUniformsStorage.Free(uniforms); }

		const S3DModel* model;
		std::int64_t lifetime;
		ScopedTransformMemAlloc transforms;
		std::size_t uniforms;
		std::uint64_t lastPublication = std::numeric_limits<std::uint64_t>::max();
	};

	using ModelUploads = std::unordered_map<int, std::unique_ptr<ModelUpload>>;
	ModelUploads g_unitUploads;
	ModelUploads g_featureUploads;
#endif

	// Deduplication cache for UpdatePoses within the same render frame.
	const SimRenderBridge::RenderSnapshot* g_lastPosesSnap = nullptr;
	int g_lastPosesFrame = -1;
	float g_lastPosesTimeOffset = -1.0f;
	CMatrix44f g_lastPosesVP;

	// Cached config values updated via ConfigHandler::NotifyOnChange.
	bool g_cfgInit = false;
	bool g_cfgDepthPrepass = false;
	bool g_cfgDepthPrepassSplit = true;
	bool g_cfgSnapshotOpt = true;
	float g_cfgFeatureDrawDist = 6000.0f;
	float g_cfgFeatureFadeDist = 4500.0f;
	struct ShaderBatchInfo {
		bool acceptsCustom = false;
		int batchModeLoc = -1;
		int batchDataLoc = -1;
		GLint solidLoc = -1;
		GLint prepassLoc = -1;
		GLint depthProgLoc = -1;
	};
	// Per-frame cache of GL uniform/attrib lookups per shader program ID (cleared every
	// CaptureModelPasses and ClearCaches so shader reloads can never see stale entries).
	spring::unordered_map<GLuint, ShaderBatchInfo> g_shaderBatchCache;
	struct RenderCfgObserver {
		void ConfigNotify(const std::string& key, const std::string&) {
			if (configHandler == nullptr) return;
			if (key == "ModelDepthPrepass")
				g_cfgDepthPrepass = configHandler->GetBool("ModelDepthPrepass");
			else if (key == "ModelDepthPrepassSplit")
				g_cfgDepthPrepassSplit = configHandler->GetBool("ModelDepthPrepassSplit");
			else if (key == "SnapshotOpt")
				g_cfgSnapshotOpt = configHandler->GetBool("SnapshotOpt");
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
		g_cfgDepthPrepassSplit = configHandler->GetBool("ModelDepthPrepassSplit");
		g_cfgSnapshotOpt = configHandler->GetBool("SnapshotOpt");
		g_cfgFeatureDrawDist = std::max(0.0f, configHandler->GetFloat("FeatureDrawDistance"));
		g_cfgFeatureFadeDist = std::max(0.0f, configHandler->GetFloat("FeatureFadeDistance"));
		configHandler->NotifyOnChange(&g_renderCfgObserver, {"ModelDepthPrepass", "ModelDepthPrepassSplit", "SnapshotOpt", "FeatureDrawDistance", "FeatureFadeDistance"});
		g_cfgInit = true;
	}

	ShaderBatchInfo GetShaderBatchInfo(GLuint progId) {
		if (!g_cfgSnapshotOpt) {
			ShaderBatchInfo info;
			info.acceptsCustom = ModelPieceBatch::AcceptsCustom(progId, info.batchModeLoc, info.batchDataLoc);
			info.solidLoc = glGetUniformLocation(progId, "recoilDepthPrepassSolid");
			info.prepassLoc = glGetUniformLocation(progId, "recoilDepthPrepass");
			info.depthProgLoc = glGetUniformLocation(progId, "recoilDepthPrepassProgram");
			return info;
		}
		auto [it, inserted] = g_shaderBatchCache.emplace(progId, ShaderBatchInfo{});
		if (inserted) {
			it->second.acceptsCustom = ModelPieceBatch::AcceptsCustom(progId, it->second.batchModeLoc, it->second.batchDataLoc);
			it->second.solidLoc = glGetUniformLocation(progId, "recoilDepthPrepassSolid");
			it->second.prepassLoc = glGetUniformLocation(progId, "recoilDepthPrepass");
			it->second.depthProgLoc = glGetUniformLocation(progId, "recoilDepthPrepassProgram");
		}
		return it->second;
	}

	GLuint ResolveDepthPrepassProgram(GLint handle) {
		if (handle <= 0)
			return 0;
		uint32_t glID = 0;
		if (GetNativeGfxShaderProgram(static_cast<uint32_t>(handle), &glID) && glID > 0 && glIsProgram(glID))
			return static_cast<GLuint>(glID);
		return 0;
	}

	void ApplyObjectUniformsToProgram(const LuaMaterial* mat, int objId, int objType, GLuint prog, const char* skipName = nullptr) {
		const auto& objUniforms = mat->uniforms[false].objectUniforms[objType];
		const auto it = objUniforms.find(objId);
		if (it == objUniforms.end())
			return;
		for (const LuaMatUniform& u : it->second) {
			if (u.loc == -3)
				return;
			if (skipName != nullptr && std::strcmp(u.name, skipName) == 0)
				continue;
			const GLint loc = glGetUniformLocation(prog, u.name);
			if (loc < 0)
				continue;
			switch (u.type) {
				case GL_INT:        { glUniform1iv(loc, u.size, u.data.i); } break;
				case GL_INT_VEC2:   { glUniform2iv(loc, u.size, u.data.i); } break;
				case GL_INT_VEC3:   { glUniform3iv(loc, u.size, u.data.i); } break;
				case GL_INT_VEC4:   { glUniform4iv(loc, u.size, u.data.i); } break;
				case GL_FLOAT:      { glUniform1fv(loc, u.size, u.data.f); } break;
				case GL_FLOAT_VEC2: { glUniform2fv(loc, u.size, u.data.f); } break;
				case GL_FLOAT_VEC3: { glUniform3fv(loc, u.size, u.data.f); } break;
				case GL_FLOAT_VEC4: { glUniform4fv(loc, u.size, u.data.f); } break;
				case GL_FLOAT_MAT3: { glUniformMatrix3fv(loc, u.size, false, u.data.f); } break;
				case GL_FLOAT_MAT4: { glUniformMatrix4fv(loc, u.size, false, u.data.f); } break;
				default:            break;
			}
		}
	}

	inline bool IsIdentityPieceTransform(const Transform& tr) {
		return tr.t.x == 0.0f && tr.t.y == 0.0f && tr.t.z == 0.0f
			&& tr.s == 1.0f
			&& tr.r.x == 0.0f && tr.r.y == 0.0f && tr.r.z == 0.0f
			&& (tr.r.r == 1.0f || tr.r.r == -1.0f);
	}

const std::string BATCH_PROGRAM_CLASS = "[SnapshotWorldRenderer]";

// Depth only, for a ModelPieceBatch holding whole model-view-projection matrices.
Shader::IProgramObject* GetBatchedDepthProgram()
{
	static const std::string programName = "SolidDepthInstanced";
	if (!ModelPieceBatch::Supported())
		return nullptr;
	if (auto* program = shaderHandler->GetProgramObject(BATCH_PROGRAM_CLASS, programName))
		return program->IsValid() ? program : nullptr;

	auto* program = shaderHandler->CreateProgramObject(BATCH_PROGRAM_CLASS, programName);
	program->AttachShaderObject(shaderHandler->CreateShaderObject(
		"#version 130\n"
		"// MODEL_PIECE_BATCH\n"
		"in vec3 vertexPos;\n"
		"in mat4 instanceMatrix;\n"
		"void main() { gl_Position = instanceMatrix * vec4(vertexPos, 1.0); }\n", "", GL_VERTEX_SHADER));
	program->AttachShaderObject(shaderHandler->CreateShaderObject(
		"#version 130\n"
		"// MODEL_PIECE_BATCH\n"
		"void main() {}\n", "", GL_FRAGMENT_SHADER));
	ModelPieceBatch::BindAttribs(program);
	program->Link();
	return program->IsValid() ? program : nullptr;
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

CMatrix44f GetMatrix(GLenum name)
{
	CMatrix44f matrix;
	glGetFloatv(name, matrix);
	return matrix;
}

const std::vector<std::uint32_t>* GetPieceLists(const SimRenderBridge::UnitSnap& u) { return SimRenderBridge::GetRenderUnitPieceLists(u.id, u.currentLod); }
const std::vector<std::uint32_t>* GetPieceLists(const SimRenderBridge::FeatureSnap& f) { return SimRenderBridge::GetRenderFeaturePieceLists(f.id, f.currentLod); }
bool IsScriptDrawn(const SimRenderBridge::UnitSnap& u) { return SimRenderBridge::GetRenderUnitLuaDraw(u.id, u.luaDraw); }
bool IsScriptDrawn(const SimRenderBridge::FeatureSnap& f) { return SimRenderBridge::GetRenderFeatureLuaDraw(f.id, f.luaDraw); }

// How an object is drawn. A plain one is nothing but its visible pieces: no script draws it, its
// material has no display lists of its own, and no piece is a display list. Those may do anything to
// the matrix stack and the client state, so objects with them are drawn on the stack, one by one.
struct DrawTraits {
	bool scripted;
	bool plain;
	const std::vector<std::uint32_t>* lists; // of its pieces, or null; look again once a script has run
};

template<typename Snapshot>
DrawTraits GetDrawTraits(const SimRenderBridge::RenderSnapshot& snap, const Snapshot& object, const LuaObjectLODMaterial* lodMat)
{
	if (IsScriptDrawn(object))
		return {true, false, nullptr};
	const auto* lists = GetPieceLists(object);
	if (!ModelPieceBatch::PlacesAsDriver() || (lodMat != nullptr && (lodMat->preDisplayList != 0 || lodMat->postDisplayList != 0)))
		return {false, false, lists};
	if (lists != nullptr) {
		const std::size_t count = std::min<std::size_t>(object.pieceCount, lists->size());
		for (std::size_t i = 0; i < count; ++i) {
			const std::uint32_t list = (*lists)[i];
			if (list != 0u && list != LocalModelPiece::HIDE_LOD_GEOMETRY && snap.pieces[object.pieceOffset + i].scriptVisible)
				return {false, false, lists};
		}
	}
	return {false, true, lists};
}

// of an object drawn without a PlainObjectScope: whether it is plain makes no difference
template<typename Snapshot>
DrawTraits GetUnscopedDrawTraits(const Snapshot& object)
{
	if (IsScriptDrawn(object))
		return {true, false, nullptr};
	return {false, false, GetPieceLists(object)};
}

// The pieces of a plain object with their matrices, `base` being the top of the matrix stack
template<typename Snapshot, typename Draw>
void ForPlainPieces(const SimRenderBridge::RenderSnapshot& snap, const Snapshot& object, const DrawTraits& traits, const CMatrix44f& base, const Draw& draw)
{
	const auto* lists = traits.lists;
	const CMatrix44f transform = ModelPieceBatch::Place(base, object.drawTransform);
	const bool fastIdentity = g_cfgSnapshotOpt;
	for (std::uint32_t i = 0; i < object.pieceCount; ++i) {
		const auto& p = snap.pieces[object.pieceOffset + i];
		if (!p.scriptVisible || p.original == nullptr || !p.original->HasGeometryData())
			continue;
		if (lists != nullptr && i < lists->size() && (*lists)[i] == LocalModelPiece::HIDE_LOD_GEOMETRY)
			continue;
		if (fastIdentity && IsIdentityPieceTransform(p.currentTransform))
			draw(*p.original, transform);
		else
			draw(*p.original, ModelPieceBatch::Place(transform, p.GetModelSpaceMatrix()));
	}
}

// Plain objects drawn one by one in a row: each piece loads its whole matrix, and the model buffers
// stay bound from one object to the next. Leave before anything else draws.
class PlainObjectScope {
public:
	PlainObjectScope() = default;
	~PlainObjectScope() { Leave(); }
	PlainObjectScope(const PlainObjectScope&) = delete;
	PlainObjectScope& operator=(const PlainObjectScope&) = delete;

	// the top of the matrix stack, read again after anything else has drawn
	const CMatrix44f& Base()
	{
		if (!std::exchange(current, true))
			base = GetMatrix(GL_MODELVIEW_MATRIX);
		return base;
	}

	template<typename Snapshot>
	void Draw(const SimRenderBridge::RenderSnapshot& snap, const Snapshot& object, const DrawTraits& traits)
	{
		const CMatrix44f& top = Base();
		if (!std::exchange(entered, true)) {
			glPushMatrix();
			S3DModelHelpers::BindLegacyAttrVBOs();
		}
		ForPlainPieces(snap, object, traits, top, [](const S3DModelPiece& piece, const CMatrix44f& matrix) {
			glLoadMatrixf(matrix);
			piece.DrawElements();
		});
	}
	void Leave()
	{
		if (std::exchange(entered, false)) {
			S3DModelHelpers::UnbindLegacyAttrVBOs();
			glPopMatrix();
		}
		current = false;
	}

private:
	CMatrix44f base;
	bool current = false;
	bool entered = false;
};

template<typename Snapshot>
void DrawSnapshotPieces(const SimRenderBridge::RenderSnapshot& snap, const Snapshot& object, const std::vector<std::uint32_t>* lodLists)
{
	bool vboBound = false;
	const std::uint32_t end = object.pieceOffset + object.pieceCount;
	for (std::uint32_t i = object.pieceOffset; i < end; ++i) {
		const auto& p = snap.pieces[i];
		if (!p.scriptVisible || p.original == nullptr || !p.original->HasGeometryData())
			continue;
		const std::uint32_t localIdx = i - object.pieceOffset;
		const std::uint32_t list = (lodLists != nullptr && localIdx < lodLists->size()) ? (*lodLists)[localIdx] : 0u;
		if (list == LocalModelPiece::HIDE_LOD_GEOMETRY)
			continue;
		glPushMatrix();
		glMultMatrixf(p.GetModelSpaceMatrix());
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

// Adds a plain object to the batch, placed by `base` (the top of the matrix stack) and, for programs
// that take the whole transform per piece, `projection`.
template<typename Snapshot>
void AddToBatch(const SimRenderBridge::RenderSnapshot& snap, const Snapshot& object, const DrawTraits& traits, const CMatrix44f& base,
	const CMatrix44f* projection = nullptr)
{
	constexpr bool unit = std::is_same_v<Snapshot, SimRenderBridge::UnitSnap>;
	if constexpr (unit)
		spring::game_perf::Count(spring::game_perf::Event::Drawn);

	auto& batch = ModelPieceBatch::GetInstance();
	bool added = false;
	ForPlainPieces(snap, object, traits, base, [&](const S3DModelPiece& piece, const CMatrix44f& matrix) {
		added |= batch.Add(piece, (projection != nullptr) ? ModelPieceBatch::Place(*projection, matrix) : matrix);
	});
	if (added)
		RenderProfile::AddModel(unit ? RenderProfile::ModelKind::Unit : RenderProfile::ModelKind::Feature, object.id, object.currentLod);
}

#ifndef HEADLESS
bool HasAllCustomMaterials(const LuaObjectMaterialData* matData, std::uint32_t drawFlag, std::uint32_t engineDrawMask)
{
	const std::uint32_t activeEnginePasses = (drawFlag & ~DrawFlags::SO_DRICON_FLAG) & engineDrawMask;
	if (activeEnginePasses == 0)
		return true;
	if (matData == nullptr || !matData->Enabled())
		return false;
	const auto covers = [&](LuaMatType type) {
		const auto* objMat = matData->GetLuaMaterial(type);
		const unsigned int count = objMat->GetLODCount();
		if (count == 0)
			return false;
		for (unsigned int lod = 0; lod < count; ++lod) {
			if (!objMat->IsActive(lod))
				return false;
		}
		return true;
	};
	if ((activeEnginePasses & DrawFlags::SO_OPAQUE_FLAG) != 0 && !covers(LUAMAT_OPAQUE))
		return false;
	if ((activeEnginePasses & DrawFlags::SO_ALPHAF_FLAG) != 0 && !covers(LUAMAT_ALPHA))
		return false;
	if ((activeEnginePasses & (DrawFlags::SO_SHOPAQ_FLAG | DrawFlags::SO_SHTRAN_FLAG)) != 0 && !covers(LUAMAT_SHADOW))
		return false;
	if ((activeEnginePasses & (DrawFlags::SO_REFLEC_FLAG | DrawFlags::SO_REFRAC_FLAG)) != 0) {
		if (!covers(LUAMAT_OPAQUE_REFLECT) || !covers(LUAMAT_ALPHA_REFLECT))
			return false;
	}
	return true;
}

template<typename Snapshot>
void UploadModelForBatchedGL4(const SimRenderBridge::RenderSnapshot& snap, const Snapshot& object, bool visible, ModelUploads& uploads)
{
	auto& entry = uploads[object.id];
	if (entry == nullptr || entry->model != object.model || entry->lifetime != object.lifetime)
		entry = std::make_unique<ModelUpload>(object.model, object.lifetime);
	if (entry->lastPublication != snap.publication) {
		entry->transforms.UpdateIfChanged(0, object.preFrameTra);
		entry->transforms.UpdateIfChanged(1, object.currTra);
		for (std::size_t i = 0; i < object.pieceCount; ++i) {
			const auto& piece = snap.pieces[object.pieceOffset + i];
			entry->transforms.UpdateIfChanged(2 * i + 2, piece.scriptVisible ? piece.previousTransform : Transform::Zero());
			entry->transforms.UpdateIfChanged(2 * i + 3, piece.scriptVisible ? piece.currentTransform : Transform::Zero());
		}
		entry->lastPublication = snap.publication;
	}

	auto& uniform = modelUniformsStorage.Edit(entry->uniforms);
	uniform.drawFlag = object.drawFlag;
	if (visible) {
		uniform.id = object.id;
		uniform.teamID = object.team;
		uniform.drawPos = float4{object.drawPos, object.heading * math::PI / SPRING_MAX_HEADING};
		uniform.speed = float4{object.speed, object.speedMagnitude};
		uniform.maxHealth = object.maxHealth;
		uniform.health = object.health;
	}
	object.worldTransformOffset = entry->transforms.GetOffset();
	object.uniformOffset = entry->uniforms;
	object.bindPoseOffset = transformsUploader.GetElemOffset(object.model);
}
#endif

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
	const DrawTraits& traits,
	PlainObjectScope* scope,
	int& binTeam, bool deferredPass = false)
{
	const bool plain = scope != nullptr && traits.plain;
	if (scope != nullptr && !plain)
		scope->Leave();
	if (traits.scripted && eventHandler.DrawUnitByID(u.id))
		return;

	const float unitAlpha = u.cloaked ? IModelDrawerState::alphaValues.x : 1.0f;
	if (mat != nullptr) {
		const LuaMatShader& sh = mat->shaders[deferredPass];
		if (u.team != binTeam || u.cloaked) {
			if (sh.IsCustomType()) {
				mat->ExecuteInstanceTeamColor(CModelDrawerHelper::GetTeamColor(u.team, unitAlpha), deferredPass);
			} else if (sh.IsEngineType()) {
				CUnitDrawer::SetTeamColor(u.team, unitAlpha);
			}
			binTeam = u.team;
		}
		if (sh.IsCustomType()) {
			mat->ExecuteInstanceUniforms(u.id, LUAOBJ_UNIT, deferredPass);
		}
	}

	const GLuint preList = (lodMat != nullptr) ? lodMat->preDisplayList : 0;
	const GLuint postList = (lodMat != nullptr) ? lodMat->postDisplayList : 0;

	if (!plain) {
		glPushMatrix();
		glMultMatrixf(u.drawTransform);
	}
	if (preList != 0) {
		RenderProfile::AddDisplayList(preList);
		glCallList(preList);
	}
	spring::game_perf::Count(spring::game_perf::Event::Drawn);
	const auto before = RenderProfile::ModelCommands();
	if (plain)
		scope->Draw(snap, u, traits);
	else
		DrawSnapshotPieces(snap, u, traits.scripted ? GetPieceLists(u) : traits.lists);
	if (RenderProfile::ModelCommands() != before)
		RenderProfile::AddModel(RenderProfile::ModelKind::Unit, u.id, u.currentLod);
	if (postList != 0) {
		RenderProfile::AddDisplayList(postList);
		glCallList(postList);
	}
	if (!plain)
		glPopMatrix();
}

void DrawFeatureSnapshotItem(
	const SimRenderBridge::RenderSnapshot& snap,
	const SimRenderBridge::FeatureSnap& f,
	const LuaObjectLODMaterial* lodMat,
	const LuaMaterial* mat,
	const DrawTraits& traits,
	PlainObjectScope* scope,
	int& binTeam, bool deferredPass = false)
{
	const bool plain = scope != nullptr && traits.plain;
	if (scope != nullptr && !plain)
		scope->Leave();
	if (traits.scripted && eventHandler.DrawFeatureByID(f.id))
		return;

	if (mat != nullptr) {
		const LuaMatShader& sh = mat->shaders[deferredPass];
		if (f.team != binTeam) {
			if (sh.IsCustomType()) {
				mat->ExecuteInstanceTeamColor(CModelDrawerHelper::GetTeamColor(f.team, f.drawAlpha), deferredPass);
			} else if (sh.IsEngineType()) {
				CUnitDrawer::SetTeamColor(f.team, f.drawAlpha);
			}
			binTeam = f.team;
		}
		if (sh.IsCustomType()) {
			mat->ExecuteInstanceUniforms(f.id, LUAOBJ_FEATURE, deferredPass);
		}
	}

	const GLuint preList = (lodMat != nullptr) ? lodMat->preDisplayList : 0;
	const GLuint postList = (lodMat != nullptr) ? lodMat->postDisplayList : 0;

	if (!plain) {
		glPushMatrix();
		glMultMatrixf(f.drawTransform);
	}
	if (preList != 0) {
		RenderProfile::AddDisplayList(preList);
		glCallList(preList);
	}
	const auto before = RenderProfile::ModelCommands();
	if (plain)
		scope->Draw(snap, f, traits);
	else
		DrawSnapshotPieces(snap, f, traits.scripted ? GetPieceLists(f) : traits.lists);
	if (RenderProfile::ModelCommands() != before)
		RenderProfile::AddModel(RenderProfile::ModelKind::Feature, f.id, f.currentLod);
	if (postList != 0) {
		RenderProfile::AddDisplayList(postList);
		glCallList(postList);
	}
	if (!plain)
		glPopMatrix();
}

// Objects drawn through a custom LuaMaterial shader that opts into ModelPieceBatch
// (`recoilModelPieceBatch` + vertex/instance attributes). Plain objects sharing the same
// non-instance uniforms are submitted in one instanced glMultiDrawElementsIndirect call.
template<typename Items>
void DrawBatchedCustomItems(
	const SimRenderBridge::RenderSnapshot& snap,
	const Items& items,
	const LuaMatBin* bin,
	int modeLoc,
	int dataLoc,
	bool alphaPass,
	bool deferredPass)
{
	using Item = typename Items::value_type;
	constexpr bool isUnit = std::is_same_v<Item, UnitDrawItem>;
	constexpr int objType = isUnit ? LUAOBJ_UNIT : LUAOBJ_FEATURE;

	auto& batch = ModelPieceBatch::GetInstance();
	const CMatrix44f viewMatrix = GetMatrix(GL_MODELVIEW_MATRIX);
	bool hasAnchor = false;
	const std::array<LuaMatUniform, 32>* anchorUniforms = nullptr;
	int binTeam = -1;
	bool batchActive = false;
	PlainObjectScope scope;

	const auto flushBatch = [&] {
		if (!batch.Empty()) {
			if (!batchActive) {
				glUniform1f(modeLoc, 1.0f);
				batchActive = true;
			}
			batch.Submit(!alphaPass, true);
		}
	};

	for (const auto& item : items) {
		const auto* object = [&] {
			if constexpr (isUnit)
				return item.unit;
			else
				return item.feature;
		}();
		const DrawTraits traits = GetDrawTraits(snap, *object, item.lodMat);
		if (!traits.plain) {
			flushBatch();
			if (batchActive) {
				glUniform1f(modeLoc, 0.0f);
				batchActive = false;
			}
			hasAnchor = false;
			anchorUniforms = nullptr;
			binTeam = -1;
			if constexpr (isUnit)
				DrawUnitSnapshotItem(snap, *object, item.lodMat, bin, traits, &scope, binTeam, deferredPass);
			else
				DrawFeatureSnapshotItem(snap, *object, item.lodMat, bin, traits, &scope, binTeam, deferredPass);
			continue;
		}
		scope.Leave();
		float4 instData{0.0f, 0.0f, 0.0f, 0.0f};
		const auto* objUniforms = bin->GetInstanceBatchUniforms(object->id, objType, deferredPass, dataLoc, instData);
		if (!hasAnchor || !bin->SameInstanceUniformArraysExcept(anchorUniforms, objUniforms, deferredPass, dataLoc)) {
			flushBatch();
			bin->ExecuteInstanceUniforms(object->id, objType, deferredPass, dataLoc);
			hasAnchor = true;
			anchorUniforms = objUniforms;
		}
		const float alpha = [&] {
			if constexpr (isUnit)
				return object->cloaked ? IModelDrawerState::alphaValues.x : 1.0f;
			else
				return object->drawAlpha;
		}();
		const float4 teamColor = CModelDrawerHelper::GetTeamColor(object->team, alpha);
		if constexpr (isUnit)
			spring::game_perf::Count(spring::game_perf::Event::Drawn);
		bool added = false;
		ForPlainPieces(snap, *object, traits, viewMatrix, [&](const S3DModelPiece& piece, const CMatrix44f& matrix) {
			added |= batch.AddCustom(piece, matrix, teamColor, instData);
		});
		if (added)
			RenderProfile::AddModel(isUnit ? RenderProfile::ModelKind::Unit : RenderProfile::ModelKind::Feature, object->id, object->currentLod);
	}
	flushBatch();
	if (batchActive)
		glUniform1f(modeLoc, 0.0f);
}

// Objects casting through the engine's shadow program, which is bound. `items` are the draw items
// of a material, or objects without one. From the first that is not plain on they are drawn one by
// one, so scripts find what was drawn before them.
template<typename Items>
void DrawShadowItems(const SimRenderBridge::RenderSnapshot& snap, const Items& items, Shader::IProgramObject* program)
{
	auto* batchedProgram = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL_INSTANCED);
	bool batching = ModelPieceBatch::Accepts(batchedProgram) && ModelPieceBatch::IsCurrent(program->GetObjID());
	PlainObjectScope scope;

	const auto submit = [&] {
		auto& batch = ModelPieceBatch::GetInstance();
		if (batch.Empty())
			return;
		program->Disable();
		batchedProgram->Enable();
		batch.Submit(true);
		batchedProgram->Disable();
		program->Enable();
	};
	int binTeam = -1; // the program has no team color
	const auto draw = [&](const auto& object, const LuaObjectLODMaterial* lodMat) {
		const DrawTraits traits = GetDrawTraits(snap, object, lodMat);
		if (batching && traits.plain) {
			AddToBatch(snap, object, traits, scope.Base());
			return;
		}
		if (std::exchange(batching, false))
			submit();
		if constexpr (std::is_same_v<std::remove_cvref_t<decltype(object)>, SimRenderBridge::UnitSnap>)
			DrawUnitSnapshotItem(snap, object, lodMat, nullptr, traits, &scope, binTeam);
		else
			DrawFeatureSnapshotItem(snap, object, lodMat, nullptr, traits, &scope, binTeam);
	};
	for (const auto& item : items) {
		using Item = std::remove_cvref_t<decltype(item)>;
		if constexpr (std::is_same_v<Item, UnitDrawItem>)
			draw(*item.unit, item.lodMat);
		else if constexpr (std::is_same_v<Item, FeatureDrawItem>)
			draw(*item.feature, item.lodMat);
		else
			draw(*item, nullptr);
	}
	submit();
}

// Same instanced batching path as DrawBatchedCustomItems, targeting a companion depth-only
// prepass program so vertex transforms are bit-identical to the color pass (`GL_EQUAL`).
template<typename Items>
void DrawBatchedDepthProgramItems(
	const SimRenderBridge::RenderSnapshot& snap,
	const Items& items,
	const LuaMatBin* bin,
	GLuint depthProg,
	const ShaderBatchInfo& colorBatch,
	const ShaderBatchInfo& depthBatch)
{
	using Item = typename Items::value_type;
	constexpr bool isUnit = std::is_same_v<Item, UnitDrawItem>;
	constexpr int objType = isUnit ? LUAOBJ_UNIT : LUAOBJ_FEATURE;

	auto& batch = ModelPieceBatch::GetInstance();
	const CMatrix44f viewMatrix = GetMatrix(GL_MODELVIEW_MATRIX);
	bool hasAnchor = false;
	const std::array<LuaMatUniform, 32>* anchorUniforms = nullptr;
	int unusedTeam = -1;
	bool batchActive = false;
	PlainObjectScope scope;

	const auto flushBatch = [&] {
		if (!batch.Empty()) {
			if (!batchActive) {
				glUniform1f(depthBatch.batchModeLoc, 1.0f);
				batchActive = true;
			}
			batch.Submit(true, true);
		}
	};

	for (const auto& item : items) {
		const auto* object = [&] {
			if constexpr (isUnit)
				return item.unit;
			else
				return item.feature;
		}();
		const DrawTraits traits = GetDrawTraits(snap, *object, item.lodMat);
		if (!traits.plain) {
			flushBatch();
			if (batchActive) {
				glUniform1f(depthBatch.batchModeLoc, 0.0f);
				batchActive = false;
			}
			hasAnchor = false;
			anchorUniforms = nullptr;
			ApplyObjectUniformsToProgram(bin, object->id, objType, depthProg);
			if constexpr (isUnit)
				DrawUnitSnapshotItem(snap, *object, item.lodMat, nullptr, traits, &scope, unusedTeam);
			else
				DrawFeatureSnapshotItem(snap, *object, item.lodMat, nullptr, traits, &scope, unusedTeam);
			continue;
		}
		scope.Leave();
		float4 instData{0.0f, 0.0f, 0.0f, 0.0f};
		const auto* objUniforms = bin->GetInstanceBatchUniforms(object->id, objType, false, colorBatch.batchDataLoc, instData);
		if (!hasAnchor || !bin->SameInstanceUniformArraysExcept(anchorUniforms, objUniforms, false, colorBatch.batchDataLoc)) {
			flushBatch();
			ApplyObjectUniformsToProgram(bin, object->id, objType, depthProg, "recoilInstanceData");
			hasAnchor = true;
			anchorUniforms = objUniforms;
		}
		const float alpha = [&] {
			if constexpr (isUnit)
				return object->cloaked ? IModelDrawerState::alphaValues.x : 1.0f;
			else
				return object->drawAlpha;
		}();
		const float4 teamColor = CModelDrawerHelper::GetTeamColor(object->team, alpha);
		bool added = false;
		ForPlainPieces(snap, *object, traits, viewMatrix, [&](const S3DModelPiece& piece, const CMatrix44f& matrix) {
			added |= batch.AddCustom(piece, matrix, teamColor, instData);
		});
		if (added)
			RenderProfile::AddModel(isUnit ? RenderProfile::ModelKind::Unit : RenderProfile::ModelKind::Feature, object->id, object->currentLod);
	}
	flushBatch();
	if (batchActive)
		glUniform1f(depthBatch.batchModeLoc, 0.0f);
}

template<typename BinMap>
void DrawDepthPrepass(const SimRenderBridge::RenderSnapshot& snap, const std::vector<const LuaMatBin*>& bins,
	const BinMap& binMap, const LuaMaterial*& prevMat, std::vector<const LuaMatBin*>& exactPrepassBins)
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

		const ShaderBatchInfo batchInfo = GetShaderBatchInfo(sh.openglID);
		const bool colorMayBatch = batchInfo.acceptsCustom;

		const GLint solidLoc = (bin->useCamera && bin->preList == 0 && bin->postList == 0)
			? batchInfo.solidLoc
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
				// Match the batched shading pass's rounding margin even when an item falls back
				// to one-by-one depth prepass draws.
				const float fallbackOffsetUnits = colorMayBatch ? 4.0f : 1.0f;
				if (colorMayBatch)
					glPolygonOffset(1.0f, 4.0f);
				int unusedTeam = -1;
				PlainObjectScope scope;
				std::optional<CMatrix44f> projection;
				auto* batchedProgram = GetBatchedDepthProgram();
				bool batching = ModelPieceBatch::Accepts(batchedProgram) && ModelPieceBatch::IsCurrent(zProg);
				const auto submit = [&] {
					auto& batch = ModelPieceBatch::GetInstance();
					if (batch.Empty())
						return;
					// A few units of room: these matrices are multiplied here and the shading pass's in
					// the driver, which may round differently. Further back never hides anything from it.
					glPolygonOffset(1.0f, 4.0f);
					batchedProgram->Enable();
					batch.Submit(true);
					batchedProgram->Disable();
					glUseProgram(zProg);
					glPolygonOffset(1.0f, fallbackOffsetUnits);
				};
				for (const auto& item : binMap.find(bin)->second) {
					const auto* object = getObject(item);
					const DrawTraits traits = GetDrawTraits(snap, *object, item.lodMat);
					const ScopedDepthIndices depthIndices(!traits.scripted &&
						(item.lodMat == nullptr || (item.lodMat->preDisplayList == 0 && item.lodMat->postDisplayList == 0)));
					if (batching && traits.plain) {
						if (!projection)
							projection = GetMatrix(GL_PROJECTION_MATRIX);
						AddToBatch(snap, *object, traits, scope.Base(), &*projection);
						continue;
					}
					// as for shadows: the rest one by one, after what came before
					if (std::exchange(batching, false))
						submit();
					if constexpr (unit)
						DrawUnitSnapshotItem(snap, *object, item.lodMat, nullptr, traits, &scope, unusedTeam);
					else
						DrawFeatureSnapshotItem(snap, *object, item.lodMat, nullptr, traits, &scope, unusedTeam);
				}
				submit();
				if (colorMayBatch)
					glPolygonOffset(1.0f, 1.0f);
				continue;
			}
		}

		if (g_cfgDepthPrepassSplit && batchInfo.depthProgLoc >= 0) {
			GLint depthHandle = 0;
			glGetUniformiv(sh.openglID, batchInfo.depthProgLoc, &depthHandle);
			const GLuint depthId = ResolveDepthPrepassProgram(depthHandle);
			if (depthId != 0) {
				const ShaderBatchInfo depthBatch = GetShaderBatchInfo(depthId);
				// Require identical batching capability so depth and GL_EQUAL color share exact vertex math.
				if (depthBatch.acceptsCustom == batchInfo.acceptsCustom) {
					if (usingSolid) {
						glUseProgram(0);
						glDisable(GL_CULL_FACE);
						usingSolid = false;
					}
					glDisable(GL_POLYGON_OFFSET_FILL);
					bin->Execute(*prevMat, false);
					prevMat = bin;
					glUseProgram(depthId);
					const auto& items = binMap.find(bin)->second;
					if (depthBatch.acceptsCustom) {
						DrawBatchedDepthProgramItems(snap, items, bin, depthId, batchInfo, depthBatch);
					} else {
						int unusedTeam = -1;
						PlainObjectScope scope;
						for (const auto& item : items) {
							const auto* object = getObject(item);
							ApplyObjectUniformsToProgram(bin, object->id, unit ? LUAOBJ_UNIT : LUAOBJ_FEATURE, depthId);
							if constexpr (unit)
								DrawUnitSnapshotItem(snap, *object, item.lodMat, nullptr, GetDrawTraits(snap, *object, item.lodMat), &scope, unusedTeam);
							else
								DrawFeatureSnapshotItem(snap, *object, item.lodMat, nullptr, GetDrawTraits(snap, *object, item.lodMat), &scope, unusedTeam);
						}
					}
					glUseProgram(sh.openglID);
					glEnable(GL_POLYGON_OFFSET_FILL);
					exactPrepassBins.push_back(bin);
					continue;
				}
			}
		}

		const GLint loc = batchInfo.prepassLoc;
		if (loc < 0)
			continue;
		if (usingSolid) {
			glUseProgram(0);
			glDisable(GL_CULL_FACE);
			usingSolid = false;
		}
		if (colorMayBatch)
			glPolygonOffset(1.0f, 4.0f);
		bin->Execute(*prevMat, false);
		prevMat = bin;
		glUniform1f(loc, 1.0f);
		int binTeam = -1;
		{
			PlainObjectScope scope;
			for (const auto& item : binMap.find(bin)->second) {
				if constexpr (unit)
					DrawUnitSnapshotItem(snap, *item.unit, item.lodMat, bin, GetDrawTraits(snap, *item.unit, item.lodMat), &scope, binTeam);
				else
					DrawFeatureSnapshotItem(snap, *item.feature, item.lodMat, bin, GetDrawTraits(snap, *item.feature, item.lodMat), &scope, binTeam);
			}
		}
		glUniform1f(loc, 0.0f);
		if (colorMayBatch)
			glPolygonOffset(1.0f, 1.0f);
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

float GetLodScale(LuaObjType objectType, bool shadow, bool reflect, bool refract)
{
	if (shadow)
		return LuaObjectDrawer::GetLODScaleShadow(objectType);
	if (reflect)
		return LuaObjectDrawer::GetLODScaleReflection(objectType);
	if (refract)
		return LuaObjectDrawer::GetLODScaleRefraction(objectType);
	return LuaObjectDrawer::GetLODScale(objectType);
}

std::uint8_t GetPassMask(bool shadow, bool alpha, bool reflect, bool refract)
{
	if (shadow)
		return alpha ? DrawFlags::SO_SHTRAN_FLAG : DrawFlags::SO_SHOPAQ_FLAG;
	if (reflect)
		return DrawFlags::SO_REFLEC_FLAG;
	if (refract)
		return DrawFlags::SO_REFRAC_FLAG;
	return alpha ? DrawFlags::SO_ALPHAF_FLAG : DrawFlags::SO_OPAQUE_FLAG;
}

void DrawBinnedUnits(
	const SimRenderBridge::RenderSnapshot& snap,
	LuaMatType matType,
	bool shadowPass,
	bool alphaPass, bool deferredPass = false)
{
	const bool reflect = IWater::GetWater()->DrawReflectionPass();
	const bool refract = IWater::GetWater()->DrawRefractionPass();
	const float lodScale = GetLodScale(LUAOBJ_UNIT, shadowPass, reflect, refract) * camera->GetLPPScale();

	auto& binMap = g_unitBinMap;
	auto& orderedBins = g_unitOrderedBins;
	auto& unbinned = g_unitUnbinned;
	for (auto& [k, v] : binMap)
		v.clear();
	orderedBins.clear();
	unbinned.clear();

	const auto* player = snap.FindPlayer(gu->myPlayerNum);
	const int controllee = player != nullptr ? player->controlledUnitId : -1;
	const auto passMask = GetPassMask(shadowPass, alphaPass, reflect, refract);

	for (const auto& u : snap.units) {
		if (u.model == nullptr || (u.drawFlag & passMask) == 0 ||
			SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw) ||
			(!alphaPass && !shadowPass && !reflect && controllee == u.id) ||
			((reflect || refract) && (u.drawFlag & (alphaPass ? DrawFlags::SO_OPAQUE_FLAG : DrawFlags::SO_ALPHAF_FLAG)) != 0))
			continue;
		if (shadowPass && !ShadowCasters::WantedSnapshot(u.drawMidPos, u.drawRadius, u.isIcon,
			(u.drawFlag & (DrawFlags::SO_OPAQUE_FLAG | DrawFlags::SO_ALPHAF_FLAG)) != 0))
			continue;

		LuaObjectMaterialData* matData = SimRenderBridge::FindUnitMaterial(u.id);
		if (matData != nullptr && matData->Enabled()) {
			const auto* objMat = matData->GetLuaMaterial(matType);
			const float shadowLen = shadowPass ? ShadowCasters::LevelLengthSnapshot(u.pos, LUAOBJ_UNIT) : -1.0f;
			const unsigned int lod = (shadowLen >= 0.0f)
				? ShadowCasters::Level(*matData, u.pos, LUAOBJ_UNIT, shadowLen)
				: matData->CalcLODForLength(camera->ProjectedDistance(u.pos) * lodScale, objMat->GetLastLOD());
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
				DrawShadowItems(snap, unbinned, po);
				po->Disable();
				glDisable(GL_POLYGON_OFFSET_FILL);
			}
		} else if (unitDrawer != nullptr) {
			if (alphaPass)
				unitDrawer->SetupAlphaDrawing(false);
			else
				unitDrawer->SetupOpaqueDrawing(deferredPass);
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
					DrawUnitSnapshotItem(snap, *u, nullptr, nullptr, GetUnscopedDrawTraits(*u), nullptr, binTeam);
					CModelDrawerHelper::PopModelRenderState(u->model);
					CModelDrawerHelper::PopModelRenderState(u->model->type);
				}
			}
			if (alphaPass)
				unitDrawer->ResetAlphaDrawing(false);
			else
				unitDrawer->ResetOpaqueDrawing(deferredPass);
		}
	}

	if (orderedBins.empty())
		return;
	ScopedModelDrawerImpl<CUnitDrawer> legacy(true, false, false);
	LuaObjectDrawer::SetMaterialDrawState(LUAOBJ_UNIT, matType);
	LuaObjectDrawer::PushMaterialState(alphaPass && !shadowPass);
	const LuaMaterial* prevMat = &LuaMaterial::defMat;
	std::vector<const LuaMatBin*> exactPrepassBins;
	if (matType == LUAMAT_OPAQUE && !deferredPass && !refract && g_cfgDepthPrepass)
		DrawDepthPrepass(snap, orderedBins, binMap, prevMat, exactPrepassBins);
	for (const LuaMatBin* bin : orderedBins) {
		bin->Execute(*prevMat, deferredPass);
		prevMat = bin;
		if (deferredPass && !bin->shaders[deferredPass].ValidForPass(LuaMatShader::LUASHADER_PASS_DFR))
			continue;
		if (bin->HasDrawCall() && eventHandler.DrawMaterial(bin))
			continue;
		const auto& items = binMap.find(bin)->second;
		if (shadowPass && bin->shaders[deferredPass].IsEngineType()) {
			DrawShadowItems(snap, items, shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL));
			continue;
		}
		const bool exactDepth = !exactPrepassBins.empty() &&
			std::find(exactPrepassBins.begin(), exactPrepassBins.end(), bin) != exactPrepassBins.end();
		GLint savedDepthFunc = GL_LEQUAL;
		if (exactDepth) {
			glGetIntegerv(GL_DEPTH_FUNC, &savedDepthFunc);
			glDepthFunc(GL_EQUAL);
			glDepthMask(GL_FALSE);
		}
		if (!shadowPass && !deferredPass && bin->shaders[0].IsCustomType()) {
			const ShaderBatchInfo batchInfo = GetShaderBatchInfo(bin->shaders[0].openglID);
			if (batchInfo.acceptsCustom) {
				DrawBatchedCustomItems(snap, items, bin, batchInfo.batchModeLoc, batchInfo.batchDataLoc, alphaPass, deferredPass);
				if (exactDepth) {
					glDepthMask(GL_TRUE);
					glDepthFunc(savedDepthFunc);
				}
				continue;
			}
		}
		int binTeam = -1;
		PlainObjectScope scope;
		for (const auto& item : items) {
			DrawUnitSnapshotItem(snap, *item.unit, item.lodMat, bin, GetDrawTraits(snap, *item.unit, item.lodMat), &scope, binTeam, deferredPass);
		}
		if (exactDepth) {
			glDepthMask(GL_TRUE);
			glDepthFunc(savedDepthFunc);
		}
	}

	if (prevMat != &LuaMaterial::defMat) {
		LuaMaterial::defMat.Execute(*prevMat, deferredPass);
		prevMat = &LuaMaterial::defMat;
	}
	LuaObjectDrawer::PopMaterialState();
}

void DrawBinnedFeatures(
	const SimRenderBridge::RenderSnapshot& snap,
	LuaMatType matType,
	bool shadowPass,
	bool alphaPass, bool deferredPass = false)
{
	const bool reflect = IWater::GetWater()->DrawReflectionPass();
	const bool refract = IWater::GetWater()->DrawRefractionPass();
	const float lodScale = GetLodScale(LUAOBJ_FEATURE, shadowPass, reflect, refract) * camera->GetLPPScale();

	auto& binMap = g_featureBinMap;
	auto& orderedBins = g_featureOrderedBins;
	auto& unbinned = g_featureUnbinned;
	for (auto& [k, v] : binMap)
		v.clear();
	orderedBins.clear();
	unbinned.clear();

	const auto passMask = GetPassMask(shadowPass, alphaPass, reflect, refract);

	for (const auto& f : snap.features) {
		if (f.model == nullptr || (f.drawFlag & passMask) == 0 ||
			SimRenderBridge::GetRenderFeatureNoDraw(f.id, f.noDraw) ||
			((reflect || refract) && (f.drawFlag & (alphaPass ? DrawFlags::SO_OPAQUE_FLAG : DrawFlags::SO_ALPHAF_FLAG)) != 0))
			continue;
		if (shadowPass && !ShadowCasters::WantedSnapshot(f.drawMidPos, f.drawRadius, false,
			(f.drawFlag & (DrawFlags::SO_OPAQUE_FLAG | DrawFlags::SO_ALPHAF_FLAG)) != 0))
			continue;

		LuaObjectMaterialData* matData = SimRenderBridge::FindFeatureMaterial(f.id);
		if (matData != nullptr && matData->Enabled()) {
			const auto* objMat = matData->GetLuaMaterial(matType);
			const float shadowLen = shadowPass ? ShadowCasters::LevelLengthSnapshot(f.pos, LUAOBJ_FEATURE) : -1.0f;
			const unsigned int lod = (shadowLen >= 0.0f)
				? ShadowCasters::Level(*matData, f.pos, LUAOBJ_FEATURE, shadowLen)
				: matData->CalcLODForLength(camera->ProjectedDistance(f.pos) * lodScale, objMat->GetLastLOD());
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
				DrawShadowItems(snap, unbinned, po);
				po->Disable();
				glDisable(GL_POLYGON_OFFSET_FILL);
			}
		} else if (featureDrawer != nullptr) {
			if (alphaPass)
				featureDrawer->SetupAlphaDrawing(false);
			else
				featureDrawer->SetupOpaqueDrawing(deferredPass);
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
					DrawFeatureSnapshotItem(snap, *f, nullptr, nullptr, GetUnscopedDrawTraits(*f), nullptr, binTeam);
					CModelDrawerHelper::PopModelRenderState(f->model);
					CModelDrawerHelper::PopModelRenderState(f->model->type);
				}
			}
			if (alphaPass)
				featureDrawer->ResetAlphaDrawing(false);
			else
				featureDrawer->ResetOpaqueDrawing(deferredPass);
		}
	}

	if (orderedBins.empty())
		return;
	ScopedModelDrawerImpl<CFeatureDrawer> legacy(true, false, false);
	LuaObjectDrawer::SetMaterialDrawState(LUAOBJ_FEATURE, matType);
	LuaObjectDrawer::PushMaterialState(alphaPass && !shadowPass);
	const LuaMaterial* prevMat = &LuaMaterial::defMat;
	std::vector<const LuaMatBin*> exactPrepassBins;
	if (matType == LUAMAT_OPAQUE && !deferredPass && !refract && g_cfgDepthPrepass)
		DrawDepthPrepass(snap, orderedBins, binMap, prevMat, exactPrepassBins);
	for (const LuaMatBin* bin : orderedBins) {
		bin->Execute(*prevMat, deferredPass);
		prevMat = bin;
		if (deferredPass && !bin->shaders[deferredPass].ValidForPass(LuaMatShader::LUASHADER_PASS_DFR))
			continue;
		if (bin->HasDrawCall() && eventHandler.DrawMaterial(bin))
			continue;
		const auto& items = binMap.find(bin)->second;
		if (shadowPass && bin->shaders[deferredPass].IsEngineType()) {
			DrawShadowItems(snap, items, shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_MODEL));
			continue;
		}
		const bool exactDepth = !exactPrepassBins.empty() &&
			std::find(exactPrepassBins.begin(), exactPrepassBins.end(), bin) != exactPrepassBins.end();
		GLint savedDepthFunc = GL_LEQUAL;
		if (exactDepth) {
			glGetIntegerv(GL_DEPTH_FUNC, &savedDepthFunc);
			glDepthFunc(GL_EQUAL);
			glDepthMask(GL_FALSE);
		}
		if (!shadowPass && !deferredPass && bin->shaders[0].IsCustomType()) {
			const ShaderBatchInfo batchInfo = GetShaderBatchInfo(bin->shaders[0].openglID);
			if (batchInfo.acceptsCustom) {
				DrawBatchedCustomItems(snap, items, bin, batchInfo.batchModeLoc, batchInfo.batchDataLoc, alphaPass, deferredPass);
				if (exactDepth) {
					glDepthMask(GL_TRUE);
					glDepthFunc(savedDepthFunc);
				}
				continue;
			}
		}
		int binTeam = -1;
		PlainObjectScope scope;
		for (const auto& item : items) {
			DrawFeatureSnapshotItem(snap, *item.feature, item.lodMat, bin, GetDrawTraits(snap, *item.feature, item.lodMat), &scope, binTeam, deferredPass);
		}
		if (exactDepth) {
			glDepthMask(GL_TRUE);
			glDepthFunc(savedDepthFunc);
		}
	}

	if (prevMat != &LuaMaterial::defMat) {
		LuaMaterial::defMat.Execute(*prevMat, deferredPass);
	}
	LuaObjectDrawer::PopMaterialState();
}

} // namespace

void UpdatePoses(const SimRenderBridge::RenderSnapshot& snap, bool force)
{
	RECOIL_DETAILED_TRACY_ZONE;

	const float timeOffset = globalRendering->timeOffset;
	const CMatrix44f& vp = camera->GetViewProjectionMatrix();
	if (!force && g_lastPosesSnap == &snap && g_lastPosesFrame == snap.frameNum &&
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
		dist = std::max(0.0f, CGround::LinePlaneCol(camPos, camDir, 150000.0f, (snap.minHeight + snap.maxHeight) * 0.5f));
	const float iconZoomDist = dist;
	CUnitDrawer::SetIconCamera(iconSizeBase, iconZoomDist);
	const bool useScreenIcons = CUnitDrawer::UseScreenIcons();
	const bool useGroundDistance = camHandler->GetCurrentController().GetUseDistToGroundForIcons();
	const float groundDistance = camera->GetPos().y - (snap.minHeight + snap.maxHeight) * 0.5f;
	const float iconDistance = CUnitDrawer::GetUnitIconDist(0.0f);

	const UnitIconProjection iconProjection(camera->GetViewProjectionMatrix(), camera->GetRight(), camera->viewport[2]);
	const int myAllyTeam = gu->myAllyTeam;
	const bool fullView = gu->spectatingFullView;

	for_mt_chunk(0, snap.units.size(), [&](int index) {
		const auto& u = snap.units[index];
		const auto* transporter = (u.transporterId >= 0) ? snap.FindUnit(u.transporterId) : nullptr;
		u.drawPos = transporter != nullptr
			? u.preFrameTra.t + (transporter->pos - transporter->preFrameTra.t) * timeOffset
			: mix(u.preFrameTra.t, u.pos, timeOffset);
		const float3 error = fullView ? ZeroVector : snap.GetUnitErrorVector(u, myAllyTeam);
		u.drawTransform = CMatrix44f(u.drawPos + error, -u.rightdir, u.updir, u.frontdir);
		u.drawMidPos = u.drawPos + u.modelMidOffset;
		u.inView = camera->InView(u.drawMidPos, u.drawRadius);

		const bool noDraw = SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw);
		const bool drawIcon = SimRenderBridge::GetRenderUnitDrawIcon(u.id, u.drawIcon);
		const std::size_t iconIdx = ResolveUnitIconIndex(u, myAllyTeam, fullView);
		const bool inLos = fullView || u.inLosMask.Contains(myAllyTeam);
		const bool inRadar = u.inRadarMask.Contains(myAllyTeam);
		if (!useScreenIcons) {
			u.isIcon = false;
			if (iconIdx == icon::INVALID_ICON_INDEX)
				return;
			const float distance = useGroundDistance ? groundDistance * groundDistance : u.pos.SqDistance(camera->GetPos());
			const float threshold = iconDistance * iconDistance * 750.0f * icon::iconHandler.GetIconData(iconIdx).GetDistanceSq();
			u.isIcon = inLos ? (!noDraw && !u.isInVoid && distance > threshold && u.inView) : inRadar;
			return;
		}
		if (!drawIcon || (game->hideInterface && iconHideWithUI) ||
			iconIdx == icon::INVALID_ICON_INDEX || u.health <= 0.0f || u.beingBuilt || noDraw || u.isInVoid)
		{
			u.isIcon = false;
			u.drawIconRadius = u.iconRadius;
			return;
		}

		const auto& iconData = icon::iconHandler.GetIconData(iconIdx);
		float mult = iconData.GetSize();
		if (iconData.GetRadiusAdjust())
			mult *= (u.radius / iconData.GetRadiusScale());
		mult = mult * 0.75f + 0.25f;

		const float limit = (iconSizeBase * 0.5f) * mult;
		const float projectedRadius = iconProjection.GetProjectedRadius(u.pos, u.radius);
		u.drawIconRadius = u.radius * ((limit * 0.9) / projectedRadius);

		if (!inLos) {
			u.isIcon = inRadar;
		} else {
			u.isIcon = (iconZoomDist / mult > iconFadeStart) && (projectedRadius < limit * 0.9);
		}
	}, 256);

	const float featureDrawDistance = g_cfgFeatureDrawDist;
	const float featureFadeDistance = std::min(g_cfgFeatureFadeDist, featureDrawDistance);
	const float3 playerCamPos = camera->GetPos();
	const float unitsPerPixel = camera->GetLPPScale(); // at distance 1

	for_mt_chunk(0, snap.features.size(), [&](int index) {
		const auto& f = snap.features[index];
		f.drawPos = mix(f.preFrameTra.t, f.pos, timeOffset);
		f.drawTransform = CMatrix44f(f.drawPos, -f.rightdir, f.updir, f.frontdir);
		f.drawMidPos = f.drawPos + f.modelMidOffset;
		f.inView = camera->InView(f.drawMidPos, f.drawRadius);

		const float minPixels = SimRenderBridge::GetRenderFeatureMinPixels(f.id, f.minDrawPixels);
		const bool allowFade = SimRenderBridge::GetRenderFeatureFade(f.id, !f.noFade);
		if (minPixels > 0.0f && 2.0f * f.drawRadius < minPixels * unitsPerPixel * camera->ProjectedDistance(f.drawMidPos)) {
			f.drawAlpha = 0.0f; // in no pass
		} else if (!allowFade) {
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
	}, 256);
}

void CaptureModelPasses(const SimRenderBridge::RenderSnapshot& snap)
{
	EnsureRenderConfigCached();
	g_shaderBatchCache.clear();
	const auto* reflectionCamera = IWater::GetWater()->CanDrawReflectionPass()
		? CCameraHandler::GetCamera(CCamera::CAMTYPE_UWREFL) : nullptr;
	const auto* shadowCamera = (shadowHandler.shadowGenBits & CShadowHandler::SHADOWGEN_BIT_MODEL) != 0
		? CCameraHandler::GetCamera(CCamera::CAMTYPE_SHADOW) : nullptr;
	const auto selectPasses = [&](const auto& object, bool alpha, bool reflect, bool refract) {
		if (object.inView) {
			object.drawFlag |= alpha ? DrawFlags::SO_ALPHAF_FLAG : DrawFlags::SO_OPAQUE_FLAG;
			if (refract)
				object.drawFlag |= DrawFlags::SO_REFRAC_FLAG;
		}
		if (reflect && reflectionCamera != nullptr &&
		    reflectionCamera->InView(object.drawMidPos, object.drawRadius) &&
		    CModelDrawerHelper::ObjectVisibleReflection(object.drawMidPos, reflectionCamera->GetPos(), object.drawRadius))
			object.drawFlag |= DrawFlags::SO_REFLEC_FLAG;
		if (shadowCamera != nullptr && shadowCamera->InView(object.drawMidPos, object.drawRadius))
			object.drawFlag |= alpha ? DrawFlags::SO_SHTRAN_FLAG : DrawFlags::SO_SHOPAQ_FLAG;
	};

	for (const auto& u : snap.units) {
		u.drawFlag = u.isIcon ? DrawFlags::SO_DRICON_FLAG : DrawFlags::SO_NODRAW_FLAG;
		if (u.model != nullptr && !u.isIcon && !u.isInVoid && UnitVisibleToViewer(u) &&
		    !SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw) && worldDrawBounds::Contains(u.drawPos))
			selectPasses(u, u.cloaked, true, u.isInWater);
	}

	for (const auto& f : snap.features) {
		f.drawFlag = DrawFlags::SO_NODRAW_FLAG;
		if (!worldDrawBounds::Contains(f.drawPos))
			continue;

		if (f.model != nullptr && f.drawAlpha > 0.0f && !f.isInVoid && FeatureVisibleToViewer(f) &&
		    !SimRenderBridge::GetRenderFeatureNoDraw(f.id, f.noDraw))
			selectPasses(f, f.drawAlpha < 1.0f, f.inView, f.isInWater && SimRenderBridge::GetRenderFeatureFade(f.id, !f.noFade));
		// Match CFeatureDrawerData: the public draw transform advances only
		// when the feature participates in a model pass or opts into updates.
		const bool drawn = f.drawFlag > DrawFlags::SO_NODRAW_FLAG && f.drawFlag < DrawFlags::SO_DRICON_FLAG;
		if (drawn || SimRenderBridge::GetRenderFeatureAlwaysUpdateMat(f.id, f.alwaysUpdateMat))
			SimRenderBridge::SetRenderFeatureTransform(f.id, f.drawTransform);
	}

#ifndef HEADLESS
	if (globalRendering->haveGL4) {
		if (!g_unitUploads.empty())
			std::erase_if(g_unitUploads, [&](const auto& item) { return snap.FindUnit(item.first) == nullptr; });
		if (!g_featureUploads.empty())
			std::erase_if(g_featureUploads, [&](const auto& item) { return snap.FindFeature(item.first) == nullptr; });
		const bool skipCustom = g_cfgSnapshotOpt;
		const auto upload = [&](const auto& object, bool visible, bool force,
		                        const LuaObjectMaterialData* matData, std::uint32_t engineDrawMask,
		                        ModelUploads& uploads) {
			object.worldTransformOffset = ~0u;
			object.uniformOffset = ~0u;
			object.bindPoseOffset = ~0u;
			if (object.model == nullptr || (!force && (object.drawFlag & ~DrawFlags::SO_DRICON_FLAG) == 0))
				return;
			if (skipCustom && !force && HasAllCustomMaterials(matData, object.drawFlag, engineDrawMask))
				return;
			UploadModelForBatchedGL4(snap, object, visible, uploads);
		};
		for (const auto& u : snap.units)
			upload(u, UnitVisibleToViewer(u),
			       SimRenderBridge::GetRenderUnitAlwaysUpdateMat(u.id, u.alwaysUpdateMat),
			       skipCustom ? SimRenderBridge::FindUnitMaterial(u.id) : nullptr,
			       skipCustom ? SimRenderBridge::GetRenderUnitEngineDrawMask(u.id, u.engineDrawMask) : ~0u,
			       g_unitUploads);
		for (const auto& f : snap.features)
			upload(f, FeatureVisibleToViewer(f),
			       SimRenderBridge::GetRenderFeatureAlwaysUpdateMat(f.id, f.alwaysUpdateMat),
			       skipCustom ? SimRenderBridge::FindFeatureMaterial(f.id) : nullptr,
			       skipCustom ? SimRenderBridge::GetRenderFeatureEngineDrawMask(f.id, f.engineDrawMask) : ~0u,
			       g_featureUploads);
	}
#endif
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

void DrawDeferredModels(const SimRenderBridge::RenderSnapshot& snap, LuaObjType type)
{
	if (type == LUAOBJ_UNIT)
		DrawBinnedUnits(snap, LUAMAT_OPAQUE, false, false, true);
	else
		DrawBinnedFeatures(snap, LUAMAT_OPAQUE, false, false, true);
}

void DrawOpaqueUnits(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CUnitDrawer::DrawDeferred() && !IWater::GetWater()->DrawReflectionPass() && !IWater::GetWater()->DrawRefractionPass())
		LuaObjectDrawer::DrawDeferredPass(LUAOBJ_UNIT);
	if (CUnitDrawer::DrawForward())
		DrawBinnedUnits(snap, IWater::GetWater()->DrawReflectionPass() ? LUAMAT_OPAQUE_REFLECT : LUAMAT_OPAQUE, false, false);
}

void DrawOpaqueFeatures(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (CFeatureDrawer::DrawDeferred() && !IWater::GetWater()->DrawReflectionPass() && !IWater::GetWater()->DrawRefractionPass())
		LuaObjectDrawer::DrawDeferredPass(LUAOBJ_FEATURE);
	if (CFeatureDrawer::DrawForward())
		DrawBinnedFeatures(snap, IWater::GetWater()->DrawReflectionPass() ? LUAMAT_OPAQUE_REFLECT : LUAMAT_OPAQUE, false, false);
}

void DrawAlphaUnits(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DrawBinnedUnits(snap, IWater::GetWater()->DrawReflectionPass() ? LUAMAT_ALPHA_REFLECT : LUAMAT_ALPHA, false, true);
	unitDrawer->DrawCapturedGhosts();
}

void DrawAlphaFeatures(const SimRenderBridge::RenderSnapshot& snap)
{
	RECOIL_DETAILED_TRACY_ZONE;
	DrawBinnedFeatures(snap, IWater::GetWater()->DrawReflectionPass() ? LUAMAT_ALPHA_REFLECT : LUAMAT_ALPHA, false, true);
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
		return def != nullptr ? icon::iconHandler.GetIconIdxOrDefault(SimRenderBridge::GetRenderUnitDefIcon(*def)) : icon::INVALID_ICON_INDEX;
	}
	return inRadar ? icon::iconHandler.GetDefaultIconIdx() : icon::INVALID_ICON_INDEX;

}

void ClearCaches()
{
	shaderHandler->ReleaseProgramObjects(BATCH_PROGRAM_CLASS);
	spring::unordered_map<GLuint, ShaderBatchInfo>().swap(g_shaderBatchCache);
#ifndef HEADLESS
	g_unitUploads.clear();
	g_featureUploads.clear();
#endif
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
