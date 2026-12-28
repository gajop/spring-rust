/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "System/SimRenderBridge.h"

#include "ModernInfoTexture.h"
#include "Game/GlobalUnsynced.h"
#include "Rendering/Shaders/Shader.h"
#include "Rendering/GlobalRendering.h"
#include "Sim/Misc/LosHandler.h"


CModernInfoTexture::CModernInfoTexture(const std::string& _name)
	: CInfoTexture(_name, {}, int2(0, 0))
{}

bool CModernInfoTexture::CreateFBO(const char* fboName)
{
	if (!FBO::IsSupported())
		return false;

	fbo.Bind();
	fbo.AttachTexture(texture.GetId());
	bool status = fbo.CheckStatus(fboName);
	FBO::Unbind();

	return status;
}

void CModernInfoTexture::RunFullScreenPass()
{
	fbo.Bind();
	glViewport(0, 0, texSize.x, texSize.y);
	shader->Enable();
	vao.Bind();
	glDrawArrays(GL_TRIANGLES, 0, 3); // full screen triangle
	vao.Unbind();
	shader->Disable();
	FBO::Unbind();
	globalRendering->LoadViewport();
}

const uint16_t* CModernInfoTexture::SightCounts(const ILosType& live, const SimRenderBridge::LosMapSnap* snap)
{
	static std::vector<uint8_t> liveHidden;
	static std::vector<uint16_t> seen;
	const int ally = gu->myAllyTeam;
	if (snap == nullptr)
		live.Hidden(ally, liveHidden);
	const uint16_t* counts = snap != nullptr ? snap->allyMaps[ally].data() : live.losMaps[ally].GetLosMap().data();
	const auto& hidden = snap != nullptr ? snap->hidden[ally] : liveHidden;
	if (hidden.empty())
		return counts;

	const int step = snap != nullptr ? snap->hiddenStep : live.HiddenStep();
	const int2 size = live.size;
	const int across = ((size.x - 1) >> step) + 1;
	seen.assign(counts, counts + size_t(size.x) * size.y);
	for (int z = 0, index = 0; z < size.y; ++z) {
		const uint8_t* row = &hidden[size_t(z >> step) * across];
		for (int x = 0; x < size.x; ++x, ++index) {
			if (row[x >> step] != 0)
				seen[index] = 0;
		}
	}
	return seen.data();
}
