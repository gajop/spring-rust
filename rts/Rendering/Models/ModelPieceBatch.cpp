/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ModelPieceBatch.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "3DModel.hpp"
#include "3DModelPiece.hpp"
#include "3DModelVAO.hpp"
#include "Rendering/GlobalRendering.h"
#include "Rendering/RenderProfile.h"
#include "Rendering/Shaders/Shader.h"
#include "System/Log/ILog.h"
#include "System/Misc/TracyDefs.h"
#include "System/simd_compat.h"

namespace {
	enum Attrib : uint32_t {
		VERTEX_POS        = 0,
		VERTEX_NORMAL     = 1,
		VERTEX_TANGENT    = 2,
		VERTEX_BITANGENT  = 3,
		VERTEX_TEXCOORDS  = 4,
		INSTANCE_MATRIX   = 6, // to 9
		INSTANCE_COLOR    = 10,
		INSTANCE_DATA     = 11,
	};

	// Non-colliding generic attribute slots for OpenGL compatibility shaders that read
	// gl_Vertex (0), gl_Normal (2), gl_MultiTexCoord0 (8), gl_MultiTexCoord1 (9),
	// gl_MultiTexCoord5 (13), gl_MultiTexCoord6 (14).
	enum CompatAttrib : uint32_t {
		COMPAT_INSTANCE_MATRIX = 4, // to 7
		COMPAT_INSTANCE_COLOR  = 10,
		COMPAT_INSTANCE_DATA   = 11,
	};

	// A few frames of a large battle. The storage is renewed when it is used up, so the
	// driver never waits for draws that still read it.
	constexpr size_t MIN_CAPACITY = 1 << 15;

	std::unique_ptr<ModelPieceBatch> instance;

	// the order the driver adds up in: (x + y) + (z + w), else ((x + y) + z) + w
	bool addInPairs = true;

	template<bool PAIRS>
	CMatrix44f Multiply(const CMatrix44f& parent, const CMatrix44f& child)
	{
		const __m128 p0 = _mm_loadu_ps(&parent.m[0]);
		const __m128 p1 = _mm_loadu_ps(&parent.m[4]);
		const __m128 p2 = _mm_loadu_ps(&parent.m[8]);
		const __m128 p3 = _mm_loadu_ps(&parent.m[12]);

		CMatrix44f result;
		for (int column = 0; column < 16; column += 4) {
			const float* c = &child.m[column];
			const __m128 xy = _mm_add_ps(_mm_mul_ps(p0, _mm_set1_ps(c[0])), _mm_mul_ps(p1, _mm_set1_ps(c[1])));
			const __m128 z = _mm_mul_ps(p2, _mm_set1_ps(c[2]));
			const __m128 w = _mm_mul_ps(p3, _mm_set1_ps(c[3]));
			_mm_storeu_ps(&result.m[column], PAIRS ? _mm_add_ps(xy, _mm_add_ps(z, w)) : _mm_add_ps(_mm_add_ps(xy, z), w));
		}
		return result;
	}
}

ModelPieceBatch& ModelPieceBatch::GetInstance()
{
	if (instance == nullptr)
		instance = std::make_unique<ModelPieceBatch>();
	return *instance;
}

void ModelPieceBatch::Kill() { instance = nullptr; }

bool ModelPieceBatch::Supported()
{
	static const bool supported = [] {
		if (globalRendering->forceDisableGL4)
			return false;
		if (!GLAD_GL_ARB_multi_draw_indirect || !GLAD_GL_ARB_base_instance || !GLAD_GL_ARB_instanced_arrays || !GLAD_GL_ARB_vertex_array_object)
			return false;
		if (!PlacesAsDriver())
			LOG("[ModelPieceBatch] the driver multiplies matrices in an unknown order: model pieces are drawn one by one");
		return PlacesAsDriver();
	}();
	return supported;
}

bool ModelPieceBatch::PlacesAsDriver()
{
	static const bool matches = [] {
		bool pairsMatch = true;
		bool rowMatches = true;

		glPushAttrib(GL_TRANSFORM_BIT);
		glMatrixMode(GL_MODELVIEW);
		glPushMatrix();
		// affine matrices with the magnitudes of a map's coordinates
		float seed = 0.0f;
		const auto next = [&seed] {
			CMatrix44f m;
			for (int i = 0; i < 12; ++i)
				m.m[i] = (i % 4 == 3) ? 0.0f : std::sin(seed += 1.7f);
			for (int i = 12; i < 15; ++i)
				m.m[i] = std::sin(seed += 1.7f) * 8000.0f;
			return m;
		};
		for (int n = 0; n < 64; ++n) {
			const CMatrix44f parent = next();
			const CMatrix44f child = next();
			CMatrix44f driver;
			glLoadMatrixf(parent);
			glMultMatrixf(child);
			glGetFloatv(GL_MODELVIEW_MATRIX, driver);
			const auto equals = [&driver](const CMatrix44f& m) { return std::equal(&m.m[0], &m.m[0] + 16, &driver.m[0]); };
			pairsMatch = pairsMatch && equals(Multiply<true>(parent, child));
			rowMatches = rowMatches && equals(Multiply<false>(parent, child));
		}
		glPopMatrix();
		glPopAttrib();

		addInPairs = pairsMatch;
		return pairsMatch || rowMatches;
	}();
	return matches;
}

CMatrix44f ModelPieceBatch::Place(const CMatrix44f& parent, const CMatrix44f& child)
{
	return addInPairs ? Multiply<true>(parent, child) : Multiply<false>(parent, child);
}

void ModelPieceBatch::BindAttribs(Shader::IProgramObject* program)
{
	program->BindAttribLocation("vertexPos", VERTEX_POS);
	program->BindAttribLocation("vertexNormal", VERTEX_NORMAL);
	program->BindAttribLocation("vertexTangent", VERTEX_TANGENT);
	program->BindAttribLocation("vertexBitangent", VERTEX_BITANGENT);
	program->BindAttribLocation("vertexTexCoords", VERTEX_TEXCOORDS);
	program->BindAttribLocation("instanceMatrix", INSTANCE_MATRIX);
	program->BindAttribLocation("instanceColor", INSTANCE_COLOR);
	program->BindAttribLocation("instanceData", INSTANCE_DATA);
}

static bool SourcesKnowBatches(const Shader::IProgramObject* program)
{
	const auto& sources = program->GetAttachedShaderObjs();
	return std::all_of(sources.begin(), sources.end(), [](const Shader::IShaderObject* source) {
		return source->GetText().find("MODEL_PIECE_BATCH") != std::string::npos;
	});
}

bool ModelPieceBatch::KnownTo(const Shader::IProgramObject* program)
{
	for (Shader::IShaderObject* source : program->GetAttachedShaderObjs())
		source->ReloadFromDisk();
	return SourcesKnowBatches(program);
}

bool ModelPieceBatch::Accepts(const Shader::IProgramObject* program)
{
	if (program == nullptr || !program->IsValid())
		return false;
	if (!program->acceptsPieceBatch.has_value()) {
		const GLuint id = program->GetObjID();
		program->acceptsPieceBatch = SourcesKnowBatches(program) &&
			glGetAttribLocation(id, "vertexPos") == VERTEX_POS && glGetAttribLocation(id, "instanceMatrix") == INSTANCE_MATRIX;
	}
	return *program->acceptsPieceBatch;
}

bool ModelPieceBatch::AcceptsCustom(unsigned int openglID, int& outModeLoc, int& outDataLoc)
{
	outModeLoc = -1;
	outDataLoc = -1;
	if (!Supported() || openglID == 0)
		return false;
	const GLint modeLoc = glGetUniformLocation(openglID, "recoilModelPieceBatch");
	if (modeLoc < 0)
		return false;
	if (glGetAttribLocation(openglID, "recoilInstanceMatrix") != static_cast<GLint>(COMPAT_INSTANCE_MATRIX))
		return false;
	const GLint colorAttr = glGetAttribLocation(openglID, "recoilInstanceColor");
	if (colorAttr >= 0 && colorAttr != static_cast<GLint>(COMPAT_INSTANCE_COLOR))
		return false;
	const GLint dataAttr = glGetAttribLocation(openglID, "recoilInstanceDataAttr");
	if (dataAttr >= 0 && dataAttr != static_cast<GLint>(COMPAT_INSTANCE_DATA))
		return false;
	outModeLoc = modeLoc;
	outDataLoc = glGetUniformLocation(openglID, "recoilInstanceData");
	return true;
}

bool ModelPieceBatch::IsCurrent(unsigned int program)
{
	GLint current = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &current);
	return static_cast<unsigned int>(current) == program;
}

void ModelPieceBatch::ModelBuffersChanged()
{
	if (instance != nullptr) {
		instance->vao = VAO{};
		instance->compatVao = VAO{};
	}
}

bool ModelPieceBatch::Add(const S3DModelPiece& piece, const CMatrix44f& matrix, const float4& color)
{
	const uint32_t count = piece.indxCount;
	if (count == 0 || count == ~0u)
		return false;
	const uint32_t start = (piece.depthIndexStart != ~0u && ScopedDepthIndices::Active())
		? piece.depthIndexStart : piece.indxStart;

	if (!commands.empty() && commands.back().firstIndex == start && commands.back().indexCount == count) {
		++commands.back().instanceCount;
	} else {
		commands.emplace_back(count, 1u, start, 0u, static_cast<uint32_t>(instances.size()));
	}
	Instance& added = instances.emplace_back();
	std::copy_n(&matrix.m[0], added.matrix.size(), added.matrix.begin());
	added.color = {color.x, color.y, color.z, color.w};
	return true;
}

bool ModelPieceBatch::AddCustom(const S3DModelPiece& piece, const CMatrix44f& matrix, const float4& color, const float4& data)
{
	const uint32_t count = piece.indxCount;
	if (count == 0 || count == ~0u)
		return false;
	const uint32_t start = (piece.depthIndexStart != ~0u && ScopedDepthIndices::Active())
		? piece.depthIndexStart : piece.indxStart;

	if (!commands.empty() && commands.back().firstIndex == start && commands.back().indexCount == count) {
		++commands.back().instanceCount;
	} else {
		commands.emplace_back(count, 1u, start, 0u, static_cast<uint32_t>(customInstances.size()));
	}
	CustomInstance& added = customInstances.emplace_back();
	std::copy_n(&matrix.m[0], added.matrix.size(), added.matrix.begin());
	added.color = {color.x, color.y, color.z, color.w};
	added.data = {data.x, data.y, data.z, data.w};
	return true;
}

void ModelPieceBatch::AddStatic(const S3DModel& model, const CMatrix44f& matrix, const float4& color)
{
	for (const S3DModelPiece* piece : model.pieceObjects) {
		if (piece->HasGeometryData())
			Add(*piece, Place(matrix, piece->bposeTransform.ToMatrix()), color);
	}
}

void ModelPieceBatch::CreateVAO()
{
	const auto& models = S3DModelVAO::GetInstance();
	vao = VAO{};
	vao.Bind();
	models.GetVertVBO()->Bind();
	models.GetIndxVBO()->Bind();
	const auto vertexAttrib = [](uint32_t index, int size, size_t offset) {
		glEnableVertexAttribArray(index);
		glVertexAttribDivisor(index, 0);
		glVertexAttribPointer(index, size, GL_FLOAT, false, sizeof(SVertexData), reinterpret_cast<const void*>(offset));
	};
	vertexAttrib(VERTEX_POS, 3, offsetof(SVertexData, pos));
	vertexAttrib(VERTEX_NORMAL, 3, offsetof(SVertexData, normal));
	vertexAttrib(VERTEX_TANGENT, 3, offsetof(SVertexData, sTangent));
	vertexAttrib(VERTEX_BITANGENT, 3, offsetof(SVertexData, tTangent));
	vertexAttrib(VERTEX_TEXCOORDS, 4, offsetof(SVertexData, texCoords[0]));
	models.GetVertVBO()->Unbind();

	instanceVBO.Bind();
	const auto instanceAttrib = [](uint32_t index, size_t offset) {
		glEnableVertexAttribArray(index);
		glVertexAttribDivisor(index, 1);
		glVertexAttribPointer(index, 4, GL_FLOAT, false, sizeof(Instance), reinterpret_cast<const void*>(offset));
	};
	for (uint32_t column = 0; column < 4; ++column)
		instanceAttrib(INSTANCE_MATRIX + column, offsetof(Instance, matrix) + column * 4 * sizeof(float));
	instanceAttrib(INSTANCE_COLOR, offsetof(Instance, color));
	instanceVBO.Unbind();

	vao.Unbind();
	models.GetIndxVBO()->Unbind();
}

void ModelPieceBatch::CreateCompatVAO()
{
	const auto& models = S3DModelVAO::GetInstance();
	compatVao = VAO{};
	compatVao.Bind();
	models.GetVertVBO()->Bind();
	models.GetIndxVBO()->Bind();

	glEnableClientState(GL_VERTEX_ARRAY);
	glVertexPointer(3, GL_FLOAT, sizeof(SVertexData), reinterpret_cast<const void*>(offsetof(SVertexData, pos)));

	glEnableClientState(GL_NORMAL_ARRAY);
	glNormalPointer(GL_FLOAT, sizeof(SVertexData), reinterpret_cast<const void*>(offsetof(SVertexData, normal)));

	glClientActiveTexture(GL_TEXTURE0);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, sizeof(SVertexData), reinterpret_cast<const void*>(offsetof(SVertexData, texCoords[0])));

	glClientActiveTexture(GL_TEXTURE1);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(2, GL_FLOAT, sizeof(SVertexData), reinterpret_cast<const void*>(offsetof(SVertexData, texCoords[1])));

	glClientActiveTexture(GL_TEXTURE5);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(3, GL_FLOAT, sizeof(SVertexData), reinterpret_cast<const void*>(offsetof(SVertexData, sTangent)));

	glClientActiveTexture(GL_TEXTURE6);
	glEnableClientState(GL_TEXTURE_COORD_ARRAY);
	glTexCoordPointer(3, GL_FLOAT, sizeof(SVertexData), reinterpret_cast<const void*>(offsetof(SVertexData, tTangent)));

	glClientActiveTexture(GL_TEXTURE0);
	models.GetVertVBO()->Unbind();

	customInstanceVBO.Bind();
	const auto instanceAttrib = [](uint32_t index, size_t offset) {
		glEnableVertexAttribArray(index);
		glVertexAttribDivisor(index, 1);
		glVertexAttribPointer(index, 4, GL_FLOAT, false, sizeof(CustomInstance), reinterpret_cast<const void*>(offset));
	};
	for (uint32_t column = 0; column < 4; ++column)
		instanceAttrib(COMPAT_INSTANCE_MATRIX + column, offsetof(CustomInstance, matrix) + column * 4 * sizeof(float));
	instanceAttrib(COMPAT_INSTANCE_COLOR, offsetof(CustomInstance, color));
	instanceAttrib(COMPAT_INSTANCE_DATA, offsetof(CustomInstance, data));
	customInstanceVBO.Unbind();

	compatVao.Unbind();
	models.GetIndxVBO()->Unbind();
}

void ModelPieceBatch::Submit(bool sortPieces, bool compatAttribs)
{
	RECOIL_DETAILED_TRACY_ZONE;
	const auto submitImpl = [&](auto& srcInstances, auto& dstSorted, VBO& vbo, VAO& activeVao,
		size_t& cap, size_t& usedCount, bool isCompat) {
		if (srcInstances.empty())
			return;
		using Inst = typename std::decay_t<decltype(srcInstances)>::value_type;
		auto* uploadInstances = &srcInstances;
		auto* drawCommands = &commands;
		if (sortPieces && commands.size() > 16) {
			sortOrder.resize(commands.size());
			for (uint32_t i = 0; i < commands.size(); ++i)
				sortOrder[i] = i;
			std::sort(sortOrder.begin(), sortOrder.end(), [&](uint32_t a, uint32_t b) {
				const auto& ca = commands[a];
				const auto& cb = commands[b];
				if (ca.firstIndex != cb.firstIndex)
					return ca.firstIndex < cb.firstIndex;
				return ca.indexCount < cb.indexCount;
			});
			dstSorted.clear();
			dstSorted.reserve(srcInstances.size());
			mergedCommands.clear();
			for (uint32_t idx : sortOrder) {
				const auto& cmd = commands[idx];
				const uint32_t base = static_cast<uint32_t>(dstSorted.size());
				dstSorted.insert(dstSorted.end(),
					srcInstances.begin() + cmd.baseInstance,
					srcInstances.begin() + cmd.baseInstance + cmd.instanceCount);
				if (!mergedCommands.empty() &&
				    mergedCommands.back().firstIndex == cmd.firstIndex &&
				    mergedCommands.back().indexCount == cmd.indexCount) {
					mergedCommands.back().instanceCount += cmd.instanceCount;
				} else {
					mergedCommands.emplace_back(cmd.indexCount, cmd.instanceCount, cmd.firstIndex, 0u, base);
				}
			}
			uploadInstances = &dstSorted;
			drawCommands = &mergedCommands;
		}

		vbo.Bind();
		if (uploadInstances->size() > cap) {
			cap = std::max(MIN_CAPACITY, uploadInstances->size() * 2);
			vbo.New(cap * sizeof(Inst), GL_STREAM_DRAW);
			activeVao = VAO{};
			usedCount = 0;
		} else if (usedCount + uploadInstances->size() > cap) {
			glBufferData(GL_ARRAY_BUFFER, vbo.GetSize(), nullptr, GL_STREAM_DRAW);
			usedCount = 0;
		}
		vbo.SetBufferSubData(*uploadInstances, usedCount);
		vbo.Unbind();

		if (activeVao.GetIdRaw() == 0) {
			if (isCompat)
				CreateCompatVAO();
			else
				CreateVAO();
		}

		for (auto& command : *drawCommands)
			command.baseInstance += static_cast<uint32_t>(usedCount);
		usedCount += uploadInstances->size();

		if (auto* work = RenderProfile::currentWork) {
			++work->drawCalls;
			work->drawCommands += drawCommands->size();
			for (const auto& command : *drawCommands)
				work->triangles += RenderProfile::Triangles(GL_TRIANGLES, command.indexCount) * command.instanceCount;
		}

		activeVao.Bind();
		glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, drawCommands->data(), static_cast<GLsizei>(drawCommands->size()), sizeof(SDrawElementsIndirectCommand));
		activeVao.Unbind();

		srcInstances.clear();
		commands.clear();
	};

	if (compatAttribs)
		submitImpl(customInstances, sortedCustomInstances, customInstanceVBO, compatVao, customCapacity, customUsed, true);
	else
		submitImpl(instances, sortedInstances, instanceVBO, vao, capacity, used, false);
}
