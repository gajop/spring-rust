/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "DirArchive.h"

#include <assert.h>
#include <filesystem>
#include <iterator>
#include <memory>
#include <system_error>
#include <nowide/fstream.hpp>

#include "System/FileSystem/DataDirsAccess.h"
#include "System/FileSystem/FileFilter.h"
#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/FileQueryFlags.h"
#include "System/Threading/ThreadPool.h"
#include "System/Log/ILog.h"
#include "System/StringUtil.h"


CDirArchiveFactory::CDirArchiveFactory()
	: IArchiveFactory("sdd")
{
}

IArchive* CDirArchiveFactory::DoCreateArchive(const std::string& filePath) const
{
	return new CDirArchive(filePath);
}


CDirArchive::CDirArchive(const std::string& archiveName)
	: IArchive(archiveName)
	, dirName(archiveName + '/')
{
	{
		auto isOnSpinningDisk = FileSystem::IsPathOnSpinningDisk(archiveFile);
		// just a file, can MT
		parallelAccessNum = isOnSpinningDisk ? GetSpinningDiskParallelAccessNum() : ThreadPool::GetNumThreads();
		sem = std::make_unique<decltype(sem)::element_type>(parallelAccessNum);
	}

	// What the archive's `springunlisted.txt` lists (springignore.txt's rules) is not part of
	// it: neither listed, readable through the VFS nor in its checksum, and the walk does not
	// enter a folder it lists. A development checkout keeps its docs and build trees (tens of
	// thousands of files) out this way. springignore.txt alone leaves files readable.
	std::string rules;
	{
		const std::string unlistedFile = dataDirsAccess.LocateFile(dirName + "springunlisted.txt");
		nowide::ifstream ifs(unlistedFile, std::ios::in | std::ios::binary);
		if (!unlistedFile.empty() && ifs.is_open())
			rules.assign(std::istreambuf_iterator<char>(ifs), std::istreambuf_iterator<char>());
	}
	const std::unique_ptr<IFileFilter> unlisted(IFileFilter::Create());
	// this automatically splits lines
	unlisted->AddRule(rules);

	const auto add = [this](std::string origName, std::string rawFileName) {
		files.emplace_back(Files{origName, std::move(rawFileName), -1, 0});

		// convert to lowercase and store
		lcNameIndex[StringToLower(std::move(origName))] = static_cast<decltype(lcNameIndex)::value_type::second_type>(files.size() - 1);
	};

	if (!FileSystem::IsAbsolutePath(dirName)) {
		// Relative to the data directories, merged over all of them.
		const std::vector<std::string>& found = dataDirsAccess.FindFiles(dirName, "*", FileQueryFlags::RECURSE);

		for (const std::string& f: found) {
			// effectively stores the filename of f
			std::string origName(f, dirName.length());
			if (unlisted->Match(origName))
				continue;

			// all variables here will use forward slashes, no need for conversion
			std::string rawFileName = dataDirsAccess.LocateFile(dirName + origName);
			add(std::move(origName), std::move(rawFileName));
		}
		return;
	}

	// As FileSystem::FindFiles walks (directory symlinks are listed, not entered), without
	// entering a folder whose every file is unlisted.
	namespace fs = std::filesystem;
	const std::string root = FileSystem::ForwardSlashes(dirName);
	const fs::path rootPath(std::u8string(root.begin(), root.end()));
	std::error_code error;
	if (!fs::is_directory(rootPath, error))
		return;

	for (auto it = fs::recursive_directory_iterator(rootPath, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
		const std::u8string relative = it->path().lexically_relative(rootPath).generic_u8string();
		std::string origName(relative.begin(), relative.end());

		if (it->is_directory(error)) {
			if (unlisted->MatchesTree(origName))
				it.disable_recursion_pending();
			continue;
		}
		if (unlisted->Match(origName))
			continue;

		std::string rawFileName = root + origName;
		add(std::move(origName), std::move(rawFileName));
	}
	if (error)
		LOG_L(L_WARNING, "[DirArchive] %s: listed %u files, then %s", root.c_str(), static_cast<unsigned>(files.size()), error.message().c_str());
}


bool CDirArchive::GetFile(uint32_t fid, std::vector<std::uint8_t>& buffer)
{
	assert(IsFileId(fid));

	auto scopedSemAcq = AcquireSemaphoreScoped();

	nowide::ifstream ifs(files[fid].rawFileName, std::ios::in | std::ios::binary);

	if (ifs.bad() || !ifs.is_open())
		return false;

	ifs.seekg(0, std::ios_base::end);
	buffer.resize(ifs.tellg());
	ifs.seekg(0, std::ios_base::beg);
	ifs.clear();

	if (!buffer.empty())
		ifs.read((char*)&buffer[0], buffer.size());

	return true;
}

bool CDirArchive::GetFileRange(uint32_t fid, uint64_t offset, uint64_t length, std::vector<std::uint8_t>& buffer)
{
	assert(IsFileId(fid));

	auto scopedSemAcq = AcquireSemaphoreScoped();

	// the part only: a file's header is read without the rest of it
	nowide::ifstream ifs(files[fid].rawFileName, std::ios::in | std::ios::binary);

	if (ifs.bad() || !ifs.is_open())
		return false;

	ifs.seekg(0, std::ios_base::end);
	const uint64_t size = static_cast<uint64_t>(ifs.tellg());
	const uint64_t begin = std::min(offset, size);
	const uint64_t count = std::min(length, size - begin);

	buffer.resize(count);
	ifs.seekg(static_cast<std::streamoff>(begin), std::ios_base::beg);
	ifs.clear();

	if (!buffer.empty())
		ifs.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(buffer.size()));

	return true;
}

const std::string& CDirArchive::FileName(uint32_t fid) const
{
	return files[fid].fileName;
}

int32_t CDirArchive::FileSize(uint32_t fid) const
{
	assert(IsFileId(fid));
	auto& file = files[fid];

	// check if not cached
	if (file.size == -1) {
		file.size = FileSystem::GetFileSize(files[fid].rawFileName);
	}	

	return file.size;
}

IArchive::SFileInfo CDirArchive::FileInfo(uint32_t fid) const
{
	assert(IsFileId(fid));
	IArchive::SFileInfo fi;
	auto& file = files[fid];
	fi.fileName = file.fileName;

	// check if not cached, file.size and file.modTime are mutable
	if (auto ifs = (file.size == -1), ifm = (file.modTime == 0); ifs || ifm) {
		auto scopedSemAcq = AcquireSemaphoreScoped();
		if (ifs)
			file.size = FileSystem::GetFileSize(file.rawFileName);

		if (ifm)
			file.modTime = FileSystem::GetFileModificationTime(file.rawFileName);
	}

	fi.specialFileName = file.rawFileName;
	fi.size = file.size;
	fi.modTime = file.modTime;

	return fi;
}