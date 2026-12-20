/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#ifndef FILE_FILTER_H
#define FILE_FILTER_H

#include <string>

/** @brief Provides a way to filter files using globbing. */
class IFileFilter
{
public:
	static IFileFilter* Create();
	/**
	 * What an archive leaves out of its checksum and its files: hidden top-level entries
	 * and the rules of its `springignore.txt` (`rules`, that file's text).
	 */
	static IFileFilter* CreateArchiveIgnore(const std::string& rules);

	virtual ~IFileFilter() {}
	virtual void AddRuleRegex(const std::string& rule) = 0;
	virtual void AddRule(const std::string& rule) = 0;
	virtual bool Match(const std::string& filename) const = 0;
	/**
	 * Whether every path below directory `dir` (no trailing separator) is matched too,
	 * so a walk need not enter it: `dir` matches and every rule is a glob without a
	 * negation (a glob matching a path element matches every path below it).
	 */
	virtual bool MatchesTree(const std::string& dir) const = 0;
};

#endif // !FILE_FILTER_H
