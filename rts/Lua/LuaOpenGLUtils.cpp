/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include <cctype>

#include "LuaOpenGLUtils.h"

#include "LuaHandle.h"
#include "LuaTextures.h"
#include "LuaAtlasTextures.h"
#include "Game/Camera.h"
#include "Map/BaseGroundDrawer.h"
#include "Map/ReadMap.h"
#include "Rendering/Fonts/glFont.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/IconHandler.h"
#include "Rendering/ShadowHandler.h"
#include "Rendering/UnitDefImage.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/GL/GeometryBuffer.h"
#include "Rendering/Env/CubeMapHandler.h"
#include "Rendering/Env/Decals/GroundDecalHandler.h"
#include "Rendering/Map/InfoTexture/IInfoTextureHandler.h"
#include "Rendering/Map/InfoTexture/InfoTexture.h"
#include "Rendering/Textures/NamedTextures.h"
#include "Rendering/Textures/TextureAtlas.h"
#include "Rendering/Textures/3DOTextureHandler.h"
#include "Rendering/Textures/S3OTextureHandler.h"
#include "Rendering/Env/Particles/ProjectileDrawer.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/FeatureDefHandler.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitDefHandler.h"
#include "System/Matrix44f.h"
#include "System/StringUtil.h"
#include "System/Log/ILog.h"

#include <cstdint>

// Keep aliases in one engine-owned registry. It feeds both the Lua resolver
// below and the native API used by UI completion.
#define ENGINE_TEXTURE_ALIASES(X) \
	X("$units", LUATEX_3DOTEXTURE) \
	X("$units1", LUATEX_3DOTEXTURE) \
	X("$units2", LUATEX_3DOTEXTURE) \
	X("$specular", LUATEX_SPECULAR) \
	X("$reflection", LUATEX_MAP_REFLECTION) \
	X("$map_reflection", LUATEX_MAP_REFLECTION) \
	X("$sky_reflection", LUATEX_SKY_REFLECTION) \
	X("$shadow", LUATEX_SHADOWMAP) \
	X("$shadow_color", LUATEX_SHADOWCOLOR) \
	X("$heightmap", LUATEX_HEIGHTMAP) \
	X("$grass", LUATEX_SMF_GRASS) \
	X("$detail", LUATEX_SMF_DETAIL) \
	X("$minimap", LUATEX_SMF_MINIMAP) \
	X("$shading", LUATEX_SMF_SHADING) \
	X("$normals", LUATEX_SMF_NORMALS) \
	X("$ssmf_normals", LUATEX_SSMF_NORMALS) \
	X("$ssmf_specular", LUATEX_SSMF_SPECULAR) \
	X("$ssmf_splat_distr", LUATEX_SSMF_SDISTRIB) \
	X("$ssmf_splat_detail", LUATEX_SSMF_SDETAIL) \
	X("$ssmf_splat_normals", LUATEX_SSMF_SNORMALS) \
	X("$ssmf_sky_refl", LUATEX_SSMF_SKYREFL) \
	X("$ssmf_emission", LUATEX_SSMF_EMISSION) \
	X("$ssmf_parallax", LUATEX_SSMF_PARALLAX) \
	X("$info", LUATEX_INFOTEX_ACTIVE) \
	X("$extra", LUATEX_INFOTEX_ACTIVE) \
	X("$map_gb_nt", LUATEX_MAP_GBUFFER_NORM) \
	X("$map_gb_dt", LUATEX_MAP_GBUFFER_DIFF) \
	X("$map_gb_st", LUATEX_MAP_GBUFFER_SPEC) \
	X("$map_gb_et", LUATEX_MAP_GBUFFER_EMIT) \
	X("$map_gb_mt", LUATEX_MAP_GBUFFER_MISC) \
	X("$map_gb_zt", LUATEX_MAP_GBUFFER_ZVAL) \
	X("$map_gbuffer_normtex", LUATEX_MAP_GBUFFER_NORM) \
	X("$map_gbuffer_difftex", LUATEX_MAP_GBUFFER_DIFF) \
	X("$map_gbuffer_spectex", LUATEX_MAP_GBUFFER_SPEC) \
	X("$map_gbuffer_emittex", LUATEX_MAP_GBUFFER_EMIT) \
	X("$map_gbuffer_misctex", LUATEX_MAP_GBUFFER_MISC) \
	X("$map_gbuffer_zvaltex", LUATEX_MAP_GBUFFER_ZVAL) \
	X("$mdl_gb_nt", LUATEX_MODEL_GBUFFER_NORM) \
	X("$mdl_gb_dt", LUATEX_MODEL_GBUFFER_DIFF) \
	X("$mdl_gb_st", LUATEX_MODEL_GBUFFER_SPEC) \
	X("$mdl_gb_et", LUATEX_MODEL_GBUFFER_EMIT) \
	X("$mdl_gb_mt", LUATEX_MODEL_GBUFFER_MISC) \
	X("$mdl_gb_zt", LUATEX_MODEL_GBUFFER_ZVAL) \
	X("$model_gbuffer_normtex", LUATEX_MODEL_GBUFFER_NORM) \
	X("$model_gbuffer_difftex", LUATEX_MODEL_GBUFFER_DIFF) \
	X("$model_gbuffer_spectex", LUATEX_MODEL_GBUFFER_SPEC) \
	X("$model_gbuffer_emittex", LUATEX_MODEL_GBUFFER_EMIT) \
	X("$model_gbuffer_misctex", LUATEX_MODEL_GBUFFER_MISC) \
	X("$model_gbuffer_zvaltex", LUATEX_MODEL_GBUFFER_ZVAL) \
	X("$font", LUATEX_FONT) \
	X("$smallfont", LUATEX_FONTSMALL) \
	X("$fontsmall", LUATEX_FONTSMALL) \
	X("$explosions", LUATEX_EXPLOSIONS_ATLAS) \
	X("$groundfx", LUATEX_GROUNDFX_ATLAS) \
	X("$decals", LUATEX_DECALS_ATLAS) \
	X("$icons", LUATEX_ICONS_ATLAS0) \
	X("$icons0", LUATEX_ICONS_ATLAS0) \
	X("$icons1", LUATEX_ICONS_ATLAS1)

// Defined in NativeInterface/api/Gfx.cpp. Resolves a texture handle created by
// the native (Rust) plugin ("!native<N>") to its GL id/size. Used as the interim
// cross-pool bridge so native-created textures are usable from Lua by handle --
// the native side already resolves Lua textures the same way (see ResolveTexture
// in Gfx.cpp). The proper fix unifies the two pools.
extern "C" bool GetNativeGfxTextureInfo(
	const char* name, uint32_t* id, int32_t* xsize, int32_t* ysize, uint32_t* target);

// A native texture is named "!native<serial>" (Gfx.cpp, CreateTexture), and a name is never given
// again. A LuaMatTexture keeps the serial, not the GL name: GL gives a deleted texture's name to the
// next one made, and a texture a module deletes, for instance when it resizes a render target, must
// not be drawn from (nor another in its place).
static constexpr const char NATIVE_TEXTURE_PREFIX[] = "!native";

static bool NativeTextureSerial(const std::string& name, uintptr_t& serial)
{
	constexpr size_t prefix = sizeof(NATIVE_TEXTURE_PREFIX) - 1;
	if (name.size() <= prefix || name.compare(0, prefix, NATIVE_TEXTURE_PREFIX) != 0)
		return false;
	serial = 0;
	for (size_t i = prefix; i < name.size(); ++i) {
		if (name[i] < '0' || name[i] > '9')
			return false;
		serial = serial * 10 + uintptr_t(name[i] - '0');
	}
	return true;
}

// The native texture of a serial while it lives: its GL name, else 0.
static GLuint NativeTexture(const void* serial, int32_t* xsize = nullptr, int32_t* ysize = nullptr)
{
	const std::string name = NATIVE_TEXTURE_PREFIX + std::to_string(reinterpret_cast<uintptr_t>(serial));
	uint32_t id = 0;
	return GetNativeGfxTextureInfo(name.c_str(), &id, xsize, ysize, nullptr) ? id : 0;
}


// parsed "$ssmf_splat_normals:X" names; entries hold only plain values, never a
// pointer to an engine object: the cache outlives a match (it is process-wide),
// while info textures, defs and drawers are recreated for every game
static spring::unsynced_map<size_t, LuaMatTexture> luaMatTextures;

/******************************************************************************/
/******************************************************************************/


void LuaOpenGLUtils::ResetState()
{
	luaMatTextures.clear();
}



const std::vector<std::string>& LuaOpenGLUtils::GetEngineTextureNames()
{
	static const std::vector<std::string> names = [] {
		std::vector<std::string> result = {
			#define TEXTURE_NAME(name, type) name,
			ENGINE_TEXTURE_ALIASES(TEXTURE_NAME)
			#undef TEXTURE_NAME
		};
		for (int index = 0; index < 4; ++index)
			result.emplace_back("$ssmf_splat_normals:" + std::to_string(index));
		return result;
	}();
	return names;
}

LuaMatTexture::Type LuaOpenGLUtils::GetLuaMatTextureType(const std::string& name)
{
	switch (hashString(name.c_str())) {
		#define TEXTURE_CASE(texture, type) case hashString(texture): return LuaMatTexture::type;
		ENGINE_TEXTURE_ALIASES(TEXTURE_CASE)
		#undef TEXTURE_CASE

		default: {} break;
	}

	return LuaMatTexture::LUATEX_NONE;
}

/***
 * @alias MatrixName
 * | "view"
 * | "projection"
 * | "viewprojection"
 * | "viewinverse"
 * | "projectioninverse"
 * | "viewprojectioninverse"
 * | "billboard"
 * | "shadow"
 * | "camera" # Deprecated
 * | "camprj" # Deprecated
 * | "caminv" # Deprecated
 * | "camprjinv" # Deprecated
 */
LuaMatrixType LuaOpenGLUtils::GetLuaMatrixType(const char* name)
{
	switch (hashString(name)) {
		case hashString("view"                 ): { return LUAMATRICES_VIEW                 ; } break;
		case hashString(    "projection"       ): { return LUAMATRICES_PROJECTION           ; } break;
		case hashString("viewprojection"       ): { return LUAMATRICES_VIEWPROJECTION       ; } break;
		case hashString("viewinverse"          ): { return LUAMATRICES_VIEWINVERSE          ; } break;
		case hashString(    "projectioninverse"): { return LUAMATRICES_PROJECTIONINVERSE    ; } break;
		case hashString("viewprojectioninverse"): { return LUAMATRICES_VIEWPROJECTIONINVERSE; } break;
		case hashString(            "billboard"): { return LUAMATRICES_BILLBOARD            ; } break;
		case hashString(               "shadow"): { return LUAMATRICES_SHADOW               ; } break;

		#if 0
		case hashString(  "mmview"   ): { return LUAMATRICES_MINIMAP_DRAWVIEW     ; } break;
		case hashString(  "mmproj"   ): { return LUAMATRICES_MINIMAP_DRAWPROJ     ; } break;
		case hashString("dimmview"   ): { return LUAMATRICES_MINIMAP_DIMMVIEW     ; } break;
		case hashString("dimmproj"   ): { return LUAMATRICES_MINIMAP_DIMMPROJ     ; } break;
		case hashString("dimmviewlua"): { return LUAMATRICES_MINIMAP_DIMMVIEW_LUA ; } break;
		case hashString("dimmprojlua"): { return LUAMATRICES_MINIMAP_DIMMPROJ_LUA ; } break;
		#endif

		// backward compatibility
		case hashString("camera"   ): { return LUAMATRICES_VIEW             ; } break;
		case hashString("camprj"   ): { return LUAMATRICES_PROJECTION       ; } break;
		case hashString("caminv"   ): { return LUAMATRICES_VIEWINVERSE      ; } break;
		case hashString("camprjinv"): { return LUAMATRICES_PROJECTIONINVERSE; } break;

		default: {} break;
	}

	return LUAMATRICES_NONE;
}

const CMatrix44f* LuaOpenGLUtils::GetNamedMatrix(const char* name)
{
	switch (GetLuaMatrixType(name)) {
		case LUAMATRICES_SHADOW:
			return &shadowHandler.GetShadowMatrix();
		case LUAMATRICES_VIEW:
			return &camera->GetViewMatrix();
		case LUAMATRICES_VIEWINVERSE:
			return &camera->GetViewMatrixInverse();
		case LUAMATRICES_PROJECTION:
			return &camera->GetProjectionMatrix();
		case LUAMATRICES_PROJECTIONINVERSE:
			return &camera->GetProjectionMatrixInverse();
		case LUAMATRICES_VIEWPROJECTION:
			return &camera->GetViewProjectionMatrix();
		case LUAMATRICES_VIEWPROJECTIONINVERSE:
			return &camera->GetViewProjectionMatrixInverse();
		case LUAMATRICES_BILLBOARD:
			return &camera->GetBillBoardMatrix();
		case LUAMATRICES_NONE:
			break;
	}

	return nullptr;
}



/******************************************************************************/
/******************************************************************************/

S3DModel* ParseModel(int defID)
{
	const SolidObjectDef* objectDef = nullptr;

	if (defID < 0) {
		if (featureDefHandler != nullptr)
			objectDef = featureDefHandler->GetFeatureDefByID(-defID);
	} else {
		if (unitDefHandler != nullptr)
			objectDef = unitDefHandler->GetUnitDefByID(defID);
	}

	if (objectDef == nullptr)
		return nullptr;

	return (objectDef->LoadModel());
}

bool ParseTexture(const S3DModel* model, LuaMatTexture& texUnit, char texNum)
{
	if (model == nullptr)
		return false;

	const int texType = model->textureType;

	if (texType == 0)
		return false;

	// note: textures are stored contiguously, so this pointer can not be leaked
	const CS3OTextureHandler::S3OTexMat* stex = textureHandlerS3O.GetTexture(texType);

	if (stex == nullptr)
		return false;

	if (texNum == '0') {
		texUnit.type = LuaMatTexture::LUATEX_UNITTEXTURE1;
		texUnit.data = reinterpret_cast<const void*>(texType);
		return true;
	}
	if (texNum == '1') {
		texUnit.type = LuaMatTexture::LUATEX_UNITTEXTURE2;
		texUnit.data = reinterpret_cast<const void*>(texType);
		return true;
	}

	return false;
}

bool ParseUnitTexture(LuaMatTexture& texUnit, const std::string& texture)
{
	if (texture.length() < 4)
		return false;

	char* endPtr;
	const char* startPtr = texture.c_str() + 1; // skip the '%'
	const int id = (int)strtol(startPtr, &endPtr, 10);

	if ((endPtr == startPtr) || (*endPtr != ':'))
		return false;

	endPtr++; // skip the ':'

	if ((startPtr - 1) + texture.length() <= endPtr) {
		return false; // ':' is end of string, but we expect '%num:0'
	}

	if (id == 0) {
		texUnit.type = LuaMatTexture::LUATEX_3DOTEXTURE;

		if (*endPtr == '0') {
			texUnit.data = reinterpret_cast<const void*>(int(1));
		}
		else if (*endPtr == '1') {
			texUnit.data = reinterpret_cast<const void*>(int(2));
		}
		return true;
	}

	return (ParseTexture(ParseModel(id), texUnit, *endPtr));
}



static bool ParseNamedSubTexture(LuaMatTexture& texUnit, const std::string& texName)
{
	const size_t texNameHash = hashString(texName.c_str());
	const auto luaMatTexIt = luaMatTextures.find(texNameHash);

	// see if this texture has been requested before
	if (luaMatTexIt != luaMatTextures.end()) {
		texUnit.type = (luaMatTexIt->second).type;
		texUnit.data = (luaMatTexIt->second).data;
		return true;
	}

	// search for both types of separators (preserves BC)
	//
	// note: "$ssmf*" contains underscores in its prefix
	// that are not separators (unlike the old "$info_*"
	// and "$extra_*"), so do not use find_first_of
	const size_t sepIdx = texName.find_last_of(":_");

	if (sepIdx == std::string::npos)
		return false;


	// TODO: add $*_gbuffer_*
	switch (hashString(texName.c_str(), sepIdx)) {
		case hashString("$ssmf_splat_normals"): {
			// last character becomes the index, clamped in ReadMap
			// (data remains 0 if suffix is not ":X" with X a digit)
			texUnit.type = LuaMatTexture::LUATEX_SSMF_SNORMALS;
			texUnit.data = reinterpret_cast<const void*>(0);

			if ((sepIdx + 2) == texName.size() && std::isdigit(texName.back()))
				texUnit.data = reinterpret_cast<const void*>(int(texName.back()) - int('0'));

			luaMatTextures[texNameHash] = texUnit;
			return true;
		} break;

		case hashString("$info"):
		case hashString("$extra"): {
			// no info textures outside a game (menu, loading before the world drawer)
			if (infoTextureHandler == nullptr)
				return false;

			// try to find a matching (non-dummy) info-texture based on suffix
			CInfoTexture* itex = infoTextureHandler->GetInfoTexture(texName.substr(sepIdx + 1));

			if (itex != nullptr && dynamic_cast<const CDummyInfoTexture*>(itex) == nullptr) {
				texUnit.type = LuaMatTexture::LUATEX_INFOTEX_SUFFIX;
				texUnit.data = itex; // fast, and barely preserves RTTI

				// not cached: the handler and its textures are freed when the game
				// ends, and a cached pointer crashed the next match in the same process
				return true;
			}
		} break;

		default: {
		} break;
	}

	return false;
}

bool LuaOpenGLUtils::ParseTextureImage(lua_State* L, LuaMatTexture& texUnit, const std::string& image)
{
	// NOTE: current formats:
	//
	// #12          --  unitDef 12 buildpic
	// %34:0        --  unitDef 34 s3o tex1
	// %-34:1       --  featureDef 34 s3o tex2
	// !56          --  lua generated texture 56
	// $shadow      --  shadowmap
	// $specular    --  specular cube map
	// $reflection  --  reflection cube map
	// $heightmap   --  ground heightmap
	// ...          --  named textures
	//

	texUnit.type   = LuaMatTexture::LUATEX_NONE;
	texUnit.enable = false;
	texUnit.data   = nullptr;
	texUnit.state  = L; // can be NULL, but only for InfoTex shaders

	if (image.empty())
		return false;

	switch (image[0]) {
		case LuaTextures::prefix: {
			// This Lua state's own dynamic textures.
			if (L != nullptr) {
				const LuaTextures& textures = CLuaHandle::GetActiveTextures(L);
				const LuaTextures::Texture* texInfo = textures.GetInfo(image);

				if (texInfo != nullptr) {
					texUnit.type = LuaMatTexture::LUATEX_LUATEXTURE;
					texUnit.data = reinterpret_cast<const void*>(textures.GetIdx(image));
					texUnit.texType = 0;
					return true;
				}
			}

			// Interim cross-pool bridge: textures created by the native (Rust)
			// plugin share the '!' prefix but live in the NativeInterface's own
			// registry, not this Lua state -- so resolve them by handle here.
			// (Native already resolves Lua/engine textures the same way; see
			// ResolveTexture in Gfx.cpp.) The proper fix is to unify the pools.
			{
				uint32_t nativeID = 0;
				int32_t nativeX = 0, nativeY = 0;
				uint32_t nativeTarget = 0;
				uintptr_t serial = 0;
				if (GetNativeGfxTextureInfo(image.c_str(), &nativeID, &nativeX, &nativeY, &nativeTarget) && nativeID != 0 &&
					NativeTextureSerial(image, serial)) {
					texUnit.type = LuaMatTexture::LUATEX_NATIVE;
					texUnit.data = reinterpret_cast<const void*>(serial);
					texUnit.texType = nativeTarget;
					return true;
				}
			}

			return false;
		} break;

		case '%': {
			return ParseUnitTexture(texUnit, image);
		} break;

		case LuaAtlasTextures::prefix: {
			if (L == nullptr)
				return false; // per-handle atlas textures need a Lua state

			// dynamic texture
			const LuaAtlasTextures& atlasTextures = CLuaHandle::GetActiveAtlasTextures(L);
			const size_t idx = atlasTextures.GetAtlasIndexById(image);

			if (idx == size_t(-1))
				return false;

			texUnit.type = LuaMatTexture::LUATEX_LUATEXTUREATLAS;
			texUnit.data = reinterpret_cast<const void*>(idx);
		} break;

		case '#': {
			// unit build picture
			char* endPtr;
			const char* startPtr = image.c_str() + 1; // skip the '#'
			const int unitDefID = (int)strtol(startPtr, &endPtr, 10);

			if (endPtr == startPtr || unitDefHandler == nullptr)
				return false;

			const UnitDef* ud = unitDefHandler->GetUnitDefByID(unitDefID);

			if (ud == nullptr)
				return false;

			texUnit.type = LuaMatTexture::LUATEX_UNITBUILDPIC;
			texUnit.data = reinterpret_cast<const void*>(ud);
		} break;

		case '$': {
			switch ((texUnit.type = GetLuaMatTextureType(image))) {
				case LuaMatTexture::LUATEX_NONE: {
					// name not found in table, check for special case overrides
					if (!ParseNamedSubTexture(texUnit, image))
						return false;
				} break;

				case LuaMatTexture::LUATEX_3DOTEXTURE: {
					if (image.size() == 5) {
						// "$units"
						texUnit.data = reinterpret_cast<const void*>(int(1));
					} else {
						// "$units1" or "$units2"
						switch (image[6]) {
							case '1': { texUnit.data = reinterpret_cast<const void*>(int(1)); } break;
							case '2': { texUnit.data = reinterpret_cast<const void*>(int(2)); } break;
							default: { return false; } break;
						}
					}
				} break;

				case LuaMatTexture::LUATEX_HEIGHTMAP: {
					if (readMap == nullptr || readMap->GetHeightMapTexture() == 0) {
						// optional, return false when not available
						return false;
					}
				} break;

				case LuaMatTexture::LUATEX_SSMF_SNORMALS: {
					// suffix case (":X") is handled by ParseNamedSubTexture
					texUnit.data = reinterpret_cast<const void*>(int(0));
				} break;

				default: {
				} break;
			}
		} break;

		default: {
			// L may be null when called from the native (non-Lua) interface; the
			// PersistOnReload/SecondaryGLContext hints are then simply unavailable
			const CLuaHandle* luaHandle = (L != nullptr) ? CLuaHandle::GetHandle(L) : nullptr;
			const bool persistOnReload = (luaHandle != nullptr) && luaHandle->PersistOnReload();
			const bool secondaryGLContext = (luaHandle != nullptr) && luaHandle->SecondaryGLContext();
			const CNamedTextures::TexInfo* texInfo = CNamedTextures::GetInfo(image, true, persistOnReload, secondaryGLContext);

			if (texInfo != nullptr) {
				texUnit.type = LuaMatTexture::LUATEX_NAMED;
				texUnit.data = reinterpret_cast<const void*>(CNamedTextures::GetInfoIndex(image));
				texUnit.texType = texInfo->texType;
			} else {
				LOG_L(L_WARNING, "Lua: Couldn't load texture named \"%s\"!", image.c_str());
				return false;
			}
		} break;
	}

	return true;
}


bool LuaMatTexture::IsAvailable() const
{
	switch (type) {
		case LUATEX_NONE: {
			return false;
		} break;
		case LUATEX_NAMED: {
			return (CNamedTextures::GetInfo(*reinterpret_cast<const size_t*>(&data)) != nullptr);
		} break;
		case LUATEX_NATIVE: {
			return (NativeTexture(data) != 0);
		} break;

		case LUATEX_LUATEXTURE: {
			if (state == nullptr)
				return false;

			return (CLuaHandle::GetActiveTextures(reinterpret_cast<lua_State*>(state)).GetInfo(*reinterpret_cast<const size_t*>(&data)) != nullptr);
		} break;
		case LUATEX_LUATEXTUREATLAS: {
			if (state == nullptr)
				return false;

			return (CLuaHandle::GetActiveAtlasTextures(reinterpret_cast<lua_State*>(state)).GetAtlasByIndex(*reinterpret_cast<const size_t*>(&data)) != nullptr);
		} break;

		case LUATEX_UNITTEXTURE1:
		case LUATEX_UNITTEXTURE2: {
			return (textureHandlerS3O.GetTexture(*reinterpret_cast<const int*>(&data)) != nullptr);
		} break;
		case LUATEX_UNITBUILDPIC: {
			return (unitDefHandler != nullptr && data != nullptr);
		} break;

		case LUATEX_HEIGHTMAP:
		case LUATEX_SMF_GRASS:
		case LUATEX_SMF_DETAIL:
		case LUATEX_SMF_MINIMAP:
		case LUATEX_SMF_SHADING:
		case LUATEX_SMF_NORMALS:
		case LUATEX_SSMF_NORMALS:
		case LUATEX_SSMF_SPECULAR:
		case LUATEX_SSMF_SDISTRIB:
		case LUATEX_SSMF_SDETAIL:
		case LUATEX_SSMF_SNORMALS:
		case LUATEX_SSMF_SKYREFL:
		case LUATEX_SSMF_EMISSION:
		case LUATEX_SSMF_PARALLAX: {
			return (readMap != nullptr);
		} break;

		case LUATEX_INFOTEX_SUFFIX: {
			// `data` may point into the handler of an earlier match
			return (infoTextureHandler != nullptr && infoTextureHandler->OwnsInfoTexture(static_cast<const CInfoTexture*>(data)));
		} break;
		case LUATEX_INFOTEX_ACTIVE: {
			return (infoTextureHandler != nullptr);
		} break;

		case LUATEX_MAP_GBUFFER_NORM:
		case LUATEX_MAP_GBUFFER_DIFF:
		case LUATEX_MAP_GBUFFER_SPEC:
		case LUATEX_MAP_GBUFFER_EMIT:
		case LUATEX_MAP_GBUFFER_MISC:
		case LUATEX_MAP_GBUFFER_ZVAL: {
			return (readMap != nullptr && readMap->GetGroundDrawer() != nullptr && readMap->GetGroundDrawer()->GetGeometryBuffer() != nullptr);
		} break;

		case LUATEX_MODEL_GBUFFER_NORM:
		case LUATEX_MODEL_GBUFFER_DIFF:
		case LUATEX_MODEL_GBUFFER_SPEC:
		case LUATEX_MODEL_GBUFFER_EMIT:
		case LUATEX_MODEL_GBUFFER_MISC:
		case LUATEX_MODEL_GBUFFER_ZVAL: {
			return (unitDrawer != nullptr && unitDrawer->GetGeometryBuffer() != nullptr);
		} break;

		case LUATEX_FONT: {
			return (font != nullptr);
		} break;
		case LUATEX_FONTSMALL: {
			return (smallFont != nullptr);
		} break;

		case LUATEX_EXPLOSIONS_ATLAS: {
			return (projectileDrawer != nullptr && projectileDrawer->textureAtlas != nullptr);
		} break;
		case LUATEX_GROUNDFX_ATLAS: {
			return (projectileDrawer != nullptr && projectileDrawer->groundFXAtlas != nullptr);
		} break;
		case LUATEX_DECALS_ATLAS: {
			return (groundDecals != nullptr);
		} break;

		// process-lifetime handlers; their ids are 0 until created
		case LUATEX_3DOTEXTURE:
		case LUATEX_MAP_REFLECTION:
		case LUATEX_SKY_REFLECTION:
		case LUATEX_SPECULAR:
		case LUATEX_SHADOWMAP:
		case LUATEX_SHADOWCOLOR:
		case LUATEX_ICONS_ATLAS0:
		case LUATEX_ICONS_ATLAS1: {
			return true;
		} break;

		default: {
		} break;
	}

	return false;
}


GLuint LuaMatTexture::GetTextureID() const
{
	GLuint texID = 0;

	// a backing object that is gone (between matches, before the world exists)
	// is no texture rather than a dereference of a dead or null pointer
	if (!IsAvailable())
		return texID;

	#define groundDrawer (readMap->GetGroundDrawer())
	#define gdGeomBuff (groundDrawer->GetGeometryBuffer())
	#define udGeomBuff (unitDrawer->GetGeometryBuffer())

	switch (type) {
		case LUATEX_NONE: {
		} break;
		case LUATEX_NAMED: {
			texID = CNamedTextures::GetInfo(*reinterpret_cast<const size_t*>(&data))->id;
		} break;

		case LUATEX_NATIVE: {
			// `data` holds the serial of a native-plugin texture; none once it is deleted.
			texID = NativeTexture(data);
		} break;

		case LUATEX_LUATEXTURE: {
			assert(state != nullptr);

			const LuaTextures& luaTextures = CLuaHandle::GetActiveTextures(reinterpret_cast<lua_State*>(state));
			const LuaTextures::Texture* luaTexture = luaTextures.GetInfo(*reinterpret_cast<const size_t*>(&data));

			texID = luaTexture->id;
		} break;

		case LUATEX_LUATEXTUREATLAS: {
			assert(state != nullptr);

			const LuaAtlasTextures& luaAtlasTextures = CLuaHandle::GetActiveAtlasTextures(reinterpret_cast<lua_State*>(state));
			const CTextureAtlas* atlas = luaAtlasTextures.GetAtlasByIndex(*reinterpret_cast<const size_t*>(&data));

			texID = atlas->GetTexID();
		} break;

		// object model-textures
		case LUATEX_UNITTEXTURE1: {
			texID = textureHandlerS3O.GetTexture(*reinterpret_cast<const int*>(&data))->tex1;
		} break;
		case LUATEX_UNITTEXTURE2: {
			texID = textureHandlerS3O.GetTexture(*reinterpret_cast<const int*>(&data))->tex2;
		} break;
		case LUATEX_3DOTEXTURE: {
			if (*reinterpret_cast<const int*>(&data) == 1) {
				texID = textureHandler3DO.GetAtlasTex1ID();
			} else {
				texID = textureHandler3DO.GetAtlasTex2ID();
			}
		} break;

		// object icon-textures
		case LUATEX_UNITBUILDPIC: {
			if (unitDefHandler != nullptr)
				texID = CUnitDrawer::GetUnitDefImage(reinterpret_cast<const UnitDef*>(data));
		} break;

		// cubemap textures
		case LUATEX_MAP_REFLECTION: {
			texID = cubeMapHandler.GetEnvReflectionTextureID();
		} break;
		case LUATEX_SKY_REFLECTION: {
			texID = cubeMapHandler.GetSkyReflectionTextureID();
		} break;
		case LUATEX_SPECULAR: {
			texID = cubeMapHandler.GetSpecularTextureID();
		} break;


		case LUATEX_SHADOWMAP: {
			texID = shadowHandler.GetShadowTextureID();
		} break;
		case LUATEX_SHADOWCOLOR: {
			texID = shadowHandler.GetColorTextureID();
		} break;
		case LUATEX_HEIGHTMAP: {
			if (auto hmTexID = readMap->GetHeightMapTexture())
				texID = hmTexID;
		} break;


		// map shading textures (TODO: diffuse? needs coors and {G,S}etMapSquareTexture rework)
		case LUATEX_SMF_GRASS:
		case LUATEX_SMF_DETAIL:
		case LUATEX_SMF_MINIMAP:
		case LUATEX_SMF_SHADING:
		case LUATEX_SMF_NORMALS:

		case LUATEX_SSMF_NORMALS:
		case LUATEX_SSMF_SPECULAR:
		case LUATEX_SSMF_SDISTRIB:
		case LUATEX_SSMF_SDETAIL:
		case LUATEX_SSMF_SKYREFL:
		case LUATEX_SSMF_EMISSION:
		case LUATEX_SSMF_PARALLAX: {
			// convert type=LUATEX_* to MAP_*
			if (readMap != nullptr)
				texID = readMap->GetTexture(type - LUATEX_SMF_GRASS);
		} break;

		case LUATEX_SSMF_SNORMALS: {
			if (readMap != nullptr)
				texID = readMap->GetTexture((LUATEX_SSMF_SNORMALS - LUATEX_SMF_GRASS), *reinterpret_cast<const int*>(&data));
		} break;


		// map info-overlay textures
		case LUATEX_INFOTEX_SUFFIX: {
			const CInfoTexture* cInfoTex = static_cast<const CInfoTexture*>(data);
			      CInfoTexture* mInfoTex = const_cast<CInfoTexture*>(cInfoTex);

			texID = mInfoTex->GetTexture();
		} break;

		case LUATEX_INFOTEX_ACTIVE: {
			if (infoTextureHandler != nullptr)
				texID = infoTextureHandler->GetCurrentInfoTexture();
		} break;


		// g-buffer textures
		case LUATEX_MAP_GBUFFER_NORM: { texID = gdGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_NORMTEX); } break;
		case LUATEX_MAP_GBUFFER_DIFF: { texID = gdGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_DIFFTEX); } break;
		case LUATEX_MAP_GBUFFER_SPEC: { texID = gdGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_SPECTEX); } break;
		case LUATEX_MAP_GBUFFER_EMIT: { texID = gdGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_EMITTEX); } break;
		case LUATEX_MAP_GBUFFER_MISC: { texID = gdGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_MISCTEX); } break;
		case LUATEX_MAP_GBUFFER_ZVAL: { texID = gdGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_ZVALTEX); } break;

		case LUATEX_MODEL_GBUFFER_NORM: { texID = udGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_NORMTEX); } break;
		case LUATEX_MODEL_GBUFFER_DIFF: { texID = udGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_DIFFTEX); } break;
		case LUATEX_MODEL_GBUFFER_SPEC: { texID = udGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_SPECTEX); } break;
		case LUATEX_MODEL_GBUFFER_EMIT: { texID = udGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_EMITTEX); } break;
		case LUATEX_MODEL_GBUFFER_MISC: { texID = udGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_MISCTEX); } break;
		case LUATEX_MODEL_GBUFFER_ZVAL: { texID = udGeomBuff->GetBufferTexture(GL::GeometryBuffer::ATTACHMENT_ZVALTEX); } break;


		// font textures
		case LUATEX_FONT: {
			texID = font->GetTexture();
		} break;
		case LUATEX_FONTSMALL: {
			texID = smallFont->GetTexture();
		} break;

		case LUATEX_EXPLOSIONS_ATLAS: { texID = projectileDrawer->textureAtlas->GetTexID();  } break;
		case LUATEX_GROUNDFX_ATLAS:   { texID = projectileDrawer->groundFXAtlas->GetTexID(); } break;

		case LUATEX_DECALS_ATLAS: { texID = groundDecals->GetTexID(); } break;

		case LUATEX_ICONS_ATLAS0: { texID = icon::iconHandler.GetAtlasTextureID(0); } break;
		case LUATEX_ICONS_ATLAS1: { texID = icon::iconHandler.GetAtlasTextureID(1); } break;

		default: {
			assert(false);
		} break;
	}

	return texID;

	#undef udGeomBuff
	#undef gdGeomBuff
	#undef groundDrawer
}


GLuint LuaMatTexture::GetTextureTarget() const
{
	GLuint texType = GL_TEXTURE_2D;

	if (!IsAvailable())
		return texType;

	#define groundDrawer (readMap->GetGroundDrawer())
	#define gdGeomBuff (groundDrawer->GetGeometryBuffer())
	#define udGeomBuff (unitDrawer->GetGeometryBuffer())

	switch (type) {
		case LUATEX_NAMED: {
			switch (this->texType) {
				case GL_TEXTURE_3D:       { texType = GL_TEXTURE_3D;       } break;
				case GL_TEXTURE_2D_ARRAY: { texType = GL_TEXTURE_2D_ARRAY; } break;
				case GL_TEXTURE_CUBE_MAP: { texType = GL_TEXTURE_CUBE_MAP; } break;
				default:                  { texType = GL_TEXTURE_2D;       } break;
			}
		} break;

		case LUATEX_NATIVE: {
			// `texType` holds the native texture's GL target.
			texType = (this->texType != 0) ? this->texType : GL_TEXTURE_2D;
		} break;
		case LUATEX_LUATEXTURE: {
			assert(state != nullptr);

			const LuaTextures& luaTextures = CLuaHandle::GetActiveTextures(reinterpret_cast<lua_State*>(state));
			const LuaTextures::Texture* luaTexture = luaTextures.GetInfo(*reinterpret_cast<const size_t*>(&data));

			texType = luaTexture->target;
		} break;
		case LUATEX_LUATEXTUREATLAS: {
			assert(state != nullptr);

			const LuaAtlasTextures& luaAtlasTextures = CLuaHandle::GetActiveAtlasTextures(reinterpret_cast<lua_State*>(state));
			const CTextureAtlas* atlas = luaAtlasTextures.GetAtlasByIndex(*reinterpret_cast<const size_t*>(&data));

			texType = atlas->GetTexTarget();
		} break;

		case LUATEX_MAP_REFLECTION: [[fallthrough]];
		case LUATEX_SKY_REFLECTION: [[fallthrough]];
		case LUATEX_SPECULAR: {
			texType = GL_TEXTURE_CUBE_MAP_ARB;
		} break;

		case LUATEX_NONE:		  [[fallthrough]];
		case LUATEX_UNITTEXTURE1: [[fallthrough]];
		case LUATEX_UNITTEXTURE2: [[fallthrough]];
		case LUATEX_3DOTEXTURE:   [[fallthrough]];

		case LUATEX_UNITBUILDPIC: [[fallthrough]];

		case LUATEX_SHADOWMAP:   [[fallthrough]];
		case LUATEX_SHADOWCOLOR: [[fallthrough]];
		case LUATEX_HEIGHTMAP:	 [[fallthrough]];


		case LUATEX_SMF_GRASS:   [[fallthrough]];
		case LUATEX_SMF_DETAIL:	 [[fallthrough]];
		case LUATEX_SMF_MINIMAP: [[fallthrough]];
		case LUATEX_SMF_SHADING: [[fallthrough]];
		case LUATEX_SMF_NORMALS: [[fallthrough]];

		case LUATEX_SSMF_NORMALS:  [[fallthrough]];
		case LUATEX_SSMF_SPECULAR: [[fallthrough]];
		case LUATEX_SSMF_SDISTRIB: [[fallthrough]];
		case LUATEX_SSMF_SDETAIL:  [[fallthrough]];
		case LUATEX_SSMF_SNORMALS: [[fallthrough]];
		case LUATEX_SSMF_SKYREFL:  [[fallthrough]];
		case LUATEX_SSMF_EMISSION: [[fallthrough]];
		case LUATEX_SSMF_PARALLAX: [[fallthrough]];


		case LUATEX_INFOTEX_SUFFIX: [[fallthrough]];
		case LUATEX_INFOTEX_ACTIVE: {
			texType = GL_TEXTURE_2D;
		} break;

		case LUATEX_MAP_GBUFFER_NORM: [[fallthrough]];
		case LUATEX_MAP_GBUFFER_DIFF: [[fallthrough]];
		case LUATEX_MAP_GBUFFER_SPEC: [[fallthrough]];
		case LUATEX_MAP_GBUFFER_EMIT: [[fallthrough]];
		case LUATEX_MAP_GBUFFER_MISC: [[fallthrough]];
		case LUATEX_MAP_GBUFFER_ZVAL: {
			texType = gdGeomBuff->GetTextureTarget();
		} break;

		case LUATEX_MODEL_GBUFFER_NORM: [[fallthrough]];
		case LUATEX_MODEL_GBUFFER_DIFF: [[fallthrough]];
		case LUATEX_MODEL_GBUFFER_SPEC: [[fallthrough]];
		case LUATEX_MODEL_GBUFFER_EMIT: [[fallthrough]];
		case LUATEX_MODEL_GBUFFER_MISC: [[fallthrough]];
		case LUATEX_MODEL_GBUFFER_ZVAL: {
			texType = udGeomBuff->GetTextureTarget();
		} break;

		case LUATEX_FONT: [[fallthrough]];
		case LUATEX_FONTSMALL: {
			texType = GL_TEXTURE_2D;
		} break;


		case LUATEX_EXPLOSIONS_ATLAS: {
			texType = projectileDrawer->textureAtlas->GetTexTarget();
		} break;
		case LUATEX_GROUNDFX_ATLAS: {
			texType = projectileDrawer->groundFXAtlas->GetTexTarget();
		} break;

		case LUATEX_DECALS_ATLAS: {
			texType = groundDecals->GetTexTarget();
		} break;

		case LUATEX_ICONS_ATLAS0: [[fallthrough]];
		case LUATEX_ICONS_ATLAS1: {
			texType = GL_TEXTURE_2D;
		} break;

		default:
			assert(false);
	}

	#undef udGeomBuff
	#undef gdGeomBuff
	#undef groundDrawer

	return texType;
}


void LuaMatTexture::Bind() const
{
	const GLuint texID = GetTextureID();
	const GLuint texType = GetTextureTarget();

	if (texID != 0) {
		glBindTexture(texType, texID);

		// do not enable cubemap samplers here (not
		// needed for shaders, not wanted otherwise)
		// Q: I really wonder why 3D and cube samplers _shouldnt_ be enabled here?
		// A: FFP doesn't generally know how to deal with TEXTURE_3D and TEXTURE_CUBE_MAP (prehistoric methods don't count)
		//    and shaders don't care about Enable/Disable
		if (enable) {
			switch (texType) {
				case GL_TEXTURE_2D:           {   glEnable(texType);   } break;
				case GL_TEXTURE_2D_ARRAY:     { /*glEnable(texType);*/ } break;
				case GL_TEXTURE_3D:           { /*glEnable(texType);*/ } break;
				case GL_TEXTURE_CUBE_MAP:     { /*glEnable(texType);*/ } break;
				default:                      {                        } break;
			}
		}
	}

	else if (!enable) {
		switch (texType) {
			case GL_TEXTURE_2D:           {   glDisable(texType);   } break;
			case GL_TEXTURE_2D_ARRAY:     { /*glDisable(texType);*/ } break;
			case GL_TEXTURE_3D:           { /*glDisable(texType);*/ } break;
			case GL_TEXTURE_CUBE_MAP:     { /*glDisable(texType);*/ } break;
			default:                      {                         } break;
		}
	}

	if (type == LUATEX_SHADOWMAP)
		shadowHandler.SetupShadowTexSamplerRaw();

}


void LuaMatTexture::Unbind() const
{
	if (type == LUATEX_NONE)
		return;

	if (type == LUATEX_SHADOWMAP)
		shadowHandler.ResetShadowTexSamplerRaw();

	if (!enable)
		return;

	switch (GetTextureTarget()) {
		case GL_TEXTURE_2D:           {   glDisable(GL_TEXTURE_2D);             } break;
		case GL_TEXTURE_2D_ARRAY:     {   glDisable(GL_TEXTURE_2D_ARRAY);       } break;
		case GL_TEXTURE_3D:           {   glDisable(GL_TEXTURE_3D);             } break;
		case GL_TEXTURE_CUBE_MAP:     {   glDisable(GL_TEXTURE_CUBE_MAP);       } break;
		default:                      {                                         } break;
	}
}


std::tuple<int, int, int> LuaMatTexture::GetSize() const
{
	#define groundDrawer (readMap->GetGroundDrawer())
	#define gdGeomBuff (groundDrawer->GetGeometryBuffer())
	#define udGeomBuff (unitDrawer->GetGeometryBuffer())

	auto ReturnHelper = [](int x, int y = 0, int z = 0) {
		if (y == 0)
			y = x;
		return std::make_tuple(x, y, z);
	};

	if (!IsAvailable())
		return ReturnHelper(0);

	switch (type) {
		case LUATEX_NAMED: {
			const CNamedTextures::TexInfo* namedTexInfo = CNamedTextures::GetInfo(*reinterpret_cast<const size_t*>(&data));

			return ReturnHelper(namedTexInfo->xsize, namedTexInfo->ysize);
		} break;

		case LUATEX_NATIVE: {
			int32_t w = 0, h = 0;
			NativeTexture(data, &w, &h);
			return ReturnHelper(w, h);
		} break;

		case LUATEX_LUATEXTURE: {
			assert(state != nullptr);

			const LuaTextures& luaTextures = CLuaHandle::GetActiveTextures(reinterpret_cast<lua_State*>(state));
			const LuaTextures::Texture* luaTexture = luaTextures.GetInfo(*reinterpret_cast<const size_t*>(&data));

			return ReturnHelper(luaTexture->xsize, luaTexture->ysize, luaTexture->zsize);
		} break;

		case LUATEX_LUATEXTUREATLAS: {
			assert(state != nullptr);

			const LuaAtlasTextures& luaAtlasTextures = CLuaHandle::GetActiveAtlasTextures(reinterpret_cast<lua_State*>(state));
			const CTextureAtlas* atlas = luaAtlasTextures.GetAtlasByIndex(*reinterpret_cast<const size_t*>(&data));

			return ReturnHelper(atlas->GetSize().x, atlas->GetSize().y);
		} break;


		case LUATEX_UNITTEXTURE1: {
			const CS3OTextureHandler::S3OTexMat* texMat = textureHandlerS3O.GetTexture(*reinterpret_cast<const int*>(&data));
			return ReturnHelper(static_cast<int>(texMat->tex1SizeX), static_cast<int>(texMat->tex1SizeY));
		} break;
		case LUATEX_UNITTEXTURE2: {
			const CS3OTextureHandler::S3OTexMat* texMat = textureHandlerS3O.GetTexture(*reinterpret_cast<const int*>(&data));
			return ReturnHelper(static_cast<int>(texMat->tex2SizeX), static_cast<int>(texMat->tex2SizeY));
		} break;
		case LUATEX_3DOTEXTURE: {
			return ReturnHelper(static_cast<int>(textureHandler3DO.GetAtlasTexSizeX()), static_cast<int>(textureHandler3DO.GetAtlasTexSizeY()));
		} break;


		case LUATEX_UNITBUILDPIC: {
			if (unitDefHandler != nullptr) {
				const UnitDef* ud = reinterpret_cast<const UnitDef*>(data);
				CUnitDrawer::GetUnitDefImage(ud); // forced existance
				const UnitDefImage* bp = ud->buildPic;
				return ReturnHelper(bp->imageSizeX, bp->imageSizeY);
			}
		} break;

		case LUATEX_MAP_REFLECTION: {
			return ReturnHelper(cubeMapHandler.GetReflectionTextureSize());
		} break;
		case LUATEX_SKY_REFLECTION: {
			// note: same size as regular refltex
			return ReturnHelper(cubeMapHandler.GetReflectionTextureSize());
		} break;
		case LUATEX_SPECULAR: {
			return ReturnHelper(cubeMapHandler.GetSpecularTextureSize());
		} break;


		case LUATEX_SHADOWMAP: {
			return ReturnHelper(shadowHandler.shadowMapSize);
		} break;
		case LUATEX_SHADOWCOLOR: {
			return ReturnHelper(shadowHandler.shadowMapSize);
		} break;
		case LUATEX_HEIGHTMAP: {
			if (readMap != nullptr)
				if (const auto& hmTex = readMap->GetHeightMapTextureObj(); hmTex.GetID())
					return ReturnHelper(hmTex.GetSize().x, hmTex.GetSize().y);
		} break;


		case LUATEX_SMF_GRASS:
		case LUATEX_SMF_DETAIL:
		case LUATEX_SMF_MINIMAP:
		case LUATEX_SMF_SHADING:
		case LUATEX_SMF_NORMALS:

		case LUATEX_SSMF_NORMALS:
		case LUATEX_SSMF_SPECULAR:
		case LUATEX_SSMF_SDISTRIB:
		case LUATEX_SSMF_SDETAIL:
		case LUATEX_SSMF_SKYREFL:
		case LUATEX_SSMF_EMISSION:
		case LUATEX_SSMF_PARALLAX: {
			// convert type=LUATEX_* to MAP_*
			if (readMap != nullptr) {
				auto sz = readMap->GetTextureSize(type - LUATEX_SMF_GRASS);
				return ReturnHelper(sz.x, sz.y);
			}
		} break;

		case LUATEX_SSMF_SNORMALS: {
			if (readMap != nullptr) {
				auto sz = readMap->GetTextureSize((LUATEX_SSMF_SNORMALS - LUATEX_SMF_GRASS), *reinterpret_cast<const int*>(&data));
				return ReturnHelper(sz.x, sz.y);
			}
		} break;


		case LUATEX_INFOTEX_SUFFIX: {
			auto sz = static_cast<const CInfoTexture*>(data)->GetTexSize();
			return ReturnHelper(sz.x, sz.y);
		} break;

		case LUATEX_INFOTEX_ACTIVE: {
			if (infoTextureHandler != nullptr) {
				auto sz = infoTextureHandler->GetCurrentInfoTextureSize();
				return ReturnHelper(sz.x, sz.y);
			}
		} break;


		case LUATEX_MAP_GBUFFER_NORM:
		case LUATEX_MAP_GBUFFER_DIFF:
		case LUATEX_MAP_GBUFFER_SPEC:
		case LUATEX_MAP_GBUFFER_EMIT:
		case LUATEX_MAP_GBUFFER_MISC:
		case LUATEX_MAP_GBUFFER_ZVAL: {
			if (readMap != nullptr) {
				auto sz = gdGeomBuff->GetWantedSize(readMap->GetGroundDrawer()->DrawDeferred());
				return ReturnHelper(sz.x, sz.y);
			}
		} break;

		case LUATEX_MODEL_GBUFFER_NORM:
		case LUATEX_MODEL_GBUFFER_DIFF:
		case LUATEX_MODEL_GBUFFER_SPEC:
		case LUATEX_MODEL_GBUFFER_EMIT:
		case LUATEX_MODEL_GBUFFER_MISC:
		case LUATEX_MODEL_GBUFFER_ZVAL: {
			if (unitDrawer != nullptr) {
				auto sz = udGeomBuff->GetWantedSize(unitDrawer->DrawDeferred());
				return ReturnHelper(sz.x, sz.y);
			}
		} break;


		case LUATEX_FONT:
			return ReturnHelper(     font->GetTextureWidth(),      font->GetTextureHeight());
		case LUATEX_FONTSMALL:
			return ReturnHelper(smallFont->GetTextureWidth(), smallFont->GetTextureHeight());

		case LUATEX_EXPLOSIONS_ATLAS: {
			auto sz = projectileDrawer->textureAtlas->GetSize();
			return ReturnHelper(sz.x, sz.y);
		} break;
		case LUATEX_GROUNDFX_ATLAS: {
			auto sz = projectileDrawer->groundFXAtlas->GetSize();
			return ReturnHelper(sz.x, sz.y);
		} break;

		case LUATEX_DECALS_ATLAS: {
			auto sz = groundDecals->GetTexSize();
			return std::make_tuple(sz[0], sz[1], sz[2]);
		} break;


		case LUATEX_ICONS_ATLAS0: {
			const auto& sz = icon::iconHandler.GetAtlasSize(0);
			return ReturnHelper(sz.x, sz.y);
		} break;
		case LUATEX_ICONS_ATLAS1: {
			const auto& sz = icon::iconHandler.GetAtlasSize(1);
			return ReturnHelper(sz.x, sz.y);
		} break;

		case LUATEX_NONE:
		default: break;
	}

	#undef groundDrawer
	#undef gdGeomBuff
	#undef udGeomBuff

	return ReturnHelper(0);
}



int LuaMatTexture::Compare(const LuaMatTexture& a, const LuaMatTexture& b)
{
	if (a.type != b.type)
		return (a.type < b.type) ? -1 : +1;

	if (a.data != b.data)
		return (a.data < b.data) ? -1 : +1;

	if (a.enable != b.enable)
		return a.enable ? -1 : +1;

	return 0;
}


void LuaMatTexture::Print(const string& indent) const
{
	const char* typeName = "Unknown";

	switch (type) {
		#define STRING_CASE(ptr, x) case x: ptr = #x; break;
		STRING_CASE(typeName, LUATEX_NONE);
		STRING_CASE(typeName, LUATEX_NAMED);
		STRING_CASE(typeName, LUATEX_NATIVE);
		STRING_CASE(typeName, LUATEX_LUATEXTURE);
		STRING_CASE(typeName, LUATEX_UNITTEXTURE1);
		STRING_CASE(typeName, LUATEX_UNITTEXTURE2);
		STRING_CASE(typeName, LUATEX_3DOTEXTURE);
		STRING_CASE(typeName, LUATEX_UNITBUILDPIC);

		STRING_CASE(typeName, LUATEX_MAP_REFLECTION);
		STRING_CASE(typeName, LUATEX_SKY_REFLECTION);
		STRING_CASE(typeName, LUATEX_SPECULAR);

		STRING_CASE(typeName, LUATEX_SHADOWMAP);
		STRING_CASE(typeName, LUATEX_SHADOWCOLOR);
		STRING_CASE(typeName, LUATEX_HEIGHTMAP);

		STRING_CASE(typeName, LUATEX_SMF_GRASS);
		STRING_CASE(typeName, LUATEX_SMF_DETAIL);
		STRING_CASE(typeName, LUATEX_SMF_MINIMAP);
		STRING_CASE(typeName, LUATEX_SMF_SHADING);
		STRING_CASE(typeName, LUATEX_SMF_NORMALS);

		STRING_CASE(typeName, LUATEX_SSMF_NORMALS);
		STRING_CASE(typeName, LUATEX_SSMF_SPECULAR);
		STRING_CASE(typeName, LUATEX_SSMF_SDISTRIB);
		STRING_CASE(typeName, LUATEX_SSMF_SDETAIL);
		STRING_CASE(typeName, LUATEX_SSMF_SNORMALS);
		STRING_CASE(typeName, LUATEX_SSMF_SKYREFL);
		STRING_CASE(typeName, LUATEX_SSMF_EMISSION);
		STRING_CASE(typeName, LUATEX_SSMF_PARALLAX);


		STRING_CASE(typeName, LUATEX_INFOTEX_SUFFIX);
		STRING_CASE(typeName, LUATEX_INFOTEX_ACTIVE);

		STRING_CASE(typeName, LUATEX_MAP_GBUFFER_NORM);
		STRING_CASE(typeName, LUATEX_MAP_GBUFFER_DIFF);
		STRING_CASE(typeName, LUATEX_MAP_GBUFFER_SPEC);
		STRING_CASE(typeName, LUATEX_MAP_GBUFFER_EMIT);
		STRING_CASE(typeName, LUATEX_MAP_GBUFFER_MISC);
		STRING_CASE(typeName, LUATEX_MAP_GBUFFER_ZVAL);

		STRING_CASE(typeName, LUATEX_MODEL_GBUFFER_NORM);
		STRING_CASE(typeName, LUATEX_MODEL_GBUFFER_DIFF);
		STRING_CASE(typeName, LUATEX_MODEL_GBUFFER_SPEC);
		STRING_CASE(typeName, LUATEX_MODEL_GBUFFER_EMIT);
		STRING_CASE(typeName, LUATEX_MODEL_GBUFFER_MISC);
		STRING_CASE(typeName, LUATEX_MODEL_GBUFFER_ZVAL);


		STRING_CASE(typeName, LUATEX_FONT);
		STRING_CASE(typeName, LUATEX_FONTSMALL);

		STRING_CASE(typeName, LUATEX_EXPLOSIONS_ATLAS);
		STRING_CASE(typeName, LUATEX_GROUNDFX_ATLAS);

		STRING_CASE(typeName, LUATEX_DECALS_ATLAS);

		STRING_CASE(typeName, LUATEX_ICONS_ATLAS0);
		STRING_CASE(typeName, LUATEX_ICONS_ATLAS1);

		STRING_CASE(typeName, LUATEX_LUATEXTUREATLAS);

		#undef STRING_CASE
	}

	LOG("%s%s %i %s", indent.c_str(), typeName, *reinterpret_cast<const GLuint*>(&data), (enable ? "true" : "false"));
}


/******************************************************************************/
/******************************************************************************/
