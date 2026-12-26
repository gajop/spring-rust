/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#include "SyncSettings.h"

#include <algorithm>
#include <set>

namespace {
	constexpr std::size_t MAX_TEXT = 4096;
	constexpr std::size_t MAX_SETTINGS = 64;
	// told in one message; more than these differ only between programs that are not the same
	constexpr std::size_t MAX_DESCRIBED = 4;

	std::string ValueOf(const SyncSettings& settings, const std::string& name)
	{
		const auto iter = settings.find(name);
		return (iter == settings.end()) ? "not known" : ("\"" + iter->second + "\"");
	}
}

std::string PackSyncSettings(const SyncSettings& settings)
{
	std::string text;
	for (const auto& [name, value]: settings) {
		text += name + "=" + value + "\n";
	}
	return text;
}

bool UnpackSyncSettings(const std::string& text, SyncSettings& settings)
{
	settings.clear();

	if (text.size() > MAX_TEXT)
		return false;
	// they are shown to the players
	if (std::any_of(text.begin(), text.end(), [](unsigned char c) { return (c < 0x20 && c != '\n') || c >= 0x7F; }))
		return false;

	for (std::size_t pos = 0; pos < text.size(); ) {
		const std::size_t end = text.find('\n', pos);
		const std::size_t mid = text.find('=', pos);

		if (end == std::string::npos || mid == std::string::npos || mid == pos || mid > end)
			return false;
		if (settings.size() >= MAX_SETTINGS || !settings.emplace(text.substr(pos, mid - pos), text.substr(mid + 1, end - mid - 1)).second)
			return false;

		pos = end + 1;
	}

	return true;
}

std::string DescribeSyncDifference(const SyncSettings& reference, const std::string& referenceName, const SyncSettings& theirs)
{
	std::set<std::string> names;
	for (const auto& entry: reference)
		names.insert(entry.first);
	for (const auto& entry: theirs)
		names.insert(entry.first);

	std::string text;
	std::size_t numDifferent = 0;

	for (const std::string& name: names) {
		const std::string ours = ValueOf(reference, name);
		const std::string other = ValueOf(theirs, name);

		if (ours == other || ++numDifferent > MAX_DESCRIBED)
			continue;

		text += (text.empty() ? "" : "; ") + name + " is " + other + ", " + referenceName + " has " + ours;
	}

	if (numDifferent > MAX_DESCRIBED)
		text += "; and " + std::to_string(numDifferent - MAX_DESCRIBED) + " more";

	return text;
}
