/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <vector>
#include <array>
#include <cstdint>
#include <utility>

#include "LocalModelPiece.hpp"
#include "Sim/Misc/CollisionVolume.h"
#include "Lua/LuaObjectMaterial.h"

struct S3DModel;
struct S3DModelPiece;

struct LocalModel
{
	CR_DECLARE_STRUCT(LocalModel)

	LocalModel() {}
	~LocalModel() { pieces.clear(); }


	bool HasPiece(unsigned int i) const { return (i < pieces.size()); }
	bool Initialized() const { return (!pieces.empty()); }

	const LocalModelPiece* GetPiece(unsigned int i)  const { assert(HasPiece(i)); return &pieces[i]; }
	      LocalModelPiece* GetPiece(unsigned int i)        { assert(HasPiece(i)); return &pieces[i]; }

	const LocalModelPiece* GetRoot() const { return (GetPiece(0)); }
	const CollisionVolume* GetBoundingVolume() const { return &boundingVolume; }

	const LuaObjectMaterialData* GetLuaMaterialData() const { return &luaMaterialData; }
	      LuaObjectMaterialData* GetLuaMaterialData()       { return &luaMaterialData; }

	const float3 GetRelMidPos() const { return (boundingVolume.GetOffsets()); }

	// raw forms, the piece-index must be valid
	const float3 GetRawPiecePos(int pieceIdx) const { return pieces[pieceIdx].GetAbsolutePos(); }

	// used by all SolidObject's; accounts for piece movement
	float GetDrawRadius() const { return (boundingVolume.GetBoundingRadius()); }


	void Draw() const {
		if (!luaMaterialData.Enabled()) {
			DrawPieces();
			return;
		}

		DrawPiecesLOD(luaMaterialData.GetCurrentLOD());
	}
	void DrawRenderLOD(const LuaObjectMaterialData& material, const std::vector<uint32_t>* lists) const;

	void SetModel(const S3DModel* model, bool initialize = true);
	void SetLODCount(unsigned int lodCount);
	void UpdateBoundingVolume();
	void SavePrevModelSpaceTransforms();
	void SetPrevModelSpaceNeedsUpdate() const { prevModelSpaceNeedsUpdate = true; prevModelSpaceFullSweep = true; }
	bool PrevModelSpaceNeedsUpdate() const { return prevModelSpaceNeedsUpdate; }
	void SetPrevModelSpaceNeedsUpdate(const LocalModelPiece* piece) const;
	void PostLoad() { SetPrevModelSpaceNeedsUpdate(); }

	void GetBoundingBoxVerts(std::vector<float3>& verts) const {
		verts.resize(8 + 2); GetBoundingBoxVerts(&verts[0]);
	}

	void GetBoundingBoxVerts(float3* verts) const {
		const float3 bbMins = GetRelMidPos() - boundingVolume.GetHScales();
		const float3 bbMaxs = GetRelMidPos() + boundingVolume.GetHScales();

		// bottom
		verts[0] = float3(bbMins.x,  bbMins.y,  bbMins.z);
		verts[1] = float3(bbMaxs.x,  bbMins.y,  bbMins.z);
		verts[2] = float3(bbMaxs.x,  bbMins.y,  bbMaxs.z);
		verts[3] = float3(bbMins.x,  bbMins.y,  bbMaxs.z);
		// top
		verts[4] = float3(bbMins.x,  bbMaxs.y,  bbMins.z);
		verts[5] = float3(bbMaxs.x,  bbMaxs.y,  bbMins.z);
		verts[6] = float3(bbMaxs.x,  bbMaxs.y,  bbMaxs.z);
		verts[7] = float3(bbMins.x,  bbMaxs.y,  bbMaxs.z);
		// extrema
		verts[8] = bbMins;
		verts[9] = bbMaxs;
	}

	void SetBoundariesNeedsRecalc()       { needsBoundariesRecalc = true; }
	bool GetBoundariesNeedsRecalc() const { return needsBoundariesRecalc; }

	// The unit whose model this is (CUnitHandler::AddUnit), -1 for other objects: a piece change marks
	// its Pieces change (CUnitChangeLog).
	void SetChangeLogUnit(int unitID) { changeLogUnit = unitID; }
	// A piece changed (LocalModelPiece::SetDirty): marked now, or, while the unit scripts'
	// animations tick on worker threads, noted for TakePiecesChanged.
	void NotePiecesChanged();
	// Whether a piece changed while marks were deferred, clearing it.
	bool TakePiecesChanged() { return std::exchange(piecesChanged, false); }
	int GetChangeLogUnit() const { return changeLogUnit; }
private:
	LocalModelPiece* CreateLocalModelPieces(const S3DModelPiece* mpParent);

	void DrawPieces() const;
	void DrawPiecesLOD(unsigned int lod) const;

public:
	std::vector<LocalModelPiece> pieces;

private:
	// object-oriented box; accounts for piece movement
	CollisionVolume boundingVolume;

	// custom Lua-set material this model should be rendered with
	LuaObjectMaterialData luaMaterialData;

	bool needsBoundariesRecalc = true;
	bool piecesChanged = false;
	int changeLogUnit = -1;
	mutable bool prevModelSpaceNeedsUpdate = true;
	// Conservative inclusive piece-index interval; oversized/unknown inputs use
	// a full sweep. These fields fit existing x86-64 LocalModel tail padding.
	mutable uint16_t prevModelSpaceBegin = 0;
	mutable uint16_t prevModelSpaceEnd = 0;
	mutable bool prevModelSpaceFullSweep = true;
};
