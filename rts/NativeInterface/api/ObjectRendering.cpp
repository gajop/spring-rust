/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ObjectRendering.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <vector>

#include "Lua/LuaMaterial.h"
#include "Lua/LuaOpenGLUtils.h"
#include "NativeInterface/GfxLifecycle.h"
#include "NativeInterface/api/Gfx.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/LuaObjectDrawer.h"
#include "Rendering/Models/LocalModel.hpp"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Objects/SolidObject.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"
#include "System/UnorderedMap.hpp"

namespace {

struct NativeMaterialEntry {
	LuaMatRef matref;
	LuaMatType materialType = LUAMAT_OPAQUE;
	GLuint preDisplayList = 0;
	GLuint postDisplayList = 0;
};

static spring::unordered_map<uint32_t, NativeMaterialEntry> nativeMaterials;
static uint32_t nextMaterialHandle = 1;

// One kind of object's rendering setup, made once and copied onto each object of that kind.
struct ObjectTemplate {
	struct PieceList {
		uint32_t lod;    // 0-based
		uint32_t piece;  // 0-based
		uint32_t glList; // GL display list, 0, or LocalModelPiece::HIDE_LOD_GEOMETRY
	};

	ObjectRenderingObjectType objectType = OBJECT_RENDERING_UNIT;
	LuaObjectMaterialData matData;
	std::vector<PieceList> pieceLists;
};

static spring::unordered_map<int32_t, ObjectTemplate> objectTemplates;
static int32_t nextTemplateID = 1;

static const Error INVALID_OBJECT_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid object ID",
};

static const Error INVALID_ARGUMENT_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid object rendering argument",
};

static const Error NOT_FOUND_ERROR = {
	.code = native_error::NotFound,
	.message = "Object rendering resource was not found",
};

static LuaObjType ToLuaObjectType(ObjectRenderingObjectType objectType)
{
	return (objectType == OBJECT_RENDERING_FEATURE) ? LUAOBJ_FEATURE : LUAOBJ_UNIT;
}

static ObjectTemplate* FindTemplate(int32_t templateID)
{
	const auto it = objectTemplates.find(templateID);
	return (it != objectTemplates.end()) ? &it->second : nullptr;
}

// Who owns per-object uniforms in a material bin: objects by their own ID, a template by its
// negated ID (IDs start at 1, so no object shares one), both under the kind of object they are.
struct UniformOwner {
	int id;
	LuaObjType objType;
};

static bool GetUniformOwner(ObjectRenderingObjectType objectType, int objectID, UniformOwner* owner)
{
	if (objectType != OBJECT_RENDERING_TEMPLATE) {
		*owner = {objectID, ToLuaObjectType(objectType)};
		return true;
	}
	const ObjectTemplate* objectTemplate = FindTemplate(objectID);
	if (objectTemplate == nullptr)
		return false;
	*owner = {-objectID, ToLuaObjectType(objectTemplate->objectType)};
	return true;
}

static CSolidObject* GetObject(ObjectRenderingObjectType objectType, int objectID)
{
	if (objectType == OBJECT_RENDERING_FEATURE)
		return featureHandler.GetFeature(objectID);

	return unitHandler.GetUnit(objectID);
}

static LuaMatType ToLuaMaterialType(ObjectRenderingMaterialType materialType)
{
	switch (materialType) {
		case OBJECT_RENDERING_ALPHA:          return LUAMAT_ALPHA;
		case OBJECT_RENDERING_OPAQUE:         return LUAMAT_OPAQUE;
		case OBJECT_RENDERING_ALPHA_REFLECT:  return LUAMAT_ALPHA_REFLECT;
		case OBJECT_RENDERING_OPAQUE_REFLECT: return LUAMAT_OPAQUE_REFLECT;
		case OBJECT_RENDERING_SHADOW:         return LUAMAT_SHADOW;
	}

	return LuaMatType(-1);
}

static LuaObjectMaterialData* GetObjectMaterialData(ObjectRenderingObjectType objectType, int objectID, bool createIfMissing)
{
	if (objectType == OBJECT_RENDERING_TEMPLATE) {
		ObjectTemplate* objectTemplate = FindTemplate(objectID);
		return (objectTemplate != nullptr) ? &objectTemplate->matData : nullptr;
	}
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		if (objectType == OBJECT_RENDERING_FEATURE) {
			return createIfMissing
				? SimRenderBridge::GetOrCreateFeatureMaterial(objectID)
				: SimRenderBridge::FindFeatureMaterial(objectID);
		}
		return createIfMissing
			? SimRenderBridge::GetOrCreateUnitMaterial(objectID)
			: SimRenderBridge::FindUnitMaterial(objectID);
	}
	CSolidObject* object = GetObject(objectType, objectID);
	return (object != nullptr) ? object->GetLuaMaterialData() : nullptr;
}

static LuaObjectMaterial* GetObjectMaterialFromData(
	LuaObjectMaterialData* matData,
	ObjectRenderingMaterialType materialType)
{
	if (matData == nullptr)
		return nullptr;
	const LuaMatType luaMaterialType = ToLuaMaterialType(materialType);
	if (luaMaterialType < 0 || luaMaterialType >= LUAMAT_TYPE_COUNT)
		return nullptr;

	return matData->GetLuaMaterial(luaMaterialType);
}

static LuaObjectLODMaterial* GetObjectLODMaterialFromData(
	LuaObjectMaterialData* matData,
	ObjectRenderingMaterialType materialType,
	uint32_t lodLevel)
{
	if (lodLevel == 0)
		return nullptr;

	LuaObjectMaterial* objectMaterial = GetObjectMaterialFromData(matData, materialType);
	return (objectMaterial != nullptr) ? objectMaterial->GetMaterial(lodLevel - 1) : nullptr;
}

static bool BuildMaterial(const ObjectMaterialDescriptor& descriptor, LuaMatType materialType, LuaMaterial& material)
{
	if (descriptor.shaderID < 0 && descriptor.shader == nullptr)
		return false;

	material = LuaMaterial(materialType);
	for (int pass = 0; pass < LuaMatShader::LUASHADER_PASS_CNT; ++pass) {
		if (descriptor.shaderID >= 0) {
			uint32_t glProgramID = 0;
			if (!GetNativeGfxShaderProgram(static_cast<uint32_t>(descriptor.shaderID), &glProgramID))
				return false;
			material.shaders[pass].SetCustomTypeFromID(glProgramID);
		} else {
			material.shaders[pass].SetEngineTypeFromKey(descriptor.shader);
		}
	}

	material.useCamera = descriptor.useCamera;
	material.order = descriptor.order;
	material.cullingMode = descriptor.culling;
	if (descriptor.textureCount > CGlobalRendering::MAX_TEXTURE_UNITS)
		return false;

	for (uint32_t texture = 0; texture < descriptor.textureCount; ++texture) {
		if (descriptor.textureUnits == nullptr || descriptor.textureNames == nullptr ||
			descriptor.textureNames[texture] == nullptr ||
			descriptor.textureUnits[texture] >= CGlobalRendering::MAX_TEXTURE_UNITS)
			return false;
		const uint32_t unit = descriptor.textureUnits[texture];
		if (!LuaOpenGLUtils::ParseTextureImage(nullptr, material.textures[unit], descriptor.textureNames[texture]))
			return false;
		material.textures[unit].Enable(true);
	}

	if (descriptor.preList != 0 && !GetNativeGfxDisplayList(descriptor.preList, &material.preList))
		return false;
	if (descriptor.postList != 0 && !GetNativeGfxDisplayList(descriptor.postList, &material.postList))
		return false;

	material.Finalize();
	return true;
}

static void SetFailure(ObjectRenderingResult* result, const Error* error)
{
	result->error = error;
	result->success = false;
}

static void NativeGetLOD(const GetObjectLODQuery* query, GetObjectLODResult* result)
{
	result->error = nullptr;
	result->lodCount = 0;
	result->currentLOD = 0;

	const LuaObjectMaterialData* materialData = GetObjectMaterialData(query->objectType, query->objectID, false);
	if (materialData == nullptr) {
		if (SimRenderBridge::RenderSnapshotPtr() != nullptr)
			return;
		result->error = &INVALID_OBJECT_ERROR;
		return;
	}

	result->lodCount = materialData->GetLODCount();
	result->currentLOD = materialData->GetCurrentLOD();
}

static void NativeSetLODCount(const SetObjectLODCountQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	if (query->objectType == OBJECT_RENDERING_TEMPLATE || SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		if (query->lodCount > 1024) {
			SetFailure(result, &INVALID_ARGUMENT_ERROR);
			return;
		}
		LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
		if (matData == nullptr) {
			SetFailure(result, &INVALID_OBJECT_ERROR);
			return;
		}
		matData->SetLODCount(query->lodCount);
		result->success = true;
		return;
	}

	CSolidObject* object = GetObject(query->objectType, query->objectID);
	if (object == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}

	if (query->lodCount > 1024) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	LuaObjectDrawer::SetObjectLOD(object, ToLuaObjectType(query->objectType), query->lodCount);
	result->success = true;
}

static void NativeSetLODDistance(const SetObjectLODDistanceQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
	if (matData == nullptr || query->lodLevel == 0) {
		SetFailure(result, (matData == nullptr) ? &INVALID_OBJECT_ERROR : &INVALID_ARGUMENT_ERROR);
		return;
	}

	// Same projection scale as LuaObjectRendering::SetLODDistance.
	matData->SetLODLength(
		query->lodLevel - 1, query->distance * 0.0010786811520132682f);
	result->success = true;
}

static void NativeSetLODLength(const SetObjectLODLengthQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}

	matData->SetLODLength(query->lodLevel - 1, query->length);
	result->success = true;
}

// A piece list as stored per object: a GL display list, 0 for the mesh, or the hide marker.
static bool ResolvePieceList(uint32_t displayList, uint32_t* storedList)
{
	*storedList = 0;
	if (displayList == LocalModelPiece::HIDE_LOD_GEOMETRY) {
		*storedList = LocalModelPiece::HIDE_LOD_GEOMETRY;
		return true;
	}
	if (displayList == 0)
		return true;
	uint32_t glID = 0;
	if (!GetNativeGfxDisplayList(displayList, &glID))
		return false;
	*storedList = glID;
	return true;
}

static void NativeSetPieceList(const SetObjectPieceListQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	if (query->objectType == OBJECT_RENDERING_TEMPLATE) {
		ObjectTemplate* objectTemplate = FindTemplate(query->objectID);
		if (objectTemplate == nullptr) {
			SetFailure(result, &INVALID_OBJECT_ERROR);
			return;
		}
		if (query->lodLevel == 0 || query->piece == 0) {
			SetFailure(result, &INVALID_ARGUMENT_ERROR);
			return;
		}
		uint32_t storedList = 0;
		if (!ResolvePieceList(query->displayList, &storedList)) {
			SetFailure(result, &NOT_FOUND_ERROR);
			return;
		}
		const ObjectTemplate::PieceList entry = {query->lodLevel - 1, query->piece - 1, storedList};
		auto& lists = objectTemplate->pieceLists;
		const auto same = [&](const ObjectTemplate::PieceList& e) { return e.lod == entry.lod && e.piece == entry.piece; };
		const auto it = std::find_if(lists.begin(), lists.end(), same);
		if (it != lists.end())
			*it = entry;
		else
			lists.push_back(entry);
		result->success = true;
		return;
	}

	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		if (query->lodLevel == 0 || query->piece == 0) {
			SetFailure(result, &INVALID_ARGUMENT_ERROR);
			return;
		}
		uint32_t storedList = 0;
		if (query->displayList == LocalModelPiece::HIDE_LOD_GEOMETRY) {
			storedList = LocalModelPiece::HIDE_LOD_GEOMETRY;
		} else if (query->displayList != 0) {
			uint32_t glID = 0;
			if (!GetNativeGfxDisplayList(query->displayList, &glID)) {
				SetFailure(result, &NOT_FOUND_ERROR);
				return;
			}
			storedList = glID;
		}
		if (query->objectType == OBJECT_RENDERING_FEATURE) {
			SimRenderBridge::SetRenderFeaturePieceList(query->objectID, query->lodLevel - 1, query->piece - 1, storedList);
		} else {
			SimRenderBridge::SetRenderUnitPieceList(query->objectID, query->lodLevel - 1, query->piece - 1, storedList);
		}
		result->success = true;
		return;
	}

	CSolidObject* object = GetObject(query->objectType, query->objectID);
	if (object == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}
	if (query->lodLevel == 0 || query->piece == 0 || !object->localModel.HasPiece(query->piece - 1)) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	LocalModelPiece* piece = object->localModel.GetPiece(query->piece - 1);
	if (piece->lodDispLists.size() <= query->lodLevel - 1)
		piece->SetLODCount(query->lodLevel);

	if (query->displayList == LocalModelPiece::HIDE_LOD_GEOMETRY) {
		piece->lodDispLists[query->lodLevel - 1] = LocalModelPiece::HIDE_LOD_GEOMETRY;
	} else if (query->displayList != 0) {
		uint32_t glID = 0;
		if (!GetNativeGfxDisplayList(query->displayList, &glID)) {
			SetFailure(result, &NOT_FOUND_ERROR);
			return;
		}
		piece->lodDispLists[query->lodLevel - 1] = glID;
	} else {
		piece->lodDispLists[query->lodLevel - 1] = 0;
	}

	result->success = true;
}

static void NativeSetMaterial(const SetObjectMaterialQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
	LuaObjectLODMaterial* lodMaterial = GetObjectLODMaterialFromData(matData, query->materialType, query->lodLevel);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}
	if (lodMaterial == nullptr) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	LuaMaterial material;
	if (!BuildMaterial(query->material, ToLuaMaterialType(query->materialType), material)) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	lodMaterial->matref = luaMatHandler.GetRef(material);
	lodMaterial->preDisplayList = material.preList;
	lodMaterial->postDisplayList = material.postList;
	result->success = true;
}

static void NativeCreateMaterial(const CreateObjectMaterialQuery* query, CreateObjectMaterialResult* result)
{
	result->error = nullptr;
	result->materialHandle = 0;

	const LuaMatType luaMaterialType = ToLuaMaterialType(query->materialType);
	if (luaMaterialType < 0 || luaMaterialType >= LUAMAT_TYPE_COUNT) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	LuaMaterial material;
	if (!BuildMaterial(query->material, luaMaterialType, material)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	LuaMatRef matref = luaMatHandler.GetRef(material);
	if (!matref.IsActive()) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	uint32_t handle = nextMaterialHandle++;
	if (handle == 0)
		handle = nextMaterialHandle++;
	while (nativeMaterials.contains(handle)) {
		handle = nextMaterialHandle++;
		if (handle == 0)
			handle = nextMaterialHandle++;
	}

	nativeMaterials.emplace(handle, NativeMaterialEntry {
		.matref = std::move(matref),
		.materialType = luaMaterialType,
		.preDisplayList = material.preList,
		.postDisplayList = material.postList,
	});
	result->materialHandle = handle;
}

static void NativeSetMaterialHandle(const SetObjectMaterialHandleQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	const LuaMatType luaMaterialType = ToLuaMaterialType(query->materialType);
	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
	LuaObjectLODMaterial* lodMaterial = GetObjectLODMaterialFromData(matData, query->materialType, query->lodLevel);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}
	if (lodMaterial == nullptr || luaMaterialType < 0 || luaMaterialType >= LUAMAT_TYPE_COUNT) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	const auto it = nativeMaterials.find(query->materialHandle);
	if (it == nativeMaterials.end()) {
		SetFailure(result, &NOT_FOUND_ERROR);
		return;
	}
	if (it->second.materialType != luaMaterialType) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	lodMaterial->matref = it->second.matref;
	lodMaterial->preDisplayList = it->second.preDisplayList;
	lodMaterial->postDisplayList = it->second.postDisplayList;
	result->success = true;
}

static void NativeDeleteMaterial(const DeleteObjectMaterialQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	if (nativeMaterials.erase(query->materialHandle) == 0) {
		SetFailure(result, &NOT_FOUND_ERROR);
		return;
	}
	result->success = true;
}

static void NativeSetMaterialLastLOD(const SetObjectMaterialLastLODQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
	LuaObjectMaterial* material = GetObjectMaterialFromData(matData, query->materialType);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}
	if (material == nullptr || query->lodLevel == 0) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	material->SetLastLOD(query->lodLevel - 1);
	result->success = true;
}

static void NativeSetMaterialDisplayLists(const SetObjectMaterialDisplayListsQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}

	LuaObjectLODMaterial* lodMaterial = GetObjectLODMaterialFromData(matData, query->materialType, query->lodLevel);
	if (lodMaterial == nullptr) {
		SetFailure(result, &NOT_FOUND_ERROR);
		return;
	}

	GLuint preList = 0;
	GLuint postList = 0;
	if ((query->preList != 0 && !GetNativeGfxDisplayList(query->preList, &preList)) ||
		(query->postList != 0 && !GetNativeGfxDisplayList(query->postList, &postList))) {
		SetFailure(result, &NOT_FOUND_ERROR);
		return;
	}

	lodMaterial->preDisplayList = preList;
	lodMaterial->postDisplayList = postList;
	result->success = true;
}

static GLenum UniformGLType(ObjectRenderingUniformType type, uint32_t* components, bool* integer)
{
	*integer = false;
	switch (type) {
		case OBJECT_RENDERING_UNIFORM_FLOAT:      *components = 1; return GL_FLOAT;
		case OBJECT_RENDERING_UNIFORM_FLOAT2:     *components = 2; return GL_FLOAT_VEC2;
		case OBJECT_RENDERING_UNIFORM_FLOAT3:     *components = 3; return GL_FLOAT_VEC3;
		case OBJECT_RENDERING_UNIFORM_FLOAT4:     *components = 4; return GL_FLOAT_VEC4;
		case OBJECT_RENDERING_UNIFORM_FLOAT_MAT3: *components = 9; return GL_FLOAT_MAT3;
		case OBJECT_RENDERING_UNIFORM_FLOAT_MAT4: *components = 16; return GL_FLOAT_MAT4;
		case OBJECT_RENDERING_UNIFORM_INT:  *components = 1; *integer = true; return GL_INT;
		case OBJECT_RENDERING_UNIFORM_INT2: *components = 2; *integer = true; return GL_INT_VEC2;
		case OBJECT_RENDERING_UNIFORM_INT3: *components = 3; *integer = true; return GL_INT_VEC3;
		case OBJECT_RENDERING_UNIFORM_INT4: *components = 4; *integer = true; return GL_INT_VEC4;
	}

	return 0;
}

static bool MakeUniform(const ObjectMaterialUniform& source, LuaMatUniform& target)
{
	if (source.name == nullptr || std::strlen(source.name) >= sizeof(target.name))
		return false;

	uint32_t components = 0;
	bool integer = false;
	target.type = UniformGLType(source.type, &components, &integer);
	if (target.type == 0 || source.valueCount == 0 || source.valueCount > 32 ||
		source.valueCount % components != 0)
		return false;

	std::strncpy(target.name, source.name, sizeof(target.name) - 1);
	target.size = source.valueCount / components;
	target.loc = -2;
	if (integer)
		std::memcpy(target.data.i, source.intValues, sizeof(target.data.i));
	else
		std::memcpy(target.data.f, source.floatValues, sizeof(target.data.f));
	return true;
}

static void NativeSetMaterialUniform(
	const SetObjectMaterialUniformQuery* query,
	LuaMatShader::Pass pass,
	ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, false);
	LuaObjectLODMaterial* lodMaterial = GetObjectLODMaterialFromData(matData, query->materialType, query->lodLevel);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}
	if (lodMaterial == nullptr || lodMaterial->matref.GetBin() == nullptr) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	LuaMatUniform uniform;
	UniformOwner owner;
	if (!MakeUniform(query->uniform, uniform) || !GetUniformOwner(query->objectType, query->objectID, &owner)) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	LuaMatUniforms& uniforms = lodMaterial->matref.GetBin()->uniforms[pass];
	uniforms.ClearObjectUniform(owner.id, owner.objType, query->uniform.name);
	result->success = uniforms.AddObjectUniform(owner.id, owner.objType, uniform);
}

static void NativeSetForwardMaterialUniform(const SetObjectMaterialUniformQuery* query, ObjectRenderingResult* result)
{
	NativeSetMaterialUniform(query, LuaMatShader::LUASHADER_PASS_FWD, result);
}

static void NativeSetDeferredMaterialUniform(const SetObjectMaterialUniformQuery* query, ObjectRenderingResult* result)
{
	NativeSetMaterialUniform(query, LuaMatShader::LUASHADER_PASS_DFR, result);
}

static void NativeClearMaterialUniform(
	const ClearObjectMaterialUniformQuery* query,
	LuaMatShader::Pass pass,
	ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, false);
	LuaObjectLODMaterial* lodMaterial = GetObjectLODMaterialFromData(matData, query->materialType, query->lodLevel);
	if (matData == nullptr) {
		SetFailure(result, &INVALID_OBJECT_ERROR);
		return;
	}
	UniformOwner owner;
	if (lodMaterial == nullptr || lodMaterial->matref.GetBin() == nullptr || query->name == nullptr ||
		!GetUniformOwner(query->objectType, query->objectID, &owner)) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	result->success = lodMaterial->matref.GetBin()->uniforms[pass].ClearObjectUniform(
		owner.id, owner.objType, query->name);
}

static void NativeClearForwardMaterialUniform(const ClearObjectMaterialUniformQuery* query, ObjectRenderingResult* result)
{
	NativeClearMaterialUniform(query, LuaMatShader::LUASHADER_PASS_FWD, result);
}

static void NativeClearDeferredMaterialUniform(const ClearObjectMaterialUniformQuery* query, ObjectRenderingResult* result)
{
	NativeClearMaterialUniform(query, LuaMatShader::LUASHADER_PASS_DFR, result);
}

// Every material bin a template's levels use, each once.
static std::vector<LuaMatBin*> TemplateBins(LuaObjectMaterialData& matData)
{
	std::vector<LuaMatBin*> bins;
	for (int type = 0; type < LUAMAT_TYPE_COUNT; ++type) {
		LuaObjectMaterial* material = matData.GetLuaMaterial(static_cast<LuaMatType>(type));
		for (unsigned int lod = 0; lod < material->GetLODCount(); ++lod) {
			LuaMatBin* bin = material->GetMaterial(lod)->matref.GetBin();
			if (bin != nullptr && std::find(bins.begin(), bins.end(), bin) == bins.end())
				bins.push_back(bin);
		}
	}
	return bins;
}

// Look up a template's uniforms in the bin's shader once, so every object it is copied onto
// starts with them found instead of each looking them up by name when first drawn.
static void ResolveUniformLocations(const LuaMatBin& bin, std::ptrdiff_t pass, std::array<LuaMatUniform, 32>& uniforms)
{
	const GLuint program = bin.shaders[pass].openglID;
	if (program == 0)
		return;
	for (const LuaMatUniform& uniform: uniforms) {
		if (uniform.loc == -3)
			return;
		if (uniform.loc != -2)
			continue;
		if ((uniform.loc = glGetUniformLocation(program, uniform.name)) == -1)
			LOG_L(L_WARNING, "[ObjectRendering::ApplyTemplate] uniform \"%s\" not present in the %s shader", uniform.name, (pass == LuaMatShader::LUASHADER_PASS_DFR) ? "deferred" : "forward");
	}
}

static void NativeCreateTemplate(const CreateObjectTemplateQuery* query, CreateObjectTemplateResult* result)
{
	result->error = nullptr;
	result->templateID = 0;

	if (query->objectType != OBJECT_RENDERING_UNIT && query->objectType != OBJECT_RENDERING_FEATURE) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (nextTemplateID <= 0)
		nextTemplateID = 1;
	int32_t templateID = nextTemplateID++;
	while (objectTemplates.contains(templateID)) {
		templateID = nextTemplateID++;
		if (templateID <= 0)
			templateID = nextTemplateID = 1;
	}
	objectTemplates[templateID].objectType = query->objectType;
	result->templateID = templateID;
}

static void NativeApplyTemplate(const ApplyObjectTemplateQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	ObjectTemplate* objectTemplate = FindTemplate(query->templateID);
	if (objectTemplate == nullptr) {
		SetFailure(result, &NOT_FOUND_ERROR);
		return;
	}
	if (query->objectType != objectTemplate->objectType) {
		SetFailure(result, &INVALID_ARGUMENT_ERROR);
		return;
	}

	const LuaObjType objType = ToLuaObjectType(query->objectType);
	const bool feature = (query->objectType == OBJECT_RENDERING_FEATURE);
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		LuaObjectMaterialData* matData = GetObjectMaterialData(query->objectType, query->objectID, true);
		if (matData == nullptr) {
			SetFailure(result, &INVALID_OBJECT_ERROR);
			return;
		}
		*matData = objectTemplate->matData;
		// The template's piece lists replace the object's: pieces it does not list draw as the model's.
		if (feature)
			SimRenderBridge::ClearRenderFeaturePieceLists(query->objectID);
		else
			SimRenderBridge::ClearRenderUnitPieceLists(query->objectID);
		for (const ObjectTemplate::PieceList& list: objectTemplate->pieceLists) {
			if (feature)
				SimRenderBridge::SetRenderFeaturePieceList(query->objectID, list.lod, list.piece, list.glList);
			else
				SimRenderBridge::SetRenderUnitPieceList(query->objectID, list.lod, list.piece, list.glList);
		}
	} else {
		CSolidObject* object = GetObject(query->objectType, query->objectID);
		if (object == nullptr || !object->localModel.Initialized()) {
			SetFailure(result, &INVALID_OBJECT_ERROR);
			return;
		}
		LuaObjectDrawer::SetObjectLOD(object, objType, objectTemplate->matData.GetLODCount());
		*object->GetLuaMaterialData() = objectTemplate->matData;
		// The template's piece lists replace the object's: pieces it does not list draw as the model's.
		for (LocalModelPiece& piece: object->localModel.pieces)
			std::fill(piece.lodDispLists.begin(), piece.lodDispLists.end(), 0u);
		for (const ObjectTemplate::PieceList& list: objectTemplate->pieceLists) {
			// Pieces the object's model lacks are skipped, as SetPieceList refuses them.
			if (!object->localModel.HasPiece(list.piece))
				continue;
			LocalModelPiece* piece = object->localModel.GetPiece(list.piece);
			if (piece->lodDispLists.size() <= list.lod)
				piece->SetLODCount(list.lod + 1);
			piece->lodDispLists[list.lod] = list.glList;
		}
	}

	// The object's uniforms in each of the template's bins become the template's.
	const int templateKey = -query->templateID;
	for (LuaMatBin* bin: TemplateBins(objectTemplate->matData)) {
		for (LuaMatUniforms& passUniforms: bin->uniforms) {
			auto& uniforms = passUniforms.objectUniforms[objType];
			const auto source = uniforms.find(templateKey);
			if (source == uniforms.end()) {
				uniforms.erase(query->objectID);
				continue;
			}
			ResolveUniformLocations(*bin, &passUniforms - bin->uniforms, source->second);
			// Copied out first: inserting the object's entry may rehash the map.
			const std::array<LuaMatUniform, 32> values = source->second;
			uniforms[query->objectID] = values;
		}
	}
	result->success = true;
}

static void NativeDeleteTemplate(const DeleteObjectTemplateQuery* query, ObjectRenderingResult* result)
{
	result->error = nullptr;
	result->success = false;

	ObjectTemplate* objectTemplate = FindTemplate(query->templateID);
	if (objectTemplate == nullptr) {
		SetFailure(result, &NOT_FOUND_ERROR);
		return;
	}
	const LuaObjType objType = ToLuaObjectType(objectTemplate->objectType);
	for (LuaMatBin* bin: TemplateBins(objectTemplate->matData)) {
		for (LuaMatUniforms& passUniforms: bin->uniforms)
			passUniforms.ClearObjectUniforms(-query->templateID, objType);
	}
	objectTemplates.erase(query->templateID);
	result->success = true;
}

} // namespace

void CleanupNativeObjectMaterials()
{
	for (auto& [templateID, objectTemplate]: objectTemplates) {
		const LuaObjType objType = ToLuaObjectType(objectTemplate.objectType);
		for (LuaMatBin* bin: TemplateBins(objectTemplate.matData)) {
			for (LuaMatUniforms& passUniforms: bin->uniforms)
				passUniforms.ClearObjectUniforms(-templateID, objType);
		}
	}
	objectTemplates.clear();
	nativeMaterials.clear();
}

const ObjectRenderingApi OBJECT_RENDERING_API = {
	.GetLOD = NativeGetLOD,
	.SetLODCount = NativeSetLODCount,
	.SetLODLength = NativeSetLODLength,
	.SetLODDistance = NativeSetLODDistance,
	.SetPieceList = NativeSetPieceList,
	.SetMaterial = NativeSetMaterial,
	.SetMaterialLastLOD = NativeSetMaterialLastLOD,
	.SetMaterialDisplayLists = NativeSetMaterialDisplayLists,
	.SetForwardMaterialUniform = NativeSetForwardMaterialUniform,
	.SetDeferredMaterialUniform = NativeSetDeferredMaterialUniform,
	.ClearForwardMaterialUniform = NativeClearForwardMaterialUniform,
	.ClearDeferredMaterialUniform = NativeClearDeferredMaterialUniform,
	.CreateMaterial = NativeCreateMaterial,
	.SetMaterialHandle = NativeSetMaterialHandle,
	.DeleteMaterial = NativeDeleteMaterial,
	.CreateTemplate = NativeCreateTemplate,
	.ApplyTemplate = NativeApplyTemplate,
	.DeleteTemplate = NativeDeleteTemplate,
};
