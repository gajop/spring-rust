/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <stdint.h>
#include "CommonTypes.h"

// @see rts/Lua/LuaOpenGL.cpp

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Graphics API (unsynced, draw-call context)
// Subset of Lua's gl.* surface. Calls that mutate GL state should be issued
// from a draw callin such as DrawScreen.
// ============================================================================

struct GfxEmptyQuery { uint8_t _unused; };
struct GfxEmptyResult { const Error* error; };

struct GfxBoolQuery { bool value; };
struct GfxIntQuery { int32_t value; };
struct GfxUIntQuery { uint32_t value; };
struct GfxFloatQuery { float value; };
struct GfxStringQuery { const char* value; };

// The numeric values are the OpenGL values exposed by Lua's GL constants.
// Keep this separate from the boolean Culling operation: Lua accepts both
// gl.Culling(false) and gl.Culling(GL_FRONT), and a typed WASM caller should
// not have to pass an unvalidated integer for the latter form.
enum GfxCullFace : uint32_t {
	GFX_CULL_FACE_FRONT = 0x0404,
	GFX_CULL_FACE_BACK = 0x0405,
	GFX_CULL_FACE_FRONT_AND_BACK = 0x0408,
};
struct GfxCullFaceQuery { GfxCullFace face; };

struct GfxBoolResult { const Error* error; bool value; };
struct GfxIntResult { const Error* error; int32_t value; };
struct GfxUIntResult { const Error* error; uint32_t value; };
struct GfxUInt64Result { const Error* error; uint64_t value; };
struct GfxFloatResult { const Error* error; float value; };
struct GfxStringResult { const Error* error; const char* value; };

struct GfxGetNumberQuery { uint32_t pname; uint32_t maxValues; };
struct GfxGetNumberResult { const Error* error; float values[16]; uint32_t count; };

struct GfxGetStringQuery { uint32_t pname; };

struct GfxViewSizesResult { const Error* error; int32_t viewSizeX; int32_t viewSizeY; };
struct GfxViewRangeQuery { int32_t cameraType; };
struct GfxViewRangeResult { const Error* error; float nearPlaneDist; float farPlaneDist; float minViewRange; float maxViewRange; };
struct GfxShadowMapParamsResult { const Error* error; Float4 params; };

struct GfxMatrixQuery { float values[16]; };
struct GfxMatrixModeQuery { uint32_t mode; };
struct GfxRotateQuery { float degrees; float x; float y; float z; };
struct GfxTranslateQuery { float x; float y; float z; };
struct GfxTranslateResult { const Error* error; float x; float y; float z; };
struct GfxScaleQuery { float x; float y; float z; };
struct GfxOrthoQuery { float left; float right; float bottom; float top; float nearVal; float farVal; };
struct GfxFrustumQuery { float left; float right; float bottom; float top; float nearVal; float farVal; };
struct GfxGetMatrixDataQuery { uint32_t mode; };
struct GfxGetMatrixDataResult { const Error* error; float values[16]; };

// Non-GL matrix queries accepted by GetMatrixData. These let screen-effect
// callins retrieve the rendered camera transform after the world drawer has
// reset the compatibility matrices to 2D screen space.
static constexpr uint32_t GFX_MATRIX_VIEWPROJECTION = 0x10001u;
static constexpr uint32_t GFX_MATRIX_VIEWPROJECTIONINVERSE = 0x10000u;
static constexpr uint32_t GFX_MATRIX_VIEW = 0x10002u;
static constexpr uint32_t GFX_MATRIX_VIEWINVERSE = 0x10003u;
static constexpr uint32_t GFX_MATRIX_PROJECTION = 0x10004u;
static constexpr uint32_t GFX_MATRIX_PROJECTIONINVERSE = 0x10005u;
static constexpr uint32_t GFX_MATRIX_BILLBOARD = 0x10006u;
static constexpr uint32_t GFX_MATRIX_SHADOW = 0x10007u;
struct GfxVertexQuery { float x; float y; float z; float w; uint32_t count; };
struct GfxMultiTexCoordQuery { int32_t texNum; float s; float t; float r; float q; uint32_t count; };
struct GfxColorQuery { float r; float g; float b; float a; };
struct GfxTexEnvQuery { uint32_t target; uint32_t pname; float values[4]; uint32_t count; };
struct GfxMultiTexEnvQuery { int32_t texNum; uint32_t target; uint32_t pname; float values[4]; uint32_t count; };
struct GfxTexGenOptions { bool setState; bool state; };
struct GfxTexGenQuery { uint32_t target; GfxTexGenOptions options; uint32_t pname; float values[4]; uint32_t count; };
struct GfxMultiTexGenOptions { bool setState; bool state; };
struct GfxMultiTexGenQuery { int32_t texNum; uint32_t target; GfxMultiTexGenOptions options; uint32_t pname; float values[4]; uint32_t count; };
struct GfxLightOptions { bool setState; bool state; };
struct GfxLightQuery { int32_t light; GfxLightOptions options; uint32_t pname; float values[4]; uint32_t count; };
struct GfxMaterialQuery { uint32_t pname; float values[4]; uint32_t count; };
struct GfxDispatchComputeQuery { uint32_t numGroupX; uint32_t numGroupY; uint32_t numGroupZ; uint32_t barriers; };
struct GfxMemoryBarrierQuery { uint32_t barriers; };
struct GfxActiveTextureQuery { int32_t texNum; };
struct GfxObjectLabelQuery { uint32_t identifier; uint32_t objectID; const char* label; };
struct GfxPushDebugGroupQuery { uint32_t id; const char* message; bool sourceIsThirdParty; };
struct GfxCreateShaderOptions {
	bool hasGeoInputType;
	uint32_t geoInputType;
	bool hasGeoOutputType;
	uint32_t geoOutputType;
	bool hasGeoOutputVerts;
	int32_t geoOutputVerts;
};
struct GfxCreateShaderQuery {
	const char* definitions;
	const char* vertex;
	const char* tcs;
	const char* tes;
	const char* geometry;
	const char* fragment;
	const char* compute;
	GfxCreateShaderOptions options;
};
struct GfxCreateShaderResult { const Error* error; uint32_t shaderID; uint32_t glProgramID; };
struct GfxShaderQuery { uint32_t shaderID; };
// wait: until the driver is done with it; else at once, done false while it still compiles.
// done and not linked: it failed, GetShaderLog says why.
struct GfxShaderStateQuery { uint32_t shaderID; bool wait; };
struct GfxShaderStateResult { const Error* error; bool done; bool linked; };
struct GfxActiveShaderQuery { uint32_t shaderID; NativeCallback callback; void* userData; };
struct GfxUseShaderResult { const Error* error; bool linked; };
struct GfxUniformLocationQuery { uint32_t shaderID; const char* name; };
struct GfxUniformLocationResult { const Error* error; int32_t location; };
struct GfxUniformFloatQuery { int32_t location; float values[4]; uint32_t count; };
struct GfxUniformIntQuery { int32_t location; int32_t values[4]; uint32_t count; };
struct GfxUniformArrayFloatQuery { int32_t location; const float* values; uint32_t count; uint32_t components; };
struct GfxUniformArrayIntQuery { int32_t location; const int32_t* values; uint32_t count; uint32_t components; };
struct GfxUniformMatrixQuery { int32_t location; const float* values; uint32_t count; bool transpose; };
struct GfxSubroutineIndexQuery { uint32_t shaderID; uint32_t shaderType; const char* name; };
struct GfxSubroutineIndexResult { const Error* error; int32_t index; bool success; };
struct GfxUniformSubroutineQuery { uint32_t shaderType; uint32_t index; };
struct GfxGeometryShaderParameterQuery { uint32_t shaderID; uint32_t param; int32_t value; };
struct GfxTesselationShaderParameterQuery { uint32_t param; int32_t value; float values[4]; uint32_t valueCount; bool useFloatArray; };
struct GfxEngineUniformBufferDefQuery { int32_t index; };
struct GfxEngineModelUniformDataSizeResult { const Error* error; uint32_t sizeInElements; uint32_t sizeInBytesOnCPU; };
struct GfxObjectBufferUniformsQuery { int32_t objectID; const float* values; uint32_t count; uint32_t offset; };
struct GfxObjectBufferUniformsResult { const Error* error; uint32_t count; };
struct GfxActiveUniformEntry { const char* name; const char* type; uint32_t glType; int32_t length; int32_t size; int32_t location; };
struct GfxActiveUniformsResult { const Error* error; const GfxActiveUniformEntry* entries; uint32_t count; };
struct GfxTextureParams {
	uint32_t target;
	uint32_t format;
	int32_t border;
	uint32_t minFilter;
	uint32_t magFilter;
	uint32_t wrapS;
	uint32_t wrapT;
	uint32_t wrapR;
	uint32_t compareFunc;
	float lodBias;
	float aniso;
	uint32_t samples;
	bool fbo;
	bool fboDepth;
};
struct GfxCreateTextureQuery { int32_t xsize; int32_t ysize; int32_t zsize; GfxTextureParams params; };
struct GfxTextureNameQuery { const char* name; };
struct GfxTextureBindQuery { const char* name; int32_t texNum; bool enable; };
struct GfxChangeTextureParamsQuery { const char* name; GfxTextureParams params; };
struct GfxTextureInfoResult { const Error* error; int32_t xsize; int32_t ysize; int32_t zsize; uint32_t id; uint32_t target; uint32_t fbo; };
// NEW (no Lua equivalent): see PreloadTexture. `pending`: the image is being decoded on a
// worker thread; `ready`: it is decoded and the engine is making the texture over the next
// drawn frames; `loaded`: the texture exists. At most one is true.
struct GfxTexturePreloadStateResult { const Error* error; bool pending; bool ready; bool loaded; };
struct GfxEngineTextureNamesResult { const Error* error; const char** names; uint32_t count; };
struct GfxConsoleCommandEntry { const char* command; const char* description; bool synced; bool cheat; };
struct GfxConsoleCommandsResult { const Error* error; const GfxConsoleCommandEntry* entries; uint32_t count; };

#ifdef __cplusplus
bool GetNativeGfxTextureInfo(const char* name, uint32_t* id, int32_t* xsize, int32_t* ysize, uint32_t* target);
bool GetNativeGfxDisplayList(uint32_t id, uint32_t* glID);
bool GetNativeGfxShaderProgram(uint32_t id, uint32_t* glID);
#endif
struct GfxCopyToTextureQuery { const char* name; int32_t xoff; int32_t yoff; int32_t x; int32_t y; int32_t width; int32_t height; uint32_t target; uint32_t level; };
struct GfxUploadTextureQuery {
	const char* name;
	uint32_t target;
	int32_t level;
	int32_t xoff;
	int32_t yoff;
	int32_t zoff;
	int32_t width;
	int32_t height;
	int32_t depth;
	uint32_t format;
	uint32_t pixelType;
	const uint8_t* data;
	uint32_t dataSize;
};
struct GfxBindImageTextureQuery { uint32_t unit; const char* name; int32_t level; int32_t layer; bool layered; uint32_t access; uint32_t format; };
struct GfxReadPixelsQuery { int32_t x; int32_t y; int32_t width; int32_t height; uint32_t format; };
struct GfxReadPixelsResult {
	const Error* error;
	RECOIL_WASM_LIST("f32", "count") const float* values;
	uint32_t count;
	uint32_t components;
};
struct GfxRBOCreateQuery { int32_t xsize; int32_t ysize; uint32_t target; uint32_t format; int32_t samples; };
struct GfxRBOInfoQuery { uint32_t rboID; };
struct GfxRBOInfoResult {
	const Error* error;
	bool valid;
	uint32_t target;
	uint32_t format;
	int32_t xsize;
	int32_t ysize;
	int32_t samples;
};
struct GfxFBOAttachment {
	uint32_t attachment;
	const char* textureName;
	uint32_t textureTarget;
	int32_t mipLevel;
	uint32_t rboID;
	bool useRBO;
};
struct GfxFBOAttachmentQuery {
	uint32_t fboID;
	uint32_t attachment;
	const char* textureName;
	uint32_t textureTarget;
	int32_t mipLevel;
	uint32_t rboID;
	bool useRBO;
};
struct GfxFBODrawBuffersQuery { uint32_t fboID; const uint32_t* buffers; uint32_t bufferCount; };
struct GfxFBOReadBufferQuery { uint32_t fboID; uint32_t buffer; };
struct GfxFBOCreateQuery {
	uint32_t target;
	const GfxFBOAttachment* attachments;
	uint32_t attachmentCount;
	const uint32_t* drawBuffers;
	uint32_t drawBufferCount;
	uint32_t readBuffer;
};
struct GfxFBOQuery { uint32_t fboID; uint32_t target; };
struct GfxFBOResult { const Error* error; uint32_t fboID; uint32_t rawID; };
struct GfxFBOStatusResult { const Error* error; bool valid; uint32_t status; };
struct GfxActiveFBOQuery { uint32_t fboID; uint32_t target; bool identities; NativeCallback callback; void* userData; };
struct GfxRawBindFBOQuery { bool bindDefault; uint32_t fboID; uint32_t target; uint32_t rawFboID; };
struct GfxRawBindFBOResult { const Error* error; uint32_t previouslyBoundRawFboID; bool hasPrevious; };
struct GfxBlitFBOQuery {
	uint32_t srcFBOID;
	uint32_t dstFBOID;
	int32_t x0Src;
	int32_t y0Src;
	int32_t x1Src;
	int32_t y1Src;
	int32_t x0Dst;
	int32_t y0Dst;
	int32_t x1Dst;
	int32_t y1Dst;
	uint32_t mask;
	uint32_t filter;
};
struct GfxClearAttachmentFBOQuery { uint32_t target; uint32_t attachment; float values[4]; uint32_t count; };
struct GfxVAOResult { const Error* error; uint32_t vaoID; uint32_t rawID; };
struct GfxVBOQuery { uint32_t target; bool freqUpdated; };
struct GfxVBOResult { const Error* error; uint32_t vboID; uint32_t rawID; uint32_t target; };
struct GfxVBOAttributeOptions {
	int32_t id;
	uint32_t type;
	int32_t size;
	bool normalized;
};
struct GfxVBODefineQuery {
	uint32_t vboID;
	int32_t elementsCount;
	bool elementArray;
	uint32_t indexType;
	bool useDefaultAttributes;
	uint32_t defaultAttributeCount;
	const GfxVBOAttributeOptions* attributes;
	uint32_t attributeCount;
};
struct GfxVBOKeepUploadsQuery { uint32_t vboID; bool keep; };
struct GfxVBOInfoQuery { uint32_t vboID; };
struct GfxVBOInfoResult {
	const Error* error;
	uint32_t elementsCount;
	uint32_t bufferSizeInBytes;
	uint32_t gpuBufferSizeInBytes;
	uint32_t elemSizeInBytes;
	uint32_t attributesCount;
	uint32_t primitiveRestartIndex;
};
struct GfxVBOUploadQuery {
	uint32_t vboID;
	const float* data;
	uint32_t dataCount;
	int32_t attributeIndex;
	int32_t elementOffset;
	int32_t dataStartIndex;
	int32_t dataFinishIndex;
};
struct GfxVBOUploadResult { const Error* error; uint32_t bytesWritten; };
struct GfxVBODownloadQuery {
	uint32_t vboID;
	int32_t attributeIndex;
	int32_t elementOffset;
	int32_t elementCount;
	bool forceGPURead;
};
struct GfxVBODownloadResult { const Error* error; const float* values; uint32_t count; };
// NEW (no Lua equivalent): see CreateReadback in GfxApi.
struct GfxReadbackCopyQuery { uint32_t readbackID; uint32_t vboID; uint32_t srcOffset; uint32_t dstOffset; uint32_t bytes; };
struct GfxReadbackReadQuery { uint32_t readbackID; uint32_t offset; uint32_t count; };
struct GfxVBOInstanceDataQuery {
	uint32_t vboID;
	const uint32_t* ids;
	uint32_t idCount;
	int32_t attributeIndex;
	int32_t teamID;
	int32_t elementOffset;
};
struct GfxVBOCopyQuery { uint32_t sourceVBOID; uint32_t destinationVBOID; int32_t copySizeInBytes; };
struct GfxVBOBindRangeQuery {
	uint32_t vboID;
	uint32_t bindingIndex;
	int32_t elementOffset;
	int32_t elementCount;
	uint32_t target;
	bool bind;
};
struct GfxVAOBufferQuery { uint32_t vaoID; uint32_t vboID; };
struct GfxVAODrawArraysQuery {
	uint32_t vaoID;
	uint32_t mode;
	int32_t vertexCount;
	int32_t vertexFirst;
	int32_t instanceCount;
	int32_t instanceFirst;
};
struct GfxVAODrawElementsQuery {
	uint32_t vaoID;
	uint32_t mode;
	int32_t drawCount;
	int32_t baseIndex;
	int32_t instanceCount;
	int32_t baseVertex;
	int32_t baseInstance;
};
struct GfxVAODrawElementsIndirectQuery {
	uint32_t vaoID;
	uint32_t mode;
	uint32_t commandVBOID;
	uint32_t byteOffset;
};
struct GfxVAOMultiDrawElementsIndirectQuery {
	uint32_t vaoID;
	uint32_t mode;
	uint32_t commandVBOID;
	uint32_t byteOffset;
	uint32_t drawCount;
	uint32_t stride;
};
struct GfxVAOSubmissionQuery { uint32_t vaoID; const uint32_t* ids; uint32_t idCount; };
struct GfxVAORemoveSubmissionQuery { uint32_t vaoID; int32_t index; };
struct GfxCreateTextureAtlasQuery { int32_t xsize; int32_t ysize; int32_t allocType; };
struct GfxAtlasTextureQuery { const char* atlasName; const char* textureName; };
struct GfxAtlasTextureResult { const Error* error; float x1; float x2; float y1; float y2; int32_t pageNum; };
struct GfxAtlasTextureEntry { const char* name; float x1; float x2; float y1; float y2; int32_t pageNum; };
struct GfxAtlasTexturesResult { const Error* error; const GfxAtlasTextureEntry* entries; uint32_t count; };
struct GfxVertexData {
	float vertex[3];
	float normal[3];
	float texCoord[2];
	float color[4];
	bool hasVertex;
	bool hasNormal;
	bool hasTexCoord;
	bool hasColor;
};
struct GfxShapeQuery { uint32_t primitive; const GfxVertexData* vertices; uint32_t vertexCount; };
struct GfxRectQuery { float x1; float y1; float x2; float y2; };
struct GfxTexRectQuery { float x1; float y1; float x2; float y2; float s1; float t1; float s2; float t2; };

struct GfxCallbackQuery { NativeCallback callback; void* userData; };
struct GfxBeginEndQuery { uint32_t primitive; NativeCallback callback; void* userData; };
struct GfxRenderToTextureQuery { const char* name; NativeCallback callback; void* userData; };
struct GfxUnsafeStateQuery { uint32_t state; bool reverse; NativeCallback callback; void* userData; };
struct GfxCreateQueryQuery { uint32_t target; bool hasTarget; };
// GL measures one query of a target at a time (the three that count samples count as one target):
// a run inside another of its target fails, with the callback not called.
struct GfxRunQueryQuery { uint32_t id; NativeCallback callback; void* userData; };
struct GfxSaveImageOptions { bool alpha; bool yflip; bool grayscale16bit; };
struct GfxSaveImageQuery { int32_t x; int32_t y; int32_t width; int32_t height; const char* filename; GfxSaveImageOptions options; uint32_t readBuffer; };
struct GfxTextQuery { const char* text; float x; float y; float size; const char* options; };
struct GfxTextHeightResult { const Error* error; float height; float descender; int32_t lines; };
struct GfxLoadFontQuery { const char* path; int32_t size; int32_t outlineWidth; float outlineWeight; };
struct GfxFontQuery { uint32_t fontID; };
struct GfxFontResult { const Error* error; uint32_t fontID; };
struct GfxFontInfoResult {
	const Error* error;
	const char* path;
	const char* family;
	const char* style;
	float size;
	float lineHeight;
	float descender;
	float outlineWidth;
	float outlineWeight;
	int32_t textureWidth;
	int32_t textureHeight;
};
struct GfxFontBeginQuery { uint32_t fontID; bool userDefinedBlending; };
struct GfxFontTextQuery { uint32_t fontID; const char* text; float x; float y; float size; const char* options; };
struct GfxFontWorldTextQuery { uint32_t fontID; const char* text; Float3 pos; float size; const char* options; };
struct GfxFontSubmitBufferedOptions { bool noBillboarding; bool userDefinedBlending; };
struct GfxFontSubmitBufferedQuery { uint32_t fontID; GfxFontSubmitBufferedOptions options; };
struct GfxFontWrapTextQuery { uint32_t fontID; const char* text; float maxWidth; float maxHeight; float size; };
struct GfxFontWrapTextResult { const Error* error; const char* text; int32_t lines; };
struct GfxFontColorQuery { uint32_t fontID; float r; float g; float b; float a; };
struct GfxFontAutoOutlineColorQuery { uint32_t fontID; bool enable; };
struct GfxGroundCircleQuery { Float3 pos; float radius; int32_t resolution; bool ballistic; float slope; float gravity; int32_t weaponDefID; };
struct GfxGroundQuadQuery { float x0; float z0; float x1; float z1; bool useTexCoords; float tu0; float tv0; float tu1; float tv1; };
struct GfxMiniMapConfigQuery { int32_t px; int32_t py; int32_t sx; int32_t sy; };
struct GfxFixedStateQuery { const char* param; };
struct GfxFixedStateResult { const Error* error; bool bools[8]; uint32_t boolCount; int32_t ints[16]; uint32_t intCount; float floats[16]; uint32_t floatCount; };
struct GfxUnitDrawOptions { bool applyTransform; bool doRawDraw; bool noLuaCall; bool fullModel; bool hasLuaMatLOD; int32_t luaMatLOD; };
struct GfxUnitDrawQuery { int32_t unitID; GfxUnitDrawOptions options; };
struct GfxFeatureDrawOptions { bool applyTransform; bool doRawDraw; bool noLuaCall; bool hasLuaMatLOD; int32_t luaMatLOD; };
struct GfxFeatureDrawQuery { int32_t featureID; GfxFeatureDrawOptions options; };
struct GfxObjectTextureStateQuery { int32_t objectID; bool push; };
struct GfxObjectShapeOptions { bool rawState; bool toScreen; bool opaque; };
struct GfxObjectShapeQuery { int32_t defID; int32_t teamID; GfxObjectShapeOptions options; };
struct GfxObjectPieceQuery { int32_t objectID; int32_t pieceID; };
struct GfxDrawListAtUnitQuery { int32_t unitID; uint32_t listID; bool useMidPos; Float3 scale; float degrees; Float3 rot; };
struct GfxDrawFuncAtUnitQuery { int32_t unitID; bool useMidPos; NativeCallback callback; void* userData; };
struct GfxClearQuery { uint32_t bits; float values[4]; uint32_t count; };
struct GfxDepthTestOptions { bool enable; bool setFunc; uint32_t func; };
struct GfxDepthTestQuery { GfxDepthTestOptions options; };
struct GfxBlendFuncQuery { uint32_t src; uint32_t dst; };
struct GfxBlendFuncSeparateQuery { uint32_t srcRGB; uint32_t dstRGB; uint32_t srcAlpha; uint32_t dstAlpha; };
struct GfxBlendEquationQuery { uint32_t mode; };
struct GfxBlendEquationSeparateQuery { uint32_t modeRGB; uint32_t modeAlpha; };
struct GfxColorMaskOptions { bool red; bool green; bool blue; bool alpha; };
struct GfxColorMaskQuery { GfxColorMaskOptions options; };
struct GfxScissorQuery { int32_t x; int32_t y; int32_t width; int32_t height; };
struct GfxViewportQuery { int32_t x; int32_t y; int32_t width; int32_t height; };
struct GfxAlphaTestQuery { bool enable; uint32_t func; float ref; };
struct GfxStencilTestQuery { bool enable; };
struct GfxStencilFuncQuery { uint32_t func; int32_t ref; uint32_t mask; };
struct GfxStencilFuncSeparateQuery { uint32_t face; uint32_t func; int32_t ref; uint32_t mask; };
struct GfxStencilMaskQuery { uint32_t mask; };
struct GfxStencilMaskSeparateQuery { uint32_t face; uint32_t mask; };
struct GfxStencilOpQuery { uint32_t fail; uint32_t zfail; uint32_t zpass; };
struct GfxStencilOpSeparateQuery { uint32_t face; uint32_t fail; uint32_t zfail; uint32_t zpass; };
struct GfxPolygonModeQuery { uint32_t face; uint32_t mode; };
struct GfxPolygonOffsetQuery { float factor; float units; };
struct GfxLogicOpQuery { bool enable; uint32_t opcode; };
struct GfxShadeModelQuery { uint32_t mode; };
struct GfxLineStippleQuery { int32_t factor; uint16_t pattern; };
struct GfxPointParameterQuery { uint32_t pname; float value; float values[4]; uint32_t count; };
struct GfxClipPlaneQuery { uint32_t plane; float equation[4]; };
struct GfxClipDistanceQuery { uint32_t index; bool enable; };

struct GfxValueQuery { const char* key; const char* mode; };
struct GfxValueResult {
	const Error* error;
	float values[4];
	uint32_t count;
	bool boolValue;
	bool hasBool;
	const char* stringValue;
};

struct GfxApi {
	void (*HasExtension)(const GfxStringQuery* query, GfxBoolResult* result);
	void (*GetNumber)(const GfxGetNumberQuery* query, GfxGetNumberResult* result);
	void (*GetString)(const GfxGetStringQuery* query, GfxStringResult* result);
	void (*GetViewSizes)(const GfxEmptyQuery* query, GfxViewSizesResult* result);
	void (*GetViewRange)(const GfxViewRangeQuery* query, GfxViewRangeResult* result);
	void (*GetShadowMapParams)(const GfxEmptyQuery* query, GfxShadowMapParamsResult* result);
	void (*GetAtmosphere)(const GfxValueQuery* query, GfxValueResult* result);
	void (*GetSun)(const GfxValueQuery* query, GfxValueResult* result);
	void (*GetWaterRendering)(const GfxValueQuery* query, GfxValueResult* result);
	void (*GetMapRendering)(const GfxValueQuery* query, GfxValueResult* result);

	void (*ResetState)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*Clear)(const GfxClearQuery* query, GfxEmptyResult* result);
	void (*Flush)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*Finish)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*SwapBuffers)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*ResetMatrices)(const GfxEmptyQuery* query, GfxEmptyResult* result);

	void (*DepthTest)(const GfxDepthTestQuery* query, GfxEmptyResult* result);
	void (*DepthMask)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Culling)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*CullFace)(const GfxCullFaceQuery* query, GfxEmptyResult* result);
	void (*Blending)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*BlendFunc)(const GfxBlendFuncQuery* query, GfxEmptyResult* result);
	void (*BlendFuncSeparate)(const GfxBlendFuncSeparateQuery* query, GfxEmptyResult* result);
	void (*BlendEquation)(const GfxBlendEquationQuery* query, GfxEmptyResult* result);
	void (*BlendEquationSeparate)(const GfxBlendEquationSeparateQuery* query, GfxEmptyResult* result);
	void (*ColorMask)(const GfxColorMaskQuery* query, GfxEmptyResult* result);
	void (*AlphaTest)(const GfxAlphaTestQuery* query, GfxEmptyResult* result);
	void (*AlphaToCoverage)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*StencilTest)(const GfxStencilTestQuery* query, GfxEmptyResult* result);
	void (*StencilFunc)(const GfxStencilFuncQuery* query, GfxEmptyResult* result);
	void (*StencilFuncSeparate)(const GfxStencilFuncSeparateQuery* query, GfxEmptyResult* result);
	void (*StencilMask)(const GfxStencilMaskQuery* query, GfxEmptyResult* result);
	void (*StencilMaskSeparate)(const GfxStencilMaskSeparateQuery* query, GfxEmptyResult* result);
	void (*StencilOp)(const GfxStencilOpQuery* query, GfxEmptyResult* result);
	void (*StencilOpSeparate)(const GfxStencilOpSeparateQuery* query, GfxEmptyResult* result);
	void (*PolygonMode)(const GfxPolygonModeQuery* query, GfxEmptyResult* result);
	void (*PolygonOffset)(const GfxPolygonOffsetQuery* query, GfxEmptyResult* result);
	void (*LogicOp)(const GfxLogicOpQuery* query, GfxEmptyResult* result);
	void (*ShadeModel)(const GfxShadeModelQuery* query, GfxEmptyResult* result);
	void (*Scissor)(const GfxScissorQuery* query, GfxEmptyResult* result);
	void (*Viewport)(const GfxViewportQuery* query, GfxEmptyResult* result);
	void (*LineWidth)(const GfxFloatQuery* query, GfxEmptyResult* result);
	void (*LineStipple)(const GfxLineStippleQuery* query, GfxEmptyResult* result);
	void (*PointSize)(const GfxFloatQuery* query, GfxEmptyResult* result);
	void (*PointSprite)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*PointParameter)(const GfxPointParameterQuery* query, GfxEmptyResult* result);
	void (*ClipPlane)(const GfxClipPlaneQuery* query, GfxEmptyResult* result);
	void (*ClipDistance)(const GfxClipDistanceQuery* query, GfxEmptyResult* result);
	void (*PushAttrib)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*PopAttrib)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*DepthClamp)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Fog)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Lighting)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Light)(const GfxLightQuery* query, GfxEmptyResult* result);
	void (*Material)(const GfxMaterialQuery* query, GfxEmptyResult* result);
	void (*TexEnv)(const GfxTexEnvQuery* query, GfxEmptyResult* result);
	void (*TextEnv)(const GfxTexEnvQuery* query, GfxEmptyResult* result);
	void (*MultiTexEnv)(const GfxMultiTexEnvQuery* query, GfxEmptyResult* result);
	void (*TexGen)(const GfxTexGenQuery* query, GfxEmptyResult* result);
	void (*MultiTexGen)(const GfxMultiTexGenQuery* query, GfxEmptyResult* result);
	void (*DispatchCompute)(const GfxDispatchComputeQuery* query, GfxEmptyResult* result);
	void (*MemoryBarrier)(const GfxMemoryBarrierQuery* query, GfxEmptyResult* result);
	void (*ActiveTexture)(const GfxActiveTextureQuery* query, GfxEmptyResult* result);
	void (*ObjectLabel)(const GfxObjectLabelQuery* query, GfxEmptyResult* result);
	void (*PushDebugGroup)(const GfxPushDebugGroupQuery* query, GfxEmptyResult* result);
	void (*PopDebugGroup)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*CreateShader)(const GfxCreateShaderQuery* query, GfxCreateShaderResult* result);
	void (*DeleteShader)(const GfxShaderQuery* query, GfxBoolResult* result);
	void (*UseShader)(const GfxShaderQuery* query, GfxUseShaderResult* result);
	void (*ActiveShader)(const GfxActiveShaderQuery* query, GfxEmptyResult* result);
	void (*GetShaderLog)(const GfxEmptyQuery* query, GfxStringResult* result);
	void (*GetUniformLocation)(const GfxUniformLocationQuery* query, GfxUniformLocationResult* result);
	void (*GetActiveUniforms)(const GfxShaderQuery* query, GfxActiveUniformsResult* result);
	void (*Uniform)(const GfxUniformFloatQuery* query, GfxEmptyResult* result);
	void (*UniformInt)(const GfxUniformIntQuery* query, GfxEmptyResult* result);
	void (*UniformArrayFloat)(const GfxUniformArrayFloatQuery* query, GfxEmptyResult* result);
	void (*UniformArrayInt)(const GfxUniformArrayIntQuery* query, GfxEmptyResult* result);
	void (*UniformMatrix)(const GfxUniformMatrixQuery* query, GfxEmptyResult* result);
	void (*GetSubroutineIndex)(const GfxSubroutineIndexQuery* query, GfxSubroutineIndexResult* result);
	void (*UniformSubroutine)(const GfxUniformSubroutineQuery* query, GfxEmptyResult* result);
	void (*SetGeometryShaderParameter)(const GfxGeometryShaderParameterQuery* query, GfxEmptyResult* result);
	void (*SetTesselationShaderParameter)(const GfxTesselationShaderParameterQuery* query, GfxEmptyResult* result);
	void (*GetEngineUniformBufferDef)(const GfxEngineUniformBufferDefQuery* query, GfxStringResult* result);
	void (*GetEngineModelUniformDataDef)(const GfxEmptyQuery* query, GfxStringResult* result);
	void (*GetEngineModelUniformDataSize)(const GfxEmptyQuery* query, GfxEngineModelUniformDataSizeResult* result);
	void (*SetUnitBufferUniforms)(const GfxObjectBufferUniformsQuery* query, GfxObjectBufferUniformsResult* result);
	void (*SetFeatureBufferUniforms)(const GfxObjectBufferUniformsQuery* query, GfxObjectBufferUniformsResult* result);

	void (*CreateTexture)(const GfxCreateTextureQuery* query, GfxStringResult* result);
	void (*DeleteTexture)(const GfxTextureNameQuery* query, GfxBoolResult* result);
	void (*DeleteTextureFBO)(const GfxTextureNameQuery* query, GfxBoolResult* result);
	void (*BindTexture)(const GfxTextureBindQuery* query, GfxBoolResult* result);
	void (*TextureInfo)(const GfxTextureNameQuery* query, GfxTextureInfoResult* result);
	void (*GetEngineTextureNames)(const GfxEmptyQuery* query, GfxEngineTextureNamesResult* result);
	void (*GetConsoleCommands)(const GfxEmptyQuery* query, GfxConsoleCommandsResult* result);
	void (*ChangeTextureParams)(const GfxChangeTextureParamsQuery* query, GfxEmptyResult* result);
	void (*CopyToTexture)(const GfxCopyToTextureQuery* query, GfxEmptyResult* result);
	void (*UploadTexture)(const GfxUploadTextureQuery* query, GfxEmptyResult* result);
	void (*GenerateMipmap)(const GfxTextureNameQuery* query, GfxEmptyResult* result);
	void (*BindImageTexture)(const GfxBindImageTextureQuery* query, GfxEmptyResult* result);
	void (*ReadPixels)(const GfxReadPixelsQuery* query, GfxReadPixelsResult* result);
	void (*CreateRBO)(const GfxRBOCreateQuery* query, GfxUIntResult* result);
	void (*DeleteRBO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*GetRBOInfo)(const GfxRBOInfoQuery* query, GfxRBOInfoResult* result);
	void (*CreateFBO)(const GfxFBOCreateQuery* query, GfxFBOResult* result);
	void (*SetFBOAttachment)(const GfxFBOAttachmentQuery* query, GfxEmptyResult* result);
	void (*SetFBODrawBuffers)(const GfxFBODrawBuffersQuery* query, GfxEmptyResult* result);
	void (*SetFBOReadBuffer)(const GfxFBOReadBufferQuery* query, GfxEmptyResult* result);
	void (*DeleteFBO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*IsValidFBO)(const GfxFBOQuery* query, GfxFBOStatusResult* result);
	void (*ActiveFBO)(const GfxActiveFBOQuery* query, GfxEmptyResult* result);
	void (*RawBindFBO)(const GfxRawBindFBOQuery* query, GfxRawBindFBOResult* result);
	void (*BlitFBO)(const GfxBlitFBOQuery* query, GfxEmptyResult* result);
	void (*ClearAttachmentFBO)(const GfxClearAttachmentFBOQuery* query, GfxBoolResult* result);
	void (*GetVAO)(const GfxEmptyQuery* query, GfxVAOResult* result);
	void (*DeleteVAO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*AttachVertexBufferVAO)(const GfxVAOBufferQuery* query, GfxEmptyResult* result);
	void (*AttachInstanceBufferVAO)(const GfxVAOBufferQuery* query, GfxEmptyResult* result);
	void (*AttachIndexBufferVAO)(const GfxVAOBufferQuery* query, GfxEmptyResult* result);
	void (*DrawArraysVAO)(const GfxVAODrawArraysQuery* query, GfxEmptyResult* result);
	void (*DrawElementsVAO)(const GfxVAODrawElementsQuery* query, GfxEmptyResult* result);
	void (*ClearSubmissionVAO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*AddUnitsToSubmissionVAO)(const GfxVAOSubmissionQuery* query, GfxUIntResult* result);
	void (*AddFeaturesToSubmissionVAO)(const GfxVAOSubmissionQuery* query, GfxUIntResult* result);
	void (*AddUnitDefsToSubmissionVAO)(const GfxVAOSubmissionQuery* query, GfxUIntResult* result);
	void (*AddFeatureDefsToSubmissionVAO)(const GfxVAOSubmissionQuery* query, GfxUIntResult* result);
	void (*RemoveFromSubmissionVAO)(const GfxVAORemoveSubmissionQuery* query, GfxEmptyResult* result);
	void (*SubmitVAO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*GetVBO)(const GfxVBOQuery* query, GfxVBOResult* result);
	void (*DeleteVBO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*DefineVBO)(const GfxVBODefineQuery* query, GfxEmptyResult* result);
	void (*GetVBOInfo)(const GfxVBOInfoQuery* query, GfxVBOInfoResult* result);
	void (*UploadVBO)(const GfxVBOUploadQuery* query, GfxVBOUploadResult* result);
	void (*DownloadVBO)(const GfxVBODownloadQuery* query, GfxVBODownloadResult* result);
	void (*ClearVBO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*ModelsVBO)(const GfxUIntQuery* query, GfxUIntResult* result);
	void (*InstanceDataFromUnitDefsVBO)(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result);
	void (*InstanceDataFromFeatureDefsVBO)(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result);
	void (*InstanceDataFromUnitsVBO)(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result);
	void (*InstanceDataFromFeaturesVBO)(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result);
	void (*MatrixDataFromProjectilesVBO)(const GfxVBOInstanceDataQuery* query, GfxUIntResult* result);
	void (*BindBufferRangeVBO)(const GfxVBOBindRangeQuery* query, GfxIntResult* result);
	void (*UnbindBufferRangeVBO)(const GfxVBOBindRangeQuery* query, GfxIntResult* result);
	void (*DumpDefinitionVBO)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*CopyToVBO)(const GfxVBOCopyQuery* query, GfxBoolResult* result);
	void (*GetIDVBO)(const GfxUIntQuery* query, GfxUIntResult* result);
	void (*RenderToTexture)(const GfxRenderToTextureQuery* query, GfxEmptyResult* result);
	void (*CreateTextureAtlas)(const GfxCreateTextureAtlasQuery* query, GfxStringResult* result);
	void (*FinalizeTextureAtlas)(const GfxTextureNameQuery* query, GfxBoolResult* result);
	void (*DeleteTextureAtlas)(const GfxTextureNameQuery* query, GfxBoolResult* result);
	void (*AddAtlasTexture)(const GfxAtlasTextureQuery* query, GfxEmptyResult* result);
	void (*GetAtlasTexture)(const GfxAtlasTextureQuery* query, GfxAtlasTextureResult* result);
	void (*GetEngineAtlasTextures)(const GfxTextureNameQuery* query, GfxAtlasTexturesResult* result);
	void (*SaveImage)(const GfxSaveImageQuery* query, GfxBoolResult* result);
	void (*CreateList)(const GfxCallbackQuery* query, GfxUIntResult* result);
	void (*CallList)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*DeleteList)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*CreateQuery)(const GfxCreateQueryQuery* query, GfxUIntResult* result);
	void (*DeleteQuery)(const GfxUIntQuery* query, GfxEmptyResult* result);
	void (*RunQuery)(const GfxRunQueryQuery* query, GfxEmptyResult* result);
	void (*GetQuery)(const GfxUIntQuery* query, GfxUInt64Result* result);
	void (*GetGlobalTexNames)(const GfxEmptyQuery* query, GfxAtlasTexturesResult* result);
	void (*GetGlobalTexCoords)(const GfxStringQuery* query, GfxAtlasTextureResult* result);
	void (*BeginText)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Text)(const GfxTextQuery* query, GfxEmptyResult* result);
	void (*EndText)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*GetTextWidth)(const GfxStringQuery* query, GfxFloatResult* result);
	void (*GetTextHeight)(const GfxStringQuery* query, GfxTextHeightResult* result);
	void (*AddFallbackFont)(const GfxStringQuery* query, GfxBoolResult* result);
	void (*ClearFallbackFonts)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*LoadFont)(const GfxLoadFontQuery* query, GfxFontResult* result);
	void (*DeleteFont)(const GfxFontQuery* query, GfxEmptyResult* result);
	void (*GetFontInfo)(const GfxFontQuery* query, GfxFontInfoResult* result);
	void (*FontBegin)(const GfxFontBeginQuery* query, GfxEmptyResult* result);
	void (*FontEnd)(const GfxFontQuery* query, GfxEmptyResult* result);
	void (*FontPrint)(const GfxFontTextQuery* query, GfxEmptyResult* result);
	void (*FontPrintWorld)(const GfxFontWorldTextQuery* query, GfxEmptyResult* result);
	void (*FontSubmitBuffered)(const GfxFontSubmitBufferedQuery* query, GfxEmptyResult* result);
	void (*FontWrapText)(const GfxFontWrapTextQuery* query, GfxFontWrapTextResult* result);
	void (*FontGetTextWidth)(const GfxFontTextQuery* query, GfxFloatResult* result);
	void (*FontGetTextHeight)(const GfxFontTextQuery* query, GfxTextHeightResult* result);
	void (*FontSetTextColor)(const GfxFontColorQuery* query, GfxEmptyResult* result);
	void (*FontSetOutlineColor)(const GfxFontColorQuery* query, GfxEmptyResult* result);
	void (*FontSetAutoOutlineColor)(const GfxFontAutoOutlineColorQuery* query, GfxEmptyResult* result);
	void (*FontBindTexture)(const GfxFontQuery* query, GfxEmptyResult* result);
	void (*BeginEnd)(const GfxBeginEndQuery* query, GfxEmptyResult* result);
	void (*PushPopMatrix)(const GfxCallbackQuery* query, GfxEmptyResult* result);
	void (*UnsafeState)(const GfxUnsafeStateQuery* query, GfxEmptyResult* result);
	void (*DrawGroundCircle)(const GfxGroundCircleQuery* query, GfxEmptyResult* result);
	void (*DrawGroundQuad)(const GfxGroundQuadQuery* query, GfxEmptyResult* result);
	void (*GetFixedState)(const GfxFixedStateQuery* query, GfxFixedStateResult* result);
	void (*GetScreenViewTrans)(const GfxEmptyQuery* query, GfxTranslateResult* result);
	void (*SlaveMiniMap)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*ConfigMiniMap)(const GfxMiniMapConfigQuery* query, GfxEmptyResult* result);
	void (*DrawMiniMap)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Unit)(const GfxUnitDrawQuery* query, GfxEmptyResult* result);
	void (*UnitRaw)(const GfxUnitDrawQuery* query, GfxEmptyResult* result);
	void (*UnitTextures)(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result);
	void (*UnitShape)(const GfxObjectShapeQuery* query, GfxEmptyResult* result);
	void (*UnitShapeTextures)(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result);
	void (*UnitMultMatrix)(const GfxIntQuery* query, GfxEmptyResult* result);
	void (*UnitPiece)(const GfxObjectPieceQuery* query, GfxEmptyResult* result);
	void (*UnitPieceMatrix)(const GfxObjectPieceQuery* query, GfxEmptyResult* result);
	void (*UnitPieceMultMatrix)(const GfxObjectPieceQuery* query, GfxEmptyResult* result);
	void (*Feature)(const GfxFeatureDrawQuery* query, GfxEmptyResult* result);
	void (*FeatureRaw)(const GfxFeatureDrawQuery* query, GfxEmptyResult* result);
	void (*FeatureTextures)(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result);
	void (*FeatureShape)(const GfxObjectShapeQuery* query, GfxEmptyResult* result);
	void (*FeatureShapeTextures)(const GfxObjectTextureStateQuery* query, GfxEmptyResult* result);
	void (*FeatureMultMatrix)(const GfxIntQuery* query, GfxEmptyResult* result);
	void (*FeaturePiece)(const GfxObjectPieceQuery* query, GfxEmptyResult* result);
	void (*FeaturePieceMatrix)(const GfxObjectPieceQuery* query, GfxEmptyResult* result);
	void (*FeaturePieceMultMatrix)(const GfxObjectPieceQuery* query, GfxEmptyResult* result);
	void (*DrawListAtUnit)(const GfxDrawListAtUnitQuery* query, GfxEmptyResult* result);
	void (*DrawFuncAtUnit)(const GfxDrawFuncAtUnitQuery* query, GfxEmptyResult* result);

	void (*MatrixMode)(const GfxMatrixModeQuery* query, GfxEmptyResult* result);
	void (*LoadIdentity)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*LoadMatrix)(const GfxMatrixQuery* query, GfxEmptyResult* result);
	void (*MultMatrix)(const GfxMatrixQuery* query, GfxEmptyResult* result);
	void (*PushMatrix)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*PopMatrix)(const GfxEmptyQuery* query, GfxEmptyResult* result);
	void (*Translate)(const GfxTranslateQuery* query, GfxEmptyResult* result);
	void (*Scale)(const GfxScaleQuery* query, GfxEmptyResult* result);
	void (*Rotate)(const GfxRotateQuery* query, GfxEmptyResult* result);
	void (*Ortho)(const GfxOrthoQuery* query, GfxEmptyResult* result);
	void (*Frustum)(const GfxFrustumQuery* query, GfxEmptyResult* result);
	void (*GetMatrixData)(const GfxGetMatrixDataQuery* query, GfxGetMatrixDataResult* result);

	void (*Vertex)(const GfxVertexQuery* query, GfxEmptyResult* result);
	void (*Normal)(const GfxTranslateQuery* query, GfxEmptyResult* result);
	void (*TexCoord)(const GfxVertexQuery* query, GfxEmptyResult* result);
	void (*MultiTexCoord)(const GfxMultiTexCoordQuery* query, GfxEmptyResult* result);
	void (*Color)(const GfxColorQuery* query, GfxEmptyResult* result);
	void (*SecondaryColor)(const GfxTranslateQuery* query, GfxEmptyResult* result);
	void (*FogCoord)(const GfxFloatQuery* query, GfxEmptyResult* result);
	void (*EdgeFlag)(const GfxBoolQuery* query, GfxEmptyResult* result);
	void (*Rect)(const GfxRectQuery* query, GfxEmptyResult* result);
	void (*TexRect)(const GfxTexRectQuery* query, GfxEmptyResult* result);
	void (*Shape)(const GfxShapeQuery* query, GfxEmptyResult* result);
	void (*Billboard)(const GfxEmptyQuery* query, GfxEmptyResult* result);

	// NEW (no Lua equivalent): non-blocking completion checks, appended so
	// existing modules keep the layout of every earlier entry.
	//
	// IsQueryAvailable reports whether a query made by CreateQuery has a result
	// (GL_QUERY_RESULT_AVAILABLE); GetQuery waits for the GPU, this never does.
	void (*IsQueryAvailable)(const GfxUIntQuery* query, GfxBoolResult* result);
	// CreateFence inserts a fence after every GPU command issued so far
	// (glFenceSync) and returns its handle. IsFenceSignaled reports whether the
	// GPU has passed it, without waiting (glClientWaitSync with a zero timeout;
	// the first check flushes, so the fence reaches the GPU). A signaled fence
	// stays signaled. DeleteFence frees it; deleting an unknown handle is a
	// no-op. Typical use: create after the pass that writes a buffer, read the
	// buffer the first frame the fence is signaled.
	void (*CreateFence)(const GfxEmptyQuery* query, GfxUIntResult* result);
	void (*IsFenceSignaled)(const GfxUIntQuery* query, GfxBoolResult* result);
	void (*DeleteFence)(const GfxUIntQuery* query, GfxEmptyResult* result);

	// NEW (no Lua equivalent): reading a buffer back without waiting. Mapping a
	// buffer for reading (DownloadVBO with forceGPURead) waits until the GPU has
	// finished everything the driver tracked with it, about the rest of the frame
	// that wrote it, even after a fence placed right after the writing pass has
	// passed. A read-back buffer is client memory the GPU copies into and the
	// engine keeps mapped (persistent, coherent), so reading it never waits.
	//
	// CreateReadback makes one of `value` bytes and returns its handle.
	// CopyVBOToReadback copies `bytes` from a VBO's byte `srcOffset` to the
	// read-back's `dstOffset`, on the GPU, after earlier shader writes to the
	// VBO (it issues the buffer-update barrier). ReadReadback returns `count`
	// 32-bit values from byte `offset` as floats (bit patterns kept); read only
	// once a fence created after the copy has passed, or the values may be
	// stale or torn. DeleteReadback frees one; an unknown handle is a no-op.
	void (*CreateReadback)(const GfxUIntQuery* query, GfxUIntResult* result);
	void (*CopyVBOToReadback)(const GfxReadbackCopyQuery* query, GfxEmptyResult* result);
	void (*ReadReadback)(const GfxReadbackReadQuery* query, GfxVBODownloadResult* result);
	void (*DeleteReadback)(const GfxUIntQuery* query, GfxEmptyResult* result);

	// NEW (no Lua equivalent): a GPU timestamp (glQueryCounter, GL_TIMESTAMP)
	// into a query made by CreateQuery. Read it with GetQuery (or once
	// IsQueryAvailable) as nanoseconds on the GPU's clock. Timestamps taken in
	// different callins of one frame time the GPU work between them, which
	// RunQuery's elapsed time cannot span.
	void (*QueryCounter)(const GfxUIntQuery* query, GfxEmptyResult* result);

	// NEW (no Lua equivalent): a named texture (the name TextureInfo takes, qualifiers
	// included) loaded in the background, as asset streaming in established engines does it
	// (Unity's async upload pipeline, Unreal's texture streaming): the file read and decode run
	// on the engine's worker threads, then the engine makes the texture over the next drawn
	// frames within the upload rate every texture made in steps shares (`TextureUploadRate`
	// MiB a second: a block-compressed map goes up coarsest level first, a large level in rows),
	// at the TextureMipSkip and TextureMipFloor in force when it was queued. A 4096 x 4096 DXT5
	// map decodes in 35 to 50 ms and uploads in 6 to 18 ms; neither lands in one frame.
	// PreloadTexture queues it and returns at once: true when it was queued, false when the
	// texture is already loaded or queued, or the name is empty. TexturePreloadState says how
	// far it is; the name is a texture once it says `loaded`. TextureInfo (or a bind) of a name
	// still on its way makes it at once, waiting for its decode. DeleteTexture of a name that is
	// no created texture drops one on its way (true when there was one). Decoded images are held
	// in main memory until made. Textures are made while a game runs. On an engine built
	// without worker threads the decode happens inside PreloadTexture.
	void (*PreloadTexture)(const GfxTextureNameQuery* query, GfxBoolResult* result);
	void (*TexturePreloadState)(const GfxTextureNameQuery* query, GfxTexturePreloadStateResult* result);

	// Draw the VAO's elements with a command in an SSBO. The five words are count,
	// instance count, first index, base vertex, and base instance, in that order.
	// The caller can prepare them on the GPU, with GL_COMMAND_BARRIER_BIT before the draw.
	void (*DrawElementsIndirectVAO)(const GfxVAODrawElementsIndirectQuery* query, GfxEmptyResult* result);

	// NEW (no Lua equivalent): BindTexture for a depth texture read with hardware depth
	// comparison, a sampler2DShadow (shadow maps, a game's own depth targets, as Direct3D's
	// comparison samplers and Vulkan's compareEnable do). The unit gets a sampler object with
	// the texture's own wrap, filter and border as they are at this call and LEQUAL
	// comparison; the texture's parameters are not changed, and a filtering change by its owner
	// (the shadow presets') applies at the next bind. Any later BindTexture of the unit, or this
	// call with enable=false, removes the sampler. Fails with InvalidArgument for a texture
	// that is not a 2D depth texture, NotReady without sampler objects.
	void (*BindDepthTexture)(const GfxTextureBindQuery* query, GfxBoolResult* result);

	// API 1.32+, appended to keep the 1.31 table's slots. CreateShader, compiled on the driver's
	// threads where it can (GL_KHR_parallel_shader_compile): returns at once, ShaderState says
	// when it is done. Any use of it before then waits for it. Without the extension it is
	// CreateShader.
	void (*StartShader)(const GfxCreateShaderQuery* query, GfxCreateShaderResult* result);
	void (*ShaderState)(const GfxShaderStateQuery* query, GfxShaderStateResult* result);

	// API 1.33+: submit `drawCount` indexed indirect commands from an SSBO in one
	// glMultiDrawElementsIndirect call, with `stride` bytes between commands (0 = tightly packed).
	void (*MultiDrawElementsIndirectVAO)(const GfxVAOMultiDrawElementsIndirectQuery* query, GfxEmptyResult* result);

	// API 1.43+ (no Lua equivalent): whether the engine keeps a copy in main memory of what is
	// uploaded to a buffer, as large as the buffer. It does unless told not to: DownloadVBO without
	// forceGPURead reads that copy. A buffer nobody reads that way (geometry, storage for shaders)
	// does without: call this with keep=false after GetVBO and before DefineVBO, and uploads go
	// straight to the GPU. DownloadVBO then needs forceGPURead, and fails with OperationFailed
	// without it. A write of one attribute among others in an element (UploadVBO with an attribute,
	// InstanceDataFrom*VBO, MatrixDataFromProjectilesVBO) then goes up an element at a time and
	// leaves the rest as the GPU has it. With the copy, that attribute's elements, or for instance
	// and matrix data the whole buffer, are sent again from it, which undoes what ClearVBO, a shader
	// or CopyToVBO from a buffer without a copy wrote: the copy does not follow those.
	// Fails with InvalidArgument once the buffer is defined.
	void (*KeepUploadsVBO)(const GfxVBOKeepUploadsQuery* query, GfxEmptyResult* result);
};

extern const GfxApi GFX_API;

#ifdef __cplusplus
}
#endif
