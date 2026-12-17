/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "LuaVFSDownload.h"
#include "DownloadQueue.h"
#include "System/SafeUtil.h"
#include "System/EventHandler.h"
#include "System/Platform/Threading.h" // Is{Main,GameLoad}Thread
#include "System/Threading/SpringThreading.h"
#include "System/FileSystem/ArchiveScanner.h"
#include "System/FileSystem/DataDirLocater.h"
#include "../tools/pr-downloader/src/pr-downloader.h"

#include "LuaInclude.h"
#include "LuaUtils.h"

#include <atomic>
#include <deque>
#include <memory>


struct DLEvent {
	DLEvent(int _id): id(_id) {}
	virtual ~DLEvent() = default;
	virtual void Process() const = 0;

	int id;
};

struct DLStartedEvent: public DLEvent {
	DLStartedEvent(int _id): DLEvent(_id) {}
	void Process() const override {
		// handled by DLFinishedEvent
		// archiveScanner->ScanAllDirs();
		eventHandler.DownloadStarted(id);
	}
};

struct DLFinishedEvent: public DLEvent {
	DLFinishedEvent(int _id): DLEvent(_id) {}
	void Process() const override {
		// rescan before notifying clients; typically blocks less than ~50ms
		archiveScanner->ScanAllDirs();
		eventHandler.DownloadFinished(id);
	}
};

struct DLFailedEvent: public DLEvent {
	DLFailedEvent(int _id, int _errorID): DLEvent(_id), errorID(_errorID) {}
	void Process() const override { eventHandler.DownloadFailed(id, errorID); }

	int errorID;
};

struct DLProgressEvent: public DLEvent {
	DLProgressEvent(int _id, long _downloaded, long _total): DLEvent(_id), downloaded(_downloaded), total(_total) {}
	void Process() const override { eventHandler.DownloadProgress(id, downloaded, total); }

	long downloaded;
	long total;
};



struct DownloadItem {
	int id;
	std::string filename;
	DownloadEnum::Category cat;

	DownloadItem() = default;
	DownloadItem(int id_, const std::string& filename_, DownloadEnum::Category& cat_) : id(id_), filename(filename_), cat(cat_) {}
};


static std::deque< std::shared_ptr<DLEvent> > dlEventQueue;
static spring::mutex dlEventQueueMutex;

static std::atomic<int> queueIDCount = -1;
static int currentDownloadID = -1;



static void AddQueueEvent(std::shared_ptr<DLEvent> ev) {
	std::lock_guard<spring::mutex> lck(dlEventQueueMutex);
	dlEventQueue.push_back(ev);
}

static void QueueDownloadStarted(int id) { AddQueueEvent(std::make_shared<DLStartedEvent>(id)); }
static void QueueDownloadFinished(int id) { AddQueueEvent(std::make_shared<DLFinishedEvent>(id)); }
static void QueueDownloadFailed(int id, int errorID) { AddQueueEvent(std::make_shared<DLFailedEvent>(id, errorID)); }
static void QueueDownloadProgress(int id, long downloaded, long total) { AddQueueEvent(std::make_shared<DLProgressEvent>(id, downloaded, total)); }

static void UpdateProgress(int done, int size) { QueueDownloadProgress(currentDownloadID, done, size); }



// The pr-downloader search for `filename`; how many archives it found. Its count can be 0 when the
// search failed or was aborted.
static int SearchDownload(int id, const std::string& filename, DownloadEnum::Category cat)
{
	currentDownloadID = id;

	// FIXME: progress is incorrectly updated when rapid is queried to check for existing packages
	SetDownloadListener(UpdateProgress);

	LOG_L(L_DEBUG, "[%s] downloading \"%s\"", __func__, filename.c_str());

	const int count = DownloadSearch(cat, filename.c_str());

	LOG_L(L_DEBUG, "[%s] download count: %d", __func__, count);

	for (int i = 0; i < count; i++) {
		DownloadAdd(i);

		struct downloadInfo dl;
		if (!DownloadGetInfo(i, dl))
			continue;

		LOG_L(L_DEBUG, "\tinfo=%d name=%s cat=%d", i, dl.filename, dl.cat);
	}

	// TODO:
	//   count will be 1 when an archive already exists; should
	//   instead return a different result with DownloadFailed
	//   or DownloadFinished?
	return count;
}



static void RunDownload(const DownloadItem& downloadItem)
{
	if (downloadItem.filename.empty())
		return;

	// FIXME:
	//   many functions in ArchiveScanner do not lock, and are called at
	//   various stages during loading (e.g. ArchiveFromName in PreGame)
	//   a call to VFS.DownloadArchive (say from LuaMenu just prior to a
	//   Spring.Reload) pushes an item into the queue which might at any
	//   point be consumed by the dl-pump thread running this download
	//   so this is problematic
	//   does not even make sense to rescan until download is *finished*
	// archiveScanner->ScanAllDirs();
	RunDownloadJob(downloadItem.id,
		[&] { return SearchDownload(downloadItem.id, downloadItem.filename, downloadItem.cat); },
		[] { return DownloadStart(); },
		QueueDownloadStarted, QueueDownloadFinished, QueueDownloadFailed);
}

static DownloadQueue<DownloadItem> downloadQueue(RunDownload, [](bool abort) { SetAbortDownloads(abort); });



LuaVFSDownload::LuaVFSDownload(): CEventClient("[LuaVFSDownload]", 314161, false)
{
	DownloadInit();
	DownloadSetConfig(CONFIG_FILESYSTEM_WRITEPATH, dataDirLocater.GetWriteDirPath().c_str());
}

LuaVFSDownload::~LuaVFSDownload()
{
	DownloadShutdown();
}


void LuaVFSDownload::Init()
{
	eventHandler.AddClient(luaVFSDownload);
}

void LuaVFSDownload::Free(bool stopDownloads)
{
	eventHandler.RemoveClient(luaVFSDownload);

	if (stopDownloads) {
		SetAbortDownloads(true);
		downloadQueue.Join();
	}
}


void LuaVFSDownload::Update()
{
	assert(Threading::IsMainThread() || Threading::IsGameLoadThread());
	// only locks the mutex if the queue is not empty
	std::unique_lock<spring::mutex> lck(dlEventQueueMutex);

	while (!dlEventQueue.empty()) {
		std::shared_ptr<DLEvent> ev = dlEventQueue.front();
		dlEventQueue.pop_front();

		{
			dlEventQueueMutex.unlock();
			ev->Process();
			dlEventQueueMutex.lock();
		}
	}
}



bool LuaVFSDownload::PushEntries(lua_State* L)
{
	REGISTER_LUA_CFUNC(DownloadArchive);
	REGISTER_LUA_CFUNC(AbortDownload);
	REGISTER_LUA_CFUNC(ScanAllDirs);
	return true;
}

/***
 * Queue an archive download through pr-downloader.
 * @function VFS.DownloadArchive
 * @param filename string Archive or rapid package name.
 * @param category string One of `map`, `game`, or `engine`.
 */
int LuaVFSDownload::DownloadArchive(lua_State* L)
{
	const std::string& filename = luaL_checkstring(L, 1);
	const std::string& categoryStr = luaL_checkstring(L, 2);
	std::string errorMessage;

	if (!QueueArchiveDownload(filename, categoryStr, &errorMessage))
		return luaL_error(L, "%s", errorMessage.c_str());

	return 0;
}

bool LuaVFSDownload::QueueArchiveDownload(const std::string& filename, const std::string& categoryStr, std::string* errorMessage)
{
	if (filename.empty()) {
		if (errorMessage != nullptr)
			*errorMessage = "Missing download archive name.";
		return false;
	}

	DownloadEnum::Category cat;
	if (categoryStr == "map") {
		cat = DownloadEnum::CAT_MAP;
	} else if (categoryStr == "game") {
		cat = DownloadEnum::CAT_GAME;
	} else if (categoryStr == "engine") {
		cat = DownloadEnum::CAT_ENGINE;
	} else {
		if (errorMessage != nullptr)
			*errorMessage = "Category must be one of: map, game, engine.";
		return false;
	}

	// Construct the singleton if this is the first caller.  The normal Lua
	// startup path already does this, while a native module may call VFS before
	// a Lua UI has requested the downloader.
	(void)luaVFSDownload;

	const int id = ++queueIDCount;
	downloadQueue.Push(DownloadItem(id, filename, cat));
	eventHandler.DownloadQueued(id, filename, categoryStr);
	return true;
}

/***
 * Abort a queued or active archive download.
 * @function VFS.AbortDownload
 * @param id integer Download queue identifier.
 * @return boolean removed Whether a matching queued or active download was removed.
 */
int LuaVFSDownload::AbortDownload(lua_State* L)
{
	lua_pushboolean(L, AbortQueuedDownload(luaL_checkint(L, 1)));
	return 1;
}

bool LuaVFSDownload::AbortQueuedDownload(int id)
{
	(void)luaVFSDownload;
	return downloadQueue.Remove(id);
}

/***
 * Rescan all data directories for newly added archives.
 * @function VFS.ScanAllDirs
 */
int LuaVFSDownload::ScanAllDirs(lua_State* L)
{
	archiveScanner->ScanAllDirs();
	return 0;
}
