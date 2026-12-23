/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "Rendering/GL/VAO.h"
#include "Rendering/GL/VBO.h"
#include "Rendering/GL/myGL.h"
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
 * BindAttribs) and submit. Pieces are drawn in the order they were added; a row of the same piece
 * becomes one instanced command.
 *
 * Textures, uniforms and culling are the same for everything in a batch. Objects that need more
 * (display lists, scripts) are drawn one by one, after submitting what was added before them.
 */
class ModelPieceBatch {
public:
	/// the render thread's batch; empty between passes
	static ModelPieceBatch& GetInstance();
	static void Kill();
	/// indirect draws with a base instance and per-instance attributes, not turned off by
	/// ForceDisableGL4, and PlacesAsDriver
	static bool Supported();

	/// Whether Place gives exactly what glMultMatrixf does, checked once. The last bit is enough to
	/// move pixels at edges between what is placed here and what goes through the matrix stack; with
	/// a driver that adds up in an order Place does not know, everything goes through the stack.
	static bool PlacesAsDriver();
	/// parent * child, for an affine child
	static CMatrix44f Place(const CMatrix44f& parent, const CMatrix44f& child);

	/// names the attributes before a program is linked: vec3 vertexPos, vec3 vertexNormal,
	/// vec4 vertexTexCoords, mat4 instanceMatrix, vec4 instanceColor
	static void BindAttribs(Shader::IProgramObject* program);
	/// Whether all sources attached to a program not linked yet name MODEL_PIECE_BATCH, which says
	/// that they are written for batches: the fixed-function matrices hold no piece's transform and
	/// the team color is no uniform. A game's own version of an engine shader may not be; it is then
	/// used as before, piece by piece.
	static bool KnownTo(const Shader::IProgramObject* program);
	/// whether the linked program is written for batches and reads the attributes
	static bool Accepts(const Shader::IProgramObject* program);
	/// whether a custom LuaMaterial program opts into ModelPieceBatch via `recoilModelPieceBatch`
	/// and the compatibility instanced attributes (`recoilInstanceMatrix` at 4, optional
	/// `recoilInstanceColor` at 10, optional `recoilInstanceDataAttr` at 11)
	static bool AcceptsCustom(unsigned int openglID, int& outModeLoc, int& outDataLoc);
	/// Whether GL draws with `program`. A batch stands in for the engine's program only: a script
	/// may have left its own bound, which then applies to what is drawn after it.
	static bool IsCurrent(unsigned int program);

	/// the model buffers were replaced
	static void ModelBuffersChanged();

	/// the same geometry S3DModelPiece::DrawElements draws, honouring ScopedDepthIndices; false
	/// when the piece has none on the GPU
	bool Add(const S3DModelPiece& piece, const CMatrix44f& matrix, const float4& color = {1.0f, 1.0f, 1.0f, 1.0f});
	/// like `Add`, with an extra vec4 per instance for custom compatibility shaders
	bool AddCustom(const S3DModelPiece& piece, const CMatrix44f& matrix, const float4& color, const float4& data);
	/// the model in its bind pose, as S3DModel::DrawStatic draws it
	void AddStatic(const S3DModel& model, const CMatrix44f& matrix, const float4& color = {1.0f, 1.0f, 1.0f, 1.0f});

	bool Empty() const { return instances.empty() && customInstances.empty(); }

	/// draws and clears the batch with the program that is bound; when `sortPieces` is true,
	/// identical pieces are grouped into instanced commands; when `compatAttribs` is true,
	/// binds legacy vertex/normal/texcoord pointers alongside generic instance attributes
	void Submit(bool sortPieces = false, bool compatAttribs = false);

private:
	// as the engine's instanced vertex shaders read it (80 B)
	struct Instance {
		std::array<float, 16> matrix;
		std::array<float, 4> color;
	};
	// as custom compatibility shaders read it (96 B)
	struct CustomInstance {
		std::array<float, 16> matrix;
		std::array<float, 4> color;
		std::array<float, 4> data;
	};

	void CreateVAO();
	void CreateCompatVAO();

	std::vector<Instance> instances;
	std::vector<Instance> sortedInstances;
	std::vector<CustomInstance> customInstances;
	std::vector<CustomInstance> sortedCustomInstances;
	std::vector<uint32_t> sortOrder;
	std::vector<SDrawElementsIndirectCommand> commands; // their instances count from 0 until submitted
	std::vector<SDrawElementsIndirectCommand> mergedCommands;

	VAO vao;
	VAO compatVao;
	VBO instanceVBO{GL_ARRAY_BUFFER, false};
	VBO customInstanceVBO{GL_ARRAY_BUFFER, false};
	size_t capacity = 0;       // of instanceVBO, in instances
	size_t used = 0;           // instances written since its storage was last renewed
	size_t customCapacity = 0; // of customInstanceVBO, in custom instances
	size_t customUsed = 0;     // custom instances written since storage was last renewed
};
