/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "Rendering/GL/VAO.h"
#include "Rendering/GL/VBO.h"
#include "System/Matrix44f.h"
#include "System/float4.h"

struct S3DModel;
struct S3DModelPiece;

namespace Shader {
	struct IProgramObject;
}

/**
 * Draws rigid model pieces with one indirect draw instead of a matrix push, a matrix multiply
 * and a draw call for each of them.
 *
 * Callers add a piece with its full matrix (what the fixed-function matrix stack would have held)
 * and an optional color, enable a program that reads both as per-instance attributes (see
 * BindAttribs) and submit. Pieces sharing geometry become instances of one command; commands keep
 * the order their geometry was first added in.
 *
 * Only state that is the same for everything in a batch may differ from batch to batch: textures,
 * uniforms, culling. Anything else (display lists, script-drawn objects) has to be drawn piece by
 * piece as before.
 */
class ModelPieceBatch {
public:
	/// the render thread's batch; empty between passes
	static ModelPieceBatch& GetInstance();
	static void Kill();
	/// indirect draws with a base instance and per-instance attributes
	static bool Supported();

	/// parent * child, for an affine child, added up in the order glMultMatrixf does on the drivers
	/// checked (NVIDIA). CMatrix44f's operator rounds differently in the last bit, enough to move
	/// pixels at edges between what is drawn this way and what still goes through the matrix stack.
	static CMatrix44f Place(const CMatrix44f& parent, const CMatrix44f& child);

	/// names the attributes before a program is linked: vec3 vertexPos, vec3 vertexNormal,
	/// vec4 vertexTexCoords, mat4 instanceMatrix, vec4 instanceColor
	static void BindAttribs(Shader::IProgramObject* program);

	/// the same geometry S3DModelPiece::DrawElements draws, honouring ScopedDepthIndices
	void Add(const S3DModelPiece& piece, const CMatrix44f& matrix, const float4& color = {1.0f, 1.0f, 1.0f, 1.0f});
	/// the model in its bind pose, as S3DModel::DrawStatic draws it
	void AddStatic(const S3DModel& model, const CMatrix44f& matrix, const float4& color = {1.0f, 1.0f, 1.0f, 1.0f});

	bool Empty() const { return instances.empty(); }

	/// draws and clears the batch with the program that is bound
	void Submit();

private:
	// as the vertex shader reads it
	struct Instance {
		std::array<float, 16> matrix;
		std::array<float, 4> color;
	};
	struct Group {
		uint32_t indexStart;
		uint32_t indexCount;
		uint32_t instances;
		uint32_t next; // where its next instance goes, while submitting
	};

	void CreateVAO();

	std::vector<Instance> instances;
	std::vector<uint32_t> instanceGroups; // the group of each instance
	std::vector<Group> groups;
	std::unordered_map<uint64_t, uint32_t> groupOf; // index range -> group
	std::vector<Instance> sorted;

	VAO vao;
	VBO instanceVBO{GL_ARRAY_BUFFER, false};
	size_t capacity = 0; // of instanceVBO, in instances
	size_t used = 0;     // instances written since its storage was last renewed
	uint32_t vertexBuffer = 0; // the model buffers the VAO was made with
	uint32_t indexBuffer = 0;
};
