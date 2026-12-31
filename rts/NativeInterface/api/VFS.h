#pragma once

#include <stdint.h>
#include "CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

// ============================================================================
// Virtual File System API
// @see rts/Lua/LuaVFS.cpp
//
// File system access (archives, maps, mods, etc.)
// ============================================================================

// File info
struct FileInfo {
	RECOIL_WASM_STRING const char* name;
	uint32_t size;
	uint32_t mode;  // Backing-file POSIX permissions; zero if unavailable (archives/directories).
	bool isDirectory;
};

// Directory listing entry
struct DirEntry {
	const char* name;
	bool isDirectory;
};

struct ArchiveInfoEntry {
	const char* key;
	const char* type;
	const char* stringValue;
	int32_t intValue;
	float floatValue;
	bool boolValue;
};

struct AIInfoEntry {
	const char* shortName;
	const char* version;
	bool isLuaAI;
};

typedef void (*NativeVFSArchiveCallback)(void* userData);

// Queries
struct FileExistsQuery { const char* path; };
struct FileExistsResult { const Error* error; bool exists; };

struct GetFileInfoQuery { const char* path; };
struct GetFileInfoResult { const Error* error; FileInfo info; bool exists; };

struct GetFileSizeQuery { const char* path; };
struct GetFileSizeResult { const Error* error; uint32_t size; };

struct LoadFileQuery { const char* path; const char* mode; };
struct LoadFileResult { const Error* error; const uint8_t* data; uint32_t size; };

struct ListDirQuery { const char* path; const char* pattern; const char* mode; bool recursive; };
struct ListDirResult { const Error* error; DirEntry* entries; uint32_t count; };

struct SubDirsQuery { const char* path; const char* pattern; const char* mode; bool recursive; };
struct SubDirsResult { const Error* error; const char** dirs; uint32_t count; };

struct GetFileAbsolutePathQuery { const char* path; const char* mode; };
struct GetFileAbsolutePathResult { const Error* error; const char* path; };

struct GetArchiveContainingFileQuery { const char* path; const char* mode; };
struct GetArchiveContainingFileResult { const Error* error; const char* archiveName; };

struct IsDirectoryQuery { const char* path; };
struct IsDirectoryResult { const Error* error; bool isDirectory; };

struct ReadFileQuery { const char* path; };
struct ReadFileResult { const Error* error; const uint8_t* data; uint32_t size; };

struct ReadFileAsStringQuery { const char* path; };
struct ReadFileAsStringResult { const Error* error; const char* content; uint32_t contentLength; };

// A Lua definition file (a unit, feature or weapon def, modinfo, a game's own tables) run the way
// the engine reads definitions (LuaParser: no game state, VFS reads only), and the table it
// returns as JSON: string keys an object, keys 1..n an array, other number keys as strings. A file
// that returns no table is an error. The JSON is always valid UTF-8: text stays as it is, and a byte
// that is not part of UTF-8 text (colour codes, packed data) becomes the character of its number,
// \u0080 to \u00ff, so "\255\1" reads as U+00FF U+0001. A table with two keys of one name in JSON
// (1 and "1") is an error, and the log names the key; so is a key that is not a string or a number
// (true, a table), and the log names its type.
// `mode`: the VFS modes it is read from (empty: SPRING_VFS_ZIP). For a module that has no def
// handlers, the menu above all, to read what a game defines without starting it.
struct ReadLuaTableQuery { const char* path; const char* mode; };
struct ReadLuaTableResult { const Error* error; const char* json; uint32_t jsonLength; };

struct GetArchivesQuery { uint8_t _unused; };
struct GetArchivesResult { const Error* error; const char** archives; uint32_t count; };

struct GetMapsQuery { uint8_t _unused; };
struct GetMapsResult { const Error* error; const char** maps; uint32_t count; };

struct GetGamesQuery { uint8_t _unused; };
struct GetGamesResult { const Error* error; const char** games; uint32_t count; };

struct GetAllArchivesQuery { uint8_t _unused; };
struct GetAllArchivesResult { const Error* error; const char** archives; uint32_t count; };

struct HasArchiveQuery { const char* archiveName; };
struct HasArchiveResult { const Error* error; bool hasArchive; };

struct GetLoadedArchivesQuery { uint8_t _unused; };
struct GetLoadedArchivesResult { const Error* error; const char** archives; uint32_t count; };

struct GetArchivePathQuery { const char* archiveName; };
struct GetArchivePathResult { const Error* error; const char* path; };

struct GetArchiveInfoQuery { const char* archiveName; };
struct GetArchiveInfoResult { const Error* error; ArchiveInfoEntry* entries; uint32_t count; };

struct GetArchiveDependenciesQuery { const char* archiveName; };
struct GetArchiveDependenciesResult { const Error* error; const char** archives; uint32_t count; };

struct GetArchiveReplacesQuery { const char* archiveName; };
struct GetArchiveReplacesResult { const Error* error; const char** archives; uint32_t count; };

struct GetArchiveChecksumQuery { const char* archiveName; };
struct GetArchiveChecksumResult { const Error* error; const char* singleChecksum; const char* completeChecksum; };

struct GetNameFromRapidTagQuery { const char* rapidTag; };
struct GetNameFromRapidTagResult { const Error* error; const char* archiveName; };

struct GetAvailableAIsQuery { const char* gameArchiveName; const char* mapArchiveName; };
struct GetAvailableAIsResult { const Error* error; AIInfoEntry* ais; uint32_t count; };

struct UseArchiveQuery { const char* archiveName; NativeVFSArchiveCallback callback; void* userData; };
struct UseArchiveResult { const Error* error; bool success; };

struct CreateDirQuery { const char* path; };
struct CreateDirResult { const Error* error; bool success; };

struct ExtractModArchiveFileQuery { const char* path; };
struct ExtractModArchiveFileResult { const Error* error; bool success; };

struct CompressFolderQuery { const char* folderPath; const char* archiveType; const char* compressedFilePath; bool includeFolder; const char* mode; };
struct CompressFolderResult { const Error* error; bool success; };

struct ZlibCompressQuery { const uint8_t* data; uint32_t dataSize; };
struct ZlibCompressResult { const Error* error; const uint8_t* data; uint32_t size; };

struct ZlibDecompressQuery { const uint8_t* data; uint32_t dataSize; };
struct ZlibDecompressResult { const Error* error; const uint8_t* data; uint32_t size; };

struct CalculateHashQuery { const uint8_t* data; uint32_t dataSize; int32_t hashType; };
struct CalculateHashResult { const Error* error; const char* hash; };

struct PackU8Query { const uint8_t* values; uint32_t count; };
struct PackU8Result { const Error* error; const uint8_t* data; uint32_t size; };
struct PackU16Query { const uint16_t* values; uint32_t count; };
struct PackU16Result { const Error* error; const uint8_t* data; uint32_t size; };
struct PackU32Query { const uint32_t* values; uint32_t count; };
struct PackU32Result { const Error* error; const uint8_t* data; uint32_t size; };
struct PackS8Query { const int8_t* values; uint32_t count; };
struct PackS8Result { const Error* error; const uint8_t* data; uint32_t size; };
struct PackS16Query { const int16_t* values; uint32_t count; };
struct PackS16Result { const Error* error; const uint8_t* data; uint32_t size; };
struct PackS32Query { const int32_t* values; uint32_t count; };
struct PackS32Result { const Error* error; const uint8_t* data; uint32_t size; };
struct PackF32Query { const float* values; uint32_t count; };
struct PackF32Result { const Error* error; const uint8_t* data; uint32_t size; };

struct UnpackU8Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackU8Result { const Error* error; const uint8_t* values; uint32_t count; };
struct UnpackU16Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackU16Result { const Error* error; const uint16_t* values; uint32_t count; };
struct UnpackU32Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackU32Result { const Error* error; const uint32_t* values; uint32_t count; };
struct UnpackS8Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackS8Result { const Error* error; const int8_t* values; uint32_t count; };
struct UnpackS16Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackS16Result { const Error* error; const int16_t* values; uint32_t count; };
struct UnpackS32Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackS32Result { const Error* error; const int32_t* values; uint32_t count; };
struct UnpackF32Query { const uint8_t* data; uint32_t dataSize; uint32_t byteOffset; uint32_t count; };
struct UnpackF32Result { const Error* error; const float* values; uint32_t count; };

struct GetMapSquareTextureQuery { int32_t texSquareX; int32_t texSquareY; int32_t lodMin; const char* textureName; int32_t lodMax; };
struct GetMapSquareTextureResult { const Error* error; bool success; };

struct SetMapSquareTextureQuery { int32_t texSquareX; int32_t texSquareY; const char* textureName; };
struct SetMapSquareTextureResult { const Error* error; bool success; };

// NEW (no Lua equivalent): map-square texture grid metadata, so native callers
// can size square-texture FBOs and iterate valid (texSquareX, texSquareY) indices
// from engine state instead of hardcoding the SMF square size / recomputing counts.
// squareSize is the diffuse square edge in texels (SMF bigTexSize, e.g. 1024);
// numSquaresX/Z are the square counts (SMF numBigTexX/numBigTexY).
struct GetMapSquareTextureInfoQuery { uint8_t _unused; };
struct GetMapSquareTextureInfoResult { const Error* error; int32_t squareSize; int32_t numSquaresX; int32_t numSquaresZ; };

// Rescan every data directory so archives added since startup (e.g. a map the
// editor just exported) become visible to GetMaps/HasArchive without a restart.
// Mirrors Lua's VFS.ScanAllDirs. Note: picks up added archives but the scanner
// still reports deleted ones as present until a restart.
struct ScanAllDirsQuery { uint8_t _unused; };
struct ScanAllDirsResult { const Error* error; };

// Queue and cancel downloads through the same pr-downloader queue used by
// Lua's VFS.DownloadArchive and VFS.AbortDownload.  These are appended to the
// API so existing modules retain the layout of every earlier VFS entry.
struct DownloadArchiveQuery { const char* filename; const char* category; };
struct DownloadArchiveResult { const Error* error; };

struct AbortDownloadQuery { int32_t id; };
struct AbortDownloadResult { const Error* error; bool removed; };

// NEW (no Lua equivalent): read part of a file, so a module can spread a
// large read over several frames instead of copying it in one call. Reads up
// to `length` bytes from `offset`; `size` is the count read, short of `length`
// only at the end of the file (0 past it). A missing file is an error. Modes
// as LoadFile. Bytes cross the Wasm boundary packed, one host-work unit a
// byte (LoadFile's list widens each byte to four). Archive members are
// unpacked whole on each call; plain files are read in place.
struct LoadFileRangeQuery { const char* path; const char* mode; uint32_t offset; uint32_t length; };
struct LoadFileRangeResult { const Error* error; RECOIL_WASM_BYTES const uint8_t* data; uint32_t size; };

// NEW (no Lua equivalent): the running game's own data directory, the only
// files a module reaches by these calls: <write dir>/game-data/<id>/, the id
// from the archive's `gameDataId` modinfo field, never from the caller. A path
// is relative with `/` between lowercase components: letters, digits, `_`, `-`;
// a file ends in one `.` and a data-only extension. A path that breaks a rule
// is refused whole and nothing on disk is looked at. Links on the way are
// refused. Bounded in size, files, folders and bytes per game. No write or
// delete during a replay. Not for synced code (UNSYNCED_ONLY in
// WasmAnnotations.def). Errors carry a code and no paths; the rules and the
// codes are in rts/wasm/docs/game_data_sandbox.md. A path is passed with its
// length, so that a NUL inside it is refused rather than ending it early.
struct GameDataWriteQuery { RECOIL_WASM_BYTES const char* path; uint32_t pathSize; RECOIL_WASM_BYTES const uint8_t* data; uint32_t size; };
struct GameDataWriteResult { const Error* error; bool success; };

// GameDataWrite without waiting for the disk: the bytes are copied, and written
// on a thread of the engine's under the same rules, in the order started. `write`
// names it for GameDataWriteDone. What is refused here (the path, the size, too
// much still to be written) is not started. The other GameData calls wait for
// writes still going, so they see them; so does the engine before it exits.
struct GameDataWriteStartQuery { RECOIL_WASM_BYTES const char* path; uint32_t pathSize; RECOIL_WASM_BYTES const uint8_t* data; uint32_t size; };
struct GameDataWriteStartResult { const Error* error; uint32_t write; };

// Whether a started write is over. Its outcome is given once, as GameDataWrite
// gives it: an error, or none when the file is on the disk. Asked again, or of a
// write never started, NotFound.
struct GameDataWriteDoneQuery { uint32_t write; };
struct GameDataWriteDoneResult { const Error* error; bool done; };

// A missing file is the NotFound error.
struct GameDataReadQuery { RECOIL_WASM_BYTES const char* path; uint32_t pathSize; };
struct GameDataReadResult { const Error* error; RECOIL_WASM_BYTES const uint8_t* data; uint32_t size; };

// A file, or an empty folder: no recursive delete.
struct GameDataDeleteQuery { RECOIL_WASM_BYTES const char* path; uint32_t pathSize; };
struct GameDataDeleteResult { const Error* error; bool success; };

// One folder's files and folders, names only, sorted and bounded. An empty path
// lists the game's directory.
struct GameDataListQuery { RECOIL_WASM_BYTES const char* path; uint32_t pathSize; };
struct GameDataListResult { const Error* error; DirEntry* entries; uint32_t count; };

// NEW (no Lua equivalent): append-only output files, such as recordings and
// exports, in <write dir>/game-output/<id>/, the id the game data calls use.
// A module writes them and nothing reads them back: there is no read, list or
// delete call. The path rules are the game data rules with the extensions
// jsonl json txt csv tsv log dat bin. Allowed during replay playback. The
// file size, the directory's total bytes and files, and the write rate are
// bounded by the player's settings (GameOutputMaxFileMB, GameOutputMaxTotalMB,
// GameOutputMaxFiles, GameOutputMBPerSecond); open streams and opens a second
// are bounded too. Not for synced code (UNSYNCED_ONLY in WasmAnnotations.def).
// Rules and codes: rts/wasm/docs/game_output_files.md.
//
// `append` false asks for a new file and refuses a taken name with
// AlreadyExists; true continues an existing file or makes it. A handle is
// never 0 and never reused; streams still open when the game ends are closed.
struct GameOutputOpenQuery { RECOIL_WASM_BYTES const char* path; uint32_t pathSize; bool append; };
struct GameOutputOpenResult { const Error* error; uint32_t handle; };

// All of `data` goes to the end of the file, or nothing when a bound refuses it.
struct GameOutputWriteQuery { uint32_t handle; RECOIL_WASM_BYTES const uint8_t* data; uint32_t size; };
struct GameOutputWriteResult { const Error* error; bool success; };

struct GameOutputCloseQuery { uint32_t handle; };
struct GameOutputCloseResult { const Error* error; bool success; };

// NEW (no Lua equivalent: Lua lists the folder and unpacks the files itself): the replays this
// engine has recorded, as paths a start script's `DemoFile` takes ("demos/<name>"), newest first.
// They are listed by name, which begins with the time; nothing is opened. An empty file (one still
// being written) is left out.
struct GetReplaysQuery { uint8_t _unused; };
struct GetReplaysResult { const Error* error; const char** replays; uint32_t count; };

// What one of them says of its match, from the start of its file. `startScript` is the script the
// match was played with, `engineVersion` the engine that recorded it and `sameEngine` whether that is
// this one; `gameChecksum` compares with GetArchiveChecksum's `completeChecksum` of the script's
// GameType. `startTime` is in seconds since 1970, UTC, and `localTime` the same moment by this
// machine's clock, "YYYY-MM-DD HH:MM:SS". `gameSeconds` is the match's length, 0 when
// the recording was cut short; `hasMatch` is false when nothing was recorded after the set-up.
// An error for a path GetReplays does not give, and for a damaged file or another format.
struct GetReplayInfoQuery { const char* path; };
struct GetReplayInfoResult {
	const Error* error;
	const char* startScript;
	const char* engineVersion;
	const char* gameChecksum;
	const char* localTime;
	int64_t startTime;
	int32_t gameSeconds;
	bool sameEngine;
	bool hasMatch;
};

// The ally teams that won the match of one of them: none when it was drawn, left before its end or the
// recording cut short. They stand after the match, so the whole file is unpacked: ask only when
// they are to be shown. Errors as GetReplayInfo's.
struct GetReplayWinnersQuery { const char* path; };
struct GetReplayWinnersResult { const Error* error; int32_t* allyTeams; uint32_t count; };

// API structure
struct VFSApi {
	void (*FileExists)(const FileExistsQuery* query, FileExistsResult* result);
	void (*GetFileInfo)(const GetFileInfoQuery* query, GetFileInfoResult* result);
	void (*GetFileSize)(const GetFileSizeQuery* query, GetFileSizeResult* result);
	void (*LoadFile)(const LoadFileQuery* query, LoadFileResult* result);
	void (*ListDir)(const ListDirQuery* query, ListDirResult* result);
	void (*DirList)(const ListDirQuery* query, ListDirResult* result);
	void (*SubDirs)(const SubDirsQuery* query, SubDirsResult* result);
	void (*GetFileAbsolutePath)(const GetFileAbsolutePathQuery* query, GetFileAbsolutePathResult* result);
	void (*GetArchiveContainingFile)(const GetArchiveContainingFileQuery* query, GetArchiveContainingFileResult* result);
	void (*IsDirectory)(const IsDirectoryQuery* query, IsDirectoryResult* result);
	void (*ReadFile)(const ReadFileQuery* query, ReadFileResult* result);
	void (*ReadFileAsString)(const ReadFileAsStringQuery* query, ReadFileAsStringResult* result);
	void (*GetArchives)(const GetArchivesQuery* query, GetArchivesResult* result);
	void (*GetMaps)(const GetMapsQuery* query, GetMapsResult* result);
	void (*GetGames)(const GetGamesQuery* query, GetGamesResult* result);
	void (*GetAllArchives)(const GetAllArchivesQuery* query, GetAllArchivesResult* result);
	void (*HasArchive)(const HasArchiveQuery* query, HasArchiveResult* result);
	void (*GetLoadedArchives)(const GetLoadedArchivesQuery* query, GetLoadedArchivesResult* result);
	void (*GetArchivePath)(const GetArchivePathQuery* query, GetArchivePathResult* result);
	void (*GetArchiveInfo)(const GetArchiveInfoQuery* query, GetArchiveInfoResult* result);
	void (*GetArchiveDependencies)(const GetArchiveDependenciesQuery* query, GetArchiveDependenciesResult* result);
	void (*GetArchiveReplaces)(const GetArchiveReplacesQuery* query, GetArchiveReplacesResult* result);
	void (*GetArchiveChecksum)(const GetArchiveChecksumQuery* query, GetArchiveChecksumResult* result);
	void (*GetNameFromRapidTag)(const GetNameFromRapidTagQuery* query, GetNameFromRapidTagResult* result);
	void (*GetAvailableAIs)(const GetAvailableAIsQuery* query, GetAvailableAIsResult* result);
	void (*UseArchive)(const UseArchiveQuery* query, UseArchiveResult* result);
	void (*CreateDir)(const CreateDirQuery* query, CreateDirResult* result);
	void (*ExtractModArchiveFile)(const ExtractModArchiveFileQuery* query, ExtractModArchiveFileResult* result);
	void (*CompressFolder)(const CompressFolderQuery* query, CompressFolderResult* result);
	void (*ZlibCompress)(const ZlibCompressQuery* query, ZlibCompressResult* result);
	void (*ZlibDecompress)(const ZlibDecompressQuery* query, ZlibDecompressResult* result);
	void (*CalculateHash)(const CalculateHashQuery* query, CalculateHashResult* result);
	void (*PackU8)(const PackU8Query* query, PackU8Result* result);
	void (*PackU16)(const PackU16Query* query, PackU16Result* result);
	void (*PackU32)(const PackU32Query* query, PackU32Result* result);
	void (*PackS8)(const PackS8Query* query, PackS8Result* result);
	void (*PackS16)(const PackS16Query* query, PackS16Result* result);
	void (*PackS32)(const PackS32Query* query, PackS32Result* result);
	void (*PackF32)(const PackF32Query* query, PackF32Result* result);
	void (*UnpackU8)(const UnpackU8Query* query, UnpackU8Result* result);
	void (*UnpackU16)(const UnpackU16Query* query, UnpackU16Result* result);
	void (*UnpackU32)(const UnpackU32Query* query, UnpackU32Result* result);
	void (*UnpackS8)(const UnpackS8Query* query, UnpackS8Result* result);
	void (*UnpackS16)(const UnpackS16Query* query, UnpackS16Result* result);
	void (*UnpackS32)(const UnpackS32Query* query, UnpackS32Result* result);
	void (*UnpackF32)(const UnpackF32Query* query, UnpackF32Result* result);
	void (*GetMapSquareTexture)(const GetMapSquareTextureQuery* query, GetMapSquareTextureResult* result);
	void (*SetMapSquareTexture)(const SetMapSquareTextureQuery* query, SetMapSquareTextureResult* result);
	// NEW (no Lua equivalent) — see GetMapSquareTextureInfoResult above.
	void (*GetMapSquareTextureInfo)(const GetMapSquareTextureInfoQuery* query, GetMapSquareTextureInfoResult* result);
	void (*ScanAllDirs)(const ScanAllDirsQuery* query, ScanAllDirsResult* result);
	void (*DownloadArchive)(const DownloadArchiveQuery* query, DownloadArchiveResult* result);
	void (*AbortDownload)(const AbortDownloadQuery* query, AbortDownloadResult* result);
	// NEW (no Lua equivalent) — see LoadFileRangeQuery above.
	void (*LoadFileRange)(const LoadFileRangeQuery* query, LoadFileRangeResult* result);
	// NEW (no Lua equivalent) — see GameDataWriteQuery above.
	void (*GameDataWrite)(const GameDataWriteQuery* query, GameDataWriteResult* result);
	void (*GameDataRead)(const GameDataReadQuery* query, GameDataReadResult* result);
	void (*GameDataDelete)(const GameDataDeleteQuery* query, GameDataDeleteResult* result);
	void (*GameDataList)(const GameDataListQuery* query, GameDataListResult* result);
	// NEW (no Lua equivalent) — see GameOutputOpenQuery above.
	void (*GameOutputOpen)(const GameOutputOpenQuery* query, GameOutputOpenResult* result);
	void (*GameOutputWrite)(const GameOutputWriteQuery* query, GameOutputWriteResult* result);
	void (*GameOutputClose)(const GameOutputCloseQuery* query, GameOutputCloseResult* result);
	// NEW (no Lua equivalent; unitsync's lpOpenFile/lpRootTable read the same) — see ReadLuaTableQuery above.
	void (*ReadLuaTable)(const ReadLuaTableQuery* query, ReadLuaTableResult* result);
	void (*GameDataWriteStart)(const GameDataWriteStartQuery* query, GameDataWriteStartResult* result);
	void (*GameDataWriteDone)(const GameDataWriteDoneQuery* query, GameDataWriteDoneResult* result);
	// NEW (no Lua equivalent) — see GetReplaysQuery above.
	void (*GetReplays)(const GetReplaysQuery* query, GetReplaysResult* result);
	void (*GetReplayInfo)(const GetReplayInfoQuery* query, GetReplayInfoResult* result);
	void (*GetReplayWinners)(const GetReplayWinnersQuery* query, GetReplayWinnersResult* result);
};

extern const VFSApi VFS_API;

#ifdef __cplusplus
}
#endif
