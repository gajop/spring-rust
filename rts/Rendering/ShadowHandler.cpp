/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */
#include <cfloat>
#include <cmath>

#include "ShadowHandler.h"
#include "Rendering/Models/ModelPieceBatch.h"
#include "Rendering/SnapshotWorldRenderer.h"
#include "System/SimRenderBridge.h"

#include "Rendering/RenderProfile.h"
#include "ShadowCasters.h"
#include "Game/Camera.h"
#include "Game/CameraHandler.h"
#include "Game/GameVersion.h"
#include "Game/GlobalUnsynced.h"
#include "Map/BaseGroundDrawer.h"
#include "Map/Ground.h"
#include "Map/MapInfo.h"
#include "Map/ReadMap.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/Features/FeatureDrawer.h"
#include "Rendering/Env/Particles/ProjectileDrawer.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/Env/GrassDrawer.h"
#include "Rendering/Env/ISky.h"
#include "Rendering/GL/FBO.h"
#include "Rendering/GL/myGL.h"
#include "Rendering/Shaders/ShaderHandler.h"
#include "Rendering/Shaders/Shader.h"
#include "Rendering/GL/RenderBuffers.h"
#include "Sim/Features/Feature.h"
#include "Sim/Features/FeatureHandler.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitHandler.h"
#include "System/Config/ConfigHandler.h"
#include "System/EventHandler.h"
#include "System/Matrix44f.h"
#include "System/SpringMath.h"
#include "System/StringUtil.h"
#include "System/Log/ILog.h"

#include <fmt/format.h>

CONFIG(int, Shadows).defaultValue(2).headlessValue(-1).minimumValue(-1).safemodeValue(-1).description("Sets whether shadows are rendered.\n-1:=forceoff, 0:=off, 1:=full, 2:=fast (skip terrain)"); //FIXME document bitmask
CONFIG(int, ShadowMapSize).defaultValue(CShadowHandler::DEF_SHADOWMAP_SIZE).minimumValue(32).description("Sets the resolution of shadows. Higher numbers increase quality at the cost of performance.");
CONFIG(int, ShadowProjectionMode).defaultValue(CShadowHandler::SHADOWPROMODE_CAM_CENTER).minimumValue(CShadowHandler::SHADOWPROMODE_MAP_CENTER).maximumValue(CShadowHandler::SHADOWPROMODE_RECEIVERS_STABLE).description("How the shadow map is fitted.\n0:=whole map, 1:=camera frustum, 2:=whichever is smaller, 3:=camera frustum with axes fixed to the light, center snapped to whole texels and size in steps (edges do not crawl as the camera moves), 4:=visible 3D receivers with light-fixed axes, texel-snapped center and stepped size (tightest fit for space/non-terrain maps). Applies live.");
CONFIG(float, ShadowReceiverMinShare).defaultValue(0.0f).minimumValue(0.0f).maximumValue(1.0f).description("For ShadowProjectionMode 4: models whose projected diameter is under this share of the largest one in view do not widen the shadow map, so one large model far behind does not blur the shadows on a near one. They are lit where they lie outside the map. 0: every receiver widens it.");
CONFIG(float, ShadowReceiverKeepHeight).defaultValue(0.1f).minimumValue(0.0f).maximumValue(1.0f).description("With ShadowReceiverMinShare: a model whose projected diameter is at least this share of the view's height always widens the shadow map, however large another one is.");
CONFIG(bool, ShadowColorMode).defaultValue(true).description("Whether the colorbuffer of shadowmap FBO is RGB vs greyscale(to conserve some VRAM)");

CShadowHandler shadowHandler;

namespace {
bool g_shadowRecvCfgInit = false;
float g_shadowRecvMinPixels = 0.0f;
float g_shadowRecvMinShare = 0.0f;
struct ShadowRecvCfgObserver {
	void ConfigNotify(const std::string& key, const std::string&) {
		if (configHandler == nullptr) return;
		if (key == "ShadowReceiverMinPixels")
			g_shadowRecvMinPixels = std::max(configHandler->GetFloat("ShadowReceiverMinPixels"), 0.0f);
		else if (key == "ShadowReceiverMinShare")
			g_shadowRecvMinShare = std::clamp(configHandler->GetFloat("ShadowReceiverMinShare"), 0.0f, 1.0f);
	}
} g_shadowRecvCfgObserver;
void EnsureShadowRecvCfgCached() {
	if (g_shadowRecvCfgInit || configHandler == nullptr)
		return;
	g_shadowRecvMinPixels = std::max(configHandler->GetFloat("ShadowReceiverMinPixels"), 0.0f);
	g_shadowRecvMinShare = std::clamp(configHandler->GetFloat("ShadowReceiverMinShare"), 0.0f, 1.0f);
	configHandler->NotifyOnChange(&g_shadowRecvCfgObserver, {"ShadowReceiverMinPixels", "ShadowReceiverMinShare"});
	g_shadowRecvCfgInit = true;
}
} // namespace

void CShadowHandler::Reload(const char* argv)
{
	int nextShadowConfig = (shadowConfig + 1) & 0xF;
	int nextShadowMapSize = shadowMapSize;
	int nextShadowProMode = shadowProMode;
	int nextShadowColorMode = shadowColorMode;

	if (argv != nullptr)
		(void) sscanf(argv, "%i %i %i %i", &nextShadowConfig, &nextShadowMapSize, &nextShadowProMode, &nextShadowColorMode);

	// do nothing without a parameter change
	if (nextShadowConfig == shadowConfig && nextShadowMapSize == shadowMapSize && nextShadowProMode == shadowProMode && nextShadowColorMode == shadowColorMode)
		return;

	configHandler->Set("Shadows", nextShadowConfig & 0xF);
	configHandler->Set("ShadowMapSize", std::clamp(nextShadowMapSize, int(MIN_SHADOWMAP_SIZE), int(MAX_SHADOWMAP_SIZE)));
	// only store a mode that was asked for: one set for this session (an overlay) stays unsaved
	if (nextShadowProMode != shadowProMode)
		configHandler->Set("ShadowProjectionMode", std::clamp(nextShadowProMode, int(SHADOWPROMODE_MAP_CENTER), int(SHADOWPROMODE_RECEIVERS_STABLE)));
	configHandler->Set("ShadowColorMode", static_cast<bool>(nextShadowColorMode));

	Kill();
	Init();
}

void CShadowHandler::Init()
{
	const bool tmpFirstInit = firstInit;
	firstInit = false;

	shadowConfig  = configHandler->GetInt("Shadows");
	shadowMapSize = configHandler->GetInt("ShadowMapSize");
	// disabled; other option usually produces worse resolution
	shadowProMode = configHandler->GetInt("ShadowProjectionMode");
	//shadowProMode = SHADOWPROMODE_CAM_CENTER;
	stableProjDiameter = 0.0f;
	// the fit is only matrices, so a game can change it live
	configHandler->NotifyOnChange(this, {"ShadowProjectionMode"});
	shadowColorMode = configHandler->GetInt("ShadowColorMode");
	shadowGenBits = SHADOWGEN_BIT_NONE;

	shadowsLoaded = false;
	inShadowPass = false;

	shadowDepthTexture = 0;
	shadowColorTexture = 0;

	if (!tmpFirstInit && !shadowsSupported)
		return;

	// possible values for the "Shadows" config-parameter:
	// < 0: disable and don't try to initialize
	//   0: disable, but create a fallback FBO
	// > 0: enabled (by default for all shadow-casting geometry if equal to 1)
	if (shadowConfig < 0) {
		LOG("[%s] shadow rendering is disabled (config-value %d)", __func__, shadowConfig);
		return;
	}

	if (shadowConfig > 0)
		shadowGenBits = SHADOWGEN_BIT_MODEL | SHADOWGEN_BIT_MAP | SHADOWGEN_BIT_PROJ | SHADOWGEN_BIT_TREE;

	if (shadowConfig > 1)
		shadowGenBits &= (~shadowConfig);

	// no warnings when running headless
	if (SpringVersion::IsHeadless())
		return;

	if (!InitFBOAndTextures()) {
		// free any resources allocated by InitFBOAndTextures()
		FreeFBOAndTextures();

		LOG_L(L_ERROR, "[%s] failed to initialize depth-texture FBO", __func__);
		return;
	}

	if (tmpFirstInit)
		shadowsSupported = true;

	LoadProjectionMatrix(CCameraHandler::GetCamera(CCamera::CAMTYPE_SHADOW));

	if (shadowConfig > 0)
		LoadShadowGenShaders();
}

void CShadowHandler::Kill()
{
	configHandler->RemoveObserver(this);
	FreeFBOAndTextures();
	shaderHandler->ReleaseProgramObjects("[ShadowHandler]");
	shadowGenProgs.fill(nullptr);
}


void CShadowHandler::ConfigNotify(const std::string& key, const std::string& value)
{
	const int nextShadowProMode = std::clamp(configHandler->GetInt("ShadowProjectionMode"), int(SHADOWPROMODE_MAP_CENTER), int(SHADOWPROMODE_RECEIVERS_STABLE));

	if (nextShadowProMode != shadowProMode)
		LOG("[%s] shadow projection mode %d", __func__, nextShadowProMode);

	shadowProMode = nextShadowProMode;
	stableProjDiameter = 0.0f;
}

void CShadowHandler::Update()
{
	if (!shadowsLoaded || shadowConfig <= 0 || shadowGenBits == SHADOWGEN_BIT_NONE)
		return;

	CCamera* playCam = CCameraHandler::GetCamera(CCamera::CAMTYPE_PLAYER);
	CCamera* shadCam = CCameraHandler::GetCamera(CCamera::CAMTYPE_SHADOW);

	SetShadowMatrix(playCam, shadCam);
	SetShadowCamera(shadCam);
}

void CShadowHandler::SaveShadowMapTextures() const
{
	glSaveTexture(shadowDepthTexture, fmt::format("smDepth_{}.png", globalRendering->drawFrame).c_str());
	glSaveTexture(shadowColorTexture, fmt::format("smColor_{}.png", globalRendering->drawFrame).c_str());
}

void CShadowHandler::DrawFrustumDebug() const
{
	if (!debugFrustum || !shadowsLoaded)
		return;

	CCamera* shadCam = CCameraHandler::GetCamera(CCamera::CAMTYPE_SHADOW);

	auto& rb = RenderBuffer::GetTypedRenderBuffer<VA_TYPE_0>();
	rb.AssertSubmission();

	rb.AddVertices({ { shadCam->GetFrustumVert(0) }, { shadCam->GetFrustumVert(1) } }); // NBL - NBR
	rb.AddVertices({ { shadCam->GetFrustumVert(1) }, { shadCam->GetFrustumVert(2) } }); // NBR - NTR
	rb.AddVertices({ { shadCam->GetFrustumVert(2) }, { shadCam->GetFrustumVert(3) } }); // NTR - NTL
	rb.AddVertices({ { shadCam->GetFrustumVert(3) }, { shadCam->GetFrustumVert(0) } }); // NTL - NBL

	rb.AddVertices({ { shadCam->GetFrustumVert(3) }, { shadCam->GetFrustumVert(7) } }); // NTL - FTL
	rb.AddVertices({ { shadCam->GetFrustumVert(2) }, { shadCam->GetFrustumVert(6) } }); // NTR - FTR
	rb.AddVertices({ { shadCam->GetFrustumVert(0) }, { shadCam->GetFrustumVert(4) } }); // NBL - FBL
	rb.AddVertices({ { shadCam->GetFrustumVert(1) }, { shadCam->GetFrustumVert(5) } }); // NBR - FBR

	rb.AddVertices({ { shadCam->GetFrustumVert(4) }, { shadCam->GetFrustumVert(5) } }); // FBL - FBR
	rb.AddVertices({ { shadCam->GetFrustumVert(5) }, { shadCam->GetFrustumVert(6) } }); // FBR - FTR
	rb.AddVertices({ { shadCam->GetFrustumVert(6) }, { shadCam->GetFrustumVert(7) } }); // FTR - FTL
	rb.AddVertices({ { shadCam->GetFrustumVert(7) }, { shadCam->GetFrustumVert(4) } }); // FTL - FBL

	auto& sh = rb.GetShader();
	glLineWidth(2.0f);
	sh.Enable();
	sh.SetUniform("ucolor", 0.0f, 0.0f, 1.0f, 1.0f);
	rb.DrawArrays(GL_LINES);
	sh.SetUniform("ucolor", 1.0f, 1.0f, 1.0f, 1.0f);
	sh.Disable();
	glLineWidth(1.0f);
}

void CShadowHandler::FreeFBOAndTextures() {
	if (smOpaqFBO.IsValid()) {
		smOpaqFBO.Bind();
		smOpaqFBO.DetachAll();
		smOpaqFBO.Unbind();
	}

	smOpaqFBO.Kill();

	glDeleteTextures(1, &shadowDepthTexture); shadowDepthTexture = 0;
	glDeleteTextures(1, &shadowColorTexture); shadowColorTexture = 0;
}



void CShadowHandler::LoadProjectionMatrix(const CCamera* shadowCam)
{
	const CMatrix44f& ccm = shadowCam->GetClipControlMatrix();
	      CMatrix44f& spm = projMatrix[SHADOWMAT_TYPE_DRAWING];

	// same as glOrtho(-1, 1,  -1, 1,  -1, 1); just inverts Z
	// spm.LoadIdentity();
	// spm.SetZ(-FwdVector);

	// same as glOrtho(0, 1,  0, 1,  0, -1); maps [0,1] to [-1,1]
	spm.LoadIdentity();
	spm.Translate(-OnesVector);
	spm.Scale(OnesVector * 2.0f);

	// if using ZTO clip-space, cancel out the above remap for Z
	spm = ccm * spm;
}

void CShadowHandler::LoadShadowGenShaders()
{
	#define sh shaderHandler
	static const std::string shadowGenProgHandles[SHADOWGEN_PROGRAM_COUNT] = {
		"ShadowGenShaderProgModel",
		"ShadowGenShaderProgModelGL4",
		"ShadowGenshaderProgMap",
		"ShadowGenshaderProgProjectileOpaque",
		"ShadowGenShaderProgModelInstanced",
		"ShadowGenshaderProgProjectileOpaqueInstanced",
	};
	static const std::string shadowGenProgDefines[SHADOWGEN_PROGRAM_COUNT] = {
		"#define SHADOWGEN_PROGRAM_MODEL\n",
		"#define SHADOWGEN_PROGRAM_MODEL_GL4\n",
		"#define SHADOWGEN_PROGRAM_MAP\n",
		"#define SHADOWGEN_PROGRAM_PROJ_OPAQ\n",
		"#define SHADOWGEN_PROGRAM_MODEL\n#define MODEL_PIECE_BATCH 1\n",
		"#define SHADOWGEN_PROGRAM_PROJ_OPAQ\n#define MODEL_PIECE_BATCH 1\n",
	};

	// #version has to be added here because it is conditional
	static const std::string versionDefs[3] = {
		"#version 130\n",
		"#version " + IntToString(globalRendering->supportFragDepthLayout? 420: 130) + "\n",
	};

	static const std::string extraDefs =
		("#define SUPPORT_CLIP_CONTROL " + IntToString(globalRendering->supportClipSpaceControl) + "\n") +
		("#define SUPPORT_DEPTH_LAYOUT " + IntToString(globalRendering->supportFragDepthLayout) + "\n");

	// GLSL 1.30 has no depth layout
	static const std::string retryDefs =
		("#define SUPPORT_CLIP_CONTROL " + IntToString(globalRendering->supportClipSpaceControl) + "\n") +
		"#define SUPPORT_DEPTH_LAYOUT 0\n";

	for (int i = 0; i < SHADOWGEN_PROGRAM_COUNT; i++) {
		if (i == SHADOWGEN_PROGRAM_MODEL_GL4)
			continue; //special path

		if (i == SHADOWGEN_PROGRAM_MAP)
			continue; //special path

		const bool instanced = (i == SHADOWGEN_PROGRAM_MODEL_INSTANCED || i == SHADOWGEN_PROGRAM_PROJECTILE_INSTANCED);
		if (instanced && !ModelPieceBatch::Supported())
			continue;

		Shader::IProgramObject* po = sh->CreateProgramObject("[ShadowHandler]", shadowGenProgHandles[i] + "GLSL");

		po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenVertProg.glsl", versionDefs[0] + shadowGenProgDefines[i] + extraDefs, GL_VERTEX_SHADER));
		po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenFragProg.glsl", versionDefs[1] + shadowGenProgDefines[i] + extraDefs, GL_FRAGMENT_SHADER));
		// a batch program that does not work out is released, so that reloading all shaders does not
		// try it again; its pass goes without
		const auto discard = [&] { sh->ReleaseProgramObject("[ShadowHandler]", shadowGenProgHandles[i] + "GLSL"); };
		if (instanced) {
			if (!ModelPieceBatch::KnownTo(po)) {
				discard();
				continue;
			}
			ModelPieceBatch::BindAttribs(po);
		}

		po->Link();

		if (!po->IsValid()) {
			po->RemoveShaderObject(GL_FRAGMENT_SHADER);
			po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenFragProg.glsl", versionDefs[0] + shadowGenProgDefines[i] + retryDefs, GL_FRAGMENT_SHADER));
			po->Reload(true, false); // Link does nothing while the flags stay the same
			if (instanced && !po->IsValid()) {
				discard();
				continue;
			}
		}

		po->Enable();
		po->SetUniform("alphaMaskTex", 0);
		po->SetUniform("alphaParams", mapInfo->map.voidAlphaMin, 0.0f);
		po->Disable();
		po->Validate();

		shadowGenProgs[i] = po;
	}
	{
		Shader::IProgramObject* po = sh->CreateProgramObject("[ShadowHandler]", shadowGenProgHandles[SHADOWGEN_PROGRAM_MAP] + "GLSL");

		po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenVertMapProg.glsl", versionDefs[0] + shadowGenProgDefines[SHADOWGEN_PROGRAM_MAP] + extraDefs, GL_VERTEX_SHADER));
		po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenFragProg.glsl"   , versionDefs[1] + shadowGenProgDefines[SHADOWGEN_PROGRAM_MAP] + extraDefs, GL_FRAGMENT_SHADER));
		po->BindAttribLocation("vertexPos", 0);
		po->Link();
		po->Enable();
		po->SetUniform("alphaMaskTex", 0);
		po->SetUniform("heightMapTex", 1);
		po->SetUniform("alphaParams", mapInfo->map.voidAlphaMin, 0.0f);
		po->SetUniform("mapSize",
			static_cast<float>(mapDims.mapx * SQUARE_SIZE), static_cast<float>(mapDims.mapy * SQUARE_SIZE),
					   1.0f / (mapDims.mapx * SQUARE_SIZE),            1.0f / (mapDims.mapy * SQUARE_SIZE)
		);
		po->SetUniform("texSquare", 0, 0);
		po->Disable();
		po->Validate();

		if (!po->IsValid()) {
			po->RemoveShaderObject(GL_FRAGMENT_SHADER);
			po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenFragProg.glsl", versionDefs[0] + shadowGenProgDefines[SHADOWGEN_PROGRAM_MAP] + extraDefs, GL_FRAGMENT_SHADER));
			po->Link();
			po->Enable();
			po->SetUniform("alphaMaskTex", 0);
			po->SetUniform("heightMapTex", 1);
			po->SetUniform("alphaParams", mapInfo->map.voidAlphaMin, 0.0f);
			po->SetUniform("mapSize",
				static_cast<float>(mapDims.mapx * SQUARE_SIZE), static_cast<float>(mapDims.mapy * SQUARE_SIZE),
						   1.0f / (mapDims.mapx * SQUARE_SIZE),            1.0f / (mapDims.mapy * SQUARE_SIZE)
			);
			po->SetUniform("texSquare", 0, 0);
			po->Disable();
			po->Validate();
		}

		shadowGenProgs[SHADOWGEN_PROGRAM_MAP] = po;
	}
	if (globalRendering->haveGL4) {
		Shader::IProgramObject* po = sh->CreateProgramObject("[ShadowHandler]", shadowGenProgHandles[SHADOWGEN_PROGRAM_MODEL_GL4] + "GLSL");

		po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenVertProgGL4.glsl", shadowGenProgDefines[SHADOWGEN_PROGRAM_MODEL_GL4] + extraDefs, GL_VERTEX_SHADER));
		po->AttachShaderObject(sh->CreateShaderObject("GLSL/ShadowGenFragProgGL4.glsl", shadowGenProgDefines[SHADOWGEN_PROGRAM_MODEL_GL4] + extraDefs, GL_FRAGMENT_SHADER));
		po->Link();
		po->Enable();
		po->SetUniform("alphaCtrl", 0.5f, 1.0f, 0.0f, 0.0f); // test > 0.5
		po->Disable();
		po->Validate();

		shadowGenProgs[SHADOWGEN_PROGRAM_MODEL_GL4] = po;
	}

	shadowsLoaded = true;
	#undef sh
}



bool CShadowHandler::InitFBOAndTextures()
{
	//create dummy textures / FBO in case shadowConfig is 0
	const int realShTexSize = shadowConfig > 0 ? shadowMapSize : 1;

	// smOpaqFBO is no-op constructed, has to be initialized manually
	smOpaqFBO.Init(false);

	if (!smOpaqFBO.IsValid()) {
		LOG_L(L_ERROR, "[%s] framebuffer not valid", __func__);
		return false;
	}

	// TODO: add bit depth?
	static constexpr struct {
		GLint clampMode;
		GLint filterMode;
		const char* name;
	} presets[] = {
		{GL_CLAMP_TO_BORDER, GL_LINEAR , "SHADOW-BEST"  },
		{GL_CLAMP_TO_EDGE  , GL_NEAREST, "SHADOW-COMPAT"},
	};

	static constexpr float one[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

	bool status = false;
	for (const auto& preset : presets)
	{
		if (FBO::GetCurrentBoundFBO() == smOpaqFBO.GetId())
			smOpaqFBO.DetachAll();

		//depth
		glDeleteTextures(1, &shadowDepthTexture);
		glGenTextures(1, &shadowDepthTexture);
		glBindTexture(GL_TEXTURE_2D, shadowDepthTexture);

		glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, one);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, preset.clampMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, preset.clampMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, preset.filterMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, preset.filterMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0); //no mips

		const int depthBits = std::min(globalRendering->supportDepthBufferBitDepth, 24);
		const GLint depthFormat = CGlobalRendering::DepthBitsToFormat(depthBits);

		glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
		glTexImage2D(GL_TEXTURE_2D, 0, depthFormat, realShTexSize, realShTexSize, 0, GL_DEPTH_COMPONENT, GL_FLOAT, nullptr);
		glBindTexture(GL_TEXTURE_2D, 0);

		/// color
		glDeleteTextures(1, &shadowColorTexture);
		glGenTextures(1, &shadowColorTexture);
		glBindTexture(GL_TEXTURE_2D, shadowColorTexture);

		glTexParameterfv(GL_TEXTURE_2D, GL_TEXTURE_BORDER_COLOR, one);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, preset.clampMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, preset.clampMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, preset.filterMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, preset.filterMode);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_BASE_LEVEL, 0);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 0); //no mips
		// TODO: Figure out if mips make sense here.

		if (static_cast<bool>(shadowColorMode)) {
			// seems like GL_RGB8 has enough precision
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGB8, realShTexSize, realShTexSize, 0, GL_RGB, GL_UNSIGNED_BYTE, nullptr);
			static constexpr GLint swizzleMask[] = { GL_RED, GL_GREEN, GL_BLUE, GL_ONE };
			glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzleMask);

		}
		else {
			// Conserve VRAM
			glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, realShTexSize, realShTexSize, 0, GL_RED, GL_UNSIGNED_BYTE, nullptr);
			static constexpr GLint swizzleMask[] = { GL_RED, GL_RED, GL_RED, GL_ONE };
			glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzleMask);
		}
		glBindTexture(GL_TEXTURE_2D, 0);

		// Mesa complains about an incomplete FBO if calling Bind before TexImage (?)
		smOpaqFBO.Bind();
		smOpaqFBO.AttachTexture(shadowDepthTexture, GL_TEXTURE_2D, GL_DEPTH_ATTACHMENT);
		smOpaqFBO.AttachTexture(shadowColorTexture, GL_TEXTURE_2D, GL_COLOR_ATTACHMENT0);

		glDrawBuffer(GL_COLOR_ATTACHMENT0);
		glReadBuffer(GL_COLOR_ATTACHMENT0);

		// test the FBO
		status = smOpaqFBO.CheckStatus(preset.name);

		if (status) //exit on the first occasion
			break;
	}

	glClearDepth(1.0f);
	glClear(GL_DEPTH_BUFFER_BIT);
	EnableColorOutput(true);
	glClearColor(1.0f, 1.0f, 1.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	smOpaqFBO.Unbind();

	// revert to FBO = 0 default
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	emptyShadowMapCleared = false;

	return status;
}

void CShadowHandler::DrawShadowPasses(bool castersReady)
{
	inShadowPass = true;

	glPushAttrib(GL_POLYGON_BIT | GL_ENABLE_BIT);
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);

	eventHandler.DrawWorldShadow();

	EnableColorOutput(true);
	glClearColor(1.0f, 1.0f, 1.0f, 0.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	EnableColorOutput(false);

	if ((shadowGenBits & SHADOWGEN_BIT_TREE) != 0) {
		grassDrawer->DrawShadow();
	}

	if ((shadowGenBits & SHADOWGEN_BIT_PROJ) != 0) {
		projectileDrawer->DrawShadowOpaque();
	}
	if ((shadowGenBits & SHADOWGEN_BIT_MODEL) != 0) {
		if (!castersReady)
			ShadowCasters::Begin();
		if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
			{
				RenderProfile::Scope renderProfile(RenderProfile::Pass::UnitShadows);
				SnapshotWorldRenderer::DrawShadowUnits(*snap);
			}
			{
				RenderProfile::Scope renderProfile(RenderProfile::Pass::FeatureShadows);
				SnapshotWorldRenderer::DrawShadowFeatures(*snap);
			}
		} else {
			{
				RenderProfile::Scope renderProfile(RenderProfile::Pass::UnitShadows);
				unitDrawer->DrawShadowPass();
			}
			{
				RenderProfile::Scope renderProfile(RenderProfile::Pass::FeatureShadows);
				featureDrawer->DrawShadowPass();
			}
		}
		ShadowCasters::End();
	}

	// cull front-faces during the terrain shadow pass: sun direction
	// can be set so oblique that geometry back-faces are visible (eg.
	// from hills near map edges) from its POV
	//
	// not the best idea, causes acne when projecting the shadow-map
	// (rasterizing back-faces writes different depth values) and is
	// no longer required since border geometry will fully hide them
	// (could just disable culling of terrain faces entirely, but we
	// also want to prevent overdraw in low-angle passes)
	// glCullFace(GL_FRONT);

	// Restore GL_BACK culling, because Lua shadow materials might
	// have changed culling at their own discretion
	glCullFace(GL_BACK);
	if ((shadowGenBits & SHADOWGEN_BIT_MAP) != 0){
		ZoneScopedN("Draw::World::CreateShadows::Terrain");
		RenderProfile::Scope renderProfile(RenderProfile::Pass::TerrainShadows);
		readMap->GetGroundDrawer()->DrawShadowPass();
	}

	//transparent pass, comes last
	if ((shadowGenBits & SHADOWGEN_BIT_PROJ) != 0) {
		projectileDrawer->DrawShadowTransparent();
		eventHandler.DrawShadowPassTransparent();
	}

	glPopAttrib();

	inShadowPass = false;
}

static CMatrix44f ComposeLightMatrix(const CCamera* playerCam, const ISkyLight* light)
{
	CMatrix44f lightMatrix;

	// sun direction is in world-space, invert it
	float3 zDir = -float3(light->GetLightDir());

	// Try to rotate LM's X and Y around Z direction to fit playerCam tightest

	// find the most orthogonal vector to zDir and call it xDir
	float minDot = 1.0f;
	float3 xDir;
	for (const auto* dir : { &playerCam->forward, &playerCam->right, &playerCam->up }) {
		const float dp = zDir.dot(*dir);
		if (math::fabs(dp) < minDot) {
			xDir = std::copysign(1.0f, dp) * (*dir);
			minDot = math::fabs(dp);
		}
	}

	// orthonormalize
	xDir = (xDir - xDir.dot(zDir) * zDir).ANormalize();
	float3 yDir = xDir.cross(zDir).ANormalize();

	lightMatrix.SetZ(zDir);
	lightMatrix.SetY(yDir);
	lightMatrix.SetX(xDir);

	return lightMatrix;
}

// Axes fixed to the light, whatever the camera does: x is world x (or z with the
// light along x) made orthogonal to the light, so the texel grid does not turn.
static CMatrix44f ComposeFixedLightMatrix(const ISkyLight* light)
{
	CMatrix44f lightMatrix;

	const float3 zDir = -float3(light->GetLightDir());
	const float3 xRef = (math::fabs(zDir.x) < 0.9f) ? RgtVector : FwdVector;

	const float3 xDir = (xRef - xRef.dot(zDir) * zDir).ANormalize();
	const float3 yDir = xDir.cross(zDir).ANormalize();

	lightMatrix.SetZ(zDir);
	lightMatrix.SetY(yDir);
	lightMatrix.SetX(xDir);

	return lightMatrix;
}

static CMatrix44f ComposeScaleMatrix(const float4 scales)
{
	// note: T is z-bias, scales.z is z-near
	return (CMatrix44f(FwdVector * 0.5f, RgtVector / scales.x, UpVector / scales.y, FwdVector / scales.w));
}

void CShadowHandler::SetShadowMatrix(CCamera* playerCam, CCamera* shadowCam)
{
	const bool fixedLightAxes =
		(shadowProMode == SHADOWPROMODE_CAM_STABLE) ||
		(shadowProMode == SHADOWPROMODE_RECEIVERS_STABLE);
	const CMatrix44f lightMatrix = fixedLightAxes?
		ComposeFixedLightMatrix(ISky::GetSky()->GetLight()):
		ComposeLightMatrix(playerCam, ISky::GetSky()->GetLight());
	const CMatrix44f scaleMatrix = ComposeScaleMatrix(shadowProjScales = GetShadowProjectionScales(playerCam, lightMatrix));

	// KISS; define only the world-to-light transform (P[CULLING] is unused anyway)
	//
	// we have two options: either place the camera such that it *looks at* projMidPos
	// (along lightMatrix.GetZ()) or such that it is *at or behind* projMidPos looking
	// in the inverse direction (the latter is chosen here since this matrix determines
	// the shadow-camera's position and thereby terrain tessellation shadow-LOD)
	// NOTE:
	//   should be -X-Z, but particle-quads are sensitive to right being flipped
	//   we can omit inverting X (does not impact VC) or disable PD face-culling
	//   or just let objects end up behind znear since InView only tests against
	//   zfar
	viewMatrix[SHADOWMAT_TYPE_CULLING].LoadIdentity();
	viewMatrix[SHADOWMAT_TYPE_CULLING].SetX(lightMatrix.GetX());
	viewMatrix[SHADOWMAT_TYPE_CULLING].SetY(lightMatrix.GetY());
	viewMatrix[SHADOWMAT_TYPE_CULLING].SetZ(lightMatrix.GetZ());
	viewMatrix[SHADOWMAT_TYPE_CULLING].SetPos(projMidPos[2]);

	// shaders need this form, projection into SM-space is done by shadow2DProj()
	// note: ShadowGenVertProg is a special case because it does not use uniforms
	viewMatrix[SHADOWMAT_TYPE_DRAWING].LoadIdentity();
	viewMatrix[SHADOWMAT_TYPE_DRAWING].SetX(lightMatrix.GetX());
	viewMatrix[SHADOWMAT_TYPE_DRAWING].SetY(lightMatrix.GetY());
	viewMatrix[SHADOWMAT_TYPE_DRAWING].SetZ(lightMatrix.GetZ());
	viewMatrix[SHADOWMAT_TYPE_DRAWING].Scale(float3(scaleMatrix[0], scaleMatrix[5], scaleMatrix[10])); // extract (X.x, Y.y, Z.z)
	viewMatrix[SHADOWMAT_TYPE_DRAWING].Transpose();
	viewMatrix[SHADOWMAT_TYPE_DRAWING].SetPos(viewMatrix[SHADOWMAT_TYPE_DRAWING] * -projMidPos[2]);
	viewMatrix[SHADOWMAT_TYPE_DRAWING].SetPos(viewMatrix[SHADOWMAT_TYPE_DRAWING].GetPos() + scaleMatrix.GetPos()); // add z-bias
}

void CShadowHandler::SetShadowCamera(CCamera* shadowCam)
{
	const int realShTexSize = shadowConfig > 0 ? shadowMapSize : 1;

	// first set matrices needed by shaders (including ShadowGenVertProg)
	shadowCam->SetProjMatrix(projMatrix[SHADOWMAT_TYPE_DRAWING]);
	shadowCam->SetViewMatrix(viewMatrix[SHADOWMAT_TYPE_DRAWING]);

	shadowCam->SetAspectRatio(shadowProjScales.x / shadowProjScales.y);
	// convert xy-diameter to radius
	shadowCam->SetFrustumScales(shadowProjScales * float4(0.5f, 0.5f, 1.0f, 1.0f));
	shadowCam->UpdateFrustum();
	shadowCam->UpdateLoadViewport(0, 0, realShTexSize, realShTexSize);
	// load matrices into gl_{ModelView,Projection}Matrix
	shadowCam->Update({false, false, false, false, false});

	// next set matrices needed for SP visibility culling (these
	// are *NEVER* loaded into gl_{ModelView,Projection}Matrix!)
	shadowCam->SetProjMatrix(projMatrix[SHADOWMAT_TYPE_CULLING]);
	shadowCam->SetViewMatrix(viewMatrix[SHADOWMAT_TYPE_CULLING]);
	shadowCam->UpdateFrustum();
}


void CShadowHandler::SetupShadowTexSampler(unsigned int texUnit, bool enable) const
{
	glActiveTexture(texUnit);
	glBindTexture(GL_TEXTURE_2D, shadowDepthTexture);

	// support FFP context
	if (enable)
		glEnable(GL_TEXTURE_2D);

	SetupShadowTexSamplerRaw();
}

void CShadowHandler::SetupShadowTexSamplerRaw() const
{
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_R_TO_TEXTURE);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
	glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
	// glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_INTENSITY);
	// glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_ALPHA);
}

void CShadowHandler::ResetShadowTexSampler(unsigned int texUnit, bool disable) const
{
	glActiveTexture(texUnit);
	glBindTexture(GL_TEXTURE_2D, 0);

	if (disable)
		glDisable(GL_TEXTURE_2D);

	ResetShadowTexSamplerRaw();
}

void CShadowHandler::ResetShadowTexSamplerRaw() const
{
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_NONE);
	glTexParameteri(GL_TEXTURE_2D, GL_DEPTH_TEXTURE_MODE, GL_LUMINANCE);
}


static bool GroundReceivesShadows()
{
	return globalRendering->drawGround && !readMap->IsNullMap() && !readMap->HasOnlyVoidWater();
}

void CShadowHandler::CreateShadows()
{
	// Fast path: when no ground/water receives shadows and receiver-based culling finds zero
	// visible 3D shadow receivers (e.g. zoomed out to 2D tactical icons on a space map),
	// keep the shadow map cleared once to 1.0 (unshadowed) and skip the full pass.
	const bool groundReceives = GroundReceivesShadows();
	const bool modelPass = (shadowGenBits & SHADOWGEN_BIT_MODEL) != 0;
	const bool hasLight = ISky::GetSky()->GetLight()->GetLightIntensity() > 0.0f;
	bool castersReady = false;
	if (modelPass && !groundReceives && hasLight) {
		ShadowCasters::Begin();
		castersReady = true;
		if (ShadowCasters::ReceiversActive() && !ShadowCasters::HasReceivers()) {
			ShadowCasters::End();
			if (!emptyShadowMapCleared) {
				smOpaqFBO.Bind();
				glDepthMask(GL_TRUE);
				glClear(GL_DEPTH_BUFFER_BIT);
				EnableColorOutput(true);
				glClearColor(1.0f, 1.0f, 1.0f, 0.0f);
				glClear(GL_COLOR_BUFFER_BIT);
				glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
				emptyShadowMapCleared = true;
			}
			return;
		}
	}
	emptyShadowMapCleared = false;

	// NOTE:
	//   we unbind later in WorldDrawer::GenerateIBLTextures() to save render
	//   context switches (which are one of the slowest OpenGL operations!)
	//   together with VP restoration
	smOpaqFBO.Bind();

	glDisable(GL_BLEND);
	glDisable(GL_LIGHTING);
	glDisable(GL_ALPHA_TEST);
	glDisable(GL_TEXTURE_2D);

	glShadeModel(GL_FLAT);
	glColor4f(1.0f, 1.0f, 1.0f, 1.0f);
	glDepthMask(GL_TRUE);
	glEnable(GL_DEPTH_TEST);
	glClear(GL_DEPTH_BUFFER_BIT);


	//flickers without it. Why?
	SetShadowCamera(CCameraHandler::GetCamera(CCamera::CAMTYPE_SHADOW));

	CCamera* prvCam = CCameraHandler::GetSetActiveCamera(CCamera::CAMTYPE_SHADOW);

	if (hasLight)
		DrawShadowPasses(castersReady);
	else if (castersReady)
		ShadowCasters::End();

	CCameraHandler::SetActiveCamera(prvCam->GetCamType());
	prvCam->Update();


	glShadeModel(GL_SMOOTH);

	//revert to default, EnableColorOutput(true) is not enough
	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
}

void CShadowHandler::EnableColorOutput(bool enable) const
{
	assert(FBO::GetCurrentBoundFBO() == smOpaqFBO.GetId());

	const GLboolean b = static_cast<GLboolean>(enable);
	glColorMask(b, b, b, GL_FALSE);
}



float4 CShadowHandler::GetShadowProjectionScales(CCamera* playerCam, const CMatrix44f& lightViewMat) {
	float4 projScales;
	float2 projRadius;

	// NOTE:
	//   the xy-scaling factors from CalcMinMaxView do not change linearly
	//   or smoothly with camera movements, creating visible artefacts (eg.
	//   large jumps in shadow resolution)
	//
	//   therefore, EITHER use "fixed" scaling values such that the entire
	//   map barely fits into the sun's frustum (by pretending it is embedded
	//   in a sphere and taking its diameter), OR variable scaling such that
	//   everything that can be seen by the camera maximally fills the sun's
	//   frustum (choice of projection-style is left to the user and can be
	//   changed at run-time)
	//
	//   the first option means larger maps will have more blurred/aliased
	//   shadows if the depth buffer is kept at the same size, but no (map)
	//   geometry is ever omitted
	//
	//   the second option means shadows have higher average resolution, but
	//   become less sharp as the viewing volume increases (through eg.camera
	//   rotations) and geometry can be omitted in some cases
	//
	// prefer slightly tighter fixed bounds; Mode 4 may expand depthSpan to cover elevated receivers/casters
	projScales.z = 0.0f;
	projScales.w = readMap->GetBoundingRadius() * 2.0f;

	switch (shadowProMode) {
		case SHADOWPROMODE_CAM_CENTER: {
			projScales.x = GetOrthoProjectedFrustumRadius(playerCam, lightViewMat, projMidPos[2]);
		} break;
		case SHADOWPROMODE_MAP_CENTER: {
			projScales.x = GetOrthoProjectedMapRadius(-lightViewMat.GetZ(), projMidPos[2]);
		} break;
		case SHADOWPROMODE_MIX_CAMMAP: {
			projRadius.x = GetOrthoProjectedFrustumRadius(playerCam, lightViewMat, projMidPos[0]);
			projRadius.y = GetOrthoProjectedMapRadius(-lightViewMat.GetZ(), projMidPos[1]);
			projScales.x = std::min(projRadius.x, projRadius.y);

			// pick the center position (0 or 1) for which radius is smallest
			projMidPos[2] = projMidPos[projRadius.x >= projRadius.y];
		} break;
		case SHADOWPROMODE_CAM_STABLE: {
			projScales.x = GetStableProjectedFrustumDiameter(playerCam, lightViewMat, projMidPos[2]);
		} break;
		case SHADOWPROMODE_RECEIVERS_STABLE: {
			projScales.x = GetStableProjectedReceiversDiameter(playerCam, lightViewMat, projMidPos[2], projScales.w);
		} break;
		default: {
			projScales.x = GetOrthoProjectedFrustumRadius(playerCam, lightViewMat, projMidPos[2]);
		} break;
	}

	projScales.y = projScales.x;
	return projScales;
}

float CShadowHandler::GetOrthoProjectedMapRadius(const float3& sunDir, float3& projPos) {
	// to fit the map inside the frustum, we need to know
	// the distance from one corner to its opposing corner
	//
	// this distance is maximal when the sun direction is
	// orthogonal to the diagonal, but in other cases we
	// can gain some precision by projecting the diagonal
	// onto a vector orthogonal to the sun direction and
	// using the length of that projected vector instead
	//
	const float maxMapDiameter = readMap->GetBoundingRadius() * 2.0f;
	static float curMapDiameter = 0.0f;

	// recalculate pos only if the sun-direction has changed
	if (sunProjDir != sunDir) {
		sunProjDir = sunDir;

		float3 sunDirXZ = (sunDir * XZVector).ANormalize();
		float3 mapVerts[2];

		if (sunDirXZ.x >= 0.0f) {
			if (sunDirXZ.z >= 0.0f) {
				// use diagonal vector from top-right to bottom-left
				mapVerts[0] = float3(mapDims.mapx * SQUARE_SIZE, 0.0f,                       0.0f);
				mapVerts[1] = float3(                      0.0f, 0.0f, mapDims.mapy * SQUARE_SIZE);
			} else {
				// use diagonal vector from top-left to bottom-right
				mapVerts[0] = float3(                      0.0f, 0.0f,                       0.0f);
				mapVerts[1] = float3(mapDims.mapx * SQUARE_SIZE, 0.0f, mapDims.mapy * SQUARE_SIZE);
			}
		} else {
			if (sunDirXZ.z >= 0.0f) {
				// use diagonal vector from bottom-right to top-left
				mapVerts[0] = float3(mapDims.mapx * SQUARE_SIZE, 0.0f, mapDims.mapy * SQUARE_SIZE);
				mapVerts[1] = float3(                      0.0f, 0.0f,                       0.0f);
			} else {
				// use diagonal vector from bottom-left to top-right
				mapVerts[0] = float3(                      0.0f, 0.0f, mapDims.mapy * SQUARE_SIZE);
				mapVerts[1] = float3(mapDims.mapx * SQUARE_SIZE, 0.0f,                       0.0f);
			}
		}

		const float3 v1 = (mapVerts[1] - mapVerts[0]).ANormalize();
		const float3 v2 = float3(-sunDirXZ.z, 0.0f, sunDirXZ.x);

		curMapDiameter = maxMapDiameter * v2.dot(v1);

		projPos.x = (mapDims.mapx * SQUARE_SIZE) * 0.5f;
		projPos.z = (mapDims.mapy * SQUARE_SIZE) * 0.5f;
		projPos.y = CGround::GetHeightReal(projPos.x, projPos.z, false);
	}

	return curMapDiameter;
}

float CShadowHandler::GetOrthoProjectedFrustumRadius(CCamera* playerCam, const CMatrix44f& lightViewMat, float3& centerPos) {
	float3 frustumPoints[8];

	#if 0
	{
		float sqRadius = 0.0f;
		projPos = CalcShadowProjectionPos(playerCam, &frustumPoints[0]);

		// calculate radius of the minimally-bounding sphere around projected frustum
		for (unsigned int n = 0; n < 8; n++) {
			sqRadius = std::max(sqRadius, (frustumPoints[n] - projPos).SqLength());
		}

		const float maxMapDiameter = readMap->GetBoundingRadius() * 2.0f;
		const float frustumDiameter = std::sqrt(sqRadius) * 2.0f;

		return (std::min(maxMapDiameter, frustumDiameter));
	}
	#else
	{
		CMatrix44f lightViewCenterMat;
		lightViewCenterMat.SetX(lightViewMat.GetX());
		lightViewCenterMat.SetY(lightViewMat.GetY());
		lightViewCenterMat.SetZ(lightViewMat.GetZ());
		centerPos = CalcShadowProjectionPos(playerCam, &frustumPoints[0]);
		lightViewCenterMat.SetPos(centerPos);

		// find projected width along {x,z}-axes (.x := min, .y := max)
		float2 xbounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
		float2 zbounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

		for (unsigned int n = 0; n < 8; n++) {
			frustumPoints[n] = lightViewCenterMat * frustumPoints[n];

			xbounds.x = std::min(xbounds.x, frustumPoints[n].x);
			xbounds.y = std::max(xbounds.y, frustumPoints[n].x);
			zbounds.x = std::min(zbounds.x, frustumPoints[n].z);
			zbounds.y = std::max(zbounds.y, frustumPoints[n].z);
		}

		// factor in z-bounds to prevent clipping
		return (std::min(readMap->GetBoundingRadius() * 2.0f, std::max(xbounds.y - xbounds.x, zbounds.y - zbounds.x)));
	}
	#endif
}

// The camera frustum's footprint (CalcShadowProjectionPos) bounded in light space,
// as in CAM_CENTER, but stable while the camera moves: the width only changes in
// steps of 2^(1/8), growing as soon as the view needs it and shrinking once the view
// fits two steps less, and the center sits on a whole texel of the light's fixed axes.
// A caster then always falls on the same texels and its edges keep their steps.
float CShadowHandler::GetStableProjectedFrustumDiameter(CCamera* playerCam, const CMatrix44f& lightViewMat, float3& centerPos)
{
	constexpr float STEPS_PER_OCTAVE = 8.0f;
	constexpr float SHRINK_STEPS = 2.0f;
	constexpr float MIN_DIAMETER = 256.0f;

	float3 frustumPoints[8];
	const float3 frustumCenter = CalcShadowProjectionPos(playerCam, &frustumPoints[0]);

	const float3 xDir = lightViewMat.GetX();
	const float3 yDir = lightViewMat.GetY();
	const float3 zDir = lightViewMat.GetZ();

	float2 xbounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
	float2 ybounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};

	for (const float3& p: frustumPoints) {
		xbounds.x = std::min(xbounds.x, p.dot(xDir));
		xbounds.y = std::max(xbounds.y, p.dot(xDir));
		ybounds.x = std::min(ybounds.x, p.dot(yDir));
		ybounds.y = std::max(ybounds.y, p.dot(yDir));
	}

	const float texels = std::max(float(shadowMapSize), 1.0f);
	const float maxDiameter = readMap->GetBoundingRadius() * 2.0f;
	// two texels of slack on each side for the snapped center
	const float needDiameter = std::clamp(std::max(xbounds.y - xbounds.x, ybounds.y - ybounds.x) * (1.0f + 4.0f / texels), MIN_DIAMETER, maxDiameter);

	const float stepped = std::exp2(std::ceil(std::log2(needDiameter) * STEPS_PER_OCTAVE) / STEPS_PER_OCTAVE);
	const float shrinkBelow = stableProjDiameter * std::exp2(-SHRINK_STEPS / STEPS_PER_OCTAVE);

	if (stableProjDiameter <= 0.0f || needDiameter > stableProjDiameter || needDiameter < shrinkBelow)
		stableProjDiameter = stepped;

	const float texelSize = stableProjDiameter / texels;

	const float cx = std::round((xbounds.x + xbounds.y) * 0.5f / texelSize) * texelSize;
	const float cy = std::round((ybounds.x + ybounds.y) * 0.5f / texelSize) * texelSize;
	// depth along the light only shifts every depth value alike; whole elmos keep it steady
	const float cz = std::round(frustumCenter.dot(zDir));

	centerPos = xDir * cx + yDir * cy + zDir * cz;

	return stableProjDiameter;
}

// Fits the shadow map tightly to visible 3D shadow receivers (units and features in the
// player's frustum, excluding 2D tactical icons and sub-threshold receivers) in fixed
// light-space axes, with the same 2^(1/8) diameter hysteresis and whole-texel center
// snapping as SHADOWPROMODE_CAM_STABLE. Falls back to the frustum fit when no receivers
// are visible.
float CShadowHandler::GetStableProjectedReceiversDiameter(CCamera* playerCam, const CMatrix44f& lightViewMat, float3& centerPos, float& depthSpan)
{
	constexpr float STEPS_PER_OCTAVE = 8.0f;
	constexpr float SHRINK_STEPS = 2.0f;
	constexpr float MIN_DIAMETER = 256.0f;

	// On maps where ground/water receives shadows (or when model shadows are disabled),
	// keep the frustum fit and skip scanning units/features.
	if (GroundReceivesShadows() || shadowConfig <= 0 || (shadowGenBits & SHADOWGEN_BIT_MODEL) == 0)
		return GetStableProjectedFrustumDiameter(playerCam, lightViewMat, centerPos);

	const float3 xDir = lightViewMat.GetX();
	const float3 yDir = lightViewMat.GetY();
	const float3 zDir = lightViewMat.GetZ();

	EnsureShadowRecvCfgCached();
	const float minRecvPixels = g_shadowRecvMinPixels;
	const float minRecvShare = g_shadowRecvMinShare;
	const float camLpp = playerCam->GetLPPScale();
	const bool fullView = gu->spectatingFullView;
	const int myAllyTeam = gu->myAllyTeam;

	float2 xbounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
	float2 ybounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
	float2 zbounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
	bool any = false;

	// receivers in view with their projected diameters in pixels, only kept while a share is asked for
	struct FitReceiver { float3 pos; float radius; float pixels; };
	static std::vector<FitReceiver> fitReceivers;
	fitReceivers.clear();
	float mostPixels = 0.0f;

	auto addZ = [&](const float3& p, float r) {
		const float z = p.dot(zDir);
		zbounds.x = std::min(zbounds.x, z - r);
		zbounds.y = std::max(zbounds.y, z + r);
	};

	auto addBounds = [&](const float3& p, float r) {
		const float x = p.dot(xDir);
		const float y = p.dot(yDir);
		xbounds.x = std::min(xbounds.x, x - r);
		xbounds.y = std::max(xbounds.y, x + r);
		ybounds.x = std::min(ybounds.x, y - r);
		ybounds.y = std::max(ybounds.y, y + r);
		any = true;
	};

	auto addReceiver = [&](const float3& p, float r) {
		if (!playerCam->InView(p, r))
			return;
		if (minRecvPixels > 0.0f) {
			const float pixel = std::max(playerCam->ProjectedDistance(p), 0.0f) * camLpp;
			if (2.0f * r < minRecvPixels * pixel)
				return;
		}
		if (minRecvShare > 0.0f) {
			// one that overfills the view counts as filling it
			const float pixel = std::max(playerCam->ProjectedDistance(p) * camLpp, 1e-4f);
			const float pixels = std::min(2.0f * r / pixel, float(globalRendering->viewSizeY));
			fitReceivers.push_back({p, r, pixels});
			mostPixels = std::max(mostPixels, pixels);
			return;
		}
		addBounds(p, r);
	};

	if (const auto* snap = SimRenderBridge::RenderSnapshotPtr()) {
		for (const auto& u : snap->units) {
			if (u.isInVoid || SimRenderBridge::GetRenderUnitNoDraw(u.id, u.noDraw))
				continue;
			addZ(u.drawMidPos, u.drawRadius);
			if (!u.isIcon && (fullView || u.inLosMask.Contains(myAllyTeam)))
				addReceiver(u.drawMidPos, u.drawRadius);
		}
		for (const auto& f : snap->features) {
			if (f.isInVoid || f.drawAlpha <= 0.0f || SimRenderBridge::GetRenderFeatureNoDraw(f.id, f.noDraw))
				continue;
			addZ(f.drawMidPos, f.drawRadius);
			if (fullView || f.inLosMask.Contains(myAllyTeam))
				addReceiver(f.drawMidPos, f.drawRadius);
		}
	} else {
		for (const CUnit* u : unitHandler.GetActiveUnits()) {
			if (u->noDraw || u->IsInVoid())
				continue;
			const float r = u->GetDrawRadius();
			addZ(u->drawMidPos, r);
			if (u->GetIsIcon())
				continue;
			if (!fullView && !(u->losStatus[myAllyTeam] & LOS_INLOS))
				continue;
			addReceiver(u->drawMidPos, r);
		}
		for (const int id : featureHandler.GetActiveFeatureIDs()) {
			const CFeature* f = featureHandler.GetFeature(id);
			if (f == nullptr || f->noDraw || f->IsInVoid() || f->drawAlpha <= 0.0f)
				continue;
			const float r = f->GetDrawRadius();
			addZ(f->drawMidPos, r);
			if (!fullView && !f->IsInLosForAllyTeam(myAllyTeam))
				continue;
			addReceiver(f->drawMidPos, r);
		}
	}

	if (!fitReceivers.empty()) {
		// A receiver counts from the cutoff on, and once the map holds it until it falls a fifth
		// below: one that hovers at the cutoff does not resize the map back and forth.
		constexpr float LEAVE_SHARE = 0.8f;
		const float cutoff = std::min(minRecvShare * mostPixels, configHandler->GetFloat("ShadowReceiverKeepHeight") * globalRendering->viewSizeY);
		const auto addFrom = [&](float pixels) {
			xbounds = ybounds = {std::numeric_limits<float>::max(), -std::numeric_limits<float>::max()};
			for (const FitReceiver& receiver: fitReceivers) {
				if (receiver.pixels >= pixels)
					addBounds(receiver.pos, receiver.radius);
			}
		};
		addFrom(LEAVE_SHARE * cutoff);
		if (std::max(xbounds.y - xbounds.x, ybounds.y - ybounds.x) * (1.0f + 4.0f / std::max(float(shadowMapSize), 1.0f)) > stableProjDiameter)
			addFrom(cutoff);
	}

	if (!any)
		return GetStableProjectedFrustumDiameter(playerCam, lightViewMat, centerPos);

	const float texels = std::max(float(shadowMapSize), 1.0f);
	const float maxDiameter = readMap->GetBoundingRadius() * 2.0f;
	const float needDiameter = std::clamp(
		std::max(xbounds.y - xbounds.x, ybounds.y - ybounds.x) * (1.0f + 4.0f / texels),
		MIN_DIAMETER,
		maxDiameter
	);

	const float stepped = std::exp2(std::ceil(std::log2(needDiameter) * STEPS_PER_OCTAVE) / STEPS_PER_OCTAVE);
	const float shrinkBelow = stableProjDiameter * std::exp2(-SHRINK_STEPS / STEPS_PER_OCTAVE);

	if (stableProjDiameter <= 0.0f || needDiameter > stableProjDiameter || needDiameter < shrinkBelow)
		stableProjDiameter = stepped;

	const float texelSize = stableProjDiameter / texels;
	const float cx = std::round((xbounds.x + xbounds.y) * 0.5f / texelSize) * texelSize;
	const float cy = std::round((ybounds.x + ybounds.y) * 0.5f / texelSize) * texelSize;
	// Union the active unit/feature light-space Z envelope with the full map-centered
	// +/-mapBoundingRadius slab so neither elevated receivers near map corners nor
	// lightward projectiles/custom-callin casters clip.
	const float3 mapCenter(mapDims.mapx * SQUARE_SIZE * 0.5f, (readMap->GetDrawMinHeight() + readMap->GetDrawMaxHeight()) * 0.5f, mapDims.mapy * SQUARE_SIZE * 0.5f);
	const float mapZ = mapCenter.dot(zDir);
	const float mapRadius = readMap->GetBoundingRadius();
	zbounds.x = std::min(zbounds.x, mapZ - mapRadius);
	zbounds.y = std::max(zbounds.y, mapZ + mapRadius);
	const float cz = std::round((zbounds.x + zbounds.y) * 0.5f);
	depthSpan = std::max(maxDiameter, (zbounds.y - zbounds.x) + 64.0f);

	centerPos = xDir * cx + yDir * cy + zDir * cz;

	return stableProjDiameter;
}

float3 CShadowHandler::CalcShadowProjectionPos(CCamera* playerCam, float3* frustumPoints)
{
	static constexpr float T1 = 100.0f;
	static constexpr float T2 = 200.0f;

	float3 projPos;
	for (int i = 0; i < 8; ++i)
		frustumPoints[i] = playerCam->GetFrustumVert(i);

	const std::initializer_list<float4> clipPlanes = {
		float4{-UpVector,  (readMap->GetDrawMaxHeight() + T1) },
		float4{ UpVector, -(readMap->GetDrawMinHeight() - T1) },
	};

	for (int i = 0; i < 4; ++i) {
		//near quadrilateral
		ClipRayByPlanes(frustumPoints[4 + i], frustumPoints[i], clipPlanes);
		//far quadrilateral
		ClipRayByPlanes(frustumPoints[i], frustumPoints[4 + i], clipPlanes);

		//hard clamp xz
		frustumPoints[    i].x = std::clamp(frustumPoints[    i].x, -T2, mapDims.mapx * SQUARE_SIZE + T2);
		frustumPoints[    i].z = std::clamp(frustumPoints[    i].z, -T2, mapDims.mapy * SQUARE_SIZE + T2);
		frustumPoints[4 + i].x = std::clamp(frustumPoints[4 + i].x, -T2, mapDims.mapx * SQUARE_SIZE + T2);
		frustumPoints[4 + i].z = std::clamp(frustumPoints[4 + i].z, -T2, mapDims.mapy * SQUARE_SIZE + T2);

		projPos += frustumPoints[i] + frustumPoints[4 + i];
	}

	projPos *= 0.125f;

	return projPos;
}
