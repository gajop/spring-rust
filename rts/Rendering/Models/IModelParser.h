/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef IMODELPARSER_H
#define IMODELPARSER_H

#include <vector>
#include <string>
#include <mutex>
#include <condition_variable>
#include <future>

#include "System/UnorderedMap.hpp"

struct S3DModel;

class IModelParser
{
public:
	virtual ~IModelParser() = default;
	virtual void Init() {}
	virtual void Kill() {}
	virtual void Load(S3DModel& model, const std::string& name) = 0;
};


class CModelLoader
{
public:
	void Init();
	void Kill();

	S3DModel* LoadModel(std::string name, bool preload = false);
	std::string FindModelPath(std::string name) const;

	bool IsValid() const { return (!parsers.empty()); }
	void PreloadModel(const std::string& name);
	void LogErrors();

	void DrainPreloadFutures(uint32_t numAllowed = 0);
	/// Uploads every model loaded but not yet uploaded (those a game queued while loading,
	/// with PreloadModels = 0), so their first appearance does not upload mid-game.
	void UploadLoadedModels();
	/// Upload first-use models requested by the simulation before consuming its render snapshot.
	void UploadRequestedModels();
	/// Uploads at most `maxModels` of the models a game queued with `PreloadModel` that have finished
	/// loading on the loading threads, without waiting for the ones still loading, so a game spreads
	/// the uploads (and the model buffer's growth) over frames. `remaining` counts the queued models
	/// not on the GPU yet: those loaded and left over, and those still queued or loading. Returns how
	/// many it uploaded.
	uint32_t UploadQueuedModels(uint32_t maxModels, uint32_t& remaining);
	/// `debuginfo models`: every model on the GPU, its vertices and indices and the frame it was uploaded on
	void LogModels() const;

	const std::vector<S3DModel>& GetModelsVec() const { return models; }
	      std::vector<S3DModel>& GetModelsVec()       { return models; }
private:
	struct GeometrySettings {
		bool shatterPieces;
		int lodSkip;
	};

	static GeometrySettings ReadGeometrySettings();
	S3DModel* LoadModel(std::string name, bool preload, const GeometrySettings* settings);
	void ParseModel(S3DModel& model, const std::string& name, const std::string& path);
	void FillModel(S3DModel& model, const std::string& name, const std::string& path, const GeometrySettings& settings);
	S3DModel* GetCachedModel(std::string name);

	IModelParser* GetFormatParser(const std::string& pathExt);

	void InitParsers() const;
	void KillModels();
	void KillParsers() const;

	void PostProcessGeometry(S3DModel* model, const GeometrySettings& settings);
	void Upload(S3DModel* o) const;

private:
	std::vector<std::pair<std::string, uint32_t>> cache; // "<fullpath>/armflash.3do" --> idx at models
	std::vector<std::pair<std::string, IModelParser*>> parsers;

	std::condition_variable_any cv;

	//can't be weak_ptr here, because in that case there are no owners left for futures. preloadFutures needs to own futures
	std::vector<std::shared_future<void>> preloadFutures;

	std::vector<S3DModel> models;
	// Protected by CModelsLock. Only the render thread consumes requests or reads uploaded state.
	std::vector<S3DModel*> requestedUploads;
	std::vector< std::pair<std::string, std::string> > errors;

	// all unique models loaded so far
	uint32_t modelID = 0;
public:
	using ParsersType = decltype(parsers);
};

extern CModelLoader modelLoader;

#endif /* IMODELPARSER_H */
