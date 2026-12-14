/* This file is part of the Spring engine (GPL v2 or later), see LICENSE.html */

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

#include "WasmCoreAbi.h"

namespace recoil::wasm::core {

// Call-scoped C-string storage for Core-Wasm inputs. NativeInterface string
// fields are NUL-terminated pointers while the Core ABI transports ptr+len.
// Keep the common short-string path on the stack; long strings retain the
// existing owned-copy lifetime semantics through one heap allocation.
template<std::size_t InlineBytes = 256>
class GuestCString {
public:
	static_assert(InlineBytes >= 2);

	bool Read(const Memory& memory, std::uint32_t pointer, std::uint32_t length)
	{
		if (static_cast<std::uint64_t>(length) + 1u >
			static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
			return false;

		if (static_cast<std::size_t>(length) + 1 <= inlineBytes.size()) {
			if (length != 0 && !memory.Read(pointer, inlineBytes.data(), length))
				return false;
			inlineBytes[length] = '\0';
			value = inlineBytes.data();
			bytes = length;
			return true;
		}

		// the whole range lies in guest memory before anything is allocated for it
		if (!memory.Contains(pointer, length))
			return false;
		heapBytes.resize(static_cast<std::size_t>(length) + 1);
		if (!memory.Read(pointer, heapBytes.data(), length))
			return false;
		heapBytes[length] = '\0';
		value = heapBytes.data();
		bytes = length;
		return true;
	}

	const char* c_str() const { return value == nullptr ? "" : value; }
	// the guest's bytes, as read
	std::size_t size() const { return bytes; }
	// whether the guest's bytes hold a NUL, which c_str() would end the string at
	bool HasNul() const { return value != nullptr && std::memchr(value, '\0', bytes) != nullptr; }

private:
	std::array<char, InlineBytes> inlineBytes{};
	std::vector<char> heapBytes;
	const char* value = nullptr;
	std::size_t bytes = 0;
};

} // namespace recoil::wasm::core
