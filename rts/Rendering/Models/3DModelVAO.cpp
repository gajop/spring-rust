/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "3DModelVAO.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <iterator>
#include <utility>

#include "3DModel.hpp"
#include "3DModelPiece.hpp"
#include "IModelParser.h"
#include "ModelPieceBatch.h"
#include "Rendering/ModelsDataUploader.h"
#include "Sim/Units/Unit.h"
#include "Sim/Units/UnitDef.h"
#include "Sim/Features/Feature.h"

#include "System/Misc/TracyDefs.h"
#include "System/StringUtil.h"
#include "System/Config/ConfigHandler.h"
#include "System/Log/ILog.h"
#include "System/SimRenderBridge.h"

#include <cstdlib>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

CONFIG(int, ModelLodSkip)
	.defaultValue(0)
	.minimumValue(0)
	.maximumValue(8)
	.description("Leave this many of the finest levels of detail out of the GPU's model buffers. A level is a piece named <name>_lod<k> (level k); a piece <name> beside a <name>_lod2 is level 1. Where both <name> and <name>_lod1 are there, <name> is level 1 and <name>_lod<k> level k + 1. Read when a model loads: a game that leaves levels out must not draw them.");

CONFIG(bool, ModelDepthReuseVertices)
	.defaultValue(false)
	.description("Prepare an alternate index list for the built-in solid depth prepass. It shares vertices with exactly the same position across attribute seams. Read when each model loads.");

namespace {
thread_local bool useDepthIndices = false;

using PositionBits = std::array<uint32_t, 3>;

struct PositionHash {
	size_t operator()(const PositionBits& key) const {
		return uint64_t(key[0]) * 0x9e3779b185ebca87ull
			^ uint64_t(key[1]) * 0xc2b2ae3d27d4eb4full
			^ uint64_t(key[2]) * 0x165667b19e3779f9ull;
	}
};

std::vector<uint32_t> DepthRemap(const S3DModelPiece& piece)
{
	const auto& vertices = piece.GetVerticesVec();
	std::unordered_map<PositionBits, uint32_t, PositionHash> groups;
	groups.reserve(vertices.size());
	std::vector<uint32_t> remapping(vertices.size());
	for (size_t i = 0; i < vertices.size(); ++i) {
		const auto& p = vertices[i].pos;
		const PositionBits key = {std::bit_cast<uint32_t>(p.x), std::bit_cast<uint32_t>(p.y), std::bit_cast<uint32_t>(p.z)};
		remapping[i] = groups.try_emplace(key, static_cast<uint32_t>(i)).first->second;
	}
	// Limit the added indices to models with substantial duplication.
	if (groups.size() > vertices.size() * 3 / 4)
		return {};
	return remapping;
}

// Whether a piece is one of the finest `skip` levels of detail (see ModelLodSkip).
std::vector<bool> SkippedPieces(const S3DModel* model, int skip)
{
	std::vector<bool> skipped(model->pieceObjects.size(), false);
	if (skip <= 0)
		return skipped;
	std::unordered_set<std::string_view> names;
	for (const auto* piece: model->pieceObjects)
		names.insert(piece->name);
	for (size_t i = 0; i < model->pieceObjects.size(); ++i) {
		const std::string& name = model->pieceObjects[i]->name;
		int level = 0;
		if (const auto at = name.rfind("_lod"); at != std::string::npos && at + 4 < name.size()) {
			char* end = nullptr;
			const long parsed = std::strtol(name.c_str() + at + 4, &end, 10);
			if (end != nullptr && *end == '\0' && parsed >= 1) {
				// Beside a <name> and a <name>_lod1 the numbers count from the level after the finest.
				const std::string base = name.substr(0, at);
				level = int(parsed) + int(names.contains(base) && names.contains(base + "_lod1"));
			}
		}
		if (level == 0 && (names.contains(name + "_lod1") || names.contains(name + "_lod2")))
			level = 1;
		skipped[i] = level >= 1 && level <= skip;
	}
	return skipped;
}
}

ScopedDepthIndices::ScopedDepthIndices(bool enable)
	: previous(std::exchange(useDepthIndices, enable))
{}

ScopedDepthIndices::~ScopedDepthIndices() { useDepthIndices = previous; }

bool ScopedDepthIndices::Active() { return useDepthIndices; }


void S3DModelVAO::EnableAttribs(bool inst) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (!inst) {
		for (int i = 0; i <= 5; ++i) {
			glEnableVertexAttribArray(i);
			glVertexAttribDivisor(i, 0);
		}

		glVertexAttribPointer (0, 3, GL_FLOAT       , false, sizeof(SVertexData), (const void*)offsetof(SVertexData, pos         ));
		glVertexAttribPointer (1, 3, GL_FLOAT       , false, sizeof(SVertexData), (const void*)offsetof(SVertexData, normal      ));
		glVertexAttribPointer (2, 3, GL_FLOAT       , false, sizeof(SVertexData), (const void*)offsetof(SVertexData, sTangent    ));
		glVertexAttribPointer (3, 3, GL_FLOAT       , false, sizeof(SVertexData), (const void*)offsetof(SVertexData, tTangent    ));
		glVertexAttribPointer (4, 4, GL_FLOAT       , false, sizeof(SVertexData), (const void*)offsetof(SVertexData, texCoords[0]));
		glVertexAttribIPointer(5, 3, GL_UNSIGNED_INT,        sizeof(SVertexData), (const void*)offsetof(SVertexData, boneIDsLow  ));

		// last guaranteed slot, Lua VAOs on this buffer put their instance attribs from 6 up
		glEnableVertexAttribArray(15);
		glVertexAttribDivisor(15, 0);
		glVertexAttribPointer (15, 4, GL_UNSIGNED_BYTE, true , sizeof(SVertexData), (const void*)offsetof(SVertexData, color       ));
	}
	else {
		for (int i = 6; i <= 6; ++i) {
			glEnableVertexAttribArray(i);
			glVertexAttribDivisor(i, 1);
		}

		// covers all 4 uints of SInstanceData
		glVertexAttribIPointer(6, 4, GL_UNSIGNED_INT, sizeof(SInstanceData), (const void*)offsetof(SInstanceData, matOffset));
	}
}

void S3DModelVAO::DisableAttribs() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (int i = 0; i <= 6; ++i) {
		glDisableVertexAttribArray(i);
		glVertexAttribDivisor(i, 0);
	}

	glDisableVertexAttribArray(15);
}

S3DModelVAO::S3DModelVAO()
{
	RECOIL_DETAILED_TRACY_ZONE;
	indxData.reserve(INDX_SIZE0);

	vertVBO = VBO{ GL_ARRAY_BUFFER        , false };
	indxVBO = VBO{ GL_ELEMENT_ARRAY_BUFFER, false };
	instVBO = VBO{ GL_ARRAY_BUFFER        , false };

	//no better place to init it
	instVBO.Bind();
	instVBO.New(S3DModelVAO::INSTANCE_BUFFER_NUM_ELEMS * sizeof(SInstanceData), GL_STREAM_DRAW);
	instVBO.Unbind();
}

std::unique_ptr<S3DModelVAO> S3DModelVAO::instance = nullptr;

void S3DModelVAO::ProcessVertices(const S3DModel* model, int lodSkip)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(model);
	assert(model->loadStatus == S3DModel::LoadStatus::LOADING);

	if (const auto* root = model->GetRootPiece(); root->vertIndex != ~0u)
		return;

	// the pieces' own vertices go up (UploadVBOs), at the places given here: not copied first
	const auto skipped = SkippedPieces(model, lodSkip);
	for (size_t i = 0; i < model->pieceObjects.size(); ++i) {
		auto* modelPiece = model->pieceObjects[i];
		modelPiece->vertIndex = static_cast<uint32_t>(vertEnd);
		if (skipped[i]) {
			// a level left out: no vertices on the GPU, and no indices (below)
			modelPiece->ReleaseVertices();
			continue;
		}
		const size_t count = modelPiece->GetVerticesVec().size();
		if (count == 0)
			continue;
		vertPending.push_back({modelPiece, vertEnd});
		vertEnd += count;
	}
}

void S3DModelVAO::ProcessIndicies(S3DModel* model, int lodSkip)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(model);
	if (model->indxStart != ~0u)
		return;

	//models should know their index offset (in the GPU buffer: what went up before comes first)
	model->indxStart = static_cast<uint32_t>(indxBase + indxData.size());

	const auto skipped = SkippedPieces(model, lodSkip);
	for (size_t i = 0; i < model->pieceObjects.size(); ++i) {
		auto* modelPiece = model->pieceObjects[i];
		if (!modelPiece->HasGeometryData() || skipped[i]) {
			modelPiece->indxStart = static_cast<uint32_t>(indxBase + indxData.size());
			modelPiece->indxCount = 0;
			continue;
		}

		const auto& modelPieceIndcs = modelPiece->GetIndicesVec();
		indxData.insert(indxData.end(), modelPieceIndcs.begin(), modelPieceIndcs.end()); //append

		const auto endIdx = indxData.end();
		const auto begIdx = endIdx - modelPieceIndcs.size();

		std::for_each(begIdx, endIdx, [offset = modelPiece->vertIndex](uint32_t& indx) { indx += offset; }); // add per piece vertex offset to indices

		//model pieces should know their index offset
		modelPiece->indxStart = static_cast<uint32_t>(indxBase + std::distance(indxData.begin(), begIdx));

		//model pieces should know their index count
		modelPiece->indxCount = static_cast<uint32_t>(modelPieceIndcs.size());
	}
	//models should know their index count
	model->indxCount = static_cast<uint32_t>(indxBase + indxData.size() - model->indxStart);

	//add shatter indices to the end of indxData
	for (size_t i = 0; i < model->pieceObjects.size(); ++i) {
		const auto* modelPiece = model->pieceObjects[i];
		if (!modelPiece->HasGeometryData() || skipped[i])
			continue;

		const auto& mdlPcsShatIndcs = modelPiece->GetShatterIndicesVec();

		indxData.insert(indxData.end(), mdlPcsShatIndcs.begin(), mdlPcsShatIndcs.end()); //append

		const auto endIdx = indxData.end();
		const auto begIdx = endIdx - mdlPcsShatIndcs.size();

		std::for_each(begIdx, endIdx, [offset = modelPiece->vertIndex](uint32_t& indx) { indx += offset; }); // add per piece vertex offset to indices
	}

	if (!configHandler->GetBool("ModelDepthReuseVertices"))
		return;
	for (auto* piece: model->pieceObjects) {
		if (piece->indxCount < 192)
			continue;
		const auto& indices = piece->GetIndicesVec();
		const size_t vertices = piece->GetVerticesVec().size();
		if (std::any_of(indices.begin(), indices.end(), [vertices](uint32_t index) { return index >= vertices; }))
			continue;
		const auto remapping = DepthRemap(*piece);
		if (remapping.empty())
			continue;
		piece->depthIndexStart = static_cast<uint32_t>(indxBase + indxData.size());
		for (const uint32_t index: indices)
			indxData.push_back(remapping[index] + piece->vertIndex);
	}
}

void S3DModelVAO::CreateVAO()
{
	RECOIL_DETAILED_TRACY_ZONE;
	vao = VAO{};
	vao.Bind();

	vertVBO.Bind();
	indxVBO.Bind();
	EnableAttribs(false); // vertex attribs
	vertVBO.Unbind();

	instVBO.Bind();
	EnableAttribs(true); // instance attribs

	vao.Unbind();
	DisableAttribs();

	indxVBO.Unbind();
	instVBO.Unbind();
	ModelPieceBatch::ModelBuffersChanged();
}

// Model buffers are sparse where the driver can (GL_ARB_sparse_buffer): the address space for every model
// a game can hold is reserved once and memory is committed a page at a time as models go up, so a model
// uploaded mid-game costs its own pages. Resizing a regular buffer copies it into a new one and holds both
// for the copy, so each 8 MiB step of growth peaked at the buffer's whole size above its steady state.
CONFIG(bool, ModelBufferSparse)
	.defaultValue(true)
	.description("Reserve the model vertex and index buffers as sparse (virtual) storage and commit memory as models upload, instead of regrowing them in 8 MiB steps that copy the whole buffer.");

static constexpr size_t SPARSE_VERT_BYTES = size_t(2) << 30;
static constexpr size_t SPARSE_INDX_BYTES = size_t(1) << 30;

#ifndef HEADLESS
// Makes `vbo` hold at least `usedBytes`. A buffer that is not yet there is made sparse when it can be;
// `reinitVAO` says the buffer's id changed.
static void GrowModelVBO(VBO& vbo, size_t usedBytes, size_t sparseBytes, bool& reinitVAO, bool& sparseFailed)
{
	static constexpr size_t MEM_STEP = 8 * 1024 * 1024;

	if (!sparseFailed && vbo.GetSize() == 0 && VBO::SparseSupported() && configHandler->GetBool("ModelBufferSparse")) {
		if (vbo.NewSparse(sparseBytes))
			reinitVAO = true;
		else
			sparseFailed = true;
	}

	if (vbo.IsSparse()) {
		if (!vbo.CommitSparse(usedBytes)) {
			// out of address space or memory: leave what is committed and say so once
			LOG_L(L_ERROR, "[S3DModelVAO::%s] cannot commit %u bytes of a sparse model buffer", __func__, static_cast<uint32_t>(usedBytes));
		}
		return;
	}

	// sized to the models loaded (8 MiB steps), not to the CPU-side reservation: a game that
	// loads only its match's models keeps that much on the GPU
	const size_t reqSize = AlignUp(usedBytes, MEM_STEP);
	reinitVAO |= (reqSize > vbo.GetSize());
	vbo.Resize(reqSize, GL_STATIC_DRAW); //noop if size hasn't changed, will copy data if changed
}
#endif

// After a model's indices are in the GPU buffer, nothing reads their CPU copy (offset to the
// model's place in the buffer): it is dropped, so main memory does not hold every model's indices
// twice. Vertices have no such copy: the pieces' own go up, and are released there.
template<typename T>
static void DropUploaded(std::vector<T>& data, size_t keepCapacity)
{
	data.clear();
	// a burst at load time grows far past what a model loaded in a match needs: give it back
	if (data.capacity() > keepCapacity) {
		std::vector<T>().swap(data);
		data.reserve(keepCapacity);
	}
}

#ifdef HEADLESS
// Nothing draws: a buffer here is ordinary memory, which held every model a second time and was
// copied whole whenever a model met in a match made it grow. The models' places and counts are kept as
// ever; reading the buffers back fails.
void S3DModelVAO::UploadVBOs()
{
	RECOIL_DETAILED_TRACY_ZONE;
	for (const auto& [piece, at]: vertPending)
		piece->ReleaseVertices();

	vertPending.clear();
	vertUploadSize = vertEnd;
	indxBase += indxData.size();
	indxUploadSize = indxBase;
	DropUploaded(indxData, INDX_SIZE0);

	if (vao.GetIdRaw() == 0)
		CreateVAO();
}
#else
void S3DModelVAO::UploadVBOs()
{
	RECOIL_DETAILED_TRACY_ZONE;
	bool reinitVAO = (vao.GetIdRaw() == 0);
	static bool sparseFailed = false;

	if (!vertPending.empty()) {
		vertVBO.Bind();
		GrowModelVBO(vertVBO, vertEnd * sizeof(SVertexData), SPARSE_VERT_BYTES, reinitVAO, sparseFailed);
		for (const auto& [piece, at]: vertPending) {
			const auto& verts = piece->GetVerticesVec();
			vertVBO.SetBufferSubData(at * sizeof(SVertexData), verts.size() * sizeof(SVertexData), verts.data());
			piece->ReleaseVertices();
		}
		vertVBO.Unbind();
		vertPending.clear();
		vertUploadSize = vertEnd;
	}

	if (!indxData.empty()) {
		indxVBO.Bind();
		GrowModelVBO(indxVBO, (indxBase + indxData.size()) * sizeof(uint32_t), SPARSE_INDX_BYTES, reinitVAO, sparseFailed);
		indxVBO.SetBufferSubData(indxBase * sizeof(uint32_t), indxData.size() * sizeof(uint32_t), indxData.data());
		indxVBO.Unbind();
		indxBase += indxData.size();
		indxUploadSize = indxBase;
		DropUploaded(indxData, INDX_SIZE0);
	}

	if (reinitVAO)
		CreateVAO();

	// names the model buffers in GL debuggers and `debuginfo gpumemory`
	if (glObjectLabel != nullptr) {
		glObjectLabel(GL_BUFFER, vertVBO.GetId(), -1, vertVBO.IsSparse() ? "models: vertices (sparse)" : "models: vertices");
		glObjectLabel(GL_BUFFER, indxVBO.GetId(), -1, indxVBO.IsSparse() ? "models: indices (sparse)" : "models: indices");
	}
}
#endif

void S3DModelVAO::Init()
{
	RECOIL_DETAILED_TRACY_ZONE;
	Kill();
	instance = std::make_unique<S3DModelVAO>();
}

void S3DModelVAO::Kill()
{
	RECOIL_DETAILED_TRACY_ZONE;
	ModelPieceBatch::Kill();
	instance = nullptr;
}

void S3DModelVAO::Bind() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(vao.GetIdRaw() > 0);
	vao.Bind();
}

void S3DModelVAO::Unbind() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(vao.GetIdRaw() > 0);
	vao.Unbind();
}

void S3DModelVAO::BindLegacyVertexAttribsAndVBOs() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	vertVBO.Bind();
	indxVBO.Bind();

	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, sizeof(SVertexData), vertVBO.GetPtr(offsetof(SVertexData, pos)));

	glEnableClientState(GL_NORMAL_ARRAY);
	glNormalPointer(GL_FLOAT, sizeof(SVertexData), vertVBO.GetPtr(offsetof(SVertexData, normal)));

	glClientActiveTexture(GL_TEXTURE0);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, sizeof(SVertexData), vertVBO.GetPtr(offsetof(SVertexData, texCoords[0])));

	glClientActiveTexture(GL_TEXTURE1);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, sizeof(SVertexData), vertVBO.GetPtr(offsetof(SVertexData, texCoords[1])));

	glClientActiveTexture(GL_TEXTURE5);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(3, GL_FLOAT, sizeof(SVertexData), vertVBO.GetPtr(offsetof(SVertexData, sTangent)));

	glClientActiveTexture(GL_TEXTURE6);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(3, GL_FLOAT, sizeof(SVertexData), vertVBO.GetPtr(offsetof(SVertexData, tTangent)));
}

void S3DModelVAO::UnbindLegacyVertexAttribsAndVBOs() const
{
	RECOIL_DETAILED_TRACY_ZONE;
	glClientActiveTexture(GL_TEXTURE6);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);

	glClientActiveTexture(GL_TEXTURE5);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);

	glClientActiveTexture(GL_TEXTURE1);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);

	glClientActiveTexture(GL_TEXTURE0);
	glDisableClientState(GL_TEXTURE_COORD_ARRAY);

	glDisableClientState(GL_VERTEX_ARRAY);
	glDisableClientState(GL_NORMAL_ARRAY);

	indxVBO.Unbind();
	vertVBO.Unbind();
}

void S3DModelVAO::DrawElements(GLenum prim, uint32_t vboIndxStart, uint32_t vboIndxCount) const
{
	RECOIL_DETAILED_TRACY_ZONE;
	RenderProfile::AddDraw(prim, vboIndxCount);
	glDrawElements(prim, vboIndxCount, GL_UNSIGNED_INT, indxVBO.GetPtr(vboIndxStart * sizeof(uint32_t)));
}

bool S3DModelVAO::EmplaceInstance(uint32_t indexStart, uint32_t indexCount, uint32_t traIndex, uint16_t paletteIndex, uint16_t numPieces, uint32_t uniIndex, uint32_t bposeIndex)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (traIndex == TransformsMemStorage::INVALID_INDEX || bposeIndex == TransformsMemStorage::INVALID_INDEX)
		return false;

	modelDataToInstance[SIndexAndCount{ indexStart, indexCount }].instances.emplace_back(SInstanceData(
		traIndex,
		paletteIndex,
		numPieces,
		uniIndex,
		bposeIndex
	));

	return true;
}

template<typename TObj>
bool S3DModelVAO::AddToSubmissionImpl(const TObj* obj, uint32_t indexStart, uint32_t indexCount, uint16_t paletteIndex)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto traIndex = transformsUploader.GetElemOffset(obj);
	const auto uniIndex = modelUniformsStorage.GetObjOffset(obj); //doesn't need to exist for defs and models. Don't check for validity

	uint16_t numPieces = 0;
	size_t bposeIndex = 0;
	if constexpr (std::is_same<TObj, S3DModel>::value) {
		numPieces = static_cast<uint16_t>(obj->numPieces);
		bposeIndex = transformsUploader.GetElemOffset(obj);
	}
	else {
		numPieces = static_cast<uint16_t>(obj->model->numPieces);
		bposeIndex = transformsUploader.GetElemOffset(obj->model);
	}

	const bool queued = EmplaceInstance(
		indexStart, indexCount,
		static_cast<uint32_t>(traIndex),
		paletteIndex,
		numPieces,
		static_cast<uint32_t>(uniIndex),
		static_cast<uint32_t>(bposeIndex)
	);
	if constexpr (std::is_same_v<TObj, CUnit> || std::is_same_v<TObj, CFeature>) {
		if (queued && RenderProfile::currentWork != nullptr) {
			constexpr auto kind = std::is_same_v<TObj, CUnit> ? RenderProfile::ModelKind::Unit : RenderProfile::ModelKind::Feature;
			modelDataToInstance.at(SIndexAndCount{indexStart, indexCount}).profiledModels.push_back({obj->id, kind});
		}
	}
	return queued;
}

bool S3DModelVAO::AddToSubmission(const S3DModel* model, uint16_t paletteIndex)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(model);

	return AddToSubmissionImpl(model, model->indxStart, model->indxCount, paletteIndex);
}

bool S3DModelVAO::AddToSubmission(const CUnit* unit)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unit);

	const S3DModel* model = unit->model;
	assert(model);

	const auto palette = SimRenderBridge::RenderSnapshotPtr() != nullptr
		? SimRenderBridge::GetRenderUnitPaletteIndex(unit->id, unit->paletteIndex)
		: unit->paletteIndex;
	return AddToSubmissionImpl(unit, model->indxStart, model->indxCount, palette);
}

bool S3DModelVAO::AddToSubmission(const CFeature* feature)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(feature);

	const S3DModel* model = feature->model;
	assert(model);

	const auto palette = SimRenderBridge::RenderSnapshotPtr() != nullptr
		? SimRenderBridge::GetRenderFeaturePaletteIndex(feature->id, feature->paletteIndex)
		: feature->paletteIndex;
	return AddToSubmissionImpl(feature, model->indxStart, model->indxCount, palette);
}

bool S3DModelVAO::AddToSubmission(const UnitDef* unitDef, uint16_t paletteIndex)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unitDef);

	const S3DModel* model = unitDef->model;
	assert(model);

	return AddToSubmissionImpl(unitDef, model->indxStart, model->indxCount, paletteIndex);
}

bool S3DModelVAO::AddSnapshotInstance(const S3DModel* model, uint32_t transform, uint32_t uniforms,
	uint32_t bindPose, uint16_t paletteIndex, bool feature, int id)
{
	const auto index = model->indxStart;
	const auto count = model->indxCount;
	if (!EmplaceInstance(index, count, transform, paletteIndex, static_cast<uint16_t>(model->numPieces), uniforms, bindPose))
		return false;

	if (RenderProfile::currentWork != nullptr) {
		const auto kind = feature ? RenderProfile::ModelKind::Feature : RenderProfile::ModelKind::Unit;
		modelDataToInstance.at(SIndexAndCount{index, count}).profiledModels.push_back({id, kind});
	}
	return true;
}

bool S3DModelVAO::AddStaticSnapshotInstance(const S3DModel* model, uint32_t transform,
	uint32_t uniforms, uint32_t bindPose, uint16_t paletteIndex)
{
	return EmplaceInstance(model->indxStart, model->indxCount, transform, paletteIndex,
		static_cast<uint16_t>(model->numPieces), uniforms, bindPose);
}

bool S3DModelVAO::AddStaticInstance(const S3DModel* model, uint32_t worldTransformOffset, uint16_t paletteIndex)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(model);

	// the world transform is the caller-supplied slot; pieces are read from the model bind pose
	return EmplaceInstance(
		model->indxStart, model->indxCount,
		worldTransformOffset,
		paletteIndex,
		static_cast<uint16_t>(model->numPieces),
		static_cast<uint32_t>(modelUniformsStorage.GetObjOffset(model)),
		static_cast<uint32_t>(transformsUploader.GetElemOffset(model))
	);
}


void S3DModelVAO::Submit(GLenum mode, bool bindUnbind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	static std::vector<SDrawElementsIndirectCommand> submitCmds;
	submitCmds.clear();

	batchedBaseInstance = 0u;

	static std::vector<SInstanceData> allRenderModelData;
	allRenderModelData.reserve(INSTANCE_BUFFER_NUM_BATCHED);
	allRenderModelData.clear();

	auto* work = RenderProfile::currentWork;
	for (const auto& [indxCount, batch] : modelDataToInstance) {
		const auto& renderModelData = batch.instances;
		if (allRenderModelData.size() + renderModelData.size() >= INSTANCE_BUFFER_NUM_BATCHED)
			continue;

		SDrawElementsIndirectCommand scmd{
			indxCount.count,
			static_cast<uint32_t>(renderModelData.size()),
			indxCount.index,
			0u,
			batchedBaseInstance
		};

		submitCmds.emplace_back(scmd);
		if (work != nullptr) {
			work->triangles += RenderProfile::Triangles(mode, indxCount.count) * scmd.instanceCount;
			if (indxCount.count != 0) {
				for (const auto& model : batch.profiledModels)
					RenderProfile::AddModel(model.kind, model.id, 0);
			}
		}

		allRenderModelData.insert(allRenderModelData.end(), renderModelData.cbegin(), renderModelData.cend());
		batchedBaseInstance += renderModelData.size();
	}

	if (submitCmds.empty())
		return;

	instVBO.Bind();
	instVBO.SetBufferSubData(allRenderModelData);
	instVBO.Unbind();

	if (bindUnbind)
		Bind();

	if (work != nullptr) {
		++work->drawCalls;
		work->drawCommands += submitCmds.size();
	}
	glMultiDrawElementsIndirect(mode, GL_UNSIGNED_INT, submitCmds.data(), submitCmds.size(), sizeof(SDrawElementsIndirectCommand));

	if (bindUnbind)
		Unbind();

	modelDataToInstance.clear();
}

template<typename TObj>
bool S3DModelVAO::SubmitImmediatelyImpl(const TObj* obj, uint32_t indexStart, uint32_t indexCount, uint16_t paletteIndex, GLenum mode, bool bindUnbind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	std::size_t traIndex = transformsUploader.GetElemOffset(obj);
	if (traIndex == TransformsMemStorage::INVALID_INDEX)
		return false;

	const auto uniIndex = modelUniformsStorage.GetObjOffset(obj); //doesn't need to exist for defs. Don't check for validity

	uint16_t numPieces = 0;
	size_t bposeIndex = 0;
	if constexpr (std::is_same<TObj, S3DModel>::value) {
		numPieces = static_cast<uint16_t>(obj->numPieces);
		bposeIndex = transformsUploader.GetElemOffset(obj);
	}
	else {
		numPieces = static_cast<uint16_t>(obj->model->numPieces);
		bposeIndex = transformsUploader.GetElemOffset(obj->model);
	}

	SInstanceData instanceData(static_cast<uint32_t>(traIndex), paletteIndex, numPieces, uniIndex, bposeIndex);
	const uint32_t immediateBaseInstanceAbs = INSTANCE_BUFFER_NUM_BATCHED + immediateBaseInstance;

	static SDrawElementsIndirectCommand scmd;
	scmd = {
		indexCount,
		1,
		indexStart,
		0u,
		immediateBaseInstanceAbs
	};

	instVBO.Bind();
	instVBO.SetBufferSubData(immediateBaseInstanceAbs * sizeof(SInstanceData), sizeof(SInstanceData), &instanceData);
	instVBO.Unbind();

	immediateBaseInstance = (immediateBaseInstance + 1) % INSTANCE_BUFFER_NUM_IMMEDIATE;

	if (bindUnbind)
		Bind();

	// As of 01.05.2023 AMD Windows drivers do not support baseInstance field of SDrawElementsIndirectCommand
	// therefore can't use glDrawElementsIndirect
	// At the same time AMD Windows drivers sometimes crash on glDrawElementsInstancedBaseInstance
	// can't use it either
	// Revert to glMultiDrawElementsIndirect as it works reliably

	if (RenderProfile::currentWork != nullptr) {
		RenderProfile::AddDraw(mode, indexCount);
		if constexpr (std::is_same_v<TObj, CUnit> || std::is_same_v<TObj, CFeature>) {
			constexpr auto kind = std::is_same_v<TObj, CUnit> ? RenderProfile::ModelKind::Unit : RenderProfile::ModelKind::Feature;
			if (indexCount != 0)
				RenderProfile::AddModel(kind, obj->id, 0);
		}
	}
	glMultiDrawElementsIndirect(mode, GL_UNSIGNED_INT, &scmd, 1u, sizeof(SDrawElementsIndirectCommand));

	if (bindUnbind)
		Unbind();

	return true;
}

bool S3DModelVAO::SubmitPieceImmediately(const S3DModel* model, const S3DModelPiece& piece, uint16_t paletteIndex)
{
	return SubmitImmediatelyImpl(model, piece.indxStart, piece.indxCount, paletteIndex, GL_TRIANGLES, false);
}

bool S3DModelVAO::SubmitImmediately(const S3DModel* model, uint16_t paletteIndex, GLenum mode, bool bindUnbind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(model);
	return SubmitImmediatelyImpl(model, model->indxStart, model->indxCount, paletteIndex, mode, bindUnbind);
}

bool S3DModelVAO::SubmitImmediately(const CUnit* unit, const GLenum mode, bool bindUnbind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unit);

	const S3DModel* model = unit->model;
	assert(model);

	const auto palette = SimRenderBridge::RenderSnapshotPtr() != nullptr
		? SimRenderBridge::GetRenderUnitPaletteIndex(unit->id, unit->paletteIndex)
		: unit->paletteIndex;
	return SubmitImmediatelyImpl(unit, model->indxStart, model->indxCount, palette, mode, bindUnbind);
}

bool S3DModelVAO::SubmitImmediately(const CFeature* feature, GLenum mode, bool bindUnbind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(feature);

	const S3DModel* model = feature->model;
	assert(model);

	const auto palette = SimRenderBridge::RenderSnapshotPtr() != nullptr
		? SimRenderBridge::GetRenderFeaturePaletteIndex(feature->id, feature->paletteIndex)
		: feature->paletteIndex;
	return SubmitImmediatelyImpl(feature, model->indxStart, model->indxCount, palette, mode, bindUnbind);
}

bool S3DModelVAO::SubmitImmediately(const UnitDef* unitDef, int teamID, GLenum mode, bool bindUnbind)
{
	RECOIL_DETAILED_TRACY_ZONE;
	assert(unitDef);

	const S3DModel* model = unitDef->model;
	assert(model);

	return SubmitImmediatelyImpl(unitDef, model->indxStart, model->indxCount, static_cast<uint16_t>(teamID), mode, bindUnbind);
}
