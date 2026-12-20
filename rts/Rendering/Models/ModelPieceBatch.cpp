/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "ModelPieceBatch.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <unordered_map>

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
		VERTEX_TEXCOORDS  = 4,
		INSTANCE_MATRIX   = 6, // to 9
		INSTANCE_COLOR    = 10,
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
	program->BindAttribLocation("vertexTexCoords", VERTEX_TEXCOORDS);
	program->BindAttribLocation("instanceMatrix", INSTANCE_MATRIX);
	program->BindAttribLocation("instanceColor", INSTANCE_COLOR);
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
		instance->materialVAO = VAO{};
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

void ModelPieceBatch::AddStatic(const S3DModel& model, const CMatrix44f& matrix, const float4& color)
{
	for (const S3DModelPiece* piece : model.pieceObjects) {
		if (piece->HasGeometryData())
			Add(*piece, Place(matrix, piece->bposeTransform.ToMatrix()), color);
	}
}

void ModelPieceBatch::CreateVAO(bool material)
{
	const auto& models = S3DModelVAO::GetInstance();
	auto& target = material ? materialVAO : vao;
	target = VAO{};
	target.Bind();
	if (material) {
		models.BindLegacyVertexAttribsAndVBOs();
		glClientActiveTexture(GL_TEXTURE0);
		models.GetVertVBO()->Unbind();
	} else {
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
	}
	instanceVBO.Bind();
	const auto instanceAttrib = [](uint32_t index, size_t offset) {
		glEnableVertexAttribArray(index);
		glVertexAttribDivisor(index, 1);
		glVertexAttribPointer(index, 4, GL_FLOAT, false, sizeof(Instance), reinterpret_cast<const void*>(offset));
	};
	for (uint32_t column = 0; column < 4; ++column)
		instanceAttrib((material ? 3u : INSTANCE_MATRIX) + column, offsetof(Instance, matrix) + column * 4 * sizeof(float));
	instanceAttrib(material ? 7u : INSTANCE_COLOR, offsetof(Instance, color));
	instanceVBO.Unbind();

	target.Unbind();
	models.GetIndxVBO()->Unbind();
}

void ModelPieceBatch::GroupDepthInstances()
{
	if (commands.size() < 16)
		return;
	// Preserve the order of first occurrence, then place instances into the
	// range assigned to each piece. A shared index buffer has a unique start
	// for every (piece, index set).
	static thread_local std::unordered_map<uint32_t, uint32_t> group;
	static thread_local std::vector<Instance> scratch;
	static thread_local std::vector<SDrawElementsIndirectCommand> draws;
	static thread_local std::vector<uint32_t> groups;
	group.clear();
	draws.clear();
	groups.clear();
	for (const auto& cmd: commands) {
		auto [it, inserted] = group.try_emplace(cmd.firstIndex, static_cast<uint32_t>(draws.size()));
		if (inserted) {
			draws.push_back(cmd);
		} else {
			draws[it->second].instanceCount += cmd.instanceCount;
		}
		groups.push_back(it->second);
	}
	if (draws.size() * 2 > commands.size())
		return;
	uint32_t first = 0;
	for (auto& cmd: draws) {
		cmd.baseInstance = first;
		first += std::exchange(cmd.instanceCount, 0u);
	}
	scratch.resize(instances.size());
	for (size_t i = 0; i < commands.size(); ++i) {
		const auto& cmd = commands[i];
		auto& dst = draws[groups[i]];
		std::copy_n(instances.data() + cmd.baseInstance, cmd.instanceCount, scratch.data() + dst.baseInstance + dst.instanceCount);
		dst.instanceCount += cmd.instanceCount;
	}
	commands.swap(draws);
	instances.swap(scratch);
}

void ModelPieceBatch::Submit(bool material)
{
	RECOIL_DETAILED_TRACY_ZONE;
	if (instances.empty())
		return;

	instanceVBO.Bind();
	if (instances.size() > capacity) {
		capacity = std::max(MIN_CAPACITY, instances.size() * 2);
		instanceVBO.New(capacity * sizeof(Instance), GL_STREAM_DRAW);
		vao = VAO{};
		materialVAO = VAO{};
		used = 0;
	} else if (used + instances.size() > capacity) {
		glBufferData(GL_ARRAY_BUFFER, instanceVBO.GetSize(), nullptr, GL_STREAM_DRAW);
		used = 0;
	}
	instanceVBO.SetBufferSubData(instances, used);
	instanceVBO.Unbind();

	auto& target = material ? materialVAO : vao;
	if (target.GetIdRaw() == 0)
		CreateVAO(material);

	for (auto& command : commands)
		command.baseInstance += static_cast<uint32_t>(used);
	used += instances.size();

	if (auto* work = RenderProfile::currentWork) {
		++work->drawCalls;
		work->drawCommands += commands.size();
		for (const auto& command : commands)
			work->triangles += RenderProfile::Triangles(GL_TRIANGLES, command.indexCount) * command.instanceCount;
	}

	target.Bind();
	glMultiDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, commands.data(), static_cast<GLsizei>(commands.size()), sizeof(SDrawElementsIndirectCommand));
	target.Unbind();

	instances.clear();
	commands.clear();
}
