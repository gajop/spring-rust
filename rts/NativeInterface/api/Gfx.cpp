/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/MemoryOverride.hpp"
#include "System/FrameStageProfile.h"

#include "Gfx.h"

#include "Rendering/RenderProfile.h"
#include "NativeInterface/GfxLifecycle.h"
#include "NativeInterface/ModuleCaller.h"

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Game/Camera.h"
#include "Game/SyncedGameCommands.h"
#include "Game/UnsyncedGameCommands.h"
#include "Game/CameraHandler.h"
#include "Game/GlobalUnsynced.h"
#include "Game/UI/MiniMap.h"
#include "Map/MapInfo.h"
#include "System/SimRenderBridge.h"
#include "NativeInterface/WasmUiVisibility.h"
#include "Map/ReadMap.h"
#include "Rendering/Textures/NamedTextures.h"
#include "Rendering/Map/InfoTexture/IInfoTextureHandler.h"
#include "Rendering/Env/ISky.h"
#include "Rendering/Env/MapRendering.h"
#include "Rendering/Env/Particles/ProjectileDrawer.h"
#include "Rendering/Env/SunLighting.h"
#include "Rendering/Env/WaterRendering.h"
#include "Rendering/Fonts/CFontTexture.h"
#include "Rendering/GL/ActiveQueries.h"
#include "Rendering/GL/FBO.h"
#include "Rendering/GL/VAO.h"
#include "Rendering/GL/VBO.h"
#include "Rendering/GL/glExtra.h"
#include "Rendering/GL/TexBind.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/Fonts/glFont.h"
#include "Rendering/Common/ModelDrawerHelpers.h"
#include "Rendering/Features/FeatureDrawer.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelVAO.hpp"
#include "Rendering/Models/3DModelMisc.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "Rendering/Models/LocalModel.hpp"
#include "Rendering/Models/ModelsMemStorage.h"
#include "Rendering/Models/VertexData.hpp"
#include "Rendering/ModelsDataUploader.h"
#include "Rendering/LuaObjectDrawer.h"
#include "Rendering/ShadowHandler.h"
#include "Rendering/Textures/3DOTextureHandler.h"
#include "Rendering/Textures/Bitmap.h"
#include "Rendering/Textures/TextureAtlas.h"
#include "Rendering/Textures/TextureFormat.h"
#include "Lua/LuaOpenGLUtils.h"
#include "Lua/LuaOpenGL.h"
#include "Constants.h"

// Verify every exposed GLConstant (api/Constants.h) matches the real GL_* value
// from the loader, so a wrong literal in the mirror fails the build here rather
// than silently handing native callers a bad value.
#define SPRING_GL_VERIFY_ENTRY(name, value) \
	static_assert(static_cast<unsigned>(GLC_##name) == static_cast<unsigned>(GL_##name), \
		"GLConstant GLC_" #name " does not match GL_" #name);
SPRING_GL_CONSTANTS(SPRING_GL_VERIFY_ENTRY)
#undef SPRING_GL_VERIFY_ENTRY

static_assert(static_cast<unsigned>(GFX_CULL_FACE_FRONT) == static_cast<unsigned>(GL_FRONT));
static_assert(static_cast<unsigned>(GFX_CULL_FACE_BACK) == static_cast<unsigned>(GL_BACK));
static_assert(static_cast<unsigned>(GFX_CULL_FACE_FRONT_AND_BACK) == static_cast<unsigned>(GL_FRONT_AND_BACK));
#include "System/Config/ConfigHandler.h"
#include "System/StringHash.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureDef.h"
#include "Sim/Features/FeatureDefHandler.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Objects/SolidObject.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Units/UnitDefHandler.h"
#include "Sim/Projectiles/Projectile.h"
#include "Sim/Projectiles/ProjectileHandler.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Units/UnitHandler.h"
#include "Sim/Weapons/WeaponDefHandler.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/UniformConstants.h"

namespace {

static const Error NOT_READY_ERROR = {
	.code = native_error::NotAvailable,
	.message = "Graphics system not ready",
};

static const Error INVALID_ARGUMENT_ERROR = {
	.code = native_error::InvalidArgument,
	.message = "Invalid graphics argument",
};

static const Error NOT_FOUND_ERROR = {
	.code = native_error::NotFound,
	.message = "Graphics object not found",
};

static const Error OPERATION_FAILED_ERROR = {
	.code = native_error::Internal,
	.message = "Graphics operation failed",
};

// Each object below remembers as it is made whether the menu's module made it (menuOwned): those
// outlast the match that SpringApp::Reload ends, as the menu's module does.
struct NativeTexture {
	GLuint id = 0;
	GLuint fbo = 0;
	GLuint fboDepth = 0;
	GLenum target = GL_TEXTURE_2D;
	GLenum format = GL_RGBA8;
	GLsizei xsize = 0;
	GLsizei ysize = 0;
	GLsizei zsize = 0;
	GLsizei samples = 0;
	GLint border = 0;
	GLenum minFilter = GL_LINEAR;
	GLenum magFilter = GL_LINEAR;
	GLenum wrapS = GL_REPEAT;
	GLenum wrapT = GL_REPEAT;
	GLenum wrapR = GL_REPEAT;
	GLenum compareFunc = GL_NONE;
	GLfloat lodBias = 0.0f;
	GLfloat aniso = 0.0f;
	bool menuOwned = CalledByMenuModule();
};

struct NativeShaderObject {
	GLuint id = 0;
	GLenum type = 0;
};

struct NativeShaderProgram {
	GLuint id = 0;
	std::vector<NativeShaderObject> objects;
	bool menuOwned = CalledByMenuModule();
	// Started with StartShader: compiled and linked, but its status not asked yet (the driver may
	// still be compiling it on its own threads).
	bool pending = false;
	// It failed when finished: the driver's log, given again by each ShaderState.
	bool failed = false;
	std::string log;
};

struct NativeRBO {
	GLuint id = 0;
	GLenum target = GL_RENDERBUFFER_EXT;
	GLenum format = GL_RGBA8;
	GLsizei xsize = 0;
	GLsizei ysize = 0;
	GLsizei samples = 0;
	bool menuOwned = CalledByMenuModule();
};

struct NativeFBO {
	GLuint id = 0;
	GLenum target = GL_FRAMEBUFFER_EXT;
	GLsizei xsize = 0;
	GLsizei ysize = 0;
	bool menuOwned = CalledByMenuModule();
};

struct NativeVBOAttribute {
	GLint id = 0;
	GLenum type = GL_FLOAT;
	GLint size = 4;
	GLboolean normalized = GL_FALSE;
	GLsizei pointer = 0;
	GLsizei typeSizeInBytes = sizeof(float);
	GLsizei strideSizeInBytes = 4 * sizeof(float);
};

// What a module wrote to a buffer, zero where it wrote nothing. The allocator's own zeroed memory:
// new pages come zeroed from the system and cost nothing until written, so only memory handed out
// again is cleared (#116). KeepUploadsVBO does without.
class ZeroedBytes {
public:
	ZeroedBytes() = default;
	explicit ZeroedBytes(size_t size) : bytes(static_cast<uint8_t*>(recoil::calloc(size, 1))), count(bytes ? size : 0) {}
	ZeroedBytes(ZeroedBytes&& other) noexcept : bytes(std::move(other.bytes)), count(std::exchange(other.count, 0)) {}
	ZeroedBytes& operator=(ZeroedBytes&& other) noexcept
	{
		bytes = std::move(other.bytes);
		count = std::exchange(other.count, 0);
		return *this;
	}

	uint8_t* data() { return bytes.get(); }
	const uint8_t* data() const { return bytes.get(); }
	size_t size() const { return count; }
	bool empty() const { return count == 0; }
	void clear() { bytes.reset(); count = 0; }
private:
	struct Free { void operator()(uint8_t* p) const { recoil::free(p); } };
	std::unique_ptr<uint8_t, Free> bytes;
	size_t count = 0;
};

struct NativeVBO {
	std::unique_ptr<VBO> owned;
	VBO* vbo = nullptr;
	GLuint rawID = 0;
	GLenum target = GL_ARRAY_BUFFER;
	bool freqUpdated = false;
	bool defined = false;
	uint32_t elementsCount = 0;
	uint32_t elemSizeInBytes = 0;
	uint32_t bufferSizeInBytes = 0;
	uint32_t primitiveRestartIndex = ~0u;
	std::vector<NativeVBOAttribute> attributes;
	bool keepUploads = true; // KeepUploadsVBO
	ZeroedBytes shadow; // what was uploaded, if kept

	// A buffer of the module's own, not the engine's model buffers (ModelsVBO).
	bool Writable() const { return defined && owned != nullptr && (!keepUploads || shadow.size() == bufferSizeInBytes); }
	// Whether these elements are all in the buffer; the sum may pass 32 bits.
	bool Holds(uint32_t offset, uint32_t count) const { return static_cast<uint64_t>(offset) + count <= elementsCount; }
	bool menuOwned = CalledByMenuModule();
};

struct NativeVAO {
	std::unique_ptr<VAO> vao;
	GLuint rawID = 0;
	uint32_t vertexVBO = 0;
	uint32_t instanceVBO = 0;
	uint32_t indexVBO = 0;
	uint32_t baseInstance = 0;
	std::vector<SDrawElementsIndirectCommand> submissions;
	bool menuOwned = CalledByMenuModule();
};

static std::unordered_map<std::string, NativeTexture> nativeTextures;
static std::unordered_map<std::string, size_t> nativeAtlasMap;
struct NativeAtlas {
	CTextureAtlas atlas;
	bool menuOwned = CalledByMenuModule();
};
static std::vector<NativeAtlas> nativeAtlases;
struct NativeDisplayList {
	GLuint id = 0;
	bool menuOwned = CalledByMenuModule();
};
static std::unordered_map<uint32_t, NativeDisplayList> nativeDisplayLists;
struct NativeQuery {
	GLuint id = 0;
	GLenum target = GL_SAMPLES_PASSED;
	bool running = false; // between the begin and end of RunQuery
	bool menuOwned = CalledByMenuModule();
};
static std::unordered_map<uint32_t, NativeQuery> nativeQueries;
static std::unordered_map<uint32_t, NativeShaderProgram> nativeShaders;
static std::unordered_map<uint32_t, NativeRBO> nativeRBOs;
static std::unordered_map<uint32_t, NativeFBO> nativeFBOs;
static std::unordered_map<uint32_t, NativeVAO> nativeVAOs;
static std::unordered_map<uint32_t, NativeVBO> nativeVBOs;
struct NativeFont {
	std::shared_ptr<CglFont> font;
	bool menuOwned = CalledByMenuModule();
};
static std::unordered_map<uint32_t, NativeFont> nativeFonts;
static uint32_t nativeTextureCounter = 0;
static std::bitset<CGlobalRendering::MAX_TEXTURE_UNITS> depthCompareUnits;
static uint32_t nativeAtlasCounter = 0;
static uint32_t nativeDisplayListCounter = 0;
static uint32_t nativeQueryCounter = 0;
struct NativeFence {
	GLsync sync = nullptr;
	bool flushed = false;
	bool signaled = false;
	bool menuOwned = CalledByMenuModule();
};
static std::unordered_map<uint32_t, NativeFence> nativeFences;
static uint32_t nativeFenceCounter = 0;
struct NativeReadback {
	GLuint id = 0;
	uint32_t bytes = 0;
	const uint8_t* mapped = nullptr;
	bool menuOwned = CalledByMenuModule();
};
static std::unordered_map<uint32_t, NativeReadback> nativeReadbacks;
static uint32_t nativeReadbackCounter = 0;
static std::vector<float> nativeReadbackResult;
// A read-back buffer is client memory; this bounds what one call may pin.
static constexpr uint32_t NATIVE_READBACK_MOST_BYTES = 64u << 20;
static uint32_t nativeShaderCounter = 0;
static uint32_t nativeRBOCounter = 0;
static uint32_t nativeFBOCounter = 0;
static uint32_t nativeVAOCounter = 0;
static uint32_t nativeVBOCounter = 0;
static uint32_t nativeFontCounter = 0;
static uint32_t activeNativeShader = 0;
static thread_local std::string stringResult;
static thread_local std::string fontWrapResult;
static thread_local std::vector<float> readPixelsResult;

extern "C" bool GetNativeGfxDisplayList(uint32_t id, uint32_t* glID)
{
	const auto it = nativeDisplayLists.find(id);
	if (it == nativeDisplayLists.end())
		return false;

	if (glID != nullptr)
		*glID = it->second.id;
	return true;
}

static NativeShaderProgram* FindShader(uint32_t shaderID);

extern "C" bool GetNativeGfxShaderProgram(uint32_t id, uint32_t* glID)
{
	NativeShaderProgram* const shader = FindShader(id);
	if (shader == nullptr)
		return false;

	if (glID != nullptr)
		*glID = shader->id;
	return true;
}
static thread_local std::vector<GfxAtlasTextureEntry> atlasTextureEntries;
static thread_local std::vector<std::string> activeUniformNames;
static thread_local std::vector<std::string> activeUniformTypes;
static thread_local std::vector<GfxActiveUniformEntry> activeUniformEntries;
static thread_local std::vector<float> nativeVBODownloadResult;
static std::string nativeShaderLog;

static const char* UniformTypeString(GLenum type)
{
	switch (type) {
		case GL_FLOAT: return "float";
		case GL_FLOAT_VEC2: return "float_vec2";
		case GL_FLOAT_VEC3: return "float_vec3";
		case GL_FLOAT_VEC4: return "float_vec4";
		case GL_FLOAT_MAT2: return "float_mat2";
		case GL_FLOAT_MAT3: return "float_mat3";
		case GL_FLOAT_MAT4: return "float_mat4";
		case GL_SAMPLER_1D: return "sampler_1d";
		case GL_SAMPLER_2D: return "sampler_2d";
		case GL_SAMPLER_3D: return "sampler_3d";
		case GL_SAMPLER_CUBE: return "sampler_cube";
		case GL_SAMPLER_1D_SHADOW: return "sampler_1d_shadow";
		case GL_SAMPLER_2D_SHADOW: return "sampler_2d_shadow";
		case GL_INT: return "int";
		case GL_INT_VEC2: return "int_vec2";
		case GL_INT_VEC3: return "int_vec3";
		case GL_INT_VEC4: return "int_vec4";
		case GL_BOOL: return "bool";
		case GL_BOOL_VEC2: return "bool_vec2";
		case GL_BOOL_VEC3: return "bool_vec3";
		case GL_BOOL_VEC4: return "bool_vec4";
		default: return "unknown_type";
	}
}

static GLuint CompileShaderObject(const char* definitions, const char* source, GLenum type, bool* success, bool deferStatus = false)
{
	*success = true;

	if (source == nullptr || source[0] == '\0')
		return 0;

	GLuint obj = glCreateShader(type);
	if (obj == 0) {
		nativeShaderLog = "Could not create shader object";
		*success = false;
		return 0;
	}

	std::string shaderSource;
	const std::string_view definitionText = definitions != nullptr ? definitions : "";
	const std::string_view sourceText = source;
	if (definitionText.empty()) {
		shaderSource.assign(sourceText);
	} else {
		const size_t firstSourceCharacter = sourceText.find_first_not_of(" \t\r\n");
		if (firstSourceCharacter != std::string_view::npos &&
			sourceText.compare(firstSourceCharacter, 8, "#version") == 0) {
			const size_t versionEnd = sourceText.find('\n', firstSourceCharacter);
			const size_t versionLength = versionEnd == std::string_view::npos
				? sourceText.size()
				: versionEnd + 1;
			shaderSource.reserve(sourceText.size() + definitionText.size() + 1);
			shaderSource.append(sourceText.substr(0, versionLength));
			shaderSource.append(definitionText);
			shaderSource.push_back('\n');
			shaderSource.append(sourceText.substr(versionLength));
		} else {
			shaderSource.reserve(sourceText.size() + definitionText.size() + 1);
			shaderSource.append(definitionText);
			shaderSource.push_back('\n');
			shaderSource.append(sourceText);
		}
	}
	const GLchar* sourcePointer = shaderSource.c_str();
	glShaderSource(obj, 1, &sourcePointer, nullptr);
	glCompileShader(obj);

	// Asking the status waits for the compile; a background program asks when it is finished.
	if (deferStatus)
		return obj;

	GLint status = GL_FALSE;
	glGetShaderiv(obj, GL_COMPILE_STATUS, &status);

	GLchar log[4096] = { 0 };
	GLsizei logSize = 0;
	glGetShaderInfoLog(obj, sizeof(log), &logSize, log);
	nativeShaderLog = log;

	if (status != GL_TRUE) {
		if (nativeShaderLog.empty())
			nativeShaderLog = "Shader compile failed without an info log";
		glDeleteShader(obj);
		*success = false;
		return 0;
	}

	return obj;
}

static void DeleteShaderProgram(NativeShaderProgram& program)
{
	if (program.id == 0)
		return;

	for (const NativeShaderObject& object: program.objects) {
		glDetachShader(program.id, object.id);
		glDeleteShader(object.id);
	}

	glDeleteProgram(program.id);
	program.objects.clear();
	program.id = 0;
}

static void ResetValueResult(GfxValueResult* result)
{
	result->error = nullptr;
	result->count = 0;
	result->boolValue = false;
	result->hasBool = false;
	result->stringValue = nullptr;
	std::fill(std::begin(result->values), std::end(result->values), 0.0f);
}

static const char* SafeKey(const GfxValueQuery* query)
{
	return (query != nullptr && query->key != nullptr) ? query->key : "";
}

static const char* SafeMode(const GfxValueQuery* query, const char* fallback)
{
	return (query != nullptr && query->mode != nullptr) ? query->mode : fallback;
}

static void SetFloats(GfxValueResult* result, const float* values, uint32_t count)
{
	result->count = std::min<uint32_t>(count, 4);
	for (uint32_t i = 0; i < result->count; ++i) {
		result->values[i] = values[i];
	}
}

static void SetFloat(GfxValueResult* result, float value)
{
	result->values[0] = value;
	result->count = 1;
}

static void SetBool(GfxValueResult* result, bool value)
{
	result->boolValue = value;
	result->hasBool = true;
	// Boolean query results are a single Lua boolean, not a float plus a
	// boolean.  Keeping the float count at zero lets the generated native
	// wrapper reproduce Lua's return arity and avoids exposing the cleared
	// value slot as an extra result.
	result->count = 0;
}

static uint32_t MatrixModeToPName(uint32_t mode)
{
	switch (mode) {
		case GL_MODELVIEW: return GL_MODELVIEW_MATRIX;
		case GL_PROJECTION: return GL_PROJECTION_MATRIX;
		case GL_TEXTURE: return GL_TEXTURE_MATRIX;
		default: return mode;
	}
}

static bool IsValidTextureUnit(int32_t texNum)
{
	return texNum >= 0 && texNum < CGlobalRendering::MAX_TEXTURE_UNITS;
}

static bool IsValidNativeTextureTarget(GLenum target)
{
	switch (target) {
		case GL_TEXTURE_1D:
		case GL_TEXTURE_2D:
		case GL_TEXTURE_3D:
		case GL_TEXTURE_2D_ARRAY:
		case GL_TEXTURE_CUBE_MAP:
		case GL_TEXTURE_2D_MULTISAMPLE:
			return true;
		default:
			return false;
	}
}

static NativeTexture TextureFromParams(const GfxCreateTextureQuery* query)
{
	NativeTexture tex;
	tex.target = query->params.target != 0 ? query->params.target : GL_TEXTURE_2D;
	tex.format = query->params.format != 0 ? query->params.format : GL_RGBA8;
	tex.xsize = query->xsize;
	tex.ysize = query->ysize;
	tex.zsize = query->zsize;
	tex.border = query->params.border;
	tex.minFilter = query->params.minFilter != 0 ? query->params.minFilter : GL_LINEAR;
	tex.magFilter = query->params.magFilter != 0 ? query->params.magFilter : GL_LINEAR;
	tex.wrapS = query->params.wrapS != 0 ? query->params.wrapS : GL_REPEAT;
	tex.wrapT = query->params.wrapT != 0 ? query->params.wrapT : GL_REPEAT;
	tex.wrapR = query->params.wrapR != 0 ? query->params.wrapR : GL_REPEAT;
	tex.compareFunc = query->params.compareFunc;
	tex.lodBias = query->params.lodBias;
	tex.aniso = query->params.aniso;
	tex.samples = query->params.samples;
	return tex;
}

static void ApplyTextureParams(const NativeTexture& tex)
{
	// these have no sampling state
	if (tex.target == GL_TEXTURE_2D_MULTISAMPLE)
		return;

	glTexParameteri(tex.target, GL_TEXTURE_WRAP_S, tex.wrapS);
	glTexParameteri(tex.target, GL_TEXTURE_WRAP_T, tex.wrapT);
	glTexParameteri(tex.target, GL_TEXTURE_WRAP_R, tex.wrapR);
	glTexParameteri(tex.target, GL_TEXTURE_MIN_FILTER, tex.minFilter);
	glTexParameteri(tex.target, GL_TEXTURE_MAG_FILTER, tex.magFilter);

	if (tex.compareFunc != GL_NONE && tex.compareFunc != 0) {
		glTexParameteri(tex.target, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
		glTexParameteri(tex.target, GL_TEXTURE_COMPARE_FUNC, tex.compareFunc);
	} else {
		glTexParameteri(tex.target, GL_TEXTURE_COMPARE_MODE, GL_NONE);
		glTexParameteri(tex.target, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	}

	if (tex.lodBias != 0.0f)
		glTexParameterf(tex.target, GL_TEXTURE_LOD_BIAS, tex.lodBias);

	if (tex.aniso != 0.0f && GLAD_GL_EXT_texture_filter_anisotropic && globalRendering != nullptr)
		glTexParameterf(tex.target, GL_TEXTURE_MAX_ANISOTROPY_EXT, std::clamp(tex.aniso, 1.0f, globalRendering->maxTexAnisoLvl));
}

static NativeTexture* GetNativeTexture(const char* name)
{
	if (name == nullptr)
		return nullptr;

	const auto it = nativeTextures.find(name);
	return (it != nativeTextures.end()) ? &it->second : nullptr;
}

extern "C" bool GetNativeGfxTextureInfo(const char* name, uint32_t* id, int32_t* xsize, int32_t* ysize, uint32_t* target)
{
	NativeTexture* tex = GetNativeTexture(name);
	if (tex == nullptr)
		return false;

	if (id != nullptr) *id = tex->id;
	if (xsize != nullptr) *xsize = tex->xsize;
	if (ysize != nullptr) *ysize = tex->ysize;
	if (target != nullptr) *target = tex->target;
	return true;
}

static CTextureAtlas* GetNativeAtlas(const char* name)
{
	if (name == nullptr)
		return nullptr;

	const auto it = nativeAtlasMap.find(name);
	return (it != nativeAtlasMap.end()) ? &nativeAtlases[it->second].atlas : nullptr;
}

struct ResolvedTexture {
	GLuint id = 0;
	GLenum target = 0;
	GLsizei xsize = 0;
	GLsizei ysize = 0;
	GLsizei zsize = 0;
	NativeTexture* native = nullptr;
	CTextureAtlas* atlas = nullptr;
};

static bool ResolveTexture(const char* name, ResolvedTexture& resolved)
{
	resolved = {};

	if (NativeTexture* tex = GetNativeTexture(name); tex != nullptr) {
		resolved.id = tex->id;
		resolved.target = tex->target;
		resolved.xsize = tex->xsize;
		resolved.ysize = tex->ysize;
		resolved.zsize = tex->zsize;
		resolved.native = tex;
		return true;
	}

	if (CTextureAtlas* atlas = GetNativeAtlas(name); atlas != nullptr) {
		const int2 atlasSize = atlas->GetSize();
		resolved.id = atlas->GetTexID();
		resolved.target = atlas->GetTexTarget();
		resolved.xsize = atlasSize.x;
		resolved.ysize = atlasSize.y;
		resolved.zsize = atlas->GetNumPages();
		resolved.atlas = atlas;
		return true;
	}

	LuaMatTexture matTex;
	if (!LuaOpenGLUtils::ParseTextureImage(nullptr, matTex, name != nullptr ? name : ""))
		return false;

	// an engine texture whose owner does not exist right now (no game yet, between
	// matches, the world still loading) is not found rather than a dead pointer
	if (!matTex.IsAvailable())
		return false;

	const auto [xsize, ysize, zsize] = matTex.GetSize();
	resolved.id = matTex.GetTextureID();
	resolved.target = matTex.GetTextureTarget();
	resolved.xsize = xsize;
	resolved.ysize = ysize;
	resolved.zsize = zsize;
	return true;
}

static bool IsFramebufferTarget(GLenum target)
{
	return target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER || target == GL_READ_FRAMEBUFFER;
}

// The framebuffers bound when this is made. Drawing and reading may use different ones, and
// binding GL_FRAMEBUFFER replaces both, so a call that binds one puts both back.
struct BoundFramebuffers {
	BoundFramebuffers()
	{
		glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw);
		glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
	}

	void Restore() const
	{
		if (draw == read) {
			glBindFramebufferEXT(GL_FRAMEBUFFER, draw);
			return;
		}
		glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER, draw);
		glBindFramebufferEXT(GL_READ_FRAMEBUFFER, read);
	}

	GLint draw = 0;
	GLint read = 0;
};

static GLint BoundRenderbuffer()
{
	GLint id = 0;
	glGetIntegerv(GL_RENDERBUFFER_BINDING, &id);
	return id;
}

// Pushes identity projection and modelview matrices, and puts the matrices and the matrix mode back.
struct IdentityMatrices {
	IdentityMatrices()
	{
		glGetIntegerv(GL_MATRIX_MODE, &mode);
		glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
		glMatrixMode(GL_MODELVIEW);  glPushMatrix(); glLoadIdentity();
	}

	void Restore() const
	{
		glMatrixMode(GL_PROJECTION); glPopMatrix();
		glMatrixMode(GL_MODELVIEW);  glPopMatrix();
		glMatrixMode(mode);
	}

	GLint mode = GL_MODELVIEW;
};

static NativeFBO* GetNativeFBO(uint32_t fboID)
{
	const auto it = nativeFBOs.find(fboID);
	return (it != nativeFBOs.end()) ? &it->second : nullptr;
}

static NativeRBO* GetNativeRBO(uint32_t rboID)
{
	const auto it = nativeRBOs.find(rboID);
	return (it != nativeRBOs.end()) ? &it->second : nullptr;
}

static NativeVBO* GetNativeVBO(uint32_t vboID)
{
	const auto it = nativeVBOs.find(vboID);
	return (it != nativeVBOs.end()) ? &it->second : nullptr;
}

static NativeVAO* GetNativeVAO(uint32_t vaoID)
{
	const auto it = nativeVAOs.find(vaoID);
	return (it != nativeVAOs.end()) ? &it->second : nullptr;
}

static bool DeleteNativeAtlas(const char* name)
{
	if (name == nullptr)
		return false;

	const auto it = nativeAtlasMap.find(name);
	if (it == nativeAtlasMap.end())
		return false;

	const size_t index = it->second;
	if (index != nativeAtlases.size() - 1) {
		nativeAtlasMap[nativeAtlases.back().atlas.GetName()] = index;
		std::swap(nativeAtlases[index], nativeAtlases.back());
	}

	nativeAtlases.pop_back();
	nativeAtlasMap.erase(it);
	return true;
}

static void DeleteNativeTexture(NativeTexture& tex)
{
	if (tex.id != 0)
		glDeleteTextures(1, &tex.id);

	if (FBO::IsSupported()) {
		if (tex.fbo != 0)
			glDeleteFramebuffersEXT(1, &tex.fbo);
		if (tex.fboDepth != 0)
			glDeleteRenderbuffersEXT(1, &tex.fboDepth);
	}
}

static void SetTexGenState(uint32_t target, bool state)
{
	if (target < GL_S || target > GL_Q)
		return;

	const GLenum pname = GL_TEXTURE_GEN_S + (target - GL_S);
	state ? glEnable(pname) : glDisable(pname);
}

static void ResetGLState()
{
	glDisable(GL_DEPTH_TEST);
	glDepthFunc(GL_LEQUAL);
	glDepthMask(GL_FALSE);
	if (GLAD_GL_ARB_depth_clamp)
		glDisable(GL_DEPTH_CLAMP);

	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	glEnable(GL_BLEND);
	if (IS_GL_FUNCTION_AVAILABLE(glBlendEquation))
		glBlendEquation(GL_FUNC_ADD);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	glDisable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.5f);
	glDisable(GL_LIGHTING);
	glShadeModel(GL_SMOOTH);
	glDisable(GL_COLOR_LOGIC_OP);
	glLogicOp(GL_INVERT);
	glDisable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	glDisable(GL_SCISSOR_TEST);
	LuaOpenGL::ApplyMiniMapClipping();
	glDisable(GL_STENCIL_TEST);
	glStencilMask(~0);
	if (GLAD_GL_EXT_stencil_two_side)
		glDisable(GL_STENCIL_TEST_TWO_SIDE_EXT);

	glDisable(GL_TEXTURE_2D);
	glDisable(GL_TEXTURE_GEN_S);
	glDisable(GL_TEXTURE_GEN_T);
	glDisable(GL_TEXTURE_GEN_R);
	glDisable(GL_TEXTURE_GEN_Q);
	glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
	glDisable(GL_POLYGON_OFFSET_FILL);
	glDisable(GL_POLYGON_OFFSET_LINE);
	glDisable(GL_POLYGON_OFFSET_POINT);
	glDisable(GL_LINE_STIPPLE);
	glDisable(GL_CLIP_PLANE4);
	glDisable(GL_CLIP_PLANE5);
	glLineWidth(1.0f);
	glPointSize(1.0f);
	glDisable(GL_POINT_SPRITE);

	const GLfloat atten[3] = { 1.0f, 0.0f, 0.0f };
	glPointParameterfv(GL_POINT_DISTANCE_ATTENUATION, atten);
	glPointParameterf(GL_POINT_SIZE_MIN, 0.0f);
	glPointParameterf(GL_POINT_SIZE_MAX, 1.0e9f);
	glPointParameterf(GL_POINT_FADE_THRESHOLD_SIZE, 1.0f);

	glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	const float ambient[4] = { 0.2f, 0.2f, 0.2f, 1.0f };
	const float diffuse[4] = { 0.8f, 0.8f, 0.8f, 1.0f };
	const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	glMaterialfv(GL_FRONT_AND_BACK, GL_AMBIENT, ambient);
	glMaterialfv(GL_FRONT_AND_BACK, GL_DIFFUSE, diffuse);
	glMaterialfv(GL_FRONT_AND_BACK, GL_EMISSION, black);
	glMaterialfv(GL_FRONT_AND_BACK, GL_SPECULAR, black);
	glMaterialf(GL_FRONT_AND_BACK, GL_SHININESS, 0.0f);

	if (IS_GL_FUNCTION_AVAILABLE(glUseProgram))
		glUseProgram(0);
}

static bool SkyReady(GfxValueResult* result)
{
	if (ISky::GetSky() != nullptr && ISky::GetSky()->GetLight() != nullptr)
		return true;

	result->error = &NOT_READY_ERROR;
	return false;
}

static void HasExtension(const GfxStringQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	if (globalRendering == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	result->value = globalRendering->IsExtensionSupported(query->value);
}

static void GetNumber(const GfxGetNumberQuery* query, GfxGetNumberResult* result)
{
	result->error = nullptr;
	result->count = std::min<uint32_t>(std::max<uint32_t>(query->maxValues, 1), 16);
	std::fill(std::begin(result->values), std::end(result->values), 0.0f);
	glGetFloatv(query->pname, result->values);
}

static void GetString(const GfxGetStringQuery* query, GfxStringResult* result)
{
	result->error = nullptr;
	const GLubyte* value = glGetString(query->pname);
	result->value = (value != nullptr) ? reinterpret_cast<const char*>(value) : "[NULL]";
}

static void GetViewSizes(const GfxEmptyQuery*, GfxViewSizesResult* result)
{
	result->error = nullptr;

	if (globalRendering == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->viewSizeX = 0;
		result->viewSizeY = 0;
		return;
	}

	result->viewSizeX = globalRendering->viewSizeX;
	result->viewSizeY = globalRendering->viewSizeY;
}

static void GetViewRange(const GfxViewRangeQuery* query, GfxViewRangeResult* result)
{
	result->error = nullptr;

	if (globalRendering == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const int camType = std::clamp<int>(query->cameraType, CCamera::CAMTYPE_PLAYER, CCamera::CAMTYPE_ACTIVE);
	const CCamera* cam = CCameraHandler::GetCamera(camType);

	if (cam == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	result->nearPlaneDist = cam->GetNearPlaneDist();
	result->farPlaneDist = cam->GetFarPlaneDist();
	result->minViewRange = globalRendering->minViewRange;
	result->maxViewRange = globalRendering->maxViewRange;
}

static void GetShadowMapParams(const GfxEmptyQuery*, GfxShadowMapParamsResult* result)
{
	result->error = nullptr;
	const float4& params = shadowHandler.GetShadowParams();
	result->params = { params.x, params.y, params.z, params.w };
}

static void GetAtmosphere(const GfxValueQuery* query, GfxValueResult* result)
{
	ResetValueResult(result);
	if (!SkyReady(result))
		return;

	const auto& sky = ISky::GetSky();
	const char* key = SafeKey(query);

	if (key[0] == '\0' || std::strcmp(key, "pos") == 0) {
		SetFloats(result, &sky->GetLight()->GetLightDir().x, 3);
		return;
	}

	switch (hashString(key)) {
		case hashString("fogStart"): SetFloat(result, sky->fogStart); return;
		case hashString("fogEnd"): SetFloat(result, sky->fogEnd); return;
		case hashString("fogColor"): SetFloats(result, &sky->fogColor.x, 4); return;
		case hashString("skyColor"): SetFloats(result, &sky->skyColor.x, 3); return;
		case hashString("sunColor"): SetFloats(result, &sky->sunColor.x, 3); return;
		case hashString("cloudColor"): SetFloats(result, &sky->cloudColor.x, 3); return;
		case hashString("skyAxisAngle"): SetFloats(result, &sky->GetSkyAxisAngle().x, 4); return;
		default: result->error = &INVALID_ARGUMENT_ERROR; return;
	}
}

static void GetSun(const GfxValueQuery* query, GfxValueResult* result)
{
	ResetValueResult(result);
	if (!SkyReady(result))
		return;

	const auto& sky = ISky::GetSky();
	const char* key = SafeKey(query);
	const char* mode = SafeMode(query, "ground");
	const bool model = (mode[0] == 'u');

	if (key[0] == '\0' || std::strcmp(key, "pos") == 0 || std::strcmp(key, "dir") == 0) {
		SetFloats(result, &sky->GetLight()->GetLightDir().x, 3);
		return;
	}

	switch (hashString(key)) {
		case hashString("specularExponent"): SetFloat(result, sunLighting->specularExponent); return;
		case hashString("shadowDensity"): SetFloat(result, model ? sunLighting->modelShadowDensity : sunLighting->groundShadowDensity); return;
		case hashString("diffuse"): SetFloats(result, model ? &sunLighting->modelDiffuseColor.x : &sunLighting->groundDiffuseColor.x, 3); return;
		case hashString("ambient"): SetFloats(result, model ? &sunLighting->modelAmbientColor.x : &sunLighting->groundAmbientColor.x, 3); return;
		case hashString("specular"): SetFloats(result, model ? &sunLighting->modelSpecularColor.x : &sunLighting->groundSpecularColor.x, 3); return;
		default: result->error = &INVALID_ARGUMENT_ERROR; return;
	}
}

static void GetWaterRendering(const GfxValueQuery* query, GfxValueResult* result)
{
	ResetValueResult(result);
	const char* key = SafeKey(query);

	switch (hashString(key)) {
		case hashString("absorb"): SetFloats(result, &waterRendering->absorb.x, 3); return;
		case hashString("baseColor"): SetFloats(result, &waterRendering->baseColor.x, 3); return;
		case hashString("minColor"): SetFloats(result, &waterRendering->minColor.x, 3); return;
		case hashString("surfaceColor"): SetFloats(result, &waterRendering->surfaceColor.x, 3); return;
		case hashString("diffuseColor"): SetFloats(result, &waterRendering->diffuseColor.x, 3); return;
		case hashString("specularColor"): SetFloats(result, &waterRendering->specularColor.x, 3); return;
		case hashString("planeColor"): SetFloats(result, &waterRendering->planeColor.x, 3); return;
		case hashString("texture"): result->stringValue = waterRendering->texture.c_str(); return;
		case hashString("foamTexture"): result->stringValue = waterRendering->foamTexture.c_str(); return;
		case hashString("normalTexture"): result->stringValue = waterRendering->normalTexture.c_str(); return;
		case hashString("repeatX"): SetFloat(result, waterRendering->repeatX); return;
		case hashString("repeatY"): SetFloat(result, waterRendering->repeatY); return;
		case hashString("surfaceAlpha"): SetFloat(result, waterRendering->surfaceAlpha); return;
		case hashString("ambientFactor"): SetFloat(result, waterRendering->ambientFactor); return;
		case hashString("diffuseFactor"): SetFloat(result, waterRendering->diffuseFactor); return;
		case hashString("specularFactor"): SetFloat(result, waterRendering->specularFactor); return;
		case hashString("specularPower"): SetFloat(result, waterRendering->specularPower); return;
		case hashString("fresnelMin"): SetFloat(result, waterRendering->fresnelMin); return;
		case hashString("fresnelMax"): SetFloat(result, waterRendering->fresnelMax); return;
		case hashString("fresnelPower"): SetFloat(result, waterRendering->fresnelPower); return;
		case hashString("reflectionDistortion"): SetFloat(result, waterRendering->reflDistortion); return;
		case hashString("blurBase"): SetFloat(result, waterRendering->blurBase); return;
		case hashString("blurExponent"): SetFloat(result, waterRendering->blurExponent); return;
		case hashString("perlinStartFreq"): SetFloat(result, waterRendering->perlinStartFreq); return;
		case hashString("perlinLacunarity"): SetFloat(result, waterRendering->perlinLacunarity); return;
		case hashString("perlinAmplitude"): SetFloat(result, waterRendering->perlinAmplitude); return;
		case hashString("windSpeed"): SetFloat(result, waterRendering->windSpeed); return;
		case hashString("waveOffsetFactor"): SetFloat(result, waterRendering->waveOffsetFactor); return;
		case hashString("waveLength"): SetFloat(result, waterRendering->waveLength); return;
		case hashString("waveFoamDistortion"): SetFloat(result, waterRendering->waveFoamDistortion); return;
		case hashString("waveFoamIntensity"): SetFloat(result, waterRendering->waveFoamIntensity); return;
		case hashString("causticsResolution"): SetFloat(result, waterRendering->causticsResolution); return;
		case hashString("causticsStrength"): SetFloat(result, waterRendering->causticsStrength); return;
		case hashString("numTiles"): SetFloat(result, waterRendering->numTiles); return;
		case hashString("shoreWaves"): SetBool(result, waterRendering->shoreWaves); return;
		case hashString("forceRendering"): SetBool(result, waterRendering->forceRendering); return;
		case hashString("hasWaterPlane"): SetBool(result, waterRendering->hasWaterPlane); return;
		default: result->error = &INVALID_ARGUMENT_ERROR; return;
	}
}

static void GetMapRendering(const GfxValueQuery* query, GfxValueResult* result)
{
	ResetValueResult(result);
	const char* key = SafeKey(query);

	switch (hashString(key)) {
		case hashString("splatTexScales"): SetFloats(result, &mapRendering->splatTexScales.x, 4); return;
		case hashString("splatTexMults"): SetFloats(result, &mapRendering->splatTexMults.x, 4); return;
		case hashString("voidWater"): SetBool(result, mapRendering->voidWater); return;
		case hashString("voidGround"): SetBool(result, mapRendering->voidGround); return;
		case hashString("splatDetailNormalDiffuseAlpha"): SetBool(result, mapRendering->splatDetailNormalDiffuseAlpha); return;
		default: result->error = &INVALID_ARGUMENT_ERROR; return;
	}
}

static void ResetState(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; ResetGLState(); }
static void Clear(const GfxClearQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->count == 1) {
		switch (query->bits) {
			case GL_DEPTH_BUFFER_BIT: glClearDepth(query->values[0]); break;
			case GL_STENCIL_BUFFER_BIT: glClearStencil(static_cast<GLint>(query->values[0])); break;
			default: break;
		}
	} else if (query->count >= 4) {
		switch (query->bits) {
			case GL_COLOR_BUFFER_BIT: glClearColor(query->values[0], query->values[1], query->values[2], query->values[3]); break;
			case GL_ACCUM_BUFFER_BIT: glClearAccum(query->values[0], query->values[1], query->values[2], query->values[3]); break;
			default: break;
		}
	}

	glClear(query->bits);
}
static void Flush(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; glFlush(); }
static void Finish(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; glFinish(); }
static void NativeSwapBuffers(const GfxEmptyQuery*, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (globalRendering == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	globalRendering->SwapBuffers(true, true);
}

static void ResetMatrices(const GfxEmptyQuery*, GfxEmptyResult* result)
{
	result->error = nullptr;
	LuaOpenGL::ResetActiveMatrices();
}

static void DepthTest(const GfxDepthTestQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	query->options.enable ? glEnable(GL_DEPTH_TEST) : glDisable(GL_DEPTH_TEST);
	if (query->options.setFunc)
		glDepthFunc(query->options.func);
}

static void DepthMask(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; glDepthMask(query->value ? GL_TRUE : GL_FALSE); }
static void Culling(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_CULL_FACE) : glDisable(GL_CULL_FACE); }
static void CullFace(const GfxCullFaceQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	GLenum face = 0;
	switch (query->face) {
		case GFX_CULL_FACE_FRONT: face = GL_FRONT; break;
		case GFX_CULL_FACE_BACK: face = GL_BACK; break;
		case GFX_CULL_FACE_FRONT_AND_BACK: face = GL_FRONT_AND_BACK; break;
		default:
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
	}

	glEnable(GL_CULL_FACE);
	glCullFace(face);
}
static void Blending(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_BLEND) : glDisable(GL_BLEND); }
static void BlendFunc(const GfxBlendFuncQuery* query, GfxEmptyResult* result) { result->error = nullptr; glBlendFunc(query->src, query->dst); }
static void BlendFuncSeparate(const GfxBlendFuncSeparateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glBlendFuncSeparate(query->srcRGB, query->dstRGB, query->srcAlpha, query->dstAlpha); }
static void BlendEquation(const GfxBlendEquationQuery* query, GfxEmptyResult* result) { result->error = nullptr; glBlendEquation(query->mode); }
static void BlendEquationSeparate(const GfxBlendEquationSeparateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glBlendEquationSeparate(query->modeRGB, query->modeAlpha); }
static void ColorMask(const GfxColorMaskQuery* query, GfxEmptyResult* result) { result->error = nullptr; glColorMask(query->options.red, query->options.green, query->options.blue, query->options.alpha); }
static void AlphaTest(const GfxAlphaTestQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->enable ? glEnable(GL_ALPHA_TEST) : glDisable(GL_ALPHA_TEST); glAlphaFunc(query->func, query->ref); }
static void AlphaToCoverage(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE) : glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE); }
static void StencilTest(const GfxStencilTestQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->enable ? glEnable(GL_STENCIL_TEST) : glDisable(GL_STENCIL_TEST); }
static void StencilFunc(const GfxStencilFuncQuery* query, GfxEmptyResult* result) { result->error = nullptr; glStencilFunc(query->func, query->ref, query->mask); }
static void StencilFuncSeparate(const GfxStencilFuncSeparateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glStencilFuncSeparate(query->face, query->func, query->ref, query->mask); }
static void StencilMask(const GfxStencilMaskQuery* query, GfxEmptyResult* result) { result->error = nullptr; glStencilMask(query->mask); }
static void StencilMaskSeparate(const GfxStencilMaskSeparateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glStencilMaskSeparate(query->face, query->mask); }
static void StencilOp(const GfxStencilOpQuery* query, GfxEmptyResult* result) { result->error = nullptr; glStencilOp(query->fail, query->zfail, query->zpass); }
static void StencilOpSeparate(const GfxStencilOpSeparateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glStencilOpSeparate(query->face, query->fail, query->zfail, query->zpass); }
static void PolygonMode(const GfxPolygonModeQuery* query, GfxEmptyResult* result) { result->error = nullptr; glPolygonMode(query->face, query->mode); }
static void PolygonOffset(const GfxPolygonOffsetQuery* query, GfxEmptyResult* result) { result->error = nullptr; glPolygonOffset(query->factor, query->units); }
static void LogicOp(const GfxLogicOpQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->enable ? glEnable(GL_COLOR_LOGIC_OP) : glDisable(GL_COLOR_LOGIC_OP); glLogicOp(query->opcode); }
static void ShadeModel(const GfxShadeModelQuery* query, GfxEmptyResult* result) { result->error = nullptr; glShadeModel(query->mode); }
static void Scissor(const GfxScissorQuery* query, GfxEmptyResult* result) { result->error = nullptr; glScissor(query->x, query->y, query->width, query->height); }
static void Viewport(const GfxViewportQuery* query, GfxEmptyResult* result) { result->error = nullptr; glViewport(query->x, query->y, query->width, query->height); }
static void LineWidth(const GfxFloatQuery* query, GfxEmptyResult* result) { result->error = nullptr; glLineWidth(query->value); }
static void LineStipple(const GfxLineStippleQuery* query, GfxEmptyResult* result) { result->error = nullptr; glLineStipple(query->factor, query->pattern); }
static void PointSize(const GfxFloatQuery* query, GfxEmptyResult* result) { result->error = nullptr; glPointSize(query->value); }
static void PointSprite(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_POINT_SPRITE) : glDisable(GL_POINT_SPRITE); }

static void PointParameter(const GfxPointParameterQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->count <= 1) {
		glPointParameterf(query->pname, query->value);
	} else {
		glPointParameterfv(query->pname, query->values);
	}
}

static void ClipPlane(const GfxClipPlaneQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	// Lua's public gl.ClipPlane API exposes the two Lua clip-plane indices,
	// which are deliberately mapped to GL_CLIP_PLANE4 and GL_CLIP_PLANE5 so
	// that the engine's internal planes are not overwritten.  Keep the native
	// callout on the same contract and preserve Lua's enabling side effect.
	if (query->plane < 1 || query->plane > 2) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const GLenum plane = GL_CLIP_PLANE4 + query->plane - 1;
	const GLdouble equation[4] = {
		query->equation[0],
		query->equation[1],
		query->equation[2],
		query->equation[3],
	};
	glClipPlane(plane, equation);
	glEnable(plane);
}

static void ClipDistance(const GfxClipDistanceQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const uint32_t cap = GL_CLIP_DISTANCE0 + query->index;
	query->enable ? glEnable(cap) : glDisable(cap);
}

static void PushAttrib(const GfxUIntQuery* query, GfxEmptyResult* result) { result->error = nullptr; glPushAttrib(query->value); }
static void PopAttrib(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; glPopAttrib(); }
static void DepthClamp(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_DEPTH_CLAMP) : glDisable(GL_DEPTH_CLAMP); }
static void Fog(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_FOG) : glDisable(GL_FOG); }
static void Lighting(const GfxBoolQuery* query, GfxEmptyResult* result) { result->error = nullptr; query->value ? glEnable(GL_LIGHTING) : glDisable(GL_LIGHTING); }

static void Light(const GfxLightQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const GLenum light = GL_LIGHT0 + query->light;

	if (light < GL_LIGHT0 || light > GL_LIGHT7) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	if (query->options.setState) {
		query->options.state ? glEnable(light) : glDisable(light);
		return;
	}

	if (query->count <= 1) {
		glLightf(light, query->pname, query->values[0]);
	} else {
		glLightfv(light, query->pname, query->values);
	}
}

static void Material(const GfxMaterialQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->pname == GL_SHININESS || query->count <= 1) {
		glMaterialf(GL_FRONT_AND_BACK, query->pname, query->values[0]);
	} else {
		glMaterialfv(GL_FRONT_AND_BACK, query->pname, query->values);
	}
}

static void TexEnv(const GfxTexEnvQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->count <= 1) {
		glTexEnvf(query->target, query->pname, query->values[0]);
	} else {
		glTexEnvfv(query->target, query->pname, query->values);
	}
}

static void MultiTexEnv(const GfxMultiTexEnvQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (!IsValidTextureUnit(query->texNum)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	glActiveTexture(GL_TEXTURE0 + query->texNum);
	if (query->count <= 1) {
		glTexEnvf(query->target, query->pname, query->values[0]);
	} else {
		glTexEnvfv(query->target, query->pname, query->values);
	}
	glActiveTexture(GL_TEXTURE0);
}

static void TexGen(const GfxTexGenQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->options.setState) {
		SetTexGenState(query->target, query->options.state);
		return;
	}

	if (query->count <= 1) {
		glTexGenf(query->target, query->pname, query->values[0]);
	} else {
		glTexGenfv(query->target, query->pname, query->values);
	}
	SetTexGenState(query->target, true);
}

static void MultiTexGen(const GfxMultiTexGenQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (!IsValidTextureUnit(query->texNum)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	glActiveTexture(GL_TEXTURE0 + query->texNum);
	if (query->options.setState) {
		SetTexGenState(query->target, query->options.state);
	} else if (query->count <= 1) {
		glTexGenf(query->target, query->pname, query->values[0]);
		SetTexGenState(query->target, true);
	} else {
		glTexGenfv(query->target, query->pname, query->values);
		SetTexGenState(query->target, true);
	}
	glActiveTexture(GL_TEXTURE0);
}

static void DispatchCompute(const GfxDispatchComputeQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glDispatchCompute(query->numGroupX, query->numGroupY, query->numGroupZ);
	if (query->barriers != 0)
		glMemoryBarrier(query->barriers);
}

static void MemoryBarrier(const GfxMemoryBarrierQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->barriers != 0)
		glMemoryBarrier(query->barriers);
}

static void ActiveTexture(const GfxActiveTextureQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (!IsValidTextureUnit(query->texNum)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	glActiveTexture(GL_TEXTURE0 + query->texNum);
}

static void ObjectLabel(const GfxObjectLabelQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	switch (query->identifier) {
		case GL_BUFFER:
		case GL_SHADER:
		case GL_PROGRAM:
		case GL_VERTEX_ARRAY:
		case GL_QUERY:
		case GL_PROGRAM_PIPELINE:
		case GL_TRANSFORM_FEEDBACK:
		case GL_TEXTURE:
		case GL_RENDERBUFFER:
		case GL_FRAMEBUFFER:
			break;
		default:
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
	}

	glObjectLabel(query->identifier, query->objectID, -1, query->label != nullptr ? query->label : "");
}

static void PushDebugGroup(const GfxPushDebugGroupQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	GLint maxLength = 0;
	glGetIntegerv(GL_MAX_DEBUG_MESSAGE_LENGTH, &maxLength);
	if (maxLength <= 0)
		return;

	std::string message = query->message != nullptr ? query->message : "";
	if (message.size() >= static_cast<size_t>(maxLength)) {
		static constexpr const char* trim = "(...)";
		message.resize(maxLength - std::strlen(trim) - 1);
		message += trim;
	}

	glPushDebugGroup(query->sourceIsThirdParty ? GL_DEBUG_SOURCE_THIRD_PARTY : GL_DEBUG_SOURCE_APPLICATION, query->id, -1, message.c_str());
}

static void PopDebugGroup(const GfxEmptyQuery*, GfxEmptyResult* result)
{
	result->error = nullptr;
	glPopDebugGroup();
}

// The driver compiles programs on its own threads (GL_KHR_parallel_shader_compile, or its ARB
// form): a program started in the background is then asked for its status only when finished.
//
// As many threads as the driver likes, but on NVIDIA: its driver starts one for each processor and
// keeps the working memory of every one that compiled (16.5 MiB each, driver 595) until the process
// ends, also after the programs are deleted and the threads have gone: 330 MiB on 20 processors.
// Four gave the shortest waits for a match's programs in three rounds against 2 and 20, on a busy
// machine; 2 and 20 did not differ clearly.
static GLuint ShaderCompilerThreads()
{
	return globalRendering->haveNvidia ? 4u : 0xFFFFFFFFu;
}

static bool ParallelShaderCompile()
{
	static const bool available = [] {
		if (GLAD_GL_KHR_parallel_shader_compile && IS_GL_FUNCTION_AVAILABLE(glMaxShaderCompilerThreadsKHR)) {
			glMaxShaderCompilerThreadsKHR(ShaderCompilerThreads());
			return true;
		}
		if (GLAD_GL_ARB_parallel_shader_compile && IS_GL_FUNCTION_AVAILABLE(glMaxShaderCompilerThreadsARB)) {
			glMaxShaderCompilerThreadsARB(ShaderCompilerThreads());
			return true;
		}
		return false;
	}();
	return available;
}

static void BuildShader(const GfxCreateShaderQuery* query, GfxCreateShaderResult* result, bool background)
{
	result->error = nullptr;
	result->shaderID = 0;
	result->glProgramID = 0;
	nativeShaderLog.clear();

	const bool graphicsEmpty =
		(query->vertex == nullptr || query->vertex[0] == '\0') &&
		(query->tcs == nullptr || query->tcs[0] == '\0') &&
		(query->tes == nullptr || query->tes[0] == '\0') &&
		(query->geometry == nullptr || query->geometry[0] == '\0') &&
		(query->fragment == nullptr || query->fragment[0] == '\0');
	const bool computeEmpty = query->compute == nullptr || query->compute[0] == '\0';

	if ((graphicsEmpty && computeEmpty) || (!graphicsEmpty && !computeEmpty)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	bool success = true;
	NativeShaderProgram program;
	const char* definitions = query->definitions != nullptr ? query->definitions : "";

	constexpr struct { GLenum type; const char* GfxCreateShaderQuery::*source; } stages[] = {
		{ GL_VERTEX_SHADER, &GfxCreateShaderQuery::vertex },
		{ GL_TESS_CONTROL_SHADER, &GfxCreateShaderQuery::tcs },
		{ GL_TESS_EVALUATION_SHADER, &GfxCreateShaderQuery::tes },
		{ GL_GEOMETRY_SHADER, &GfxCreateShaderQuery::geometry },
		{ GL_FRAGMENT_SHADER, &GfxCreateShaderQuery::fragment },
		{ GL_COMPUTE_SHADER, &GfxCreateShaderQuery::compute },
	};

	for (const auto& stage: stages) {
		const GLuint objectID = CompileShaderObject(definitions, query->*(stage.source), stage.type, &success, background);
		if (!success) {
			DeleteShaderProgram(program);
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
		if (objectID != 0)
			program.objects.push_back({ objectID, stage.type });
	}

	program.id = glCreateProgram();
	if (program.id == 0) {
		nativeShaderLog = "Could not create shader program";
		DeleteShaderProgram(program);
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	for (const NativeShaderObject& object: program.objects)
		glAttachShader(program.id, object.id);

	if (query->options.hasGeoInputType && IS_GL_FUNCTION_AVAILABLE(glProgramParameteriEXT))
		glProgramParameteriEXT(program.id, GL_GEOMETRY_INPUT_TYPE_EXT, query->options.geoInputType);
	if (query->options.hasGeoOutputType && IS_GL_FUNCTION_AVAILABLE(glProgramParameteriEXT))
		glProgramParameteriEXT(program.id, GL_GEOMETRY_OUTPUT_TYPE_EXT, query->options.geoOutputType);
	if (query->options.hasGeoOutputVerts && IS_GL_FUNCTION_AVAILABLE(glProgramParameteriEXT))
		glProgramParameteriEXT(program.id, GL_GEOMETRY_VERTICES_OUT_EXT, query->options.geoOutputVerts);

	glLinkProgram(program.id);

	if (background) {
		program.pending = true;
		const uint32_t shaderID = ++nativeShaderCounter;
		result->shaderID = shaderID;
		result->glProgramID = program.id;
		nativeShaders[shaderID] = std::move(program);
		return;
	}

	GLint linkStatus = GL_FALSE;
	glGetProgramiv(program.id, GL_LINK_STATUS, &linkStatus);

	glValidateProgram(program.id);
	GLint validStatus = GL_FALSE;
	glGetProgramiv(program.id, GL_VALIDATE_STATUS, &validStatus);

	if (linkStatus != GL_TRUE) {
		GLchar log[4096] = { 0 };
		GLsizei logSize = 0;
		glGetProgramInfoLog(program.id, sizeof(log), &logSize, log);
		nativeShaderLog = log;
		DeleteShaderProgram(program);
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	// Validation depends on the current GL state. In particular, sampler
	// uniforms may still all point at texture unit zero when a shader is
	// created; the caller can assign them before the first draw. Keep the
	// driver's log for diagnostics, but do not reject a successfully linked
	// program because of this provisional validation result.
	if (validStatus != GL_TRUE) {
		GLchar log[4096] = { 0 };
		GLsizei logSize = 0;
		glGetProgramInfoLog(program.id, sizeof(log), &logSize, log);
		nativeShaderLog = log;
	}

	const uint32_t shaderID = ++nativeShaderCounter;
	result->shaderID = shaderID;
	result->glProgramID = program.id;
	nativeShaders[shaderID] = std::move(program);
}

static void CreateShader(const GfxCreateShaderQuery* query, GfxCreateShaderResult* result)
{
	BuildShader(query, result, false);
}

static void StartShader(const GfxCreateShaderQuery* query, GfxCreateShaderResult* result)
{
	BuildShader(query, result, ParallelShaderCompile());
}

// A background program's status, asked once the driver is done with it (asking waits for it).
// Failed: its objects deleted, the log kept for ShaderState and GetShaderLog.
static void FinishShader(NativeShaderProgram& program)
{
	if (!program.pending)
		return;
	program.pending = false;

	GLchar log[4096] = { 0 };
	GLsizei logSize = 0;
	for (const NativeShaderObject& object: program.objects) {
		GLint status = GL_FALSE;
		glGetShaderiv(object.id, GL_COMPILE_STATUS, &status);
		if (status == GL_TRUE)
			continue;
		glGetShaderInfoLog(object.id, sizeof(log), &logSize, log);
		program.log = log[0] != '\0' ? log : "Shader compile failed without an info log";
		program.failed = true;
		break;
	}
	if (!program.failed) {
		GLint linkStatus = GL_FALSE;
		glGetProgramiv(program.id, GL_LINK_STATUS, &linkStatus);
		if (linkStatus != GL_TRUE) {
			glGetProgramInfoLog(program.id, sizeof(log), &logSize, log);
			program.log = log;
			program.failed = true;
		}
	}
	if (program.failed)
		DeleteShaderProgram(program);
}

// A program to use: one started in the background finished first, which waits for the driver
// when it is still compiling. Null when unknown or failed.
static NativeShaderProgram* FindShader(uint32_t shaderID)
{
	const auto it = nativeShaders.find(shaderID);
	if (it == nativeShaders.end())
		return nullptr;
	FinishShader(it->second);
	return it->second.failed ? nullptr : &it->second;
}

static void ShaderState(const GfxShaderStateQuery* query, GfxShaderStateResult* result)
{
	result->error = nullptr;
	result->done = false;
	result->linked = false;

	const auto it = nativeShaders.find(query->shaderID);
	if (it == nativeShaders.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	NativeShaderProgram& program = it->second;
	if (program.pending && !query->wait) {
		GLint complete = GL_TRUE;
		glGetProgramiv(program.id, GL_COMPLETION_STATUS_KHR, &complete);
		if (complete != GL_TRUE)
			return;
	}
	FinishShader(program);
	result->done = true;
	result->linked = !program.failed;
	if (program.failed)
		nativeShaderLog = program.log;
}

static void DeleteShader(const GfxShaderQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	auto it = nativeShaders.find(query->shaderID);
	if (it == nativeShaders.end())
		return;

	if (activeNativeShader == query->shaderID) {
		glUseProgram(0);
		activeNativeShader = 0;
	}

	DeleteShaderProgram(it->second);
	nativeShaders.erase(it);
	result->value = true;
}

static void UseShader(const GfxShaderQuery* query, GfxUseShaderResult* result)
{
	result->error = nullptr;
	result->linked = false;

	if (query->shaderID == 0) {
		glUseProgram(0);
		activeNativeShader = 0;
		result->linked = true;
		return;
	}

	NativeShaderProgram* const shader = FindShader(query->shaderID);
	if (shader == nullptr)
		return;

	glUseProgram(shader->id);
	activeNativeShader = query->shaderID;
	result->linked = true;
}

static void ActiveShader(const GfxActiveShaderQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLint currentProgram = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &currentProgram);
	const uint32_t previousNativeShader = activeNativeShader;

	GLuint programID = 0;
	if (query->shaderID != 0) {
		NativeShaderProgram* const shader = FindShader(query->shaderID);
		if (shader == nullptr) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}

		programID = shader->id;
	}

	glUseProgram(programID);
	activeNativeShader = query->shaderID;
	query->callback(query->userData);

	// the callback may have deleted the program that was active before
	if (previousNativeShader != 0 && !nativeShaders.contains(previousNativeShader)) {
		activeNativeShader = 0;
		glUseProgram(0);
		return;
	}
	activeNativeShader = previousNativeShader;
	glUseProgram(currentProgram);
}

static void GetShaderLog(const GfxEmptyQuery*, GfxStringResult* result)
{
	result->error = nullptr;
	result->value = nativeShaderLog.c_str();
}

static void GetUniformLocation(const GfxUniformLocationQuery* query, GfxUniformLocationResult* result)
{
	result->error = nullptr;
	result->location = -1;

	if (query->name == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	NativeShaderProgram* const shader = FindShader(query->shaderID);
	if (shader == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	result->location = glGetUniformLocation(shader->id, query->name);
}

static void GetActiveUniforms(const GfxShaderQuery* query, GfxActiveUniformsResult* result)
{
	result->error = nullptr;
	result->entries = nullptr;
	result->count = 0;
	activeUniformEntries.clear();
	activeUniformNames.clear();
	activeUniformTypes.clear();

	NativeShaderProgram* const shader = FindShader(query->shaderID);
	if (shader == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	GLint numUniforms = 0;
	glGetProgramiv(shader->id, GL_ACTIVE_UNIFORMS, &numUniforms);
	activeUniformEntries.reserve(numUniforms);
	activeUniformNames.reserve(numUniforms);
	activeUniformTypes.reserve(numUniforms);

	std::vector<char> nameBuffer(512, 0);
	for (GLint i = 0; i < numUniforms; ++i) {
		GLsizei uniformLen = 0;
		GLint size = 0;
		GLenum type = 0;
		std::fill(nameBuffer.begin(), nameBuffer.end(), 0);
		glGetActiveUniform(shader->id, i, nameBuffer.size() - 1, &uniformLen, &size, &type, nameBuffer.data());

		if (std::strncmp(nameBuffer.data(), "gl_", 3) == 0)
			continue;

		std::string name(nameBuffer.data(), uniformLen);
		if (!name.empty() && name.back() == ']' && name.size() >= 3)
			name = name.substr(0, name.size() - 3);

		activeUniformNames.push_back(name);
		activeUniformTypes.emplace_back(UniformTypeString(type));
		activeUniformEntries.push_back({
			activeUniformNames.back().c_str(),
			activeUniformTypes.back().c_str(),
			type,
			static_cast<int32_t>(name.size()),
			size,
			glGetUniformLocation(shader->id, name.c_str()),
		});
	}

	result->entries = activeUniformEntries.data();
	result->count = activeUniformEntries.size();
}

static void Uniform(const GfxUniformFloatQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	switch (query->count) {
		case 1: glUniform1f(query->location, query->values[0]); break;
		case 2: glUniform2f(query->location, query->values[0], query->values[1]); break;
		case 3: glUniform3f(query->location, query->values[0], query->values[1], query->values[2]); break;
		case 4: glUniform4f(query->location, query->values[0], query->values[1], query->values[2], query->values[3]); break;
		default: result->error = &INVALID_ARGUMENT_ERROR; break;
	}
}

static void UniformInt(const GfxUniformIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	switch (query->count) {
		case 1: glUniform1i(query->location, query->values[0]); break;
		case 2: glUniform2i(query->location, query->values[0], query->values[1]); break;
		case 3: glUniform3i(query->location, query->values[0], query->values[1], query->values[2]); break;
		case 4: glUniform4i(query->location, query->values[0], query->values[1], query->values[2], query->values[3]); break;
		default: result->error = &INVALID_ARGUMENT_ERROR; break;
	}
}

static void UniformArrayFloat(const GfxUniformArrayFloatQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->components < 1 || query->components > 4 ||
		query->count % query->components != 0 ||
		(query->values == nullptr && query->count > 0)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const GLsizei count = query->count / query->components;
	switch (query->components) {
		case 1: glUniform1fv(query->location, count, query->values); break;
		case 2: glUniform2fv(query->location, count, query->values); break;
		case 3: glUniform3fv(query->location, count, query->values); break;
		case 4: glUniform4fv(query->location, count, query->values); break;
	}
}

static void UniformArrayInt(const GfxUniformArrayIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->components < 1 || query->components > 4 ||
		query->count % query->components != 0 ||
		(query->values == nullptr && query->count > 0)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const GLsizei count = query->count / query->components;
	switch (query->components) {
		case 1: glUniform1iv(query->location, count, query->values); break;
		case 2: glUniform2iv(query->location, count, query->values); break;
		case 3: glUniform3iv(query->location, count, query->values); break;
		case 4: glUniform4iv(query->location, count, query->values); break;
	}
}

static void UniformMatrix(const GfxUniformMatrixQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->values == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	switch (query->count) {
		case 4: glUniformMatrix2fv(query->location, 1, query->transpose, query->values); break;
		case 9: glUniformMatrix3fv(query->location, 1, query->transpose, query->values); break;
		case 16: glUniformMatrix4fv(query->location, 1, query->transpose, query->values); break;
		default: result->error = &INVALID_ARGUMENT_ERROR; break;
	}
}

static void GetSubroutineIndex(const GfxSubroutineIndexQuery* query, GfxSubroutineIndexResult* result)
{
	result->error = nullptr;
	result->index = 0;
	result->success = false;

	if (!IS_GL_FUNCTION_AVAILABLE(glGetSubroutineIndex))
		return;
	if (query->name == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	NativeShaderProgram* const shader = FindShader(query->shaderID);
	if (shader == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	result->index = glGetSubroutineIndex(shader->id, query->shaderType, query->name);
	result->success = true;
}

static void UniformSubroutine(const GfxUniformSubroutineQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (!IS_GL_FUNCTION_AVAILABLE(glUniformSubroutinesuiv))
		return;

	const GLuint index = query->index;
	glUniformSubroutinesuiv(query->shaderType, 1, &index);
}

static void SetGeometryShaderParameter(const GfxGeometryShaderParameterQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (!IS_GL_FUNCTION_AVAILABLE(glProgramParameteriEXT))
		return;

	NativeShaderProgram* const shader = FindShader(query->shaderID);
	if (shader == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	glProgramParameteriEXT(shader->id, query->param, query->value);
}

static void SetTesselationShaderParameter(const GfxTesselationShaderParameterQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (!IS_GL_FUNCTION_AVAILABLE(glPatchParameteri))
		return;

	if (query->useFloatArray) {
		if (query->valueCount == 0 || query->valueCount > 4) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}

		glPatchParameterfv(query->param, query->values);
		return;
	}

	glPatchParameteri(query->param, query->value);
}

static void GetEngineUniformBufferDef(const GfxEngineUniformBufferDefQuery* query, GfxStringResult* result)
{
	result->error = nullptr;
	result->value = nullptr;

	if (globalRendering == nullptr || !globalRendering->haveGL4)
		return;
	if (query->index < 0 || query->index > 1) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	stringResult = UniformConstants::GetInstance().GetGLSLDefinition(query->index);
	result->value = stringResult.c_str();
}

static void GetEngineModelUniformDataDef(const GfxEmptyQuery*, GfxStringResult* result)
{
	result->error = nullptr;
	result->value = nullptr;

	if (globalRendering == nullptr || !globalRendering->haveGL4)
		return;

	stringResult = ModelUniformData::GetGLSLDefinition();
	result->value = stringResult.c_str();
}

static void GetEngineModelUniformDataSize(const GfxEmptyQuery*, GfxEngineModelUniformDataSizeResult* result)
{
	result->error = nullptr;
	result->sizeInElements = 0;
	result->sizeInBytesOnCPU = 0;

	if (globalRendering == nullptr || !globalRendering->haveGL4)
		return;

	result->sizeInElements = modelUniformsStorage.GetSize();
	result->sizeInBytesOnCPU = result->sizeInElements * sizeof(ModelUniformData);
}

template<typename T>
static void SetObjectBufferUniforms(const GfxObjectBufferUniformsQuery* query, GfxObjectBufferUniformsResult* result, T* object)
{
	result->error = nullptr;
	result->count = 0;

	if (object == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->values == nullptr && query->count > 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (query->offset >= ModelUniformData::MAX_MODEL_UD_UNIFORMS)
		return;

	const uint32_t count = std::min<uint32_t>(query->count, ModelUniformData::MAX_MODEL_UD_UNIFORMS - query->offset);
	if (count == 0)
		return;

	ModelUniformData& uniformData = modelUniformsStorage.GetObjUniformsArray(object);
	std::copy(query->values, query->values + count, std::begin(uniformData.userDefined) + query->offset);
	result->count = count;
}

static void SetUnitBufferUniforms(const GfxObjectBufferUniformsQuery* query, GfxObjectBufferUniformsResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		result->count = 0;
		return;
	}
	SetObjectBufferUniforms(query, result, unitHandler.GetUnit(query->objectID));
}

static void SetFeatureBufferUniforms(const GfxObjectBufferUniformsQuery* query, GfxObjectBufferUniformsResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		result->count = 0;
		return;
	}
	SetObjectBufferUniforms(query, result, featureHandler.GetFeature(query->objectID));
}

static void CreateTexture(const GfxCreateTextureQuery* query, GfxStringResult* result)
{
	result->error = nullptr;
	result->value = nullptr;

	if (query->xsize <= 0 || query->ysize <= 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	NativeTexture tex = TextureFromParams(query);
	if (!IsValidNativeTextureTarget(tex.target) || (tex.target != GL_TEXTURE_1D && tex.target != GL_TEXTURE_2D && tex.zsize <= 0 && (tex.target == GL_TEXTURE_3D || tex.target == GL_TEXTURE_2D_ARRAY))) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLenum bindingQuery = GL::GetBindingQueryFromTarget(tex.target);
	if (bindingQuery == 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLint currentBinding = 0;
	glGetIntegerv(bindingQuery, &currentBinding);

	glGenTextures(1, &tex.id);
	glBindTexture(tex.target, tex.id);
	glClearErrors("NativeGfx", __func__, globalRendering != nullptr && globalRendering->glDebugErrors);

	const GLenum dataFormat = GL::GetDataFormatFromInternalFormat(tex.format);
	const GLenum dataType = GL::GetDataTypeFromInternalFormat(tex.format);

	switch (tex.target) {
		case GL_TEXTURE_1D:
			glTexImage1D(tex.target, 0, tex.format, tex.xsize, tex.border, dataFormat, dataType, nullptr);
			break;
		case GL_TEXTURE_2D:
			glTexImage2D(tex.target, 0, tex.format, tex.xsize, tex.ysize, tex.border, dataFormat, dataType, nullptr);
			break;
		case GL_TEXTURE_CUBE_MAP:
			for (GLenum face = GL_TEXTURE_CUBE_MAP_POSITIVE_X; face <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z; ++face)
				glTexImage2D(face, 0, tex.format, tex.xsize, tex.ysize, tex.border, dataFormat, dataType, nullptr);
			break;
		case GL_TEXTURE_2D_ARRAY:
		case GL_TEXTURE_3D:
			glTexImage3D(tex.target, 0, tex.format, tex.xsize, tex.ysize, tex.zsize, tex.border, dataFormat, dataType, nullptr);
			break;
		case GL_TEXTURE_2D_MULTISAMPLE:
			if (globalRendering == nullptr || !globalRendering->supportMSAAFrameBuffer || tex.samples <= 1) {
				glBindTexture(tex.target, currentBinding);
				glDeleteTextures(1, &tex.id);
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
			glTexImage2DMultisample(tex.target, tex.samples, tex.format, tex.xsize, tex.ysize, GL_TRUE);
			break;
		default:
			break;
	}

	if (glGetError() != GL_NO_ERROR) {
		glBindTexture(tex.target, currentBinding);
		glDeleteTextures(1, &tex.id);
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	ApplyTextureParams(tex);
	glBindTexture(tex.target, currentBinding);

	if (query->params.fbo) {
		if (!FBO::IsSupported() || tex.target != GL_TEXTURE_2D) {
			glDeleteTextures(1, &tex.id);
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}

		const BoundFramebuffers previous;
		glGenFramebuffersEXT(1, &tex.fbo);
		glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, tex.fbo);

		if (query->params.fboDepth) {
			const GLint previousRenderbuffer = BoundRenderbuffer();
			glGenRenderbuffersEXT(1, &tex.fboDepth);
			glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, tex.fboDepth);
			const GLenum depthFormat = static_cast<GLenum>(CGlobalRendering::DepthBitsToFormat(globalRendering->supportDepthBufferBitDepth));
			glRenderbufferStorageEXT(GL_RENDERBUFFER_EXT, depthFormat, tex.xsize, tex.ysize);
			glFramebufferRenderbufferEXT(GL_FRAMEBUFFER_EXT, GL_DEPTH_ATTACHMENT_EXT, GL_RENDERBUFFER_EXT, tex.fboDepth);
			glBindRenderbufferEXT(GL_RENDERBUFFER_EXT, previousRenderbuffer);
		}

		glFramebufferTexture2DEXT(GL_FRAMEBUFFER_EXT, GL_COLOR_ATTACHMENT0_EXT, tex.target, tex.id, 0);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER_EXT) != GL_FRAMEBUFFER_COMPLETE_EXT) {
			DeleteNativeTexture(tex);
			previous.Restore();
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
		previous.Restore();
	}

	stringResult = "!native" + std::to_string(++nativeTextureCounter);
	nativeTextures[stringResult] = tex;
	result->value = stringResult.c_str();
}

static void DeleteTexture(const GfxTextureNameQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	const auto it = nativeTextures.find(query->name != nullptr ? query->name : "");
	if (it == nativeTextures.end()) {
		// not a texture made by CreateTexture: an image PreloadTexture decoded and nothing used
		result->value = query->name != nullptr && CNamedTextures::DropPreloaded(query->name);
		return;
	}

	DeleteNativeTexture(it->second);
	nativeTextures.erase(it);
	result->value = true;
}

static void DeleteTextureFBO(const GfxTextureNameQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	NativeTexture* tex = GetNativeTexture(query->name);
	if (tex == nullptr || !FBO::IsSupported())
		return;

	if (tex->fbo != 0)
		glDeleteFramebuffersEXT(1, &tex->fbo);
	if (tex->fboDepth != 0)
		glDeleteRenderbuffersEXT(1, &tex->fboDepth);

	tex->fbo = 0;
	tex->fboDepth = 0;
	result->value = true;
}

// Samplers of the units bound by BindDepthTexture, one a unit, made on first use.
static GLuint depthCompareSamplers[CGlobalRendering::MAX_TEXTURE_UNITS];

// The one body of BindTexture and BindDepthTexture. `depthCompare` binds the depth texture with
// hardware comparison (a sampler2DShadow reads it): a sampler object of the unit, taking the
// texture's own wrap, filter and border as they are at this bind, with LEQUAL comparison, so the
// texture's parameters stay the owner's and its filtering changes (the shadow presets') apply at
// the next bind.
static void BindTextureOnUnit(const char* name, int32_t texNum, bool enable, bool depthCompare, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	ResolvedTexture texture;
	GLuint sampler = 0;
	if (depthCompare && enable && !GLAD_GL_VERSION_3_3 && !GLAD_GL_ARB_sampler_objects) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	if (!enable && (name == nullptr || name[0] == '\0')) {
		// The unnamed disable is the equivalent of Lua's gl.Texture(false).
		texture.target = GL_TEXTURE_2D;
	} else if (!ResolveTexture(name, texture)) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (depthCompare && enable && texture.target != GL_TEXTURE_2D) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const bool switchUnit = texNum >= 0;
	if (switchUnit) {
		if (!IsValidTextureUnit(texNum)) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		glActiveTexture(GL_TEXTURE0 + texNum);
	}

	// Only 2D texturing uses the fixed-function enable state, matching LuaMatTexture.
	// Array and multisample targets are shader bindings, not glEnable capabilities.
	if (texture.target == GL_TEXTURE_2D)
		enable ? glEnable(texture.target) : glDisable(texture.target);
	glBindTexture(texture.target, enable ? texture.id : 0);

	GLint textureUnit = texNum;
	if (!switchUnit) {
		glGetIntegerv(GL_ACTIVE_TEXTURE, &textureUnit);
		textureUnit -= GL_TEXTURE0;
	}

	if (depthCompare && enable) {
		GLint depthBits = 0;
		glGetTexLevelParameteriv(texture.target, 0, GL_TEXTURE_DEPTH_SIZE, &depthBits);
		if (depthBits <= 0 || !IsValidTextureUnit(textureUnit)) {
			glBindTexture(texture.target, 0);
			if (switchUnit)
				glActiveTexture(GL_TEXTURE0);
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		GLuint& unitSampler = depthCompareSamplers[textureUnit];
		if (unitSampler == 0)
			glGenSamplers(1, &unitSampler);
		for (const GLenum param : {GL_TEXTURE_WRAP_S, GL_TEXTURE_WRAP_T, GL_TEXTURE_MIN_FILTER, GL_TEXTURE_MAG_FILTER}) {
			GLint value = 0;
			glGetTexParameteriv(texture.target, param, &value);
			glSamplerParameteri(unitSampler, param, value);
		}
		float border[4];
		glGetTexParameterfv(texture.target, GL_TEXTURE_BORDER_COLOR, border);
		glSamplerParameterfv(unitSampler, GL_TEXTURE_BORDER_COLOR, border);
		glSamplerParameteri(unitSampler, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
		glSamplerParameteri(unitSampler, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
		sampler = unitSampler;
	}

	// The comparison sampler belongs to the depth binding: any later bind of the unit (and the
	// disable) removes it. Leave units untouched if we never installed one.
	if (depthCompare || depthCompareUnits.any()) {
		if (IsValidTextureUnit(textureUnit) && (depthCompare || depthCompareUnits.test(textureUnit))) {
			glBindSampler(textureUnit, sampler);
			depthCompareUnits.set(textureUnit, sampler != 0);
		}
	}

	if (switchUnit)
		glActiveTexture(GL_TEXTURE0);

	result->value = true;
}

static void BindTexture(const GfxTextureBindQuery* query, GfxBoolResult* result)
{
	BindTextureOnUnit(query->name, query->texNum, query->enable, false, result);
}

static void BindDepthTexture(const GfxTextureBindQuery* query, GfxBoolResult* result)
{
	BindTextureOnUnit(query->name, query->texNum, query->enable, true, result);
}

static void TextureInfo(const GfxTextureNameQuery* query, GfxTextureInfoResult* result)
{
	result->error = nullptr;
	result->xsize = 0;
	result->ysize = 0;
	result->zsize = 0;
	result->id = 0;
	result->target = 0;
	result->fbo = 0;

	ResolvedTexture texture;
	if (!ResolveTexture(query->name, texture)) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	result->xsize = texture.xsize;
	result->ysize = texture.ysize;
	result->zsize = texture.zsize;
	result->id = texture.id;
	result->target = texture.target;
	result->fbo = texture.native != nullptr ? texture.native->fbo : 0;
}

static void PreloadTexture(const GfxTextureNameQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	// only a texture made from a file (a named texture, as ResolveTexture finds it) loads in the
	// background: native and atlas textures, and the engine's ('$'), models' ('%'), build
	// pictures' ('#') and Lua's ('!'), exist already or are made otherwise
	const char* name = query->name;
	if (name == nullptr || name[0] == '\0' || GetNativeTexture(name) != nullptr || GetNativeAtlas(name) != nullptr)
		return;

	switch (name[0]) {
		case '!': case '%': case '#': case '$': return;
		default: break;
	}

	result->value = CNamedTextures::Preload(name);
}

static void TexturePreloadState(const GfxTextureNameQuery* query, GfxTexturePreloadStateResult* result)
{
	result->error = nullptr;
	result->pending = false;
	result->ready = false;
	result->loaded = false;
	if (query->name == nullptr)
		return;

	switch (CNamedTextures::GetPreloadState(query->name)) {
		case CNamedTextures::PreloadState::Pending: result->pending = true; break;
		case CNamedTextures::PreloadState::Ready:   result->ready   = true; break;
		case CNamedTextures::PreloadState::Loaded:  result->loaded  = true; break;
		case CNamedTextures::PreloadState::None:    break;
	}
}

static void GetEngineTextureNames(const GfxEmptyQuery*, GfxEngineTextureNamesResult* result)
{
	static thread_local std::vector<const char*> names;
	const auto& source = LuaOpenGLUtils::GetEngineTextureNames();
	names.clear();
	names.reserve(source.size());
	for (const std::string& name: source)
		names.push_back(name.c_str());
	if (infoTextureHandler != nullptr) {
		// Named info textures are resolved by the same parser as Lua's
		// `$info_<mode>`/`$extra_<mode>` syntax.  Report only modes the
		// running map actually provides.
		static thread_local std::vector<std::string> dynamicNames;
		dynamicNames.clear();
		for (const std::string& mode: infoTextureHandler->GetModes()) {
			dynamicNames.push_back("$info_" + mode);
			dynamicNames.push_back("$extra_" + mode);
		}
		for (const std::string& name: dynamicNames)
			names.push_back(name.c_str());
	}
	result->error = nullptr;
	result->names = names.data();
	result->count = uint32_t(names.size());
}

static void GetConsoleCommands(const GfxEmptyQuery*, GfxConsoleCommandsResult* result)
{
	static thread_local std::vector<GfxConsoleCommandEntry> commands;
	commands.clear();
	if (syncedGameCommands == nullptr || unsyncedGameCommands == nullptr) {
		result->error = &NOT_READY_ERROR;
		result->entries = nullptr;
		result->count = 0;
		return;
	}
	const auto append = [](const auto& executors) {
		for (const auto& pair: executors) {
			const auto* executor = pair.second;
			commands.push_back({
				.command = executor->GetCommand().c_str(),
				.description = executor->GetDescription().c_str(),
				.synced = executor->IsSynced(),
				.cheat = executor->IsCheatRequired(),
			});
		}
	};
	append(syncedGameCommands->GetSortedActionExecutors());
	append(unsyncedGameCommands->GetSortedActionExecutors());
	result->error = nullptr;
	result->entries = commands.data();
	result->count = uint32_t(commands.size());
}

static void ChangeTextureParams(const GfxChangeTextureParamsQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	NativeTexture* tex = GetNativeTexture(query->name);
	if (tex == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (tex->target == GL_TEXTURE_2D_MULTISAMPLE) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	tex->minFilter = query->params.minFilter != 0 ? query->params.minFilter : tex->minFilter;
	tex->magFilter = query->params.magFilter != 0 ? query->params.magFilter : tex->magFilter;
	tex->wrapS = query->params.wrapS != 0 ? query->params.wrapS : tex->wrapS;
	tex->wrapT = query->params.wrapT != 0 ? query->params.wrapT : tex->wrapT;
	tex->wrapR = query->params.wrapR != 0 ? query->params.wrapR : tex->wrapR;
	tex->compareFunc = query->params.compareFunc;
	tex->lodBias = query->params.lodBias;
	tex->aniso = query->params.aniso;

	auto bind = GL::TexBind(tex->target, tex->id);
	ApplyTextureParams(*tex);
}

static void CopyToTexture(const GfxCopyToTextureQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	NativeTexture* tex = GetNativeTexture(query->name);
	if (tex == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (tex->target == GL_TEXTURE_2D_MULTISAMPLE) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	glBindTexture(tex->target, tex->id);
	glEnable(tex->target);
	glCopyTexSubImage2D(query->target != 0 ? query->target : tex->target, query->level, query->xoff, query->yoff, query->x, query->y, query->width, query->height);
	if (tex->target != GL_TEXTURE_2D)
		glDisable(tex->target);
}

static bool IsCubeMapFace(GLenum target)
{
	return target >= GL_TEXTURE_CUBE_MAP_POSITIVE_X && target <= GL_TEXTURE_CUBE_MAP_NEGATIVE_Z;
}

static uint32_t PixelFormatComponentCount(GLenum format)
{
	switch (format) {
		case GL_RED:  return 1;
		case GL_RG:   return 2;
		case GL_RGB:  return 3;
		case GL_RGBA: return 4;
		default:      return 0;
	}
}

static uint32_t PixelTypeSize(GLenum type)
{
	switch (type) {
		case GL_BYTE:
		case GL_UNSIGNED_BYTE:
			return 1;
		case GL_SHORT:
		case GL_UNSIGNED_SHORT:
		case GL_HALF_FLOAT:
			return 2;
		case GL_INT:
		case GL_UNSIGNED_INT:
		case GL_FLOAT:
			return 4;
		default:
			return 0;
	}
}

static bool CheckedMultiply(uint64_t& value, uint64_t factor)
{
	if (factor != 0 && value > std::numeric_limits<uint64_t>::max() / factor)
		return false;

	value *= factor;
	return true;
}

static void UploadTexture(const GfxUploadTextureQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	NativeTexture* tex = GetNativeTexture(query->name);
	if (tex == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (query->level < 0 || query->xoff < 0 || query->yoff < 0 || query->zoff < 0 ||
	    query->width <= 0 || query->height <= 0 || query->depth <= 0 ||
	    tex->target == GL_TEXTURE_2D_MULTISAMPLE) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLenum uploadTarget = tex->target;
	if (tex->target == GL_TEXTURE_CUBE_MAP) {
		if (!IsCubeMapFace(query->target)) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		uploadTarget = query->target;
	} else if (query->target != 0 && query->target != tex->target) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	switch (tex->target) {
		case GL_TEXTURE_1D:
			if (query->yoff != 0 || query->zoff != 0 || query->height != 1 || query->depth != 1) {
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
			break;
		case GL_TEXTURE_2D:
		case GL_TEXTURE_CUBE_MAP:
			if (query->zoff != 0 || query->depth != 1) {
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
			break;
		case GL_TEXTURE_2D_ARRAY:
		case GL_TEXTURE_3D:
			break;
		default:
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
	}

	const uint32_t componentCount = PixelFormatComponentCount(query->format);
	const uint32_t componentSize = PixelTypeSize(query->pixelType);
	uint64_t requiredSize = static_cast<uint64_t>(query->width);
	if (componentCount == 0 || componentSize == 0 ||
	    !CheckedMultiply(requiredSize, query->height) ||
	    !CheckedMultiply(requiredSize, query->depth) ||
	    !CheckedMultiply(requiredSize, componentCount) ||
	    !CheckedMultiply(requiredSize, componentSize) ||
	    requiredSize > std::numeric_limits<uint32_t>::max() ||
	    requiredSize != query->dataSize || query->data == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLenum bindingQuery = GL::GetBindingQueryFromTarget(tex->target);
	if (bindingQuery == 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLint previousBinding = 0;
	GLint previousUnpackBuffer = 0;
	GLint previousAlignment = 0;
	GLint previousRowLength = 0;
	GLint previousImageHeight = 0;
	GLint previousSkipPixels = 0;
	GLint previousSkipRows = 0;
	GLint previousSkipImages = 0;
	GLint previousSwapBytes = 0;
	GLint previousLsbFirst = 0;
	glGetIntegerv(bindingQuery, &previousBinding);
	glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING, &previousUnpackBuffer);
	glGetIntegerv(GL_UNPACK_ALIGNMENT, &previousAlignment);
	glGetIntegerv(GL_UNPACK_ROW_LENGTH, &previousRowLength);
	glGetIntegerv(GL_UNPACK_IMAGE_HEIGHT, &previousImageHeight);
	glGetIntegerv(GL_UNPACK_SKIP_PIXELS, &previousSkipPixels);
	glGetIntegerv(GL_UNPACK_SKIP_ROWS, &previousSkipRows);
	glGetIntegerv(GL_UNPACK_SKIP_IMAGES, &previousSkipImages);
	glGetIntegerv(GL_UNPACK_SWAP_BYTES, &previousSwapBytes);
	glGetIntegerv(GL_UNPACK_LSB_FIRST, &previousLsbFirst);

	auto restoreState = [&]() {
		glBindTexture(tex->target, previousBinding);
		glBindBuffer(GL_PIXEL_UNPACK_BUFFER, previousUnpackBuffer);
		glPixelStorei(GL_UNPACK_ALIGNMENT, previousAlignment);
		glPixelStorei(GL_UNPACK_ROW_LENGTH, previousRowLength);
		glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, previousImageHeight);
		glPixelStorei(GL_UNPACK_SKIP_PIXELS, previousSkipPixels);
		glPixelStorei(GL_UNPACK_SKIP_ROWS, previousSkipRows);
		glPixelStorei(GL_UNPACK_SKIP_IMAGES, previousSkipImages);
		glPixelStorei(GL_UNPACK_SWAP_BYTES, previousSwapBytes);
		glPixelStorei(GL_UNPACK_LSB_FIRST, previousLsbFirst);
	};

	glClearErrors("NativeGfx", __func__, globalRendering != nullptr && globalRendering->glDebugErrors);
	glBindTexture(tex->target, tex->id);
	glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
	glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
	glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
	glPixelStorei(GL_UNPACK_IMAGE_HEIGHT, 0);
	glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
	glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
	glPixelStorei(GL_UNPACK_SKIP_IMAGES, 0);
	glPixelStorei(GL_UNPACK_SWAP_BYTES, GL_FALSE);
	glPixelStorei(GL_UNPACK_LSB_FIRST, GL_FALSE);

	GLint levelWidth = 0;
	GLint levelHeight = 1;
	GLint levelDepth = 1;
	glGetTexLevelParameteriv(uploadTarget, query->level, GL_TEXTURE_WIDTH, &levelWidth);
	if (tex->target != GL_TEXTURE_1D)
		glGetTexLevelParameteriv(uploadTarget, query->level, GL_TEXTURE_HEIGHT, &levelHeight);
	if (tex->target == GL_TEXTURE_2D_ARRAY || tex->target == GL_TEXTURE_3D)
		glGetTexLevelParameteriv(uploadTarget, query->level, GL_TEXTURE_DEPTH, &levelDepth);

	const bool inBounds = levelWidth > 0 && levelHeight > 0 && levelDepth > 0 &&
		static_cast<int64_t>(query->xoff) + query->width <= levelWidth &&
		static_cast<int64_t>(query->yoff) + query->height <= levelHeight &&
		static_cast<int64_t>(query->zoff) + query->depth <= levelDepth;
	if (!inBounds || glGetError() != GL_NO_ERROR) {
		restoreState();
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	switch (tex->target) {
		case GL_TEXTURE_1D:
			glTexSubImage1D(uploadTarget, query->level, query->xoff, query->width, query->format, query->pixelType, query->data);
			break;
		case GL_TEXTURE_2D:
		case GL_TEXTURE_CUBE_MAP:
			glTexSubImage2D(uploadTarget, query->level, query->xoff, query->yoff, query->width, query->height, query->format, query->pixelType, query->data);
			break;
		case GL_TEXTURE_2D_ARRAY:
		case GL_TEXTURE_3D:
			glTexSubImage3D(uploadTarget, query->level, query->xoff, query->yoff, query->zoff, query->width, query->height, query->depth, query->format, query->pixelType, query->data);
			break;
	}

	const GLenum uploadError = glGetError();
	restoreState();
	if (uploadError != GL_NO_ERROR)
		result->error = &OPERATION_FAILED_ERROR;
}

static void GenerateMipmap(const GfxTextureNameQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	NativeTexture* tex = GetNativeTexture(query->name);
	if (tex == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (tex->target == GL_TEXTURE_2D_MULTISAMPLE) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	auto bind = GL::TexBind(tex->target, tex->id);
	glGenerateMipmapEXT(tex->target);
}

static void BindImageTexture(const GfxBindImageTextureQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	GLint maxUnit = 0;
	glGetIntegerv(GL_MAX_IMAGE_UNITS, &maxUnit);
	if (maxUnit <= 0 || query->unit >= static_cast<uint32_t>(maxUnit)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLuint texID = 0;
	if (query->name != nullptr && query->name[0] != '\0') {
		ResolvedTexture texture;
		if (!ResolveTexture(query->name, texture)) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}
		texID = texture.id;
	}

	glBindImageTexture(query->unit, texID, query->level, query->layered ? GL_TRUE : GL_FALSE, query->layer, query->access != 0 ? query->access : GL_READ_WRITE, query->format);
}

static void ReadPixels(const GfxReadPixelsQuery* query, GfxReadPixelsResult* result)
{
	result->error = nullptr;
	result->values = nullptr;
	result->count = 0;
	result->components = 0;

	if (query->width <= 0 || query->height <= 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	int components = 4;
	switch (query->format) {
		case GL_RED:
		case GL_GREEN:
		case GL_BLUE:
		case GL_ALPHA:
		case GL_DEPTH_COMPONENT:
			components = 1;
			break;
		case GL_RG:
			components = 2;
			break;
		case GL_RGB:
		case GL_BGR:
			components = 3;
			break;
		case GL_RGBA:
		case GL_BGRA:
		default:
			components = 4;
			break;
	}

	readPixelsResult.resize(static_cast<size_t>(query->width) * query->height * components);
	glReadPixels(query->x, query->y, query->width, query->height, query->format != 0 ? query->format : GL_RGBA, GL_FLOAT, readPixelsResult.data());
	result->values = readPixelsResult.data();
	result->count = readPixelsResult.size();
	result->components = components;
}

static void CreateRBO(const GfxRBOCreateQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;

	if (!FBO::IsSupported() || query->xsize <= 0 || query->ysize <= 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	NativeRBO rbo;
	rbo.target = query->target != 0 ? query->target : GL_RENDERBUFFER_EXT;
	rbo.format = query->format != 0 ? query->format : GL_RGBA8;
	rbo.xsize = query->xsize;
	rbo.ysize = query->ysize;
	rbo.samples = std::max(query->samples, 0);

	const GLint previousRenderbuffer = BoundRenderbuffer();
	glGenRenderbuffersEXT(1, &rbo.id);
	glBindRenderbufferEXT(rbo.target, rbo.id);
	if (rbo.samples > 1)
		glRenderbufferStorageMultisampleEXT(rbo.target, rbo.samples, rbo.format, rbo.xsize, rbo.ysize);
	else
		glRenderbufferStorageEXT(rbo.target, rbo.format, rbo.xsize, rbo.ysize);
	glBindRenderbufferEXT(rbo.target, previousRenderbuffer);

	if (rbo.id == 0) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	const uint32_t rboID = ++nativeRBOCounter;
	nativeRBOs[rboID] = rbo;
	result->value = rboID;
}

static void DeleteRBO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const auto it = nativeRBOs.find(query->value);
	if (it == nativeRBOs.end())
		return;

	glDeleteRenderbuffersEXT(1, &it->second.id);
	nativeRBOs.erase(it);
}

static void GetRBOInfo(const GfxRBOInfoQuery* query, GfxRBOInfoResult* result)
{
	result->error = nullptr;
	result->valid = false;
	result->target = 0;
	result->format = 0;
	result->xsize = 0;
	result->ysize = 0;
	result->samples = 0;

	const auto it = nativeRBOs.find(query->rboID);
	if (it == nativeRBOs.end())
		return;

	const NativeRBO& rbo = it->second;
	result->valid = glIsRenderbufferEXT(rbo.id) == GL_TRUE;
	result->target = rbo.target;
	result->format = rbo.format;
	result->xsize = rbo.xsize;
	result->ysize = rbo.ysize;
	result->samples = rbo.samples;
}

static void CreateFBO(const GfxFBOCreateQuery* query, GfxFBOResult* result)
{
	result->error = nullptr;
	result->fboID = 0;
	result->rawID = 0;

	if (!FBO::IsSupported()) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	NativeFBO fbo;
	fbo.target = query->target != 0 ? query->target : GL_FRAMEBUFFER_EXT;

	if (!IsFramebufferTarget(fbo.target)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glGenFramebuffersEXT(1, &fbo.id);
	// for drawing and reading: the draw buffers belong to one binding, the read buffer to the other
	glBindFramebufferEXT(GL_FRAMEBUFFER, fbo.id);

	for (uint32_t i = 0; i < query->attachmentCount; ++i) {
		const GfxFBOAttachment& attachment = query->attachments[i];
		if (attachment.useRBO) {
			NativeRBO* rbo = GetNativeRBO(attachment.rboID);
			if (rbo == nullptr) {
				previous.Restore();
				glDeleteFramebuffersEXT(1, &fbo.id);
				result->error = &NOT_FOUND_ERROR;
				return;
			}

			glFramebufferRenderbufferEXT(fbo.target, attachment.attachment, rbo->target, rbo->id);
			fbo.xsize = std::max(fbo.xsize, rbo->xsize);
			fbo.ysize = std::max(fbo.ysize, rbo->ysize);
			continue;
		}

		NativeTexture* tex = GetNativeTexture(attachment.textureName);
		if (tex == nullptr) {
			previous.Restore();
			glDeleteFramebuffersEXT(1, &fbo.id);
			result->error = &NOT_FOUND_ERROR;
			return;
		}

		const GLenum texTarget = attachment.textureTarget != 0 ? attachment.textureTarget : tex->target;
		glFramebufferTexture2DEXT(fbo.target, attachment.attachment, texTarget, tex->id, attachment.mipLevel);
		fbo.xsize = std::max(fbo.xsize, tex->xsize);
		fbo.ysize = std::max(fbo.ysize, tex->ysize);
	}

	if (query->drawBuffers != nullptr && query->drawBufferCount > 0)
		glDrawBuffers(query->drawBufferCount, query->drawBuffers);
	if (query->readBuffer != 0)
		glReadBuffer(query->readBuffer);

	previous.Restore();

	if (fbo.id == 0) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	const uint32_t fboID = ++nativeFBOCounter;
	result->fboID = fboID;
	result->rawID = fbo.id;
	nativeFBOs[fboID] = fbo;
}

static bool AttachNativeFBOObject(NativeFBO& fbo, const GfxFBOAttachmentQuery& query)
{
	if (query.attachment == 0)
		return false;

	if (query.useRBO) {
		NativeRBO* rbo = GetNativeRBO(query.rboID);
		if (rbo == nullptr)
			return false;

		const GLenum target = query.textureTarget != 0 ? query.textureTarget : rbo->target;
		glFramebufferRenderbufferEXT(fbo.target, query.attachment, target, rbo->id);
		fbo.xsize = rbo->xsize;
		fbo.ysize = rbo->ysize;
		return true;
	}

	if (query.textureName == nullptr || query.textureName[0] == '\0') {
		glFramebufferTexture2DEXT(fbo.target, query.attachment, GL_TEXTURE_2D, 0, 0);
		glFramebufferRenderbufferEXT(fbo.target, query.attachment, GL_RENDERBUFFER_EXT, 0);
		return true;
	}

	ResolvedTexture texture;
	if (!ResolveTexture(query.textureName, texture))
		return false;

	const GLenum target = query.textureTarget != 0 ? query.textureTarget : texture.target;
	switch (target) {
		case GL_TEXTURE_1D:
			glFramebufferTexture1DEXT(fbo.target, query.attachment, target, texture.id, query.mipLevel);
			break;
		case GL_TEXTURE_2D:
			glFramebufferTexture2DEXT(fbo.target, query.attachment, target, texture.id, query.mipLevel);
			break;
		case GL_TEXTURE_2D_MULTISAMPLE:
			glFramebufferTexture2DEXT(fbo.target, query.attachment, target, texture.id, 0);
			break;
		case GL_TEXTURE_2D_ARRAY:
		case GL_TEXTURE_CUBE_MAP:
		case GL_TEXTURE_3D:
			if (!GLAD_GL_VERSION_3_2)
				return false;
			glFramebufferTexture(fbo.target, query.attachment, texture.id, query.mipLevel);
			break;
		default:
			return false;
	}

	fbo.xsize = texture.xsize;
	fbo.ysize = texture.ysize;
	return true;
}

static void SetFBOAttachment(const GfxFBOAttachmentQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeFBO* fbo = GetNativeFBO(query->fboID);
	if (fbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glBindFramebufferEXT(GL_FRAMEBUFFER, fbo->id);
	const bool success = AttachNativeFBOObject(*fbo, *query);
	previous.Restore();
	if (!success)
		result->error = &INVALID_ARGUMENT_ERROR;
}

static void SetFBODrawBuffers(const GfxFBODrawBuffersQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeFBO* fbo = GetNativeFBO(query->fboID);
	if (fbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!GLAD_GL_ARB_draw_buffers || query->buffers == nullptr || query->bufferCount == 0 || query->bufferCount > 32) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glBindFramebufferEXT(GL_FRAMEBUFFER, fbo->id);
	glDrawBuffers(query->bufferCount, query->buffers);
	previous.Restore();
}

static void SetFBOReadBuffer(const GfxFBOReadBufferQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeFBO* fbo = GetNativeFBO(query->fboID);
	if (fbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glBindFramebufferEXT(GL_FRAMEBUFFER, fbo->id);
	glReadBuffer(query->buffer);
	previous.Restore();
}

static void DeleteFBO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const auto it = nativeFBOs.find(query->value);
	if (it == nativeFBOs.end())
		return;

	glDeleteFramebuffersEXT(1, &it->second.id);
	nativeFBOs.erase(it);
}

static void IsValidFBO(const GfxFBOQuery* query, GfxFBOStatusResult* result)
{
	result->error = nullptr;
	result->valid = false;
	result->status = 0;

	NativeFBO* fbo = GetNativeFBO(query->fboID);
	if (fbo == nullptr)
		return;

	const GLenum target = query->target != 0 ? query->target : fbo->target;
	if (!IsFramebufferTarget(target)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glBindFramebufferEXT(target, fbo->id);
	result->status = glCheckFramebufferStatus(target);
	result->valid = (result->status == GL_FRAMEBUFFER_COMPLETE_EXT);
	previous.Restore();
}

static void ActiveFBO(const GfxActiveFBOQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	NativeFBO* fbo = GetNativeFBO(query->fboID);
	if (fbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLenum target = query->target != 0 ? query->target : fbo->target;
	if (!IsFramebufferTarget(target)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glPushAttrib(GL_VIEWPORT_BIT);
	if (fbo->xsize > 0 && fbo->ysize > 0)
		glViewport(0, 0, fbo->xsize, fbo->ysize);
	std::optional<IdentityMatrices> matrices;
	if (query->identities)
		matrices.emplace();

	// the callback may delete this framebuffer
	glBindFramebufferEXT(target, fbo->id);
	query->callback(query->userData);
	previous.Restore();

	if (matrices)
		matrices->Restore();
	glPopAttrib();
}

static void RawBindFBO(const GfxRawBindFBOQuery* query, GfxRawBindFBOResult* result)
{
	result->error = nullptr;
	result->previouslyBoundRawFboID = 0;
	result->hasPrevious = false;

	const GLenum target = query->target != 0 ? query->target : GL_FRAMEBUFFER_EXT;
	if (query->bindDefault) {
		glBindFramebufferEXT(target, query->rawFboID);
		return;
	}

	NativeFBO* fbo = GetNativeFBO(query->fboID);
	if (fbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	result->previouslyBoundRawFboID = (target == GL_READ_FRAMEBUFFER) ? previous.read : previous.draw;
	result->hasPrevious = true;
	glBindFramebufferEXT(target, fbo->id);
}

static void BlitFBO(const GfxBlitFBOQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const NativeFBO* src = (query->srcFBOID == 0) ? nullptr : GetNativeFBO(query->srcFBOID);
	const NativeFBO* dst = (query->dstFBOID == 0) ? nullptr : GetNativeFBO(query->dstFBOID);
	if ((query->srcFBOID != 0 && src == nullptr) || (query->dstFBOID != 0 && dst == nullptr)) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glBindFramebufferEXT(GL_READ_FRAMEBUFFER_EXT, src != nullptr ? src->id : 0);
	glBindFramebufferEXT(GL_DRAW_FRAMEBUFFER_EXT, dst != nullptr ? dst->id : 0);
	glBlitFramebufferEXT(query->x0Src, query->y0Src, query->x1Src, query->y1Src, query->x0Dst, query->y0Dst, query->x1Dst, query->y1Dst, query->mask != 0 ? query->mask : GL_COLOR_BUFFER_BIT, query->filter != 0 ? query->filter : GL_NEAREST);
	previous.Restore();
}

static void ClearAttachmentFBO(const GfxClearAttachmentFBOQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;
	if (!GLAD_GL_VERSION_3_0 || query->count > 4) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	GLenum bindingQuery;
	switch (query->target) {
		case GL_READ_FRAMEBUFFER: bindingQuery = GL_READ_FRAMEBUFFER_BINDING; break;
		case GL_DRAW_FRAMEBUFFER: case GL_FRAMEBUFFER: bindingQuery = GL_DRAW_FRAMEBUFFER_BINDING; break;
		default: result->error = &INVALID_ARGUMENT_ERROR; return;
	}
	GLint framebuffer = 0;
	glGetIntegerv(bindingQuery, &framebuffer);
	if (framebuffer == 0)
		return;
	GLenum attachment = query->attachment;
	GLenum bufferType = GL_COLOR;
	GLint drawBuffer = 0;
	if (attachment == GL_DEPTH || attachment == GL_DEPTH_ATTACHMENT) {
		attachment = GL_DEPTH_ATTACHMENT;
		bufferType = GL_DEPTH;
	} else if (attachment == GL_STENCIL || attachment == GL_STENCIL_ATTACHMENT) {
		attachment = GL_STENCIL_ATTACHMENT;
		bufferType = GL_STENCIL;
	} else if (attachment >= GL_COLOR_ATTACHMENT0 && attachment <= GL_COLOR_ATTACHMENT15) {
		drawBuffer = attachment - GL_COLOR_ATTACHMENT0;
	} else {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	GLint objectType = GL_NONE;
	glGetFramebufferAttachmentParameteriv(query->target, attachment, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &objectType);
	if (objectType == GL_NONE || objectType == GL_FRAMEBUFFER_DEFAULT)
		return;
	GLint componentType = 0;
	glGetFramebufferAttachmentParameteriv(query->target, attachment, GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE, &componentType);
	if (componentType != GL_INT && componentType != GL_UNSIGNED_INT && componentType != GL_FLOAT &&
		componentType != GL_SIGNED_NORMALIZED && componentType != GL_UNSIGNED_NORMALIZED) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	float values[4] = {};
	for (uint32_t i = 0; i < query->count; ++i) values[i] = query->values[i];
	if (bufferType == GL_STENCIL || componentType == GL_INT || componentType == GL_UNSIGNED_INT) {
		const bool isUnsigned = bufferType != GL_STENCIL && componentType == GL_UNSIGNED_INT;
		const double low = isUnsigned ? 0.0 : double(std::numeric_limits<GLint>::min());
		const double high = isUnsigned ? double(std::numeric_limits<GLuint>::max()) : double(std::numeric_limits<GLint>::max());
		for (const float value: values) {
			if (!std::isfinite(value) || double(value) < low || double(value) > high) {
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
		}
	}
	// ClearBuffer always operates on DRAW, even if the caller selected READ.
	// Bind the requested object temporarily so a read-only binding never causes
	// us to clear the default framebuffer or an unrelated draw framebuffer.
	GLint previousDraw = 0;
	glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &previousDraw);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
	if (bufferType == GL_STENCIL || componentType == GL_INT) {
		GLint integers[4] = {};
		for (int i = 0; i < 4; ++i) integers[i] = values[i];
		glClearBufferiv(bufferType, drawBuffer, integers);
	} else if (componentType == GL_UNSIGNED_INT) {
		GLuint integers[4] = {};
		for (int i = 0; i < 4; ++i) integers[i] = values[i];
		glClearBufferuiv(bufferType, drawBuffer, integers);
	} else {
		glClearBufferfv(bufferType, drawBuffer, values);
	}
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, previousDraw);
	result->value = true;
}

static void GetVAO(const GfxEmptyQuery*, GfxVAOResult* result)
{
	result->error = nullptr;
	result->vaoID = 0;
	result->rawID = 0;

	if (!GLAD_GL_ARB_vertex_array_object || !GLAD_GL_ARB_vertex_buffer_object || !GLAD_GL_ARB_instanced_arrays || !GLAD_GL_ARB_draw_elements_base_vertex || !GLAD_GL_ARB_multi_draw_indirect) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	GLuint vao = 0;
	auto vaoObject = std::make_unique<VAO>();
	vao = vaoObject->GetId();
	if (vao == 0) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	const uint32_t vaoID = ++nativeVAOCounter;
	NativeVAO native;
	native.vao = std::move(vaoObject);
	native.rawID = vao;
	nativeVAOs[vaoID] = std::move(native);
	result->vaoID = vaoID;
	result->rawID = vao;
}

static void DeleteVAO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const auto it = nativeVAOs.find(query->value);
	if (it == nativeVAOs.end())
		return;

	nativeVAOs.erase(it);
}

static void GetVBO(const GfxVBOQuery* query, GfxVBOResult* result)
{
	result->error = nullptr;
	result->vboID = 0;
	result->rawID = 0;
	result->target = query->target != 0 ? query->target : GL_ARRAY_BUFFER;

	if (!GLAD_GL_ARB_vertex_buffer_object) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	switch (result->target) {
		case GL_ARRAY_BUFFER:
		case GL_ELEMENT_ARRAY_BUFFER:
		case GL_UNIFORM_BUFFER:
		case GL_SHADER_STORAGE_BUFFER:
			break;
		default:
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
	}

	auto vboObject = std::make_unique<VBO>(result->target, false);
	const GLuint vbo = vboObject->GetId();
	if (vbo == 0) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	const uint32_t vboID = ++nativeVBOCounter;
	NativeVBO native;
	native.owned = std::move(vboObject);
	native.vbo = native.owned.get();
	native.rawID = vbo;
	native.target = result->target;
	native.freqUpdated = query->freqUpdated;
	nativeVBOs[vboID] = std::move(native);
	result->vboID = vboID;
	result->rawID = vbo;
}

static void DeleteVBO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const auto it = nativeVBOs.find(query->value);
	if (it == nativeVBOs.end())
		return;

	nativeVBOs.erase(it);
}

static bool IsNativeVBOTypeValid(GLenum target, GLenum type)
{
	if (target == GL_ARRAY_BUFFER) {
		switch (type) {
			case GL_BYTE:
			case GL_UNSIGNED_BYTE:
			case GL_SHORT:
			case GL_UNSIGNED_SHORT:
			case GL_INT:
			case GL_UNSIGNED_INT:
			case GL_FLOAT:
				return true;
			default:
				return false;
		}
	}

	if (target == GL_UNIFORM_BUFFER || target == GL_SHADER_STORAGE_BUFFER) {
		switch (type) {
			case GL_FLOAT_VEC4:
			case GL_INT_VEC4:
			case GL_UNSIGNED_INT_VEC4:
			case GL_FLOAT_MAT4:
				return true;
			default:
				return false;
		}
	}

	return false;
}

static bool GetNativeVBOTypeLayout(GLenum target, GLenum type, GLint size, GLsizei& alignment, GLsizei& sizeInBytes)
{
	if (target == GL_ARRAY_BUFFER) {
		switch (type) {
			case GL_BYTE:
			case GL_UNSIGNED_BYTE: alignment = 1; sizeInBytes = 1; break;
			case GL_SHORT:
			case GL_UNSIGNED_SHORT: alignment = 2; sizeInBytes = 2; break;
			case GL_INT:
			case GL_UNSIGNED_INT:
			case GL_FLOAT: alignment = 4; sizeInBytes = 4; break;
			default: return false;
		}
		sizeInBytes *= size;
		return true;
	}

	if (target != GL_UNIFORM_BUFFER && target != GL_SHADER_STORAGE_BUFFER)
		return false;

	switch (type) {
		case GL_FLOAT_VEC4:
		case GL_INT_VEC4:
		case GL_UNSIGNED_INT_VEC4:
			alignment = 16;
			sizeInBytes = 16;
			break;
		case GL_FLOAT_MAT4:
			alignment = 16;
			sizeInBytes = 64;
			break;
		default:
			return false;
	}

	if (size > 1) {
		alignment = 16;
		sizeInBytes += (size - 1) * alignment;
	}
	return true;
}

static uint32_t AlignNativeVBO(uint32_t value, uint32_t alignment)
{
	return (value + alignment - 1u) / alignment * alignment;
}

static bool AddNativeVBOAttribute(NativeVBO& vbo, const GfxVBOAttributeOptions& option, uint32_t maxAttributes)
{
	if (option.id < 0 || static_cast<uint32_t>(option.id) >= maxAttributes)
		return false;
	if (std::any_of(vbo.attributes.begin(), vbo.attributes.end(), [&](const NativeVBOAttribute& attr) { return attr.id == option.id; }))
		return false;

	const GLenum type = option.type;
	const GLint size = option.size;
	if (!IsNativeVBOTypeValid(vbo.target, type))
		return false;
	if (size <= 0 || (vbo.target == GL_ARRAY_BUFFER && size > 4) || (vbo.target != GL_ARRAY_BUFFER && size > (1 << 12)))
		return false;

	GLsizei alignment = 0;
	GLsizei sizeInBytes = 0;
	if (!GetNativeVBOTypeLayout(vbo.target, type, size, alignment, sizeInBytes))
		return false;

	uint32_t nextPointer = vbo.elemSizeInBytes;
	const uint32_t pointer = AlignNativeVBO(nextPointer, alignment);
	// No buffer holds a larger element, and past this the sum would wrap.
	if (pointer + sizeInBytes > static_cast<uint32_t>(std::numeric_limits<int32_t>::max()))
		return false;
	vbo.elemSizeInBytes = pointer + sizeInBytes;
	vbo.attributes.push_back({
		.id = option.id,
		.type = type,
		.size = size,
		.normalized = static_cast<GLboolean>(option.normalized ? GL_TRUE : GL_FALSE),
		.pointer = static_cast<GLsizei>(pointer),
		.typeSizeInBytes = sizeInBytes / size,
		.strideSizeInBytes = sizeInBytes,
	});
	return true;
}

// The largest buffer DefineVBO makes for `target`. A uniform buffer stays within 16 KiB, the
// size every GL 3.1 driver takes as one block (GL_MAX_UNIFORM_BLOCK_SIZE's minimum). A shader
// storage buffer is bound whole as one block, so it takes what the driver takes as one:
// GL_MAX_SHADER_STORAGE_BLOCK_SIZE, which a module reads with GetNumber (16 MiB at least, 2 GiB on
// common desktop drivers). Any buffer stays within INT32_MAX bytes, which every offset and size
// this API takes can address. (Lua's VBOs keep their own 16 MiB sanity limit; these sizes were
// copied from it before and refused every larger storage buffer the driver allowed.)
static uint64_t NativeVBOMaxBytes(GLenum target)
{
	constexpr uint64_t addressable = std::numeric_limits<int32_t>::max();
	if (target == GL_UNIFORM_BUFFER)
		return 0x4000u;
	if (target == GL_SHADER_STORAGE_BUFFER && globalRendering != nullptr && globalRendering->glslMaxStorageBufferSize > 0)
		return std::min<uint64_t>(addressable, static_cast<uint64_t>(globalRendering->glslMaxStorageBufferSize));
	return addressable;
}

static void SetNativeModelVBOAttributes(NativeVBO& vbo)
{
	vbo.attributes.clear();
	vbo.elemSizeInBytes = 0;
	if (vbo.target == GL_ARRAY_BUFFER) {
		vbo.attributes = {
			{0, GL_FLOAT, 3, GL_FALSE, static_cast<GLsizei>(offsetof(SVertexData, pos)), sizeof(float), 3 * sizeof(float)},
			{1, GL_FLOAT, 3, GL_FALSE, static_cast<GLsizei>(offsetof(SVertexData, normal)), sizeof(float), 3 * sizeof(float)},
			{2, GL_FLOAT, 3, GL_FALSE, static_cast<GLsizei>(offsetof(SVertexData, sTangent)), sizeof(float), 3 * sizeof(float)},
			{3, GL_FLOAT, 3, GL_FALSE, static_cast<GLsizei>(offsetof(SVertexData, tTangent)), sizeof(float), 3 * sizeof(float)},
			{4, GL_FLOAT, 4, GL_FALSE, static_cast<GLsizei>(offsetof(SVertexData, texCoords)), sizeof(float), 4 * sizeof(float)},
			{5, GL_UNSIGNED_INT, 3, GL_FALSE, static_cast<GLsizei>(offsetof(SVertexData, boneIDsLow)), sizeof(uint32_t), 3 * sizeof(uint32_t)},
		};
		vbo.elemSizeInBytes = sizeof(SVertexData);
		vbo.elementsCount = S3DModelVAO::GetInstance().GetVertElemCount();
	} else {
		vbo.attributes = {
			{0, GL_UNSIGNED_INT, 1, GL_FALSE, 0, sizeof(uint32_t), sizeof(uint32_t)},
		};
		vbo.elemSizeInBytes = sizeof(uint32_t);
		vbo.elementsCount = S3DModelVAO::GetInstance().GetIndxElemCount();
		vbo.primitiveRestartIndex = 0xffffff;
	}
	vbo.bufferSizeInBytes = static_cast<uint32_t>(vbo.vbo->GetSize());
	vbo.shadow.clear();
	vbo.defined = true;
}

static void DefineVBO(const GfxVBODefineQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr || vbo->defined || query->elementsCount <= 0) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}

	if (query->elementArray != (vbo->target == GL_ELEMENT_ARRAY_BUFFER)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	vbo->elementsCount = query->elementsCount;
	vbo->attributes.clear();
	vbo->elemSizeInBytes = 0;
	vbo->primitiveRestartIndex = ~0u;

	if (query->elementArray) {
		GLsizei indexSize = 0;
		switch (query->indexType != 0 ? query->indexType : GL_UNSIGNED_SHORT) {
			case GL_UNSIGNED_BYTE: indexSize = sizeof(uint8_t); vbo->primitiveRestartIndex = 0xff; break;
			case GL_UNSIGNED_SHORT: indexSize = sizeof(uint16_t); vbo->primitiveRestartIndex = 0xffff; break;
			case GL_UNSIGNED_INT: indexSize = sizeof(uint32_t); vbo->primitiveRestartIndex = 0xffffff; break;
			default: result->error = &INVALID_ARGUMENT_ERROR; return;
		}
		vbo->attributes.push_back({0, query->indexType != 0 ? query->indexType : GL_UNSIGNED_SHORT, 1, GL_FALSE, 0, indexSize, indexSize});
		vbo->elemSizeInBytes = indexSize;
	} else {
		const uint32_t maxAttributes = vbo->target == GL_ARRAY_BUFFER ? 16u : ~0u;
		if (query->useDefaultAttributes) {
			if (query->defaultAttributeCount == 0 || query->defaultAttributeCount > maxAttributes) {
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
			for (uint32_t i = 0; i < query->defaultAttributeCount; ++i) {
				const GfxVBOAttributeOptions option {
					.id = static_cast<int32_t>(i),
					.type = static_cast<uint32_t>(vbo->target == GL_ARRAY_BUFFER ? GL_FLOAT : GL_FLOAT_VEC4),
					.size = vbo->target == GL_ARRAY_BUFFER ? 4 : 1,
					.normalized = false,
				};
				if (!AddNativeVBOAttribute(*vbo, option, maxAttributes)) {
					result->error = &INVALID_ARGUMENT_ERROR;
					return;
				}
			}
		} else {
			if (query->attributes == nullptr || query->attributeCount == 0) {
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
			for (uint32_t i = 0; i < query->attributeCount; ++i) {
				if (!AddNativeVBOAttribute(*vbo, query->attributes[i], maxAttributes)) {
					result->error = &INVALID_ARGUMENT_ERROR;
					return;
				}
			}
			std::sort(vbo->attributes.begin(), vbo->attributes.end(), [](const auto& left, const auto& right) { return left.id < right.id; });
		}
	}

	if (vbo->elemSizeInBytes == 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const uint64_t bufferSizeInBytes = uint64_t{vbo->elemSizeInBytes} * static_cast<uint64_t>(vbo->elementsCount);
	if (bufferSizeInBytes > NativeVBOMaxBytes(vbo->target)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	vbo->bufferSizeInBytes = static_cast<uint32_t>(bufferSizeInBytes);
	if (vbo->keepUploads) {
		vbo->shadow = ZeroedBytes(vbo->bufferSizeInBytes);
		if (vbo->shadow.empty()) {
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
	}

	vbo->vbo->Bind(vbo->target);
	vbo->vbo->New(vbo->bufferSizeInBytes, vbo->freqUpdated ? GL_STREAM_DRAW : GL_STATIC_DRAW);
	vbo->vbo->Unbind();
	vbo->defined = true;
}

static void KeepUploadsVBO(const GfxVBOKeepUploadsQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr || vbo->defined) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	vbo->keepUploads = query->keep;
}

static void GetVBOInfo(const GfxVBOInfoQuery* query, GfxVBOInfoResult* result)
{
	result->error = nullptr;
	result->elementsCount = 0;
	result->bufferSizeInBytes = 0;
	result->gpuBufferSizeInBytes = 0;
	result->elemSizeInBytes = 0;
	result->attributesCount = 0;
	result->primitiveRestartIndex = 0;

	const NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	result->elementsCount = vbo->elementsCount;
	result->bufferSizeInBytes = vbo->bufferSizeInBytes;
	result->gpuBufferSizeInBytes = vbo->vbo != nullptr ? vbo->vbo->GetSize() : 0;
	result->elemSizeInBytes = vbo->elemSizeInBytes;
	result->attributesCount = vbo->attributes.size();
	result->primitiveRestartIndex = vbo->primitiveRestartIndex;
}

static void ModelsVBO(const GfxUIntQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;
	NativeVBO* vbo = GetNativeVBO(query->value);
	if (vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!S3DModelVAO::IsValid()) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	vbo->owned.reset();
	vbo->vbo = vbo->target == GL_ELEMENT_ARRAY_BUFFER ? S3DModelVAO::GetInstance().GetIndxVBO() : S3DModelVAO::GetInstance().GetVertVBO();
	vbo->rawID = vbo->vbo->GetIdRaw();
	SetNativeModelVBOAttributes(*vbo);
	result->value = vbo->bufferSizeInBytes;
}

template<typename T>
static bool WriteNativeVBOType(
	NativeVBO& vbo,
	const float* data,
	size_t dataCount,
	size_t& dataIndex,
	NativeVBOAttribute const& attribute,
	bool copyData,
	uint8_t* destination,
	size_t destinationSize,
	size_t& bytesWritten
)
{
	const size_t basicTypeSize = attribute.size * std::max<GLsizei>(1, attribute.typeSizeInBytes / 4);
	const size_t outputSize = basicTypeSize * sizeof(T);
	if (bytesWritten + outputSize > destinationSize)
		return false;

	if (copyData) {
		if (dataIndex + basicTypeSize > dataCount)
			return false;
		for (size_t i = 0; i < basicTypeSize; ++i) {
			const T value = static_cast<T>(data[dataIndex++]);
			std::memcpy(destination + bytesWritten + i * sizeof(T), &value, sizeof(T));
		}
	}

	bytesWritten += outputSize;
	return true;
}

static bool WriteNativeVBOAttribute(
	NativeVBO& vbo,
	const float* data,
	size_t dataCount,
	size_t& dataIndex,
	const NativeVBOAttribute& attribute,
	int attributeIndex,
	uint8_t* destination,
	size_t destinationSize,
	size_t& bytesWritten
)
{
	const bool copyData = attributeIndex < 0 || attributeIndex == attribute.id;
	switch (attribute.type) {
		case GL_BYTE: return WriteNativeVBOType<int8_t>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		case GL_UNSIGNED_BYTE: return WriteNativeVBOType<uint8_t>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		case GL_SHORT: return WriteNativeVBOType<int16_t>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		case GL_UNSIGNED_SHORT: return WriteNativeVBOType<uint16_t>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		case GL_INT:
		case GL_INT_VEC4: return WriteNativeVBOType<int32_t>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		case GL_UNSIGNED_INT:
		case GL_UNSIGNED_INT_VEC4: return WriteNativeVBOType<uint32_t>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		case GL_FLOAT:
		case GL_FLOAT_VEC4:
		case GL_FLOAT_MAT4: return WriteNativeVBOType<float>(vbo, data, dataCount, dataIndex, attribute, copyData, destination, destinationSize, bytesWritten);
		default: return false;
	}
}

// Writes parts of a buffer and leaves the rest. With a kept copy: into the copy, which is then sent
// whole, once. Without: each part is sent, parts that follow on from each other as one.
// Not through a mapping, which waits for draws that read the buffer. What Write is given has to last
// until the writer is gone.
class NativeVBOWriter {
public:
	explicit NativeVBOWriter(NativeVBO& vbo) : vbo(vbo) { vbo.vbo->Bind(vbo.target); }
	~NativeVBOWriter()
	{
		Send();
		vbo.vbo->Unbind();
	}
	NativeVBOWriter(const NativeVBOWriter&) = delete;
	NativeVBOWriter& operator=(const NativeVBOWriter&) = delete;

	void Write(size_t offset, const void* data, size_t size)
	{
		const auto* from = static_cast<const uint8_t*>(data);
		if (vbo.keepUploads) {
			std::memcpy(vbo.shadow.data() + offset, from, size);
			bytes = vbo.shadow.data();
			end = vbo.shadow.size();
			return;
		}
		if (bytes != nullptr && (offset != end || from != bytes + (end - begin)))
			Send();
		if (bytes == nullptr) {
			begin = offset;
			bytes = from;
		}
		end = offset + size;
	}
private:
	void Send()
	{
		if (bytes != nullptr)
			vbo.vbo->SetBufferSubData(begin, end - begin, bytes);
		bytes = nullptr;
	}

	NativeVBO& vbo;
	// what waits to be sent: the buffer's bytes [begin, end), and where they are
	size_t begin = 0;
	size_t end = 0;
	const uint8_t* bytes = nullptr;
};

static void UploadVBO(const GfxVBOUploadQuery* query, GfxVBOUploadResult* result)
{
	result->error = nullptr;
	result->bytesWritten = 0;
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr || !vbo->defined || vbo->vbo == nullptr) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (query->data == nullptr || query->dataCount == 0) {
		return;
	}

	const uint32_t elementOffset = std::max(query->elementOffset, 0);
	if (elementOffset >= vbo->elementsCount || (query->attributeIndex >= 0 && std::none_of(vbo->attributes.begin(), vbo->attributes.end(), [&](const auto& attr) { return attr.id == query->attributeIndex; }))) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const uint32_t dataStart = std::max(query->dataStartIndex, 1);
	const uint32_t dataFinish = query->dataFinishIndex > 0 ? query->dataFinishIndex : query->dataCount;
	if (dataStart > dataFinish || dataFinish > query->dataCount) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const float* data = query->data + dataStart - 1;
	const size_t dataCount = dataFinish - dataStart + 1;
	const size_t bufferOffset = static_cast<size_t>(elementOffset) * vbo->elemSizeInBytes;
	if (bufferOffset >= vbo->bufferSizeInBytes || !vbo->Writable()) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	size_t bytesWritten = 0;
	const size_t destinationSize = vbo->bufferSizeInBytes - bufferOffset;
	const auto send = [&](const uint8_t* bytes) {
		if (bytesWritten > 0) {
			vbo->vbo->Bind(vbo->target);
			vbo->vbo->SetBufferSubData(bufferOffset, bytesWritten, bytes);
			vbo->vbo->Unbind();
		}
		result->bytesWritten = bytesWritten;
	};
	// Every attribute stored as floats, all of them written: the bytes are the input's, in order.
	// One copy instead of one per value; the same bytes, attribute by attribute, as the loop below
	// writes (whole elements, then the attributes of a last one that fit).
	if (query->attributeIndex < 0 && !vbo->attributes.empty() && std::all_of(vbo->attributes.begin(), vbo->attributes.end(), [](const auto& attr) {
		return attr.type == GL_FLOAT || attr.type == GL_FLOAT_VEC4 || attr.type == GL_FLOAT_MAT4;
	})) {
		const auto floatsOf = [](const NativeVBOAttribute& attr) {
			return static_cast<size_t>(attr.size) * static_cast<size_t>(std::max<GLsizei>(1, attr.typeSizeInBytes / 4));
		};
		size_t perElement = 0;
		for (const NativeVBOAttribute& attribute : vbo->attributes)
			perElement += floatsOf(attribute);
		const size_t room = destinationSize / sizeof(float);
		size_t floats = perElement == 0 ? 0 : std::min(dataCount / perElement, room / perElement) * perElement;
		for (const NativeVBOAttribute& attribute : vbo->attributes) {
			const size_t next = floats + floatsOf(attribute);
			if (next > dataCount || next > room)
				break;
			floats = next;
		}
		bytesWritten = floats * sizeof(float);
		if (vbo->keepUploads)
			std::memcpy(vbo->shadow.data() + bufferOffset, data, bytesWritten);
		send(reinterpret_cast<const uint8_t*>(data));
		return;
	}

	// `written` is told where in `destination` each attribute that took values is.
	const auto write = [&](uint8_t* destination, size_t size, auto&& written) {
		size_t dataIndex = 0;
		while (dataIndex < dataCount) {
			for (const NativeVBOAttribute& attribute : vbo->attributes) {
				const size_t at = bytesWritten;
				if (!WriteNativeVBOAttribute(*vbo, data, dataCount, dataIndex, attribute, query->attributeIndex, destination, size, bytesWritten))
					return;
				if (query->attributeIndex == attribute.id)
					written(at, bytesWritten - at);
			}
		}
	};
	const auto nothing = [](size_t, size_t) {};
	if (vbo->keepUploads) {
		write(vbo->shadow.data() + bufferOffset, destinationSize, nothing);
		send(vbo->shadow.data() + bufferOffset);
		return;
	}
	// A value makes four bytes at most, or moves on by up to an element where one attribute is written.
	const size_t size = std::min(destinationSize, dataCount * (query->attributeIndex < 0 ? sizeof(uint32_t) : vbo->elemSizeInBytes));
	const auto converted = std::make_unique_for_overwrite<uint8_t[]>(size);
	if (query->attributeIndex < 0) {
		write(converted.get(), size, nothing);
		send(converted.get());
		return;
	}
	NativeVBOWriter writer(*vbo);
	write(converted.get(), size, [&](size_t at, size_t bytes) { writer.Write(bufferOffset + at, converted.get() + at, bytes); });
	result->bytesWritten = bytesWritten;
}

template<typename T>
static bool ReadNativeVBOType(
	const NativeVBOAttribute& attribute,
	const uint8_t* source,
	size_t sourceSize,
	bool copyData,
	std::vector<float>& values,
	size_t& bytesRead
)
{
	const size_t basicTypeSize = attribute.size * std::max<GLsizei>(1, attribute.typeSizeInBytes / 4);
	const size_t inputSize = basicTypeSize * sizeof(T);
	if (bytesRead + inputSize > sourceSize)
		return false;

	if (copyData) {
		for (size_t i = 0; i < basicTypeSize; ++i) {
			T value;
			std::memcpy(&value, source + bytesRead + i * sizeof(T), sizeof(T));
			values.push_back(static_cast<float>(value));
		}
	}
	bytesRead += inputSize;
	return true;
}

static bool ReadNativeVBOAttribute(
	const NativeVBOAttribute& attribute,
	int attributeIndex,
	const uint8_t* source,
	size_t sourceSize,
	std::vector<float>& values,
	size_t& bytesRead
)
{
	const bool copyData = attributeIndex < 0 || attributeIndex == attribute.id;
	switch (attribute.type) {
		case GL_BYTE: return ReadNativeVBOType<int8_t>(attribute, source, sourceSize, copyData, values, bytesRead);
		case GL_UNSIGNED_BYTE: return ReadNativeVBOType<uint8_t>(attribute, source, sourceSize, copyData, values, bytesRead);
		case GL_SHORT: return ReadNativeVBOType<int16_t>(attribute, source, sourceSize, copyData, values, bytesRead);
		case GL_UNSIGNED_SHORT: return ReadNativeVBOType<uint16_t>(attribute, source, sourceSize, copyData, values, bytesRead);
		case GL_INT:
		case GL_INT_VEC4: return ReadNativeVBOType<int32_t>(attribute, source, sourceSize, copyData, values, bytesRead);
		case GL_UNSIGNED_INT:
		case GL_UNSIGNED_INT_VEC4: return ReadNativeVBOType<uint32_t>(attribute, source, sourceSize, copyData, values, bytesRead);
		case GL_FLOAT:
		case GL_FLOAT_VEC4:
		case GL_FLOAT_MAT4: return ReadNativeVBOType<float>(attribute, source, sourceSize, copyData, values, bytesRead);
		default: return false;
	}
}

static void DownloadVBO(const GfxVBODownloadQuery* query, GfxVBODownloadResult* result)
{
	result->error = nullptr;
	result->values = nullptr;
	result->count = 0;
	nativeVBODownloadResult.clear();

	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr || !vbo->defined || vbo->vbo == nullptr) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (query->attributeIndex >= 0 && std::none_of(vbo->attributes.begin(), vbo->attributes.end(), [&](const auto& attr) { return attr.id == query->attributeIndex; })) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const uint32_t elementOffset = std::max(query->elementOffset, 0);
	const uint32_t elementCount = query->elementCount > 0 ? query->elementCount : vbo->elementsCount;
	if (!vbo->Holds(elementOffset, elementCount) || vbo->elemSizeInBytes == 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const size_t bufferOffset = static_cast<size_t>(elementOffset) * vbo->elemSizeInBytes;
	const size_t bufferSize = static_cast<size_t>(elementCount) * vbo->elemSizeInBytes;
	const uint8_t* source = nullptr;
	if (query->forceGPURead) {
		// a headless engine keeps no model buffers, though it counts what they would hold
		if (bufferOffset + bufferSize > vbo->vbo->GetSize()) {
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
		vbo->vbo->Bind(vbo->target);
		source = vbo->vbo->MapBuffer(bufferOffset, bufferSize, GL_MAP_READ_BIT);
		if (source == nullptr) {
			vbo->vbo->Unbind();
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
	} else {
		if (vbo->shadow.size() < bufferOffset + bufferSize) {
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
		source = vbo->shadow.data() + bufferOffset;
	}

	nativeVBODownloadResult.reserve(static_cast<size_t>(elementCount) * vbo->attributes.size() * 4);
	size_t bytesRead = 0;
	for (uint32_t e = 0; e < elementCount; ++e) {
		for (const NativeVBOAttribute& attribute : vbo->attributes) {
			if (!ReadNativeVBOAttribute(attribute, query->attributeIndex, source, bufferSize, nativeVBODownloadResult, bytesRead)) {
				if (query->forceGPURead) {
					vbo->vbo->UnmapBuffer();
					vbo->vbo->Unbind();
				}
				result->error = &OPERATION_FAILED_ERROR;
				return;
			}
		}
	}

	if (query->forceGPURead) {
		vbo->vbo->UnmapBuffer();
		vbo->vbo->Unbind();
	}
	result->values = nativeVBODownloadResult.data();
	result->count = nativeVBODownloadResult.size();
}

static void ClearVBO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVBO* vbo = GetNativeVBO(query->value);
	if (vbo == nullptr || !vbo->defined || vbo->vbo == nullptr) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}

	const uint8_t value = 0;
	vbo->vbo->Bind(vbo->target);
	glClearBufferData(vbo->target, GL_R8UI, GL_RED_INTEGER, GL_UNSIGNED_BYTE, &value);
	vbo->vbo->Unbind();
	// LuaVBOImpl::Clear updates GPU storage only; its CPU shadow remains
	// unchanged and Download(..., false) reads that shadow.
}

static bool UploadNativeVBOBytes(NativeVBO& vbo, int attributeIndex, uint32_t elementOffset, const uint8_t* data, uint32_t elementCount, uint32_t& bytesWritten)
{
	bytesWritten = 0;
	if (data == nullptr || elementCount == 0 || !vbo.Writable() || vbo.elemSizeInBytes == 0)
		return elementCount == 0;
	if (!vbo.Holds(elementOffset, elementCount))
		return false;

	const auto attrIt = std::find_if(vbo.attributes.begin(), vbo.attributes.end(), [&](const auto& attr) { return attr.id == attributeIndex; });
	if (attrIt == vbo.attributes.end())
		return false;
	const size_t attributeSize = static_cast<size_t>(attrIt->typeSizeInBytes) * attrIt->size;
	if (attributeSize != sizeof(SInstanceData) && attributeSize != sizeof(float) * 16)
		return false;

	if (attrIt->pointer + attributeSize > vbo.elemSizeInBytes)
		return false;

	NativeVBOWriter writer(vbo);
	for (uint32_t i = 0; i < elementCount; ++i)
		writer.Write(static_cast<size_t>(elementOffset + i) * vbo.elemSizeInBytes + attrIt->pointer, data + static_cast<size_t>(i) * attributeSize, attributeSize);
	bytesWritten = elementCount * vbo.elemSizeInBytes;
	return true;
}

template<typename TObj>
static bool BuildNativeInstanceData(const TObj* object, uint16_t paletteIndex, SInstanceData& result)
{
	if (object == nullptr || object->model == nullptr)
		return false;

	const size_t transformOffset = transformsUploader.GetElemOffset(object);
	if (transformOffset == static_cast<size_t>(~0u))
		return false;

	uint16_t objectPaletteIndex = paletteIndex;
	if constexpr (std::is_same_v<TObj, CUnit> || std::is_same_v<TObj, CFeature>)
		objectPaletteIndex = object->paletteIndex;

	const uint16_t numPieces = static_cast<uint16_t>(object->model->numPieces);
	const uint32_t uniformOffset = static_cast<uint32_t>(modelUniformsStorage.GetObjOffset(object));
	const uint32_t bindPoseOffset = static_cast<uint32_t>(transformsUploader.GetElemOffset(object->model));
	result = SInstanceData(static_cast<uint32_t>(transformOffset), objectPaletteIndex, numPieces, uniformOffset, bindPoseOffset);
	return true;
}

static bool ValidateNativeInstanceAttribute(const NativeVBO& vbo, int attributeIndex)
{
	const auto it = std::find_if(vbo.attributes.begin(), vbo.attributes.end(), [&](const auto& attr) { return attr.id == attributeIndex; });
	if (it == vbo.attributes.end())
		return false;
	return (it->type == GL_UNSIGNED_INT && it->typeSizeInBytes == sizeof(uint32_t) && it->size == 4) ||
		(it->type == GL_UNSIGNED_INT_VEC4 && it->typeSizeInBytes == sizeof(uint32_t) * 4 && it->size == 1);
}

template<typename TObj, typename Lookup>
static void InstanceDataFromObjectsVBO(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result, Lookup lookup)
{
	result->error = nullptr;
	result->value = 0;
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!vbo->defined || !ValidateNativeInstanceAttribute(*vbo, query->attributeIndex) || query->elementOffset < 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (query->idCount == 0)
		return;
	if (query->ids == nullptr || !vbo->Holds(query->elementOffset, query->idCount)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	std::vector<SInstanceData> instanceData(query->idCount);
	const uint16_t paletteIndex = query->teamID >= 0 ? static_cast<uint16_t>(query->teamID) : static_cast<uint16_t>(gu != nullptr ? gu->myTeam : 0);
	for (uint32_t i = 0; i < query->idCount; ++i) {
		const TObj* object = lookup(query->ids[i]);
		if (!BuildNativeInstanceData(object, paletteIndex, instanceData[i])) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
	}

	uint32_t bytesWritten = 0;
	if (!UploadNativeVBOBytes(*vbo, query->attributeIndex, query->elementOffset, reinterpret_cast<const uint8_t*>(instanceData.data()), query->idCount, bytesWritten)) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}
	result->value = bytesWritten;
}

// The simulation may load a definition's model while drawing reads it: as for units and features,
// not while it runs beside drawing.
static bool RefusedBesideSimulation(GfxUIntResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() == nullptr)
		return false;
	result->error = &NOT_READY_ERROR;
	result->value = 0;
	return true;
}

static void InstanceDataFromUnitDefsVBO(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result)
{
	if (RefusedBesideSimulation(result))
		return;
	InstanceDataFromObjectsVBO<UnitDef>(query, result, [](uint32_t id) { return unitDefHandler != nullptr ? unitDefHandler->GetUnitDefByID(id) : nullptr; });
}

static void InstanceDataFromFeatureDefsVBO(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result)
{
	if (RefusedBesideSimulation(result))
		return;
	InstanceDataFromObjectsVBO<FeatureDef>(query, result, [](uint32_t id) { return featureDefHandler != nullptr ? featureDefHandler->GetFeatureDefByID(id) : nullptr; });
}

static void InstanceDataFromUnitsVBO(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		result->value = 0;
		return;
	}
	InstanceDataFromObjectsVBO<CUnit>(query, result, [](uint32_t id) { return unitHandler.GetUnit(id); });
}

static void InstanceDataFromFeaturesVBO(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		result->value = 0;
		return;
	}
	InstanceDataFromObjectsVBO<CFeature>(query, result, [](uint32_t id) { return featureHandler.GetFeature(id); });
}

static void MatrixDataFromProjectilesVBO(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!vbo->Writable() || query->attributeIndex < 0 || query->elementOffset < 0 || query->ids == nullptr || query->idCount == 0 || !vbo->Holds(query->elementOffset, query->idCount)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const auto first = std::find_if(vbo->attributes.begin(), vbo->attributes.end(), [&](const auto& attr) { return attr.id == query->attributeIndex; });
	if (first == vbo->attributes.end()) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (first->type == GL_FLOAT) {
		for (int i = 0; i < 4; ++i) {
			const auto it = std::find_if(vbo->attributes.begin(), vbo->attributes.end(), [&](const auto& attr) { return attr.id == query->attributeIndex + i; });
			if (it == vbo->attributes.end() || it->type != GL_FLOAT || it->size != 4 || it->strideSizeInBytes != 16) {
				result->error = &INVALID_ARGUMENT_ERROR;
				return;
			}
		}
	} else if ((first->type != GL_FLOAT_VEC4 && first->type != GL_FLOAT_MAT4) || first->strideSizeInBytes != sizeof(CMatrix44f)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	std::vector<float> matrices(static_cast<size_t>(query->idCount) * 16);
	for (uint32_t i = 0; i < query->idCount; ++i) {
		const CProjectile* projectile = projectileHandler.GetProjectileBySyncedID(query->ids[i]);
		if (projectile == nullptr || projectileDrawer == nullptr) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		const CWeaponProjectile* weaponProjectile = projectile->weapon ? static_cast<const CWeaponProjectile*>(projectile) : nullptr;
		const bool doOffset = weaponProjectile != nullptr && weaponProjectile->GetProjectileType() == WEAPON_MISSILE_PROJECTILE;
		const CMatrix44f matrix = projectileDrawer->CanDrawProjectile(projectile, -1) ? projectile->GetTransformMatrix(doOffset) : CMatrix44f::Zero();
		std::memcpy(matrices.data() + static_cast<size_t>(i) * 16, &matrix, sizeof(CMatrix44f));
	}

	NativeVBOWriter writer(*vbo);
	for (uint32_t i = 0; i < query->idCount; ++i) {
		const size_t element = static_cast<size_t>(query->elementOffset + i) * vbo->elemSizeInBytes;
		const float* matrix = matrices.data() + static_cast<size_t>(i) * 16;
		if (first->type != GL_FLOAT) {
			writer.Write(element + first->pointer, matrix, sizeof(float) * 16);
			continue;
		}
		for (int row = 0; row < 4; ++row) {
			const auto it = std::find_if(vbo->attributes.begin(), vbo->attributes.end(), [&](const auto& attr) { return attr.id == query->attributeIndex + row; });
			writer.Write(element + it->pointer, matrix + row * 4, sizeof(float) * 4);
		}
	}
	result->value = query->idCount * vbo->elemSizeInBytes;
}

static void BindBufferRangeVBO(const GfxVBOBindRangeQuery* query, GfxIntResult* result)
{
	result->error = nullptr;
	result->value = -1;
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!vbo->defined || query->elementOffset < 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const uint32_t elementOffset = static_cast<uint32_t>(query->elementOffset);
	const uint32_t elementCount = query->elementCount > 0 ? static_cast<uint32_t>(query->elementCount) : vbo->elementsCount;
	if (!vbo->Holds(elementOffset, elementCount) || elementCount == 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLenum target = query->target != 0 ? query->target : vbo->target;
	if (target != GL_UNIFORM_BUFFER && target != GL_SHADER_STORAGE_BUFFER) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	vbo->target = target;
	const uint32_t bufferOffset = elementOffset * vbo->elemSizeInBytes;
	const uint32_t bufferSize = static_cast<uint32_t>(vbo->vbo->GetSize()) - bufferOffset;
	const bool success = query->bind ?
		vbo->vbo->BindBufferRange(target, query->bindingIndex, bufferOffset, bufferSize) :
		vbo->vbo->UnbindBufferRange(target, query->bindingIndex, bufferOffset, bufferSize);
	if (!success) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}
	result->value = static_cast<int32_t>(query->bindingIndex);
}

static void UnbindBufferRangeVBO(const GfxVBOBindRangeQuery* query, GfxIntResult* result)
{
	GfxVBOBindRangeQuery unbindQuery = *query;
	unbindQuery.bind = false;
	BindBufferRangeVBO(&unbindQuery, result);
}

static void DumpDefinitionVBO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const NativeVBO* vbo = GetNativeVBO(query->value);
	if (vbo == nullptr || !vbo->defined || vbo->vbo == nullptr) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}

	LOG("Definition information on native VBO. OpenGL Buffer ID=%u:", vbo->rawID);
	for (const auto& attribute : vbo->attributes) {
		LOG("\tid=%d type=%u size=%d normalized=%d pointer=%d typeSizeInBytes=%d strideSizeInBytes=%d", attribute.id, attribute.type, attribute.size, attribute.normalized, attribute.pointer, attribute.typeSizeInBytes, attribute.strideSizeInBytes);
	}
	LOG("Count of elements=%u", vbo->elementsCount);
	LOG("Size of one element=%u", vbo->elemSizeInBytes);
	LOG("Total buffer size=%u", static_cast<uint32_t>(vbo->vbo->GetSize()));
}

static void CopyToVBO(const GfxVBOCopyQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;
	NativeVBO* source = GetNativeVBO(query->sourceVBOID);
	NativeVBO* destination = GetNativeVBO(query->destinationVBOID);
	if (source == nullptr || destination == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!source->defined || !destination->defined || source->vbo == nullptr || destination->vbo == nullptr || query->copySizeInBytes < 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const bool wasBound = source->vbo->bound;
	if (!wasBound)
		source->vbo->Bind(source->target);
	result->value = source->vbo->CopyTo(*destination->vbo, static_cast<GLsizeiptr>(query->copySizeInBytes));
	if (!wasBound)
		source->vbo->Unbind();
	// As LuaVBOImpl::CopyTo: what the source's kept copy holds goes into the destination's too.
	if (result->value) {
		const size_t size = std::min({static_cast<size_t>(query->copySizeInBytes), source->shadow.size(), destination->shadow.size()});
		if (size > 0)
			std::memmove(destination->shadow.data(), source->shadow.data(), size);
	}
}

static void GetIDVBO(const GfxUIntQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;
	const NativeVBO* vbo = GetNativeVBO(query->value);
	if (vbo == nullptr || !vbo->defined || vbo->vbo == nullptr) {
		result->error = vbo == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	result->value = vbo->vbo->GetId();
}

static void AttachNativeVAOBuffer(const GfxVAOBufferQuery* query, GfxEmptyResult* result, uint32_t NativeVAO::*slot, GLenum requiredTarget)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (vao == nullptr || vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (!vbo->defined || vbo->target != requiredTarget || (vao->*slot) != 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (slot == &NativeVAO::instanceVBO) {
		NativeVBO* vertex = GetNativeVBO(vao->vertexVBO);
		if (vertex != nullptr) {
			for (const auto& vertexAttribute : vertex->attributes) {
				if (std::any_of(vbo->attributes.begin(), vbo->attributes.end(), [&](const auto& instanceAttribute) { return instanceAttribute.id == vertexAttribute.id; })) {
					result->error = &INVALID_ARGUMENT_ERROR;
					return;
				}
			}
		}
	}
	vao->*slot = query->vboID;
}

static void AttachVertexBufferVAO(const GfxVAOBufferQuery* query, GfxEmptyResult* result)
{
	AttachNativeVAOBuffer(query, result, &NativeVAO::vertexVBO, GL_ARRAY_BUFFER);
}

static void AttachInstanceBufferVAO(const GfxVAOBufferQuery* query, GfxEmptyResult* result)
{
	AttachNativeVAOBuffer(query, result, &NativeVAO::instanceVBO, GL_ARRAY_BUFFER);
}

static void AttachIndexBufferVAO(const GfxVAOBufferQuery* query, GfxEmptyResult* result)
{
	AttachNativeVAOBuffer(query, result, &NativeVAO::indexVBO, GL_ELEMENT_ARRAY_BUFFER);
}

static void ConfigureNativeVAO(NativeVAO& native)
{
	NativeVBO* vertex = GetNativeVBO(native.vertexVBO);
	NativeVBO* instance = GetNativeVBO(native.instanceVBO);
	NativeVBO* index = GetNativeVBO(native.indexVBO);

	native.vao->Bind();
	bool hasAttributes = false;
	GLuint attributeMin = ~0u;
	GLuint attributeMax = 0;
	const auto configure = [&](NativeVBO* vbo, GLuint divisor) {
		if (vbo == nullptr)
			return;
		vbo->vbo->Bind(GL_ARRAY_BUFFER);
		for (const auto& attribute : vbo->attributes) {
			glEnableVertexAttribArray(attribute.id);
			if (attribute.type == GL_FLOAT || attribute.normalized != GL_FALSE)
				glVertexAttribPointer(attribute.id, attribute.size, attribute.type, attribute.normalized, vbo->elemSizeInBytes, reinterpret_cast<const void*>(static_cast<uintptr_t>(attribute.pointer)));
			else
				glVertexAttribIPointer(attribute.id, attribute.size, attribute.type, vbo->elemSizeInBytes, reinterpret_cast<const void*>(static_cast<uintptr_t>(attribute.pointer)));
			glVertexAttribDivisor(attribute.id, divisor);
			attributeMin = std::min(attributeMin, static_cast<GLuint>(attribute.id));
			attributeMax = std::max(attributeMax, static_cast<GLuint>(attribute.id));
			hasAttributes = true;
		}
	};

	configure(vertex, 0);
	if (vertex != nullptr)
		vertex->vbo->Unbind();
	configure(instance, 1);
	if (instance != nullptr)
		instance->vbo->Unbind();
	if (index != nullptr)
		index->vbo->Bind(GL_ELEMENT_ARRAY_BUFFER);
	native.vao->Unbind();
	if (index != nullptr)
		index->vbo->Unbind();

	if (hasAttributes) {
		for (GLuint attribute = attributeMin; attribute <= attributeMax; ++attribute) {
			glVertexAttribDivisor(attribute, 0);
			glDisableVertexAttribArray(attribute);
		}
	}
}

static void CheckNativeVAOPrimitive(GLenum mode)
{
	switch (mode) {
		case GL_POINTS:
		case GL_LINE_STRIP:
		case GL_LINE_LOOP:
		case GL_LINES:
		case GL_LINE_STRIP_ADJACENCY:
		case GL_LINES_ADJACENCY:
		case GL_TRIANGLE_STRIP:
		case GL_TRIANGLE_FAN:
		case GL_TRIANGLES:
		case GL_TRIANGLE_STRIP_ADJACENCY:
		case GL_TRIANGLES_ADJACENCY:
		case GL_PATCHES:
			return;
		default:
			break;
	}
	throw std::runtime_error("invalid VAO primitive mode");
}

static bool PrepareNativeVAO(NativeVAO& vao, const NativeVBO* vertex, const NativeVBO* instance, const NativeVBO* index)
{
	if (vertex != nullptr && !vertex->defined)
		return false;
	if (instance != nullptr && !instance->defined)
		return false;
	if (index != nullptr && !index->defined)
		return false;
	ConfigureNativeVAO(vao);
	return true;
}

static void DrawArraysVAO(const GfxVAODrawArraysQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	if (vao == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	NativeVBO* vertex = GetNativeVBO(vao->vertexVBO);
	NativeVBO* instance = GetNativeVBO(vao->instanceVBO);
	if (vertex == nullptr && query->vertexCount < 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const int32_t baseIndex = std::max(query->vertexFirst, 0);
	const int32_t drawCount = query->vertexCount >= 0 ? query->vertexCount : static_cast<int32_t>(vertex->elementsCount) - baseIndex;
	const int32_t instanceCount = std::max(query->instanceCount, 0);
	const int32_t baseInstance = std::max(query->instanceFirst, 0);
	if (drawCount <= 0 || (vertex != nullptr && !vertex->Holds(baseIndex, drawCount)) || (instanceCount > 0 && instance != nullptr && !instance->Holds(baseInstance, instanceCount)) || (instanceCount == 0 && baseInstance > 0)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	try {
		CheckNativeVAOPrimitive(query->mode);
	} catch (...) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (!PrepareNativeVAO(*vao, vertex, instance, nullptr)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	vao->vao->Bind();
	RenderProfile::AddDraw(query->mode, drawCount, std::max(instanceCount, 1));
	if (instanceCount == 0)
		glDrawArrays(query->mode, baseIndex, drawCount);
	else if (baseInstance > 0)
		glDrawArraysInstancedBaseInstance(query->mode, baseIndex, drawCount, instanceCount, baseInstance);
	else
		glDrawArraysInstanced(query->mode, baseIndex, drawCount, instanceCount);
	vao->vao->Unbind();
}

static void DrawElementsVAO(const GfxVAODrawElementsQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	NativeVBO* index = vao != nullptr ? GetNativeVBO(vao->indexVBO) : nullptr;
	NativeVBO* instance = vao != nullptr ? GetNativeVBO(vao->instanceVBO) : nullptr;
	if (vao == nullptr || index == nullptr || index->attributes.empty()) {
		result->error = vao == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	const int32_t baseIndex = std::max(query->baseIndex, 0);
	const int32_t drawCount = query->drawCount >= 0 ? query->drawCount : static_cast<int32_t>(index->elementsCount) - baseIndex;
	const int32_t baseVertex = std::max(query->baseVertex, 0);
	const int32_t instanceCount = std::max(query->instanceCount, 0);
	const int32_t baseInstance = std::max(query->baseInstance, 0);
	if (drawCount <= 0 || !index->Holds(baseIndex, drawCount) || (instanceCount > 0 && instance != nullptr && !instance->Holds(baseInstance, instanceCount)) || (instanceCount == 0 && baseInstance > 0)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	try {
		CheckNativeVAOPrimitive(query->mode);
	} catch (...) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	NativeVBO* vertex = GetNativeVBO(vao->vertexVBO);
	if (!PrepareNativeVAO(*vao, vertex, instance, index)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLenum indexType = index->attributes.front().type;
	const uintptr_t indexOffset = static_cast<uintptr_t>(baseIndex) * index->elemSizeInBytes;
	glEnable(GL_PRIMITIVE_RESTART);
	glPrimitiveRestartIndex(index->primitiveRestartIndex);
	vao->vao->Bind();
	RenderProfile::AddDraw(query->mode, drawCount, std::max(instanceCount, 1));
	if (instanceCount == 0) {
		if (baseVertex == 0)
			glDrawElements(query->mode, drawCount, indexType, reinterpret_cast<const void*>(indexOffset));
		else
			glDrawElementsBaseVertex(query->mode, drawCount, indexType, reinterpret_cast<const void*>(indexOffset), baseVertex);
	} else if (baseInstance > 0) {
		glDrawElementsInstancedBaseVertexBaseInstance(query->mode, drawCount, indexType, reinterpret_cast<const void*>(indexOffset), instanceCount, baseVertex, baseInstance);
	} else if (baseVertex == 0) {
		glDrawElementsInstanced(query->mode, drawCount, indexType, reinterpret_cast<const void*>(indexOffset), instanceCount);
	} else {
		glDrawElementsInstancedBaseVertex(query->mode, drawCount, indexType, reinterpret_cast<const void*>(indexOffset), instanceCount, baseVertex);
	}
	vao->vao->Unbind();
	glDisable(GL_PRIMITIVE_RESTART);
}

static void DrawElementsIndirectVAO(const GfxVAODrawElementsIndirectQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	NativeVBO* command = GetNativeVBO(query->commandVBOID);
	NativeVBO* index = vao != nullptr ? GetNativeVBO(vao->indexVBO) : nullptr;
	if (vao == nullptr || command == nullptr || index == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	const uint64_t end = uint64_t(query->byteOffset) + sizeof(SDrawElementsIndirectCommand);
	if (!command->defined || command->target != GL_SHADER_STORAGE_BUFFER || index->attributes.empty()
		|| (query->byteOffset % sizeof(uint32_t)) != 0 || end > command->bufferSizeInBytes) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	try {
		CheckNativeVAOPrimitive(query->mode);
	} catch (...) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (!PrepareNativeVAO(*vao, GetNativeVBO(vao->vertexVBO), GetNativeVBO(vao->instanceVBO), index)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLint previousBuffer = 0;
	glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &previousBuffer);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, command->rawID);
	glEnable(GL_PRIMITIVE_RESTART);
	glPrimitiveRestartIndex(index->primitiveRestartIndex);
	vao->vao->Bind();
	// The command has not reached the CPU, so only count the submission.
	RenderProfile::AddDraw(query->mode, 0);
	glDrawElementsIndirect(query->mode, index->attributes.front().type,
		reinterpret_cast<const void*>(static_cast<uintptr_t>(query->byteOffset)));
	vao->vao->Unbind();
	glDisable(GL_PRIMITIVE_RESTART);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, previousBuffer);
}

static void MultiDrawElementsIndirectVAO(const GfxVAOMultiDrawElementsIndirectQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (query->drawCount == 0)
		return;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	NativeVBO* command = GetNativeVBO(query->commandVBOID);
	NativeVBO* index = vao != nullptr ? GetNativeVBO(vao->indexVBO) : nullptr;
	if (vao == nullptr || command == nullptr || index == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	const uint32_t effectiveStride = (query->stride == 0)
		? static_cast<uint32_t>(sizeof(SDrawElementsIndirectCommand))
		: query->stride;
	if (!command->defined || command->target != GL_SHADER_STORAGE_BUFFER || index->attributes.empty()
		|| query->drawCount > static_cast<uint32_t>(std::numeric_limits<GLsizei>::max())
		|| query->stride > static_cast<uint32_t>(std::numeric_limits<GLsizei>::max())
		|| (query->byteOffset % sizeof(uint32_t)) != 0
		|| (effectiveStride % sizeof(uint32_t)) != 0
		|| effectiveStride < sizeof(SDrawElementsIndirectCommand)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const uint64_t span = uint64_t(query->drawCount - 1) * uint64_t(effectiveStride)
		+ sizeof(SDrawElementsIndirectCommand);
	if (uint64_t(query->byteOffset) + span > command->bufferSizeInBytes) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	try {
		CheckNativeVAOPrimitive(query->mode);
	} catch (...) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (!PrepareNativeVAO(*vao, GetNativeVBO(vao->vertexVBO), GetNativeVBO(vao->instanceVBO), index)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLint previousBuffer = 0;
	glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &previousBuffer);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, command->rawID);
	glEnable(GL_PRIMITIVE_RESTART);
	glPrimitiveRestartIndex(index->primitiveRestartIndex);
	vao->vao->Bind();
	// The commands have not reached the CPU, so only count the submission.
	RenderProfile::AddDraw(query->mode, 0);
	glMultiDrawElementsIndirect(query->mode, index->attributes.front().type,
		reinterpret_cast<const void*>(static_cast<uintptr_t>(query->byteOffset)),
		static_cast<GLsizei>(query->drawCount),
		static_cast<GLsizei>(query->stride));
	vao->vao->Unbind();
	glDisable(GL_PRIMITIVE_RESTART);
	glBindBuffer(GL_DRAW_INDIRECT_BUFFER, previousBuffer);
}

template<typename TObj, typename Lookup>
static void AddNativeSubmissionVBO(const GfxVAOSubmissionQuery* query, GfxUIntResult* result, Lookup lookup)
{
	result->error = nullptr;
	result->value = 0;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	NativeVBO* index = vao != nullptr ? GetNativeVBO(vao->indexVBO) : nullptr;
	if (vao == nullptr || index == nullptr) {
		result->error = vao == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (!index->defined || (query->idCount > 0 && query->ids == nullptr)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	const uint32_t start = vao->submissions.size();
	for (uint32_t i = 0; i < query->idCount; ++i) {
		const TObj* object = lookup(query->ids[i]);
		if (object == nullptr || object->model == nullptr) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		const SDrawElementsIndirectCommand command {
			object->model->indxCount,
			1u,
			object->model->indxStart,
			0u,
			vao->baseInstance++,
		};
		if (command.firstIndex + command.indexCount > index->elementsCount) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		vao->submissions.push_back(command);
	}
	result->value = start;
}

static void ClearSubmissionVAO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->value);
	if (vao == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	vao->baseInstance = 0;
	vao->submissions.clear();
}

static void AddUnitsToSubmissionVAO(const GfxVAOSubmissionQuery* query, GfxUIntResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		result->value = 0;
		return;
	}
	AddNativeSubmissionVBO<CUnit>(query, result, [](uint32_t id) { return unitHandler.GetUnit(id); });
}

static void AddFeaturesToSubmissionVAO(const GfxVAOSubmissionQuery* query, GfxUIntResult* result)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		result->value = 0;
		return;
	}
	AddNativeSubmissionVBO<CFeature>(query, result, [](uint32_t id) { return featureHandler.GetFeature(id); });
}

static void AddUnitDefsToSubmissionVAO(const GfxVAOSubmissionQuery* query, GfxUIntResult* result)
{
	if (RefusedBesideSimulation(result))
		return;
	AddNativeSubmissionVBO<UnitDef>(query, result, [](uint32_t id) { return unitDefHandler != nullptr ? unitDefHandler->GetUnitDefByID(id) : nullptr; });
}

static void AddFeatureDefsToSubmissionVAO(const GfxVAOSubmissionQuery* query, GfxUIntResult* result)
{
	if (RefusedBesideSimulation(result))
		return;
	AddNativeSubmissionVBO<FeatureDef>(query, result, [](uint32_t id) { return featureDefHandler != nullptr ? featureDefHandler->GetFeatureDefByID(id) : nullptr; });
}

static void RemoveFromSubmissionVAO(const GfxVAORemoveSubmissionQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->vaoID);
	if (vao == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->index < 0 || static_cast<size_t>(query->index) >= vao->submissions.size()) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (static_cast<size_t>(query->index) != vao->submissions.size() - 1)
		vao->submissions[query->index] = vao->submissions.back();
	vao->submissions.pop_back();
	for (uint32_t i = 0; i < vao->submissions.size(); ++i)
		vao->submissions[i].baseInstance = i;
	vao->baseInstance = vao->submissions.size();
}

static void SubmitVAO(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	NativeVAO* vao = GetNativeVAO(query->value);
	NativeVBO* index = vao != nullptr ? GetNativeVBO(vao->indexVBO) : nullptr;
	if (vao == nullptr || index == nullptr) {
		result->error = vao == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (!index->defined || !PrepareNativeVAO(*vao, GetNativeVBO(vao->vertexVBO), GetNativeVBO(vao->instanceVBO), index)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	glEnable(GL_PRIMITIVE_RESTART);
	glPrimitiveRestartIndex(index->primitiveRestartIndex);
	vao->vao->Bind();
	glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, vao->submissions.data(), vao->submissions.size(), sizeof(SDrawElementsIndirectCommand));
	vao->vao->Unbind();
	glDisable(GL_PRIMITIVE_RESTART);
}

static void RenderToTexture(const GfxRenderToTextureQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	NativeTexture* tex = GetNativeTexture(query->name);
	if (tex == nullptr || tex->fbo == 0) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const BoundFramebuffers previous;
	glBindFramebufferEXT(GL_FRAMEBUFFER_EXT, tex->fbo);

	glPushAttrib(GL_VIEWPORT_BIT);
	glViewport(0, 0, tex->xsize, tex->ysize);
	const IdentityMatrices matrices;

	// the callback may delete this texture
	query->callback(query->userData);

	matrices.Restore();
	glPopAttrib();
	previous.Restore();
}

static void CreateTextureAtlas(const GfxCreateTextureAtlasQuery* query, GfxStringResult* result)
{
	result->error = nullptr;
	result->value = nullptr;

	constexpr int minSize = 256;
	const int maxSizeX = configHandler->GetInt("MaxTextureAtlasSizeX");
	const int maxSizeY = configHandler->GetInt("MaxTextureAtlasSizeY");

	if (query->xsize < minSize || query->ysize < minSize || query->xsize > maxSizeX || query->ysize > maxSizeY) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const int allocType = std::clamp(query->allocType, static_cast<int>(CTextureAtlas::ATLAS_ALLOC_LEGACY), static_cast<int>(CTextureAtlas::ATLAS_ALLOC_ROW));
	stringResult = "*native" + std::to_string(++nativeAtlasCounter);
	nativeAtlases.push_back({.atlas = CTextureAtlas(allocType, query->xsize, query->ysize, stringResult)});
	nativeAtlasMap[stringResult] = nativeAtlases.size() - 1;
	result->value = stringResult.c_str();
}

static void FinalizeTextureAtlas(const GfxTextureNameQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	CTextureAtlas* atlas = GetNativeAtlas(query->name);
	if (atlas == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	result->value = atlas->Finalize();
}

static void DeleteTextureAtlas(const GfxTextureNameQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = DeleteNativeAtlas(query->name);
}

static void AddAtlasTexture(const GfxAtlasTextureQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	CTextureAtlas* atlas = GetNativeAtlas(query->atlasName);
	NativeTexture* tex = GetNativeTexture(query->textureName);
	if (atlas == nullptr || tex == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (tex->target != GL_TEXTURE_2D || tex->id == 0 || tex->xsize <= 0 || tex->ysize <= 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLint currentBinding = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &currentBinding);

	std::vector<uint8_t> buffer(static_cast<size_t>(tex->xsize) * tex->ysize * sizeof(uint32_t));
	glBindTexture(GL_TEXTURE_2D, tex->id);
	glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, buffer.data());
	glBindTexture(GL_TEXTURE_2D, currentBinding);

	const char* subName = (query->textureName != nullptr && query->textureName[0] != '\0') ? query->textureName : "texture";
	atlas->AddTexFromMem(subName, tex->xsize, tex->ysize, CTextureAtlas::RGBA32, buffer.data());
}

static void GetAtlasTexture(const GfxAtlasTextureQuery* query, GfxAtlasTextureResult* result)
{
	result->error = nullptr;
	result->x1 = 0.0f;
	result->x2 = 0.0f;
	result->y1 = 0.0f;
	result->y2 = 0.0f;
	result->pageNum = 0;

	CTextureAtlas* atlas = GetNativeAtlas(query->atlasName);
	if (atlas == nullptr || query->textureName == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const AtlasedTexture tex = atlas->GetTexture(query->textureName);
	if (tex == AtlasedTexture::DefaultAtlasTexture) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	result->x1 = tex.x1;
	result->x2 = tex.x2;
	result->y1 = tex.y1;
	result->y2 = tex.y2;
	result->pageNum = tex.pageNum;
}

static void FillAtlasTextureEntries(const spring::unordered_map<std::string, IAtlasAllocator::SAtlasEntry>& textures, GfxAtlasTexturesResult* result)
{
	atlasTextureEntries.clear();
	atlasTextureEntries.reserve(textures.size());

	for (const auto& texture : textures) {
		const AtlasedTexture& tex = texture.second.texCoords;
		atlasTextureEntries.push_back({
			.name = texture.first.c_str(),
			.x1 = tex.x1,
			.x2 = tex.x2,
			.y1 = tex.y1,
			.y2 = tex.y2,
			.pageNum = static_cast<int32_t>(tex.pageNum),
		});
	}

	result->entries = atlasTextureEntries.data();
	result->count = atlasTextureEntries.size();
}

static void GetEngineAtlasTextures(const GfxTextureNameQuery* query, GfxAtlasTexturesResult* result)
{
	result->error = nullptr;
	result->entries = nullptr;
	result->count = 0;

	if (projectileDrawer == nullptr || projectileDrawer->textureAtlas == nullptr || projectileDrawer->groundFXAtlas == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const char* name = query->name != nullptr ? query->name : "";
	switch (hashString(name)) {
		case hashString("$explosions"): FillAtlasTextureEntries(projectileDrawer->textureAtlas->GetTextures(), result); return;
		case hashString("$groundfx"): FillAtlasTextureEntries(projectileDrawer->groundFXAtlas->GetTextures(), result); return;
		default: result->error = &INVALID_ARGUMENT_ERROR; return;
	}
}

static void SaveImage(const GfxSaveImageQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	if (query->filename == nullptr || query->width <= 0 || query->height <= 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	GLenum curReadBuffer = 0;
	if (query->readBuffer != 0) {
		glGetIntegerv(GL_READ_BUFFER, reinterpret_cast<GLint*>(&curReadBuffer));
		glReadBuffer(query->readBuffer);
	}

	CBitmap bitmap;
	bitmap.Alloc(query->width, query->height);
	glReadPixels(query->x, query->y, query->width, query->height, GL_RGBA, GL_UNSIGNED_BYTE, bitmap.GetRawMem());

	if (query->options.yflip)
		bitmap.ReverseYAxis();

	result->value = query->options.grayscale16bit ? bitmap.SaveGrayScale(query->filename) : bitmap.Save(query->filename, !query->options.alpha);

	if (query->readBuffer != 0)
		glReadBuffer(curReadBuffer);
}

static void CreateList(const GfxCallbackQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLuint list = glGenLists(1);
	if (list == 0) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	glNewList(list, GL_COMPILE);
	RenderProfile::BeginDisplayList(list);
	query->callback(query->userData);
	RenderProfile::EndDisplayList();
	glEndList();

	result->value = ++nativeDisplayListCounter;
	nativeDisplayLists[result->value] = {.id = list};
}

static void CallList(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeDisplayLists.find(query->value);
	if (it == nativeDisplayLists.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	RenderProfile::AddDisplayList(it->second.id);
	glCallList(it->second.id);
}

static void DeleteList(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeDisplayLists.find(query->value);
	if (it == nativeDisplayLists.end())
		return;

	RenderProfile::DeleteDisplayList(it->second.id);
	glDeleteLists(it->second.id, 1);
	nativeDisplayLists.erase(it);
}

static void CreateQuery(const GfxCreateQueryQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;

	GLuint id = 0;
	glGenQueries(1, &id);
	if (id == 0) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	result->value = ++nativeQueryCounter;
	nativeQueries[result->value] = {
		.id = id,
		.target = (query != nullptr && query->hasTarget)
			? static_cast<GLenum>(query->target)
			: GL_SAMPLES_PASSED,
	};
}

static void DeleteQuery(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeQueries.find(query->value);
	if (it == nativeQueries.end())
		return;

	// RunQuery ends a running query first and then deletes it
	if (!it->second.running)
		glDeleteQueries(1, &it->second.id);
	nativeQueries.erase(it);
}

static void RunQuery(const GfxRunQueryQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeQueries.find(query->id);
	if (it == nativeQueries.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	// the callback may create queries and delete any, this one included
	const uint32_t queryID = it->first;
	const GLuint glID = it->second.id;
	const GLenum target = it->second.target;

	// this query, or another of its target, is measuring already
	if (!GL::activeQueries.Begin(target)) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	it->second.running = true;
	glBeginQuery(target, glID);
	query->callback(query->userData);
	glEndQuery(target);
	GL::activeQueries.End(target);

	if (const auto after = nativeQueries.find(queryID); after != nativeQueries.end())
		after->second.running = false;
	else
		glDeleteQueries(1, &glID);
}

static void GetQuery(const GfxUIntQuery* query, GfxUInt64Result* result)
{
	result->error = nullptr;
	result->value = 0;

	const auto it = nativeQueries.find(query->value);
	if (it == nativeQueries.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	// GL has no answer, and takes no timestamp, while it runs
	if (it->second.running) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	glGetQueryObjectui64v(it->second.id, GL_QUERY_RESULT, &result->value);
}

static void QueryCounter(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeQueries.find(query->value);
	if (it == nativeQueries.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	// GL has no answer, and takes no timestamp, while it runs
	if (it->second.running) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	glQueryCounter(it->second.id, GL_TIMESTAMP);
}

static void IsQueryAvailable(const GfxUIntQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	const auto it = nativeQueries.find(query->value);
	if (it == nativeQueries.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	// GL has no answer, and takes no timestamp, while it runs
	if (it->second.running) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	GLuint available = GL_FALSE;
	glGetQueryObjectuiv(it->second.id, GL_QUERY_RESULT_AVAILABLE, &available);
	result->value = available != GL_FALSE;
}

static void CreateFence(const GfxEmptyQuery*, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;

	const GLsync sync = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	if (sync == nullptr) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	// Handle 0 stays invalid, also after the counter wraps.
	do {
		++nativeFenceCounter;
	} while (nativeFenceCounter == 0 || nativeFences.contains(nativeFenceCounter));

	nativeFences[nativeFenceCounter] = {.sync = sync};
	result->value = nativeFenceCounter;
}

static void IsFenceSignaled(const GfxUIntQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;

	const auto it = nativeFences.find(query->value);
	if (it == nativeFences.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	NativeFence& fence = it->second;
	if (!fence.signaled) {
		// Flush once, so a fence still in the driver's queue reaches the GPU
		// and later checks can see it pass; a zero timeout never waits.
		const GLbitfield flags = fence.flushed ? 0 : GL_SYNC_FLUSH_COMMANDS_BIT;
		const GLenum status = glClientWaitSync(fence.sync, flags, 0);
		fence.flushed = true;
		if (status == GL_WAIT_FAILED) {
			result->error = &OPERATION_FAILED_ERROR;
			return;
		}
		fence.signaled = (status == GL_ALREADY_SIGNALED || status == GL_CONDITION_SATISFIED);
	}

	result->value = fence.signaled;
}

static void DeleteFence(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeFences.find(query->value);
	if (it == nativeFences.end())
		return;

	glDeleteSync(it->second.sync);
	nativeFences.erase(it);
}

static void CreateReadback(const GfxUIntQuery* query, GfxUIntResult* result)
{
	result->error = nullptr;
	result->value = 0;

	const uint32_t bytes = query->value;
	if (bytes == 0 || bytes > NATIVE_READBACK_MOST_BYTES || (bytes % 4) != 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}
	if (!GLAD_GL_ARB_buffer_storage) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	constexpr GLbitfield mapBits = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
	GLuint id = 0;
	glGenBuffers(1, &id);
	glBindBuffer(GL_COPY_WRITE_BUFFER, id);
	glBufferStorage(GL_COPY_WRITE_BUFFER, bytes, nullptr, mapBits | GL_CLIENT_STORAGE_BIT);
	const auto* mapped = static_cast<const uint8_t*>(glMapBufferRange(GL_COPY_WRITE_BUFFER, 0, bytes, mapBits));
	glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
	if (mapped == nullptr) {
		glDeleteBuffers(1, &id);
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	do {
		++nativeReadbackCounter;
	} while (nativeReadbackCounter == 0 || nativeReadbacks.contains(nativeReadbackCounter));

	nativeReadbacks[nativeReadbackCounter] = {.id = id, .bytes = bytes, .mapped = mapped};
	result->value = nativeReadbackCounter;
}

static void CopyVBOToReadback(const GfxReadbackCopyQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeReadbacks.find(query->readbackID);
	NativeVBO* vbo = GetNativeVBO(query->vboID);
	if (it == nativeReadbacks.end() || vbo == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	const GLuint source = (vbo->vbo != nullptr) ? vbo->vbo->GetIdRaw() : vbo->rawID;
	const uint64_t sourceBytes = (vbo->vbo != nullptr) ? static_cast<uint64_t>(vbo->vbo->GetSize()) : 0;
	const uint64_t end = static_cast<uint64_t>(query->srcOffset) + query->bytes;
	const uint64_t dstEnd = static_cast<uint64_t>(query->dstOffset) + query->bytes;
	if (source == 0 || query->bytes == 0 || end > sourceBytes || dstEnd > it->second.bytes) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	// Shader writes to the VBO are visible to the copy.
	glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
	glBindBuffer(GL_COPY_READ_BUFFER, source);
	glBindBuffer(GL_COPY_WRITE_BUFFER, it->second.id);
	glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, query->srcOffset, query->dstOffset, query->bytes);
	glBindBuffer(GL_COPY_READ_BUFFER, 0);
	glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
}

static void ReadReadback(const GfxReadbackReadQuery* query, GfxVBODownloadResult* result)
{
	result->error = nullptr;
	result->values = nullptr;
	result->count = 0;
	nativeReadbackResult.clear();

	const auto it = nativeReadbacks.find(query->readbackID);
	if (it == nativeReadbacks.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	const uint64_t end = static_cast<uint64_t>(query->offset) + static_cast<uint64_t>(query->count) * 4u;
	if ((query->offset % 4) != 0 || end > it->second.bytes) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	nativeReadbackResult.resize(query->count);
	std::memcpy(nativeReadbackResult.data(), it->second.mapped + query->offset, static_cast<size_t>(query->count) * 4u);
	result->values = nativeReadbackResult.data();
	result->count = query->count;
}

static void DeleteReadback(const GfxUIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	const auto it = nativeReadbacks.find(query->value);
	if (it == nativeReadbacks.end())
		return;

	glBindBuffer(GL_COPY_WRITE_BUFFER, it->second.id);
	glUnmapBuffer(GL_COPY_WRITE_BUFFER);
	glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
	glDeleteBuffers(1, &it->second.id);
	nativeReadbacks.erase(it);
}

static void GetGlobalTexNames(const GfxEmptyQuery*, GfxAtlasTexturesResult* result)
{
	result->error = nullptr;
	result->entries = nullptr;
	result->count = 0;
	atlasTextureEntries.clear();

	const auto& textures = textureHandler3DO.GetAtlasTextures();
	atlasTextureEntries.reserve(textures.size());
	for (const auto& texture : textures) {
		atlasTextureEntries.push_back({
			.name = texture.first.c_str(),
			.x1 = texture.second.xstart,
			.x2 = texture.second.xend,
			.y1 = texture.second.ystart,
			.y2 = texture.second.yend,
			.pageNum = 0,
		});
	}

	result->entries = atlasTextureEntries.data();
	result->count = atlasTextureEntries.size();
}

static void GetGlobalTexCoords(const GfxStringQuery* query, GfxAtlasTextureResult* result)
{
	result->error = nullptr;
	result->x1 = 0.0f;
	result->x2 = 0.0f;
	result->y1 = 0.0f;
	result->y2 = 0.0f;
	result->pageNum = 0;

	if (query->value == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const C3DOTextureHandler::UnitTexture* texCoords = textureHandler3DO.Get3DOTexture(query->value);
	if (texCoords == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	// Lua's gl.GetGlobalTexCoords pushes startX, startY, endX, endY.
	// GfxAtlasTextureResult uses x1, x2, y1, y2 for atlas lookups, so the
	// fields are intentionally populated in Lua's global-coordinate order
	// here to keep the native callout result equivalent to Lua.
	result->x1 = texCoords->xstart;
	result->x2 = texCoords->ystart;
	result->y1 = texCoords->xend;
	result->y2 = texCoords->yend;
}

static int ParseFontOptions(const char* chars)
{
	int options = FONT_NEAREST;
	if (chars == nullptr)
		return options;

	while (*chars != 0) {
		switch (*chars) {
			case 'c': options |= FONT_CENTER; break;
			case 'r': options |= FONT_RIGHT; break;
			case 'a': options |= FONT_ASCENDER; break;
			case 't': options |= FONT_TOP; break;
			case 'v': options |= FONT_VCENTER; break;
			case 'x': options |= FONT_BASELINE; break;
			case 'b': options |= FONT_BOTTOM; break;
			case 'd': options |= FONT_DESCENDER; break;
			case 's': options |= FONT_SHADOW; break;
			case 'o':
			case 'O': options |= FONT_OUTLINE; break;
			case 'n': options ^= FONT_NEAREST; break;
			default: break;
		}
		++chars;
	}

	return options;
}

static bool FontReady(GfxEmptyResult* result)
{
	if (font != nullptr)
		return true;

	result->error = &NOT_READY_ERROR;
	return false;
}

static CglFont* GetNativeFont(uint32_t fontID)
{
	const auto it = nativeFonts.find(fontID);
	return (it != nativeFonts.end()) ? it->second.font.get() : nullptr;
}

static void BeginText(const GfxBoolQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (!FontReady(result))
		return;

	font->Begin(query->value);
}

static void Text(const GfxTextQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (!FontReady(result))
		return;

	if (query->text == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const int options = ParseFontOptions(query->options);
	if (query->options != nullptr && std::strchr(query->options, 'O') != nullptr) {
		font->SetOutlineColor(0.95f, 0.95f, 0.95f, 0.8f);
	} else if (query->options != nullptr && std::strchr(query->options, 'o') != nullptr) {
		font->SetOutlineColor(0.15f, 0.15f, 0.15f, 0.8f);
	}

	float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	glGetFloatv(GL_CURRENT_COLOR, color);
	font->SetTextColor(color[0], color[1], color[2], color[3]);
	font->glPrint(query->x, query->y, query->size, options, query->text);
}

static void EndText(const GfxEmptyQuery*, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (!FontReady(result))
		return;

	font->End();
}

static void GetTextWidth(const GfxStringQuery* query, GfxFloatResult* result)
{
	result->error = nullptr;
	result->value = 0.0f;

	if (font == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (query->value == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	result->value = font->GetTextWidth(query->value);
}

static void GetTextHeight(const GfxStringQuery* query, GfxTextHeightResult* result)
{
	result->error = nullptr;
	result->height = 0.0f;
	result->descender = 0.0f;
	result->lines = 0;

	if (font == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (query->value == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	int lines = 0;
	result->height = font->GetTextHeight(query->value, &result->descender, &lines);
	result->lines = lines;
}

static void AddFallbackFont(const GfxStringQuery* query, GfxBoolResult* result)
{
	result->error = nullptr;
	result->value = false;
	if (query->value == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	result->value = CFontTexture::AddFallbackFont(query->value);
}

static void ClearFallbackFonts(const GfxEmptyQuery*, GfxEmptyResult* result)
{
	result->error = nullptr;
	CFontTexture::ClearFallbackFonts();
}

static void LoadFont(const GfxLoadFontQuery* query, GfxFontResult* result)
{
	result->error = nullptr;
	result->fontID = 0;
	if (query->path == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	std::shared_ptr<CglFont> loadedFont = CglFont::LoadFont(
		query->path,
		query->size > 0 ? query->size : 14,
		query->outlineWidth >= 0 ? query->outlineWidth : 2,
		query->outlineWeight > 0.0f ? query->outlineWeight : 15.0f
	);
	if (loadedFont == nullptr) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	const uint32_t fontID = ++nativeFontCounter;
	nativeFonts[fontID] = {.font = std::move(loadedFont)};
	result->fontID = fontID;
}

static void DeleteFont(const GfxFontQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	nativeFonts.erase(query->fontID);
}

static void GetFontInfo(const GfxFontQuery* query, GfxFontInfoResult* result)
{
	result->error = nullptr;
	result->path = nullptr;
	result->family = nullptr;
	result->style = nullptr;
	result->size = 0.0f;
	result->lineHeight = 0.0f;
	result->descender = 0.0f;
	result->outlineWidth = 0.0f;
	result->outlineWeight = 0.0f;
	result->textureWidth = 0;
	result->textureHeight = 0;

	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	result->path = f->GetFilePath().c_str();
	result->family = f->GetFamily().c_str();
	result->style = f->GetStyle().c_str();
	result->size = f->GetSize();
	result->lineHeight = f->GetLineHeight();
	result->descender = f->GetDescender();
	result->outlineWidth = f->GetOutlineWidth();
	result->outlineWeight = f->GetOutlineWeight();
	result->textureWidth = f->GetTextureWidth();
	result->textureHeight = f->GetTextureHeight();
}

static void FontBegin(const GfxFontBeginQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	f->Begin(query->userDefinedBlending);
}

static void FontEnd(const GfxFontQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	f->End();
}

static void FontPrint(const GfxFontTextQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->text == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	f->glPrint(query->x, query->y, query->size > 0.0f ? query->size : f->GetSize(), ParseFontOptions(query->options), query->text);
}

static void FontPrintWorld(const GfxFontWorldTextQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->text == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const float3 pos = { query->pos.x, query->pos.y, query->pos.z };
	f->glWorldPrint(pos, query->size > 0.0f ? query->size : f->GetSize(), query->text, ParseFontOptions(query->options));
}

static void FontSubmitBuffered(const GfxFontSubmitBufferedQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (query->options.noBillboarding)
		f->DrawBuffered(query->options.userDefinedBlending);
	else
		f->DrawWorldBuffered(query->options.userDefinedBlending);
}

static void FontWrapText(const GfxFontWrapTextQuery* query, GfxFontWrapTextResult* result)
{
	result->error = nullptr;
	result->text = nullptr;
	result->lines = 0;

	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->text == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	fontWrapResult = query->text;
	result->lines = f->WrapInPlace(fontWrapResult, query->size > 0.0f ? query->size : f->GetSize(), query->maxWidth, query->maxHeight > 0.0f ? query->maxHeight : CglFont::MAX_HEIGHT_DEFAULT);
	result->text = fontWrapResult.c_str();
}

static void FontGetTextWidth(const GfxFontTextQuery* query, GfxFloatResult* result)
{
	result->error = nullptr;
	result->value = 0.0f;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->text == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	result->value = f->GetTextWidth(query->text);
}

static void FontGetTextHeight(const GfxFontTextQuery* query, GfxTextHeightResult* result)
{
	result->error = nullptr;
	result->height = 0.0f;
	result->descender = 0.0f;
	result->lines = 0;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (query->text == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	int lines = 0;
	result->height = f->GetTextHeight(query->text, &result->descender, &lines);
	result->lines = lines;
}

static void FontSetTextColor(const GfxFontColorQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	f->SetTextColor(query->r, query->g, query->b, query->a);
}

static void FontSetOutlineColor(const GfxFontColorQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	f->SetOutlineColor(query->r, query->g, query->b, query->a);
}

static void FontSetAutoOutlineColor(const GfxFontAutoOutlineColorQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	f->SetAutoOutlineColor(query->enable);
}

static void FontBindTexture(const GfxFontQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	CglFont* f = GetNativeFont(query->fontID);
	if (f == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	glBindTexture(GL_TEXTURE_2D, f->GetTexture());
	glEnable(GL_TEXTURE_2D);
}

static thread_local uint32_t* profiledVertexCount = nullptr;

static void BeginEnd(const GfxBeginEndQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const bool track = RenderProfile::currentWork != nullptr && profiledVertexCount == nullptr;
	uint32_t vertexCount = 0;
	if (track)
		profiledVertexCount = &vertexCount;
	glBegin(query->primitive);
	query->callback(query->userData);
	glEnd();
	if (track) {
		profiledVertexCount = nullptr;
		RenderProfile::AddDraw(query->primitive, vertexCount);
	}
}

static void PushPopMatrix(const GfxCallbackQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	glPushMatrix();
	query->callback(query->userData);
	glPopMatrix();
}

static void UnsafeState(const GfxUnsafeStateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->callback == nullptr) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	query->reverse ? glDisable(query->state) : glEnable(query->state);
	query->callback(query->userData);
	query->reverse ? glEnable(query->state) : glDisable(query->state);
}

static void DrawGroundCircle(const GfxGroundCircleQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	// the circle follows the ground (and the map info exists before the map)
	if (readMap == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
	glGetFloatv(GL_CURRENT_COLOR, color);

	if (query->ballistic) {
		const WeaponDef* wd = weaponDefHandler != nullptr ? weaponDefHandler->GetWeaponDefByID(query->weaponDefID) : nullptr;
		if (wd == nullptr) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}

		const float gravity = query->gravity != 0.0f ? query->gravity : mapInfo->map.gravity;
		glBallisticCircleLua(wd, { color }, query->resolution, { query->pos.x, query->pos.y, query->pos.z }, { query->radius, query->slope, gravity });
		return;
	}

	glSurfaceCircleLua({ query->pos.x, query->pos.y, query->pos.z }, query->radius, { color }, query->resolution);
}

static void DrawGroundQuad(const GfxGroundQuadQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (readMap == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	const int mapxi = mapDims.mapxp1;
	const int mapzi = mapDims.mapyp1;
	const float* heightmap = readMap->GetCornerHeightMapUnsynced();
	const float xs = std::clamp(query->x0, 0.0f, float3::maxxpos);
	const float xe = std::clamp(query->x1, 0.0f, float3::maxxpos);
	const float zs = std::clamp(query->z0, 0.0f, float3::maxzpos);
	const float ze = std::clamp(query->z1, 0.0f, float3::maxzpos);
	const int xis = std::clamp(static_cast<int>((xs + 0.5f) / SQUARE_SIZE), 0, mapxi);
	const int xie = std::clamp(static_cast<int>((xe + 0.5f) / SQUARE_SIZE), 0, mapxi);
	const int zis = std::clamp(static_cast<int>((zs + 0.5f) / SQUARE_SIZE), 0, mapzi);
	const int zie = std::clamp(static_cast<int>((ze + 0.5f) / SQUARE_SIZE), 0, mapzi);

	if (xis >= xie || zis >= zie)
		return;

	const float tuStep = query->useTexCoords ? (query->tu1 - query->tu0) / float(xie - xis) : 0.0f;
	const float tvStep = query->useTexCoords ? (query->tv1 - query->tv0) / float(zie - zis) : 0.0f;
	float tub = query->tu0;

	for (int xib = xis; xib < xie; ++xib) {
		const int xit = xib + 1;
		const float xb = xib * SQUARE_SIZE;
		const float xt = xb + SQUARE_SIZE;
		const float tut = tub + tuStep;
		float tv = query->tv0;

		glBegin(GL_TRIANGLE_STRIP);
		for (int zi = zis; zi <= zie; ++zi) {
			const int ziOff = zi * mapxi;
			const float yb = heightmap[ziOff + xib];
			const float yt = heightmap[ziOff + xit];
			const float z = zi * SQUARE_SIZE;
			if (query->useTexCoords)
				glTexCoord2f(tut, tv);
			glVertex3f(xt, yt, z);
			if (query->useTexCoords)
				glTexCoord2f(tub, tv);
			glVertex3f(xb, yb, z);
			tv += tvStep;
		}
		glEnd();
		tub += tuStep;
	}
}

static void ResetFixedStateResult(GfxFixedStateResult* result)
{
	result->error = nullptr;
	result->boolCount = 0;
	result->intCount = 0;
	result->floatCount = 0;
	std::fill(std::begin(result->bools), std::end(result->bools), false);
	std::fill(std::begin(result->ints), std::end(result->ints), 0);
	std::fill(std::begin(result->floats), std::end(result->floats), 0.0f);
}

static void GetFixedState(const GfxFixedStateQuery* query, GfxFixedStateResult* result)
{
	ResetFixedStateResult(result);
	const char* param = query->param != nullptr ? query->param : "";

	switch (hashString(param)) {
		case hashString("blending"):
			result->bools[result->boolCount++] = glIsEnabled(GL_BLEND);
			glGetIntegerv(GL_BLEND_SRC_RGB, &result->ints[result->intCount++]);
			glGetIntegerv(GL_BLEND_SRC_ALPHA, &result->ints[result->intCount++]);
			glGetIntegerv(GL_BLEND_DST_RGB, &result->ints[result->intCount++]);
			glGetIntegerv(GL_BLEND_DST_ALPHA, &result->ints[result->intCount++]);
			glGetIntegerv(GL_BLEND_EQUATION_RGB, &result->ints[result->intCount++]);
			glGetIntegerv(GL_BLEND_EQUATION_ALPHA, &result->ints[result->intCount++]);
			return;
		case hashString("depth"):
			result->bools[result->boolCount++] = glIsEnabled(GL_DEPTH_TEST);
			result->bools[result->boolCount++] = glIsEnabled(GL_DEPTH_WRITEMASK);
			glGetIntegerv(GL_DEPTH_FUNC, &result->ints[result->intCount++]);
			return;
		case hashString("shadeModel"):
		case hashString("shademodel"):
			glGetIntegerv(GL_SHADE_MODEL, &result->ints[result->intCount++]);
			return;
		case hashString("scissor"):
			result->bools[result->boolCount++] = glIsEnabled(GL_SCISSOR_TEST);
			glGetIntegerv(GL_SCISSOR_BOX, result->ints);
			result->intCount = 4;
			return;
		case hashString("lighting"):
			result->bools[result->boolCount++] = glIsEnabled(GL_LIGHTING);
			return;
		case hashString("colorMask"):
		case hashString("colormask"): {
			GLboolean mask[4] = {};
			glGetBooleanv(GL_COLOR_WRITEMASK, mask);
			for (int i = 0; i < 4; ++i)
				result->bools[result->boolCount++] = mask[i];
			return;
		}
		case hashString("culling"):
			result->bools[result->boolCount++] = glIsEnabled(GL_CULL_FACE);
			glGetIntegerv(GL_CULL_FACE_MODE, &result->ints[result->intCount++]);
			return;
		case hashString("logicOp"):
		case hashString("logicop"):
			result->bools[result->boolCount++] = glIsEnabled(GL_COLOR_LOGIC_OP);
			glGetIntegerv(GL_LOGIC_OP_MODE, &result->ints[result->intCount++]);
			return;
		case hashString("alphaTest"):
		case hashString("alphatest"):
			result->bools[result->boolCount++] = glIsEnabled(GL_ALPHA_TEST);
			glGetIntegerv(GL_ALPHA_TEST_FUNC, &result->ints[result->intCount++]);
			glGetFloatv(GL_ALPHA_TEST_REF, &result->floats[result->floatCount++]);
			return;
		case hashString("fog"):
			result->bools[result->boolCount++] = glIsEnabled(GL_FOG);
			glGetFloatv(GL_FOG_COLOR, result->floats);
			result->floatCount = 4;
			glGetFloatv(GL_FOG_DENSITY, &result->floats[result->floatCount++]);
			glGetFloatv(GL_FOG_START, &result->floats[result->floatCount++]);
			glGetFloatv(GL_FOG_END, &result->floats[result->floatCount++]);
			glGetIntegerv(GL_FOG_MODE, &result->ints[result->intCount++]);
			return;
		case hashString("edgeFlag"):
		case hashString("edgeflag"): {
			GLboolean edgeFlag = GL_FALSE;
			glGetBooleanv(GL_EDGE_FLAG, &edgeFlag);
			result->bools[result->boolCount++] = edgeFlag;
			return;
		}
		case hashString("lineStripple"):
		case hashString("linestripple"):
			result->bools[result->boolCount++] = glIsEnabled(GL_LINE_STIPPLE);
			glGetIntegerv(GL_LINE_STIPPLE_PATTERN, &result->ints[result->intCount++]);
			glGetIntegerv(GL_LINE_STIPPLE_REPEAT, &result->ints[result->intCount++]);
			return;
		case hashString("polygonMode"):
		case hashString("polygonmode"):
			glGetIntegerv(GL_POLYGON_MODE, result->ints);
			result->intCount = 2;
			return;
		case hashString("polygonOffset"):
		case hashString("polygonoffset"):
			result->bools[result->boolCount++] = glIsEnabled(GL_POLYGON_OFFSET_FILL);
			result->bools[result->boolCount++] = glIsEnabled(GL_POLYGON_OFFSET_LINE);
			result->bools[result->boolCount++] = glIsEnabled(GL_POLYGON_OFFSET_POINT);
			glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &result->floats[result->floatCount++]);
			glGetFloatv(GL_POLYGON_OFFSET_UNITS, &result->floats[result->floatCount++]);
			return;
		case hashString("stencil"):
			result->bools[result->boolCount++] = glIsEnabled(GL_STENCIL_TEST);
			glGetIntegerv(GL_STENCIL_WRITEMASK, &result->ints[result->intCount++]);
			glGetIntegerv(GL_STENCIL_BITS, &result->ints[result->intCount++]);
			glGetIntegerv(GL_STENCIL_VALUE_MASK, &result->ints[result->intCount++]);
			glGetIntegerv(GL_STENCIL_REF, &result->ints[result->intCount++]);
			glGetIntegerv(GL_STENCIL_FUNC, &result->ints[result->intCount++]);
			if (GLAD_GL_EXT_stencil_two_side) {
				glGetIntegerv(GL_STENCIL_BACK_WRITEMASK, &result->ints[result->intCount++]);
				glGetIntegerv(GL_STENCIL_BACK_VALUE_MASK, &result->ints[result->intCount++]);
				glGetIntegerv(GL_STENCIL_BACK_REF, &result->ints[result->intCount++]);
				glGetIntegerv(GL_STENCIL_BACK_FUNC, &result->ints[result->intCount++]);
			}
			return;
		case hashString("lineWidth"):
		case hashString("linewidth"):
			glGetFloatv(GL_LINE_WIDTH, &result->floats[result->floatCount++]);
			return;
		case hashString("pointSize"):
		case hashString("pointsize"):
			result->bools[result->boolCount++] = glIsEnabled(GL_PROGRAM_POINT_SIZE);
			glGetFloatv(GL_POINT_SIZE, &result->floats[result->floatCount++]);
			return;
		case hashString("pointSmooth"):
		case hashString("pointsmooth"): {
			GLboolean pointSmoothFlag = GL_FALSE;
			glGetBooleanv(GL_POINT_SMOOTH, &pointSmoothFlag);
			result->bools[result->boolCount++] = pointSmoothFlag;
			return;
		}
		default:
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
	}
}

static void GetScreenViewTrans(const GfxEmptyQuery*, GfxTranslateResult* result)
{
	result->error = nullptr;
	result->x = 0.0f;
	result->y = 0.0f;
	result->z = 0.0f;
}

static void SlaveMiniMap(const GfxBoolQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (minimap == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	minimap->SetSlaveMode(query->value);
}

static void ConfigMiniMap(const GfxMiniMapConfigQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (minimap == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	minimap->SetGeometry(query->px, query->py, query->sx, query->sy);
}

static void DrawMiniMap(const GfxBoolQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (minimap == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	if (!minimap->GetSlaveMode()) {
		result->error = &OPERATION_FAILED_ERROR;
		return;
	}

	if (query->value) {
		glPushMatrix();
		glScalef(globalRendering->viewSizeX, globalRendering->viewSizeY, 1.0f);
		minimap->DrawForReal(true, false, true);
		glPopMatrix();
	} else {
		minimap->DrawForReal(false, false, true);
	}
}

static void ObjectTextures(const CSolidObject* obj, bool push, GfxEmptyResult* result)
{
	if (obj == nullptr || obj->model == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	push ? CModelDrawerHelper::PushModelRenderState(obj->model) : CModelDrawerHelper::PopModelRenderState(obj->model);
}

static void ObjectShapeTextures(const SolidObjectDef* def, bool push, GfxEmptyResult* result)
{
	const auto* model = def != nullptr ? def->LoadModel() : nullptr;
	if (model == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	push ? CModelDrawerHelper::PushModelRenderState(model) : CModelDrawerHelper::PopModelRenderState(model);
}

static void ObjectShape(const SolidObjectDef* def, const GfxObjectShapeQuery* query, GfxEmptyResult* result)
{
	if (def == nullptr || def->LoadModel() == nullptr || unitDrawer == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	if (query->options.opaque) {
		unitDrawer->DrawIndividualDefOpaque(def, query->teamID, query->options.rawState, query->options.toScreen);
	} else {
		unitDrawer->DrawIndividualDefAlpha(def, query->teamID, query->options.rawState, query->options.toScreen);
	}
}

static const LocalModelPiece* ObjectPiece(const CSolidObject* obj, int32_t pieceID, GfxEmptyResult* result)
{
	// Lua's public piece IDs are one-based; LocalModel stores zero-based
	// indices.  Keep the native graphics surface on the same public contract.
	if (obj == nullptr || pieceID <= 0 || !obj->localModel.HasPiece(pieceID - 1)) {
		result->error = &NOT_FOUND_ERROR;
		return nullptr;
	}

	const LocalModelPiece* lmp = obj->localModel.GetPiece(pieceID - 1);
	if (lmp == nullptr || lmp->original == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return nullptr;
	}

	return lmp;
}

static void DrawObjectPiece(const CSolidObject* obj, int32_t pieceID, GfxEmptyResult* result)
{
	const LocalModelPiece* lmp = ObjectPiece(obj, pieceID, result);
	if (lmp == nullptr)
		return;

	S3DModelHelpers::BindLegacyAttrVBOs();
	lmp->original->DrawElements();
	S3DModelHelpers::UnbindLegacyAttrVBOs();
}

static void MultObjectPieceMatrix(const CSolidObject* obj, int32_t pieceID, GfxEmptyResult* result)
{
	const LocalModelPiece* lmp = ObjectPiece(obj, pieceID, result);
	if (lmp != nullptr)
		glMultMatrixf(lmp->GetModelSpaceMatrix());
}

// Mirror of LuaOpenGL.cpp's GLObjectDrawWithLuaMat: decide whether the draw
// below should use the object's Lua-assigned material, and pick the LOD it
// draws at. `hasLuaMatLOD == false` matches an omitted Lua argument (auto LOD),
// a non-negative LOD selects one explicitly, and a negative LOD forces the
// void-material path.
static bool ObjectDrawWithLuaMat(CSolidObject* obj, LuaObjType objType, bool hasLuaMatLOD, int32_t luaMatLOD)
{
	LuaObjectMaterialData* lmd = obj->GetLuaMaterialData();

	if (!lmd->Enabled())
		return false;

	if (!hasLuaMatLOD) {
		// calculate new LOD level
		lmd->UpdateCurrentLOD(objType, camera->ProjectedDistance(obj->pos), LuaObjectDrawer::GetDrawPassOpaqueMat());
		return true;
	}

	// set new LOD level manually
	if (luaMatLOD >= 0) {
		lmd->SetCurrentLOD(std::min(lmd->GetLODCount() - 1, static_cast<unsigned int>(luaMatLOD)));
		return true;
	}

	return false;
}

static void UnitCommon(const GfxUnitDrawQuery* query, bool applyTransform, bool defaultNoLuaCall, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	CUnit* unit = unitHandler.GetUnit(query->unitID);
	if (unit == nullptr || unitDrawer == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const bool useLuaMat = ObjectDrawWithLuaMat(unit, LUAOBJ_UNIT, query->options.hasLuaMatLOD, query->options.luaMatLOD);

	glPushAttrib(GL_ENABLE_BIT);

	if (!useLuaMat) {
		// "scoped" draw; this prevents any Lua-assigned
		// material(s) from being used by the call below
		(unit->GetLuaMaterialData())->PushLODCount(0);
	}

	if (query->options.doRawDraw) {
		if (applyTransform) {
			unitDrawer->DrawUnitTrans(unit, 0, 0, query->options.fullModel, query->options.noLuaCall);
		} else {
			unitDrawer->DrawUnitNoTrans(unit, 0, 0, query->options.fullModel, query->options.noLuaCall || defaultNoLuaCall);
		}
	} else {
		if (applyTransform) {
			unitDrawer->DrawIndividual(unit, query->options.noLuaCall);
		} else {
			unitDrawer->DrawIndividualNoTrans(unit, query->options.noLuaCall || defaultNoLuaCall);
		}
	}

	if (!useLuaMat) {
		(unit->GetLuaMaterialData())->PopLODCount();
	}

	glPopAttrib();
}

static void Unit(const GfxUnitDrawQuery* query, GfxEmptyResult* result) { UnitCommon(query, true, false, result); }
static void UnitRaw(const GfxUnitDrawQuery* query, GfxEmptyResult* result) { UnitCommon(query, false, true, result); }

static void UnitTextures(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	ObjectTextures(unitHandler.GetUnit(query->objectID), query->push, result);
}

static void UnitShape(const GfxObjectShapeQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	ObjectShape(unitDefHandler != nullptr ? unitDefHandler->GetUnitDefByID(query->defID) : nullptr, query, result);
}

static void UnitShapeTextures(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	ObjectShapeTextures(unitDefHandler != nullptr ? unitDefHandler->GetUnitDefByID(query->objectID) : nullptr, query->push, result);
}

static void UnitMultMatrix(const GfxIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->value, WasmUiVisibility::UnitAccess::InLos);
		if (u == nullptr) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}
		glMultMatrixf(u->drawTransform);
		return;
	}
	const CUnit* unit = unitHandler.GetUnit(query->value);
	if (unit == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	glMultMatrixf(unit->GetTransformMatrix());
}

static void UnitPiece(const GfxObjectPieceQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	DrawObjectPiece(unitHandler.GetUnit(query->objectID), query->pieceID, result);
}

static void UnitPieceMatrix(const GfxObjectPieceQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = WasmUiVisibility::FindUnitSnap(*snap, query->objectID, WasmUiVisibility::UnitAccess::InLos);
		if (u == nullptr || query->pieceID < 0 || static_cast<std::uint32_t>(query->pieceID) >= u->pieceCount) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}
		glMultMatrixf(snap->pieces[u->pieceOffset + query->pieceID].GetModelSpaceMatrix());
		return;
	}
	MultObjectPieceMatrix(unitHandler.GetUnit(query->objectID), query->pieceID, result);
}

static void UnitPieceMultMatrix(const GfxObjectPieceQuery* query, GfxEmptyResult* result)
{
	UnitPieceMatrix(query, result);
}

static void FeatureCommon(const GfxFeatureDrawQuery* query, bool applyTransform, bool defaultNoLuaCall, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	CFeature* feature = featureHandler.GetFeature(query->featureID);
	if (feature == nullptr || feature->model == nullptr || featureDrawer == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const bool useLuaMat = ObjectDrawWithLuaMat(feature, LUAOBJ_FEATURE, query->options.hasLuaMatLOD, query->options.luaMatLOD);

	glPushAttrib(GL_ENABLE_BIT);

	if (!useLuaMat) {
		// "scoped" draw; this prevents any Lua-assigned
		// material(s) from being used by the call below
		(feature->GetLuaMaterialData())->PushLODCount(0);
	}

	if (query->options.doRawDraw) {
		if (applyTransform) {
			featureDrawer->DrawFeatureTrans(feature, 0, 0, false, query->options.noLuaCall);
		} else {
			featureDrawer->DrawFeatureNoTrans(feature, 0, 0, false, query->options.noLuaCall || defaultNoLuaCall);
		}
	} else {
		if (applyTransform) {
			featureDrawer->DrawIndividual(feature, query->options.noLuaCall);
		} else {
			featureDrawer->DrawIndividualNoTrans(feature, query->options.noLuaCall || defaultNoLuaCall);
		}
	}

	if (!useLuaMat) {
		(feature->GetLuaMaterialData())->PopLODCount();
	}

	glPopAttrib();
}

static void Feature(const GfxFeatureDrawQuery* query, GfxEmptyResult* result) { FeatureCommon(query, true, false, result); }
static void FeatureRaw(const GfxFeatureDrawQuery* query, GfxEmptyResult* result) { FeatureCommon(query, false, true, result); }

static void FeatureTextures(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	ObjectTextures(featureHandler.GetFeature(query->objectID), query->push, result);
}

static void FeatureShape(const GfxObjectShapeQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	ObjectShape(featureDefHandler != nullptr ? featureDefHandler->GetFeatureDefByID(query->defID) : nullptr, query, result);
}

static void FeatureShapeTextures(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	ObjectShapeTextures(featureDefHandler != nullptr ? featureDefHandler->GetFeatureDefByID(query->objectID) : nullptr, query->push, result);
}

static void FeatureMultMatrix(const GfxIntQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->value);
		if (f == nullptr) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}
		glMultMatrixf(f->drawTransform);
		return;
	}
	const CFeature* feature = featureHandler.GetFeature(query->value);
	if (feature == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	glMultMatrixf(feature->GetTransformMatrixRef());
}

static void FeaturePiece(const GfxObjectPieceQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}
	DrawObjectPiece(featureHandler.GetFeature(query->objectID), query->pieceID, result);
}

static void FeaturePieceMatrix(const GfxObjectPieceQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* f = WasmUiVisibility::FindFeatureSnap(*snap, query->objectID);
		if (f == nullptr || query->pieceID < 0 || static_cast<std::uint32_t>(query->pieceID) >= f->pieceCount) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}
		glMultMatrixf(snap->pieces[f->pieceOffset + query->pieceID].GetModelSpaceMatrix());
		return;
	}
	MultObjectPieceMatrix(featureHandler.GetFeature(query->objectID), query->pieceID, result);
}

static void FeaturePieceMultMatrix(const GfxObjectPieceQuery* query, GfxEmptyResult* result)
{
	FeaturePieceMatrix(query, result);
}

static const CUnit* DrawUnitForTransform(int32_t unitID)
{
	if (SimRenderBridge::RenderSnapshotPtr() != nullptr)
		return nullptr;
	const CUnit* unit = unitHandler.GetUnit(unitID);
	while (unit != nullptr && unit->GetTransporter() != nullptr) {
		unit = unit->GetTransporter();
	}
	return unit;
}

static void DrawListAtUnit(const GfxDrawListAtUnitQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const auto listIt = nativeDisplayLists.find(query->listID);
	if (listIt == nativeDisplayLists.end()) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}
	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		const auto* u = snap->FindUnit(query->unitID);
		if (u == nullptr) {
			result->error = &NOT_FOUND_ERROR;
			return;
		}
		const float3 drawPos = query->useMidPos ? u->drawMidPos : u->drawPos;
		glPushMatrix();
		glTranslatef(drawPos.x, drawPos.y, drawPos.z);
		glRotatef(query->degrees, query->rot.x, query->rot.y, query->rot.z);
		glScalef(query->scale.x, query->scale.y, query->scale.z);
		RenderProfile::AddDisplayList(listIt->second.id);
		glCallList(listIt->second.id);
		glPopMatrix();
		return;
	}
	const CUnit* unit = DrawUnitForTransform(query->unitID);
	if (unit == nullptr) {
		result->error = &NOT_FOUND_ERROR;
		return;
	}

	const float3 drawPos = query->useMidPos ? unit->drawMidPos : unit->drawPos;
	glPushMatrix();
	glTranslatef(drawPos.x, drawPos.y, drawPos.z);
	glRotatef(query->degrees, query->rot.x, query->rot.y, query->rot.z);
	glScalef(query->scale.x, query->scale.y, query->scale.z);
	RenderProfile::AddDisplayList(listIt->second.id);
	glCallList(listIt->second.id);
	glPopMatrix();
}

static void DrawFuncAtUnit(const GfxDrawFuncAtUnitQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	const CUnit* unit = DrawUnitForTransform(query->unitID);
	if (unit == nullptr || query->callback == nullptr) {
		result->error = unit == nullptr ? &NOT_FOUND_ERROR : &INVALID_ARGUMENT_ERROR;
		return;
	}

	const float3 drawPos = query->useMidPos ? unit->drawMidPos : unit->drawPos;
	glPushMatrix();
	glTranslatef(drawPos.x, drawPos.y, drawPos.z);
	query->callback(query->userData);
	glPopMatrix();
}

static void MatrixMode(const GfxMatrixModeQuery* query, GfxEmptyResult* result) { result->error = nullptr; glMatrixMode(query->mode); }
static void LoadIdentity(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; glLoadIdentity(); }
static void LoadMatrix(const GfxMatrixQuery* query, GfxEmptyResult* result) { result->error = nullptr; glLoadMatrixf(query->values); }
static void MultMatrix(const GfxMatrixQuery* query, GfxEmptyResult* result) { result->error = nullptr; glMultMatrixf(query->values); }
static void PushMatrix(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; glPushMatrix(); }
static void PopMatrix(const GfxEmptyQuery*, GfxEmptyResult* result) { result->error = nullptr; glPopMatrix(); }
static void Translate(const GfxTranslateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glTranslatef(query->x, query->y, query->z); }
static void Scale(const GfxScaleQuery* query, GfxEmptyResult* result) { result->error = nullptr; glScalef(query->x, query->y, query->z); }
static void Rotate(const GfxRotateQuery* query, GfxEmptyResult* result) { result->error = nullptr; glRotatef(query->degrees, query->x, query->y, query->z); }
static void Ortho(const GfxOrthoQuery* query, GfxEmptyResult* result) { result->error = nullptr; glOrtho(query->left, query->right, query->bottom, query->top, query->nearVal, query->farVal); }
static void Frustum(const GfxFrustumQuery* query, GfxEmptyResult* result) { result->error = nullptr; glFrustum(query->left, query->right, query->bottom, query->top, query->nearVal, query->farVal); }

static void GetMatrixData(const GfxGetMatrixDataQuery* query, GfxGetMatrixDataResult* result)
{
	result->error = nullptr;
	std::fill(std::begin(result->values), std::end(result->values), 0.0f);
	if (query->mode >= GFX_MATRIX_VIEWPROJECTIONINVERSE && query->mode <= GFX_MATRIX_SHADOW) {
		if (camera == nullptr) {
			result->error = &NOT_READY_ERROR;
			return;
		}
		const CMatrix44f* matrix = nullptr;
		switch (query->mode) {
			case GFX_MATRIX_VIEWPROJECTION:          matrix = &camera->GetViewProjectionMatrix();          break;
			case GFX_MATRIX_VIEWPROJECTIONINVERSE:  matrix = &camera->GetViewProjectionMatrixInverse();  break;
			case GFX_MATRIX_VIEW:                   matrix = &camera->GetViewMatrix();                   break;
			case GFX_MATRIX_VIEWINVERSE:            matrix = &camera->GetViewMatrixInverse();            break;
			case GFX_MATRIX_PROJECTION:             matrix = &camera->GetProjectionMatrix();             break;
			case GFX_MATRIX_PROJECTIONINVERSE:     matrix = &camera->GetProjectionMatrixInverse();     break;
			case GFX_MATRIX_BILLBOARD:              matrix = &camera->GetBillBoardMatrix();              break;
			case GFX_MATRIX_SHADOW:                matrix = &shadowHandler.GetShadowMatrix();           break;
		}
		if (matrix == nullptr) {
			result->error = &INVALID_ARGUMENT_ERROR;
			return;
		}
		std::memcpy(result->values, matrix->m, sizeof(result->values));
		return;
	}
	glGetFloatv(MatrixModeToPName(query->mode), result->values);
}

static void Vertex(const GfxVertexQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	if (profiledVertexCount != nullptr)
		++*profiledVertexCount;
	switch (query->count) {
		case 2: glVertex2f(query->x, query->y); return;
		case 4: glVertex4f(query->x, query->y, query->z, query->w); return;
		default: glVertex3f(query->x, query->y, query->z); return;
	}
}

static void Normal(const GfxTranslateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glNormal3f(query->x, query->y, query->z);
}

static void TexCoord(const GfxVertexQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	switch (query->count) {
		case 1: glTexCoord1f(query->x); return;
		case 2: glTexCoord2f(query->x, query->y); return;
		case 3: glTexCoord3f(query->x, query->y, query->z); return;
		default: glTexCoord4f(query->x, query->y, query->z, query->w); return;
	}
}

static void MultiTexCoord(const GfxMultiTexCoordQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (globalRendering != nullptr && (query->texNum < 0 || query->texNum >= CGlobalRendering::MAX_TEXTURE_UNITS)) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	const GLenum texUnit = GL_TEXTURE0 + query->texNum;
	switch (query->count) {
		case 1: glMultiTexCoord1f(texUnit, query->s); return;
		case 2: glMultiTexCoord2f(texUnit, query->s, query->t); return;
		case 3: glMultiTexCoord3f(texUnit, query->s, query->t, query->r); return;
		default: glMultiTexCoord4f(texUnit, query->s, query->t, query->r, query->q); return;
	}
}

static void Color(const GfxColorQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glColor4f(query->r, query->g, query->b, query->a);
}

static void SecondaryColor(const GfxTranslateQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glSecondaryColor3f(query->x, query->y, query->z);
}

static void FogCoord(const GfxFloatQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glFogCoordf(query->value);
}

static void EdgeFlag(const GfxBoolQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glEdgeFlag(query->value);
}

static void Rect(const GfxRectQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	glRectf(query->x1, query->y1, query->x2, query->y2);
}

static void TexRect(const GfxTexRectQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;
	RenderProfile::AddDraw(GL_QUADS, 4);
	glBegin(GL_QUADS);
	glTexCoord2f(query->s1, query->t1); glVertex2f(query->x1, query->y1);
	glTexCoord2f(query->s2, query->t1); glVertex2f(query->x2, query->y1);
	glTexCoord2f(query->s2, query->t2); glVertex2f(query->x2, query->y2);
	glTexCoord2f(query->s1, query->t2); glVertex2f(query->x1, query->y2);
	glEnd();
}

static void Shape(const GfxShapeQuery* query, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (query->vertices == nullptr && query->vertexCount > 0) {
		result->error = &INVALID_ARGUMENT_ERROR;
		return;
	}

	uint32_t vertexCount = 0;
	glBegin(query->primitive);
	for (uint32_t i = 0; i < query->vertexCount; ++i) {
		const GfxVertexData& vertex = query->vertices[i];
		if (vertex.hasColor)
			glColor4fv(vertex.color);
		if (vertex.hasTexCoord)
			glTexCoord2fv(vertex.texCoord);
		if (vertex.hasNormal)
			glNormal3fv(vertex.normal);
		if (vertex.hasVertex) {
			glVertex3fv(vertex.vertex);
			++vertexCount;
		}
	}
	glEnd();
	RenderProfile::AddDraw(query->primitive, vertexCount);
}

static void Billboard(const GfxEmptyQuery*, GfxEmptyResult* result)
{
	result->error = nullptr;

	if (camera == nullptr) {
		result->error = &NOT_READY_ERROR;
		return;
	}

	glMultMatrixf(camera->GetBillBoardMatrix());
}

} // namespace

void CleanupNativeGfxResources(bool keepMenuResources)
{
	// Release cached object material handles before deleting the shaders and
	// display lists they reference.
	CleanupNativeObjectMaterials();

	for (size_t unit = 0; unit < depthCompareUnits.size(); ++unit) {
		if (depthCompareUnits.test(unit))
			glBindSampler(unit, 0);
		if (depthCompareSamplers[unit] != 0)
			glDeleteSamplers(1, &depthCompareSamplers[unit]);
		depthCompareSamplers[unit] = 0;
	}
	depthCompareUnits.reset();

	const auto clean = [keepMenuResources](auto& objects, auto&& destroy) {
		std::erase_if(objects, [&](auto& entry) {
			if (keepMenuResources && entry.second.menuOwned)
				return false;
			destroy(entry.second);
			return true;
		});
	};
	const auto destructor = [](auto&) {};

	// VAOs reference VBOs; neither may survive the context. Model VBO wrappers
	// borrow their buffer and destroy only the buffers they actually own.
	clean(nativeVAOs, destructor);
	// ... and those model buffers go with the match, whoever wraps them. A menu VAO that drew from
	// one, also if the wrapper was deleted before, or from a match's own buffer forgets it: its slot
	// is free again, and the GL object, which remembers the buffer, is made anew.
	const auto borrowed = [](const NativeVBO& vbo) { return vbo.vbo != vbo.owned.get(); };
	for (auto& [id, vao]: nativeVAOs) {
		bool changed = false;
		for (uint32_t NativeVAO::*slot: {&NativeVAO::vertexVBO, &NativeVAO::instanceVBO, &NativeVAO::indexVBO}) {
			if (vao.*slot == 0)
				continue;
			const NativeVBO* vbo = GetNativeVBO(vao.*slot);
			if (vbo != nullptr && vbo->menuOwned && !borrowed(*vbo))
				continue;
			vao.*slot = 0;
			changed = true;
		}
		if (!changed)
			continue;
		vao.vao->Delete();
		vao.rawID = vao.vao->GetId();
		// the queued draws are ranges of the buffers that go
		vao.submissions.clear();
		vao.baseInstance = 0;
	}
	std::erase_if(nativeVBOs, [&](const auto& entry) { return borrowed(entry.second); });
	clean(nativeVBOs, destructor);
	clean(nativeFonts, destructor);

	std::erase_if(nativeAtlases, [&](const NativeAtlas& entry) { return !keepMenuResources || !entry.menuOwned; });
	nativeAtlasMap.clear();
	for (size_t i = 0; i < nativeAtlases.size(); ++i)
		nativeAtlasMap[nativeAtlases[i].atlas.GetName()] = i;

	clean(nativeTextures, [](NativeTexture& texture) { DeleteNativeTexture(texture); });
	clean(nativeShaders, [](NativeShaderProgram& program) { DeleteShaderProgram(program); });
	activeNativeShader = 0;
	clean(nativeRBOs, [](NativeRBO& object) { glDeleteRenderbuffersEXT(1, &object.id); });
	clean(nativeFBOs, [](NativeFBO& object) { glDeleteFramebuffersEXT(1, &object.id); });
	clean(nativeDisplayLists, [](NativeDisplayList& list) {
		RenderProfile::DeleteDisplayList(list.id);
		glDeleteLists(list.id, 1);
	});
	clean(nativeQueries, [](NativeQuery& query) { glDeleteQueries(1, &query.id); });
	clean(nativeFences, [](NativeFence& fence) { glDeleteSync(fence.sync); });
	clean(nativeReadbacks, [](NativeReadback& readback) {
		glBindBuffer(GL_COPY_WRITE_BUFFER, readback.id);
		glUnmapBuffer(GL_COPY_WRITE_BUFFER);
		glBindBuffer(GL_COPY_WRITE_BUFFER, 0);
		glDeleteBuffers(1, &readback.id);
	});
}

using spring::frame_stage::ProfiledHostCall;

const GfxApi GFX_API = {
	.HasExtension = ProfiledHostCall<HasExtension>(),
	.GetNumber = ProfiledHostCall<GetNumber>(),
	.GetString = ProfiledHostCall<GetString>(),
	.GetViewSizes = ProfiledHostCall<GetViewSizes>(),
	.GetViewRange = ProfiledHostCall<GetViewRange>(),
	.GetShadowMapParams = ProfiledHostCall<GetShadowMapParams>(),
	.GetAtmosphere = ProfiledHostCall<GetAtmosphere>(),
	.GetSun = ProfiledHostCall<GetSun>(),
	.GetWaterRendering = ProfiledHostCall<GetWaterRendering>(),
	.GetMapRendering = ProfiledHostCall<GetMapRendering>(),
	.ResetState = ProfiledHostCall<ResetState>(),
	.Clear = ProfiledHostCall<Clear>(),
	.Flush = ProfiledHostCall<Flush>(),
	.Finish = ProfiledHostCall<Finish>(),
	.SwapBuffers = ProfiledHostCall<NativeSwapBuffers>(),
	.ResetMatrices = ProfiledHostCall<ResetMatrices>(),
	.DepthTest = ProfiledHostCall<DepthTest>(),
	.DepthMask = ProfiledHostCall<DepthMask>(),
	.Culling = ProfiledHostCall<Culling>(),
	.CullFace = ProfiledHostCall<CullFace>(),
	.Blending = ProfiledHostCall<Blending>(),
	.BlendFunc = ProfiledHostCall<BlendFunc>(),
	.BlendFuncSeparate = ProfiledHostCall<BlendFuncSeparate>(),
	.BlendEquation = ProfiledHostCall<BlendEquation>(),
	.BlendEquationSeparate = ProfiledHostCall<BlendEquationSeparate>(),
	.ColorMask = ProfiledHostCall<ColorMask>(),
	.AlphaTest = ProfiledHostCall<AlphaTest>(),
	.AlphaToCoverage = ProfiledHostCall<AlphaToCoverage>(),
	.StencilTest = ProfiledHostCall<StencilTest>(),
	.StencilFunc = ProfiledHostCall<StencilFunc>(),
	.StencilFuncSeparate = ProfiledHostCall<StencilFuncSeparate>(),
	.StencilMask = ProfiledHostCall<StencilMask>(),
	.StencilMaskSeparate = ProfiledHostCall<StencilMaskSeparate>(),
	.StencilOp = ProfiledHostCall<StencilOp>(),
	.StencilOpSeparate = ProfiledHostCall<StencilOpSeparate>(),
	.PolygonMode = ProfiledHostCall<PolygonMode>(),
	.PolygonOffset = ProfiledHostCall<PolygonOffset>(),
	.LogicOp = ProfiledHostCall<LogicOp>(),
	.ShadeModel = ProfiledHostCall<ShadeModel>(),
	.Scissor = ProfiledHostCall<Scissor>(),
	.Viewport = ProfiledHostCall<Viewport>(),
	.LineWidth = ProfiledHostCall<LineWidth>(),
	.LineStipple = ProfiledHostCall<LineStipple>(),
	.PointSize = ProfiledHostCall<PointSize>(),
	.PointSprite = ProfiledHostCall<PointSprite>(),
	.PointParameter = ProfiledHostCall<PointParameter>(),
	.ClipPlane = ProfiledHostCall<ClipPlane>(),
	.ClipDistance = ProfiledHostCall<ClipDistance>(),
	.PushAttrib = ProfiledHostCall<PushAttrib>(),
	.PopAttrib = ProfiledHostCall<PopAttrib>(),
	.DepthClamp = ProfiledHostCall<DepthClamp>(),
	.Fog = ProfiledHostCall<Fog>(),
	.Lighting = ProfiledHostCall<Lighting>(),
	.Light = ProfiledHostCall<Light>(),
	.Material = ProfiledHostCall<Material>(),
	.TexEnv = ProfiledHostCall<TexEnv>(),
	.TextEnv = ProfiledHostCall<TexEnv>(),
	.MultiTexEnv = ProfiledHostCall<MultiTexEnv>(),
	.TexGen = ProfiledHostCall<TexGen>(),
	.MultiTexGen = ProfiledHostCall<MultiTexGen>(),
	.DispatchCompute = ProfiledHostCall<DispatchCompute>(),
	.MemoryBarrier = ProfiledHostCall<MemoryBarrier>(),
	.ActiveTexture = ProfiledHostCall<ActiveTexture>(),
	.ObjectLabel = ProfiledHostCall<ObjectLabel>(),
	.PushDebugGroup = ProfiledHostCall<PushDebugGroup>(),
	.PopDebugGroup = ProfiledHostCall<PopDebugGroup>(),
	.CreateShader = ProfiledHostCall<CreateShader>(),
	.DeleteShader = ProfiledHostCall<DeleteShader>(),
	.UseShader = ProfiledHostCall<UseShader>(),
	.ActiveShader = ProfiledHostCall<ActiveShader>(),
	.GetShaderLog = ProfiledHostCall<GetShaderLog>(),
	.GetUniformLocation = ProfiledHostCall<GetUniformLocation>(),
	.GetActiveUniforms = ProfiledHostCall<GetActiveUniforms>(),
	.Uniform = ProfiledHostCall<Uniform>(),
	.UniformInt = ProfiledHostCall<UniformInt>(),
	.UniformArrayFloat = ProfiledHostCall<UniformArrayFloat>(),
	.UniformArrayInt = ProfiledHostCall<UniformArrayInt>(),
	.UniformMatrix = ProfiledHostCall<UniformMatrix>(),
	.GetSubroutineIndex = ProfiledHostCall<GetSubroutineIndex>(),
	.UniformSubroutine = ProfiledHostCall<UniformSubroutine>(),
	.SetGeometryShaderParameter = ProfiledHostCall<SetGeometryShaderParameter>(),
	.SetTesselationShaderParameter = ProfiledHostCall<SetTesselationShaderParameter>(),
	.GetEngineUniformBufferDef = ProfiledHostCall<GetEngineUniformBufferDef>(),
	.GetEngineModelUniformDataDef = ProfiledHostCall<GetEngineModelUniformDataDef>(),
	.GetEngineModelUniformDataSize = ProfiledHostCall<GetEngineModelUniformDataSize>(),
	.SetUnitBufferUniforms = ProfiledHostCall<SetUnitBufferUniforms>(),
	.SetFeatureBufferUniforms = ProfiledHostCall<SetFeatureBufferUniforms>(),
	.CreateTexture = ProfiledHostCall<CreateTexture>(),
	.DeleteTexture = ProfiledHostCall<DeleteTexture>(),
	.DeleteTextureFBO = ProfiledHostCall<DeleteTextureFBO>(),
	.BindTexture = ProfiledHostCall<BindTexture>(),
	.TextureInfo = ProfiledHostCall<TextureInfo>(),
	.GetEngineTextureNames = ProfiledHostCall<GetEngineTextureNames>(),
	.GetConsoleCommands = ProfiledHostCall<GetConsoleCommands>(),
	.ChangeTextureParams = ProfiledHostCall<ChangeTextureParams>(),
	.CopyToTexture = ProfiledHostCall<CopyToTexture>(),
	.UploadTexture = ProfiledHostCall<UploadTexture>(),
	.GenerateMipmap = ProfiledHostCall<GenerateMipmap>(),
	.BindImageTexture = ProfiledHostCall<BindImageTexture>(),
	.ReadPixels = ProfiledHostCall<ReadPixels>(),
	.CreateRBO = ProfiledHostCall<CreateRBO>(),
	.DeleteRBO = ProfiledHostCall<DeleteRBO>(),
	.GetRBOInfo = ProfiledHostCall<GetRBOInfo>(),
	.CreateFBO = ProfiledHostCall<CreateFBO>(),
	.SetFBOAttachment = ProfiledHostCall<SetFBOAttachment>(),
	.SetFBODrawBuffers = ProfiledHostCall<SetFBODrawBuffers>(),
	.SetFBOReadBuffer = ProfiledHostCall<SetFBOReadBuffer>(),
	.DeleteFBO = ProfiledHostCall<DeleteFBO>(),
	.IsValidFBO = ProfiledHostCall<IsValidFBO>(),
	.ActiveFBO = ProfiledHostCall<ActiveFBO>(),
	.RawBindFBO = ProfiledHostCall<RawBindFBO>(),
	.BlitFBO = ProfiledHostCall<BlitFBO>(),
	.ClearAttachmentFBO = ProfiledHostCall<ClearAttachmentFBO>(),
	.GetVAO = ProfiledHostCall<GetVAO>(),
	.DeleteVAO = ProfiledHostCall<DeleteVAO>(),
	.AttachVertexBufferVAO = ProfiledHostCall<AttachVertexBufferVAO>(),
	.AttachInstanceBufferVAO = ProfiledHostCall<AttachInstanceBufferVAO>(),
	.AttachIndexBufferVAO = ProfiledHostCall<AttachIndexBufferVAO>(),
	.DrawArraysVAO = ProfiledHostCall<DrawArraysVAO>(),
	.DrawElementsVAO = ProfiledHostCall<DrawElementsVAO>(),
	.ClearSubmissionVAO = ProfiledHostCall<ClearSubmissionVAO>(),
	.AddUnitsToSubmissionVAO = ProfiledHostCall<AddUnitsToSubmissionVAO>(),
	.AddFeaturesToSubmissionVAO = ProfiledHostCall<AddFeaturesToSubmissionVAO>(),
	.AddUnitDefsToSubmissionVAO = ProfiledHostCall<AddUnitDefsToSubmissionVAO>(),
	.AddFeatureDefsToSubmissionVAO = ProfiledHostCall<AddFeatureDefsToSubmissionVAO>(),
	.RemoveFromSubmissionVAO = ProfiledHostCall<RemoveFromSubmissionVAO>(),
	.SubmitVAO = ProfiledHostCall<SubmitVAO>(),
	.GetVBO = ProfiledHostCall<GetVBO>(),
	.DeleteVBO = ProfiledHostCall<DeleteVBO>(),
	.DefineVBO = ProfiledHostCall<DefineVBO>(),
	.GetVBOInfo = ProfiledHostCall<GetVBOInfo>(),
	.UploadVBO = ProfiledHostCall<UploadVBO>(),
	.DownloadVBO = ProfiledHostCall<DownloadVBO>(),
	.ClearVBO = ProfiledHostCall<ClearVBO>(),
	.ModelsVBO = ProfiledHostCall<ModelsVBO>(),
	.InstanceDataFromUnitDefsVBO = ProfiledHostCall<InstanceDataFromUnitDefsVBO>(),
	.InstanceDataFromFeatureDefsVBO = ProfiledHostCall<InstanceDataFromFeatureDefsVBO>(),
	.InstanceDataFromUnitsVBO = ProfiledHostCall<InstanceDataFromUnitsVBO>(),
	.InstanceDataFromFeaturesVBO = ProfiledHostCall<InstanceDataFromFeaturesVBO>(),
	.MatrixDataFromProjectilesVBO = ProfiledHostCall<MatrixDataFromProjectilesVBO>(),
	.BindBufferRangeVBO = ProfiledHostCall<BindBufferRangeVBO>(),
	.UnbindBufferRangeVBO = ProfiledHostCall<UnbindBufferRangeVBO>(),
	.DumpDefinitionVBO = ProfiledHostCall<DumpDefinitionVBO>(),
	.CopyToVBO = ProfiledHostCall<CopyToVBO>(),
	.GetIDVBO = ProfiledHostCall<GetIDVBO>(),
	.RenderToTexture = ProfiledHostCall<RenderToTexture>(),
	.CreateTextureAtlas = ProfiledHostCall<CreateTextureAtlas>(),
	.FinalizeTextureAtlas = ProfiledHostCall<FinalizeTextureAtlas>(),
	.DeleteTextureAtlas = ProfiledHostCall<DeleteTextureAtlas>(),
	.AddAtlasTexture = ProfiledHostCall<AddAtlasTexture>(),
	.GetAtlasTexture = ProfiledHostCall<GetAtlasTexture>(),
	.GetEngineAtlasTextures = ProfiledHostCall<GetEngineAtlasTextures>(),
	.SaveImage = ProfiledHostCall<SaveImage>(),
	.CreateList = ProfiledHostCall<CreateList>(),
	.CallList = ProfiledHostCall<CallList>(),
	.DeleteList = ProfiledHostCall<DeleteList>(),
	.CreateQuery = ProfiledHostCall<CreateQuery>(),
	.DeleteQuery = ProfiledHostCall<DeleteQuery>(),
	.RunQuery = ProfiledHostCall<RunQuery>(),
	.GetQuery = ProfiledHostCall<GetQuery>(),
	.GetGlobalTexNames = ProfiledHostCall<GetGlobalTexNames>(),
	.GetGlobalTexCoords = ProfiledHostCall<GetGlobalTexCoords>(),
	.BeginText = ProfiledHostCall<BeginText>(),
	.Text = ProfiledHostCall<Text>(),
	.EndText = ProfiledHostCall<EndText>(),
	.GetTextWidth = ProfiledHostCall<GetTextWidth>(),
	.GetTextHeight = ProfiledHostCall<GetTextHeight>(),
	.AddFallbackFont = ProfiledHostCall<AddFallbackFont>(),
	.ClearFallbackFonts = ProfiledHostCall<ClearFallbackFonts>(),
	.LoadFont = ProfiledHostCall<LoadFont>(),
	.DeleteFont = ProfiledHostCall<DeleteFont>(),
	.GetFontInfo = ProfiledHostCall<GetFontInfo>(),
	.FontBegin = ProfiledHostCall<FontBegin>(),
	.FontEnd = ProfiledHostCall<FontEnd>(),
	.FontPrint = ProfiledHostCall<FontPrint>(),
	.FontPrintWorld = ProfiledHostCall<FontPrintWorld>(),
	.FontSubmitBuffered = ProfiledHostCall<FontSubmitBuffered>(),
	.FontWrapText = ProfiledHostCall<FontWrapText>(),
	.FontGetTextWidth = ProfiledHostCall<FontGetTextWidth>(),
	.FontGetTextHeight = ProfiledHostCall<FontGetTextHeight>(),
	.FontSetTextColor = ProfiledHostCall<FontSetTextColor>(),
	.FontSetOutlineColor = ProfiledHostCall<FontSetOutlineColor>(),
	.FontSetAutoOutlineColor = ProfiledHostCall<FontSetAutoOutlineColor>(),
	.FontBindTexture = ProfiledHostCall<FontBindTexture>(),
	.BeginEnd = ProfiledHostCall<BeginEnd>(),
	.PushPopMatrix = ProfiledHostCall<PushPopMatrix>(),
	.UnsafeState = ProfiledHostCall<UnsafeState>(),
	.DrawGroundCircle = ProfiledHostCall<DrawGroundCircle>(),
	.DrawGroundQuad = ProfiledHostCall<DrawGroundQuad>(),
	.GetFixedState = ProfiledHostCall<GetFixedState>(),
	.GetScreenViewTrans = ProfiledHostCall<GetScreenViewTrans>(),
	.SlaveMiniMap = ProfiledHostCall<SlaveMiniMap>(),
	.ConfigMiniMap = ProfiledHostCall<ConfigMiniMap>(),
	.DrawMiniMap = ProfiledHostCall<DrawMiniMap>(),
	.Unit = ProfiledHostCall<Unit>(),
	.UnitRaw = ProfiledHostCall<UnitRaw>(),
	.UnitTextures = ProfiledHostCall<UnitTextures>(),
	.UnitShape = ProfiledHostCall<UnitShape>(),
	.UnitShapeTextures = ProfiledHostCall<UnitShapeTextures>(),
	.UnitMultMatrix = ProfiledHostCall<UnitMultMatrix>(),
	.UnitPiece = ProfiledHostCall<UnitPiece>(),
	.UnitPieceMatrix = ProfiledHostCall<UnitPieceMatrix>(),
	.UnitPieceMultMatrix = ProfiledHostCall<UnitPieceMultMatrix>(),
	.Feature = ProfiledHostCall<Feature>(),
	.FeatureRaw = ProfiledHostCall<FeatureRaw>(),
	.FeatureTextures = ProfiledHostCall<FeatureTextures>(),
	.FeatureShape = ProfiledHostCall<FeatureShape>(),
	.FeatureShapeTextures = ProfiledHostCall<FeatureShapeTextures>(),
	.FeatureMultMatrix = ProfiledHostCall<FeatureMultMatrix>(),
	.FeaturePiece = ProfiledHostCall<FeaturePiece>(),
	.FeaturePieceMatrix = ProfiledHostCall<FeaturePieceMatrix>(),
	.FeaturePieceMultMatrix = ProfiledHostCall<FeaturePieceMultMatrix>(),
	.DrawListAtUnit = ProfiledHostCall<DrawListAtUnit>(),
	.DrawFuncAtUnit = ProfiledHostCall<DrawFuncAtUnit>(),
	.MatrixMode = ProfiledHostCall<MatrixMode>(),
	.LoadIdentity = ProfiledHostCall<LoadIdentity>(),
	.LoadMatrix = ProfiledHostCall<LoadMatrix>(),
	.MultMatrix = ProfiledHostCall<MultMatrix>(),
	.PushMatrix = ProfiledHostCall<PushMatrix>(),
	.PopMatrix = ProfiledHostCall<PopMatrix>(),
	.Translate = ProfiledHostCall<Translate>(),
	.Scale = ProfiledHostCall<Scale>(),
	.Rotate = ProfiledHostCall<Rotate>(),
	.Ortho = ProfiledHostCall<Ortho>(),
	.Frustum = ProfiledHostCall<Frustum>(),
	.GetMatrixData = ProfiledHostCall<GetMatrixData>(),
	.Vertex = ProfiledHostCall<Vertex>(),
	.Normal = ProfiledHostCall<Normal>(),
	.TexCoord = ProfiledHostCall<TexCoord>(),
	.MultiTexCoord = ProfiledHostCall<MultiTexCoord>(),
	.Color = ProfiledHostCall<Color>(),
	.SecondaryColor = ProfiledHostCall<SecondaryColor>(),
	.FogCoord = ProfiledHostCall<FogCoord>(),
	.EdgeFlag = ProfiledHostCall<EdgeFlag>(),
	.Rect = ProfiledHostCall<Rect>(),
	.TexRect = ProfiledHostCall<TexRect>(),
	.Shape = ProfiledHostCall<Shape>(),
	.Billboard = ProfiledHostCall<Billboard>(),
	.IsQueryAvailable = ProfiledHostCall<IsQueryAvailable>(),
	.CreateFence = ProfiledHostCall<CreateFence>(),
	.IsFenceSignaled = ProfiledHostCall<IsFenceSignaled>(),
	.DeleteFence = ProfiledHostCall<DeleteFence>(),
	.CreateReadback = ProfiledHostCall<CreateReadback>(),
	.CopyVBOToReadback = ProfiledHostCall<CopyVBOToReadback>(),
	.ReadReadback = ProfiledHostCall<ReadReadback>(),
	.DeleteReadback = ProfiledHostCall<DeleteReadback>(),
	.QueryCounter = ProfiledHostCall<QueryCounter>(),
	.PreloadTexture = ProfiledHostCall<PreloadTexture>(),
	.TexturePreloadState = ProfiledHostCall<TexturePreloadState>(),
	.DrawElementsIndirectVAO = ProfiledHostCall<DrawElementsIndirectVAO>(),
	.BindDepthTexture = ProfiledHostCall<BindDepthTexture>(),
	.StartShader = ProfiledHostCall<StartShader>(),
	.ShaderState = ProfiledHostCall<ShaderState>(),
	.MultiDrawElementsIndirectVAO = ProfiledHostCall<MultiDrawElementsIndirectVAO>(),
	.KeepUploadsVBO = ProfiledHostCall<KeepUploadsVBO>(),
};
