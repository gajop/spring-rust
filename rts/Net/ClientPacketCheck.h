/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <string>

namespace netcode {
	class RawPacket;
}

// What the server knows that a client's packet must fit.
struct ClientPacketLimits {
	unsigned player = 0; // who sent it
	unsigned numTeams = 0;
	unsigned numAllyTeams = 0;
};

// The one check every packet of a client passes before the server reads or forwards it: that a
// client may send its kind at all, that its length holds what it claims (its counts, its texts to
// their end), that it speaks for its sender, and that teams exist and numbers are numbers.
// Whether the sender may do what it asks is for the message's handler. Returns what is wrong,
// for the log, or nothing.
std::string CheckClientPacket(const netcode::RawPacket& packet, const ClientPacketLimits& limits);

// `text` as one line fit for a log or a chat: without control characters, at most `maxLength` long.
std::string PrintableText(const std::string& text, size_t maxLength);

// A name or version a stranger connects with: 1 to `maxLength` printable characters.
bool IsPrintableText(const std::string& text, size_t maxLength);
