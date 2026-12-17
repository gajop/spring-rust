// This file is part of the Spring engine (GPL v2 or later), see LICENSE.html

#include "RmlUi_AssetCaches.h"

#include <RmlUi/Core/Factory.h>

#include <algorithm>

namespace RmlGui {

void AssetCaches::Read(const std::string& modes)
{
	if (std::find(read.begin(), read.end(), modes) == read.end())
		read.push_back(modes);
}

bool AssetCaches::DocumentOpens(const std::string& modes)
{
	const bool other = std::any_of(read.begin(), read.end(), [&modes](const std::string& known) { return known != modes; });
	if (!other)
		return false;
	Rml::Factory::ClearStyleSheetCache();
	Rml::Factory::ClearTemplateCache();
	read.assign(1, modes); // the document's own file, already read
	return true;
}

} // namespace RmlGui
