/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace RenderProfile {
	// Stable wire IDs. Append stages before Count and update the SDK decoder.
	enum class Pass : uint32_t {
		Draw, Genesis, Shadows, UnitShadows, FeatureShadows, TerrainShadows,
		Environment, World, Terrain, Decals, Foliage, Sky, OpaqueModels,
		OpaqueUnits, UnitDepth, DeferredUnits, OpaqueFeatures, FeatureDepth,
		DeferredFeatures, OpaqueProjectiles, AlphaModels, AlphaUnits, AlphaFeatures,
		Particles, Water, WorldCallin, WorldIcons, Screen, ScreenIcons, ScreenEffects,
		Interface, RmlUi, ScreenPost, Count
	};
	enum class ModelKind : uint32_t { Unit, Feature };

	struct Work {
		uint64_t drawCalls = 0;
		uint64_t drawCommands = 0;
		uint64_t triangles = 0;
		uint64_t listCalls = 0;
		uint64_t unknownLists = 0;
	};

	// Null outside a sampled frame. Kept here so hot submit sites need only a pointer check.
	extern thread_local Work* currentWork;

	inline uint64_t Triangles(uint32_t mode, uint64_t elements)
	{
		switch (mode) {
			case 0x0004: return elements / 3; // GL_TRIANGLES
			case 0x0005: // GL_TRIANGLE_STRIP
			case 0x0006: // GL_TRIANGLE_FAN
			case 0x0009: return elements > 2 ? elements - 2 : 0; // GL_POLYGON
			case 0x0007: return 2 * (elements / 4); // GL_QUADS
			case 0x0008: return elements > 3 ? 2 * (elements / 2 - 1) : 0; // GL_QUAD_STRIP
			default: return 0;
		}
	}

	inline void AddDraw(uint32_t mode, uint64_t elements, uint64_t instances = 1)
	{
		if (auto* work = currentWork) {
			++work->drawCalls;
			++work->drawCommands;
			work->triangles += Triangles(mode, elements) * instances;
		}
	}

	// Additional work counters are emitted with sampled frames for benchmark
	// receipts. The version 1 engine-to-script frame records keep their layout.
	enum class WorkPass { ProjectileShadows, TransparentProjectileShadows, GroundFlashes, Ghosts, FlyingPieces, FlyingPieceShadows, Count };
	class WorkScope {
	public:
		explicit WorkScope(WorkPass pass);
		~WorkScope();
		WorkScope(const WorkScope&) = delete;
		WorkScope& operator=(const WorkScope&) = delete;

	private:
		WorkPass pass;
		Work* work;
		Work before;
	};

	void CountDecals(uint64_t count);
	void CountNanoParticles(uint64_t count);
	void CountLegacyParticles(uint64_t count, bool shadow);
	void RecordOverlapCapture(uint64_t captureUs);
	void RecordOverlapStep(uint32_t simFrames, uint64_t stepUs, uint64_t publishUs, uint64_t joinUs);
	bool CollectOverlapStep();

	void AddModel(ModelKind kind, int32_t id, uint32_t lod);

	// A legacy model can submit several pieces, or none when all pieces are hidden.
	inline uint64_t ModelCommands()
	{
		return currentWork ? currentWork->drawCommands + currentWork->unknownLists : 0;
	}
	void AddDisplayList(uint32_t list);
	void BeginDisplayList(uint32_t list);
	void EndDisplayList();
	void DeleteDisplayList(uint32_t list);

	bool SetEnabled(bool enabled);
	std::span<const uint8_t> Read(uint32_t afterSequence);
	void Reset();

	class Frame {
	public:
		Frame(uint32_t drawFrame, int32_t simFrame);
		~Frame();
		Frame(const Frame&) = delete;
		Frame& operator=(const Frame&) = delete;
		void Finish();

	private:
		bool started;
	};

	class Scope {
	public:
		explicit Scope(Pass pass);
	Scope(Pass pass, Pass requiredParent);
		~Scope();
		Scope(const Scope&) = delete;
		Scope& operator=(const Scope&) = delete;

	private:
		bool started;
	};
}
