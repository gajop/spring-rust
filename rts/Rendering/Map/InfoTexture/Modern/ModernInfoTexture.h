/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <ranges>
#include "Rendering/Map/InfoTexture/InfoTexture.h"
#include "Rendering/GL/PBO.h"
#include "Rendering/GL/FBO.h"
#include "Rendering/GL/VAO.h"

class ILosType;
namespace SimRenderBridge { struct LosMapSnap; }

namespace Shader {
	struct IProgramObject;
}

class CModernInfoTexture : public CInfoTexture
{
public:
	CModernInfoTexture(const std::string& name);
	CModernInfoTexture(const CModernInfoTexture&) = delete; // no-copy

public:
	virtual void Update() = 0;
	virtual bool IsUpdateNeeded() = 0;
protected:
	bool CreateFBO(const char* fboName);
	void RunFullScreenPass();
	/// The counts of a sensor's map for the local ally team, 0 where solid cover hides what is there.
	static const uint16_t* SightCounts(const ILosType& live, const SimRenderBridge::LosMapSnap* snap);
protected:
	FBO fbo;
	VAO vao;
	Shader::IProgramObject* shader = nullptr;
protected:
	static constexpr const char* vertexCode = "GLSL/FullscreenTriangleVS.glsl";
};