/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */


#include "ProjectileDrawer.h"

#include "ProjectileDrawSnapshot.h"

#include <tuple>
#include <bit>
#include <exception>
#include <mutex>
#include <unordered_map>

#include "Game/Camera.h"
#include "Game/WorldDrawBounds.h"
#include "Game/CameraHandler.h"
#include "Game/GlobalUnsynced.h"
#include "Game/LoadScreen.h"
#include "Lua/LuaParser.h"
#include "Rendering/DrawClockTrace.h"
#include "Rendering/GroundFlash.h"
#include "Rendering/GlobalRendering.h"
#include "Rendering/RenderProfile.h"
#include "Rendering/ShadowHandler.h"
#include "Rendering/Units/UnitDrawer.h"
#include "Rendering/Env/ISky.h"
#include "Rendering/GL/FBO.h"
#include "Rendering/GL/SubState.h"
#include "Rendering/GL/RenderBuffers.h"
#include "Rendering/Models/3DModel.hpp"
#include "Rendering/Models/3DModelPiece.hpp"
#include "Rendering/Models/IModelParser.h"
#include "Rendering/Models/ModelPieceBatch.h"
#include "Rendering/Shaders/Shader.h"
#include "Rendering/Textures/ColorMap.h"
#include "Rendering/Textures/TextureAtlas.h"
#include "Rendering/Common/ModelDrawerHelpers.h"
#include "Sim/Misc/GlobalSynced.h"
#include "Sim/Misc/LosHandler.h"
#include "Sim/Misc/TeamHandler.h"
#include "Sim/Projectiles/ExplosionGenerator.h"
#include "Sim/Projectiles/ProjectileHandler.h"
#include "Sim/Projectiles/PieceProjectile.h"
#include "Rendering/Env/Particles/Classes/TracerProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectile.h"
#include "Sim/Projectiles/WeaponProjectiles/WeaponProjectileTypes.h"
#include "Sim/Weapons/WeaponDefHandler.h"
#include "Sim/Weapons/WeaponDef.h"
#include "System/Config/ConfigHandler.h"
#include "System/EventHandler.h"
#include "System/FileSystem/FileHandler.h"
#include "System/SimRenderBridge.h"
#include "System/RadixSort.h"
#include "System/Exceptions.h"
#include "System/Log/ILog.h"
#include "System/SafeUtil.h"
#include "System/StringUtil.h"
#include "System/ScopedResource.h"
#include "System/Threading/ThreadPool.h"

#include "System/Misc/TracyDefs.h"

#ifdef RECOIL_SNAPSHOT_CENSUS
#include <chrono>
#include <cstdlib>

namespace {
// Census builds (SPRING_SNAPSHOT_CENSUS=1): wall time of each projectile draw stage on the
// thread that runs it, one line per call, keyed by draw frame for the benchmark windows.
class ProjectileDrawCensus {
public:
	explicit ProjectileDrawCensus(const char* stage): stage(stage), begin(Enabled() ? Clock::now() : Clock::time_point{}) {}
	~ProjectileDrawCensus()
	{
		if (!Enabled())
			return;
		const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - begin).count();
		LOG("[projdraw-census] stage=%s draw=%u ns=%lld", stage, globalRendering->drawFrame, static_cast<long long>(ns));
	}
private:
	using Clock = std::chrono::steady_clock;
	static bool Enabled()
	{
		static const bool enabled = std::getenv("SPRING_SNAPSHOT_CENSUS") != nullptr;
		return enabled;
	}
	const char* stage;
	Clock::time_point begin;
};
}
#define PROJECTILE_DRAW_CENSUS(stage) const ProjectileDrawCensus projectileDrawCensus(stage)
#else
#define PROJECTILE_DRAW_CENSUS(stage)
#endif

CONFIG(int, SoftParticles).defaultValue(1).safemodeValue(0).description("Soften up CEG particles on clipping edges");
CONFIG(float, ProjectileReflectionMinRadius).defaultValue(0.0f).minimumValue(0.0f).description("Alpha particles with a draw radius (in elmos) smaller than this are skipped in water reflection passes; 0 draws all of them. Small particles are barely visible in reflections, so culling them there is cheap visually and saves a large part of the reflection pass on effect-heavy frames.");
CONFIG(float, ProjectileModelMinPixels).defaultValue(0.0f).minimumValue(0.0f).description("Projectiles drawn as 3D models (missiles, thrown pieces) whose model radius covers fewer pixels on screen than this are not drawn as models in any pass, nor into the shadow map; 0 draws all of them. Projectiles a script draws (DrawProjectile) are left to it. A model a pixel or two across costs a draw's vertex work and reads as nothing; a game whose shots carry other visuals (trails, sprites, tracers) can let those stand in at that size. Read every frame.");
CONFIG(float, ProjectileModelLodPixels).defaultValue(0.0f).minimumValue(0.0f).description("Projectiles drawn as 3D models whose effective cross-section radius (min(model->radius, 0.5 * medianBoundingBoxExtent)) covers fewer pixels on screen than this use a sibling <name>_lod.<ext> model when present and sharing the same model type and textures; 0 disables projectile model LOD. Read every frame.");
CONFIG(bool, ProjectileDrawThreadedFill).defaultValue(true).safemodeValue(false).description("Generate alpha-particle geometry on the ThreadPool workers instead of the render thread. Draw order is preserved; the few particle types whose Draw is not thread-safe stay on the render thread.");
CONFIG(bool, ProjectileDrawReuseWaterPasses).defaultValue(true).safemodeValue(false).description("When water is visible, reuse the below-water pass' alpha particle geometry for the above-water pass instead of regenerating and re-uploading it. The two passes contain identical geometry by construction; disable to force a full refill per pass.");

// sort keys are snapshotted into SortableParticle at fill time, so sorting
// works on a contiguous array instead of dereferencing two CProjectile
// pointers (= two likely cache misses) per comparison
using SortableParticle = CProjectileDrawer::SortableParticle;

// maps a float to an unsigned int with the same ordering (for non-NaN),
// inverted so that LARGER distances get SMALLER keys (back-to-front when
// sorting ascending)
static inline uint32_t DistanceSortKey(float dist) noexcept
{
	uint32_t u = std::bit_cast<uint32_t>(dist);
	u ^= static_cast<uint32_t>(static_cast<int32_t>(u) >> 31) | 0x80000000u;
	return ~u;
}

// ascending == draw order: drawOrder asc (high 32 bits), distance desc
static inline uint64_t ParticleSortKey(int drawOrder, float sortDist, bool useDrawOrder) noexcept
{
	const uint64_t orderKey = useDrawOrder ? (static_cast<uint32_t>(drawOrder) ^ 0x80000000u) : 0u;
	return (orderKey << 32) | DistanceSortKey(sortDist);
}

static inline uint64_t ParticleSortKey(const CProjectile* p, uint32_t camType, bool useDrawOrder) noexcept
{
	return ParticleSortKey(p->drawOrder, p->GetSortDist(camType), useDrawOrder);
}

// The actual ordering is done by RadixSortByKey (System/RadixSort.h) on the
// packed key: linear, input-independent cost, and stable, so equal-key
// particles (exactly coincident ones) keep their fill order, which is frame
// coherent. The previous comparison sort tiebroke them by pointer address.

// with fewer particles per chunk the for_mt dispatch overhead exceeds the
// quad-generation work being distributed
static constexpr size_t MT_FILL_MIN_CHUNK_SIZE = 96;

// Draws a particle list, generating quads on the ThreadPool workers: the list
// is split into contiguous chunks, each chunk fills its own scratch buffer, and
// the scratch buffers are merged into the primary buffer in chunk order, so the
// emitted geometry is byte-identical to a serial fill. Particles that are not
// MT-safe (immediate GL calls, Lua callins) split the list into segments and
// are drawn serially by drawParticle, in their exact position.
template<typename GetParticle, typename IsMtSafe, typename DrawSafe, typename DrawParticle>
static void FillParticleGeometry(std::vector<TypedRenderBuffer<VA_TYPE_PROJ>>& scratchBufs,
	TypedRenderBuffer<VA_TYPE_PROJ>& rb, size_t count, bool threaded, GetParticle&& getParticle,
	IsMtSafe&& isMtSafe, DrawSafe&& drawSafe, DrawParticle&& drawParticle)
{
	const auto fillTarget = spring::ScopedNullResource(
		[&] { CExpGenSpawnable::SetGeomFillTarget(&rb); },
		[] { CExpGenSpawnable::SetGeomFillTarget(nullptr); });

	size_t segStart = 0;
	for (size_t i = 0; i <= count; ++i) {
		const bool boundary = (i < count);
		if (boundary && isMtSafe(getParticle(i)))
			continue;

		// [segStart, i) is a contiguous run of MT-safe particles.
		// Per-particle draw cost varies wildly (a smoke trail emits dozens of
		// quads, a small flash one), so oversubscribe chunks 4x relative to
		// the worker count; the pool load-balances them and no single heavy
		// chunk gates the whole dispatch.
		const size_t segLen = i - segStart;
		const size_t numChunks = threaded ? std::min<size_t>(ThreadPool::GetNumThreads() * 4, segLen / MT_FILL_MIN_CHUNK_SIZE) : 1;

		if (numChunks < 2) {
			for (size_t j = segStart; j < i; ++j)
				drawParticle(getParticle(j));
		} else {
			// main thread only: buffer (de)registration is not thread-safe
			if (scratchBufs.size() < numChunks)
				scratchBufs.resize(numChunks);

			const size_t chunkSize = (segLen + numChunks - 1) / numChunks;
			const size_t segEnd = i;

			for_mt(0, static_cast<int>(numChunks), [&scratchBufs, &getParticle, &drawSafe, segStart, segEnd, chunkSize](int ci) {
				ZoneScopedN("ProjectileDrawer::DrawAlpha(MTChunk)");
				auto& scratch = scratchBufs[ci];
				scratch.Clear();

				CExpGenSpawnable::SetGeomFillTarget(&scratch);
				const size_t jb = segStart + ci * chunkSize;
				const size_t je = std::min(jb + chunkSize, segEnd);
				for (size_t j = jb; j < je; ++j)
					drawSafe(getParticle(j));
				CExpGenSpawnable::SetGeomFillTarget(nullptr);
			});
			// Only the caller's subsequent sequential draws need a fill target.
			CExpGenSpawnable::SetGeomFillTarget(&rb);

			{
				// merge in chunk order to preserve the back-to-front particle order
				ZoneScopedN("ProjectileDrawer::DrawAlpha(MTMerge)");
				for (size_t ci = 0; ci < numChunks; ++ci) {
					auto& scratch = scratchBufs[ci];
					const auto& verts = scratch.GetElems();
					const auto& indcs = scratch.GetIndcs();

					if (verts.empty())
						continue;

					const auto vertBias = static_cast<int32_t>(rb.GetBaseVertex());
					rb.AddVertices(verts.begin(), verts.end());
					rb.AddIndices(indcs.begin(), indcs.end(), vertBias);
				}
			}
		}

		// the boundary particle itself is not MT-safe; draw it serially in its
		// exact sorted position
		if (boundary)
			drawParticle(getParticle(i));

		segStart = i + 1;
	}
}

CProjectileDrawer* projectileDrawer = nullptr;

// can not be a CProjectileDrawer; destruction in global
// scope might happen after ~EventHandler (referenced by
// ~EventClient)
alignas(CProjectileDrawer) static std::byte projectileDrawerMem[sizeof(CProjectileDrawer)];


void CProjectileDrawer::InitStatic() {
	RECOIL_DETAILED_TRACY_ZONE;
	if (projectileDrawer == nullptr)
		projectileDrawer = new (projectileDrawerMem) CProjectileDrawer();

	projectileDrawer->Init();
}
void CProjectileDrawer::KillStatic(bool reload) {
	RECOIL_DETAILED_TRACY_ZONE;
	if (projectileDrawer == nullptr)
		return;

	projectileDrawer->Kill();

	if (reload)
		return;

	// minimapLinesRB and minimapPointsRB are now instance members,
	// destroyed by spring::SafeDestruct() below before OpenGL context is destroyed
	spring::SafeDestruct(projectileDrawer);
	memset(projectileDrawerMem, 0, sizeof(projectileDrawerMem));
}

TypedRenderBuffer<VA_TYPE_C>& CProjectileDrawer::GetMiniMapLinesRB() { return projectileDrawer->minimapLinesRB; }
TypedRenderBuffer<VA_TYPE_C>& CProjectileDrawer::GetMiniMapPointsRB() { return projectileDrawer->minimapPointsRB; }

void CProjectileDrawer::Init() {
	RECOIL_DETAILED_TRACY_ZONE;
	eventHandler.AddClient(this);

	loadscreen->SetLoadMessage("Creating Projectile Textures");

	textureAtlas  = new CTextureAtlas(CTextureAtlas::ATLAS_ALLOC_MP_LEGACY, 0, 0, "ExplosFXAtlas", true);
	groundFXAtlas = new CTextureAtlas(CTextureAtlas::ATLAS_ALLOC_MP_LEGACY, 0, 0, "GroundFXAtlas", true);

	LuaParser resourcesParser("gamedata/resources.lua", SPRING_VFS_MOD_BASE, SPRING_VFS_ZIP);
	LuaParser mapResParser("gamedata/resources_map.lua", SPRING_VFS_MAP_BASE, SPRING_VFS_ZIP);

	resourcesParser.Execute();

	const LuaTable& resTable = resourcesParser.GetRoot();
	const LuaTable& resGraphicsTable = resTable.SubTable("graphics");
	const LuaTable& resProjTexturesTable = resGraphicsTable.SubTable("projectileTextures");
	const LuaTable& resSmokeTexturesTable = resGraphicsTable.SubTable("smoke");
	const LuaTable& resGroundFXTexturesTable = resGraphicsTable.SubTable("groundfx");

	// used to block resources_map.* from overriding any of
	// resources.lua:{projectile, smoke, groundfx}textures,
	// as well as various defaults (repulsegfxtexture, etc)
	spring::unordered_set<std::string> blockedTexNames;

	ParseAtlasTextures(true, resProjTexturesTable, blockedTexNames, textureAtlas);
	ParseAtlasTextures(true, resGroundFXTexturesTable, blockedTexNames, groundFXAtlas);

	textureAtlas->SetMaxTexLevel(4);
	groundFXAtlas->SetMaxTexLevel(4);

	int smokeTexCount = -1;

	{
		// get the smoke textures, hold the count in 'smokeTexCount'
		if (resSmokeTexturesTable.IsValid()) {
			for (smokeTexCount = 0; true; smokeTexCount++) {
				const std::string& tex = resSmokeTexturesTable.GetString(smokeTexCount + 1, "");
				if (tex.empty())
					break;

				const std::string texName = "bitmaps/" + tex;
				const std::string smokeName = "ismoke" + IntToString(smokeTexCount, "%02i");

				textureAtlas->AddTexFromFile(smokeName, texName);
				blockedTexNames.insert(StringToLower(smokeName));
			}
		} else {
			// setup the defaults
			for (smokeTexCount = 0; smokeTexCount < 12; smokeTexCount++) {
				const std::string smokeNum = IntToString(smokeTexCount, "%02i");
				const std::string smokeName = "ismoke" + smokeNum;
				const std::string texName = "bitmaps/smoke/smoke" + smokeNum + ".tga";

				textureAtlas->AddTexFromFile(smokeName, texName);
				blockedTexNames.insert(StringToLower(smokeName));
			}
		}

		if (smokeTexCount <= 0) {
			// this needs to be an exception, other code
			// assumes at least one smoke-texture exists
			throw content_error("missing smoke textures");
		}
	}

	{
		// shield-texture memory
		std::array<char, 4 * perlinTexSize * perlinTexSize> perlinTexMem;
		perlinTexMem.fill(70);
		textureAtlas->AddTexFromMem("perlintex", perlinTexSize, perlinTexSize, CTextureAtlas::RGBA32, &perlinTexMem[0]);
		blockedTexNames.insert("perlintex");
	}

	blockedTexNames.insert("flare");
	blockedTexNames.insert("explo");
	blockedTexNames.insert("explofade");
	blockedTexNames.insert("heatcloud");
	blockedTexNames.insert("laserend");
	blockedTexNames.insert("laserfalloff");
	blockedTexNames.insert("randdots");
	blockedTexNames.insert("smoketrail");
	blockedTexNames.insert("wake");
	blockedTexNames.insert("flame");

	blockedTexNames.insert("sbtrailtexture");
	blockedTexNames.insert("missiletrailtexture");
	blockedTexNames.insert("muzzleflametexture");
	blockedTexNames.insert("repulsetexture");
	blockedTexNames.insert("dguntexture");
	blockedTexNames.insert("flareprojectiletexture");
	blockedTexNames.insert("sbflaretexture");
	blockedTexNames.insert("missileflaretexture");
	blockedTexNames.insert("beamlaserflaretexture");
	blockedTexNames.insert("bubbletexture");
	blockedTexNames.insert("geosquaretexture");
	blockedTexNames.insert("gfxtexture");
	blockedTexNames.insert("projectiletexture");
	blockedTexNames.insert("repulsegfxtexture");
	blockedTexNames.insert("sphereparttexture");
	blockedTexNames.insert("torpedotexture");
	blockedTexNames.insert("wrecktexture");
	blockedTexNames.insert("plasmatexture");

	if (mapResParser.Execute()) {
		// allow map-specified atlas textures (for gaia-projectiles and ground-flashes)
		const LuaTable& mapResTable = mapResParser.GetRoot();
		const LuaTable& mapResGraphicsTable = mapResTable.SubTable("graphics");
		const LuaTable& mapResProjTexturesTable = mapResGraphicsTable.SubTable("projectileTextures");
		const LuaTable& mapResGroundFXTexturesTable = mapResGraphicsTable.SubTable("groundfx");

		ParseAtlasTextures(false, mapResProjTexturesTable, blockedTexNames, textureAtlas);
		ParseAtlasTextures(false, mapResGroundFXTexturesTable, blockedTexNames, groundFXAtlas);
	}

	if (!textureAtlas->Finalize()) {
#ifndef HEADLESS
		LOG_L(L_ERROR, "Could not finalize projectile-texture atlas. Use fewer/smaller textures.");
#endif
	}


	flaretex        = &textureAtlas->GetTexture("flare");
	explotex        = &textureAtlas->GetTexture("explo");
	explofadetex    = &textureAtlas->GetTexture("explofade");
	heatcloudtex    = &textureAtlas->GetTexture("heatcloud");
	laserendtex     = &textureAtlas->GetTexture("laserend");
	laserfallofftex = &textureAtlas->GetTexture("laserfalloff");
	randdotstex     = &textureAtlas->GetTexture("randdots");
	smoketrailtex   = &textureAtlas->GetTexture("smoketrail");
	waketex         = &textureAtlas->GetTexture("wake");
	perlintex       = &textureAtlas->GetTexture("perlintex");
	flametex        = &textureAtlas->GetTexture("flame");

	smokeTextures.reserve(smokeTexCount);

	for (int i = 0; i < smokeTexCount; i++) {
		smokeTextures.push_back(&textureAtlas->GetTexture("ismoke" + IntToString(i, "%02i")));
	}

	sbtrailtex         = &textureAtlas->GetTextureWithBackup("sbtrailtexture",         "smoketrail"    );
	missiletrailtex    = &textureAtlas->GetTextureWithBackup("missiletrailtexture",    "smoketrail"    );
	muzzleflametex     = &textureAtlas->GetTextureWithBackup("muzzleflametexture",     "explo"         );
	repulsetex         = &textureAtlas->GetTextureWithBackup("repulsetexture",         "explo"         );
	dguntex            = &textureAtlas->GetTextureWithBackup("dguntexture",            "flare"         );
	flareprojectiletex = &textureAtlas->GetTextureWithBackup("flareprojectiletexture", "flare"         );
	sbflaretex         = &textureAtlas->GetTextureWithBackup("sbflaretexture",         "flare"         );
	missileflaretex    = &textureAtlas->GetTextureWithBackup("missileflaretexture",    "flare"         );
	beamlaserflaretex  = &textureAtlas->GetTextureWithBackup("beamlaserflaretexture",  "flare"         );
	bubbletex          = &textureAtlas->GetTextureWithBackup("bubbletexture",          "circularthingy");
	geosquaretex       = &textureAtlas->GetTextureWithBackup("geosquaretexture",       "circularthingy");
	gfxtex             = &textureAtlas->GetTextureWithBackup("gfxtexture",             "circularthingy");
	projectiletex      = &textureAtlas->GetTextureWithBackup("projectiletexture",      "circularthingy");
	repulsegfxtex      = &textureAtlas->GetTextureWithBackup("repulsegfxtexture",      "circularthingy");
	sphereparttex      = &textureAtlas->GetTextureWithBackup("sphereparttexture",      "circularthingy");
	torpedotex         = &textureAtlas->GetTextureWithBackup("torpedotexture",         "circularthingy");
	wrecktex           = &textureAtlas->GetTextureWithBackup("wrecktexture",           "circularthingy");
	plasmatex          = &textureAtlas->GetTextureWithBackup("plasmatexture",          "circularthingy");


	// Games may provide no ground effects at all. Give the empty atlas a
	// transparent backing texture instead of treating zero entries as an
	// allocation failure. Populated atlases keep their real failure checks.
	if (groundFXAtlas->GetTextures().empty())
		groundFXAtlas->AddTex("__empty_groundfx", 4, 4);
	if (!groundFXAtlas->Finalize()) {
#ifndef HEADLESS
		LOG_L(L_ERROR, "Could not finalize groundFX texture atlas. Use fewer/smaller textures.");
#endif
	}

	groundflashtex = &groundFXAtlas->GetTexture("groundflash");
	groundringtex = &groundFXAtlas->GetTexture("groundring");
	seismictex = &groundFXAtlas->GetTexture("seismic");


	for (int a = 0; a < 4; ++a) {
		perlinBlend[a] = 0.0f;
	}

	{
		glGenTextures(8, perlinBlendTex);
		for (int a = 0; a < 8; ++a) {
			glBindTexture(GL_TEXTURE_2D, perlinBlendTex[a]);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, perlinBlendTexSize, perlinBlendTexSize, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
		}
	}


	// ProjectileDrawer is no-op constructed, has to be initialized manually
	perlinFB.Init(false);

	if (perlinFB.IsValid()) {
		// we never refresh the full texture (just the perlin part), so reload it on AT
		perlinFB.reloadOnAltTab = true;

		perlinFB.Bind();
		perlinFB.AttachTexture(textureAtlas->GetTexID());
		drawPerlinTex = perlinFB.CheckStatus("PROJECTILE-DRAWER-PERLIN");
		perlinFB.Unbind();
	}


	renderProjectiles.reserve(projectileHandler.maxParticles + projectileHandler.maxNanoParticles);
	for (auto& mr : modelRenderers) { mr.Clear(); }

	LoadWeaponTextures();

	fxShadowShader = shaderHandler->CreateProgramObject("[ProjectileDrawer::VFS]", "FX Shader shadow");
	fxShadowShader->AttachShaderObject(shaderHandler->CreateShaderObject("GLSL/ProjFXVertShadowProg.glsl", "", GL_VERTEX_SHADER));
	fxShadowShader->AttachShaderObject(shaderHandler->CreateShaderObject("GLSL/ProjFXFragShadowProg.glsl", "", GL_FRAGMENT_SHADER));
	fxShadowShader->SetFlag("USE_TEXTURE_ARRAY", false);

	using VAT = std::decay_t<decltype(CProjectile::GetPrimaryRenderBuffer())>::VertType;
	fxShadowShader->BindAttribLocations<VAT>();

	fxShadowShader->Link();
	fxShadowShader->Enable();

	fxShadowShader->SetUniform("atlasTex", 0);
	fxShadowShader->SetUniform("alphaCtrl", 0.0f, 1.0f, 0.0f, 0.0f);
	fxShadowShader->SetUniform("shadowColorMode", shadowHandler.shadowColorMode > 0 ? 1.0f : 0.0f);

	fxShadowShader->Disable();
	fxShadowShader->Validate();


	fxShader = shaderHandler->CreateProgramObject("[ProjectileDrawer::VFS]", "FX Shader");
	fxShader->AttachShaderObject(shaderHandler->CreateShaderObject("GLSL/ProjFXVertProg.glsl", "", GL_VERTEX_SHADER));
	fxShader->AttachShaderObject(shaderHandler->CreateShaderObject("GLSL/ProjFXFragProg.glsl", "", GL_FRAGMENT_SHADER));
	fxShader->SetFlag("SMOOTH_PARTICLES", CheckSoftenExt());
	fxShader->SetFlag("DEPTH_CLIP01", globalRendering->supportClipSpaceControl);
	fxShader->SetFlag("USE_TEXTURE_ARRAY", false);

	using VAT = std::decay_t<decltype(CProjectile::GetPrimaryRenderBuffer())>::VertType;
	fxShader->BindAttribLocations<VAT>();

	fxShader->Link();
	fxShader->Enable();
	fxShader->SetUniform("atlasTex", 0);
	fxShader->SetUniform("depthTex", 15);
	fxShader->SetUniform("softenExponent", softenExponent[0], softenExponent[1]);
	fxShader->SetUniform("softenThreshold", softenThreshold[0]);

	fxShader->SetUniform("camPos", 0.0f, 0.0f, 0.0f);
	fxShader->SetUniform("fogColor", 0.0f, 0.0f, 0.0f);
	fxShader->SetUniform("fogParams", 0.0f, 0.0f);

	fxShader->Disable();

	fxShader->Validate();

#ifndef HEADLESS
	// (a headless build has no shaders: never valid, nothing drawn)
	if (!fxShader->IsValid())
		LOG_L(L_WARNING, "[ProjectileDrawer] the particle shader (FX Shader) failed to build on this driver: engine-drawn shots and particles may be missing (see the GLSL-PO log above)");
#endif

	sdbc = std::make_unique<ScopedDepthBufferCopy>(false);

	EnableSoften(configHandler->GetInt("SoftParticles"));
}

namespace {
struct ProjectileLodEntry {
	const S3DModel* model = nullptr;
	float crossRadius = 0.0f;
};
std::unordered_map<const S3DModel*, ProjectileLodEntry> g_projectileLodModels;
bool g_projectileLodLoaded = false;

void EnsureProjectileLodModels()
{
	if (g_projectileLodLoaded)
		return;
	g_projectileLodLoaded = true;
	if (weaponDefHandler == nullptr)
		return;
	for (const WeaponDef& wd: weaponDefHandler->GetWeaponDefsVec()) {
		if (wd.visuals.modelName.empty())
			continue;
		const std::string resolved = modelLoader.FindModelPath(wd.visuals.modelName);
		const size_t dot = resolved.rfind('.');
		if (dot == std::string::npos)
			continue;
		const std::string lodPath = resolved.substr(0, dot) + "_lod" + resolved.substr(dot);
		if (!CFileHandler::FileExists(lodPath, SPRING_VFS_ZIP))
			continue;
		// Resolve via modelLoader directly rather than wd.LoadModel() so we never mutate
		// WeaponDef::visuals.model from the render thread under SimRenderOverlap.
		const S3DModel* baseModel = modelLoader.LoadModel(resolved);
		if (baseModel == nullptr || g_projectileLodModels.contains(baseModel))
			continue;
		if (const S3DModel* lodModel = modelLoader.LoadModel(lodPath)) {
			if (lodModel->type == baseModel->type
				&& lodModel->texs[0] == baseModel->texs[0]
				&& lodModel->texs[1] == baseModel->texs[1]) {
				const float3 ext = baseModel->maxs - baseModel->mins;
				const float lo = std::min(ext.x, std::min(ext.y, ext.z));
				const float hi = std::max(ext.x, std::max(ext.y, ext.z));
				const float midExtent = (ext.x + ext.y + ext.z) - lo - hi;
				const float crossRadius = std::min(baseModel->radius, 0.5f * midExtent);
				g_projectileLodModels[baseModel] = {lodModel, crossRadius};
			}
		}
	}
}

const S3DModel* SelectProjectileLodModel(const S3DModel* model, const float3& drawPos)
{
	const float lodPixels = configHandler->GetFloat("ProjectileModelLodPixels");
	if (lodPixels <= 0.0f || model == nullptr)
		return model;
	EnsureProjectileLodModels();
	if (g_projectileLodModels.empty())
		return model;
	const CCamera* camPlayer = CCameraHandler::GetCamera(CCamera::CAMTYPE_PLAYER);
	if (camPlayer == nullptr)
		return model;
	const float lodMinRadiusPerDepth = lodPixels / (globalRendering->viewSizeY * 0.5f / std::max(camPlayer->GetTanHalfFov(), 1e-4f));
	if (const auto it = g_projectileLodModels.find(model); it != g_projectileLodModels.end()) {
		if (it->second.crossRadius < lodMinRadiusPerDepth * std::max(camPlayer->ProjectedDistance(drawPos), 0.0f))
			return it->second.model;
	}
	return model;
}
} // namespace

void CProjectileDrawer::Kill() {
	RECOIL_DETAILED_TRACY_ZONE;
	eventHandler.RemoveClient(this);
	autoLinkedEvents.clear();
	g_projectileLodModels.clear();
	g_projectileLodLoaded = false;

	glDeleteTextures(8, perlinBlendTex);
	spring::SafeDelete(textureAtlas);
	spring::SafeDelete(groundFXAtlas);

	smokeTextures.clear();

	renderProjectiles.clear();

	sortedParticles.clear();
	sortScratch.clear();
	unsortedParticles.clear();
	mtFillBuffers.clear();
	snapshotAlpha = {};
	snapshotShadowAlpha = {};
	snapshotReflectionAlpha = {};
	snapshotRefractionAlpha = {};

	// publication ids restart with the next game's sim thread
	recordDrawPos.clear();
	recordDrawFlag.clear();
	recordSortDist.clear();
	recordVisible.clear();
	recordVisiblePublication = 0;
	sortedRecords.clear();
	recordScratch.clear();
	unsortedRecords.clear();

	perlinFB.Kill();

	perlinTexObjects = 0;
	drawPerlinTex = false;

	drawSorted = true;

	shaderHandler->ReleaseProgramObjects("[ProjectileDrawer::VFS]");
	fxShader = nullptr;
	fxShadowShader = nullptr;
	sdbc = nullptr;

	configHandler->Set("SoftParticles", wantSoften);
}

// The fields every pass reads; the projectile's CaptureDraw adds its payload or a copy.
static void FillDrawRecord(const CProjectile& p, ProjectileDrawRecord& record)
{
	using Flag = ProjectileDrawRecord::Flag;
	record.prevPos = p.preFrameTra.t;
	record.pos = p.pos;
	record.speed = p.speed;
	record.dir = p.dir;
	record.radius = p.radius;
	record.drawRadius = p.GetDrawRadius();
	record.sortDistOffset = p.sortDistOffset;
	record.id = p.id;
	record.drawOrder = p.drawOrder;
	record.allyTeam = p.GetAllyteamID();
	record.team = p.GetTeamID();
	record.payload = 0;
	record.arena = 0;
	record.flags =
		(p.synced        ? Flag::Synced        : 0) |
		(p.weapon        ? Flag::Weapon        : 0) |
		(p.piece         ? Flag::Piece         : 0) |
		(p.luaDraw       ? Flag::LuaDraw       : 0) |
		(p.castShadow    ? Flag::CastShadow    : 0) |
		(p.drawSorted    ? Flag::DrawSorted    : 0) |
		(p.mtDrawSafe    ? Flag::MtDrawSafe    : 0) |
		(p.alwaysVisible ? Flag::AlwaysVisible : 0) |
		(p.useAirLos     ? Flag::UseAirLos     : 0) |
		(p.weapon && p.GetProjectileType() == WEAPON_MISSILE_PROJECTILE ? Flag::OffsetModel : 0);
	record.model = p.model;
	record.ops = nullptr;
}

void CProjectileDrawer::CaptureDrawState(SimRenderBridge::RenderSnapshot& snapshot) const
{
	if (snapshot.projectileDraw == nullptr)
		snapshot.projectileDraw = std::make_shared<ProjectileDrawSnapshot>();
	auto& state = *snapshot.projectileDraw;
	state.hasPerlinObjects = perlinTexObjects > 0;

	// Contiguous index ranges, one payload arena per range.
	const std::size_t count = renderProjectiles.size();
	const std::size_t threads = std::max(ThreadPool::GetNumThreads(), 1);
	const std::size_t chunk = std::max<std::size_t>(256, (count + threads - 1) / threads);
	const std::size_t jobs = (count + chunk - 1) / chunk;
	state.records.resize(count);
	state.copies.resize(count);
	if (state.arenas.size() < jobs)
		state.arenas.resize(jobs);

	std::exception_ptr captureError;
	std::mutex errorMutex;
	for_mt(0, static_cast<int>(jobs), [&](int job) {
		auto& arena = state.arenas[job];
		arena.clear();
		const std::size_t end = std::min(count, (job + 1) * chunk);
		for (std::size_t index = job * chunk; index < end; ++index) {
			try {
				const CProjectile& projectile = *renderProjectiles[index];
				auto& record = state.records[index];
				auto& copy = state.copies[index];
				FillDrawRecord(projectile, record);
				copy.reset();
				ProjectileDrawWriter writer(record, arena, static_cast<uint16_t>(job), copy, snapshot.frameNum);
				projectile.CaptureDraw(writer);
			} catch (...) {
				std::lock_guard lock(errorMutex);
				if (captureError == nullptr)
					captureError = std::current_exception();
			}
		}
	});
	if (captureError != nullptr)
		std::rethrow_exception(captureError);

	for (int type = MODELTYPE_3DO; type < MODELTYPE_CNT; ++type) {
		auto& models = state.modelBins[type];
		models.clear();
		const auto& bins = modelRenderers[type];
		for (std::uint32_t i = 0; i < bins.GetNumObjectBins(); ++i) {
			for (const auto* projectile : bins.GetObjectBin(i))
				models.push_back(projectile->GetRenderIndex());
		}
		const auto& pieces = projectileHandler.flyingPieces[type];
		state.flyingPieces[type].assign(pieces.begin(), pieces.end());
	}

	state.flashes.clear();
	for (const auto* flash : projectileHandler.groundFlashes)
		state.flashes.push_back(ProjectileDrawSnapshot::CopyFlash(*flash, snapshot.frameNum));
}

namespace {
// Per-frame culling inputs and the pass flags of one projectile that is in LOS.
struct ProjectileCulling {
	float reflMinRadius;
	bool drawReflPass;
	bool drawShadowPass;
	const CCamera* camPlayer;
	const CCamera* camUWRefl;
	const CCamera* camShadow;
	// ProjectileModelMinPixels as a draw radius at one elmo of depth: a model projectile whose
	// radius over its depth from the player camera is below it is too small to draw (0: off).
	float modelMinRadiusPerDepth;
	// ShadowCasterMinTexels as a minimum model radius in world elmos: model projectiles smaller
	// than this cast no opaque shadow (matching ShadowCasters for units/features).
	float shadowMinRadius;

	// `model`: the projectile's 3D model, if it has one; `luaDraw`: drawn by a script's callback.
	template<typename SetSortDist>
	uint8_t Flags(const float3& drawPos, float drawRadius, const S3DModel* model, bool luaDraw, bool piece, bool castShadow, SetSortDist&& setSortDist) const
	{
		const bool hasModel = model != nullptr;
		uint8_t flags = DrawFlags::SO_DRICON_FLAG; //reuse as a minimap draw indication

		if (!worldDrawBounds::Contains(drawPos))
			return flags;

		// Its model too small on screen to draw (by the model's own radius, not the effect's draw
		// radius): no model in any pass, nor its shadow. A piece keeps its fire; a script-drawn
		// projectile is the script's to draw.
		const bool tinyModel = hasModel && !luaDraw && modelMinRadiusPerDepth > 0.0f &&
			model->radius < modelMinRadiusPerDepth * std::max(camPlayer->ProjectedDistance(drawPos), 0.0f);

		if (camPlayer->InView(drawPos, drawRadius)) {
			setSortDist(CCamera::CAMTYPE_PLAYER, camPlayer->ProjectedDistance(drawPos));

			if (!hasModel)
				flags |= DrawFlags::SO_ALPHAF_FLAG;
			else if (!tinyModel)
				flags |= DrawFlags::SO_OPAQUE_FLAG;

			if (drawPos.y - drawRadius < 0.0f && (!tinyModel || piece))
				flags |= DrawFlags::SO_REFRAC_FLAG;

			// Special case of piece projectile, since it has a model and fire particle
			if (piece)
				flags |= DrawFlags::SO_ALPHAF_FLAG;
		}

		if (drawReflPass && (hasModel || drawRadius >= reflMinRadius) && (!tinyModel || piece) && camUWRefl->InView(drawPos, drawRadius)) {
			setSortDist(CCamera::CAMTYPE_UWREFL, camUWRefl->ProjectedDistance(drawPos));

			if (CModelDrawerHelper::ObjectVisibleReflection(drawPos, camUWRefl->GetPos(), drawRadius))
				flags |= DrawFlags::SO_REFLEC_FLAG;
		}

		if (drawShadowPass && castShadow && (!tinyModel || piece) && camShadow->InView(drawPos, drawRadius)) {
			setSortDist(CCamera::CAMTYPE_SHADOW, camShadow->ProjectedDistance(drawPos));

			if unlikely(hasModel) {
				bool smallShadow = false;
				if (!luaDraw && shadowMinRadius > 0.0f) {
					const float3 ext = model->maxs - model->mins;
					// Median axis of the model's bounding box measures its cross-section width
					// (catching thin needle missiles whose length inflates circumsphere radius).
					const float lo = std::min(ext.x, std::min(ext.y, ext.z));
					const float hi = std::max(ext.x, std::max(ext.y, ext.z));
					const float midExtent = (ext.x + ext.y + ext.z) - lo - hi;
					smallShadow = (model->radius < shadowMinRadius) || (midExtent < 2.0f * shadowMinRadius);
				}
				if (!tinyModel && !smallShadow)
					flags |= DrawFlags::SO_SHOPAQ_FLAG;
			} else {
				flags |= DrawFlags::SO_SHTRAN_FLAG;
			}

			// Special case of piece projectile, since it has a model and fire particle
			if (piece)
				flags |= DrawFlags::SO_SHTRAN_FLAG;
		}

		return flags;
	}
};

ProjectileCulling FrameCulling()
{
	const CCamera* camPlayer = CCameraHandler::GetCamera(CCamera::CAMTYPE_PLAYER);
	const float minPixels = configHandler->GetFloat("ProjectileModelMinPixels");
	// Pixels a radius of one elmo covers at one elmo of depth: half the view's height over tan(fov/2).
	const float pixelsPerRadius = globalRendering->viewSizeY * 0.5f / std::max(camPlayer->GetTanHalfFov(), 1e-4f);
	const float shadowMinTexels = configHandler->GetFloat("ShadowCasterMinTexels");
	const float shadowMinRadius = (shadowMinTexels > 0.0f)
		? (0.5f * shadowMinTexels * shadowHandler.GetTexelWorldSize())
		: 0.0f;
	return {
		// water reflections are distorted enough that small particles contribute
		// next to nothing visually; skipping them avoids most of the reflection
		// pass' fill/sort/quad-generation cost on effect-heavy frames
		configHandler->GetFloat("ProjectileReflectionMinRadius"),
		// per-frame invariants, hoisted out of the per-particle loop (notably
		// IWater::GetWater()->CanDrawReflectionPass(), a virtual call that was
		// previously made once per particle)
		IWater::GetWater()->CanDrawReflectionPass(),
		(shadowHandler.shadowGenBits & CShadowHandler::SHADOWGEN_BIT_PROJ) != 0,
		camPlayer,
		CCameraHandler::GetCamera(CCamera::CAMTYPE_UWREFL),
		CCameraHandler::GetCamera(CCamera::CAMTYPE_SHADOW),
		minPixels > 0.0f ? minPixels / pixelsPerRadius : 0.0f,
		shadowMinRadius,
	};
}
}

void CProjectileDrawer::UpdateDrawFlags()
{
	ZoneScopedN("ProjectileDrawer::UpdateDrawFlags");
	PROJECTILE_DRAW_CENSUS("flags");

	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		UpdateRecordDrawFlags(*snapshot);
		return;
	}

	const ProjectileCulling culling = FrameCulling();
	const float timeOffset = globalRendering->timeOffset;
	const auto& projectiles = renderProjectiles;

	for_mt(0, projectiles.size(), [&culling, &projectiles, timeOffset](int i) {
		CProjectile* p = projectiles[i];

		p->drawPos = p->GetDrawPos(timeOffset);

		p->previousDrawFlag = p->drawFlag;
		p->ResetDrawFlag();

#ifdef HEADLESS
		// Model projectiles can opt into Lua's DrawProjectile callback. Keep
		// their pass selection, but skip culling and sorting other visuals.
		if (!p->luaDraw)
			return;
#endif

		if (!CanDrawProjectile(p, p->GetAllyteamID()))
			return;

		p->drawFlag = culling.Flags(p->drawPos, p->GetDrawRadius(), p->model, p->luaDraw, p->piece, p->castShadow,
			[p](uint32_t camType, float dist) { p->SetSortDist(camType, dist); });
	});

	if (DrawClockTrace::Enabled()) {
		auto& trace = DrawClockTrace::Projectiles();
		trace.Begin();
		for (const CProjectile* p: projectiles) {
			if (p->weapon && p->id >= 0)
				trace.Add(p->id, p->drawPos, p->pos - p->preFrameTra.t);
		}
		trace.End();
	}
}

void CProjectileDrawer::UpdateRecordDrawFlags(const SimRenderBridge::RenderSnapshot& snapshot)
{
	using Flag = ProjectileDrawRecord::Flag;
	const ProjectileCulling culling = FrameCulling();
	const float timeOffset = globalRendering->timeOffset;
	const auto& draw = *snapshot.projectileDraw;
	const auto& records = draw.records;
	const int viewAlly = gu->myAllyTeam;
	const bool fullView = gu->spectatingFullView;

	recordDrawPos.resize(records.size());
	recordDrawFlag.resize(records.size());
	recordSortDist.resize(records.size());

	const bool knownVisibility = snapshot.publication != 0 && snapshot.publication == recordVisiblePublication &&
		viewAlly == recordVisibleAlly && fullView == recordVisibleFullView && recordVisible.size() == records.size();
	recordVisible.resize(records.size());
	recordVisiblePublication = snapshot.publication;
	recordVisibleAlly = viewAlly;
	recordVisibleFullView = fullView;

	// Contiguous chunks: per-record work is small, so per-index task claims would dominate.
	for_mt_chunk(0, records.size(), [&](int i) {
		const ProjectileDrawRecord& record = records[i];
		CProjectile* copy = draw.copies[i].get();
		float3& drawPos = recordDrawPos[i];
		uint8_t& drawFlag = recordDrawFlag[i];

		drawPos = mix(record.prevPos, record.pos, timeOffset);
		drawFlag = DrawFlags::SO_NODRAW_FLAG;
		if (copy != nullptr)
			copy->drawPos = drawPos;

#ifdef HEADLESS
		if (!record.Has(Flag::LuaDraw))
			return;
#endif

		if (!knownVisibility) {
			const int ally = record.allyTeam;
			recordVisible[i] = [&] {
				if (fullView || record.Has(Flag::AlwaysVisible) || snapshot.globalLos.Contains(viewAlly))
					return true;
				if (static_cast<std::size_t>(ally) < snapshot.alliances.size() &&
				    static_cast<std::size_t>(viewAlly) < snapshot.alliances[ally].size() && snapshot.alliances[ally][viewAlly])
					return true;
				const auto& los = record.Has(Flag::UseAirLos) ? snapshot.airLosMap : snapshot.losMap;
				return los.InSight(record.pos, viewAlly) || los.InSight(record.pos + record.speed, viewAlly);
			}();
		}
		if (recordVisible[i] == 0)
			return;

		auto& sortDist = recordSortDist[i];
		const float sortDistOffset = record.sortDistOffset;
		const float drawRadius = (copy != nullptr) ? copy->GetDrawRadius() : record.drawRadius;
		const bool effectiveLuaDraw = record.Has(Flag::Synced)
			? SimRenderBridge::GetRenderProjectileLuaDraw(record.id, record.Has(Flag::LuaDraw))
			: record.Has(Flag::LuaDraw);
		drawFlag = culling.Flags(drawPos, drawRadius, record.model, effectiveLuaDraw, record.Has(Flag::Piece), record.Has(Flag::CastShadow),
			[&sortDist, sortDistOffset](uint32_t camType, float dist) { sortDist[camType] = dist + sortDistOffset; });
	}, 256);

	if (DrawClockTrace::Enabled()) {
		auto& trace = DrawClockTrace::Projectiles();
		trace.Begin();
		for (std::size_t i = 0; i < records.size(); ++i) {
			const ProjectileDrawRecord& record = records[i];
			if (record.Has(Flag::Weapon) && record.id >= 0)
				trace.Add(record.id, recordDrawPos[i], record.pos - record.prevPos);
		}
		trace.End();
	}
}

bool CProjectileDrawer::ShouldDrawRecord(uint32_t index, uint8_t thisPassMask) const
{
	if (thisPassMask != DrawFlags::SO_DRICON_FLAG && !worldDrawBounds::Contains(recordDrawPos[index]))
		return false;

	const uint8_t drawFlag = recordDrawFlag[index];
	if (drawFlag == 0)
		return false;

	assert(std::popcount(thisPassMask) == 1);
	return (drawFlag & thisPassMask) == thisPassMask;
}

bool CProjectileDrawer::CheckSoftenExt()
{
	RECOIL_DETAILED_TRACY_ZONE;
	static bool result =
		FBO::IsSupported() &&
		GLAD_GL_EXT_framebuffer_blit; //eval once
	return result;
}

void CProjectileDrawer::ParseAtlasTextures(
	const bool blockTextures,
	const LuaTable& textureTable,
	spring::unordered_set<std::string>& blockedTextures,
	CTextureAtlas* texAtlas
) {
	RECOIL_DETAILED_TRACY_ZONE;
	std::vector<std::string> subTables;
	spring::unordered_map<std::string, std::string> texturesMap;

	textureTable.GetMap(texturesMap);
	textureTable.GetKeys(subTables);

	// Sort texture names to ensure deterministic ordering across runs
	std::vector<std::string> sortedTexNames;
	sortedTexNames.reserve(texturesMap.size());
	for (const auto& [name, _] : texturesMap) {
		sortedTexNames.emplace_back(name);
	}
	std::sort(sortedTexNames.begin(), sortedTexNames.end());

	for (const auto& texName : sortedTexNames) {
		const std::string textureName = StringToLower(texName);

		// no textures added to this atlas are allowed
		// to be overwritten later by other textures of
		// the same name
		if (blockTextures)
			blockedTextures.insert(textureName);

		if (blockTextures || (blockedTextures.find(textureName) == blockedTextures.end()))
			texAtlas->AddTexFromFile(texName, "bitmaps/" + texturesMap[texName]);
	}

	texturesMap.clear();

	for (size_t i = 0; i < subTables.size(); i++) {
		const LuaTable& textureSubTable = textureTable.SubTable(subTables[i]);

		if (!textureSubTable.IsValid())
			continue;

		textureSubTable.GetMap(texturesMap);

		// Sort texture names to ensure deterministic ordering across runs
		sortedTexNames.clear();
		sortedTexNames.reserve(texturesMap.size());
		for (const auto& [name, _] : texturesMap) {
			sortedTexNames.emplace_back(name);
		}
		std::sort(sortedTexNames.begin(), sortedTexNames.end());

		for (const auto& texName : sortedTexNames) {
			const std::string textureName = StringToLower(texName);

			if (blockTextures)
				blockedTextures.insert(textureName);

			if (blockTextures || (blockedTextures.find(textureName) == blockedTextures.end()))
				texAtlas->AddTexFromFile(texName, "bitmaps/" + texturesMap[texName]);
		}

		texturesMap.clear();
	}
}

void CProjectileDrawer::LoadWeaponTextures() {
	RECOIL_DETAILED_TRACY_ZONE;
	// post-process the synced weapon-defs to set unsynced fields
	// (this requires CWeaponDefHandler to have been initialized)
	g_projectileLodModels.clear();
	g_projectileLodLoaded = false;
	for (WeaponDef& wd: const_cast<std::vector<WeaponDef>&>(weaponDefHandler->GetWeaponDefsVec())) {
		wd.visuals.texture1 = nullptr;
		wd.visuals.texture2 = nullptr;
		wd.visuals.texture3 = nullptr;
		wd.visuals.texture4 = nullptr;

		if (!wd.visuals.colorMapStr.empty())
			wd.visuals.colorMap = CColorMap::LoadFromDefString(wd.visuals.colorMapStr);

		if (wd.type == "Cannon") {
			wd.visuals.texture1 = plasmatex;
		} else if (wd.type == "AircraftBomb") {
			wd.visuals.texture1 = plasmatex;
		} else if (wd.type == "Shield") {
			wd.visuals.texture1 = perlintex;
		} else if (wd.type == "Flame") {
			wd.visuals.texture1 = flametex;

			if (wd.visuals.colorMap == nullptr) {
				wd.visuals.colorMap = CColorMap::LoadFromDefString(
					"1.0 1.0 1.0 0.1 "
					"0.025 0.025 0.025 0.10 "
					"0.0 0.0 0.0 0.0"
				);
			}
		} else if (wd.type == "MissileLauncher") {
			wd.visuals.texture1 = missileflaretex;
			wd.visuals.texture2 = missiletrailtex;
		} else if (wd.type == "TorpedoLauncher") {
			wd.visuals.texture1 = plasmatex;
		} else if (wd.type == "LaserCannon") {
			wd.visuals.texture1 = laserfallofftex;
			wd.visuals.texture2 = laserendtex;
		} else if (wd.type == "BeamLaser") {
			if (wd.largeBeamLaser) {
				wd.visuals.texture1 = &textureAtlas->GetTexture("largebeam");
				wd.visuals.texture2 = laserendtex;
				wd.visuals.texture3 = &textureAtlas->GetTexture("muzzleside");
				wd.visuals.texture4 = beamlaserflaretex;
			} else {
				wd.visuals.texture1 = laserfallofftex;
				wd.visuals.texture2 = laserendtex;
				wd.visuals.texture3 = beamlaserflaretex;
			}
		} else if (wd.type == "LightningCannon") {
			wd.visuals.texture1 = laserfallofftex;
		} else if (wd.type == "EmgCannon") {
			wd.visuals.texture1 = plasmatex;
		} else if (wd.type == "StarburstLauncher") {
			wd.visuals.texture1 = sbflaretex;
			wd.visuals.texture2 = sbtrailtex;
			wd.visuals.texture3 = explotex;
		} else {
			wd.visuals.texture1 = plasmatex;
			wd.visuals.texture2 = plasmatex;
		}

		// override the textures if we have specified names for them
		if (!wd.visuals.texNames[0].empty()) { wd.visuals.texture1 = &textureAtlas->GetTexture(wd.visuals.texNames[0]); }
		if (!wd.visuals.texNames[1].empty()) { wd.visuals.texture2 = &textureAtlas->GetTexture(wd.visuals.texNames[1]); }
		if (!wd.visuals.texNames[2].empty()) { wd.visuals.texture3 = &textureAtlas->GetTexture(wd.visuals.texNames[2]); }
		if (!wd.visuals.texNames[3].empty()) { wd.visuals.texture4 = &textureAtlas->GetTexture(wd.visuals.texNames[3]); }

		// trails can only be custom EG's, prefix is not required game-side
		if (!wd.visuals.ptrailExpGenTag.empty())
			wd.ptrailExplosionGeneratorID = explGenHandler.LoadCustomGeneratorID(wd.visuals.ptrailExpGenTag.c_str());

		if (!wd.visuals.impactExpGenTag.empty())
			wd.impactExplosionGeneratorID = explGenHandler.LoadGeneratorID(wd.visuals.impactExpGenTag.c_str());

		if (!wd.visuals.bounceExpGenTag.empty())
			wd.bounceExplosionGeneratorID = explGenHandler.LoadGeneratorID(wd.visuals.bounceExpGenTag.c_str());
	}
}

bool CProjectileDrawer::CanDrawProjectile(const CProjectile* pro, int allyTeam)
{
	RECOIL_DETAILED_TRACY_ZONE;
	auto& th = teamHandler;
	auto& lh = losHandler;
	return (gu->spectatingFullView || (th.IsValidAllyTeam(allyTeam) && th.Ally(allyTeam, gu->myAllyTeam)) || lh->InLos(pro, gu->myAllyTeam));
}

bool CProjectileDrawer::ShouldDrawProjectile(const CProjectile* p, uint8_t thisPassMask)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(p);

	if (thisPassMask != DrawFlags::SO_DRICON_FLAG && !worldDrawBounds::Contains(p->drawPos))
		return false;

	if (p->drawFlag == 0)
		return false;

	assert(std::popcount(thisPassMask) == 1);
	return p->HasDrawFlag(static_cast<DrawFlags>(thisPassMask));
}

void CProjectileDrawer::DrawProjectilesMiniMap()
{
	ZoneScopedN("ProjectileDrawer::DrawMiniMap");
	PROJECTILE_DRAW_CENSUS("minimap");

	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		const auto& draw = *snapshot->projectileDraw;
		// draw opaque first, alpha second
		for (const bool models: {true, false}) {
			for (uint32_t i = 0; i < draw.records.size(); ++i) {
				const ProjectileDrawRecord& record = draw.records[i];
				if ((record.model != nullptr) != models)
					continue;

				if (!ShouldDrawRecord(i, DrawFlags::SO_DRICON_FLAG))
					continue;

				if (record.ops != nullptr)
					record.ops->minimap(record, draw.Payload(record));
				else
					draw.copies[i]->DrawOnMinimap();
			}
		}
	} else {
		// draw opaque first
		for (CProjectile* p : renderProjectiles) {
			if (!p->model)
				continue;

			if (!ShouldDrawProjectile(p, DrawFlags::SO_DRICON_FLAG))
				continue;

			p->DrawOnMinimap();
		}

		// draw alpha second
		for (CProjectile* p : renderProjectiles) {
			if (p->model)
				continue;

			if (!ShouldDrawProjectile(p, DrawFlags::SO_DRICON_FLAG))
				continue;

			p->DrawOnMinimap();
		}
	}

	auto& sh = TypedRenderBuffer<VA_TYPE_C>::GetShader();

	glLineWidth(1.0f);

	// Note: glPointSize(1.0f); doesn't work here on AMD drivers.
	// AMD drivers draw huge circles instead of small point for some reason
	// so disable GL_PROGRAM_POINT_SIZE
	const bool pntsz = glIsEnabled(GL_PROGRAM_POINT_SIZE);
	if (pntsz)
		glDisable(GL_PROGRAM_POINT_SIZE);

	sh.Enable();
	{
		ZoneScopedN("DrawProjectilesMiniMap::MiniMapLinesRB");
		GetMiniMapLinesRB().DrawArrays(GL_LINES);
	}
	{
		ZoneScopedN("DrawProjectilesMiniMap::MiniMapPointsRB");
		GetMiniMapPointsRB().DrawArrays(GL_POINTS);
	}
	sh.Disable();

	if (pntsz)
		glEnable(GL_PROGRAM_POINT_SIZE);
}

void CProjectileDrawer::DrawFlyingPieces(int modelType) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	RenderProfile::WorkScope profile(shadowHandler.InShadowPass()
		? RenderProfile::WorkPass::FlyingPieceShadows : RenderProfile::WorkPass::FlyingPieces);
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		const auto& pieces = snapshot->projectileDraw->flyingPieces[modelType];
		if (pieces.empty())
			return;
		const int ally = gu->myAllyTeam;
		FlyingPiece::BeginDraw();
		const FlyingPiece* last = nullptr;
		for (const auto& piece : pieces) {
			if (!gu->spectatingFullView &&
			    !teamHandler.Ally(ally, snapshot->teams[piece.GetTeam()].allyTeam) &&
			    !snapshot->globalLos.Contains(ally) && !snapshot->airLosMap.InSight(piece.GetPos(), ally))
				continue;
			if (!worldDrawBounds::Contains(piece.GetPos()) || !camera->InView(piece.GetPos(), piece.GetRadius()))
				continue;
			piece.Draw(last);
			last = &piece;
		}
		FlyingPiece::EndDraw();
		return;
	}

	const FlyingPieceContainer& container = projectileHandler.flyingPieces[modelType];

	if (container.empty())
		return;

	FlyingPiece::BeginDraw();

	const FlyingPiece* last = nullptr;
	for (const FlyingPiece& fp: container) {
		const bool noLosTst = gu->spectatingFullView || teamHandler.AlliedTeams(gu->myTeam, fp.GetTeam());
		const bool inAirLos = noLosTst || losHandler->InAirLos(fp.GetPos(), gu->myAllyTeam);

		if (!inAirLos)
			continue;

		if (!worldDrawBounds::Contains(fp.GetPos()) || !camera->InView(fp.GetPos(), fp.GetRadius()))
			continue;

		fp.Draw(last);
		last = &fp;
	}

	FlyingPiece::EndDraw();
}

static bool IsScriptDrawn(const ProjectileDrawRecord& record)
{
	using Flag = ProjectileDrawRecord::Flag;
	return record.Has(Flag::Synced)
		? SimRenderBridge::GetRenderProjectileLuaDraw(record.id, record.Has(Flag::LuaDraw))
		: record.Has(Flag::LuaDraw);
}

// Weapon projectiles collected while their texture stays bound: they differ only in matrix and team
// color, so they go out in one draw per texture. From the first projectile of a texture that needs
// more (a script, a piece, the color left by the one before it) on, the rest are drawn one by one.
class WeaponModelBatch {
public:
	WeaponModelBatch()
		: shadowPass(shadowHandler.InShadowPass())
		, shadowProgram(shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_PROJECTILE_INSTANCED))
	{}

	void BeginTexture()
	{
		if (std::exchange(othersDrew, false))
			usable = CanDraw();
		open = usable;
		team = -1; // a script may have changed its color
	}

	// `plain`: a weapon projectile no script draws
	bool Takes(bool plain, int projectileTeam)
	{
		// without a team SetTeamColor keeps the previous color
		if (open && !(plain && (shadowPass || teamHandler.IsValidTeam(projectileTeam)))) {
			Submit();
			open = false;
			placed = false;
		}
		othersDrew |= !open;
		return open;
	}

	void Add(const S3DModel& model, const CMatrix44f& transform, int projectileTeam)
	{
		if (!std::exchange(placed, true))
			glGetFloatv(GL_MODELVIEW_MATRIX, base);
		if (!shadowPass && projectileTeam != team) {
			team = projectileTeam;
			color = CModelDrawerHelper::GetTeamColor(team, 1.0f);
		}
		ModelPieceBatch::GetInstance().AddStatic(model, ModelPieceBatch::Place(base, transform), color);
	}

	void Submit() const
	{
		auto& batch = ModelPieceBatch::GetInstance();
		if (!shadowPass) {
			if (!batch.Empty())
				CUnitDrawer::GetModelDrawerState()->DrawPieceBatch(batch);
			// what drawing them one by one leaves behind, also when none had geometry
			if (open)
				CUnitDrawer::SetTeamColor(team);
			return;
		}
		if (batch.Empty())
			return;
		auto* program = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_PROJECTILE);
		program->Disable();
		shadowProgram->Enable();
		batch.Submit();
		shadowProgram->Disable();
		program->Enable();
	}

private:
	bool CanDraw() const
	{
		if (shadowPass)
			return ModelPieceBatch::Accepts(shadowProgram) &&
				ModelPieceBatch::IsCurrent(shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_PROJECTILE)->GetObjID());
		const auto* state = CUnitDrawer::GetModelDrawerState();
		return state != nullptr && state->CanDrawPieceBatch();
	}

	CMatrix44f base; // the top of the matrix stack
	bool placed = false; // `base` is current: nothing else has drawn since
	float4 color = {0.0f, 0.0f, 0.0f, 0.0f};
	int team = -1;
	bool shadowPass;
	bool othersDrew = true; // since `usable` was found out: a script may have changed the program
	bool usable = false;
	bool open = false; // the texture's projectiles so far were all batched
	Shader::IProgramObject* shadowProgram;
};

void CProjectileDrawer::DrawModelBins(int modelType, uint8_t passMask) const
{
	const CCamera* camPlayer = CCameraHandler::GetCamera(CCamera::CAMTYPE_PLAYER);
	const float lodPixels = configHandler->GetFloat("ProjectileModelLodPixels");
	if (lodPixels > 0.0f)
		EnsureProjectileLodModels();
	const float lodMinRadiusPerDepth = (lodPixels > 0.0f && !g_projectileLodModels.empty() && camPlayer != nullptr)
		? (lodPixels / (globalRendering->viewSizeY * 0.5f / std::max(camPlayer->GetTanHalfFov(), 1e-4f)))
		: 0.0f;
	const auto selectModel = [&](const S3DModel* model, const float3& drawPos) -> const S3DModel* {
		if (lodMinRadiusPerDepth > 0.0f) {
			if (const auto it = g_projectileLodModels.find(model); it != g_projectileLodModels.end()) {
				if (it->second.crossRadius < lodMinRadiusPerDepth * std::max(camPlayer->ProjectedDistance(drawPos), 0.0f))
					return it->second.model;
			}
		}
		return model;
	};
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr()) {
		const auto& draw = *snapshot->projectileDraw;
		if (draw.modelBins[modelType].empty())
			return;
		using Flag = ProjectileDrawRecord::Flag;
		WeaponModelBatch batch;
		int boundTexture = -1;
		const auto finishTexture = [&] {
			if (boundTexture == -1)
				return;
			batch.Submit();
			CModelDrawerHelper::UnbindModelTypeTexture(modelType);
		};
		for (const uint32_t index : draw.modelBins[modelType]) {
			if (!ShouldDrawRecord(index, passMask))
				continue;
			const auto& record = draw.records[index];
			const int texture = record.model->textureType;
			if (texture != boundTexture) {
				finishTexture();
				CModelDrawerHelper::BindModelTypeTexture(modelType, texture);
				boundTexture = texture;
				batch.BeginTexture();
			}
			// piece projectiles look for their script themselves
			const bool scripted = record.ops != nullptr && IsScriptDrawn(record);
			if (batch.Takes(record.ops != nullptr && !scripted, record.team)) {
				const S3DModel* drawn = selectModel(record.model, recordDrawPos[index]);
				batch.Add(*drawn, CProjectile::GetTransformMatrix(recordDrawPos[index], record.dir, record.radius,
					record.Has(Flag::OffsetModel)), record.team);
			} else {
				DrawRecordModel(draw, index, scripted);
			}
		}
		finishTexture();
		return;
	}

	const auto& mdlRenderer = modelRenderers[modelType];
	if (mdlRenderer.GetNumObjectBins() == 0)
		return;
	WeaponModelBatch batch;

	for (uint32_t i = 0, n = mdlRenderer.GetNumObjectBins(); i < n; i++) {
		if (mdlRenderer.GetObjectBin(i).empty())
			continue;

		CModelDrawerHelper::BindModelTypeTexture(modelType, mdlRenderer.GetObjectBinKey(i));
		batch.BeginTexture();

		for (CProjectile* p : mdlRenderer.GetObjectBin(i)) {
			if (!ShouldDrawProjectile(p, passMask))
				continue;

			if (batch.Takes(p->weapon && !p->piece && !p->luaDraw, p->GetTeamID())) {
				const auto* wp = static_cast<const CWeaponProjectile*>(p);
				const S3DModel* drawn = selectModel(wp->model, wp->drawPos);
				batch.Add(*drawn, wp->GetTransformMatrix(wp->GetProjectileType() == WEAPON_MISSILE_PROJECTILE), wp->GetTeamID());
			} else {
				DrawProjectileModel(p);
			}
		}

		batch.Submit();
		CModelDrawerHelper::UnbindModelTypeTexture(modelType);
	}
}

void CProjectileDrawer::ParticleGeometry::Append(bool shadow) const
{
	RenderProfile::CountLegacyParticles(particleCount, shadow);
	for (const auto& tracer : tracers)
		CTracerProjectile::DrawVertices(tracer);

	auto& target = CExpGenSpawnable::GetPrimaryRenderBuffer();
	const auto base = target.GetBaseVertex();
	target.AddVertices(buffer.GetElems().begin(), buffer.GetElems().end());
	target.AddIndices(buffer.GetIndcs().begin(), buffer.GetIndcs().end(), base);
}

size_t CProjectileDrawer::FillAlphaGeometry(uint8_t passMask, bool shadow,
	TypedRenderBuffer<VA_TYPE_PROJ>& target, std::vector<std::array<VA_TYPE_TC, 2>>* tracers)
{
	if (const auto* snapshot = SimRenderBridge::RenderSnapshotPtr())
		return FillRecordAlphaGeometry(*snapshot, passMask, shadow, target, tracers);

	sortedParticles.clear();
	unsortedParticles.clear();

	const auto cameraType = camera->GetCamType();
	for (CProjectile* projectile : renderProjectiles) {
		if (!ShouldDrawProjectile(projectile, passMask))
			continue;

		if (!shadow && drawSorted && projectile->drawSorted)
			sortedParticles.emplace_back(SortableParticle{ParticleSortKey(projectile, cameraType, wantDrawOrder), projectile});
		else
			unsortedParticles.emplace_back(projectile);
	}
	RadixSortByKey(sortedParticles, sortScratch, [](const SortableParticle& sp) noexcept { return sp.sortKey; });

	const bool threaded = configHandler->GetBool("ProjectileDrawThreadedFill") && ThreadPool::HasThreads();
	const auto draw = [tracers](CProjectile* projectile) {
		if (tracers != nullptr && !projectile->mtDrawSafe) {
			if (auto* tracer = dynamic_cast<CTracerProjectile*>(projectile)) {
				tracers->push_back(tracer->CaptureDrawVertices());
				return;
			}
		}
		projectile->Draw();
	};
	const auto isMtSafe = [](const CProjectile* projectile) { return projectile->mtDrawSafe; };
	const auto drawSafe = [](CProjectile* projectile) { projectile->Draw(); };
	FillParticleGeometry(mtFillBuffers, target, sortedParticles.size(), threaded,
		[this](size_t index) { return sortedParticles[index].proj; }, isMtSafe, drawSafe, draw);
	FillParticleGeometry(mtFillBuffers, target, unsortedParticles.size(), threaded,
		[this](size_t index) { return unsortedParticles[index]; }, isMtSafe, drawSafe, draw);
	const size_t count = sortedParticles.size() + unsortedParticles.size();
	if (tracers == nullptr)
		RenderProfile::CountLegacyParticles(count, shadow);
	return count;
}

size_t CProjectileDrawer::FillRecordAlphaGeometry(const SimRenderBridge::RenderSnapshot& snapshot, uint8_t passMask, bool shadow,
	TypedRenderBuffer<VA_TYPE_PROJ>& target, std::vector<std::array<VA_TYPE_TC, 2>>* tracers)
{
	using Flag = ProjectileDrawRecord::Flag;
	const auto& draw = *snapshot.projectileDraw;
	const auto& records = draw.records;
	sortedRecords.clear();
	unsortedRecords.clear();

	const auto cameraType = camera->GetCamType();
	for (uint32_t i = 0; i < records.size(); ++i) {
		if (!ShouldDrawRecord(i, passMask))
			continue;

		if (!shadow && drawSorted && records[i].Has(Flag::DrawSorted))
			sortedRecords.emplace_back(SortableRecord{ParticleSortKey(records[i].drawOrder, recordSortDist[i][cameraType], wantDrawOrder), i});
		else
			unsortedRecords.emplace_back(i);
	}
	RadixSortByKey(sortedRecords, recordScratch, [](const SortableRecord& sr) noexcept { return sr.sortKey; });

	const bool threaded = configHandler->GetBool("ProjectileDrawThreadedFill") && ThreadPool::HasThreads();
	const int frame = snapshot.frameNum;
	const auto isMtSafe = [&records](uint32_t index) { return records[index].Has(Flag::MtDrawSafe); };
	const auto drawSafe = [this, &draw, frame](uint32_t index) {
		const ProjectileDrawRecord& record = draw.records[index];
		if (record.ops != nullptr)
			record.ops->draw(draw.Payload(record), recordDrawPos[index], frame);
		else
			draw.copies[index]->Draw();
	};
	const auto drawSerial = [&draw, &drawSafe, tracers](uint32_t index) {
		if (tracers != nullptr && !draw.records[index].Has(Flag::MtDrawSafe)) {
			if (auto* tracer = dynamic_cast<CTracerProjectile*>(draw.copies[index].get())) {
				tracers->push_back(tracer->CaptureDrawVertices());
				return;
			}
		}
		drawSafe(index);
	};
	FillParticleGeometry(mtFillBuffers, target, sortedRecords.size(), threaded,
		[this](size_t index) { return sortedRecords[index].index; }, isMtSafe, drawSafe, drawSerial);
	FillParticleGeometry(mtFillBuffers, target, unsortedRecords.size(), threaded,
		[this](size_t index) { return unsortedRecords[index]; }, isMtSafe, drawSafe, drawSerial);
	const size_t count = sortedRecords.size() + unsortedRecords.size();
	if (tracers == nullptr)
		RenderProfile::CountLegacyParticles(count, shadow);
	return count;
}

void CProjectileDrawer::CaptureWorldDraw(bool drawWater)
{
	ZoneScopedN("ProjectileDrawer::CaptureWorldDraw");
	PROJECTILE_DRAW_CENSUS("fill");
	const auto prepareParticles = [&](ParticleGeometry& geometry, uint8_t flags, bool shadow) {
		geometry.buffer.Clear();
		geometry.tracers.clear();
		geometry.particleCount = FillAlphaGeometry(flags, shadow, geometry.buffer, &geometry.tracers);
	};
	prepareParticles(snapshotAlpha, DrawFlags::SO_ALPHAF_FLAG, false);
	if (shadowHandler.ShadowsLoaded() && (shadowHandler.shadowGenBits & CShadowHandler::SHADOWGEN_BIT_PROJ) != 0) {
		auto* previous = CCameraHandler::GetSetActiveCamera(CCamera::CAMTYPE_SHADOW);
		prepareParticles(snapshotShadowAlpha, DrawFlags::SO_SHTRAN_FLAG, true);
		CCameraHandler::SetActiveCamera(previous->GetCamType());
	}
	if (drawWater) {
		if (IWater::GetWater()->CanDrawReflectionPass()) {
			auto* previous = CCameraHandler::GetSetActiveCamera(CCamera::CAMTYPE_UWREFL);
			prepareParticles(snapshotReflectionAlpha, DrawFlags::SO_REFLEC_FLAG, false);
			CCameraHandler::SetActiveCamera(previous->GetCamType());
		}
		prepareParticles(snapshotRefractionAlpha, DrawFlags::SO_REFRAC_FLAG, false);
	}

}

void CProjectileDrawer::DrawOpaque(bool drawReflection, bool drawRefraction)
{
	ZoneScopedN("ProjectileDrawer::DrawOpaque");
	PROJECTILE_DRAW_CENSUS("opaque");

	using namespace GL::State;
	auto state = GL::SubState(
		Blending(GL_FALSE),
		DepthTest(GL_TRUE),
		DepthMask(GL_TRUE)
	);

	const uint8_t thisPassMask =
		(1 - (drawReflection || drawRefraction)) * DrawFlags::SO_OPAQUE_FLAG +
		(drawReflection * DrawFlags::SO_REFLEC_FLAG) +
		(drawRefraction * DrawFlags::SO_REFRAC_FLAG);

	ISky::GetSky()->SetupFog();
	ScopedModelDrawerImpl<CUnitDrawer> legacy(true, false);
	unitDrawer->SetupOpaqueDrawing(false);

	for (int modelType = MODELTYPE_3DO; modelType < MODELTYPE_CNT; modelType++) {
		CModelDrawerHelper::PushModelRenderState(modelType);

		DrawModelBins(modelType, thisPassMask);

		DrawFlyingPieces(modelType);

		CModelDrawerHelper::PopModelRenderState(modelType);
	}

	unitDrawer->ResetOpaqueDrawing(false);
	glDisable(GL_FOG);
}

void CProjectileDrawer::DrawAlpha(bool drawAboveWater, bool drawBelowWater, bool drawReflection, bool drawRefraction)
{
	ZoneScopedN("ProjectileDrawer::DrawAlpha");

	static constexpr std::array<float, 4> clipPlanes[] {
		{ 0.0f,  0.0f, 0.0f, 0.0f}, // never used
		{ 0.0f, -1.0f, 0.0f, 0.0f},
		{ 0.0f,  1.0f, 0.0f, 0.0f},
		{ 0.0f,  0.0f, 0.0f, 1.0f}
	};
	const auto& clipPlane = clipPlanes[1U * drawBelowWater + 2U * drawAboveWater];

	// The main view draws alpha particles twice per frame when water is
	// visible: a below-water pass, then an above-water pass once the water
	// surface has been drawn. Both passes contain the same particles viewed
	// from the same camera; only the clip plane differs. Fill and upload the
	// geometry once in the below-water pass and re-submit the saved range in
	// the above-water pass. The water reflection/refraction passes that run
	// in between fill the buffer for their own camera/mask and consume their
	// own ranges, so the saved range stays valid for the whole frame.
	const bool mainPass = !drawReflection && !drawRefraction;
	const bool reuseWanted = configHandler->GetBool("ProjectileDrawReuseWaterPasses");

	// the above-water main pass and the water refraction pass both view the
	// same particles from the player camera; both can re-submit the geometry
	// saved by the below-water pass with their own clip plane instead of
	// refilling. (Refraction previously filled only the underwater-flagged
	// subset; submitting the full range is visually equivalent because the
	// clip plane discards everything above the surface.) The reflection pass
	// uses the mirrored camera and must keep building its own billboards.
	const bool reuseAbove = mainPass && drawAboveWater && !drawBelowWater;
	const bool reuseRefraction = drawRefraction && !drawReflection;
	const bool reusePass = reuseWanted && (reuseAbove || reuseRefraction) && (alphaRangeDrawFrame == globalRendering->drawFrame);

	size_t particleCount = 0;
	if (!reusePass) {
		const uint8_t thisPassMask =
			(1 - (drawReflection || drawRefraction)) * DrawFlags::SO_ALPHAF_FLAG +
			(drawReflection * DrawFlags::SO_REFLEC_FLAG) +
			(drawRefraction * DrawFlags::SO_REFRAC_FLAG);

		if (SimRenderBridge::IsRenderThread()) {
			const auto& snapshot = drawReflection ? snapshotReflectionAlpha : (drawRefraction ? snapshotRefractionAlpha : snapshotAlpha);
			snapshot.Append(false);
			particleCount = snapshot.particleCount;
		} else {
			particleCount = FillAlphaGeometry(thisPassMask, false, CExpGenSpawnable::GetPrimaryRenderBuffer());
		}
	} else {
		RenderProfile::CountLegacyParticles(alphaRangeParticleCount, false);
	}

	{
		ZoneScopedN("ProjectileDrawer::DrawAlpha(RR)");

		using namespace GL::State;
		auto state = GL::SubState(
			AlphaTest(GL_FALSE),
			Blending(GL_TRUE),
			BlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA),
			DepthTest(GL_TRUE),
			DepthMask(GL_FALSE),
			ClipDistance<0>(GL_TRUE)
		);

		eventHandler.DrawWorldPreParticles(drawAboveWater, drawBelowWater, drawReflection, drawRefraction);

		auto& rb = CExpGenSpawnable::GetPrimaryRenderBuffer();

		if (reuseWanted && mainPass && drawBelowWater && !drawAboveWater) {
			// an above-water pass will follow this frame; remember what to re-draw
			const auto pendingRange = rb.GetPendingElemsRange();
			alphaRangeStart = pendingRange.first;
			alphaRangeCount = pendingRange.second;
			alphaRangeParticleCount = particleCount;
			alphaRangeDrawFrame = globalRendering->drawFrame;
		}

		const bool haveRangeToRedraw = (reusePass && alphaRangeCount > 0);

		if (!haveRangeToRedraw && !rb.ShouldSubmit())
			return;

		// a depth copy that failed on this driver would fade every particle out
		const bool needSoften = (wantSoften > 0) && !drawReflection && !drawRefraction && depthBufferCopy->IsValid(false);

		glActiveTexture(GL_TEXTURE0); textureAtlas->BindTexture();

		if (needSoften) {
			glActiveTexture(GL_TEXTURE15); glBindTexture(GL_TEXTURE_2D, depthBufferCopy->GetDepthBufferTexture(false));
		}

		const auto camPlayer = CCameraHandler::GetCamera(CCamera::CAMTYPE_PLAYER);
		const auto& sky = ISky::GetSky();

		fxShader->Enable();
		fxShader->SetFlag("SMOOTH_PARTICLES", needSoften);
		fxShader->SetFlag("USE_TEXTURE_ARRAY", (textureAtlas->GetNumPages() > 1));
		fxShader->SetUniform("clipPlane", clipPlane[0], clipPlane[1], clipPlane[2], clipPlane[3]);
		fxShader->SetUniform("alphaCtrl", 0.0f, 1.0f, 0.0f, 0.0f);
		fxShader->SetUniform("softenThreshold", CProjectileDrawer::softenThreshold[0]);

		fxShader->SetUniform("camPos", camPlayer->pos.x, camPlayer->pos.y, camPlayer->pos.z);
		fxShader->SetUniform("fogColor", sky->fogColor.x, sky->fogColor.y, sky->fogColor.z);
		fxShader->SetUniform("fogParams", sky->fogStart * camPlayer->GetFarPlaneDist(), sky->fogEnd * camPlayer->GetFarPlaneDist());

		if (reusePass) {
			rb.DrawElementsRange(GL_TRIANGLES, alphaRangeStart, alphaRangeCount);
			// consume anything appended since the range was saved (e.g. by the
			// DrawWorldPreParticles handlers above), so it cannot leak into a
			// later submit running a different shader
			if (rb.ShouldSubmit())
				rb.DrawElements(GL_TRIANGLES);
		} else {
			rb.DrawElements(GL_TRIANGLES);
		}

		fxShader->Disable();

		if (needSoften) {
			glBindTexture(GL_TEXTURE_2D, 0); //15th slot
			glActiveTexture(GL_TEXTURE0);
		}
		textureAtlas->UnbindTexture();
	}
}

void CProjectileDrawer::DrawShadowOpaque()
{
	RenderProfile::WorkScope profile(RenderProfile::WorkPass::ProjectileShadows);
	ZoneScopedN("ProjectileDrawer::DrawShadowOpaque");
	PROJECTILE_DRAW_CENSUS("shadow-opaque");
	Shader::IProgramObject* po = shadowHandler.GetShadowGenProg(CShadowHandler::SHADOWGEN_PROGRAM_PROJECTILE);

	po->Enable();

	for (int modelType = MODELTYPE_3DO; modelType < MODELTYPE_CNT; modelType++) {
		CModelDrawerHelper::PushModelRenderState(modelType);

		DrawModelBins(modelType, DrawFlags::SO_SHOPAQ_FLAG);

		DrawFlyingPieces(modelType);

		CModelDrawerHelper::PopModelRenderState(modelType);
	}

	po->Disable();
}

void CProjectileDrawer::DrawShadowTransparent()
{
	RenderProfile::WorkScope profile(RenderProfile::WorkPass::TransparentProjectileShadows);
	ZoneScopedN("ProjectileDrawer::DrawShadowTransparent");
	// Method #1 here: https://wickedengine.net/2018/01/18/easy-transparent-shadow-maps/

	// 1) Render opaque objects into depth stencil texture from light's point of view - done elsewhere

	auto& rb = CExpGenSpawnable::GetPrimaryRenderBuffer();
	if (SimRenderBridge::IsRenderThread())
		snapshotShadowAlpha.Append(true);
	else
		FillAlphaGeometry(DrawFlags::SO_SHTRAN_FLAG, true, rb);

	if (!rb.ShouldSubmit())
		return;

	// 2) Bind render target for shadow color filter: R11G11B10 works good
	shadowHandler.EnableColorOutput(true);

	// 3) Clear render target to 1,1,1,0 (RGBA) color - done elsewhere

	// 4) Apply depth stencil state with depth read, but no write
	//glEnable(GL_DEPTH_TEST);
	//glDepthMask(GL_FALSE);

	// 5) Apply multiplicative blend state eg:
	// SrcBlend = BLEND_ZERO
	//	DestBlend = BLEND_SRC_COLOR
	//	BlendOp = BLEND_OP_ADD
	//glBlendFunc(GL_ZERO, GL_SRC_COLOR);
	//glEnable(GL_BLEND);
	using namespace GL::State;
	auto state = GL::SubState(
		DepthTest(GL_TRUE),
		DepthMask(GL_FALSE),
		Blending(GL_TRUE),
		BlendFunc(GL_ZERO, GL_SRC_COLOR)
	);

	// 6) Render transparents in arbitrary order
	textureAtlas->BindTexture();

	fxShadowShader->Enable();
	fxShadowShader->SetFlag("USE_TEXTURE_ARRAY", (textureAtlas->GetNumPages() > 1));
	fxShadowShader->SetUniform("shadowColorMode", shadowHandler.shadowColorMode > 0 ? 1.0f : 0.0f);

	rb.DrawElements(GL_TRIANGLES);

	fxShadowShader->Disable();
	glBindTexture(GL_TEXTURE_2D, 0);

	//shadowHandler.EnableColorOutput(false);
}



void CProjectileDrawer::DrawProjectileModel(const CProjectile* p)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(p->model);
	const bool scriptedDraw = p->synced && SimRenderBridge::RenderSnapshotPtr() != nullptr
		? SimRenderBridge::GetRenderProjectileLuaDraw(p->id, p->luaDraw)
		: p->luaDraw;

	const auto scriptDrawHandled = [&] {
		return scriptedDraw && (SimRenderBridge::RenderSnapshotPtr() != nullptr
			? eventHandler.DrawProjectileByID(p->id)
			: eventHandler.DrawProjectile(p));
	};

	switch ((p->weapon * 2) + (p->piece * 1)) {
		case 2: {
			// weapon-projectile
			const CWeaponProjectile* wp = static_cast<const CWeaponProjectile*>(p);

			CUnitDrawer::SetTeamColor(wp->GetTeamID());

			glPushMatrix();
				glMultMatrixf(wp->GetTransformMatrix(wp->GetProjectileType() == WEAPON_MISSILE_PROJECTILE));

				if (!scriptDrawHandled())
					SelectProjectileLodModel(wp->model, wp->drawPos)->DrawStatic();

			glPopMatrix();
			return;
		} break;

		case 1: {
			// piece-projectile
			const CPieceProjectile* pp = static_cast<const CPieceProjectile*>(p);

			CUnitDrawer::SetTeamColor(pp->GetTeamID());

			auto scopedPushPop = spring::ScopedNullResource(glPushMatrix, glPopMatrix);

			glTranslatef3(pp->drawPos);
			glRotatef(pp->GetDrawAngle(), pp->spinVec.x, pp->spinVec.y, pp->spinVec.z);

			if (scriptDrawHandled()) {
				return;
			}

			if ((pp->explFlags & PF_Recursive) != 0) {
				// DrawStaticLegacyRec applies bpose rotation+scale per-piece internally
				pp->omp->DrawStaticLegacyRec();
			}
			else {
				// Apply the rotation+scale from bposeTransform (but NOT translation, which is the
				// piece's model-space offset and is irrelevant for a standalone flying piece).
				{
					const auto& bpose = pp->omp->bposeTransform;
					const Transform bposeNoTrans{ bpose.r, ZeroVector, bpose.s };
					glMultMatrixf(bposeNoTrans.ToMatrix());
				}
				pp->omp->DrawStaticLegacy(true, false);
			}

			return;
		} break;

		default: {
		} break;
	}
}

void CProjectileDrawer::DrawRecordModel(const ProjectileDrawSnapshot& draw, uint32_t index, bool scripted) const
{
	using Flag = ProjectileDrawRecord::Flag;
	const ProjectileDrawRecord& record = draw.records[index];
	if (record.ops == nullptr) {
		DrawProjectileModel(draw.copies[index].get());
		return;
	}

	// Projectile classes with a payload are weapon projectiles; pieces draw from their copy.
	assert(record.model != nullptr && record.Has(Flag::Weapon) && !record.Has(Flag::Piece));
	CUnitDrawer::SetTeamColor(record.team);

	glPushMatrix();
		glMultMatrixf(CProjectile::GetTransformMatrix(recordDrawPos[index], record.dir, record.radius, record.Has(Flag::OffsetModel)));

		if (!(scripted && eventHandler.DrawProjectileByID(record.id)))
			SelectProjectileLodModel(record.model, recordDrawPos[index])->DrawStatic();

	glPopMatrix();
}

void CProjectileDrawer::DrawGroundFlashes()
{
	RenderProfile::WorkScope profile(RenderProfile::WorkPass::GroundFlashes);
	RECOIL_DETAILED_TRACY_ZONE;
	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	if (snapshot != nullptr ? snapshot->projectileDraw->flashes.empty() : projectileHandler.groundFlashes.empty())
		return;

	static constexpr GLfloat black[] = {0.0f, 0.0f, 0.0f, 0.0f};

	glDepthMask(GL_FALSE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE);

	glActiveTexture(GL_TEXTURE0);
	groundFXAtlas->BindTexture();
/*
	glEnable(GL_TEXTURE_2D);
	glEnable(GL_ALPHA_TEST);
	glAlphaFunc(GL_GREATER, 0.01f);
*/
	glPolygonOffset(-20, -1000);
	glEnable(GL_POLYGON_OFFSET_FILL);
//	glFogfv(GL_FOG_COLOR, black);

	bool depthTest = true;
	bool depthMask = false;

	const bool needSoften = (wantSoften > 0) && depthBufferCopy->IsValid(false);

	auto& rb = CExpGenSpawnable::GetPrimaryRenderBuffer();

	if (needSoften) {
		glActiveTexture(GL_TEXTURE15); glBindTexture(GL_TEXTURE_2D, depthBufferCopy->GetDepthBufferTexture(false));
	}

	const auto camPlayer = CCameraHandler::GetCamera(CCamera::CAMTYPE_PLAYER);
	const auto& sky = ISky::GetSky();

	fxShader->Enable();
	fxShader->SetFlag("USE_TEXTURE_ARRAY", (groundFXAtlas->GetNumPages() > 1));
	fxShader->SetUniform("alphaCtrl", 0.01f, 1.0f, 0.0f, 0.0f);
	fxShader->SetUniform("softenThreshold", -CProjectileDrawer::softenThreshold[1]);
	fxShader->SetUniform("camPos", camPlayer->pos.x, camPlayer->pos.y, camPlayer->pos.z);
	fxShader->SetUniform("fogColor", sky->fogColor.x, sky->fogColor.y, sky->fogColor.z);
	fxShader->SetUniform("fogParams", sky->fogStart * camPlayer->GetFarPlaneDist(), sky->fogEnd * camPlayer->GetFarPlaneDist());

	const auto setDepth = [&](bool test, bool mask) {
		const bool wantedTest = !needSoften && test;
		if (depthTest == wantedTest && depthMask == mask)
			return;
		rb.DrawElements(GL_TRIANGLES);
		if ((depthTest = wantedTest))
			glEnable(GL_DEPTH_TEST);
		else
			glDisable(GL_DEPTH_TEST);
		glDepthMask(depthMask = mask);
	};

	const auto drawFlash = [&](CGroundFlash& flash) {
		if (!flash.alwaysVisible && !gu->spectatingFullView) {
			const int ally = gu->myAllyTeam;
			const bool visible = snapshot != nullptr
				? (snapshot->globalLos.Contains(ally) || snapshot->airLosMap.InSight(flash.pos, ally))
				: losHandler->InAirLos(&flash, ally);
			if (!visible)
				return;
		}
		if (!worldDrawBounds::Contains(flash.pos) || !camera->InView(flash.pos, flash.size))
			return;
		setDepth(flash.depthTest, flash.depthMask);
		flash.Draw();
	};
	if (snapshot != nullptr) {
		for (const auto& flash : snapshot->projectileDraw->flashes)
			drawFlash(*flash);
	} else {
		for (auto* flash : projectileHandler.groundFlashes)
			drawFlash(*flash);
	}

	rb.DrawElements(GL_TRIANGLES);

	fxShader->Disable();

	if (needSoften) {
		glBindTexture(GL_TEXTURE_2D, 0); //15th slot
		glActiveTexture(GL_TEXTURE0);
	}

	groundFXAtlas->UnbindTexture();

//	glFogfv(GL_FOG_COLOR, sky->fogColor);
	glDisable(GL_POLYGON_OFFSET_FILL);
//	glDisable(GL_ALPHA_TEST);
	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
}



void CProjectileDrawer::UpdateTextures() {
	RECOIL_DETAILED_TRACY_ZONE;
	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	const bool hasPerlinObjects = snapshot != nullptr ? snapshot->projectileDraw->hasPerlinObjects : perlinTexObjects > 0;
	if (hasPerlinObjects && drawPerlinTex)
		UpdatePerlin();
}

void CProjectileDrawer::UpdatePerlin() {
	RECOIL_DETAILED_TRACY_ZONE;
	perlinFB.Bind();
	glViewport(perlintex->xstart * (textureAtlas->GetSize()).x, perlintex->ystart * (textureAtlas->GetSize()).y, perlinTexSize, perlinTexSize);

	glMatrixMode(GL_PROJECTION);
	glPushMatrix();
	glLoadIdentity();
	glLoadMatrixf(CMatrix44f::ClipOrthoProj01());
	glMatrixMode(GL_MODELVIEW);
	glPushMatrix();
	glLoadIdentity();

	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);
	glEnable(GL_BLEND);
	glBlendFunc(GL_ONE, GL_ONE);

	unsigned char col[4];
	const auto* snapshot = SimRenderBridge::RenderSnapshotPtr();
	float time = globalRendering->lastFrameTime * (snapshot != nullptr ? snapshot->speedFactor : gs->speedFactor) * 0.003f;
	float speed = 1.0f;
	float size = 1.0f;

	auto& rb = RenderBuffer::GetTypedRenderBuffer<VA_TYPE_TC>();
	rb.AssertSubmission();

	auto& sh = rb.GetShader();
	sh.Enable();
	sh.SetUniform("alphaCtrl", 0.0f, 0.0f, 0.0f, 1.0f); // no test
	sh.Disable();

	for (int a = 0; a < 4; ++a) {
		perlinBlend[a] += time * speed;
		if (perlinBlend[a] > 1) {
			uint32_t temp = perlinBlendTex[a * 2];
			perlinBlendTex[a * 2    ] = perlinBlendTex[a * 2 + 1];
			perlinBlendTex[a * 2 + 1] = temp;

			GenerateNoiseTex(perlinBlendTex[a * 2 + 1]);
			perlinBlend[a] -= 1;
		}

		float tsize = 8.0f / size;

		if (a == 0)
			glDisable(GL_BLEND);

		for (int b = 0; b < 4; ++b)
			col[b] = int((1.0f - perlinBlend[a]) * 16 * size);

		glBindTexture(GL_TEXTURE_2D, perlinBlendTex[a * 2]);

		rb.AddQuadTriangles(
			{ ZeroVector, 0,         0, col },
			{   UpVector, 0,     tsize, col },
			{   XYVector, tsize, tsize, col },
			{  RgtVector, tsize,     0, col }
		);
		sh.Enable();
		rb.DrawElements(GL_TRIANGLES);
		sh.Disable();

		if (a == 0)
			glEnable(GL_BLEND);

		for (int b = 0; b < 4; ++b)
			col[b] = int(perlinBlend[a] * 16 * size);

		glBindTexture(GL_TEXTURE_2D, perlinBlendTex[a * 2 + 1]);

		rb.AddQuadTriangles(
			{ ZeroVector,     0,     0, col },
			{ UpVector  ,     0, tsize, col },
			{ XYVector  , tsize, tsize, col },
			{ RgtVector , tsize,     0, col }
		);
		sh.Enable();
		rb.DrawElements(GL_TRIANGLES);
		sh.Disable();

		speed *= 0.6f;
		size *= 2;
	}

	perlinFB.Unbind();
	globalRendering->LoadViewport();

	glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);

	glPopMatrix();
	glMatrixMode(GL_PROJECTION);
	glPopMatrix();

	glMatrixMode(GL_MODELVIEW);
}

void CProjectileDrawer::GenerateNoiseTex(uint32_t tex)
{
	RECOIL_DETAILED_TRACY_ZONE;
	std::array<unsigned char, 4 * perlinBlendTexSize * perlinBlendTexSize> mem;

	for (int a = 0; a < perlinBlendTexSize * perlinBlendTexSize; ++a) {
		const unsigned char rnd = int(std::max(0.0f, guRenderRNG.NextFloat() * 555.0f - 300.0f));

		mem[a * 4 + 0] = rnd;
		mem[a * 4 + 1] = rnd;
		mem[a * 4 + 2] = rnd;
		mem[a * 4 + 3] = rnd;
	}

	glBindTexture(GL_TEXTURE_2D, tex);
	glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, perlinBlendTexSize, perlinBlendTexSize, GL_RGBA, GL_UNSIGNED_BYTE, &mem[0]);
}



void CProjectileDrawer::RenderProjectileCreated(const CProjectile* p)
{
	RECOIL_DETAILED_TRACY_ZONE;
	{
		const_cast<CProjectile*>(p)->SetRenderIndex(renderProjectiles.size());
		renderProjectiles.push_back(const_cast<CProjectile*>(p));
	}

	if (p->model != nullptr)
		modelRenderers[MDL_TYPE(p)].AddObject(p);
}

void CProjectileDrawer::RenderProjectileDestroyed(const CProjectile* p)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto ri = p->GetRenderIndex();
	if (ri >= renderProjectiles.size()) {
		assert(false);
		return;
	}

	renderProjectiles[ri] = renderProjectiles.back();
	renderProjectiles[ri]->SetRenderIndex(ri);
	renderProjectiles.pop_back();

	if (p->model != nullptr)
		modelRenderers[MDL_TYPE(p)].DelObject(p);
}
