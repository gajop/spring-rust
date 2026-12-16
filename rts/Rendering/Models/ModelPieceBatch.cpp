/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ModelPieceBatch.h"

#include <algorithm>
#include <memory>

#include "3DModel.hpp"
#include "3DModelPiece.hpp"
#include "3DModelVAO.hpp"
#include "Rendering/RenderProfile.h"
#include "Rendering/Shaders/Shader.h"
#include "System/Misc/TracyDefs.h"
#include "System/simd_compat.h"

namespace {
	enum Attrib : uint32_t {
		VERTEX_POS        = 0,
		VERTEX_NORMAL     = 1,
		VERTEX_TEXCOORDS  = 4,
		INSTANCE_MATRIX   = 6, // to 9
		INSTANCE_COLOR    = 10,
	};

	// A few frames of a large battle. The storage is renewed when it is used up, so the
	// driver never waits for draws that still read it.
	constexpr size_t MIN_CAPACITY = 1 << 15;

	std::unique_ptr<ModelPieceBatch> instance;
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
	static const bool supported = GLAD_GL_ARB_multi_draw_indirect && GLAD_GL_ARB_base_instance &&
		GLAD_GL_ARB_instanced_arrays && GLAD_GL_ARB_vertex_array_object;
	return supported;
}

CMatrix44f ModelPieceBatch::Place(const CMatrix44f& parent, const CMatrix44f& child)
{
	const __m128 p0 = _mm_loadu_ps(&parent.m[0]);
	const __m128 p1 = _mm_loadu_ps(&parent.m[4]);
	const __m128 p2 = _mm_loadu_ps(&parent.m[8]);
	const __m128 p3 = _mm_loadu_ps(&parent.m[12]);

	CMatrix44f result;
	for (int column = 0; column < 16; column += 4) {
		const float* c = &child.m[column];
		const __m128 xy = _mm_add_ps(_mm_mul_ps(p0, _mm_set1_ps(c[0])), _mm_mul_ps(p1, _mm_set1_ps(c[1])));
		const __m128 zw = _mm_add_ps(_mm_mul_ps(p2, _mm_set1_ps(c[2])), _mm_mul_ps(p3, _mm_set1_ps(c[3])));
		_mm_storeu_ps(&result.m[column], _mm_add_ps(xy, zw));
	}
	return result;
}

void ModelPieceBatch::BindAttribs(Shader::IProgramObject* program)
{
	program->BindAttribLocation("vertexPos", VERTEX_POS);
	program->BindAttribLocation("vertexNormal", VERTEX_NORMAL);
	program->BindAttribLocation("vertexTexCoords", VERTEX_TEXCOORDS);
	program->BindAttribLocation("instanceMatrix", INSTANCE_MATRIX);
	program->BindAttribLocation("instanceColor", INSTANCE_COLOR);
}

void ModelPieceBatch::Add(const S3DModelPiece& piece, const CMatrix44f& matrix, const float4& color)
{
	const uint32_t count = piece.indxCount;
	if (count == 0 || count == ~0u)
		return;
	const uint32_t start = (piece.depthIndexStart != ~0u && ScopedDepthIndices::Active())
		? piece.depthIndexStart : piece.indxStart;

	// index ranges do not overlap partially: a range is known by its start
	const auto [it, newGroup] = groupOf.try_emplace((uint64_t(start) << 32) | count, static_cast<uint32_t>(groups.size()));
	if (newGroup)
		groups.push_back({start, count, 0, 0});
	++groups[it->second].instances;
	instanceGroups.push_back(it->second);
	Instance& added = instances.emplace_back();
	std::copy_n(&matrix.m[0], added.matrix.size(), added.matrix.begin());
	added.color = {color.x, color.y, color.z, color.w};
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
	vertexBuffer = models.GetVertVBO()->GetId();
	indexBuffer = models.GetIndxVBO()->GetId();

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

void ModelPieceBatch::Submit()
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (instances.empty())
		return;

	// instances of one piece next to each other
	uint32_t first = 0;
	for (Group& group : groups) {
		group.next = first;
		first += group.instances;
	}
	sorted.resize(instances.size());
	for (size_t i = 0; i < instances.size(); ++i)
		sorted[groups[instanceGroups[i]].next++] = instances[i];

	instanceVBO.Bind();
	if (sorted.size() > capacity) {
		capacity = std::max(MIN_CAPACITY, sorted.size() * 2);
		instanceVBO.New(capacity * sizeof(Instance), GL_STREAM_DRAW);
		used = 0;
	} else if (used + sorted.size() > capacity) {
		glBufferData(GL_ARRAY_BUFFER, instanceVBO.GetSize(), nullptr, GL_STREAM_DRAW);
		used = 0;
	}
	instanceVBO.SetBufferSubData(sorted, used);
	instanceVBO.Unbind();

	const auto& models = S3DModelVAO::GetInstance();
	if (vao.GetIdRaw() == 0 || vertexBuffer != models.GetVertVBO()->GetId() || indexBuffer != models.GetIndxVBO()->GetId())
		CreateVAO();

	static std::vector<SDrawElementsIndirectCommand> commands;
	commands.clear();
	for (const Group& group : groups) {
		commands.emplace_back(group.indexCount, group.instances, group.indexStart, 0u,
			static_cast<uint32_t>(used + group.next - group.instances));
	}
	used += sorted.size();

	if (auto* work = RenderProfile::currentWork) {
		++work->drawCalls;
		work->drawCommands += commands.size();
		for (const Group& group : groups)
			work->triangles += RenderProfile::Triangles(GL_TRIANGLES, group.indexCount) * group.instances;
	}

	vao.Bind();
	glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, commands.data(), commands.size(), sizeof(SDrawElementsIndirectCommand));
	vao.Unbind();

	instances.clear();
	instanceGroups.clear();
	groups.clear();
	groupOf.clear();
}
