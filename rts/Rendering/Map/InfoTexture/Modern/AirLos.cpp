/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/SimRenderBridge.h"

#include "AirLos.h"
#include "Map/ReadMap.h"
#include "Game/GlobalUnsynced.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/Shaders/ShaderHandler.h"
#include "Rendering/Shaders/Shader.h"
#include "Rendering/GL/SubState.h"
#include "Sim/Misc/LosHandler.h"
#include "System/Exceptions.h"
#include "System/Log/ILog.h"

#include "System/Misc/TracyDefs.h"


CAirLosTexture::CAirLosTexture()
: CModernInfoTexture("airlos")
{
	texSize = losHandler->airLos.size;
	const std::string fragmentCode = R"(
		#version 130

		uniform sampler2D tex0;

		in vec2 uv;
		out float fragData;

		void main() {
			float f = texture(tex0, uv).r;

			fragData = float(f > 0.0);
		}
	)";

	shader = shaderHandler->CreateProgramObject("[CAirLosTexture]", "CAirLosTexture");
	shader->AttachShaderObject(shaderHandler->CreateShaderObject(vertexCode,   "", GL_VERTEX_SHADER));
	shader->AttachShaderObject(shaderHandler->CreateShaderObject(fragmentCode, "", GL_FRAGMENT_SHADER));
	shader->Link();
	if (!shader->IsValid()) {
		const char* fmt = "%s-shader compilation error: %s";
		LOG_L(L_ERROR, fmt, shader->GetName().c_str(), shader->GetLog().c_str());
	} else {
		shader->Enable();
		shader->SetUniform("tex0", 0);
		shader->Disable();
		shader->Validate();
		if (!shader->IsValid()) {
			const char* fmt = "%s-shader validation error: %s";
			LOG_L(L_ERROR, fmt, shader->GetName().c_str(), shader->GetLog().c_str());
		}
	}
	if (!shader->IsValid()) {
		throw opengl_error("");
	}

	// The textures are as large as the LOS grids. On a null map, which can be far larger than
	// any SMF map, they are created when something first binds this view, and updated only
	// while something does (see CInfoTexture::RecentlyUsed).
	createdOnUse = readMap->IsNullMap();

	if (!createdOnUse && !CreateTextures())
		throw opengl_error("");
}


CAirLosTexture::~CAirLosTexture()
{
	RECOIL_DETAILED_TRACY_ZONE;
	shaderHandler->ReleaseProgramObject("[CAirLosTexture]", "CAirLosTexture");
}


bool CAirLosTexture::CreateTextures()
{
	GL::TextureCreationParams tcp{
		.reqNumLevels = -1,
		.linearMipMapFilter = false,
		.linearTextureFilter = true,
		.wrapMirror = false
	};

	texture = GL::Texture2D(texSize, GL_R8, tcp, false);

	CreateFBO("CAirLosTexture");

	{
		GL::TextureCreationParams tcp{
			.reqNumLevels = 1,
			.wrapMirror = false,
			.minFilter = GL_NEAREST,
			.magFilter = GL_NEAREST
		};

		uploadTex = GL::Texture2D(texSize, GL_R16, tcp, false);
	}

	if (!fbo.IsValid() || !uploadTex.IsValid()) {
		LOG_L(L_ERROR, "[CAirLosTexture::%s] could not create its textures", __func__);
		return false;
	}

	return true;
}

GLuint CAirLosTexture::GetTexture()
{
	if (!texture.IsValid())
		CreateTextures();

	return CInfoTexture::GetTexture();
}

void CAirLosTexture::Update()
{
	RECOIL_DETAILED_TRACY_ZONE;
	// not created yet: nothing has bound this view
	if (!texture.IsValid())
		return;

	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	if (snapshot != nullptr ? snapshot->globalLos.Contains(gu->myAllyTeam) : losHandler->GetGlobalLOS(gu->myAllyTeam)) {
		fbo.Bind();
		glViewport(0, 0, texSize.x, texSize.y);
		glClearColor(1.0f, 1.0f, 1.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);
		globalRendering->LoadViewport();
		FBO::Unbind();

		auto binding = texture.ScopedBind();
		texture.ProduceMipmaps();
		return;
	}

	const auto* myAirLos = snapshot != nullptr ? snapshot->airLosMap.allyMaps[gu->myAllyTeam].data()
		: losHandler->airLos.losMaps[gu->myAllyTeam].GetLosMap().data();
	// Keep the sensor counts on unit 0 until the fullscreen shader has read them.
	// Restoring the previous binding after uploading would sample an unrelated texture.
	auto binding = uploadTex.ScopedBind();
	uploadTex.UploadImage(myAirLos);

	// do post-processing on the gpu (los-checking & scaling)
	using namespace GL::State;
	auto state = GL::SubState(
		Blending(GL_FALSE)
	);
	RunFullScreenPass();

	// generate mipmaps
	texture.ScopedBind(binding);
	texture.ProduceMipmaps();
}
