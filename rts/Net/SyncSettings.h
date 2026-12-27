/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <map>
#include <string>

// The settings of one engine that change how it computes a match, each by the name its player can
// find it under. All players of a match must have the same: a client tells its own when it connects
// (NETMSG_ATTEMPTCONNECT), and the server refuses one that differs from the host's, or without a
// host in the match from the first player's. What the start script sets is the same for all by
// itself and is not in here.
using SyncSettings = std::map<std::string, std::string>;

// This program's (Game/LocalSyncSettings.cpp; a dedicated server computes no match and has none).
SyncSettings LocalSyncSettings();

// One `name=value` line each.
std::string PackSyncSettings(const SyncSettings& settings);

// False for text that PackSyncSettings does not write, or more than any engine has.
bool UnpackSyncSettings(const std::string& text, SyncSettings& settings);

// What differs, in words for the player who is refused; nothing when nothing does.
std::string DescribeSyncDifference(const SyncSettings& reference, const std::string& referenceName, const SyncSettings& theirs);
