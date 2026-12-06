/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

/**
 * Linux, Unix and Mac OS X Shared Object loader class implementation
 */

#include "SoLib.h"
#include <dlfcn.h>

#if defined(__linux__) && defined(__GLIBC__)
#include <cerrno>
#include <cstdint>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
	void DiscardReadOnlyPagesOfUnlinkedLibrary(void* handle)
	{
		link_map* module = nullptr;
		const long pageSize = sysconf(_SC_PAGESIZE);
		if (pageSize <= 0 || dlinfo(handle, RTLD_DI_LINKMAP, &module) != 0 ||
			module == nullptr || module->l_name[0] != '/' ||
			access(module->l_name, F_OK) == 0 || errno != ENOENT)
			return;

		struct LibraryPages {
			std::uintptr_t base;
			std::uintptr_t pageSize;
		} libraryPages = {module->l_addr, static_cast<std::uintptr_t>(pageSize)};

		// glibc can keep an unlinked module alive for TLS destructors after
		// dlclose. Clean code and rodata can fault back in if a destructor runs.
		dl_iterate_phdr([](dl_phdr_info* info, size_t, void* data) {
			const auto& pages = *static_cast<const LibraryPages*>(data);
			if (info->dlpi_addr != pages.base)
				return 0;
			for (size_t i = 0; i < info->dlpi_phnum; ++i) {
				const auto& segment = info->dlpi_phdr[i];
				if (segment.p_type != PT_LOAD || (segment.p_flags & PF_W) != 0)
					continue;
				const auto start = pages.base + segment.p_vaddr;
				const auto end = start + segment.p_filesz;
				const auto firstPage = (start + pages.pageSize - 1) / pages.pageSize * pages.pageSize;
				const auto lastPage = end / pages.pageSize * pages.pageSize;
				if (firstPage < lastPage)
					madvise(reinterpret_cast<void*>(firstPage), lastPage - firstPage, MADV_DONTNEED);
			}
			return 1;
		}, &libraryPages);
	}
}
#endif

/**
 * Instantiates the loader, attempts to dlopen the
 * shared object lazily.
 */
SoLib::SoLib(const char* fileName) : so(nullptr)
{
	so = dlopen(fileName, RTLD_LAZY);
	if (so == nullptr) {
		SharedLib::reportError(dlerror(), __FILE__, __LINE__, "SoLib::SoLib");
	}
}

/**
 * Just dlcloses the shared object
 */
void SoLib::Unload() {

	if (so != nullptr) {
#if defined(__linux__) && defined(__GLIBC__)
		DiscardReadOnlyPagesOfUnlinkedLibrary(so);
#endif
		dlclose(so);
		so = nullptr;
	}
}

bool SoLib::LoadFailed() {
	return so == nullptr;
}

/**
 * Just dlcloses the shared object
 */
SoLib::~SoLib()
{
	Unload();
}

/**
 * Attempts to locate the symbol address with dlsym
 */
void* SoLib::FindAddress(const char* symbol)
{
	if (so != nullptr) {
		void* p = dlsym(so, symbol);
		if (p == nullptr) {
			//SharedLib::reportError(dlerror(), __FILE__, __LINE__, "SoLib::FindAddress");
		}
		return p;
	}
	return nullptr;
}
